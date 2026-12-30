/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Portable manager for the ADSP sensor protection domain: see NuwaSensorsCore.h. */
#include <stddef.h>
#include "NuwaSensorsCore.h"

enum {
    kResponseMs = 2000,
    kSendRetryMs = 200,
    kAttrMs = 5000,
    kAttrTries = 3,
    kStreamTries = 8,
    kBackoffMaxMs = 60000,
    kDiscoveryMs = 15000,
    kQuietMs = 10000,
    kBudget = 160,
    kIdleMaxMs = 60000,
    kOrientIntervalUs = 40000,   /* accelerometer's slowest rate while orientation is computed: 25 Hz */
    kCompassAccelGyroUs = 10000, /* 100 Hz accel+gyro while compass is enabled (UniXNU/QcomQshSensors) */
    kCompassMagUs = 20000,       /* 50 Hz magnetometer while compass is enabled */
    kCompassRotvUs = 20000,      /* rotv stream at 50 Hz while compass is enabled */
    kCompassMinIntervalUs = 20000, /* cap rotv streaming at 50 Hz */
    kCompassMaxIntervalUs = 100000, /* floor rotv streaming at 10 Hz when an interval is given */
};

static const char *const kNames[NSK_COUNT] = {"accel", "gyro", "mag", "light", "prox", "pressure", "rotv", "mag_cal"};
static const char *const kDefaultTypes[NSK_COUNT] = {"accel", "gyro", "", "ambient_light", "proximity", "", "rotv", "mag_cal"};

const char *nuwa_sns_kind_name(unsigned kind)
{
    return kind < NSK_COUNT ? kNames[kind] : "?";
}

