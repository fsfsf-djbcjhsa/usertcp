// 内存字节流接口
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class Reader;
class Writer;

class ByteStream
{
public:
  explicit ByteStream(uint64_t capacity);
  Reader& reader();
  const Reader& reader() const;
  Writer& writer();
  const Writer& writer() const;

  void set_error() {error_=true;}  // 标记这个流发生了错误
  bool has_error() const {return error_;}  // 这个流发生过错误吗？

protected:
  bool closed_=false;  // 写端已关闭
  bool error_ {};  // 错误标志
  uint64_t w=0,r=0,c=0;  // 写计数 / 读计数 / 当前缓存字节
  std::vector<char> buf_;  // 环形缓冲区
private:

};

class Writer : public ByteStream
{
public:
  void push(std::string data);  // 把数据推入流中，但只推入当前剩余容量允许的部分
  void push(std::string_view data);
  void close();  // 标记流到此结束。之后不会再有数据写入
  void skip(uint64_t len);

  bool is_closed() const;  // 流已经被关闭了吗？
  uint64_t available_capacity() const;  // 现在还能向流里推入多少字节？
  uint64_t bytes_pushed() const;  // 累计推入流中的字节总数
};

class Reader : public ByteStream
{
public:
  std::string_view peek() const;  // 窥视缓冲区中的下一批字节（只看不取）
  void pop(uint64_t len);  // 从缓冲区中移除 len 个字节
  bool is_finished() const;  // 流是否已结束（已关闭且全部读完）？
  uint64_t bytes_buffered() const;  // 当前缓冲的字节数（已推入但还没被读走）
  uint64_t bytes_popped() const;  // 累计从流中读走（弹出）的字节总数
};

/*
 * read: 辅助函数（框架已提供）：从 ByteStream 的 Reader 中窥视并弹出
 * 最多 max_len 个字节，装进字符串 out
 */
void read(Reader& reader, uint64_t max_len, std::string& out);
