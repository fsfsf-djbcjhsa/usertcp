#!/usr/bin/env bash
# 内核 TCP 同链路对照；参数 1 = cubic | bbr
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"
CC="${1:-cubic}"
LOSS="${LOSS:-1}"
RATE="${RATE:-4mbit}"
QLIMIT="${QLIMIT:-32}"
DELAY="${DELAY:-50ms}"
TO="${TIMEOUT:-300}"
SEED="${FILE:-$SEED_DIR/1m.bin}"
ensure_seeds
mkdir -p "$OUT_DIR"
SM=$(md5sum "$SEED" | awk '{print $1}')

trap cleanup_netns EXIT
setup_netns "$DELAY" "$RATE" "$QLIMIT" "$LOSS"
if [[ "$CC" == "bbr" ]]; then
  ip netns exec ns1 sysctl -q -w net.ipv4.tcp_congestion_control=bbr
  ip netns exec ns2 sysctl -q -w net.ipv4.tcp_congestion_control=bbr
fi

ip netns exec ns1 "$BIN_TCP_NATIVE" -l 10.9.0.1 4384 < "$SEED" > /dev/null 2>"$OUT_DIR/kern_server.err" &
sp=$!
sleep 0.5
t0=$(date +%s.%N)
timeout "$TO" ip netns exec ns2 "$BIN_TCP_NATIVE" 10.9.0.1 4384 < /dev/null > "$OUT_DIR/kern_recv.bin" 2>"$OUT_DIR/kern_client.err"
rc=$?
t1=$(date +%s.%N)
kill "$sp" 2>/dev/null || true
wait "$sp" 2>/dev/null || true
echo "TIME $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.3f", b-a}')"
echo "RCS $rc"
echo "SIZE $(stat -c%s "$OUT_DIR/kern_recv.bin" 2>/dev/null || echo 0)"
M=$(md5sum "$OUT_DIR/kern_recv.bin" 2>/dev/null | awk '{print $1}')
echo "MATCH $([ "$M" = "$SM" ] && echo YES || echo NO)"
print_qdisc_drops
