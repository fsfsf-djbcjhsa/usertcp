#pragma once

#include "socket.hh"

// 把 socket 输入输出复制到 stdin/stdout，直到结束
void bidirectional_stream_copy(Socket& socket, std::string_view peer_name);
