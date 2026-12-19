#include "check.hh"
#include "tcp_peer.hh"

#include <string>
#include <string_view>
#include <vector>

using namespace std::string_literals;

int main()
{
  // 1) 被接收窗口截断的段不得携带 FIN：否则流提前关闭并丢掉尾部字节
  {
    TCPConfig cfg;
    cfg.recv_capacity=8;
    cfg.send_capacity=4096;
    cfg.rt_timeout=1000;
    cfg.window_shift=0;
    cfg.isn=Wrap32 {100};
    TCPPeer peer(cfg);
    auto tx=[](TCPMessage) {};
    TCPMessage syn;
    syn.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
    peer.receive(std::move(syn), tx);
    REQUIRE(peer.has_ackno());
    // 10 字节 payload + FIN，但接收容量只有 8：payload 截成 8，FIN 不能生效
    TCPMessage seg;
    seg.sender.get_mut()=TCPSenderMessage {Wrap32 {5001}, false, "0123456789"s, {}, true, false};
    peer.receive(std::move(seg), tx);
    REQUIRE(peer.inbound_reader().bytes_buffered()==8);
    peer.inbound_reader().pop(8);
    REQUIRE(!peer.inbound_reader().is_finished());
    REQUIRE(peer.active());
    // 剩下的 2 字节带 FIN 到达后才正常关流
    TCPMessage rest;
    rest.sender.get_mut()=TCPSenderMessage {Wrap32 {5009}, false, "89"s, {}, true, false};
    peer.receive(std::move(rest), tx);
    REQUIRE(peer.inbound_reader().bytes_buffered()==2);
    REQUIRE(peer.inbound_reader().peek()=="89");
    peer.inbound_reader().pop(2);
    REQUIRE(peer.inbound_reader().is_finished());
  }

  // 2) SACK 只能释放 cwnd 侧约束，发送不得越界到 acked+window 右沿之外；
  //    乱序旧 ACK 的窗口字段也不得覆盖当前窗口
  {
    TCPConfig cfg;
    cfg.send_capacity=65536;
    cfg.recv_capacity=65536;
    cfg.rt_timeout=1000;
    cfg.window_shift=0;
    cfg.isn=Wrap32 {100};
    TCPPeer peer(cfg);
    peer.set_std_mode(true);
    struct Sent { TCPSenderMessage s; };
    std::vector<Sent> sent;
    auto tx=[&](TCPMessage msg) { sent.push_back({msg.sender.get()}); };
    peer.push(tx);
    REQUIRE(sent.size()==1 and sent[0].s.SYN);
    const Wrap32 syn_seq=sent[0].s.seqno;
    sent.clear();
    TCPMessage synack;
    synack.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
    synack.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 4096};
    synack.receiver.get_mut().opt_sack_permitted=true;
    peer.receive(std::move(synack), tx);
    REQUIRE(peer.has_ackno());
    peer.outbound_writer().push(std::string(6000, 'x'));
    peer.push(tx);
    REQUIRE(!sent.empty());
    auto max_end_off=[&] {
      uint32_t mx=0;
      for (auto& e : sent) {
        if (e.s.payload.empty() and not e.s.FIN) {continue;}  // 纯 ACK 空段不占序号
        const uint32_t off=e.s.seqno.unwrap(syn_seq, 0);
        mx=std::max<uint32_t>(mx, off+uint32_t(e.s.payload.size())+(e.s.FIN ? 1u : 0u));
      }
      return mx;
    };
    REQUIRE(max_end_off()<=1+4096);
    sent.clear();
    // ACK 推进 1000 字节、窗口收紧到 3000，并 SACK 第三段 [2921,4097)：右沿 = 1+1000+3000 = 4001
    TCPMessage ack1;
    ack1.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, false, ""s, {}, false, false};
    ack1.receiver.get_mut()=TCPReceiverMessage {syn_seq+1001, 3000};
    ack1.receiver.get_mut().sack_={{2921, 4097}};
    peer.receive(std::move(ack1), tx);
    REQUIRE(max_end_off()<=4001);
    // 迟到的旧 ACK（确认点 1，窗口 4096）：窗口字段必须被忽略
    TCPMessage stale;
    stale.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, false, ""s, {}, false, false};
    stale.receiver.get_mut()=TCPReceiverMessage {syn_seq+1, 4096};
    peer.receive(std::move(stale), tx);
    REQUIRE(max_end_off()<=4001);
    for (int i=0; i<50; ++i) {
      peer.tick(1, tx);
      peer.push(tx);
      REQUIRE(max_end_off()<=4001);
    }
    REQUIRE(!peer.outbound_writer().has_error());
  }

  // 3) 乱序过期 FIN 不得把终点改小提前关流
  {
    Reassembler r(ByteStream {16});
    r.insert(6, "", true);   // 真实 FIN 先到，终点 6
    r.insert(2, "", true);   // 过期 FIN（终点 2）：不得缩小 end_
    r.insert(0, "abc", false);
    REQUIRE(r.reader().bytes_buffered()==3);
    r.reader().pop(3);
    REQUIRE(!r.reader().is_finished());
    r.insert(3, "def", false);
    REQUIRE(r.reader().bytes_buffered()==3);
    REQUIRE(r.reader().peek()=="def");
    r.reader().pop(3);
    REQUIRE(r.reader().is_finished());
  }

  // 4) 无确认号的窗口通告（对端 SYN）必须生效，不能卡在初始窗口
  {
    TCPConfig cfg;
    cfg.send_capacity=65536;
    cfg.recv_capacity=65536;
    cfg.rt_timeout=1000;
    cfg.window_shift=0;
    cfg.isn=Wrap32 {100};
    TCPPeer peer(cfg);
    peer.set_std_mode(true);
    struct Sent { TCPSenderMessage s; };
    std::vector<Sent> sent;
    auto tx=[&](TCPMessage msg) { sent.push_back({msg.sender.get()}); };
    peer.push(tx);
    REQUIRE(sent.size()==1 and sent[0].s.SYN);
    sent.clear();
    TCPMessage syn;
    syn.sender.get_mut()=TCPSenderMessage {Wrap32 {5000}, true, ""s, {}, false, false};
    syn.receiver.get_mut()=TCPReceiverMessage {};
    syn.receiver.get_mut().window_size=4096;  // 无 ackno，仅窗口通告
    peer.receive(std::move(syn), tx);
    peer.outbound_writer().push(std::string(6000, 'x'));
    peer.push(tx);
    size_t payload_bytes=0;
    for (auto& e : sent) { payload_bytes+=e.s.payload.size(); }
    REQUIRE(payload_bytes>3000);
    REQUIRE(payload_bytes<=4096);
  }

  return 0;
}
