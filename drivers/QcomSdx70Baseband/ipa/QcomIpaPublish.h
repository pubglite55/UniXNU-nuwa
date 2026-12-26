/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "QcomIpaTables.h"

// APPS_WAN_PROD is pipe 2, the second enabled bit in the production
// bitmap. Skip the bitmap and pipe 1. Update only this pipe's pointers.
static inline unsigned marble_wan_header(unsigned i)
{
    static const uint16_t addr[4]={0x1318,0x1298,0x1418,0x1398};
    return i<4?addr[i]:0;
}
static inline int marble_wan_commands(uint64_t *arena,size_t bytes,
                                      const unsigned used[4],struct MarbleIpaImmediate cmd[5])
{
    if (!arena || !used || !cmd || bytes<0x10000 || ((uintptr_t)arena&7)) return -1;
    for (unsigned i=0;i<4;i++)
        if (used[i]>4088 || (used[i]&7) || arena[(0xc000+i*4096+used[i])/8]) return -2;
    // REGISTER_WRITE, filter cache only. HPS pipeline clear.
    const struct MarbleIpaImmediate flush={12,{(UINT64_C(16)<<32)|(0x404u<<16),16,0}};
    cmd[0]=flush;
    for (unsigned i=0;i<4;i++) {
        arena[0xb000/8+i]=used[i]?0x2000c000u+4096*i:0x10001u;
        const struct MarbleIpaImmediate copy={19,{
            ((uint64_t)marble_wan_header(i)<<32)|(8u<<16),0x2000b000u+8*i,0}};
        cmd[1+i]=copy;
    }
    return 0;
}
