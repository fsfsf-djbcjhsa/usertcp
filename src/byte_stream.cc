// 内存字节流读写缓冲
#include "byte_stream.hh"
#include<vector>
#include<cstring>

using namespace std;

// 构造指定容量的字节流
ByteStream::ByteStream(uint64_t capacity):c(capacity), buf_(capacity)
{
}

// 写入字符串数据
void Writer::push(string data)
{
  push(string_view(data));
}

// 写入字符串视图数据
void Writer::push(string_view data)
{
  uint64_t len=data.size();
  len=min(len,c-(w-r));
  if(len>0){
    uint64_t base=w%c;
    uint64_t seg1=min(len,c-base);
    memcpy(buf_.data()+base, data.data(), seg1);
    memcpy(buf_.data(), data.data()+seg1, len-seg1);
    w+=len;
  }
}

// 跳过流尾 len 字节（等价于追加后立即丢弃）；已缓冲的未读数据留在队首
void Writer::skip(uint64_t len)
{
  const uint64_t b=w-r;
  if(len==0 || b==0 || c==0){
    w+=len;
    r+=len;
    return;
  }
  string tmp(b, '\0');
  const uint64_t old_pos=r%c, first=min(b, c-old_pos);
  memcpy(tmp.data(), buf_.data()+old_pos, first);
  if(first<b){memcpy(tmp.data()+first, buf_.data(), b-first);}
  w+=len;
  r+=len;
  const uint64_t pos=r%c, n1=min(b, c-pos);
  memcpy(buf_.data()+pos, tmp.data(), n1);
  if(n1<b){memcpy(buf_.data(), tmp.data()+n1, b-n1);}
}

// 关闭写端
void Writer::close()
{
  closed_=true;
}

// 返回写端是否关闭
bool Writer::is_closed() const
{
  return closed_;
}

// 返回剩余可写容量
uint64_t Writer::available_capacity() const
{
  return c-(w-r);
}

// 返回累计写入字节数
uint64_t Writer::bytes_pushed() const
{
  return w;
}

// 窥视当前可读数据
string_view Reader::peek() const
{
  if (c==0) {
    return {};
  }
  const char* start=buf_.data()+(r%c);
  uint64_t length  =min(w-r, c-r%c);
  return string_view(start, length);
}

// 消费指定长度数据
void Reader::pop(uint64_t len)
{
  uint64_t l=len;
  l=min(l,w-r);
  r+=l;
}

// 返回流是否读取完毕
bool Reader::is_finished() const
{
  return this->closed_&&(w==r);
}

// 返回当前缓冲字节数
uint64_t Reader::bytes_buffered() const
{
  return (w-r);
}

// 返回累计读取字节数
uint64_t Reader::bytes_popped() const
{
  return r;
}
