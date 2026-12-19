#pragma once

#include "byte_stream.hh"
#include "tcp_config.hh"
#include <unordered_set>
#include "tcp_receiver_message.hh"
#include "tcp_sender_message.hh"

#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <span>
#include <vector>

// 参数统合
struct SenderConfig {
  uint64_t rto_floor_us;//RTO 保底值
};

inline const SenderConfig& sender_config()
{
  static const SenderConfig v=[] {
    auto env_u64=[](const char* name, uint64_t def) {
      const char* e=getenv(name);
      return e ? (uint64_t)strtoull(e,nullptr,10) : def;
    };
    SenderConfig c;
    c.rto_floor_us=env_u64("TCPSTACK_RTOFLOOR",200000);
    return c;
  }();
  return v;
}

// TCP 发送端接口与内部状态
class TCPSender
{
public:

  /* 用给定的默认重传超时(us)和可能的 ISN 构造 TCP 发送端 */
  TCPSender(ByteStream&& input, Wrap32 isn, uint64_t initial_rto_us)
    : input_(std::move(input)), isn_(isn), initial_rto_us_(initial_rto_us), retx_q_(), retx_q_set_()
  {}

  // 窗口与发送参数
  uint8_t window_shift=0;  // 对端窗口缩放位数

  uint64_t max_payload_=TCPConfig::MAX_PAYLOAD_SIZE;  // 最大段负载字节数

    // 设置 RTO 上限并启用自适应 RTO
void set_rto_max(uint64_t rto_us){rto_max_us_=rto_us;rto_adaptive_=true;}

    // 设置初始拥塞窗口
void set_initial_cwnd(uint64_t v){cwnd_=v;}

    // 开关 pacing 并重置令牌
void set_pace(bool v){pace_on_=v;pace_tokens_=cwnd_;}

    // 启用数据面；v 为 true 时切到标准模式参数基线
void set_std_mode(bool v);
  bool std_mode() const {return std_mode_;}

    // 绑定外部零拷贝发送缓冲区
void set_ext_source(const char* base, uint64_t len){ext_src_=std::span<const char>(base, size_t(len));}

  /* push 和 tick 方法可用来发送消息的 transmit 函数类型 */
  using TransmitFunction=std::function<void(const TCPSenderMessage&)>;

  /* 生成一个空的 TCPSenderMessage */
  TCPSenderMessage make_empty_message() const;

  /* 接收并处理来自对端接收端的 TCPReceiverMessage */
void receive(const TCPReceiverMessage& msg, const TransmitFunction& transmit={});

  /* 从出站字节流中推送字节（填窗口发段） */
  void push(const TransmitFunction& transmit);

  /* 自上次调用 tick() 以来，时间已流逝指定的微秒数 */
  void tick(uint64_t dt_us, const TransmitFunction& transmit);

    // 把线格式 32 位序号解回绝对序号
uint64_t unwrap_wire_seq(uint32_t raw) const { return Wrap32 {raw}.unwrap(isn_, next_abs_); }

    // 访问器
  // 返回在途未确认字节数
uint64_t sequence_numbers_in_flight() const;  // 测试用：还有多少个序号在途（已发未确认）？
    // 返回连续 RTO 次数
uint64_t consecutive_retransmissions() const;  // 测试用：连续重传发生了多少次？
    // 返回总重传次数
uint64_t total_retransmissions() const {return total_retx_;}
    // 返回平滑 RTT
uint64_t srtt_us() const {return srtt_def_(0);}
    // 返回最小 RTT
uint64_t rtt_min_us() const {return rtt_min_us_;}
    // 返回 FIN 是否已发送
bool fin_sent() const {return fin_sent_;}
  const Writer& writer() const {return input_.writer();}
  Writer& writer(){return input_.writer();}
  const Reader& reader() const {return input_.reader();}

    // 返回本次是否触发 RTO
bool rto_fired() const {return rto_fired_;}
    // 清除 RTO 触发标记
void clear_rto_fired(){rto_fired_=false;}
    // 重传所有在途段，用于测试
void retx_all(const TransmitFunction& t){for(auto& e : segs_){t(e.msg);}}
  bool cc_loss_is_congestion_(uint64_t ack_edge=0);
  void cc_loss_punish_(uint64_t ack_edge=0);

  // 统计计数
  uint64_t rtt_sum_us_=0, rtt_samples_=0;  // RTT 累计值(us) / 样本数

