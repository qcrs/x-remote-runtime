#!/usr/bin/env bash
set -euo pipefail

COREX="${COREX:-/usr/local/corex-4.4.0}"
CXX="${CXX:-$COREX/bin/clang++}"
CC="${CC:-gcc}"
GXX="${GXX:-g++}"

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
BUILD="$ROOT/build"
DIST="$ROOT/dist"
OBJ="$BUILD/obj"
SRC="$ROOT/src"
INTERNAL="$ROOT/include/internal"
SERVER="$ROOT/server"
TESTS="$ROOT/tests/integration"
PACKAGING="$ROOT/packaging"

VERSION="1.1.0"
SONAME_MAJOR="1"
REAL_LIB="libcorex_remote_cudart.so.${VERSION}"
SONAME="libcorex_remote_cudart.so.${SONAME_MAJOR}"

rm -rf "$BUILD" "$DIST"
mkdir -p \
    "$OBJ" \
    "$DIST/bin" \
    "$DIST/include" \
    "$DIST/lib" \
    "$DIST/share/corex-remote-cudart"

python3 "$ROOT/scripts/generate-api-schema.py" \
    --schema "$ROOT/schema/corex_api_schema.json" \
    --annotations "$ROOT/schema/corex_api_annotations.json" \
    --output "$ROOT/include/generated/corex_api_schema.h" \
    --test-output "$ROOT/tests/generated/corex_api_schema_test.c"
PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/scripts/verify-api-contracts.py" "$ROOT"
PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/scripts/verify-evidence-links.py" "$ROOT"
PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/scripts/census-driver-api.py" \
    --corex "$COREX" --ledger "$ROOT/compat/cuda-api-ledger.csv" \
    --version-map "$ROOT/packaging/corex_remote_cuda.map" \
    --shim "$ROOT/src/corex_driver_shim.c"
PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/scripts/generate-compat-summary.py" "$ROOT"
PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/scripts/verify-compat-summary.py" "$ROOT"

GCC_MAJOR="$("$GXX" -dumpfullversion -dumpversion | cut -d. -f1)"
EXTRA=()
[[ -d "/usr/include/c++/$GCC_MAJOR" ]] &&
    EXTRA+=(-isystem "/usr/include/c++/$GCC_MAJOR")
[[ -d "/usr/include/aarch64-linux-gnu/c++/$GCC_MAJOR" ]] &&
    EXTRA+=(-isystem "/usr/include/aarch64-linux-gnu/c++/$GCC_MAJOR")
[[ -d "/usr/include/c++/$GCC_MAJOR/backward" ]] &&
    EXTRA+=(-isystem "/usr/include/c++/$GCC_MAJOR/backward")

echo "COREX=$COREX"
echo "CXX=$CXX"
echo "CC=$CC"
echo "GXX=$GXX"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 \
    -I"$INTERNAL" \
    "$ROOT/tests/protocol/protocol_golden.c" \
    -o "$BUILD/protocol_golden_test"
"$BUILD/protocol_golden_test" | tee "$BUILD/PROTOCOL-GOLDEN.txt"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 \
    -I"$INTERNAL" -I"$ROOT/include/generated" \
    "$ROOT/tests/generated/corex_api_schema_test.c" \
    -o "$BUILD/corex_api_schema_test"
"$BUILD/corex_api_schema_test" | tee "$BUILD/API-SCHEMA-GENERATED.txt"

"$CC" \
    -O2 -Wall -Wextra -Werror -std=gnu11 \
    -I"$COREX/include" \
    -I"$INTERNAL" \
    -I"$ROOT/include/generated" \
    "$SERVER/runtime_server.c" \
    "$SERVER/corex_backend.c" \
    "$SRC/corex_metadata.c" \
    -L"$COREX/lib64" \
    -Wl,-rpath,"$COREX/lib64" \
    -lcuda \
    -o "$DIST/bin/runtime_server"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC \
    -I"$INTERNAL" \
    -I"$ROOT/include/generated" \
    -c "$SRC/corex_remote_cuda.c" \
    -o "$OBJ/corex_remote_cuda.o" \
    -pthread

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC \
    -I"$INTERNAL" \
    -c "$SRC/corex_runtime_context.c" \
    -o "$OBJ/corex_runtime_context.o" \
    -pthread

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC \
    -I"$INTERNAL" \
    -c "$SRC/corex_launch_config.c" \
    -o "$OBJ/corex_launch_config.o"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC -fvisibility=hidden \
    -I"$INTERNAL" \
    -c "$SRC/corex_fatbin_runtime.c" \
    -o "$OBJ/corex_fatbin_runtime.o"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC -fvisibility=hidden \
    -I"$INTERNAL" \
    -c "$SRC/corex_metadata.c" \
    -o "$OBJ/corex_metadata.o"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC \
    -I"$COREX/include" \
    -I"$INTERNAL" \
    -c "$SRC/corex_device_api.c" \
    -o "$OBJ/corex_device_api.o"

