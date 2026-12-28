/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamSensor.c - Sensor descriptors, probe, table programming, stream and exposure/gain control.
 *
 * Covers Xiaomi Pad 6S Pro (sheng):
 *   - Rear Main 50MP : Samsung S5KJN1   (CCI0 M1 @ 0x10, CSIPHY3 4-lane -> CSID_LITE0 -> VFE_LITE0)
 *   - Front 32MP     : OmniVision OV32D40 (CCI1 M1 @ 0x10, CSIPHY4 4-lane -> CSID_LITE1 -> VFE_LITE1)
 *   - Rear Depth 2MP : OmniVision OV02B1B (CCI1 M0 @ 0x3C, CSIPHY1 1-lane)
 */
#include "QcomCamSensor.h"
#include "QcomCamSensorTables.h"
#include "QcomCamNuwaProgram.h"

static const QcomCamSensorDesc kShengSensors[QCOM_CAM_SENSOR_COUNT] = {
    [QCOM_CAM_REAR_MAIN] = {
        .id                = QCOM_CAM_REAR_MAIN,
        .name              = "Samsung S5KJN1 (Rear 50MP)",
        .facing            = 1,
        .cci_idx           = 0,
        .cci_region        = QCOM_CAM_REG_CCI0,
        .cci_master        = 1,
        .i2c_addr7         = 0x10U,
        .csiphy_id         = 3,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY3,
        .csid_region       = QCOM_CAM_REG_CSID_LITE0,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE0,
        .csi_lanes         = 4,
        .lane_pos          = { 0, 1, 2, 3 },
        .lane_assign       = 0x3210U,
        .reset_gpio        = SHENG_CAM_GPIO_RST_REAR,
        .mclk_hz           = 24000000U,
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
        .stream_port_type  = 0U,
        .mclk_id           = 2U,
        .mclk_gpio         = SHENG_CAM_GPIO_MCLK2,
        .mclk_drv_ma       = 4U,
        .table_kind        = QCOM_CAM_TABLE_S5KJN1,
        .flags             = 0U,
    },
    [QCOM_CAM_FRONT] = {
        .id                = QCOM_CAM_FRONT,
        .name              = "OmniVision OV32D40 (Front 32MP)",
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
        .reset_gpio        = SHENG_CAM_GPIO_RST_FRONT,
        .mclk_hz           = 24000000U,
        .link_freq_hz      = 842400000ULL,
        .raw_width         = OV32D40_RAW_WIDTH,
        .raw_height        = OV32D40_RAW_HEIGHT,
        .raw_stride        = OV32D40_RAW_STRIDE,
        .raw_bytes         = OV32D40_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_BGGR,
        .chip_id_reg       = 0x300AU,
        .chip_id_reg_bytes = 2U,
        .chip_id_val_bytes = 3U,
        .expected_chip_id  = 0x563244U,
        .csid_spi          = SM8550_CAM_SPI_CSID_LITE1,
        .vfe_spi           = SM8550_CAM_SPI_VFE_LITE1,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY4,
        .stream_port_type  = 0U,
        .mclk_id           = 4U,
        .mclk_gpio         = SHENG_CAM_GPIO_MCLK4,
        .mclk_drv_ma       = 4U,
        .table_kind        = QCOM_CAM_TABLE_OV32D40,
        .flags             = 0U,
    },
    [QCOM_CAM_REAR_DEPTH] = {
        .id                = QCOM_CAM_REAR_DEPTH,
        .name              = "OmniVision OV02B1B (Rear 2MP Depth)",
        .facing            = 1,
        .cci_idx           = 1,
        .cci_region        = QCOM_CAM_REG_CCI1,
        .cci_master        = 0,
        .i2c_addr7         = 0x3CU,
        .csiphy_id         = 1,
        .csiphy_region     = QCOM_CAM_REG_CSIPHY3, /* unused until depth CSI path attached */
        .csid_region       = QCOM_CAM_REG_CSID_LITE0,
        .vfe_region        = QCOM_CAM_REG_VFE_LITE0,
        .csi_lanes         = 1,
        .lane_pos          = { 0, 0, 0, 0 },
        .lane_assign       = 0x0000U,
        .reset_gpio        = SHENG_CAM_GPIO_RST_DEPTH,
        .mclk_hz           = 24000000U,
        .link_freq_hz      = 332800000ULL,
        .raw_width         = OV02B1B_RAW_WIDTH,
        .raw_height        = OV02B1B_RAW_HEIGHT,
        .raw_stride        = OV02B1B_RAW_STRIDE,
        .raw_bytes         = OV02B1B_RAW_BYTES,
        .bayer_fmt         = QCOM_CAM_BAYER_BGGR,
        .chip_id_reg       = 0x0002U,
        .chip_id_reg_bytes = 1U,
        .chip_id_val_bytes = 2U,
        .expected_chip_id  = 0x002BU,
        .csid_spi          = 0U,
        .vfe_spi           = 0U,
        .csiphy_spi        = SM8550_CAM_SPI_CSIPHY1,
        .stream_port_type  = 0U,
        .mclk_id           = 0U,
        .mclk_gpio         = 0U,
        .mclk_drv_ma       = 0U,
        .table_kind        = QCOM_CAM_TABLE_NONE,
        .flags             = 0U,
    },
};

