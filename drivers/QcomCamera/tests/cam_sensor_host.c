/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamSensor.h"

typedef struct {
    uint32_t region;
    uint32_t master;
    uint32_t addr7;
    uint16_t reg;
    uint16_t val;
    uint8_t  nbytes;
} WrRec;

typedef struct {
    uint32_t cci_st[2];
    uint32_t cci_rx_lvl[2];
    uint32_t cci_q_words[2][2][2][8]; /* [cci][master][queue][word] */
    uint32_t cci_q_cnt[2][2][2];
    WrRec    wrs[2048];
    uint32_t wr_cnt;
    uint32_t fail_once_idx;
    uint32_t fail_once_done;
    uint32_t sleeps;
    uint8_t  expect_id_bytes[4];
    uint8_t  expect_id_len;
} FakeSensorBus;

static uint32_t bus_idx(uint32_t region)
{
    return (region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
}

static uint32_t sb_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakeSensorBus *b = (FakeSensorBus *)ctx;
    uint32_t i = bus_idx(region);
    if (off == CCI2_HW_VERSION) return 0x01020000U;
    if (off == CCI2_IRQ_STATUS_0) return b->cci_st[i];
    for (uint32_t m = 0U; m < 2U; m++) {
        if (off == CCI2_READ_BUF_LEVEL(m)) return b->cci_rx_lvl[i];
        if (off == CCI2_READ_DATA(m)) {
            uint32_t v = 0U; /* byte 0 = dummy slave status */
            for (uint32_t k = 0U; k < b->expect_id_len && k < 3U; k++) {
                v |= (uint32_t)b->expect_id_bytes[k] << ((k + 1U) * 8U);
            }
            b->cci_rx_lvl[i] = 0U;
            return v;
        }
        for (uint32_t q = 0U; q < 2U; q++) {
            if (off == CCI2_Q_CUR_WORD_CNT(m, q)) return b->cci_q_cnt[i][m][q];
        }
    }
    return 0U;
}

static void exec_queue(FakeSensorBus *b, uint32_t region, uint32_t m, uint32_t q)
{
    uint32_t i = bus_idx(region);
    uint32_t cnt = b->cci_q_cnt[i][m][q];
    b->cci_q_cnt[i][m][q] = 0U;
    if (cnt == 0U) return;

    uint32_t w0 = b->cci_q_words[i][m][q][0];
    uint32_t addr7 = (w0 >> 4) & 0x7FU;

    if (q == 0U && cnt >= 2U) {
        uint8_t bytes[16] = {0};
        uint32_t bi = 0U;
        for (uint32_t wi = 1U; wi < cnt && bi < 12U; wi++) {
            uint32_t w = b->cci_q_words[i][m][q][wi];
            if ((w & 0xFU) == CCI2_OP_REPORT && wi + 1U == cnt) break;
            for (uint32_t k = 0U; k < 4U && bi < 16U; k++) {
                bytes[bi++] = (uint8_t)((w >> (k * 8U)) & 0xFFU);
            }
        }
        uint32_t op = bytes[0] & 0xFU;
        uint32_t len = (uint32_t)(bytes[0] >> 4);
        if (op == CCI2_OP_WRITE && len >= 3U && b->wr_cnt < 2048U) {
            WrRec *r = &b->wrs[b->wr_cnt++];
            r->region = region;
            r->master = m;
            r->addr7  = addr7;
            r->reg    = (uint16_t)(((uint16_t)bytes[1] << 8) | bytes[2]);
            if (len >= 4U) {
                r->val    = (uint16_t)(((uint16_t)bytes[3] << 8) | bytes[4]);
                r->nbytes = 2U;
            } else {
                r->val    = bytes[3];
                r->nbytes = 1U;
            }
            if (b->fail_once_idx != 0U && !b->fail_once_done && b->wr_cnt == b->fail_once_idx) {
                b->fail_once_done = 1U;
                b->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_NACK_ERR : CCI2_IRQ_M1_Q0_NACK_ERR;
                return;
            }
        }
        b->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_REPORT : CCI2_IRQ_M1_Q0_REPORT;
    } else if (q == 1U) {
        b->cci_rx_lvl[i] = 1U;
        b->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_RD_DONE : CCI2_IRQ_M1_RD_DONE;
    }
}

