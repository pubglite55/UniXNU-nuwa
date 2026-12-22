/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamBoard.c - Runtime board selection for the SM8550 QcomCamera core.
 */
#include "QcomCamBoard.h"

static QcomCamBoardId gQcomCamBoard = QCOM_CAM_BOARD_DEFAULT_ID;

QcomCamBoardId qcom_cam_board_current(void)
{
    return gQcomCamBoard;
}

int qcom_cam_board_select(QcomCamBoardId id)
{
    if ((unsigned)id >= (unsigned)QCOM_CAM_BOARD_COUNT) return -1;
    gQcomCamBoard = id;
    return 0;
}

int qcom_cam_board_is(QcomCamBoardId id)
{
    return gQcomCamBoard == id;
}

const char *qcom_cam_board_name(void)
{
    return (gQcomCamBoard == QCOM_CAM_BOARD_NUWA) ? "nuwa" : "sheng";
}

uint32_t qcom_cam_board_mclk_hz(void)
{
    /* nuwa DTBO: clock-rates = <19200000> on MCLK1..MCLK4 (BI_TCXO).
     * sheng: upstream QcomCamera uses 24 MHz from Rivian EVO PLL2. */
    return (gQcomCamBoard == QCOM_CAM_BOARD_NUWA) ? 19200000U : 24000000U;
}

uint32_t qcom_cam_board_active_streams(void)
{
    /* nuwa: 0=Wide IMX989 (0x0703), 1=Front OV32C (0x0514),
     *       2=Tele S5KJN1 (0x0713), 3=Ultra S5KJN1 (0x0772).
     * sheng: 0=Rear S5KJN1, 1=Front OV32D40 (depth is probe-only). */
    return (gQcomCamBoard == QCOM_CAM_BOARD_NUWA) ? 4U : 2U;
}
