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
