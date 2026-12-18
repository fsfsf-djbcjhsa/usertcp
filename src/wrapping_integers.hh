// 32 位序号与 64 位绝对序号的回绕转换接口
#pragma once

#include <cstdint>

/*
 * Wrap32 类型表示一个 32 位无符号整数，它：
 *    - 从任意的"零点"（初始值）起算，并且
 *    - 计到 2^32 - 1 后回绕到 0
 */
class Wrap32
{
public:
  explicit Wrap32(uint32_t raw_value) : raw_value_(raw_value) {}

  /* 给定abs和ISN，构造一个 seqno */
static Wrap32 wrap(uint64_t n, Wrap32 zero_point);  // 零点ISN，n为绝对序号

  /* 给定cp和ISN,seqno，构造一个 absolute */
uint64_t unwrap(Wrap32 zero_point, uint64_t checkpoint) const;

  Wrap32 operator+(uint32_t n) const { return Wrap32 {raw_value_+n}; }
  bool operator==(const Wrap32& other) const {return raw_value_==other.raw_value_;}

protected:
  uint32_t raw_value_ {};  // 32 位序号值
};
