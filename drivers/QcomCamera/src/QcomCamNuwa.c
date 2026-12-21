/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamNuwa.c - Xiaomi 13 Pro (nuwa, SM8550) camera sensor descriptors.
 *
 * Hardware facts (DTSI/DTBO verified):
 *   Wide  IMX989  : cell-index 0, CCI0 master 1, CSIPHY2, MCLK2 GPIO102, RST GPIO118,
 *                   AVDD1 GPIO69 2.9V, AVDD2 GPIO66 1.8V, OIS/VAF GPIO6 5.0V.
 *   Front OV32C   : cell-index 1, CCI1 master 1, CSIPHY4, MCLK4 GPIO104 (AON), RST GPIO120.
 *   Tele  S5KJN1  : cell-index 3, CCI0 master 0, CSIPHY3, MCLK3 GPIO103, RST GPIO119,
 *                   AVDD GPIO57 2.8V.
 *   Ultra S5KJN1  : cell-index 2, CCI1 master 0, CSIPHY5, MCLK1 GPIO101, RST GPIO117,
 *                   AVDD GPIO91 2.8V.
 *
 * Unverified placeholders (see .tmp/camera-evidence/nuwa-camera-evidence.md):
 *   - D64 IDs 0x0703/0x0514/0x0713/0x0772 are logical stream port IDs, not hardware chip IDs.
 *   - IMX989 I2C address 0x1A, chip-ID 0x0989 @ 0x0016, raw mode/bayer/link freq.
 *   - OV32C chip-ID 0x563243 @ 0x300A, raw mode/bayer/link freq.
 *   - IMX989/OV32C use link_freq_hz=0 (qcom_cam_csiphy_settle_cnt() -> 0) as a
 *     provisional placeholder. Start aborts with -6 (TABLE_MISSING) right after
 *     CSIPHY/CSID/VFE setup and cleans up, so settle=0 never reaches real streaming;
 *     set verified link frequencies together with clean tables before enabling.
 *   - S5KJN1 tele/ultra reuse the license-clean upstream S5KJN1 tables; hardware
 *     chip-ID probe values still need device verification (wh1stl3 raw probe logs
 *     tele=0x5b38 / ultra=0x3d7b38 vs sheng S5KJN1 0x38E1 @ 0x0000). Probe never
 *     fakes a match: mismatches record probed=0 / probe_err=0xDEAD1000 with the
 *     actual chip_id in pipeline stats, while qcom_cam_pipeline_start() is still
 *     allowed so table-based bring-up can be tested on device.
 */
#include "QcomCamSensor.h"
#include "QcomCamBoard.h"

