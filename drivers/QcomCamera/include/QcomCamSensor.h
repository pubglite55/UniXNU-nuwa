/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamSensor.h - Image sensor descriptors and control helpers (nuwa + sheng).
 *
 * sheng reference (Xiaomi Pad 6S Pro):
 *   - Rear Main 50MP : Samsung S5KJN1   (CCI0 M1 @ 0x10, CSIPHY3 4-lane, RST GPIO 118, ID 0x38E1)
 *   - Front 32MP     : OmniVision OV32D40 (CCI1 M1 @ 0x10, CSIPHY4 4-lane, RST GPIO 120, ID 0x563244)
 *   - Rear Depth 2MP : OmniVision OV02B1B (CCI1 M0 @ 0x3C, CSIPHY1 1-lane, RST GPIO 117, ID 0x002B)
 *
 * nuwa primary (Xiaomi 13 Pro, descriptors in QcomCamNuwa.c):
 *   - Wide 50MP  : Sony IMX989     (CCI0 M1 @ 0x1A prov., CSIPHY2, MCLK2, RST 118, table missing)
 *   - Front 32MP : OmniVision OV32C (CCI1 M1 @ 0x10, CSIPHY4, MCLK4, RST 120, table missing)
 *   - Tele 50MP  : Samsung S5KJN1  (CCI0 M0 @ 0x10, CSIPHY3, MCLK3, RST 119)
 *   - Ultra 50MP : Samsung S5KJN1  (CCI1 M0 @ 0x10, CSIPHY5, MCLK1, RST 117)
 */
#ifndef QCOM_CAM_SENSOR_H
#define QCOM_CAM_SENSOR_H

#include "QcomCamCci.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QcomCamSensorId {
    QCOM_CAM_REAR_MAIN  = 0,
    QCOM_CAM_FRONT      = 1,
    QCOM_CAM_REAR_TELE  = 2,
    QCOM_CAM_REAR_ULTRA = 3,
    QCOM_CAM_REAR_DEPTH = 4, /* sheng only (OV02B1B probe) */
    QCOM_CAM_SENSOR_COUNT = 5
} QcomCamSensorId;

typedef enum QcomCamSensorTableKind {
    QCOM_CAM_TABLE_NONE = 0,
    QCOM_CAM_TABLE_S5KJN1 = 1,
    QCOM_CAM_TABLE_OV32D40 = 2
} QcomCamSensorTableKind;

#define QCOM_CAM_SENSOR_FLAG_TABLE_MISSING  (1U << 0)
#define QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED  (1U << 1)
#define QCOM_CAM_SENSOR_FLAG_LANES_ASSUMED  (1U << 2)
#define QCOM_CAM_SENSOR_FLAG_MODE_ASSUMED   (1U << 3)

typedef enum QcomCamBayerFmt {
    QCOM_CAM_BAYER_GRBG = 0, /* S5KJN1:  (0,0)=G (0,1)=R (1,0)=B (1,1)=G */
    QCOM_CAM_BAYER_BGGR = 1, /* OV32D40: (0,0)=B (0,1)=G (1,0)=G (1,1)=R */
    QCOM_CAM_BAYER_RGGB = 2,
    QCOM_CAM_BAYER_GBRG = 3,
} QcomCamBayerFmt;

typedef struct QcomCamSensorReg {
    uint16_t reg;
    uint16_t val;
    uint8_t  nbytes;
} QcomCamSensorReg;

