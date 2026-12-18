#include "check.hh"
#include "reassembler.hh"

#include <string>

namespace {
std::string drain(Reader& reader)
{
  std::string out;
  while (reader.bytes_buffered()>0) {
    const auto chunk=reader.peek();
    out.append(chunk);
    reader.pop(chunk.size());
  }
  return out;
}
}

int main()
{
  // skip 长度远超环形容量时不能越界写位图
  Reassembler reassembler(ByteStream {64});
  reassembler.insert(0, std::string(32, 'a'), false);
  REQUIRE(drain(reassembler.reader())==std::string(32, 'a'));
  reassembler.skip(1000, false);
  REQUIRE(reassembler.writer().bytes_pushed()==1032);
  REQUIRE(reassembler.count_bytes_pending()==0);
  REQUIRE(reassembler.reader().bytes_buffered()==0);

  // skip 之后仍能继续按新下标接收
  reassembler.insert(1032, "xy", false);
  REQUIRE(drain(reassembler.reader())=="xy");

  // 带 FIN 的 skip 直接关闭流
  Reassembler fin_skip(ByteStream {32});
  fin_skip.skip(16, true);
  REQUIRE(fin_skip.writer().is_closed());
  REQUIRE(fin_skip.reader().is_finished());
  return 0;
}