/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Compact, zero-PII diagnostic snapshot for SDX70 UIM/DMS/TFTP/radio bring-up.
 * Contains only numeric QMI state enums, counters, skip reasons, and modem EFS
 * config filenames. Never stores AIDs, ICCIDs, IMSIs, EIDs, or MSISDNs.
 */
#ifndef QCOM_SDX70_DIAG_H
#define QCOM_SDX70_DIAG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SDX70_DIAG_TFTP_MISSES_MAX  8u
#define QCOM_SDX70_DIAG_TFTP_HITS_MAX    8u
#define QCOM_SDX70_DIAG_TFTP_PATH_MAX    128u
#define QCOM_SDX70_DIAG_REASON_MAX       24u
#define QCOM_SDX70_DIAG_CRASH_MAX        256u

struct QcomSdx70DiagCard {
    int32_t card_state;   /* QMI UIM card_state (0=absent,1=present,2=err,3=restricted), -1=missing */
    int32_t error_code;   /* QMI UIM error_code, -1=missing */
    int32_t num_apps;     /* 0..8, -1=missing */
    int32_t upin_state;   /* QMI UIM upin_state, -1=missing */
    int32_t pin1_state;   /* USIM pin1_state (from MarbleUsimView), -1=missing */
    int32_t app0_type;    /* app 0 type (2=USIM,4=CSIM,5=ISIM), -1=missing */
    int32_t app0_state;   /* app 0 state (1=detected,2=pin,3=puk,4=perso,7=ready), -1=missing */
    int32_t app1_type;    /* app 1 type, -1=missing */
    int32_t app1_state;   /* app 1 state, -1=missing */
    int32_t sim_state;    /* MarbleSimState (0..8: 3=Waiting, 8=Ready) */
    int32_t sim_sub;      /* 0=none, 1=primary GW, 2=secondary GW */
};

struct QcomSdx70Diag {
    uint8_t dirty;
    uint8_t uim_valid;
    uint8_t uim_ready_any;
    uint8_t uim_ready_pri;
    uint8_t uim_ready_sec;
    uint8_t secondary_only;
    uint8_t sim_ready_mask;
    uint8_t online_enabled;

    uint32_t num_cards;
    uint32_t gw0_idx;     /* 0xffff when unbound */
    uint32_t gw1_idx;     /* 0xffff when unbound */
    uint32_t c1x0_idx;    /* 0xffff when unbound */
    uint32_t c1x1_idx;    /* 0xffff when unbound */
    struct QcomSdx70DiagCard card[2];

    uint32_t slot_count;
    uint8_t slot_presence[2];
    uint8_t slot_active[2];
    uint8_t slot_logical[2];
    uint16_t route[2];
    int32_t slot_rc;

    int32_t dms_mode;
    int32_t dms_off_reason;
    int32_t dms_hw_restricted;
    int32_t dms_rc;
    int32_t uim_rc;

    uint32_t uim_ok;
    uint32_t uim_bad;
    uint32_t dms_tx;
    uint32_t dms_rx;
    uint32_t uim_tx;
    uint32_t uim_rx;

    uint32_t uim_prov_tx;
    uint32_t uim_prov_rx;
    int32_t uim_prov_rc;
    int32_t uim_prov_slot;
    int32_t uim_prov_mode;

    int32_t online_attempts;
    int32_t online_last_rc;
    uint8_t ipa_notify_ready;
    uint8_t admitted;
    uint8_t powered;
    uint8_t abp_reset;
    uint32_t radio_seconds;

    char radio_skip_reason[QCOM_SDX70_DIAG_REASON_MAX];

    uint32_t slave_state;
    uint32_t glink_up;
    uint32_t glink_broken;
    uint32_t txq_count;
    int32_t last_glink_send_rc;
    uint32_t glink_rx_messages;
    uint32_t glink_tx_messages;
    uint32_t glink_dropped;
    uint32_t smp2p_val;
    uint32_t smp2p_transitions;
    char mpss_crash[QCOM_SDX70_DIAG_CRASH_MAX];

    uint32_t wan_st;
    uint32_t wan_err;
    uint32_t wan_rx;
    uint32_t wan_tx;
    uint32_t wan_gsi_glob;
    uint32_t wan_gsi_err;
    uint32_t wan_reg_off;
    uint32_t wan_reg_got;