static void sb_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakeSensorBus *b = (FakeSensorBus *)ctx;
    uint32_t i = bus_idx(region);
    if (off == CCI2_RESET_CMD) {
        b->cci_st[i] = CCI2_IRQ_RST_DONE_ACK;
        memset(b->cci_q_cnt[i], 0, sizeof(b->cci_q_cnt[i]));
        return;
    }
    if (off == CCI2_IRQ_CLEAR_0) {
        b->cci_st[i] &= ~val;
        return;
    }
    if (off == CCI2_HALT_REQ) {
        b->cci_st[i] |= CCI2_IRQ_M0_HALT_ACK | CCI2_IRQ_M1_HALT_ACK;
        return;
    }
    if (off == CCI2_QUEUE_START) {
        for (uint32_t m = 0U; m < 2U; m++) {
            for (uint32_t q = 0U; q < 2U; q++) {
                if (val & (1U << (m * 2U + q))) exec_queue(b, region, m, q);
            }
        }
        return;
    }
    for (uint32_t m = 0U; m < 2U; m++) {
        for (uint32_t q = 0U; q < 2U; q++) {
            if (off == CCI2_Q_LOAD_DATA(m, q)) {
                uint32_t *c = &b->cci_q_cnt[i][m][q];
                if (*c < 8U) b->cci_q_words[i][m][q][(*c)++] = val;
                return;
            }
        }
    }
}

static void sb_msleep(void *ctx, uint32_t ms) { ((FakeSensorBus *)ctx)->sleeps += ms; }

