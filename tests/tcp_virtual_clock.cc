#include "check.hh"
#include "tcp_peer.hh"

#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

using namespace std::string_literals;

int main()
{
  // 发送端时间必须只由 tick(dt) 推进的虚拟时钟决定：RTT 应等于虚拟流逝的
  // 50ms，而不是 push 与 ACK 之间真实墙钟 sleep 的 120ms
  TCPConfig cfg;
  cfg.send_capacity=4096;
  cfg.recv_capacity=4096;
  cfg.rt_timeout=200;
  cfg.window_shift=0;
  cfg.isn=Wrap32 {1000};

  TCPPeer peer(cfg);
  struct Sent
  {
    TCPSenderMessage sender;
    TCPReceiverMessage receiver;
  };
  std::vector<Sent> sent;
  auto tx=[&](TCPMessage msg) {sent.push_back({msg.sender.get(), msg.receiver.get()});};

  peer.push(tx);
  REQUIRE(sent.size()==1);
  const Wrap32 syn_seq=sent.back().sender.seqno;
  REQUIRE(sent.back().sender.SYN);
  sent.clear();

  TCPMessage synack;
  synack.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
  synack.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 4096};
  peer.receive(std::move(synack), tx);
  REQUIRE(peer.has_ackno());
  sent.clear();

  peer.outbound_writer().push(std::string_view {"hello"});
  peer.push(tx);
  REQUIRE(sent.size()==1);
  REQUIRE(sent.back().sender.payload=="hello"s);
  sent.clear();

  peer.tick(50, tx);
  REQUIRE(sent.empty());
  ::usleep(120000);  // 真实时间流逝不得进入发送端的虚拟时钟
  REQUIRE(sent.empty());

  const uint64_t samples0=peer.sender().rtt_samples_;
  const uint64_t rtt_sum0=peer.sender().rtt_sum_us_;
  TCPMessage ack;
  const Wrap32 ack_seq=syn_seq+6;
  ack.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, ""s, {}, false, false};
  ack.receiver.get_mut()=TCPReceiverMessage {ack_seq, 4096};
  peer.receive(std::move(ack), tx);
  REQUIRE(peer.sender().rtt_samples_==samples0+1);
  REQUIRE(peer.sender().rtt_sum_us_==rtt_sum0+50000);
  REQUIRE(peer.sender().srtt_us()==(rtt_sum0+50000)/(samples0+1));
  return 0;
}
