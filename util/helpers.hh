#pragma once

#include "ethernet_frame.hh"
#include "ipv4_datagram.hh"
#include "parser.hh"
#include "ref.hh"

#include <numeric>
#include <ranges>
#include <string>
#include <vector>

// 辅助函数：序列化任意对象（调用者无需自建 Serializer）
// 示例：```ethernet_frame.payload = serialize(internet_datagram);```
template<class T>
std::vector<Ref<std::string>> serialize(const T& obj)
{
  Serializer s;
  obj.serialize(s);
  return s.finish();
}

// 辅助函数：解析任意对象（调用者无需自建 Parser）。成功返回 true
// 示例：
//   ```
//   InternetDatagram internet_datagram;
//   if (parse(internet_datagram, ethernet_frame.payload)) {
//     /* 处理 internet_datagram */
//   }
//   ```
template<class T, typename... Targs>
[[nodiscard]] bool parse(T& obj, auto&& buffers, Targs&&... Fargs)
{
  Parser p {std::forward<decltype(buffers)>(buffers)};
  obj.parse(p, std::forward<Targs>(Fargs)...);
  return not p.has_error();
}

// 把一段缓冲区序列拼成一个字符串
std::string concat(std::ranges::range auto&& r)
{
  std::string ret;
  for (const auto& x : r) {
    ret.append(x);
  }
  return ret;
}

// 美化打印字符串（转义不可打印字符，可限制最大长度）
std::string pretty_print(std::string_view str, size_t max_length=32);

// 把以太网帧摘要成一个字符串
std::string summary(const EthernetFrame& frame);

// 显式拷贝（"克隆"）一个帧
inline EthernetFrame clone(const EthernetFrame& x)
{
  auto duplicate_payload=x.payload|std::views::transform([](auto& i) {return i.get();});
  return { x.header, {duplicate_payload.begin(), duplicate_payload.end()} };
}

inline InternetDatagram clone(const InternetDatagram& x)
{
  auto duplicate_payload=x.payload|std::views::transform([](auto& i) {return i.get();});
  return { x.header, {duplicate_payload.begin(), duplicate_payload.end()} };
}