const QcomCamSensorDesc *qcom_cam_sensor_desc(QcomCamSensorId id)
{
    if ((unsigned)id >= (unsigned)QCOM_CAM_SENSOR_COUNT) return NULL;
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) return qcom_cam_nuwa_sensor_desc(id);
    if (id == QCOM_CAM_REAR_TELE || id == QCOM_CAM_REAR_ULTRA) return NULL;
    return &kShengSensors[id];
}

const QcomCamSensorReg *qcom_cam_s5kjn1_init_regs(uint32_t *out_count)
{
    if (out_count) *out_count = (uint32_t)(sizeof(kS5kjn1InitRegs) / sizeof(kS5kjn1InitRegs[0]));
    return kS5kjn1InitRegs;
}

const QcomCamSensorReg *qcom_cam_s5kjn1_mode_regs(uint32_t *out_count)
{
    if (out_count) *out_count = (uint32_t)(sizeof(kS5kjn1Mode4080x2296Regs) / sizeof(kS5kjn1Mode4080x2296Regs[0]));
    return kS5kjn1Mode4080x2296Regs;
}

const QcomCamSensorReg *qcom_cam_ov32d40_init_regs(uint32_t *out_count)
{
    if (out_count) *out_count = (uint32_t)(sizeof(kOv32d40InitRegs) / sizeof(kOv32d40InitRegs[0]));
    return kOv32d40InitRegs;
}

const QcomCamSensorReg *qcom_cam_ov32d40_mode_regs(uint32_t *out_count)
{
    if (out_count) *out_count = (uint32_t)(sizeof(kOv32d40Mode3264x1836Regs) / sizeof(kOv32d40Mode3264x1836Regs[0]));
    return kOv32d40Mode3264x1836Regs;
}

const QcomCamSensorReg *qcom_cam_sensor_table(QcomCamSensorId id, int mode, uint32_t *out_count)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!d || d->table_kind == QCOM_CAM_TABLE_NONE) {
        if (out_count) *out_count = 0U;
        return NULL;
    }
    if (d->table_kind == QCOM_CAM_TABLE_NUWA) {
        const NuwaProgram *p = &kNuwaPrograms[id];
        const NuwaSequence *seq = mode ? &p->mode : &p->init;
        if (out_count) *out_count = seq->count;
        return seq->regs;
    }
    if (d->table_kind == QCOM_CAM_TABLE_S5KJN1) {
        return mode ? qcom_cam_s5kjn1_mode_regs(out_count) : qcom_cam_s5kjn1_init_regs(out_count);
    }
    if (d->table_kind == QCOM_CAM_TABLE_OV32D40) {
        return mode ? qcom_cam_ov32d40_mode_regs(out_count) : qcom_cam_ov32d40_init_regs(out_count);
    }
    if (out_count) *out_count = 0U;
    return NULL;
}

