#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
COREX="${COREX:-/usr/local/corex-4.4.0}"
OUT="${OUT:-$ROOT/evidence/m44/driver-legacy-launch-20261108}"
ISOLATED_OUT="$OUT/isolated-remote"
export COREX
mkdir -p "$OUT"

APP="$ROOT/dist/bin/driver_legacy_launch_app"
NATIVE_APP="$ROOT/dist/bin/driver_legacy_launch_native_app"
IMAGE="$ROOT/build/driver_kernel.cubin"
if [[ ! -x "$APP" || ! -x "$NATIVE_APP" || ! -f "$IMAGE" ]]; then
    echo "DRIVER_LEGACY_LAUNCH=FAIL reason=BUILD_FIRST" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi

env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$NATIVE_APP" "$IMAGE" >"$OUT/native.stdout.log" 2>"$OUT/native.stderr.log"
grep -q '^DRIVER_LEGACY_LAUNCH_PASS block=1 shared=1 param_size=1 param_v=1 param_i=1 param_f=1 launch=1 grid=1 grid_async=1 invalid=1 proc=1$' \
    "$OUT/native.stdout.log"

python3 "$ROOT/scripts/run-remote-correctness.py" \
    --out "$ISOLATED_OUT" --driver-legacy
grep -q '^DRIVER_LEGACY_LAUNCH_PASS block=1 shared=1 param_size=1 param_v=1 param_i=1 param_f=1 launch=1 grid=1 grid_async=1 invalid=1 proc=1$' \
    "$ISOLATED_OUT/driver-legacy-launch.stdout.log"

{
    echo "NATIVE_DRIVER_LEGACY_LAUNCH=PASS"
    echo "ISOLATED_REMOTE_DRIVER_LEGACY_LAUNCH=PASS"
    echo "ISOLATED_CLIENT_NETNS_VETH_CRX9_TCP=PASS"
    echo "MODULE_IMAGE_SENT_FROM_CLIENT_OVER_CRX9=PASS"
    echo "DRIVER_LEGACY_LAUNCH_NUMERICAL_CHECKS=PASS"
} | tee "$OUT/00-RESULTS.txt"
