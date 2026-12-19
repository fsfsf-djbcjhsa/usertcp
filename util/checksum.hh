#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <ranges>

//! 互联网校验和算法
class InternetChecksum
{
private:
  uint32_t sum_;
  bool parity_ {};

public:
  explicit InternetChecksum(const uint32_t sum=0) : sum_(sum) {}
  void add(std::string_view data)
  {
    // 对齐：奇数偏移时先单独吃一个字节，使后续可按 2 字节一组处理
    if (parity_ and not data.empty()) {
      sum_+=static_cast<uint8_t>(data.front());
      data.remove_prefix(1);
      parity_=false;
    }

    // 性能优化：8 字节块 + 4 条独立累加链（打破 sum_ 串行依赖），每 4096 块折叠防溢出
    // 该快速路径依赖小端字节序，大端平台自动退回下面的 2 字节循环
    if constexpr (std::endian::native==std::endian::little) {
      uint32_t acc0=0, acc1=0, acc2=0, acc3=0;
      uint64_t i=0;
      while (data.size()>=8) {
        uint64_t v;
        std::memcpy(&v, data.data(), 8);
        const uint32_t blk=static_cast<uint32_t>(__builtin_bswap16(static_cast<uint16_t>(v&0xFFFFULL)))
                            +static_cast<uint32_t>(__builtin_bswap16(static_cast<uint16_t>((v>>16)&0xFFFFULL)))
                            +static_cast<uint32_t>(__builtin_bswap16(static_cast<uint16_t>((v>>32)&0xFFFFULL)))
                            +static_cast<uint32_t>(__builtin_bswap16(static_cast<uint16_t>((v>>48)&0xFFFFULL)));
        switch (i&3) {
          case 0: acc0+=blk; break;
          case 1: acc1+=blk; break;
          case 2: acc2+=blk; break;
          default: acc3+=blk; break;
        }
        ++i;
        data.remove_prefix(8);
        if ((i&4095)==0) {
          sum_+=acc0+acc1+acc2+acc3;
          acc0=acc1=acc2=acc3=0;
          // 立即折回 16 位，避免超长输入把 sum_ 累到 32 位溢出
          while (sum_>0xffff) {
            sum_=(sum_>>16)+static_cast<uint16_t>(sum_);
          }
        }
      }
      sum_+=acc0+acc1+acc2+acc3;
      // 每次 add() 结束时也折回一次，避免多次大块 add() 跨调用把 sum_ 累到 32 位溢出
      while (sum_>0xffff) {
        sum_=(sum_>>16)+static_cast<uint16_t>(sum_);
      }
    }

    // 每 8 字节块最多累加 4*0xFFFF，2^32 内可容纳约 16k 块；超长输入需折叠防溢出
    while (data.size()>=2) {
      const uint16_t val=static_cast<uint16_t>(static_cast<uint8_t>(data[0]))<<8
                          |static_cast<uint16_t>(static_cast<uint8_t>(data[1]));
      sum_+=val;
      data.remove_prefix(2);
    }

    if (not data.empty()) {
      sum_+=static_cast<uint16_t>(static_cast<uint8_t>(data.front()))<<8;
      parity_=true;
    }
  }

  uint16_t value() const
  {
    uint32_t ret=sum_;

    while (ret>0xffff) {
      ret=(ret>>16)+static_cast<uint16_t>(ret);
    }

    return ~ret;
  }

  // 按元素累加（元素需能转成 string_view）；约束掉 string/string_view 本身，
  // 避免它们被当成字符序列走这条重载
  template<std::ranges::range R>
    requires (!std::convertible_to<R, std::string_view>)
  void add(R&& data)
  {
    for (const auto& x : data) {
      add(std::string_view {x});
    }
  }
};