typedef struct QcomCamSensorDesc {
    QcomCamSensorId id;
    const char     *name;
    uint8_t         facing;            /* 0 = front, 1 = back */
    uint8_t         cci_idx;           /* 0 = CCI0, 1 = CCI1 */
    uint8_t         cci_region;        /* QCOM_CAM_REG_CCI0 / CCI1 */
    uint8_t         cci_master;        /* 0 or 1 */
    uint8_t         i2c_addr7;
    uint8_t         csiphy_id;         /* CSIPHY instance (nuwa: 2/3/4/5; sheng: 1/3/4) */
    uint8_t         csiphy_region;
    uint8_t         csid_region;
    uint8_t         vfe_region;
    uint8_t         csi_lanes;
    uint8_t         lane_pos[4];
    uint16_t        lane_assign;       /* default 0x3210 */
    uint16_t        reset_gpio;
    uint32_t        mclk_hz;
    uint64_t        link_freq_hz;      /* D-PHY lane rate; 0 = unverified (CSIPHY settle count 0) */
    uint32_t        raw_width;
    uint32_t        raw_height;
    uint32_t        raw_stride;
    uint32_t        raw_bytes;
    QcomCamBayerFmt bayer_fmt;
    uint16_t        chip_id_reg;
    uint8_t         chip_id_reg_bytes;
    uint8_t         chip_id_val_bytes;
    uint32_t        expected_chip_id;
    uint32_t        csid_spi;
    uint32_t        vfe_spi;
    uint32_t        csiphy_spi;
    /* ---- Board integration fields (appended; keep existing fields ABI stable) ---- */
    uint32_t        stream_port_type;    /* CoreMedia Fig stream port type (nuwa: 0x0703/0x0514/0x0713/0x0772) */
    uint8_t         mclk_id;             /* CAM_CC_MCLK{1..4}_CLK, 0 = none */
    uint8_t         mclk_gpio;
    uint8_t         mclk_drv_ma;
    uint8_t         ldo_gpio_count;
    uint8_t         ldo_gpios[4];        /* active-high fixed GPIO LDO enables (nuwa W/T/U) */
    uint8_t         table_kind;          /* QcomCamSensorTableKind */
    uint32_t        flags;               /* QCOM_CAM_SENSOR_FLAG_* */
} QcomCamSensorDesc;

#define S5KJN1_RAW_WIDTH     4080U
#define S5KJN1_RAW_HEIGHT    2296U
#define S5KJN1_RAW_STRIDE    5104U /* ALIGN(4080 * 10 / 8 = 5100, 16) */
#define S5KJN1_RAW_BYTES     (S5KJN1_RAW_STRIDE * S5KJN1_RAW_HEIGHT)

#define OV32D40_RAW_WIDTH    3264U
#define OV32D40_RAW_HEIGHT   1836U
#define OV32D40_RAW_STRIDE   4080U /* ALIGN(3264 * 10 / 8 = 4080, 16) */
#define OV32D40_RAW_BYTES    (OV32D40_RAW_STRIDE * OV32D40_RAW_HEIGHT)

#define OV02B1B_RAW_WIDTH    1600U
#define OV02B1B_RAW_HEIGHT   1200U
#define OV02B1B_RAW_STRIDE   2000U /* ALIGN(1600 * 10 / 8 = 2000, 16) */
#define OV02B1B_RAW_BYTES    (OV02B1B_RAW_STRIDE * OV02B1B_RAW_HEIGHT)

/* nuwa provisional geometries (UNVERIFIED: upstream vendor sensor .so wrappers
 * are stripped and contain no readable mode/ID tables; device probe required).
 * S5KJN1 tele/ultra reuse the upstream S5KJN1 tables; hardware chip-ID values
 * remain flagged QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED until device verification.
 * IMX989/OV32C also have link_freq_hz=0 (CSIPHY settle=0): they return -6
 * (TABLE_MISSING) before streaming, so a verified link frequency is required
 * together with clean register tables before they can be enabled. */
