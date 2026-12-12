#!/usr/bin/env bash
# 一键验收：构建求解库 -> ASan 测试 -> 启动服务 -> 端到端场景核查
# 用法: scripts/verify.sh [输出目录]   （默认 $SOLO_CHECK_OUTPUT_DIR，或 mktemp 临时目录）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-${SOLO_CHECK_OUTPUT_DIR:-}}"
if [[ -z "$OUT" ]]; then
    OUT="$(mktemp -d /tmp/solo-check.XXXXXXXX)"
fi
mkdir -p "$OUT"
echo "==> 输出目录: $OUT"

echo "==> [1/4] 构建 C++ 求解库"
make -C "$ROOT/solver" -j"$(nproc)" | tee "$OUT/build.log"

echo "==> [2/4] ASan+UBSan 验收测试（两档精度对照 / 细档误差<=0.001 / 工作区<=16MiB）"
make -C "$ROOT/solver" check | tee "$OUT/asan_test.log"

echo "==> [3/4] 启动服务"
PORT="${PORT:-8000}"
export VACSOLVE_LIB="$ROOT/solver/build/libvacsolve.so"
python3 "$ROOT/service/app.py" > "$OUT/service.log" 2>&1 &
SVC_PID=$!
trap 'kill $SVC_PID 2>/dev/null || true' EXIT
for i in $(seq 1 60); do
    if curl -sf "http://127.0.0.1:${PORT}/healthz" > /dev/null 2>&1; then break; fi
    if ! kill -0 $SVC_PID 2>/dev/null; then echo "服务启动失败:"; cat "$OUT/service.log"; exit 1; fi
    sleep 0.5
done

echo "==> [4/4] 端到端场景核查"
python3 "$ROOT/scripts/scenario_check.py" "http://127.0.0.1:${PORT}" | tee "$OUT/scenario_check.log"

echo "==> 全部通过，证据保存于 $OUT"
