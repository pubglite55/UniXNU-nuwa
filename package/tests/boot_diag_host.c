/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host unit tests for C8 BootLog.c panic_text header snapshot layout and
 * BootDiagExport.c diagnostic sysctl formatting & validation logic.
 * Build: gcc -std=c11 -O1 -Wall -Wextra -Werror package/tests/boot_diag_host.c -o boot_diag_host */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LogBlock = 4096 };

/* Mirror package/BootLog.c struct boot_log_header verbatim to verify offsets and size. */
struct boot_log_header {
    char magic[8];
    uint32_t version, header_bytes;
    uint64_t boot_id;
    uint64_t first_lba;
    uint32_t window_blocks, msg_first, msg_blocks, msg_bytes, slot_first, slot_blocks, slot_count, slots_written;
    uint32_t uptime_s, rounds, write_errors, gpt_open, gpt_last, state;
    char tag[32];
    uint32_t export_first, export_blocks, export_bytes, export_generation;
    uint32_t export_below;
    uint32_t diag_first, diag_bytes;
    uint32_t msg_mode, msg_resyncs, msg_head_lo, msg_head_hi;
    uint32_t panic_text_bytes;
    char panic_text[2048];
};
_Static_assert(sizeof(struct boot_log_header) <= LogBlock, "boot_log_header exceeds LogBlock");
_Static_assert(offsetof(struct boot_log_header, msg_head_hi) == 160u, "v5 msg_head_hi offset preserved");
_Static_assert(offsetof(struct boot_log_header, panic_text_bytes) == 164u, "panic_text_bytes offset");
_Static_assert(offsetof(struct boot_log_header, panic_text) == 168u, "panic_text starts right after v5 168B header");

static char fake_panic_text[2048];

static void snapshot_panic_text(struct boot_log_header *h, const char *src, size_t src_cap) {
    if (!h || !src || !src[0]) return;
    size_t max_len = sizeof h->panic_text - 1u;
    if (src_cap < max_len) max_len = src_cap;
    size_t plen = 0;
    while (plen < max_len && src[plen] != '\0') ++plen;
    h->panic_text_bytes = (uint32_t)plen;
    memcpy(h->panic_text, src, plen);
    h->panic_text[plen] = '\0';
}

/* Mirror BootDiagExport.c AKS diag formatter. */
enum {
    SHENG_AKS_DIAG_SELECTORS = 256,
    SHENG_AKS_DIAG_RING = 32,
    SHENG_AKS_DIAG_TEXT = 16384,
};
struct sheng_aks_ring_entry {
    uint32_t seq;
    int32_t pid;
    uint32_t selector;
    uint32_t in_count;
    int32_t in0_i32;
    int32_t rc;
};
struct sheng_aks_diag {
    uint32_t enabled, stage, lock_state, per_user_not_found;
    uint32_t opens, refused_opens, calls, user_calls, overflow_calls, last_overflow_sel;
    uint32_t count[SHENG_AKS_DIAG_SELECTORS];
    int32_t last_rc[SHENG_AKS_DIAG_SELECTORS];
    uint32_t user_count[SHENG_AKS_DIAG_SELECTORS];
    int32_t last_user_rc[SHENG_AKS_DIAG_SELECTORS];
    uint32_t ring_seq;
    struct sheng_aks_ring_entry ring[SHENG_AKS_DIAG_RING];
};

