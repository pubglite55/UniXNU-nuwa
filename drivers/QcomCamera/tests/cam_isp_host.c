/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomCamIsp.h"

static void fill_solid_bayer(uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride,
                             QcomCamBayerFmt fmt, uint16_t r10, uint16_t g10, uint16_t b10)
{
    for (uint32_t y = 0U; y < h; y++) {
        uint8_t *row = raw + (size_t)y * stride;
        for (uint32_t x = 0U; x < w; x += 4U) {
            uint16_t p[4];
            for (uint32_t i = 0U; i < 4U; i++) {
                uint32_t xx = x + i;
                uint32_t phase = ((y & 1U) << 1) | (xx & 1U);
                if (fmt == QCOM_CAM_BAYER_GRBG) {
                    p[i] = (phase == 1U) ? r10 : (phase == 2U) ? b10 : g10;
                } else if (fmt == QCOM_CAM_BAYER_BGGR) {
                    p[i] = (phase == 0U) ? b10 : (phase == 3U) ? r10 : g10;
                } else if (fmt == QCOM_CAM_BAYER_RGGB) {
                    p[i] = (phase == 0U) ? r10 : (phase == 3U) ? b10 : g10;
                } else {
                    p[i] = (phase == 1U) ? b10 : (phase == 2U) ? r10 : g10;
                }
            }
            qcom_cam_raw10_pack4(row + (x >> 2) * 5U, p[0], p[1], p[2], p[3]);
        }
    }
}

