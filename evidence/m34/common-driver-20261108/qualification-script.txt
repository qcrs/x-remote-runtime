#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
COREX="${COREX:-/usr/local/corex-4.4.0}"
OUT="${OUT:-$ROOT/evidence/driver-qualification}"
PORT="${COREX_REMOTE_PORT:-50086}"
mkdir -p "$OUT"

if [[ ! -x "$ROOT/dist/bin/driver_smoke_app" || ! -x "$ROOT/dist/bin/driver_smoke_native_app" ||
      ! -x "$ROOT/dist/bin/driver_runtime_interop_app" || ! -x "$ROOT/dist/bin/driver_scale_app" ||
      ! -x "$ROOT/dist/bin/driver_scale_native_app" || ! -x "$ROOT/dist/bin/driver_common_api_app" ||
      ! -x "$ROOT/dist/bin/driver_common_api_native_app" || ! -x "$ROOT/dist/bin/llm_driver_app" ]]; then
    echo "DRIVER_QUALIFICATION=FAIL reason=BUILD_FIRST" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi

IMAGE="$ROOT/build/driver_kernel.cubin"
LLM_IMAGE="$ROOT/build/llm_kernels.cubin"
SERVER_LOG="$OUT/server.log"
CLIENT_ENV=(COREX_REMOTE_HOST=127.0.0.1 COREX_REMOTE_PORT="$PORT" LD_LIBRARY_PATH="$ROOT/dist/lib")

"$ROOT/dist/bin/driver_smoke_native_app" "$IMAGE" >"$OUT/native-driver.stdout.log" 2>&1
env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$ROOT/dist/bin/driver_smoke_app" "$IMAGE" >"$OUT/same-executable-native.stdout.log" 2>&1
"$ROOT/dist/bin/driver_scale_native_app" "$IMAGE" >"$OUT/native-scale.stdout.log" 2>&1
"$ROOT/dist/bin/driver_common_api_native_app" >"$OUT/native-common.stdout.log" 2>&1
COREX_REMOTE_PORT="$PORT" "$ROOT/dist/bin/runtime_server" >"$SERVER_LOG" 2>&1 &
SERVER_PID=$!
cleanup() { kill -TERM "$SERVER_PID" 2>/dev/null || true; wait "$SERVER_PID" 2>/dev/null || true; }
trap cleanup EXIT
for _ in $(seq 1 100); do
    grep -q '^SERVER_READY$' "$SERVER_LOG" && break
    sleep 0.1
done
grep -q '^SERVER_READY$' "$SERVER_LOG"

env "${CLIENT_ENV[@]}" "$ROOT/dist/bin/driver_smoke_app" "$IMAGE" >"$OUT/remote-driver.stdout.log" 2>&1
env "${CLIENT_ENV[@]}" "$ROOT/dist/bin/driver_runtime_interop_app" "$IMAGE" >"$OUT/interop.stdout.log" 2>&1
env "DRIVER_SCALE_LAUNCHES=1000" "${CLIENT_ENV[@]}" "$ROOT/dist/bin/driver_scale_app" "$IMAGE" >"$OUT/remote-scale.stdout.log" 2>&1
env "${CLIENT_ENV[@]}" "$ROOT/dist/bin/driver_common_api_app" >"$OUT/remote-common.stdout.log" 2>&1
env "${CLIENT_ENV[@]}" "$ROOT/dist/bin/llm_driver_app" "$LLM_IMAGE" >"$OUT/llm.stdout.log" 2>&1

if readelf -dW "$ROOT/dist/lib/libcorex_remote_cuda.so.1.0.0" | grep -Eq 'libcuda(\.so)?[^]]*=> /usr|libcudart'; then
    echo "DRIVER_CLIENT_NATIVE_DEPENDENCY=FAIL" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi
grep -q 'DRIVER_SHIM_PASS' "$OUT/native-driver.stdout.log"
grep -q 'DRIVER_SHIM_PASS' "$OUT/same-executable-native.stdout.log"
grep -q 'DRIVER_SHIM_PASS' "$OUT/remote-driver.stdout.log"
grep -q 'DRIVER_RUNTIME_INTEROP=PASS' "$OUT/interop.stdout.log"
grep -q 'DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=100000' "$OUT/native-scale.stdout.log"
grep -q 'DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=1000' "$OUT/remote-scale.stdout.log"
grep -Eq 'DRIVER_COMMON_API_PASS|DRIVER_COMMON_API_NATIVE_BACKEND_LIMIT' "$OUT/native-common.stdout.log"
grep -q 'DRIVER_COMMON_API_PASS' "$OUT/remote-common.stdout.log"
grep -q 'LLM_DRIVER_WORKLOAD=PASS' "$OUT/llm.stdout.log"
{
    echo "NATIVE_DRIVER=PASS"
    echo "REMOTE_DRIVER=PASS"
    echo "RUNTIME_DRIVER_INTEROP=PASS"
    echo "NATIVE_SCALE_100K=PASS"
    echo "REMOTE_SCALE_1K=PASS"
    echo "NATIVE_COMMON_DRIVER=PASS_OR_BACKEND_LIMIT"
    echo "REMOTE_COMMON_DRIVER=PASS"
    echo "LLM_DRIVER=PASS"
    echo "DRIVER_CLIENT_NATIVE_DEPENDENCY=ABSENT"
    echo "DRIVER_QUALIFICATION=PASS"
} | tee "$OUT/00-RESULTS.txt"
