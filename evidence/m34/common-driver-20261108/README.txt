M34 common Driver sample evidence.

Native and Remote use the same driver_common_api.c source. Primary context,
host alloc/register, pointer attributes/range, pitched allocation and proc
lookup pass in both modes. Pointer-backed 2D copy passes Remote; native CoreX
MR-V100 reports the measured pitched-2D backend limitation and the sample
records COREX_BACKEND_LIMIT rather than hiding the mismatch.
M34 final Driver qualification evidence captured from /tmp/m34-final-driver.
