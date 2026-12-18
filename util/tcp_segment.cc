// TCP 段及线格式的编解码与校验和计算
#include "tcp_segment.hh"
#include "checksum.hh"
#include "helpers.hh"
#include "wrapping_integers.hh"

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <vector>

using namespace std;

static_assert(!(TCPSegment::HEADER_LENGTH&0x03));  // 首部长度必须是 4 的倍数

namespace {

// 序列化 MSS、窗口缩放、SACK 等 TCP 选项
vector<uint8_t> build_tcp_options(const TCPMessage& message)
{
  vector<uint8_t> out;
  const auto& r=message.receiver.get();
  if(r.opt_mss_present){
    const uint16_t mss=r.opt_mss ? r.opt_mss : 536;
    out.push_back(2);
    out.push_back(4);
    out.push_back(static_cast<uint8_t>(mss>>8));
    out.push_back(static_cast<uint8_t>(mss&0xff));
  }
  if(r.opt_ws_present){
    out.push_back(3);
    out.push_back(3);
    out.push_back(min<uint8_t>(r.opt_ws, 14));
  }
  if(r.opt_sack_permitted){
    out.push_back(4);
    out.push_back(2);
  }
  if(not r.sack_wire.empty()){
    const size_t room=(40>out.size()+2) ? (40-out.size()-2) : 0;
    const size_t n=min<size_t>(r.sack_wire.size(), min<size_t>(4, room/8));
    if(n>0){
      out.push_back(5);
      out.push_back(static_cast<uint8_t>(2+8*n));
      const auto put32=[&](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v>>24));
        out.push_back(static_cast<uint8_t>((v>>16)&0xff));
        out.push_back(static_cast<uint8_t>((v>>8)&0xff));
        out.push_back(static_cast<uint8_t>(v&0xff));
      };
      for(size_t i=0; i<n; ++i){
        put32(r.sack_wire[i].first);
        put32(r.sack_wire[i].second);
      }
    }
  }
  if(out.size()>40){out.resize(40);}
  while((out.size()%4)!=0 && out.size()<40){out.push_back(0);}
  return out;
}
}

