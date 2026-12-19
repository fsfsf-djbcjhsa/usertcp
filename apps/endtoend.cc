// 端到端测试驱动：本地组网并统计吞吐、重传与校验结果

#include <malloc.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <chrono>
#include "address.hh"
#include "arp_message.hh"
#include "bidirectional_stream_copy.hh"
#include "exception.hh"
#include "helpers.hh"
#include "router.hh"
#include "tcp_user_socket_impl.hh"
#include "tcp_over_ip.hh"

#include <atomic>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <fcntl.h>
#include <cstring>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <ctime>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <cerrno>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>

using namespace std;

// 端到端主循环使用的微秒单调时钟（仅作 TCP 虚拟时钟的推进基准）
static inline uint64_t timestamp_us_app()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(
           std::chrono::steady_clock::now().time_since_epoch()).count();
}

static const bool g_opt_mode=getenv("TCPSTACK_OPT")!=nullptr;  // 增强模式开关

// 生成随机主机 MAC 地址
EthernetAddress random_host_ethernet_address()
{
  EthernetAddress addr;
  for (auto& byte : addr) {
    byte=random_device()();  // 随机本地以太网地址
  }
  addr.at(0)|=0x02;  // 末两位为 10 表示私有地址
  addr.at(0)&=0xfe;

  return addr;
}

// 生成随机路由器 MAC 地址
EthernetAddress random_router_ethernet_address()
{
  EthernetAddress addr;
  for (auto& byte : addr) {
    byte=random_device()();  // 随机本地以太网地址
  }
  addr.at(0)=0x02;  // 末两位为 10 表示私有地址
  addr.at(1)=0;
  addr.at(2)=0;

  return addr;
}

// 非阻塞读取并解析以太网帧
optional<EthernetFrame> maybe_receive_frame(FileDescriptor& fd)
{
  vector<string> strs(4);
  strs.at(0).resize(EthernetHeader::LENGTH);
  strs.at(1).resize(IPv4Header::LENGTH);
  strs.at(2).resize(TCPSegment::HEADER_LENGTH);
  fd.read(strs);

  EthernetFrame frame;
  if (not parse(frame, move(strs))) {
    return {};
  }

  return frame;
}

static constexpr size_t SLOT_BODY=64;  // 共享内存槽对齐大小

