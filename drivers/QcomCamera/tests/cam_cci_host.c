/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamCci.h"

typedef struct {
    uint32_t loaded[2][2][16];
    uint32_t cur_cnt[2][2];
    uint32_t exec_cnt[2][2];
    uint32_t irq_status;
    uint32_t scl[2], sda0[2], sda1[2], sda2[2], misc[2];
    uint32_t rd_words[4];
    uint32_t rd_level;
    uint32_t rd_idx;
    int      inject_nack_once;
    uint32_t halt_cnt;
    uint32_t rst_cnt;
} FakeCci;

static uint32_t cci_rd(void *ctx, uint32_t region, uint32_t off)
{
    (void)region;
    FakeCci *c = (FakeCci *)ctx;
    if (off == CCI2_HW_VERSION) return 0x01040000U;
    if (off == CCI2_IRQ_STATUS_0) return c->irq_status;
    for (uint32_t m = 0; m < 2U; m++) {
        if (off == CCI2_READ_BUF_LEVEL(m)) return c->rd_level;
        if (off == CCI2_READ_DATA(m)) {
            uint32_t w = (c->rd_idx < 4U) ? c->rd_words[c->rd_idx++] : 0U;
            if (c->rd_level > 0U) c->rd_level--;
            return w;
        }
        for (uint32_t q = 0; q < 2U; q++) {
            if (off == CCI2_Q_CUR_WORD_CNT(m, q)) return c->cur_cnt[m][q];
        }
    }
    return 0U;
}

static void cci_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    (void)region;
    FakeCci *c = (FakeCci *)ctx;
    if (off == CCI2_RESET_CMD) {
        c->rst_cnt++;
        c->irq_status |= CCI2_IRQ_RST_DONE_ACK;
        c->cur_cnt[0][0] = c->cur_cnt[0][1] = c->cur_cnt[1][0] = c->cur_cnt[1][1] = 0U;
        return;
    }
    if (off == CCI2_IRQ_CLEAR_0) { c->irq_status &= ~val; return; }
    if (off == CCI2_HALT_REQ) { c->halt_cnt++; return; }
    if (off == CCI2_QUEUE_START) {
        for (uint32_t m = 0; m < 2U; m++) {
            for (uint32_t q = 0; q < 2U; q++) {
                if (val & (1U << (m * 2U + q))) {
                    if (c->inject_nack_once) {
                        c->inject_nack_once = 0;
                        c->irq_status = (m == 0U) ? CCI2_IRQ_M0_Q0_NACK_ERR : CCI2_IRQ_M1_Q0_NACK_ERR;
                    } else if (q == 0U) {
                        c->irq_status = (m == 0U) ? CCI2_IRQ_M0_Q0_REPORT : CCI2_IRQ_M1_Q0_REPORT;
                    } else {
                        c->irq_status = (m == 0U) ? CCI2_IRQ_M0_RD_DONE : CCI2_IRQ_M1_RD_DONE;
                    }
                    c->cur_cnt[m][q] = 0U;
                }
            }
        }
        return;
    }
    for (uint32_t m = 0; m < 2U; m++) {
        if (off == CCI2_SCL_CTL(m))   { c->scl[m]  = val; return; }
        if (off == CCI2_SDA_CTL_0(m)) { c->sda0[m] = val; return; }
        if (off == CCI2_SDA_CTL_1(m)) { c->sda1[m] = val; return; }
        if (off == CCI2_SDA_CTL_2(m)) { c->sda2[m] = val; return; }
        if (off == CCI2_MISC_CTL(m))  { c->misc[m] = val; return; }
        for (uint32_t q = 0; q < 2U; q++) {
            if (off == CCI2_Q_LOAD_DATA(m, q) && c->cur_cnt[m][q] < 16U) {
                c->loaded[m][q][c->cur_cnt[m][q]++] = val;
                return;
            }
            if (off == CCI2_Q_EXEC_WORD_CNT(m, q)) { c->exec_cnt[m][q] = val; return; }
        }
    }
}

