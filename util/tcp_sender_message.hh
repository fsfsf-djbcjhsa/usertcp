#pragma once

#include "wrapping_integers.hh"

#include <string>
#include <string_view>

/*
*TCPSenderMessage 结构体包含 TCP 发送端发给接收端的信息
 *
*它包含五个字段：
 *
*1) 段起点的序号（seqno）。若 SYN 置位，这是 SYN 旗标本身的
*   序号；否则是 payload 第一个字节的序号
 *
*2) SYN 旗标。置位表示本段是字节流的开头，seqno 字段即为
*   初始序号（ISN）——也就是零点
 *
*3) payload：字节流的一个子串（可能为空）
 *
*4) FIN 旗标。置位表示 payload 是字节流的结尾
 *
*5) RST（重置）旗标。置位表示流已发生错误，连接应当中止
 */

struct TCPSenderMessage
{
  Wrap32 seqno {0};

  bool SYN {};
  std::string payload {};
  // 非拥有视图：payload 指向常驻只读内存（如 mmap 的文件）时用它，
  // 免掉整段拷贝。空视图表示走 owning 的 payload
  std::string_view ext_payload {};
  bool FIN {};

  bool RST {};

  std::string_view payload_view() const {return ext_payload.empty() ? std::string_view(payload) : ext_payload;}
  size_t payload_size() const {return ext_payload.empty() ? payload.size() : ext_payload.size();}

  // 本段占用多少个序号？
  size_t sequence_length() const {return SYN+payload_size()+FIN;}
};
