// SPDX-License-Identifier: MIT
// Seven-issue latency export: command/pass phases, allocation/release, CPU,
// render thread waits, display arrival, fault and unnest evidence, and the
// touch report times that bound the analysed windows; with shots=<s>,
// scene screenshots for the colour checks.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/dirent.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>

#ifdef __APPLE__
#define BDE_DC __attribute__((section("__DATA_CONST,__const")))
#else
#define BDE_DC
#endif

extern int boot_diag_request;
extern volatile int boot_diag_status;
SYSCTL_DECL(_kern);
SYSCTL_DECL(_hw);
SYSCTL_INT(_kern, OID_AUTO, unixnu_diag_request, CTLFLAG_RW | CTLFLAG_LOCKED,
           &boot_diag_request, 0, "Request one enabled diagnostic export");
SYSCTL_INT(_kern, OID_AUTO, unixnu_diag_status, CTLFLAG_RD | CTLFLAG_LOCKED,
           (int *)&boot_diag_status, 0, "Diagnostic export state");
// The previous run's UFS log (BootLog.c prev_log_copy): its header, message area, newest slots and startup checkpoints, copied before
// this run's writer first wrote over them; ENOENT when nothing was kept. Read with `sysctl -b kern.unixnu_prev_log > prev.bin` and
// decode with scripts/read-sheng-log.py --prev prev.bin. Readable by every local user, like the board's other diagnostics.
extern uint8_t *volatile boot_log_prev;
extern volatile uint32_t boot_log_prev_bytes;
static int unixnu_prev_log SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  const uint8_t *blob = __atomic_load_n(&boot_log_prev, __ATOMIC_ACQUIRE);
  if (!blob) return ENOENT;
  return SYSCTL_OUT(req, blob, boot_log_prev_bytes);
}
SYSCTL_PROC(_kern, OID_AUTO, unixnu_prev_log, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, unixnu_prev_log, "S",
            "The previous run's UFS log, copied before this run's log writer started");

static int unixnu_require_root(const struct sysctl_req *req) {
  if (!req->newptr) return 0;
  return kauth_cred_getuid(kauth_cred_get()) == 0 ? 0 : EPERM;
}

// Root-gated diagnostic line append to the kernel message buffer (`sysctl -w hw.unixnu_console_log="..."`).
static int unixnu_console_log SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (!req->newptr) return 0;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  char buf[768];
  size_t len = req->newlen;
  if (len == 0) return 0;
  if (len >= sizeof buf) len = sizeof buf - 1;
  const int error = SYSCTL_IN(req, buf, len);
  if (error) return error;
  buf[len] = '\0';
  while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
    buf[--len] = '\0';
  }
  if (len > 0) printf("%s\n", buf);
  return 0;
}
static const char d_console_log[] BDE_DC = "Append root diagnostic line to kernel msgbuf";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_console_log, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0,
            unixnu_console_log, "A", d_console_log);

// DPU UBWC 4.0 direct scanout control (`sysctl hw.unixnu_dpu_ubwc_scanout`).
// Safely returns 0 on read and ENOTSUP on enable when the UBWC stub is inactive.
extern volatile int32_t native_dpu9_ubwc_mode __attribute__((weak_import));
extern _Bool native_dpu_ubwc_ready(void) __attribute__((weak_import));
static int unixnu_dpu_ubwc_scanout SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  const _Bool ready = (&native_dpu_ubwc_ready && native_dpu_ubwc_ready()) ? 1 : 0;
  int value = (ready && &native_dpu9_ubwc_mode)
      ? (int)__atomic_load_n(&native_dpu9_ubwc_mode, __ATOMIC_ACQUIRE)
      : 0;
  const int error = sysctl_handle_int(oidp, &value, 0, req);
  if (error || !req->newptr) return error;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  if (value < 0 || value > 2) return EINVAL;
  if (value && !ready) return ENOTSUP;
  if (!&native_dpu9_ubwc_mode) return ENOTSUP;
  __atomic_store_n(&native_dpu9_ubwc_mode, (int32_t)value, __ATOMIC_RELEASE);
  return 0;
}
static const char d_dpu_ubwc_scanout[] BDE_DC = "Enable DPU UBWC 4.0 direct scanout (0=off, 1=apps, 2=all)";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_dpu_ubwc_scanout, "I", d_dpu_ubwc_scanout);

// UFS Auto-Hibern8 idle timer and pipelined multi-slot read controls (drivers/ShengUfs/NativeUfs.cpp).
extern int native_ufs_ah8_control(int set, int value) __attribute__((weak_import));
extern volatile uint32_t native_ufs_readv_enabled __attribute__((weak_import));
static int unixnu_ufs_ah8 SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  if (!&native_ufs_ah8_control) return ENOTSUP;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  int value = native_ufs_ah8_control(0, 0);
  if (value < 0) return ENOTSUP;
  const int error = sysctl_handle_int(oidp, &value, 0, req);
  if (error || !req->newptr) return error;
  return native_ufs_ah8_control(1, value) < 0 ? EINVAL : 0;
}
static const char d_ufs_ah8[] BDE_DC = "UFS Auto-Hibern8 idle timer in ms (0=off, 1..1000)";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_ufs_ah8, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_ufs_ah8, "I", d_ufs_ah8);

static int unixnu_ufs_readv SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  if (!&native_ufs_readv_enabled) return ENOTSUP;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  int value = (int)__atomic_load_n(&native_ufs_readv_enabled, __ATOMIC_ACQUIRE);
  const int error = sysctl_handle_int(oidp, &value, 0, req);
  if (error || !req->newptr) return error;
  if (value != 0 && value != 1) return EINVAL;
  __atomic_store_n(&native_ufs_readv_enabled, (uint32_t)value, __ATOMIC_RELEASE);
  return 0;
}
static const char d_ufs_readv[] BDE_DC = "UFS pipelined multi-slot store reads (0=single run, 1=pipelined)";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_ufs_readv, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_ufs_readv, "I", d_ufs_readv);

