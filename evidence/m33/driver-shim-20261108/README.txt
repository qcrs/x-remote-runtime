M33 Driver Shim qualification evidence.

Native and remote driver smoke use the same driver_smoke.c source and cubin.
Remote runs use an independent runtime_server process over CRX9/TCP. The
interop workload exercises cudaMalloc -> cuLaunchKernel -> cudaMemcpy and
cuMemAlloc -> Runtime cudaMemcpy. The LLM workload uploads one client-owned
13-kernel image, uses two streams/two events, 1024 decode-like launches and
1000 allocation/free cycles. No binary or build tree is stored here.
