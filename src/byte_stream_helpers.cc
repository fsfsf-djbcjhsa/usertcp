// 字节流辅助函数
#include "byte_stream.hh"

#include <cstdint>
#include <stdexcept>

using namespace std;

// 从 Reader 读最多 max_len 字节到 out
void read(Reader& reader, uint64_t max_len, string& out)
{
  out.clear();

  while (reader.bytes_buffered() and out.size()<max_len) {
    auto view=reader.peek();

    if (view.empty()) {
      throw runtime_error("Reader::peek() returned empty string_view");
    }

    view=view.substr(0, max_len-out.size());  // 不超过 max_len
    out+=view;
    reader.pop(view.size());
  }
}

// 返回读端
Reader& ByteStream::reader()
{
  static_assert(sizeof(Reader)==sizeof(ByteStream),
                 "Please add member variables to the ByteStream base, not the ByteStream Reader.");

  return static_cast<Reader&>(*this);  // NOLINT(*-downcast)
}

// 返回只读读端
const Reader& ByteStream::reader() const
{
  static_assert(sizeof(Reader)==sizeof(ByteStream),
                 "Please add member variables to the ByteStream base, not the ByteStream Reader.");

  return static_cast<const Reader&>(*this);  // NOLINT(*-downcast)
}

// 返回写端
Writer& ByteStream::writer()
{
  static_assert(sizeof(Writer)==sizeof(ByteStream),
                 "Please add member variables to the ByteStream base, not the ByteStream Writer.");

  return static_cast<Writer&>(*this);  // NOLINT(*-downcast)
}

// 返回只读写端
const Writer& ByteStream::writer() const
{
  static_assert(sizeof(Writer)==sizeof(ByteStream),
                 "Please add member variables to the ByteStream base, not the ByteStream Writer.");

  return static_cast<const Writer&>(*this);  // NOLINT(*-downcast)
}
