M46 compatibility closure on 2026-11-08 records the final normal-use boundary.
The supported Driver surface continues to reuse RuntimeContext, fake-VA and
AllocationID, StreamID/EventID ordering, ModuleID/KernelID, pool, graph, and
session ownership. Rare families are closed as OUT_OF_SCOPE,
BACKEND_UNSUPPORTED, or GROUND_TRUTH_BLOCKED when their CoreX prerequisite or
ownership protocol is absent; no API request is needed. The current ledger is
665 rows with 396 IMPLEMENTED, 4 PARTIAL_IMPLEMENTED, 159
GROUND_TRUTH_BLOCKED, 51 BACKEND_UNSUPPORTED, and 55 OUT_OF_SCOPE. The Driver
subset is 389 rows with 217 IMPLEMENTED, 3 PARTIAL_IMPLEMENTED, 95 blocked, 20
backend unsupported, and 54 out of scope.

The large-model operator qualification is complete at the operator and
execution-chain level: `rmsnorm`, `layernorm`, `silu`, `rope`, `softmax`,
`swiglu`, `residual`, `kv_append`, simplified `attention`, `decode_step`,
`reduce_sum`, `gemv`, and `tiled_gemm` all passed numerical checks in both
Native CoreX and isolated Client -> CRX9/TCP -> Server runs. It also covered
1,024 decode iterations, 1,000 allocation/free cycles, two streams, and two
events. The 12 ordinary Runtime workloads covering copy/layout, reduction,
streams/events, pools, graphs/capture, symbols, host interaction, 3D volume,
and mixed execution passed in M21–M23. M45 rebuilt all 12 successfully; its
execution rerun was blocked by the current CoreX context D-state condition and
does not replace the earlier passing evidence. Full production transformer
serving and performance claims remain outside this closure. Details are in
[DRIVER_COMPATIBILITY_CLOSURE](DRIVER_COMPATIBILITY_CLOSURE.md) and
`evidence/m46/closure-20261108/`.

M45 Driver test rerun and feasibility review on 2026-11-08 first rebuilt all
12 normal CUDA workloads; compilation passed for every workload. Static API,
evidence, census, compatibility, protocol, schema, and whitespace gates also
pass. A Native Driver smoke run and the isolated CRX9 trust probe both stopped
inside CoreX initialization/backend work: the Native process and then the
server were observed in uninterruptible D state, while `cnmon` showed no
running device process. The isolated client topology, veth/TCP route, tmpfs
filesystem isolation, absent `/dev`, and repository hiding all passed. No
numerical Driver result was inferred from the timeout.

The feasibility review keeps Legacy Launch as implementable after CoreX
context recovery because its shim and Runtime kernel-ABI path already exist.
Stream Semaphore remains conditional: it needs a bounded native operation probe
and a new grouped CRX9 path. Array, managed-memory dependents, and peer APIs
are blocked by measured CoreX/one-device prerequisites; IPC Event needs a new
cross-session event ownership protocol; Graphics, External, Green Context,
Link, and Logging remain outside the current scope. No API request was made and
no compatibility status was upgraded. Evidence is in
`evidence/m45/driver-test-and-feasibility-20261108/`.

M44 Driver legacy launch expansion on 2026-11-08 adds wrappers for
`cuFuncSetBlockShape`, `cuFuncSetSharedSize`, `cuParamSetSize/f/i/v`,
`cuLaunch`, `cuLaunchGrid`, and `cuLaunchGridAsync`. The parameter staging and
per-thread launch settings feed the existing Runtime kernel ABI metadata and
`cuLaunchKernel` path. The full build and static compatibility gates pass, but
the same-source Native workload did not return and the isolated CRX9/TCP client
timed out after the server accepted its session. Topology and client filesystem
isolation checks pass; no launch result or numerical behavior was observed.
All nine APIs remain GROUND_TRUTH_BLOCKED until Native and independent remote
numerical probes complete. Evidence is in
`evidence/m44/driver-legacy-launch-20261108/`.

