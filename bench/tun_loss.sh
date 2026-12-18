#!/usr/bin/env bash
# 真实 tun 路径丢包验证：两个 netns 用 veth 直连，各自通过 tun 设备喂 TCPOverIPv4UserSocket
# 默认 1MB、20Mbit、5ms、限队 32 包、双向 5% 丢包；校验 MD5 并统计抓到的 SACK 行
# 用法：LOSS=5 RATE=20mbit DELAY=5ms QLIMIT=32 TIMEOUT=90 bash bench/tun_loss.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

LOSS="${LOSS:-5}"
RATE="${RATE:-20mbit}"
QLIMIT="${QLIMIT:-32}"
DELAY="${DELAY:-5ms}"
TO="${TIMEOUT:-90}"
SEED="${FILE:-$SEED_DIR/1m.bin}"
TUN_BIN="${TCPSTACK_TCP_IPV4_BIN:-$ROOT/build/apps/tcp_ipv4}"
CAPTURE="${CAPTURE:-1}"
SERVER_NS=usertcp_s
CLIENT_NS=usertcp_c
SERVER_TUN=utun0
CLIENT_TUN=utun1

ensure_seeds
mkdir -p "$OUT_DIR"
SM=$(md5sum "$SEED" | awk '{print $1}')

cleanup_tun() {
  pgrep -f "^$TUN_BIN .*utun" >/dev/null 2>&1 && pkill -f "^$TUN_BIN .*utun" 2>/dev/null || true
  ip netns del "$SERVER_NS" 2>/dev/null || true
  ip netns del "$CLIENT_NS" 2>/dev/null || true
}
trap cleanup_tun EXIT
cleanup_tun

ip netns add "$SERVER_NS"
ip netns add "$CLIENT_NS"
ip link add ut_v0 type veth peer name ut_v1
ip link set ut_v0 netns "$SERVER_NS"
ip link set ut_v1 netns "$CLIENT_NS"
ip netns exec "$SERVER_NS" ip addr add 10.20.0.1/24 dev ut_v0
ip netns exec "$CLIENT_NS" ip addr add 10.20.0.2/24 dev ut_v1
ip netns exec "$SERVER_NS" ip link set ut_v0 mtu 1548 up
ip netns exec "$CLIENT_NS" ip link set ut_v1 mtu 1548 up
ip netns exec "$SERVER_NS" ip link set lo up
ip netns exec "$CLIENT_NS" ip link set lo up

ip netns exec "$SERVER_NS" ip tuntap add dev "$SERVER_TUN" mode tun
ip netns exec "$SERVER_NS" ip addr add 169.254.200.1/24 dev "$SERVER_TUN"
ip netns exec "$SERVER_NS" ip link set "$SERVER_TUN" up

ip netns exec "$CLIENT_NS" ip tuntap add dev "$CLIENT_TUN" mode tun
ip netns exec "$CLIENT_NS" ip link set "$CLIENT_TUN" up
ip netns exec "$CLIENT_NS" ip route replace 169.254.144.0/24 dev "$CLIENT_TUN"
ip netns exec "$CLIENT_NS" ip route replace 169.254.200.0/24 via 10.20.0.1
ip netns exec "$SERVER_NS" ip route replace 169.254.144.0/24 via 10.20.0.2

ip netns exec "$SERVER_NS" sysctl -q -w net.ipv4.ip_forward=1
ip netns exec "$CLIENT_NS" sysctl -q -w net.ipv4.ip_forward=1
ip netns exec "$SERVER_NS" sysctl -q -w net.ipv4.conf.all.send_redirects=0
ip netns exec "$CLIENT_NS" sysctl -q -w net.ipv4.conf.all.send_redirects=0
for p in all ut_v0 "$SERVER_TUN"; do ip netns exec "$SERVER_NS" sysctl -q -w "net.ipv4.conf.$p.rp_filter=0" 2>/dev/null || true; done
for p in all ut_v1 "$CLIENT_TUN"; do ip netns exec "$CLIENT_NS" sysctl -q -w "net.ipv4.conf.$p.rp_filter=0" 2>/dev/null || true; done

ip netns exec "$SERVER_NS" tc qdisc add dev ut_v0 root netem delay "$DELAY" rate "$RATE" limit "$QLIMIT" loss "${LOSS}%"
ip netns exec "$CLIENT_NS" tc qdisc add dev ut_v1 root netem delay "$DELAY" rate "$RATE" limit "$QLIMIT" loss "${LOSS}%"

cap_pid=""
if [[ "$CAPTURE" == "1" ]]; then
  ip netns exec "$SERVER_NS" timeout "$TO" tcpdump -ni ut_v0 -v -c 250 > "$OUT_DIR/tun_capture.txt" 2>&1 &
  cap_pid=$!
  sleep 0.3
fi

ip netns exec "$SERVER_NS" "$TUN_BIN" -l -d "$SERVER_TUN" x 13002 < "$SEED" >"$OUT_DIR/tun_server.out" 2>"$OUT_DIR/tun_server.err" &
sp=$!
sleep 0.8
t0=$(date +%s.%N)
timeout "$TO" ip netns exec "$CLIENT_NS" "$TUN_BIN" -d "$CLIENT_TUN" 169.254.200.9 13002 < /dev/null >"$OUT_DIR/tun_recv.bin" 2>"$OUT_DIR/tun_client.err"
rc=$?
t1=$(date +%s.%N)
echo "TIME $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.3f", b-a}')"
echo "RCS $rc"
for _ in $(seq 1 30); do kill -0 "$sp" 2>/dev/null || break; sleep 0.1; done
kill "$sp" 2>/dev/null || true
wait "$sp" 2>/dev/null || true
if [[ -n "$cap_pid" ]]; then kill "$cap_pid" 2>/dev/null || true; wait "$cap_pid" 2>/dev/null || true; fi
echo "SIZE $(stat -c%s "$OUT_DIR/tun_recv.bin" 2>/dev/null || echo 0)"
M=$(md5sum "$OUT_DIR/tun_recv.bin" 2>/dev/null | awk '{print $1}')
echo "MATCH $([ "$M" = "$SM" ] && echo YES || echo NO)"
if [[ -f "$OUT_DIR/tun_capture.txt" ]]; then
  echo "SACK_LINES $(grep -c 'sack' "$OUT_DIR/tun_capture.txt" || true)"
  echo "SYN_OPTIONS $(grep -m1 'Flags \[S\]' "$OUT_DIR/tun_capture.txt" | sed -n 's/.*options \[\([^]]*\)\].*/\1/p')"
fi
for pair in "$SERVER_NS:ut_v0" "$CLIENT_NS:ut_v1"; do
  ns="${pair%%:*}"; dev="${pair##*:}"
  st=$(ip netns exec "$ns" tc -s qdisc show dev "$dev" 2>/dev/null | grep -m1 'Sent' || true)
  echo "QDISC_${dev} ${st:-none}"
done
