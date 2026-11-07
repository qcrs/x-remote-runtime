The exact same dist/bin/device_identity_app executable (hash recorded) runs in
three dynamic modes against an independent server: explicit remote library,
installed drop-in library selected by LD_LIBRARY_PATH, and LD_PRELOAD. All
three report numerical and lifecycle success. Static cudart remains outside
this dynamic replacement test.
