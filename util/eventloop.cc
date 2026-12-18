#include "eventloop.hh"
#include "exception.hh"

#include <cstring>
#include <iostream>
#include <sys/socket.h>

using namespace std;

unsigned int EventLoop::FDRule::service_count() const
{
  return direction==Direction::In ? fd.read_count() : fd.write_count();
}

size_t EventLoop::add_category(const string& name)
{
  if (_rule_categories.size()>=_rule_categories.capacity()) {
    throw runtime_error("maximum categories reached");
  }

  _rule_categories.push_back({name});
  return _rule_categories.size()-1;
}

EventLoop::BasicRule::BasicRule(size_t s_category_id, InterestT s_interest, CallbackT s_callback)
  : category_id(s_category_id), interest(move(s_interest)), callback(move(s_callback))
{}

EventLoop::FDRule::FDRule(BasicRule&& base,
                           FileDescriptor&& s_fd,
                           Direction s_direction,
                           CallbackT s_cancel,
                           CallbackT s_error)
  : BasicRule(move(base))
  , fd(move(s_fd))
  , direction(s_direction)
  , cancel(move(s_cancel))
  , error(move(s_error))
{}

EventLoop::RuleHandle EventLoop::add_rule(size_t category_id,
                                           FileDescriptor& fd,
                                           Direction direction,
                                           const CallbackT& callback,
                                           const InterestT& interest,
                                           const CallbackT& cancel, // NOLINT(*-easily-swappable-*)
                                           const CallbackT& error)
{
  if (category_id>=_rule_categories.size()) {
    throw out_of_range("bad category_id");
  }

  _fd_rules.emplace_back(make_shared<FDRule>(
    BasicRule {category_id, interest, callback}, fd.duplicate(), direction, cancel, error));

  return RuleHandle {_fd_rules.back()};
}

EventLoop::RuleHandle EventLoop::add_rule(const size_t category_id,
                                           const CallbackT& callback,
                                           const InterestT& interest)
{
  if (category_id>=_rule_categories.size()) {
    throw out_of_range("bad category_id");
  }

  _non_fd_rules.emplace_back(make_shared<BasicRule>(category_id, interest, callback));

  return RuleHandle {_non_fd_rules.back()};
}

void EventLoop::RuleHandle::cancel()
{
  const shared_ptr<BasicRule> rule_shared_ptr=rule_weak_ptr_.lock();
  if (rule_shared_ptr) {
    rule_shared_ptr->cancel_requested=true;
  }
}

