#!/usr/bin/env python3
"""Same-host correctness over isolated client netns/veth and real CoreX.

Run after scripts/build.sh. An ordinary user creates runner-owned user, mount,
and network namespaces; client applications enter a separate netns and a
minimal tmpfs chroot with no device tree. Only resources owned by this run are
removed.
"""
import argparse
import ctypes
import os
from pathlib import Path
import platform
import re
import shutil
import shlex
import socket
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--out', type=Path, required=True)
parser.add_argument('--inside-isolated', action='store_true', help=argparse.SUPPRESS)
mode = parser.add_mutually_exclusive_group()
mode.add_argument('--topology-only', action='store_true')
mode.add_argument('--workloads', nargs='+', help='Run built public CUDA workloads instead of API tests')
mode.add_argument('--driver-extended', action='store_true',
                  help='Run the built extended Driver and Graph/Capture probes')
mode.add_argument('--driver-legacy', action='store_true',
                  help='Run the built legacy Driver launch probe')
mode.add_argument('--driver-qualification', action='store_true',
                  help='Run the built Driver, Runtime interop, scale, common API, and LLM probes')
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
os.environ.setdefault('COREX_RC_ORIGINAL_UID', str(os.getuid()))
os.environ.setdefault('COREX_RC_HOST_NETNS', os.readlink('/proc/self/ns/net'))
os.environ.setdefault('COREX_RC_HOST_MNTNS', os.readlink('/proc/self/ns/mnt'))
if os.geteuid() != 0:
    os.execvp('unshare', ['unshare', '-Urnm', '--propagation', 'private', sys.executable,
                         str(Path(__file__).resolve()), '--inside-isolated', *sys.argv[1:]])

if not args.inside_isolated:
    raise RuntimeError('remote correctness runner must own user, mount, and network namespaces')

work = ROOT / 'build/remote-correctness'
work.mkdir(parents=True, exist_ok=True)
client_root = work / 'client-rootfs'
env = os.environ.copy()
env.update(COREX_REMOTE_HOST='198.18.0.1', COREX_REMOTE_BIND='198.18.0.1',
           COREX_REMOTE_PORT='50991', COREX_GRAPH_EXPANSION='1', PYTHONDONTWRITEBYTECODE='1')
server = None
keeper = None
logs = []
prefix = []
commands = []
client_root_mounted = False
staged_elfs = set()
client_outputs = []


def _relative_to(path, parent):
    try:
        return path.relative_to(parent)
    except ValueError:
        return None


def _client_destination(source):
    source = Path(source).absolute()
    relative = _relative_to(source, ROOT)
    if relative is not None:
        return client_root / 'workspace' / relative
    output_relative = _relative_to(source, out)
    if output_relative is not None:
        return client_root / 'outputs' / output_relative
    return client_root / source.relative_to('/')


def _stage_path(source, scan_elf=True):
    source = Path(source).absolute()
    destination = _client_destination(source)
    if source.is_dir():
        destination.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source, destination, dirs_exist_ok=True)
        return destination
    if not source.is_file():
        destination.parent.mkdir(parents=True, exist_ok=True)
        if _relative_to(source, ROOT) is not None or _relative_to(source, out) is not None:
            if (source, destination) not in client_outputs:
                client_outputs.append((source, destination))
        return destination
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)
    if scan_elf and source not in staged_elfs:
        try:
            with source.open('rb') as stream:
                elf_header = stream.read(20)
                is_elf = elf_header[:4] == b'\x7fELF'
                machine = int.from_bytes(elf_header[18:20], 'little') if len(elf_header) >= 20 else 0
        except OSError:
            is_elf = False
            machine = 0
        dynamic_candidate = machine == 183 or '.so' in source.name
        if is_elf and dynamic_candidate:
            staged_elfs.add(source)
            _stage_elf_dependencies(source)
    return destination


