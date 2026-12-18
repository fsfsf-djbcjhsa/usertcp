#!/usr/bin/env bash
# usertcp 基准（默认标准模式：std_mode + ACK credit + 带宽 pacing；导出 TCPSTACK_OPT=1 可切到自建增强模式）
# 用法： LOSS=1 RATE=4mbit QLIMIT=32 FILE=bench/seeds/1m.bin bash bench/drop_std.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

LOSS="${LOSS:-1}"
RATE="${RATE:-4mbit}"
QLIMIT="${QLIMIT:-32}"
DELAY="${DELAY:-50ms}"
TO="${TIMEOUT:-240}"
SEED="${FILE:-$SEED_DIR/1m.bin}"
ensure_seeds
mkdir -p "$OUT_DIR"
SM=$(md5sum "$SEED" | awk '{print $1}')

trap cleanup_netns EXIT
setup_netns "$DELAY" "$RATE" "$QLIMIT" "$LOSS"

ip netns exec ns1 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 ${EXTRA:-} TCPSTACK_HOLESTATS=1 \
  "$BIN_OPT" server 10.9.0.1 4384 < "$SEED" > /dev/null 2>"$OUT_DIR/usertcp_server.err" &
sp=$!
sleep 0.5
t0=$(date +%s.%N)
timeout "$TO" ip netns exec ns2 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 TCPSTACK_HOLESTATS=1 TCPSTACK_ZEROPKT=1 ${EXTRA:-} \
  "$BIN_OPT" client 10.9.0.1 4384 < /dev/null > "$OUT_DIR/usertcp_recv.bin" 2>"$OUT_DIR/usertcp_client.err"
rc=$?
t1=$(date +%s.%N)
echo "TIME $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.3f", b-a}')"
echo "RCS $rc"
for _ in $(seq 1 20); do kill -0 "$sp" 2>/dev/null || break; sleep 0.1; done
kill "$sp" 2>/dev/null || true
wait "$sp" 2>/dev/null || true
echo "SIZE $(stat -c%s "$OUT_DIR/usertcp_recv.bin" 2>/dev/null || echo 0)"
M=$(md5sum "$OUT_DIR/usertcp_recv.bin" 2>/dev/null | awk '{print $1}')
echo "MATCH $([ "$M" = "$SM" ] && echo YES || echo NO)"
grep "S STATS" "$OUT_DIR/usertcp_server.err" | tail -1 || true
grep "HOLESTAT" "$OUT_DIR/usertcp_server.err" | tail -1 || true
echo "RTOFIRES $(grep -c RTOFIRE "$OUT_DIR/usertcp_server.err" || true)"
print_qdisc_drops