M43 Driver stream memory operations on 2026-11-08 records an unavailable
ground-truth prerequisite for `cuStreamWaitValue32/64`,
`cuStreamWriteValue32/64`, `cuStreamBatchMemOp`, and
`cuStreamAttachMemAsync`. CoreX reports `stream_ops=1` and
`stream_ops_64=1`, but a bounded native probe stops after entering
`context-and-allocation`; `cuCtxCreate` does not return within 30 seconds, so
no operation-level semantics were observed. These six Driver rows are now
GROUND_TRUTH_BLOCKED; no remote implementation or support claim was added.
The 665-row ledger now reports 396 IMPLEMENTED, 4 PARTIAL_IMPLEMENTED,
150 GROUND_TRUTH_BLOCKED, 51 BACKEND_UNSUPPORTED, and 64 OUT_OF_SCOPE, with
zero GROUND_TRUTH_REQUIRED rows. The 389 Driver rows contain 217 IMPLEMENTED,
3 PARTIAL_IMPLEMENTED, 20 BACKEND_UNSUPPORTED, 86 GROUND_TRUTH_BLOCKED, and
63 OUT_OF_SCOPE rows.
The standalone diagnostic source remains at
`tests/driver/driver_stream_semaphore.c` and is not included in the normal
build. Evidence is in `evidence/m43/driver-stream-mem-ops-20261108/`.

M42 Driver launch closure on 2026-11-08 adds `cuLaunchKernelEx` to the packaged
Driver shim. Direct `kernelParams`, packed `extra`, and
`CU_LAUNCH_ATTRIBUTE_IGNORE` launches pass numerical checks; null configurations
and effective launch attributes retain `CUDA_ERROR_INVALID_VALUE` and
`CUDA_ERROR_NOT_SUPPORTED`. The Driver occupancy-with-flags entry is partial
for `flags=0` with no callback; callback and nonzero-flag requests return
`CUDA_ERROR_NOT_SUPPORTED`. Native CoreX and an isolated client/server over
veth, CRX9, and TCP pass. A clean full build in a temporary tree passes ABI,
export, header-census, API-contract, evidence-link, and compatibility gates.
The 665-row ledger reports 396 IMPLEMENTED, 4 PARTIAL_IMPLEMENTED, 144
GROUND_TRUTH_BLOCKED, 51 BACKEND_UNSUPPORTED, and 70 OUT_OF_SCOPE rows, with
zero GROUND_TRUTH_REQUIRED. Its 389 Driver rows contain 217 IMPLEMENTED, 3
PARTIAL_IMPLEMENTED, 20 BACKEND_UNSUPPORTED, 80 GROUND_TRUTH_BLOCKED, and 69
OUT_OF_SCOPE rows. The installed-header census covers 387/387 declarations and
every exported Driver name has `cuGetProcAddress` coverage. Evidence is in
`evidence/m42/driver-kernel-ex-20261108/`.

M41 Driver qualification on 2026-11-08 passes the grouped native and isolated
remote Driver qualification. Native coverage includes Driver smoke, same-
executable Runtime loading, 100,000 launches, the common API probe, and the LLM
workload. The remote suite passes Driver smoke, Runtime/Driver interop, 1,000
launches, common API, and the LLM workload over independent CRX9/TCP client and
server processes. The client runs in a private network namespace and tmpfs
chroot without `/dev` or repository visibility; the server retains CoreX device
access. The LLM workload now resolves and numerically checks all 13 declared
kernels, including 1,024 decode launches and 1,000 allocation/free cycles. Its
decode launches use per-launch parameter snapshots and synchronize every 16
iterations; the backend cause of the prior incorrect bulk-queued result is not
isolated. The measured native common Driver 2D-pitch-copy limitation remains.
The installed-header census covers 387/387 declarations and every exported
Driver name has `cuGetProcAddress` coverage. The 389-row Driver ledger has 217
IMPLEMENTED, 1 PARTIAL_IMPLEMENTED, 21 BACKEND_UNSUPPORTED, 80
GROUND_TRUTH_BLOCKED, and 70 OUT_OF_SCOPE rows. The full compatibility ledger
has 665 rows and zero GROUND_TRUTH_REQUIRED rows. Evidence is in
`evidence/m41/MANIFEST.txt`; full-build validation remains limited by the
environment's missing `llc` tool, so this qualification used existing build
artifacts in a temporary tree without replacing the main `build/` or `dist/`.