"$CC" -shared \
    -Wl,-z,defs \
    -Wl,-soname,"$SONAME" \
    -Wl,--version-script="$PACKAGING/corex_remote_cudart.map" \
    "$OBJ/corex_remote_cuda.o" \
    "$OBJ/corex_runtime_context.o" \
    "$OBJ/corex_launch_config.o" \
    "$OBJ/corex_device_api.o" \
    "$OBJ/corex_fatbin_runtime.o" \
    "$OBJ/corex_metadata.o" \
    -ldl -lm -pthread \
    -o "$DIST/lib/$REAL_LIB"

ln -s "$REAL_LIB" "$DIST/lib/$SONAME"
ln -s "$SONAME" "$DIST/lib/libcorex_remote_cudart.so"
# Dynamic CUDA applications commonly request libcudart.so.12.  These aliases
# intentionally share the CoreX SONAME and are only a drop-in/LD_LIBRARY_PATH
# surface; static cudart binaries remain outside interception scope.
ln -s "$REAL_LIB" "$DIST/lib/libcudart.so.12"
ln -s "$REAL_LIB" "$DIST/lib/libcudart.so"

# Client-side Driver ABI.  This shim links only to the remote Runtime bridge;
# the server remains the only binary linked to the native CoreX libcuda.
DRIVER_REAL_LIB="libcorex_remote_cuda.so.1.0.0"
DRIVER_SONAME="libcuda.so.1"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC \
    -I"$COREX/include" -I"$INTERNAL" \
    -c "$SRC/corex_driver_shim.c" -o "$OBJ/corex_driver_shim.o"
"$CC" -shared -Wl,-z,defs -Wl,-soname,"$DRIVER_SONAME" \
    -Wl,--version-script="$PACKAGING/corex_remote_cuda.map" \
    "$OBJ/corex_driver_shim.o" -L"$DIST/lib" -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN' -o "$DIST/lib/$DRIVER_REAL_LIB"
ln -s "$DRIVER_REAL_LIB" "$DIST/lib/$DRIVER_SONAME"
ln -s "$DRIVER_SONAME" "$DIST/lib/libcuda.so"

cp "$ROOT/include/corex_remote_cudart_ext.h" \
   "$DIST/include/corex_remote_cudart_ext.h"
cp "$PACKAGING/ABI-SURFACE-v1.1.txt" \
   "$DIST/share/corex-remote-cudart/ABI-SURFACE-v1.1.txt"

readelf -dW "$DIST/lib/$REAL_LIB" >"$BUILD/library-readelf-dynamic.txt"
readelf --version-info "$DIST/lib/$REAL_LIB" >"$BUILD/library-version-info.txt"
nm -D --defined-only "$DIST/lib/$REAL_LIB" >"$BUILD/library-dynamic-defined.txt"

python3 "$HERE/verify-abi.py" \
    "$DIST/lib/$REAL_LIB" \
    "$PACKAGING/EXPECTED-EXPORTED-FUNCTIONS.txt" \
    | tee "$BUILD/G8C-ABI-AUDIT.txt"

python3 "$HERE/verify-scope.py" "$ROOT" \
    | tee "$BUILD/G8C-SCOPE-AUDIT.txt"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$INTERNAL" \
    -DCOREX_LAYOUT_INTERNAL_ABI -c "$TESTS/memory_layout.c" \
    -o "$OBJ/memory_layout_abi.o"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$TESTS/memory_layout.c" -L"$DIST/lib" -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/memory_layout_app"
echo "MEMORY_LAYOUT_ABI=PASS"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$TESTS/memory_3d.c" -L"$DIST/lib" -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/memory_3d_app"

if grep -qi 'libcudart' "$BUILD/library-readelf-dynamic.txt"; then
    echo "G8C_LIBRARY_LIBCUDART_DEPENDENCY=FAIL"
    exit 1
fi

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    -I"$COREX/include" \
    "${EXTRA[@]}" \
    -c "$TESTS/device_identity.cu" \
    -o "$OBJ/device_identity.o"

"$GXX" \
    "$OBJ/device_identity.o" \
    -L"$DIST/lib" \
    -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' \
    -o "$DIST/bin/device_identity_app"

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    -I"$COREX/include" \
    "${EXTRA[@]}" \
    -c "$TESTS/device_config.cu" \
    -o "$OBJ/device_config.o"

"$GXX" \
    "$OBJ/device_config.o" \
    -L"$DIST/lib" \
    -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' \
    -o "$DIST/bin/device_config_app"

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    -I"$COREX/include" \
    "${EXTRA[@]}" \
    -c "$TESTS/device_pci.cu" \
    -o "$OBJ/device_pci.o"

"$GXX" \
    "$OBJ/device_pci.o" \
    -L"$DIST/lib" \
    -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' \
    -o "$DIST/bin/device_pci_app"

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    -I"$COREX/include" \
    "${EXTRA[@]}" \
    -pthread \
    -c "$TESTS/multithread_runtime.cu" \
    -o "$OBJ/multithread_runtime.o"

"$GXX" \
    "$OBJ/multithread_runtime.o" \
    -L"$DIST/lib" \
    -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' \
    -pthread \
    -o "$DIST/bin/multithread_runtime_app"

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    --cuda-device-only \
    -I"$COREX/include" \
    -I"$ROOT/include" \
    "${EXTRA[@]}" \
    -c "$TESTS/session_lifecycle.cu" \
    -o "$BUILD/session_lifecycle.cubin"

