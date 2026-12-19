#!/usr/bin/env bash
# 公共路径与 netns/netem 工具。所有脚本从仓库根目录或任意目录调用均可
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN_OPT="${TCPSTACK_BIN:-$ROOT/build-static/apps/endtoend_optimized}"
# 没有 build-static 时退回常规构建目录，避免复现时找不到二进制
if [[ ! -x "$BIN_OPT" && -x "$ROOT/build/apps/endtoend_optimized" ]]; then
  BIN_OPT="$ROOT/build/apps/endtoend_optimized"
fi
BIN_TCP_NATIVE="${TCPSTACK_NATIVE_BIN:-$ROOT/build/apps/tcp_native}"
SEED_DIR="${TCPSTACK_SEED_DIR:-$ROOT/bench/seeds}"
OUT_DIR="${TCPSTACK_BENCH_OUT:-/tmp/usertcp_bench}"

ensure_seeds() {
  local f
  for f in 64k 100k 1m 2m 10m 64m; do
    if [[ ! -s "$SEED_DIR/$f.bin" ]]; then
      bash "$ROOT/bench/gen_seeds.sh" "$SEED_DIR"
      return
    fi
  done
}

# 清理实验命名空间（只影响本基准固定使用的 ns1/ns2 与 veth1/veth2）
cleanup_netns() {
  ip netns del ns1 2>/dev/null || true
  ip netns del ns2 2>/dev/null || true
  ip link del veth1 2>/dev/null || true
}

# 在 ns1/ns2 之间建 veth 链路；netem 同时挂在两个方向的 veth 上（数据与 ACK 同口径）
# 参数：DELAY RATE QLIMIT LOSS(百分数)
setup_netns() {
  local delay="$1" rate="$2" qlimit="$3" loss="$4"
  cleanup_netns
  ip netns add ns1
  ip netns add ns2
  ip link add veth1 type veth peer name veth2
  ip link set veth1 netns ns1
  ip link set veth2 netns ns2
  ip netns exec ns1 ip addr add 10.9.0.1/24 dev veth1
  ip netns exec ns2 ip addr add 10.9.0.2/24 dev veth2
  ip netns exec ns1 ip link set veth1 mtu 1548 up
  ip netns exec ns2 ip link set veth2 mtu 1548 up
  ip netns exec ns1 ip link set lo up
  ip netns exec ns2 ip link set lo up
  ip netns exec ns1 tc qdisc add dev veth1 root netem delay "$delay" rate "$rate" limit "$qlimit" loss "${loss}%"
  ip netns exec ns2 tc qdisc add dev veth2 root netem delay "$delay" rate "$rate" limit "$qlimit" loss "${loss}%"
}

# 打印两端 qdisc 丢包计数，用于证明丢包方向对称（数据方向与 ACK 方向都丢）
print_qdisc_drops() {
  local a b
  a=$(ip netns exec ns1 tc -s qdisc show dev veth1 2>/dev/null | grep -m1 'Sent' || true)
  b=$(ip netns exec ns2 tc -s qdisc show dev veth2 2>/dev/null | grep -m1 'Sent' || true)
  echo "QDISC_NS1_VETH1 ${a:-none}"
  echo "QDISC_NS2_VETH2 ${b:-none}"
}
