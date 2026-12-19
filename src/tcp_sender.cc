#include "tcp_sender.hh"

#include "debug.hh"
#include "tcp_config.hh"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>

// TCP 发送端
using namespace std;

// 返回在途未确认字节数
uint64_t TCPSender::sequence_numbers_in_flight() const
{
  return next_abs_-acked_abs_;
}

// 返回连续 RTO 次数
uint64_t TCPSender::consecutive_retransmissions() const
{
  return consec_retx_;
}

// 启用数据面；v 为 true 时切到标准模式：1460 字节段、pacing、发送额度与 BBR 控制
void TCPSender::set_std_mode(bool v)
{
  std_mode_=v;
  cwnd_init_=true;
  if(v){
    max_payload_=1460;
    cwnd_=1460*(getenv("TCPSTACK_BIGIW")?41:10);
    pace_on_=true;
    {const char* rc=getenv("TCPSTACK_RETX_CAP");retx_cap_= rc? strtoull(rc,nullptr,10) : 0;}
    send_quota_=0;
    pace_tokens_=cwnd_;
  }
}

// 发送（data）
void TCPSender::push(const TransmitFunction& transmit)
{
  const uint64_t cap=window_size_==0 ? 1 : window_size_;
  uint64_t retx_quota=0;
  if(cwnd_init_){
    // 按窗口与未确认字节实时重算发送额度：待重传段视为已丢失、不计入在途，
    // 避免 cwnd 收缩或重传后额度只减不补、窗口与重传被卡死
    const uint64_t quota_limit=min(cwnd_,cap);
    uint64_t sacked=0;
    for(const auto& [lo, hi] : deliv_sacked_){
      const uint64_t a=lo>acked_abs_?lo:acked_abs_;
      const uint64_t b=hi<next_abs_?hi:next_abs_;
      if(b>a){sacked+=b-a;}
    }
    const uint64_t inflight=next_abs_>acked_abs_?next_abs_-acked_abs_:0;
    const uint64_t unsacked=inflight>sacked?inflight-sacked:0;
    uint64_t pending=0;
    for(const auto& e : retx_q_){
      const size_t qi=find_seg_by_start(e.seg_start);
      if(qi<segs_.size()){pending+=segs_[qi].msg.sequence_length();}
    }
    const uint64_t eff_inflight=unsacked>pending?unsacked-pending:0;
    const uint64_t cwnd_quota=quota_limit>eff_inflight?quota_limit-eff_inflight:0;
    // 窗口右沿硬约束：未确认序号空间不得超过 acked_abs_+cap（cap 对零窗口保留 1 字节探测位）。
    // SACK/待重传只能从 cwnd 侧管道占用里扣除，不能放宽对端通告窗口。
    const uint64_t edge=acked_abs_+cap;
    const uint64_t wnd_quota=edge>next_abs_?edge-next_abs_:0;
    retx_quota=cwnd_quota;
    send_quota_=min(cwnd_quota,wnd_quota);
  } else {
    // 非标准模式（TUN 直通路径）：额度直接按「对端通告窗口 − 在途」推导，
    // 与旧引擎 send_win 口径一致，避免窗口重开时额度重复累积导致超窗发送
    const uint64_t inflight=next_abs_>acked_abs_ ? next_abs_-acked_abs_ : 0;
    send_quota_=cap>inflight ? cap-inflight : 0;
    retx_quota=send_quota_;
  }
  uint64_t quota=send_quota_;

  while(!retx_q_.empty()){
    const uint64_t sb=retx_q_.front().seg_start;
    if(sb<acked_abs_){retx_q_pop_front();continue;}
    const size_t q=find_seg_by_start(sb);
    if(q==segs_.size()){retx_q_pop_front();continue;}
    TCPSenderMessage& rm=segs_[q].msg;
    const uint64_t rlen=rm.sequence_length();
    if(rlen>retx_quota){break;}
    if(pace_on_ && pace_tokens_<rlen){break;}
    transmit(rm);
    segs_[q].sent_us=now_us_;
    ++segs_[q].retx_cnt;++total_retx_;
    retx_quota-=rlen;
    quota=quota>rlen?quota-rlen:0;
    if(pace_on_){pace_tokens_=pace_tokens_>rlen?pace_tokens_-rlen:0;}
    retx_q_pop_front();
    if(not rto_running_){rto_running_=true;rto_elapsed_us_=0;}
  }
  if(!retx_q_.empty()){return;}

  while(quota>0){
    uint64_t room=quota;
    uint64_t seg_max=max_payload_;
    if(next_abs_==0){
      room=room>0?room-1:0;
      seg_max=seg_max>0?seg_max-1:0;
    }
    const uint64_t buffered=ext_src_.empty() ? input_.reader().bytes_buffered()
                                               : (ext_src_.size()-ext_taken_);
    const uint64_t len=min({seg_max,buffered,room});
    const bool src_done=ext_src_.empty()
                            ? (writer().is_closed()&&reader().bytes_buffered()<=len)
                            : (ext_taken_+len>=ext_src_.size());
    const uint64_t base_need=len+(next_abs_==0 ? 1 : 0);
    const bool want_fin=(src_done&&len<room&&!fin_sent_&&base_need<quota);
    if(len==0&&next_abs_!=0&&!want_fin){break;}
    const uint64_t need=base_need+(want_fin ? 1 : 0);
    if(need>quota){break;}
    if(pace_on_ && pace_tokens_<need){break;}
    TCPSenderMessage msg;
    msg.SYN=(next_abs_==0);
    msg.seqno=Wrap32::wrap(next_abs_,isn_);  // 绝对序号+ISN -> seqno
    msg.RST=reader().has_error();
    msg.FIN=want_fin;
    if(not ext_src_.empty()){
      msg.ext_payload=std::string_view(ext_src_.data()+ext_taken_,len);
      ext_taken_+=len;
    } else {
      read(reader(),len,msg.payload);
    }
    quota-=need;
    if(pace_on_){pace_tokens_-=need;}
    transmit(msg);
    stall_us_=0;
    if(msg.FIN){fin_sent_=true;}
    next_abs_=next_abs_+need;
    SegEntry entry;
    entry.end=next_abs_;
    entry.msg=std::move(msg);
    entry.sent_us=now_us_;
    entry.deliv=delivered_abs_;
    segs_.push_back(std::move(entry));
    if(!rto_running_){rto_running_=true;rto_elapsed_us_=0;}
  }
}

