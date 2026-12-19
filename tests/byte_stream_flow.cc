#include "byte_stream.hh"
#include "check.hh"

#include <string>

int main()
{
  ByteStream stream(8);
  auto& w=stream.writer();
  auto& r=stream.reader();

  REQUIRE(w.available_capacity()==8);
  REQUIRE(w.bytes_pushed()==0);
  w.push(std::string("abcd"));
  REQUIRE(w.bytes_pushed()==4);
  REQUIRE(w.available_capacity()==4);
  REQUIRE(r.bytes_buffered()==4);
  REQUIRE(r.peek()=="abcd");

  w.push(std::string("efghij"));
  REQUIRE(w.bytes_pushed()==8);
  REQUIRE(w.available_capacity()==0);
  REQUIRE(r.peek()=="abcdefgh");

  r.pop(3);
  REQUIRE(r.bytes_popped()==3);
  REQUIRE(r.bytes_buffered()==5);
  REQUIRE(r.peek()=="defgh");

  w.push(std::string("klm"));
  REQUIRE(w.bytes_pushed()==11);
  REQUIRE(w.available_capacity()==0);

  std::string out;
  while(r.bytes_buffered()>0) {
    const auto chunk=r.peek();
    out.append(chunk);
    r.pop(chunk.size());
  }
  REQUIRE(out=="defghklm");
  REQUIRE(r.bytes_popped()==11);

  w.close();
  REQUIRE(w.is_closed());
  REQUIRE(r.is_finished());

  // skip 只跳过流尾，不吞掉尚未读走的缓冲字节
  ByteStream sk(8);
  sk.writer().push(std::string("abcdefgh"));
  sk.reader().pop(2);
  sk.writer().skip(3);
  REQUIRE(sk.writer().bytes_pushed()==11);
  REQUIRE(sk.reader().bytes_popped()==5);
  REQUIRE(sk.reader().bytes_buffered()==6);
  std::string kept;
  while(sk.reader().bytes_buffered()>0) {
    const auto chunk=sk.reader().peek();
    kept.append(chunk);
    sk.reader().pop(chunk.size());
  }
  REQUIRE(kept=="cdefgh");

  ByteStream broken(4);
  REQUIRE(!broken.has_error());
  broken.set_error();
  REQUIRE(broken.has_error());
  return 0;
}