int main(void)
{
    assert(qcom_cam_board_select(QCOM_CAM_BOARD_SHENG) == 0);
    /* 1. Validate sensor descriptors and frame math */
    const QcomCamSensorDesc *rear  = qcom_cam_sensor_desc(QCOM_CAM_REAR_MAIN);
    const QcomCamSensorDesc *front = qcom_cam_sensor_desc(QCOM_CAM_FRONT);
    const QcomCamSensorDesc *depth = qcom_cam_sensor_desc(QCOM_CAM_REAR_DEPTH);
    assert(rear && front && depth);
    assert(qcom_cam_sensor_desc((QcomCamSensorId)99) == NULL);

    assert(rear->raw_width == 4080U && rear->raw_height == 2296U);
    assert(rear->raw_stride == 5104U && (rear->raw_stride % 16U) == 0U);
    assert(rear->raw_bytes == 11718784U);
    assert(rear->bayer_fmt == QCOM_CAM_BAYER_GRBG);
    assert(rear->cci_region == QCOM_CAM_REG_CCI0 && rear->cci_master == 1U && rear->i2c_addr7 == 0x10U);
    assert(rear->csiphy_id == 3U && rear->reset_gpio == SHENG_CAM_GPIO_RST_REAR);

    assert(front->raw_width == 3264U && front->raw_height == 1836U);
    assert(front->raw_stride == 4080U && (front->raw_stride % 16U) == 0U);
    assert(front->raw_bytes == 7490880U);
    assert(front->bayer_fmt == QCOM_CAM_BAYER_BGGR);
    assert(front->cci_region == QCOM_CAM_REG_CCI1 && front->cci_master == 1U && front->i2c_addr7 == 0x10U);
    assert(front->csiphy_id == 4U && front->reset_gpio == SHENG_CAM_GPIO_RST_FRONT);

    assert(depth->raw_width == 1600U && depth->raw_height == 1200U);
    assert(depth->raw_stride == 2000U && (depth->raw_stride % 16U) == 0U);
    assert(depth->i2c_addr7 == 0x3CU && depth->chip_id_reg == 0x0002U && depth->expected_chip_id == 0x002BU);

    /* 2. Register tables integrity */
    uint32_t s5_init = 0U, s5_mode = 0U, ov_init = 0U, ov_mode = 0U;
    const QcomCamSensorReg *t0 = qcom_cam_s5kjn1_init_regs(&s5_init);
    const QcomCamSensorReg *t1 = qcom_cam_s5kjn1_mode_regs(&s5_mode);
    const QcomCamSensorReg *t2 = qcom_cam_ov32d40_init_regs(&ov_init);
    const QcomCamSensorReg *t3 = qcom_cam_ov32d40_mode_regs(&ov_mode);
    assert(t0 && t1 && t2 && t3);
    assert(s5_init == 37U && s5_mode == 277U && ov_init == 811U && ov_mode == 54U);
    for (uint32_t i = 0; i < s5_init; i++) assert(t0[i].nbytes == 1U || t0[i].nbytes == 2U);
    for (uint32_t i = 0; i < s5_mode; i++) assert(t1[i].nbytes == 1U || t1[i].nbytes == 2U);
    for (uint32_t i = 0; i < ov_init; i++) assert(t2[i].nbytes == 1U || t2[i].nbytes == 2U);
    for (uint32_t i = 0; i < ov_mode; i++) assert(t3[i].nbytes == 1U || t3[i].nbytes == 2U);

    /* 3. Big-endian chip ID validation */
    const uint8_t jn1_ok[2] = { 0x38U, 0xE1U };
    const uint8_t jn1_bad[2] = { 0x38U, 0xE0U };
    const uint8_t ov_ok[3]  = { 0x56U, 0x32U, 0x44U };
    const uint8_t dep_ok[2] = { 0x00U, 0x2BU };
    assert(qcom_cam_parse_be_id(jn1_ok, 2U) == 0x38E1U);
    assert(qcom_cam_parse_be_id(ov_ok, 3U) == 0x563244U);
    assert(qcom_cam_parse_be_id(NULL, 2U) == 0U);
    assert(qcom_cam_parse_be_id(ov_ok, 5U) == 0U);
    assert(qcom_cam_sensor_validate_id(QCOM_CAM_REAR_MAIN, jn1_ok, 2U) == 0);
    assert(qcom_cam_sensor_validate_id(QCOM_CAM_REAR_MAIN, jn1_bad, 2U) == -2);
    assert(qcom_cam_sensor_validate_id(QCOM_CAM_REAR_MAIN, jn1_ok, 3U) == -1);
    assert(qcom_cam_sensor_validate_id(QCOM_CAM_FRONT, ov_ok, 3U) == 0);
    assert(qcom_cam_sensor_validate_id(QCOM_CAM_REAR_DEPTH, dep_ok, 2U) == 0);

    /* 4. Probe via CCI mock (Rear, Front, Depth, mismatch) */
    FakeSensorBus b;
    memset(&b, 0, sizeof(b));
    const QcomCamOps ops = { &b, sb_rd, sb_wr, NULL, sb_msleep, NULL, NULL, NULL, NULL };

    uint32_t id = 0U;
    memcpy(b.expect_id_bytes, jn1_ok, 2U);
    b.expect_id_len = 2U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_MAIN, &id) == 0U);
    assert(id == 0x38E1U);

    memcpy(b.expect_id_bytes, ov_ok, 3U);
    b.expect_id_len = 3U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_FRONT, &id) == 0U);
    assert(id == 0x563244U);

    memcpy(b.expect_id_bytes, dep_ok, 2U);
    b.expect_id_len = 2U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_DEPTH, &id) == 0U);
    assert(id == 0x002BU);

    memcpy(b.expect_id_bytes, jn1_bad, 2U);
    b.expect_id_len = 2U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_MAIN, &id) == 0xDEAD1000U);

    /* 5. Exposure / gain / stream-on / stream-off + retry path */
    memset(&b, 0, sizeof(b));
    uint32_t ok = 0U, ferr = 0U;
    assert(qcom_cam_sensor_start_stream(&ops, QCOM_CAM_REAR_MAIN, &ok, &ferr) == 0U);
    assert(ferr == 0U && ok == (s5_init + s5_mode));
    assert(b.sleeps == 17U); /* 6 + 11 ms */
    assert(b.wr_cnt > s5_init + s5_mode);
    assert(b.wrs[b.wr_cnt - 1U].reg == 0x0100U && b.wrs[b.wr_cnt - 1U].val == 1U);
    qcom_cam_sensor_stop_stream(&ops, QCOM_CAM_REAR_MAIN);
    assert(b.wrs[b.wr_cnt - 1U].reg == 0x0100U && b.wrs[b.wr_cnt - 1U].val == 0U);

    memset(&b, 0, sizeof(b));
    assert(qcom_cam_sensor_start_stream(&ops, QCOM_CAM_FRONT, &ok, &ferr) == 0U);
    assert(ferr == 0U && ok == (ov_init + ov_mode));
    assert(b.sleeps == 2U);
    assert(b.wrs[b.wr_cnt - 1U].reg == 0x0100U && b.wrs[b.wr_cnt - 1U].val == 1U);
    qcom_cam_sensor_stop_stream(&ops, QCOM_CAM_FRONT);
    assert(b.wrs[b.wr_cnt - 1U].reg == 0x0100U && b.wrs[b.wr_cnt - 1U].val == 0U);

    /* Single-entry retry verification */
    memset(&b, 0, sizeof(b));
    b.fail_once_idx = 2U;
    ok = 0U;
    uint32_t rerr = qcom_cam_sensor_write_table(&ops, rear, t0, 3U, &ok);
    assert(rerr != 0U && ok == 3U && b.fail_once_done == 1U);

    /* Exposure clamping & gain */
    memset(&b, 0, sizeof(b));
    assert(qcom_cam_sensor_set_exposure(&ops, QCOM_CAM_REAR_MAIN, 0x12345U) == 0U);
    assert(b.wrs[0].reg == 0x0202U && b.wrs[0].val == 0xFFFFU && b.wrs[0].nbytes == 2U);
    assert(qcom_cam_sensor_set_gain(&ops, QCOM_CAM_REAR_MAIN, 0x0123U) == 0U);
    assert(b.wrs[1].reg == 0x0204U && b.wrs[1].val == 0x0123U && b.wrs[1].nbytes == 2U);
    assert(qcom_cam_sensor_set_exposure(&ops, QCOM_CAM_FRONT, 0x01FFFFFFU) == 0U);
    assert(b.wrs[2].reg == 0x3500U && b.wrs[2].val == 0xFFU);
    assert(b.wrs[3].reg == 0x3501U && b.wrs[3].val == 0xFFU);
    assert(b.wrs[4].reg == 0x3502U && b.wrs[4].val == 0xFFU);
    assert(qcom_cam_sensor_set_gain(&ops, QCOM_CAM_FRONT, 0x0ABCU) == 0U);
    assert(b.wrs[5].reg == 0x3508U && b.wrs[5].val == 0x0AU);
    assert(b.wrs[6].reg == 0x3509U && b.wrs[6].val == 0xBCU);

    assert(qcom_cam_sensor_set_exposure(&ops, QCOM_CAM_REAR_DEPTH, 100U) == CCI2_ERR_BAD_ARG);
    assert(qcom_cam_sensor_set_gain(&ops, QCOM_CAM_REAR_DEPTH, 10U) == CCI2_ERR_BAD_ARG);
    assert(qcom_cam_sensor_start_stream(&ops, QCOM_CAM_REAR_DEPTH, &ok, &ferr) == CCI2_ERR_BAD_ARG);

    printf("PASS cam_sensor_host\n");
    return 0;
}
