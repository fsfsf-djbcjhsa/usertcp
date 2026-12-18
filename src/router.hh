// 路由器接口与转发表
#pragma once

#include "exception.hh"
#include "network_interface.hh"

#include <optional>

// \brief 一个拥有多个网络接口、并在这些接口之间执行
// 最长前缀匹配转发的路由器
class Router
{
public:

  // 向路由器添加一个接口
  // \param[in] interface 一个已构造好的网络接口
  // \returns 该接口添加后的下标
size_t add_interface(std::shared_ptr<NetworkInterface> interface)
  {
    interfaces_.push_back(notnull("add_interface", std::move(interface)));
    return interfaces_.size()-1;
  }

  // 按下标访问接口
std::shared_ptr<NetworkInterface> interface(const size_t N) {return interfaces_.at(N);}

  // 添加一条路由（转发规则）
void add_route(uint32_t route_prefix,
                  uint8_t prefix_length,
                  std::optional<Address> next_hop,
                  size_t interface_num);

  // 在各接口之间转发数据报
void route();

private:

  // 路由器所拥有的网络接口集合
  std::vector<std::shared_ptr<NetworkInterface>> interfaces_ {};  // 路由器接口列表
  struct Route{
    uint32_t route_prefix;  // 路由前缀
    uint8_t prefix_length;  // 前缀长度
    std::optional<Address> next_hop;  // 下一跳地址
    size_t interface_num;  // 出接口编号
  };
  std::vector<Route>arr={};  // 路由表
};
