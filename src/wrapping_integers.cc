// 32 位序号与 64 位绝对序号的回绕转换
#include "wrapping_integers.hh"
#include "debug.hh"

using namespace std;

// 把绝对序号包装为 32 位线格式
Wrap32 Wrap32::wrap(uint64_t n, Wrap32 zero_point)
{
  return Wrap32 {zero_point+static_cast<uint32_t>(n)};
}

// 结合检查点解回 64 位绝对序号
uint64_t Wrap32::unwrap(Wrap32 zero_point, uint64_t checkpoint) const
{
  uint64_t offset=raw_value_-zero_point.raw_value_;
  uint64_t align=checkpoint&~((1ULL<<32)-1);
  uint64_t base=align+offset;

  if (base>checkpoint) {
    if (base-checkpoint>(1ULL<<31)) {
      return (base>=(1ULL<<32)) ? base-(1ULL<<32) : base;
    } else {
      return base;
    }
  } else {
    if (checkpoint-base>(1ULL<<31)) {
      uint64_t up=base+(1ULL<<32);
      return (up>base) ? up : base;
    } else {
      return base;
    }
  }
}