// 解析 TCP 首部、选项和负载
void TCPSegment::parse(Parser& parser, uint32_t datagram_layer_pseudo_checksum)
{

  if (not skip_checksum_) {
  // 检查校验和
    InternetChecksum check {datagram_layer_pseudo_checksum};
    check.add(parser.buffer());
    if (check.value()) {
      parser.set_error();
      return;
    }
  }

  uint32_t raw32 {};
  uint16_t raw16 {};
  uint8_t octet {};

  parser.integer(udinfo.src_port);
  parser.integer(udinfo.dst_port);

  parser.integer(raw32);
  message.sender->seqno=Wrap32 {raw32};

  parser.integer(raw32);
  message.receiver->ackno=Wrap32 {raw32};

  parser.integer(octet);  // 数据偏移（高 4 位）
  const uint8_t data_offset=octet>>4;

  parser.integer(octet);  // 标志位
  if (not(octet&0b0001'0000)) {
    message.receiver->ackno.reset();  // 无 ACK
  }

  message.sender->RST=message.receiver->RST=octet&0b0000'0100;
  message.sender->SYN=octet&0b0000'0010;
  message.sender->FIN=octet&0b0000'0001;

  parser.integer(message.receiver->window_size);
  parser.integer(udinfo.cksum);
  parser.integer(raw16);  // 紧急指针

  // 跳过选项和首部剩余部分
  if (data_offset<(HEADER_LENGTH>>2)) {
    parser.set_error();
    return;
  }
  const size_t opt_len=data_offset*4-HEADER_LENGTH;
  vector<uint8_t> opts;
  opts.reserve(opt_len);
  for(size_t i=0; i<opt_len; ++i){
    uint8_t b {};
    parser.integer(b);
    if(parser.has_error()){return;}
    opts.push_back(b);
  }
  {
    size_t i=0;
    while(i<opts.size()){
      const uint8_t kind=opts[i];
      if(kind==0){break;}
      if(kind==1){++i;continue;}
      if(i+1>=opts.size()){break;}
      const uint8_t len=opts[i+1];
      if(len<2 || i+len>opts.size()){break;}
      if(kind==2 && len==4){
        message.receiver->opt_mss_present=true;
        message.receiver->opt_mss=static_cast<uint16_t>((opts[i+2]<<8)|opts[i+3]);
      } else if(kind==3 && len==3){
        message.receiver->opt_ws_present=true;
        message.receiver->opt_ws=min<uint8_t>(opts[i+2], 14);
      } else if(kind==4 && len==2){
        message.receiver->opt_sack_permitted=true;
      } else if(kind==5 && len>=10 && ((len-2)%8)==0){
        const size_t n=(len-2)/8;
        for(size_t k=0; k<n && k<4; ++k){
          const uint8_t* p=&opts[i+2+k*8];
          const uint32_t lo=(static_cast<uint32_t>(p[0])<<24)|(static_cast<uint32_t>(p[1])<<16)
                            |(static_cast<uint32_t>(p[2])<<8)|p[3];
          const uint32_t hi=(static_cast<uint32_t>(p[4])<<24)|(static_cast<uint32_t>(p[5])<<16)
                            |(static_cast<uint32_t>(p[6])<<8)|p[7];
          message.receiver->sack_wire.emplace_back(lo, hi);
        }
      }
      i+=len;
    }
  }

  parser.concatenate_all_remaining(message.sender->payload);
}

class Wrap32Serializable : public Wrap32
{
public:
  uint32_t raw_value() const {return raw_value_;}
};

// 序列化 TCP 段
void TCPSegment::serialize(Serializer& serializer) const
{
  const vector<uint8_t> opts=build_tcp_options(message);
  const uint8_t data_offset=static_cast<uint8_t>(((HEADER_LENGTH+opts.size())>>2)<<4);
  serializer.integer(udinfo.src_port);
  serializer.integer(udinfo.dst_port);
  serializer.integer(Wrap32Serializable {message.sender->seqno}.raw_value());
  serializer.integer(Wrap32Serializable { message.receiver->ackno.value_or(Wrap32 {0}) }.raw_value());
  serializer.integer(data_offset);
  const bool reset=message.sender->RST or message.receiver->RST;
  const uint8_t flags=(message.receiver->ackno.has_value() ? 0b0001'0000U : 0)|(reset ? 0b0000'0100U : 0)
                       |(message.sender->SYN ? 0b0000'0010U : 0)|(message.sender->FIN ? 0b0000'0001U : 0);
  serializer.integer(flags);
  serializer.integer(message.receiver->window_size);
  serializer.integer(udinfo.cksum);
  serializer.integer(uint16_t {0});  // 紧急指针
  for(const uint8_t b : opts){serializer.integer(b);}

  if (message.sender->ext_payload.empty()) {
    serializer.buffer(borrow(message.sender->payload));
  } else {
    serializer.buffer(std::string(message.sender->ext_payload));
  }
}

// 返回 TCP 首部长度
size_t TCPSegment::header_length() const
{
  return HEADER_LENGTH+build_tcp_options(message).size();
}

// 计算 TCP 校验和
void TCPSegment::compute_checksum(uint32_t datagram_layer_pseudo_checksum)
{
  udinfo.cksum=0;
  if (skip_checksum_) {
    return;
  }
  Serializer s;
  serialize(s);

  InternetChecksum check {datagram_layer_pseudo_checksum};
  check.add(s.finish());
  udinfo.cksum=check.value();
}

// 返回调试字符串
string TCPSegment::to_string() const
{
  stringstream ss {};
  ss<<"TCP";
  ss<<" seqno="<<Wrap32Serializable {message.sender->seqno}.raw_value();
  if (message.sender->SYN) {
    ss<<" +SYN";
  }
  if (message.sender->payload_size()) {
    ss<<" payload=\""<<pretty_print(std::string(message.sender->payload_view()))<<"\"";
  }
  if (message.sender->FIN) {
    ss<<" +FIN";
  }
  if (message.sender->RST or message.receiver->RST) {
    ss<<" +RST";
  }
  auto ackno=message.receiver->ackno;
  if (ackno.has_value()) {
    ss<<" ACK<"<<Wrap32Serializable {*ackno}.raw_value()<<">";
  }
  ss<<" winsize="<<message.receiver->window_size;
  ss<<" src="<<udinfo.src_port<<" dst="<<udinfo.dst_port;
  return ss.str();
}