//测量bw（记录，时间）
void TCPSender::record_rate_sample(const SegEntry& seg, uint64_t now_us)
{
  const uint64_t sent_us=seg.sent_us;
  const uint64_t min_dt_us=max<uint64_t>(1000,(rtt_min_us_!=~0ull && rtt_min_us_>0)? rtt_min_us_/2 : 0);
  const uint64_t dt_us=(now_us>sent_us)?(now_us-sent_us):0;
  if(seg.retx_cnt==0 && sent_us>0 && dt_us>=min_dt_us && delivered_abs_>seg.deliv){
    const uint64_t inst=max<uint64_t>((delivered_abs_-seg.deliv)*1000000/dt_us,1);
    while(!bw_samples_.empty() && bw_samples_.back().second<=inst){bw_samples_.pop_back();}
    bw_samples_.emplace_back(now_us,inst);
    const uint64_t win_us=10*((rtt_min_us_!=~0ull && rtt_min_us_>0)? rtt_min_us_ : (uint64_t)100000);
    while(!bw_samples_.empty() && now_us>bw_samples_.front().first+win_us){bw_samples_.pop_front();}
    bw_max_bps_=bw_samples_.empty()? inst : bw_samples_.front().second;
  }
}

// 生成空报文
TCPSenderMessage TCPSender::make_empty_message() const
{
  TCPSenderMessage msg;
  msg.seqno=Wrap32::wrap(next_abs_, isn_);  // 绝对序号+ISN -> seqno
  msg.RST=writer().has_error();  // 流出错 -> RST
  return msg;
}

