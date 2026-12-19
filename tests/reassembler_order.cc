#include "check.hh"
#include "reassembler.hh"

#include <string>

namespace {
std::string drain(Reader& reader)
{
  std::string out;
  while(reader.bytes_buffered()>0) {
    const auto chunk=reader.peek();
    out.append(chunk);
    reader.pop(chunk.size());
  }
  return out;
}
}

int main()
{
  Reassembler reassembler(ByteStream {16});
  reassembler.insert(6, "ghi", false);
  reassembler.insert(2, "cdef", false);
  REQUIRE(reassembler.count_bytes_pending()==7);
  reassembler.insert(0, "ab", false);
  REQUIRE(reassembler.count_bytes_pending()==0);
  REQUIRE(reassembler.reader().bytes_buffered()==9);
  REQUIRE(drain(reassembler.reader())=="abcdefghi");

  reassembler.insert(9, "!", true);
  REQUIRE(reassembler.writer().is_closed());
  REQUIRE(reassembler.count_bytes_pending()==0);
  REQUIRE(drain(reassembler.reader())=="!");
  REQUIRE(reassembler.reader().is_finished());

  Reassembler gapped(ByteStream {8});
  gapped.insert(2, "cd", true);
  REQUIRE(gapped.count_bytes_pending()==2);
  REQUIRE(!gapped.writer().is_closed());
  gapped.insert(0, "ab", false);
  REQUIRE(gapped.count_bytes_pending()==0);
  REQUIRE(gapped.reader().bytes_buffered()==4);
  REQUIRE(drain(gapped.reader())=="abcd");
  REQUIRE(gapped.reader().is_finished());

  Reassembler overlapping(ByteStream {12});
  overlapping.insert(4, "efgh", false);
  overlapping.insert(1, "bcde", false);
  overlapping.insert(0, "abc", false);
  REQUIRE(overlapping.count_bytes_pending()==0);
  REQUIRE(drain(overlapping.reader())=="abcdefgh");

  // 停在旧序号上的 FIN 不能卡死关闭流程
  Reassembler stale(ByteStream {8});
  stale.insert(0, "abcd", false);
  REQUIRE(drain(stale.reader())=="abcd");
  stale.insert(2, "", true);
  REQUIRE(stale.writer().is_closed());
  REQUIRE(stale.reader().is_finished());
  return 0;
}
