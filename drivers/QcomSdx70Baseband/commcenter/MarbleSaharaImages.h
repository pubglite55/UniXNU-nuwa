// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#if defined(CBS_CHIP_ID) && CBS_CHIP_ID == 0x001F30E1u
static const uint32_t bb_sahara_images[] = { 21u };   // Mav25 SequencerRam
#else
static const uint32_t bb_sahara_images[] = { 0x26u }; // Mav23/Mav24 xbl_cfg.elf
#endif