  uint64_t pipe_sacked_=0;  // SACK 已确认但未累计确认的字节数
  uint64_t last_rto_acked_=~0ULL;  // 上次 RTO 时的确认点
  uint64_t rack_high_=0;  // RACK 已送达右缘
  uint64_t rack_xmit_us_=0;  // 右缘段的发送时刻
  uint64_t stall_us_=0;  // 无确认进展时长(us)
  uint64_t last_probe_us_=0;  // 上次 TLP 探针时刻(us)
  uint32_t tlp_probes_=0;  // 当前已发 TLP 探针数

private:
  // 返回底层读端
Reader& reader(){return input_.reader();}

  // 基本流与序号状态
  ByteStream input_;
  Wrap32 isn_;
  uint64_t initial_rto_us_;
  uint64_t acked_abs_=0;  // 累计确认绝对序号（abs）
  uint64_t next_abs_=0;  // 下一个新段绝对序号（abs）
  uint64_t window_size_=1;  // 对端通告窗口字节数
  uint64_t wl_ack_abs_=0;  // 最近一次被接受的窗口更新所对应的确认点（窗口更新定锚校验）
  bool wl_valid_=false;  // 是否已接受过窗口更新
  bool fin_sent_=false;  // FIN 已随段发出

  uint64_t now_us_=1;  // 虚拟单调时钟（us），仅由 tick(dt_us) 推进
  // 发送段记录与候选重传队列
  struct SegEntry {
    uint64_t end {};  // 结束序号abs
    TCPSenderMessage msg {};  // 待发送报文
    uint64_t sent_us {};  // 最近发送时刻(us)
    uint64_t deliv {};  // 发送时已送达字节基准
    uint64_t retx_cnt {};  // 已重传次数
    bool dead {};  // 段已被 SACK 覆盖
  };
  std::deque<SegEntry> segs_ {};  // 已发送段队列（按结束序号升序）
  void record_rate_sample(const SegEntry& seg, uint64_t now_us);  // 采样单段送达速率
  void handle_ack(uint64_t new_acked, const TCPReceiverMessage& msg, uint64_t rate_now_us, const TransmitFunction& transmit);
  void handle_sack(const TCPReceiverMessage& msg, uint64_t new_acked, uint64_t ack_delta, uint64_t rate_now_us, const TransmitFunction& transmit);

  // BBR 送达字节与带宽采样
  uint64_t delivered_abs_ {};  // BBR 累计送达字节
  std::map<uint64_t,uint64_t> deliv_sacked_ {};  // 已送达但未累计确认区间
  std::deque<std::pair<uint64_t,uint64_t>> bw_samples_ {};  // 带宽采样窗口

  // RTO 与重传状态
  uint64_t rto_us_={initial_rto_us_};  // 当前 RTO 时长(us)

  uint64_t rto_max_us_=~0ULL;  // RTO 上限(us)
  bool rto_adaptive_=false;  // 启用自适应 RTO
  uint64_t rto_elapsed_us_=0;  // RTO 已计时时长(us)
  bool rto_running_=false;  // RTO 计时运行中
  uint64_t consec_retx_=0;  // 连续 RTO 次数
  uint64_t total_retx_=0;  // 总重传段数

  bool rto_fired_=false;  // 本次 tick 触发过 RTO

  std::span<const char> ext_src_ {};  // 外部零拷贝发送内存
  uint64_t ext_taken_=0;  // 外部内存已消费字节

  // 丢包恢复状态
  uint8_t dup_acks_=0;  // 连续重复 ACK 数
  bool in_fast_recovery_=false;  // 快速恢复标记
  uint64_t hole_retx_edge_=0;  // 同一洞不重复补发的边界
  uint64_t hole_rescan_us_=0;  // 被重排保护期挡下的洞段最早复查时刻(us)
  uint64_t hole_rescan_limit_=0;  // 洞段复查右边界

  // BBR 状态机与增益控制
  uint64_t gain_cc_=2885;  // 当前 pacing 增益（千分比）
  uint64_t gain_cc_us_=0;  // 上次增益刷新时刻(us)
  uint64_t startup_drain_until_us_=0;  // Startup 排水截止时刻(us)
  bool first_loss_=true;  // 尚未处理首次丢包
  uint64_t probe_wait_=0;  // ProbeBW 巡航拍数
  uint64_t probe_round_=0;  // ProbeBW 阶段 0巡航 1探测 2排水
  uint64_t retx_cap_=0;  // 单段重传次数上限(0不限)

  // 发送额度与带宽估计
  uint64_t send_quota_=0;  // 当前发送额度（按窗口与未确认在途字节实时重算）

  uint64_t bw_max_bps_=0;  // 最近窗口峰值带宽(B/s)

