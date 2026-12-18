#!/usr/bin/env bash
# 非理想链路补充测试：乱序 / 抖动 / 突发丢包 / 混合损伤
# 用法：IMPAIR=reorder|jitter|burst5|burst1|mix bash bench/impair.sh {usertcp|cubic|bbr}
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"
STACK="${1:-usertcp}"
IMPAIR="${IMPAIR:-reorder}"
RATE="${RATE:-4mbit}"
QLIMIT="${QLIMIT:-32}"
DELAY="${DELAY:-50ms}"
TO="${TIMEOUT:-300}"
SEED="${FILE:-$SEED_DIR/1m.bin}"
ensure_seeds
mkdir -p "$OUT_DIR"
SM=$(md5sum "$SEED" | awk '{print $1}')

case "$IMPAIR" in
  reorder) NE="delay ${DELAY} rate ${RATE} limit ${QLIMIT} loss 0% reorder ${REORDER:-10%} 50%" ;;
  jitter)  NE="delay ${DELAY} ${JITTER:-15ms} distribution normal rate ${RATE} limit ${QLIMIT} loss 0%" ;;
  burst5)  NE="delay ${DELAY} rate ${RATE} limit ${QLIMIT} loss gemodel 5% 20% 10% 10%" ;;
  burst1)  NE="delay ${DELAY} rate ${RATE} limit ${QLIMIT} loss gemodel 1% 10% 70% 0.1%" ;;
  mix)     NE="delay ${DELAY} ${JITTER:-10ms} distribution normal rate ${RATE} limit ${QLIMIT} loss 1% reorder ${REORDER:-5%} 50%" ;;
  *) echo "usage: IMPAIR=reorder|jitter|burst5|burst1|mix $0 {usertcp|cubic|bbr}" >&2; exit 2 ;;
esac

setup_impair() {
  cleanup_netns
  ip netns add ns1; ip netns add ns2
  ip link add veth1 type veth peer name veth2
  ip link set veth1 netns ns1; ip link set veth2 netns ns2
  ip netns exec ns1 ip addr add 10.9.0.1/24 dev veth1
  ip netns exec ns2 ip addr add 10.9.0.2/24 dev veth2
  ip netns exec ns1 ip link set veth1 mtu 1548 up
  ip netns exec ns2 ip link set veth2 mtu 1548 up
  ip netns exec ns1 ip link set lo up; ip netns exec ns2 ip link set lo up
  ip netns exec ns1 tc qdisc add dev veth1 root netem $NE
  ip netns exec ns2 tc qdisc add dev veth2 root netem $NE
}

trap cleanup_netns EXIT
setup_impair || { echo "TC_FAIL $NE"; exit 1; }
echo "CASE stack=$STACK impair=$IMPAIR netem=$NE"

if [[ "$STACK" == "usertcp" ]]; then
  ip netns exec ns1 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 TCPSTACK_ZEROPKT=1 ${EXTRA:-} \
    "$BIN_OPT" server 10.9.0.1 4384 < "$SEED" > /dev/null 2>"$OUT_DIR/usertcp_server.err" &
  sp=$!
  sleep 0.5
  t0=$(date +%s.%N)
  timeout "$TO" ip netns exec ns2 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 TCPSTACK_HOLESTATS=1 TCPSTACK_ZEROPKT=1 ${EXTRA:-} \
    "$BIN_OPT" client 10.9.0.1 4384 < /dev/null > "$OUT_DIR/usertcp_recv.bin" 2>"$OUT_DIR/usertcp_client.err"
  rc=$?
  t1=$(date +%s.%N)
  for _ in $(seq 1 20); do kill -0 "$sp" 2>/dev/null || break; sleep 0.1; done
  kill "$sp" 2>/dev/null || true; wait "$sp" 2>/dev/null || true
  echo "TIME $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.3f", b-a}')"
  echo "RCS $rc"
  echo "SIZE $(stat -c%s "$OUT_DIR/usertcp_recv.bin" 2>/dev/null || echo 0)"
  M=$(md5sum "$OUT_DIR/usertcp_recv.bin" 2>/dev/null | awk '{print $1}')
  echo "MATCH $([ "$M" = "$SM" ] && echo YES || echo NO)"
  grep "S STATS" "$OUT_DIR/usertcp_server.err" | tail -1 || true
  echo "RTOFIRES $(grep -c RTOFIRE "$OUT_DIR/usertcp_server.err" || true)"
else
  if [[ "$STACK" == "bbr" ]]; then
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
  kill "$sp" 2>/dev/null || true; wait "$sp" 2>/dev/null || true
  echo "TIME $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.3f", b-a}')"
  echo "RCS $rc"
  echo "SIZE $(stat -c%s "$OUT_DIR/kern_recv.bin" 2>/dev/null || echo 0)"
  M=$(md5sum "$OUT_DIR/kern_recv.bin" 2>/dev/null | awk '{print $1}')
  echo "MATCH $([ "$M" = "$SM" ] && echo YES || echo NO)"
fi
print_qdisc_drops