M40 Driver capture ABI correction on 2026-11-08 resolves a mismatch between
the one-argument declaration in `cuda.h` and CoreX's exported
`cuStreamBeginCapture_ptsz` ABI, which consumes `CUstreamCaptureMode` as its
second argument. The `nvcuda.h` declaration and native CoreX disassembly agree
on the two-argument ABI. The shim now forwards the requested mode into the
existing Runtime capture path, and a native plus isolated remote test resolves
the alias through `cuGetProcAddress`, captures a memset, and verifies graph
replay. `cuStreamBeginCapture_ptsz` is IMPLEMENTED within the Runtime's
ThreadLocal capture boundary. Evidence is in
`evidence/m40/driver-ptsz-capture-20261108/`. The current Driver ledger has 389
rows: 217 IMPLEMENTED, 1 PARTIAL_IMPLEMENTED, 21 BACKEND_UNSUPPORTED, 80
GROUND_TRUTH_BLOCKED, and 70 OUT_OF_SCOPE. All 387 installed `cuda.h`
declarations have terminal coverage, and no row remains GROUND_TRUTH_REQUIRED.

M39 Driver context and pointer completion on 2026-11-08 closes
`cuCtxAttach`/`cuCtxDetach`, `cuPointerSetAttribute` for
`CU_POINTER_ATTRIBUTE_SYNC_MEMOPS`, and `cuStreamGetCtx` with its
`cuStreamGetCtx_v2` ABI alias as IMPLEMENTED for the one-device
Runtime-backed Driver boundary. Driver-created streams retain their context
identity in the existing Runtime stream records; Runtime-created streams use
the primary-context wrapper, and the supported pointer attribute is stored in
the existing fake-VA allocation and host-allocation records. Native CoreX and
isolated client/server CRX9 probes pass the new behavior. Native retains the
measured pitched-2D backend limitation; remote pitched 2D copy passes.
The grouped Driver qualification also passes smoke, Runtime/Driver interop,
native and remote scale, and the LLM Driver workload. The Driver ledger now
has 216 IMPLEMENTED, 1 PARTIAL_IMPLEMENTED, 22 BACKEND_UNSUPPORTED,
80 GROUND_TRUTH_BLOCKED, and 70 OUT_OF_SCOPE rows across 389 declarations.
Evidence is in `evidence/m39/driver-qualification-20261108/`.

M38 Driver library and kernel query completion on 2026-11-08 adds bounded
`cuLibraryGetModule`, `cuKernelGetFunction`, `cuKernelGetLibrary`,
`cuKernelGetName`, and `cuKernelGetParamInfo` behavior through the existing
RuntimeContext ModuleID/KernelID registries and module metadata. Returned
opaque handles are validated by using them through their corresponding APIs;
pointer equality across library/module/kernel/function handle types is not
required. Native and isolated remote probes pass library/module/kernel/function
lookup, name and packed-parameter queries, out-of-range success without output
mutation, and proc lookup. CoreX 4.4 returns 801 for the tested kernel attribute,
attribute setter, and cache setter operations, and the remote shim preserves
those BACKEND_UNSUPPORTED results.
The Driver ledger remains 389 rows: 211 IMPLEMENTED, 1 PARTIAL_IMPLEMENTED,
22 BACKEND_UNSUPPORTED, 80 GROUND_TRUTH_BLOCKED, and 75 OUT_OF_SCOPE, with no
GROUND_TRUTH_REQUIRED rows. Driver Library has 14 rows: 5 IMPLEMENTED and 9
BACKEND_UNSUPPORTED. The installed-header census covers 387/387 declarations
and every exported Driver name has `cuGetProcAddress` coverage. Native and
isolated remote Driver extended, Graph/Capture, memset, and kernel-query probes
pass over independent CRX9/TCP processes; the client is isolated without `/dev`
or repository visibility, and cleanup is recorded. The twelve Runtime
workloads were not rerun for this narrow query batch; their latest grouped
qualification remains in M37. Remaining capability limits and the final run
evidence are recorded in `evidence/m38/MANIFEST.txt`.