    int32_t smmu_bank;
    uint32_t smmu_fsr;
    uint32_t smmu_fsyndr0;
    uint32_t smmu_far_lo;
    uint32_t smmu_far_hi;
    uint32_t smmu_faults;
    int32_t smmu_uc_slot;
    uint32_t smmu_uc_smr;
    uint32_t smmu_uc_s2cr;
    uint32_t smmu_uc_matches;

    uint32_t ipa_smp2p_in;
    uint32_t ipa_smp2p_out;
    uint32_t ipa_hw_valid; /* bit 0: irq_stts captured, bit 1: gsi_glob/err captured */
    uint32_t ipa_irq_stts;
    uint32_t ipa_gsi_glob;
    uint32_t ipa_gsi_err;

    uint32_t rmtfs_opens;
    uint32_t rmtfs_reads;
    uint32_t rmtfs_writes;
    uint32_t rmtfs_errors;

    uint32_t tftp_rrq;
    uint32_t tftp_wrq;
    uint32_t tftp_unlink;
    uint32_t tftp_err;
    uint32_t tftp_opt_mask;

    uint32_t tftp_hits;
    uint32_t tftp_misses;
    int32_t tftp_last_miss_rc;
    uint32_t tftp_hit_count;
    char tftp_hit_paths[QCOM_SDX70_DIAG_TFTP_HITS_MAX][QCOM_SDX70_DIAG_TFTP_PATH_MAX];
    uint32_t tftp_miss_count;
    int32_t tftp_miss_rcs[QCOM_SDX70_DIAG_TFTP_MISSES_MAX];
    char tftp_miss_paths[QCOM_SDX70_DIAG_TFTP_MISSES_MAX][QCOM_SDX70_DIAG_TFTP_PATH_MAX];
};

static inline void qcom_sdx70_diag_clear_card(struct QcomSdx70DiagCard *c)
{
    c->card_state = -1;
    c->error_code = -1;
    c->num_apps = -1;
    c->upin_state = -1;
    c->pin1_state = -1;
    c->app0_type = -1;
    c->app0_state = -1;
    c->app1_type = -1;
    c->app1_state = -1;
    c->sim_state = 0;
    c->sim_sub = 0;
}

static inline void qcom_sdx70_diag_init(struct QcomSdx70Diag *d)
{
    if (!d) return;
    unsigned char *p = (unsigned char *)d;
    for (size_t i = 0; i < sizeof(*d); ++i) p[i] = 0u;
    d->gw0_idx = 0xffffu;
    d->gw1_idx = 0xffffu;
    d->c1x0_idx = 0xffffu;
    d->c1x1_idx = 0xffffu;
    qcom_sdx70_diag_clear_card(&d->card[0]);
    qcom_sdx70_diag_clear_card(&d->card[1]);
    d->dms_mode = -1;
    d->dms_off_reason = -1;
    d->dms_hw_restricted = -1;
    d->dms_rc = -1;
    d->uim_rc = -1;
    d->slot_rc = -1;
    d->uim_prov_rc = -1;
    d->uim_prov_slot = 0;
    d->uim_prov_mode = -1;
    d->smmu_bank = -1;
    d->smmu_uc_slot = -1;
}

static inline int qcom_sdx70_diag_streq(const char *a, const char *b)
{
    size_t i = 0u;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return 0;
        ++i;
    }
    return a[i] == b[i];
}

static inline int qcom_sdx70_diag_copy_ascii(char *dst, size_t cap, const char *src)
{
    if (!dst || !cap) return 0;
    const char *s = src ? src : "";
    int changed = 0;
    size_t i = 0u;
    for (; i + 1u < cap && s[i]; ++i) {
        const unsigned char ch = (unsigned char)s[i];
        const char out = (ch >= 0x20u && ch <= 0x7eu) ? (char)ch : '?';
        if (dst[i] != out) {
            dst[i] = out;
            changed = 1;
        }
    }
    if (dst[i] != '\0') {
        dst[i] = '\0';
        changed = 1;
    }
    return changed;
}

static inline void qcom_sdx70_diag_record_skip(struct QcomSdx70Diag *d, const char *reason)
{
    if (!d) return;
    if (qcom_sdx70_diag_copy_ascii(d->radio_skip_reason, sizeof(d->radio_skip_reason),
                                   reason ? reason : "none")) {
        d->dirty = 1u;
    }
}

