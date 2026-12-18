#pragma once

#include "eventloop.hh"
#include "file_descriptor.hh"
#include "socket.hh"
#include "tcp_config.hh"
#include "tcp_peer.hh"
#include "tuntap_adapter.hh"

#include <atomic>
#include <cstdint>
#include <optional>
#include <thread>

//! 多线程封装 TCPPeer，接口接近 Unix socket API
template<TCPDatagramAdapter AdaptT>
class TCPUserSocket : public LocalStreamSocket
{
public:
  //! 用 TCPPeer 线程收发数据报的接口构造
  explicit TCPUserSocket(AdaptT&& datagram_interface);

  //! 关闭 socket 并等 TCPPeer 结束
  //! 注意：只在 socket 已到 EOF 时调用，否则可能
  //! 一直等对端关闭 TCP 连接
  void wait_until_closed();

  //! 用指定配置连接，阻塞直到成功或失败
  void connect(const TCPConfig& c_tcp, const FdAdapterConfig& c_ad);

  //! 监听并接受连接，阻塞直到成功或失败
  void listen_and_accept(const TCPConfig& c_tcp, const FdAdapterConfig& c_ad);

  //! 已连接的 socket 析构时会发 RST
  ~TCPUserSocket();

  //! 分组
  //! 该对象同时被两个线程使用，不能移动或拷贝

  //!@{
  TCPUserSocket(const TCPUserSocket&)=delete;
  TCPUserSocket(TCPUserSocket&&)=delete;
  TCPUserSocket& operator=(const TCPUserSocket&)=delete;
  TCPUserSocket& operator=(TCPUserSocket&&)=delete;
  //!@}

  //! 分组
  //! 父类 Socket 的部分方法在这里不适用，删掉

  //!@{
  void bind(const Address& address)=delete;
  Address local_address() const=delete;
  void set_reuseaddr()=delete;
  //!@}

  // 从底层数据报适配器返回对端地址
  const Address& peer_address() const {return _datagram_adapter.config().destination;}

protected:
  //! 底层数据报 socket 适配器（如 UDP 或 IP）
  AdaptT _datagram_adapter;

private:
  //! 主线程与 TCP 线程间的流 socket
  LocalStreamSocket _thread_data;

  //! 初始化 TCPPeer 和事件循环
  void _initialize_TCP(const TCPConfig& config);

  //! TCP 状态机
  std::optional<TCPPeer> _tcp {};

  //! 处理所有事件的事件循环（新数据报、新出站字节、新入站字节）
  EventLoop _eventloop {};

  //! 条件为真时处理事件
  void _tcp_loop(const std::function<bool()>& condition);

  //! TCPPeer 线程主循环
  void _tcp_main();

  //! TCPPeer 线程句柄，析构时 join()
  std::thread _tcp_thread {};

  //! 用 socketpair 构造本地流 socket 并初始化事件循环
  TCPUserSocket(std::pair<FileDescriptor, FileDescriptor> data_socket_pair, AdaptT&& datagram_interface);

  std::atomic_bool _abort {false}; //!< 主线程强制 TCPPeer 退出的标志

  bool _inbound_shutdown {false}; //!< 是否已关闭给主线程的入站数据？

  bool _outbound_shutdown {false}; //!< 主线程是否已关闭出站数据？

  bool _fully_acked {false}; //!< 出站数据是否已被对端全部确认？
};

using TCPOverIPv4UserSocket=TCPUserSocket<TCPOverIPv4OverTunFdAdapter>;
using LossyTCPOverIPv4UserSocket=TCPUserSocket<LossyFdAdapter<TCPOverIPv4OverTunFdAdapter>>;

//! TCPUserSocket
//! 该类涉及两个线程同时运行
//!
//! 一个是“owner”前台线程，用法类似普通 TCPSocket：
//! 连接或监听、读写可靠数据流等。只有 owner 线程
//! 调用该类的 public 方法

//!
//! 另一个是“TCPPeer”线程，负责内核通常做的后台工作：
//! 读取解析线缆上的数据报、过滤无关连接等

//!
//! 与 TCPSocket 接口的主要区别：
//!
//! - 只能接受一个连接
//! - listen_and_accept() 阻塞，兼具 [listen(2)] 和
//!   [accept(2)] 的作用
//! - 连接未关时析构会立刻发 RST 终止连接
//!   （调用 `wait_until_closed` 可避免）

//! 让 TCPOverIPv4UserSocket 更像内核 TCPSocket 的辅助类
class TunTCPSocket : public TCPOverIPv4UserSocket
{
public:
  TunTCPSocket() : TCPOverIPv4UserSocket(TCPOverIPv4OverTunFdAdapter { TunFD {"tun144"} }) {}
  void connect(const Address& address)
  {
    TCPConfig tcp_config;
    tcp_config.rt_timeout=100;

    FdAdapterConfig multiplexer_config;
    multiplexer_config.source
     ={"169.254.144.2", std::to_string(static_cast<uint16_t>(std::random_device()()))};
    multiplexer_config.destination=address;

    TCPOverIPv4UserSocket::connect(tcp_config, multiplexer_config);
  }
};
