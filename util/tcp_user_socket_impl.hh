#include "tcp_user_socket.hh"

#include "exception.hh"

#include <chrono>
#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <utility>

// 线程内调试输出默认静默；排查时用 -DUSERTCP_SOCK_DEBUG 打开
#ifdef USERTCP_SOCK_DEBUG
#define USOCK_LOG(...) do { std::cerr<<__VA_ARGS__; } while (false)
#else
#define USOCK_LOG(...) do {} while (false)
#endif

static constexpr size_t TCP_TICK_MS=10;

inline uint64_t timestamp_ms()
{
  return std::chrono::steady_clock::now().time_since_epoch().count()/1000000;
}

//! condition 返回 true 时循环继续
template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::_tcp_loop(const std::function<bool()>& condition)
{
  auto base_time=timestamp_ms();
  while (condition()) {
    auto ret=_eventloop.wait_next_event(50); /* 批量事件+50ms 兜底醒（RTO tick） */
    if (ret==EventLoop::Result::Exit or _abort) {
      break;
    }

    if (not _tcp.has_value()) {
      throw std::runtime_error("_tcp_loop entered before TCPPeer initialized");
    }

    if (_tcp.value().active()) {
      const auto next_time=timestamp_ms();
      _tcp.value().tick(next_time-base_time, [&](auto x) {_datagram_adapter.write(x);});
      _datagram_adapter.tick(next_time-base_time);
      base_time=next_time;
    }
  }
}

//! data_socket_pair 是一对已连接的 AF_UNIX SOCK_STREAM socket
//! datagram_interface 为读写数据报的接口
template<TCPDatagramAdapter AdaptT>
TCPUserSocket<AdaptT>::TCPUserSocket(std::pair<FileDescriptor, FileDescriptor> data_socket_pair,
                                          AdaptT&& datagram_interface)
  : LocalStreamSocket(std::move(data_socket_pair.first))
  , _datagram_adapter(std::move(datagram_interface))
  , _thread_data(std::move(data_socket_pair.second))
{
  _thread_data.set_blocking(false);
  set_blocking(false);
  _datagram_adapter.fd().set_blocking(false);
}

