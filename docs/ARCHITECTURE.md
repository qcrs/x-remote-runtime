# Current architecture

Deployment boundary: aarch64 client -> CRX9/TCP -> aarch64 server -> CoreX 4.4 /
MR-V100, with compatible host ABI. The wire format does not provide cross-ISA
compiler ABI translation.

```text
application + compiler-generated CUDA ABI
  -> public libcorex_remote_cudart.so.1
  -> one process-owned RuntimeContext
  -> CRX9/V3 socket requests and responses
  -> server listener and shared-resource broker
  -> one worker process per connection
  -> worker-owned ServerSession and CoreX context
  -> corex_backend (statically linked Driver seam)
  -> CoreX Driver / MR-V100
```

The packaged Driver replacement adds a sibling loader path:

```text
Driver application -> libcuda.so.1 (client shim)
                  -> libcorex_remote_cudart.so.1 -> same RuntimeContext/CRX9
                  -> ServerSession -> corex_backend -> CoreX Driver
```

`libcuda.so.1` has no native `libcuda` or GPU-device dependency. Context
handles are client TLS tokens for the one remote session; stream/event handles
are views of the existing Runtime objects, device pointers are the same fake
VA ranges, and module/function handles point at the existing ModuleID/KernelID
records. `cuModuleLoadData*` uploads normalized image bytes, so the server does
not read client files. `cuModuleUnload` retires module-owned globals and
invalidates functions through the existing ownership barrier. `cuCtxDestroy`
uses the Runtime reset boundary and invalidates stale identities in that
session.

## Execution boundary

[src/corex_remote_cuda.c](../src/corex_remote_cuda.c) exports Runtime calls and
compiler registration hooks. Fatbinary extraction in
[src/corex_fatbin_runtime.c](../src/corex_fatbin_runtime.c) supplies a loadable
CoreX image; registration and [metadata](../src/corex_metadata.c) associate host
function symbols with remote kernels and `DEVICE_PTR`/`BY_VALUE` argument layouts.
Launch serialization copies scalar arguments and resolves fake pointers into
AllocationID plus offset. Native handles and host addresses are never sent as
usable remote pointers. Global/constant compiler symbols use module-owned
allocation aliases.

Public library loading normalizes compiled ELF and observed single-image CoreX
fatbin inputs through the existing extractor and retains an owned metadata image.
BinaryIsPreserved is an optional copy hint; client addresses remain local. Native
CUlibrary multi-kernel unload hangs, so libraries retain the measured CUmodule
seam and session lifetime. Runtime Driver-entry queries expose 26 local adapters
for memory, streams, events and ordinary registered-kernel launch. Their opaque
identities use the same registries and CRX9 requests. Non-stream query flags are
independent of the default-stream convention; stream-sensitive PTDS variants
and native-handle interoperability remain outside this slice. The foreign
matrix and measured LLM composition live in
[tests/foreign-workloads](../tests/foreign-workloads/README.md).
The common Driver extension also maps primary-context retain/release, host
pin/register, pointer/range attributes, pitched and pointer-backed 2D copies,
function attributes, context limits/cache queries, module fatbin/path loading,
and `cuGetProcAddress` to the existing Runtime host/metadata seams.

[RuntimeContext](../include/internal/corex_runtime_context.h) owns one socket,
request sequence, negotiated capabilities, client registries and lifecycle.
Its coarse mutex serializes Runtime/RPC state. Last-error, device selection and
compiler launch configuration have thread-local state. The callback condition
gates subsequent Runtime entrypoints until the client worker finishes a queued
host function, which runs outside the mutex; this serializes unrelated streams.

[CRX9](../include/internal/corex_protocol.h) uses fixed-width network-order fields,
explicit IDs, bounded payloads and HELLO version/capability negotiation.
[Schema/codegen](API_SCHEMA_CODEGEN.md) supplies repetitive DTOs/codecs and
registry plumbing; ownership, bounds policy, ordering and state machines remain
handwritten. The registry dispatches into
[ServerSession handlers](../server/runtime_server.c), which validate requests and
resolve IDs before calling the [CoreX backend](../server/corex_backend.c).
The seam owns direct Driver calls; the client DSO has no native Driver/Runtime
link dependency. The listener accepts up to `MAX_WORKERS` concurrent connections
and forks one worker process for each. Every worker owns one CoreX context and
one `ServerSession`; the session's allocations, streams, events, modules, pools,
transfers, graphs and client generations remain isolated. Workers use private
Unix `SOCK_SEQPACKET` channels to ask the listener to transfer descriptors and
maintain shared-resource references. The listener does not merge session
registries.

