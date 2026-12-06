/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Dual Cirrus Logic CS35L41 speaker amplifiers on Xiaomi 13 Pro (nuwa):
 * QUP2 SE0 I2C (0x00880000, gpio0/gpio1), 0x40 (bottom, reset gpio183, slot 0) and 0x42 (top, reset gpio182, slot 1).
 * 16-bit stereo I2S from SECONDARY_MI2S_RX as clock slave with the internal DSP bypassed. Registers and values are 32-bit big-endian. */
#include "ShengCs35l43.h"

#define CS41_DEVID            0x0000000u
#define CS41_REVID            0x0000004u
#define CS41_TEST_KEY_CTL     0x0000040u
#define CS41_PWR_CTRL1        0x0002014u
#define CS41_PWR_CTRL2        0x0002018u
#define CS41_GPIO_PAD_CONTROL 0x000242Cu
#define CS41_PLL_CLK_CTRL     0x0002C04u
#define CS41_GLOBAL_CLK_CTRL  0x0002C0Cu
#define CS41_BSTCVRT_PEAK_CUR 0x0003808u
#define CS41_BSTCVRT_COEFF    0x0003810u
#define CS41_BSTCVRT_SLOPE    0x0003814u
#define CS41_BSTCVRT_DCM_CTRL 0x000381Cu
#define CS41_SP_ENABLES       0x0004800u
#define CS41_SP_FORMAT        0x0004808u
#define CS41_SP_HIZ_CTRL      0x000480Cu
#define CS41_SP_FRAME_RX_SLOT 0x0004820u
#define CS41_SP_RX_WL         0x0004840u
#define CS41_DAC_PCM1_SRC     0x0004C00u
#define CS41_AMP_DIG_VOL_CTRL 0x0006000u
#define CS41_AMP_GAIN_CTRL    0x0006C04u
#define CS41_IRQ1_STATUS1     0x0010010u
#define CS41_IRQ1_STATUS3     0x0010018u
#define CS41_IRQ1_MASK1       0x0010110u
#define CS41_IRQ1_MASK2       0x0010114u
#define CS41_IRQ1_MASK3       0x0010118u
#define CS41_IRQ1_MASK4       0x001011Cu
#define CS41_GPIO2_CTRL1      0x001100Cu
#define CS41_DSP1_CCM_CORE    0x2BC1000u

typedef struct {Cs35Step *p; unsigned n;} P;
static void w(P *p, uint32_t reg, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Write, reg, 0, value};}
static void u(P *p, uint32_t reg, uint32_t mask, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Update, reg, mask, value & mask};}
static void r(P *p, uint32_t reg) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Read, reg, 0, 0};}
static void d(P *p, uint32_t ms) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35DelayMs, 0, 0, ms};}

unsigned cs35_init_program(Cs35Step *out, unsigned slot)
{
    P p = {out, 0};
    r(&p, CS41_DEVID);
    r(&p, CS41_REVID);
    /* CS35L41 revB2 errata & DSP bypass (CCM core off). */
    w(&p, CS41_TEST_KEY_CTL, 0x00000055u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000AAu);
    w(&p, CS41_PWR_CTRL2, 0x00000000u);
    w(&p, CS41_AMP_GAIN_CTRL, 0x00000000u);
    w(&p, CS41_BSTCVRT_DCM_CTRL, 0x00000051u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000CCu);
    w(&p, CS41_TEST_KEY_CTL, 0x00000033u);
    w(&p, CS41_DSP1_CCM_CORE, 0x00000000u);
    /* Mask IRQs; driver polls status registers over I2C. */
    w(&p, CS41_IRQ1_MASK1, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK2, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK3, 0xffffffffu);
    w(&p, CS41_IRQ1_MASK4, 0xffffffffu);
    /* DTS boost config: internal boost, 1000 nH (idx 0), 15 uF (range 0), 4000 mA peak ((4000-1600)/50 + 0x10 = 0x40). */
    u(&p, CS41_BSTCVRT_COEFF, 0x0000ffffu, 0x00002424u);
    u(&p, CS41_BSTCVRT_SLOPE, 0x0000ff03u, 0x00007500u);
    u(&p, CS41_BSTCVRT_PEAK_CUR, 0x0000007fu, 0x00000040u);
    u(&p, CS41_PWR_CTRL2, 0x00000030u, 0x00000020u);
    /* DTS asp-sdout-hiz=3, gpio2-output-enable, gpio2-src-select=4 (push-pull active low INT). */
    u(&p, CS41_SP_HIZ_CTRL, 0x00000003u, 0x00000003u);
    u(&p, CS41_GPIO2_CTRL1, 0x80001000u, 0x00000000u);
    u(&p, CS41_GPIO_PAD_CONTROL, 0x07000000u, 4u << 24);
    /* Serial port: I2S (fmt=2), SCLK/LRCLK slave, 16-bit slots & word length, 48 kHz (0x03). */
    u(&p, CS41_SP_FORMAT, 0xff000755u, (16u << 24) | (2u << 8));
    u(&p, CS41_SP_RX_WL, 0x0000003fu, 16u);
    u(&p, CS41_GLOBAL_CLK_CTRL, 0x0000001fu, 0x03u);
    /* PLL lock to 1.536 MHz BCLK (sel=0, freq=0x1B). */
    u(&p, CS41_PLL_CLK_CTRL, 0x00000800u, 0x00000800u);
    u(&p, CS41_PLL_CLK_CTRL, 0x000007e0u, 0x1bu << 5);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000010u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000007u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000800u, 0x00000000u);
    u(&p, CS41_PLL_CLK_CTRL, 0x00000010u, 0x00000010u);
    /* Bypass DSP: ASP RX1 -> DACPCM1, channel slot, analog gain, 0 dB PCM / 4 ms soft ramp. */
    u(&p, CS41_DAC_PCM1_SRC, 0x0000003fu, 0x08u);
    u(&p, CS41_SP_FRAME_RX_SLOT, 0x0000003fu, slot);
    u(&p, CS41_AMP_GAIN_CTRL, 0x000003e0u, CS35_GAIN_DB << 5);
    u(&p, CS41_AMP_DIG_VOL_CTRL, 0x00003fffu, 4u);
    return p.n;
}

unsigned cs35_power_up_program(Cs35Step *out)
{
    P p = {out, 0};
    u(&p, CS41_SP_ENABLES, 1u << 16, 1u << 16);
    u(&p, CS41_PWR_CTRL2, 0x00000031u, 0x00000021u);
    w(&p, CS41_TEST_KEY_CTL, 0x00000055u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000AAu);
    w(&p, 0x0002084u, 0x002F1AA0u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000CCu);
    w(&p, CS41_TEST_KEY_CTL, 0x00000033u);
    w(&p, CS41_PWR_CTRL1, 0x00000001u);
    return p.n;
}

unsigned cs35_power_down_program(Cs35Step *out)
{
    P p = {out, 0};
    w(&p, CS41_PWR_CTRL1, 0x00000000u);
    d(&p, 3);
    w(&p, CS41_TEST_KEY_CTL, 0x00000055u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000AAu);
    w(&p, 0x0002084u, 0x002F1AA3u);
    w(&p, CS41_TEST_KEY_CTL, 0x000000CCu);
    w(&p, CS41_TEST_KEY_CTL, 0x00000033u);
    u(&p, CS41_PWR_CTRL2, 0x00000001u, 0x00000000u);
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
