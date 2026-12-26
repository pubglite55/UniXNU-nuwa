// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XiguaBasebandDataProfile.h"
// SM8550 IPA v5.5 APPS_WAN_CONS (GSI ch 1) is pipe 24 (pipe 23 is APPS_WAN_COAL_CONS).
// Embedded endpoint, interface, QMAP framing and MTU are the xigua profile.
#undef QCOM_BASEBAND_MODEM_TX_ENDPOINT
#define QCOM_BASEBAND_MODEM_TX_ENDPOINT 24u
#define QCOM_BASEBAND_WDA_READBACK 1
#include "coachz_bb_data.h"