template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::_initialize_TCP(const TCPConfig& config)
{
  _tcp.emplace(config);

  // 初始化事件循环

  // 要处理三类事件：
  //
  // 1) 收到数据报（交给 TCPPeer::receive）
  //
  // 2) 本地应用 write() 写入的出站字节
  //    （从本地流 socket 读出并交给 TCPPeer）

  //
  // 3) Reassembler 重组好的入站字节
  //    （从 inbound_stream 读出并写回本地流 socket）


  // 规则 1：从过滤后的数据报流读，交给 TCPConnection
  _eventloop.add_rule(
    "receive TCP segment from the network",
    _datagram_adapter.fd(),
    Direction::In,
    [&] {
      while (auto seg=_datagram_adapter.read()) {
        _tcp->receive(std::move(seg.value()), [&](auto x) {_datagram_adapter.write(x);});
      }

      // 调试输出：
      if (_thread_data.eof() and _tcp.value().sender().sequence_numbers_in_flight()==0 and not _fully_acked) {
        USOCK_LOG("DEBUG: usertcp outbound stream to "<<_datagram_adapter.config().destination.to_string()
                  <<" has been fully acknowledged.\n"
                  <<"STATS in_flight="<<_tcp.value().sender().sequence_numbers_in_flight()
                  <<" retrans_total="<<_tcp.value().sender().total_retransmissions()<<"\n");
        _fully_acked=true;
      }
    },
    [&] {return _tcp->active();});

  // 规则 2：从管道读到出站缓冲
  _eventloop.add_rule(
    "push bytes to TCPPeer",
    _thread_data,
    Direction::In,
    [&] {
      // 性能修复：禁止按 available_capacity 整块 resize（16MB 字符串零填充=纯带宽浪费），
      // 改 64KB 分块循环读到 EAGAIN，eof 单独收尾
      while (true) {
        const uint64_t cap=std::min<uint64_t>(_tcp->outbound_writer().available_capacity(), 65536);
        if (cap==0) {
          break;
        }
        std::string data;
        data.resize(cap);
        _thread_data.read(data);
        if (data.empty()) {
          break;
        }
        _tcp->outbound_writer().push(std::move(data));
        if (_thread_data.eof()) {
          _tcp->outbound_writer().close();
          _outbound_shutdown=true;
          break;
        }
      }

      if (_outbound_shutdown) {
        USOCK_LOG("DEBUG: usertcp outbound stream to "<<_datagram_adapter.config().destination.to_string()
                  <<" finished ("<<_tcp.value().sender().sequence_numbers_in_flight()<<" seqno"
                  <<(_tcp.value().sender().sequence_numbers_in_flight()==1 ? "" : "s")
                  <<" still in flight).\n");
      }

      _tcp->push([&](auto x) {_datagram_adapter.write(x);});
    },
    [&] {
      return (_tcp->active()) and (not _outbound_shutdown)
             and (_tcp->outbound_writer().available_capacity()>0);
    },
    [&] {
      _tcp->outbound_writer().close();
      _outbound_shutdown=true;
      // 立即推一次，让 FIN 不必等到下一次 receive/ACK 事件才发出
      _tcp->push([&](auto x) {_datagram_adapter.write(x);});
    },
    [&] {
      USOCK_LOG("DEBUG: usertcp outbound stream had error.\n");
      _tcp->outbound_writer().set_error();
    });

  // 规则 3：从入站缓冲读到管道
  _eventloop.add_rule(
    "read bytes from inbound stream",
    _thread_data,
    Direction::Out,
    [&] {
      Reader& inbound=_tcp->inbound_reader();
      // 把 inbound_stream 写入管道，处理部分写的
      // 情况（只弹出实际写出的部分）

      while (inbound.bytes_buffered()) {
        const std::string_view buffer=inbound.peek().substr(0, 65536);
        size_t bytes_written=0;
        try {
          bytes_written=_thread_data.write(buffer);
        } catch (const std::runtime_error&) {
          break; // socketpair 满（poll 与 write 之间竞争），等下轮 POLLOUT
        }
        inbound.pop(bytes_written);
        if (bytes_written<buffer.size()) {
          break; // socketpair 满了，避免下次 writev EAGAIN 抛异常
        }

        // 性能优化：应用读走缓冲数据后接收窗口重开，立即发送窗口更新空段，
        // 避免发送端因零窗口只能等重传超时探询（否则吞吐被窗口/RTT卡死）
        if (bytes_written>0 and not _inbound_shutdown) {
          _tcp->send_window_update([&](auto x) {_datagram_adapter.write(x);});
        }
      }

      if (inbound.is_finished() or inbound.has_error()) {
        _thread_data.shutdown(SHUT_WR);
        _inbound_shutdown=true;

        // 调试输出：
        USOCK_LOG("DEBUG: usertcp inbound stream from "<<_datagram_adapter.config().destination.to_string()
                  <<" finished "<<(inbound.has_error() ? "uncleanly.\n" : "cleanly.\n"));
      }
    },
    [&] {
      return _tcp->inbound_reader().bytes_buffered()
             or ((_tcp->inbound_reader().is_finished() or _tcp->inbound_reader().has_error())
                  and not _inbound_shutdown);
    },
    [&] {},
    [&] {
      USOCK_LOG("DEBUG: usertcp inbound stream had error.\n");
      _tcp->inbound_reader().set_error();
    });
}

//! 调 [socketpair] 返回指定类型的已连接 Unix 域 socket
//! type 为 AF_UNIX socket 类型（如 SOCK_SEQPACKET）
//! 返回一对已连接的 socket
template<std::derived_from<Socket> SocketType>
inline std::pair<SocketType, SocketType> socket_pair_helper(int domain, int type, int protocol=0)
{
  std::array<int, 2> fds {};
  CheckSystemCall("socketpair", ::socketpair(domain, type, protocol, fds.data()));
  // 性能优化：默认 ~208KB 缓冲导致应用只能以 ~85KB 小块喂 TCP 线程，
  // 发送端永远凑不满窗口 → 退化为每 ACK 往返 2 段的停等；加大缓冲让应用一次灌满发送窗
  const int bufsz=8*1024*1024;
  for (int fd : fds) {
    CheckSystemCall("setsockopt SO_RCVBUF", ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz)));
    CheckSystemCall("setsockopt SO_SNDBUF", ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz)));
  }
  return { SocketType { FileDescriptor {fds[0]} }, SocketType { FileDescriptor {fds[1]} } };
}

