# Common Driver samples

`driver_common_api.c` is an ordinary Driver API sample rather than a protocol
probe. It exercises primary-context retain/current, host alloc/register,
pointer attributes, pitched allocation, sync/unaligned 2D copies, and
`cuGetProcAddress`. The build makes native and remote-linked executables from
the same source. `run-driver-qualification.sh` runs the sample in both modes
alongside the existing smoke, interop, scale and LLM workloads.

The sample deliberately stays within pointer-backed CoreX semantics. CUDA
arrays, graphics/EGL, peer devices and external memory are outside this
qualification.

# Extended Driver families

`driver_extended_api.c` covers PCI identity round-trip, kernel occupancy,
pointer-backed 3D copies, default-pool access, stream-ordered pool allocation,
direct Driver kernel launch, and `cuGetProcAddress` aliases. `driver_graph_api.c`
runs separately for graph kernel/memset execution and single-stream capture
replay. `scripts/run-driver-extended.sh` runs both samples against native CoreX
and through an independent client in the isolated network namespace, using
veth/TCP to reach the CRX9 server. The checked
boundary follows the Runtime ledger: 3D copies are pointer-backed; pool
attributes/access/trim and nonzero occupancy flags retain their measured
backend limits; graph/capture behavior follows the bounded Runtime families.
Evidence is in `evidence/m35/driver-extended-20261108/`.

`driver_memset_api.c` verifies linear D16/D32 and pitched D8/D16/D32 fills,
including async stream ordering and `cuGetProcAddress` lookup. It is built from
the same source for native CoreX and the remote Driver shim. The typed D16/D32
paths reuse Runtime allocation and stream identities through CRX9 opcodes
100-103. Evidence is in `evidence/m36/driver-memset-20261108/`.

`driver_legacy_launch.c` covers per-function block/shared-memory settings,
legacy parameter staging, single-grid and grid launches, async stream ordering,
invalid arguments, and proc lookup. The same source is built for Native CoreX
and the remote Driver shim; the module image is staged in the isolated client
and sent through CRX9/TCP. The M44 build passed, but neither the Native workload
nor the isolated remote workload returned, so these APIs remain
GROUND_TRUTH_BLOCKED pending successful numerical checks. Evidence is in
`evidence/m44/driver-legacy-launch-20261108/`.
