#include "check.hh"
#include "checksum.hh"

#include <cstdint>
#include <random>
#include <string>
#include <string_view>

namespace {
// 朴素反码和参考实现（逐 16 位累加，最后折回 16 位）
uint16_t reference_sum(std::string_view data)
{
  uint32_t sum=0;
  size_t i=0;
  for (; i+1<data.size(); i+=2) {
    sum+=(uint32_t(uint8_t(data[i]))<<8)|uint8_t(data[i+1]);
    sum=(sum&0xffff)+(sum>>16);  // 每次累加后折回，避免参考实现自己溢出
  }
  if (i<data.size()) {
    sum+=uint32_t(uint8_t(data[i]))<<8;
    sum=(sum&0xffff)+(sum>>16);
  }
  while (sum>0xffff) {
    sum=(sum>>16)+(sum&0xffff);
  }
  return static_cast<uint16_t>(~sum);
}

uint16_t fast_sum(std::string_view data)
{
  InternetChecksum check;
  check.add(data);
  return check.value();
}
}

int main()
{
  // 短输入与奇数长度
  for (size_t n=0; n<64; ++n) {
    std::string buf(n, '\0');
    for (size_t i=0; i<n; ++i) {
      buf[i]=static_cast<char>((i*37+n*11)&0xff);
    }
    REQUIRE(fast_sum(buf)==reference_sum(buf));
  }

  // 分段喂入（奇数长度跨界）
  {
    std::string buf="abcdefghijklmnopq";
    InternetChecksum check;
    check.add(std::string_view(buf).substr(0, 5));
    check.add(std::string_view(buf).substr(5));
    REQUIRE(check.value()==reference_sum(buf));

    // std::string 应走 string_view 重载，而不是被当成字符范围
    InternetChecksum check2;
    check2.add(buf);
    REQUIRE(check2.value()==reference_sum(buf));
  }

  // 超长输入：覆盖 4096 块折叠与 32 位累加溢出边界（旧实现 1MB 会回绕）
  {
    std::mt19937 rng(12345);
    std::string big(1<<20, '\0');
    for (auto& c : big) {
      c=static_cast<char>(rng()&0xff);
    }
    REQUIRE(fast_sum(big)==reference_sum(big));
  }

  // 多次大块 add()：单次不足 32KB 的累加链会跨调用累积（旧实现多次后 32 位回绕）
  {
    std::string chunk(32760, '\xff');
    InternetChecksum check;
    for (int i=0; i<8; ++i) {
      check.add(chunk);
    }
    REQUIRE(check.value()==reference_sum(std::string(chunk.size()*8, '\xff')));

    std::mt19937 rng(67890);
    std::string piece(8192, '\0');
    InternetChecksum check2;
    std::string joined;
    for (int i=0; i<20; ++i) {
      for (auto& c : piece) {
        c=static_cast<char>(rng()&0xff);
      }
      check2.add(piece);
      joined+=piece;
    }
    REQUIRE(check2.value()==reference_sum(joined));
  }
  return 0;
}