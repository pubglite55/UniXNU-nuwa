#pragma once
#include <stdint.h>
#include <stddef.h>

// SM8550 IPA v5.5 non-APQ (verified against torvalds/linux ipa_data-v5.5.c and
// SM8550 dataipa ipa_utils.c [IPA_5_5] support_flt=true pipes & ipa_5_5_mem_part).
// The mapped AP arena begins at 0x20000000:
//   0x8000..0x8fff for commands, 0x9000 for zeroes, 0xa000 for table images.
struct MarbleIpaImmediate { uint32_t opcode; uint64_t data[3]; };
static inline int marble_ipa_tables(uint64_t *arena, size_t bytes, struct MarbleIpaImmediate *cmd)
{
    if (!arena || !cmd || bytes<0xb000 || ((uintptr_t)arena&7)) return -1;
    for (unsigned i=0x9000/8;i<0xb000/8;++i) arena[i]=0;
    // Local empty rule at SRAM offset 0x1000, 8-byte units, local flag.
    const uint64_t empty=((UINT64_C(0x1000)/8)<<7)|1;
    uint64_t *routes=arena+0xa000/8, *filters=arena+0xa100/8;
    for (unsigned i=0;i<19;++i) routes[i]=empty;
    // Production filter-capable pipes 1,2,5,6,7,10,12,15. No global bit on v5.
    filters[0]=0x94e6;
    for (unsigned i=1;i<=8;++i) filters[i]=empty;
    const uint64_t zero=0x20009000;
    const struct MarbleIpaImmediate init[]={
        {9,{zero,(UINT64_C(0x1708)<<12)|0x420,0}},
        {19,{(UINT64_C(0x1b40)<<32)|(0xd20u<<16),zero,0}},
        {19,{(UINT64_C(0x3898)<<32)|(0xd48u<<16),zero,0}}
    };
    for (unsigned i=0;i<3;++i) cmd[i]=init[i];
    const uint16_t local[][2]={{0x1488,0x1528},{0x15c8,0x1668},{0x1288,0x1308},{0x1388,0x1408}};
    for (unsigned i=0;i<4;++i) {
        const uint64_t size=i<2 ? 19*8 : 9*8;
        const uint64_t addr=i<2 ? 0x2000a000 : 0x2000a100;
        const uint64_t fields=size|((uint64_t)local[i][0]<<12)|(size<<28)|((uint64_t)local[i][1]<<40);
        const struct MarbleIpaImmediate item={(i<2 ? 7u : 1u)+i,{addr,fields,addr}};
        cmd[3+i]=item;
    }
    return 0;
}

// The NOP occupies slot zero. Initial seven table commands occupy slots 1..7.
// Subsequent WAN filter publications advance monotonically across the 256-entry
// CMD_TX ring (wrapping ring index mod 256 and 32B payload slot mod 128 in 0x8000..0x8fff).
static inline int marble_ipa_table_tre(uint32_t *arena, size_t bytes, unsigned slot,
                                       const struct MarbleIpaImmediate *cmd)
{
    if (!arena || !cmd || bytes<0xb000 || slot<1 ||
        (slot>7 && (bytes<0x10000 || (cmd->opcode!=12u && cmd->opcode!=19u))))
        return -1;
    const unsigned ring_idx=slot&255u;
    const unsigned payload=0x8000u+32u*(slot&127u);
    for (unsigned i=0;i<3;++i) {
        arena[payload/4+2*i]=(uint32_t)cmd->data[i];
        arena[payload/4+2*i+1]=(uint32_t)(cmd->data[i]>>32);
    }
    arena[4*ring_idx]=0x20000000u+payload;
    arena[4*ring_idx+1]=0;
    arena[4*ring_idx+2]=cmd->opcode;
    arena[4*ring_idx+3]=0x30600;
    return 0;
}
