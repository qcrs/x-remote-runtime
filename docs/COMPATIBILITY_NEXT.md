# M10 compatibility progress

Baseline: `e072311`, 2026-10-26. The [ledger](../compat/cuda-api-ledger.csv)
is authoritative; [the per-API review](../evidence/m10/compat-next-20261026/api-review.csv)
covers all 75 public partial APIs and all 84 other incomplete APIs.

Four graph kernel APIs now accept packed `extra` arguments for compiler/library
kernels with exact metadata offsets. Queries preserve the latest representation,
padding and owned storage; graph/exec updates, clone and child snapshots remain
independent. Queried Driver `cuLaunchKernel` uses the same decoder for immediate
and captured launches. Pointer relocation and CRX9 encoding are unchanged.
Controlled registration without exact offsets and packed spans above 4096 bytes
remain unsupported. These APIs remain partial.

Native CoreX graph `extra` crashes at node creation. The equivalent native
`kernelParams` path passes data and snapshot checks, so the client decodes the
packed input and sends the established pointer/value DTO. Independent CRX9
clients verify mixed scalars/pointers, compiler padding, zero arguments,
representation changes, failed updates, replay, module retirement and GPU data.
The affected graph/capture family and static/build gates pass.

The next grouped experiment resolves the four pool-sharing exclusions: native
Runtime export/import works between independent processes with POSIX descriptor
transfer, synchronized data at 4 KiB and 4 MiB, and importer-first retirement.
Export the pool handle before exporting a pointer: the Driver otherwise returns
InvalidValue. Same-process Driver pointer import returns 801, while the valid
cross-process Runtime control succeeds. Remote sharing needs concurrent sessions,
shared pool/allocation owners and descriptor-transfer lifetime. These four APIs
are now ground-truth blocked by that architecture, without a backend-unsupported
claim. The existing remote pool creation limit has the same architecture reason.

Array, 3D array, surface-capable array, mipmap and managed allocation prerequisites
still return native 801. There is one native device. External import/lifetime
lacks a valid GPU Vulkan/EGL/NvSci exporter and descriptor ownership; its four
previous exclusions are now ground-truth blocked by the missing prerequisites.
No external API was tested with a fabricated handle.

| Primary remaining limitation | APIs | Next step |
| --- | ---: | --- |
| ARCHITECTURE_EXTENSION | 65 | Extend existing session, metadata, snapshot, capture/frontier or host-worker ownership for the specific missing behavior. |
| COREX_BACKEND | 63 | Obtain a valid native prerequisite or repair the observed backend behavior. |
| HARDWARE_ENVIRONMENT | 25 | Provide a second device or a valid external exporter/SDK. |
| LOW_CURRENT_VALUE | 6 | Defer obsolete/private ABI and diagnostic-only expansion until a consumer needs it. |

The selected experiments are complete; the CSV records their outcomes separately
from the remaining limitations. Public totals are **107 implemented, 75 partial,
71 ground-truth blocked, 13 backend unsupported, zero out of scope and zero
required**. No API is upgraded to IMPLEMENTED.

All M10 evidence is in [one batch root](../evidence/m10/compat-next-20261026/).
Run `scripts/audit-compat-next.py` for the baseline/status/evidence audit. M8/M9
audits retain their historical source and status assumptions; they are not
rewritten to assert that M10 is still the M9 source snapshot. No unrelated
multithread/reconnect suite or new physical two-host qualification is claimed.
