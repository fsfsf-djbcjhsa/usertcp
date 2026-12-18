// TCP 接收端接口与状态
#pragma once
#include <map>
#include <optional>
#include <string_view>

#include "reassembler.hh"
#include "tcp_receiver_message.hh"
#include "tcp_sender_message.hh"

class TCPReceiver
{
public:

  // 用给定的 Reassembler 构造
  explicit TCPReceiver(Reassembler&& reassembler) : reassembler_(std::move(reassembler)){}

  uint8_t window_shift=0;  // 窗口缩放位数

  /*
   * TCPReceiver 接收对端 TCPSender 发来的 TCPSenderMessage，
   * 把其中的 payload 按正确的流下标插入 Reassembler
   */
void receive(TCPSenderMessage message);

  // 按原始序号接收报文，返回是否成功
bool receive_raw(Wrap32 seqno, bool SYN, bool FIN, bool RST, std::string_view payload);

  bool skip_payload_ {};  // 跳过负载解析/实验开关

  bool wire_sack_ {};  // 线格式启用 SACK

  // TCPReceiver 向对端的 TCPSender 发送 TCPReceiverMessages
TCPReceiverMessage send() const;

  // 访问输出（只有 Reader 对非 const 方式可访问）
  const Reassembler& reassembler() const {return reassembler_;}
  Reader& reader(){return reassembler_.reader();}
  const Reader& reader() const {return reassembler_.reader();}
  const Writer& writer() const {return reassembler_.writer();}

private:
  Reassembler reassembler_;  // 字节重组器
  std::optional<Wrap32> isn_={};  // 初始序号

  std::map<uint64_t, uint64_t> sack_ {};  // 待回报乱序区间
};
