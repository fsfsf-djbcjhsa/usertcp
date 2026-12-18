#include "check.hh"
#include "tcp_peer.hh"

#include <string>
#include <string_view>
#include <vector>

using namespace std::string_literals;

int main()
{
  // 零窗口 persist 探询不得退避：窗口为 0 时每到一个 RTO 发 1 字节探测，
  // 下一次探测仍在同一个 RTO 后触发（不能翻倍等待）
  TCPConfig cfg;
  cfg.send_capacity=4096;
  cfg.recv_capacity=4096;
  cfg.rt_timeout=100;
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
  REQUIRE(!sent.empty());
  const Wrap32 syn_seq=sent.back().sender.seqno;
  REQUIRE(sent.back().sender.SYN);
  sent.clear();

  TCPMessage synack;
  synack.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
  synack.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 4096};
  peer.receive(std::move(synack), tx);
  REQUIRE(peer.has_ackno());
  sent.clear();

  // 只确认 SYN 并把窗口关到 0
  TCPMessage zero_window;
  zero_window.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, ""s, {}, false, false};
  zero_window.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 0};
  peer.receive(std::move(zero_window), tx);
  sent.clear();

  // 窗口为 0 按 1 字节处理：只发出首字节
  peer.outbound_writer().push(std::string_view {"abc"});
  peer.push(tx);
  REQUIRE(sent.size()==1);
  REQUIRE(sent.back().sender.payload=="a"s);
  sent.clear();

  for (int round=0; round<4; ++round) {
    peer.tick(99, tx);
    peer.push(tx);
    REQUIRE(sent.empty());
    peer.tick(1, tx);
    peer.push(tx);
    REQUIRE(sent.size()==1);
    REQUIRE(sent.back().sender.payload=="a"s);
    sent.clear();
  }
  REQUIRE(!peer.outbound_writer().has_error());
  return 0;
}
