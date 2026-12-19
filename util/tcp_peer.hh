#pragma once

#include "tcp_config.hh"
#include "tcp_receiver.hh"
#include "tcp_receiver_message.hh"
#include "tcp_segment.hh"
#include "tcp_sender.hh"
#include "tcp_sender_message.hh"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

class TCPPeer
{
  auto make_send(const auto& transmit)
  {
    return [&](const TCPSenderMessage& x) {send(x, transmit);};
  }

public:
  explicit TCPPeer(const TCPConfig& cfg) : cfg_(cfg)
  {
    local_ws_=std::min<uint8_t>(cfg_.window_shift, 14);
    sender_.window_shift=local_ws_;
    receiver_.window_shift=local_ws_;
  }

  Writer& outbound_writer() {return sender_.writer();}
  Reader& inbound_reader() {return receiver_.reader();}

  /* push 和 tick 发送报文用的 transmit 函数类型 */
  using TransmitFunction=std::function<void(TCPMessage)>;

  /* 透传方法 */
  void push(const TransmitFunction& transmit) {sender_.push(make_send(transmit));}
  void tick(uint64_t t_ms, const TransmitFunction& transmit)
  {
    tick_us(t_ms*1000, transmit);
  }

  // 微秒精度推进（真实数据面用，避免 RTT/定时器只剩毫秒粒度）
  void tick_us(uint64_t dt_us, const TransmitFunction& transmit)
  {
    cumulative_us_+=dt_us;
    cumulative_time_=cumulative_us_/1000;
    sender_.tick(dt_us, make_send(transmit));
  }
  bool has_ackno() const {return receiver_.send().ackno.has_value();}

  // 应用层排空接收缓冲后主动发窗口更新空段，消除零窗口死锁（发送端不必等 RTO 探询）
  void send_window_update(const TransmitFunction& transmit)
  {
    const auto field=receiver_.send().window_size;
    const uint64_t thresh=std::max<uint64_t>(1, field/4);
    if ((field>last_wu_field_ and (last_wu_field_==0 or field-last_wu_field_>=thresh))
        or (field>0 and receiver_.writer().is_closed() and field!=last_wu_field_)) {
      send(sender_.make_empty_message(), transmit);
    }
  }

  /* 延迟 ACK：置位后数据段不立即回空 ACK，由 flush_ack 批量发（基准直通模式用） */
  bool delayed_ack_ {};

  void flush_ack(const TransmitFunction& transmit)
  {
    if (need_send_) {
      send(sender_.make_empty_message(), transmit);
    }
  }

  void set_max_payload(uint64_t v) {sender_.max_payload_=v;}
  void set_initial_cwnd(uint64_t v) {sender_.set_initial_cwnd(v);}
  uint64_t max_payload() const {return sender_.max_payload_;}
  void set_std_mode(bool v) {sender_.set_std_mode(v);} // 标准协议参数基线
  void set_pace(bool v) {sender_.set_pace(v);} // token-bucket pacing（TCPSTACK_PACE 门控）
  void set_rto_max(uint64_t v) {sender_.set_rto_max(v);}
  bool rto_fired() const {return sender_.rto_fired();}
  void clear_rto_fired() {sender_.clear_rto_fired();}
  void retx_all(const TransmitFunction& t) {sender_.retx_all(make_send(t));}
  void set_ext_source(const char* base, uint64_t len) {sender_.set_ext_source(base, len);}
  void set_skip_payload(bool v) {receiver_.skip_payload_=v;}

  /* 对端是否还活跃？ */
  bool active() const
  {
    const bool any_errors=receiver_.reader().has_error() or sender_.writer().has_error();
    const bool sender_active=sender_.sequence_numbers_in_flight() or not sender_.reader().is_finished();
    const bool receiver_active=not receiver_.writer().is_closed();
    const bool lingering
     =linger_after_streams_finish_ and (cumulative_time_<time_of_last_receipt_+10UL*cfg_.rt_timeout);

    return (not any_errors) and (sender_active or receiver_active or lingering);
  }

  void receive(TCPMessage msg, const TransmitFunction& transmit)
  {
    if (not active()) {
      return;
    }

    // 记录时间，流结束后可能还要等待
    time_of_last_receipt_=cumulative_time_;

    // ---- TCP 选项协商（真实 tun 线路径）：MSS / 窗口缩放 / SACK-Permitted / SACK 块 ----
    const bool peer_syn=msg.sender->SYN;
    {
      auto& r=msg.receiver.get_mut();
      if(peer_syn){
        receiver_.wire_sack_=true; // 进入真实线路径握手后才生成线格式 SACK 块
        if(r.opt_mss_present && r.opt_mss>0){
          sender_.max_payload_=std::min<uint64_t>(sender_.max_payload_, std::min<uint16_t>(r.opt_mss, adv_mss_));
        }
        if(r.opt_sack_permitted){peer_sack_permitted_=true;}
        if(r.opt_ws_present && local_ws_>0){
          peer_ws_offered_=true;
          sender_.window_shift=std::min<uint8_t>(r.opt_ws, 14);
          receiver_.window_shift=local_ws_;
        } else {
          peer_ws_offered_=false;
          sender_.window_shift=0;
          receiver_.window_shift=0;
        }
      }
      if(not r.sack_wire.empty()){
        std::map<uint64_t, uint64_t> converted;
        for(const auto& [lo_raw, hi_raw] : r.sack_wire){
          const uint64_t lo=sender_.unwrap_wire_seq(lo_raw);
          const uint64_t hi=sender_.unwrap_wire_seq(hi_raw);
          if(hi>lo){converted[lo]=hi;}
        }
        r.sack_=std::move(converted);
      } else if(peer_syn && not peer_sack_permitted_){
        r.sack_.clear();
      }
    }

    // SenderMessage 占用序号时要回复
    need_send_|=(msg.sender->sequence_length()>0);

    // SenderMessage 是保活包（故意用无效 seqno）时也要回复
    // 按标准 TCP 规则，任何不可接受段都要回复
    const auto our_ackno=receiver_.send().ackno;
    need_send_|=(our_ackno.has_value() and msg.sender->seqno+1==our_ackno.value());

    // 把收到的 TCPSenderMessage 交给接收端
    // 性能优化：纯空段（无 SYN/FIN/RST、零载荷）不占序号也不改变接收流状态，
    // 跳过 receiver 以避免空 insert 触发 O(capacity) 的 pending 扫描
    const bool urgent=msg.sender->SYN or msg.sender->FIN or msg.sender->RST;  // move 之前先取
    if (msg.sender->sequence_length()>0 or msg.sender->SYN or msg.sender->FIN or msg.sender->RST) {
      receiver_.receive(std::move(msg.sender));
    }

    // 把收到的 TCPReceiverMessage 交给发送端
    sender_.receive(msg.receiver, make_send(transmit));

    // Send reply if needed. 延迟 ACK 模式下只让控制段（SYN/FIN/RST）立即应答，
    // 数据段交给主循环 flush_ack 批量确认，避免每段一次跨进程往返
    push(transmit);
    if (need_send_ and (not delayed_ack_ or urgent)) {
      send(sender_.make_empty_message(), transmit);
    }

    // 入站流是否比出站流先结束？是的话流结束后不用等
    if (receiver_.writer().is_closed() and not std::as_const(sender_).reader().is_finished()) {
      linger_after_streams_finish_=false;
    }
  }

