#pragma once

#include <functional>
#include <list>
#include <memory>
#include <poll.h>

#include "file_descriptor.hh"

//! 等待 fd 事件并执行对应回调
class EventLoop
{
public:
  //! 表示关心 fd 的可读(In)或可写(Out)
  enum class Direction : bool
  {
    In, // Rule::fd 可读时触发回调
    Out // Rule::fd 可写时触发回调
  };

private:
  using CallbackT=std::function<void(void)>;
  using InterestT=std::function<bool(void)>;

  struct RuleCategory
  {
    std::string name;
  };

  struct BasicRule
  {
    size_t category_id;
    InterestT interest;
    CallbackT callback;
    bool cancel_requested {};

    BasicRule(size_t s_category_id, InterestT s_interest, CallbackT s_callback);
  };

  struct FDRule : public BasicRule
  {
    FileDescriptor fd;   //!< 监听活动的 FileDescriptor
    Direction direction; //!< 读用 Direction::In，写用 Direction::Out
    CallbackT cancel;    //!< 规则取消时的回调（如 EOF 或挂断）
    CallbackT error;     //!< 取消前 fd 出错时的回调

    FDRule(BasicRule&& base, FileDescriptor&& s_fd, Direction s_direction, CallbackT s_cancel, CallbackT s_error);

    //! 返回 fd 读/写次数（取决于 Rule::direction）
    //! EventLoop 内部使用，无需自行调用
    unsigned int service_count() const;
  };

  std::vector<RuleCategory> _rule_categories {};
  std::list<std::shared_ptr<FDRule>> _fd_rules {};
  std::list<std::shared_ptr<BasicRule>> _non_fd_rules {};

public:
  EventLoop() {_rule_categories.reserve(64);}

  //! EventLoop::wait_next_event 的返回值
  enum class Result : uint8_t
  {
    Success, //!< 至少触发了一条规则
    Timeout, //!< 超时前没有规则触发
    Exit     //!< 所有规则已取消或不关心；不要再调用
             //!< EventLoop::wait_next_event
  };

  size_t add_category(const std::string& name);

  class RuleHandle
  {
    std::weak_ptr<BasicRule> rule_weak_ptr_;

  public:
    template<class RuleType>
    explicit RuleHandle(const std::shared_ptr<RuleType> x) : rule_weak_ptr_(x)
    {}

    void cancel();
  };

  RuleHandle add_rule(
    size_t category_id,
    FileDescriptor& fd,
    Direction direction,
    const CallbackT& callback,
    const InterestT& interest=[] {return true;},
    const CallbackT& cancel=[] {},
    const CallbackT& error=[] {});

  RuleHandle
  add_rule(size_t category_id, const CallbackT& callback, const InterestT& interest=[] {return true;});

  //! 调 [poll(2)]，对每个就绪 fd 执行回调
  Result wait_next_event(int timeout_ms);

  // 方便同时添加分类和规则的函数
  template<typename... Targs>
  auto add_rule(const std::string& name, Targs&&... Fargs)
  {
    return add_rule(add_category(name), std::forward<Targs>(Fargs)...);
  }
};

using Direction=EventLoop::Direction;