// 接收判定
void TCPSender::receive(const TCPReceiverMessage& msg, const TransmitFunction& transmit)
{
  const uint64_t rate_now_us=now_us_;
  if(msg.RST){writer().set_error();}  // 对端报RST -> 本端流置错
  if(!msg.ackno.has_value()){
    // 无确认号的窗口通告（如对端 SYN）：无确认点可定锚，窗口值直接生效
    window_size_=(uint64_t)msg.window_size << window_shift;
    return;
  }
  const uint64_t new_acked=msg.ackno.value().unwrap(isn_,next_abs_);
  if(new_acked>next_abs_){return;}  // 超前确认,整张回执丢弃
  // 窗口字段随 ACK 序号定锚：只接受不早于上次窗口更新确认点的 ACK 带来的窗口，
  // 避免乱序/重复 ACK 把旧的大窗口值贴到新确认点上造成超窗发送
  if(!wl_valid_ or new_acked>=wl_ack_abs_){
    window_size_=(uint64_t)msg.window_size << window_shift;
    wl_ack_abs_=new_acked;
    wl_valid_=true;
  }
  handle_ack(new_acked,msg,rate_now_us,transmit);
}

// 处理累计 ACK
void TCPSender::handle_ack(uint64_t new_acked, const TCPReceiverMessage& msg, uint64_t rate_now_us, const TransmitFunction& transmit)
{
  uint64_t ack_delta=0;
  if(new_acked>acked_abs_){
    const uint64_t old_acked=acked_abs_;
    uint64_t covered=0;
    for(auto it=deliv_sacked_.begin();it!=deliv_sacked_.end()&&it->first<new_acked;){
      const uint64_t a=it->first>old_acked?it->first:old_acked;
      const uint64_t b=it->second<new_acked?it->second:new_acked;
      if(b>a){covered+=b-a;}
      if(it->second<=new_acked){it=deliv_sacked_.erase(it);}
      else{const uint64_t right=it->second;deliv_sacked_.erase(it);deliv_sacked_[new_acked]=right;break;}
    }
    ack_delta=(new_acked-old_acked)-covered;
  }
  handle_sack(msg,new_acked,ack_delta,rate_now_us,transmit);
  if(new_acked<=acked_abs_){
    if(new_acked==acked_abs_ and not segs_.empty() and transmit and not in_fast_recovery_ and msg.sack_.empty()){
      if(++dup_acks_>=3){
        if(std_mode_){cc_loss_punish_();}
        if(pace_on_){pace_tokens_=min<uint64_t>(pace_tokens_, cwnd_);}
        dup_acks_=0;
        in_fast_recovery_=true;
      }
    }
    return;
  }

  if(cwnd_init_){
    const uint64_t delivered=new_acked-acked_abs_;
    if(bw_max_bps_>0){
      const uint64_t cap=2*bw_max_bps_*(rtt_min_us_!=~0ull&&rtt_min_us_>0?rtt_min_us_:100000)/1000000
                         +4*max_payload_;
      if(cwnd_>cap){cwnd_=cap;}
    }
    if(!pace_on_ || bw_max_bps_==0){cwnd_+=delivered;}
  }
  dup_acks_=0;
  tlp_probes_=0;
  in_fast_recovery_=false;
  acked_abs_=new_acked;
  last_probe_us_=0;
  stall_us_=0;
  if(rack_high_&&rack_high_<=acked_abs_){rack_high_=0;rack_xmit_us_=0;}

  int hi=(int)(partition_point(segs_.begin(),segs_.end(),[&](const SegEntry& e){return e.end<=acked_abs_;})-segs_.begin());
  {
    const uint64_t now=now_us_;
    for(int k=0; k<hi; ++k){
      if(segs_[k].retx_cnt){continue;}  // 重传段按 Karn 排除
      const uint64_t rtt=now-segs_[k].sent_us;
      rtt_sum_us_+=rtt; ++rtt_samples_;
      if(rtt<rtt_min_us_){rtt_min_us_=rtt;}
      if(ewma_on_||std_mode_){
        if(ewma_srtt_==0){ewma_srtt_=rtt;ewma_var_=rtt/2;}
        else {
          const uint64_t dev=ewma_srtt_>rtt ? ewma_srtt_-rtt : rtt-ewma_srtt_;
          ewma_var_=(ewma_var_*3+dev)/4;
          ewma_srtt_=(ewma_srtt_*7+rtt)/8;
        }
      }
    }
    if(cwnd_init_ && hi>0){
      for(int k=0; k<hi; ++k){record_rate_sample(segs_[k],rate_now_us);}
    }
  }
  segs_.erase(segs_.begin(), segs_.begin()+hi);
  if(segs_.empty()){rto_running_=false;}
  {
    if(std_mode_){

      const uint64_t srtt=srtt_def_(1000000);
      const uint64_t floor_us=sender_config().rto_floor_us;
      const uint64_t cap_us=std::min<uint64_t>(rto_max_us_, 120000000);
      rto_us_=std::max<uint64_t>(floor_us, std::min<uint64_t>(cap_us, srtt+4*ewma_var_));
    } else if(rto_adaptive_ and (ewma_on_ ? (ewma_srtt_ or rtt_samples_) : (bool)rtt_samples_)){
      const uint64_t srtt=srtt_def_(30000);
      if(ewma_on_){rto_us_=std::max<uint64_t>(10000, std::min<uint64_t>(rto_max_us_, srtt+4*ewma_var_));}
      else {rto_us_=std::max<uint64_t>(5000, std::min<uint64_t>(rto_max_us_, 2*srtt));}
    } else {
      rto_us_=initial_rto_us_;
    }
    rto_elapsed_us_=0;
    consec_retx_=0;
  }
}

