#include "address.hh"

#include "exception.hh"

#include <array>
#include <cstring>
#include <linux/if_packet.h>
#include <memory>
#include <netdb.h>
#include <stdexcept>
#include <sys/socket.h>
#include <system_error>

using namespace std;

//! 把 Raw 转成 `sockaddr *`
Address::Raw::operator sockaddr*()
{
  return reinterpret_cast<sockaddr*>(&storage); // NOLINT(*-reinterpret-cast)
}

//! 把 Raw 转成 `const sockaddr *`
Address::Raw::operator const sockaddr*() const
{
  return reinterpret_cast<const sockaddr*>(&storage); // NOLINT(*-reinterpret-cast)
}

//! addr 指向原始 socket 地址
//! size 是 `addr` 的长度
Address::Address(const sockaddr* addr, const size_t size) : _size(size)
{
  // 确保 sockaddr 能放得下
  if (size>sizeof(_address.storage)) {
    throw runtime_error("invalid sockaddr size");
  }

  memcpy(&_address.storage, addr, size);
}

//! getaddrinfo/getnameinfo 失败的错误类别
class gai_error_category : public error_category
{
public:
  //! 被封装的错误名
  const char* name() const noexcept override {return "gai_error_category";}
  //! 错误信息
  //! return_value 为 [getaddrinfo(3)] 或
  //! [getnameinfo(3)] 的返回值
  string message(const int return_value) const noexcept override {return gai_strerror(return_value);}
};

//! node 为主机名或点分十进制地址
//! service 为服务名或数字字符串
//! hints 为解析条件
Address::Address(const string& node, const string& service, const addrinfo& hints) : _size()
{
  // 准备结果
  addrinfo* resolved_address=nullptr;

  // 解析名字
  const int gai_ret=getaddrinfo(node.c_str(), service.c_str(), &hints, &resolved_address);
  if (gai_ret!=0) {
    throw tagged_error(gai_error_category(), "getaddrinfo("+node+", "+service+")", gai_ret);
  }

  // 成功时至少有一项
  if (resolved_address==nullptr) {
    throw runtime_error("getaddrinfo returned successfully but with no results");
  }

  // 用包装器管理结果，异常时自动释放
  auto addrinfo_deleter=[](addrinfo* const x) {freeaddrinfo(x);};
  unique_ptr<addrinfo, decltype(addrinfo_deleter)> wrapped_address(resolved_address, move(addrinfo_deleter));

  // 赋值给成员（确保放得下）
  *this=Address(wrapped_address->ai_addr, wrapped_address->ai_addrlen);
}

//! 构造传给 [getaddrinfo(3)] 的 `struct addrinfo` 提示
//! ai_flags 为 addrinfo 的 `ai_flags` 字段
//! ai_family 为 addrinfo 的 `ai_family` 字段

inline addrinfo make_hints(int ai_flags, int ai_family) // NOLINT(*-swappable-parameters)
{
  addrinfo hints {}; // 全部清零
  hints.ai_flags=ai_flags;
  hints.ai_family=ai_family;
  return hints;
}

//! hostname 为要解析的主机名
//! service 为服务名（如 "http" 是 80 端口）
Address::Address(const string& hostname, const string& service)
  : Address(hostname, service, make_hints(AI_ALL, AF_INET))
{}

//! ip 为点分十进制地址（"1.1.1.1"）
//! port 为端口号
Address::Address(const string& ip, const uint16_t port)
  // 告诉 getaddrinfo 只解析数字地址
  : Address(ip, ::to_string(port), make_hints(AI_NUMERICHOST|AI_NUMERICSERV, AF_INET))
{}

// 访问器
pair<string, uint16_t> Address::ip_port() const
{
  if (_address.storage.ss_family!=AF_INET and _address.storage.ss_family!=AF_INET6) {
    throw runtime_error("Address::ip_port() called on non-Internet address");
  }

  array<char, NI_MAXHOST> ip {};
  array<char, NI_MAXSERV> port {};

  const int gni_ret=getnameinfo(static_cast<const sockaddr*>(_address),
                                   _size,
                                   ip.data(),
                                   ip.size(),
                                   port.data(),
                                   port.size(),
                                   NI_NUMERICHOST|NI_NUMERICSERV);
  if (gni_ret!=0) {
    throw tagged_error(gai_error_category(), "getnameinfo", gni_ret);
  }

  return {ip.data(), stoi(port.data())};
}

string Address::to_string() const
{
  if (_address.storage.ss_family==AF_INET or _address.storage.ss_family==AF_INET6) {
    const auto ip_and_port=ip_port();
    return ip_and_port.first+":"+::to_string(ip_and_port.second);
  }

  return "(non-Internet address)";
}

uint32_t Address::ipv4_numeric() const
{
  if (_address.storage.ss_family!=AF_INET or _size!=sizeof(sockaddr_in)) {
    throw runtime_error("ipv4_numeric called on non-IPV4 address");
  }

  sockaddr_in ipv4_addr {};
  memcpy(&ipv4_addr, &_address.storage, _size);

  return be32toh(ipv4_addr.sin_addr.s_addr);
}

Address Address::from_ipv4_numeric(const uint32_t ip_address)
{
  sockaddr_in ipv4_addr {};
  ipv4_addr.sin_family=AF_INET;
  ipv4_addr.sin_addr.s_addr=htobe32(ip_address);

  return {reinterpret_cast<sockaddr*>(&ipv4_addr), sizeof(ipv4_addr)}; // NOLINT(*-reinterpret-cast)
}

// 比较相等
bool Address::operator==(const Address& other) const
{
  if (_size!=other._size) {
    return false;
  }

  return 0==memcmp(&_address, &other._address, _size);
}

// 各 sockaddr 类型对应的地址族
template<typename sockaddr_type>
constexpr int sockaddr_family=-1;

template<>
constexpr int sockaddr_family<sockaddr_in> = AF_INET;

template<>
constexpr int sockaddr_family<sockaddr_in6> = AF_INET6;

template<>
constexpr int sockaddr_family<sockaddr_ll> = AF_PACKET;

// 安全转换到底层 sockaddr 类型
template<typename sockaddr_type>
const sockaddr_type* Address::as() const
{
  const sockaddr* raw {_address};
  if (sizeof(sockaddr_type)<size() or raw->sa_family!=sockaddr_family<sockaddr_type>) {
    throw runtime_error("Address::as() conversion failure");
  }

  return reinterpret_cast<const sockaddr_type*>(raw); // NOLINT(*-reinterpret-cast)
}

template const sockaddr_in* Address::as<sockaddr_in>() const;
template const sockaddr_in6* Address::as<sockaddr_in6>() const;
template const sockaddr_ll* Address::as<sockaddr_ll>() const;