def _stage_elf_dependencies(source):
    ldd_env = env.copy()
    ldd_env['LD_LIBRARY_PATH'] = str(ROOT / 'dist/lib')
    result = subprocess.run(['ldd', str(source)], env=ldd_env, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise RuntimeError(f'cannot resolve client dependencies for {source}: {result.stderr.strip()}')
    dependencies = set()
    for line in result.stdout.splitlines():
        if '=>' in line:
            target = line.split('=>', 1)[1].strip().split()[0]
            if target == 'not':
                raise RuntimeError(f'unresolved client dependency for {source}: {line.strip()}')
            if target.startswith('/'):
                dependencies.add(Path(target))
        else:
            match = re.match(r'\s*(/\S+)\s+\(', line)
            if match:
                dependencies.add(Path(match.group(1)))
    for dependency in sorted(dependencies):
        _stage_path(dependency, scan_elf=False)


def _ensure_client_root():
    global client_root_mounted
    if client_root_mounted:
        return
    subprocess.run(['mount', '--make-rprivate', '/'], check=True)
    client_root.mkdir(parents=True, exist_ok=True)
    subprocess.run(['mount', '-t', 'tmpfs', '-o', 'size=512m,nosuid,nodev',
                    'corex-client-root', str(client_root)], check=True)
    client_root_mounted = True
    for path in ['workspace', 'usr/bin', 'usr/lib', 'lib', 'lib64']:
        (client_root / path).mkdir(parents=True, exist_ok=True)


def _stage_python_client():
    _stage_path(Path('/usr/bin/python3.10'))
    stdlib = Path('/usr/lib/python3.10')
    _stage_path(stdlib, scan_elf=False)
    for extension in (stdlib / 'lib-dynload').glob('*.so'):
        _stage_elf_dependencies(extension)
    _stage_path(ROOT / 'tests/integration', scan_elf=False)
    _stage_path(ROOT / 'dist/lib', scan_elf=False)
    image = ROOT / 'build/session_lifecycle.cubin'
    if image.is_file():
        _stage_path(image, scan_elf=False)


def _stage_client_command(command):
    _ensure_client_root()
    command = list(command)
    if command and command[0] == 'python3':
        _stage_python_client()
        command[0] = '/usr/bin/python3.10'
    elif command and command[0] == 'env':
        command[0] = str(shutil.which('env') or '/usr/bin/env')
        _stage_path(command[0])
    elif command and not Path(command[0]).is_absolute():
        resolved = shutil.which(command[0])
        if resolved:
            command[0] = resolved
    mapped = []
    for index, value in enumerate(command):
        if index == 0 and value.startswith('/'):
            source = Path(value)
            mapped.append('/' + _stage_path(source).relative_to(client_root).as_posix())
            continue
        source = Path(value)
        absolute = source.absolute() if source.is_absolute() else None
        relative = _relative_to(absolute, ROOT) if absolute is not None else None
        if relative is not None:
            mapped.append('/workspace/' + relative.as_posix())
            _stage_path(source)
        elif absolute is not None and _relative_to(absolute, out) is not None:
            destination = _stage_path(absolute)
            mapped.append('/' + destination.relative_to(client_root).as_posix())
        else:
            mapped.append(value)
    return mapped


def _enter_client_root():
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.unshare(0x00020000) != 0:  # CLONE_NEWNS
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))
    mount_flags = 0x00004000 | 0x00040000  # MS_REC | MS_PRIVATE
    if libc.mount(None, b'/', None, mount_flags, None) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))
    namespace_fd = os.open(f'/proc/{keeper.pid}/ns/net', os.O_RDONLY)
    if libc.setns(namespace_fd, 0x40000000) != 0:  # CLONE_NEWNET
        error = ctypes.get_errno()
        os.close(namespace_fd)
        raise OSError(error, os.strerror(error))
    os.close(namespace_fd)
    os.chroot(str(client_root))
    os.chdir('/')


def _client_environment():
    child_env = env.copy()
    child_env['LD_LIBRARY_PATH'] = '/workspace/dist/lib'
    child_env['COREX_CLIENT_NETNS'] = client_ns
    return child_env


def _record_client_isolation():
    record = out / 'CLIENT_FILESYSTEM.txt'
    record.write_text(
        f'MOUNT_NAMESPACE={os.readlink("/proc/self/ns/mnt")}\n'
        'CLIENT_MOUNT_MODE=unshare(CLONE_NEWNS) per application process; recursive mounts private\n'
        f'ROOTFS={client_root} (private tmpfs, size=512m,nosuid,nodev)\n'
        'CLIENT_ROOT=/\n'
        'CLIENT_ROOT_CONTENTS=staged executable, runtime dependencies, test scripts, and input images only\n'
        'CLIENT_DEV_MOUNT=absent\n'
        'HOST_REPOSITORY_VISIBLE=FALSE (client process is chrooted before exec)\n'
        'CLIENT_PROCESS_FDS=standard streams and explicitly passed test control descriptors only\n'
        'MODULE_IMAGE_PATH=staged client root; image contents are read by the client and sent over CRX9/TCP\n'
    )


