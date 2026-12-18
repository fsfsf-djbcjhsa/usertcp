// tun 设备适配的 TCP/IPv4 收发实现
#include "tcp_over_ip.hh"
#include "helpers.hh"
#include <cstdio>
#include "ipv4_datagram.hh"
#include "ipv4_header.hh"

#include <arpa/inet.h>
#include <unistd.h>
#include <utility>

using namespace std;

//! 从 IPv4 载荷解析 TCP 段并检查是否属于当前连接；监听时收到 SYN 就记录对端地址和端口。无效或无关时返回空
optional<TCPMessage> TCPOverIPv4Adapter::unwrap_tcp_in_ip(InternetDatagram ip_dgram)
{

  // IPv4 数据报是给本机的吗？
  // 可绑 0.0.0.0，并用实际收到的目的地址回复
  if (not listening() and (ip_dgram.header.dst!=config().source.ipv4_numeric())) {
    return {};
  }

  // 来自对端吗？
  if (not listening() and (ip_dgram.header.src!=config().destination.ipv4_numeric())) {
    return {};
  }

  // 载荷是 TCP 段吗？
  if (ip_dgram.header.proto!=IPv4Header::PROTO_TCP) {
    return {};
  }

  // TCP 段能解析吗？
  TCPSegment tcp_seg;
  if (not parse(tcp_seg, move(ip_dgram.payload), ip_dgram.header.pseudo_checksum())) {
    return {};
  }

  // TCP 段是发给本连接的吗？
  if (tcp_seg.udinfo.dst_port!=config().source.port()) {
    return {};
  }

  // 回复时是否用这个源地址/端口为目标，并用原目的地址作为源地址？
  if (listening()) {
    if (tcp_seg.message.sender->SYN and not tcp_seg.message.sender->RST) {
      config_mutable().source=Address { inet_ntoa({htobe32(ip_dgram.header.dst)}), config().source.port() };
      config_mutable().destination
       =Address { inet_ntoa({htobe32(ip_dgram.header.src)}), tcp_seg.udinfo.src_port };
      set_listening(false);
    } else {
      return {};
    }
  }

  // TCP 段来自对端吗？
  if (tcp_seg.udinfo.src_port!=config().destination.port()) {
    return {};
  }

  return move(tcp_seg.message);
}

//! 设置端口并把 TCP 段封装成 IPv4 数据报
InternetDatagram TCPOverIPv4Adapter::wrap_tcp_in_ip(const TCPMessage& msg)
{
  const size_t payload_size=msg.sender->payload_size();
  TCPSegment seg { .message={msg.sender.borrow(), msg.receiver.borrow()} };

  // 设置 TCP 端口
  seg.udinfo.src_port=config().source.port();
  seg.udinfo.dst_port=config().destination.port();

  // 创建 IP 数据报并填地址和长度
  InternetDatagram ip_dgram;
  ip_dgram.header.src=config().source.ipv4_numeric();
  ip_dgram.header.dst=config().destination.ipv4_numeric();
  ip_dgram.header.len=ip_dgram.header.hlen*4+seg.header_length()+payload_size;

  {
  // 填负载并利用 IP 首部计算 TCP 校验和
    seg.compute_checksum(ip_dgram.header.pseudo_checksum());
    ip_dgram.header.compute_checksum();
    ip_dgram.payload=serialize(seg);
  }

  return ip_dgram;
}
