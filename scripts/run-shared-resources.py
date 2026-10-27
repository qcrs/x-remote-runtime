#!/usr/bin/env python3
"""Build and run the M11 IPC-memory and memory-pool sharing family."""
import argparse
import os
from pathlib import Path
import platform
import re
import socket
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[1]
corex = Path(os.environ.get("COREX", "/usr/local/corex-4.4.0"))
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--out", type=Path, required=True)
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
work_root = Path(tempfile.mkdtemp(prefix="m11-shared-resources-"))
commands = []


def run(command, label, env=None):
    command = list(map(str, command))
    commands.append(" ".join(command))
    (out / "COMMANDS.txt").write_text("\n".join(commands) + "\n")
    with (out / (label + ".stdout.log")).open("w") as stdout, \
            (out / (label + ".stderr.log")).open("w") as stderr:
        result = subprocess.run(command, cwd=root, env=env, stdout=stdout, stderr=stderr)
    if result.returncode:
        raise RuntimeError(f"{label} failed ({result.returncode}); see {out}")
    print(label + "=PASS", flush=True)


def compile_source(command, label):
    run(command, label)


def verify_session_cleanup(server_process, server_log):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        output = server_log.read_text(errors="replace")
        created = re.findall(r"WORKER_GPU=.* pid=(\d+)", output)
        destroyed = re.findall(r"SESSION_CONTEXT_DESTROY rc=(\d+) pid=(\d+)", output)
        if len(created) == len(destroyed) and set(created) == {pid for _, pid in destroyed}:
            if any(result != "0" for result, _ in destroyed):
                raise RuntimeError("one or more session workers failed cleanup")
            return
        if server_process.poll() is not None:
            raise RuntimeError("server exited before session cleanup completed")
        time.sleep(0.05)
    raise RuntimeError("session workers did not all finish cleanup")


cc = os.environ.get("CC", "gcc")
common = [cc, "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11"]
objects = work_root / "obj"
binary = work_root / "bin"
library = work_root / "lib"
objects.mkdir()
binary.mkdir()
library.mkdir()
server = binary / "runtime_server"
real_library = library / "libcorex_remote_cudart.so.1.1.0"
client_sources = [
    (root / "src/corex_remote_cuda.c", [f"-I{root / 'include/internal'}",
                                        f"-I{root / 'include/generated'}", "-pthread"]),
    (root / "src/corex_runtime_context.c", [f"-I{root / 'include/internal'}", "-pthread"]),
    (root / "src/corex_launch_config.c", [f"-I{root / 'include/internal'}"]),
    (root / "src/corex_device_api.c", [f"-I{corex / 'include'}",
                                       f"-I{root / 'include/internal'}"]),
    (root / "src/corex_fatbin_runtime.c", [f"-I{root / 'include/internal'}",
                                            "-fvisibility=hidden"]),
    (root / "src/corex_metadata.c", [f"-I{root / 'include/internal'}",
                                     "-fvisibility=hidden"]),
]

(out / "ENVIRONMENT.txt").write_text(
    f"UTC={time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}\n"
    f"HOST={platform.node()}\nPLATFORM={platform.platform()}\nCOREX={corex}\n"
    f"SOURCE_HEAD={subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip()}\n"
    "TOPOLOGY=independent clients -> localhost TCP -> CRX9/V3 -> brokered server workers -> CoreX Driver\n"
)

compile_source(common + [f"-I{corex / 'include'}", f"-I{root / 'include/internal'}",
                         f"-I{root / 'include/generated'}", root / "server/runtime_server.c",
                         root / "server/corex_backend.c", root / "src/corex_metadata.c",
                         f"-L{corex / 'lib64'}", f"-Wl,-rpath,{corex / 'lib64'}", "-lcuda",
                         "-o", server], "server-build")

for index, (source, flags) in enumerate(client_sources):
    obj = objects / f"client-{index}.o"
    compile_source(common + ["-fPIC", *flags, "-c", source, "-o", obj],
                   f"client-object-{index}-build")

client_objects = [objects / f"client-{index}.o" for index in range(len(client_sources))]
compile_source([cc, "-shared", "-Wl,-z,defs", "-Wl,-soname,libcorex_remote_cudart.so.1",
                f"-Wl,--version-script={root / 'packaging/corex_remote_cudart.map'}",
                *client_objects, "-ldl", "-lm", "-pthread", "-o", real_library], "client-library-build")
