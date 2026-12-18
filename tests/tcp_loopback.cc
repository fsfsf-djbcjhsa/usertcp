#include "check.hh"
#include "tcp_peer.hh"

#include <deque>
#include <string>
#include <utility>

namespace {

struct Link
{
  std::deque<TCPMessage> queue {};

  void enqueue(TCPMessage msg)
  {
    TCPMessage stored;
    stored.sender.get_mut()=msg.sender.get();
    stored.sender.get_mut().ext_payload={};
    stored.receiver.get_mut()=msg.receiver.get();
    queue.push_back(std::move(stored));
  }
};

void deliver(Link& link, TCPPeer& receiver, Link& reply)
{
  while(!link.queue.empty()) {
    TCPMessage msg=std::move(link.queue.front());
    link.queue.pop_front();
    receiver.receive(std::move(msg), [&](TCPMessage out) {reply.enqueue(std::move(out));});
  }
}

std::string drain(Reader& reader)
{
  std::string out;
  while(reader.bytes_buffered()>0) {
    const auto chunk=reader.peek();
    out.append(chunk);
    reader.pop(chunk.size());
  }
  return out;
}

void run_case(bool drop_first_data)
{
  TCPConfig cfg;
  cfg.send_capacity=16384;
  cfg.recv_capacity=16384;
  cfg.rt_timeout=100;
  cfg.window_shift=0;
  cfg.isn=Wrap32 {1000};

  TCPConfig server_cfg=cfg;
  server_cfg.isn=Wrap32 {7000};

  TCPPeer client(cfg);
  TCPPeer server(server_cfg);
  Link c2s;
  Link s2c;
  bool dropped=false;

  auto client_send=[&](TCPMessage msg) {
    if(drop_first_data && !dropped && msg.sender.get().payload_size()>0) {
      dropped=true;
      return;
    }
    c2s.enqueue(std::move(msg));
  };
  auto server_send=[&](TCPMessage msg) {s2c.enqueue(std::move(msg));};

  client.push(client_send);
  bool connected=false;
  for(int i=0; i<30 && !connected; ++i) {
    deliver(c2s, server, s2c);
    deliver(s2c, client, c2s);
    if(client.has_ackno() && server.has_ackno()) {
      connected=true;
      break;
    }
    client.tick(10, client_send);
    server.tick(10, server_send);
    client.push(client_send);
    server.push(server_send);
  }
  REQUIRE(connected);

  const std::string up="client-to-server: UserTCP loopback test payload 0123456789";
  const std::string down="server-to-client: UserTCP loopback test payload abcdefghij";
  client.outbound_writer().push(up);
  client.outbound_writer().close();
  server.outbound_writer().push(down);
  server.outbound_writer().close();

  client.push(client_send);
  server.push(server_send);
  for(int i=0; i<400; ++i) {
    deliver(c2s, server, s2c);
    deliver(s2c, client, c2s);
    client.tick(20, client_send);
    server.tick(20, server_send);
    client.push(client_send);
    server.push(server_send);
    deliver(c2s, server, s2c);
    deliver(s2c, client, c2s);
  }

  if(drop_first_data) {
    REQUIRE(dropped);
  }
  REQUIRE(drain(server.inbound_reader())==up);
  REQUIRE(drain(client.inbound_reader())==down);
  REQUIRE(server.inbound_reader().is_finished());
  REQUIRE(client.inbound_reader().is_finished());
}

}

int main()
{
  run_case(false);
  run_case(true);
  return 0;
}
