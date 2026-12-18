#pragma once

#include "lossy_fd_adapter.hh"
#include "tcp_over_ip.hh"
#include "tcp_segment.hh"
#include "tun.hh"

#include <optional>
#include <utility>

template<class T>
concept TCPDatagramAdapter=requires(T a, TCPMessage seg) {
  {a.write(seg)}->std::same_as<void>;

  {a.read()}->std::same_as<std::optional<TCPMessage>>;
};

//! 读写 TUN 设备 IPv4 数据报的 FD 适配器
class TCPOverIPv4OverTunFdAdapter : public TCPOverIPv4Adapter
{
private:
  TunFD _tun;

public:
  //! 从 TunFD 构造
  explicit TCPOverIPv4OverTunFdAdapter(TunFD&& tun) : _tun(std::move(tun)) {}

  //! 读取并解析当前连接的 TCP 段（封装在 IPv4 数据报里）
  std::optional<TCPMessage> read();

  //! 把 TCP 段封装成 IPv4 数据报并写入 TUN
  void write(const TCPMessage& seg);

  //! 访问底层 TUN 设备
  explicit operator TunFD&() {return _tun;}

  //! 访问底层 TUN 设备
  explicit operator const TunFD&() const {return _tun;}

  //! 访问底层 fd
  FileDescriptor& fd() {return _tun;}
};

static_assert(TCPDatagramAdapter<TCPOverIPv4OverTunFdAdapter>);
static_assert(TCPDatagramAdapter<LossyFdAdapter<TCPOverIPv4OverTunFdAdapter>>);
