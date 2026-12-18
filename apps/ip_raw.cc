#include "socket.hh"

using namespace std;

class RawSocket : public DatagramSocket
{
public:
  RawSocket() : DatagramSocket(AF_INET, SOCK_RAW, IPPROTO_RAW) {}
};

int main()
{
  // 在这里构造 IP/UDP 数据报，并像 1 月 10 日课上那样用 RawSocket 发送

  return 0;
}
