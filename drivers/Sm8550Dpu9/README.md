# SM8550 DPU 9.0 kit (nuwa 1440x3200 adaptation)

Pure C++17 headers ported from `UniXNU-sm8550-common` commit `507be68`
(`kits/Sm8550Platform/dpu/`), which is newer than the `2dc650c` feed pin used by
this device tree and therefore not available to the build yet:

- `dpu/Sm8550Dpu9Catalog.h`
- `dpu/Sm8550Dpu9Planes.h`
- `dpu/Sm8550Dpu9Color.h`
- `dpu/Sm8550Dpu9Sync.h`
- `Sm8550Dpu9Nuwa.h` (nuwa 1440x3200 2-LM topology, 1242x2760 exact-aspect candidate,
  P3/D65/gamma DisplayAttributes scaffolding, PQ disabled)

These headers are host-tested by `scripts/check-nuwa-dpu9-host.py`; they are not
compiled into the kernel archive yet, so they add no `__PRELINK_TEXT` bytes.

The active incremental geometry fix lives in GopFramebuffer patch
`patches/gopframebuffer/0016-nuwa-dpu9-aspect-fit-geometry.patch`
(`NativeDpuGeometry.h` + `NativeLegacyDisplay.cpp`): aspect-preserving cover crop
removes the 1284x2778 -> 1440x3200 +2.71% anisotropic stretch, and odd-width
canvases split exactly across both VIG pipes without dropping the right column.

Patch `0019-nuwa-dual-vig-scaler-continuity.patch` closes the two-VIG centre seam:
both pipes share one scanout-wide QSEED phase step, the right pipe starts at the
fractional seam phase instead of 0, and each pipe fetches at most one bounded
adjacent source column for bilinear taps. `test_nuwa_dpu9_geometry.cpp` covers
1125x2436, 1284x2778, 1242x2760, native 1440x3200, odd-width, cropped and
out-of-bounds geometries; `check-gop-adreno-backport.py` runs it on the patched
tree when a host C++ compiler is present.

Device-only gaps: full `ShengDpu9Backend` multi-layer/UBWC/8-bit/10-bit/FP16 scanout
needs `NativeDpuBackend.h` and Gop backend hooks (batch7 0014/0015) plus device
validation; HDR/EDR/PQ remains disabled (`SupportsPQEOTF=false`).
