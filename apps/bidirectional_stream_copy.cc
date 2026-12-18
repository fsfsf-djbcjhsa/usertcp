#include "bidirectional_stream_copy.hh"

#include "byte_stream.hh"
#include "eventloop.hh"

#include <iostream>
#include <unistd.h>

using namespace std;

void bidirectional_stream_copy(Socket& socket, string_view peer_name)
{
  constexpr size_t buffer_size=1048576;

  EventLoop eventloop {};
  FileDescriptor input {STDIN_FILENO};
  FileDescriptor output {STDOUT_FILENO};
  ByteStream outbound {buffer_size};
  ByteStream inbound {buffer_size};
  bool outbound_shutdown {false};
  bool inbound_shutdown {false};

  socket.set_blocking(false);
  input.set_blocking(false);
  output.set_blocking(false);

  // 规则 1：从 stdin 读到出站字节流
  eventloop.add_rule(
    "read from stdin into outbound byte stream",
    input,
    Direction::In,
    [&] {
      // 性能修复：禁整块 resize（1MB 零填充），64KB 分块循环读
      while (true) {
        const uint64_t cap=std::min<uint64_t>(outbound.writer().available_capacity(), 65536);
        if (cap==0) {
          break;
        }
        string data;
        data.resize(cap);
        input.read(data);
        if (data.empty()) {
          break;
        }
        outbound.writer().push(move(data));
        if (input.eof()) {
          outbound.writer().close();
          break;
        }
      }
    },
    [&] {
      return !outbound.has_error() and !inbound.has_error() and (outbound.writer().available_capacity()>0)
             and !outbound.writer().is_closed();
    },
    [&] {outbound.writer().close();},
    [&] {
      cerr<<"DEBUG: Outbound stream had error from source.\n";
      outbound.set_error();
      inbound.set_error();
    });

  // 规则 2：从出站字节流读到 socket
  eventloop.add_rule(
    "read from outbound byte stream into socket",
    socket,
    Direction::Out,
    [&] {
      while (outbound.reader().bytes_buffered()) {
        size_t n=0;
        try {
          n=socket.write(outbound.reader().peek());
        } catch (const std::runtime_error&) {
          break; // socketpair 满，等下轮 POLLOUT
        }
        outbound.reader().pop(n);
        if (n==0) {
          break;
        }
      }
      if (outbound.reader().is_finished()) {
        socket.shutdown(SHUT_WR);
        outbound_shutdown=true;
        cerr<<"DEBUG: Outbound stream to "<<peer_name<<" finished.\n";
      }
    },
    [&] {
      return outbound.reader().bytes_buffered() or (outbound.reader().is_finished() and not outbound_shutdown);
    },
    [&] {outbound.writer().close();},
    [&] {
      cerr<<"DEBUG: Outbound stream had error from destination.\n";
      outbound.set_error();
      inbound.set_error();
    });

  // 规则 3：从 socket 读到入站字节流
  eventloop.add_rule(
    "read from socket into inbound byte stream",
    socket,
    Direction::In,
    [&] {
      // 性能修复：禁整块 resize（1MB 零填充），64KB 分块循环读
      while (true) {
        const uint64_t cap=std::min<uint64_t>(inbound.writer().available_capacity(), 65536);
        if (cap==0) {
          break;
        }
        string data;
        data.resize(cap);
        socket.read(data);
        if (data.empty()) {
          break;
        }
        inbound.writer().push(move(data));
        if (socket.eof()) {
          inbound.writer().close();
          break;
        }
      }
    },
    [&] {
      return !inbound.has_error() and !outbound.has_error() and (inbound.writer().available_capacity()>0)
             and !inbound.writer().is_closed();
    },
    [&] {inbound.writer().close();},
    [&] {
      cerr<<"DEBUG: Inbound stream had error from source.\n";
      outbound.set_error();
      inbound.set_error();
    });

  // 规则 4：从入站字节流读到 stdout
  eventloop.add_rule(
    "read from inbound byte stream into stdout",
    output,
    Direction::Out,
    [&] {
      while (inbound.reader().bytes_buffered()) {
        size_t n=0;
        try {
          n=output.write(inbound.reader().peek());
        } catch (const std::runtime_error&) {
          break;
        }
        inbound.reader().pop(n);
        if (n==0) {
          break;
        }
      }
      if (inbound.reader().is_finished()) {
        output.close();
        inbound_shutdown=true;
        cerr<<"DEBUG: Inbound stream from "<<peer_name<<" finished"
            <<(inbound.has_error() ? " uncleanly.\n" : ".\n");
      }
    },
    [&] {
      return inbound.reader().bytes_buffered() or (inbound.reader().is_finished() and not inbound_shutdown);
    },
    [&] {inbound.writer().close();},
    [&] {
      cerr<<"DEBUG: Inbound stream had error from destination.\n";
      outbound.set_error();
      inbound.set_error();
    });

  // 循环直到结束
  while (true) {
    if (EventLoop::Result::Exit==eventloop.wait_next_event(-1)) {
      return;
    }
  }
}
