#!/usr/bin/env bash
# 十档 x 三方跑 N 趟：bash bench/run_all.sh [趟数=3]
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
N="${1:-3}"
for rep in $(seq 1 "$N"); do
  for tier in a b c d e; do
    bash "$DIR/tiers.sh" "$tier" "$rep"
  done
done
