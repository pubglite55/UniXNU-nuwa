/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* GPU-pool punch list. Ends are exclusive. The first row is the stock mpss
 * window; the next five are FDT#2 (vendor_boot) regions the pool used to hand
 * out: low-meta, MPSS DTB, IPA fw, IPA GSI, and cdsp_region (RMTFS share).
 * Together they are ~32.6 MiB, not the 8 GiB window at 0x8c0004000. */
#ifndef NUWA_MODEM_RESERVED_H
#define NUWA_MODEM_RESERVED_H
#define NUWA_GPU_POOL_RESERVED_INIT \
    {0x8a800000ull, 0x9b000000ull}, \
    {0x81480000ull, 0x81485000ull}, \
    {0x9b000000ull, 0x9b080000ull}, \
    {0x9b080000ull, 0x9b090000ull}, \
    {0x9b090000ull, 0x9b09a000ull}, \
    {0x9c900000ull, 0x9e900000ull}, \
    {0xd4d00000ull, 0xd8000000ull}, \
    {0xd8000000ull, 0xe3940000ull}, \
    {0xe6720000ull, 0xf3800000ull}, \
    {0xf3800000ull, 0xfc800000ull}, \
    {0xfc800000ull, 0xff800000ull}, \
    {0xff800000ull, 0xffe00000ull},
#define NUWA_MODEM_FDT_RESERVED_BYTES \
    (0x5000ull + 0x80000ull + 0x10000ull + 0xa000ull + 0x2000000ull)
#endif
