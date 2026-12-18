#include "socket.hh"

#include "exception.hh"

#include <linux/if_packet.h>
#include <stdexcept>

using namespace std;

// 默认构造（子类指定 domain 和 type）
//! domain 见 [socket(7)]，通常是 `AF_INET` 或 `AF_UNIX`
//! type 见 [socket(7)]
Socket::Socket(const int domain, const int type, const int protocol)
  : FileDescriptor(::CheckSystemCall("socket", socket(domain, type, protocol)))
{}

// 从文件描述符构造
//! fd 为要使用的 FileDescriptor
//! domain 是 fd 的域；不匹配时抛 runtime_error
//! type 是 fd 的类型；不匹配时抛 runtime_error
//! protocol 是 fd 的协议；不匹配时抛 runtime_error
Socket::Socket(FileDescriptor&& fd, int domain, int type, int protocol) // NOLINT(*-swappable-parameters)
  : FileDescriptor(move(fd))
{
  int actual_value {};
  socklen_t len {};

  // 检查 domain
  len=getsockopt(SOL_SOCKET, SO_DOMAIN, actual_value);
  if ((len!=sizeof(actual_value)) or (actual_value!=domain)) {
    throw runtime_error("socket domain mismatch");
  }

  // 检查 type
  len=getsockopt(SOL_SOCKET, SO_TYPE, actual_value);
  if ((len!=sizeof(actual_value)) or (actual_value!=type)) {
    throw runtime_error("socket type mismatch");
  }

  // 检查 protocol
  len=getsockopt(SOL_SOCKET, SO_PROTOCOL, actual_value);
  if ((len!=sizeof(actual_value)) or (actual_value!=protocol)) {
    throw runtime_error("socket protocol mismatch");
  }
}

// 获取本端或对端地址
//! name_of_function 为要调用的函数名（传给 CheckSystemCall）
//! function 为函数指针
//! 返回请求的 Address
Address Socket::get_address(const string& name_of_function,
                             const function<int(int, sockaddr*, socklen_t*)>& function) const
{
  Address::Raw address;
  socklen_t size=sizeof(address);

  CheckSystemCall(name_of_function, function(fd_num(), address, &size));

  return Address {address, size};
}

//! 返回 socket 的本端地址
Address Socket::local_address() const
{
  return get_address("getsockname", getsockname);
}

//! 返回 socket 的对端地址
Address Socket::peer_address() const
{
  return get_address("getpeername", getpeername);
}

// 绑定本地地址（通常用于 listen/accept）
//! address 为要绑定的本地地址
void Socket::bind(const Address& address)
{
  CheckSystemCall("bind", ::bind(fd_num(), address.raw(), address.size()));
}

void Socket::bind_to_device(const string_view device_name)
{
  setsockopt(SOL_SOCKET, SO_BINDTODEVICE, device_name);
}

// 连接对端地址
//! address 为对端地址
void Socket::connect(const Address& address)
{
  CheckSystemCall("connect", ::connect(fd_num(), address.raw(), address.size()));
}

// 按指定方式关闭 socket
//! how 可为 `SHUT_RD`、`SHUT_WR`、`SHUT_RDWR`，见 [shutdown(2)]
void Socket::shutdown(const int how)
{
  CheckSystemCall("shutdown", ::shutdown(fd_num(), how));
  switch (how) {
    case SHUT_RD:
      register_read();
      break;
    case SHUT_WR:
      register_write();
      break;
    case SHUT_RDWR:
      register_read();
      register_write();
      break;
    default:
      throw runtime_error("Socket::shutdown() called with invalid `how`");
  }
}

//! 注意：payload 放不下收到数据报时会抛 runtime_error
void DatagramSocket::recv(Address& source_address, string& payload)
{
  // 接收源地址和负载
  Address::Raw datagram_source_address;
  socklen_t fromlen=sizeof(datagram_source_address);

  payload.clear();
  payload.resize(kReadBufferSize);

  const ssize_t recv_len=CheckSystemCall(
    "recvfrom",
    ::recvfrom(fd_num(), payload.data(), payload.size(), MSG_TRUNC, datagram_source_address, &fromlen));

  if (recv_len>static_cast<ssize_t>(payload.size())) {
    throw runtime_error("recvfrom (oversized datagram)");
  }

  register_read();
  source_address={datagram_source_address, fromlen};
  payload.resize(recv_len);
}

void DatagramSocket::sendto(const Address& destination, const string_view payload)
{
  CheckSystemCall(
    "sendto", ::sendto(fd_num(), payload.data(), payload.length(), 0, destination.raw(), destination.size()));
  register_write();
}

void DatagramSocket::send(const string_view payload)
{
  CheckSystemCall("send", ::send(fd_num(), payload.data(), payload.length(), 0));
  register_write();
}

// 标记为监听状态
//! backlog 为等待队列长度（见 [listen(2)]）
void TCPSocket::listen(const int backlog)
{
  CheckSystemCall("listen", ::listen(fd_num(), backlog));
}

// 接受新连接
//! 返回连接到对端的新 TCPSocket
//! 注意：阻塞直到有新连接
TCPSocket TCPSocket::accept()
{
  register_read();
  return TCPSocket(FileDescriptor(CheckSystemCall("accept", ::accept(fd_num(), nullptr, nullptr))));
}

// 获取 socket 选项
template<typename option_type>
socklen_t Socket::getsockopt(const int level, const int option, option_type& option_value) const
{
  socklen_t optlen=sizeof(option_value);
  CheckSystemCall("getsockopt", ::getsockopt(fd_num(), level, option, &option_value, &optlen));
  return optlen;
}

// 设置 socket 选项
//! level 为选项所在协议层
//! option 为要设置的选项
//! option_value 为选项值
//! 详见 [setsockopt(2)]
template<typename option_type>
void Socket::setsockopt(const int level, const int option, const option_type& option_value)
{
  CheckSystemCall("setsockopt", ::setsockopt(fd_num(), level, option, &option_value, sizeof(option_value)));
}

// 运行时才知道长度的 setsockopt
void Socket::setsockopt(const int level, const int option, const string_view option_val)
{
  CheckSystemCall("setsockopt", ::setsockopt(fd_num(), level, option, option_val.data(), option_val.size()));
}

// 允许更快复用本地地址，牺牲一点健壮性
//! 注意：`SO_REUSEADDR` 可能降低程序健壮性
void Socket::set_reuseaddr()
{
  setsockopt(SOL_SOCKET, SO_REUSEADDR, int {true});
}

void Socket::throw_if_error() const
{
  int socket_error=0;
  const socklen_t len=getsockopt(SOL_SOCKET, SO_ERROR, socket_error);
  if (len!=sizeof(socket_error)) {
    throw runtime_error("unexpected length from getsockopt: "+to_string(len));
  }

  if (socket_error) {
    throw unix_error("socket error", socket_error);
  }
}

void PacketSocket::set_promiscuous()
{
  setsockopt(SOL_PACKET,
              PACKET_ADD_MEMBERSHIP,
              packet_mreq { local_address().as<sockaddr_ll>()->sll_ifindex, PACKET_MR_PROMISC, {}, {} });
}