// NOLINTBEGIN(*-cognitive-complexity)
// NOLINTBEGIN(*-signed-bitwise)
EventLoop::Result EventLoop::wait_next_event(const int timeout_ms)
{
  // 先处理与 fd 无关的规则
  {
    for (auto it=_non_fd_rules.begin(); it!=_non_fd_rules.end();) {
      auto& this_rule=**it;
      bool rule_fired=false;

      if (this_rule.cancel_requested) {
        it=_non_fd_rules.erase(it);
        continue;
      }

      uint8_t iterations=0;
      while (this_rule.interest()) {
        if (iterations++>=128) {
          throw runtime_error("EventLoop: busy wait detected: rule \""
                              +_rule_categories.at(this_rule.category_id).name+"\" is still interested after "
                              +to_string(iterations)+" iterations");
        }

        rule_fired=true;
        this_rule.callback();
      }

      if (rule_fired) {
        return Result::Success; /* 每轮只服务一条规则 */
      }

      ++it;
    }
  }

  // 再处理 fd 相关规则，poll 所有关心的 fd
  vector<pollfd> pollfds {};
  pollfds.reserve(_fd_rules.size());
  bool something_to_poll=false;

  // 为每条规则设置 pollfd
  for (auto it=_fd_rules.begin(); it!=_fd_rules.end();) { // 注意：循环体里会 erase 或递增 it
    auto& this_rule=**it;

    if (this_rule.cancel_requested) {
      //      this_rule.cancel();
      //      规则被外部取消时，不用再调用取消回调
      //      这样方便立即取消规则并删除捕获对象
      it=_fd_rules.erase(it);
      continue;
    }

    if (this_rule.direction==Direction::In&&this_rule.fd.eof()) {
      // 这条规则已到 EOF，不再读
      this_rule.cancel();
      it=_fd_rules.erase(it);
      continue;
    }

    if (this_rule.fd.closed()) {
      this_rule.cancel();
      it=_fd_rules.erase(it);
      continue;
    }

    if (this_rule.interest()) {
      pollfds.push_back({ this_rule.fd.fd_num(),
                           static_cast<int16_t>(this_rule.direction==Direction::In ? POLLIN : POLLOUT),
                           0 });
      something_to_poll=true;
    } else {
      pollfds.push_back({this_rule.fd.fd_num(), 0, 0}); // 占位：仍想捕获错误
    }
    ++it;
  }

  // 没有可 poll 的就退出
  if (not something_to_poll) {
    return Result::Exit;
  }

  // 调 poll，等某个 fd 满足规则（可写/可读）
  if (0==CheckSystemCall("poll", ::poll(pollfds.data(), pollfds.size(), timeout_ms))) {
    return Result::Timeout;
  }

  // 遍历 poll 结果
  for (auto [it, idx]=make_pair(_fd_rules.begin(), static_cast<size_t>(0)); it!=_fd_rules.end(); ++idx) {
    const auto& this_pollfd=pollfds.at(idx);
    auto& this_rule=**it;

    const auto poll_error=static_cast<bool>(this_pollfd.revents&(POLLERR|POLLNVAL));
    if (poll_error) {
      /* 判断 fd 是否是 socket */
      int socket_error=0;
      socklen_t optlen=sizeof(socket_error);
      const int ret=getsockopt(this_rule.fd.fd_num(), SOL_SOCKET, SO_ERROR, &socket_error, &optlen);
      if (ret==-1 and errno==ENOTSOCK) {
        cerr<<"error on polled file descriptor for rule \""<<_rule_categories.at(this_rule.category_id).name
            <<"\"\n";
      } else if (ret==-1) {
        throw unix_error("getsockopt");
      } else if (optlen!=sizeof(socket_error)) {
        throw runtime_error("unexpected length from getsockopt: "+to_string(optlen));
      } else if (socket_error) {
        cerr<<"error on polled socket for rule \""<<_rule_categories.at(this_rule.category_id).name
            <<"\": "<<strerror(socket_error)<<"\n";
      }

      this_rule.error();
      this_rule.cancel();
      it=_fd_rules.erase(it);
      continue;
    }

    const auto poll_ready=static_cast<bool>(this_pollfd.revents&this_pollfd.events);
    const auto poll_hup=static_cast<bool>(this_pollfd.revents&POLLHUP);
    if (poll_hup&&((this_pollfd.events&&!poll_ready) or (this_rule.direction==Direction::Out))) {
      // 如果只关心状态且只收到挂断，这个 fd 已失效：
      //   - POLLIN 但没数据可读，之后也不会再可读
      //   - POLLOUT 之后也不会再可写
      // 另外，只查询 Direction::Out 的规则也视为 fd 失效
      this_rule.cancel();
      it=_fd_rules.erase(it);
      continue;
    }

    if (poll_ready) {
      // 只有 revents 包含我们要的事件才调回调
      const auto count_before=this_rule.service_count();
      this_rule.callback();

      if (count_before==this_rule.service_count() and (not this_rule.fd.closed()) and this_rule.interest()) {
        throw runtime_error("EventLoop: busy wait detected: rule \""
                            +_rule_categories.at(this_rule.category_id).name
                            +"\" did not read/write fd and is still interested");
      }

      return Result::Success; /* 每轮只服务一条规则 */
    }

    ++it; // 走到这说明没调 _fd_rules.erase()
  }

  return Result::Success;
}
// NOLINTEND(*-signed-bitwise)
// NOLINTEND(*-cognitive-complexity)
