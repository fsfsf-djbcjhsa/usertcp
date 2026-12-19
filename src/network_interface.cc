// 网络接口：ARP 表、待发队列和以太网帧收发
#include <unordered_map>

#include "arp_message.hh"
#include "debug.hh"
#include "ethernet_frame.hh"
#include "exception.hh"
#include "helpers.hh"
#include "network_interface.hh"

using namespace std;

namespace {
constexpr size_t MAX_PENDING_PER_IP=256;  // 单 IP 待发队列上限，ARP 应答持续丢失时兜底
constexpr uint64_t PENDING_TTL_MS=5000;  // 待发数据报最长等待时间
}

//! \param[in] ethernet_address 接口的以太网地址（ARP 术语中的"硬件"地址）
//! \param[in] ip_address 接口的 IP 地址（ARP 术语中的"协议"地址）
NetworkInterface::NetworkInterface(string_view name,
                                    shared_ptr<OutputPort> port,
                                    const EthernetAddress& ethernet_address,
                                    const Address& ip_address)
  : name_(name)
  , port_(notnull("OutputPort", move(port)))
  , ethernet_address_(ethernet_address)
  , ip_address_(ip_address)
{
  // ARP 请求和回复都会学习映射，并在 recv_frame 中放行 pending 队列
}

//! \param[in] dgram 待发送的 IPv4 数据报
//! \param[in] next_hop 下一跳接口的 IP 地址（通常是路由器或默认网关；
//! 若目的地与本机同处一个网络，也可能是另一台主机）
//! 注：用 Address::ipv4_numeric() 方法可把 Address 类型转成 uint32_t（原始 32 位 IP 地址）
void NetworkInterface::send_datagram(const InternetDatagram& dgram, const Address& next_hop)
{
  uint32_t ip_=next_hop.ipv4_numeric();
  const auto mt=mac_time.find(ip_);
  if(mt!=mac_time.end() and s_time-mt->second>=30000){arr.erase(ip_);mac_time.erase(mt);}

  if(arr.count(ip_)){
    EthernetFrame frame;
    frame.header.type=EthernetHeader::TYPE_IPv4;
    frame.header.src =ethernet_address_;
    frame.header.dst =arr[ip_];
    frame.payload    =serialize(dgram);
    transmit(move(frame));return;
  }

  auto& q=pending[ip_];
  while(!q.empty() and s_time-q.front().first>=PENDING_TTL_MS){q.pop_front();}
  while(q.size()>=MAX_PENDING_PER_IP){q.pop_front();}
  q.push_back({s_time,dgram});

  if(!t.count(ip_)||s_time-t[ip_]>= 5000){
    t[ip_]=s_time;

    ARPMessage arp_;
    arp_.opcode=ARPMessage::OPCODE_REQUEST;
    arp_.sender_ip_address=ip_address_.ipv4_numeric();
    arp_.target_ip_address=ip_;
    arp_.sender_ethernet_address=ethernet_address_;

    EthernetFrame frame;
    frame.header.type=EthernetHeader::TYPE_ARP;
    frame.header.src =ethernet_address_;
    frame.header.dst =ETHERNET_BROADCAST;
    frame.payload    =serialize(arp_);
    transmit(move(frame));
    return;
  }
  return;
}

//! \param[in] frame 到达的以太网帧
void NetworkInterface::recv_frame(EthernetFrame frame)
{
  if(frame.header.dst!=ethernet_address_&&frame.header.dst!=ETHERNET_BROADCAST){return;}  // 发错人了

  if(frame.header.type==EthernetHeader::TYPE_IPv4){

    InternetDatagram dgram;
    if(parse(dgram,move(frame.payload))){
      datagrams_received_.push(dgram);
    }
  }

  if(frame.header.type==EthernetHeader::TYPE_ARP){
    ARPMessage ARP_;
    if(!parse(ARP_,move(frame.payload))){return;}
    arr[ARP_.sender_ip_address]=ARP_.sender_ethernet_address;
    mac_time[ARP_.sender_ip_address]=s_time;

    {
      EthernetFrame out_;
      out_.header.type=EthernetHeader::TYPE_IPv4;
      out_.header.src =ethernet_address_;
      out_.header.dst =ARP_.sender_ethernet_address;
      const auto pit=pending.find(ARP_.sender_ip_address);
      if(pit!=pending.end()){
        for(auto&[end_time,dgram]:pit->second){
          if(s_time-end_time>=PENDING_TTL_MS){continue;}
          out_.payload=serialize(dgram);
          transmit(move(out_));
        }
        pending.erase(pit);
      }
    }

    if(ARP_.opcode==ARPMessage::OPCODE_REPLY){return;}

    if(ARP_.opcode==ARPMessage::OPCODE_REQUEST){
      if(ARP_.target_ip_address!=ip_address_.ipv4_numeric()){return;}

      ARPMessage arp_;
      arp_.opcode=ARPMessage::OPCODE_REPLY;
      arp_.sender_ethernet_address=ethernet_address_;
      arp_.sender_ip_address=ip_address_.ipv4_numeric();
      arp_.target_ethernet_address=ARP_.sender_ethernet_address;
      arp_.target_ip_address=ARP_.sender_ip_address;

      EthernetFrame reply_;
      reply_.header.type=EthernetHeader::TYPE_ARP;
      reply_.header.src=ethernet_address_;
      reply_.header.dst=ARP_.sender_ethernet_address;
      reply_.payload=serialize(arp_);
      transmit(move(reply_));
      return;
    }
  }
}

//! \param[in] ms_since_last_tick 自上次调用本方法以来经过的毫秒数
void NetworkInterface::tick(const size_t ms_since_last_tick)
{
  s_time+=ms_since_last_tick;
}