M37 Driver and Runtime qualification on 2026-11-08 revalidates the complete
current Driver ledger and existing Runtime surface with independent processes.
Native and isolated remote Driver smoke, Runtime/Driver interop, common API,
16-stream/64-event scale, and the LLM module workload pass. The module declares
13 kernel entry points; the Driver workload resolves 11 and
launches six distinct kernel types, including 1,024 decode launches, plus 1,000
allocation/free cycles. `layernorm` and `silu` are declared but not resolved by
this workload; the legacy `kernels=12` stdout marker is not a coverage count.
The native scale run covers 100,000 launches; the remote scale run covers 1,000
launches. All twelve Runtime workloads and the
Driver 3D-copy, Graph/Capture, and memory-set probes pass over CRX9/TCP.
The client runs in a private network namespace and tmpfs chroot without `/dev`
or repository visibility; the server is separate, keeps CoreX device access,
and runs on the veth-connected server endpoint. Cleanup confirms both
processes, veth, and client namespace were removed.
Driver continues to reuse Runtime device information, fake-VA/AllocationID,
StreamID/EventID ordering, ModuleID/KernelID loading and launches, pool/graph
registries, and shutdown ownership. No new ownership subsystem is introduced.
Current ledger totals remain 206 IMPLEMENTED, 1 PARTIAL_IMPLEMENTED, 19
BACKEND_UNSUPPORTED, 80 GROUND_TRUTH_BLOCKED, and 83 OUT_OF_SCOPE across 389
Driver rows; the installed-header census covers 387/387 declarations and the
full ledger has zero GROUND_TRUTH_REQUIRED rows. The measured native common
Driver 2D-pitch-copy limitation remains visible. Arrays and other object APIs
without valid CoreX prerequisites, distinct-device peer and IPC-event paths,
managed-range calls, and separately scoped graphics, external interop, virtual
memory, and legacy APIs remain classified by the ledger. Evidence and exact
per-family counts are in `evidence/m37/MANIFEST.txt` and
`compat/family-plan.json`; failed timeout attempts are retained alongside the
passing attempt.

M36 Driver memory-set completion on 2026-11-08 groups 18 ledger entries under
`Driver Memory Set`; all are IMPLEMENTED, including the existing D8 entries and
the new D16/D32 linear and D8/D16/D32 2D synchronous/asynchronous symbols and
ABI aliases. D16/D32 use typed CRX9 opcodes 100-103 and retain the Runtime
AllocationID, fake-VA and StreamID owners. The same probe passes against native
CoreX and an independent client/server over isolated client netns, veth and TCP.
The same batch adds Driver device UUID and legacy `CUdevprop` queries through the
shared Runtime device-info DTO; native and remote UUIDs match. The Driver managed
allocation entry explicitly returns the measured CoreX `CUDA_ERROR_NOT_SUPPORTED`.
Managed-range APIs, IPC-event sharing and distinct-device P2P attributes are
classified GROUND_TRUTH_BLOCKED because their prerequisites or remote ownership
path are unavailable.
The installed-header census remains 387/387 declarations, with no exported
Driver symbol missing `cuGetProcAddress` coverage. The Driver ledger has 389
entries including two ABI alias rows; current Driver status totals are 206
IMPLEMENTED, 1 PARTIAL_IMPLEMENTED, 19 BACKEND_UNSUPPORTED, 80
GROUND_TRUTH_BLOCKED and 83 OUT_OF_SCOPE. All twelve existing Runtime workloads
also pass through isolated client/server CRX9/TCP processes. Evidence is in
`evidence/m36/driver-memset-20261108/`.

M35 Driver API expansion on 2026-11-08 adds PCI lookup, occupancy, pointer-backed
3D copies, memory-pool and stream-ordered allocation calls, Graph operations,
and stream capture to the client Driver shim. The wrappers reuse the Runtime
device, allocation, pool, graph, stream, and capture owners. Native probes and
independent remote probes over an isolated client namespace/veth/TCP path pass
PCI/occupancy/3D/pool-async checks, a direct Driver kernel, Graph kernel/memset
execution, and single-stream capture replay.
`cuGetProcAddress` now resolves the M35 names and ABI aliases, including the
one-argument legacy `cuStreamBeginCapture_ptsz` entry. Existing Runtime limits
remain in force: arrays and Win32 pool handles are excluded; measured pool
attribute/access/trim and nonzero occupancy-flag limits are recorded as
BACKEND_UNSUPPORTED; Driver graph-memory reads use the Runtime's partial
accounting subset, with 2 MiB counter granularity and documented retention
until trim. Graph/Capture stays within the bounded Runtime model.
The installed `cuda.h` census closes all 387 declarations: 187 IMPLEMENTED,
1 PARTIAL_IMPLEMENTED, 18 BACKEND_UNSUPPORTED, 73 GROUND_TRUTH_BLOCKED, and
108 OUT_OF_SCOPE, with no GROUND_TRUTH_REQUIRED rows. All twelve Runtime
workloads pass via independent client/server CRX9 TCP processes. Driver
qualification also passes native and remote smoke, Driver/Runtime interop,
native 100,000-launch and remote 1,000-launch scale checks, and the LLM Driver
workload. The native common-Driver probe retains its measured 2D-pitch-copy
backend limitation. The batch manifest and evidence links are in
`evidence/m35/MANIFEST.txt`.

