#!/usr/bin/env python3
"""Targeted M10 probes and independent CRX9 clients; build the SDK first."""
import argparse
import ctypes
import ctypes.util
import glob
import os
from pathlib import Path
import platform
import resource
import shlex
import socket
import subprocess
import time

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--out', type=Path, required=True)
parser.add_argument('--phase', choices=['all','packed','prerequisites'], default='all')
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
work = root / 'build/compat-next'
work.mkdir(parents=True, exist_ok=True)
corex = Path(os.environ.get('COREX', '/usr/local/corex-4.4.0'))
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
commands = []

def run(command, label, env=None, expected_returncode=0):
    commands.append(shlex.join(map(str, command)))
    (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
    with (out / (label + '.stdout.log')).open('w') as stdout, (out / (label + '.stderr.log')).open('w') as stderr:
        result = subprocess.run(list(map(str, command)), cwd=root, env=env, stdout=stdout, stderr=stderr, timeout=60)
    (out / (label + '.exit-code.txt')).write_text(str(result.returncode) + '\n')
    if result.returncode != expected_returncode:
        raise RuntimeError(f'{label} failed ({result.returncode}); see {out}')
    print(f'{label}={result.returncode}', flush=True)

head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip()
(out / 'ENVIRONMENT.txt').write_text(f'UTC={time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}\n'
    f'PLATFORM={platform.platform()}\nCOREX={corex}\nBASE_HEAD={head}\n'
    'TOPOLOGY=independent client -> localhost TCP -> CRX9/V3 -> runtime_server -> CoreX\n')
cc = [os.environ.get('CC', 'gcc'), '-O2', '-Wall', '-Wextra', '-Werror', '-std=gnu11', f'-I{corex}/include']
if args.phase in ('all','prerequisites'):
    binary = work / 'prerequisites'
    run(cc + [root / 'tests/probes/corex_prerequisites_probe.c', f'-L{corex}/lib64',
        f'-Wl,-rpath,{corex}/lib64', '-lcuda', '-o', binary], 'prerequisites-compile')
    run([binary], 'prerequisites-native')
    binary = work / 'pool-sharing-runtime'
    run(cc + [root / 'tests/probes/corex_pool_sharing_runtime_probe.c', f'-L{corex}/lib64',
        f'-Wl,-rpath,{corex}/lib64', '-lcudart', '-o', binary], 'pool-sharing-runtime-compile')
    run([binary], 'pool-sharing-runtime-native')
    lines = [f'/dev/dri: {glob.glob("/dev/dri/*")}',
             f'/usr/share/vulkan/icd.d: {glob.glob("/usr/share/vulkan/icd.d/*")}']
    for name in ['nvscisync','nvscibuf','vulkan','EGL','GL']:
        lines.append(f'{name}: {ctypes.util.find_library(name)}')
    for name in ['DISPLAY','WAYLAND_DISPLAY']:
        lines.append(f'{name}={os.environ.get(name)}')
    for library in ['cuda','cudart']:
        handle = ctypes.CDLL(str(corex / 'lib64' / ('lib' + library + '.so')))
        for symbol in ['cuImportExternalMemory','cuImportExternalSemaphore','cuGraphicsGLRegisterBuffer',
                       'cuDeviceGetNvSciSyncAttributes']:
            if library == 'cudart':
                symbol = 'cuda' + symbol[2:]
            lines.append(f'{library} {symbol} SYMBOL={"PRESENT" if hasattr(handle,symbol) else "ABSENT"}')
    (out / 'interop-environment.txt').write_text('\n'.join(lines) + '\n')
    print('PREREQUISITES_RECHECK=COMPLETE',flush=True)
    if args.phase == 'prerequisites':
        raise SystemExit(0)
major = subprocess.check_output(['g++', '-dumpfullversion'], text=True).split('.')[0]
includes = []
for directory in [f'/usr/include/c++/{major}', f'/usr/include/aarch64-linux-gnu/c++/{major}', f'/usr/include/c++/{major}/backward']:
    if Path(directory).exists():
        includes += ['-isystem', directory]
image = work / 'library_kernels.cubin'
run([corex / 'bin/clang++', '-x', 'ivcore', f'--cuda-path={corex}', '--cuda-device-only', f'-I{corex}/include'] + includes +
    [root / 'tests/integration/library_kernels.cu', '-o', image], 'image-compile')
probe = work / 'packed-probe'
run(cc + [root / 'tests/probes/corex_graph_packed_probe.c', f'-L{corex}/lib64', f'-Wl,-rpath,{corex}/lib64', '-lcuda', '-o', probe], 'packed-native-compile')
run([probe, image], 'packed-native', expected_returncode=-11)
assert 'PACKED_ADD_BEGIN form=extra' in (out / 'packed-native.stdout.log').read_text()
run([probe, image, 'canonical'], 'packed-canonical-native')
binary = work / 'graph-packed'
run(cc + [root / 'tests/integration/graph_packed.c', f'-L{root}/dist/lib', f'-Wl,-rpath,{root}/dist/lib', '-lcorex_remote_cudart', '-o', binary], 'packed-client-compile')
compiler_obj = work / 'packed-compiler.o'
compiler_binary = work / 'packed-compiler'
run([corex / 'bin/clang++', '-x', 'ivcore', f'--cuda-path={corex}', f'-I{corex}/include'] + includes +
    ['-c', root / 'tests/integration/graph_packed_compiler.cu', '-o', compiler_obj], 'packed-compiler-compile')
run(['g++', compiler_obj, f'-L{root}/dist/lib', f'-Wl,-rpath,{root}/dist/lib', '-lcorex_remote_cudart', '-o', compiler_binary], 'packed-compiler-link')
library_binary = work / 'library-expansion'
run(cc + [root / 'tests/integration/library_expansion.c', f'-L{root}/dist/lib', f'-Wl,-rpath,{root}/dist/lib', '-lcorex_remote_cudart', '-o', library_binary], 'library-client-compile')
env = os.environ.copy()
env['COREX_REMOTE_HOST'] = '127.0.0.1'
env['COREX_REMOTE_BIND'] = '127.0.0.1'
env['PYTHONDONTWRITEBYTECODE'] = '1'
with socket.socket() as reserve:
    reserve.bind(('127.0.0.1', 0))
    env['COREX_REMOTE_PORT'] = str(reserve.getsockname()[1])
with (out / 'server.stdout.log').open('w') as stdout, (out / 'server.stderr.log').open('w') as stderr:
    server = subprocess.Popen([root / 'dist/bin/runtime_server'], cwd=root, env=env, stdout=stdout, stderr=stderr)
    commands.append(f'COREX_REMOTE_BIND=127.0.0.1 COREX_REMOTE_PORT={env["COREX_REMOTE_PORT"]} dist/bin/runtime_server # PID={server.pid}')
    (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
    try:
        for _ in range(200):
            if server.poll() is not None:
                raise RuntimeError('server exited')
            try:
                with socket.create_connection(('127.0.0.1', int(env['COREX_REMOTE_PORT'])), timeout=0.1):
                    break
            except OSError:
                time.sleep(0.05)
        else:
            raise RuntimeError('server readiness timeout')
        with (out / 'ENVIRONMENT.txt').open('a') as f:
            f.write(f'SERVER_PID={server.pid}\nPORT={env["COREX_REMOTE_PORT"]}\n')
        run([binary, image], 'packed-remote', env)
        run([compiler_binary], 'packed-compiler-remote', env)
        run([library_binary,image], 'library-remote', env)
        # Existing family tests exercise ordinary params, capture, child snapshots
        # and protocol trust boundaries affected by shared graph storage.
        run(['python3', root / 'scripts/run-graphs.py', '--integration-only', '--expansion', '--out', out / 'graphs'], 'graphs-regression', env)
    finally:
        server.terminate()
        try:
            server.wait(timeout=10)
        except subprocess.TimeoutExpired:
            server.kill()
            server.wait()
print('COMPAT_NEXT=PASS', flush=True)
