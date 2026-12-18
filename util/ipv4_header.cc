#include "ipv4_header.hh"
#include "checksum.hh"

#include <arpa/inet.h>
#include <sstream>

using namespace std;

// 从字节串解析
void IPv4Header::parse(Parser& parser)
{
  uint8_t first_byte {};
  parser.integer(first_byte);
  ver=first_byte>>4;    // 版本
  hlen=first_byte&0x0f; // 首部长度
  parser.integer(tos);    // 服务类型
  parser.integer(len);
  parser.integer(id);

  uint16_t fo_val {};
  parser.integer(fo_val);
  df=static_cast<bool>(fo_val&0x4000); // 不分片
  mf=static_cast<bool>(fo_val&0x2000); // 还有分片
  offset=fo_val&0x1fff;                  // 片偏移

  parser.integer(ttl);
  parser.integer(proto);
  parser.integer(cksum);
  parser.integer(src);
  parser.integer(dst);

  if (ver!=4) {
    parser.set_error();
  }

  if (hlen<5) {
    parser.set_error();
  }

  if (parser.has_error()) {
    return;
  }

  parser.remove_prefix(static_cast<uint64_t>(hlen)*4-IPv4Header::LENGTH);

  // 检查校验和
  const uint16_t given_cksum=cksum;
  compute_checksum();
  if (cksum!=given_cksum) {
    parser.set_error();
  }
}

// 序列化 IPv4Header（不重算校验和）
void IPv4Header::serialize(Serializer& serializer) const
{
  // 一致性检查
  if (ver!=4) {
    throw runtime_error("wrong IP version");
  }

  const uint8_t first_byte=(static_cast<uint32_t>(ver)<<4)|(hlen&0xfU);
  serializer.integer(first_byte); // 版本和首部长度
  serializer.integer(tos);
  serializer.integer(len);
  serializer.integer(id);

  const uint16_t fo_val=(df ? 0x4000U : 0)|(mf ? 0x2000U : 0)|(offset&0x1fffU);
  serializer.integer(fo_val);

  serializer.integer(ttl);
  serializer.integer(proto);

  serializer.integer(cksum);

  serializer.integer(src);
  serializer.integer(dst);
}

uint16_t IPv4Header::payload_length() const
{
  return len-4*hlen;
}

//! 计算封装 TCP 段的校验和时需要这个值
//! 伪首部格式：
//!   0      7 8     15 16    23 24    31
//!  +--------+--------+--------+--------+
//!  源地址
//!  +--------+--------+--------+--------+
//!  目的地址
//!  +--------+--------+--------+--------+
//!  0 | 协议 | 负载长度
//!  +--------+--------+--------+--------+
//! ~~~
uint32_t IPv4Header::pseudo_checksum() const
{
  uint32_t pcksum=(src>>16)+static_cast<uint16_t>(src); // 源地址
  pcksum+=(dst>>16)+static_cast<uint16_t>(dst);
  pcksum+=proto;            // 协议
  pcksum+=payload_length(); // 负载长度
  return pcksum;
}

void IPv4Header::compute_checksum()
{
  cksum=0;
  Serializer s;
  serialize(s);

  // 只对首部计算校验和
  InternetChecksum check;
  check.add(s.finish());
  cksum=check.value();
}

string IPv4Header::to_string() const
{
  stringstream ss {};
  ss<<hex<<boolalpha<<"IPv"<<+ver<<" len="<<dec<<+len<<" proto="<<+proto
    <<" ttl="+::to_string(ttl)<<" src="<<inet_ntoa({htobe32(src)})
    <<" dst="<<inet_ntoa({htobe32(dst)});
  return ss.str();
}