uint32_t qcom_cam_sensor_dma_bytes(void)
{
    uint32_t max_bytes = 0U;
    for (uint32_t i = 0U; i < (uint32_t)QCOM_CAM_SENSOR_COUNT; i++) {
        const QcomCamSensorDesc *d = qcom_cam_sensor_desc((QcomCamSensorId)i);
        if (d && d->raw_bytes > max_bytes) max_bytes = d->raw_bytes;
    }
    if (max_bytes == 0U) return 0U;
    return (max_bytes + 16383U) & ~16383U;
}

uint32_t qcom_cam_parse_be_id(const uint8_t *bytes, uint8_t count)
{
    if (!bytes || count == 0U || count > 4U) return 0U;
    uint32_t v = 0U;
    for (uint8_t i = 0; i < count; i++) {
        v = (v << 8) | (uint32_t)bytes[i];
    }
    return v;
}

int qcom_cam_sensor_validate_id(QcomCamSensorId id, const uint8_t *raw_id, uint8_t len)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!d || !raw_id || len != d->chip_id_val_bytes) return -1;
    return (qcom_cam_parse_be_id(raw_id, len) == d->expected_chip_id) ? 0 : -2;
}

/* Probe the sensor chip-ID register over CCI.
 * Semantics:
 *   - exact match with desc->expected_chip_id -> return 0, *out_id = readback.
 *   - mismatch -> return 0xDEAD1000U, *out_id = raw big-endian readback (never
 *     coerced to a fake match, including QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED
 *     sensors such as nuwa tele/ultra S5KJN1 with wh1stl3 raw logs 0x5b38 /
 *     0x3d7b38 vs sheng 0x38E1).
 *   - CCI read/transfer failure -> return the CCI error code, *out_id = 0.
 * A nuwa stream must pass a fresh ID check before its program is sent. */
uint32_t qcom_cam_sensor_probe(const QcomCamOps *ops, QcomCamSensorId id, uint32_t *out_id)
{
    if (out_id) *out_id = 0U;
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return CCI2_ERR_BAD_ARG;

    /* The front module's 0x30/0x300b proxy ID is zero in the ODM.
     * Never accept zero as an imager ID. Switch to the 0x20 RAW10 slave. */
    if (d->table_kind == QCOM_CAM_TABLE_NUWA && id == QCOM_CAM_FRONT) {
        const uint32_t rc = nuwa_write_sequence(ops, d, 0x18U, &kFrontGateway, NULL);
        if (rc) return rc;
    }
    uint8_t idbuf[4] = {0};
    const uint32_t err = qcom_cam_cci_read_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                               d->chip_id_reg, d->chip_id_reg_bytes,
                                               idbuf, d->chip_id_val_bytes);
    if (err != 0U) return err;

    const uint32_t got = qcom_cam_parse_be_id(idbuf, d->chip_id_val_bytes);
    if (out_id) *out_id = got;
    return (got == d->expected_chip_id) ? 0U : 0xDEAD1000U;
}

uint32_t qcom_cam_sensor_write_table(const QcomCamOps *ops, const QcomCamSensorDesc *d,
                                     const QcomCamSensorReg *tbl, uint32_t count, uint32_t *out_ok)
{
    if (!ops || !d || !tbl) return CCI2_ERR_BAD_ARG;
    uint32_t first_err = 0U;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t err = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                              tbl[i].reg, tbl[i].val, tbl[i].nbytes);
        if (err == 0U) {
            if (out_ok) (*out_ok)++;
        } else {
            if (first_err == 0U) first_err = err;
            /* Retry once after master halt/reset performed by CCI layer */
            err = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                         tbl[i].reg, tbl[i].val, tbl[i].nbytes);
            if (err == 0U && out_ok) (*out_ok)++;
        }
    }
    return first_err;
}

/* Sony and both Samsung modules use a big-endian pair at 0x0202/4.
 * OV32C uses three integration bytes and two analogue gain bytes. */
static int uses_ov_controls(const QcomCamSensorDesc *d)
{
    return d->table_kind == QCOM_CAM_TABLE_OV32D40 ||
           (d->table_kind == QCOM_CAM_TABLE_NUWA && d->id == QCOM_CAM_FRONT);
}

static int uses_word_controls(const QcomCamSensorDesc *d)
{
    return d->table_kind == QCOM_CAM_TABLE_S5KJN1 ||
           (d->table_kind == QCOM_CAM_TABLE_NUWA && d->id != QCOM_CAM_FRONT);
}