int main(void)
{
    /* 1. Verify exact Linux i2c-qcom-cci.c timing entries */
    const QcomCamCciTiming *t37_fast = qcom_cam_cci_timing(1, QCOM_CAM_CCI_FAST);
    assert(t37_fast->thigh == 38 && t37_fast->tlow == 56 && t37_fast->tbuf == 62 && t37_fast->tsp == 3);
    const QcomCamCciTiming *t37_fp = qcom_cam_cci_timing(1, QCOM_CAM_CCI_FAST_PLUS);
    assert(t37_fp->thigh == 16 && t37_fp->tlow == 22 && t37_fp->tbuf == 24);
    const QcomCamCciTiming *t19_fast = qcom_cam_cci_timing(0, QCOM_CAM_CCI_FAST);
    assert(t19_fast->thigh == 20 && t19_fast->tlow == 28 && t19_fast->tbuf == 32);

    /* 2. Queue encoder bounds & opcodes */
    uint32_t w[5];
    uint8_t payload[4] = { 0x02, 0x04, 0x00, 0xC0 };
    assert(qcom_cam_cci_encode_write(0x10U, payload, 4U, w) == 4U);
    assert(w[0] == (CCI2_OP_SET_PARAM | (0x10U << 4)));
    assert((w[1] & 0xFFU) == (CCI2_OP_WRITE | (4U << 4)));
    assert(((w[1] >> 8) & 0xFFU) == 0x02U);
    assert(w[3] == (CCI2_OP_REPORT | CCI2_REPORT_IRQ_EN));
    assert(qcom_cam_cci_encode_write(0x10U, payload, 0U, w) == 0U);
    assert(qcom_cam_cci_encode_write(0x10U, payload, 12U, w) == 0U);
    assert(qcom_cam_cci_encode_write(0x80U, payload, 2U, w) == 0U);

    uint32_t rw[2];
    assert(qcom_cam_cci_encode_read(0x10U, 3U, rw) == 2U);
    assert(rw[1] == (CCI2_OP_READ | (3U << 4)));
    assert(qcom_cam_cci_encode_read(0x10U, 13U, rw) == 0U);

    /* 3. Reset, reg16 read with dummy byte 0 strip (OV32D40 3-byte ID 0x563244) */
    FakeCci fc;
    memset(&fc, 0, sizeof(fc));
    const QcomCamOps ops = { &fc, cci_rd, cci_wr, NULL, NULL, NULL, NULL, NULL, NULL };
    assert(qcom_cam_cci_reset_init(&ops, QCOM_CAM_REG_CCI1, 1, QCOM_CAM_CCI_FAST) == 1);
    assert(fc.scl[0] == ((38U << 16) | 56U) && fc.scl[1] == ((38U << 16) | 56U));

    fc.rd_words[0] = 0x443256AAU; /* byte 0 (0xAA) = dummy status, bytes 1..3 = 0x56, 0x32, 0x44 */
    fc.rd_level = 1U;
    fc.rd_idx = 0U;
    uint8_t id[3] = {0};
    assert(qcom_cam_cci_read_reg(&ops, QCOM_CAM_REG_CCI1, 1U, 0x10U, 0x300AU, 2U, id, 3U) == 0U);
    assert(id[0] == 0x56U && id[1] == 0x32U && id[2] == 0x44U);

    /* 4. NACK error triggers halt + master reset recovery */
    fc.inject_nack_once = 1;
    uint32_t err = qcom_cam_cci_write_reg(&ops, QCOM_CAM_REG_CCI0, 1U, 0x10U, 0x0202U, 0x0600U, 2U);
    assert(err == CCI2_IRQ_M1_Q0_NACK_ERR);
    assert(fc.halt_cnt == 1U && fc.rst_cnt == 2U);

    printf("PASS cam_cci_host\n");
    return 0;
}
