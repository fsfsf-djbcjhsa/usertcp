// TCPSocket 到 TCPUserSocket 的桥接入口
#include "tcp_user_socket_impl.hh"

// TCPUserSocket 对 TCPOverIPv4OverTunFdAdapter 及丢包版的特化
template class TCPUserSocket<TCPOverIPv4OverTunFdAdapter>;
template class TCPUserSocket<LossyFdAdapter<TCPOverIPv4OverTunFdAdapter>>;