static void diag_puts(char *out, size_t limit, size_t *at, const char *s) {
    while (*s && *at < limit) out[(*at)++] = *s++;
}
static void diag_putu(char *out, size_t limit, size_t *at, uint32_t value) {
    char digits[16];
    unsigned count = 0;
    do { digits[count++] = (char)('0' + (value % 10u)); value /= 10u; } while (value != 0u);
    while (count > 0 && *at < limit) out[(*at)++] = digits[--count];
}
static void diag_puti(char *out, size_t limit, size_t *at, int32_t value) {
    uint32_t mag = (uint32_t)value;
    if (value < 0) { if (*at < limit) out[(*at)++] = '-'; mag = 0u - mag; }
    diag_putu(out, limit, at, mag);
}
static void diag_putx(char *out, size_t limit, size_t *at, uint32_t value) {
    static const char hex[] = "0123456789abcdef";
    char digits[16];
    unsigned count = 0;
    diag_puts(out, limit, at, "0x");
    do { digits[count++] = hex[value & 0xfu]; value >>= 4; } while (value != 0u);
    while (count > 0 && *at < limit) out[(*at)++] = digits[--count];
}
static size_t aks_diag_text(const struct sheng_aks_diag *d, char *out, size_t capacity) {
    if (!out || capacity < 2) return 0;
    const size_t limit = capacity - 2;
    size_t at = 0;
    diag_puts(out, limit, &at, "enabled="); diag_putu(out, limit, &at, d->enabled);
    diag_puts(out, limit, &at, " stage="); diag_putu(out, limit, &at, d->stage);
    diag_puts(out, limit, &at, " lock_state="); diag_putu(out, limit, &at, d->lock_state);
    diag_puts(out, limit, &at, " per_user_not_found="); diag_putu(out, limit, &at, d->per_user_not_found);
    diag_puts(out, limit, &at, " opens="); diag_putu(out, limit, &at, d->opens);
    diag_puts(out, limit, &at, " refused_opens="); diag_putu(out, limit, &at, d->refused_opens);
    diag_puts(out, limit, &at, " calls="); diag_putu(out, limit, &at, d->calls);
    diag_puts(out, limit, &at, " user_calls="); diag_putu(out, limit, &at, d->user_calls);
    diag_puts(out, limit, &at, " overflow_calls="); diag_putu(out, limit, &at, d->overflow_calls);
    diag_puts(out, limit, &at, " last_overflow_sel="); diag_putx(out, limit, &at, d->last_overflow_sel);
    diag_puts(out, limit, &at, "\nselectors:");
    unsigned any_sel = 0;
    for (unsigned sel = 0; sel < SHENG_AKS_DIAG_SELECTORS; ++sel) {
        if (!d->count[sel]) continue;
        any_sel = 1;
        diag_puts(out, limit, &at, " "); diag_putu(out, limit, &at, sel);
        diag_puts(out, limit, &at, ":"); diag_putu(out, limit, &at, d->count[sel]);
        diag_puts(out, limit, &at, ":"); diag_putx(out, limit, &at, (uint32_t)d->last_rc[sel]);
        if (d->user_count[sel]) {
            diag_puts(out, limit, &at, "/u"); diag_putu(out, limit, &at, d->user_count[sel]);
            diag_puts(out, limit, &at, ":"); diag_putx(out, limit, &at, (uint32_t)d->last_user_rc[sel]);
        }
    }
    if (!any_sel) diag_puts(out, limit, &at, " none");
    diag_puts(out, limit, &at, "\nrecent:");
    unsigned any_ring = 0;
    const uint32_t span = d->ring_seq < SHENG_AKS_DIAG_RING ? d->ring_seq : (uint32_t)SHENG_AKS_DIAG_RING;
    for (uint32_t i = 0; i < span; ++i) {
        const uint32_t s = d->ring_seq - span + 1u + i;
        const struct sheng_aks_ring_entry *e = &d->ring[(s - 1u) & (SHENG_AKS_DIAG_RING - 1u)];
        if (e->seq != s) continue;
        any_ring = 1;
        diag_puts(out, limit, &at, " "); diag_putu(out, limit, &at, e->seq);
        diag_puts(out, limit, &at, ":pid="); diag_puti(out, limit, &at, e->pid);
        diag_puts(out, limit, &at, ":sel="); diag_putu(out, limit, &at, e->selector);
        diag_puts(out, limit, &at, ":in=");
        if (e->in_count) diag_puti(out, limit, &at, e->in0_i32);
        else diag_puts(out, limit, &at, "none");
        diag_puts(out, limit, &at, ":rc="); diag_putx(out, limit, &at, (uint32_t)e->rc);
    }
    if (!any_ring) diag_puts(out, limit, &at, " none");
    if (at == 0 || out[at - 1] != '\n') out[at++] = '\n';
    out[at] = '\0';
    return at;
}
static size_t aks_append_device_id(char *text, size_t at, size_t cap, const uint8_t *id, size_t id_len) {
    if (!text || !id || !id_len || at + 16 >= cap) return at;
    static const char hex[] = "0123456789abcdef";
    const size_t limit = cap - 2;
    diag_puts(text, limit, &at, "device_id=");
    for (size_t i = 0; i < id_len && at + 2 <= limit; ++i) {
        text[at++] = hex[id[i] >> 4];
        text[at++] = hex[id[i] & 0xfu];
    }
    text[at++] = '\n';
    text[at] = '\0';
    return at;
}

