#include "check.hh"
#include "wrapping_integers.hh"

int main()
{
  const Wrap32 zero {0xfffffff0u};
  REQUIRE(Wrap32::wrap(5, zero)==Wrap32 {0xfffffff5u});
  REQUIRE(Wrap32::wrap(0x20, zero)==Wrap32 {0x10u});
  REQUIRE(Wrap32 {0x10u}.unwrap(zero, 0xfffffff0ULL)==0x100000020ULL);
  REQUIRE(Wrap32 {0x10u}.unwrap(zero, 0ULL)==0x20ULL);

  const Wrap32 base {100};
  REQUIRE(Wrap32::wrap(0xffffffffULL, base)==Wrap32 {99u});
  REQUIRE(Wrap32 {99u}.unwrap(base, 0xfffffffeULL)==0xffffffffULL);
  REQUIRE(Wrap32::wrap(0x100000001ULL, base)==Wrap32 {101u});
  return 0;
}
