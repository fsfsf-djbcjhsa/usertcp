#!/usr/bin/env bash
# 十档矩阵：bash bench/tiers.sh {a|b|c|d|e} <rep标签>
# a=64K/1MB@4M/1MB@1M  b=1MB/10MB@100M  c=1%/5%丢包  d=RTT200  e=10MB@4M
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"
ensure_seeds
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

one() {
  local tag="$1" f="$2" r="$3" q="$4" d="$5" l="$6"
  local m c b
  m=$(LOSS="$l" RATE="$r" QLIMIT="$q" FILE="$f" TIMEOUT=600 DELAY="$d" bash "$DIR/drop_std.sh" 2>&1 | awk '/^TIME /{print $2; exit}')
  c=$(LOSS="$l" RATE="$r" QLIMIT="$q" FILE="$f" TIMEOUT=600 DELAY="$d" bash "$DIR/kern_drop.sh" 2>&1 | awk '/^TIME /{print $2; exit}')
  b=$(LOSS="$l" RATE="$r" QLIMIT="$q" FILE="$f" TIMEOUT=600 DELAY="$d" bash "$DIR/kern_bbr.sh" 2>&1 | awk '/^TIME /{print $2; exit}')
  echo "$tag usertcp=$m cubic=$c bbr=$b"
}

case "$1" in
 a) one "[r$2] 64K@4M"     "$SEED_DIR/64k.bin" 4mbit 32 50ms 0
    one "[r$2] 1MB@4M"     "$SEED_DIR/1m.bin"  4mbit 32 50ms 0
    one "[r$2] 1MB@1M"     "$SEED_DIR/1m.bin"  1mbit 16 50ms 0 ;;
 b) one "[r$2] 1MB@100M"   "$SEED_DIR/1m.bin"  100mbit 50000 50ms 0
    one "[r$2] 10MB@100M"  "$SEED_DIR/10m.bin" 100mbit 50000 50ms 0 ;;
 c) one "[r$2] 1MB 1%loss" "$SEED_DIR/1m.bin"  4mbit 32 50ms 1
    one "[r$2] 1MB 5%loss" "$SEED_DIR/1m.bin"  4mbit 32 50ms 5 ;;
 d) one "[r$2] 1MB RTT200" "$SEED_DIR/1m.bin"  4mbit 48 100ms 0
    one "[r$2] 2MB RTT200" "$SEED_DIR/2m.bin"  4mbit 48 100ms 0 ;;
 e) one "[r$2] 10MB@4M"    "$SEED_DIR/10m.bin" 4mbit 32 50ms 0 ;;
 *) echo "usage: $0 {a|b|c|d|e} <rep>" >&2; exit 2 ;;
esac
