// TCP 段数据结构与编解码接口
#pragma once

#include "parser.hh"
#include "ref.hh"
#include "tcp_receiver_message.hh"
#include "tcp_sender_message.hh"
#include "udinfo.hh"

// TCP 报文（省略复用信息和校验和）
struct TCPMessage
{
  Ref<TCPSenderMessage> sender {};  // 发送方向报文
  Ref<TCPReceiverMessage> receiver {};  // 接收方向报文
};

// 完整 TCP 段（STD 7 / RFC 9293）：TCP 报文 + TCP 首部里的类 UDP 信息
struct TCPSegment
{
  TCPMessage message {};
  UserDatagramInfo udinfo {};  // 传输层元信息

  // 解析 TCP 首部、选项和负载
void parse(Parser& parser, uint32_t datagram_layer_pseudo_checksum);
  // 序列化 TCP 段
void serialize(Serializer& serializer) const;

  // 返回 TCP 首部长度
size_t header_length() const;

  // 计算 TCP 校验和
void compute_checksum(uint32_t datagram_layer_pseudo_checksum);

  static inline bool skip_checksum_ {};  // 校验和检查开关

  static constexpr uint8_t HEADER_LENGTH=20;  // TCP 首部长度（不含选项）

  // 返回可读的调试摘要
std::string to_string() const;
};
