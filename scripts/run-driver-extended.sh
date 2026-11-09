#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
COREX="${COREX:-/usr/local/corex-4.4.0}"
OUT="${OUT:-$ROOT/evidence/m35/driver-extended-20261108}"
ISOLATED_OUT="$OUT/isolated-remote"
export COREX
mkdir -p "$OUT"

APP="$ROOT/dist/bin/driver_extended_api_app"
NATIVE_APP="$ROOT/dist/bin/driver_extended_api_native_app"
KERNEL_APP="$ROOT/dist/bin/driver_kernel_query_app"
NATIVE_KERNEL_APP="$ROOT/dist/bin/driver_kernel_query_native_app"
GRAPH_APP="$ROOT/dist/bin/driver_graph_api_app"
NATIVE_GRAPH_APP="$ROOT/dist/bin/driver_graph_api_native_app"
MEMSET_APP="$ROOT/dist/bin/driver_memset_api_app"
NATIVE_MEMSET_APP="$ROOT/dist/bin/driver_memset_api_native_app"
IMAGE="$ROOT/build/driver_kernel.cubin"
GRAPH_IMAGE="$ROOT/build/session_lifecycle.cubin"
if [[ ! -x "$APP" || ! -x "$NATIVE_APP" || ! -x "$KERNEL_APP" ||
      ! -x "$NATIVE_KERNEL_APP" || ! -x "$GRAPH_APP" ||
      ! -x "$NATIVE_GRAPH_APP" || ! -x "$MEMSET_APP" ||
      ! -x "$NATIVE_MEMSET_APP" || ! -f "$IMAGE" || ! -f "$GRAPH_IMAGE" ]]; then
    echo "DRIVER_EXTENDED_API=FAIL reason=BUILD_FIRST" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi

env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT COREX_DRIVER_EXTENDED_TRACE=1 \
    LD_LIBRARY_PATH="$COREX/lib64" \
    "$NATIVE_APP" "$IMAGE" >"$OUT/native.stdout.log" 2>"$OUT/native.stderr.log"
env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$NATIVE_GRAPH_APP" "$GRAPH_IMAGE" >"$OUT/native-graph.stdout.log" \
    2>"$OUT/native-graph.stderr.log"
env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$NATIVE_KERNEL_APP" "$IMAGE" >"$OUT/native-kernel-query.stdout.log" \
    2>"$OUT/native-kernel-query.stderr.log"
env -u COREX_REMOTE_HOST -u COREX_REMOTE_PORT LD_LIBRARY_PATH="$COREX/lib64" \
    "$NATIVE_MEMSET_APP" >"$OUT/native-memset.stdout.log" \
    2>"$OUT/native-memset.stderr.log"

grep -q '^DRIVER_EXTENDED_API_PASS pci=1 occupancy=1 memcpy3d=1 pool_async=1 driver_more=1 kernel_ex=1 ignore=1 packed=1$' \
    "$OUT/native.stdout.log"
grep -q '^DRIVER_MANAGED_ALLOCATION=BACKEND_UNSUPPORTED$' "$OUT/native.stdout.log"
native_identity="$(sed -n '/^DRIVER_DEVICE_IDENTITY /p' "$OUT/native.stdout.log")"
if [[ -z "$native_identity" ]]; then
    echo "DRIVER_DEVICE_IDENTITY=FAIL source=native" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi
grep -q '^DRIVER_GRAPH_API_PASS graph=1 capture=1 capture_info=1 ptsz_capture=1$' "$OUT/native-graph.stdout.log"
grep -q '^DRIVER_KERNEL_QUERY_PASS count=.* identity=1 name=1 params=1 attributes=1 proc=1$' \
    "$OUT/native-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_GET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801$' \
    "$OUT/native-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_SET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801$' \
    "$OUT/native-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_SET_CACHE_CONFIG=BACKEND_UNSUPPORTED result=801$' \
    "$OUT/native-kernel-query.stdout.log"
grep -q '^DRIVER_MEMSET_API_PASS linear=1 layout=1 async=1 proc=1$' \
    "$OUT/native-memset.stdout.log"
COREX_DRIVER_EXTENDED_TRACE=1 python3 "$ROOT/scripts/run-remote-correctness.py" \
    --out "$ISOLATED_OUT" --driver-extended
grep -q '^DRIVER_EXTENDED_API_PASS pci=1 occupancy=1 memcpy3d=1 pool_async=1 driver_more=1 kernel_ex=1 ignore=1 packed=1$' \
    "$ISOLATED_OUT/driver-extended.stdout.log"
grep -q '^DRIVER_MANAGED_ALLOCATION=BACKEND_UNSUPPORTED$' \
    "$ISOLATED_OUT/driver-extended.stdout.log"
remote_identity="$(sed -n '/^DRIVER_DEVICE_IDENTITY /p' "$ISOLATED_OUT/driver-extended.stdout.log")"
if [[ "$native_identity" != "$remote_identity" ]]; then
    echo "DRIVER_DEVICE_IDENTITY=FAIL source=remote" | tee "$OUT/00-RESULTS.txt"
    exit 1
fi
grep -q '^DRIVER_GRAPH_API_PASS graph=1 capture=1 capture_info=1 ptsz_capture=1$' \
    "$ISOLATED_OUT/driver-graph-capture.stdout.log"
grep -q '^DRIVER_MEMSET_API_PASS linear=1 layout=1 async=1 proc=1$' \
    "$ISOLATED_OUT/driver-memset.stdout.log"
grep -q '^DRIVER_KERNEL_QUERY_PASS count=.* identity=1 name=1 params=1 attributes=1 proc=1$' \
    "$ISOLATED_OUT/driver-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_GET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801$' \
    "$ISOLATED_OUT/driver-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_SET_ATTRIBUTE=BACKEND_UNSUPPORTED result=801$' \
    "$ISOLATED_OUT/driver-kernel-query.stdout.log"
grep -q '^DRIVER_KERNEL_SET_CACHE_CONFIG=BACKEND_UNSUPPORTED result=801$' \
    "$ISOLATED_OUT/driver-kernel-query.stdout.log"
{
    echo "NATIVE_DRIVER_EXTENDED=PASS"
    echo "NATIVE_DRIVER_GRAPH_CAPTURE=PASS"
    echo "ISOLATED_REMOTE_DRIVER_EXTENDED=PASS"
    echo "ISOLATED_REMOTE_DRIVER_GRAPH_CAPTURE=PASS"
    echo "NATIVE_DRIVER_MEMSET=PASS"
    echo "ISOLATED_REMOTE_DRIVER_MEMSET=PASS"
    echo "NATIVE_AND_ISOLATED_REMOTE_KERNEL_QUERIES=PASS"
    echo "ISOLATED_CLIENT_NETNS_VETH_CRX9_TCP=PASS"
    echo "DRIVER_PROC_LOOKUP_M35_M36_NAMES_AND_ALIASES=PASS"
    echo "DRIVER_DEVICE_IDENTITY_NATIVE_REMOTE=PASS"
    echo "DRIVER_EXTENDED_API=PASS"
    echo "DRIVER_EXTENDED_FAMILY_PROBES=PASS"
} | tee "$OUT/00-RESULTS.txt"
