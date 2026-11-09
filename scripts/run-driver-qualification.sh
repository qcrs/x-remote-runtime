#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
COREX="${COREX:-/usr/local/corex-4.4.0}"
OUT="${OUT:-$ROOT/evidence/driver-qualification}"
mkdir -p "$OUT"
ISOLATED_OUT="$OUT/isolated-remote"

if [[ ! -x "$ROOT/dist/bin/driver_smoke_app" || ! -x "$ROOT/dist/bin/driver_smoke_native_app" ||
      ! -x "$ROOT/dist/bin/driver_runtime_interop_app" || ! -x "$ROOT/dist/bin/driver_scale_app" ||
      ! -x "$ROOT/dist/bin/driver_scale_native_app" || ! -x "$ROOT/dist/bin/driver_common_api_app" ||
      ! -x "$ROOT/dist/bin/driver_common_api_native_app" || ! -x "$ROOT/dist/bin/llm_driver_app" ||
      ! -x "$ROOT/dist/bin/llm_driver_native_app" ]]; then
    echo "DRIVER_QUALIFICATION=FAIL reason=BUILD_FIRST" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi

IMAGE="$ROOT/build/driver_kernel.cubin"
LLM_IMAGE="$ROOT/build/llm_kernels.cubin"

"$ROOT/dist/bin/driver_smoke_native_app" "$IMAGE" >"$OUT/native-driver.stdout.log" 2>&1
env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$ROOT/dist/bin/driver_smoke_app" "$IMAGE" >"$OUT/same-executable-native.stdout.log" 2>&1
"$ROOT/dist/bin/driver_scale_native_app" "$IMAGE" >"$OUT/native-scale.stdout.log" 2>&1
"$ROOT/dist/bin/driver_common_api_native_app" >"$OUT/native-common.stdout.log" 2>&1
"$ROOT/dist/bin/llm_driver_native_app" "$LLM_IMAGE" >"$OUT/native-llm.stdout.log" 2>&1
python3 "$ROOT/scripts/run-remote-correctness.py" \
    --out "$ISOLATED_OUT" --driver-qualification

if readelf -dW "$ROOT/dist/lib/libcorex_remote_cuda.so.1.0.0" | grep -Eq 'libcuda(\.so)?[^]]*=> /usr|libcudart'; then
    echo "DRIVER_CLIENT_NATIVE_DEPENDENCY=FAIL" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi
grep -q 'DRIVER_SHIM_PASS' "$OUT/native-driver.stdout.log"
grep -q 'DRIVER_SHIM_PASS' "$OUT/same-executable-native.stdout.log"
grep -q 'DRIVER_SHIM_PASS' "$ISOLATED_OUT/driver-smoke.stdout.log"
grep -q 'DRIVER_RUNTIME_INTEROP=PASS' "$ISOLATED_OUT/driver-runtime-interop.stdout.log"
grep -q 'DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=100000' "$OUT/native-scale.stdout.log"
grep -q 'DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=1000' "$ISOLATED_OUT/driver-scale.stdout.log"
grep -Eq 'DRIVER_COMMON_API_PASS|DRIVER_COMMON_API_NATIVE_BACKEND_LIMIT' "$OUT/native-common.stdout.log"
grep -q 'DRIVER_COMMON_API_PASS' "$ISOLATED_OUT/driver-common-api.stdout.log"
grep -q 'LLM_DRIVER_WORKLOAD=PASS' "$OUT/native-llm.stdout.log"
grep -q 'LLM_DRIVER_WORKLOAD=PASS' "$ISOLATED_OUT/driver-llm.stdout.log"
{
    echo "NATIVE_DRIVER=PASS"
    echo "ISOLATED_REMOTE_DRIVER=PASS"
    echo "ISOLATED_REMOTE_RUNTIME_DRIVER_INTEROP=PASS"
    echo "NATIVE_SCALE_100K=PASS"
    echo "ISOLATED_REMOTE_SCALE_1K=PASS"
    echo "NATIVE_COMMON_DRIVER=PASS_OR_BACKEND_LIMIT"
    echo "NATIVE_LLM_DRIVER=PASS"
    echo "ISOLATED_REMOTE_COMMON_DRIVER=PASS"
    echo "ISOLATED_REMOTE_LLM_DRIVER=PASS"
    echo "ISOLATED_CLIENT_NETNS_VETH_CRX9_TCP=PASS"
    echo "DRIVER_CLIENT_NATIVE_DEPENDENCY=ABSENT"
    echo "DRIVER_QUALIFICATION=PASS"
} | tee "$OUT/00-RESULTS.txt"
