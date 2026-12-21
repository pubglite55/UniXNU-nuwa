/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamBoard.h - SM8550 camera board profiles (nuwa primary, sheng reference).
 *
 * The freestanding QcomCamera core was originally written for Xiaomi Pad 6S
 * Pro (sheng).  This header selects the active board profile at runtime so
 * the same driver supports Xiaomi 13 Pro (nuwa) while keeping the sheng
 * profile available for upstream regression tests and fallback builds.
 *
 * Default build profile: QCOM_CAM_BOARD_NUWA.
 */
#ifndef QCOM_CAM_BOARD_H
#define QCOM_CAM_BOARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QcomCamBoardId {
    QCOM_CAM_BOARD_NUWA  = 0, /* Xiaomi 13 Pro (nuwa, SM8550) */
    QCOM_CAM_BOARD_SHENG = 1, /* Xiaomi Pad 6S Pro (sheng, SM8550) */
    QCOM_CAM_BOARD_COUNT = 2
} QcomCamBoardId;

#ifndef QCOM_CAM_BOARD_DEFAULT_ID
#define QCOM_CAM_BOARD_DEFAULT_ID QCOM_CAM_BOARD_NUWA
#endif

QcomCamBoardId qcom_cam_board_current(void);
int            qcom_cam_board_select(QcomCamBoardId id);
int            qcom_cam_board_is(QcomCamBoardId id);
const char    *qcom_cam_board_name(void);
uint32_t       qcom_cam_board_mclk_hz(void);
uint32_t       qcom_cam_board_active_streams(void);

/* ---- nuwa TLMM GPIO map (from LineageOS nuwa-sm8550-camera-sensor.dtsi / DTBO) ---- */
#define NUWA_CAM_GPIO_MCLK1        101U /* Rear Ultra S5KJN1 MCLK1 (func 1 cam_mclk) */
#define NUWA_CAM_GPIO_MCLK2        102U /* Rear Wide IMX989 MCLK2 (func 1 cam_mclk) */
#define NUWA_CAM_GPIO_MCLK3        103U /* Rear Tele S5KJN1 MCLK3 (func 1 cam_mclk) */
#define NUWA_CAM_GPIO_MCLK4        104U /* Front OV32C MCLK4 (func 1 cam_aon_mclk4, egpio) */
#define NUWA_CAM_GPIO_RST_ULTRA    117U /* Rear Ultra S5KJN1 RESET_N (active low) */
#define NUWA_CAM_GPIO_RST_WIDE     118U /* Rear Wide IMX989 RESET_N (active low) */
#define NUWA_CAM_GPIO_RST_TELE     119U /* Rear Tele S5KJN1 RESET_N (active low) */
#define NUWA_CAM_GPIO_RST_FRONT    120U /* Front OV32C RESET_N (active low, AON) */
#define NUWA_CAM_GPIO_AVDD_WIDE1   69U  /* camera_wide_avdd1_ldo 2.9 V (active high) */
#define NUWA_CAM_GPIO_AVDD_WIDE2   66U  /* camera_wide_avdd2_ldo 1.8 V (active high) */
#define NUWA_CAM_GPIO_VAF_WIDE     6U   /* camera_wide_ois_vaf_ldo 5.0 V (active high) */
#define NUWA_CAM_GPIO_AVDD_TELE    57U  /* camera_tele_avdd_ldo 2.8 V (active high) */
#define NUWA_CAM_GPIO_AVDD_ULTRA   91U  /* camera_ultra_avdd_ldo 2.8 V (active high) */
#define NUWA_CAM_GPIO_CCI0_0_SDA   110U /* CCI0 master 0 SDA (func 1 cci_i2c_sda) */
#define NUWA_CAM_GPIO_CCI0_0_SCL   111U /* CCI0 master 0 SCL (func 1 cci_i2c_scl) */
#define NUWA_CAM_GPIO_CCI0_1_SDA   112U /* CCI0 master 1 SDA (func 1 cci_i2c_sda) */
#define NUWA_CAM_GPIO_CCI0_1_SCL   113U /* CCI0 master 1 SCL (func 1 cci_i2c_scl) */
#define NUWA_CAM_GPIO_CCI1_0_SDA   114U /* CCI1 master 0 SDA (func 1 cci_i2c_sda) */
#define NUWA_CAM_GPIO_CCI1_0_SCL   115U /* CCI1 master 0 SCL (func 1 cci_i2c_scl) */
#define NUWA_CAM_GPIO_CCI1_1_SDA   208U /* CCI1 master 1 AON SDA (func 1 aon_cci, egpio) */
#define NUWA_CAM_GPIO_CCI1_1_SCL   209U /* CCI1 master 1 AON SCL (func 1 aon_cci, egpio) */

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_BOARD_H */
