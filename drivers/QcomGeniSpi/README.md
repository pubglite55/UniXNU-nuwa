# QcomGeniSpi (ported)

Ported from the pinned `UniXNU/QcomGeniSpi` component revision
`eac47baefe6a5d2368a70351e6ad1b6361bedbe2` (`GeniSpi.c`, `GeniSpi.h`,
`Test/geni-spi.c`, `LICENSE` copied unchanged).

The files are the BSD-2-Clause-Patent GENI serial-engine SPI FIFO/DMA master
used by the nuwa IR blaster board driver (`package/NuwaIrProbe.cpp`):

- `package/NuwaIrProbe.cpp` supplies the SM8550 board facts (SE `0x884000`,
  QUPv3_2 wrapper `0x8c0000`, GCC wrap2 clocks, TLMM GPIO60-63, DFS clock level
  from 19.2 MHz) and calls `geni_spi_init()`, `geni_spi_setup()`,
  `geni_spi_set_clock()` and `geni_spi_transfer()` in polled FIFO mode.
- `Test/geni-spi.c` is the upstream host register-model test; run it with
  `python3 scripts/check-geni-spi-host.py`.
- `package/tests/nuwa_ir_host.c` drives a small FIFO TX model through the same
  `GeniSpi.c` code path to verify the NEC/raw/burst encoder byte stream.

No files other than this README were modified from the pinned component.
