// tun 设备适配的 TCP/IPv4 接口
#pragma once

#include "fd_adapter.hh"
#include "ipv4_datagram.hh"
#include "tcp_segment.hh"

#include <optional>

//! TCP 段与序列化 IPv4 数据报互转
class TCPOverIPv4Adapter : public FdAdapterBase
{
public:
  // 从 IPv4 数据报解出 TCP 报文
std::optional<TCPMessage> unwrap_tcp_in_ip(InternetDatagram ip_dgram);

  // 把 TCP 报文封装为 IPv4 数据报
InternetDatagram wrap_tcp_in_ip(const TCPMessage& msg);
};