static const QcomCamSensorDesc kNuwaSensors[QCOM_CAM_SENSOR_COUNT] = {
    [QCOM_CAM_REAR_MAIN] = {
        .id                = QCOM_CAM_REAR_MAIN,
        .name              = "Sony IMX989 (Rear Wide 50MP)",
        .facing            = 1,
        .cci_idx           = 0,
        .cci_region        = QCOM_CAM_REG_CCI0,
        .cci_master        = 1,
        .i2c_addr7         = 0x1AU,
        .csiphy_id         = 2,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY2,
        .csid_region       = QCOM_CAM_REG_CSID_LITE0,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE0,
        .csi_lanes         = 4,
        .lane_pos          = { 0, 1, 2, 3 },
        .lane_assign       = 0x3210U,
        .reset_gpio        = NUWA_CAM_GPIO_RST_WIDE,
        .mclk_hz           = 19200000U,
        .link_freq_hz      = 0ULL,
        .raw_width         = IMX989_RAW_WIDTH,
        .raw_height        = IMX989_RAW_HEIGHT,
        .raw_stride        = IMX989_RAW_STRIDE,
        .raw_bytes         = IMX989_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_RGGB,
        .chip_id_reg       = 0x0016U,
        .chip_id_reg_bytes = 2U,
        .chip_id_val_bytes = 2U,
        .expected_chip_id  = 0x0989U,
        .csid_spi          = SM8550_CAM_SPI_CSID_LITE0,
        .vfe_spi           = SM8550_CAM_SPI_VFE_LITE0,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY2,
        .stream_port_type  = NUWA_PORT_BACK_WIDE,
        .mclk_id           = 2U,
        .mclk_gpio         = NUWA_CAM_GPIO_MCLK2,
        .mclk_drv_ma       = 2U,
        .ldo_gpio_count    = 3U,
        .ldo_gpios         = { NUWA_CAM_GPIO_AVDD_WIDE1, NUWA_CAM_GPIO_AVDD_WIDE2, NUWA_CAM_GPIO_VAF_WIDE, 0U },
        .table_kind        = QCOM_CAM_TABLE_NONE,
        .flags             = QCOM_CAM_SENSOR_FLAG_TABLE_MISSING | QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED |
                             QCOM_CAM_SENSOR_FLAG_LANES_ASSUMED | QCOM_CAM_SENSOR_FLAG_MODE_ASSUMED,
    },
    [QCOM_CAM_FRONT] = {
        .id                = QCOM_CAM_FRONT,
        .name              = "OmniVision OV32C (Front 32MP)",
        .facing            = 0,
        .cci_idx           = 1,
        .cci_region        = QCOM_CAM_REG_CCI1,
        .cci_master        = 1,
        .i2c_addr7         = 0x10U,
        .csiphy_id         = 4,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY4,
        .csid_region       = QCOM_CAM_REG_CSID_LITE1,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE1,
        .csi_lanes         = 4,
        .lane_pos          = { 0, 1, 2, 3 },
        .lane_assign       = 0x3210U,
        .reset_gpio        = NUWA_CAM_GPIO_RST_FRONT,
        .mclk_hz           = 19200000U,
        .link_freq_hz      = 0ULL,
        .raw_width         = OV32C_RAW_WIDTH,
        .raw_height        = OV32C_RAW_HEIGHT,
        .raw_stride        = OV32C_RAW_STRIDE,
        .raw_bytes         = OV32C_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_BGGR,
        .chip_id_reg       = 0x300AU,
        .chip_id_reg_bytes = 2U,
        .chip_id_val_bytes = 3U,
        .expected_chip_id  = 0x563243U,
        .csid_spi          = SM8550_CAM_SPI_CSID_LITE1,
        .vfe_spi           = SM8550_CAM_SPI_VFE_LITE1,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY4,
        .stream_port_type  = NUWA_PORT_FRONT,
        .mclk_id           = 4U,
        .mclk_gpio         = NUWA_CAM_GPIO_MCLK4,
        .mclk_drv_ma       = 4U,
        .ldo_gpio_count    = 0U,
        .table_kind        = QCOM_CAM_TABLE_NONE,
        .flags             = QCOM_CAM_SENSOR_FLAG_TABLE_MISSING | QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED |
                             QCOM_CAM_SENSOR_FLAG_LANES_ASSUMED | QCOM_CAM_SENSOR_FLAG_MODE_ASSUMED,
    },
    [QCOM_CAM_REAR_TELE] = {
        .id                = QCOM_CAM_REAR_TELE,
        .name              = "Samsung S5KJN1 (Rear Tele 50MP)",
        .facing            = 1,
        .cci_idx           = 0,
        .cci_region        = QCOM_CAM_REG_CCI0,
        .cci_master        = 0,
        .i2c_addr7         = 0x10U,
        .csiphy_id         = 3,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY3,
        .csid_region       = QCOM_CAM_REG_CSID_LITE0,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE0,
        .csi_lanes         = 4,
        .lane_pos          = { 0, 1, 2, 3 },
        .lane_assign       = 0x3210U,
        .reset_gpio        = NUWA_CAM_GPIO_RST_TELE,
        .mclk_hz           = 19200000U,
        .link_freq_hz      = 857600000ULL,
        .raw_width         = S5KJN1_RAW_WIDTH,
        .raw_height        = S5KJN1_RAW_HEIGHT,
        .raw_stride        = S5KJN1_RAW_STRIDE,
        .raw_bytes         = S5KJN1_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_GRBG,
        .chip_id_reg       = 0x0000U,
        .chip_id_reg_bytes = 2U,
        .chip_id_val_bytes = 2U,
        .expected_chip_id  = 0x38E1U,
        .csid_spi          = SM8550_CAM_SPI_CSID_LITE0,
        .vfe_spi           = SM8550_CAM_SPI_VFE_LITE0,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY3,
        .stream_port_type  = NUWA_PORT_BACK_TELE,
        .mclk_id           = 3U,
        .mclk_gpio         = NUWA_CAM_GPIO_MCLK3,
        .mclk_drv_ma       = 4U,
        .ldo_gpio_count    = 1U,
        .ldo_gpios         = { NUWA_CAM_GPIO_AVDD_TELE, 0U, 0U, 0U },
        .table_kind        = QCOM_CAM_TABLE_S5KJN1,
        .flags             = QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED,
    },
    [QCOM_CAM_REAR_ULTRA] = {
        .id                = QCOM_CAM_REAR_ULTRA,
        .name              = "Samsung S5KJN1 (Rear Ultra 50MP)",
        .facing            = 1,
        .cci_idx           = 1,
        .cci_region        = QCOM_CAM_REG_CCI1,
        .cci_master        = 0,
        .i2c_addr7         = 0x10U,
        .csiphy_id         = 5,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY5,
        .csid_region       = QCOM_CAM_REG_CSID_LITE1,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE1,
        .csi_lanes         = 4,
        .lane_pos          = { 0, 1, 2, 3 },
        .lane_assign       = 0x3210U,
        .reset_gpio        = NUWA_CAM_GPIO_RST_ULTRA,
        .mclk_hz           = 19200000U,
        .link_freq_hz      = 857600000ULL,
        .raw_width         = S5KJN1_RAW_WIDTH,
        .raw_height        = S5KJN1_RAW_HEIGHT,
        .raw_stride        = S5KJN1_RAW_STRIDE,
        .raw_bytes         = S5KJN1_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_GRBG,
        .chip_id_reg       = 0x0000U,
        .chip_id_reg_bytes = 2U,
        .chip_id_val_bytes = 2U,
        .expected_chip_id  = 0x38E1U,
        .csid_spi          = SM8550_CAM_SPI_CSID_LITE1,
        .vfe_spi           = SM8550_CAM_SPI_VFE_LITE1,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY5,
        .stream_port_type  = NUWA_PORT_BACK_ULTRA,
        .mclk_id           = 1U,
        .mclk_gpio         = NUWA_CAM_GPIO_MCLK1,
        .mclk_drv_ma       = 4U,
        .ldo_gpio_count    = 1U,
        .ldo_gpios         = { NUWA_CAM_GPIO_AVDD_ULTRA, 0U, 0U, 0U },
        .table_kind        = QCOM_CAM_TABLE_S5KJN1,
        .flags             = QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED,
    },
};

const QcomCamSensorDesc *qcom_cam_nuwa_sensor_desc(QcomCamSensorId id)
{
    if ((unsigned)id >= (unsigned)QCOM_CAM_SENSOR_COUNT) return NULL;
    if (id == QCOM_CAM_REAR_DEPTH) return NULL;
    return &kNuwaSensors[id];
}