// 写满 stdout：处理短写、EINTR 和 EAGAIN（慢消费者场景）
static bool write_stdout_all(const char* p, size_t n)
{
  size_t done=0;
  while (done<n) {
    const ssize_t w=::write(STDOUT_FILENO, p+done, n-done);
    if (w>0) {
      done+=static_cast<size_t>(w);
      continue;
    }
    if (w<0 and errno==EINTR) {
      continue;
    }
    if (w<0 and (errno==EAGAIN or errno==EWOULDBLOCK)) {
      pollfd pfd {STDOUT_FILENO, POLLOUT, 0};
      if (::poll(&pfd, 1, 1000)<0 and errno!=EINTR) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

struct alignas(64) ShmSlot
{
  uint32_t len;  // 槽内有效字节数
  uint32_t rsv;  // 保留字段

  char data[16448];  // 槽数据区
};

struct alignas(64) ShmRing
{
  std::atomic<uint64_t> head {0};  // 队列头指针
  std::atomic<uint64_t> tail {0};  // 队列尾指针
  ShmSlot slots[128];  // 共享内存环形队列槽
};

struct ShmArea
{
  ShmRing s2c;  // 服务端到客户端环
  ShmRing c2s;  // 客户端到服务端环
  std::atomic<int> zc_flag {0};  // 零拷贝标志

  std::atomic<uint32_t> wake_s2c {0};  // 服务端到客户端唤醒计数
  std::atomic<uint32_t> wake_c2s {0};  // 客户端到服务端唤醒计数
};

// 带超时的 futex 等待
static int futex_wait_ms(std::atomic<uint32_t>* w, uint32_t expected, int ms)
{
  struct timespec ts {ms/1000, static_cast<long>(ms%1000)*1000000L};
  return static_cast<int>(
    ::syscall(SYS_futex, reinterpret_cast<uint32_t*>(w), FUTEX_WAIT, expected, &ts, nullptr, 0));
}

// 唤醒一个 futex 等待者
static void futex_wake_one(std::atomic<uint32_t>* w)
{
  w->fetch_add(1, std::memory_order_release);
  ::syscall(SYS_futex, reinterpret_cast<uint32_t*>(w), FUTEX_WAKE, 1);
}

struct ShmLink
{
  static constexpr uint64_t NSLOTS=128;
  int shm_fd_ {-1};
  ShmArea* area {nullptr};
  const char* shared_base_ {nullptr};
  uint64_t shared_len_ {0};
  bool zero_copy_ {false};
  ShmRing* to_peer_ {nullptr};
  ShmRing* from_peer_ {nullptr};
  uint64_t pending_wakes_ {0};
  std::atomic<uint32_t>* my_wake_ {nullptr};
  std::atomic<uint32_t>* peer_wake_ {nullptr};

  void init(bool is_client, int conn_id=-1)
  {
    char namebuf[64] {};
    const char* name="/usertcp_e2e_shm";
    if (conn_id>=0) {

      snprintf(namebuf, sizeof(namebuf), "/usertcp_e2e_shm_%d", conn_id);
      name=namebuf;
    }
    if (is_client) {
      for (;;) {
        shm_fd_=shm_open(name, O_RDWR, 0600);
        if (shm_fd_>=0) {
          break;
        }
        usleep(2000);
      }
    } else {
      shm_unlink(name);
      shm_fd_=shm_open(name, O_CREAT|O_RDWR, 0600);
      CheckSystemCall("shm_open", shm_fd_);
      CheckSystemCall("ftruncate", ftruncate(shm_fd_, static_cast<off_t>(sizeof(ShmArea))));
    }
    void* p=mmap(nullptr, sizeof(ShmArea), PROT_READ|PROT_WRITE, MAP_SHARED, shm_fd_, 0);
    CheckSystemCall("mmap", p==MAP_FAILED ? -1L : 0L);
    area=static_cast<ShmArea*>(p);
    to_peer_=is_client ? &area->c2s : &area->s2c;
    from_peer_=is_client ? &area->s2c : &area->c2s;
    my_wake_=is_client ? &area->wake_s2c : &area->wake_c2s;
    peer_wake_=is_client ? &area->wake_c2s : &area->wake_s2c;
  }

  void push(std::string&& frame_bytes)
  {
    ShmRing& ring=*to_peer_;
    const uint64_t tail=ring.tail.load(std::memory_order_relaxed);
    uint64_t spins=0;
    while (tail-ring.head.load(std::memory_order_acquire)>=NSLOTS) {
      if (++spins%4096==0) {
        sched_yield();
      } else {
        __builtin_ia32_pause();
      }
    }
    ShmSlot& slot=ring.slots[tail%NSLOTS];
    if (frame_bytes.size()>sizeof(slot.data)) {
      fprintf(stderr, "shm slot overflow: %zu>%zu\n", frame_bytes.size(), sizeof(slot.data));
      abort();  // argc <= 0 时不访问 argv[0]
    }
    slot.len=static_cast<uint32_t>(frame_bytes.size());
    slot.rsv=0;
    memcpy(slot.data, frame_bytes.data(), frame_bytes.size());
    ring.tail.store(tail+1, std::memory_order_release);
    pending_wakes_++;
    notify_peer();
  }

  void push_parts(const void* head, size_t head_len, const void* body, size_t body_len)
  {
    ShmRing& ring=*to_peer_;
    const uint64_t tail=ring.tail.load(std::memory_order_relaxed);
    uint64_t spins=0;
    while (tail-ring.head.load(std::memory_order_acquire)>=NSLOTS) {
      if (++spins%4096==0) {
        sched_yield();
      } else {
        __builtin_ia32_pause();
      }
    }
    ShmSlot& slot=ring.slots[tail%NSLOTS];
    if (SLOT_BODY+body_len>sizeof(slot.data) or head_len>SLOT_BODY) {
      fprintf(stderr, "shm slot overflow: %zu+%zu>%zu\n", head_len, body_len, sizeof(slot.data));
      abort();  // argc <= 0 时不访问 argv[0]
    }
    slot.len=static_cast<uint32_t>(SLOT_BODY+body_len);
    slot.rsv=0;
    memcpy(slot.data, head, head_len);
    if (body_len) {
      memcpy(slot.data+SLOT_BODY, body, body_len);
    }
    ring.tail.store(tail+1, std::memory_order_release);
    pending_wakes_++;
    notify_peer();
  }

  void push_desc(const void* head, size_t head_len, uint64_t off, uint32_t plen)
  {
    ShmRing& ring=*to_peer_;
    const uint64_t tail=ring.tail.load(std::memory_order_relaxed);
    uint64_t spins=0;
    while (tail-ring.head.load(std::memory_order_acquire)>=NSLOTS) {
      if (++spins%4096==0) {
        sched_yield();
      } else {
        __builtin_ia32_pause();
      }
    }
    ShmSlot& slot=ring.slots[tail%NSLOTS];

    slot.len=static_cast<uint32_t>(SLOT_BODY+12);
    slot.rsv=1;  // 标记零拷贝描述符，接收端据此区分内联载荷
    (void)plen;
    memcpy(slot.data, head, head_len);
    memcpy(slot.data+SLOT_BODY, &off, sizeof(off));
    memcpy(slot.data+SLOT_BODY+8, &plen, sizeof(plen));
    ring.tail.store(tail+1, std::memory_order_release);
    pending_wakes_++;
    notify_peer();
  }

  void notify_peer()
  {
    if (peer_wake_) {
      futex_wake_one(peer_wake_);
    }
  }

  void send_wake(UDPSocket& sock)
  {
    if (pending_wakes_) {
      pending_wakes_=0;
      sock.write(string_view {"w", 1});
    }
  }

  template<typename F>
  void pop_all(F&& fn)
  {
    ShmRing& ring=*from_peer_;
    for (;;) {
      const uint64_t tail=ring.tail.load(std::memory_order_acquire);
      const uint64_t head=ring.head.load(std::memory_order_relaxed);
      if (head==tail) {
        return;
      }
      ShmSlot& slot=ring.slots[head%NSLOTS];
      if (slot.len>sizeof(slot.data)) {
        ring.head.store(head+1, std::memory_order_release);
        continue;
      }

      fn(slot.data, static_cast<size_t>(slot.len), slot.rsv);
      ring.head.store(head+1, std::memory_order_release);
    }
  }
};

// 通过 Unix 套接字传递文件描述符
inline int pass_fd(bool is_sender, const char* path, int fd_to_send)
{
  int u=::socket(AF_UNIX, SOCK_STREAM, 0);
  if (u<0) {
    return -1;
  }
  sockaddr_un addr {};
  addr.sun_family=AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

  if (is_sender) {
    ::unlink(path);
    if (::bind(u, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))<0 or ::listen(u, 1)<0) {
      ::close(u);
      return -1;
    }

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(u, &rfds);
    timeval tv {3, 0};
    if (::select(u+1, &rfds, nullptr, nullptr, &tv)<=0) {
      ::close(u);
      return -1;
    }
    int c=::accept(u, nullptr, nullptr);
    ::close(u);
    ::unlink(path);
    if (c<0) {
      return -1;
    }
    char buf[1] {};
    iovec iov {buf, 1};
    char ctrl[CMSG_SPACE(sizeof(int))] {};
    msghdr msg {};
    msg.msg_iov=&iov;
    msg.msg_iovlen=1;
    msg.msg_control=ctrl;
    msg.msg_controllen=sizeof(ctrl);
    cmsghdr* cm=CMSG_FIRSTHDR(&msg);
    cm->cmsg_level=SOL_SOCKET;
    cm->cmsg_type=SCM_RIGHTS;
    cm->cmsg_len=CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd_to_send, sizeof(int));
    const bool ok=::sendmsg(c, &msg, 0)>=0;
    ::close(c);
    return ok ? 0 : -1;
  }

  if (::connect(u, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))<0) {
    ::close(u);
    return -1;
  }
  char buf[1] {};
  iovec iov {buf, 1};
  char ctrl[CMSG_SPACE(sizeof(int))] {};
  msghdr msg {};
  msg.msg_iov=&iov;
  msg.msg_iovlen=1;
  msg.msg_control=ctrl;
  msg.msg_controllen=sizeof(ctrl);
  int fd_received=-1;
  if (::recvmsg(u, &msg, 0)>0) {
    cmsghdr* cm=CMSG_FIRSTHDR(&msg);
    if (cm and cm->cmsg_type==SCM_RIGHTS) {
      memcpy(&fd_received, CMSG_DATA(cm), sizeof(int));
    }
  }
  ::close(u);
  return fd_received;
}

// 创建匿名 Unix 套接字对
inline pair<FileDescriptor, FileDescriptor> make_socket_pair()
{
  array<int, 2> fds {};
  CheckSystemCall("socketpair", ::socketpair(AF_UNIX, SOCK_DGRAM, 0, fds.data()));

  for (int fd : fds) {
    const int bufsz=8*1024*1024;
    CheckSystemCall("setsockopt SO_RCVBUF", ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz)));
    CheckSystemCall("setsockopt SO_SNDBUF", ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz)));
    const int fl=::fcntl(fd, F_GETFL);
    CheckSystemCall("fcntl F_GETFL", fl);
    CheckSystemCall("fcntl F_SETFL", ::fcntl(fd, F_SETFL, fl|O_NONBLOCK));
  }
  return { FileDescriptor {fds[0]}, FileDescriptor {fds[1]} };
}

struct FrameChannel
{
  mutex mutex_ {};
  deque<shared_ptr<EthernetFrame>> q {};
  atomic<bool> pending {false};

  void push(EthernetFrame&& f, const function<void()>& wake)
  {
    {
      lock_guard<mutex> g {mutex_};
      q.push_back(make_shared<EthernetFrame>(move(f)));
    }
    if (!pending.exchange(true)) {
      wake();
    }
  }

  template<typename F>
  void drain(F&& fn)
  {

    for (;;) {
      shared_ptr<EthernetFrame> item;
      {
        lock_guard<mutex> g {mutex_};
        if (q.empty()) {
          pending=false;
          if (q.empty()) {
            return;
          }
          continue;
        }
        item=move(q.front());
        q.pop_front();
      }
      fn(move(*item));
    }
  }
};

