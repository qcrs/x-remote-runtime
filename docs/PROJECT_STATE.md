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
