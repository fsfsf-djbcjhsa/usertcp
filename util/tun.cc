#include "tun.hh"
#include "exception.hh"

#include <cstring>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <sys/ioctl.h>

static constexpr const char* CLONEDEV="/dev/net/tun";

using namespace std;

//! devname 是创建时指定的 TUN/TAP 设备名
//! is_tun=true 为 TUN（IP 数据报），false 为 TAP（以太网帧）
//!
//! 调用前需先用 root 执行：ip tuntap add mode tun user `username` name `devname`

TunTapFD::TunTapFD(const string& devname, const bool is_tun)
  : FileDescriptor(::CheckSystemCall("open", open(CLONEDEV, O_RDWR|O_CLOEXEC)))
{
  struct ifreq tun_req
  {};

  tun_req.ifr_flags=static_cast<int16_t>((is_tun ? IFF_TUN : IFF_TAP)|IFF_NO_PI); // 不要 packetinfo

  // 把 devname 复制到 ifr_name 并保证以 0 结尾

  strncpy(static_cast<char*>(tun_req.ifr_name), devname.data(), IFNAMSIZ-1);
  tun_req.ifr_name[IFNAMSIZ-1]='\0';

  CheckSystemCall("ioctl", ioctl(fd_num(), TUNSETIFF, static_cast<void*>(&tun_req)));
}