#define IMX989_RAW_WIDTH      4096U
#define IMX989_RAW_HEIGHT     2304U
#define IMX989_RAW_STRIDE     5120U /* ALIGN(4096 * 10 / 8 = 5120, 16) */
#define IMX989_RAW_BYTES      (IMX989_RAW_STRIDE * IMX989_RAW_HEIGHT)
#define OV32C_RAW_WIDTH       3264U
#define OV32C_RAW_HEIGHT      1836U
#define OV32C_RAW_STRIDE      4080U /* ALIGN(3264 * 10 / 8 = 4080, 16) */
#define OV32C_RAW_BYTES       (OV32C_RAW_STRIDE * OV32C_RAW_HEIGHT)

/* nuwa CoreMedia stream port types (FigCaptureStream logical SensorIDs;
 * NOT hardware CCI chip IDs). */
#define NUWA_PORT_BACK_WIDE     0x0703U
#define NUWA_PORT_FRONT         0x0514U
#define NUWA_PORT_BACK_TELE     0x0713U
#define NUWA_PORT_BACK_ULTRA    0x0772U

const QcomCamSensorDesc *qcom_cam_sensor_desc(QcomCamSensorId id);
const QcomCamSensorDesc *qcom_cam_nuwa_sensor_desc(QcomCamSensorId id);
uint32_t qcom_cam_parse_be_id(const uint8_t *bytes, uint8_t count);
int      qcom_cam_sensor_validate_id(QcomCamSensorId id, const uint8_t *raw_id, uint8_t len);
/* Probe the sensor chip-ID register over CCI.
 * Returns 0 on exact match with expected_chip_id; 0xDEAD1000U on mismatch with
 * *out_id set to the raw big-endian readback (never coerced to a fake match,
 * including QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED sensors); or the CCI error code on
 * transfer failure (*out_id = 0). Pipeline bringup records probed=0/probe_err/
 * chip_id on mismatch and does not block qcom_cam_pipeline_start(). */
uint32_t qcom_cam_sensor_probe(const QcomCamOps *ops, QcomCamSensorId id, uint32_t *out_id);
uint32_t qcom_cam_sensor_write_table(const QcomCamOps *ops, const QcomCamSensorDesc *d,
                                     const QcomCamSensorReg *tbl, uint32_t count, uint32_t *out_ok);
uint32_t qcom_cam_sensor_start_stream(const QcomCamOps *ops, QcomCamSensorId id,
                                      uint32_t *out_ok, uint32_t *out_first_err);
void     qcom_cam_sensor_stop_stream(const QcomCamOps *ops, QcomCamSensorId id);
uint32_t qcom_cam_sensor_set_exposure(const QcomCamOps *ops, QcomCamSensorId id, uint32_t lines);
uint32_t qcom_cam_sensor_set_gain(const QcomCamOps *ops, QcomCamSensorId id, uint16_t gain_reg);

/* Expose tables for verification tests */
const QcomCamSensorReg *qcom_cam_s5kjn1_init_regs(uint32_t *out_count);
const QcomCamSensorReg *qcom_cam_s5kjn1_mode_regs(uint32_t *out_count);
const QcomCamSensorReg *qcom_cam_ov32d40_init_regs(uint32_t *out_count);
const QcomCamSensorReg *qcom_cam_ov32d40_mode_regs(uint32_t *out_count);

/* Generic board-aware table lookup: mode=0 init table, mode=1 mode table.
 * Returns NULL and *out_count=0 when the sensor lacks a license-clean table
 * (nuwa IMX989/OV32C: vendor sensor .so not present in this repository). */
const QcomCamSensorReg *qcom_cam_sensor_table(QcomCamSensorId id, int mode, uint32_t *out_count);
uint32_t qcom_cam_sensor_dma_bytes(void);

/* Per-sensor power gate used by the nuwa pipeline (LDO GPIOs + MCLK branch +
 * RESET_N).  Returns 0 on success.  on=1 powers up and releases RESET_N;
 * on=0 asserts RESET_N low, gates MCLK, and drives LDO GPIOs low. */
uint32_t qcom_cam_sensor_power(const QcomCamOps *ops, QcomCamSensorId id, int on);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_SENSOR_H */
