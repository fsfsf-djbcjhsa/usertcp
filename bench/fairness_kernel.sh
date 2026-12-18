#!/usr/bin/env bash
# 内核 TCP 混合拥塞控制对照（验证 BBR 与 CUBIC 混跑的固有偏斜，非 usertcp 专有）
# 用法：bash bench/fairness_kernel.sh {cubic_bbr|bbr_cubic|bbr_bbr|cubic_cubic}
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"
MODE="${1:-cubic_bbr}"
RATE="${RATE:-4mbit}"; QLIMIT="${QLIMIT:-32}"; DELAY="${DELAY:-50ms}"
SEED="${FILE:-$SEED_DIR/1m.bin}"; TO="${TIMEOUT:-90}"
OUTD="${OUTD:-/tmp/fair_kernel_${MODE}}"
PYTHON="${TCPSTACK_PYTHON:-python3}"
ensure_seeds; mkdir -p "$OUTD"
SM=$(md5sum "$SEED" | awk '{print $1}')

case "$MODE" in
  cubic_bbr) C1=cubic; C2=bbr ;;
  bbr_cubic) C1=bbr; C2=cubic ;;
  bbr_bbr) C1=bbr; C2=bbr ;;
  cubic_cubic) C1=cubic; C2=cubic ;;
  *) echo "usage: $0 {cubic_bbr|bbr_cubic|bbr_bbr|cubic_cubic}" >&2; exit 2 ;;
esac

trap cleanup_netns EXIT
setup_netns "$DELAY" "$RATE" "$QLIMIT" 0

spids=""
for spec in "4384 $C1" "4385 $C2"; do
  set -- $spec; p=$1; cc=$2
  ip netns exec ns1 "$PYTHON" "$ROOT/bench/tcp_cc_copy.py" server 10.9.0.1 "$p" "$cc" "$SEED" \
    >"$OUTD/srv_${cc}_${p}.err" 2>&1 &
  spids="$spids $!"
done
sleep 0.5
start=$(date +%s.%N)
cpids=""
for spec in "4384 $C1" "4385 $C2"; do
  (
    set -- $spec; p=$1; cc=$2
    timeout "$TO" ip netns exec ns2 "$PYTHON" "$ROOT/bench/tcp_cc_copy.py" client 10.9.0.1 "$p" "$cc" \
      "$OUTD/recv_${cc}_${p}.bin" >"$OUTD/cli_${cc}_${p}.err" 2>&1
    rc=$?; t=$(date +%s.%N)
    echo "$p $cc $rc $t" > "$OUTD/done_$p"
  ) &
  cpids="$cpids $!"
done
for pid in $cpids; do wait "$pid" || true; done
end=$(date +%s.%N)
for pid in $spids; do kill "$pid" 2>/dev/null || true; done
for pid in $spids; do wait "$pid" 2>/dev/null || true; done
TOTAL=$(awk -v a="$start" -v b="$end" 'BEGIN{printf "%.3f", b-a}')
echo "FAIR_KERNEL mode=$MODE rate=$RATE qlimit=$QLIMIT delay=$DELAY file=$(basename "$SEED") TOTAL=$TOTAL"
for spec in "4384 $C1" "4385 $C2"; do
  set -- $spec; p=$1; cc=$2
  read -r pp k rc t < "$OUTD/done_$p"
  ft=$(awk -v a="$start" -v t="$t" 'BEGIN{printf "%.3f", t-a}')
  f="$OUTD/recv_${k}_${p}.bin"
  M=$(md5sum "$f" 2>/dev/null | awk '{print $1}')
  echo "FLOW port=$p cc=$k rc=$rc time=$ft size=$(stat -c%s "$f" 2>/dev/null || echo 0) match=$([ "$M" = "$SM" ] && echo YES || echo NO)"
done
print_qdisc_drops