static inline void qcom_sdx70_diag_record_mpss_crash(struct QcomSdx70Diag *d,
                                                     const char *raw, size_t raw_len)
{
    if (!d) return;
    char clean[QCOM_SDX70_DIAG_CRASH_MAX];
    size_t i = 0u;
    if (raw) {
        while (i + 1u < sizeof(clean) && i < raw_len && raw[i] != '\0') {
            const unsigned char ch = (unsigned char)raw[i];
            if (ch == '\r' || ch == '\n' || ch == '\t')
                clean[i] = ' ';
            else if (ch >= 0x20u && ch <= 0x7eu)
                clean[i] = (char)ch;
            else
                clean[i] = '?';
            ++i;
        }
    }
    while (i > 0u && clean[i - 1u] == ' ') --i;
    clean[i] = '\0';
    if (qcom_sdx70_diag_copy_ascii(d->mpss_crash, sizeof(d->mpss_crash), clean))
        d->dirty = 1u;
}

static inline void qcom_sdx70_diag_set_link(struct QcomSdx70Diag *d,
                                            uint32_t slave_state,
                                            uint32_t glink_up,
                                            uint32_t glink_broken,
                                            uint32_t txq_count,
                                            int32_t last_glink_send_rc,
                                            uint32_t glink_rx_messages,
                                            uint32_t glink_tx_messages,
                                            uint32_t glink_dropped,
                                            uint32_t smp2p_val,
                                            uint32_t smp2p_transitions)
{
    if (!d) return;
    if (d->slave_state != slave_state ||
        d->glink_up != glink_up ||
        d->glink_broken != glink_broken ||
        d->txq_count != txq_count ||
        d->last_glink_send_rc != last_glink_send_rc ||
        d->glink_rx_messages != glink_rx_messages ||
        d->glink_tx_messages != glink_tx_messages ||
        d->glink_dropped != glink_dropped ||
        d->smp2p_val != smp2p_val ||
        d->smp2p_transitions != smp2p_transitions) {
        d->dirty = 1u;
    }
    d->slave_state = slave_state;
    d->glink_up = glink_up;
    d->glink_broken = glink_broken;
    d->txq_count = txq_count;
    d->last_glink_send_rc = last_glink_send_rc;
    d->glink_rx_messages = glink_rx_messages;
    d->glink_tx_messages = glink_tx_messages;
    d->glink_dropped = glink_dropped;
    d->smp2p_val = smp2p_val;
    d->smp2p_transitions = smp2p_transitions;
}

static inline size_t qcom_sdx70_diag_fmt_str(char *dst, size_t pos, size_t cap, const char *s)
{
    if (!dst || !cap || !s) return pos;
    while (pos + 1u < cap && *s) {
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

static inline size_t qcom_sdx70_diag_fmt_u32(char *dst, size_t pos, size_t cap, uint32_t val)
{
    char tmp[11];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (val % 10u));
        val /= 10u;
    } while (val != 0u);
    while (n > 0u && pos + 1u < cap) {
        dst[pos++] = tmp[--n];
    }
    if (cap) dst[pos] = '\0';
    return pos;
}

static inline size_t qcom_sdx70_diag_fmt_i32(char *dst, size_t pos, size_t cap, int32_t val)
{
    uint32_t mag;
    if (val < 0) {
        pos = qcom_sdx70_diag_fmt_str(dst, pos, cap, "-");
        mag = 0u - (uint32_t)val;
    } else {
        mag = (uint32_t)val;
    }
    return qcom_sdx70_diag_fmt_u32(dst, pos, cap, mag);
}

static inline size_t qcom_sdx70_diag_fmt_hex32(char *dst, size_t pos, size_t cap, uint32_t val)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[9];
    size_t n = 0u;
    do {
        tmp[n++] = hex[val & 0xfu];
        val >>= 4u;
    } while (val != 0u);
    while (n > 0u && pos + 1u < cap) {
        dst[pos++] = tmp[--n];
    }
    if (cap) dst[pos] = '\0';
    return pos;
}

static inline void qcom_sdx70_diag_format_link(const struct QcomSdx70Diag *d, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!d) return;
    size_t pos = 0u;
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "slave=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->slave_state);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " glink=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->glink_up);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->glink_broken);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " txq=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->txq_count);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/");
    pos = qcom_sdx70_diag_fmt_i32(out, pos, cap, d->last_glink_send_rc);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " rx=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->glink_rx_messages);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " tx=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->glink_tx_messages);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " drop=");
    (void)qcom_sdx70_diag_fmt_u32(out, pos, cap, d->glink_dropped);
}

