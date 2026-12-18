// 路由器：最长前缀查表并转发 IPv4 报文
#include "router.hh"
#include "debug.hh"

#include <iostream>

using namespace std;

// route_prefix：用于匹配数据报目的地址的“最多 32 位”IPv4 地址前缀
// prefix_length：若要套用本条路由，route_prefix 的最高多少位（最高有效位）
//    需要与数据报目的地址的对应位相匹配？
// next_hop：下一跳的 IP 地址。若为空，表示目标网络直接连在本路由器上
//    （此时下一跳地址就是该数据报的最终目的地址）
// interface_num：数据报应从哪个接口发出
void Router::add_route(const uint32_t route_prefix,
                        const uint8_t prefix_length,
                        const optional<Address> next_hop,
                        const size_t interface_num)
{
  Route rou {route_prefix, prefix_length, next_hop, interface_num};
  arr.push_back(rou);
}

// 遍历所有接口，把每个收到的数据报转发到正确的出接口
void Router::route()
{
  for(auto& p:interfaces_){
    std::queue<InternetDatagram>& q=p->datagrams_received();
    while(!q.empty()){
      InternetDatagram a=q.front();
      q.pop();
      if(a.header.ttl<=1){
        continue;
      }
      uint8_t m=0;
      bool found=false;
      Address hop_{std::string{"0.0.0.0"}};
      size_t num=0;
      for(auto& r:arr){  // LPM：命中且前缀更长才换
        const bool match=r.prefix_length==0
        ||(a.header.dst>>(32-r.prefix_length))==(r.route_prefix>>(32-r.prefix_length));
        if(match&&(!found||r.prefix_length>m)){
          m=r.prefix_length;
          found=true;
          num=r.interface_num;
          hop_=r.next_hop.has_value()?*r.next_hop:Address::from_ipv4_numeric(a.header.dst);
        }
      }
      if(!found){  // 无匹配路由，丢弃
        continue;
      }
      --a.header.ttl;
      a.header.compute_checksum();
      interface(num)->send_datagram(a,hop_);
    }
  }
}
