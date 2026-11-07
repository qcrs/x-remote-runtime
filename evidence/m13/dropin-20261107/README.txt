The client executable is linked with -lcudart against the packaged dynamic alias
and runs through an independent runtime_server on CRX9/TCP port 50079. The
shared object keeps its CoreX SONAME, so this validates the drop-in search/link
surface while preserving the existing ABI identity. Static cudart binaries are
outside the interception scope.
