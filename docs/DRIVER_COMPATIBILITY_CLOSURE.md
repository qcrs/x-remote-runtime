# Driver compatibility closure

This snapshot keeps the supported surface focused on normal CUDA Runtime and
Driver use over one CoreX device. The Driver shim shares RuntimeContext,
fake-VA AllocationID records, StreamID/EventID frontiers, ModuleID/KernelID
registries, pool ownership, graph ownership, and the existing CRX9 session.
The client does not load the native CoreX Driver or access a device node; module
images are staged in the isolated client and sent over CRX9/TCP.

The current ledger has 665 rows: 396 IMPLEMENTED, 4 PARTIAL_IMPLEMENTED, 159
GROUND_TRUTH_BLOCKED, 51 BACKEND_UNSUPPORTED, and 55 OUT_OF_SCOPE. The Driver
subset has 389 rows: 217 IMPLEMENTED, 3 PARTIAL_IMPLEMENTED, 95
GROUND_TRUTH_BLOCKED, 20 BACKEND_UNSUPPORTED, and 54 OUT_OF_SCOPE.

The retained supported families cover device/context identity, pointer-backed
memory and copies, host memory, streams and events, modules/functions, direct
kernel launch, occupancy's measured subset, memory pools and async allocation,
graphs and bounded capture, typed memory set, PCI identity, library/module
queries, IPC memory, and Driver/Runtime interoperation. Existing CoreX limits
remain explicit in the ledger; unsupported calls return the measured CUDA
error instead of being emulated as success.

The following families are intentionally closed without further API expansion:

| Family | Closure reason |
| --- | --- |
| Array and texture/surface dependents | CoreX array allocation returns `CUDA_ERROR_NOT_SUPPORTED`; no valid object exists to test dependent calls. |
| Managed memory dependents | `cuMemAllocManaged` is backend unsupported, so advice, prefetch, range, and attach semantics have no valid allocation. |
| Peer/multi-device | The target environment exposes one device and has no distinct-device peer path. |
| IPC events | Requires a new cross-session event export/open owner and frontier protocol; IPC memory does not provide that semantic. |
| Stream semaphore | Requires a bounded native operation probe and a new grouped CRX9 path; current context initialization is blocked. |
| Graphics, external interop, green context, link, logging | Outside the current normal-use target and have no required exporter/object ownership path. |
| Rare library attributes, pool attributes/access, graph upload, occupancy flags | CoreX 4.4 measured `CUDA_ERROR_NOT_SUPPORTED`; the Driver wrapper preserves that result. |

## Large-model operator coverage

The Driver LLM workload is an operator-level and execution-chain qualification,
not a claim of a complete production model. It loads and numerically checks:

`rmsnorm`, `layernorm`, `silu`, `rope`, `softmax`, `swiglu`, `residual`,
`kv_append`, simplified `attention`, `decode_step`, `reduce_sum`, `gemv`, and
`tiled_gemm`.

The workload also verifies two-stream/event ordering, 1,024 repeated decode
launches with per-launch parameter snapshots, and 1,000 allocation/free cycles.
M41 recorded `LLM_DRIVER_WORKLOAD=PASS kernels=13 numeric_checks=13` for both
Native CoreX and an independent isolated Client -> CRX9/TCP -> Server path.
The ordinary Runtime workload set adds numerical pipeline, reduction, pitched
image, 3D volume, stream pipeline, pool pipeline, explicit graph, capture,
symbol/global, host interaction, graph memory, and mixed-iteration coverage;
M21–M23 recorded all 12 as passing.

The latest M45 rerun rebuilt all 12 workloads and passed their compile/link and
ABI checks. Execution was not reclassified during M45 because CoreX context
initialization entered an uninterruptible D state; the earlier M21–M23 and M41
execution evidence remains the authoritative passing result.

This closure does not claim full transformer-model serving, production-scale
tensor shapes, performance, multi-GPU, or physical two-host support.