This process boundary follows measured CoreX 4.4 behavior. The native same-
process two-context probe passes context creation, pool import/access and
independent allocations in each context, but `cuMemPoolImportPointer` in the
second context returns 801. The corresponding cross-process pool and pointer
import passes with data checks. Separate worker processes therefore match the
sharing mode CoreX supports. See the native probe output in
`evidence/m11/shared-resources-20261027/`.

The listener tracks each exported resource's owner worker and imported-reference
count. When an exporter connection ends, its worker marks exports as closing and
waits for importers to close or disconnect before destroying its context. Abrupt
importer loss is detected through the worker channel; the listener drops that
worker's outstanding references. POSIX pool descriptors move between workers
with `SCM_RIGHTS`; clients receive an endpoint-minted token in a local descriptor,
not a native server descriptor. Ordinary IPC mapping identity still uses
generation-tagged fake VA, and pool pointers use session-local AllocationIDs.
CoreX allows an imported pool handle to be destroyed while an imported pointer
remains usable and freeable, so pool identity and mapping lifetime retire
independently.

The listener and broker remain a single event loop, and worker capacity is
bounded. Shared ownership is implemented only for explicit IPC-memory and
memory-pool handle paths; other session resources remain private.

## Identity and lifetime

| Identity | Client representation | Server owner and retirement |
| --- | --- | --- |
| AllocationID | generation-tagged fake VA range with size/layout and offsets | session allocation table owns device storage; module globals and Graph reservations carry parent ownership |
| StreamID | monotonic token, flags/priority, transfer sequence and causal frontier; ID 0 is legacy default stream | session owns native stream; destroy synchronizes/retires related work |
| EventID | generation-tagged token and recorded frontier | session owns native event; record/wait propagates dependencies |
| ModuleID / KernelID | compiler or controlled/library registration tokens and ABI metadata | module owns native code/global storage; kernels refer to module; unload drains work and invalidates kernels/aliases |
| PoolID | generation-tagged default/current/custom token | native device-zero pool; destruction invalidates pool token while measured native semantics allow live allocations to survive |
| Shared resource handle | bounded IPC bytes or endpoint-minted POSIX-FD token | listener broker owns native descriptor/handle identity and per-worker references; exporter worker waits for imports before context teardown |
| GraphID / NodeID / GraphExecID | generation-tagged monotonic graph tokens and parameter/resource snapshots | session owns native DAG/node/exec records; executable snapshots survive source graph destruction but do not retain ordinary resource owners |
| TransferID | hidden transfer record with host destination, generation and frontier | session owns staging and completion event independently of allocation retirement |
| Driver context | TLS token with session generation and flags | aliases the Runtime session; destroy/reset invalidates all session identities |
| Driver module/function | opaque client view of ModuleID/KernelID and metadata ABI | same module/kernel table and ownership barrier as Runtime/library paths |

Fake VA comes from a reserved client arena and is never device-dereferenced on
the client. Address ranges and token storage are not reused across reset/session
failure; live registry records must also match the active generation. Server IDs
are monotonically allocated within a session and may restart in the next session;
client generation ownership prevents stale tokens from resolving to a new object.
Client page-locked staging records are process-owned and survive remote reset.
Unaligned registrations track byte ranges in that same host registry. Disjoint
ranges can share an OS page; unregister unlocks only pages with no remaining
registered owner, after retiring pending host transfers.

H2D submission copies host data into server staging. D2H bytes become visible at
client synchronization/query/frontier retirement boundaries, not simply when a
server submission returns. Stream/event/legacy-default-stream frontiers preserve
causal ordering across these hidden transfers. Transport failure invalidates
pending D2H without writing old results into host memory. Reset drains work and
closes the session; EOF also triggers server cleanup. Worker cleanup first closes
imported mappings and releases their broker references, then marks owned exports
as closing and waits for importing workers. It subsequently retires graphs/execs,
stream work, transfer staging, events/streams, allocations, modules/kernels and
custom pools before destroying that worker's context. Default pool settings are
restored for session isolation.

Native Graphs and bounded capture reuse these registries, launch serializers and
frontiers. Graph allocation reservations, executable ownership, child graphs and
client host tails have additional rules in [GRAPH_CAPTURE_MODEL](GRAPH_CAPTURE_MODEL.md);
that document remains the detailed authority rather than duplicating them here.

## Document roles

[README](../README.md) owns the operational entrypoint;
[RELEASE_READINESS](RELEASE_READINESS.md) owns the release result and evidence map;
[PROJECT_STATE](PROJECT_STATE.md) owns current development status.
[The ledger](../compat/cuda-api-ledger.csv) owns per-API support and limits.
The Graph model, memory layout and other capability docs own detailed semantics;
remote correctness and real workload docs define qualification scope;
[the issue register](REMOTE_CORRECTNESS_ISSUES.md) owns RC findings.
[HISTORY](HISTORY.md), `docs/gate8/` and prior evidence preserve development history.