// Read-only live SSC sensor (ALS/prox/IMU), HID bridge, QRTR and thermal telemetry (`sysctl -n kern.unixnu_als_diag`).
// Bound only to nuwa's strongly linked exports (NuwaSensorsProbe, NuwaSensorHid, ShengQrtr, ThermalProbe).
extern volatile int32_t native_sensors_stats[16] __attribute__((weak_import));
extern volatile int32_t native_sensors_rpc[10] __attribute__((weak_import));
extern char native_sensors_text[96] __attribute__((weak_import));
extern volatile uint32_t native_sensor_hid[9][5] __attribute__((weak_import));
extern volatile int32_t native_qrtr_stats[16] __attribute__((weak_import));
extern char native_qrtr_text[96] __attribute__((weak_import));
extern volatile uint32_t native_thermal_info[9] __attribute__((weak_import));
extern volatile int32_t native_thermal_now[8] __attribute__((weak_import));
// Baseband Stage 1B: QcomSdx70Mpss.cpp native_sdx70_boot_stats and NuwaBasebandProbe.cpp native_nuwa_baseband_stats.
extern volatile int32_t native_sdx70_boot_stats[16] __attribute__((weak_import));
extern volatile int32_t native_nuwa_baseband_stats[8] __attribute__((weak_import));
static size_t unixnu_als_diag_format(
    const volatile int32_t *s,
    const volatile int32_t *rpc,
    const char *stext,
    const volatile uint32_t (*hid)[5],
    const volatile int32_t *q,
    const char *qtext,
    const volatile uint32_t *tinfo,
    const volatile int32_t *tnow,
    const volatile int32_t *bb,
    const volatile int32_t *bbp,
    char *text,
    size_t cap) {
  if (!text || cap == 0) return 0;
  size_t at = 0;
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#endif
  if (s) {
    static const char f_sns[] BDE_DC =
      "sensors: st=%d up=%d rx=%d dq=%d smp=%d pub=%d ovf=%d fail=%d bad=%d tx=%d rsp=%d lux=%d prox=%d:%d orient=%d ref=%d\n";
    int n = snprintf(text + at, cap - at, f_sns,
                     s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7],
                     s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (stext && stext[0]) {
    static const char f_stxt[] BDE_DC = "sensors-text: %.95s\n";
    int n = snprintf(text + at, cap - at, f_stxt, stext);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (rpc) {
    static const char f_rpc[] BDE_DC =
      "sensors-rpc: st=%d err=%d calls=%d open=%d miss=%d ref=%d bytes=%d heap=%d pack=%d up=%d\n";
    int n = snprintf(text + at, cap - at, f_rpc,
                     rpc[0], rpc[1], rpc[2], rpc[3], rpc[4], rpc[5], rpc[6], rpc[7], rpc[8], rpc[9]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (hid) {
    static const char f_hid[] BDE_DC = "sensor-hid: k%u st=%u ok=%u err=%u wait=%u rc=%x\n";
    for (unsigned k = 0; k < 9u && at + 1 < cap; ++k) {
      int n = snprintf(text + at, cap - at, f_hid,
                       k, hid[k][0], hid[k][1], hid[k][2], hid[k][3], hid[k][4]);
      if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
    }
  }
  if (q) {
    static const char f_qrtr[] BDE_DC =
      "qrtr: st=%d rx=%d data=%d bad=%d tx=%d ref=%d req=%d ans=%d node=%d svc=%d up=%d dn=%d unrt=%d last=%x sns=%x stale=%d\n";
    int n = snprintf(text + at, cap - at, f_qrtr,
                     q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7],
                     q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (qtext && qtext[0]) {
    static const char f_qt[] BDE_DC = "qrtr-svc: %.95s\n";
    int n = snprintf(text + at, cap - at, f_qt, qtext);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (tinfo && tnow) {
    static const char f_therm[] BDE_DC =
      "thermal: st=%u smp=%u d0=%d d1=%d d2=%d cpuss=%d gpu=%d modem=%d other=%d un=%d\n";
    int n = snprintf(text + at, cap - at, f_therm,
                     tinfo[0], tinfo[1],
                     tnow[0], tnow[1], tnow[2], tnow[3], tnow[4], tnow[5], tnow[6], tnow[7]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (bb) {
    static const char f_bb[] BDE_DC =
      "baseband: st=%d rc=%d dsm=%d rmtfs=%d dtb=%d dauth=%d minit=%d mauth=%d iauth=%d qmp=%d smp2p=%d glink=%d svc=%d ipa=%d gsi=%d cc=%d\n";
    int n = snprintf(text + at, cap - at, f_bb,
                     bb[0], bb[1], bb[2], bb[3], bb[4], bb[5], bb[6], bb[7],
                     bb[8], bb[9], bb[10], bb[11], bb[12], bb[13], bb[14], bb[15]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
  if (bbp) {
    static const char f_bbp[] BDE_DC =
      "baseband-probe: st=%d rc=%d efs=%d tstat=%d twr=%d tmiss=%d fat=%d lock=%d\n";
    int n = snprintf(text + at, cap - at, f_bbp,
                     bbp[0], bbp[1], bbp[2], bbp[3], bbp[4], bbp[5], bbp[6], bbp[7]);
    if (n > 0) at += (size_t)n < cap - at ? (size_t)n : cap - at - 1;
  }
#ifdef __clang__
#pragma clang diagnostic pop
#endif
  text[at] = '\0';
  return at;
}
static int unixnu_als_diag SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  const size_t cap = 2048u;
  char *text = IOMallocData(cap);
  if (!text) return ENOMEM;
  const size_t at = unixnu_als_diag_format(
      &native_sensors_stats ? native_sensors_stats : NULL,
      &native_sensors_rpc ? native_sensors_rpc : NULL,
      &native_sensors_text ? native_sensors_text : NULL,
      &native_sensor_hid ? native_sensor_hid : NULL,
      &native_qrtr_stats ? native_qrtr_stats : NULL,
      &native_qrtr_text ? native_qrtr_text : NULL,
      &native_thermal_info ? native_thermal_info : NULL,
      &native_thermal_now ? native_thermal_now : NULL,
      &native_sdx70_boot_stats ? native_sdx70_boot_stats : NULL,
      &native_nuwa_baseband_stats ? native_nuwa_baseband_stats : NULL,
      text, cap);
  int error = ENOTSUP;
  if (at) error = SYSCTL_OUT(req, text, at + 1);
  IOFreeData(text, cap);
  return error;
}
static const char d_als_diag[] BDE_DC = "Read-only SSC ALS/sensor, HID bridge, QRTR and thermal telemetry";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_als_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            unixnu_als_diag, "A", d_als_diag);

// Read-only telemetry for AppleKeyStoreState selectors, per-user handles (< -3), device_id and recent calls
// (KeyStoreProbe.cpp). Read with `sysctl -n kern.unixnu_aks_diag`.
#if __has_include("AksDiagExport.h")
#include "AksDiagExport.h"
#else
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
  uint32_t enabled;
  uint32_t stage;
  uint32_t lock_state;
  uint32_t per_user_not_found;
  uint32_t opens;
  uint32_t refused_opens;
  uint32_t calls;
  uint32_t user_calls;
  uint32_t overflow_calls;
  uint32_t last_overflow_sel;
  uint32_t count[SHENG_AKS_DIAG_SELECTORS];
  int32_t last_rc[SHENG_AKS_DIAG_SELECTORS];
  uint32_t user_count[SHENG_AKS_DIAG_SELECTORS];
  int32_t last_user_rc[SHENG_AKS_DIAG_SELECTORS];
  uint32_t ring_seq;
  struct sheng_aks_ring_entry ring[SHENG_AKS_DIAG_RING];
};
static inline void sheng_aks_diag_puts(char *out, size_t limit, size_t *at, const char *s) {
  while (*s && *at < limit) out[(*at)++] = *s++;
}
static inline void sheng_aks_diag_putu(char *out, size_t limit, size_t *at, uint32_t value) {
  char digits[16];
  unsigned count = 0;
  do {
    digits[count++] = (char)('0' + (value % 10u));
    value /= 10u;
  } while (value != 0u);
  while (count > 0 && *at < limit) out[(*at)++] = digits[--count];
}
static inline void sheng_aks_diag_puti(char *out, size_t limit, size_t *at, int32_t value) {
  uint32_t mag = (uint32_t)value;
  if (value < 0) {
    if (*at < limit) out[(*at)++] = '-';
    mag = 0u - mag;
  }
  sheng_aks_diag_putu(out, limit, at, mag);
}
static inline void sheng_aks_diag_putx(char *out, size_t limit, size_t *at, uint32_t value) {
  static const char hex[] BDE_DC = "0123456789abcdef";
  char digits[16];
  unsigned count = 0;
  sheng_aks_diag_puts(out, limit, at, "0x");
  do {
    digits[count++] = hex[value & 0xfu];
    value >>= 4;
  } while (value != 0u);
  while (count > 0 && *at < limit) out[(*at)++] = digits[--count];
}
static inline size_t sheng_aks_diag_text(const struct sheng_aks_diag *diag, char *out, size_t capacity) {
  static const struct sheng_aks_diag none;
  const struct sheng_aks_diag *d = diag ? diag : &none;
  if (!out || capacity == 0) return 0;
  if (capacity == 1) {out[0] = '\0'; return 0;}
  const size_t limit = capacity - 2;
  size_t at = 0;
  sheng_aks_diag_puts(out, limit, &at, "enabled=");
  sheng_aks_diag_putu(out, limit, &at, d->enabled);
  sheng_aks_diag_puts(out, limit, &at, " stage=");
  sheng_aks_diag_putu(out, limit, &at, d->stage);
  sheng_aks_diag_puts(out, limit, &at, " lock_state=");
  sheng_aks_diag_putu(out, limit, &at, d->lock_state);
  sheng_aks_diag_puts(out, limit, &at, " per_user_not_found=");
  sheng_aks_diag_putu(out, limit, &at, d->per_user_not_found);
  sheng_aks_diag_puts(out, limit, &at, " opens=");
  sheng_aks_diag_putu(out, limit, &at, d->opens);
  sheng_aks_diag_puts(out, limit, &at, " refused_opens=");
  sheng_aks_diag_putu(out, limit, &at, d->refused_opens);
  sheng_aks_diag_puts(out, limit, &at, " calls=");
  sheng_aks_diag_putu(out, limit, &at, d->calls);
  sheng_aks_diag_puts(out, limit, &at, " user_calls=");
  sheng_aks_diag_putu(out, limit, &at, d->user_calls);
  sheng_aks_diag_puts(out, limit, &at, " overflow_calls=");
  sheng_aks_diag_putu(out, limit, &at, d->overflow_calls);
  sheng_aks_diag_puts(out, limit, &at, " last_overflow_sel=");
  sheng_aks_diag_putx(out, limit, &at, d->last_overflow_sel);
  sheng_aks_diag_puts(out, limit, &at, "\nselectors:");
  unsigned any_sel = 0;
  for (unsigned sel = 0; sel < SHENG_AKS_DIAG_SELECTORS; ++sel) {
    if (!d->count[sel]) continue;
    any_sel = 1;
    sheng_aks_diag_puts(out, limit, &at, " ");
    sheng_aks_diag_putu(out, limit, &at, sel);
    sheng_aks_diag_puts(out, limit, &at, ":");
    sheng_aks_diag_putu(out, limit, &at, d->count[sel]);
    sheng_aks_diag_puts(out, limit, &at, ":");
    sheng_aks_diag_putx(out, limit, &at, (uint32_t)d->last_rc[sel]);
    if (d->user_count[sel]) {
      sheng_aks_diag_puts(out, limit, &at, "/u");
      sheng_aks_diag_putu(out, limit, &at, d->user_count[sel]);
      sheng_aks_diag_puts(out, limit, &at, ":");
      sheng_aks_diag_putx(out, limit, &at, (uint32_t)d->last_user_rc[sel]);
    }
  }
  if (!any_sel) sheng_aks_diag_puts(out, limit, &at, " none");
  sheng_aks_diag_puts(out, limit, &at, "\nrecent:");
  unsigned any_ring = 0;
  const uint32_t span = d->ring_seq < SHENG_AKS_DIAG_RING ? d->ring_seq : (uint32_t)SHENG_AKS_DIAG_RING;
  for (uint32_t i = 0; i < span; ++i) {
    const uint32_t s = d->ring_seq - span + 1u + i;
    const struct sheng_aks_ring_entry *e = &d->ring[(s - 1u) & (SHENG_AKS_DIAG_RING - 1u)];
    if (e->seq != s) continue;
    any_ring = 1;
    sheng_aks_diag_puts(out, limit, &at, " ");
    sheng_aks_diag_putu(out, limit, &at, e->seq);
    sheng_aks_diag_puts(out, limit, &at, ":pid=");
    sheng_aks_diag_puti(out, limit, &at, e->pid);
    sheng_aks_diag_puts(out, limit, &at, ":sel=");
    sheng_aks_diag_putu(out, limit, &at, e->selector);
    sheng_aks_diag_puts(out, limit, &at, ":in=");
    if (e->in_count) sheng_aks_diag_puti(out, limit, &at, e->in0_i32);
    else sheng_aks_diag_puts(out, limit, &at, "none");
    sheng_aks_diag_puts(out, limit, &at, ":rc=");
    sheng_aks_diag_putx(out, limit, &at, (uint32_t)e->rc);
  }
  if (!any_ring) sheng_aks_diag_puts(out, limit, &at, " none");
  if (at == 0 || out[at - 1] != '\n') out[at++] = '\n';
  out[at] = '\0';
  return at;
}
#endif

#define SHENG_AKS_LOAD(symbol) (&(symbol) ? __atomic_load_n(&(symbol), __ATOMIC_RELAXED) : 0u)
extern _Bool native_aks_state_enabled(void) __attribute__((weak_import));
extern uint32_t native_aks_lock_state(void) __attribute__((weak_import));
extern int native_aks_per_user_not_found(void) __attribute__((weak_import));
extern size_t native_aks_device_id(uint8_t *out, size_t capacity) __attribute__((weak_import));
extern volatile uint32_t native_keyevents_stage __attribute__((weak_import));
extern volatile uint32_t native_keyevents_refused_opens __attribute__((weak_import));
extern volatile uint32_t native_aks_opens __attribute__((weak_import));
extern volatile uint32_t native_aks_calls __attribute__((weak_import));
extern volatile uint32_t native_aks_user_calls __attribute__((weak_import));
extern volatile uint32_t native_aks_overflow_calls __attribute__((weak_import));
extern volatile uint32_t native_aks_last_overflow_sel __attribute__((weak_import));
extern volatile uint32_t native_aks_sel_count[SHENG_AKS_DIAG_SELECTORS] __attribute__((weak_import));
extern volatile int32_t native_aks_sel_rc[SHENG_AKS_DIAG_SELECTORS] __attribute__((weak_import));
extern volatile uint32_t native_aks_user_sel_count[SHENG_AKS_DIAG_SELECTORS] __attribute__((weak_import));
extern volatile int32_t native_aks_user_sel_rc[SHENG_AKS_DIAG_SELECTORS] __attribute__((weak_import));
extern volatile uint32_t native_aks_ring_seq __attribute__((weak_import));
extern struct sheng_aks_ring_entry native_aks_ring[SHENG_AKS_DIAG_RING] __attribute__((weak_import));
static size_t unixnu_aks_append_device_id(char *text, size_t at, size_t cap, const uint8_t *id, size_t id_len) {
  if (!text || !id || !id_len || at + 16 >= cap) return at;
  static const char hex[] BDE_DC = "0123456789abcdef";
  const size_t limit = cap - 2;
  sheng_aks_diag_puts(text, limit, &at, "device_id=");
  for (size_t i = 0; i < id_len && at + 2 <= limit; ++i) {
    text[at++] = hex[id[i] >> 4];
    text[at++] = hex[id[i] & 0xfu];
  }
  text[at++] = '\n';
  text[at] = '\0';
  return at;
}
static int unixnu_aks_diag SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  struct sheng_aks_diag *diag = IOMallocData(sizeof *diag);
  char *text = IOMallocData(SHENG_AKS_DIAG_TEXT);
  int error = ENOMEM;
  if (diag && text) {
    memset(diag, 0, sizeof *diag);
    diag->enabled = &native_aks_state_enabled ? (uint32_t)native_aks_state_enabled() : 0u;
    diag->stage = SHENG_AKS_LOAD(native_keyevents_stage);
    diag->lock_state = &native_aks_lock_state ? native_aks_lock_state() : 0u;
    diag->per_user_not_found = &native_aks_per_user_not_found ? (uint32_t)(native_aks_per_user_not_found() > 0) : 0u;
    diag->opens = SHENG_AKS_LOAD(native_aks_opens);
    diag->refused_opens = SHENG_AKS_LOAD(native_keyevents_refused_opens);
    diag->calls = SHENG_AKS_LOAD(native_aks_calls);
    diag->user_calls = SHENG_AKS_LOAD(native_aks_user_calls);
    diag->overflow_calls = SHENG_AKS_LOAD(native_aks_overflow_calls);
    diag->last_overflow_sel = SHENG_AKS_LOAD(native_aks_last_overflow_sel);
    for (unsigned s = 0; s < SHENG_AKS_DIAG_SELECTORS; ++s) {
      if (&native_aks_sel_count) diag->count[s] = __atomic_load_n(&native_aks_sel_count[s], __ATOMIC_RELAXED);
      if (&native_aks_sel_rc) diag->last_rc[s] = __atomic_load_n(&native_aks_sel_rc[s], __ATOMIC_RELAXED);
      if (&native_aks_user_sel_count) diag->user_count[s] = __atomic_load_n(&native_aks_user_sel_count[s], __ATOMIC_RELAXED);
      if (&native_aks_user_sel_rc) diag->last_user_rc[s] = __atomic_load_n(&native_aks_user_sel_rc[s], __ATOMIC_RELAXED);
    }
    if (&native_aks_ring_seq && &native_aks_ring) {
      diag->ring_seq = __atomic_load_n(&native_aks_ring_seq, __ATOMIC_ACQUIRE);
      for (unsigned i = 0; i < SHENG_AKS_DIAG_RING; ++i) {
        const uint32_t seq = __atomic_load_n(&native_aks_ring[i].seq, __ATOMIC_ACQUIRE);
        struct sheng_aks_ring_entry copy = {
            .pid = __atomic_load_n(&native_aks_ring[i].pid, __ATOMIC_RELAXED),
            .selector = __atomic_load_n(&native_aks_ring[i].selector, __ATOMIC_RELAXED),
            .in_count = __atomic_load_n(&native_aks_ring[i].in_count, __ATOMIC_RELAXED),
            .in0_i32 = __atomic_load_n(&native_aks_ring[i].in0_i32, __ATOMIC_RELAXED),
            .rc = __atomic_load_n(&native_aks_ring[i].rc, __ATOMIC_RELAXED),
        };
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (seq && __atomic_load_n(&native_aks_ring[i].seq, __ATOMIC_RELAXED) == seq) {
          copy.seq = seq;
          diag->ring[i] = copy;
        }
      }
    }
    size_t length = sheng_aks_diag_text(diag, text, SHENG_AKS_DIAG_TEXT);
    if (&native_aks_device_id) {
      uint8_t dev_id[32];
      const size_t id_len = native_aks_device_id(dev_id, sizeof dev_id);
      if (id_len > 0 && id_len <= sizeof dev_id) {
        length = unixnu_aks_append_device_id(text, length, SHENG_AKS_DIAG_TEXT, dev_id, id_len);
      }
    }
    error = SYSCTL_OUT(req, text, length);
  }
  if (diag) IOFreeData(diag, sizeof *diag);
  if (text) IOFreeData(text, SHENG_AKS_DIAG_TEXT);
  return error;
}
static const char d_aks_diag[] BDE_DC = "AppleKeyStoreState selector, per-user handle, device_id and recent-call telemetry";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_aks_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            unixnu_aks_diag, "A", d_aks_diag);

extern void native_wifi_logf(int, const char *, ...) __attribute__((weak_import));
/* Opt-in capture of the cache loader's own error log. Runs on the log writer,
 * reads one fixed file and stops after two minutes; ordinary boots do no I/O. */
void boot_cache_loader_log_capture(unsigned now) {
  static int enabled = -1, last_error = -1;
  static unsigned next_read;
  static uint64_t last_size = UINT64_MAX;
  static struct timespec last_modified;
  static char *buffer;
  enum {capacity = 8192};
  if (enabled < 0) {
    uint32_t value = 0;
    enabled = PE_parse_boot_argn("cache-log", &value, sizeof value) && value == 1;
  }
  if (!enabled || !&native_wifi_logf) return;
  if (now > 120) { if (buffer) {IOFreeData(buffer, capacity); buffer = NULL;} return; }
  if (now < 10 || now < next_read) return;
  next_read = now + 4;
  vfs_context_t ctx = vfs_context_kernel();
  vnode_t vp = NULLVP;
  const char *path = "/private/var/log/com.apple.xpc.launchd/launchd_cache_loader.log";
  int error = vnode_open(path, FREAD, 0, 0, &vp, ctx);
  struct vnode_attr va;
  VATTR_INIT(&va); VATTR_WANTED(&va, va_data_size); VATTR_WANTED(&va, va_modify_time);
  if (!error) error = vnode_getattr(vp, &va, ctx);
  if (!error && (va.va_data_size != last_size ||
      va.va_modify_time.tv_sec != last_modified.tv_sec || va.va_modify_time.tv_nsec != last_modified.tv_nsec)) {
    if (!buffer) buffer = IOMallocData(capacity);
    if (!buffer) error = ENOMEM;
    else {
      uint64_t offset = va.va_data_size > capacity ? va.va_data_size - capacity : 0;
      int length = (int)(va.va_data_size - offset), resid = length;
      error = vn_rdwr(UIO_READ, vp, buffer, length, (off_t)offset, UIO_SYSSPACE,
          IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
      if (!error && resid >= 0 && resid <= length) {
        length -= resid; last_size = va.va_data_size; last_modified = va.va_modify_time;
        native_wifi_logf(6, "cache-loader-file: size %llu offset %llu bytes %d mtime %llu.%09u", last_size, offset, length,
            (unsigned long long)last_modified.tv_sec, (unsigned)last_modified.tv_nsec);
        for (int at = 0; at < length;) {
          int n = 0;
          while (at + n < length && n < 76 && buffer[at + n] != '\n') ++n;
          if (n) native_wifi_logf(6, "cache-loader-file %u: %.*s", (unsigned)(offset + at), n, buffer + at);
          at += n;
          if (at < length && buffer[at] == '\n') ++at;
        }
      } else if (!error) error = EIO;
    }
  }
  if (vp) vnode_close(vp, FREAD, ctx);
  if (error != last_error) {last_error = error; native_wifi_logf(6, "cache-loader-file: read status %d", error);}
}

enum {DiagMaxFiles = 128, DiagPath = 192, DiagDepth = 0, DiagChunk = 256 * 1024, DiagNote = 32768};
struct diag_file {char path[DiagPath]; uint64_t size, offset; uint32_t mode, uid, gid, root, keep;};
static struct diag_file *diag_files;
static uint32_t diag_count, diag_skipped_count;
static void *cache_input;
static uint32_t cache_input_size, cache_keep;
uint32_t boot_cache_input_ready(void) {return __atomic_load_n(&cache_input_size,__ATOMIC_ACQUIRE);}
void boot_cache_input_capture(user_addr_t address,uint64_t size) {
  uint32_t enabled=0;
  if(!PE_parse_boot_argn("cache-log",&enabled,sizeof enabled) || enabled!=1 ||
      !address || size<32 || size>4*1024*1024 || boot_cache_input_ready())return;
  void *data=IOMallocAligned((size_t)size,PAGE_SIZE);
  if(!data)return;
  if(copyin(address,data,(size_t)size)){IOFreeAligned(data,(size_t)size);return;}
  cache_input=data;
  __atomic_store_n(&cache_input_size,(uint32_t)size,__ATOMIC_RELEASE);
}
static const char *const cache_paths[]={
  "/System/Library/xpc/launchd.plist", "/private/var/ngpu/xpc/launchd.plist",
  "/private/var/log/com.apple.xpc.launchd/launchd_cache_loader.log"
};
static int cache_path(const char *path) {
  if(!boot_cache_input_ready())return 0;
  for(unsigned i=0;i<sizeof cache_paths/sizeof cache_paths[0];++i)if(!strcmp(path,cache_paths[i]))return 1;
  return 0;
}

static char *diag_note;   // diag-skipped.txt
static size_t diag_note_used;
volatile uint32_t boot_diag_files, boot_diag_skipped, boot_diag_errors;
volatile uint32_t boot_diag_alloc;   // the scan's allocations that failed: 1 the file table, 2 the note

#include "BootLatencyTrace.h"
#include "BootLatencyFiles.h"
static void *latency_data;static uint32_t latency_size;
enum {LatencyCapacity=16+524288*72};

static const char *const diag_roots[] = {
  "/private/var/mobile/Library/Caches/com.apple.backboardd/m2v/frames.trace",
  "/private/var/root/Library/Caches/com.apple.backboardd/m2v/frames.trace",
  "/private/var/tmp/NativeAdrenoMetal.trace/frames.trace",
  "/private/var/tmp/NativeAdrenoMetal.cache",
  "/Users/Shared/unixnu-test",
  "/Library/Logs/DiagnosticReports",
  "/Library/Logs/DiagnosticReports/Retired",
  "/Users/unixnu/Library/Logs/DiagnosticReports",
  "/Users/unixnu/Library/Logs/DiagnosticReports/Retired",
  "/private/var/mobile/Library/Logs/CrashReporter",
  "/private/var/root/Library/Logs/CrashReporter",
};
extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
// The kernel's rings, as text (kernel.rings.txt), formatted at the scan so its length is known and emitted as it was then.
extern volatile uint64_t (*native_legacy_ring)[2] __attribute__((weak_import));
extern volatile uint32_t native_legacy_ring_cap __attribute__((weak_import));
extern volatile uint32_t native_legacy_ring_count __attribute__((weak_import));
extern volatile uint64_t native_legacy_snap[64][2] __attribute__((weak_import));
extern volatile uint32_t native_legacy_snap_count __attribute__((weak_import));
extern volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern volatile uint64_t (*native_adreno_tl)[8] __attribute__((weak_import));
extern volatile uint32_t native_adreno_tl_cap __attribute__((weak_import));
extern volatile uint32_t native_adreno_tl_count __attribute__((weak_import));
extern volatile uint32_t native_gop_wait_ring_count __attribute__((weak_import));
extern volatile uint64_t native_gop_wait_ring[64][3] __attribute__((weak_import));
extern volatile uint32_t native_gop_wait_reasons[4] __attribute__((weak_import));
extern char *PE_boot_args(void);
extern char boot_log_autoreset_text[200];
enum {DiagRings = 4194304};
static char *rings_text;
static size_t rings_len;
static uint32_t rings_keep;
extern uint32_t native_gpu_trace_snapshot(void *,uint32_t) __attribute__((weak_import));
static void *gpu_trace_data[1];
static uint32_t gpu_trace_size[1];
static const char *gpu_trace_name[1]={"gpu.trace.bin"};
static const uint32_t gpu_trace_capacity[1]={32+(65536+4096)*120};

static void note(const char *text, const char *path, int error) {
  if (!diag_note) return;
  int n = snprintf(diag_note + diag_note_used, DiagNote - diag_note_used, "%s %s %d\n", text, path, error);
  if (n > 0 && diag_note_used + (size_t)n < DiagNote) diag_note_used += (size_t)n;
}

static void add(const char *path, uint32_t root, vfs_context_t ctx) {
  const unsigned macos_limit=bl_macos_file_limit(path);
  if(!bl_latency_file(path) && !cache_path(path) && !macos_limit)return;
  vnode_t file = NULLVP;
  int error = vnode_lookup(path, 0, &file, ctx);
  if (error) {note("lookup", path, error); ++boot_diag_errors; return;}
  struct vnode_attr va;
  VATTR_INIT(&va);
  VATTR_WANTED(&va, va_data_size);
  VATTR_WANTED(&va, va_mode);
  VATTR_WANTED(&va, va_uid);
  VATTR_WANTED(&va, va_gid);
  error = vnode_getattr(file, &va, ctx);
  vnode_put(file);
  if (error) {note("getattr", path, error); ++boot_diag_errors; return;}
  if (diag_count >= DiagMaxFiles) {note("unlisted", path, (int)(va.va_data_size >> 10)); ++diag_skipped_count; return;}
  struct diag_file *f = &diag_files[diag_count++];
  strlcpy(f->path, path, sizeof f->path);
  f->size = va.va_data_size; f->mode = va.va_mode; f->uid = va.va_uid; f->gid = va.va_gid; f->root = root; f->keep = 0;
  f->offset=0;
  if(macos_limit && f->size>macos_limit){
    note("truncated",path,(int)(f->size>>10));
    const size_t length=strlen(path);
    if(length>=4 && !strcmp(path+length-4,".png")){--diag_count;return;}
    if(length>=4 && !strcmp(path+length-4,".log"))f->offset=f->size-macos_limit;
    f->size=macos_limit;
  }
}

static void scan(const char *path, unsigned depth, uint32_t root, vfs_context_t ctx) {
  vnode_t dir = NULLVP;
  int error = vnode_lookup(path, 0, &dir, ctx);
  if (error) {note("lookup", path, error); ++boot_diag_errors; return;}
  if (vnode_vtype(dir) == VREG) {vnode_put(dir); add(path, root, ctx); return;}
  if (vnode_vtype(dir) != VDIR) {vnode_put(dir); return;}
  char *buffer = IOMallocData(8192);
  char *child = IOMallocData(DiagPath);
  if (!buffer || !child) {vnode_put(dir); if (buffer) IOFreeData(buffer, 8192); if (child) IOFreeData(child, DiagPath); return;}
  off_t offset = 0;
  for (int eof = 0; !eof;) {
    uio_t uio = uio_create(1, offset, UIO_SYSSPACE, UIO_READ);
    if (!uio) break;
    uio_addiov(uio, CAST_USER_ADDR_T(buffer), 8192);
    int count = 0;
    error = VNOP_READDIR(dir, uio, 0, &eof, &count, ctx);
    const size_t got = 8192 - (size_t)uio_resid(uio);
    offset = uio_offset(uio);
    uio_free(uio);
    if (error) {note("readdir", path, error); ++boot_diag_errors; break;}
    if (!got) break;
    for (size_t at = 0; at + offsetof(struct dirent, d_name) <= got;) {
      const struct dirent *d = (const struct dirent *)(buffer + at);
      if (!d->d_reclen) {eof = 1; break;}
      at += d->d_reclen;
      if (!d->d_ino || (d->d_namlen == 1 && d->d_name[0] == '.') || (d->d_namlen == 2 && d->d_name[0] == '.' && d->d_name[1] == '.')) continue;
      if ((size_t)snprintf(child, DiagPath, "%s/%.*s", path, (int)d->d_namlen, d->d_name) >= DiagPath) {note("long", path, 0); continue;}
      if (d->d_type == DT_DIR) {
        if (depth < DiagDepth) scan(child, depth + 1, root, ctx);
        continue;
      }
      if (d->d_type != DT_REG) continue;
      add(child, root, ctx);
    }
  }
  IOFreeData(child, DiagPath);
  IOFreeData(buffer, 8192);
  vnode_put(dir);
}

// Root order first; inside a root the later name first (log files are numbered upward, so the newest comes first).
static int worth(const void *a, const void *b) {
  const struct diag_file *x = a, *y = b;
  if (x->root != y->root) return x->root < y->root ? -1 : 1;
  return -strcmp(x->path, y->path);
}

// Touch reports: kernel.touch.bin, the time of every report the touch driver handed to the HID event driver (HidInputProbe.cpp).
extern uint64_t mach_absolute_time(void);
extern void absolutetime_to_nanoseconds(uint64_t, uint64_t *);
extern volatile uint64_t *native_touch_report_ring __attribute__((weak_import));
extern volatile uint32_t native_touch_report_count __attribute__((weak_import));
enum {TouchRing = 65536};
// Display refresh ticks (LegacyDisplayProbe.cpp), kernel.vsync.bin: header "VSY1", total, kept, 0; then u64 (microseconds << 3) | event
// (0 armed, 1 sent, 2 idle stop, 3 late, 4 started, 5 refresh reported), oldest first.
#include "TouchTrace.h"
_Static_assert(sizeof(struct touch_trace_row) == 48, "TPR1 row");
extern const struct touch_trace_row *sheng_touch_trace_freeze(uint32_t *) __attribute__((weak_import));
extern unsigned native_legacy_prepare_report(char *,unsigned) __attribute__((weak_import));
static const struct touch_trace_row *path_trace;
static uint32_t path_total, path_kept;
extern uint64_t *native_legacy_vsync_ring __attribute__((weak_import));
extern volatile uint32_t native_legacy_vsync_count __attribute__((weak_import));
enum {VsyncRing = 65536};
// CPU frequency governor windows (CpuFreqProbe.cpp), kernel.cpufreq.bin: header "CPF1", total, kept, 0; then 32-byte records
// {u64 microseconds, u16 voted MHz[3], u16 running MHz[3], u16 busiest CPU per mille[3], u16 flags (1 touch boost, 2 frame floor), u32 0},
// domains 0 the A510s, 1 the A715/A710s, 2 the X3.
struct cpufreq_rec {uint64_t abs; uint16_t vote_mhz[3], state_mhz[3], busy_pm[3]; uint16_t flags; uint32_t reserved;};
_Static_assert(sizeof(struct cpufreq_rec) == 32, "cpufreq record");
extern struct cpufreq_rec *native_cpufreq_ring __attribute__((weak_import));
extern volatile uint32_t native_cpufreq_count __attribute__((weak_import));
enum {CpuFreqRing = 32768};
// The client sampler (BootUiTraceProbe.c): kernel.client.bin is its ring in time order (16-byte header "CLI1", u32 total, u32 kept, u32 flags;
// then 128-byte records {u64 microseconds, i32 pid, u16 state, i16 priority, u32 context switches, i32 mach_msg peer pid, u64 CPU time
// (mach units), u64 wait event, u64 frames[11] (pc, lr, nine callers)}); kernel.rings.txt has a C row per target (pid, shared cache
// slide, main image address, name). A record lasts until the next one of the same pid (unchanged blocked threads are not repeated).
// Flag 1: records with peer -2 carry the interrupted CPU number in the wait slot and the time observed on that CPU.
struct cs_rec {uint64_t abs; int32_t pid; uint16_t state; int16_t pri; uint32_t cs; int32_t peer; uint64_t cpu, wait, frames[11];};
struct cs_target {int pid; unsigned slide; uint64_t image, seen; char name[32];};
// CPU occupancy (BootUiTraceProbe.c), kernel.cpus.bin: header "CPU1", total, kept, 0; then 40-byte records {u64 microseconds, i16 priority
// of what runs on CPU 0..7, u8 idle thread on CPU 0..7 (2: the sampler itself), u8 processor state 0..7}.
struct cs_cpu {uint64_t abs; int16_t pri[8]; uint8_t idle[8], state[8];};
extern struct cs_cpu *boot_cpu_ring __attribute__((weak_import));
extern volatile uint32_t boot_cpu_count __attribute__((weak_import));
enum {CpuRing = 65536};
static uint32_t cpu_kept, cpu_keep;
// Process CPU time (BootUiTraceProbe.c), kernel.ptime.bin: header "PTM1", total, kept, 0; then 24-byte records {u64 microseconds of the
// pass, i32 pid, u32 user microseconds, u32 system microseconds since the pid's last pass (100 ms apart), i16 base priority, u16 0}.
struct cs_ptime {uint64_t abs; int32_t pid; uint32_t user_us, system_us; int16_t priority; uint16_t reserved;};
extern struct cs_ptime *boot_ptime_ring __attribute__((weak_import));
extern const char *boot_ptime_name(int) __attribute__((weak_import));   // the name the CPU time pass saw: a process gone by the export has none
extern volatile uint32_t boot_ptime_count __attribute__((weak_import));
enum {PtimeRing = 131072};   // BootUiTraceProbe.c CS_PTIME_RING
static uint32_t ptime_kept, ptime_keep;
// Large GPU allocations (the driver's BoAlloc hook, NativeAdrenoPublish.cpp), kernel.boalloc.bin: header "BOA1", total, kept, 0; then
// 256-byte records {the driver's 56-byte phase record (u64 microseconds entered; u32 KiB, flags, then microseconds: limit lock, create,
// wire, clean, lock, dispatch, discard; u32 spans, i32 status, u32 0), i32 pid, u32 0, then the caller's user stack: u64 shared cache
// slide, u64 frames[16], two images {u64 Mach-O header address, u8 uuid[16]}, u32 frame count, u32 walk error}.
struct bo_trace {uint64_t entered; uint32_t kib, flags, limit_us, create_us, wire_us, clean_us, lock_us, dispatch_us, discard_us, spans;
  int32_t status; uint32_t reserved;};
struct boot_user_image {uint64_t base; uint8_t uuid[16];};
struct boot_user_stack {uint64_t slide, frames[16]; struct boot_user_image images[2]; uint32_t count, error;};
struct boalloc_rec {struct bo_trace trace; int32_t pid; uint32_t reserved; struct boot_user_stack stack;};
_Static_assert(sizeof(struct boalloc_rec) == 256, "boalloc record");
extern void (*native_adreno_bo_hook)(const struct bo_trace *) __attribute__((weak_import));
extern void boot_user_stack_here(struct boot_user_stack *) __attribute__((weak_import));
enum {BoAllocRing = 8192};
static struct boalloc_rec *boalloc_ring;
static volatile uint32_t boalloc_count;
static uint32_t boalloc_kept, boalloc_keep;
static void boalloc_hook(const struct bo_trace *trace) {
  struct boalloc_rec r;
  memset(&r, 0, sizeof r);
  r.trace = *trace; r.pid = proc_selfpid();
  if (&boot_user_stack_here) boot_user_stack_here(&r.stack);
  const uint32_t n = __atomic_fetch_add(&boalloc_count, 1, __ATOMIC_RELAXED);
  boalloc_ring[n & (BoAllocRing - 1)] = r;
}
extern void boot_client_sampler_start(void) __attribute__((weak_import));
extern struct cs_rec *boot_client_ring __attribute__((weak_import));
extern volatile uint32_t boot_client_count __attribute__((weak_import));
extern struct cs_target boot_client_targets[32] __attribute__((weak_import));
extern volatile unsigned boot_client_target_count __attribute__((weak_import));
enum {ClientRing = 262144};   // BootUiTraceProbe.c CS_RING
static uint32_t client_kept, client_keep;
static uint32_t touch_kept,touch_keep;
static uint32_t vsync_kept,vsync_keep,cpufreq_kept,cpufreq_keep;

static void latency_tick(void) {
  if (!&native_legacy_swapstat || native_legacy_swapstat[9] < 50) return;   // the home screen draws
  boot_latency_start();
  if (&boot_client_sampler_start) boot_client_sampler_start();
  // Everything below allocates only now, once the home screen draws: nothing of this trace runs during startup.
  if (&native_adreno_bo_hook && !boalloc_ring) {
    boalloc_ring = IOMallocAligned(sizeof(struct boalloc_rec) * BoAllocRing, PAGE_SIZE);
    if (boalloc_ring) {memset(boalloc_ring, 0, sizeof(struct boalloc_rec) * BoAllocRing); native_adreno_bo_hook = boalloc_hook;}
  }
  if (&native_legacy_vsync_ring && !native_legacy_vsync_ring) {
    uint64_t *ticks = IOMallocAligned(sizeof(uint64_t) * VsyncRing, PAGE_SIZE);
    if (ticks) {memset(ticks, 0, sizeof(uint64_t) * VsyncRing); native_legacy_vsync_ring = ticks;}
  }
  if (&native_cpufreq_ring && !native_cpufreq_ring) {
    struct cpufreq_rec *windows = IOMallocAligned(sizeof(struct cpufreq_rec) * CpuFreqRing, PAGE_SIZE);
    if (windows) {memset(windows, 0, sizeof(struct cpufreq_rec) * CpuFreqRing); native_cpufreq_ring = windows;}
  }
  if (&native_touch_report_ring && !native_touch_report_ring) {
    uint64_t *touches = IOMallocAligned(sizeof(uint64_t) * TouchRing, PAGE_SIZE);
    if (touches) {memset(touches, 0, sizeof(uint64_t) * TouchRing); native_touch_report_ring = touches;}
  }
}

// Scene screenshots (boot-arg shots=<first second of log time>, absent or 0: none): bursts of DiagBurst shots 50 ms apart (about six
// frames at 120 Hz), one burst every DiagBurstEvery seconds from that second on, up to DiagShots, of the panel at quarter resolution (every
// fourth pixel of every fourth row), kept in memory and exported as screen-<seconds>-<index in the burst>.bgrx (16-byte header "SHOT", u32
// width, height, stride, then BGRX rows). Shots of one burst show a picture that alternates between frames; a static scene repeats. They are
// analysed by code only.
enum {DiagShots = 24, DiagBurst = 6, DiagBurstEvery = 10};
extern volatile uint64_t native_gop_virtual __attribute__((weak_import));
extern void native_legacy_direct_snapshot(void) __attribute__((weak_import));   // direct scanout: the surface on screen into the boot memory
static uint8_t *shot_data[DiagShots];
static uint32_t shot_time[DiagShots], shot_index[DiagShots], shot_w, shot_h, shot_taken, shot_first, shot_first_read, shots_kept;
static void shot_tick(unsigned now) {
  if (!shot_first_read) {shot_first_read = 1; if (!PE_parse_boot_argn("shots", &shot_first, sizeof shot_first)) shot_first = 0;}
  if (!shot_first || shot_taken >= DiagShots || now < shot_first + (shot_taken / DiagBurst) * DiagBurstEvery) return;
  for (unsigned k = 0; k < DiagBurst && shot_taken < DiagShots; ++k) {
    if (k) IOSleep(50);
    PE_Video video = {};
    if (!(&native_gop_virtual && native_gop_virtual && !PE_current_console(&video) && video.v_depth == 32 && video.v_width >= 4 &&
          video.v_height >= 4 && video.v_width <= 16384 && video.v_height <= 16384 && video.v_rowBytes >= video.v_width * 4)) {
      ++shot_taken;
      continue;
    }
    const uint32_t w = (uint32_t)video.v_width / 4, h = (uint32_t)video.v_height / 4;
    const unsigned n = shot_taken++;
    shot_data[n] = IOMallocAligned((size_t)w * h * 4, PAGE_SIZE);
    if (!shot_data[n]) continue;
    if (&native_legacy_direct_snapshot) native_legacy_direct_snapshot();
    for (uint32_t y = 0; y < h; ++y) {
      uint32_t *out = (uint32_t *)(shot_data[n] + (size_t)y * w * 4);
      const uint32_t *in = (const uint32_t *)(uintptr_t)(native_gop_virtual + (uint64_t)y * 4 * video.v_rowBytes);
      for (uint32_t x = 0; x < w; ++x) out[x] = in[x * 4];
    }
    shot_w = w; shot_h = h; shot_time[n] = now; shot_index[n] = k;
  }
}

// Called once per diagnostic log round; starts the latency collectors and takes the scene screenshots.
void boot_diag_shot_tick(unsigned now) {latency_tick();shot_tick(now);}

#define RT(...) do {if (rings_len + 160 < DiagRings) {int n_ = snprintf(rings_text + rings_len, DiagRings - rings_len, __VA_ARGS__); if (n_ > 0) rings_len += (size_t)n_;}} while (0)
// One text file with every kernel ring of the batch: lines are "<tag> fields", 64-bit microseconds on the uptime clock the render
// server's traces use (CLOCK_UPTIME_RAW), so rows join by time.
static void rings_build(void) {
  if (!rings_text) rings_text = IOMallocAligned(DiagRings, PAGE_SIZE);
  rings_len = 0;
  if (!rings_text) return;
  const char *args = PE_boot_args();
  const size_t alen = args ? strlen(args) : 0;
  RT("# boot-args seen by the kernel: length %lu first32 [%.32s] last32 [%s]\n", (unsigned long)alen, args ? args : "", alen > 32 ? args + alen - 32 : (args ? args : ""));
  RT("# autoreset: %s\n", boot_log_autoreset_text);
  if (&native_legacy_prepare_report) {
    char status[256];
    native_legacy_prepare_report(status, sizeof status);
    RT("# display: %s; vsync ring allocated=%u recorded=%u\n", status,
       (unsigned)(&native_legacy_vsync_ring && native_legacy_vsync_ring != NULL),
       &native_legacy_vsync_count ? native_legacy_vsync_count : 0);
  }
  if (&native_legacy_ring_count && &native_legacy_ring_cap && native_legacy_ring_cap) {
    const uint32_t n = native_legacy_ring_count;
    RT("# swap ring: S <us> <event 1 validated 2 fence wait 3 fence passed 4 flip 5 latch 6 retire 7 copy offer 8 blank> <slot or -1> <validated depth> <fences out> <tag> (total %u)\n", n);
    const uint32_t cap = native_legacy_ring_cap;
    for (uint32_t i = n > cap ? n - cap : 0; i < n; ++i) {
      const uint64_t t = native_legacy_ring[i & (cap - 1)][0], v = native_legacy_ring[i & (cap - 1)][1];
      RT("S %llu %u %d %u %u %x\n", t, (unsigned)(v >> 56), (int)((v >> 48) & 0xff) - 1, (unsigned)((v >> 40) & 0xff), (unsigned)((v >> 24) & 0xff), (unsigned)(v & 0xffffff));
    }
    if (&native_legacy_snap_count && native_legacy_snap_count) {
      RT("# swap snapshot: the 64 events before the first validation to flip over 100 ms\n");
      for (unsigned i = 0; i < 64; ++i) {
        const uint64_t t = native_legacy_snap[i][0], v = native_legacy_snap[i][1];
        RT("N %llu %u %d %u %u %x\n", t, (unsigned)(v >> 56), (int)((v >> 48) & 0xff) - 1, (unsigned)((v >> 40) & 0xff), (unsigned)((v >> 24) & 0xff), (unsigned)(v & 0xffffff));
      }
    }
    RT("# swap stats: validated %u kicks %u refused(transferred %u not ready %u no head %u latch in flight %u) fence waits %u copy %u blank %u flips %u latches %u retires %u slow(>100ms) %u longest %uus total %uus max depth %u\n",
       native_legacy_swapstat[0], native_legacy_swapstat[1], native_legacy_swapstat[2], native_legacy_swapstat[3], native_legacy_swapstat[4], native_legacy_swapstat[5],
       native_legacy_swapstat[6], native_legacy_swapstat[7], native_legacy_swapstat[8], native_legacy_swapstat[9], native_legacy_swapstat[10], native_legacy_swapstat[11],
       native_legacy_swapstat[12], native_legacy_swapstat[13], native_legacy_swapstat[14], native_legacy_swapstat[15]);
  }
  if (&native_adreno_tl_count && &native_adreno_tl_cap && native_adreno_tl_cap) {
    const uint32_t n = native_adreno_tl_count;
    RT("# gpu timeline: T <fence> <buffers> <submit us> <cp start ticks> <cp end ticks> (19.2 MHz) <level at submit> <ring status 1 attached 2 stamps 4 page 8 acquired 16 read> <pid> <seen retired us> <ring> <priority+1> <gpu role> <ring the CP ran> <switch in flight> <restarts that replayed it> <replay us> (total %u; raw words, zero when the CP wrote nothing)\n", n);
    const uint32_t cap = native_adreno_tl_cap;
    for (uint32_t i = n > cap ? n - cap : 0; i < n; ++i) {
      const volatile uint64_t *r = native_adreno_tl[i & (cap - 1)];
      RT("T %u %u %llu %llu %llu %u %u %d %llu %u %u %u %u %u %u %llu\n", (unsigned)(r[0] & 0xffffffffu), (unsigned)((r[0] >> 32) & 0x03ffffffu), r[1], r[2], r[3], (unsigned)(r[4] & 0xffffffffu),
         (unsigned)(r[0] >> 58), (int)(r[4] >> 32), r[5], (unsigned)(r[6] & 15), (unsigned)((r[6] >> 4) & 15), (unsigned)((r[6] >> 8) & 255),
         (unsigned)((r[6] >> 16) & 15), (unsigned)((r[6] >> 20) & 15), (unsigned)((r[6] >> 24) & 255), r[7]);
    }
  }
  if (&boot_client_target_count && boot_client_target_count) {
    RT("# client sampler targets: C <pid> <shared cache slide hex> <main image address hex> <name> <first seen us> (samples %u, kernel.client.bin)\n", client_kept);
    for (unsigned i = 0; i < boot_client_target_count && i < 32; ++i) {
      uint64_t seen = 0;
      absolutetime_to_nanoseconds(boot_client_targets[i].seen, &seen);
      RT("C %d %x %llx %s %llu\n", boot_client_targets[i].pid, boot_client_targets[i].slide, boot_client_targets[i].image, boot_client_targets[i].name, seen / 1000);
    }
  }
  {
    // Names of every pid in the allocation and CPU time rings: N <pid> <name>.
    int seen[512]; unsigned seen_n = 0;   // every process that ran: the CPU time ring names them all
    #define NOTE_PID(p_) do {const int p__ = (p_); unsigned k_ = 0; while (k_ < seen_n && seen[k_] != p__) ++k_; \
      if (k_ == seen_n && seen_n < 512 && p__ > 0) {seen[seen_n++] = p__; char nm_[32] = {0}; proc_name(p__, nm_, sizeof nm_); \
        if (!nm_[0] && &boot_ptime_name && boot_ptime_name(p__)) strlcpy(nm_, boot_ptime_name(p__), sizeof nm_); RT("N %d %s\n", p__, nm_);}} while (0)
    RT("# pid names (allocation and CPU time rings): N <pid> <name>; kernel reference boot_diag_shot_tick=%llx (unslides unnest frames)\n",
       (unsigned long long)(uintptr_t)&boot_diag_shot_tick);
    if (boalloc_kept) {const uint32_t kept = boalloc_kept > BoAllocRing ? BoAllocRing : boalloc_kept; for (uint32_t i = 0; i < kept; ++i) NOTE_PID(boalloc_ring[(boalloc_kept - kept + i) & (BoAllocRing - 1)].pid);}
    if (ptime_kept) {const uint32_t kept = ptime_kept > PtimeRing ? PtimeRing : ptime_kept; for (uint32_t i = 0; i < kept; ++i) NOTE_PID(boot_ptime_ring[(ptime_kept - kept + i) & (PtimeRing - 1)].pid);}
    #undef NOTE_PID
  }
  if (&native_gop_wait_ring_count) {
    const uint32_t n = native_gop_wait_ring_count;
    RT("# scanout waits that ended without a swap after 100 ms or more (the object waited on is the presenter's swap slot): W <us> <waited ms> <reason 0 deadline 1 interrupted 2 other> <pid> <swap offered> <delivered> <online> <requested ms> (total %u; reasons: deadline %u interrupted %u other %u woken with a swap %u)\n",
       n, native_gop_wait_reasons[0], native_gop_wait_reasons[1], native_gop_wait_reasons[2], native_gop_wait_reasons[3]);
    for (uint32_t i = n > 64 ? n - 64 : 0; i < n; ++i) {
      const volatile uint64_t *r = native_gop_wait_ring[i & 63];
      RT("W %llu %llu %u %u %u %u %u %u\n", r[0], (r[1] & 0xffffffffffffffull) / 1000000, (unsigned)(r[1] >> 56), (unsigned)(r[2] & 0xffffffffu), (unsigned)((r[2] >> 32) & 1),
         (unsigned)((r[2] >> 33) & 1), (unsigned)((r[2] >> 34) & 1), (unsigned)(r[2] >> 40));
    }
  }
}

// The stream's length (without the 16-byte blob header) for at most budget bytes, after scanning the roots; 0 when nothing could be read.
uint64_t boot_diag_scan(uint64_t budget) {
  // The scan's only zero return is a failed allocation ([diag] status=-8 in i84edf75a1 and, with the table from page memory,
  // in id02fe1633): both come from page allocations, as the export's staging does (IOMallocAligned, 256 KiB, which works), and
  // boot_diag_alloc names the one that failed.
  if (!diag_files) diag_files = IOMallocAligned(sizeof(struct diag_file) * DiagMaxFiles, PAGE_SIZE);
  if (!diag_note) diag_note = IOMallocAligned(DiagNote, PAGE_SIZE);
  boot_diag_alloc = (diag_files ? 0 : 1) | (diag_note ? 0 : 2);
  if (!diag_files || !diag_note) return 0;
  diag_count = diag_skipped_count = 0; diag_note_used = 0; diag_note[0] = 0;
  const char *note_name = "diag-skipped.txt";
  uint64_t used = 8 + 4 + 1 + 4 + 24 + strlen(note_name) + DiagNote;   // head with root "/", the note file at its full size
  cache_keep=boot_cache_input_ready();
  if(cache_keep) {
    used+=24+strlen("launchd-parser-input.plist")+cache_keep;
    if(used>budget){cache_keep=0;return 0;}
    vfs_context_t ctx=vfs_context_kernel();
    for(unsigned i=0;i<sizeof cache_paths/sizeof cache_paths[0];++i)add(cache_paths[i],0,ctx);
    boot_diag_files=0;
    for(uint32_t i=0;i<diag_count;++i) {
      struct diag_file *f=&diag_files[i];uint64_t cost=24+strlen(f->path+1)+f->size;
      if(f->size>4*1024*1024 || cost>budget-used){note("cache-budget",f->path,(int)f->size);continue;}
      f->keep=1;used+=cost;++boot_diag_files;
    }
    return used;
  }
  latency_size=0;
  if(!latency_data)latency_data=IOMallocAligned(LatencyCapacity,PAGE_SIZE);
  if(latency_data) {
    uint32_t n=boot_latency_snapshot(latency_data,LatencyCapacity);
    if(n && used+24+strlen("kernel.latency.bin")+n<=budget){latency_size=n;used+=24+strlen("kernel.latency.bin")+n;}
    else if(n)note("latency-budget","kernel.latency.bin",(int)n);
  }
  // Freeze the GPU data before scanning other files, and reserve its export budget first.
  for(unsigned i=0;i<1;++i) {
    gpu_trace_size[i]=0;
    if(!&native_gpu_trace_snapshot)continue;
    if(!gpu_trace_data[i])gpu_trace_data[i]=IOMallocAligned(gpu_trace_capacity[i],PAGE_SIZE);
    if(!gpu_trace_data[i]){note("gpu-allocate",gpu_trace_name[i],-1);continue;}
    uint32_t n=native_gpu_trace_snapshot(gpu_trace_data[i],gpu_trace_capacity[i]);
    if(n && used+24+strlen(gpu_trace_name[i])+n<=budget){gpu_trace_size[i]=n;used+=24+strlen(gpu_trace_name[i])+n;}
    else if(n)note("gpu-budget",gpu_trace_name[i],(int)n);
  }
  // The scene screenshots, which a run asks for by shots, come before the files: they are what such a run is for.
  shots_kept = 0;
  for (unsigned i = 0; i < DiagShots; ++i) {
    if (!shot_data[i]) continue;
    const uint64_t cost = 24 + strlen("screen-000-0.bgrx") + 16 + (uint64_t)shot_w * shot_h * 4;
    if (used + cost <= budget) {++shots_kept; used += cost;} else shot_time[i] = 0xffffffffu;
  }
  path_total = 0;
  path_trace = sheng_touch_trace_freeze ? sheng_touch_trace_freeze(&path_total) : NULL;
  path_kept = path_total > TouchTraceCapacity ? TouchTraceCapacity : path_total;
  if (path_trace) {
    const uint64_t cost = 24 + strlen("kernel.touchpath.bin") + 16 + (uint64_t)path_kept * sizeof(*path_trace);
    if (used + cost <= budget) used += cost;
    else {note("touch-budget", "kernel.touchpath.bin", (int)path_kept); path_trace = NULL;}
  }
  rings_keep=0;
  // Files are scanned before optional exports. Frame records have first claim
  // on the budget, so fast IPC and scene data cannot displace the causal trace.
  vfs_context_t ctx = vfs_context_kernel();
  // dasd aborts on a nil path for this bundle resource: whether the kernel sees it (diag-skipped.txt "resource <path> <errno>").
  {
    static const char dasd_model[]="/usr/libexec/freezer_app_ranking_model.mlmodelc";
    vnode_t model=NULLVP;const int error=vnode_lookup(dasd_model,0,&model,ctx);
    if(!error)vnode_put(model);
    note("resource",dasd_model,error);
  }
  for(unsigned i=0;i<sizeof diag_roots/sizeof diag_roots[0];++i)scan(diag_roots[i],0,i,ctx);
  qsort(diag_files,diag_count,sizeof diag_files[0],worth);
  unsigned crash_count[BlCrashProcessCount]={0};uint64_t crash_bytes=0;uint32_t files_kept=0;
  for(uint32_t i=0;i<diag_count;++i) {
    struct diag_file *f=&diag_files[i];int process=bl_crash_process(f->path);
    uint64_t cost=24+strlen(f->path)-1+f->size;
    if(process>=0 && (crash_count[process]>=2 || f->size>4*1024*1024 || crash_bytes+f->size>8*1024*1024))continue;
    if(used+cost>budget){note("skipped",f->path,(int)(f->size>>10));++diag_skipped_count;continue;}
    f->keep=1;used+=cost;++files_kept;
    if(process>=0){++crash_count[process];crash_bytes+=f->size;}
  }
  boot_diag_files=files_kept;
  client_kept = (&boot_client_count && &boot_client_ring && boot_client_ring) ? boot_client_count : 0;
  cpu_kept = (&boot_cpu_count && &boot_cpu_ring && boot_cpu_ring) ? boot_cpu_count : 0;
  ptime_kept = (&boot_ptime_count && &boot_ptime_ring && boot_ptime_ring) ? boot_ptime_count : 0;
  boalloc_kept = boalloc_ring ? boalloc_count : 0;
  rings_build();
  if (rings_text && rings_len) {
    const uint64_t cost = 24 + strlen("kernel.rings.txt") + rings_len;
    if (used + cost <= budget) {rings_keep = 1; used += cost;}
  }
  client_keep = 0;
  touch_keep = 0;
  ptime_keep = 0;
  if (ptime_kept) {
    const uint32_t kept = ptime_kept > PtimeRing ? PtimeRing : ptime_kept;
    const uint64_t cost = 24 + strlen("kernel.ptime.bin") + 16 + (uint64_t)kept * sizeof(struct cs_ptime);
    if (used + cost <= budget) {ptime_keep = 1; used += cost;}
  }
  cpu_keep = 0;
  if (cpu_kept) {
    const uint32_t kept = cpu_kept > CpuRing ? CpuRing : cpu_kept;
    const uint64_t cost = 24 + strlen("kernel.cpus.bin") + 16 + (uint64_t)kept * sizeof(struct cs_cpu);
    if (used + cost <= budget) {cpu_keep = 1; used += cost;}
  }
  boalloc_keep = 0;
  if (boalloc_kept) {
    const uint32_t kept = boalloc_kept > BoAllocRing ? BoAllocRing : boalloc_kept;
    const uint64_t cost = 24 + strlen("kernel.boalloc.bin") + 16 + (uint64_t)kept * sizeof(struct boalloc_rec);
    if (used + cost <= budget) {boalloc_keep = 1; used += cost;}
  }
  vsync_keep = cpufreq_keep = 0;
  vsync_kept = (&native_legacy_vsync_count && &native_legacy_vsync_ring && native_legacy_vsync_ring) ? native_legacy_vsync_count : 0;
  if (&native_legacy_vsync_ring && native_legacy_vsync_ring) {
    const uint32_t kept = vsync_kept > VsyncRing ? VsyncRing : vsync_kept;
    const uint64_t cost = 24 + strlen("kernel.vsync.bin") + 16 + (uint64_t)kept * 8;
    if (used + cost <= budget) {vsync_keep = 1; used += cost;}
  }
  cpufreq_kept = (&native_cpufreq_count && &native_cpufreq_ring && native_cpufreq_ring) ? native_cpufreq_count : 0;
  if (cpufreq_kept) {
    const uint32_t kept = cpufreq_kept > CpuFreqRing ? CpuFreqRing : cpufreq_kept;
    const uint64_t cost = 24 + strlen("kernel.cpufreq.bin") + 16 + (uint64_t)kept * sizeof(struct cpufreq_rec);
    if (used + cost <= budget) {cpufreq_keep = 1; used += cost;}
  }
  touch_kept = (&native_touch_report_count && &native_touch_report_ring && native_touch_report_ring) ? native_touch_report_count : 0;
  if (touch_kept) {
    const uint32_t kept = touch_kept > TouchRing ? TouchRing : touch_kept;
    const uint64_t cost = 24 + strlen("kernel.touch.bin") + 16 + (uint64_t)kept * 8;
    if (used + cost <= budget) {touch_keep = 1; used += cost;}
  }
  if (client_kept) {
    const uint32_t kept = client_kept > ClientRing ? ClientRing : client_kept;
    const uint64_t cost = 24 + strlen("kernel.client.bin") + 16 + (uint64_t)kept * sizeof(struct cs_rec);
    if (used + cost <= budget) {client_keep = 1; used += cost;}
  }
  boot_diag_skipped = diag_skipped_count;
  return used;
}

typedef int (*boot_diag_emit_t)(const void *, uint32_t, void *);
static int put_head(boot_diag_emit_t emit, void *arg, const char *path, uint32_t mode, uint32_t uid, uint32_t gid, uint64_t size) {
  uint8_t head[24];
  const uint32_t plen = (uint32_t)strlen(path), fields[4] = {plen, mode, uid, gid};
  memcpy(head, fields, 16); memcpy(head + 16, &size, 8);
  return emit(head, sizeof head, arg) || emit(path, plen, arg);
}

// Emits the stream the last scan measured; each file goes out at its scanned size (zero-filled when it shrank or could not be read, cut
// when it grew), so the length always equals boot_diag_scan's. Returns the first nonzero emit result.
int boot_diag_stream(boot_diag_emit_t emit, void *arg) {
  uint8_t *chunk = IOMallocAligned(DiagChunk, PAGE_SIZE);
  if (!chunk) return -1;
  vfs_context_t ctx = vfs_context_kernel();
  int rc = emit("M2VCACH1", 8, arg);
  const uint32_t root_len = 1, count = boot_diag_files + 1 + rings_keep + client_keep + touch_keep + !!path_trace + vsync_keep + cpufreq_keep + cpu_keep + boalloc_keep + ptime_keep + !!gpu_trace_size[0] + !!latency_size + shots_kept + !!cache_keep;
  if (!rc) rc = emit(&root_len, 4, arg);
  if (!rc) rc = emit("/", 1, arg);
  if (!rc) rc = emit(&count, 4, arg);
  if(!rc && cache_keep) {
    rc=put_head(emit,arg,"launchd-parser-input.plist",0100644,0,0,cache_keep);
    for(uint32_t at=0;at<cache_keep && !rc;) {
      uint32_t n=cache_keep-at;if(n>65536)n=65536;
      rc=emit((const char *)cache_input+at,n,arg);at+=n;
    }
  }
  for(unsigned i=0;i<1 && !rc;++i)if(gpu_trace_size[i]) {
    rc=put_head(emit,arg,gpu_trace_name[i],0100644,0,0,gpu_trace_size[i]);
    for(uint32_t at=0;at<gpu_trace_size[i] && !rc;) {
      uint32_t n=gpu_trace_size[i]-at;if(n>65536)n=65536;
      rc=emit((const char *)gpu_trace_data[i]+at,n,arg);at+=n;
    }
  }
  if(!rc && latency_size) {
    rc=put_head(emit,arg,"kernel.latency.bin",0100644,0,0,latency_size);
    for(uint32_t at=0;at<latency_size && !rc;) {
      uint32_t n=latency_size-at;if(n>65536)n=65536;
      rc=emit((const char *)latency_data+at,n,arg);at+=n;
    }
  }
  if (!rc && rings_keep) {
    rc = put_head(emit, arg, "kernel.rings.txt", 0100644, 0, 0, rings_len);
    for (size_t at = 0; !rc && at < rings_len;) {
      const uint32_t n = rings_len - at < 65536 ? (uint32_t)(rings_len - at) : 65536;
      rc = emit(rings_text + at, n, arg);
      at += n;
    }
  }
  for (unsigned i = 0; !rc && i < DiagShots; ++i) {
    if (!shot_data[i] || shot_time[i] == 0xffffffffu) continue;
    char name[24];
    snprintf(name, sizeof name, "screen-%03u-%u.bgrx", shot_time[i] % 1000, shot_index[i] % 10);
    const uint32_t row = shot_w * 4, head[4] = {'S' | 'H' << 8 | 'O' << 16 | (uint32_t)'T' << 24, shot_w, shot_h, row};
    rc = put_head(emit, arg, name, 0100644, 0, 0, 16 + (uint64_t)row * shot_h);
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t y = 0; !rc && y < shot_h; ++y) rc = emit(shot_data[i] + (size_t)y * row, row, arg);
  }
  if (!rc && boalloc_keep) {
    const uint32_t total = boalloc_kept, kept = total > BoAllocRing ? BoAllocRing : total;
    const uint32_t head[4] = {'B' | 'O' << 8 | 'A' << 16 | (uint32_t)'1' << 24, total, kept, 0};
    rc = put_head(emit, arg, "kernel.boalloc.bin", 0100644, 0, 0, 16 + (uint64_t)kept * sizeof(struct boalloc_rec));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {
      const uint32_t n = kept - at < 512 ? kept - at : 512;
      for (uint32_t k = 0; k < n; ++k) {
        struct boalloc_rec out = boalloc_ring[(total - kept + at + k) & (BoAllocRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(out.trace.entered, &ns);
        out.trace.entered = ns / 1000;
        memcpy(chunk + (size_t)k * sizeof out, &out, sizeof out);
      }
      rc = emit(chunk, n * sizeof(struct boalloc_rec), arg);
      at += n;
    }
  }
  if (!rc && cpu_keep) {
    const uint32_t cpu_total = cpu_kept, kept = cpu_total > CpuRing ? CpuRing : cpu_total;
    const uint32_t head[4] = {'C' | 'P' << 8 | 'U' << 16 | (uint32_t)'1' << 24, cpu_total, kept, 0};
    rc = put_head(emit, arg, "kernel.cpus.bin", 0100644, 0, 0, 16 + (uint64_t)kept * sizeof(struct cs_cpu));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {
      const uint32_t n = kept - at < 4096 ? kept - at : 4096;
      for (uint32_t k = 0; k < n; ++k) {
        struct cs_cpu out = boot_cpu_ring[(cpu_total - kept + at + k) & (CpuRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(out.abs, &ns);
        out.abs = ns / 1000;
        memcpy(chunk + (size_t)k * sizeof out, &out, sizeof out);
      }
      rc = emit(chunk, n * sizeof(struct cs_cpu), arg);
      at += n;
    }
  }
  if (!rc && ptime_keep) {
    const uint32_t total = ptime_kept, kept = total > PtimeRing ? PtimeRing : total;
    const uint32_t head[4] = {'P' | 'T' << 8 | 'M' << 16 | (uint32_t)'1' << 24, total, kept, 0};
    rc = put_head(emit, arg, "kernel.ptime.bin", 0100644, 0, 0, 16 + (uint64_t)kept * sizeof(struct cs_ptime));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {
      const uint32_t n = kept - at < 8192 ? kept - at : 8192;
      for (uint32_t k = 0; k < n; ++k) {
        struct cs_ptime out = boot_ptime_ring[(total - kept + at + k) & (PtimeRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(out.abs, &ns);
        out.abs = ns / 1000;
        memcpy(chunk + (size_t)k * sizeof out, &out, sizeof out);
      }
      rc = emit(chunk, n * sizeof(struct cs_ptime), arg);
      at += n;
    }
  }
  if (!rc && touch_keep) {
    const uint32_t touch_total = touch_kept, kept = touch_total > TouchRing ? TouchRing : touch_total;
    const uint32_t head[4] = {'T' | 'C' << 8 | 'H' << 16 | (uint32_t)'1' << 24, touch_total, kept, 0};
    rc = put_head(emit, arg, "kernel.touch.bin", 0100644, 0, 0, 16 + (uint64_t)kept * 8);
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {   // oldest first, microseconds since boot
      const uint32_t n = kept - at < 8192 ? kept - at : 8192;
      for (uint32_t k = 0; k < n; ++k) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(native_touch_report_ring[(touch_total - kept + at + k) & (TouchRing - 1)], &ns);
        const uint64_t us = ns / 1000;
        memcpy(chunk + (size_t)k * 8, &us, 8);
      }
      rc = emit(chunk, n * 8, arg);
      at += n;
    }
  }
  if (!rc && path_trace) {
    const uint32_t head[4] = {'T' | 'P' << 8 | 'R' << 16 | (uint32_t)'1' << 24,
                              path_total, path_kept, sizeof(*path_trace)};
    rc = put_head(emit, arg, "kernel.touchpath.bin", 0100644, 0, 0, 16 + (uint64_t)path_kept * sizeof(*path_trace));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < path_kept;) {
      const uint32_t index = (path_total - path_kept + at) % TouchTraceCapacity;
      uint32_t n = path_kept - at;
      if (n > TouchTraceCapacity - index) n = TouchTraceCapacity - index;
      if (n > DiagChunk / sizeof(*path_trace)) n = DiagChunk / sizeof(*path_trace);
      rc = emit(path_trace + index, n * sizeof(*path_trace), arg);
      at += n;
    }
  }
  if (!rc && vsync_keep) {
    const uint32_t total = vsync_kept, kept = total > VsyncRing ? VsyncRing : total;
    const uint32_t head[4] = {'V' | 'S' << 8 | 'Y' << 16 | (uint32_t)'1' << 24, total, kept, 0};
    rc = put_head(emit, arg, "kernel.vsync.bin", 0100644, 0, 0, 16 + (uint64_t)kept * 8);
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {
      const uint32_t n = kept - at < 8192 ? kept - at : 8192;
      for (uint32_t k = 0; k < n; ++k) {
        const uint64_t v = native_legacy_vsync_ring[(total - kept + at + k) & (VsyncRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(v >> 3, &ns);
        const uint64_t out = ((ns / 1000) << 3) | (v & 7);
        memcpy(chunk + (size_t)k * 8, &out, 8);
      }
      rc = emit(chunk, n * 8, arg);
      at += n;
    }
  }
  if (!rc && cpufreq_keep) {
    const uint32_t total = cpufreq_kept, kept = total > CpuFreqRing ? CpuFreqRing : total;
    const uint32_t head[4] = {'C' | 'P' << 8 | 'F' << 16 | (uint32_t)'1' << 24, total, kept, 0};
    rc = put_head(emit, arg, "kernel.cpufreq.bin", 0100644, 0, 0, 16 + (uint64_t)kept * sizeof(struct cpufreq_rec));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {
      const uint32_t n = kept - at < 4096 ? kept - at : 4096;
      for (uint32_t k = 0; k < n; ++k) {
        struct cpufreq_rec r = native_cpufreq_ring[(total - kept + at + k) & (CpuFreqRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(r.abs, &ns);
        r.abs = ns / 1000;
        memcpy(chunk + (size_t)k * sizeof r, &r, sizeof r);
      }
      rc = emit(chunk, n * sizeof(struct cpufreq_rec), arg);
      at += n;
    }
  }
  if (!rc && client_keep) {
    const uint32_t client_total = client_kept, kept = client_total > ClientRing ? ClientRing : client_total;
    const uint32_t head[4] = {'C' | 'L' << 8 | 'I' << 16 | (uint32_t)'1' << 24, client_total, kept, 1};
    rc = put_head(emit, arg, "kernel.client.bin", 0100644, 0, 0, 16 + (uint64_t)kept * sizeof(struct cs_rec));
    if (!rc) rc = emit(head, sizeof head, arg);
    for (uint32_t at = 0; !rc && at < kept;) {   // oldest first, microseconds since boot
      const uint32_t n = kept - at < 1024 ? kept - at : 1024;
      for (uint32_t k = 0; k < n; ++k) {
        struct cs_rec out = boot_client_ring[(client_total - kept + at + k) & (ClientRing - 1)];
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(out.abs, &ns);
        out.abs = ns / 1000;
        memcpy(chunk + (size_t)k * sizeof out, &out, sizeof out);
      }
      rc = emit(chunk, n * sizeof(struct cs_rec), arg);
      at += n;
    }
  }
  for (uint32_t i = 0; !rc && i < diag_count; ++i) {
    const struct diag_file *f = &diag_files[i];
    if (!f->keep) continue;
    rc = put_head(emit, arg, f->path + 1, f->mode, f->uid, f->gid, f->size);
    vnode_t vp = NULLVP;
    int error = rc ? 0 : vnode_open(f->path, FREAD, 0, 0, &vp, ctx);
    if (error) {note("open", f->path, error); ++boot_diag_errors; vp = NULLVP;}
    for (uint64_t at = 0; !rc && at < f->size;) {
      const uint32_t want = f->size - at < DiagChunk ? (uint32_t)(f->size - at) : DiagChunk;
      int resid = (int)want;
      memset(chunk, 0, want);
      if (vp && (error = vn_rdwr(UIO_READ, vp, (caddr_t)chunk, (int)want, (off_t)(f->offset+at), UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid,
                                 vfs_context_proc(ctx)))) {
        note("read", f->path, error); ++boot_diag_errors;
        vnode_close(vp, FREAD, ctx); vp = NULLVP;
      }
      rc = emit(chunk, want, arg);
      at += want;
    }
    if (vp) vnode_close(vp, FREAD, ctx);
  }
  // The note last, at the size the scan reserved.
  if (!rc) rc = put_head(emit, arg, "diag-skipped.txt", 0100644, 0, 0, DiagNote);
  if (!rc) {memset(diag_note + diag_note_used, 0, DiagNote - diag_note_used); rc = emit(diag_note, DiagNote, arg);}
  IOFreeAligned(chunk, DiagChunk);
  return rc;
}
