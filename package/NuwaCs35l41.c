/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Dual Cirrus Logic CS35L41 speaker amplifiers on Xiaomi 13 Pro (nuwa):
 * QUP2 SE0 I2C (0x00880000, gpio0/gpio1), 0x40 (bottom, cirrus,right-channel-amp, reset gpio183, slot 1 / right)
 * and 0x42 (top/receiver, reset gpio182, slot 0 / left).
 * 16-bit stereo I2S from SECONDARY_MI2S_RX as clock slave with the internal DSP bypassed. Registers and values are 32-bit big-endian. */
#include "NuwaCs35l41.h"

#define CS41_DEVID                0x00000000u
#define CS41_REVID                0x00000004u
#define CS41_SFT_RESET            0x00000020u
#define CS41_TEST_KEY_CTL         0x00000040u
#define CS41_PWR_CTRL1            0x00002014u
#define CS41_PWR_CTRL2            0x00002018u
#define CS41_GPIO_PAD_CONTROL     0x0000242Cu
#define CS41_PLL_CLK_CTRL         0x00002C04u
#define CS41_GLOBAL_CLK_CTRL      0x00002C0Cu
#define CS41_TST_FS_MON0          0x00002D10u
#define CS41_BSTCVRT_PEAK_CUR     0x00003808u
#define CS41_BSTCVRT_COEFF        0x00003810u
#define CS41_BSTCVRT_SLOPE        0x00003814u
#define CS41_BSTCVRT_DCM_CTRL     0x0000381Cu
#define CS41_VIMON_SPKMON_RESYNC  0x00004100u
#define CS41_VPVBST_FS_SEL        0x00004400u
#define CS41_SP_ENABLES           0x00004800u
#define CS41_SP_FORMAT            0x00004808u
#define CS41_SP_HIZ_CTRL          0x0000480Cu
#define CS41_SP_FRAME_RX_SLOT     0x00004820u
#define CS41_SP_RX_WL             0x00004840u
#define CS41_DAC_PCM1_SRC         0x00004C00u
#define CS41_ASP_TX3_SRC          0x00004C28u
#define CS41_ASP_TX4_SRC          0x00004C2Cu
#define CS41_AMP_DIG_VOL_CTRL     0x00006000u
#define CS41_AMP_GAIN_CTRL        0x00006C04u
#define CS41_IRQ1_STATUS1         0x00010010u
#define CS41_IRQ1_STATUS3         0x00010018u
#define CS41_IRQ1_STATUS4         0x0001001Cu
#define CS41_IRQ1_MASK1           0x00010110u
#define CS41_IRQ1_MASK2           0x00010114u
#define CS41_IRQ1_MASK3           0x00010118u
#define CS41_IRQ1_MASK4           0x0001011Cu
#define CS41_DSP1_CCM_CORE        0x02BC1000u
#define CS41_DSP1_XM_ACCEL_PL0    0x02BC2020u
#define CS41_DSP1_YM_ACCEL_PL0    0x02BC20E0u

#define CS41_PUP_DONE             0x01000000u
#define CS41_PDN_DONE             0x00800000u

typedef struct {Cs35Step *p; unsigned n;} P;
static void w(P *p, uint32_t reg, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Write, reg, 0, value};}
static void u(P *p, uint32_t reg, uint32_t mask, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Update, reg, mask, value & mask};}
static void r(P *p, uint32_t reg) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Read, reg, 0, 0};}
static void d(P *p, uint32_t ms) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35DelayMs, 0, 0, ms};}
static void unlock(P *p) {w(p, CS41_TEST_KEY_CTL, 0x00000055u); w(p, CS41_TEST_KEY_CTL, 0x000000AAu);}
static void lock(P *p) {w(p, CS41_TEST_KEY_CTL, 0x000000CCu); w(p, CS41_TEST_KEY_CTL, 0x00000033u);}

