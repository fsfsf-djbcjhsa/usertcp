// 重组器接口与状态
#pragma once

#include "byte_stream.hh"
#include <string_view>
#include <map>
using ll=uint64_t;

class Reassembler
{
public:

  // 构造重组器，向给定的 ByteStream 写入
  explicit Reassembler(ByteStream&& output) :
  output_(std::move(output)),
  buf_(output_.writer().available_capacity()),
  bits_((output_.writer().available_capacity()+63)/64, 0)
  {}

  // 插入（first_index，data，FIN）
  void insert(uint64_t first_index, std::string_view data, bool is_last_substring);

  // 尚未交付字节数
  uint64_t count_bytes_pending() const;
  uint64_t pending_ {0};  // 等待重组字节数

  // 访问输出流的 Reader（读端，给外部顾客用）
  Reader& reader() {return output_.reader();}
  const Reader& reader() const {return output_.reader();}
  // 访问输出流的 Writer，但只读（外部不许写）
  const Writer& writer() const {return output_.writer();}

  // 跳过指定长度并重启重组状态
void skip(uint64_t len, bool fin)
  {
    {
      const ll cap=(ll)buf_.size();
      if(cap){
        // 位图只有 cap 个槽：超过一圈的清除量按一圈处理，避免越界写 bits_
        const ll len_cap=(ll)len>cap ? cap : (ll)len;
        const ll a=(ll)(scan_%cap), e=a+len_cap;
        auto clr=[&](ll s,ll t){
          for(ll w=s>>6;w<=((t-1)>>6);++w){
            uint64_t mask=~0ULL;
            if((s>>6)==w){mask&=~0ULL<<(s&63);}
            if(((t-1)>>6)==w){mask&=~0ULL>>(63-((t-1)&63));}
            uint64_t hit=bits_[w]&mask;
            if(hit){pending_-=__builtin_popcountll(hit);bits_[w]&=~mask;}
          }
        };
        if(e<=cap){if(e>a){clr(a,e);}}
        else{clr(a,cap);if(e-cap>0){clr(0,e-cap);}}
      }
    }
    output_.writer().skip(len);
    scan_+=len;
    sack_.erase(sack_.begin(),sack_.lower_bound(scan_));
    if (fin) {
      output_.writer().close();
      last_=true;
      end_=scan_;
    }
  }

  std::map<uint64_t, uint64_t> sack_ {};  // 已收乱序区间

private:
  // 标位图（a，b，set）不跨字
  void mark_range_(uint64_t a, uint64_t b, bool set);
  // 处理位图（起始，长度，set）可跨尾
  void ring_mark_(uint64_t slot, uint64_t len, bool set);
  // 写入buf_（起始，长度，src）可跨尾
  void ring_copy_in_(uint64_t slot, uint64_t len, const char* src);
  // 从buf_读出（起始，长度）可跨尾
  std::string ring_copy_out_(uint64_t slot, uint64_t len) const;
  // 交付scan_后的连续已收数据
  void deliver_contiguous_();
  // 合并SACK区间（lo，hi）
  void merge_sack_(uint64_t lo, uint64_t hi);

  ByteStream output_;  // 输出字节流
  std::vector<char> buf_;  // 重组环形缓冲
  std::vector<uint64_t> bits_;  // 已接收位图
  uint64_t scan_=0;  // 下一个待交付序号（abs）
  uint64_t end_=0;  // 流的终点下标
  bool last_=false;  // 已收到 FIN
};