static void zero_bytes(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

static void copy_text(char *to, uint32_t cap, const char *from)
{
    uint32_t i = 0;
    if (!to || !cap) return;
    for (; from && from[i] && i + 1 < cap; ++i) to[i] = from[i];
    to[i] = 0;
}

static int same_text(const char *a, const char *b)
{
    uint32_t i = 0;
    for (; a && b && a[i] && b[i]; ++i) if (a[i] != b[i]) return 0;
    return a && b && a[i] == b[i];
}

static uint64_t now_ms(const NuwaSnsCore *c)
{
    return c->ops && c->ops->now_ms ? c->ops->now_ms(c->ops->context) : 0;
}

static uint64_t backoff_ms(unsigned tries)
{
    const unsigned shift = tries > 7 ? 6 : (tries ? tries - 1 : 0);
    const uint64_t ms = 1000ull << shift;
    return ms > kBackoffMaxMs ? kBackoffMaxMs : ms;
}

/* ---- tiny text builder for diagnostic lines ---- */
typedef struct {
    char *out;
    uint32_t cap, len;
} Txt;

static void txt_reset(Txt *t, char *out, uint32_t cap)
{
    t->out = out;
    t->cap = cap;
    t->len = 0;
    if (out && cap) out[0] = 0;
}
static void txt_char(Txt *t, char c)
{
    if (t->len + 1 < t->cap) {t->out[t->len++] = c; t->out[t->len] = 0;}
}
static void txt_str(Txt *t, const char *s)
{
    for (uint32_t i = 0; s && s[i]; ++i) txt_char(t, s[i]);
}
static void txt_dec(Txt *t, int64_t value)
{
    char digits[24];
    unsigned n = 0;
    uint64_t v;
    if (value < 0) {txt_char(t, '-'); v = (uint64_t)0 - (uint64_t)value;}
    else v = (uint64_t)value;
    do {digits[n++] = (char)('0' + v % 10); v /= 10;} while (v && n < sizeof digits);
    while (n) txt_char(t, digits[--n]);
}
static int ordinary(NuwaSnsCore *c)
{
    if (c->cfg.log >= 2) return 1;
    if (!c->cfg.log || !c->budget) return 0;
    c->budget--;
    return 1;
}

static void trace_line(NuwaSnsCore *c, const char *what, const char *a, int64_t av, const char *b, int64_t bv)
{
    Txt t;
    txt_reset(&t, c->line, sizeof c->line);
    txt_str(&t, "[sensors] ");
    txt_str(&t, what);
    if (a) {txt_char(&t, ' '); txt_str(&t, a); if (av >= 0) {txt_char(&t, '='); txt_dec(&t, av);}}
    if (b) {txt_char(&t, ' '); txt_str(&t, b); if (bv >= 0) {txt_char(&t, '='); txt_dec(&t, bv);}}
    if (c->ops && c->ops->trace) c->ops->trace(c->ops->context, c->line);
}

static void fail_line(NuwaSnsCore *c, unsigned kind, int32_t stage, int32_t error, const char *why)
{
    Txt t;
    c->error = error;
    c->failures++;
    txt_reset(&t, c->line, sizeof c->line);
    txt_str(&t, "[sensors] FAIL st=");
    txt_dec(&t, -stage);
    txt_str(&t, " err=");
    txt_dec(&t, error);
    if (kind < NSK_COUNT) {txt_str(&t, " sensor="); txt_str(&t, kNames[kind]);}
    txt_char(&t, ' ');
    txt_str(&t, why);
    if (c->ops && c->ops->trace) c->ops->trace(c->ops->context, c->line);
}

/* ---- configuration ---- */
void nuwa_sns_config_defaults(NuwaSnsConfig *cfg)
{
    if (!cfg) return;
    zero_bytes(cfg, sizeof *cfg);
    cfg->mode = NSC_MODE_SERVICES;
    for (unsigned i = 0; i < 3; ++i) nsp_axes_identity(&cfg->axes[i]);
    cfg->als_permille = 1000;
    for (unsigned k = 0; k < NSK_COUNT; ++k) copy_text(cfg->type[k], NSP_TYPE_MAX, kDefaultTypes[k]);
    cfg->hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO;
    cfg->log = 1;
    cfg->compass_mode = NSC_COMPASS_MODE_FUSION;
}

void nuwa_sns_mode_decode(unsigned mode, NuwaSnsMode *out)
{
    if (!out) return;
    out->mode = (mode & 3u) ? (mode & 3u) : NSC_MODE_SERVICES;
    out->orient = (mode & 0x10u) ? 1u : 0u;
    out->light = (mode & 0x20u) ? 1u : 0u;
    out->prox = (mode & 0x40u) ? 1u : 0u;
    out->sensor_only = (mode & 0x80u) ? 1u : 0u;
    out->rpc = (mode & 0x100u) ? 1u : 0u;
    out->compass = (mode & 0x200u) ? 1u : 0u;
}

void nuwa_sns_core_stage(NuwaSnsCore *c, int32_t stage, int32_t error)
{
    if (!c) return;
    c->stage = stage;
    if (error) c->error = error;
}

/* ---- orientation ---- */
#define ORIENT_G (1ll << 16)
#define ORIENT_TOP (8 * ORIENT_G)

void nuwa_sns_orient_init(int *state, int *candidate, uint64_t *since_ms)
{
    *state = NSO_UNKNOWN;
    *candidate = NSO_UNKNOWN;
    *since_ms = 0;
}

static int64_t orient_abs(int64_t v) {return v < 0 ? -v : v;}

static int orient_classify(int state, int64_t x, int64_t y, int64_t z)
{
    const int64_t ax = orient_abs(x), ay = orient_abs(y), az = orient_abs(z);
    if (ax > ORIENT_TOP || ay > ORIENT_TOP || az > ORIENT_TOP) return state;
    const int64_t length = x * x + y * y + z * z;   /* 32.32, bounded by 3 * 2^38 */
    if (length * 100 < 36 * (ORIENT_G * ORIENT_G) || length * 100 > 196 * (ORIENT_G * ORIENT_G)) return state;
    if (az * az * 100 >= 72 * length) return z < 0 ? NSO_FACE_UP : NSO_FACE_DOWN;   /* 0.85 squared */
    if ((ax * ax + ay * ay) * 100 < 16 * length) return state;                     /* 0.4 squared */
    const int portrait = y < 0 ? NSO_PORTRAIT : NSO_UPSIDE_DOWN;
    const int landscape = x < 0 ? NSO_LANDSCAPE_LEFT : NSO_LANDSCAPE_RIGHT;
    const int leading = ay >= ax ? portrait : landscape;
    if (leading == state || (ay >= ax ? ay * 10 >= ax * 13 : ax * 10 >= ay * 13)) return leading;
    return state;
}

int nuwa_sns_orient_update(int *state, int *candidate, uint64_t *since_ms, int32_t x, int32_t y, int32_t z, uint64_t now_ms_now)
{
    const int shown = orient_classify(*state, x, y, z);
    if (shown == *state) {
        *candidate = shown;
        return -1;
    }
    if (shown != *candidate) {
        *candidate = shown;
        *since_ms = now_ms_now;
        return -1;
    }
    if (now_ms_now - *since_ms < NSO_HOLD_MS) return -1;
    *state = shown;
    return shown;
}

/* ---- requests ---- */
static int conn_busy(const NuwaSnsCore *c, unsigned conn)
{
    if (conn >= NSC_CONNS || c->conn[conn].pending) return 1;
    /* One in-flight request on the shared port unless the owner gave a per-connection send. */
    if (!(c->ops && c->ops->send_conn)) {
        for (unsigned i = 0; i < NSC_CONNS; ++i)
            if (c->conn[i].pending) return 1;
    }
    return 0;
}

static int send_request(NuwaSnsCore *c, unsigned conn, const NspSuid *suid, uint32_t msg_id, const uint8_t *payload,
                        uint32_t length, uint32_t arg)
{
    uint8_t message[160], qmi[200];
    NuwaSnsConn *k;
    const uint32_t n = nsp_build_client_request(message, sizeof message, suid, msg_id, NSP_DELIVERY_WAKEUP, payload, length, -1);
    uint16_t txn;
    uint32_t q;
    int rc;
    if (conn >= NSC_CONNS) {c->failures++; return -1;}
    k = &c->conn[conn];
    txn = (uint16_t)(k->next_txn + 1);
    if (!txn) txn = 1;
    q = n ? nsp_build_qmi_request(qmi, sizeof qmi, txn, message, n, 0) : 0;
    if (!q) {c->failures++; return -1;}
    if (c->ops && c->ops->send_conn) rc = c->ops->send_conn(c->ops->context, conn, qmi, q);
    else if (c->ops && c->ops->send) rc = c->ops->send(c->ops->context, qmi, q);
    else rc = -1;
    if (rc) {
        c->refused++;
        return -1;
    }
    k->next_txn = txn;
    k->pending = 1;
    k->pending_txn = txn;
    k->pending_msg = msg_id;
    k->pending_arg = arg;
    k->sent_ms = now_ms(c);
    c->sent++;
    return 0;
}

/* ---- state transitions ---- */
static void step(NuwaSnsCore *c);

static void restart(NuwaSnsCore *c)
{
    for (unsigned i = 0; i < NSC_CONNS; ++i) c->conn[i].pending = 0;
    for (unsigned k = 0; k < NSK_COUNT; ++k) {
        NuwaSnsSensor *s = &c->sensor[k];
        const uint32_t demand = s->demand_us;
        const uint32_t events = s->events, errors = s->errors, bad = s->bad, skipped = s->skipped;
        zero_bytes(s, sizeof *s);
        s->demand_us = demand;
        s->events = events;
        s->errors = errors;
        s->bad = bad;
        s->skipped = skipped;
        nsp_attrs_clear(&s->attrs);
    }
    c->lookup_sent = 0;
    for (unsigned i = 0; i <= NSK_COUNT; ++i) c->lookup_tries[i] = 0;
    c->lookup_retry_at = 0;
    c->discovery_done = c->discovery_logged = 0;
    nsc_compass_init(&c->compass);
    nsc_compass_set_mode(&c->compass, c->cfg.compass_mode);
}

void nuwa_sns_core_init(NuwaSnsCore *c, const NuwaSnsOps *ops, const NuwaSnsConfig *cfg)
{
    zero_bytes(c, sizeof *c);
    c->ops = ops;
    c->cfg = *cfg;
    if (!c->cfg.mode) c->cfg.mode = NSC_MODE_SERVICES;
    if (c->cfg.mode > NSC_MODE_STREAM) c->cfg.mode = NSC_MODE_STREAM;
    if (!c->cfg.als_permille) c->cfg.als_permille = 1000;
    for (unsigned i = 0; i < 3; ++i) if (!nsp_axes_valid(&c->cfg.axes[i])) nsp_axes_identity(&c->cfg.axes[i]);
    for (unsigned k = 0; k < NSK_COUNT; ++k) c->cfg.type[k][NSP_TYPE_MAX - 1] = 0;
    c->budget = kBudget;
    c->stage = NSC_MODE_SERVICES;
    nuwa_sns_orient_init(&c->orient_state, &c->orient_candidate, &c->orient_since_ms);
    restart(c);
    c->wait_since = now_ms(c);
}

void nuwa_sns_core_server(NuwaSnsCore *c, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation)
{
    if (!c) return;
    const uint64_t at = now_ms(c);
    if (up && c->up && c->node == node && c->port == port && c->instance == instance && c->generation == generation) return;
    if (c->up) {
        c->transitions++;
        if (c->transitions <= 16 || !(c->transitions % 64))
            trace_line(c, "service gone", "node", node, "gen", generation);
        restart(c);
        c->up = 0;
        c->wait_since = at;
    }
    c->generation = generation;
    if (!up) return;
    c->up = 1;
    c->node = node;
    c->port = port;
    c->instance = instance;
    c->discovery_started = at;
    c->transitions++;
    if (c->transitions <= 16 || !(c->transitions % 64))
        trace_line(c, "service up", "node", node, "port", port);
    step(c);
}

static void found_sensor(NuwaSnsCore *c, unsigned kind, const NspSuidEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[kind];
    if (!e->count) return;
    if (s->found) {
        s->suids = e->count + e->more;
        return;
    }
    s->found = 1;
    s->suid = e->suid[0];
    s->suids = e->count + e->more;
    s->attr_state = 0;
    s->attr_tries = 0;
    s->retry_at = 0;
    if (ordinary(c)) trace_line(c, "suid found", kNames[kind], (int64_t)s->suids, NULL, -1);
    if (c->ops && c->ops->found) c->ops->found(c->ops->context, kind);
}

static void lookup_event(NuwaSnsCore *c, const NspEvent *e)
{
    if (e->msg_id == NSP_MSG_SUID_EVENT) {
        NspSuidEvent se;
        if (nsp_parse_suid_event(e->payload, e->length, &se)) {c->malformed++; return;}
        int matched = 0;
        for (unsigned k = 0; k < NSK_COUNT; ++k) {
            if (c->cfg.type[k][0] && same_text(c->cfg.type[k], se.data_type)) {
                matched = 1;
                found_sensor(c, k, &se);
            }
        }
        if (!matched) c->unexpected++;
    } else if (e->msg_id == NSP_MSG_SUID_DONE_EVENT) {
        if (!c->discovery_done) {
            c->discovery_done = 1;
            if (ordinary(c)) trace_line(c, "discovery done", NULL, -1, NULL, -1);
        }
    } else if (e->msg_id == NSP_MSG_ERROR_EVENT) {
        int64_t error = -1;
        nsp_parse_error_event(e->payload, e->length, &error);
        if (ordinary(c)) trace_line(c, "lookup error", "error", error, NULL, -1);
    } else {
        c->unexpected++;
    }
}


static void emit_compass(NuwaSnsCore *c)
{
    uint8_t report[NSC_COMPASS_REPORT_BYTES];
    if (!c->cfg.compass || !c->ops || !c->ops->send_compass) return;
    if (nsc_compass_build_report(&c->compass, report, 0)) return;
    c->compass_reports++;
    c->ops->send_compass(c->ops->context, report);
}

static void rotv_event(NuwaSnsCore *c, const NspEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[NSK_ROTV];
    NspSensorEvent ev;
    if (nsp_parse_sensor_event(e->payload, e->length, &ev)) {s->bad++; c->malformed++; return;}
    if (ev.count < 4u) {s->bad++; return;}
    if (nsc_compass_set_rotv(&c->compass, ev.data, (int32_t)ev.status)) {s->bad++; return;}
    s->events++;
    s->sample_ms = now_ms(c);
    c->samples[NSK_ROTV]++;
    if (!s->first_logged && ordinary(c)) {
        s->first_logged = 1;
        trace_line(c, "first", kNames[NSK_ROTV], ev.status, NULL, -1);
    }
    if (c->cfg.compass && c->cfg.compass_mode == NSC_COMPASS_MODE_ROTV && c->compass.rotv_valid) emit_compass(c);
}

static void cal_event(NuwaSnsCore *c, const NspEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[NSK_MAGCAL];
    NspCalEvent ev;
    int32_t raw[3], mapped[3];
    unsigned i;
    if (nsp_parse_cal_event(e->payload, e->length, &ev)) {s->bad++; c->malformed++; return;}
    if (ev.count < 3u) {s->bad++; return;}
    for (i = 0; i < 3u; ++i) raw[i] = nsp_f32_fixed(ev.bias[i]);
    nsp_axes_apply(&c->cfg.axes[NSK_MAG], raw, mapped); /* identity unless sensors-axes says otherwise */
    nsc_compass_set_mag_cal(&c->compass, mapped, (int32_t)ev.status);
    s->events++;
    s->sample_ms = now_ms(c);
    c->samples[NSK_MAGCAL]++;
    if (!s->first_logged && ordinary(c)) {
        s->first_logged = 1;
        trace_line(c, "first", kNames[NSK_MAGCAL], ev.status, NULL, -1);
    }
}

static void data_event(NuwaSnsCore *c, unsigned kind, const NspEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[kind];
    NspSensorEvent ev;
    NuwaSnsSample out;
    zero_bytes(&out, sizeof out);
    out.kind = kind;
    out.timestamp = e->timestamp;
    if (nsp_parse_sensor_event(e->payload, e->length, &ev)) {s->bad++; c->malformed++; return;}
    out.status = (int32_t)ev.status;
    const unsigned need = kind <= NSK_MAG ? 3u : 1u;
    if (ev.count < need) {s->bad++; return;}
    for (unsigned i = 0; i < need && i < 3; ++i) out.milli[i] = nsp_f32_milli(ev.data[i]);
    if (kind <= NSK_MAG) {
        int32_t v[3];
        for (unsigned i = 0; i < 3; ++i) v[i] = kind == NSK_ACCEL ? nsp_f32_accel_g(ev.data[i]) : nsp_f32_fixed(ev.data[i]);
        nsp_axes_apply(&c->cfg.axes[kind], v, out.value);
    } else if (kind == NSK_LIGHT) {
        out.value[0] = (int32_t)nsp_f32_lux(ev.data[0], c->cfg.als_permille);
        out.value[1] = ev.count > 1 ? (int32_t)nsp_f32_scale(ev.data[1], 1, 1, 0, -0x7fffffffll, 0x7fffffffll) : 0;
    } else if (kind == NSK_PRESSURE) {
        out.value[0] = nsp_f32_pressure_kpa(ev.data[0]);
    } else {
        s->skipped++;
        return;
    }
    if (c->cfg.compass && kind == NSK_ACCEL) {
        nsc_compass_set_accel(&c->compass, out.value);
    } else if (c->cfg.compass && kind == NSK_GYRO) {
        nsc_compass_set_gyro_ts(&c->compass, out.value, e->timestamp);
        if (c->cfg.compass_mode == NSC_COMPASS_MODE_FUSION)
            (void)nsc_compass_apply_gyro_bias(&c->compass, out.value, out.value);
    } else if (c->cfg.compass && kind == NSK_MAG) {
        nsc_compass_set_mag(&c->compass, out.value, out.status);
        if (c->cfg.compass_mode == NSC_COMPASS_MODE_FUSION)
            (void)nsc_compass_apply_mag_bias(&c->compass, out.value, out.value);
    }
    s->events++;
    s->sample_ms = now_ms(c);
    s->last = out;
    c->samples[kind]++;
    if (!s->first_logged && ordinary(c)) {
        s->first_logged = 1;
        trace_line(c, "first", kNames[kind], (int64_t)out.value[0], NULL, -1);
    }
    if (c->ops && c->ops->sample) c->ops->sample(c->ops->context, &out);
    if (kind == NSK_ACCEL && c->cfg.orient) {
        const int state = nuwa_sns_orient_update(&c->orient_state, &c->orient_candidate, &c->orient_since_ms,
                                                 out.value[0], out.value[1], out.value[2], now_ms(c));
        if (state >= 0 && c->ops && c->ops->orientation) c->ops->orientation(c->ops->context, state);
    }
    if (c->cfg.compass && kind == NSK_ACCEL && c->cfg.compass_mode == NSC_COMPASS_MODE_FUSION &&
        c->sensor[NSK_MAG].active == NSC_OFF) {
        emit_compass(c);
    } else if (c->cfg.compass && kind == NSK_MAG && c->compass.accel_valid &&
               (c->cfg.compass_mode == NSC_COMPASS_MODE_FUSION || !c->compass.rotv_valid)) {
        emit_compass(c);
    }
}

static void proximity_event(NuwaSnsCore *c, const NspEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[NSK_PROX];
    NspProximityEvent ev;
    NuwaSnsSample out;
    zero_bytes(&out, sizeof out);
    if (nsp_parse_proximity_event(e->payload, e->length, &ev)) {s->bad++; c->malformed++; return;}
    out.kind = NSK_PROX;
    out.timestamp = e->timestamp;
    out.value[0] = ev.type == NSP_PROXIMITY_NEAR;
    out.value[1] = ev.raw_adc > 0x7fffffffu ? 0x7fffffff : (int32_t)ev.raw_adc;
    out.milli[0] = out.value[0] * 1000;
    out.status = (int32_t)ev.status;
    s->events++;
    s->sample_ms = now_ms(c);
    s->last = out;
    c->samples[NSK_PROX]++;
    if (c->ops && c->ops->sample) c->ops->sample(c->ops->context, &out);
}

static void sensor_event(NuwaSnsCore *c, unsigned kind, const NspEvent *e)
{
    NuwaSnsSensor *s = &c->sensor[kind];
    switch (e->msg_id) {
    case NSP_MSG_ATTR_EVENT:
        nsp_attrs_clear(&s->attrs);
        if (nsp_parse_attr_event(e->payload, e->length, &s->attrs)) {c->malformed++; s->attr_state = 3; return;}
        s->attr_state = 2;
        s->retry_at = 0;
        if (s->attrs.available == 0) {
            s->failed = 1;
            fail_line(c, kind, 2, -19, "hub reports the sensor unavailable");
        }
        return;
    case NSP_MSG_ERROR_EVENT: {
        int64_t error = -1;
        nsp_parse_error_event(e->payload, e->length, &error);
        s->errors++;
        if (s->errors <= 4) trace_line(c, "error event", kNames[kind], (int64_t)error, NULL, -1);
        return;
    }
    case NSP_MSG_SENSOR_EVENT:
        if (kind == NSK_PROX || kind == NSK_MAGCAL) {s->skipped++; return;}
        if (kind == NSK_ROTV) {rotv_event(c, e); return;}
        data_event(c, kind, e);
        return;
    case NSP_MSG_CAL_EVENT:
        if (kind == NSK_MAGCAL) cal_event(c, e);
        else s->skipped++;
        return;
    case NSP_MSG_PROXIMITY_EVENT:
    case NSP_MSG_PROXIMITY_RECURRENT:
        if (kind == NSK_PROX) proximity_event(c, e);
        else s->skipped++;
        return;
    default:
        s->skipped++;
        return;
    }
}

static void handle_report(NuwaSnsCore *c, const NspQmi *m)
{
    int has_client = 0;
    uint64_t client = 0;
    const uint8_t *message = 0;
    uint32_t length = 0;
    NspEvents events;
    NspEvent e;
    if (!c->up) {c->stale++; return;}
    if (nsp_qmi_report(m, &has_client, &client, &message, &length) || nsp_events_open(&events, message, length)) {
        c->malformed++;
        return;
    }
    c->reports++;
    if (!events.has_suid) {
        /* Reports must name their sensor's SUID (lookup SUID or one discovered sensor); never route an unnamed report
         * to the first discovered sensor. */
        c->unexpected++;
        if (c->unexpected <= 4 && ordinary(c)) trace_line(c, "report without suid", NULL, -1, NULL, -1);
        return;
    }
    if (nsp_suid_equal(&events.suid, &nsp_suid_lookup)) {
        int r;
        while ((r = nsp_events_next(&events, &e)) == 1) lookup_event(c, &e);
        if (r < 0) c->malformed++;
        return;
    }
    for (unsigned k = 0; k < NSK_COUNT; ++k) {
        NuwaSnsSensor *s = &c->sensor[k];
        if (!s->found || !nsp_suid_equal(&events.suid, &s->suid)) continue;
        int r;
        while ((r = nsp_events_next(&events, &e)) == 1) sensor_event(c, k, &e);
        if (r < 0) c->malformed++;
        return;
    }
    c->unexpected++;
}

static void sensor_stream_answer(NuwaSnsCore *c, unsigned kind, uint32_t msg, int ok, int timeout)
{
    NuwaSnsSensor *s = &c->sensor[kind];
    const uint64_t at = now_ms(c);
    (void)msg;
    if (ok) {
        const int changed = s->active != s->requested || s->active_rate != s->requested_rate;
        s->active = s->requested;
        s->active_rate = s->requested_rate;
        s->tries = 0;
        if (s->active && (changed || !s->active_since)) {
            s->active_since = at;
            s->first_logged = 0;
            s->quiet_logged = 0;
        }
        if (!s->active) s->active_since = 0;
        if (ordinary(c)) trace_line(c, "stream", kNames[kind], s->active == NSC_OFF ? 0 : s->active == NSC_ON_CHANGE ? 1 : 2, NULL, -1);
        return;
    }
    s->tries++;
    if (s->tries >= kStreamTries) {
        s->failed = 1;
        fail_line(c, kind, 3, timeout ? -60 : -13, "stream request refused repeatedly; given up until service restarts");
        return;
    }
    s->retry_at = at + backoff_ms(s->tries);
    if (s->tries <= 2) trace_line(c, "stream retry", kNames[kind], (int64_t)s->tries, NULL, -1);
}

static void handle_response(NuwaSnsCore *c, unsigned conn, const NspQmi *m)
{
    NuwaSnsConn *k;
    if (conn >= NSC_CONNS) {c->unexpected++; return;}
    k = &c->conn[conn];
    if (!k->pending || m->transaction != k->pending_txn) {c->unexpected++; return;}
    k->pending = 0;
    c->responses++;
    NspQmiResponse r;
    const int parsed = !nsp_qmi_response(m, &r);
    const int ok = parsed && nsp_response_ok(&r);
    const uint32_t msg = k->pending_msg, arg = k->pending_arg;
    const uint64_t at = now_ms(c);
    if (!ok) c->refused++;
    if (msg == NSP_MSG_SUID_REQ) {
        const unsigned idx = arg < NSK_COUNT ? arg : NSK_COUNT;
        if (ok) {
            if (arg <= NSK_COUNT) c->lookup_sent |= 1u << arg;
            c->lookup_tries[idx] = 0;
            c->lookup_retry_at = 0;
        } else {
            c->lookup_tries[idx]++;
            c->lookup_retry_at = at + backoff_ms(c->lookup_tries[idx]);
        }
    } else if (msg == NSP_MSG_ATTR_REQ) {
        if (arg < NSK_COUNT) {
            NuwaSnsSensor *s = &c->sensor[arg];
            if (ok) {
                s->attr_state = 1;
                s->attr_deadline = at + kAttrMs;
            } else {
                if (s->attr_tries >= kAttrTries) {s->attr_state = 3; s->retry_at = 0;}
                else {s->attr_state = 0; s->retry_at = at + backoff_ms(s->attr_tries);}
            }
        }
    } else if (arg < NSK_COUNT) {
        sensor_stream_answer(c, arg, msg, ok, 0);
    }
}

static void dispatch_qmi(NuwaSnsCore *c, unsigned conn, const NspQmi *m)
{
    if (m->type == NSP_QMI_RESPONSE && m->message == NSP_QMI_REQ) handle_response(c, conn, m);
    else if (m->type == NSP_QMI_INDICATION && (m->message == NSP_QMI_REPORT || m->message == NSP_QMI_JUMBO_REPORT)) handle_report(c, m);
    else c->unexpected++;
    step(c);
}

void nuwa_sns_core_receive_conn(NuwaSnsCore *c, unsigned conn, const uint8_t *data, uint32_t length)
{
    NspQmi m;
    if (!c || !data || conn >= NSC_CONNS) return;
    if (!c->up) {c->stale++; return;}
    if (nsp_qmi_parse(data, length, &m)) {c->malformed++; return;}
    dispatch_qmi(c, conn, &m);
}

void nuwa_sns_core_receive(NuwaSnsCore *c, const uint8_t *data, uint32_t length)
{
    NspQmi m;
    unsigned conn = NSC_CONN_LOOKUP;
    if (!c || !data) return;
    if (!c->up) {c->stale++; return;}
    if (nsp_qmi_parse(data, length, &m)) {c->malformed++; return;}
    if (m.type == NSP_QMI_RESPONSE && m.message == NSP_QMI_REQ) {
        for (unsigned i = 0; i < NSC_CONNS; ++i) {
            if (c->conn[i].pending && c->conn[i].pending_txn == m.transaction) {conn = i; break;}
        }
    }
    dispatch_qmi(c, conn, &m);
}

static uint32_t rate_bounds(const NuwaSnsSensor *s, uint32_t *low, uint32_t *high)
{
    uint32_t lo = 0, hi = 0, n = 0;
    for (unsigned i = 0; i < s->attrs.rate_count; ++i) {
        const uint32_t r = s->attrs.rates[i];
        if (!nsp_f32_positive(r)) continue;
        if (!lo || r < lo) lo = r;
        if (r > hi) hi = r;
        n++;
    }
    *low = lo;
    *high = hi;
    return n;
}

static uint32_t pick_rate(const NuwaSnsSensor *s, uint32_t interval_us)
{
    uint64_t mhz = 1000000000ull / (interval_us ? interval_us : 1);
    if (mhz < 1000) mhz = 1000;
    if (mhz > 500000) mhz = 500000;
    const uint32_t want = nsp_f32_from_ratio(mhz, 1000);
    uint32_t low = 0, high = 0;
    if (s->attr_state != 2 || !s->attrs.rate_count) return want;
    /* Two published rates are a continuous [min, max], not a menu that jumps to the top. */
    if (s->attrs.rate_count == 2 && rate_bounds(s, &low, &high) && low) {
        if (want < low) return low;
        if (want > high) return high;
        return want;
    }
    uint32_t best = 0, top = 0;
    for (unsigned i = 0; i < s->attrs.rate_count; ++i) {
        const uint32_t r = s->attrs.rates[i];
        if (!nsp_f32_positive(r)) continue;
        if (r > top) top = r;
        if (r >= want && (!best || r < best)) best = r;
    }
    return best ? best : top ? top : want;
}

static uint32_t pick_rotv_rate(const NuwaSnsSensor *s, uint32_t interval_us)
{
    uint32_t clamped_us = interval_us;
    uint32_t low = 0, high = 0;
    const uint32_t fifty = nsp_f32_from_ratio(50000, 1000);
    if (!clamped_us || clamped_us > kCompassMaxIntervalUs) clamped_us = kCompassMaxIntervalUs;
    if (clamped_us < kCompassMinIntervalUs) clamped_us = kCompassMinIntervalUs;
    const uint32_t want = nsp_f32_from_ratio(1000000000ull / clamped_us, 1000);
    if (s->attr_state != 2 || !s->attrs.rate_count) return want;
    if (!rate_bounds(s, &low, &high) || !low) return want;
    if (s->attrs.rate_count == 2) {
        if (want < low) return low;
        if (want > high) return high;
        return want;
    }
    uint32_t best = 0, under_cap = 0;
    for (unsigned i = 0; i < s->attrs.rate_count; ++i) {
        const uint32_t r = s->attrs.rates[i];
        if (!nsp_f32_positive(r)) continue;
        if (r >= want && r <= fifty && (!best || r < best)) best = r;
        if (r <= fifty && r > under_cap) under_cap = r;
    }
    if (best) return best;
    if (under_cap) return under_cap;
    return low;
}

static void desired(const NuwaSnsCore *c, unsigned kind, int *want, uint32_t *rate)
{
    const NuwaSnsSensor *s = &c->sensor[kind];
    const int described = s->attr_state == 2;
    uint32_t interval = s->demand_us;
    *want = NSC_OFF;
    *rate = 0;
    if (c->display_asleep) {
        /* Pause non-wakeup streams while display is off so ADSP QSH IPCC interrupts stop
         * waking idle cores; keep proximity alive only while explicitly demanded by iOS. */
        if (kind != NSK_PROX || !s->demand_us) return;
    }
    const int compass_on = c->cfg.compass ? 1 : 0;
    if (!(c->cfg.hid_mask & (1u << kind)) && !s->demand_us && !(kind == NSK_ACCEL && c->cfg.orient) &&
        !(compass_on && (kind == NSK_ACCEL || kind == NSK_GYRO || kind == NSK_MAG || kind == NSK_ROTV || kind == NSK_MAGCAL)))
        return;
    switch (kind) {
    case NSK_ACCEL:
    case NSK_GYRO:
    case NSK_MAG:
        if (c->cfg.motion_hz) interval = 1000000u / c->cfg.motion_hz ? 1000000u / c->cfg.motion_hz : 1;
        if (compass_on && (kind == NSK_ACCEL || kind == NSK_GYRO) && (!interval || interval > kCompassAccelGyroUs))
            interval = kCompassAccelGyroUs;
        if (compass_on && kind == NSK_MAG && (!interval || interval > kCompassMagUs)) interval = kCompassMagUs;
        if (kind == NSK_ACCEL && c->cfg.orient && (!interval || interval > kOrientIntervalUs)) interval = kOrientIntervalUs;
        break;
    case NSK_ROTV:
        if (!compass_on) return;
        interval = kCompassRotvUs;
        break;
    case NSK_MAGCAL:
        if (!compass_on) return;
        *want = NSC_ON_CHANGE;
        return;
    case NSK_LIGHT:
        interval = 200000;
        break;
    case NSK_PROX:
        if (!c->cfg.prox_always && !s->demand_us) return;
        interval = 200000;
        break;
    default:
        break;
    }
    if (!interval) return;
    const int on_change_kind = kind == NSK_LIGHT || kind == NSK_PROX || kind == NSK_MAGCAL;
    if (described ? s->attrs.stream_type == NSP_STREAM_ON_CHANGE : on_change_kind) {
        *want = NSC_ON_CHANGE;
        return;
    }
    *want = NSC_STREAMING;
    *rate = kind == NSK_ROTV ? pick_rotv_rate(s, interval) : pick_rate(s, interval);
}

static void step(NuwaSnsCore *c)
{
    if (!c->up) return;
    const uint64_t at = now_ms(c);
    /* 1. SUID discovery for configured types that have no accepted request yet. */
    if (!conn_busy(c, NSC_CONN_LOOKUP) && c->cfg.mode >= NSC_MODE_LOOKUP && at >= c->lookup_retry_at) {
        for (unsigned k = 0; k < NSK_COUNT; ++k) {
            if (!c->cfg.type[k][0] || c->sensor[k].found || c->sensor[k].failed || (c->lookup_sent & (1u << k))) continue;
            if ((k == NSK_ROTV || k == NSK_MAGCAL) && !c->cfg.compass) continue;
            uint8_t req[64];
            const uint32_t n = nsp_build_suid_req(req, sizeof req, c->cfg.type[k], 1, 1);
            if (!n || send_request(c, NSC_CONN_LOOKUP, &nsp_suid_lookup, NSP_MSG_SUID_REQ, req, n, k))
                c->lookup_retry_at = at + kSendRetryMs;
            return;
        }
    }
    if (!c->discovery_done && !c->discovery_logged && c->cfg.mode >= NSC_MODE_LOOKUP && at - c->discovery_started >= kDiscoveryMs) {
        c->discovery_logged = 1;
        if (ordinary(c)) trace_line(c, "discovery not done after 15 s", NULL, -1, NULL, -1);
    }
    if (c->cfg.mode < NSC_MODE_LOOKUP) return;
    /* 2. Attributes, then streams, for every sensor the hub announced. */
    for (unsigned k = 0; k < NSK_COUNT; ++k) {
        NuwaSnsSensor *s = &c->sensor[k];
        if (!s->found || s->failed) continue;
        const unsigned conn = 1u + k;
        if (conn_busy(c, conn)) continue;
        if (s->attr_state == 1) {
            if (at < s->attr_deadline) continue;
            if (s->attr_tries >= kAttrTries) {s->attr_state = 3; s->retry_at = 0;}
            else {s->attr_state = 0; s->retry_at = at + backoff_ms(s->attr_tries);}
            if (s->attr_state == 3 && ordinary(c)) trace_line(c, "attr no event, defaults", kNames[k], -1, NULL, -1);
            continue;
        }
        if (at < s->retry_at) continue;
        if (s->attr_state == 0) {
            if (s->attr_tries >= kAttrTries) {s->attr_state = 3; continue;}
            if (send_request(c, conn, &s->suid, NSP_MSG_ATTR_REQ, 0, 0, k)) {
                s->retry_at = at + kSendRetryMs;
                return;
            }
            s->attr_tries++;
            s->attr_state = 1;
            s->attr_deadline = at + kAttrMs;
            return;
        }
        if (c->cfg.mode < NSC_MODE_STREAM) continue;
        int want = NSC_OFF;
        uint32_t want_rate = 0;
        desired(c, k, &want, &want_rate);
        if (want == s->active && (want != NSC_STREAMING || want_rate == s->active_rate)) continue;
        int rc;
        if (want == NSC_OFF) {
            rc = send_request(c, conn, &s->suid, NSP_MSG_DISABLE_REQ, 0, 0, k);
        } else if (want == NSC_ON_CHANGE) {
            rc = send_request(c, conn, &s->suid, NSP_MSG_ON_CHANGE_CONFIG, 0, 0, k);
        } else {
            uint8_t config[16];
            const uint32_t n = nsp_build_sensor_config(config, sizeof config, want_rate);
            rc = send_request(c, conn, &s->suid, NSP_MSG_SENSOR_CONFIG, config, n, k);
        }
        if (rc) {s->retry_at = at + kSendRetryMs; return;}
        s->requested = want;
        s->requested_rate = want == NSC_STREAMING ? want_rate : 0;
        return;
    }
}

static void timeouts(NuwaSnsCore *c)
{
    const uint64_t at = now_ms(c);
    for (unsigned i = 0; i < NSC_CONNS; ++i) {
        NuwaSnsConn *k = &c->conn[i];
        if (!k->pending || at - k->sent_ms < kResponseMs) continue;
        k->pending = 0;
        c->timeouts++;
        c->failures++;
        const uint32_t msg = k->pending_msg, arg = k->pending_arg;
        if (msg == NSP_MSG_SUID_REQ) {
            const unsigned idx = arg < NSK_COUNT ? arg : NSK_COUNT;
            c->lookup_tries[idx]++;
            c->lookup_retry_at = at + backoff_ms(c->lookup_tries[idx]);
        } else if (msg == NSP_MSG_ATTR_REQ) {
            if (arg < NSK_COUNT) {
                NuwaSnsSensor *s = &c->sensor[arg];
                if (s->attr_tries >= kAttrTries) {s->attr_state = 3; s->retry_at = 0;}
                else {s->attr_state = 0; s->retry_at = at + backoff_ms(s->attr_tries);}
            }
        } else if (arg < NSK_COUNT) {
            sensor_stream_answer(c, arg, msg, 0, 1);
        }
    }
}

static void quiet_check(NuwaSnsCore *c)
{
    const uint64_t at = now_ms(c);
    for (unsigned k = 0; k < NSK_COUNT; ++k) {
        NuwaSnsSensor *s = &c->sensor[k];
        if (!s->active || !s->active_since || s->quiet_logged || at - s->active_since < kQuietMs) continue;
        s->quiet_logged = 1;
        if (s->sample_ms >= s->active_since) continue;
        if (ordinary(c)) trace_line(c, "stream accepted but quiet", kNames[k], (int64_t)s->errors, NULL, -1);
    }
}

void nuwa_sns_core_tick(NuwaSnsCore *c)
{
    if (!c || !c->up) return;
    timeouts(c);
    quiet_check(c);
    step(c);
}

uint32_t nuwa_sns_core_idle_ms(const NuwaSnsCore *c)
{
    uint32_t best;
    int pending;
    uint64_t at;
    if (!c || !c->up) return kIdleMaxMs;
    best = 200;
    pending = 0;
    at = now_ms(c);
    for (unsigned i = 0; i < NSC_CONNS; ++i) {
        const NuwaSnsConn *k = &c->conn[i];
        uint64_t left;
        uint32_t slice;
        if (!k->pending) continue;
        pending = 1;
        if (at >= k->sent_ms + kResponseMs) return 1;
        left = k->sent_ms + kResponseMs - at;
        slice = (uint32_t)(left < 200 ? left : 200);
        if (slice < best) best = slice;
    }
    return pending ? best : 100;
}

void nuwa_sns_core_demand(NuwaSnsCore *c, unsigned kind, uint32_t interval_us)
{
    if (!c || kind >= NSK_COUNT) return;
    NuwaSnsSensor *s = &c->sensor[kind];
    if (s->demand_us == interval_us) {
        if (kind == NSK_PROX && interval_us && s->active && s->events && c->ops && c->ops->sample)
            c->ops->sample(c->ops->context, &s->last);
        return;
    }
    s->demand_us = interval_us;
    step(c);
}

void nuwa_sns_core_display_power(NuwaSnsCore *c, int on)
{
    if (!c) return;
    const int asleep = on ? 0 : 1;
    if (c->display_asleep == asleep) return;
    c->display_asleep = asleep;
    if (!asleep) {
        for (unsigned k = 0; k < NSK_COUNT; ++k) c->sensor[k].retry_at = 0;
    }
    step(c);
}