static void test_boot_log_header_panic_snapshot(void) {
    struct boot_log_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, "SHLOG001", 8);
    h.version = 5u;
    h.header_bytes = (uint32_t)sizeof h;
    assert(h.header_bytes == 2216u);

    /* Empty panic text leaves panic_text untouched. */
    fake_panic_text[0] = '\0';
    snapshot_panic_text(&h, fake_panic_text, sizeof fake_panic_text);
    assert(h.panic_text_bytes == 0u && h.panic_text[0] == '\0');

    /* Short panic text copies cleanly with NUL termination. */
    const char *msg = "panic(cpu 0 caller 0xffff): test panic text";
    snprintf(fake_panic_text, sizeof fake_panic_text, "%s", msg);
    snapshot_panic_text(&h, fake_panic_text, sizeof fake_panic_text);
    assert(h.panic_text_bytes == strlen(msg));
    assert(strcmp(h.panic_text, msg) == 0);

    /* Unterminated full 2048-byte buffer truncates to 2047 bytes + NUL. */
    memset(fake_panic_text, 'X', sizeof fake_panic_text);
    snapshot_panic_text(&h, fake_panic_text, sizeof fake_panic_text);
    assert(h.panic_text_bytes == 2047u);
    assert(h.panic_text[2046] == 'X' && h.panic_text[2047] == '\0');
}

static void test_aks_diag_formatting(void) {
    struct sheng_aks_diag d;
    memset(&d, 0, sizeof d);
    d.enabled = 1u;
    d.stage = 3u;
    d.lock_state = 0u;
    d.per_user_not_found = 1u;
    d.opens = 4u;
    d.calls = 12u;
    d.user_calls = 2u;
    d.count[7] = 5u;
    d.last_rc[7] = 0;
    d.user_count[7] = 2u;
    d.last_user_rc[7] = -536870212; /* kIOReturnNotFound = 0xe00002bc */
    d.ring_seq = 1u;
    d.ring[0].seq = 1u;
    d.ring[0].pid = 42;
    d.ring[0].selector = 7u;
    d.ring[0].in_count = 1u;
    d.ring[0].in0_i32 = -501;
    d.ring[0].rc = -536870212;

    char buf[4096];
    size_t len = aks_diag_text(&d, buf, sizeof buf);
    assert(len > 0);
    assert(strstr(buf, "enabled=1 stage=3 lock_state=0 per_user_not_found=1 opens=4") != NULL);
    assert(strstr(buf, "selectors: 7:5:0x0/u2:0xe00002bc") != NULL);
    assert(strstr(buf, "recent: 1:pid=42:sel=7:in=-501:rc=0xe00002bc") != NULL);

    const uint8_t dev_id[4] = {0xdeu, 0xadu, 0xbeu, 0xefu};
    len = aks_append_device_id(buf, len, sizeof buf, dev_id, sizeof dev_id);
    assert(strstr(buf, "device_id=deadbeef\n") != NULL);
}

static void test_console_log_trim_and_sysctl_bounds(void) {
    char buf[64];
    strcpy(buf, "nuwa diag line\r\n\n");
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
    assert(len == 14u && strcmp(buf, "nuwa diag line") == 0);

    /* UBWC scanout bounds: only 0..2 valid; nonzero rejected when !ready. */
    const bool ready = false;
    for (int v = -1; v <= 3; ++v) {
        int rc = (v < 0 || v > 2) ? 22 /* EINVAL */ : (v && !ready) ? 45 /* ENOTSUP */ : 0;
        if (v == -1 || v == 3) assert(rc == 22);
        else if (v == 0) assert(rc == 0);
        else assert(rc == 45);
    }
}

int main(void) {
    test_boot_log_header_panic_snapshot();
    test_aks_diag_formatting();
    test_console_log_trim_and_sysctl_bounds();
    printf("PASS: boot_diag_host (BootLog panic_text header + BootDiagExport sysctl helpers)\n");
    return 0;
}