static inline size_t qcom_sdx70_diag_fmt_hex64(char *dst, size_t pos, size_t cap,
                                               uint32_t hi, uint32_t lo)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[17];
    size_t n = 0u;
    uint64_t val = ((uint64_t)hi << 32) | (uint64_t)lo;
    do {
        tmp[n++] = hex[val & 0xfu];
        val >>= 4u;
    } while (val != 0u);
    while (n > 0u && pos + 1u < cap) {
        dst[pos++] = tmp[--n];
    }
    if (cap) dst[pos] = '\0';
    return pos;
}

static inline void qcom_sdx70_diag_set_wan(struct QcomSdx70Diag *d,
                                           uint32_t st, uint32_t err,
                                           uint32_t rx, uint32_t tx,
                                           uint32_t gsi_glob, uint32_t gsi_err,
                                           uint32_t reg_off, uint32_t reg_got)
{
    if (!d) return;
    if (d->wan_st != st || d->wan_err != err || d->wan_rx != rx || d->wan_tx != tx ||
        d->wan_gsi_glob != gsi_glob || d->wan_gsi_err != gsi_err ||
        d->wan_reg_off != reg_off || d->wan_reg_got != reg_got) {
        d->dirty = 1u;
    }
    d->wan_st = st;
    d->wan_err = err;
    d->wan_rx = rx;
    d->wan_tx = tx;
    d->wan_gsi_glob = gsi_glob;
    d->wan_gsi_err = gsi_err;
    d->wan_reg_off = reg_off;
    d->wan_reg_got = reg_got;
}

static inline void qcom_sdx70_diag_set_smmu(struct QcomSdx70Diag *d,
                                            int32_t bank, uint32_t fsr, uint32_t fsyndr0,
                                            uint32_t far_hi, uint32_t far_lo, uint32_t faults,
                                            int32_t uc_slot, uint32_t uc_smr,
                                            uint32_t uc_s2cr, uint32_t uc_matches)
{
    if (!d) return;
    if (d->smmu_bank != bank || d->smmu_fsr != fsr || d->smmu_fsyndr0 != fsyndr0 ||
        d->smmu_far_hi != far_hi || d->smmu_far_lo != far_lo || d->smmu_faults != faults ||
        d->smmu_uc_slot != uc_slot || d->smmu_uc_smr != uc_smr ||
        d->smmu_uc_s2cr != uc_s2cr || d->smmu_uc_matches != uc_matches) {
        d->dirty = 1u;
    }
    d->smmu_bank = bank;
    d->smmu_fsr = fsr;
    d->smmu_fsyndr0 = fsyndr0;
    d->smmu_far_hi = far_hi;
    d->smmu_far_lo = far_lo;
    d->smmu_faults = faults;
    d->smmu_uc_slot = uc_slot;
    d->smmu_uc_smr = uc_smr;
    d->smmu_uc_s2cr = uc_s2cr;
    d->smmu_uc_matches = uc_matches;
}

static inline void qcom_sdx70_diag_set_ipa_hw(struct QcomSdx70Diag *d,
                                              uint32_t smp2p_in, uint32_t smp2p_out,
                                              uint32_t valid, uint32_t irq_stts,
                                              uint32_t gsi_glob, uint32_t gsi_err)
{
    if (!d) return;
    if (d->ipa_smp2p_in != smp2p_in || d->ipa_smp2p_out != smp2p_out ||
        d->ipa_hw_valid != valid || d->ipa_irq_stts != irq_stts ||
        d->ipa_gsi_glob != gsi_glob || d->ipa_gsi_err != gsi_err) {
        d->dirty = 1u;
    }
    d->ipa_smp2p_in = smp2p_in;
    d->ipa_smp2p_out = smp2p_out;
    d->ipa_hw_valid = valid;
    d->ipa_irq_stts = irq_stts;
    d->ipa_gsi_glob = gsi_glob;
    d->ipa_gsi_err = gsi_err;
}

static inline void qcom_sdx70_diag_format_wan(const struct QcomSdx70Diag *d, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!d) return;
    size_t pos = 0u;
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "st=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->wan_st);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " err=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->wan_err);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " rx=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->wan_rx);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " tx=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->wan_tx);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " gsi=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->wan_gsi_glob);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->wan_gsi_err);
    if (d->wan_err || d->wan_reg_off) {
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " reg=0x");
        pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->wan_reg_off);
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, ":0x");
        (void)qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->wan_reg_got);
    }
}

