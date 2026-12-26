/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "NuwaBasebandGate.h"

static uint32_t g_chip;
static int g_set;

void nuwa_baseband_install_chip_id(int present, uint32_t value)
{
    g_chip = nuwa_baseband_resolve_chip_id(present, value);
    g_set = 1;
}

uint32_t nuwa_baseband_active_chip_id(void)
{
    return g_set ? g_chip : QCOM_SDX70_DEFAULT_CHIP_ID;
}