class NetworkInterfaceAdapter : public TCPOverIPv4Adapter
{
private:
  struct Sender : public NetworkInterface::OutputPort
  {

    pair<FileDescriptor, FileDescriptor> sockets {make_socket_pair()};
    FrameChannel to_router {};

    void transmit(const NetworkInterface& n [[maybe_unused]], EthernetFrame&& x) override
    {
      to_router.push(move(x), [this] { sockets.first.write(string_view {"\x01", 1}); });
    }
  };

  shared_ptr<Sender> sender_=make_shared<Sender>();
  NetworkInterface interface_;
  Address next_hop_;
  FrameChannel to_host_ {};
  deque<TCPMessage> outbox_ {};

public:
  NetworkInterfaceAdapter(const Address& ip_address, const Address& next_hop)  // NOLINT(*-swappable-*)
    : interface_("network interface adapter", sender_, random_host_ethernet_address(), ip_address)
    , next_hop_(next_hop)
  {}

  NetworkInterfaceAdapter(NetworkInterfaceAdapter&& other) noexcept
    : sender_(move(other.sender_))
    , interface_(move(other.interface_))
    , next_hop_(move(other.next_hop_))
    , to_host_ {}
    , outbox_(move(other.outbox_))
  {}
  NetworkInterfaceAdapter(const NetworkInterfaceAdapter&)=delete;
  NetworkInterfaceAdapter& operator=(const NetworkInterfaceAdapter&)=delete;
  NetworkInterfaceAdapter& operator=(NetworkInterfaceAdapter&&)=delete;

  optional<TCPMessage> read()
  {
    for (;;) {
      string token(1, '\0');
      sender_->sockets.first.read(token);
      if (token.empty()) {
        break;
      }
    }

    to_host_.drain([&](EthernetFrame&& f) {
      interface_.recv_frame(move(f));
      while (!interface_.datagrams_received().empty()) {
        auto msg_opt=unwrap_tcp_in_ip(move(interface_.datagrams_received().front()));
        if (msg_opt) {
          outbox_.push_back(move(*msg_opt));
        }
        interface_.datagrams_received().pop();
      }
    });
    if (outbox_.empty()) {
      return {};
    }
    TCPMessage msg=move(outbox_.front());
    outbox_.pop_front();

    if (!outbox_.empty()) {
      sender_->sockets.second.write(string_view {"\x01", 1});
    }
    return msg;
  }
  void write(const TCPMessage& msg)
  {
    auto dgram=wrap_tcp_in_ip(msg);
    interface_.send_datagram(dgram, next_hop_);
  }
  void tick(const size_t ms_since_last_tick) {interface_.tick(ms_since_last_tick);}
  NetworkInterface& interface() {return interface_;}

  FileDescriptor& fd() {return sender_->sockets.first;}
  FileDescriptor& frame_fd() {return sender_->sockets.second;}

  FrameChannel& channel_to_router() {return sender_->to_router;}
  void push_frame_to_host(EthernetFrame&& f)
  {
    to_host_.push(move(f), [this] { sender_->sockets.second.write(string_view {"\x01", 1}); });
  }
};

class TCPSocketEndToEnd : public TCPUserSocket<NetworkInterfaceAdapter>
{
  Address local_address_;

public:
  TCPSocketEndToEnd(const Address& ip_address, const Address& next_hop)
    : TCPUserSocket<NetworkInterfaceAdapter>(NetworkInterfaceAdapter(ip_address, next_hop))
    , local_address_(ip_address)
  {}

  void connect(const Address& address)
  {
    FdAdapterConfig multiplexer_config;

    local_address_=Address {local_address_.ip(), static_cast<uint16_t>(random_device()())};
    cerr<<"DEBUG: Connecting from "<<local_address_.to_string()<<"...\n";
    multiplexer_config.source=local_address_;
    multiplexer_config.destination=address;

    TCPConfig tcp_config {};
    tcp_config.window_shift=g_opt_mode?8:7;
    tcp_config.rt_timeout=200;
    tcp_config.recv_capacity=tcp_config.send_capacity=16777216;
    TCPUserSocket<NetworkInterfaceAdapter>::connect(tcp_config, multiplexer_config);
  }

  void bind(const Address& address)
  {
    if (address.ip()!=local_address_.ip()) {
      throw runtime_error("Cannot bind to "+address.to_string());
    }
    local_address_=Address {local_address_.ip(), address.port()};
  }

  void listen_and_accept()
  {
    FdAdapterConfig multiplexer_config;
    multiplexer_config.source=local_address_;
    TCPConfig tcp_config {};
    tcp_config.window_shift=g_opt_mode?8:7;
    tcp_config.rt_timeout=200;
    tcp_config.recv_capacity=tcp_config.send_capacity=16777216;
    TCPUserSocket<NetworkInterfaceAdapter>::listen_and_accept(tcp_config, multiplexer_config);
  }

  NetworkInterfaceAdapter& adapter() {return _datagram_adapter;}
};

