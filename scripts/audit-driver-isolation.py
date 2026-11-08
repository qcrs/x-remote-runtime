#!/usr/bin/env python3
"""Static checks for the client Driver Shim isolation boundary."""
from pathlib import Path
import subprocess
import sys

root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[1])
driver = root / 'dist/lib/libcorex_remote_cuda.so.1.0.0'
shim = (root / 'src/corex_driver_shim.c').read_text()
dynamic = subprocess.check_output(['readelf', '-dW', str(driver)], text=True)
needed = '\n'.join(line for line in dynamic.splitlines() if 'NEEDED' in line)
assert 'libcuda.so' not in needed, needed
assert 'libcudart.so' not in needed, needed
assert '/dev/' not in shim
assert 'dlopen' not in shim
assert 'COREX_REMOTE_HOST' not in shim
assert 'OP_UPLOAD_MODULE' not in shim  # image path stays in Runtime bridge
server = (root / 'scripts/build.sh').read_text()
assert '"$SERVER/runtime_server.c"' in server and '-lcuda' in server
assert 'libcorex_remote_cuda.so.1.0.0' in server
print('DRIVER_CLIENT_NO_NATIVE_LIBCUDA=PASS')
print('DRIVER_CLIENT_NO_DEVICE_NODE=PASS')
print('DRIVER_CLIENT_NO_DLOPEN=PASS')
print('DRIVER_SERVER_ONLY_NATIVE_LINK=PASS')
print('DRIVER_ISOLATION_AUDIT=PASS')
