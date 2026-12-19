// 重组器
#include "reassembler.hh"
#include "debug.hh"

using namespace std;
using ll=uint64_t;

//处理位图（起始位置，终止位置，0还是1）不越界
void Reassembler::mark_range_(uint64_t a, uint64_t b, bool set)
{
  if(a>=b || bits_.empty()){return;}
  for(ll w=a>>6; w<=((b-1)>>6); ++w){
    uint64_t mask=~0ULL;
    if((a>>6)==w){mask&=~0ULL<<(a&63);}
    if(((b-1)>>6)==w){mask&=~0ULL>>(63-((b-1)&63));}
    if(set){
      uint64_t fresh=mask&~bits_[w];
      if(fresh){pending_+=__builtin_popcountll(fresh);bits_[w]|=fresh;}
    } else {
      uint64_t hit=mask&bits_[w];
      if(hit){pending_-=__builtin_popcountll(hit);bits_[w]&=~mask;}
    }
  }
}

// 拆分区间并处理位图（起始位置，长度，0还是1）可越界
void Reassembler::ring_mark_(uint64_t slot, uint64_t len, bool set)
{
  const ll cap=(ll)buf_.size();
  if(cap==0 || len==0){return;}
  ll cur=(ll)(slot%cap), rem=(ll)len;
  while(rem>0){
    const ll chunk=min(rem, cap-cur);
    mark_range_(cur, cur+chunk, set);
    rem-=chunk;
    cur=0;
  }
}

// 写入buf_（起始位置，长度，data）可越界
void Reassembler::ring_copy_in_(uint64_t slot, uint64_t len, const char* src)
{
  const ll cap=(ll)buf_.size();
  if(cap==0 || len==0){return;}
  const ll pos=(ll)(slot%cap);
  const ll first=min((ll)len, cap-pos);
  __builtin_memcpy(&buf_[pos], src, first);
  if(first<(ll)len){__builtin_memcpy(&buf_[0], src+first, (ll)len-first);}
}

// 输出数据给字节流（起始位置，长度）可越界
string Reassembler::ring_copy_out_(uint64_t slot, uint64_t len) const
{
  string out(len, '\0');
  const ll cap=(ll)buf_.size();
  if(cap==0 || len==0){return out;}
  const ll pos=(ll)(slot%cap);
  const ll first=min((ll)len, cap-pos);
  __builtin_memcpy(out.data(), &buf_[pos], first);
  if(first<(ll)len){__builtin_memcpy(out.data()+first, &buf_[0], (ll)len-first);}
  return out;
}

// 合并 SACK 区间（左边界，右边界）
void Reassembler::merge_sack_(uint64_t lo, uint64_t hi)
{
  auto it=sack_.lower_bound(lo);
  if(it!=sack_.begin()){
    auto pv=prev(it);
    if(pv->second>=lo){
      lo=min(lo, pv->first);
      hi=max(hi, pv->second);
      sack_.erase(pv);
    }
  }
  while(it!=sack_.end() && it->first<=hi){
    hi=max(hi, it->second);
    it=sack_.erase(it);
  }
  if(hi>lo){sack_[lo]=hi;}
}

// 开始尝试将buf输入字节流
void Reassembler::deliver_contiguous_()
{
  const ll cap=(ll)buf_.size();
  if(cap==0 || pending_==0){return;}
  const ll start=(ll)(scan_%cap);
  ll idx=start, k=0;
  const ll lim=(ll)pending_;
  while(k<lim){
    const uint64_t masked=bits_[idx>>6]>>(idx&63);
    if(!(masked&1)){break;}
    ll run=(~masked==0)?(64-(idx&63)):(ll)__builtin_ctzll(~masked);
    if(k+run>lim){run=lim-k;}
    k+=run;
    idx=(idx+run)%cap;
    if(idx&63){break;}
  }
  if(k==0){return;}
  output_.writer().push(ring_copy_out_(start, k));
  ring_mark_(start, k, false);
  scan_+=(ll)k;
}

// 向buf中插入data（首位下标，data，FIN）
void Reassembler::insert(uint64_t first_index, string_view data, bool is_last_substring)
{
  const ll len=data.size();
  const ll avail=output_.writer().available_capacity();
  if(is_last_substring){last_=true;end_=max<uint64_t>(end_, first_index+len);}

  if(first_index<=scan_){
    const ll lo=(ll)scan_;
    const ll hi=min((ll)(first_index+len), (ll)scan_+avail);
    if(hi>lo){
      merge_sack_(lo, hi);
      output_.writer().push(data.substr(lo-first_index, hi-lo));
      ring_mark_(lo, hi-lo, false);
      scan_=hi;
      deliver_contiguous_();
    }
  } else {
    const ll lo=(ll)first_index;
    const ll hi=min((ll)scan_+avail, (ll)first_index+len);
    if(hi>lo){
      merge_sack_(lo, hi);
      const ll n=hi-lo;
      ring_copy_in_(lo, n, data.data()+(lo-(ll)first_index));
      ring_mark_(lo, n, true);
    }
  }

  sack_.erase(sack_.begin(), sack_.lower_bound(scan_));
  // FIN 可能停在已扫过的旧序号上（重复/畸形段）：scan_>=end_ 即视为流到终点
  if(last_ && scan_>=end_ && pending_==0){output_.writer().close();}
}

// 返回尚未交付的字节数
uint64_t Reassembler::count_bytes_pending() const
{
  return pending_;
}