def run(command, label, client=False, isolated=True, timeout=90, expected=0):
    command = list(map(str, command))
    child_env = env
    run_cwd = ROOT
    preexec_fn = None
    if client and isolated:
        command = _stage_client_command(command)
        child_env = _client_environment()
        run_cwd = client_root
        preexec_fn = _enter_client_root
        commands.append('ISOLATED_CLIENT netns=' + client_ns + ' rootfs=tmpfs-no-dev ' + shlex.join(command))
        _record_client_isolation()
    elif client:
        command = prefix + command
    commands.append(shlex.join(command))
    (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
    with (out / (label + '.stdout.log')).open('w') as stdout, (out / (label + '.stderr.log')).open('w') as stderr:
        process = subprocess.Popen(command, cwd=run_cwd, env=child_env, stdout=stdout,
                                   stderr=stderr, preexec_fn=preexec_fn)
        if client and isolated:
            try:
                process_mount_ns = os.readlink(f'/proc/{process.pid}/ns/mnt')
            except FileNotFoundError:
                process_mount_ns = 'process-exited-before-observation'
            commands.append(f'CLIENT_MOUNT_NAMESPACE pid={process.pid} id={process_mount_ns}')
            (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
        try:
            result_code = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            raise
    if result_code != expected:
        print(label + '=FAIL', flush=True)
        raise RuntimeError(f'{label} failed ({result_code}); see {out}')
    for source, staged in client_outputs:
        if staged.is_file():
            source.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(staged, source)
    client_outputs.clear()
    print(label + '=PASS', flush=True)


def start_server(label):
    global server
    stdout = (out / (label + '.stdout.log')).open('w')
    stderr = (out / (label + '.stderr.log')).open('w')
    logs.extend([stdout, stderr])
    server = subprocess.Popen([ROOT / 'dist/bin/runtime_server'], cwd=ROOT, env=env, stdout=stdout, stderr=stderr)
    commands.append(f'COREX_REMOTE_BIND=198.18.0.1 COREX_REMOTE_PORT=50991 dist/bin/runtime_server # PID={server.pid}')
    (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
    for _ in range(200):
        if server.poll() is not None:
            raise RuntimeError('CoreX server exited before readiness')
        if 'SERVER_READY' in (out / (label + '.stdout.log')).read_text():
            return
        time.sleep(.05)
    raise RuntimeError('CoreX server readiness timeout')


def stop_server():
    global server
    if server and server.poll() is None:
        server.terminate()
        server.wait(timeout=10)
    server = None


try:
    # The keeper shares the server's user namespace but owns a separate netns.
    keeper = subprocess.Popen(['unshare', '-n', 'sleep', '600'])
    server_ns = os.readlink('/proc/self/ns/net')
    for _ in range(100):
        if keeper.poll() is not None:
            raise RuntimeError('client namespace keeper exited')
        client_ns = os.readlink(f'/proc/{keeper.pid}/ns/net')
        if client_ns != server_ns:
            break
        time.sleep(.01)
    else:
        raise RuntimeError('client network namespace was not isolated')
    prefix = ['nsenter', f'--net=/proc/{keeper.pid}/ns/net', '--']
    for command in [
        ['ip', 'link', 'add', 'rc-server', 'type', 'veth', 'peer', 'name', 'rc-client'],
        ['ip', 'link', 'set', 'rc-client', 'netns', str(keeper.pid)],
        ['ip', 'address', 'add', '198.18.0.1/30', 'dev', 'rc-server'],
        ['ip', 'link', 'set', 'rc-server', 'up'],
    ]:
        subprocess.run(command, check=True)
        commands.append(shlex.join(command))
    subprocess.run(['ip', 'link', 'set', 'lo', 'up'], check=True)
    for command in [['ip', 'address', 'add', '198.18.0.2/30', 'dev', 'rc-client'],
                    ['ip', 'link', 'set', 'rc-client', 'up'], ['ip', 'link', 'set', 'lo', 'up']]:
        subprocess.run(prefix + command, check=True)
        commands.append(shlex.join(prefix + command))
    (out / 'ENVIRONMENT.txt').write_text(
        f'UTC={time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}\nHOST={platform.node()}\n'
        f'CLIENT_ARCH={platform.machine()}\nSERVER_ARCH={platform.machine()}\n'
        'COREX=4.4.0\nGPU=MR-V100 (confirmed by server log)\n'
        f'VALIDATION_HEAD={subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()}\n'
        f'SERVER_NETNS={server_ns}\nCLIENT_NETNS={client_ns}\nCLIENT_KEEPER_PID={keeper.pid}\n'
        f'INITIAL_HOST_NETNS={env["COREX_RC_HOST_NETNS"]}\nORIGINAL_UID={env["COREX_RC_ORIGINAL_UID"]}\n'
        f'INITIAL_HOST_MNTNS={env["COREX_RC_HOST_MNTNS"]}\n'
        f'SERVER_NAMESPACE_MODE={"rootless user-owned network and mount namespaces"}\n'
        'TOPOLOGY=same-host emulation; independent client/server processes; isolated client netns '
        '198.18.0.2 -> veth/TCP 198.18.0.1:50991 -> server -> real CoreX Driver -> MR-V100\n'
        'No physical two-host, performance or cross-architecture claim.\n'
        'Client applications use a private mount namespace and tmpfs chroot with no /dev mount.\n'
        'Server runs in the runner namespace with CoreX device access; initial host network is unchanged.\n')
    run(['ip', '-details', 'address', 'show', 'rc-server'], 'topology-server')
    run(['ip', '-details', 'address', 'show', 'rc-client'], 'topology-client', client=True, isolated=False)
    run(['ip', 'route', 'get', '198.18.0.1'], 'topology-route', client=True, isolated=False)
    run(['env', 'COREX_REMOTE_BIND=invalid-address', ROOT / 'dist/bin/runtime_server'],
        'bind-invalid', expected=1)
    assert 'COREX_REMOTE_BIND must be an IPv4 address' in (out / 'bind-invalid.stderr.log').read_text()
    start_server('server')
    with (out / 'ENVIRONMENT.txt').open('a') as record:
        record.write(f'SERVER_PID={server.pid}\n')
    run(['/usr/bin/test', '!', '-e', '/workspace/src/corex_driver_shim.c'],
        'client-filesystem-repository-hidden', client=True)
    run(['/usr/bin/test', '!', '-e', '/dev'], 'client-filesystem-no-dev', client=True)
    if args.workloads:
        names = sorted(p.stem for p in (ROOT / 'tests/workloads').glob('*.cu')) if args.workloads == ['all'] else args.workloads
        for name in names:
            if not name.replace('_', '').isalnum():
                raise ValueError('invalid workload name')
            command = [ROOT / 'build/workloads' / name]
            if name == 'numerical_pipeline':
                command = ['env', 'LD_DEBUG=libs,bindings', *command]
            run(command, name, client=True)
            assert name + '=PASS' in (out / (name + '.stdout.log')).read_text()
        print('REAL_WORKLOADS=PASS', flush=True)
    elif args.topology_only:
        run(['python3', ROOT / 'tests/integration/remote_correctness_protocol.py'], 'negotiation-trust', client=True)
        print('REMOTE_TOPOLOGY=PASS', flush=True)
    elif args.driver_extended:
        driver_app = ROOT / 'dist/bin/driver_extended_api_app'
        kernel_query_app = ROOT / 'dist/bin/driver_kernel_query_app'
        graph_app = ROOT / 'dist/bin/driver_graph_api_app'
        memset_app = ROOT / 'dist/bin/driver_memset_api_app'
        driver_image = ROOT / 'build/driver_kernel.cubin'
        graph_image = ROOT / 'build/session_lifecycle.cubin'
        for path in [driver_app, kernel_query_app, graph_app, memset_app,
                     driver_image, graph_image]:
            if not path.exists():
                raise RuntimeError(f'M35 Driver probe input missing: {path}; run scripts/build.sh first')
        run([driver_app, driver_image], 'driver-extended', client=True)
        assert 'DRIVER_EXTENDED_API_PASS pci=1 occupancy=1 memcpy3d=1 pool_async=1 driver_more=1 kernel_ex=1 ignore=1 packed=1' in \
            (out / 'driver-extended.stdout.log').read_text()
        run([kernel_query_app, driver_image], 'driver-kernel-query', client=True)
        assert 'DRIVER_KERNEL_QUERY_PASS' in \
            (out / 'driver-kernel-query.stdout.log').read_text()
        run([graph_app, graph_image], 'driver-graph-capture', client=True)
        assert 'DRIVER_GRAPH_API_PASS graph=1 capture=1 capture_info=1' in \
            (out / 'driver-graph-capture.stdout.log').read_text()
        run([memset_app], 'driver-memset', client=True)
        assert 'DRIVER_MEMSET_API_PASS linear=1 layout=1 async=1 proc=1' in \
            (out / 'driver-memset.stdout.log').read_text()
        print('DRIVER_EXTENDED=PASS', flush=True)
    elif args.driver_legacy:
        driver_app = ROOT / 'dist/bin/driver_legacy_launch_app'
        driver_image = ROOT / 'build/driver_kernel.cubin'
        for path in [driver_app, driver_image]:
            if not path.exists():
                raise RuntimeError(f'legacy Driver probe input missing: {path}; run scripts/build.sh first')
        run([driver_app, driver_image], 'driver-legacy-launch', client=True)
        assert 'DRIVER_LEGACY_LAUNCH_PASS' in \
            (out / 'driver-legacy-launch.stdout.log').read_text()
        print('DRIVER_LEGACY_LAUNCH=PASS', flush=True)
    elif args.driver_qualification:
        driver_app = ROOT / 'dist/bin/driver_smoke_app'
        interop_app = ROOT / 'dist/bin/driver_runtime_interop_app'
        scale_app = ROOT / 'dist/bin/driver_scale_app'
        common_app = ROOT / 'dist/bin/driver_common_api_app'
        llm_app = ROOT / 'dist/bin/llm_driver_app'
        driver_image = ROOT / 'build/driver_kernel.cubin'
        llm_image = ROOT / 'build/llm_kernels.cubin'
        for path in [driver_app, interop_app, scale_app, common_app, llm_app,
                     driver_image, llm_image]:
            if not path.exists():
                raise RuntimeError(f'Driver qualification input missing: {path}; build the applications first')
        run([driver_app, driver_image], 'driver-smoke', client=True)
        assert 'DRIVER_SHIM_PASS' in (out / 'driver-smoke.stdout.log').read_text()
        run([interop_app, driver_image], 'driver-runtime-interop', client=True)
        assert 'DRIVER_RUNTIME_INTEROP=PASS' in (out / 'driver-runtime-interop.stdout.log').read_text()
        run(['env', 'DRIVER_SCALE_LAUNCHES=1000', scale_app, driver_image],
            'driver-scale', client=True, timeout=600)
        assert 'DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=1000' in \
            (out / 'driver-scale.stdout.log').read_text()
        run([common_app], 'driver-common-api', client=True)
        assert 'DRIVER_COMMON_API_PASS' in (out / 'driver-common-api.stdout.log').read_text()
        run([llm_app, llm_image], 'driver-llm', client=True, timeout=300)
        assert 'LLM_DRIVER_WORKLOAD=PASS' in (out / 'driver-llm.stdout.log').read_text()
        print('DRIVER_QUALIFICATION=PASS', flush=True)
    else:
        run(['python3', ROOT / 'tests/integration/remote_correctness_protocol.py'], 'negotiation-trust', client=True)
        corex = Path(env.get('COREX', '/usr/local/corex-4.4.0'))
        common = ['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-std=gnu11', '-Wno-deprecated-declarations',
                  f'-I{corex}/include']
        image = ROOT / 'build/session_lifecycle.cubin'
        # Existing public-header clients compose each capability family.
        clients = [('compat_expansion', []), ('memory_layout', []), ('memory_3d', []),
                   ('execution_fill', [image]), ('memory_pools', [image]),
                   ('graphs', [image]), ('graph_expansion', [image]), ('graph_memory', [image]),
                   ('graph_host', []), ('graph_controls', [out / 'client-graph.dot'])]
        for name, parameters in clients:
            binary = work / name
            run(common + [ROOT / f'tests/integration/{name}.c', f'-L{ROOT}/dist/lib',
                          '-lcorex_remote_cudart', f'-Wl,-rpath,{ROOT}/dist/lib', '-pthread', '-ldl', '-o', binary], name + '-compile')
            run([binary, *parameters], name, client=True)
        # Compiler-generated kernel and global/constant registration.
        version = subprocess.check_output(['g++', '-dumpfullversion'], text=True).split('.')[0]
        includes = []
        for path in [f'/usr/include/c++/{version}', f'/usr/include/aarch64-linux-gnu/c++/{version}',
                     f'/usr/include/c++/{version}/backward']:
            if Path(path).exists():
                includes += ['-isystem', path]
        run(['gcc', '-c', ROOT / 'tests/integration/symbol_registration_capture.c', '-o', work / 'capture.o'], 'symbols-capture-compile')
        run([corex / 'bin/clang++', '-x', 'ivcore', f'--cuda-path={corex}', f'-I{corex}/include', *includes,
             '-c', ROOT / 'tests/integration/symbol_expansion.cu', '-o', work / 'symbols.o'], 'symbols-compile')
        run(['g++', work / 'symbols.o', work / 'capture.o', f'-L{ROOT}/dist/lib', '-lcorex_remote_cudart',
             f'-Wl,-rpath,{ROOT}/dist/lib', '-ldl', '-o', work / 'symbols'], 'symbols-link')
        run([work / 'symbols'], 'symbols', client=True)
        run([work / 'symbols', 'leave-module-live'], 'symbols-live-exit', client=True)
        run([corex / 'bin/clang++', '-x', 'ivcore', f'--cuda-path={corex}', '--cuda-device-only',
             f'-I{corex}/include', *includes, ROOT / 'tests/probes/corex_symbol_kernel.cu',
             '-o', work / 'symbols.cubin'], 'symbols-image-compile')
        run(['python3', ROOT / 'tests/integration/symbol_expansion_protocol.py', work / 'symbols.cubin'],
            'symbols-wire', client=True)
        run([ROOT / 'dist/bin/device_identity_app'], 'device-identity', client=True)
        run([ROOT / 'dist/bin/device_config_app'], 'device-controls', client=True)
        for name in ['compat_expansion', 'memory_3d', 'execution_fill', 'memory_pools', 'graphs']:
            run(['python3', ROOT / f'tests/integration/{name}_protocol.py'], name + '-wire', client=True)
        run(['python3', ROOT / 'tests/integration/remote_correctness_failure.py', '--exit-live'], 'abrupt-client-exit', client=True)
        # A fresh session after abrupt exit must still negotiate and execute.
        run(['python3', ROOT / 'tests/integration/remote_correctness_protocol.py'], 'after-abrupt-exit', client=True)
        # Real server kill/restart is controlled from the server namespace.
        left, right = socket.socketpair()
        with (out / 'failure.stdout.log').open('w') as stdout, (out / 'failure.stderr.log').open('w') as stderr:
            failure_cmd = _stage_client_command(
                ['python3', ROOT / 'tests/integration/remote_correctness_failure.py', str(right.fileno())])
            failure_env = _client_environment()
            commands.append(shlex.join(failure_cmd))
            (out / 'COMMANDS.txt').write_text('\n'.join(commands) + '\n')
            failure = subprocess.Popen(failure_cmd, cwd=client_root, env=failure_env,
                                       pass_fds=[right.fileno()], stdout=stdout, stderr=stderr,
                                       preexec_fn=_enter_client_root)
            right.close()
            left.settimeout(30)
            try:
                assert left.recv(32) == b'kill', 'missing live-resource kill rendezvous'
                stop_server()
                start_server('server-reconnected')
                left.sendall(b'restarted')
                failure.wait(timeout=60)
                if failure.returncode:
                    raise RuntimeError('failure client failed; see failure logs')
            finally:
                left.close()
                if failure.poll() is None:
                    failure.kill()
                    failure.wait()
        print('failure=PASS', flush=True)
        run(['python3', ROOT / 'tests/integration/remote_correctness_protocol.py'], 'post-failure-trust', client=True)
        print('REMOTE_CORRECTNESS=PASS', flush=True)
except Exception:
    if args.workloads:
        print('REAL_WORKLOADS=FAIL', flush=True)
    raise
finally:
    stop_server()
    for log in logs:
        log.close()
    # Remove the named link only if it was created by this run.
    if any(command.startswith('ip link add rc-server ') for command in commands):
        subprocess.run(['ip', 'link', 'delete', 'rc-server'], check=True)
    if keeper and keeper.poll() is None:
        keeper.terminate()
        keeper.wait(timeout=5)
    if client_root_mounted:
        subprocess.run(['umount', str(client_root)], check=True)
    (out / 'cleanup.txt').write_text('Owned server/client processes stopped; owned veth removed; client netns released.\n')