// 运行网络端到端收发主循环
void program_body_net(bool is_client, const string& peer_host, const string& peer_port, bool debug)
{
  (void)debug;
  static constexpr uint32_t MSS=1460;
  const uint16_t peer_port_num=static_cast<uint16_t>(atoi(peer_port.c_str()));
  const uint16_t my_port=is_client ? 4385 : peer_port_num;

  const int fd=::socket(AF_INET, SOCK_DGRAM, 0);
  if (fd<0) {
    throw runtime_error("socket() failed");
  }
  {
    const int bufsz=8*1024*1024;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
  }
  sockaddr_in bind_addr {};
  bind_addr.sin_family=AF_INET;
  bind_addr.sin_port=htons(is_client ? 0 : peer_port_num);
  inet_pton(AF_INET, is_client ? "0.0.0.0" : peer_host.c_str(), &bind_addr.sin_addr);
  if (::bind(fd, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr))<0) {
    throw runtime_error("bind() failed");
  }

  TCPConfig tcp_config {};
  tcp_config.isn=Wrap32 {0};
  tcp_config.window_shift=g_opt_mode?8:7;
  tcp_config.rt_timeout=200;
  const char* rc=getenv("TCPSTACK_RCAP");
  tcp_config.recv_capacity=is_client ? ((rc?strtoull(rc,nullptr,10):4u)<<20) : 65536u;
  {
    const char* w=getenv("TCPSTACK_WIN");
    if (w) {tcp_config.recv_capacity=strtoul(w, nullptr, 10);}
  }
  tcp_config.send_capacity=is_client ? 65536u : (1u<<20);
  TCPPeer tcp {tcp_config};
  tcp.set_std_mode(not g_opt_mode);

  {
    const char* v=getenv("TCPSTACK_RTO_MAX");
    const uint64_t rto_max_ms=v ? strtoull(v, nullptr, 10) : (g_opt_mode ? 20 : 1000);
    tcp.set_rto_max(rto_max_ms*1000);
  }
  if(g_opt_mode){tcp.set_max_payload(MSS);tcp.set_initial_cwnd(60000);}
  if(getenv("TCPSTACK_PACE")) {tcp.set_pace(true);}
  TCPSegment::skip_checksum_=true;

  const char* src=nullptr;
  size_t src_len=0;
  if (not is_client) {
    struct stat st {};
    if (fstat(STDIN_FILENO, &st)==0 and S_ISREG(st.st_mode) and st.st_size>0) {
      void* mapped=mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, STDIN_FILENO, 0);
      if (mapped!=MAP_FAILED) {
        src=static_cast<const char*>(mapped);
        src_len=static_cast<size_t>(st.st_size);
        tcp.set_ext_source(src, src_len);
      }
    }
  }

  Writer& outbound=tcp.outbound_writer();
  Reader& inbound=tcp.inbound_reader();
  FileDescriptor output {::dup(STDOUT_FILENO)};
  FileDescriptor input {::dup(STDIN_FILENO)};

  const auto be16=[](const uint8_t* q) {
    return static_cast<uint16_t>((q[0]<<8)|q[1]);
  };
  const auto be32=[](const uint8_t* q) {
    return (uint32_t(q[0])<<24)|(uint32_t(q[1])<<16)|(uint32_t(q[2])<<8)|q[3];
  };

  sockaddr_in peer_sockaddr {};
  peer_sockaddr.sin_family=AF_INET;
  peer_sockaddr.sin_port=htons(peer_port_num);
  inet_pton(AF_INET, peer_host.c_str(), &peer_sockaddr.sin_addr);
  bool have_peer_sockaddr=is_client;

  alignas(64) static uint8_t tx_buffer[64*1024];
  alignas(64) static uint8_t seg_tmp[64*1024];
  size_t tx_bytes=0;
  int tx_segs=0;
  const int batch=[] {
    const char* e=getenv("TCPSTACK_NET_BATCH");
    const int v=e ? atoi(e) : 32;
    return v>0 ? v : 1;
  }();
  alignas(64) static uint8_t rx_buffers[64][64*1024+1024];

  uint64_t tx_eagain=0, tx_err=0, tx_blocked=0;

  const size_t dgram_max=[] {
    const char* e=getenv("TCPSTACK_DGRAM_MAX");
    if(e){return (size_t)strtoul(e, nullptr, 10);}
    return (size_t)1520;
  }();
  const auto flush_tx=[&]() -> bool {
    if (tx_segs==0) {
      return true;
    }
    if (have_peer_sockaddr) {
      const ssize_t r=::sendto(fd, tx_buffer, tx_bytes, MSG_DONTWAIT,
                               reinterpret_cast<sockaddr*>(&peer_sockaddr), sizeof(peer_sockaddr));
      if(r<(ssize_t)tx_bytes){
        if(r<0 and (errno==EAGAIN or errno==EWOULDBLOCK)){
          ++tx_eagain;
          return false;
        }
        ++tx_err;
      }
    }
    tx_bytes=0;
    tx_segs=0;
    return true;
  };

  // EAGAIN 时暂存待发段，主循环每轮重试，避免丢弃新生成的段
  std::deque<std::vector<uint8_t>> tx_pending;
  const auto drain_tx=[&]() -> bool {
    while (not tx_pending.empty()) {
      const std::vector<uint8_t>& front=tx_pending.front();
      if (tx_bytes>0 && tx_bytes+front.size()>dgram_max) {
        if (not flush_tx()) {
          return false;
        }
      }
      memcpy(tx_buffer+tx_bytes, front.data(), front.size());
      tx_bytes+=front.size();
      ++tx_segs;
      tx_pending.pop_front();
      if (tx_segs>=batch) {
        if (not flush_tx()) {
          return false;
        }
      }
    }
    return flush_tx();
  };

  const uint64_t drop_pct=[] {
    const char* e=getenv("TCPSTACK_DROP_PCT");
    return e ? strtoull(e, nullptr, 10) : 0ULL;
  }();

  const uint32_t drop_salt=[] {
    const char* e=getenv("TCPSTACK_DROP_SALT");
    return e ? uint32_t(strtoul(e, nullptr, 10)) : 0U;
  }();
  std::unordered_map<uint32_t, uint32_t> drop_send_count;
  uint64_t drop_count=0;

  TCPPeer::TransmitFunction tx_cb;
  const auto transmit=[&](TCPMessage msg) {
    const uint32_t seq_raw=msg.sender.get().seqno.unwrap(Wrap32 {0}, 0);
    // SYN 占 1 个序号：数据段按 (seq-1)/1460 对齐段边界，SYN 单独归一个桶
    const uint32_t seg_no=msg.sender.get().SYN ? 0xFFFFFFFFU : (seq_raw>0 ? seq_raw-1 : 0)/1460;
    if (drop_pct) {
      const uint32_t k=drop_send_count[seg_no]++;
      uint32_t h=(seg_no*2654435761U)^(k*40503U)^(drop_salt*2246822519U);
      h^=h>>13; h*=2246822519U; h^=h>>16;
      if (h%100<drop_pct) {++drop_count;return;}
    }
    const bool has_ack=msg.receiver.get().ackno.has_value();
    const uint32_t ack_raw=has_ack ? msg.receiver.get().ackno->unwrap(Wrap32 {0}, 0) : 0;
    const bool rst=msg.sender.get().RST or msg.receiver.get().RST;
    const uint8_t flags=(has_ack ? 0b0001'0000U : 0)|(rst ? 0b0000'0100U : 0)
                         |(msg.sender.get().SYN ? 0b0000'0010U : 0)|(msg.sender.get().FIN ? 0b0000'0001U : 0);

    const auto body=msg.sender.get().payload_view();
    const size_t seg_bytes=52+body.size();
    const size_t seg_total=2+seg_bytes;
    if (seg_total>sizeof(tx_buffer)) {
      fprintf(stderr, "segment too large for tx buffer: %zu\n", seg_bytes);
      return;
    }
    uint8_t* hdrp=seg_tmp+2;
    hdrp[0]=uint8_t(my_port>>8);
    hdrp[1]=uint8_t(my_port);
    hdrp[2]=uint8_t(peer_port_num>>8);
    hdrp[3]=uint8_t(peer_port_num);
    hdrp[4]=uint8_t(seq_raw>>24);
    hdrp[5]=uint8_t(seq_raw>>16);
    hdrp[6]=uint8_t(seq_raw>>8);
    hdrp[7]=uint8_t(seq_raw);
    hdrp[8]=uint8_t(ack_raw>>24);
    hdrp[9]=uint8_t(ack_raw>>16);
    hdrp[10]=uint8_t(ack_raw>>8);
    hdrp[11]=uint8_t(ack_raw);
    hdrp[12]=uint8_t((52>>2)<<4);
    hdrp[13]=flags;
    hdrp[14]=uint8_t(msg.receiver.get().window_size>>8);
    hdrp[15]=uint8_t(msg.receiver.get().window_size);
    memset(hdrp+20,0,32);
    {
      size_t sack_idx=0;
      {

        const auto& sack=msg.receiver.get().sack_;
        const size_t n=sack.size();
        if(n>0){
          static size_t rot=0;
          size_t start=rot%n; rot+=4;
          auto it=sack.begin();
          for(size_t s=0;s<start;++s){++it;}
          for(size_t got=0; got<4 && got<n; ++got){
            const uint64_t lo=it->first, hi=it->second;
            ++it; if(it==sack.end()){it=sack.begin();}
            if(hi<=lo){continue;}
            uint32_t sack_lo=uint32_t(lo),sack_hi=uint32_t(hi);
            hdrp[20+sack_idx*8]=uint8_t(sack_lo>>24); hdrp[21+sack_idx*8]=uint8_t(sack_lo>>16); hdrp[22+sack_idx*8]=uint8_t(sack_lo>>8); hdrp[23+sack_idx*8]=uint8_t(sack_lo);
            hdrp[24+sack_idx*8]=uint8_t(sack_hi>>24); hdrp[25+sack_idx*8]=uint8_t(sack_hi>>16); hdrp[26+sack_idx*8]=uint8_t(sack_hi>>8); hdrp[27+sack_idx*8]=uint8_t(sack_hi);
            ++sack_idx;
          }
        }
      }
    }
    if (not body.empty()) {
      memcpy(hdrp+52, body.data(), body.size());
    }
    // 帧长按网络字节序写入，避免依赖主机字节序
    seg_tmp[0]=uint8_t(uint16_t(seg_bytes)>>8);
    seg_tmp[1]=uint8_t(uint16_t(seg_bytes));
    // 先排空积压；若仍写不出去（EAGAIN），新段入队而不是丢弃
    if ((not tx_pending.empty() && not drain_tx())
        or (tx_bytes>0 && tx_bytes+seg_total>dgram_max && not flush_tx())) {
      tx_pending.emplace_back(seg_tmp, seg_tmp+seg_total);
      ++tx_blocked;
      return;
    }
    memcpy(tx_buffer+tx_bytes, seg_tmp, seg_total);
    tx_bytes+=seg_total;
    if (++tx_segs>=batch) {
      flush_tx();
    }
  };
  tx_cb=transmit;

  if (is_client) {
    tcp.push(tx_cb);
    drain_tx();
  }

  uint64_t last_tick_us=timestamp_us_app();
  bool done=false;

  while (not done) {

    {
      static constexpr int RB=64;
      struct mmsghdr rmh[RB] {};
      iovec riov[RB];
      sockaddr_in froms[RB];
      for (int k=0; k<RB; ++k) {
        riov[k].iov_base=rx_buffers[k];
        riov[k].iov_len=sizeof(rx_buffers[k]);
        rmh[k].msg_hdr.msg_iov=&riov[k];
        rmh[k].msg_hdr.msg_iovlen=1;
        rmh[k].msg_hdr.msg_name=&froms[k];
        rmh[k].msg_hdr.msg_namelen=sizeof(froms[k]);
      }
      const int nr=::recvmmsg(fd, rmh, RB, MSG_DONTWAIT, nullptr);
      for (int k=0; k<nr; ++k) {
        const ssize_t dgram_len=ssize_t(rmh[k].msg_len);
        if (dgram_len<=0) {
          continue;
        }
        if (not have_peer_sockaddr) {
          peer_sockaddr.sin_addr=froms[k].sin_addr;
          peer_sockaddr.sin_port=froms[k].sin_port;
          have_peer_sockaddr=true;
        }
        size_t off=0;
        while (off+2<=size_t(dgram_len)) {
          // 逐字节拼出长度，避免未对齐解引用（UB）和主机字节序依赖
          const uint16_t seg_len=uint16_t((uint16_t(rx_buffers[k][off])<<8)|uint8_t(rx_buffers[k][off+1]));
          const size_t start_off=off+2;
          off=start_off+seg_len;
          if (seg_len<TCPSegment::HEADER_LENGTH or off>size_t(dgram_len)) {
            break;
          }
          const uint8_t* hdrp=rx_buffers[k]+start_off;
          const size_t hdr=size_t(hdrp[12]>>4)*4;
          if (hdr<TCPSegment::HEADER_LENGTH or hdr>seg_len) {
            continue;
          }
          std::vector<std::pair<uint32_t,uint32_t>> sack;
          // SACK 块位于 52 字节扩展首部的 20..51 字节；首部不足 52 字节时不能读，避免把 payload 当选项
          if (hdr>=52) {
            for(int sack_idx=0;sack_idx<4;++sack_idx){
              uint32_t sack_lo=be32(hdrp+20+sack_idx*8), sack_hi=be32(hdrp+24+sack_idx*8);
              if(sack_hi!=sack_lo) {sack.emplace_back(sack_lo,sack_hi);}
            }
          }
          tcp.receive_raw(be32(hdrp+4), uint8_t(hdrp[13])&0b0001'0000, be32(hdrp+8), uint8_t(hdrp[13]), be16(hdrp+14),
                           string_view(reinterpret_cast<const char*>(hdrp)+hdr, seg_len-hdr), tx_cb, &sack);
        }
      }
    }

    if (not is_client and not src) {
      while (outbound.available_capacity()>0) {
        static thread_local string read_buf;

        const size_t seg_len=tcp.max_payload();
        const size_t nread=input.read_into(read_buf, min<uint64_t>(seg_len, outbound.available_capacity()));
        if (nread==0) {
          outbound.close();
          break;
        }
        outbound.push(string_view(read_buf.data(), nread));
      }
    }

    if (is_client) {
      while (inbound.bytes_buffered()) {
        const auto n=output.write(inbound.peek());
        inbound.pop(n);
        if (n==0) {
          break;
        }
      }

      if (have_peer_sockaddr) {
        tcp.send_window_update(tx_cb);
      }
      if (inbound.is_finished() and inbound.bytes_buffered()==0) {
        done=true;
      }
    }

    const uint64_t now=timestamp_us_app();
    if (is_client or have_peer_sockaddr) {
      tcp.push(tx_cb);

      // 限制 tick 推进频率，避免忙等主循环逐微秒推进虚拟时钟的开销
      if (now-last_tick_us>=200) {
        tcp.tick_us(now-last_tick_us, tx_cb);
        if (tcp.rto_fired()) {
          fprintf(stderr, "RTOFIRE\n");  // 供 bench 脚本统计 RTO 次数
          if(g_opt_mode){tcp.retx_all(tx_cb);}
          tcp.clear_rto_fired();
        }
        last_tick_us=now;
      }
      drain_tx();
    } else {
      last_tick_us=now;

    }

    if (not is_client and tcp.sender().fin_sent() and tcp.sender().sequence_numbers_in_flight()==0) {
      done=true;
    }

    if (not tcp.active()) {
      done=true;
    }
  }

  if (is_client) {
    outbound.close();
    tcp.push(tx_cb);
    drain_tx();
  }

  if (getenv("TCPSTACK_NET_STATS")) {
    fprintf(stderr, "%s STATS total=%llu srtt_cnt=%llu srtt=%llu rtt_min=%llu drop=%llu txe=%llu txerr=%llu txblk=%llu\n", is_client ? "C" : "S",
             (unsigned long long)tcp.sender().total_retransmissions(),
             (unsigned long long)tcp.sender().rtt_samples_,
             (unsigned long long)tcp.sender().srtt_us(), (unsigned long long)tcp.sender().rtt_min_us(),
             (unsigned long long)drop_count,
             (unsigned long long)tx_eagain, (unsigned long long)tx_err, (unsigned long long)tx_blocked);
  }
  ::close(fd);
}

