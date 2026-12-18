#include "ipv4_datagram.hh"
#include "tcp_segment.hh"
#include "tun.hh"

#include <cstdlib>
#include <iostream>

using namespace std;

void program_body(const string& dev)
{
  TunFD tun {dev};

  TCPSegment seg;
  seg.message.sender=TCPSenderMessage { Wrap32 {12345}, true, "Hello"s, {}, true };
  seg.message.receiver=TCPReceiverMessage {nullopt, 9987};
  seg.udinfo={54321, 8080, 0};

  InternetDatagram dgram;
  dgram.header.src=(127U<<24)|1U;
  dgram.header.dst=(198U<<24)|(41U<<16)|4U;

  // 先量出长度，再算校验和，最后序列化；否则包里写进去的 checksum 是 0
  Serializer s1;
  seg.serialize(s1);
  dgram.payload=s1.finish();
  dgram.header.len=uint16_t(IPv4Header::LENGTH+dgram.payload.size());

  seg.compute_checksum(dgram.header.pseudo_checksum());
  Serializer s2;
  seg.serialize(s2);
  dgram.payload=s2.finish();
  dgram.header.compute_checksum();

  Serializer s;
  dgram.serialize(s);
  tun.write(s.finish());
}

int main(int argc __attribute((unused)), char* argv[] __attribute((unused)))
{
  try {
    if (argc<=0) {
      abort(); // argc <= 0 时不访问 argv[0]
    }

    auto args=span(argv, argc);

    if (argc!=2) {
      cerr<<"Usage: "<<args.front()<<" tun_device\n";
      return EXIT_FAILURE;
    }

    program_body(args[1]);
  } catch (const exception& e) {
    cerr<<e.what()<<"\n";
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
