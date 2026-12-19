#include "check.hh"
#include "tcp_peer.hh"

#include <string>
#include <string_view>
#include <vector>

using namespace std::string_literals;

int main()
{
  // 零窗口 persist：对端长时间不开窗时，发送端只能发 1 字节探测，
  // 不能因连续 RTO 超过 MAX_RETX_ATTEMPTS 把正常连接判死
  TCPConfig cfg;
  cfg.send_capacity=4096;
  cfg.recv_capacity=4096;
  cfg.rt_timeout=10;
  cfg.window_shift=0;
  cfg.isn=Wrap32 {1000};

  TCPPeer peer(cfg);
  peer.set_std_mode(true);
  peer.set_rto_max(20000);  // std_mode 下 RTO 有 200ms 保底（TCPSTACK_RTOFLOOR），设 20ms 上限实际仍是 200ms

  // TCPMessage 里的 sender 常是对调用方局部变量的借用，回调返回就悬空；
  // 这里要留档后读，必须先拷成自有副本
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

  // SYN-ACK，初始窗口正常
  TCPMessage synack;
  synack.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
  synack.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 4096};
  peer.receive(std::move(synack), tx);
  REQUIRE(peer.has_ackno());

  // 先让数据真正在途，并 ACK 一个字节产生 RTT 样本（RTO 仍由 200ms 保底兜住）
  peer.outbound_writer().push(std::string_view {"hello world"});
  peer.push(tx);
  REQUIRE(!sent.empty());
  sent.clear();

  TCPMessage partial_ack;
  partial_ack.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, ""s, {}, false, false};
  partial_ack.receiver.get_mut()=TCPReceiverMessage {syn_seq+2, 4096};
  peer.receive(std::move(partial_ack), tx);
  REQUIRE(!peer.outbound_writer().has_error());

  // 再把窗口关到 0
  TCPMessage close_window;
  close_window.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, ""s, {}, false, false};
  close_window.receiver.get_mut()=TCPReceiverMessage {syn_seq+2, 0};
  peer.receive(std::move(close_window), tx);

  // 200 跳 × 20ms = 4s：RTO=200ms 下约 20 次 persist 探针，已超 MAX_RETX_ATTEMPTS(8)，
  // 零窗口 persist 探针期间不累加连续重传次数
  for (int i=0; i<200; ++i) {
    peer.tick(20, tx);
    peer.push(tx);
  }

  REQUIRE(!peer.outbound_writer().has_error());
  REQUIRE(!peer.inbound_reader().has_error());
  REQUIRE(peer.active());

  // 窗口重新打开后还能继续推进
  TCPMessage open_window;
  open_window.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, ""s, {}, false, false};
  open_window.receiver.get_mut()=TCPReceiverMessage {syn_seq+2, 4096};
  peer.receive(std::move(open_window), tx);
  for (int i=0; i<5; ++i) {
    peer.tick(20, tx);
    peer.push(tx);
  }
  REQUIRE(!peer.outbound_writer().has_error());
  return 0;
}