static inline void qcom_sdx70_diag_format_smmu(const struct QcomSdx70Diag *d, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!d) return;
    size_t pos = 0u;
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "b=");
    pos = qcom_sdx70_diag_fmt_i32(out, pos, cap, d->smmu_bank);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " fsr=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->smmu_fsr);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " syn=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->smmu_fsyndr0);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " far=0x");
    pos = qcom_sdx70_diag_fmt_hex64(out, pos, cap, d->smmu_far_hi, d->smmu_far_lo);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " f=");
    pos = qcom_sdx70_diag_fmt_u32(out, pos, cap, d->smmu_faults);
    if (d->smmu_uc_matches) {
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " uc=");
        pos = qcom_sdx70_diag_fmt_i32(out, pos, cap, d->smmu_uc_slot);
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/0x");
        pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->smmu_uc_smr);
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/0x");
        pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->smmu_uc_s2cr);
        if (d->smmu_uc_matches > 1u) {
            pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "x");
            (void)qcom_sdx70_diag_fmt_u32(out, pos, cap, d->smmu_uc_matches);
        }
    } else {
        (void)qcom_sdx70_diag_fmt_str(out, pos, cap, " uc=miss");
    }
}

static inline void qcom_sdx70_diag_format_ipa_hw(const struct QcomSdx70Diag *d, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!d) return;
    size_t pos = 0u;
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "in=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->ipa_smp2p_in);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " out=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->ipa_smp2p_out);
    if (d->ipa_hw_valid & 1u) {
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " irq=0x");
        pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->ipa_irq_stts);
    } else {
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " irq=na");
    }
    if (d->ipa_hw_valid & 2u) {
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " gsi=0x");
        pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->ipa_gsi_glob);
        pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "/0x");
        (void)qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->ipa_gsi_err);
    } else {
        (void)qcom_sdx70_diag_fmt_str(out, pos, cap, " gsi=na");
    }
}

static inline void qcom_sdx70_diag_format_smp2p(const struct QcomSdx70Diag *d, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!d) return;
    size_t pos = 0u;
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, "val=0x");
    pos = qcom_sdx70_diag_fmt_hex32(out, pos, cap, d->smp2p_val);
    pos = qcom_sdx70_diag_fmt_str(out, pos, cap, " chg=");
    (void)qcom_sdx70_diag_fmt_u32(out, pos, cap, d->smp2p_transitions);
}

static inline void qcom_sdx70_diag_record_tftp_stat(struct QcomSdx70Diag *d,
                                                    const char *rel_path, int rc)
{
    if (!d) return;
    char clean[QCOM_SDX70_DIAG_TFTP_PATH_MAX];
    const char *src = (rel_path && rel_path[0]) ? rel_path : "<empty>";
    (void)qcom_sdx70_diag_copy_ascii(clean, sizeof(clean), src);

    if (rc == 0) {
        d->tftp_hits++;
        d->dirty = 1u;
        for (uint32_t i = 0u; i < d->tftp_hit_count; ++i) {
            if (qcom_sdx70_diag_streq(d->tftp_hit_paths[i], clean))
                return;
        }
        if (d->tftp_hit_count < QCOM_SDX70_DIAG_TFTP_HITS_MAX) {
            const uint32_t idx = d->tftp_hit_count++;
            (void)qcom_sdx70_diag_copy_ascii(d->tftp_hit_paths[idx],
                                             sizeof(d->tftp_hit_paths[idx]), clean);
        }
        return;
    }
    d->tftp_misses++;
    d->tftp_last_miss_rc = rc;
    d->dirty = 1u;

    for (uint32_t i = 0u; i < d->tftp_miss_count; ++i) {
        if (qcom_sdx70_diag_streq(d->tftp_miss_paths[i], clean)) {
            d->tftp_miss_rcs[i] = rc;
            return;
        }
    }
    if (d->tftp_miss_count < QCOM_SDX70_DIAG_TFTP_MISSES_MAX) {
        const uint32_t idx = d->tftp_miss_count++;
        (void)qcom_sdx70_diag_copy_ascii(d->tftp_miss_paths[idx],
                                         sizeof(d->tftp_miss_paths[idx]), clean);
        d->tftp_miss_rcs[idx] = rc;
    }
}