M34 common Driver expansion on 2026-11-08 adds Primary Context retain/release,
context limit/cache/shared-memory/priority queries, host alloc/register/free and
flags, pointer attributes/ranges, pitched allocation, pointer-backed 2D sync and
async copies, module load/load-fatbin/path, function attributes, and
`cuGetProcAddress`. A normal common Driver sample passes Native CoreX and Remote
for primary context, pinned/register memory, pointer identity, pitch/range and
proc lookup; Remote 2D copy passes, while the native MR-V100 probe exposes a
measured pitched-2D backend limitation. The same RuntimeContext AllocationID/
fake VA, StreamID/EventID and ModuleID/KernelID ownership remains in use. Five additional terminal Driver
ledger rows record these families; array/graphics/peer/external APIs remain
outside scope.

M33 Driver Shim and foreign-workload qualification on 2026-11-08 adds a real
client `libcuda.so.1`/`libcuda.so` loader surface. Device/context, memory,
stream/event, image module/function/global lookup, and ordinary `cuLaunchKernel`
calls reuse RuntimeContext fake VA, AllocationID, StreamID, EventID, ModuleID,
KernelID, generation and teardown ownership; the shim has no native CoreX
Driver or GPU dependency. Native and remote Driver smoke use the same source
and cubin; the same dynamically linked Driver executable now runs against both
standard `CUDA` native symbols and the remote shim. A dedicated interop program proves `cudaMalloc ->
cuLaunchKernel -> cudaMemcpy` and `cuMemAlloc -> Runtime copy`. The LLM Driver
module contains RMSNorm, LayerNorm, RoPE, Softmax, SiLU, SwiGLU, residual,
reduction, GEMV, tiled GEMM, KV append, attention and decode kernels; its
independent TCP run passes two streams/two events, pointer offsets, 1024
decode-like launches and 1000 allocation/free cycles. The foreign matrix keeps
ten Cricket/ordinary CUDA-style sources with five first-failure classifications
visible. Evidence is in `evidence/m33/driver-shim-20261108/`.
The existing twelve Runtime workloads were rebuilt and passed again through the
isolated client namespace/TCP runner; text evidence is in
`evidence/m33/runtime-workloads-20261108/`.
Scale reference passes natively at 16 streams, 64 events, 1000 allocation/free
cycles and 100000 launches; the remote synchronous RPC scale probe passes the
same object counts and 1000 launches. A remote 100000-launch throughput run is
left as an explicit transport-boundary qualification rather than hidden.

M32 final scoped compatibility closure on 2026-11-07 reduces PARTIAL_IMPLEMENTED from 76 to zero for AArch64/CoreX 4.4.0/MR-V100/single-device CRX9 Remote Runtime. Former bounded Graph/Capture, remote Host/callback, symbol, endpoint-minted Pool/IPC, and Driver identity rows are IMPLEMENTED with boundaries; measured CoreX-native limits are BACKEND_UNSUPPORTED; prerequisite/private-scope rows are BLOCKED or OUT_OF_SCOPE. Focused Graph, Host/Symbol, Pool/IPC, three-mode loading, and all-twelve-workload regressions pass. Evidence is in `evidence/m32/final-closure-20261107/`.

M32 compatibility closure decision on 2026-11-07 resolves all former PARTIAL_IMPLEMENTED rows under the declared scope. Graph/Capture bounded and Remote host semantics, Host staging/callbacks, registered non-managed symbols, endpoint-minted Pool/IPC, and Driver identity paths are IMPLEMENTED with explicit boundaries; CoreX-native 801/unobservable/incorrect positive paths are BACKEND_UNSUPPORTED. Generated closure views now report 179 IMPLEMENTED, 0 PARTIAL_IMPLEMENTED, 64 GROUND_TRUTH_BLOCKED, 32 BACKEND_UNSUPPORTED, and 1 OUT_OF_SCOPE.

M31 validator follow-up on 2026-11-07 propagates the explicit OUT_OF_SCOPE terminal class through API contract and coverage gates. Schema reproducibility, API contracts, evidence links, compatibility summary, and independent two-window runtime checks all pass. Evidence is in `evidence/m31/out-of-scope-validator-20261107/`.

M30 scope closure on 2026-11-07 classifies private compiler ABI row `__cudaRegisterVar` as OUT_OF_SCOPE rather than retaining a misleading PARTIAL status. Public non-managed symbol workloads remain covered; build contract checks and independent two-window regression pass. Evidence is in `evidence/m30/private-abi-scope-20261107/`.