//! datagram_interface 为底层接口（如 UDP、IP、以太网）
template<TCPDatagramAdapter AdaptT>
TCPUserSocket<AdaptT>::TCPUserSocket(AdaptT&& datagram_interface)
  : TCPUserSocket(socket_pair_helper<LocalStreamSocket>(AF_UNIX, SOCK_STREAM),
                     std::move(datagram_interface))
{}

template<TCPDatagramAdapter AdaptT>
TCPUserSocket<AdaptT>::~TCPUserSocket()
{
  try {
    if (_tcp_thread.joinable()) {
      std::cerr<<"Warning: unclean shutdown of TCPUserSocket\n";
      // 强制对面退出
      _abort.store(true);
      _tcp_thread.join();
    }
  } catch (const std::exception& e) {
    std::cerr<<"Exception destructing TCPUserSocket: "<<e.what()<<"\n";
  }
}

template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::wait_until_closed()
{
  shutdown(SHUT_RDWR);
  if (_tcp_thread.joinable()) {
    USOCK_LOG("DEBUG: usertcp waiting for clean shutdown... ");
    _tcp_thread.join();
    USOCK_LOG("done.\n");
  }
}

//! c_tcp 为 TCPConnection 的 TCPConfig
//! c_ad 为 FdAdapter 的 FdAdapterConfig
template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::connect(const TCPConfig& c_tcp, const FdAdapterConfig& c_ad)
{
  if (_tcp) {
    throw std::runtime_error("connect() with TCPConnection already initialized");
  }

  _initialize_TCP(c_tcp);

  _datagram_adapter.config_mut()=c_ad;

  USOCK_LOG("DEBUG: usertcp connecting to "<<c_ad.destination.to_string()<<"...\n");

  if (not _tcp.has_value()) {
    throw std::runtime_error("TCPPeer not successfully initialized");
  }

  _tcp->push([&](auto x) {_datagram_adapter.write(x);});

  if (_tcp->sender().sequence_numbers_in_flight()!=1) {
    throw std::runtime_error("After TCPConnection::connect(), expected sequence_numbers_in_flight() == 1");
  }

  _tcp_loop([&] {return _tcp->sender().sequence_numbers_in_flight()==1;});
  if (_tcp->inbound_reader().has_error()) {
    USOCK_LOG("DEBUG: usertcp error on connecting to "<<c_ad.destination.to_string()<<".\n");
  } else {
    USOCK_LOG("DEBUG: usertcp successfully connected to "<<c_ad.destination.to_string()<<".\n");
  }

  _tcp_thread=std::thread(&TCPUserSocket::_tcp_main, this);
}

//! c_tcp 为 TCPConnection 的 TCPConfig
//! c_ad 为 FdAdapter 的 FdAdapterConfig
template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::listen_and_accept(const TCPConfig& c_tcp, const FdAdapterConfig& c_ad)
{
  if (_tcp) {
    throw std::runtime_error("listen_and_accept() with TCPConnection already initialized");
  }

  _initialize_TCP(c_tcp);

  _datagram_adapter.config_mut()=c_ad;
  _datagram_adapter.set_listening(true);

  USOCK_LOG("DEBUG: usertcp listening for incoming connection...\n");
  _tcp_loop([&] {return (not _tcp->has_ackno()) or (_tcp->sender().sequence_numbers_in_flight());});
  USOCK_LOG("DEBUG: usertcp new connection from "<<_datagram_adapter.config().destination.to_string()<<".\n");

  _tcp_thread=std::thread(&TCPUserSocket::_tcp_main, this);
}

template<TCPDatagramAdapter AdaptT>
void TCPUserSocket<AdaptT>::_tcp_main()
{
  try {
    if (not _tcp.has_value()) {
      throw std::runtime_error("no TCP");
    }
    _tcp_loop([] {return true;});
    shutdown(SHUT_RDWR);
    if (not _tcp.value().active()) {
      USOCK_LOG("DEBUG: usertcp TCP connection finished "
                <<(_tcp->inbound_reader().has_error() ? "uncleanly.\n" : "cleanly.\n"));
    }
    _tcp.reset();
  } catch (const std::exception& e) {
    std::cerr<<"Exception in TCPConnection runner thread: "<<e.what()<<"\n";
  }
}
