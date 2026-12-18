#pragma once

#include "wrapping_integers.hh"

#include <cstdint>
#include <optional>
#include <map>
#include <utility>
#include <vector>

/*
*TCPReceiverMessage 结构体包含接收端发回给发送端的信息
 *
*它包含三个字段：
 *
*1) 确认号（ackno）：TCP 接收端"下一个需要"的序号
*   这是一个 optional 字段：接收端尚未收到初始序号（ISN）时为空
 *
*2) 窗口大小（window_size）：从 ackno（若存在）起，接收端还感兴趣的
*   序号数量。最大值为 65,535（<cstdint> 头文件中的 UINT16_MAX）
 *
*3) RST（重置）旗标。置位表示流已发生错误，连接应当中止
 */

struct TCPReceiverMessage
{
  std::optional<Wrap32> ackno {};// 绝对序号
  uint16_t window_size {};
  bool RST {};
  std::map<uint64_t, uint64_t> sack_ {}; // SACK 选项：已确认的段的 abs 序号区间集合（左闭右开）

  // ---- 真实 TCP 线格式选项（仅 TCPPeer 的线路径使用；直通/共享内存路径保持默认空） ----
  bool opt_mss_present {};
  uint16_t opt_mss {};
  bool opt_ws_present {};
  uint8_t opt_ws {};
  bool opt_sack_permitted {};
  // 收到的 SACK 块：线上 32 位序号原样保存，进 TCPPeer 时再按发送进度解回绕
  std::vector<std::pair<uint32_t, uint32_t>> sack_wire {};
};
