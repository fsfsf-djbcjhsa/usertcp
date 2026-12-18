#pragma once

#include "ethernet_header.hh"
#include "ipv4_header.hh"
#include "parser.hh"

// [ARP](\ref rfc::rfc826) 报文
struct ARPMessage
{
  static constexpr size_t LENGTH=28;         // ARP 报文长度（字节）
  static constexpr uint16_t TYPE_ETHERNET=1; // 链路层为以太网/Wi-Fi 时对应的 ARP 类型
  static constexpr uint16_t OPCODE_REQUEST=1;
  static constexpr uint16_t OPCODE_REPLY=2;

  uint16_t hardware_type=TYPE_ETHERNET;             // 链路层协议类型（通常是以太网/Wi-Fi）
  uint16_t protocol_type=EthernetHeader::TYPE_IPv4; // 网络层协议类型（通常是 IPv4）
  uint8_t hardware_address_size=sizeof(EthernetHeader::src);
  uint8_t protocol_address_size=sizeof(IPv4Header::src);
  uint16_t opcode {}; // 请求或回复

  EthernetAddress sender_ethernet_address {};
  uint32_t sender_ip_address {};

  EthernetAddress target_ethernet_address {};
  uint32_t target_ip_address {};

  // 返回 ARP 报文的人类可读字符串
  std::string to_string() const;

  // 该 ARP 报文的字段组合是否被解析器支持？
  bool supported() const;

  void parse(Parser& parser);//字节流-》结构体，拆箱
  void serialize(Serializer& serializer) const;//结构体-》字节流，装箱
};
