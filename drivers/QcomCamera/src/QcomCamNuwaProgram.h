/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Included only by QcomCamSensor.c. Delays apply after the indexed transaction. */
typedef struct { uint16_t index, us; } NuwaDelay;
#include "QcomCamNuwaModes.h"

typedef struct {
    const QcomCamSensorReg *regs;
    uint32_t count;
    const NuwaDelay *delays;
    uint32_t delay_count;
} NuwaSequence;

typedef struct { NuwaSequence init, mode, on, off; } NuwaProgram;
#define NUWA_COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))
#define SEQ(a) { a, NUWA_COUNT(a), NULL, 0U }
#define TIMED(a) { a, NUWA_COUNT(a), a##Delays, NUWA_COUNT(a##Delays) }
static const NuwaSequence kFrontGateway = SEQ(kNuwaFrontPre);
static const NuwaProgram kNuwaPrograms[] = {
    [QCOM_CAM_REAR_MAIN] = { SEQ(kNuwaWideInit), SEQ(kNuwaWideMode), SEQ(kNuwaWideOn), SEQ(kNuwaWideOff) },
    [QCOM_CAM_FRONT] = { SEQ(kNuwaFrontInit), SEQ(kNuwaFrontMode), SEQ(kNuwaFrontOn), SEQ(kNuwaFrontOff) },
    [QCOM_CAM_REAR_TELE] = { TIMED(kNuwaTeleInit), SEQ(kNuwaTeleMode), SEQ(kNuwaTeleOn), TIMED(kNuwaTeleOff) },
    [QCOM_CAM_REAR_ULTRA] = { TIMED(kNuwaUltraInit), SEQ(kNuwaUltraMode), TIMED(kNuwaUltraOn), TIMED(kNuwaUltraOff) },
};
#undef SEQ
#undef TIMED
#undef NUWA_COUNT

/* No replay after a NACK: 0x6f12 advances the internal address on the JN1.
 * A partial write must abort and go through the power-off path. */
static uint32_t nuwa_write_sequence(const QcomCamOps *ops, const QcomCamSensorDesc *d,
                                    uint8_t addr, const NuwaSequence *seq, uint32_t *ok)
{
    uint32_t next = 0;
    for (uint32_t i = 0; i < seq->count; ++i) {
        const QcomCamSensorReg *r = &seq->regs[i];
        uint32_t rc = qcom_cam_cci_write_reg(ops, d->cci_region, d->cci_master, addr,
                                             r->reg, r->val, r->nbytes);
        if (rc) return rc;
        if (ok) ++*ok;
        if (next < seq->delay_count && seq->delays[next].index == i) {
            const uint32_t us = seq->delays[next++].us;
            if (us >= 1000U && ops->msleep) ops->msleep(ops->ctx, (us + 999U) / 1000U);
            else if (ops->udelay) ops->udelay(ops->ctx, us);
            else return CCI2_ERR_BAD_ARG;
        }
    }
    return 0;
}

static uint32_t nuwa_program_sensor(const QcomCamOps *ops, const QcomCamSensorDesc *d, uint32_t *ok)
{
    const NuwaProgram *p = &kNuwaPrograms[d->id];
    uint32_t rc = nuwa_write_sequence(ops, d, d->i2c_addr7, &p->init, ok);
    if (!rc) rc = nuwa_write_sequence(ops, d, d->i2c_addr7, &p->mode, ok);
    if (!rc) rc = nuwa_write_sequence(ops, d, d->i2c_addr7, &p->on, ok);
    return rc;
}
