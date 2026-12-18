// webget 客户端：解析 URL、建立连接并下载响应
#include "tcp_user_socket.hh"

#include <cstdlib>
#include <iostream>
#include <span>
#include <string>

using namespace std;

// 请求指定主机和路径并输出响应
void get_URL(const string& host, const string& path)
{
  TunTCPSocket sock;
  sock.connect(Address(host,"http"));
  std::string request,response;
  request+="GET "+path+" HTTP/1.1\r\n";
  request+="Host: "+host+"\r\n";
  request+="Connection: close\r\n";
  request+="\r\n";
  sock.write(request);
  while(sock.eof()==false){
    std::string chunk;
    sock.read(chunk);
    response+=chunk;
  }
  std::cout<<response;
  sock.wait_until_closed();
}

// webget 入口
int main(int argc, char* argv[])
{
  try {
    if (argc<=0) {
      abort();  // 严谨起见：argc <= 0 时不要访问 argv[0]
    }

    auto args=span(argv, argc);

    // 本程序接收两个命令行参数：主机名（hostname）和 URL 的路径（path）部分
    // 若这两个参数没给全（加上程序名本身，参数总数应为 3），则打印用法提示
    if (argc!=3) {
      cerr<<"Usage: "<<args.front()<<" HOST PATH\n";
      cerr<<"\tExample: " << args.front() << " example.com /index.html\n";
      return EXIT_FAILURE;
    }

    // 获取命令行参数
    const string host {args[1]};
    const string path {args[2]};

    // 调用学生实现的函数
    get_URL(host, path);
  } catch (const exception& e) {
    cerr<<e.what()<<"\n";
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