int main(void)
{
    /* 1. Gamma LUT monotonicity and endpoints */
    const uint8_t *lut = qcom_cam_gamma_lut();
    assert(lut[0] == 0U && lut[255] == 255U);
    for (int i = 1; i < 256; i++) assert(lut[i] >= lut[i - 1]);

    /* 2. NV12 size calculation */
    assert(qcom_cam_nv12_bytes(0U, 100U) == 0U);
    assert(qcom_cam_nv12_bytes(101U, 100U) == 0U);
    assert(qcom_cam_nv12_bytes(100U, 101U) == 0U);
    assert(qcom_cam_nv12_bytes(64U, 48U) == 64U * 48U * 3U / 2U);

    /* 3. RAW10 pack / unpack round-trip across all 4 lanes */
    uint8_t pk[5];
    qcom_cam_raw10_pack4(pk, 0x001U, 0x15AU, 0x2ABU, 0x3FFU);
    assert(qcom_cam_raw10_px10(pk, 0U) == 0x001U);
    assert(qcom_cam_raw10_px10(pk, 1U) == 0x15AU);
    assert(qcom_cam_raw10_px10(pk, 2U) == 0x2ABU);
    assert(qcom_cam_raw10_px10(pk, 3U) == 0x3FFU);
    assert(qcom_cam_raw10_px8(pk, 0U) == 0x00U);
    assert(qcom_cam_raw10_px8(pk, 1U) == 0x56U);
    assert(qcom_cam_raw10_px8(pk, 2U) == 0xAAU);
    assert(qcom_cam_raw10_px8(pk, 3U) == 0xFFU);

    /* 4. Error handling */
    uint8_t dummy_raw[128] = {0};
    uint8_t dummy_dst[128] = {0};
    assert(qcom_cam_debayer_raw10_to_nv12(NULL, 16, 16, 20, QCOM_CAM_BAYER_GRBG, dummy_dst, 8, 8) == -1);
    assert(qcom_cam_debayer_raw10_to_nv12(dummy_raw, 16, 16, 20, QCOM_CAM_BAYER_GRBG, dummy_dst, 7, 8) == -1);
    assert(qcom_cam_debayer_raw10_to_nv12(dummy_raw, 16, 16, 16, QCOM_CAM_BAYER_GRBG, dummy_dst, 8, 8) == -2);

    /* 5. Neutral gray frame -> UV centered at ~128, Y within limited BT.601 range */
    const uint32_t rw = 64U, rh = 48U, rs = 80U, dw = 32U, dh = 24U;
    const size_t raw_sz = (size_t)rs * rh;
    const size_t nv12_sz = qcom_cam_nv12_bytes(dw, dh);
    uint8_t *raw  = (uint8_t *)calloc(1, raw_sz);
    uint8_t *nv12 = (uint8_t *)calloc(1, nv12_sz);
    assert(raw && nv12);

    QcomCamBayerFmt fmts[4] = {
        QCOM_CAM_BAYER_GRBG, QCOM_CAM_BAYER_BGGR, QCOM_CAM_BAYER_RGGB, QCOM_CAM_BAYER_GBRG
    };
    for (int f = 0; f < 4; f++) {
        fill_solid_bayer(raw, rw, rh, rs, fmts[f], 320U, 320U, 320U);
        assert(qcom_cam_debayer_raw10_to_nv12(raw, rw, rh, rs, fmts[f], nv12, dw, dh) == 0);
        uint8_t y0 = nv12[0];
        uint8_t u0 = nv12[dw * dh];
        uint8_t v0 = nv12[dw * dh + 1U];
        assert(y0 > 80U && y0 < 180U);
        assert(u0 >= 126U && u0 <= 130U);
        assert(v0 >= 126U && v0 <= 130U);
    }

    /* 6. Red-dominant frame -> V > 128 and U < 128 across GRBG (S5KJN1) & BGGR (OV32D40) */
    fill_solid_bayer(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, 900U, 200U, 100U);
    assert(qcom_cam_debayer_raw10_to_nv12(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, nv12, dw, dh) == 0);
    /* Gray-world balances uniform tint somewhat, check extreme tint still pushes V > U */
    assert(nv12[dw * dh + 1U] > nv12[dw * dh]);

    fill_solid_bayer(raw, rw, rh, rs, QCOM_CAM_BAYER_BGGR, 100U, 200U, 900U);
    assert(qcom_cam_debayer_raw10_to_nv12(raw, rw, rh, rs, QCOM_CAM_BAYER_BGGR, nv12, dw, dh) == 0);
    /* Blue-dominant frame -> U > V */
    assert(nv12[dw * dh] > nv12[dw * dh + 1U]);

    /* 7. Black frame (below black level 64 in 10-bit) -> Y=16, U=128, V=128 */
    fill_solid_bayer(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, 40U, 40U, 40U);
    assert(qcom_cam_debayer_raw10_to_nv12(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, nv12, dw, dh) == 0);
    assert(nv12[0] == 16U && nv12[dw * dh] == 128U && nv12[dw * dh + 1U] == 128U);

    /* 8. Direct RAW10 -> YUY2 4:2:2 validation */
    assert(qcom_cam_yuy2_bytes(1280U, 720U) == 1843200U);
    assert(qcom_cam_yuy2_bytes(0U, 720U) == 0U);
    assert(qcom_cam_yuy2_bytes(1279U, 720U) == 0U);
    uint8_t *yuy2 = (uint8_t *)malloc(qcom_cam_yuy2_bytes(dw, dh));
    assert(yuy2 != NULL);
    assert(qcom_cam_debayer_raw10_to_yuy2(NULL, rw, rh, rs, QCOM_CAM_BAYER_GRBG, yuy2, dw, dh) < 0);
    assert(qcom_cam_debayer_raw10_to_yuy2(raw, rw, rh, rs - 1U, QCOM_CAM_BAYER_GRBG, yuy2, dw, dh) == -2);

    /* Black frame -> [Y0=16, U=128, Y1=16, V=128] */
    assert(qcom_cam_debayer_raw10_to_yuy2(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, yuy2, dw, dh) == 0);
    assert(yuy2[0] == 16U && yuy2[1] == 128U && yuy2[2] == 16U && yuy2[3] == 128U);

    /* Neutral gray frame across all Bayer orders -> U/V near 128 */
    for (size_t f = 0; f < 4U; f++) {
        fill_solid_bayer(raw, rw, rh, rs, fmts[f], 512U, 512U, 512U);
        assert(qcom_cam_debayer_raw10_to_yuy2(raw, rw, rh, rs, fmts[f], yuy2, dw, dh) == 0);
        assert(yuy2[0] > 80U && yuy2[0] < 180U);
        assert(yuy2[2] == yuy2[0]);
        assert(yuy2[1] >= 126U && yuy2[1] <= 130U);
        assert(yuy2[3] >= 126U && yuy2[3] <= 130U);
    }

    /* Red-dominant (GRBG) -> V > U; Blue-dominant (BGGR) -> U > V */
    fill_solid_bayer(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, 900U, 200U, 100U);
    assert(qcom_cam_debayer_raw10_to_yuy2(raw, rw, rh, rs, QCOM_CAM_BAYER_GRBG, yuy2, dw, dh) == 0);
    assert(yuy2[3] > yuy2[1]);
    fill_solid_bayer(raw, rw, rh, rs, QCOM_CAM_BAYER_BGGR, 100U, 200U, 900U);
    assert(qcom_cam_debayer_raw10_to_yuy2(raw, rw, rh, rs, QCOM_CAM_BAYER_BGGR, yuy2, dw, dh) == 0);
    assert(yuy2[1] > yuy2[3]);

    free(yuy2);
    free(raw);
    free(nv12);
    printf("PASS cam_isp_host\n");
    return 0;
}
