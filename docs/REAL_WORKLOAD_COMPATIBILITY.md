# Real-workload compatibility

Current release commands and rerun evidence: [RELEASE_READINESS](RELEASE_READINESS.md).

Baseline: `2e8528ffc29452c8783934d837e572b58095732e` (clean).
Result: **FULL PASS**, twelve applications, qualified at implementation
`e225f3f311875b06016ea5ab0278eb36ef10696d`; evidence: `evidence/m6/real-workloads-20261013/`.

A real workload here is a compiled application with public CUDA/CoreX headers,
ordinary Runtime calls and compiler-generated device registration. All twelve
applications in [tests/workloads](../tests/workloads/README.md) contain normal
`<<<>>>` launch syntax or compiler-generated kernel stubs used by Graph APIs.
They contain no Driver, controlled-module, internal protocol or fabricated ID calls.
Existing integration tests do not count as workloads.

The installed aarch64 CoreX 4.4 `clang++ -x ivcore --cuda-path=/usr/local/corex-4.4.0`
compiles each `.cu` object, using the installed GCC C++ headers. `g++` links that
object with only the public `dist/lib/libcorex_remote_cudart.so.1` SDK library.
The dedicated build runner logs exact commands, ELF architecture, dynamic
dependencies, resolved libraries and undefined compiler hooks/launch symbols.
Numerical application loader diagnostics record actual binding of hooks,
configuration, launch and memory entry points to the remote library.

The existing remote correctness runner's `--workloads all` mode invokes only
these applications over isolated client `198.18.0.2` → veth/TCP → independent
server `198.18.0.1:50991` → real CoreX Driver → MR-V100. It reuses setup/cleanup
and the accepted rootless server namespace environment from RC-003. Client and
server are aarch64 with compatible host ABI and unchanged GPU device access.
This is same-host remote emulation; no physical two-host, cross-ISA or performance
claim is made.

| Application | What the numerical/order check proves | Status |
| --- | --- | --- |
| numerical_pipeline | 4096-element two-kernel affine/combine, copied pointer/scalar arguments; 4*x+5 | PASS |
| shared_reduction | 32 blocks, dynamic shared memory and barriers, second reduction; exact host sum | PASS |
| pitched_image | 53x29 image, two kernels and D2D intermediate, non-image padding untouched | PASS |
| volume_transform | 23x11x7 voxels plus row padding; pitched/sliced 3D async copies and 3D launch | PASS |
| stream_pipeline | six producer/consumer rounds, two nonblocking streams, events; deferred D2H and exact output | PASS |
| pool_pipeline | six custom/default pool alloc/use/free phases with cross-stream ordering and pending D2H | PASS |
| explicit_graph | fill/kernel/copy/event DAG; five launches with exec scalar parameter updates | PASS |
| capture_pipeline | ThreadLocal fill/two-kernel/device-copy capture; five replays on changing input | PASS |
| symbol_pipeline | naturally registered global/constant values, offset async writes, kernel reads, global readback | PASS |
| host_interaction | kernel/D2H/client function before subsequent GPU work; graph host sink and client process effects | PASS |
| graph_memory | native allocation/fill/in-place kernel/copy/free DAG; four launches after source graph destruction, stale reservation after exec destruction | PASS |
| mixed_iterations | twelve resource-creation rounds, two streams/events, custom pool, symbols, two-kernel capture twice per round; all 4096 values | PASS |

Known model bounds remain those in the API ledger and
[Graph model](GRAPH_CAPTURE_MODEL.md): device-only Graph copies; single-stream
ThreadLocal capture; process-serialized client host functions/one Graph host
sink; bounded graph identities; pointer-backed 2D/3D, staging instead of client
GPU DMA, device-zero pools, bounded native graph memory ownership. Workloads
exercise these supported semantics without claiming general CUDA source
compatibility. No controlled-module substitute is used for compiler registration.

## Driver and foreign workloads

The Driver qualification is separate from the twelve Runtime workloads. It
builds a native CoreX Driver twin and a Remote `libcuda.so.1` executable from
the same Driver source, then runs both against the same client-owned cubin. The
remote run uses an independent TCP `runtime_server`; the client image is
uploaded through `OP_UPLOAD_MODULE` and the server log contains no client path.
The resulting executable uses the standard `CUDA` libcuda symbol version and
loads unchanged with native CoreX `libcuda.so.1` or the remote shim.

`tests/foreign-workloads/compatibility.csv` records ten selected programs from
Cricket and ordinary CUDA-style sources. Five pass native and remote now:
Driver smoke, Runtime/Driver interop, the LLM module pipeline, the external
consumer, and the stream pipeline. The other five remain visible with their first failure classification (legacy compiler
ABI, missing high-frequency API, host printf/callback, loader interposition,
module/DSO path, or an unbuilt external source); none is relabeled PASS by
changing its business code.

The LLM Driver workload uploads one module containing RMSNorm, LayerNorm, RoPE,
Softmax, SiLU, SwiGLU, residual, reduction, GEMV, tiled GEMM, KV append,
attention and decode kernels. It exercises H2D, multiple kernels, an event
dependency across two streams, D2H, pointer offsets, multiple device pointers,
and a 1024-iteration decode-like loop. It also performs 1000 allocation/free
cycles and ends with an empty ServerSession cleanup. Evidence is in
`evidence/m33/driver-shim-20261108/`.

The scale probe passes 16 streams, 64 events and 1000 allocation/free cycles in
both native and remote modes; native reaches 100000 Driver launches and the
remote synchronous RPC path is qualified at 1000 launches. A 100000-launch
remote run remains a transport-throughput qualification item, rather than a
correctness claim hidden by a local shortcut.

The common Driver sample passes primary context, host registration, pointer
attributes/range, pitched allocation, proc lookup and Remote 2D copies. The
native CoreX MR-V100 sample exposes a pitched-2D copy limitation; it is recorded
as `COREX_BACKEND_LIMIT` and does not affect the Remote pointer-backed path.

Findings continue in [RC issue ledger](REMOTE_CORRECTNESS_ISSUES.md): RC-005 macro
shadowing and RC-006 expected last-error handling are workload infrastructure
bugs, not evidence of Runtime implementation failures. RC-007 fixes a final audit
miscount that included binding metadata among applications; named-result checks pass. Original failure logs are
retained alongside their regression runs. The [final audit](../evidence/m6/real-workloads-20261013/GOAL_AUDIT.md) maps
all completion requirements to committed source hashes, build/provenance,
application runs and static gates. All twelve sessions finished empty and reset
successfully. No new Runtime implementation defect was observed in this suite;
that is a scoped qualification result, not a claim that arbitrary applications work.