unsigned cs35_init_program(Cs35Step *out, unsigned slot)
{
    P p = {out, 0};
    /* Keep DEVID/REVID at step 0/1 so AudioProbe first-read retry runs before SFT_RESET and reads[0..1] match IDs. */
    r(&p, CS41_DEVID);
    r(&p, CS41_REVID);
    w(&p, CS41_SFT_RESET, 0x5A000000u);
    d(&p, 20);
    r(&p, CS41_IRQ1_STATUS4);
    r(&p, CS41_IRQ1_STATUS3);
    /* cs35l41_revb0/revb2_errata_patch, then DSP core held off. */
    unlock(&p);
    w(&p, CS41_VIMON_SPKMON_RESYNC, 0u);
    w(&p, 0x00004310u, 0u);
    w(&p, CS41_VPVBST_FS_SEL, 0u);
    w(&p, CS41_BSTCVRT_DCM_CTRL, 0x00000051u);
    w(&p, CS41_DSP1_YM_ACCEL_PL0, 0u);
    w(&p, CS41_DSP1_XM_ACCEL_PL0, 0u);
    w(&p, CS41_PWR_CTRL2, 0u);
    w(&p, CS41_AMP_GAIN_CTRL, 0u);
    w(&p, CS41_ASP_TX3_SRC, 0u);
    w(&p, CS41_ASP_TX4_SRC, 0u);
    w(&p, CS41_DSP1_CCM_CORE, 0u);
    lock(&p);
    /* Mask IRQs; driver polls status registers over I2C. */
    w(&p, CS41_IRQ1_MASK1, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK2, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK3, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK4, 0xffffffffu);
    /* DTS boost config: internal boost, 1000 nH, 15 uF, 4000 mA peak ((4000-1600)/50 + 0x10 = 0x40), BST_EN 2. */
    u(&p, CS41_BSTCVRT_COEFF, 0x0000ffffu, 0x00002424u);
    u(&p, CS41_BSTCVRT_SLOPE, 0x0000ff03u, 0x00007500u);
    u(&p, CS41_BSTCVRT_PEAK_CUR, 0x0000007fu, 0x00000040u);
    u(&p, CS41_PWR_CTRL2, 0x00000030u, 2u << 4);
    /* DTS asp-sdout-hiz=3, gpio2-src-select=4 (push-pull active low INT). */
    u(&p, CS41_SP_HIZ_CTRL, 0x00000003u, 0x00000003u);
    u(&p, CS41_GPIO_PAD_CONTROL, 0x07000000u, 4u << 24);
    /* Serial port: I2S (fmt=2), SCLK/LRCLK slave, 16-bit slots & word length, 48 kHz (0x03). */
    u(&p, CS41_SP_FORMAT, 0xff000000u | 0x0755u, (16u << 24) | (2u << 8));
    u(&p, CS41_SP_RX_WL, 0x0000003fu, 16u);
    u(&p, CS41_GLOBAL_CLK_CTRL, 0x0000001fu, 0x03u);
    /* PLL lock to 1.536 MHz BCLK (sel=0, freq=0x1B); FS monitor 52 / 84. */
    u(&p, CS41_PLL_CLK_CTRL, 0x00000800u, 0x00000800u);
    u(&p, CS41_PLL_CLK_CTRL, 0x000007e0u, 0x1bu << 5);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000010u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000007u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000800u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000010u, 0x00000010u);
    w(&p, CS41_TST_FS_MON0, 52u | (84u << 12));
    /* Bypass DSP: ASP RX1 -> DACPCM1, channel slot, analog gain, 0 dB digital volume. */
    u(&p, CS41_DAC_PCM1_SRC, 0x0000007fu, 0x08u);
    u(&p, CS41_SP_FRAME_RX_SLOT, 0x0000003fu, slot);
    u(&p, CS41_AMP_GAIN_CTRL, 0x000003e0u, CS35_GAIN_DB << 5);
    u(&p, CS41_AMP_DIG_VOL_CTRL, 0x000007ffu << 3, 0u);
    return p.n;
}