uint32_t qcom_cam_sensor_set_exposure(const QcomCamOps *ops, QcomCamSensorId id, uint32_t lines)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return CCI2_ERR_BAD_ARG;

    if (uses_word_controls(d)) {
        const uint16_t clamped = (lines > 0xFFFFU) ? 0xFFFFU : (uint16_t)lines;
        return qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                      0x0202U, clamped, 2U);
    }
    if (uses_ov_controls(d)) {
        /* OmniVision 24-bit coarse integration time in 0x3500..0x3502 */
        const uint32_t clamped = (lines > 0xFFFFFFU) ? 0xFFFFFFU : lines;
        uint32_t err = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                              0x3500U, (uint16_t)((clamped >> 16) & 0xFFU), 1U);
        if (err) return err;
        err = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                     0x3501U, (uint16_t)((clamped >> 8) & 0xFFU), 1U);
        if (err) return err;
        return qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                      0x3502U, (uint16_t)(clamped & 0xFFU), 1U);
    }
    return CCI2_ERR_BAD_ARG;
}

uint32_t qcom_cam_sensor_set_gain(const QcomCamOps *ops, QcomCamSensorId id, uint16_t gain_reg)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return CCI2_ERR_BAD_ARG;

    if (uses_word_controls(d)) {
        return qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                      0x0204U, gain_reg, 2U);
    }
    if (uses_ov_controls(d)) {
        const uint32_t err = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                                    0x3508U, (uint16_t)((gain_reg >> 8) & 0xFFU), 1U);
        if (err) return err;
        return qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                      0x3509U, (uint16_t)(gain_reg & 0xFFU), 1U);
    }
    return CCI2_ERR_BAD_ARG;
}

static void sensor_msleep(const QcomCamOps *ops, uint32_t ms)
{
    if (ops->msleep) ops->msleep(ops->ctx, ms);
    else if (ops->udelay) ops->udelay(ops->ctx, ms * 1000U);
}

static uint32_t note_err(uint32_t first, uint32_t err)
{
    return (first != 0U) ? first : err;
}

uint32_t qcom_cam_sensor_start_stream(const QcomCamOps *ops, QcomCamSensorId id,
                                      uint32_t *out_ok, uint32_t *out_first_err)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return CCI2_ERR_BAD_ARG;
    if (out_ok) *out_ok = 0U;
    if (out_first_err) *out_first_err = 0U;
    if (d->table_kind == QCOM_CAM_TABLE_NUWA) {
        const uint32_t err = nuwa_program_sensor(ops, d, out_ok);
        if (out_first_err) *out_first_err = err;
        return err;
    }
    if (d->table_kind == QCOM_CAM_TABLE_NONE) {
        const uint32_t no_tbl_err = (d->flags & QCOM_CAM_SENSOR_FLAG_TABLE_MISSING)
                                        ? CCI2_ERR_NO_TABLE : CCI2_ERR_BAD_ARG;
        if (out_first_err) *out_first_err = no_tbl_err;
        return no_tbl_err;
    }

    uint32_t first_err = 0U;
    if (d->table_kind == QCOM_CAM_TABLE_S5KJN1) {
        /* S5KJN1 stream-on sequence */
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x6028U, 0x4000U, 2U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x6010U, 0x0001U, 2U));
        sensor_msleep(ops, 6U);
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x6226U, 0x0001U, 2U));
        sensor_msleep(ops, 11U);

        first_err = note_err(first_err, qcom_cam_sensor_write_table(ops, d, kS5kjn1InitRegs,
                        (uint32_t)(sizeof(kS5kjn1InitRegs) / sizeof(kS5kjn1InitRegs[0])), out_ok));
        first_err = note_err(first_err, qcom_cam_sensor_write_table(ops, d, kS5kjn1Mode4080x2296Regs,
                        (uint32_t)(sizeof(kS5kjn1Mode4080x2296Regs) / sizeof(kS5kjn1Mode4080x2296Regs[0])), out_ok));

        first_err = note_err(first_err, qcom_cam_sensor_set_exposure(ops, id, 1024U));
        first_err = note_err(first_err, qcom_cam_sensor_set_gain(ops, id, 1024U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                                   0x0100U, 0x0001U, 1U));
    } else if (d->table_kind == QCOM_CAM_TABLE_OV32D40) {
        /* OV32D40 stream-on sequence */
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x1001U, 0x0004U, 1U));
        sensor_msleep(ops, 2U);

        first_err = note_err(first_err, qcom_cam_sensor_write_table(ops, d, kOv32d40InitRegs,
                        (uint32_t)(sizeof(kOv32d40InitRegs) / sizeof(kOv32d40InitRegs[0])), out_ok));
        first_err = note_err(first_err, qcom_cam_sensor_write_table(ops, d, kOv32d40Mode3264x1836Regs,
                        (uint32_t)(sizeof(kOv32d40Mode3264x1836Regs) / sizeof(kOv32d40Mode3264x1836Regs[0])), out_ok));

        first_err = note_err(first_err, qcom_cam_sensor_set_exposure(ops, id, 1024U));
        first_err = note_err(first_err, qcom_cam_sensor_set_gain(ops, id, 7936U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3716U, 0x0000U, 1U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3717U, 0x0000U, 1U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3729U, 0x007CU, 1U));
        first_err = note_err(first_err, qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7,
                                                   0x0100U, 0x0001U, 1U));
    } else {
        return CCI2_ERR_BAD_ARG;
    }

    if (out_first_err) *out_first_err = first_err;
    return first_err;
}

