// 网络接口接口与状态
#pragma once

#include "address.hh"
#include "ethernet_frame.hh"
#include "ipv4_datagram.hh"

#include <memory>
#include <queue>
#include <unordered_map>

// "网络接口"：连接 IP（网络层）与以太网（链路层）的桥梁
// 本模块是 TCP/IP 协议栈的最底层（连接 IP 与更底层的网络协议，
// 如以太网）。同一个模块也在路由器中反复使用：路由器一般有多个
// 网络接口，其职责就是在这些接口之间路由 IP 数据报
// 网络接口把数据报（来自"上层客户"，如 TCP/IP 栈或路由器）翻译成
// 以太网帧。为了填帧的以太网目的地址，它要查询每个数据报下一跳 IP
// 对应的以太网地址——通过 [ARP](\ref rfc::rfc826) 发起查询
// 反方向上，网络接口接收以太网帧，判断是否发给自己，再按帧类型
// 处理载荷：IPv4 数据报则向上层上交；ARP 请求/回复则进行学习或应答
class NetworkInterface
{
public:

  // 物理输出端口的抽象：NetworkInterface 通过它发送以太网帧
  class OutputPort
  {
  public:
    virtual void transmit(const NetworkInterface& sender, EthernetFrame&& frame)=0;
    virtual ~OutputPort()=default;
  };

  // 用给定的以太网（网络接入层）地址和 IP（网络层）地址构造网络接口
  NetworkInterface(std::string_view name,
                    std::shared_ptr<OutputPort> port,
                    const EthernetAddress& ethernet_address,
                    const Address& ip_address);

  // 发送一个 IP 数据报：封装进以太网帧（前提是已知道目的以太网地址）
  // 需要用 [ARP](\ref rfc::rfc826) 查询每个数据报下一跳 IP 的以太网地址
  // 发送通过调用 `transmit()`（成员辅助函数）完成
void send_datagram(const InternetDatagram& dgram, const Address& next_hop);

  // 接收一个以太网帧并做出恰当响应
  // 帧类型为 IPv4：把数据报放入 datagrams_received 队列
  // 帧类型为 ARP 请求：从 "sender" 字段学习映射，并发送 ARP 回复
  // 帧类型为 ARP 回复：从 "sender" 字段学习映射
void recv_frame(EthernetFrame frame);

  // 周期性调用，表示时间流逝
void tick(size_t ms_since_last_tick);

  // 访问器
  const std::string& name() const {return name_;}
  const OutputPort& output() const {return *port_;}
  OutputPort& output() {return *port_;}
  std::queue<InternetDatagram>& datagrams_received() {return datagrams_received_;}  // 给出数据报

private:

  // 接口的人类可读名称
  std::string name_;  // 接口名

  // 物理输出端口（+ 借助它发送以太网帧的辅助函数 transmit）
  std::shared_ptr<OutputPort> port_;  // 底层发送端口
  void transmit(EthernetFrame&& frame) const
  {

    for (auto& r : frame.payload) {
      if (r.is_borrowed()) {
        Ref<std::string> owned {r};
        r=std::move(owned);
      }
    }
    port_->transmit(*this, std::move(frame));
  }

  // 接口的以太网地址（又称硬件地址、网络接入层或链路层地址）
  EthernetAddress ethernet_address_;  // 本机 MAC 地址

  // 接口的 IP 地址（又称网络层地址）
  Address ip_address_;  // 本机 IP 地址

  // 已接收的数据报
  std::queue<InternetDatagram> datagrams_received_ {};  // 收到的数据报队列

  std::unordered_map<uint32_t,std::array<uint8_t,6>> arr={};  // IP 到 MAC
  std::unordered_map<uint32_t,uint64_t> t={};  // ip+发送时间(用于ARC查询) 5s
  uint64_t s_time=0;  // 累计的时间，从0开始
  std::unordered_map<uint32_t,std::deque<std::pair<uint64_t,InternetDatagram>>> pending {};  // ip+数据
  std::unordered_map<uint32_t,uint32_t> mac_time {};  // ip过期时间 30s
};