  uint64_t bw_prev_=0;  // 上一轮带宽峰值
  uint64_t bw_epoch_us_=0;  // 带宽统计轮开始时刻(us)
  int bw_flat_rounds_=0;  // 带宽无增长连续轮数
  bool startup_=true;  // Startup 阶段
  bool drain_=false;  // Drain 阶段
  struct RetxEntry {uint64_t seg_start;};
  std::deque<RetxEntry> retx_q_;  // 待重传队列
  std::unordered_set<uint64_t> retx_q_set_;  // 待重传去重集合
  // 查询段是否已在待重传队列
bool retx_q_has(uint64_t st) const {return retx_q_set_.find(st)!=retx_q_set_.end();}
  // 登记待重传段（自动去重）
void retx_q_push(uint64_t st) {
    if(retx_q_set_.insert(st).second){retx_q_.push_back({st});}
  }
  // 弹出队首待重传段
void retx_q_pop_front() {
    if(retx_q_.empty()){return;}
    retx_q_set_.erase(retx_q_.front().seg_start);
    retx_q_.pop_front();
  }
  // 从待重传队列移除指定起点（段被合并或删除时清理）
void retx_q_erase(uint64_t st) {
    retx_q_set_.erase(st);
    for(auto it=retx_q_.begin(); it!=retx_q_.end();){
      if(it->seg_start==st){it=retx_q_.erase(it);}else{++it;}
    }
  }
  // 裁剪段头后同步更新待重传起点
void retx_q_rename(uint64_t old_st, uint64_t new_st) {
    if(old_st==new_st){return;}
    if(retx_q_set_.find(old_st)==retx_q_set_.end()){return;}
    retx_q_set_.erase(old_st);
    if(retx_q_set_.count(new_st)){  // 新起点已在队列中：丢弃旧条目，避免同一段排队两次
      retx_q_erase(old_st);
      return;
    }
    retx_q_set_.insert(new_st);
    for(auto& e : retx_q_){if(e.seg_start==old_st){e.seg_start=new_st;break;}}
  }

  // 把 [new_acked, hole_limit) 内已过重排保护期的段登记进重传队列，返回仍需复查的最早时刻（0 表示无）
  uint64_t queue_hole_retx_(uint64_t new_acked, uint64_t hole_limit, uint64_t supp) {
    uint64_t next_us=0;
    for(size_t q=0; q<segs_.size(); ++q){
      const uint64_t seg_begin=segs_[q].end-segs_[q].msg.sequence_length();
      if(seg_begin>=hole_limit){break;}
      if(segs_[q].end<=new_acked){continue;}
      if(retx_q_has(seg_begin) or (retx_cap_ and segs_[q].retx_cnt>=retx_cap_)){continue;}
      if(segs_[q].sent_us and now_us_-segs_[q].sent_us<supp){
        const uint64_t t=segs_[q].sent_us+supp;
        if(next_us==0 or t<next_us){next_us=t;}
        continue;
      }
      retx_q_push(seg_begin);
    }
    return next_us;
  }

  // 按起点二分查找发送段
size_t find_seg_by_start(uint64_t st) const {
    size_t lo=0, hi=segs_.size();
    while(lo<hi){
      const size_t mid=lo+(hi-lo)/2;
      const uint64_t sb=segs_[mid].end-segs_[mid].msg.sequence_length();
      if(sb<st){lo=mid+1;} else {hi=mid;}
    }
    if(lo<segs_.size() && segs_[lo].end-segs_[lo].msg.sequence_length()==st){return lo;}
    return segs_.size();
  }
  uint64_t cwnd_=max_payload_;  // 派生的拥塞窗口
  bool cwnd_init_=false;  // 数据面拥塞窗口已启用
  bool std_mode_ {false};  // 标准数据面模式
  bool pace_on_{};  // 启用令牌桶 pacing
  uint64_t pace_tokens_{};  // 当前 pacing 令牌字节
  uint64_t pace_frac_{};  // pacing 回补的亚字节余数（分子单位 1e-6 字节）

  uint64_t rtt_min_us_ {~0ull};  // 观测到的最小 RTT(us)

  // RTT 统计
  uint64_t ewma_srtt_ {0};  // 平滑 RTT
  uint64_t ewma_var_ {0};  // RTT 偏差 EWMA

  const bool ewma_on_ {getenv("TCPSTACK_EWMA")!=nullptr};  // 启用 EWMA RTT
  // 返回平滑 RTT，无样本时取默认值
uint64_t srtt_def_(uint64_t d) const {

    uint64_t s=ewma_srtt_? ewma_srtt_
                       : (rtt_samples_? rtt_sum_us_/rtt_samples_ : 0);
    return s? s : d;
  }
};
