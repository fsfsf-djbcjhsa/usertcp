#pragma once

#include "address.hh"
#include "file_descriptor.hh"

#include <functional>
#include <sys/socket.h>

//! 网络 socket 基类（TCP、UDP 等）
//! 一般通过子类使用，示例见 TCPSocket 和 UDPSocket
class Socket : public FileDescriptor
{
private:
  //! 获取本端或对端地址
  Address get_address(const std::string& name_of_function,
                       const std::function<int(int, sockaddr*, socklen_t*)>& function) const;

protected:
  //! 通过 [socket(2)] 构造
  Socket(int domain, int type, int protocol=0);

  //! 从文件描述符构造
  Socket(FileDescriptor&& fd, int domain, int type, int protocol=0);

  //! 封装 [getsockopt(2)]
  template<typename option_type>
  socklen_t getsockopt(int level, int option, option_type& option_value) const;

  //! 封装 [setsockopt(2)]
  template<typename option_type>
  void setsockopt(int level, int option, const option_type& option_value);

  void setsockopt(int level, int option, std::string_view option_val);

public:
  //! 用 [bind(2)] 绑定地址，通常用于 listen/accept
  void bind(const Address& address);

  //! 绑定到指定设备
  void bind_to_device(std::string_view device_name);

  //! 用 [connect(2)] 连接对端地址
  void connect(const Address& address);

  //! 用 [shutdown(2)] 关闭 socket
  void shutdown(int how);

  //! 用 [getsockname(2)] 获取本端地址
  Address local_address() const;
  //! 用 [getpeername(2)] 获取对端地址
  Address peer_address() const;

  //! 用 [SO_REUSEADDR] 允许更快复用本地地址
  void set_reuseaddr();

  //! 检查错误（非阻塞 socket 会看到）
  void throw_if_error() const;
};

class DatagramSocket : public Socket
{
public:
  //! 接收数据报及发送者地址
  void recv(Address& source_address, std::string& payload);

  //! 向指定地址发送数据报
  void sendto(const Address& destination, std::string_view payload);

  //! 向已连接地址发送数据报（需先 connect()）
  void send(std::string_view payload);

protected:
  DatagramSocket(int domain, int type, int protocol=0) : Socket(domain, type, protocol) {}

  //! 从文件描述符构造
  DatagramSocket(FileDescriptor&& fd, int domain, int type, int protocol=0)
    : Socket(std::move(fd), domain, type, protocol)
  {}
};

//! UDP socket 封装
class UDPSocket : public DatagramSocket
{
  //! fd 为要使用的 FileDescriptor
  explicit UDPSocket(FileDescriptor&& fd) : DatagramSocket(std::move(fd), AF_INET, SOCK_DGRAM) {}

public:
  //! 默认：构造未绑定、未连接的 UDP socket
  UDPSocket() : DatagramSocket(AF_INET, SOCK_DGRAM) {}
};

//! TCP socket 封装
class TCPSocket : public Socket
{
private:
  //! 从 FileDescriptor 构造（供 accept() 使用）
  //! fd 为要使用的 FileDescriptor
  explicit TCPSocket(FileDescriptor&& fd) : Socket(std::move(fd), AF_INET, SOCK_STREAM, IPPROTO_TCP) {}

public:
  //! 默认：构造未绑定、未连接的 TCP socket
  TCPSocket() : Socket(AF_INET, SOCK_STREAM) {}

  //! 标记为监听状态
  void listen(int backlog=16);

  //! 接受新连接
  TCPSocket accept();
};

//! packet socket 封装
class PacketSocket : public DatagramSocket
{
public:
  PacketSocket(const int type, const int protocol) : DatagramSocket(AF_PACKET, type, protocol) {}

  void set_promiscuous();
};

//! Unix 域流 socket 封装
class LocalStreamSocket : public Socket
{
public:
  //! 从文件描述符构造
  explicit LocalStreamSocket(FileDescriptor&& fd) : Socket(std::move(fd), AF_UNIX, SOCK_STREAM) {}
};

//! Unix 域数据报 socket 封装
class LocalDatagramSocket : public DatagramSocket
{
  //! fd 为要使用的 FileDescriptor
  explicit LocalDatagramSocket(FileDescriptor&& fd) : DatagramSocket(std::move(fd), AF_UNIX, SOCK_DGRAM) {}

public:
  //! 默认：构造未绑定、未连接的 socket
  LocalDatagramSocket() : DatagramSocket(AF_UNIX, SOCK_DGRAM) {}
};
