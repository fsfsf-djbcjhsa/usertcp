#!/usr/bin/env python3
"""公平性对照用的最小内核 TCP 收发器：可指定每个 socket 的拥塞控制算法"""

import socket
import sys


def main() -> None:
    mode, host, port_s, cc, path = sys.argv[1:6]
    port = int(port_s)
    if mode == "server":
        with open(path, "rb") as f:
            data = f.read()
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.setsockopt(socket.IPPROTO_TCP, socket.TCP_CONGESTION, cc.encode())
        srv.bind((host, port))
        srv.listen(1)
        conn, _ = srv.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_CONGESTION, cc.encode())
        conn.sendall(data)
        conn.shutdown(socket.SHUT_WR)
        conn.close()
        srv.close()
    elif mode == "client":
        cli = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        cli.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        cli.connect((host, port))
        with open(path, "wb") as f:
            while True:
                buf = cli.recv(65536)
                if not buf:
                    break
                f.write(buf)
        cli.close()
    else:
        raise SystemExit("usage: tcp_cc_copy.py {server|client} host port cc file")


if __name__ == "__main__":
    main()