// 处理 SACK
void TCPSender::handle_sack(const TCPReceiverMessage& msg, uint64_t new_acked, uint64_t ack_delta, uint64_t rate_now_us, const TransmitFunction& transmit)
{
  if(new_acked<acked_abs_){return;}  // 过期 ACK 的 SACK 信息不采信，避免已累计确认区间被重复计入 delivered
  uint64_t sack_delta=0, sack_high=0;
  pipe_sacked_=0;
  uint64_t cursor=new_acked;
  uint64_t hole_start=~0ULL;
  for(const auto& [k, v] : msg.sack_){
    if(k>=next_abs_){continue;}  // 越过发送右缘的块整块忽略
    const uint64_t v_hi=v<next_abs_?v:next_abs_;
    if(v_hi<=k){continue;}
    if(v_hi>sack_high){sack_high=v_hi;}
    if(k<hole_start){hole_start=k;}
    const uint64_t pipe_lo=max(k,cursor), pipe_hi=v_hi;
    if(pipe_lo<pipe_hi){pipe_sacked_+=pipe_hi-pipe_lo;cursor=pipe_hi;}
    const uint64_t lo=k>new_acked?k:new_acked, hi=v_hi;
    if(lo<hi){
      auto it=deliv_sacked_.lower_bound(lo);
      if(it!=deliv_sacked_.begin()){auto p=std::prev(it);if(p->second>=lo){it=p;}}
      uint64_t covered=0, nlo=lo, nhi=hi;
      while(it!=deliv_sacked_.end()&&it->first<=nhi){
        const uint64_t a=it->first>lo?it->first:lo, b=it->second<hi?it->second:hi;
        if(b>a){covered+=b-a;}
        if(it->first<nlo){nlo=it->first;}
        if(it->second>nhi){nhi=it->second;}
        it=deliv_sacked_.erase(it);
      }
      deliv_sacked_[nlo]=nhi;
      sack_delta+=(hi-lo)-covered;
    }
  }
  const uint64_t deliv_new=ack_delta+sack_delta;
  delivered_abs_+=deliv_new;
  if(hole_start!=~0ULL){
    uint64_t rack_right_us=0;
    {
      const auto it=partition_point(segs_.begin(),segs_.end(),[&](const SegEntry& e){return e.end<sack_high;});
      if(it!=segs_.end()&&it->end==sack_high){rack_right_us=it->sent_us;}
    }
    bool any_dead=false;
    for(auto& [k, v] : msg.sack_){
      for(size_t i=0; i<segs_.size(); ++i){
        if(segs_[i].dead){continue;}
        uint64_t seg_end=segs_[i].end;
        TCPSenderMessage& seg=segs_[i].msg;
        uint64_t seg_begin=seg_end-seg.sequence_length();
        if(seg_end<=k||seg_begin>=v){continue;}
        if(seg_begin>=k&&seg_end<=v){
          if(cwnd_init_){record_rate_sample(segs_[i],rate_now_us);}
          if(retx_q_has(seg_begin)){retx_q_erase(seg_begin);}  // 段被 SACK 整段覆盖，同步清理待重传项
          segs_[i].dead=true;
          any_dead=true;
          continue;
        }
        if(seg.SYN||seg.FIN){continue;}
        const uint64_t min_cut=max_payload_/2;
        if(seg_begin<k&&seg_end<=v){
          if(k-seg_begin>=min_cut){
            if(not seg.ext_payload.empty()){seg.ext_payload=std::string_view(seg.ext_payload.data(), k-seg_begin);}
            else {seg.payload.resize(k-seg_begin);}
            seg.seqno=Wrap32::wrap(seg_begin, isn_);
            segs_[i].end=k;
          }
          continue;
        }
        if(k<=seg_begin&&v<seg_end&&seg_end-v>=min_cut){
          const uint64_t cut_len=v-seg_begin;
          if(not seg.ext_payload.empty()){seg.ext_payload.remove_prefix(cut_len);}
          else {seg.payload.erase(0, cut_len);}
          seg.seqno=Wrap32::wrap(v, isn_);
          retx_q_rename(seg_begin, v);
        }
      }
    }
    if(any_dead){
      segs_.erase(remove_if(segs_.begin(),segs_.end(),[](const SegEntry& e){return e.dead;}),segs_.end());
    }
    if(sack_high>rack_high_){
      rack_high_=sack_high;
      if(rack_right_us){rack_xmit_us_=rack_right_us;}
    }

    if(new_acked>acked_abs_){hole_retx_edge_=0;hole_rescan_us_=0;}
    const bool batch_holes=std_mode_;
    const uint64_t hole_limit=batch_holes ? max(hole_start, sack_high) : hole_start;
    if(hole_start>new_acked&&hole_start!=hole_retx_edge_&&!segs_.empty()&&transmit){
      if(std_mode_){
        const uint64_t supp=max<uint64_t>(srtt_def_(100000),10000);
        hole_rescan_limit_=hole_limit;
        hole_rescan_us_=queue_hole_retx_(new_acked, hole_limit, supp);
      } else {
        for(size_t q=0; q<segs_.size(); ++q){
          const uint64_t seg_begin=segs_[q].end-segs_[q].msg.sequence_length();
          if(seg_begin>=hole_limit){break;}
          if(segs_[q].end<=new_acked){continue;}
          transmit(segs_[q].msg);
          segs_[q].sent_us=now_us_;
          ++segs_[q].retx_cnt;
          ++total_retx_;
          if(not batch_holes){break;}
        }
      }

      hole_retx_edge_=hole_limit;

      if(std_mode_){
        cc_loss_punish_(new_acked);
        if(pace_on_){pace_tokens_=min<uint64_t>(pace_tokens_, cwnd_);}
      }
    }
  }
}
// 判断丢包原因
bool TCPSender::cc_loss_is_congestion_(uint64_t ack_edge)
  {
    static const uint64_t loss_gate=[] {
      const char* e=getenv("TCPSTACK_LOSS_GATE");
      return e? (uint64_t)strtoull(e,nullptr,10)*1000 : (uint64_t)2000000;
    }();
    if(bw_max_bps_<=loss_gate){return true;}
    const uint64_t acked=ack_edge>acked_abs_?ack_edge:acked_abs_;
    const uint64_t raw=next_abs_>acked?next_abs_-acked:0;
    uint64_t sacked=0;
    for(const auto& [lo, hi] : deliv_sacked_){
      const uint64_t a=lo>acked?lo:acked, b=hi<next_abs_?hi:next_abs_;
      if(b>a){sacked+=b-a;}
    }
    const uint64_t infl=raw>sacked?raw-sacked:0;
    return cwnd_>0 && infl>=cwnd_;
  }