void program_body(bool is_client, const string& bounce_host, const string& bounce_port, const bool debug [[maybe_unused]],
                   int conn_id=-1)
{
  const auto nsec_pb=[] {return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());};
  const uint64_t pb_t0=nsec_pb();
  const bool timing_pb=getenv("TCPSTACK_TIMING")!=nullptr;
  const auto mark=[&](const char* what) {
    if (timing_pb) {
      std::cerr<<"PHASE "<<(is_client ? "client" : "server")<<" "<<what<<" at "<<(nsec_pb()-pb_t0)/1e6
               <<" ms\n";
    }
  };

  UDPSocket internet_socket;
  const Address bounce_address {bounce_host, bounce_port};
  const Address peer_sockaddress {bounce_host, is_client ? "4384" : "4385"};
  {
    const int bufsz=8*1024*1024;
    CheckSystemCall("setsockopt SO_RCVBUF", ::setsockopt(internet_socket.fd_num(), SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz)));
    CheckSystemCall("setsockopt SO_SNDBUF", ::setsockopt(internet_socket.fd_num(), SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz)));
  }
  if (conn_id<0) {

    internet_socket.bind(bounce_address);
    internet_socket.connect(peer_sockaddress);
  }
  internet_socket.set_blocking(false);

  mallopt(M_MMAP_THRESHOLD, 64*1024*1024);
  mallopt(M_TRIM_THRESHOLD, 256*1024*1024);

  ShmLink shm;
  shm.init(is_client, conn_id);
  mark("shm.init");

  TCPConfig tcp_config {};
  tcp_config.window_shift=g_opt_mode?8:7;
  tcp_config.rt_timeout=200;

  if (is_client) {
    tcp_config.recv_capacity=524288;
    tcp_config.send_capacity=65536;
  } else {
    tcp_config.recv_capacity=65536;
    tcp_config.send_capacity=1048576;
  }

  if (const char* cap=getenv("TCPSTACK_CAP")) {
    tcp_config.recv_capacity=tcp_config.send_capacity=static_cast<uint64_t>(atoll(cap));
  }
  if (const char* ws=getenv("TCPSTACK_WSHIFT")) {
    tcp_config.window_shift=static_cast<uint8_t>(atoi(ws));
  }
  TCPSegment::skip_checksum_=true;
  TCPPeer tcp {tcp_config};
  tcp.set_std_mode(not g_opt_mode);
  tcp.delayed_ack_=true;

  if (is_client and getenv("TCPSTACK_CLIENT_SKIP")) {
    tcp.set_skip_payload(true);
  }
  bool direct_out=is_client and getenv("TCPSTACK_DIRECT_OUT");
  if (direct_out) {
    tcp.set_skip_payload(true);
  }
  {
    const char* mp=getenv("TCPSTACK_MAXPAY");
    tcp.set_max_payload(mp ? uint32_t(atoi(mp)) : (g_opt_mode ? 16*1024 : 1460));
  }

  Writer& outbound=tcp.outbound_writer();
  Reader& inbound=tcp.inbound_reader();

  const uint16_t my_port=is_client ? 4385 : 4384;
  const uint16_t peer_port=is_client ? 4384 : 4385;

  const auto transmit_tx=[&](TCPMessage msg) {
    uint8_t hdr[20] {};
    const uint32_t seq_raw=msg.sender.get().seqno.unwrap(Wrap32 {0}, 0);
    const bool has_ack=msg.receiver.get().ackno.has_value();
    const uint32_t ack_raw=has_ack ? msg.receiver.get().ackno->unwrap(Wrap32 {0}, 0) : 0;
    const bool rst=msg.sender.get().RST or msg.receiver.get().RST;
    const uint8_t flags=(has_ack ? 0b0001'0000U : 0)|(rst ? 0b0000'0100U : 0)
                         |(msg.sender.get().SYN ? 0b0000'0010U : 0)|(msg.sender.get().FIN ? 0b0000'0001U : 0);

    hdr[0]=uint8_t(my_port>>8);
    hdr[1]=uint8_t(my_port);
    hdr[2]=uint8_t(peer_port>>8);
    hdr[3]=uint8_t(peer_port);
    hdr[4]=uint8_t(seq_raw>>24);
    hdr[5]=uint8_t(seq_raw>>16);
    hdr[6]=uint8_t(seq_raw>>8);
    hdr[7]=uint8_t(seq_raw);
    hdr[8]=uint8_t(ack_raw>>24);
    hdr[9]=uint8_t(ack_raw>>16);
    hdr[10]=uint8_t(ack_raw>>8);
    hdr[11]=uint8_t(ack_raw);
    hdr[12]=uint8_t((TCPSegment::HEADER_LENGTH>>2)<<4);
    hdr[13]=flags;
    hdr[14]=uint8_t(msg.receiver.get().window_size>>8);
    hdr[15]=uint8_t(msg.receiver.get().window_size);

    const auto body=msg.sender.get().payload_view();
    if (shm.zero_copy_ and shm.shared_base_ and not body.empty()) {
      const char* base=shm.shared_base_;
      const char* b=body.data();
      // 只有载荷确实落在共享映射内才走描述符；否则退回复制路径，
      // 避免 body.data()-base 下溢成非法偏移。
      if (b>=base and uint64_t(b-base)<=shm.shared_len_
          and body.size()<=shm.shared_len_-uint64_t(b-base)) {
        shm.push_desc(hdr, sizeof(hdr), uint64_t(b-base), uint32_t(body.size()));
        return;
      }
      if (body.size()>sizeof(ShmSlot::data)-SLOT_BODY) {
        fprintf(stderr, "zero-copy payload outside shared mapping: %zu bytes\n", body.size());
        return;
      }
      shm.push_parts(hdr, sizeof(hdr), body.data(), body.size());
    } else if (shm.zero_copy_) {
      shm.push_desc(hdr, sizeof(hdr), 0, 0);
    } else {
      shm.push_parts(hdr, sizeof(hdr), body.data(), body.size());
    }
  };

  const auto be16=[](const char* q) {
    return static_cast<uint16_t>((uint8_t(q[0])<<8)|uint8_t(q[1]));
  };
  const auto be32=[](const char* q) {
    return (uint32_t(uint8_t(q[0]))<<24)|(uint32_t(uint8_t(q[1]))<<16)
          |(uint32_t(uint8_t(q[2]))<<8)|uint8_t(q[3]);
  };

  uint64_t last_rx_ms=timestamp_ms();
  bool stdout_failed=false;  // stdout 写失败（慢消费者/管道断开）时收尾退出
  const auto flush_peer=[&]()->bool {
    bool got_any=false;
    shm.pop_all([&](const char* p, size_t n, uint32_t rsv) {
      got_any=true;
      if (n<SLOT_BODY) {
        return;
      }
      const uint8_t data_offset=uint8_t(p[12])>>4;
      const uint8_t flags=uint8_t(p[13]);
      const size_t hdr=size_t(data_offset)*4;
      if (hdr<TCPSegment::HEADER_LENGTH or hdr>n) {
        return;
      }
      std::string_view payload;
      if (rsv==1) {
        // 零拷贝描述符：校验偏移落在共享映射内（用减法避免 off+plen 溢出）
        if (n<SLOT_BODY+12) {
          fprintf(stderr, "bad shm descriptor: short slot\n");
          return;
        }
        uint64_t off=0;
        uint32_t plen=0;
        memcpy(&off, p+SLOT_BODY, sizeof(off));
        memcpy(&plen, p+SLOT_BODY+8, sizeof(plen));
        if (plen==0) {
          payload={};
        } else if (shm.shared_base_ and off<=shm.shared_len_
                   and uint64_t(plen)<=shm.shared_len_-off) {
          payload=std::string_view(shm.shared_base_+off, plen);
        } else {
          fprintf(stderr, "bad shm descriptor: off=%llu len=%u cap=%llu\n",
                  (unsigned long long)off, plen, (unsigned long long)shm.shared_len_);
          return;
        }
      } else {
        payload=std::string_view(p+SLOT_BODY, n-SLOT_BODY);
      }
      const bool contiguous_accepted=tcp.receive_raw(
        be32(p+4),
        flags&0b0001'0000,
        be32(p+8),
        flags,
        be16(p+14),
        payload,
        transmit_tx,
        nullptr);
      // 只有真正写入过数据/控制位的段才需要退出直通；纯 ACK 不影响 skip_payload
      if (direct_out and not contiguous_accepted
          and (not payload.empty() or (flags&0b0000'0111U)!=0)) {

        direct_out=false;
        tcp.set_skip_payload(false);
      }
      if (direct_out and contiguous_accepted and not payload.empty()) {
        if (not write_stdout_all(payload.data(), payload.size())) {
          fprintf(stderr, "stdout write failed: %s\n", strerror(errno));
          stdout_failed=true;
        }
      }
    });
    if (got_any) {
      last_rx_ms=timestamp_ms();
    }
    return got_any;
  };

  EventLoop event_loop;

  FileDescriptor input {::dup(STDIN_FILENO)};
  FileDescriptor output {::dup(STDOUT_FILENO)};
  bool stdin_eof=false;
  bool done=false;

  const char* src=nullptr;
  size_t src_len=0;
  if (not is_client) {
    struct stat st {};
    if (fstat(STDIN_FILENO, &st)==0 and S_ISREG(st.st_mode) and st.st_size>0) {

      void* mapped=mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, STDIN_FILENO, 0);
      if (mapped!=MAP_FAILED) {
        src=static_cast<const char*>(mapped);
        src_len=static_cast<size_t>(st.st_size);
        tcp.set_ext_source(src, src_len);
      }
    }
  }

  {
    char zc_path[128];
    if (conn_id>=0) {
      snprintf(zc_path, sizeof(zc_path), "/tmp/usertcp_zc_%s_%d", bounce_port.c_str(), conn_id);
    } else {
      // 非并发 shm 模式的 UDP 弹跳端口对固定为 4384（服务端）/4385（客户端），
      // 两端必须导出同一个路径，不能用各自的 bounce_port 作为键
      snprintf(zc_path, sizeof(zc_path), "/tmp/usertcp_zc_4384");
    }
    if (not is_client) {
      shm.area->zc_flag.store(src ? 1 : 2, std::memory_order_release);
      if (src and pass_fd(true, zc_path, STDIN_FILENO)==0) {
        shm.shared_base_=src;
        shm.shared_len_=src_len;
        shm.zero_copy_=true;
      }
    } else {
      int fd=-1;
      for (int attempt=0; attempt<400; attempt++) {
        const int flag=shm.area->zc_flag.load(std::memory_order_acquire);
        if (flag==2) {
          break;
        }
        if (flag==1) {
          fd=pass_fd(false, zc_path, -1);
          if (fd>=0) {
            break;
          }
        }

        if (attempt>=200) {
          struct timespec ts {0, 1'000'000};
          nanosleep(&ts, nullptr);
        }
      }
      if (fd>=0) {
        struct stat st {};
        if (fstat(fd, &st)==0 and st.st_size>0) {

          void* mapped=mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
          if (mapped!=MAP_FAILED) {
            shm.shared_base_=static_cast<const char*>(mapped);
            shm.shared_len_=static_cast<uint64_t>(st.st_size);
            shm.zero_copy_=true;
          }
        }
        ::close(fd);
      }
    }
    if (shm.zero_copy_) {

      if (not getenv("TCPSTACK_MAXPAY") && g_opt_mode) {
        tcp.set_max_payload(1024*1024);
      }
      if (is_client) {

        tcp.set_skip_payload(true);
        direct_out=true;
      }
    }
    mark("after-fd/mmap");
  }

  if (not is_client and not src) {

      // 路由器 -> 主机的帧
    event_loop.add_rule(
      "stdin to sender",
      input,
      Direction::In,
      [&] {
        while (not stdin_eof) {
          const uint64_t cap=outbound.available_capacity();
          if (cap==0) {
            break;
          }
          static thread_local std::string read_buf;

          const size_t nread=input.read_into(read_buf, std::min<uint64_t>(1024*1024, cap));

          if (nread==0) {
            outbound.close();
            stdin_eof=true;
            break;
          }
          outbound.push(std::string_view(read_buf.data(), nread));
        }
        tcp.push(transmit_tx);
        flush_peer();
      },
      [&] {return not stdin_eof and tcp.has_ackno() and outbound.available_capacity()>0;});
  }

  {

      // 路由器 -> 外部的帧
    event_loop.add_rule(
      "inbound to stdout",
      output,
      Direction::Out,
      [&] {
        while (inbound.bytes_buffered()) {
          const auto n=output.write(inbound.peek());
          inbound.pop(n);
          if (n==0) {
            break;
          }
        }

        tcp.send_window_update(transmit_tx);
        if (is_client and inbound.is_finished() and inbound.bytes_buffered()==0) {
          done=true;
        }
      },
      [&] {return inbound.bytes_buffered()>0 or (is_client and inbound.is_finished() and not done);});
  }

  event_loop.add_rule(
    "frames from peer",
    internet_socket,
    Direction::In,
    [&] {
      for (;;) {
        string token(1, '\0');
        internet_socket.read(token);
        if (token.empty()) {
          break;
        }
      }
      flush_peer();
    });

  if (is_client) {
    tcp.push(transmit_tx);
  }

  const auto feed_stdin=[&]() {
    if (is_client or src or stdin_eof) {
      return;
    }
    while (outbound.available_capacity()>0) {
      pollfd pfd {input.fd_num(), POLLIN, 0};
      if (::poll(&pfd, 1, 0)<=0) {
        return;
      }
      static thread_local std::string read_buf;
      const size_t nread=input.read_into(read_buf, std::min<uint64_t>(1024*1024, outbound.available_capacity()));
      if (nread==0) {
        outbound.close();
        stdin_eof=true;
        return;
      }
      outbound.push(std::string_view(read_buf.data(), nread));
    }
  };

  const bool timing=getenv("TCPSTACK_TIMING")!=nullptr;
  const auto nsec=[] {return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());};
  uint64_t n_iter=0, acc_wait=0, acc_work=0, acc_push=0, acc_flush=0;
  const uint64_t loop_t0=timing ? nsec() : 0;
  auto base_time=timestamp_us_app();
  while (not done) {
    feed_stdin();
    if (stdout_failed) {
      break;
    }

    const bool busy=getenv("TCPSTACK_BUSY")!=nullptr;

    const int wait_ms=0;
    const uint64_t t0=timing ? nsec() : 0;
    if (EventLoop::Result::Exit==event_loop.wait_next_event(wait_ms)) {
      break;
    }
    if (timing) {
      acc_wait+=nsec()-t0;
      ++n_iter;
    }
    const auto next_time=timestamp_us_app();
    const auto elapsed=next_time>base_time ? next_time-base_time : 0;
    if (elapsed>=200) {
      base_time=next_time;
      tcp.tick_us(elapsed, transmit_tx);
    }
    const uint64_t t1=timing ? nsec() : 0;
    if (not is_client and tcp.has_ackno()) {
      tcp.push(transmit_tx);
    }
    if (timing) {
      acc_push+=nsec()-t1;
      acc_work+=nsec()-t1;
    }
    const uint64_t t2=timing ? nsec() : 0;
    const bool got_frames=flush_peer();
    if (not busy) {

      static const uint64_t spin_ns=[]() {
        const char* e=getenv("TCPSTACK_SPIN_US");
        return (e ? (uint64_t)atoll(e) : 50ULL)*1000ULL;
      }();
      static int miss=0;
      static uint64_t idle_since=0;
      if (got_frames) {
        idle_since=0;
        miss=0;
      } else if (++miss<32) {

      } else {
        const uint64_t now_ns=nsec();
        if (idle_since==0) {
          idle_since=now_ns;
        } else if (now_ns-idle_since>spin_ns) {
          idle_since=0;
          if (shm.my_wake_) {
            const uint32_t expect=shm.my_wake_->load(std::memory_order_acquire);
            futex_wait_ms(shm.my_wake_, expect, 2);
          }
        }
      }
    }
    if (timing) {
      acc_flush+=nsec()-t2;
    }
    if (tcp.has_ackno()) {
      tcp.flush_ack(transmit_tx);
    }
    if (not busy) {
      if (conn_id<0 and getenv("TCPSTACK_UDPWAKE")) {
        shm.send_wake(internet_socket);
      }
    }
    if (is_client) {
      if (inbound.is_finished() and inbound.bytes_buffered()==0) {
        done=true;
      }
    } else if (tcp.sender().fin_sent() and (tcp.sender().sequence_numbers_in_flight()==0
                                              or timestamp_ms()-last_rx_ms>50)) {

      done=true;
    }
    if (not tcp.active()) {
      done=true;
    }
  }

  if (timing) {
    std::cerr<<"TIMING "<<(is_client ? "client" : "server")<<" iter="<<n_iter<<" loop_ms="<<(nsec()-loop_t0)/1e6
             <<" wait_ms="<<acc_wait/1e6<<" work_ms="<<acc_work/1e6<<" push_ms="<<acc_push/1e6
             <<" flush_ms="<<acc_flush/1e6
             <<" total_ms="<<(nsec_pb()-pb_t0)/1e6<<"\n";
  }
  if (src) {
    tcp.set_ext_source(nullptr, 0);
    ::munmap(const_cast<char*>(src), src_len);
  }
  if (is_client and shm.shared_base_) {
    ::munmap(const_cast<char*>(shm.shared_base_), shm.shared_len_);
  }

  if (shm.area) {
    ::munmap(static_cast<void*>(shm.area), sizeof(ShmArea));
    shm.area=nullptr;
  }
  if (shm.shm_fd_>=0) {
    ::close(shm.shm_fd_);
    shm.shm_fd_=-1;
  }

  if (conn_id>=0 and not is_client) {
    char namebuf[64];
    snprintf(namebuf, sizeof(namebuf), "/usertcp_e2e_shm_%d", conn_id);
    ::shm_unlink(namebuf);
  }
}