M29 closure-harness hardening on 2026-11-07 fixes standalone `--phase remote` execution: the harness now generates missing native function expectations and error-enum tables instead of depending on a prior phase output directory. A clean standalone remote phase passes function, expansion, control-alias, and protocol checks over independent CRX9 processes; evidence is in `evidence/m29/remote-closure-harness-20261107/`.

M28 compatibility closure regression on 2026-11-07 passes grouped required, core, remote, and legacy phases. Remote family, function, expansion, control-alias, and protocol checks pass over independent CRX9 processes; native probes provide expected-value ground truth. Evidence is in `evidence/m28/compatibility-closure-20261107/`.

M27 three-mode transparent loading qualification on 2026-11-07 runs the exact same `device_identity_app` executable against an independent server in explicit-link, drop-in `LD_LIBRARY_PATH`, and `LD_PRELOAD` modes. The executable hash, numerical result, and lifecycle shutdown pass in all three modes; evidence is in `evidence/m27/three-modes-same-executable-20261107/`.

M26 closure-artifact hardening on 2026-11-07 formalizes `scripts/generate-compat-summary.py` and adds `compat/partial-closure.json`. Every retained PARTIAL row now has generated family, measured boundary, completion rule, execution policy, and unblocking condition; build validation rejects missing or stale entries. The post-build independent two-window regression passes; evidence is in `evidence/m26/partial-closure-20261107/`.

M25 partial-semantics revalidation on 2026-11-07 passes latest-build native prerequisites and independent CRX9 Driver-entry, context-flag, library/fatbin, remaining-core, and protocol checks. The 77 remaining PARTIAL rows retain explicit measured backend or bounded semantic limits; no unsupported full-semantics claim is added. Evidence is in `evidence/m25/partial-semantics-20261107/`.

M24 SDK release qualification on 2026-11-07 builds and installs a fresh prefix, packages it, compiles an external CUDA-style consumer through pkg-config, and runs that consumer against an independent CRX9 server. Relocated SDK metadata, dependency checks, numerical output, and lifecycle shutdown all pass; evidence is in `evidence/m24/sdk-release-20261107/`.

M23 all-workload qualification on 2026-11-07 runs `run-remote-correctness.py --workloads all` as one release gate. The isolated client namespace, route, invalid-bind handling, and all twelve ordinary CUDA-style workloads pass over independent CRX9/TCP server/client processes. Evidence is in `evidence/m23/workloads-all-20261107/`.

M22 workload completion on 2026-11-07 runs the two remaining workload sources, `symbol_pipeline` and `volume_transform`, through the same isolated client/server path. Both compile and pass remote numerical/lifecycle checks, so all twelve sources under `tests/workloads/` now have current qualification evidence in M21 and M22.

M21 real-workload qualification on 2026-11-07 compiles and runs ten ordinary CUDA-style workloads through the isolated client namespace and independent CRX9 server: capture pipeline, explicit graph, graph memory, host interaction, mixed iterations, numerical pipeline, pitched image, pool pipeline, shared reduction, and stream pipeline all pass. Topology, invalid-bind, numerical, and lifecycle checks pass; evidence is in `evidence/m21/workloads-20261107/`.

M20 Graph/Capture revalidation on 2026-11-07 passes the latest-build grouped native expansion, child, memory, runtime, and remaining probes plus independent CRX9 public graph, expansion, graph-memory, host, control, protocol, lifecycle, and session-isolation integrations. Evidence is in `evidence/m20/graphs-20261107/`; bounded Graph/Capture limits remain explicitly recorded in the ledger.

M19 failure/reconnect revalidation on 2026-11-07 passes idle and live-object server termination, protocol mismatch handling, failed-generation invalidation, no-blind-replay behavior, lazy reconnect, and a fresh numerical roundtrip. Evidence is in `evidence/m19/failure-reconnect-20261107/`.

M18 shared-resource revalidation on 2026-11-07 reruns the latest-build independent-process IPC memory and POSIX-FD pool sharing suite. Normal and abrupt-exporter cases, native two-context probes, data/lifetime checks, and worker/session cleanup all pass. Text-only evidence is in `evidence/m18/shared-resources-20261107/`.

M17 scoped closure on 2026-11-07 upgrades `cudaMemPoolGetAccess` to IMPLEMENTED for the one-device boundary. Owning-device ReadWrite access is covered by native and independent remote pool evidence; peer-device locations remain outside scope. Build and two-window CRX9 regression pass; evidence is in `evidence/m17/pool-access-20261107/`.