"$CXX" -x ivcore \
    --cuda-path="$COREX" \
    -I"$COREX/include" \
    -I"$ROOT/include" \
    "${EXTRA[@]}" \
    -c "$TESTS/session_lifecycle.cu" \
    -o "$OBJ/session_lifecycle.o"

# This white-box lifecycle executable links the Runtime objects directly so it
# can invoke the intentionally non-public shutdown test hook without changing
# the version-script-controlled public ABI.
"$GXX" \
    "$OBJ/session_lifecycle.o" \
    "$OBJ/corex_remote_cuda.o" \
    "$OBJ/corex_runtime_context.o" \
    "$OBJ/corex_launch_config.o" \
    "$OBJ/corex_device_api.o" \
    "$OBJ/corex_fatbin_runtime.o" \
    "$OBJ/corex_metadata.o" \
    -ldl -lm -pthread \
    -o "$DIST/bin/session_lifecycle_app"

# Standalone Driver application.  It uses the same source-level CUDA Driver
# API against either a native CoreX libcuda or the packaged remote shim.
"$CXX" -x ivcore --cuda-path="$COREX" --cuda-device-only \
    -I"$COREX/include" "${EXTRA[@]}" \
    -c "$ROOT/tests/driver/driver_kernel.cu" \
    -o "$BUILD/driver_kernel.cubin"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_smoke.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_smoke_app"
# Native ground-truth twin for the foreign matrix.  It is built from the same
# source but links the server-side CoreX Driver ABI, so the matrix can separate
# loader/version failures from kernel or resource failures.
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    -DCOREX_ENTRY_NATIVE_PROBE \
    "$ROOT/tests/driver/driver_smoke.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_smoke_native_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_runtime_interop.c" -L"$DIST/lib" -lcuda -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_runtime_interop_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_scale.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_scale_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_scale.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_scale_native_app"
"$CC" -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_common_api.c" -L"$DIST/lib" -lcuda -lcorex_remote_cudart \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_common_api_app"
"$CC" -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -std=gnu11 -DCOREX_ENTRY_NATIVE_PROBE -I"$COREX/include" \
    "$ROOT/tests/driver/driver_common_api.c" -L"$COREX/lib64" -lcuda -lcudart \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_common_api_native_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_extended_api.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_extended_api_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -DCOREX_ENTRY_NATIVE_PROBE -I"$COREX/include" \
    "$ROOT/tests/driver/driver_extended_api.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_extended_api_native_app"
"$CC" -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_legacy_launch.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_legacy_launch_app"
"$CC" -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -std=gnu11 -DCOREX_ENTRY_NATIVE_PROBE -I"$COREX/include" \
    "$ROOT/tests/driver/driver_legacy_launch.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_legacy_launch_native_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_kernel_query.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_kernel_query_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_kernel_query.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_kernel_query_native_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/driver/driver_graph_api.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_graph_api_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -DCOREX_ENTRY_NATIVE_PROBE -I"$COREX/include" \
    "$ROOT/tests/driver/driver_graph_api.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_graph_api_native_app"

"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -Wno-deprecated-declarations -I"$COREX/include" \
    "$ROOT/tests/driver/driver_memset_api.c" -L"$DIST/lib" -lcuda \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/driver_memset_api_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -Wno-deprecated-declarations -DCOREX_ENTRY_NATIVE_PROBE -I"$COREX/include" \
    "$ROOT/tests/driver/driver_memset_api.c" -L"$COREX/lib64" -lcuda \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/driver_memset_api_native_app"
"$CXX" -x ivcore --cuda-path="$COREX" --cuda-device-only \
    -I"$COREX/include" "${EXTRA[@]}" \
    -c "$ROOT/tests/llm/llm_kernels.cu" -o "$BUILD/llm_kernels.cubin"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/llm/llm_driver.c" -L"$DIST/lib" -lcuda -lm \
    -Wl,-rpath,'$ORIGIN/../lib' -o "$DIST/bin/llm_driver_app"
"$CC" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$COREX/include" \
    "$ROOT/tests/llm/llm_driver.c" -L"$COREX/lib64" -lcuda -lm \
    -Wl,-rpath,"$COREX/lib64" -o "$DIST/bin/llm_driver_native_app"

readelf -dW "$DIST/bin/device_identity_app" >"$BUILD/app-readelf-dynamic.txt"

if grep -qi 'libcudart' "$BUILD/app-readelf-dynamic.txt"; then
    echo "G8C_APP_LIBCUDART_DEPENDENCY=FAIL"
    exit 1
fi

echo "G8C_PROTOCOL=CRX9/V3"
echo "G8C_ABI_VERSION=COREX_REMOTE_CUDART_1.1"
echo "G8C_LIBRARY_LIBCUDART_DEPENDENCY=ABSENT"
echo "G8C_APP_LIBCUDART_DEPENDENCY=ABSENT"
echo "G8C_BUILD=PASS"
