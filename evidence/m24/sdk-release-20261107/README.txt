The SDK is built, installed into a fresh prefix, packaged, consumed through
pkg-config by an external CUDA-style consumer, and run against an independent
runtime_server over CRX9/TCP. The consumer has no libcudart/libcuda dependency
and passes numerical and lifecycle checks.
