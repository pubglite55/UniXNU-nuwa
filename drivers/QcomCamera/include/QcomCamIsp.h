/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamIsp.h - Freestanding MIPI CSI-2 packed RAW10 -> NV12 Bayer debayer
 * with black-level subtraction, gray-world AWB, auto-exposure gain, and 2.2 sRGB gamma.
 */
#ifndef QCOM_CAM_ISP_H
#define QCOM_CAM_ISP_H

#include "QcomCamSensor.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Required NV12 output size in bytes (0 if width/height invalid or odd) */
size_t qcom_cam_nv12_bytes(uint32_t width, uint32_t height);

/* Required YUY2 (YUYV 4:2:2 packed) output size in bytes (0 if width/height invalid or width odd) */
size_t qcom_cam_yuy2_bytes(uint32_t width, uint32_t height);

/* Extract top-8-bit sample [9:2] or full 10-bit sample [9:0] from MIPI packed RAW10 row */
uint8_t  qcom_cam_raw10_px8(const uint8_t *row, uint32_t x);
uint16_t qcom_cam_raw10_px10(const uint8_t *row, uint32_t x);

/* Pack 4 10-bit pixels into 5 MIPI RAW10 bytes (inverse helper for verification/tests) */
void qcom_cam_raw10_pack4(uint8_t out[5], uint16_t p0, uint16_t p1, uint16_t p2, uint16_t p3);

/* Debayer packed RAW10 frame into BT.601 limited-range NV12.
 * Returns 0 on success, negative on invalid arguments or insufficient stride. */
int qcom_cam_debayer_raw10_to_nv12(const uint8_t *raw, uint32_t raw_w, uint32_t raw_h,
                                   uint32_t raw_stride, QcomCamBayerFmt fmt,
                                   uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h);

/* Debayer packed RAW10 frame directly into BT.601 limited-range YUY2 (YUYV 4:2:2).
 * Returns 0 on success, negative on invalid arguments or insufficient stride. */
int qcom_cam_debayer_raw10_to_yuy2(const uint8_t *raw, uint32_t raw_w, uint32_t raw_h,
                                   uint32_t raw_stride, QcomCamBayerFmt fmt,
                                   uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h);

/* Expose 256-entry sRGB gamma LUT for verification */
const uint8_t *qcom_cam_gamma_lut(void);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_ISP_H */
