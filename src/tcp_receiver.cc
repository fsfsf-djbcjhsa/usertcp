// TCP 接收端
#include "tcp_receiver.hh"

#include "debug.hh"

using namespace std;

// 接收发送端报文并推进重组窗口
void TCPReceiver::receive(TCPSenderMessage message)  //abs
{
  if(message.RST){reader().set_error();return;}
  if(message.SYN){
    // 已建立连接后只接受同序号的重复 SYN，不接受新序号重置接收基准
    if(isn_.has_value() and *isn_!=message.seqno){return;}
    isn_=message.seqno;
  }
  if(!isn_.has_value()){return;}

  const uint64_t pushed=reassembler_.writer().bytes_pushed();
  const uint64_t room=reassembler_.writer().available_capacity();
  const uint64_t abs_index =
    (message.seqno+(message.SYN ? 1 : 0)).unwrap(*isn_, pushed+1)-1;  // abs转换成index，着重排除里边存在开始符号的情况
  const uint64_t win_end=pushed+room;
  if(abs_index>win_end){return;}  // 起点落在窗口外的段直接丢弃，与 receive_raw 口径一致
  std::string_view payload=message.payload_view();
  const uint64_t avail=win_end>abs_index ? win_end-abs_index : 0;
  const bool truncated=payload.size()>avail;
  if(truncated){payload=payload.substr(0, static_cast<size_t>(avail));}
  // 段被接收窗口截断时不能携带 FIN：FIN 只对其真实序号位置有效，提前记终点会导致流提前关闭丢数据
  reassembler_.insert(abs_index, payload, message.FIN and not truncated);
  sack_=reassembler_.sack_;
}

// 按原始序号接收报文，返回是否成功
bool TCPReceiver::receive_raw(Wrap32 seqno, bool SYN, bool FIN, bool RST, std::string_view payload)
{

  if(RST){reader().set_error();return false;}
  if(SYN){
    // 已建立连接后只接受同序号的重复 SYN，不接受新序号重置接收基准
    if(isn_.has_value() and *isn_!=seqno){return false;}
    isn_=seqno;
  }
  if(!isn_.has_value()){return false;}
  const uint64_t pushed=reassembler_.writer().bytes_pushed();
  const uint64_t room=reassembler_.writer().available_capacity();
  const uint64_t abs_index=(seqno+(SYN ? 1 : 0)).unwrap(*isn_, pushed+1)-1;

  if(abs_index>pushed+room){return false;}
  // 段尾超出接收窗口时截断，避免把超出容量的长度交给重组器（skip 分支尤其重要）
  const uint64_t win_end=pushed+room;
  const uint64_t avail=win_end>abs_index ? win_end-abs_index : 0;
  const bool truncated=payload.size()>avail;
  if(truncated){payload=payload.substr(0, static_cast<size_t>(avail));}
  const bool fin_ok=FIN and not truncated;  // 被窗口截断的段不携带 FIN

  if(skip_payload_ and abs_index==pushed){
    reassembler_.skip(payload.size(), fin_ok);
    sack_=reassembler_.sack_;
    return true;
  }

  reassembler_.insert(abs_index, payload, fin_ok);
  sack_=reassembler_.sack_;

  return false;
}

// 生成 ACK 报文并附带 SACK/窗口信息
TCPReceiverMessage TCPReceiver::send() const  // 绝对序号
{
  std::optional<Wrap32> ackno;
  if(isn_.has_value()){

    ackno=Wrap32::wrap(reassembler_.writer().bytes_pushed()+(writer().is_closed() ? 2 : 1), *isn_);  // 下标->绝对序号->seqno
  }
  const uint16_t window_size=(uint16_t)min(writer().available_capacity() >> window_shift, uint64_t {65535});
  const bool RST=writer().has_error();

  std::map<uint64_t, uint64_t> sack_abs;

  for(auto& [lo, hi] : sack_){
    if(hi<=lo){continue;}
    sack_abs[lo+1]=hi+1;
  }

  std::vector<std::pair<uint32_t, uint32_t>> sack_wire;
  if(wire_sack_ && isn_.has_value()){
    for(auto& [lo, hi] : sack_abs){
      const uint32_t lo_raw=static_cast<uint32_t>(Wrap32::wrap(lo, *isn_).unwrap(Wrap32 {0}, 0));
      const uint32_t hi_raw=static_cast<uint32_t>(Wrap32::wrap(hi, *isn_).unwrap(Wrap32 {0}, 0));
      sack_wire.emplace_back(lo_raw, hi_raw);
    }
  }
  TCPReceiverMessage msg;
  msg.ackno=ackno;
  msg.window_size=window_size;
  msg.RST=RST;
  msg.sack_=std::move(sack_abs);
  msg.sack_wire=std::move(sack_wire);
  return msg;
}
