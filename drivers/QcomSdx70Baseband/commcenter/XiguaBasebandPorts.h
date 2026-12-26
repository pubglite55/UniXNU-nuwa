/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_PORTS_H
#define XIGUA_BASEBAND_PORTS_H
/* Reserve the same bounded range at the QRTR and QMUX boundaries. The
 * original firmware routes at 0x4000..0x4003 remain outside this range. */
#define XIGUA_BB_QMUX_PORT_BASE 0x4100u
#define XIGUA_BB_QMUX_WIDE_CLIENTS 128u
#define XIGUA_BB_QRTR_LIFETIME_PORTS 256u
#endif
