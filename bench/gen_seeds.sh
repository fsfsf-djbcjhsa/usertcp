#!/usr/bin/env bash
# 生成可复现的测试输入（固定随机种子）
set -euo pipefail
DIR="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/seeds}"
mkdir -p "$DIR"
python3 - "$DIR" <<'PY'
import os, random, sys
out = sys.argv[1]
sizes = {
    '64k': 64 * 1024,
    '100k': 100 * 1024,
    '1m': 1024 * 1024,
    '2m': 2 * 1024 * 1024,
    '10m': 10 * 1024 * 1024,
    '64m': 64 * 1024 * 1024,
}
for name, size in sizes.items():
    path = os.path.join(out, name + '.bin')
    if os.path.exists(path) and os.path.getsize(path) == size:
        continue
    rng = random.Random('usertcp-bench-' + name)
    with open(path, 'wb') as f:
        f.write(rng.randbytes(size))
PY