  // 直通链路专用：直接从 wire 字段喂入，payload 全程保持视图（零拷贝）
  bool receive_raw(uint32_t seq_raw, bool has_ack, uint32_t ack_raw, uint8_t flags, uint16_t window,
                    std::string_view payload, const TransmitFunction& transmit,
                    const std::vector<std::pair<uint32_t, uint32_t>>* sack=nullptr)
  {
    bool contiguous=false;
    if (not active()) {
      return contiguous;
    }
    time_of_last_receipt_=cumulative_time_;
    const bool SYN=flags&0b0000'0010;
    const bool FIN=flags&0b0000'0001;
    const bool RST=flags&0b0000'0100;

    need_send_|=(payload.size()+(SYN ? 1 : 0)+(FIN ? 1 : 0))>0;
    const Wrap32 seqno {seq_raw};
    const auto our_ackno=receiver_.send().ackno;
    need_send_|=(our_ackno.has_value() and seqno+1==our_ackno.value());

    if (payload.size() or SYN or FIN or RST) {
      contiguous=receiver_.receive_raw(seqno, SYN, FIN, RST, payload);
    }

    TCPReceiverMessage rmsg;
    if (has_ack) {
      rmsg.ackno=Wrap32 {ack_raw};
    }
    rmsg.window_size=window;
    rmsg.RST=RST;
    if(sack) {
      // SACK 块在线上是 32 位序号，超过 4GB 会回绕；按发送端当前进度解回绕成内部 64 位绝对下标
      for(const auto& [lo_raw, hi_raw] : *sack) {
        const uint64_t lo=sender_.unwrap_wire_seq(lo_raw);
        const uint64_t hi=sender_.unwrap_wire_seq(hi_raw);
        if(hi>lo) {rmsg.sack_[lo]=hi;}
      }
    }
    sender_.receive(rmsg, make_send(transmit));

    push(transmit);
    if (need_send_ and (not delayed_ack_ or SYN or FIN or RST)) {
      send(sender_.make_empty_message(), transmit);
    }

    if (receiver_.writer().is_closed() and not std::as_const(sender_).reader().is_finished()) {
      linger_after_streams_finish_=false;
    }
    return contiguous;
  }

  // 测试接口
  const TCPReceiver& receiver() const {return receiver_;}
  const TCPSender& sender() const {return sender_;}

private:
  TCPConfig cfg_;
  TCPSender sender_ { ByteStream {cfg_.send_capacity}, cfg_.isn, uint64_t(cfg_.rt_timeout)*1000 };
  TCPReceiver receiver_ { Reassembler { ByteStream {cfg_.recv_capacity} } };

  bool need_send_ {};
  uint64_t last_wu_field_ {}; // 最近一次对外通告的窗口字段值（用于窗口更新去抖）
  uint8_t local_ws_ {0};
  static constexpr uint16_t adv_mss_ {1400}; // 本端接收 MSS：给 TCP 选项留余量，避免 IPv4 分片
  bool peer_ws_offered_ {true}; // 首包 SYN 先带 WS 提议；服务端收到 SYN 后按对端选项决定
  bool peer_sack_permitted_ {false};

  void send(const TCPSenderMessage& sender_message, const TransmitFunction& transmit)
  {
    auto rmsg=receiver_.send();
    if(sender_message.SYN){
      rmsg.opt_mss_present=true;
      rmsg.opt_mss=adv_mss_;
      rmsg.opt_ws_present=(local_ws_>0 && peer_ws_offered_);
      rmsg.opt_ws=local_ws_;
      rmsg.opt_sack_permitted=true;
    }
    if(not peer_sack_permitted_){
      rmsg.sack_wire.clear();
    }
    last_wu_field_=rmsg.window_size;
    transmit({borrow(sender_message), std::move(rmsg)});
    need_send_=false;
  }

  bool linger_after_streams_finish_ {true}; // 对端可能需等待确保关闭条件全部满足
  uint64_t cumulative_us_ {};
  uint64_t cumulative_time_ {};
  uint64_t time_of_last_receipt_ {};
};
