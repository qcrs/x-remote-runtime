# M10 validation result

Baseline: `e072311`. Final code is identified by `VALIDATED_SOURCES.sha256`;
the worktree includes preexisting user documentation edits, which are excluded
from that manifest. No commit or physical two-host claim is made.

- Build, ABI/export checks, protocol golden, schema/codegen, handler registry,
  backend seam, API contracts and evidence links pass.
- Independent client -> localhost TCP/CRX9 -> runtime_server -> CoreX tests pass
  for packed graph add/get/set, executable setters/update, clone/child snapshots,
  padding, both parameter representations, malformed/bounded inputs and stale
  module rejection. GPU results are 6, 10, 18 and 22.
- Compiler metadata padding, zero arguments, queried Driver packed launch and
  capture replay pass (data checks 37, 49 and 61). The library family passes
  both ordinary and packed queried launches, including retirement rejection.
- Existing explicit graph, capture, child, memory, host/control and malformed
  protocol family regression passes. Historical reconnect/multithread suites
  are not rerun because their shared subsystems are unchanged.
- Native graph `extra` is an expected SIGSEGV (-11) after successful context,
  module and graph setup. Its explicitly logged call boundary is required by
  the runner/audit; arbitrary native failure is not accepted. The equivalent
  native kernelParams control verifies snapshots and data. Remote support
  decodes the public packed layout on the client and uses that established path.
- Native pool pointer export returns InvalidValue before the pool handle is
  exported, then succeeds. Same-process Driver pointer import returns 801.
  Independent native Runtime exporter/importer processes instead pass POSIX-FD
  pool/allocation sharing, data 0x5a at 4 KiB and 4 MiB, and importer-first free.
  This is backend ground truth only; no Remote pool-sharing support is claimed.
- Valid array/3D/surface/mipmap and managed allocation prerequisites remain 801.
  There is one native GPU and no installed Vulkan/EGL/NvSci exporter stack.

`api-review.csv` covers all 159 incomplete public APIs, including all 75 partial
rows. The eight former exclusions become ground-truth blocked. Public totals:
107 implemented, 75 partial, 71 ground-truth blocked and 13 backend unsupported.
No IMPLEMENTED upgrade is claimed. `FINAL_AUDIT.json` records the final audit.