static inline int qcom_sdx70_diag_card_equal(const struct QcomSdx70DiagCard *a,
                                             const struct QcomSdx70DiagCard *b)
{
    return a->card_state == b->card_state &&
           a->error_code == b->error_code &&
           a->num_apps == b->num_apps &&
           a->upin_state == b->upin_state &&
           a->pin1_state == b->pin1_state &&
           a->app0_type == b->app0_type &&
           a->app0_state == b->app0_state &&
           a->app1_type == b->app1_type &&
           a->app1_state == b->app1_state &&
           a->sim_state == b->sim_state &&
           a->sim_sub == b->sim_sub;
}

static inline void qcom_sdx70_diag_set_uim(struct QcomSdx70Diag *d,
                                           uint32_t num_cards,
                                           uint32_t gw0, uint32_t gw1,
                                           uint32_t c1x0, uint32_t c1x1,
                                           const struct QcomSdx70DiagCard cards[2],
                                           uint8_t ready_any, uint8_t ready_pri,
                                           uint8_t ready_sec, uint8_t secondary_only,
                                           uint8_t ready_mask)
{
    if (!d || !cards) return;
    if (!d->uim_valid || d->num_cards != num_cards ||
        d->gw0_idx != gw0 || d->gw1_idx != gw1 ||
        d->c1x0_idx != c1x0 || d->c1x1_idx != c1x1 ||
        !qcom_sdx70_diag_card_equal(&d->card[0], &cards[0]) ||
        !qcom_sdx70_diag_card_equal(&d->card[1], &cards[1]) ||
        d->uim_ready_any != ready_any || d->uim_ready_pri != ready_pri ||
        d->uim_ready_sec != ready_sec || d->secondary_only != secondary_only ||
        d->sim_ready_mask != ready_mask) {
        d->dirty = 1u;
    }
    d->uim_valid = 1u;
    d->num_cards = num_cards;
    d->gw0_idx = gw0;
    d->gw1_idx = gw1;
    d->c1x0_idx = c1x0;
    d->c1x1_idx = c1x1;
    d->card[0] = cards[0];
    d->card[1] = cards[1];
    d->uim_ready_any = ready_any;
    d->uim_ready_pri = ready_pri;
    d->uim_ready_sec = ready_sec;
    d->secondary_only = secondary_only;
    d->sim_ready_mask = ready_mask;
}

static inline void qcom_sdx70_diag_set_slots(struct QcomSdx70Diag *d,
                                             uint32_t count,
                                             uint8_t p0, uint8_t a0, uint8_t l0,
                                             uint8_t p1, uint8_t a1, uint8_t l1,
                                             uint16_t r0, uint16_t r1, int32_t rc)
{
    if (!d) return;
    if (d->slot_count != count ||
        d->slot_presence[0] != p0 || d->slot_active[0] != a0 || d->slot_logical[0] != l0 ||
        d->slot_presence[1] != p1 || d->slot_active[1] != a1 || d->slot_logical[1] != l1 ||
        d->route[0] != r0 || d->route[1] != r1 || d->slot_rc != rc) {
        d->dirty = 1u;
    }
    d->slot_count = count;
    d->slot_presence[0] = p0; d->slot_active[0] = a0; d->slot_logical[0] = l0;
    d->slot_presence[1] = p1; d->slot_active[1] = a1; d->slot_logical[1] = l1;
    d->route[0] = r0; d->route[1] = r1;
    d->slot_rc = rc;
}

static inline void qcom_sdx70_diag_record_uim_prov_tx(struct QcomSdx70Diag *d,
                                                      uint32_t slot1, int32_t mode, int32_t rc)
{
    if (!d) return;
    d->uim_prov_tx++;
    d->uim_prov_slot = (int32_t)slot1;
    d->uim_prov_mode = mode;
    d->uim_prov_rc = rc;
    d->dirty = 1u;
}

static inline void qcom_sdx70_diag_record_uim_prov_result(struct QcomSdx70Diag *d,
                                                          uint32_t slot1, int32_t rc, int received)
{
    if (!d) return;
    if (received) d->uim_prov_rx++;
    d->uim_prov_slot = (int32_t)slot1;
    d->uim_prov_rc = rc;
    d->dirty = 1u;
}

/* External bridge implemented in commcenter/coachz_baseband.cpp. */
void coachz_baseband_publish_diag(const struct QcomSdx70Diag *diag);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_SDX70_DIAG_H */