unsigned cs35_power_up_program(Cs35Step *out)
{
    P p = {out, 0};
    u(&p, CS41_SP_ENABLES, 1u << 16, 1u << 16);
    unlock(&p);
    w(&p, 0x00002084u, 0x002F1AA0u);
    lock(&p);
    u(&p, CS41_PWR_CTRL1, 1u, 1u);
    d(&p, 5);
    r(&p, CS41_IRQ1_STATUS1);
    w(&p, CS41_IRQ1_STATUS1, CS41_PUP_DONE);
    u(&p, CS41_PWR_CTRL2, 1u, 1u);
    return p.n;
}

unsigned cs35_power_down_program(Cs35Step *out)
{
    P p = {out, 0};
    u(&p, CS41_PWR_CTRL2, 1u, 0u);
    u(&p, CS41_PWR_CTRL1, 1u, 0u);
    d(&p, 5);
    r(&p, CS41_IRQ1_STATUS1);
    w(&p, CS41_IRQ1_STATUS1, CS41_PDN_DONE);
    unlock(&p);
    w(&p, 0x00002084u, 0x002F1AA3u);
    lock(&p);
    u(&p, CS41_SP_ENABLES, 1u << 16, 0u);
    return p.n;
}

unsigned cs35_status_program(Cs35Step *out)
{
    P p = {out, 0};
    r(&p, CS41_IRQ1_STATUS1);
    r(&p, CS41_IRQ1_STATUS3);
    w(&p, CS41_IRQ1_STATUS1, 0xffffffffu);
    w(&p, CS41_IRQ1_STATUS3, 0xffffffffu);
    return p.n;
}

void cs35_run_start(Cs35Run *r, const Cs35Step *steps, unsigned count)
{
    r->steps = steps; r->count = count; r->index = 0; r->phase = 0; r->read_count = 0; r->pending = 0;
    for (unsigned i = 0; i < 4; ++i) r->reads[i] = 0;
}

static void be32(uint8_t *b, uint32_t v) {b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v;}

int cs35_run_next(Cs35Run *r, Cs35Action *a)
{
    a->length = a->read_length = a->delay_ms = 0;
    if (r->index >= r->count) return Cs35Finished;
    const Cs35Step *s = &r->steps[r->index];
    if (r->phase == 4) {
        be32(a->bytes, s->reg); be32(a->bytes + 4, r->pending); a->length = 8;
        r->phase = 2;
        return Cs35Transfer;
    }
    switch (s->op) {
    case Cs35DelayMs:
        a->delay_ms = s->value;
        r->index++;
        return Cs35Wait;
    case Cs35Write:
        be32(a->bytes, s->reg); be32(a->bytes + 4, s->value); a->length = 8;
        r->phase = 2;
        return Cs35Transfer;
    case Cs35Update:
    case Cs35Read:
        be32(a->bytes, s->reg); a->length = 4; a->read_length = 4;
        r->phase = s->op == Cs35Update ? 1 : 3;
        return Cs35Transfer;
    default:
        r->index = r->count;
        return Cs35Finished;
    }
}

void cs35_run_result(Cs35Run *r, uint32_t value)
{
    if (r->index >= r->count) return;
    const Cs35Step *s = &r->steps[r->index];
    if (r->phase == 1) {
        r->pending = (value & ~s->mask) | s->value;
        if (r->pending == value) {r->phase = 0; r->index++;} else r->phase = 4;
        return;
    }
    if (r->phase == 3 && r->read_count < 4) r->reads[r->read_count++] = value;
    r->phase = 0;
    r->index++;
}

unsigned cs35_gain_program(Cs35Step *out, unsigned gain_db)
{
    if (!out || gain_db > 20u) return 0u;
    P p = {out, 0};
    u(&p, CS41_AMP_GAIN_CTRL, 0x000003e0u, gain_db << 5);
    return p.n;
}