(library / "libcorex_remote_cudart.so.1").symlink_to(real_library.name)
run(["python3", root / "scripts/verify-abi.py", real_library,
     root / "packaging/EXPECTED-EXPORTED-FUNCTIONS.txt"], "abi-verification")

for name in ("ipc_memory", "pool_sharing"):
    compile_source(common + [f"-I{corex / 'include'}", root / f"tests/integration/{name}.c",
                             f"-L{library}", f"-Wl,-rpath,{library}",
                             "-l:libcorex_remote_cudart.so.1", "-o", binary / name],
                   f"{name}-build")
compile_source(common + [f"-I{corex / 'include'}",
                         root / "tests/probes/corex_pool_sharing_driver_probe.c",
                         f"-L{corex / 'lib64'}", f"-Wl,-rpath,{corex / 'lib64'}",
                         "-lcuda", "-o", binary / "corex_pool_sharing_driver_probe"],
               "corex-pool-sharing-driver-probe-build")
run([binary / "corex_pool_sharing_driver_probe"], "corex-pool-sharing-driver-probe")
compile_source(common + ["-pthread", f"-I{corex / 'include'}",
                         root / "tests/probes/corex_multicontext_pool_probe.c",
                         f"-L{corex / 'lib64'}", f"-Wl,-rpath,{corex / 'lib64'}",
                         "-lcuda", "-o", binary / "corex_multicontext_pool_probe"],
               "corex-multicontext-pool-probe-build")
run([binary / "corex_multicontext_pool_probe"], "corex-multicontext-pool-probe")

with socket.socket() as reserve:
    reserve.bind(("127.0.0.1", 0))
    port = reserve.getsockname()[1]
env = os.environ.copy()
env["COREX_REMOTE_BIND"] = "127.0.0.1"
env["COREX_REMOTE_PORT"] = str(port)
server_stdout = (out / "server.stdout.log").open("w")
server_stderr = (out / "server.stderr.log").open("w")
server_process = subprocess.Popen([str(server)], cwd=root, env=env,
                                  stdout=server_stdout, stderr=server_stderr)
try:
    for _ in range(200):
        if server_process.poll() is not None:
            raise RuntimeError("server exited before listening")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                break
        except OSError:
            time.sleep(0.05)
    else:
        raise RuntimeError("server did not listen")

    client_env = env.copy()
    client_env["COREX_REMOTE_HOST"] = "127.0.0.1"
    run([binary / "ipc_memory"], "ipc_memory", client_env)
    run([binary / "ipc_memory", "--abrupt-exporter"],
        "ipc-memory-abrupt-exporter", client_env)
    run([binary / "pool_sharing"], "pool_sharing", client_env)
    run([binary / "pool_sharing", "--abrupt-exporter"],
        "pool-sharing-abrupt-exporter", client_env)
    verify_session_cleanup(server_process, out / "server.stdout.log")
    print("session-worker-cleanup=PASS", flush=True)
finally:
    server_process.terminate()
    try:
        server_process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        server_process.kill()
        server_process.wait()
    server_stdout.close()
    server_stderr.close()

summary = [
    "BATCH=M11_SHARED_RESOURCES",
    "CUDA_IPC_MEMORY=PASS",
    "CUDA_IPC_IMPORT_SURVIVES_EXPORTER_SESSION_EXIT=PASS",
    "CUDA_IPC_ABRUPT_EXPORTER_AND_IMPORTER_CLEANUP=PASS",
    "MEMORY_POOL_SHARING=PASS",
    "MEMORY_POOL_IMPORT_SURVIVES_EXPORTER_SESSION_EXIT=PASS",
    "MEMORY_POOL_ABRUPT_EXPORTER_CLEANUP=PASS",
    "MEMORY_POOL_IMPORTER_DISCONNECT_CLEANUP=PASS",
    "COREX_SAME_PROCESS_MULTICONTEXT_PROBE=PASS",
    "SESSION_WORKER_CLEANUP=PASS",
    "NATIVE_POOL_DESTROY_WITH_LIVE_POINTER=PASS",
    "IMPORTED_POOL_DESTROY_BEFORE_POINTER_FREE=PASS",
    "STALE_POOL_HANDLE=PASS",
    "RESULT=PASS",
]
(out / "00-RESULTS.txt").write_text("\n".join(summary) + "\n")
print("M11_SHARED_RESOURCES=PASS")
print(f"Evidence: {out}")