M16 scoped closure on 2026-11-07 upgrades `cudaSetValidDevices` to IMPLEMENTED for the declared one-device boundary. Empty/default and `[0]` lists select logical device zero, while invalid ordinals and oversized lists retain measured native/remote errors; multi-device behavior remains excluded. Build and independent two-window regression pass; evidence is in `evidence/m16/valid-devices-20261107/`.

M15 scoped closure on 2026-11-07 upgrades `cudaConfigureCall` to IMPLEMENTED: the compiler-generated TLS configuration and launch path is complete for the installed CoreX Runtime surface, while obsolete absent `cudaSetupArgument`/`cudaLaunch` symbols remain outside scope. Build and independent two-window numerical regression pass; evidence is in `evidence/m15/configure-call-20261107/`.

M14 compatibility closure artifacts on 2026-11-07 add generated `compat/summary.json` and `compat/family-plan.json`, with `scripts/verify-compat-summary.py` enforcing ledger totals, terminal statuses, and per-family PARTIAL counts during every build. The generated views currently report 122 IMPLEMENTED, 76 PARTIAL_IMPLEMENTED, 64 GROUND_TRUTH_BLOCKED, 13 BACKEND_UNSUPPORTED, 1 OUT_OF_SCOPE, and zero GROUND_TRUTH_REQUIRED. A post-build independent two-window regression passes on CRX9/TCP; evidence is in `evidence/m14/compat-summary-20261107/`.

M13 dynamic drop-in qualification on 2026-11-07 adds packaged `libcudart.so` and `libcudart.so.12` aliases in both build and install outputs. A client linked with `-lcudart` runs through the independent server on CRX9/TCP, reports numerical success, and shuts down with resource cleanup. The aliases preserve the existing CoreX SONAME and therefore validate dynamic search/link replacement; static cudart binaries remain outside the interception surface. Evidence is in `evidence/m13/dropin-20261107/`.

M12 schema/codegen follow-up on 2026-11-07 adds `schema/corex_api_annotations.json`, a reviewed semantic layer for every generated request/response field. The generator now fails closed on missing or malformed direction, nullability, role, size/length, ownership, routing, or async-completion annotations and emits the validated metadata with the DTO codecs. Schema reproducibility, build gates, and an independent two-window explicit/`LD_PRELOAD` regression pass; text evidence is in `evidence/m12/schema-annotations-20261107/`.

M12 validation on 2026-11-07 reruns the target two-window simulation with an independent `runtime_server` on CRX9/TCP port 50077 and the same client executable. Explicit linking and `LD_PRELOAD` both pass device, property, memory, and numerical checks; failure/reconnect, brokered IPC/pool sharing, abrupt exporter exit, and importer cleanup also pass. Text-only evidence is in `evidence/m12/two-window-20261107/`. The M12 snapshot contained 119 IMPLEMENTED and 80 PARTIAL_IMPLEMENTED rows; later scoped closure entries record the current totals. The 80 partial rows retain explicit measured boundaries; M11 converted three IPC rows to IMPLEMENTED and four pool/IPC rows to PARTIAL while adding broker ownership evidence.

# Project state

M11 compatibility work on 2026-10-27 implements remote CUDA IPC memory export,
open, and close over CRX9 opcodes 93-95, and adds partial POSIX-FD memory-pool
sharing through the worker broker. Separate clients verify data across normal
and abrupt exporter exits, repeated IPC opens, stale handles, and importer
disconnect cleanup. Pool probes also verify imported mappings after pool-handle
destruction, both pool destruction orders, and worker context cleanup. The
broker retains the owner worker/context while imported resources hold references.
CoreX's native same-process probe passes two contexts, pool import/access, and
independent allocations, but pointer import into the second context returns 801;
the cross-process pool and pointer import succeeds with data checks. IPC event
APIs remain ground-truth blocked because remote event-handle RPC and broker
lifecycle are not implemented. Arbitrary external pool handles and cross-device
pool access remain outside this slice. The M11 snapshot was 110 implemented and 79 partial; the current totals are recorded in the M12 entry above. Build and ABI/export checks, generated protocol/schema/registry
checks, API contracts, evidence links, scope, and backend-seam checks pass. The
M11 worker server also passes baseline, lifecycle, session-isolation, multithread,
and failure/reconnect regressions. See `evidence/m11/ipc-memory-20261027/`,
`evidence/m11/shared-resources-20261027/`,
`evidence/m11/regressions-20261027/`, and the authoritative API ledger.

