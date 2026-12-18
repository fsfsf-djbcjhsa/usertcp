#!/usr/bin/env bash
# 双流并发测试：同栈双流（usertcp/cubic/bbr）与混合栈（usertcp_bbr/usertcp_cubic）
# 用法：FILE=bench/seeds/1m.bin LOSS=0 RATE=4mbit QLIMIT=32 DELAY=50ms bash bench/fairness.sh {usertcp|cubic|bbr|usertcp_bbr|usertcp_cubic}
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"
MODE="${1:-usertcp}"
LOSS="${LOSS:-0}"; RATE="${RATE:-4mbit}"; QLIMIT="${QLIMIT:-32}"; DELAY="${DELAY:-50ms}"
SEED="${FILE:-$SEED_DIR/1m.bin}"; TO="${TIMEOUT:-90}"
OUTD="${OUTD:-/tmp/fair_${MODE}}"
ensure_seeds; mkdir -p "$OUTD"
SM=$(md5sum "$SEED" | awk '{print $1}')

case "$MODE" in
  usertcp|cubic|bbr) CC=""; [[ "$MODE" != "usertcp" ]] && CC="$MODE" ;;
  usertcp_bbr) CC="bbr" ;;
  usertcp_cubic) CC="cubic" ;;
  *) echo "usage: $0 {usertcp|cubic|bbr|usertcp_bbr|usertcp_cubic}" >&2; exit 2 ;;
esac
kind() {
  local p=$1
  case "$MODE" in
    usertcp|cubic|bbr) echo "$MODE" ;;
    usertcp_bbr) [[ "$p" == "4384" ]] && echo usertcp || echo bbr ;;
    usertcp_cubic) [[ "$p" == "4384" ]] && echo usertcp || echo cubic ;;
  esac
}

trap cleanup_netns EXIT
setup_netns "$DELAY" "$RATE" "$QLIMIT" "$LOSS"
if [[ -n "$CC" ]]; then
  ip netns exec ns1 sysctl -q -w net.ipv4.tcp_congestion_control=$CC
  ip netns exec ns2 sysctl -q -w net.ipv4.tcp_congestion_control=$CC
fi

for p in 4384 4385; do
  k=$(kind "$p")
  if [[ "$k" == "usertcp" ]]; then
    ip netns exec ns1 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 ${EXTRA:-} \
      "$BIN_OPT" server 10.9.0.1 $p < "$SEED" > /dev/null 2>"$OUTD/usertcp_srv_${p}.err" &
  else
    ip netns exec ns1 "$BIN_TCP_NATIVE" -l 10.9.0.1 $p < "$SEED" > /dev/null 2>"$OUTD/${k}_srv_${p}.err" &
  fi
done
sleep 0.5
start=$(date +%s.%N)
for p in 4384 4385; do
  (
    k=$(kind "$p")
    if [[ "$k" == "usertcp" ]]; then
      timeout "$TO" ip netns exec ns2 env TCPSTACK_NET=1 TCPSTACK_NET_STATS=1 TCPSTACK_HOLESTATS=1 TCPSTACK_ZEROPKT=1 ${EXTRA:-} \
        "$BIN_OPT" client 10.9.0.1 $p < /dev/null > "$OUTD/usertcp_recv_${p}.bin" 2>"$OUTD/usertcp_cli_${p}.err"
    else
      timeout "$TO" ip netns exec ns2 "$BIN_TCP_NATIVE" 10.9.0.1 $p < /dev/null > "$OUTD/${k}_recv_${p}.bin" 2>"$OUTD/${k}_cli_${p}.err"
    fi
    rc=$?; t=$(date +%s.%N)
    echo "$p $k $rc $t" > "$OUTD/done_$p"
  ) &
done
wait
end=$(date +%s.%N)
TOTAL=$(awk -v a="$start" -v b="$end" 'BEGIN{printf "%.3f", b-a}')
echo "FAIR mode=$MODE loss=$LOSS rate=$RATE qlimit=$QLIMIT delay=$DELAY file=$(basename "$SEED") TOTAL=$TOTAL"
for p in 4384 4385; do
  read -r pp k rc t < "$OUTD/done_$p"
  ft=$(awk -v a="$start" -v t="$t" 'BEGIN{printf "%.3f", t-a}')
  f="$OUTD/${k}_recv_${p}.bin"
  M=$(md5sum "$f" 2>/dev/null | awk '{print $1}')
  echo "FLOW port=$p kind=$k rc=$rc time=$ft size=$(stat -c%s "$f" 2>/dev/null || echo 0) match=$([ "$M" = "$SM" ] && echo YES || echo NO)"
done
print_qdisc_drops
