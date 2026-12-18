#pragma once

#include <cstddef>
#include <cstdint>
#include <netdb.h>
#include <string>
#include <sys/socket.h>
#include <utility>

//! [IPv4 地址](@ref man7::ip)与 DNS 操作的封装
class Address
{
public:
  //! \brief [sockaddr_storage](@ref man7::socket) 的封装
  //! \details 一个 `sockaddr_storage` 足以存放任何套接字地址（IPv4 或 IPv6）
  class Raw
  {
  public:
    sockaddr_storage storage {}; //!< 被封装的结构体本身
    // NOLINTBEGIN (*-explicit-*)
    operator sockaddr*();
    operator const sockaddr*() const;
    // NOLINTEND (*-explicit-*)
  };

private:
  socklen_t _size; //!< 被封装地址的大小
  Raw _address {}; //!< 存放地址的 [sockaddr_storage](@ref man7::socket) 封装

  //! 由 ip/主机名、service/端口以及解析器 hints 构造
  Address(const std::string& node, const std::string& service, const addrinfo& hints);

public:
  //! 通过解析主机名与服务名构造
  Address(const std::string& hostname, const std::string& service);

  //! 由点分十进制字符串（"18.243.0.1"）和数值端口构造
  explicit Address(const std::string& ip, std::uint16_t port=0);

  //! 由 [sockaddr *](@ref man7::socket) 构造
  Address(const sockaddr* addr, std::size_t size);

  //! 相等比较
  bool operator==(const Address& other) const;
  bool operator!=(const Address& other) const {return not operator==(other);}

  //! \name 转换
  //!@{

  //! 点分十进制 IP 字符串（"18.243.0.1"）与数值端口
  std::pair<std::string, uint16_t> ip_port() const;
  //! 点分十进制 IP 字符串（"18.243.0.1"）
  std::string ip() const {return ip_port().first;}
  //! 数值端口（主机字节序）
  uint16_t port() const {return ip_port().second;}
  //! 整数形式的 IP 地址（即[主机字节序](\ref man3::byteorder)）
  uint32_t ipv4_numeric() const;
  //! 由 32 位原始数值 IP 构造 Address
  static Address from_ipv4_numeric(uint32_t ip_address);
  //! 人类可读字符串，如 "8.8.8.8:53"
  std::string to_string() const;
  //!@}

  //! \name 底层操作
  //!@{

  //! 底层地址存储空间的大小
  socklen_t size() const {return _size;}
  //! 底层套接字地址存储的 const 指针
  const sockaddr* raw() const {return static_cast<const sockaddr*>(_address);}
  //! 安全转换到底层 sockaddr 类型
  template<typename sockaddr_type>
  const sockaddr_type* as() const;

  //!@}
};