void qcom_cam_sensor_stop_stream(const QcomCamOps *ops, QcomCamSensorId id)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return;

    if (d->table_kind == QCOM_CAM_TABLE_NUWA) {
        (void)nuwa_write_sequence(ops, d, d->i2c_addr7, &kNuwaPrograms[id].off, NULL);
    } else if (d->table_kind == QCOM_CAM_TABLE_S5KJN1) {
        (void)qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x0100U, 0x0000U, 1U);
    } else if (d->table_kind == QCOM_CAM_TABLE_OV32D40) {
        (void)qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3716U, 0x0008U, 1U);
        (void)qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3717U, 0x0020U, 1U);
        (void)qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x3729U, 0x007EU, 1U);
        (void)qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, d->i2c_addr7, 0x0100U, 0x0000U, 1U);
    }
}

uint32_t qcom_cam_sensor_power(const QcomCamOps *ops, QcomCamSensorId id, int on)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(id);
    if (!ops || !d) return CCI2_ERR_BAD_ARG;

    if (on) {
        if (d->reset_gpio) {
            qcom_cam_tlmm_cfg(ops, d->reset_gpio, 0U, 2U, 0U, 1, 0, 0); /* assert RESET_N low */
        }
        for (uint8_t i = 0U; i < d->ldo_gpio_count && i < 4U; i++) {
            qcom_cam_tlmm_cfg(ops, d->ldo_gpios[i], 0U, 2U, 0U, 1, 1, 0); /* active-high LDO enable */
        }
        if (d->mclk_gpio) {
            qcom_cam_tlmm_cfg(ops, d->mclk_gpio, 1U, d->mclk_drv_ma, 0U, 0, 0, 0);
        }
        const uint32_t cbcr = qcom_cam_mclk_cbcr_reg(d->mclk_id);
        if (cbcr) (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, cbcr);
        sensor_msleep(ops, 10U);
        if (d->reset_gpio) {
            qcom_cam_tlmm_cfg(ops, d->reset_gpio, 0U, 2U, 0U, 1, 1, 0); /* release RESET_N */
        }
        sensor_msleep(ops, 20U);
        return 0U;
    }

    if (d->reset_gpio) {
        qcom_cam_tlmm_cfg(ops, d->reset_gpio, 0U, 2U, 0U, 1, 0, 0);
    }
    const uint32_t cbcr = qcom_cam_mclk_cbcr_reg(d->mclk_id);
    if (cbcr) qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, cbcr);
    for (uint8_t i = 0U; i < d->ldo_gpio_count && i < 4U; i++) {
        qcom_cam_tlmm_cfg(ops, d->ldo_gpios[i], 0U, 2U, 0U, 1, 0, 0);
    }
    if (ops->udelay) ops->udelay(ops->ctx, 200U);
    return 0U;
}