// NOLINTEND(*-cognitive-complexity)
void print_usage(const string& argv0)
{
  cerr<<"Usage: "<<argv0<<" client HOST PORT [debug]\n";
  cerr<<"or     "<<argv0<<" server HOST PORT [debug]\n";
}

// 端到端测试入口
int main(int argc, char* argv[])
{
  try {
    if (argc<=0) {
      abort();
    }

    auto args=span(argv, argc);

    if (argc!=4 and argc!=5) {
      print_usage(args[0]);
      return EXIT_FAILURE;
    }

    if (args[1]!="client"s and args[1]!="server"s) {
      print_usage(args[0]);
      return EXIT_FAILURE;
    }

    const bool is_client=args[1]=="client"s;

    if (getenv("TCPSTACK_NET")) {
      program_body_net(is_client, args[2], args[3], argc==5);
      return EXIT_SUCCESS;
    }

    if (getenv("TCPSTACK_CONCURRENCY")) {
      char ctl_path[64];
      snprintf(ctl_path, sizeof(ctl_path), "/tmp/usertcp_ctl_%s", args[3]);
      if (is_client) {
        const int conn_id=int(getpid()&0x7fffffff);
        int sock=::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr {};
        addr.sun_family=AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ctl_path);
        bool ok=false;
        for (int i=0; i<500 and not ok; i++) {
          if (::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))==0) {
            ok=true;
          } else {
            ::usleep(2000);
          }
        }
        if (not ok) {
          std::cerr<<"ctl connect failed\n";
          return EXIT_FAILURE;
        }
        const uint64_t wire=uint64_t(conn_id);
        if (::write(sock, &wire, sizeof(wire))!=ssize_t(sizeof(wire))) {
          std::cerr<<"ctl write failed\n";
          return EXIT_FAILURE;
        }
        ::close(sock);
        program_body(true, args[2], args[3], argc==5, conn_id);
      } else {
        ::unlink(ctl_path);
        int listen_fd=::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr {};
        addr.sun_family=AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ctl_path);
        if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))<0 or ::listen(listen_fd, 64)<0) {
          std::cerr<<"ctl bind failed\n";
          return EXIT_FAILURE;
        }
        ::signal(SIGCHLD, SIG_IGN);
        for (;;) {
          const int client_fd=::accept(listen_fd, nullptr, nullptr);
          if (client_fd<0) {
            continue;
          }
          uint64_t conn_id=0;
          if (::read(client_fd, &conn_id, sizeof(conn_id))!=ssize_t(sizeof(conn_id))) {
            ::close(client_fd);
            continue;
          }
          ::close(client_fd);
          if (::fork()==0) {
            ::close(listen_fd);
            program_body(false, args[2], args[3], argc==5, int(conn_id&0x7fffffff));
            ::_exit(0);
          }
        }
      }
      return EXIT_SUCCESS;
    }

    int nconn=1;
    if (not is_client) {
      if (const char* e=getenv("TCPSTACK_CONNECTIONS")) {
        const int v=atoi(e);
        nconn=v>0 ? v : 1;
      }
    }
    for (int i=0; i<nconn; i++) {
      program_body(is_client, args[2], args[3], argc==5, -1);
      if (not is_client) {
        std::cerr<<"SERVED "<<(i+1)<<"\n";
      }
    }
  } catch (const exception& e) {
    cerr<<e.what()<<"\n";
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
