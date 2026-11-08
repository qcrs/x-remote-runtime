# Foreign workload matrix

The CSV records programs selected from Cricket and ordinary CUDA-style sources.
The first three rows are built from the same source into a native CoreX Driver
twin and a Remote `libcuda.so.1` executable by
`scripts/run-driver-qualification.sh`.  The remaining rows preserve their
original source and record the first observed boundary instead of changing the
program to make it pass.  `NOT_BUILT` is a visible result, not a pass claim;
the classification says what must be solved before that source can enter the
same native-to-remote run.

Remote runs use independent TCP processes.  Module images are read by the
client and uploaded through CRX9; the server never opens a client pathname.