M10 compatibility progress on 2026-10-26 adds metadata-backed packed kernel
arguments to four graph APIs and queried Driver launches, including capture
replay. All 159 incomplete public APIs have an individual remaining-limit review.
Native pool sharing now passes a real two-process data/lifetime control; remote
sharing remains blocked by concurrent-session and descriptor ownership. Array
and managed prerequisites still return 801; external exporters remain absent.
The eight prior exclusions are reclassified as ground-truth blocked. Current
totals are **107 implemented, 75 partial, 71 ground-truth blocked, 13 backend
unsupported, zero out of scope and zero required**, with no IMPLEMENTED upgrades.
Independent localhost TCP/CRX9 clients, affected graph/capture regression and
build/static gates pass. See [COMPATIBILITY_NEXT](COMPATIBILITY_NEXT.md) and
`evidence/m10/compat-next-20261026/` for the changes, per-API decisions and evidence.

M9 partial semantics completion starts from clean baseline
`352a3f8360eb824a7a30639dac815caf6dff2e20` on 2026-10-13. All 75 baseline public
partial APIs have an individual reason classification. Five practical gaps are
completed: broader Runtime-backed Driver entry queries and non-stream PTDS flags,
library fatbin/data/file inputs and preserved-binary hints, native enumeration
output validation, and context-flag protection for graph/exec/transfer owners.
RC-009 through RC-011 record the three actual Runtime/lifetime defects.
Remaining full-API boundaries prevent any truthful whole-row upgrade: totals
remain 107 implemented, 75 partial, 63 blocked, 13 backend unsupported and eight
out of scope. See [PARTIAL_SEMANTICS_COMPLETION](PARTIAL_SEMANTICS_COMPLETION.md)
and `evidence/m9/partial-semantics-20261013/` for the audit and targeted native,
independent public CRX9, static and affected-workload validation.

CUDA Runtime compatibility closure is complete from clean baseline
`1f9502b05d12f46df21c95cd0aac78a88dd871e1` on 2026-10-13. The 35 previously required
public APIs now have terminal classifications; all 77 baseline partial APIs have
an individual review. Public totals are 107 implemented, 75 partial, 63 blocked,
13 backend unsupported and eight explicitly out of scope. Practical changes add
the single-device self-peer query, full installed error names/descriptions,
unaligned host registration with shared-page lock ownership, and native function
cache/dynamic-shared-memory queries. The remaining carveout query is unsupported.
See [API_COMPATIBILITY_CLOSURE](API_COMPATIBILITY_CLOSURE.md) and
`evidence/m8/compatibility-closure-20261013/` for the final baseline audit.
RC-008 records the corrected error-description defect. Build/static gates,
targeted independent public remote clients and the two affected real workloads
pass; unchanged historical suites were not repeated.

Engineering prototype release hardening is complete from clean baseline
`97907fe70a09fed21f1a8d28d52cb92acdb8fd0c` on 2026-10-13. API coverage and Runtime
semantics are unchanged. The release entrypoint is [README](../README.md);
readiness, qualification results and limitations are in
[RELEASE_READINESS](RELEASE_READINESS.md).

Current boundary: aarch64 client -> CRX9/TCP -> aarch64 server -> CoreX 4.4 /
MR-V100. The canonical remote correctness qualification and all twelve real
applications passed again, alongside installed/relocated SDK and external consumer
validation. Qualification is same-host
namespace/veth emulation using the accepted rootless server namespace variant
(RC-003), with independent clients/server and real GPU work. No physical two-host,
cross-ISA, performance or production-readiness claim is made.

Major capabilities and resource ownership are summarized in
[ARCHITECTURE](ARCHITECTURE.md). Per-API support remains solely authoritative in
[the compatibility ledger](../compat/cuda-api-ledger.csv). Detailed Graph bounds
remain in [GRAPH_CAPTURE_MODEL](GRAPH_CAPTURE_MODEL.md); qualification scopes are
[REMOTE_CORRECTNESS_MATRIX](REMOTE_CORRECTNESS_MATRIX.md) and
[REAL_WORKLOAD_COMPATIBILITY](REAL_WORKLOAD_COMPATIBILITY.md). Issues RC-001 through
RC-011 remain recorded in [REMOTE_CORRECTNESS_ISSUES](REMOTE_CORRECTNESS_ISSUES.md).

Release evidence: `evidence/m7/release-hardening-20261013/`.
Earlier milestones and their evidence are preserved in [HISTORY](HISTORY.md).
