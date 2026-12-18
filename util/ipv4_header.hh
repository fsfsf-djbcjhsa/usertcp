#pragma once

#include "parser.hh"

#include <cstddef>
#include <cstdint>
#include <string>

// IPv4 数据报首部（不支持 IP 选项）
struct IPv4Header
{
  static constexpr uint8_t LENGTH=20;       // IPv4 首部长度（不含选项）
  static constexpr uint8_t DEFAULT_TTL=128; // 默认 TTL
  static constexpr uint8_t PROTO_TCP=6;     // TCP 协议号

  static constexpr uint64_t serialized_length() {return LENGTH;}

  /*
  *  0                   1                   2                   3
  *  0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  * | 版本 | IHL | 服务类型 | 总长度 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  *| 标识 | 标志 | 片偏移 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  *| TTL | 协议 | 首部校验和 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  *| 源地址 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  *| 目的地址 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
  *| 选项 | 填充 |
  * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
   */

  // IPv4 首部字段
  uint8_t ver=4;           // 版本
  uint8_t hlen=LENGTH/4; // 首部长度（4 字节为单位）
  uint8_t tos=0;           // 服务类型
  uint16_t len=0;          // 数据报总长度
  uint16_t id=0;           // 标识
  bool df=true;            // 不分片标志
  bool mf=false;           // 还有分片标志
  uint16_t offset=0;       // 片偏移
  uint8_t ttl=DEFAULT_TTL; // 生存时间
  uint8_t proto=PROTO_TCP; // 协议
  uint16_t cksum=0;        // 校验和
  uint32_t src=0;          // 源地址
  uint32_t dst=0;          // 目的地址

  // 负载长度
  uint16_t payload_length() const;

  // 伪首部对 TCP 校验和的贡献
  uint32_t pseudo_checksum() const;

  // 计算校验和
  void compute_checksum();

  // 返回可读的首部摘要
  std::string to_string() const;

  void parse(Parser& parser);
  void serialize(Serializer& serializer) const;
};