// 首次丢包若发生在 Startup 且排队膨胀，临时按 1× 排水两个 RTprop
void TCPSender::cc_loss_punish_(uint64_t ack_edge)
{
  // 非拥塞丢包不消耗首丢标记，等真正拥塞丢包再按首丢处理
  if(!cc_loss_is_congestion_(ack_edge)){return;}
  const bool first_loss=first_loss_;
  first_loss_=false;
  const uint64_t now=now_us_;
  if(first_loss && startup_ && rtt_min_us_!=~0ull && rtt_min_us_>0
     && srtt_def_(0) > rtt_min_us_+max<uint64_t>(10000, rtt_min_us_/10)){
    gain_cc_=1000;
    startup_drain_until_us_=now+2*max<uint64_t>(rtt_min_us_,20000);
  }
}

// 推进 pacing、Startup/Drain/ProbeBW 状态机和 TLP/RACK/RTO 计时（入参 us）
void TCPSender::tick(uint64_t dt_us, const TransmitFunction& transmit)
{
  now_us_+=dt_us;
  if(pace_on_){

    const uint64_t rtt_prop=(rtt_min_us_!=~0ull && rtt_min_us_>0)? rtt_min_us_ : max<uint64_t>(srtt_def_(30000),1);

    {
      const uint64_t now=now_us_;
      const uint64_t round=max<uint64_t>(srtt_def_(100000),50000);
      if(bw_epoch_us_==0){bw_epoch_us_=now;bw_prev_=bw_max_bps_;}
      else if(now>=bw_epoch_us_+round){

        if(bw_max_bps_>0 && bw_max_bps_*100>bw_prev_*125){bw_flat_rounds_=0;}
        else if(bw_max_bps_>0){++bw_flat_rounds_;}

        if(bw_flat_rounds_>=2){if(startup_){startup_=false;drain_=true;}}

        bw_prev_=std::max(bw_prev_,bw_max_bps_);
        bw_epoch_us_=now;
      }
    }

    uint64_t rate=1;

    if(bw_max_bps_>0){

      {
      const uint64_t gnow=now_us_;
      if(gain_cc_us_==0){gain_cc_us_=gnow;}

      const uint64_t gref=max<uint64_t>(rtt_prop,20000);
      if(gnow-gain_cc_us_>=gref){
        gain_cc_us_=gnow;
        if(startup_){

          if(gnow>=startup_drain_until_us_){gain_cc_=2885;}
        } else if(drain_){

          const uint64_t bdp=bw_max_bps_*rtt_prop/1000000;
          uint64_t qbytes=0;
          for(const auto& e : retx_q_){
            if(e.seg_start<acked_abs_){continue;}
            const size_t q=find_seg_by_start(e.seg_start);
            if(q<segs_.size()){qbytes+=segs_[q].msg.sequence_length();}
          }
          const uint64_t raw=next_abs_-acked_abs_;
          const uint64_t infl=(raw>pipe_sacked_+qbytes)?(raw-pipe_sacked_-qbytes):0;
          if(infl<=bdp){drain_=false;gain_cc_=1000;probe_wait_=0;probe_round_=0;}
          else {gain_cc_=750;}
        } else {

          if(probe_round_==1){probe_round_=2;gain_cc_=750;}
          else if(probe_round_==2){probe_round_=0;gain_cc_=1000;probe_wait_=0;}
          else if(probe_wait_<6){++probe_wait_;gain_cc_=1000;}
          else {probe_round_=1;gain_cc_=1250;}
        }
      }
      rate=max<uint64_t>(bw_max_bps_*gain_cc_/1000,1);
      // 速率下限：不低于 4×MSS/RTprop（与 cwnd 地板同源），避免极小带宽样本把发送拖入停滞
      rate=max<uint64_t>(rate, 4*max_payload_*1000000/max<uint64_t>(rtt_prop,1));

      static const uint64_t cwnd_gain=[] {
        const char* e=getenv("TCPSTACK_CWND_GAIN");
        return e? (uint64_t)strtoull(e,nullptr,10) : (uint64_t)130;
      }();

      const uint64_t eff_gain=(startup_||drain_) ? 100 : cwnd_gain;

      const uint64_t cwnd_base=(startup_||drain_) ? rate : bw_max_bps_;
      cwnd_=max<uint64_t>(cwnd_base*rtt_prop/1000000*eff_gain/100,4*max_payload_);
      }
    } else {
      rate=max<uint64_t>(cwnd_*1000000/rtt_prop,1);
    }

    static const uint64_t cap_mss=[] {
      const char* e=getenv("TCPSTACK_PACE_CAP");
      return e? (uint64_t)strtoull(e,nullptr,10) : (uint64_t)3;
    }();

    uint64_t cap_bytes=max<uint64_t>(cap_mss*max_payload_, rate/1000);
    const uint64_t cap=min<uint64_t>(cap_bytes, cwnd_);
    // 令牌回补按亚字节余数累积：dt_us*rate 常小于 1e6，直接整除会被截成 0 导致令牌永不回补
    if(dt_us>0){
      const uint64_t secs=dt_us/1000000, rem_us=dt_us%1000000;
      uint64_t grow=secs*rate;
      const uint64_t sub=rem_us*rate;
      grow+=sub/1000000;
      pace_frac_+=sub%1000000;
      if(pace_frac_>=1000000){pace_frac_-=1000000;++grow;}
      pace_tokens_=min<uint64_t>(pace_tokens_+grow, cap);
    }
  }
  // TLP/RACK/RTO 计时与探针
  if(!rto_running_||segs_.empty()){return;}
  rto_elapsed_us_+=dt_us;
  stall_us_+=dt_us;
  last_probe_us_=min<uint64_t>(last_probe_us_+dt_us, 1ULL<<40);

  const uint64_t srtt=srtt_def_(50000);

  {

    const uint64_t thr=std_mode_ ? std::max<uint64_t>(20000, std::min<uint64_t>(srtt+srtt/2, rto_us_*2/5))
                                 : std::max<uint64_t>(20000, srtt+srtt/2);
    const uint64_t now=now_us_;
    if(cwnd_init_ && window_size_>0 && rto_elapsed_us_<rto_us_&&stall_us_>=thr&&last_probe_us_>=thr){
      // TLP 探针重传最老未确认段，同样过 pacing 令牌闸门并计入总重传
      const uint64_t plen=segs_[0].msg.sequence_length();
      if(not pace_on_ or pace_tokens_>=plen){
        if(pace_on_){pace_tokens_-=plen;}
        transmit(segs_[0].msg);
        segs_[0].sent_us=now;
        ++segs_[0].retx_cnt;
        ++total_retx_;
        last_probe_us_=0;

        if(++tlp_probes_<=2){rto_elapsed_us_=0;}
      }
    }
  }

  // RACK-lite：按发送时间判丢，每个 tick 最多补发 3 段
  if(window_size_>0&&rto_elapsed_us_<rto_us_&&rack_high_>acked_abs_){
    const uint64_t now=now_us_;
    const uint64_t grace=std::max<uint64_t>(10000, srtt_def_(50000)/4);
    size_t rack_fixed=0;

    const size_t rack_cap=3;
    for(size_t q=0; q<segs_.size() and rack_fixed<rack_cap; ++q){
      if(segs_[q].end>rack_high_){break;}

      if(rack_xmit_us_==0||segs_[q].sent_us+grace>=rack_xmit_us_){continue;}
      const uint64_t rlen=segs_[q].msg.sequence_length();
      if(pace_on_ and pace_tokens_<rlen){break;}
      if(pace_on_){pace_tokens_-=rlen;}
      ++rack_fixed;
      transmit(segs_[q].msg);
      segs_[q].sent_us=now;
      ++segs_[q].retx_cnt;
      ++total_retx_;
    }
  }

  // 被 supp 门限挡下的洞段：到复查时刻重新登记进重传队列
  if(std_mode_&&hole_rescan_us_>0&&now_us_>=hole_rescan_us_&&hole_rescan_limit_>acked_abs_&&!segs_.empty()){
    const uint64_t supp=max<uint64_t>(srtt_def_(100000),10000);
    hole_rescan_us_=queue_hole_retx_(acked_abs_, hole_rescan_limit_, supp);
  }

  if(cwnd_init_&&not std_mode_&&window_size_>0&&rto_elapsed_us_<rto_us_){
    const uint64_t now=now_us_;
    const uint64_t late=max<uint64_t>(srtt+srtt/2, 10000);
    size_t rescued=0;
    for(size_t q=0;q<segs_.size() and rescued<2;++q){
      if(segs_[q].retx_cnt==0 or segs_[q].retx_cnt>7){continue;}
      if(segs_[q].sent_us+late>now){continue;}
      const uint64_t rlen=segs_[q].msg.sequence_length();
      if(pace_on_ and pace_tokens_<rlen){break;}
      if(pace_on_){pace_tokens_-=rlen;}
      transmit(segs_[q].msg);
      segs_[q].sent_us=now;
      ++segs_[q].retx_cnt;
      ++total_retx_;
      ++rescued;
    }
  }
  // RTO：重传最老未确认段，退避并累计连续超时次数
  if(rto_elapsed_us_>=rto_us_){
    if(cwnd_init_ and next_abs_-acked_abs_>1){

      const bool fresh_rto=(acked_abs_!=last_rto_acked_);
      if(std_mode_){
        // std_mode 下 cwnd_ 由上方 pacing 块按 bw×RTprop×gain 派生，稳态不做窗口退让
        cc_loss_punish_();
      } else {
        cwnd_=max(max_payload_, fresh_rto ? cwnd_*3/4 : cwnd_/2);
      }
      last_rto_acked_=acked_abs_;
      if(pace_on_){pace_tokens_=min<uint64_t>(pace_tokens_, cwnd_);}
    }
    const uint64_t now=now_us_;
    if(window_size_==0){
      // 零窗口 persist：只发 1 字节探测，不计入连续重传上限（也不触发
      // rto_fired_ 的整窗重传），且不翻倍 RTO（0 窗口按 1 字节处理但不退避）
      TCPSenderMessage probe=segs_[0].msg;
      if(probe.ext_payload.size()>1){probe.ext_payload=probe.ext_payload.substr(0,1);}
      if(probe.payload.size()>1){probe.payload.resize(1);}
      if(probe.ext_payload.empty() and probe.payload.empty() and not probe.SYN and not probe.FIN){
        // 边界防护：无字节可截也无 SYN/FIN 的空段，退回标准零窗口保活（期望序号前 1 字节）
        TCPSenderMessage keep=make_empty_message();
        keep.seqno=Wrap32::wrap(acked_abs_>0 ? acked_abs_-1 : 0, isn_);
        transmit(keep);
        rto_elapsed_us_=0;
        stall_us_=0;
        last_probe_us_=0;
        return;
      }
      transmit(probe);
      segs_[0].sent_us=now;
      ++segs_[0].retx_cnt;
      ++total_retx_;
      rto_elapsed_us_=0;
      stall_us_=0;
      last_probe_us_=0;
      return;
    }
    transmit(segs_[0].msg);
    segs_[0].sent_us=now;
    ++segs_[0].retx_cnt;

    rto_elapsed_us_=0;
    stall_us_=0;
    last_probe_us_=0;
    ++consec_retx_;
    ++total_retx_;
    rto_fired_=true;

    rto_us_=std::min<uint64_t>(rto_max_us_, rto_us_*2);
    if(consec_retx_>TCPConfig::MAX_RETX_ATTEMPTS){

      reader().set_error();
      writer().set_error();
      transmit(make_empty_message());
      return;
    }
  }
}
