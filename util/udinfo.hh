#pragma once

#include <cstdint>

// 表示“用户数据报”信息的小结构体（UDP 或 TCP 首部里类似 UDP 的部分）

struct UserDatagramInfo
{
  uint16_t src_port;
  uint16_t dst_port;
  uint16_t cksum;
};
