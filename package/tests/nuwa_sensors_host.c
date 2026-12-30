/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host tests for the nuwa SSC sensor stack: QMI/SSC protobuf codec, integer float conversions, axis maps, orientation,
 * manager state machine against a simulated hub, HID policy/descriptors, SSCPACK1 pack parser, FastRPC metadata/policy and
 * the QRTR/ShengQrtr sensor service discovery and client port. No hardware and no vendor data. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "NuwaSensorsProto.h"
#include "NuwaSensorsCore.h"
#include "NuwaSensorsHid.h"
#include "NuwaSensorsPack.h"
#include "NuwaSensorsRpc.h"
#include "NuwaSensorsRing.h"
#include "QcomQrtr.h"
#include "ShengAdsp.h"
#include "ShengQrtr.h"
#ifdef NUWA_SENSORS_KIT_INTEROP
/* SM8550 SoC kits (UniXNU-sm8550-common kits/Sm8550Platform/sensors): a second implementation of the same QMI
 * 0x190/SSC codec and ALS HID policy, used here only as an interop oracle. */
#include "QcomQshPb.h"
#include "QcomQshAls.h"
#include "QcomAlsHidCore.h"
#endif

static int g_checks, g_failures;
#define CHECK(c) do { g_checks++; if (!(c)) {printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_failures++;} } while (0)
#define CHECK_EQ(a, b) do { const long long _a = (long long)(a), _b = (long long)(b); g_checks++; \
    if (_a != _b) {printf("FAIL %s:%d: %s=%lld != %s=%lld\n", __FILE__, __LINE__, #a, _a, #b, _b); g_failures++;} } while (0)

static uint32_t fb(float f)
{
    union {float f; uint32_t u;} u;
    u.f = f;
    return u.u;
}

static void put16t(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);}
static void put32t(uint8_t *p, uint32_t v) {put16t(p, v); put16t(p + 2, v >> 16);}
static void put64t(uint8_t *p, uint64_t v) {put32t(p, (uint32_t)v); put32t(p + 4, (uint32_t)(v >> 32));}
static uint32_t get32t(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static uint64_t get64t(const uint8_t *p) {return (uint64_t)get32t(p) | (uint64_t)get32t(p + 4) << 32;}

typedef struct {
    uint32_t msg;
    uint64_t timestamp;
    uint8_t payload[192];
    uint32_t length;
} TestEvent;

static uint32_t build_events_message(uint8_t *out, uint32_t cap, const NspSuid *suid, const TestEvent *events, unsigned count)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    if (suid) {
        const uint32_t mark = nsp_out_begin(&o, 1);
        nsp_put_fixed64(&o, 1, suid->low);
        nsp_put_fixed64(&o, 2, suid->high);
        nsp_out_end(&o, mark);
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t mark = nsp_out_begin(&o, 2);
        nsp_put_fixed32(&o, 1, events[i].msg);
        if (events[i].timestamp) nsp_put_fixed64(&o, 2, events[i].timestamp);
        if (events[i].length) nsp_put_bytes(&o, 3, events[i].payload, events[i].length);
        nsp_out_end(&o, mark);
    }
    return nsp_out_len(&o);
}

static uint32_t build_report_qmi(uint8_t *out, uint32_t cap, uint32_t qmi_message, const uint8_t *message, uint32_t length)
{
    const uint32_t total = 7 + 3 + 8 + 3 + 2 + length;
    if (!out || total > cap) return 0;
    out[0] = 4;
    put16t(out + 1, 1);
    put16t(out + 3, qmi_message);
    put16t(out + 5, total - 7);
    out[7] = 0x01; put16t(out + 8, 8); for (unsigned i = 0; i < 8; ++i) out[10 + i] = (uint8_t)(i + 1);
    out[18] = 0x02; put16t(out + 19, 2 + length); put16t(out + 21, length);
    for (uint32_t i = 0; i < length; ++i) out[23 + i] = message[i];
    return total;
}

static uint32_t build_response_qmi(uint8_t *out, uint32_t cap, uint16_t txn, uint16_t result, uint16_t error, uint32_t status)
{
    const uint32_t total = 7 + 3 + 4 + 3 + 4;
    if (!out || total > cap) return 0;
    out[0] = 2;
    put16t(out + 1, txn);
    put16t(out + 3, NSP_QMI_REQ);
    put16t(out + 5, total - 7);
    out[7] = 0x02; put16t(out + 8, 4); put16t(out + 10, result); put16t(out + 12, error);
    out[14] = 0x11; put16t(out + 15, 4); put32t(out + 17, status);
    return total;
}

typedef struct {
    int has_suid;
    NspSuid suid;
    uint32_t msg_id, delivery;
    uint8_t payload[256];
    uint32_t payload_length;
} DecodedRequest;

static int decode_request(const uint8_t *qmi, uint32_t length, uint16_t *txn, DecodedRequest *r)
{
    NspQmi m;
    memset(r, 0, sizeof *r);
    if (nsp_qmi_parse(qmi, length, &m) || m.type != NSP_QMI_REQUEST || m.message != NSP_QMI_REQ || !txn) return -1;
    *txn = m.transaction;
    uint32_t size = 0;
    const uint8_t *tlv = nsp_qmi_tlv(&m, 0x01, &size);
    if (!tlv || size < 2) return -1;
    const uint32_t inner = (uint32_t)tlv[0] | (uint32_t)tlv[1] << 8;
    if (inner + 2u > size) return -1;
    NspIn in;
    nsp_in_init(&in, tlv + 2, inner);
    uint32_t field = 0, wire = 0;
    int rc;
    while ((rc = nsp_next(&in, &field, &wire)) == 1) {
        const uint8_t *bytes = 0;
        uint32_t n = 0;
        if (field == 1 && wire == NSP_LEN) {
            if (nsp_bytes_value(&in, wire, &bytes, &n)) return -1;
            NspIn si;
            nsp_in_init(&si, bytes, n);
            uint32_t f = 0, w = 0;
            int src;
            while ((src = nsp_next(&si, &f, &w)) == 1) {
                if (f == 1 && w == NSP_I64) {if (nsp_fixed64_value(&si, w, &r->suid.low)) return -1;}
                else if (f == 2 && w == NSP_I64) {if (nsp_fixed64_value(&si, w, &r->suid.high)) return -1;}
                else if (nsp_skip(&si, w)) return -1;
            }
            if (src < 0) return -1;
            r->has_suid = 1;
        } else if (field == 2 && wire == NSP_I32) {
            if (nsp_fixed32_value(&in, wire, &r->msg_id)) return -1;
        } else if (field == 3 && wire == NSP_LEN) {
            if (nsp_bytes_value(&in, wire, &bytes, &n)) return -1;
            NspIn si;
            nsp_in_init(&si, bytes, n);
            uint32_t f = 0, w = 0;
            int src;
            while ((src = nsp_next(&si, &f, &w)) == 1) {
                uint64_t v = 0;
                if (f == 2 && w == NSP_VARINT) {if (nsp_varint_value(&si, w, &v)) return -1; r->delivery = (uint32_t)v;}
                else if (nsp_skip(&si, w)) return -1;
            }
            if (src < 0) return -1;
        } else if (field == 4 && wire == NSP_LEN) {
            if (nsp_bytes_value(&in, wire, &bytes, &n)) return -1;
            NspIn si;
            nsp_in_init(&si, bytes, n);
            uint32_t f = 0, w = 0;
            int src;
            while ((src = nsp_next(&si, &f, &w)) == 1) {
                const uint8_t *pb = 0;
                uint32_t pn = 0;
                if (f == 2 && w == NSP_LEN) {
                    if (nsp_bytes_value(&si, w, &pb, &pn) || pn > sizeof r->payload) return -1;
                    for (uint32_t i = 0; i < pn; ++i) r->payload[i] = pb[i];
                    r->payload_length = pn;
                } else if (nsp_skip(&si, w)) return -1;
            }
            if (src < 0) return -1;
        } else if (nsp_skip(&in, wire)) return -1;
    }
    return rc < 0 ? -1 : 0;
}

static void attr_add_str(NspOut *ev, uint32_t id, const char *text)
{
    const uint32_t attr = nsp_out_begin(ev, 1);
    nsp_put_varint(ev, 1, id);
    const uint32_t val = nsp_out_begin(ev, 2);
    const uint32_t data = nsp_out_begin(ev, 1);
    nsp_put_string(ev, 2, text);
    nsp_out_end(ev, data);
    nsp_out_end(ev, val);
    nsp_out_end(ev, attr);
}

static void attr_add_bool(NspOut *ev, uint32_t id, int value)
{
    const uint32_t attr = nsp_out_begin(ev, 1);
    nsp_put_varint(ev, 1, id);
    const uint32_t val = nsp_out_begin(ev, 2);
    const uint32_t data = nsp_out_begin(ev, 1);
    nsp_put_varint(ev, 5, value ? 1u : 0u);
    nsp_out_end(ev, data);
    nsp_out_end(ev, val);
    nsp_out_end(ev, attr);
}

static void attr_add_sint(NspOut *ev, uint32_t id, int64_t value)
{
    const uint32_t attr = nsp_out_begin(ev, 1);
    nsp_put_varint(ev, 1, id);
    const uint32_t val = nsp_out_begin(ev, 2);
    const uint32_t data = nsp_out_begin(ev, 1);
    nsp_put_fixed64(ev, 4, (uint64_t)value);
    nsp_out_end(ev, data);
    nsp_out_end(ev, val);
    nsp_out_end(ev, attr);
}

static void attr_add_rates(NspOut *ev, uint32_t id, const uint32_t *rates, unsigned count)
{
    const uint32_t attr = nsp_out_begin(ev, 1);
    nsp_put_varint(ev, 1, id);
    const uint32_t val = nsp_out_begin(ev, 2);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t data = nsp_out_begin(ev, 1);
        nsp_put_fixed32(ev, 3, rates[i]);
        nsp_out_end(ev, data);
    }
    nsp_out_end(ev, val);
    nsp_out_end(ev, attr);
}

static uint32_t build_suid_payload(uint8_t *out, uint32_t cap, const char *type, const NspSuid *suids, unsigned count)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    nsp_put_string(&o, 1, type);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t mark = nsp_out_begin(&o, 2);
        nsp_put_fixed64(&o, 1, suids[i].low);
        nsp_put_fixed64(&o, 2, suids[i].high);
        nsp_out_end(&o, mark);
    }
    return nsp_out_len(&o);
}

static uint32_t build_sensor_payload(uint8_t *out, uint32_t cap, const uint32_t *values, unsigned count, int status, int packed)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    if (packed) {
        uint8_t bytes[64];
        for (unsigned i = 0; i < count && i * 4 + 4 <= sizeof bytes; ++i) put32t(bytes + i * 4, values[i]);
        nsp_put_bytes(&o, 1, bytes, count * 4);
    } else {
        for (unsigned i = 0; i < count; ++i) nsp_put_fixed32(&o, 1, values[i]);
    }
    if (status >= 0) nsp_put_varint(&o, 2, (uint64_t)status);
    return nsp_out_len(&o);
}

static uint32_t build_prox_payload(uint8_t *out, uint32_t cap, int64_t type, uint64_t raw, int64_t status)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    nsp_put_varint(&o, 1, (uint64_t)type);
    nsp_put_varint(&o, 2, raw);
    if (status >= 0) nsp_put_varint(&o, 3, (uint64_t)status);
    return nsp_out_len(&o);
}

/* ---- simulated hub ---- */
typedef struct {
    NuwaSnsCore core;
    NuwaSnsOps ops;
    uint64_t now;
    int send_rc;
    uint8_t tx[16][256];
    uint32_t tx_length[16];
    int tx_count;
    unsigned tx_conn[16];
    NuwaSnsSample samples[32];
    int sample_count;
    int orientations[8];
    int orientation_count;
    int found[NSK_COUNT];
    char lines[32][192];
    int line_count;
} Hub;

static uint64_t hub_now(void *ctx) {return ((Hub *)ctx)->now;}
static int hub_send(void *ctx, const uint8_t *data, uint32_t length)
{
    Hub *h = (Hub *)ctx;
    if (h->send_rc) return -1;
    if (h->tx_count < 16 && length <= sizeof h->tx[0]) {
        for (uint32_t i = 0; i < length; ++i) h->tx[h->tx_count][i] = data[i];
        h->tx_length[h->tx_count] = length;
        h->tx_count++;
    }
    return 0;
}
static int hub_send_conn(void *ctx, unsigned conn, const uint8_t *data, uint32_t length)
{
    Hub *h = (Hub *)ctx;
    const int before = h->tx_count;
    const int rc = hub_send(ctx, data, length);
    if (!rc && h->tx_count == before + 1) h->tx_conn[h->tx_count - 1] = conn;
    return rc;
}
static void hub_trace(void *ctx, const char *line)
{
    Hub *h = (Hub *)ctx;
    if (h->line_count < 32) {
        uint32_t i = 0;
        for (; line && line[i] && i + 1 < sizeof h->lines[0]; ++i) h->lines[h->line_count][i] = line[i];
        h->lines[h->line_count][i] = 0;
        h->line_count++;
    }
}
static void hub_sample(void *ctx, const NuwaSnsSample *s)
{
    Hub *h = (Hub *)ctx;
    if (h->sample_count < 32) h->samples[h->sample_count++] = *s;
}
static void hub_found(void *ctx, unsigned kind)
{
    Hub *h = (Hub *)ctx;
    if (kind < NSK_COUNT) h->found[kind] = 1;
}
static void hub_orientation(void *ctx, int state)
{
    Hub *h = (Hub *)ctx;
    if (h->orientation_count < 8) h->orientations[h->orientation_count++] = state;
}

static void hub_init(Hub *h, const NuwaSnsConfig *cfg)
{
    memset(h, 0, sizeof *h);
    h->ops.context = h;
    h->ops.now_ms = hub_now;
    h->ops.send = hub_send;
    h->ops.trace = hub_trace;
    h->ops.sample = hub_sample;
    h->ops.found = hub_found;
    h->ops.orientation = hub_orientation;
    h->now = 1000;
    nuwa_sns_core_init(&h->core, &h->ops, cfg);
}

static int hub_sent(Hub *h, uint16_t *txn, DecodedRequest *r)
{
    if (h->tx_count <= 0) return -1;
    return decode_request(h->tx[h->tx_count - 1], h->tx_length[h->tx_count - 1], txn, r);
}

static void hub_reply(Hub *h, uint16_t txn, uint16_t result, uint16_t error)
{
    uint8_t buf[32];
    const uint32_t n = build_response_qmi(buf, sizeof buf, txn, result, error, 0);
    nuwa_sns_core_receive(&h->core, buf, n);
}

static void hub_report(Hub *h, const NspSuid *suid, const TestEvent *events, unsigned count)
{
    uint8_t message[1024], qmi[1200];
    const uint32_t n = build_events_message(message, sizeof message, suid, events, count);
    const uint32_t q = build_report_qmi(qmi, sizeof qmi, NSP_QMI_REPORT, message, n);
    nuwa_sns_core_receive(&h->core, qmi, q);
}

static void hub_send_event(Hub *h, const NspSuid *suid, uint32_t msg, const uint8_t *payload, uint32_t length)
{
    TestEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.msg = msg;
    ev.timestamp = 12345;
    if (length > sizeof ev.payload) length = sizeof ev.payload;
    for (uint32_t i = 0; i < length; ++i) ev.payload[i] = payload[i];
    ev.length = length;
    hub_report(h, suid, &ev, 1);
}

static void hub_suid_event(Hub *h, const char *type, const NspSuid *suid)
{
    uint8_t payload[96];
    const uint32_t n = build_suid_payload(payload, sizeof payload, type, suid, 1);
    TestEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.msg = NSP_MSG_SUID_EVENT;
    for (uint32_t i = 0; i < n; ++i) ev.payload[i] = payload[i];
    ev.length = n;
    hub_report(h, &nsp_suid_lookup, &ev, 1);
}

static void hub_sensor_event(Hub *h, const NspSuid *suid, const uint32_t *values, unsigned count, int status, int packed)
{
    uint8_t payload[128];
    const uint32_t n = build_sensor_payload(payload, sizeof payload, values, count, status, packed);
    hub_send_event(h, suid, NSP_MSG_SENSOR_EVENT, payload, n);
}

static uint32_t build_attrs(uint8_t *out, uint32_t cap, const char *name, const char *vendor, int available, int stream_type,
                            const uint32_t *rates, unsigned rate_count)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    if (name) attr_add_str(&o, NSP_ATTR_NAME, name);
    if (vendor) attr_add_str(&o, NSP_ATTR_VENDOR, vendor);
    attr_add_bool(&o, NSP_ATTR_AVAILABLE, available);
    attr_add_bool(&o, NSP_ATTR_PHYSICAL_SENSOR, 1);
    attr_add_sint(&o, NSP_ATTR_STREAM_TYPE, stream_type);
    attr_add_sint(&o, NSP_ATTR_VERSION, 7);
    if (rates && rate_count) attr_add_rates(&o, NSP_ATTR_RATES, rates, rate_count);
    return nsp_out_len(&o);
}

/* ============================== protocol tests ============================== */
static void test_proto(void)
{
    uint8_t buf[256], out[512];
    NspOut o;

    const uint32_t suid_len = nsp_build_suid_req(buf, sizeof buf, "accel", 1, 1);
    const uint8_t expect_suid[] = {0x0a, 5, 'a', 'c', 'c', 'e', 'l', 0x10, 1, 0x18, 1};
    CHECK_EQ(suid_len, sizeof expect_suid);
    CHECK(memcmp(buf, expect_suid, sizeof expect_suid) == 0);
    CHECK_EQ(nsp_build_suid_req(buf, 4, "accel", 1, 1), 0);
    CHECK_EQ(nsp_build_suid_req(buf, sizeof buf, "", 1, 0), 6);   /* empty required string + flags */

    const uint32_t rate = fb(25.0f);
    CHECK_EQ(rate, 0x41c80000u);
    const uint32_t cfg_len = nsp_build_sensor_config(buf, sizeof buf, rate);
    const uint8_t expect_cfg[] = {0x0d, 0x00, 0x00, 0xc8, 0x41};
    CHECK_EQ(cfg_len, sizeof expect_cfg);
    CHECK(memcmp(buf, expect_cfg, sizeof expect_cfg) == 0);

    const NspSuid suid = {0x1122334455667788ull, 0x99aabbccddeeff00ull};
    const uint8_t payload[] = {0x0d, 1, 2, 3, 4};
    const uint32_t req_len = nsp_build_client_request(buf, sizeof buf, &suid, 513, NSP_DELIVERY_WAKEUP, payload, sizeof payload, -1);
    CHECK(req_len > 20);
    NspIn in;
    nsp_in_init(&in, buf, req_len);
    uint32_t field = 0, wire = 0;
    int seen_suid = 0, seen_msg = 0, seen_susp = 0, seen_req = 0;
    int rc;
    while ((rc = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 1 && wire == NSP_LEN) {
            const uint8_t *b = 0;
            uint32_t n = 0;
            if (nsp_bytes_value(&in, wire, &b, &n)) break;
            NspIn si;
            nsp_in_init(&si, b, n);
            uint32_t f = 0, w = 0;
            while (nsp_next(&si, &f, &w) == 1) {
                uint64_t v = 0;
                if (f == 1 && w == NSP_I64) {nsp_fixed64_value(&si, w, &v); seen_suid |= v == suid.low ? 1 : 0;}
                else if (f == 2 && w == NSP_I64) {nsp_fixed64_value(&si, w, &v); seen_suid |= v == suid.high ? 2 : 0;}
                else nsp_skip(&si, w);
            }
        } else if (field == 2 && wire == NSP_I32) {
            uint32_t v = 0;
            nsp_fixed32_value(&in, wire, &v);
            seen_msg = v == 513;
        } else if (field == 3 && wire == NSP_LEN) {
            seen_susp = 1;
            nsp_skip(&in, wire);
        } else if (field == 4 && wire == NSP_LEN) {
            seen_req = 1;
            nsp_skip(&in, wire);
        } else {
            nsp_skip(&in, wire);
        }
    }
    CHECK_EQ(rc, 0);
    CHECK_EQ(seen_suid, 3);
    CHECK(seen_msg);
    CHECK(seen_susp);
    CHECK(seen_req);

    /* empty request body still writes the required field 4 */
    const uint32_t empty_len = nsp_build_client_request(buf, sizeof buf, &suid, 1, 0, 0, 0, -1);
    CHECK(empty_len > 0);
    CHECK(out[0] == 0);
    nsp_in_init(&in, buf, empty_len);
    int saw_empty_req = 0;
    while ((rc = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 4 && wire == NSP_LEN) {
            const uint8_t *b = 0;
            uint32_t n = 99;
            nsp_bytes_value(&in, wire, &b, &n);
            saw_empty_req = (n == 0);
        } else {
            nsp_skip(&in, wire);
        }
    }
    CHECK(saw_empty_req);
    CHECK_EQ(nsp_build_client_request(buf, sizeof buf, 0, 1, 0, 0, 0, -1), 0);

    /* multi-byte nested length rollover */
    uint8_t big[300];
    for (unsigned i = 0; i < sizeof big; ++i) big[i] = (uint8_t)i;
    nsp_out_init(&o, out, sizeof out);
    const uint32_t mark = nsp_out_begin(&o, 7);
    nsp_put_bytes(&o, 2, big, sizeof big);
    nsp_out_end(&o, mark);
    const uint32_t nested_len = nsp_out_len(&o);
    CHECK(nested_len > 300);
    nsp_in_init(&in, out, nested_len);
    CHECK_EQ(nsp_next(&in, &field, &wire), 1);
    CHECK_EQ(field, 7);
    CHECK_EQ(wire, NSP_LEN);
    {
        const uint8_t *b = 0;
        uint32_t n = 0;
        CHECK_EQ(nsp_bytes_value(&in, wire, &b, &n), 0);
        CHECK_EQ(n, sizeof big + 3);
    }
    /* overflow is reported as zero length */
    nsp_out_init(&o, out, 8);
    nsp_put_bytes(&o, 1, big, 64);
    CHECK_EQ(nsp_out_len(&o), 0);
    CHECK(o.overflow);

    /* malformed wire */
    const uint8_t bad_varint[] = {0x08, 0x80};
    nsp_in_init(&in, bad_varint, sizeof bad_varint);
    CHECK_EQ(nsp_next(&in, &field, &wire), 1);
    uint64_t v = 0;
    CHECK_EQ(nsp_varint_value(&in, wire, &v), -1);
    const uint8_t zero_tag[] = {0x00};
    nsp_in_init(&in, zero_tag, sizeof zero_tag);
    CHECK(nsp_next(&in, &field, &wire) < 0);
    const uint8_t group_wire[] = {0x0b};
    nsp_in_init(&in, group_wire, sizeof group_wire);
    CHECK_EQ(nsp_next(&in, &field, &wire), 1);
    CHECK(nsp_skip(&in, wire) < 0);
    const uint8_t overlong[] = {0x08, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02};
    nsp_in_init(&in, overlong, sizeof overlong);
    CHECK_EQ(nsp_next(&in, &field, &wire), 1);
    CHECK(nsp_varint_value(&in, wire, &v) < 0);
    const uint8_t trunc_len[] = {0x0a, 0x05, 'a', 'b'};
    nsp_in_init(&in, trunc_len, sizeof trunc_len);
    CHECK_EQ(nsp_next(&in, &field, &wire), 1);
    {
        const uint8_t *b = 0;
        uint32_t n = 0;
        CHECK(nsp_bytes_value(&in, wire, &b, &n) < 0);
    }

    /* QMI request frame */
    const uint8_t inner[] = {1, 2, 3, 4, 5};
    const uint32_t q = nsp_build_qmi_request(buf, sizeof buf, 0x1234, inner, sizeof inner, 0);
    CHECK_EQ(q, 7 + 3 + 2 + 5 + 4);
    CHECK_EQ(buf[0], NSP_QMI_REQUEST);
    CHECK_EQ(buf[1] | buf[2] << 8, 0x1234);
    CHECK_EQ(buf[3] | buf[4] << 8, NSP_QMI_REQ);
    CHECK_EQ(buf[5] | buf[6] << 8, 3 + 2 + 5 + 4);
    CHECK_EQ(buf[7], 0x01);
    CHECK_EQ(buf[8] | buf[9] << 8, 7);
    CHECK_EQ(buf[10] | buf[11] << 8, 5);
    CHECK(memcmp(buf + 12, inner, sizeof inner) == 0);
    CHECK_EQ(buf[17], 0x10);
    CHECK_EQ(buf[18] | buf[19] << 8, 1);
    CHECK_EQ(buf[20], 0);
    CHECK_EQ(nsp_build_qmi_request(buf, sizeof buf, 1, inner, 0, 0), 0);
    CHECK_EQ(nsp_build_qmi_request(buf, 10, 1, inner, sizeof inner, 0), 0);

    /* QMI parse and TLVs */
    NspQmi m;
    CHECK(nsp_qmi_parse(buf, q, &m) == 0);
    CHECK(nsp_qmi_parse(buf, 6, &m) < 0);
    uint32_t tlv_size = 0;
    CHECK(nsp_qmi_tlv(&m, 0x01, &tlv_size) != 0);
    CHECK_EQ(tlv_size, 7);
    CHECK(nsp_qmi_tlv(&m, 0x77, &tlv_size) == 0);
    CHECK(nsp_qmi_response(&m, 0) < 0);

    /* response + status */
    const uint32_t rn = build_response_qmi(out, sizeof out, 0x4242, 0, 0, 0);
    CHECK_EQ(rn, 21);
    CHECK(nsp_qmi_parse(out, rn, &m) == 0);
    NspQmiResponse resp;
    CHECK(nsp_qmi_response(&m, &resp) == 0);
    CHECK_EQ(resp.result, 0);
    CHECK_EQ(resp.error, 0);
    CHECK_EQ(resp.has_status, 1);
    CHECK(nsp_response_ok(&resp));
    resp.has_status = 1; resp.status = 5;
    CHECK(!nsp_response_ok(&resp));
    resp.status = 0; resp.error = 2;
    CHECK(!nsp_response_ok(&resp));
    CHECK(nsp_qmi_response(&m, 0) < 0);
    const uint8_t short_result[] = {2, 1, 0, 0x20, 0, 5, 0, 0x02, 2, 0, 0, 0};
    CHECK(nsp_qmi_parse(short_result, sizeof short_result, &m) == 0);
    CHECK(nsp_qmi_response(&m, &resp) < 0);

    /* events message out-of-order suid, multiple events */
    TestEvent evs[3];
    memset(evs, 0, sizeof evs);
    evs[0].msg = NSP_MSG_SUID_DONE_EVENT;
    evs[0].timestamp = 0x0102030405060708ull;
    evs[1].msg = NSP_MSG_ERROR_EVENT;
    evs[1].payload[0] = 0x08; evs[1].payload[1] = 0x2a; evs[1].length = 2;
    evs[2].msg = NSP_MSG_SUID_DONE_EVENT;
    const uint32_t em = build_events_message(out, sizeof out, &suid, evs, 3);
    CHECK(em > 0);
    NspEvents events;
    CHECK(nsp_events_open(&events, out, em) == 0);
    CHECK(events.has_suid && nsp_suid_equal(&events.suid, &suid));
    NspEvent ev;
    CHECK_EQ(nsp_events_next(&events, &ev), 1);
    CHECK_EQ(ev.msg_id, NSP_MSG_SUID_DONE_EVENT);
    CHECK_EQ(ev.timestamp, 0x0102030405060708ull);
    CHECK_EQ(nsp_events_next(&events, &ev), 1);
    CHECK_EQ(ev.msg_id, NSP_MSG_ERROR_EVENT);
    CHECK_EQ(ev.length, 2);
    CHECK_EQ(nsp_events_next(&events, &ev), 1);
    CHECK_EQ(ev.msg_id, NSP_MSG_SUID_DONE_EVENT);
    CHECK_EQ(nsp_events_next(&events, &ev), 0);
    /* malformed event message */
    const uint8_t bad_events[] = {0x12, 0x02, 0x08, 0x80};
    CHECK(nsp_events_open(&events, bad_events, sizeof bad_events) == 0);
    CHECK(nsp_events_next(&events, &ev) < 0);
    /* report header */
    uint8_t report_buf[256], message_buf[128];
    const uint32_t msg_len = build_events_message(message_buf, sizeof message_buf, &suid, evs, 1);
    const uint32_t rep_len = build_report_qmi(report_buf, sizeof report_buf, NSP_QMI_REPORT, message_buf, msg_len);
    CHECK(nsp_qmi_parse(report_buf, rep_len, &m) == 0);
    int has_client = 0;
    uint64_t client = 0;
    const uint8_t *msg = 0;
    uint32_t msg_size = 0;
    CHECK(nsp_qmi_report(&m, &has_client, &client, &msg, &msg_size) == 0);
    CHECK_EQ(has_client, 1);
    CHECK_EQ(client, 0x0807060504030201ull);
    CHECK_EQ(msg_size, msg_len);
    CHECK(memcmp(msg, message_buf, msg_len) == 0);
    /* count larger than TLV */
    const uint8_t bad_count[] = {4, 1, 0, 0x21, 0, 5, 0, 0x02, 3, 0, 5, 0, 0};
    CHECK(nsp_qmi_parse(bad_count, sizeof bad_count, &m) == 0);
    CHECK(nsp_qmi_report(&m, &has_client, &client, &msg, &msg_size) < 0);

    /* sensor event: unpacked, packed, status, >8 values */
    const uint32_t vals[] = {fb(1.5f), fb(-2.25f), fb(0.0f), fb(9.80665f)};
    uint32_t pn = build_sensor_payload(buf, sizeof buf, vals, 4, 3, 0);
    NspSensorEvent se;
    CHECK(nsp_parse_sensor_event(buf, pn, &se) == 0);
    CHECK_EQ(se.count, 4);
    CHECK_EQ(se.data[1], fb(-2.25f));
    CHECK_EQ(se.status, 3);
    pn = build_sensor_payload(buf, sizeof buf, vals, 4, -1, 1);
    CHECK(nsp_parse_sensor_event(buf, pn, &se) == 0);
    CHECK_EQ(se.count, 4);
    CHECK_EQ(se.data[3], fb(9.80665f));
    CHECK_EQ(se.status, -1);
    uint32_t many[10];
    for (unsigned i = 0; i < 10; ++i) many[i] = fb((float)i);
    pn = build_sensor_payload(buf, sizeof buf, many, 10, 0, 1);
    CHECK(nsp_parse_sensor_event(buf, pn, &se) == 0);
    CHECK_EQ(se.count, 8);
    CHECK_EQ(se.more, 2);
    const uint8_t bad_packed[] = {0x0a, 0x03, 1, 2, 3};
    CHECK(nsp_parse_sensor_event(bad_packed, sizeof bad_packed, &se) < 0);
    const uint8_t bad_wire[] = {0x0b};
    CHECK(nsp_parse_sensor_event(bad_wire, sizeof bad_wire, &se) < 0);

    /* proximity, error, suid payloads */
    NspProximityEvent pe;
    pn = build_prox_payload(buf, sizeof buf, NSP_PROXIMITY_NEAR, 0x123456789ull, 2);
    CHECK(nsp_parse_proximity_event(buf, pn, &pe) == 0);
    CHECK_EQ(pe.type, NSP_PROXIMITY_NEAR);
    CHECK_EQ(pe.raw_adc, 0x123456789ull);
    CHECK_EQ(pe.status, 2);
    const uint8_t prox_missing[] = {0x10, 0x05};
    CHECK(nsp_parse_proximity_event(prox_missing, sizeof prox_missing, &pe) < 0);
    const uint8_t err_payload[] = {0x08, 0x7f};
    int64_t errv = 0;
    CHECK(nsp_parse_error_event(err_payload, sizeof err_payload, &errv) == 0);
    CHECK_EQ(errv, 127);
    NspSuid two[2] = {{1, 2}, {3, 4}};
    pn = build_suid_payload(buf, sizeof buf, "accel", two, 2);
    NspSuidEvent su;
    CHECK(nsp_parse_suid_event(buf, pn, &su) == 0);
    CHECK(strcmp(su.data_type, "accel") == 0);
    CHECK_EQ(su.count, 2);
    CHECK_EQ(su.suid[1].high, 4);
    const uint8_t bad_suid[] = {0x12, 0x02, 0x08, 0x80};
    CHECK(nsp_parse_suid_event(bad_suid, sizeof bad_suid, &su) < 0);

    /* attributes */
    const uint32_t rates[] = {fb(12.5f), fb(25.0f), fb(50.0f)};
    NspOut attr_out;
    nsp_out_init(&attr_out, buf, sizeof buf);
    attr_add_str(&attr_out, NSP_ATTR_NAME, "lsm6dso_accel");
    attr_add_str(&attr_out, NSP_ATTR_VENDOR, "STMicro");
    attr_add_bool(&attr_out, NSP_ATTR_AVAILABLE, 1);
    attr_add_bool(&attr_out, NSP_ATTR_PHYSICAL_SENSOR, 1);
    attr_add_bool(&attr_out, NSP_ATTR_DRI, 0);
    attr_add_sint(&attr_out, NSP_ATTR_STREAM_TYPE, NSP_STREAM_STREAMING);
    attr_add_sint(&attr_out, NSP_ATTR_FIFO_SIZE, 1024);
    attr_add_sint(&attr_out, NSP_ATTR_HW_ID, 3);
    attr_add_sint(&attr_out, 99, 7);   /* unknown */
    attr_add_rates(&attr_out, NSP_ATTR_RATES, rates, 3);
    const uint32_t an = nsp_out_len(&attr_out);
    NspAttrs attrs;
    nsp_attrs_clear(&attrs);
    CHECK(nsp_parse_attr_event(buf, an, &attrs) == 0);
    CHECK(strcmp(attrs.name, "lsm6dso_accel") == 0);
    CHECK(strcmp(attrs.vendor, "STMicro") == 0);
    CHECK_EQ(attrs.available, 1);
    CHECK_EQ(attrs.physical, 1);
    CHECK_EQ(attrs.dri, 0);
    CHECK_EQ(attrs.stream_type, NSP_STREAM_STREAMING);
    CHECK_EQ(attrs.fifo_size, 1024);
    CHECK_EQ(attrs.hw_id, 3);
    CHECK_EQ(attrs.rate_count, 3);
    CHECK_EQ(attrs.rates[0], fb(12.5f));
    CHECK_EQ(attrs.rates[2], fb(50.0f));
    const uint8_t bad_attr[] = {0x0a, 0x02, 0x08, 0x80};
    CHECK(nsp_parse_attr_event(bad_attr, sizeof bad_attr, &attrs) < 0);

    /* integer-only float conversions */
    CHECK_EQ(nsp_f32_from_ratio(25, 1), fb(25.0f));
    CHECK_EQ(nsp_f32_from_ratio(25000, 1), fb(25000.0f));
    CHECK_EQ(nsp_f32_from_ratio(1000000000ull / 40000, 1000), fb(25.0f));
    CHECK_EQ(nsp_f32_from_ratio(0, 1), 0);
    CHECK_EQ(nsp_f32_from_ratio(1, 0), 0);
    CHECK_EQ(nsp_f32_from_ratio(1ull << 40, 1), 0);
    CHECK_EQ(nsp_f32_milli(fb(1.5f)), 1500);
    CHECK_EQ(nsp_f32_milli(fb(-2.25f)), -2250);
    CHECK_EQ(nsp_f32_milli(0x7f800000u), 0x7fffffff);
    CHECK_EQ(nsp_f32_milli(0xff800000u), (int32_t)0x80000000u);
    CHECK(nsp_f32_milli(0x7fc00000u) == 0);
    CHECK_EQ(nsp_f32_fixed(fb(1.0f)), 65536);
    CHECK_EQ(nsp_f32_fixed(fb(-0.5f)), -32768);
    const int32_t g1 = nsp_f32_accel_g(fb(9.80665f));
    CHECK(g1 <= -65532 && g1 >= -65540);
    const int32_t p1 = nsp_f32_pressure_kpa(fb(1013.25f));
    CHECK(p1 > 6630000 && p1 < 6650000);
    CHECK_EQ(nsp_f32_lux(fb(123.5f), 1000), 124);
    CHECK_EQ(nsp_f32_lux(fb(123.5f), 500), 62);
    CHECK_EQ(nsp_f32_lux(fb(-4.0f), 1000), 0);
    /* NaN/Inf never describe a light level (the QSH ALS kit returns 0 for non-finite millilux). */
    CHECK_EQ(nsp_f32_lux(0x7f800000u, 1000), 0);
    CHECK_EQ(nsp_f32_lux(0xff800000u, 1000), 0);
    CHECK_EQ(nsp_f32_lux(0x7fc00000u, 1000), 0);
    /* The codec keeps finite values; the HID layer clamps to the 100000-lux ceiling. */
    CHECK_EQ(nsp_f32_lux(fb(200000.0f), 1000), 200000);
    CHECK(nsp_f32_positive(fb(0.5f)));
    CHECK(!nsp_f32_positive(0));
    CHECK(!nsp_f32_positive(fb(-1.0f)));
    CHECK(!nsp_f32_positive(0x7f800000u));
    CHECK(!nsp_f32_positive(0x7fc00000u));

    /* axes */
    NspAxes accel, gyro, mag;
    nsp_axes_identity(&accel);
    nsp_axes_identity(&gyro);
    nsp_axes_identity(&mag);
    CHECK(nsp_axes_valid(&accel));
    CHECK_EQ(nsp_axes_parse("", &accel, &gyro, &mag), -1);
    CHECK_EQ(nsp_axes_parse("a+x+y+z", &accel, &gyro, &mag), 0);
    const NspAxes identity = {{0, 1, 2}, {0, 0, 0}};
    CHECK(memcmp(&accel, &identity, sizeof accel) == 0);
    CHECK_EQ(nsp_axes_parse("a-y+x+z", &accel, &gyro, &mag), 0);
    CHECK_EQ(nsp_axes_parse("g+y-z+x,m-x+y+z", &accel, &gyro, &mag), 0);
    const int32_t axes_in[3] = {65536, 131072, 196608};
    int32_t mapped[3];
    nsp_axes_apply(&accel, axes_in, mapped);
    CHECK_EQ(mapped[0], -131072);
    CHECK_EQ(mapped[1], 65536);
    CHECK_EQ(mapped[2], 196608);
    const NspAxes bad_maps[] = {
        {{0, 0, 0}, {0, 0, 0}},   /* duplicate axis */
        {{0, 1, 3}, {0, 0, 0}},   /* out of range */
        {{0, 1, 2}, {0, 2, 0}},   /* bad neg */
    };
    for (unsigned i = 0; i < 1; ++i) CHECK(!nsp_axes_valid(&bad_maps[i]));
    CHECK(!nsp_axes_valid(0));
    CHECK_EQ(nsp_axes_parse("ax+y+z", &accel, &gyro, &mag), -1);
    CHECK_EQ(nsp_axes_parse("a+x+x+y", &accel, &gyro, &mag), -1);
    CHECK_EQ(nsp_axes_parse("a+x+y+z,a+x+y+z", &accel, &gyro, &mag), -1);
    CHECK_EQ(nsp_axes_parse("a+x+y+z,", &accel, &gyro, &mag), -1);
    const int32_t extreme[3] = {(int32_t)0x80000000u, 0, 0};
    int32_t extreme_out[3];
    NspAxes flip;
    nsp_axes_identity(&flip);
    flip.src[0] = 0; flip.neg[0] = 1;
    nsp_axes_apply(&flip, extreme, extreme_out);
    CHECK_EQ(extreme_out[0], 0x7fffffff);
    nsp_suid_equal(0, &suid);
}

/* ============================== HID policy tests ============================== */
static void test_hid(void)
{
    const NuwaHidKind *accel = nsh_kind(NSH_KIND_ACCEL);
    const NuwaHidKind *gyro = nsh_kind(NSH_KIND_GYRO);
    const NuwaHidKind *orient = nsh_kind(NSH_KIND_ORIENT);
    const NuwaHidKind *light = nsh_kind(NSH_KIND_LIGHT);
    const NuwaHidKind *prox = nsh_kind(NSH_KIND_PROX);
    const NuwaHidKind *mag = nsh_kind(NSH_KIND_MAG);
    const NuwaHidKind *devmotion = nsh_kind(NSH_KIND_DEVMOTION);
    const NuwaHidKind *devmotion9 = nsh_kind(NSH_KIND_DEVMOTION_9AXIS);
    const NuwaHidKind *devmotion6 = nsh_kind(NSH_KIND_DEVMOTION_6AXIS);
    CHECK(accel && gyro && orient && light && prox && mag && devmotion && devmotion9 && devmotion6);
    CHECK(nsh_kind(NSH_KIND_COUNT) == 0);
    CHECK_EQ(NSH_KIND_COUNT, 9);
    CHECK_EQ(NSH_KIND_DEVMOTION, 6);
    CHECK_EQ(NSH_KIND_DEVMOTION_9AXIS, 7);
    CHECK_EQ(NSH_KIND_DEVMOTION_6AXIS, 8);
    CHECK_EQ(NSH_DEVMOTION_REPORT, 2);
    CHECK_EQ(NSH_DEVMOTION_REPORT_BYTES, 100);
    CHECK_EQ(NSH_DEVMOTION_REPORT_BYTES, NSC_COMPASS_REPORT_BYTES);
    CHECK_EQ(accel->page, 0xff00); CHECK_EQ(accel->usage, 3);
    CHECK_EQ(gyro->page, 0xff00); CHECK_EQ(gyro->usage, 9);
    CHECK_EQ(orient->page, 0x20); CHECK_EQ(orient->usage, 0x8a);
    CHECK_EQ(light->page, 0xff00); CHECK_EQ(light->usage, 4);
    CHECK_EQ(prox->page, 0xff00); CHECK_EQ(prox->usage, 8);
    CHECK_EQ(prox->placement, 1);
    CHECK_EQ(mag->page, 0xff00); CHECK_EQ(mag->usage, 0x0a);
    CHECK_EQ(devmotion->page, 0xff0c); CHECK_EQ(devmotion->usage, 0x0008);
    CHECK(strcmp(devmotion->product, "Nuwa Device Motion") == 0);
    CHECK_EQ(devmotion->placement, 0);
    CHECK_EQ(devmotion9->page, 0xff0c); CHECK_EQ(devmotion9->usage, 0x0004);
    CHECK(strcmp(devmotion9->product, "Nuwa Device Motion 9Axis") == 0);
    CHECK_EQ(devmotion9->placement, 0);
    CHECK_EQ(devmotion6->page, 0xff0c); CHECK_EQ(devmotion6->usage, 0x0005);
    CHECK(strcmp(devmotion6->product, "Nuwa Device Motion 6Axis") == 0);
    CHECK_EQ(devmotion6->placement, 0);
    CHECK(strcmp(accel->transport, "ADSP") == 0);

    uint32_t klen = 0, alen = 0, glen = 0, olen = 0, llen = 0, plen = 0, mlen = 0;
    const uint8_t *kbd = nsh_keyboard_descriptor(&klen);
    const uint8_t *ad = nsh_kind_descriptor(NSH_KIND_ACCEL, &alen);
    const uint8_t *gd = nsh_kind_descriptor(NSH_KIND_GYRO, &glen);
    const uint8_t *od = nsh_kind_descriptor(NSH_KIND_ORIENT, &olen);
    const uint8_t *ld = nsh_kind_descriptor(NSH_KIND_LIGHT, &llen);
    const uint8_t *pd = nsh_kind_descriptor(NSH_KIND_PROX, &plen);
    const uint8_t *md = nsh_kind_descriptor(NSH_KIND_MAG, &mlen);
    uint32_t dmlen = 0, dm9len = 0, dm6len = 0;
    const uint8_t *dmd = nsh_kind_descriptor(NSH_KIND_DEVMOTION, &dmlen);
    const uint8_t *dm9d = nsh_kind_descriptor(NSH_KIND_DEVMOTION_9AXIS, &dm9len);
    const uint8_t *dm6d = nsh_kind_descriptor(NSH_KIND_DEVMOTION_6AXIS, &dm6len);
    CHECK(kbd && ad && gd && od && ld && pd && md && dmd && dm9d && dm6d);
    CHECK_EQ(klen, 73);
    CHECK_EQ(kbd[0], 0x05); CHECK_EQ(kbd[1], 0x01); CHECK_EQ(kbd[2], 0x09); CHECK_EQ(kbd[3], 0x06);
    CHECK_EQ(kbd[klen - 1], 0xc0);
    CHECK_EQ(alen, 38); CHECK_EQ(ad[0], 0x05); CHECK_EQ(ad[1], 0x20); CHECK_EQ(ad[2], 0x09); CHECK_EQ(ad[3], 0x73);
    CHECK_EQ(ad[7], 0x04); CHECK_EQ(ad[alen - 1], 0xc0);
    CHECK_EQ(glen, 38); CHECK_EQ(gd[3], 0x7a); CHECK_EQ(gd[7], 0x06);
    CHECK_EQ(olen, 56); CHECK_EQ(od[3], 0x8a); CHECK_EQ(od[7], 0x05);
    CHECK_EQ(od[olen - 1], 0xc0);
    int saw_ts_page = 0, saw_orient_8x8 = 0, saw_orient_size64 = 0;
    for (uint32_t i = 0; i + 3 < olen; ++i) {
        if (od[i] == 0x06 && od[i + 1] == 0x15 && od[i + 2] == 0xff && od[i + 3] == 0x09) saw_ts_page = 1;
        if (i + 3 < olen && od[i] == 0x95 && od[i + 1] == 0x08 && od[i + 2] == 0x75 && od[i + 3] == 0x08) saw_orient_8x8 = 1;
        if (od[i] == 0x75 && od[i + 1] == 0x40) saw_orient_size64 = 1;
    }
    CHECK(saw_ts_page);
    CHECK(saw_orient_8x8);
    CHECK(!saw_orient_size64);
    uint8_t clear[10];
    CHECK_EQ(nsh_orient_clear_report(0x0102030405060708ull, clear), 10);
    CHECK_EQ(clear[0], NSH_ORIENT_REPORT);
    CHECK_EQ(clear[1], 0);
    CHECK_EQ(get64t(clear + 2), 0x0102030405060708ull);
    CHECK_EQ(nsh_orient_clear_report(1, 0), 0);
    CHECK_EQ(llen, 33); CHECK_EQ(ld[4], 0x04);
    CHECK_EQ(plen, 33); CHECK_EQ(pd[4], 0x08);
    CHECK_EQ(mlen, 35); CHECK_EQ(md[2], 0xff); CHECK_EQ(md[4], 0x0a);
    CHECK_EQ(md[8], NSH_MAG_REPORT); CHECK_EQ(md[34], 0xc0);
    CHECK_EQ(dmlen, 59);
    CHECK_EQ(dmd[0], 0x06); CHECK_EQ(dmd[1], 0x0c); CHECK_EQ(dmd[2], 0xff);
    CHECK_EQ(dmd[3], 0x09); CHECK_EQ(dmd[4], 0x08);
    CHECK_EQ(dmd[7], 0x85); CHECK_EQ(dmd[8], NSH_DEVMOTION_REPORT);
    CHECK_EQ(dmd[dmlen - 1], 0xc0);
    int saw_vendor_phys = 0, saw_motion_100 = 0;
    for (uint32_t i = 0; i + 6 < dmlen; ++i) {
        if (dmd[i] == 0x06 && dmd[i + 1] == 0x00 && dmd[i + 2] == 0xff && dmd[i + 3] == 0x09 &&
            dmd[i + 4] == 0x23 && dmd[i + 5] == 0xa1 && dmd[i + 6] == 0x00) saw_vendor_phys = 1;
        if (i + 3 < dmlen && dmd[i] == 0x75 && dmd[i + 1] == 0x08 && dmd[i + 2] == 0x95 && dmd[i + 3] == 0x64)
            saw_motion_100 = 1;
    }
    CHECK(saw_vendor_phys);
    CHECK(saw_motion_100);
    CHECK_EQ(dm9len, 59);
    CHECK_EQ(dm9d[0], 0x06); CHECK_EQ(dm9d[1], 0x0c); CHECK_EQ(dm9d[2], 0xff);
    CHECK_EQ(dm9d[3], 0x09); CHECK_EQ(dm9d[4], 0x04);
    CHECK_EQ(dm9d[44], 0x09); CHECK_EQ(dm9d[45], 0x04);
    CHECK_EQ(dm9d[54], 0x64); CHECK_EQ(dm9d[dm9len - 1], 0xc0);
    CHECK_EQ(dm6len, 59);
    CHECK_EQ(dm6d[0], 0x06); CHECK_EQ(dm6d[1], 0x0c); CHECK_EQ(dm6d[2], 0xff);
    CHECK_EQ(dm6d[3], 0x09); CHECK_EQ(dm6d[4], 0x05);
    CHECK_EQ(dm6d[44], 0x09); CHECK_EQ(dm6d[45], 0x05);
    CHECK_EQ(dm6d[54], 0x64); CHECK_EQ(dm6d[dm6len - 1], 0xc0);
    uint32_t bad_len = 123;
    CHECK(nsh_kind_descriptor(NSH_KIND_COUNT, &bad_len) == 0);
    CHECK_EQ(bad_len, 0);

    uint8_t comb[256];
    uint32_t clen = 0;
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_ACCEL, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, klen + alen);
    CHECK(memcmp(comb, kbd, klen) == 0);
    CHECK(memcmp(comb + klen, ad, alen) == 0);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_ORIENT, 1, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, olen);
    CHECK(memcmp(comb, od, olen) == 0);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_ACCEL, 0, comb, 10, &clen), -1);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_COUNT, 0, comb, sizeof comb, &clen), -1);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_PROX, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_MAG, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, klen + mlen);
    CHECK(memcmp(comb + klen, md, mlen) == 0);
    /* Device motion never prepends the keyboard collection, even with sensor_only clear. */
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_DEVMOTION, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, dmlen);
    CHECK(memcmp(comb, dmd, dmlen) == 0);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_DEVMOTION, 1, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, dmlen);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_DEVMOTION_9AXIS, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, dm9len);
    CHECK(memcmp(comb, dm9d, dm9len) == 0);
    CHECK_EQ(nsh_combined_descriptor(NSH_KIND_DEVMOTION_6AXIS, 0, comb, sizeof comb, &clen), 0);
    CHECK_EQ(clen, dm6len);
    CHECK(memcmp(comb, dm6d, dm6len) == 0);

    uint16_t pairs[2][2];
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_ACCEL, pairs), 2);
    CHECK_EQ(pairs[0][0], 0xff00); CHECK_EQ(pairs[0][1], 3);
    CHECK_EQ(pairs[1][0], 0x20); CHECK_EQ(pairs[1][1], 0x73);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_GYRO, pairs), 2);
    CHECK_EQ(pairs[0][1], 9); CHECK_EQ(pairs[1][1], 0x7a);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_ORIENT, pairs), 1);
    CHECK_EQ(pairs[0][0], 0x20); CHECK_EQ(pairs[0][1], 0x8a);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_LIGHT, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff00); CHECK_EQ(pairs[0][1], 4);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_LIGHT, 0), 0);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_PROX, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff00); CHECK_EQ(pairs[0][1], 8);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_MAG, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff00); CHECK_EQ(pairs[0][1], 0x0a);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_DEVMOTION, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff0c); CHECK_EQ(pairs[0][1], 0x0008);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_DEVMOTION, 0), 0);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_DEVMOTION_9AXIS, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff0c); CHECK_EQ(pairs[0][1], 0x0004);
    CHECK_EQ(nsh_stamp_pairs(NSH_KIND_DEVMOTION_6AXIS, pairs), 1);
    CHECK_EQ(pairs[0][0], 0xff0c); CHECK_EQ(pairs[0][1], 0x0005);

    CHECK_EQ(nsh_fixed16_milli(65536), 1000);
    CHECK_EQ(nsh_fixed16_milli(-65536), -1000);
    CHECK_EQ(nsh_fixed16_milli(32768), 500);
    CHECK_EQ(nsh_fixed16_milli(0), 0);
    CHECK_EQ(nsh_fixed16_milli(33), 1);
    CHECK_EQ(nsh_fixed16_milli(100000000), 32767);
    CHECK_EQ(nsh_fixed16_milli(-100000000), -32768);
    CHECK_EQ(nsh_fixed16_ut_milligauss(50 * 65536), 500);
    CHECK_EQ(nsh_fixed16_ut_milligauss(-25 * 65536), -250);
    CHECK_EQ(nsh_fixed16_ut_milligauss(0), 0);
    CHECK_EQ(nsh_fixed16_ut_milligauss(4000 * 65536), 32767);
    CHECK_EQ(nsh_fixed16_ut_milligauss(-4000 * 65536), -32768);

    uint8_t report[10];
    memset(report, 0, sizeof report);
    CHECK_EQ(nsh_pack_motion_report(NSH_KIND_ACCEL, 65536, -65536, 32768, report), 7);
    const uint8_t expect_accel[] = {4, 0xe8, 0x03, 0x18, 0xfc, 0xf4, 0x01};
    CHECK(memcmp(report, expect_accel, sizeof expect_accel) == 0);
    CHECK_EQ(nsh_pack_motion_report(NSH_KIND_GYRO, -65536, 0, 65536, report), 7);
    CHECK_EQ(report[0], 6);
    CHECK_EQ(report[1], 0x18); CHECK_EQ(report[2], 0xfc);
    CHECK_EQ(report[5], 0xe8); CHECK_EQ(report[6], 0x03);
    CHECK_EQ(nsh_pack_motion_report(NSH_KIND_ORIENT, 0, 0, 0, report), 0);
    CHECK_EQ(nsh_pack_motion_report(NSH_KIND_ACCEL, 1, 2, 3, 0), 0);
    memset(report, 0, sizeof report);
    CHECK_EQ(nsh_pack_motion_report(NSH_KIND_MAG, 50 * 65536, -25 * 65536, 0, report), 7);
    CHECK_EQ(report[0], NSH_MAG_REPORT);
    CHECK_EQ(report[1], 0xf4); CHECK_EQ(report[2], 0x01);
    CHECK_EQ(report[3], 0x06); CHECK_EQ(report[4], 0xff);
    CHECK_EQ(report[5], 0x00); CHECK_EQ(report[6], 0x00);

    CHECK_EQ(nsh_orient_report(1, 0x0102030405060708ull, report), 10);
    CHECK_EQ(report[0], 5);
    CHECK_EQ(report[1], 2);
    CHECK_EQ(report[2], 0x08); CHECK_EQ(report[9], 0x01);
    CHECK_EQ(nsh_orient_report(6, 0, report), 10);
    CHECK_EQ(report[1], 0x40);
    CHECK_EQ(nsh_orient_report(7, 0, report), 0);
    CHECK_EQ(nsh_orient_report(-1, 0, report), 0);
    CHECK_EQ(nsh_orient_report(1, 0, 0), 0);

    CHECK_EQ(nsh_light_lux(123), 123);
    CHECK_EQ(nsh_light_lux(0), 0);
    CHECK_EQ(nsh_light_lux(-1), 0);
    CHECK_EQ(nsh_light_lux(100000), 100000);
    CHECK_EQ(nsh_light_lux(99999), 99999);
    CHECK_EQ(nsh_light_lux(200000), 100000);
    CHECK_EQ(nsh_light_lux(0x7fffffff), 100000);
    CHECK_EQ(nsh_prox_mask(1), 0x40);
    CHECK_EQ(nsh_prox_mask(0), 0);
    CHECK_EQ(nsh_prox_level(500), 500);
    CHECK_EQ(nsh_prox_level(-5), 0);

    CHECK_EQ(nsh_event_type(NSH_KIND_LIGHT), NSH_EVENT_AMBIENT_LIGHT);
    CHECK_EQ(nsh_event_type(NSH_KIND_PROX), NSH_EVENT_PROXIMITY);
    CHECK_EQ(nsh_event_type(NSH_KIND_ACCEL), 0);
    CHECK_EQ(nsh_event_type(NSH_KIND_ORIENT), 0);
    CHECK_EQ(nsh_event_type(NSH_KIND_COUNT), 0);
    CHECK_EQ(NSH_EVENT_AMBIENT_LIGHT, 12u);
    CHECK_EQ(NSH_EVENT_PROXIMITY, 14u);
    CHECK(nsh_event_matches(NSH_KIND_LIGHT, 12));
    CHECK(!nsh_event_matches(NSH_KIND_LIGHT, 14));
    CHECK(nsh_event_matches(NSH_KIND_PROX, 14));
    CHECK(!nsh_event_matches(NSH_KIND_PROX, 12));
    CHECK(!nsh_event_matches(NSH_KIND_ACCEL, 12));

    uint32_t replay_level = 0xdeadbeefu;
    uint16_t replay_mask = 0xbeefu;
    /* No sample yet (-1) must not fabricate lux 0 or a proximity state. */
    CHECK(!nsh_event_replay(NSH_KIND_LIGHT, 12, -1, 0, &replay_level, &replay_mask));
    CHECK(!nsh_event_replay(NSH_KIND_PROX, 14, -1, 500, &replay_level, &replay_mask));
    /* A real zero-lux reading is a valid cached sample. */
    CHECK(nsh_event_replay(NSH_KIND_LIGHT, 12, 0, 0, &replay_level, &replay_mask));
    CHECK_EQ(replay_level, 0); CHECK_EQ(replay_mask, 0);
    CHECK(nsh_event_replay(NSH_KIND_LIGHT, 12, 123, 0, &replay_level, &replay_mask));
    CHECK_EQ(replay_level, 123); CHECK_EQ(replay_mask, 0);
    CHECK(!nsh_event_replay(NSH_KIND_LIGHT, 14, 123, 0, &replay_level, &replay_mask));
    CHECK(nsh_event_replay(NSH_KIND_PROX, 14, 0x40, 500, &replay_level, &replay_mask));
    CHECK_EQ(replay_level, 500); CHECK_EQ(replay_mask, 0x40);
    CHECK(nsh_event_replay(NSH_KIND_PROX, 14, 0, -5, &replay_level, &replay_mask));
    CHECK_EQ(replay_level, 0); CHECK_EQ(replay_mask, 0);
    CHECK(!nsh_event_replay(NSH_KIND_PROX, 12, 0x40, 500, &replay_level, &replay_mask));
    CHECK(!nsh_event_replay(NSH_KIND_LIGHT, 12, 10, 0, 0, &replay_mask));
    CHECK(!nsh_event_replay(NSH_KIND_LIGHT, 12, 10, 0, &replay_level, 0));

    unsigned core_kind = 99;
    CHECK(nsh_core_kind(NSH_KIND_ACCEL, &core_kind) && core_kind == NSK_ACCEL);
    CHECK(nsh_core_kind(NSH_KIND_GYRO, &core_kind) && core_kind == NSK_GYRO);
    CHECK(nsh_core_kind(NSH_KIND_MAG, &core_kind) && core_kind == NSK_MAG);
    CHECK(nsh_core_kind(NSH_KIND_LIGHT, &core_kind) && core_kind == NSK_LIGHT);
    CHECK(nsh_core_kind(NSH_KIND_PROX, &core_kind) && core_kind == NSK_PROX);
    CHECK(!nsh_core_kind(NSH_KIND_ORIENT, &core_kind));
    CHECK(!nsh_core_kind(NSH_KIND_COUNT, &core_kind));
    CHECK(!nsh_core_kind(NSH_KIND_ACCEL, 0));

    /* 22G100 MobileGestalt ambient-light-sensor IOPropertyMatch. */
    CHECK(nsh_gestalt_als_match(0xff00, 4));
    CHECK(nsh_gestalt_als_match(light->page, light->usage));
    CHECK(!nsh_gestalt_als_match(0xff00, 8));
    CHECK(!nsh_gestalt_als_match(0x20, 0x73));
    CHECK(!nsh_gestalt_als_match(0xff00, 0));

    uint32_t demand = 0;
    CHECK(nsh_demand(NSH_KIND_ACCEL, NSH_KEY_REPORT_INTERVAL, 40000, &demand) && demand == 40000);
    CHECK(nsh_demand(NSH_KIND_GYRO, NSH_KEY_REPORT_INTERVAL, 0x100000000ull, &demand) && demand == 0xffffffffu);
    CHECK(!nsh_demand(NSH_KIND_ACCEL, NSH_KEY_DETECTION_MODE, 1, &demand));
    CHECK(nsh_demand(NSH_KIND_PROX, NSH_KEY_DETECTION_MODE, 5, &demand) && demand == 1);
    CHECK(nsh_demand(NSH_KIND_PROX, NSH_KEY_DETECTION_MODE, 0, &demand) && demand == 0);
    CHECK(!nsh_demand(NSH_KIND_PROX, NSH_KEY_REPORT_INTERVAL, 1, &demand));
    CHECK(!nsh_demand(NSH_KIND_LIGHT, NSH_KEY_REPORT_INTERVAL, 1000, &demand));
    CHECK(!nsh_demand(NSH_KIND_ORIENT, NSH_KEY_REPORT_INTERVAL, 1000, &demand));
    CHECK(!nsh_demand(NSH_KIND_ACCEL, NSH_KEY_REPORT_INTERVAL, 1, 0));
    CHECK(nsh_demand(NSH_KIND_MAG, NSH_KEY_REPORT_INTERVAL, 40000, &demand) && demand == 40000);
    CHECK(!nsh_demand(NSH_KIND_MAG, NSH_KEY_DETECTION_MODE, 1, &demand));
    CHECK(nsh_demand(NSH_KIND_DEVMOTION, NSH_KEY_REPORT_INTERVAL, 20000, &demand) && demand == 20000);
    CHECK(!nsh_demand(NSH_KIND_DEVMOTION, NSH_KEY_DETECTION_MODE, 1, &demand));
    CHECK(nsh_demand(NSH_KIND_DEVMOTION_9AXIS, NSH_KEY_REPORT_INTERVAL, 20000, &demand) && demand == 20000);
    CHECK(!nsh_demand(NSH_KIND_DEVMOTION_9AXIS, NSH_KEY_DETECTION_MODE, 1, &demand));
    CHECK(nsh_demand(NSH_KIND_DEVMOTION_6AXIS, NSH_KEY_REPORT_INTERVAL, 20000, &demand) && demand == 20000);
    CHECK(!nsh_demand(NSH_KIND_DEVMOTION_6AXIS, NSH_KEY_DETECTION_MODE, 1, &demand));
    /* Feature reports include their report id (1 or 2); the first u32 after it is ReportInterval / DetectionMode. */
    const uint8_t feat_interval[] = {1, 0x40, 0x42, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(nsh_feature_demand(NSH_KIND_ACCEL, feat_interval, sizeof feat_interval, &demand) && demand == 1000000u);
    const uint8_t feat_dm[] = {2, 0x10, 0x27, 0x00, 0x00};
    CHECK(nsh_feature_demand(NSH_KIND_DEVMOTION, feat_dm, sizeof feat_dm, &demand) && demand == 10000u);
    CHECK(nsh_feature_demand(NSH_KIND_DEVMOTION_9AXIS, feat_dm, sizeof feat_dm, &demand) && demand == 10000u);
    CHECK(nsh_feature_demand(NSH_KIND_DEVMOTION_6AXIS, feat_dm, sizeof feat_dm, &demand) && demand == 10000u);
    CHECK(nsh_feature_demand(NSH_KIND_LIGHT, feat_interval, sizeof feat_interval, &demand) && demand == 1000000u);
    const uint8_t feat_prox_on[] = {1, 0x01, 0x00, 0x00, 0x00};
    CHECK(nsh_feature_demand(NSH_KIND_PROX, feat_prox_on, sizeof feat_prox_on, &demand) && demand == 1u);
    const uint8_t feat_prox_off[] = {1, 0x00, 0x00, 0x00, 0x00};
    CHECK(nsh_feature_demand(NSH_KIND_PROX, feat_prox_off, sizeof feat_prox_off, &demand) && demand == 0u);
    const uint8_t feat_bad_id[] = {3, 0x40, 0x42, 0x0f, 0x00};
    CHECK(!nsh_feature_demand(NSH_KIND_ACCEL, feat_bad_id, sizeof feat_bad_id, &demand));
    CHECK(!nsh_feature_demand(NSH_KIND_ACCEL, feat_interval, 2, &demand));
    CHECK(!nsh_feature_demand(NSH_KIND_ORIENT, feat_interval, sizeof feat_interval, &demand));
    CHECK(!nsh_feature_demand(NSH_KIND_ACCEL, 0, 5, &demand));
    CHECK(!nsh_feature_demand(NSH_KIND_ACCEL, feat_interval, sizeof feat_interval, 0));

    CHECK_EQ(nsh_gestalt_nodes(3, NSH_BIT(NSH_KIND_ACCEL) | NSH_BIT(NSH_KIND_GYRO)),
             NSH_NODE_ACCEL | NSH_NODE_GYRO);
    CHECK_EQ(nsh_gestalt_nodes(115, NSH_BIT(NSH_KIND_ACCEL) | NSH_BIT(NSH_KIND_GYRO) | NSH_BIT(NSH_KIND_MAG)),
             NSH_NODE_ACCEL | NSH_NODE_GYRO);
    CHECK_EQ(nsh_gestalt_nodes(2, NSH_BIT(NSH_KIND_ACCEL) | NSH_BIT(NSH_KIND_GYRO)), 0);
    CHECK_EQ(nsh_gestalt_nodes(1, NSH_BIT(NSH_KIND_ACCEL) | NSH_BIT(NSH_KIND_GYRO)), 0);
    CHECK_EQ(nsh_gestalt_nodes(3, NSH_BIT(NSH_KIND_ACCEL) | NSH_BIT(NSH_KIND_MAG)), NSH_NODE_ACCEL);
    CHECK_EQ(nsh_gestalt_nodes(3, 0), 0);

    /* IOHIDEventDriver personalities: IOProbeScore 6000, one dictionary per requested kind. */
    char xml[16384];
    const uint32_t all_kinds_mask = (1u << NSH_KIND_COUNT) - 1u;
    CHECK_EQ(all_kinds_mask, 0x1ffu);
    CHECK_EQ(nsh_personalities_plist(0, xml, sizeof xml), 15);
    CHECK(strcmp(xml, "<array></array>") == 0);
    CHECK_EQ(nsh_personalities_plist(all_kinds_mask, 0, sizeof xml), 0);
    CHECK_EQ(nsh_personalities_plist(all_kinds_mask, xml, 0), 0);
    CHECK_EQ(nsh_personalities_plist(all_kinds_mask, xml, 16), 0);
    const size_t xml_len = nsh_personalities_plist(all_kinds_mask, xml, sizeof xml);
    CHECK(xml_len > 0 && xml_len < sizeof xml);
    CHECK(xml[0] == '<' && xml[xml_len] == 0);
    CHECK(strstr(xml, "<key>IOClass</key><string>IOHIDEventDriver</string>") != 0);
    CHECK(strstr(xml, "<key>IOProbeScore</key><integer>6000</integer>") != 0);
    CHECK(strstr(xml, "Nuwa Device Motion") != 0);
    CHECK(strstr(xml, "Nuwa Device Motion 9Axis") != 0);
    CHECK(strstr(xml, "Nuwa Device Motion 6Axis") != 0);
    CHECK(strstr(xml, "<integer>65292</integer>") != 0);   /* 0xff0c */
    CHECK(strstr(xml, "<integer>4278976520</integer>") != 0); /* 0xff0c0008 */
    CHECK(strstr(xml, "<integer>4278976516</integer>") != 0); /* 0xff0c0004 */
    CHECK(strstr(xml, "<integer>4278976517</integer>") != 0); /* 0xff0c0005 */
    CHECK(strstr(xml, "<key>NeedsHostState</key><false/>") != 0);
    CHECK(strstr(xml, "<key>Placement</key><integer>1</integer>") != 0);
    size_t dicts = 0;
    for (const char *p = xml; (p = strstr(p, "<key>IOClass</key>")) != 0; ++p) ++dicts;
    CHECK_EQ((unsigned)dicts, 9u);
    char one[2048];
    const size_t one_len = nsh_personalities_plist(NSH_BIT(NSH_KIND_DEVMOTION), one, sizeof one);
    CHECK(one_len > 0 && strstr(one, "Nuwa Device Motion") != 0 && strstr(one, "Nuwa Accelerometer") == 0);
    CHECK(strstr(one, "<key>PrimaryVendorEvents</key>") != 0);
    CHECK(strstr(one, "<integer>4278976520</integer>") != 0);
    const size_t dm9_len = nsh_personalities_plist(NSH_BIT(NSH_KIND_DEVMOTION_9AXIS), one, sizeof one);
    CHECK(dm9_len > 0 && strstr(one, "Nuwa Device Motion 9Axis") != 0);
    CHECK(strstr(one, "<key>PrimaryUsage</key><integer>4</integer>") != 0);
    CHECK(strstr(one, "<integer>4278976516</integer>") != 0);
    const size_t dm6_len = nsh_personalities_plist(NSH_BIT(NSH_KIND_DEVMOTION_6AXIS), one, sizeof one);
    CHECK(dm6_len > 0 && strstr(one, "Nuwa Device Motion 6Axis") != 0);
    CHECK(strstr(one, "<key>PrimaryUsage</key><integer>5</integer>") != 0);
    CHECK(strstr(one, "<integer>4278976517</integer>") != 0);
    /* Accel/gyro personalities match the descriptor interface (0x20/0x73, 0x20/0x7a), not the stamped 0xff00 identity. */
    char accel_xml[2048], gyro_xml[2048], light_xml[2048];
    CHECK(nsh_personalities_plist(NSH_BIT(NSH_KIND_ACCEL), accel_xml, sizeof accel_xml) > 0);
    CHECK(strstr(accel_xml, "<key>PrimaryUsagePage</key><integer>32</integer>") != 0);
    CHECK(strstr(accel_xml, "<key>PrimaryUsage</key><integer>115</integer>") != 0);
    CHECK(strstr(accel_xml, "<key>DeviceUsagePage</key><integer>65280</integer>") != 0);
    CHECK(strstr(accel_xml, "<key>DeviceUsage</key><integer>3</integer>") != 0);
    CHECK(strstr(accel_xml, "<key>DeviceUsagePage</key><integer>32</integer>") != 0);
    CHECK(strstr(accel_xml, "<key>DeviceUsage</key><integer>115</integer>") != 0);
    CHECK(strstr(accel_xml, "PrimaryVendorEvents") == 0);
    CHECK(nsh_personalities_plist(NSH_BIT(NSH_KIND_GYRO), gyro_xml, sizeof gyro_xml) > 0);
    CHECK(strstr(gyro_xml, "<key>PrimaryUsagePage</key><integer>32</integer>") != 0);
    CHECK(strstr(gyro_xml, "<key>PrimaryUsage</key><integer>122</integer>") != 0);
    CHECK(strstr(gyro_xml, "<key>DeviceUsage</key><integer>9</integer>") != 0);
    CHECK(strstr(gyro_xml, "<key>DeviceUsage</key><integer>122</integer>") != 0);
    CHECK(nsh_personalities_plist(NSH_BIT(NSH_KIND_LIGHT), light_xml, sizeof light_xml) > 0);
    CHECK(strstr(light_xml, "<key>PrimaryUsagePage</key><integer>65280</integer>") != 0);
    CHECK(strstr(light_xml, "<key>PrimaryUsage</key><integer>4</integer>") != 0);
}

static void test_mode_decode(void)
{
    NuwaSnsMode m;
    nuwa_sns_mode_decode(0, &m);
    CHECK_EQ(m.mode, NSC_MODE_SERVICES); CHECK_EQ(m.orient, 0); CHECK_EQ(m.light, 0);
    CHECK_EQ(m.prox, 0); CHECK_EQ(m.sensor_only, 0);
    nuwa_sns_mode_decode(1, &m);
    CHECK_EQ(m.mode, 1);
    nuwa_sns_mode_decode(2, &m);
    CHECK_EQ(m.mode, 2);
    nuwa_sns_mode_decode(3, &m);
    CHECK_EQ(m.mode, 3);
    /* 113 = 0x71: flags only, low two bits are 1 (services only, no SUID lookup/streams). */
    nuwa_sns_mode_decode(113, &m);
    CHECK_EQ(m.mode, 1); CHECK_EQ(m.orient, 1); CHECK_EQ(m.light, 1); CHECK_EQ(m.prox, 1);
    CHECK_EQ(m.sensor_only, 0);
    /* 115 = 0x73: streams + orientation + ambient light + proximity. */
    nuwa_sns_mode_decode(115, &m);
    CHECK_EQ(m.mode, 3); CHECK_EQ(m.orient, 1); CHECK_EQ(m.light, 1); CHECK_EQ(m.prox, 1);
    CHECK_EQ(m.sensor_only, 0); CHECK_EQ(m.rpc, 0); CHECK_EQ(m.compass, 0);
    /* 0x100: FastRPC reverse file service only; low two bits 0 still coerce to services (mode 1). */
    nuwa_sns_mode_decode(0x100, &m);
    CHECK_EQ(m.mode, 1); CHECK_EQ(m.orient, 0); CHECK_EQ(m.light, 0); CHECK_EQ(m.prox, 0);
    CHECK_EQ(m.sensor_only, 0); CHECK_EQ(m.rpc, 1);
    /* 371 = 0x173: 115 (streams + orientation + light + proximity) plus the RPC service bit. */
    nuwa_sns_mode_decode(371, &m);
    CHECK_EQ(m.mode, 3); CHECK_EQ(m.orient, 1); CHECK_EQ(m.light, 1); CHECK_EQ(m.prox, 1);
    CHECK_EQ(m.sensor_only, 0); CHECK_EQ(m.rpc, 1); CHECK_EQ(m.compass, 0);
    /* 1011 = 0x3f3: 371 plus the sensor-only descriptor (0x80) and compass/device motion (0x200). */
    nuwa_sns_mode_decode(1011, &m);
    CHECK_EQ(m.mode, 3); CHECK_EQ(m.orient, 1); CHECK_EQ(m.light, 1); CHECK_EQ(m.prox, 1);
    CHECK_EQ(m.sensor_only, 1); CHECK_EQ(m.rpc, 1); CHECK_EQ(m.compass, 1);
    /* 0x200 alone: compass only; the low two bits still coerce to services. */
    nuwa_sns_mode_decode(0x200, &m);
    CHECK_EQ(m.mode, 1); CHECK_EQ(m.compass, 1); CHECK_EQ(m.sensor_only, 0); CHECK_EQ(m.rpc, 0);
    /* 99 = 0x63: streams + ambient light + proximity, no orientation service. */
    nuwa_sns_mode_decode(99, &m);
    CHECK_EQ(m.mode, 3); CHECK_EQ(m.orient, 0); CHECK_EQ(m.light, 1); CHECK_EQ(m.prox, 1);
    nuwa_sns_mode_decode(0x83, &m);
    CHECK_EQ(m.mode, 3); CHECK_EQ(m.light, 0); CHECK_EQ(m.prox, 0); CHECK_EQ(m.sensor_only, 1);
    nuwa_sns_mode_decode(0x80, &m);
    CHECK_EQ(m.mode, 1); CHECK_EQ(m.sensor_only, 1); CHECK_EQ(m.compass, 0);
}

static void test_compass_basic(void)
{
    NscCompass c;
    uint8_t report[NSC_COMPASS_REPORT_BYTES];
    int32_t heading = 0;
    nsc_compass_init(&c);
    nsc_compass_set_mode(&c, NSC_COMPASS_MODE_FUSION);
    /* No attitude source yet: the builder must not fabricate a report. */
    CHECK_EQ(nsc_compass_build_report(&c, report, &heading), -1);
    /* 22G100 layout: 100-byte compass v2 report (88B base + 12B magBiasEstVar[3]) on {0xff0c, 8}, report id 2. */
    CHECK_EQ(NSC_COMPASS_REPORT_BYTES, 100u);
    CHECK_EQ(NSH_DEVMOTION_REPORT_BYTES, NSC_COMPASS_REPORT_BYTES);
    CHECK_EQ(NSH_DEVMOTION_REPORT, 2u);

    /* Cold-boot FUSION without stored PCB bias or sns_mag_cal yet: live ADSP rotv must supply heading & north flags. */
    const int32_t accel[3] = {0, 0, -65536};
    const uint32_t rotv_enu_id[4] = {0u, 0u, 0u, 0x3f800000u}; /* ENU identity (qx=0,qy=0,qz=0,qw=1) -> +Y North */
    nsc_compass_set_accel(&c, accel);
    CHECK_EQ(nsc_compass_set_rotv(&c, rotv_enu_id, 2), 0);
    CHECK_EQ(nsc_compass_build_report(&c, report, &heading), 0);
    CHECK_EQ(report[0], 2u);
    CHECK_EQ(report[1], 5u);
    const uint16_t flags = (uint16_t)report[2] | ((uint16_t)report[3] << 8);
    CHECK((flags & 0x0100u) != 0); /* kCompassFlagInit (checked by 22G100 locationd 0x100266a30) */
    CHECK((flags & 0x2408u) == 0x2408u); /* kCompassFlagNorth | kCompassFlagCompassCal | kCompassFlagYaw */
    for (unsigned i = 0x58u; i < 0x64u; ++i) CHECK_EQ(report[i], 0u); /* magBiasEstVar[3] */
    /* Rotate 90 deg around Z in ENU (qz=sin45, qw=cos45) and verify heading changes accordingly. */
    const uint32_t rotv_enu_90[4] = {0u, 0u, 0x3f3504f3u, 0x3f3504f3u};
    int32_t heading2 = 0;
    CHECK_EQ(nsc_compass_set_rotv(&c, rotv_enu_90, 2), 0);
    CHECK_EQ(nsc_compass_build_report(&c, report, &heading2), 0);
    CHECK(heading2 != heading);

    /* Cold-boot FUSION rotv-stuck guard: if ADSP rotv freezes while rotating, fall back to gyro+accel fusion. */
    const int32_t gyro_yaw[3] = {0, 0, 65536}; /* +1 rad/s around Z */
    uint64_t ts = 19200000ull; /* 1 s in 19.2 MHz QTimer ticks */
    for (unsigned step = 0; step < 30u; ++step) {
        ts += 384000ull; /* +20 ms (50 Hz) */
        nsc_compass_set_gyro_ts(&c, gyro_yaw, ts);
        CHECK_EQ(nsc_compass_set_rotv(&c, rotv_enu_90, 2), 0);
    }
    CHECK_EQ(c.rotv_stuck, 1);
    CHECK_EQ(c.rotv_valid, 0);
    int32_t heading3 = 0;
    CHECK_EQ(nsc_compass_build_report(&c, report, &heading3), 0);
    /* Integrate a few more rotating frames after rotv froze and verify heading keeps advancing. */
    for (unsigned step = 0; step < 10u; ++step) {
        ts += 384000ull;
        nsc_compass_set_gyro_ts(&c, gyro_yaw, ts);
    }
    int32_t heading4 = 0;
    CHECK_EQ(nsc_compass_build_report(&c, report, &heading4), 0);
    CHECK(heading4 != heading3);
}

/* ============================== pack + FastRPC tests ============================== */
typedef struct {
    const char *name;
    int directory;
    const char *data;
} PackFile;

static uint32_t build_pack(uint8_t *out, uint32_t cap, const PackFile *files, unsigned count)
{
    uint32_t names = 0, data_bytes = 0;
    for (unsigned i = 0; i < count; ++i) {
        names += (uint32_t)strlen(files[i].name) + 1;
        if (!files[i].directory) data_bytes += (uint32_t)strlen(files[i].data);
    }
    const uint32_t table = count * NSPK_ENTRY + names;
    const uint64_t total = (uint64_t)NSPK_HEADER + table + data_bytes;
    if (total > cap) return 0;
    memset(out, 0, NSPK_HEADER + table);
    memcpy(out, "SSCPACK1", 8);
    put32t(out + 8, count);
    put32t(out + 12, names);
    put64t(out + 16, total);
    uint32_t name_at = 0, data_at = (uint32_t)(NSPK_HEADER + table);
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *e = out + NSPK_HEADER + i * NSPK_ENTRY;
        const uint32_t nlen = (uint32_t)strlen(files[i].name) + 1;
        if (files[i].directory) {
            put64t(e, 0);
            put64t(e + 8, 0);
        } else {
            const uint32_t dlen = (uint32_t)strlen(files[i].data);
            put64t(e, data_at);
            put64t(e + 8, dlen);
            memcpy(out + data_at, files[i].data, dlen);
            data_at += dlen;
        }
        put32t(e + 16, name_at);
        put32t(e + 20, files[i].directory ? NSPK_DIRECTORY : 0);
        memcpy(out + NSPK_HEADER + count * NSPK_ENTRY + name_at, files[i].name, nlen);
        name_at += nlen;
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < table; ++i) sum += out[NSPK_HEADER + i];
    put32t(out + 24, sum);
    put32t(out + 28, 0);
    return (uint32_t)total;
}

static void test_pack_rpc(void)
{
    static const PackFile files[] = {
        {"/", 1, 0},
        {"/mnt", 1, 0},
        {"/mnt/vendor", 1, 0},
        {"/mnt/vendor/persist", 1, 0},
        {"/mnt/vendor/persist/sensors", 1, 0},
        {"/mnt/vendor/persist/sensors/registry", 0, "registry-bytes"},
        {"/odm", 1, 0},
        {"/odm/etc", 1, 0},
        {"/odm/etc/sensors", 1, 0},
        {"/odm/etc/sensors/config", 1, 0},
        {"/odm/etc/sensors/config/nuwa.json", 0, "[{\"sensor\":1}]"},
        {"/sys", 1, 0},
        {"/sys/devices", 1, 0},
        {"/sys/devices/soc0", 1, 0},
        {"/sys/devices/soc0/soc_id", 0, "415"},
        {"/vendor", 1, 0},
        {"/vendor/etc", 1, 0},
        {"/vendor/etc/sensors", 1, 0},
        {"/vendor/etc/sensors/sns_reg_config", 0, "reg=1"},
    };
    static uint8_t pack[4096];
    const unsigned nfiles = (unsigned)(sizeof files / sizeof files[0]);
    const uint32_t pack_len = build_pack(pack, sizeof pack, files, nfiles);
    CHECK(pack_len > 0);
    NspkHeader h;
    CHECK(nspk_header(pack, pack_len, &h) == 0);
    CHECK_EQ(h.count, nfiles);
    CHECK_EQ(h.total, pack_len);
    CHECK_EQ(nspk_table_bytes(&h), nfiles * NSPK_ENTRY + h.names);
    NspkPack p;
    CHECK(nspk_open(&p, &h, pack + NSPK_HEADER) == 0);
    const int idx = nspk_find(&p, "/odm/etc/sensors/config/nuwa.json");
    CHECK(idx >= 0);
    NspkEntry e;
    nspk_entry(&p, (uint32_t)idx, &e);
    CHECK_EQ(e.size, strlen("[{\"sensor\":1}]"));
    CHECK_EQ(e.flags, 0);
    CHECK(memcmp(pack + e.offset, "[{\"sensor\":1}]", e.size) == 0);
    CHECK_EQ(nspk_find(&p, "/vendor/etc/sensors/sns_reg_config") >= 0, 1);
    CHECK_EQ(nspk_find(&p, "/odm/etc/sensors/config/missing.json"), -1);
    CHECK_EQ(nspk_find(&p, 0), -1);

    char path[NSPK_PATH];
    {
        const char *clean = "/vendor//etc/sensors/./sns_reg_config";
        CHECK(nspk_path(clean, (uint32_t)strlen(clean), path, sizeof path) > 0);
        CHECK(strcmp(path, "/vendor/etc/sensors/sns_reg_config") == 0);
    }
    {
        const char *alias = "/system/vendor/etc/sensors/sns_reg_config";
        CHECK(nspk_path(alias, (uint32_t)strlen(alias), path, sizeof path) > 0);
        CHECK(strcmp(path, "/vendor/etc/sensors/sns_reg_config") == 0);
    }
    {
        const char *persist = "/persist/sensors/registry";
        CHECK(nspk_path(persist, (uint32_t)strlen(persist), path, sizeof path) > 0);
        CHECK(strcmp(path, "/mnt/vendor/persist/sensors/registry") == 0);
    }
    CHECK(nspk_path("/", 1, path, sizeof path) == 1 && strcmp(path, "/") == 0);
    {
        const char *trail = "/vendor/etc/sensors/";
        CHECK(nspk_path(trail, (uint32_t)strlen(trail), path, sizeof path) > 0);
        CHECK(strcmp(path, "/vendor/etc/sensors") == 0);
    }
    CHECK(nspk_path("relative/path", 13, path, sizeof path) == -1);
    CHECK(nspk_path("/vendor/../etc", 14, path, sizeof path) == -1);
    CHECK(nspk_path("/vendor/./etc", 13, path, sizeof path) > 0 && strcmp(path, "/vendor/etc") == 0);
    CHECK(nspk_path("/vendor/etc", 11, path, 4) == -1);
    CHECK(nspk_path(0, 1, path, sizeof path) == -1);
    CHECK(nspk_path("/", 1, 0, sizeof path) == -1);

    /* directory iteration */
    int root = nspk_find(&p, "/");
    CHECK(root >= 0);
    uint32_t cursor = 0;
    NspkEntry child;
    const char *leaf = 0;
    char seen[128] = "";
    int child_count = 0;
    while (nspk_child(&p, (uint32_t)root, &cursor, &child, &leaf)) {
        if (child_count) strcat(seen, ",");
        strcat(seen, leaf);
        child_count++;
    }
    CHECK_EQ(child_count, 4);
    CHECK(strcmp(seen, "mnt,odm,sys,vendor") == 0);
    int sensors_dir = nspk_find(&p, "/odm/etc/sensors");
    CHECK(sensors_dir > 0);
    cursor = 0;
    CHECK_EQ(nspk_child(&p, (uint32_t)sensors_dir, &cursor, &child, &leaf), 1);
    CHECK(strcmp(leaf, "config") == 0);
    CHECK_EQ(nspk_child(&p, (uint32_t)sensors_dir, &cursor, &child, &leaf), 0);
    CHECK_EQ(nspk_child(&p, 9999, &cursor, &child, &leaf), 0);

    /* corrupt packs */
    static uint8_t broken[4096];
    memcpy(broken, pack, pack_len);
    broken[0] = 'X';
    CHECK(nspk_header(broken, pack_len, &h) < 0);
    memcpy(broken, pack, pack_len);
    broken[24] ^= 1;
    CHECK(nspk_header(broken, pack_len, &h) == 0);
    CHECK(nspk_open(&p, &h, broken + NSPK_HEADER) < 0);
    memcpy(broken, pack, pack_len);
    /* unsorted: swap first two entries */
    uint8_t tmp[24];
    memcpy(tmp, broken + NSPK_HEADER, 24);
    memcpy(broken + NSPK_HEADER, broken + NSPK_HEADER + 24, 24);
    memcpy(broken + NSPK_HEADER + 24, tmp, 24);
    CHECK(nspk_header(broken, pack_len, &h) == 0);
    CHECK(nspk_open(&p, &h, broken + NSPK_HEADER) < 0);
    memcpy(broken, pack, pack_len);
    put64t(broken + NSPK_HEADER + 8, pack_len + 10);   /* file size past total */
    CHECK(nspk_header(broken, pack_len, &h) == 0);
    CHECK(nspk_open(&p, &h, broken + NSPK_HEADER) < 0);
    /* bad header fields */
    memcpy(broken, pack, pack_len);
    put32t(broken + 8, 0);
    CHECK(nspk_header(broken, pack_len, &h) < 0);
    memcpy(broken, pack, pack_len);
    put32t(broken + 28, 1);
    CHECK(nspk_header(broken, pack_len, &h) < 0);
    /* empty pack: all lookups miss */
    NspkPack empty;
    memset(&empty, 0, sizeof empty);
    CHECK_EQ(nspk_find(&empty, "/vendor/etc/sensors/sns_reg_config"), -1);
    /* open validates header bounds directly (names==0 must not underflow) */
    {
        NspkHeader bad = h;
        bad.names = 0;
        CHECK(nspk_open(&p, &bad, pack + NSPK_HEADER) < 0);
        bad = h; bad.count = 0;
        CHECK(nspk_open(&p, &bad, pack + NSPK_HEADER) < 0);
        bad = h; bad.count = NSPK_MAX_ENTRIES + 1;
        CHECK(nspk_open(&p, &bad, pack + NSPK_HEADER) < 0);
        bad = h; bad.names = NSPK_MAX_NAMES + 1;
        CHECK(nspk_open(&p, &bad, pack + NSPK_HEADER) < 0);
        bad = h; bad.total = NSPK_HEADER;
        CHECK(nspk_open(&p, &bad, pack + NSPK_HEADER) < 0);
        CHECK(nspk_open(&p, &h, 0) < 0);
        CHECK(nspk_open(0, &h, pack + NSPK_HEADER) < 0);
        CHECK(nspk_open(&p, 0, pack + NSPK_HEADER) < 0);
        CHECK_EQ(nspk_open(&p, &h, pack + NSPK_HEADER), 0);
    }

    /* FastRPC */
    CHECK_EQ(nspr_context(5, NSPR_PD_SENSORS), 0x502);
    CHECK_EQ(nspr_sc(3, 1, 2), 0x03010200);
    CHECK_EQ(nspr_attach_sc(), 0x00010000);
    uint8_t msg[NSPR_MESSAGE];
    nspr_build_invoke(msg, 1, 0x11223344, 0x55667788, nspr_context(5, 2), 1, nspr_attach_sc(), 0x0000000400100000ull, 0x1000);
    CHECK_EQ(get32t(msg), 0);   /* kernel: pid 0 */
    CHECK_EQ(get32t(msg + 4), 0x55667788u);
    CHECK_EQ(get64t(msg + 8), 0x502);
    CHECK_EQ(get32t(msg + 16), 1);
    CHECK_EQ(get32t(msg + 20), 0x00010000u);
    CHECK_EQ(get64t(msg + 24), 0x0000000400100000ull);
    CHECK_EQ(get64t(msg + 32), 0x1000);
    nspr_build_invoke(msg, 0, 0x11223344, 0x55667788, 0x502, 3, 0x04030200, 0, 0);
    CHECK_EQ(get32t(msg), 0x11223344u);
    CHECK_EQ(get32t(msg + 4), 0x55667788u);
    nspr_build_invoke(0, 0, 0, 0, 0, 0, 0, 0, 0);

    uint8_t reply[20];
    memset(reply, 0, sizeof reply);
    put64t(reply, 0x1122334455667788ull);
    put32t(reply + 8, (uint32_t)-5);
    uint64_t rctx = 0;
    int32_t rval = 0;
    CHECK(nspr_parse_reply(reply, sizeof reply, &rctx, &rval) == 0);
    CHECK_EQ(rctx, 0x1122334455667788ull);
    CHECK_EQ(rval, -5);
    CHECK(nspr_parse_reply(reply, sizeof reply, 0, 0) == 0);
    CHECK(nspr_parse_reply(reply, 11, &rctx, &rval) < 0);
    CHECK(nspr_parse_reply(0, 12, &rctx, &rval) < 0);

    CHECK_EQ(nspr_metadata_size(1), 424);
    CHECK_EQ(nspr_metadata_size(2), 464);
    CHECK_EQ(nspr_metadata_size(8), 704);
    CHECK_EQ(nspr_metadata_size(0xffffffffu), 0xffffffffu);   /* saturated, not wrapped */
    uint8_t meta[1024];
    const NsprArg args[2] = {{0x1000, 0x100}, {0, 0}};
    uint32_t used = 0;
    CHECK(nspr_build_metadata(meta, sizeof meta, args, 2, 4, 0x40000000ull, &used) == 0);
    CHECK_EQ(used, 464);
    CHECK_EQ(meta[0], 0x00); CHECK_EQ(meta[1], 0x10); CHECK_EQ(meta[2], 0x00); CHECK_EQ(meta[3], 0x40);
    CHECK_EQ(meta[8], 0x00); CHECK_EQ(meta[9], 0x01);   /* length 0x100 */
    uint32_t at = 32;   /* list array: 2 entries of {num, pgidx} */
    CHECK_EQ(meta[at], 1); CHECK_EQ(meta[at + 4], 0);
    CHECK_EQ(meta[at + 8], 0); CHECK_EQ(meta[at + 12], 1);   /* num=0, pgidx=1 for the empty arg */
    uint32_t pages = 48;
    CHECK_EQ(meta[pages], 0x00); CHECK_EQ(meta[pages + 1], 0x10); CHECK_EQ(meta[pages + 2], 0x00);
    CHECK_EQ(meta[pages + 3], 0x40); CHECK_EQ(meta[pages + 4], 4);   /* bank 4 << 32 */
    CHECK_EQ(meta[pages + 8], 0x00); CHECK_EQ(meta[pages + 9], 0x10);   /* size 0x1000 */
    for (uint32_t i = 0; i < 128 + 256; ++i) CHECK_EQ(meta[pages + 32 + i], 0);
    /* multi-page */
    const NsprArg wide[1] = {{0x1800, 0x2000}};
    CHECK(nspr_build_metadata(meta, sizeof meta, wide, 1, 4, 0x40000000ull, &used) == 0);
    CHECK_EQ(used, 424);
    uint32_t p1 = 24;
    CHECK_EQ(meta[p1 + 0], 0x00); CHECK_EQ(meta[p1 + 1], 0x10); CHECK_EQ(meta[p1 + 2], 0x00); CHECK_EQ(meta[p1 + 3], 0x40);
    CHECK_EQ(meta[p1 + 4], 4);
    CHECK_EQ(meta[p1 + 8], 0x00); CHECK_EQ(meta[p1 + 9], 0x30);   /* 0x3000 bytes */
    CHECK(nspr_build_metadata(meta, 100, args, 2, 4, 0, &used) < 0);
    CHECK(nspr_build_metadata(meta, sizeof meta, args, 0, 4, 0, &used) < 0);
    CHECK(nspr_build_metadata(0, sizeof meta, args, 2, 4, 0, &used) < 0);
    CHECK(nspr_build_metadata(meta, sizeof meta, 0, 2, 4, 0, &used) < 0);

    CHECK(nspr_path_allowed("/odm/etc/sensors/config/nuwa.json"));
    CHECK(nspr_path_allowed("/vendor/etc/sensors/sns_reg_config"));
    CHECK(nspr_path_allowed("/vendor/etc/sensors"));
    CHECK(nspr_path_allowed("/mnt/vendor/persist/sensors/registry"));
    CHECK(nspr_path_allowed("/sys/devices/soc0/soc_id"));
    CHECK(nspr_path_allowed("/vendor/lib/rfsa/adsp/libsns.so"));
    CHECK(!nspr_path_allowed("/vendor/etc/sensors_evil/x"));
    CHECK(!nspr_path_allowed("/mnt/vendor/persist/sensors/../secret"));
    CHECK(!nspr_path_allowed("/system/vendor/etc/sensors/x"));
    CHECK(!nspr_path_allowed("/data/local/tmp/x"));
    CHECK(!nspr_path_allowed("vendor/etc/sensors/x"));
    CHECK(!nspr_path_allowed(0));
}

/* ============================== orientation tests ============================== */
static void test_orientation(void)
{
    int state = 0, candidate = 0;
    uint64_t since = 0;
    nuwa_sns_orient_init(&state, &candidate, &since);
    CHECK_EQ(state, NSO_UNKNOWN);
    int r = nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, -65536, 100);
    CHECK_EQ(r, -1);
    r = nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, -65536, 349);
    CHECK_EQ(r, -1);
    r = nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, -65536, 350);
    CHECK_EQ(r, NSO_FACE_UP);
    CHECK_EQ(state, NSO_FACE_UP);
    /* face down after hold */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, 65536, 400), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, 65536, 650), NSO_FACE_DOWN);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, 65536, 700), -1);   /* same state */
    /* portrait: y < 0 */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, -65536, 0, 800), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, -65536, 0, 1050), NSO_PORTRAIT);
    /* upside down */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 65536, 0, 1100), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 65536, 0, 1350), NSO_UPSIDE_DOWN);
    /* landscape: x < 0 left, x > 0 right */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, -65536, 0, 0, 1400), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, -65536, 0, 0, 1650), NSO_LANDSCAPE_LEFT);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 65536, 0, 0, 1700), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 65536, 0, 0, 1950), NSO_LANDSCAPE_RIGHT);
    /* shake/out of range keeps state */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 0, 0, 9 * 65536, 2000), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 40000, 0, 0, 2500), -1);   /* length is ~0.37 g: out of range */
    CHECK_EQ(state, NSO_LANDSCAPE_RIGHT);
    /* dead zone: diagonal 1:1 keeps state */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 46341, 46341, 0, 3000), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 46341, 46341, 0, 4000), -1);
    CHECK_EQ(state, NSO_LANDSCAPE_RIGHT);
    /* margin: 2:1 changes after hold */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 20000, 60000, 0, 5000), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 20000, 60000, 0, 5250), NSO_UPSIDE_DOWN);
    /* candidate change resets the timer */
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 60000, 20000, 0, 5500), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 60000, 20000, 0, 5700), -1);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 60000, 20000, 0, 5900), NSO_LANDSCAPE_RIGHT);
    CHECK_EQ(nuwa_sns_orient_update(&state, &candidate, &since, 60000, 20000, 0, 5950), -1);
}

/* ============================== core manager tests ============================== */
static void complete_lookup(Hub *h, const char *type, const NspSuid *suid)
{
    uint16_t txn = 0;
    DecodedRequest r;
    CHECK_EQ(hub_sent(h, &txn, &r), 0);
    CHECK_EQ(r.msg_id, NSP_MSG_SUID_REQ);
    CHECK(r.has_suid && nsp_suid_equal(&r.suid, &nsp_suid_lookup));
    uint8_t expect[96];
    const uint32_t n = nsp_build_suid_req(expect, sizeof expect, type, 1, 1);
    CHECK_EQ(r.payload_length, n);
    CHECK(memcmp(r.payload, expect, n) == 0);
    hub_reply(h, txn, 0, 0);
    hub_suid_event(h, type, suid);
}

static uint16_t expect_request(Hub *h, const NspSuid *suid, uint32_t msg_id)
{
    uint16_t txn = 0;
    DecodedRequest r;
    CHECK_EQ(hub_sent(h, &txn, &r), 0);
    CHECK_EQ(r.msg_id, msg_id);
    CHECK(r.has_suid);
    if (suid) CHECK(nsp_suid_equal(&r.suid, suid));
    return txn;
}

static void send_attrs(Hub *h, const NspSuid *suid, uint32_t txn, const char *name, int available, int stream_type,
                       const uint32_t *rates, unsigned rate_count)
{
    hub_reply(h, txn, 0, 0);
    uint8_t payload[256];
    const uint32_t n = build_attrs(payload, sizeof payload, name, "STMicro", available, stream_type, rates, rate_count);
    hub_send_event(h, suid, NSP_MSG_ATTR_EVENT, payload, n);
}

extern volatile int32_t native_qrtr_stats[16];
extern char native_qrtr_text[96];

static void reply_lookup(Hub *h, const char *type)
{
    uint16_t txn = 0;
    DecodedRequest r;
    CHECK_EQ(hub_sent(h, &txn, &r), 0);
    CHECK_EQ(r.msg_id, NSP_MSG_SUID_REQ);
    CHECK(r.has_suid && nsp_suid_equal(&r.suid, &nsp_suid_lookup));
    uint8_t expect[96];
    const uint32_t n = nsp_build_suid_req(expect, sizeof expect, type, 1, 1);
    CHECK_EQ(r.payload_length, n);
    CHECK(memcmp(r.payload, expect, n) == 0);
    hub_reply(h, txn, 0, 0);
}

static void accel_only(NuwaSnsConfig *cfg)
{
    nuwa_sns_config_defaults(cfg);
    cfg->mode = NSC_MODE_STREAM;
    cfg->motion_hz = 25;
    cfg->log = 0;
    cfg->hid_mask = NSH_BIT_ACCEL;
    cfg->type[NSK_GYRO][0] = 0;
    cfg->type[NSK_LIGHT][0] = 0;
    cfg->type[NSK_PROX][0] = 0;
}

static void send_attr_event(Hub *h, const NspSuid *suid, const char *name, int available, int stream_type,
                            const uint32_t *rates, unsigned rate_count)
{
    uint8_t payload[256];
    const uint32_t n = build_attrs(payload, sizeof payload, name, "STMicro", available, stream_type, rates, rate_count);
    hub_send_event(h, suid, NSP_MSG_ATTR_EVENT, payload, n);
}

static void test_core_basic(void)
{
    NuwaSnsConfig cfg;
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.motion_hz = 25;
    cfg.orient = 1;
    cfg.log = 0;
    cfg.hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO | NSH_BIT_LIGHT | NSH_BIT_PROX;
    Hub h;
    hub_init(&h, &cfg);
    CHECK_EQ(h.core.up, 0);
    CHECK_EQ(nuwa_sns_core_idle_ms(&h.core), 60000);
    const uint8_t junk[] = {1, 2, 3};
    nuwa_sns_core_receive(&h.core, junk, sizeof junk);
    CHECK_EQ(h.core.stale, 1);
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, 0);

    const NspSuid sa = {0x1111111111111111ull, 0xaaaaaaaaaaaaaaaaull};
    const NspSuid sg = {0x2222222222222222ull, 0xbbbbbbbbbbbbbbbbull};
    const NspSuid sl = {0x3333333333333333ull, 0xccccccccccccccccull};
    const NspSuid sp = {0x4444444444444444ull, 0xddddddddddddddddull};
    nuwa_sns_core_server(&h.core, 1, 7, 0x200, 0x4a, 1);
    CHECK_EQ(h.core.up, 1);
    CHECK_EQ(h.core.node, 7);
    CHECK_EQ(h.core.port, 0x200);

    /* one lookup at a time: each response starts the next lookup; SUID events arrive while it is in flight */
    reply_lookup(&h, "accel");              /* tx1 -> tx2 gyro lookup */
    hub_suid_event(&h, "accel", &sa);       /* found accel, pending gyro lookup */
    CHECK(h.found[NSK_ACCEL]);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].found, 1);
    reply_lookup(&h, "gyro");               /* tx2 -> tx3 ambient_light lookup */
    hub_suid_event(&h, "gyro", &sg);
    CHECK(h.found[NSK_GYRO]);
    reply_lookup(&h, "ambient_light");      /* tx3 -> tx4 proximity lookup */
    hub_suid_event(&h, "ambient_light", &sl);
    CHECK(h.found[NSK_LIGHT]);
    reply_lookup(&h, "proximity");          /* tx4 -> all lookups answered; step sends accel ATTR_REQ */
    hub_suid_event(&h, "proximity", &sp);   /* found prox, pending accel ATTR_REQ */
    CHECK(h.found[NSK_PROX]);

    /* attribute requests run one at a time; replies and events interleave with the streams the manager starts */
    uint16_t txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    DecodedRequest r;
    uint16_t dummy_txn = 0;
    CHECK_EQ(hub_sent(&h, &dummy_txn, &r), 0);
    CHECK_EQ(r.payload_length, 0);
    hub_reply(&h, txn, 0, 0);               /* accel attr asked; step sends gyro ATTR_REQ */
    const uint32_t accel_rates[] = {fb(12.5f), fb(25.0f), fb(50.0f), fb(100.0f)};
    send_attr_event(&h, &sa, "lsm6dso_accel", 1, NSP_STREAM_STREAMING, accel_rates, 4);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].attr_state, 2);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].attrs.rate_count, 4);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].attrs.available, 1);
    CHECK(strcmp(h.core.sensor[NSK_ACCEL].attrs.name, "lsm6dso_accel") == 0);

    uint16_t gattr = expect_request(&h, &sg, NSP_MSG_ATTR_REQ);
    hub_reply(&h, gattr, 0, 0);             /* gyro attr asked; step sends accel SENSOR_CONFIG */
    const uint32_t gyro_rates[] = {fb(25.0f), fb(50.0f)};
    send_attr_event(&h, &sg, "lsm6dso_gyro", 1, NSP_STREAM_STREAMING, gyro_rates, 2);

    uint16_t cfg_txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    CHECK_EQ(hub_sent(&h, &dummy_txn, &r), 0);
    CHECK_EQ(r.payload_length, 5);
    CHECK_EQ(r.payload[0], 0x0d);
    CHECK_EQ(get32t(r.payload + 1), fb(25.0f));
    hub_reply(&h, cfg_txn, 0, 0);           /* accel streaming; step sends gyro SENSOR_CONFIG */
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_STREAMING);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active_rate, fb(25.0f));

    uint16_t gcfg = expect_request(&h, &sg, NSP_MSG_SENSOR_CONFIG);
    hub_reply(&h, gcfg, 0, 0);              /* gyro streaming; step sends light ATTR_REQ */
    CHECK_EQ(h.core.sensor[NSK_GYRO].active, NSC_STREAMING);
    CHECK_EQ(h.core.sensor[NSK_GYRO].active_rate, fb(25.0f));

    uint16_t latt = expect_request(&h, &sl, NSP_MSG_ATTR_REQ);
    hub_reply(&h, latt, 0, 0);              /* light attr asked; step sends prox ATTR_REQ */
    const uint32_t light_rates[] = {fb(5.0f), fb(10.0f)};
    send_attr_event(&h, &sl, "tcs3720_als", 1, NSP_STREAM_ON_CHANGE, light_rates, 2);

    uint16_t patt = expect_request(&h, &sp, NSP_MSG_ATTR_REQ);
    hub_reply(&h, patt, 0, 0);              /* prox attr asked; step sends light ON_CHANGE_CONFIG */
    send_attr_event(&h, &sp, "tcs3720_prox", 1, NSP_STREAM_ON_CHANGE, 0, 0);

    uint16_t lcfg = expect_request(&h, &sl, NSP_MSG_ON_CHANGE_CONFIG);
    hub_reply(&h, lcfg, 0, 0);              /* prox has no demand: nothing more is sent */
    CHECK_EQ(h.core.sensor[NSK_LIGHT].active, NSC_ON_CHANGE);
    CHECK_EQ(h.core.sensor[NSK_PROX].active, NSC_OFF);
    const int before_demand = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, before_demand);

    /* accelerometer sample: rest face up gives -1 g on z in iOS units; orientation waits 250 ms */
    h.now += 1000;
    const uint32_t asample[] = {fb(0.0f), fb(0.0f), fb(9.80665f)};
    hub_sensor_event(&h, &sa, asample, 3, 3, 0);
    CHECK_EQ(h.sample_count, 1);
    if (h.sample_count >= 1) {
        const NuwaSnsSample *s = &h.samples[0];
        CHECK_EQ(s->kind, NSK_ACCEL);
        CHECK_EQ(s->status, 3);
        CHECK_EQ(s->timestamp, 12345);
        CHECK(s->value[2] <= -65532 && s->value[2] >= -65540);
        CHECK(s->milli[2] >= 9806 && s->milli[2] <= 9808);
    }
    CHECK_EQ(h.orientation_count, 0);
    h.now += 250;
    hub_sensor_event(&h, &sa, asample, 3, 3, 1);   /* packed floats */
    CHECK_EQ(h.sample_count, 2);
    CHECK_EQ(h.orientation_count, 1);
    if (h.orientation_count >= 1) CHECK_EQ(h.orientations[0], NSO_FACE_UP);

    /* gyro sample in 16.16 rad/s */
    const uint32_t gsample[] = {fb(1.0f), fb(-0.5f), fb(0.25f)};
    hub_sensor_event(&h, &sg, gsample, 3, 2, 0);
    CHECK_EQ(h.sample_count, 3);
    if (h.sample_count >= 3) {
        const NuwaSnsSample *s = &h.samples[2];
        CHECK_EQ(s->kind, NSK_GYRO);
        CHECK_EQ(s->value[0], 65536);
        CHECK_EQ(s->value[1], -32768);
        CHECK_EQ(s->value[2], 16384);
    }

    /* light sample: lux (rounded) and raw count */
    const uint32_t lsample[] = {fb(123.5f), fb(42.0f)};
    hub_sensor_event(&h, &sl, lsample, 2, 0, 0);
    CHECK_EQ(h.sample_count, 4);
    if (h.sample_count >= 4) {
        const NuwaSnsSample *s = &h.samples[3];
        CHECK_EQ(s->kind, NSK_LIGHT);
        CHECK_EQ(s->value[0], 124);
        CHECK_EQ(s->value[1], 42);
    }

    /* proximity: demand brings the stream up, event reports near/raw, repeating the demand replays the state */
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    uint16_t pcfg = expect_request(&h, &sp, NSP_MSG_ON_CHANGE_CONFIG);
    hub_reply(&h, pcfg, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_PROX].active, NSC_ON_CHANGE);
    uint8_t ppayload[32];
    const uint32_t pn = build_prox_payload(ppayload, sizeof ppayload, NSP_PROXIMITY_NEAR, 500, 1);
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, ppayload, pn);
    CHECK_EQ(h.sample_count, 5);
    if (h.sample_count >= 5) {
        const NuwaSnsSample *s = &h.samples[4];
        CHECK_EQ(s->kind, NSK_PROX);
        CHECK_EQ(s->value[0], 1);
        CHECK_EQ(s->value[1], 500);
        CHECK_EQ(s->milli[0], 1000);
        CHECK_EQ(s->status, 1);
    }
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    CHECK_EQ(h.sample_count, 6);
    if (h.sample_count >= 6) CHECK_EQ(h.samples[5].value[0], 1);
    nuwa_sns_core_demand(&h.core, NSK_PROX, 0);
    uint16_t pdisable = expect_request(&h, &sp, NSP_MSG_DISABLE_REQ);
    hub_reply(&h, pdisable, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_PROX].active, NSC_OFF);

    /* a report for an unknown SUID is not delivered */
    const NspSuid unknown = {0, 0};
    hub_sensor_event(&h, &unknown, asample, 3, 0, 0);
    CHECK(h.core.unexpected > 0);
    CHECK_EQ(h.sample_count, 6);

    /* service restart: everything discovered is dropped, demand survives */
    const uint32_t transitions = h.core.transitions;
    nuwa_sns_core_server(&h.core, 1, 8, 0x300, 0x4b, 2);
    CHECK_EQ(h.core.transitions, transitions + 2);
    CHECK_EQ(h.core.node, 8);
    CHECK_EQ(h.core.port, 0x300);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].found, 0);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_OFF);
    uint16_t rst = expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    (void)rst;
    nuwa_sns_core_server(&h.core, 0, 8, 0x300, 0x4b, 3);
    CHECK_EQ(h.core.up, 0);
    const uint32_t stale = h.core.stale;
    nuwa_sns_core_receive(&h.core, junk, sizeof junk);
    CHECK_EQ(h.core.stale, stale + 1);
    const int tx_before = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, tx_before);
    nuwa_sns_core_server(&h.core, 1, 9, 0x400, 0x4c, 4);
    CHECK_EQ(h.core.up, 1);
    CHECK_EQ(h.core.node, 9);
    CHECK_EQ(h.core.generation, 4);
    nuwa_sns_core_server(&h.core, 1, 9, 0x400, 0x4c, 4);   /* same endpoint: no restart */
    CHECK_EQ(h.core.transitions, transitions + 4);
}

/* Apply the portable HID dispatch and copyEvent policy to the actual hub callback, not the wire enum. */
static void check_proximity_hid(const Hub *h, int callbacks, unsigned events, uint16_t mask, int32_t raw, int status)
{
    CHECK_EQ(h->core.sensor[NSK_PROX].events, events);
    CHECK_EQ(h->core.samples[NSK_PROX], events);
    CHECK_EQ(h->sample_count, callbacks);
    if (h->sample_count != callbacks || !callbacks) return;
    const NuwaSnsSample *s = &h->samples[callbacks - 1];
    CHECK_EQ(s->kind, NSK_PROX);
    CHECK_EQ(s->value[0], mask != 0);
    CHECK_EQ(s->value[1], raw);
    CHECK_EQ(s->status, status);
    const uint16_t cached_mask = nsh_prox_mask(s->value[0]);
    const uint32_t cached_level = nsh_prox_level(s->value[1]);
    CHECK_EQ(cached_mask, mask);
    CHECK_EQ(cached_level, raw);
    uint16_t replay_mask = 0xffff;
    uint32_t replay_level = 0xffffffffu;
    CHECK(nsh_event_replay(NSH_KIND_PROX, NSH_EVENT_PROXIMITY, cached_mask, (int32_t)cached_level,
                           &replay_level, &replay_mask));
    CHECK_EQ(replay_mask, mask);
    CHECK_EQ(replay_level, raw);
}

static void test_core_proximity_hid(void)
{
    NuwaSnsConfig cfg;
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.hid_mask = NSH_BIT_PROX;
    for (unsigned k = 0; k < NSK_COUNT; ++k) if (k != NSK_PROX) cfg.type[k][0] = 0;
    Hub h;
    hub_init(&h, &cfg);
    const NspSuid sp = {0x4444, 0xdddd};
    nuwa_sns_core_server(&h.core, 1, 7, 0x200, 0x4a, 1);
    complete_lookup(&h, "proximity", &sp);
    send_attrs(&h, &sp, expect_request(&h, &sp, NSP_MSG_ATTR_REQ), "prox", 1, NSP_STREAM_ON_CHANGE, 0, 0);
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    hub_reply(&h, expect_request(&h, &sp, NSP_MSG_ON_CHANGE_CONFIG), 0, 0);
    const NuwaSnsSensor *prox = &h.core.sensor[NSK_PROX];
    CHECK_EQ(prox->active, NSC_ON_CHANGE);
    const int configured = h.tx_count;

    /* A missing type cannot seed the cache with a synthetic far sample. */
    const uint8_t missing_type[] = {0x10, 0x05};
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, missing_type, sizeof missing_type);
    CHECK_EQ(prox->bad, 1);
    CHECK_EQ(h.core.malformed, 1);
    /* Unknown nonnegative values are not valid FAR/NEAR states; they must not look like FAR at HID. */
    const uint8_t unknown_type[] = {0x08, 0x02, 0x10, 0x05};
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, unknown_type, sizeof unknown_type);
    CHECK_EQ(prox->bad, 2);
    CHECK_EQ(h.core.malformed, 2);
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    CHECK_EQ(h.sample_count, 0);
    CHECK_EQ(prox->events, 0);

    uint8_t payload[32];
    uint32_t n = build_prox_payload(payload, sizeof payload, NSP_PROXIMITY_NEAR, 500, 2);
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, payload, n);
    check_proximity_hid(&h, 1, 1, NSH_PROXIMITY_NEAR, 500, 2);
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, payload, n);
    check_proximity_hid(&h, 2, 2, NSH_PROXIMITY_NEAR, 500, 2);

    /* A valid far tag followed by a truncated ADC must not replace the cached near sample. */
    const uint8_t truncated[] = {0x08, NSP_PROXIMITY_FAR, 0x10, 0x80};
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_RECURRENT, truncated, sizeof truncated);
    CHECK_EQ(prox->bad, 3);
    CHECK_EQ(h.core.malformed, 3);
    CHECK_EQ(h.sample_count, 2);
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    check_proximity_hid(&h, 3, 2, NSH_PROXIMITY_NEAR, 500, 2);

    /* Far clears the mask even with a nonzero level. Recurrent updates count; demand replay does not. */
    n = build_prox_payload(payload, sizeof payload, NSP_PROXIMITY_FAR, 17, -1);
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_EVENT, payload, n);
    check_proximity_hid(&h, 4, 3, 0, 17, -1);
    n = build_prox_payload(payload, sizeof payload, NSP_PROXIMITY_FAR, 23, 3);
    hub_send_event(&h, &sp, NSP_MSG_PROXIMITY_RECURRENT, payload, n);
    check_proximity_hid(&h, 5, 4, 0, 23, 3);
    nuwa_sns_core_demand(&h.core, NSK_PROX, 1);
    check_proximity_hid(&h, 6, 4, 0, 23, 3);
    CHECK_EQ(h.tx_count, configured);
}

static void test_core_modes_and_demands(void)
{
    /* mode 1: services only, no DSP traffic */
    NuwaSnsConfig cfg;
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_SERVICES;
    cfg.motion_hz = 25;
    cfg.log = 0;
    Hub h;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    CHECK_EQ(h.tx_count, 0);
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, 0);

    /* mode 2: lookup + attributes, never a stream request */
    accel_only(&cfg);
    cfg.mode = NSC_MODE_LOOKUP;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    const NspSuid sa = {1, 2};
    complete_lookup(&h, "accel", &sa);
    uint16_t txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    const uint32_t rates[] = {fb(25.0f)};
    send_attrs(&h, &sa, txn, "accel", 1, NSP_STREAM_STREAMING, rates, 1);
    const int sent = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    nuwa_sns_core_demand(&h.core, NSK_ACCEL, 40000);
    CHECK_EQ(h.tx_count, sent);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_OFF);

    /* mode 3 with no fixed motion_hz: demand drives the rate; axis map applies */
    accel_only(&cfg);
    cfg.motion_hz = 0;
    NspAxes accel, gyro, mag;
    nsp_axes_identity(&accel); nsp_axes_identity(&gyro); nsp_axes_identity(&mag);
    CHECK_EQ(nsp_axes_parse("a-y+x+z", &accel, &gyro, &mag), 0);
    cfg.axes[NSK_ACCEL] = accel;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    complete_lookup(&h, "accel", &sa);
    txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    const uint32_t rates2[] = {fb(25.0f), fb(50.0f)};
    send_attrs(&h, &sa, txn, "accel", 1, NSP_STREAM_STREAMING, rates2, 2);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_OFF);
    const int sent_before_demand = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, sent_before_demand);
    nuwa_sns_core_demand(&h.core, NSK_ACCEL, 40000);
    txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    hub_reply(&h, txn, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active_rate, fb(25.0f));
    const uint32_t values[] = {fb(9.80665f), fb(0.0f), fb(9.80665f)};
    hub_sensor_event(&h, &sa, values, 3, 0, 0);
    CHECK_EQ(h.sample_count, 1);
    if (h.sample_count >= 1) {
        /* a-y+x+z maps gravity on x to -g on y, z stays -g */
        CHECK_EQ(h.samples[0].value[0], 0);
        CHECK(h.samples[0].value[1] <= -65532 && h.samples[0].value[1] >= -65540);
        CHECK(h.samples[0].value[2] <= -65532 && h.samples[0].value[2] >= -65540);
    }
    nuwa_sns_core_demand(&h.core, NSK_ACCEL, 20000);
    txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    hub_reply(&h, txn, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active_rate, fb(50.0f));
    nuwa_sns_core_demand(&h.core, NSK_ACCEL, 0);
    txn = expect_request(&h, &sa, NSP_MSG_DISABLE_REQ);
    hub_reply(&h, txn, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_OFF);
}

static void test_core_magnetometer(void)
{
    NuwaSnsConfig cfg;
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.motion_hz = 25;
    cfg.log = 0;
    cfg.hid_mask = NSH_BIT_MAG;
    cfg.type[NSK_ACCEL][0] = 0;
    cfg.type[NSK_GYRO][0] = 0;
    strcpy(cfg.type[NSK_MAG], "mag");
    cfg.type[NSK_LIGHT][0] = 0;
    cfg.type[NSK_PROX][0] = 0;
    Hub h;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    const NspSuid sm = {0x5555555555555555ull, 0xeeeeeeeeeeeeeeeeull};
    reply_lookup(&h, "mag");
    hub_suid_event(&h, "mag", &sm);
    CHECK(h.found[NSK_MAG]);
    uint16_t txn = expect_request(&h, &sm, NSP_MSG_ATTR_REQ);
    hub_reply(&h, txn, 0, 0);
    const uint32_t rates[] = {fb(25.0f)};
    send_attr_event(&h, &sm, "ak0991x_mag", 1, NSP_STREAM_STREAMING, rates, 1);
    txn = expect_request(&h, &sm, NSP_MSG_SENSOR_CONFIG);
    hub_reply(&h, txn, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_MAG].active, NSC_STREAMING);
    CHECK_EQ(h.core.sensor[NSK_MAG].active_rate, fb(25.0f));
    const uint32_t values[] = {fb(50.0f), fb(-25.0f), fb(0.0f)};
    hub_sensor_event(&h, &sm, values, 3, 0, 0);
    CHECK_EQ(h.sample_count, 1);
    if (h.sample_count >= 1) {
        CHECK_EQ(h.samples[0].kind, NSK_MAG);
        CHECK_EQ(h.samples[0].value[0], 50 * 65536);
        CHECK_EQ(h.samples[0].value[1], -25 * 65536);
        CHECK_EQ(h.samples[0].value[2], 0);
        CHECK_EQ(h.samples[0].milli[0], 50000);
    }
}

static void test_core_errors(void)
{
    NuwaSnsConfig cfg;
    Hub h;
    const NspSuid sa = {0x123456789abcdef0ull, 0x0fedcba987654321ull};

    /* refused send, unanswered lookup timeout, refused response with backoff */
    accel_only(&cfg);
    hub_init(&h, &cfg);
    h.send_rc = 1;
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    CHECK(h.core.refused > 0);
    CHECK_EQ(h.tx_count, 0);
    h.now += 200;
    h.send_rc = 0;
    nuwa_sns_core_tick(&h.core);
    uint16_t txn = expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    h.now += 1999;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.core.timeouts, 0);
    h.now += 1;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.core.timeouts, 1);
    CHECK_EQ(h.core.lookup_tries[NSK_ACCEL], 1);
    const int after_timeout = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, after_timeout);   /* 1 s backoff */
    h.now += 1000;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, after_timeout + 1);
    txn = expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    hub_reply(&h, txn, 1, 0);
    CHECK(h.core.refused > 0);
    CHECK_EQ(h.core.lookup_tries[NSK_ACCEL], 2);
    nuwa_sns_core_tick(&h.core);
    h.now += 2000;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, after_timeout + 2);
    txn = expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    hub_reply(&h, txn, 0, 0);

    /* duplicate SUID lookup keeps the first SUID */
    hub_suid_event(&h, "accel", &sa);
    const NspSuid other = {0x9, 0xa};
    hub_suid_event(&h, "accel", &other);
    CHECK(h.core.sensor[NSK_ACCEL].found);
    CHECK(nsp_suid_equal(&h.core.sensor[NSK_ACCEL].suid, &sa));

    /* malformed attribute event falls back to defaults and streams */
    txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    hub_reply(&h, txn, 0, 0);
    const uint8_t bad_attr[] = {0x0a, 0x02, 0x08, 0x80};
    hub_send_event(&h, &sa, NSP_MSG_ATTR_EVENT, bad_attr, sizeof bad_attr);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].attr_state, 3);
    CHECK(h.core.malformed > 0);
    txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);

    /* stream request refused every time: gives up after 8 tries */
    for (unsigned i = 0; i < 8; ++i) {
        hub_reply(&h, txn, 1, 0);
        h.now += 70000;
        nuwa_sns_core_tick(&h.core);
        if (!h.core.sensor[NSK_ACCEL].failed) txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    }
    CHECK(h.core.sensor[NSK_ACCEL].failed);
    const int failed_at = h.tx_count;
    h.now += 70000;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, failed_at);

    /* an unavailable sensor is dropped */
    accel_only(&cfg);
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    complete_lookup(&h, "accel", &sa);
    txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    send_attrs(&h, &sa, txn, "accel", 0, NSP_STREAM_STREAMING, 0, 0);
    CHECK(h.core.sensor[NSK_ACCEL].failed);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_OFF);
    const int unavailable_at = h.tx_count;
    nuwa_sns_core_tick(&h.core);
    CHECK_EQ(h.tx_count, unavailable_at);

    /* attribute request unanswered 3 times, then defaults; logs captured */
    accel_only(&cfg);
    cfg.log = 1;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    txn = expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    CHECK(h.line_count >= 1);
    hub_reply(&h, txn, 0, 0);
    hub_suid_event(&h, "accel", &sa);
    for (unsigned i = 0; i < 3; ++i) {
        txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
        hub_reply(&h, txn, 0, 0);
        h.now += 5000;
        nuwa_sns_core_tick(&h.core);
        if (i < 2) {
            h.now += 1000u * (1u << i);   /* 1 s, then 2 s retry backoff */
            nuwa_sns_core_tick(&h.core);
        }
    }
    CHECK_EQ(h.core.sensor[NSK_ACCEL].attr_state, 3);
    const uint8_t err_payload[] = {0x08, 0x07};
    hub_send_event(&h, &sa, NSP_MSG_ERROR_EVENT, err_payload, sizeof err_payload);
    CHECK(h.core.sensor[NSK_ACCEL].errors > 0);
    hub_suid_event(&h, "bogus", &sa);
    CHECK(h.core.unexpected > 0);
    CHECK(h.line_count > 0 && strncmp(h.lines[0], "[sensors]", 9) == 0);
    CHECK(nuwa_sns_core_idle_ms(&h.core) <= 200);
    CHECK_EQ(nuwa_sns_core_idle_ms(0), 60000);
    CHECK(strcmp(nuwa_sns_kind_name(NSK_ACCEL), "accel") == 0);
    CHECK(strcmp(nuwa_sns_kind_name(99), "?") == 0);
}

static void test_report_without_suid(void)
{
    NuwaSnsConfig cfg;
    accel_only(&cfg);
    Hub h;
    const NspSuid sa = {0x123456789abcdef0ull, 0x0fedcba987654321ull};
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    complete_lookup(&h, "accel", &sa);
    uint16_t txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    send_attrs(&h, &sa, txn, "accel", 1, NSP_STREAM_STREAMING, 0, 0);
    txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    hub_reply(&h, txn, 0, 0);
    CHECK_EQ(h.core.sensor[NSK_ACCEL].active, NSC_STREAMING);

    const uint32_t values[] = {fb(0.0f), fb(0.0f), fb(9.80665f)};
    uint8_t payload[128];
    const uint32_t pn = build_sensor_payload(payload, sizeof payload, values, 3, 0, 0);
    TestEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.msg = NSP_MSG_SENSOR_EVENT;
    ev.timestamp = 23456;
    for (uint32_t i = 0; i < pn; ++i) ev.payload[i] = payload[i];
    ev.length = pn;
    hub_report(&h, 0, &ev, 1);
    CHECK_EQ(h.sample_count, 0);
    CHECK_EQ(h.core.unexpected, 1);
    /* a named report still delivers normally */
    hub_sensor_event(&h, &sa, values, 3, 0, 0);
    CHECK_EQ(h.sample_count, 1);
}

static void test_lookup_per_kind(void)
{
    NuwaSnsConfig cfg;
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_LOOKUP;
    cfg.motion_hz = 25;
    cfg.log = 0;
    cfg.hid_mask = NSH_BIT_ACCEL;
    cfg.type[NSK_LIGHT][0] = 0;
    cfg.type[NSK_PROX][0] = 0;
    Hub h;
    hub_init(&h, &cfg);
    const NspSuid sa = {0x1234, 0x5678};
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 0x11, 1);
    expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    h.now += 2000;
    nuwa_sns_core_tick(&h.core);              /* accel lookup timeout */
    CHECK_EQ(h.core.lookup_tries[NSK_ACCEL], 1);
    CHECK_EQ(h.core.lookup_tries[NSK_GYRO], 0);
    hub_suid_event(&h, "accel", &sa);        /* accel found before retry; next lookup is gyro */
    CHECK(h.core.sensor[NSK_ACCEL].found);
    const uint16_t atxn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    hub_reply(&h, atxn, 0, 0);
    h.now += 1000;
    nuwa_sns_core_tick(&h.core);
    expect_request(&h, &nsp_suid_lookup, NSP_MSG_SUID_REQ);
    h.now += 2000;
    nuwa_sns_core_tick(&h.core);              /* gyro lookup timeout */
    CHECK_EQ(h.core.lookup_tries[NSK_GYRO], 1);   /* not 2 from accel's earlier failure */
    CHECK_EQ(h.core.lookup_tries[NSK_ACCEL], 1);
}

/* ============================== QRTR / ShengQrtr sensor client ============================== */
struct ShengAdspChannel {int unused;};
static struct ShengAdspChannel gFakeChannel;
static ShengAdspClient gFakeClient;
static int gFakeClientSet;
static uint8_t gFakeTx[32][512];
static uint32_t gFakeTxLength[32];
static int gFakeTxCount;
static int gFakeRefuse;

ShengAdspChannel *sheng_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                     const ShengAdspClient *client, void *context)
{
    (void)intent_size; (void)intent_count; (void)initiator; (void)context;
    if (!name || strcmp(name, "IPCRTR") != 0 || !client) return 0;
    gFakeClient = *client;
    gFakeClientSet = 1;
    return &gFakeChannel;
}

int sheng_adsp_send(ShengAdspChannel *channel, const void *data, uint32_t length)
{
    (void)channel;
    if (gFakeRefuse || !data || length > 512) return -1;
    if (gFakeTxCount < 32) {
        for (uint32_t i = 0; i < length; ++i) gFakeTx[gFakeTxCount][i] = ((const uint8_t *)data)[i];
        gFakeTxLength[gFakeTxCount] = length;
        gFakeTxCount++;
    }
    return 0;
}

static uint32_t qrtr_ctrl(uint8_t *out, uint32_t type, uint32_t src_node, uint32_t dst_node, const uint32_t words[4])
{
    put32t(out, 1);
    put32t(out + 4, type);
    put32t(out + 8, src_node);
    put32t(out + 12, 0xfffffffeu);
    put32t(out + 16, 0);
    put32t(out + 20, 20);
    put32t(out + 24, dst_node);
    put32t(out + 28, 0xfffffffeu);
    put32t(out + 32, type);
    for (unsigned i = 0; i < 4; ++i) put32t(out + 36 + 4 * i, words ? words[i] : 0);
    return 52;
}

static uint32_t qrtr_data(uint8_t *out, uint32_t src_node, uint32_t src_port, uint32_t dst_node, uint32_t dst_port,
                          const uint8_t *data, uint32_t length)
{
    const uint32_t padded = (length + 3u) & ~3u;
    put32t(out, 1);
    put32t(out + 4, 1);
    put32t(out + 8, src_node);
    put32t(out + 12, src_port);
    put32t(out + 16, 0);
    put32t(out + 20, length);
    put32t(out + 24, dst_node);
    put32t(out + 28, dst_port);
    for (uint32_t i = 0; i < padded; ++i) out[32 + i] = i < length ? data[i] : 0;
    return 32 + padded;
}

static int gSvcUp, gSvcCalls, gSvcDowns;
static uint32_t gSvcNode, gSvcPort, gSvcInstance, gSvcGeneration;
static uint8_t gRxData[64];
static uint32_t gRxLength;
static int gRxCalls;

static void test_service(void *context, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation)
{
    (void)context;
    gSvcCalls++;
    if (up) gSvcUp = 1; else {gSvcUp = 0; gSvcDowns++;}
    gSvcNode = node; gSvcPort = port; gSvcInstance = instance; gSvcGeneration = generation;
}

static void test_receive(void *context, const uint8_t *data, uint32_t length)
{
    (void)context;
    gRxCalls++;
    gRxLength = length < sizeof gRxData ? length : (uint32_t)sizeof gRxData;
    for (uint32_t i = 0; i < gRxLength; ++i) gRxData[i] = data[i];
}

static unsigned gRxConn;
static int gRxConnCalls;
static void test_receive_conn(void *context, unsigned conn, const uint8_t *data, uint32_t length)
{
    (void)context;
    gRxConnCalls++;
    gRxConn = conn;
    gRxLength = length < sizeof gRxData ? length : (uint32_t)sizeof gRxData;
    for (uint32_t i = 0; i < gRxLength; ++i) gRxData[i] = data[i];
}

static void feed_qrtr(const uint8_t *packet, uint32_t length)
{
    CHECK(gFakeClientSet);
    gFakeClient.receive(0, packet, length);
}

static void qrtr_dummy_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from,
                               const uint8_t *data, uint32_t length)
{
    (void)context; (void)q; (void)port; (void)node; (void)from; (void)data; (void)length;
}

static void test_qrtr_client_ports(void)
{
    QcomQrtr q;
    qcom_qrtr_init(&q, 1, 0, 0);
    CHECK(qcom_qrtr_add_client(&q, 0, qrtr_dummy_receive, 0) < 0);
    CHECK(qcom_qrtr_add_client(&q, QCOM_QRTR_PORT_CTRL, qrtr_dummy_receive, 0) < 0);
    CHECK(qcom_qrtr_add_client(0, 2, qrtr_dummy_receive, 0) < 0);
    CHECK(qcom_qrtr_add_client(&q, 2, 0, 0) < 0);
    CHECK_EQ(qcom_qrtr_add_client(&q, 2, qrtr_dummy_receive, 0), 0);
    CHECK(qcom_qrtr_add_client(&q, 2, qrtr_dummy_receive, 0) < 0);
    CHECK_EQ(q.local_count, 1);
    CHECK_EQ(q.local[0].port, 2);
    CHECK_EQ(q.local[0].service, 0);
    CHECK_EQ(q.local[0].instance, 0);
}

static void test_qrtr_sensor(void)
{
    uint8_t pkt[1024];
    uint32_t words[4];
    uint32_t length;
    uint32_t node = 0, port = 0, instance = 0, generation = 0;

    sheng_qrtr_start();
    CHECK(gFakeClientSet);
    CHECK_EQ(native_qrtr_stats[0], 1);
    CHECK_EQ(sheng_qrtr_sensor_status(&node, &port, &instance, &generation), 0);

    /* link up: our HELLO goes to the broadcast node:control */
    gFakeClient.state(0, 1);
    CHECK_EQ(gFakeTxCount, 1);
    CHECK_EQ(native_qrtr_stats[0], 2);
    const uint8_t *hello = gFakeTx[0];
    CHECK_EQ(get32t(hello), 1);
    CHECK_EQ(get32t(hello + 4), 2);
    CHECK_EQ(get32t(hello + 8), 1);
    CHECK_EQ(get32t(hello + 12), 0xfffffffeu);
    CHECK_EQ(get32t(hello + 24), 0xffffffffu);
    CHECK_EQ(get32t(hello + 28), 0xfffffffeu);

    /* remote HELLO: only the locator is announced (the sensor port is a client, not a service) */
    const uint32_t none[4] = {0, 0, 0, 0};
    length = qrtr_ctrl(pkt, 2, 9, 1, none);
    feed_qrtr(pkt, length);
    CHECK_EQ(gFakeTxCount, 2);
    CHECK_EQ(native_qrtr_stats[0], 3);
    const uint8_t *announce = gFakeTx[1];
    CHECK_EQ(get32t(announce + 4), 4);
    CHECK_EQ(get32t(announce + 8), 1);
    CHECK_EQ(get32t(announce + 24), 9);
    CHECK_EQ(get32t(announce + 28), 0xfffffffeu);
    CHECK_EQ(get32t(announce + 32), 4);
    CHECK_EQ(get32t(announce + 36), 0x40);   /* QCOM_SERVLOC_SERVICE */
    CHECK_EQ(get32t(announce + 40), 0x101);
    CHECK_EQ(get32t(announce + 44), 1);
    CHECK_EQ(get32t(announce + 48), 1);

    static const ShengQrtrSensor ops = {test_service, test_receive, 0, 0};
    sheng_qrtr_sensor_bind(&ops);
    CHECK_EQ(gSvcCalls, 0);
    CHECK_EQ(sheng_qrtr_sensor_send((const uint8_t *)"abc", 3), -1);

    /* the DSP announces service 0x190 */
    words[0] = SHENG_QRTR_SENSOR_SERVICE; words[1] = 0x4a; words[2] = 9; words[3] = 0x1234;
    length = qrtr_ctrl(pkt, 4, 9, 1, words);
    feed_qrtr(pkt, length);
    CHECK_EQ(gSvcCalls, 1);
    CHECK_EQ(gSvcUp, 1);
    CHECK_EQ(gSvcNode, 9);
    CHECK_EQ(gSvcPort, 0x1234);
    CHECK_EQ(gSvcInstance, 0x4a);
    CHECK_EQ(sheng_qrtr_sensor_status(&node, &port, &instance, &generation), 1);
    CHECK_EQ(node, 9); CHECK_EQ(port, 0x1234); CHECK_EQ(instance, 0x4a);

    /* client request leaves from local port 2 to the service */
    const uint8_t request[] = {0x00, 0x01, 0x02, 0x03, 0x04};
    const int before = gFakeTxCount;
    const int32_t tx_before = native_qrtr_stats[4];
    CHECK_EQ(sheng_qrtr_sensor_send(request, sizeof request), 0);
    CHECK_EQ(native_qrtr_stats[4], tx_before + 1);
    CHECK_EQ(native_qrtr_stats[5], 0);
    CHECK_EQ(gFakeTxCount, before + 1);
    const uint8_t *sent = gFakeTx[before];
    CHECK_EQ(get32t(sent + 4), 1);
    CHECK_EQ(get32t(sent + 8), 1);
    CHECK_EQ(get32t(sent + 12), SHENG_QRTR_SENSOR_PORT);
    CHECK_EQ(get32t(sent + 20), sizeof request);
    CHECK_EQ(get32t(sent + 24), 9);
    CHECK_EQ(get32t(sent + 28), 0x1234);
    CHECK(memcmp(sent + 32, request, sizeof request) == 0);

    /* responses from the service reach the client; one from another port is dropped */
    const uint8_t answer[] = {0xaa, 0xbb, 0xcc};
    length = qrtr_data(pkt, 9, 0x1234, 1, SHENG_QRTR_SENSOR_PORT, answer, sizeof answer);
    feed_qrtr(pkt, length);
    CHECK_EQ(gRxCalls, 1);
    CHECK_EQ(gRxLength, sizeof answer);
    CHECK(memcmp(gRxData, answer, sizeof answer) == 0);
    const int rx_before = gRxCalls;
    length = qrtr_data(pkt, 9, 0x9999, 1, SHENG_QRTR_SENSOR_PORT, answer, sizeof answer);
    feed_qrtr(pkt, length);
    CHECK_EQ(gRxCalls, rx_before);

    /* binding while up reports the current service state at once */
    static const ShengQrtrSensor ops2 = {test_service, test_receive, 0, 0};
    sheng_qrtr_sensor_bind(&ops2);
    CHECK_EQ(gSvcCalls, 2);
    CHECK_EQ(gSvcUp, 1);

    /* unbind stops delivery; rebinding while up replays the current state again */
    sheng_qrtr_sensor_bind(0);
    const int rx_unbound = gRxCalls;
    length = qrtr_data(pkt, 9, 0x1234, 1, SHENG_QRTR_SENSOR_PORT, answer, sizeof answer);
    feed_qrtr(pkt, length);
    CHECK_EQ(gRxCalls, rx_unbound);
    sheng_qrtr_sensor_bind(&ops2);
    CHECK_EQ(gSvcCalls, 3);
    length = qrtr_data(pkt, 9, 0x1234, 1, SHENG_QRTR_SENSOR_PORT, answer, sizeof answer);
    feed_qrtr(pkt, length);
    CHECK_EQ(gRxCalls, rx_unbound + 1);

    /* DEL_SERVER and re-announcement on another port */
    length = qrtr_ctrl(pkt, 5, 9, 1, words);
    feed_qrtr(pkt, length);
    CHECK_EQ(gSvcUp, 0);
    CHECK_EQ(gSvcDowns, 1);
    CHECK_EQ(sheng_qrtr_sensor_status(&node, &port, &instance, &generation), 0);
    CHECK_EQ(sheng_qrtr_sensor_send(request, sizeof request), -1);
    const uint32_t old_gen = gSvcGeneration;
    words[3] = 0x2222;
    length = qrtr_ctrl(pkt, 4, 9, 1, words);
    feed_qrtr(pkt, length);
    CHECK_EQ(gSvcUp, 1);
    CHECK_EQ(gSvcPort, 0x2222);
    CHECK(gSvcGeneration > old_gen);

    /* link loss reports the service gone; a fresh link and announcement work again */
    gFakeClient.state(0, 0);
    CHECK_EQ(gSvcUp, 0);
    CHECK_EQ(native_qrtr_stats[0], 1);
    CHECK_EQ(sheng_qrtr_sensor_status(&node, &port, &instance, &generation), 0);
    gFakeClient.state(0, 1);
    length = qrtr_ctrl(pkt, 2, 9, 1, none);
    feed_qrtr(pkt, length);
    words[1] = 0x4b; words[3] = 0x3333;
    length = qrtr_ctrl(pkt, 4, 9, 1, words);
    feed_qrtr(pkt, length);
    CHECK_EQ(gSvcUp, 1);
    CHECK_EQ(gSvcPort, 0x3333);
    CHECK_EQ(gSvcInstance, 0x4b);
    CHECK_EQ(sheng_qrtr_sensor_send(request, sizeof request), 0);

    /* Per-sensor local ports: conn 1 and conn 8 send, conn 9 is out of range. */
    CHECK_EQ(sheng_qrtr_sensor_send_conn(1, request, sizeof request), 0);
    CHECK_EQ(get32t(gFakeTx[gFakeTxCount - 1] + 12), SHENG_QRTR_SENSOR_PORT + 1);
    CHECK_EQ(sheng_qrtr_sensor_send_conn(8, request, sizeof request), 0);
    CHECK_EQ(get32t(gFakeTx[gFakeTxCount - 1] + 12), SHENG_QRTR_SENSOR_PORT + 8);
    CHECK(sheng_qrtr_sensor_send_conn(9, request, sizeof request) != 0);
    static const ShengQrtrSensor ops_conn = {test_service, test_receive, 0, test_receive_conn};
    const int rx_plain = gRxCalls;
    sheng_qrtr_sensor_bind(&ops_conn);
    length = qrtr_data(pkt, 9, 0x3333, 1, SHENG_QRTR_SENSOR_PORT + 3, answer, sizeof answer);
    feed_qrtr(pkt, length);
    CHECK_EQ(gRxConnCalls, 1);
    CHECK_EQ(gRxConn, 3u);
    CHECK_EQ(gRxCalls, rx_plain);
    CHECK(memcmp(gRxData, answer, sizeof answer) == 0);
}

static void test_ring(void)
{
    Nsring r;
    memset(&r, 0, sizeof r);
    uint8_t out[NSRING_PACKET];
    uint32_t len = 0;
    static uint8_t big[NSRING_PACKET + 1];
    for (uint32_t i = 0; i < sizeof big; ++i) big[i] = (uint8_t)(i * 7u + 3u);
    CHECK_EQ(NSRING_SLOTS, 64);
    CHECK_EQ(NSRING_PACKET, 2048);

    /* exact packet-size boundary: 2048 accepted, 2049 rejected without truncation */
    CHECK_EQ(nsring_push(&r, big, NSRING_PACKET), NSRING_OK);
    CHECK_EQ(r.count, 1);
    CHECK_EQ(nsring_push(&r, big, NSRING_PACKET + 1), NSRING_OVERSIZED);
    CHECK_EQ(r.count, 1);
    CHECK_EQ(nsring_pop(&r, out, sizeof out, &len), NSRING_OK);
    CHECK_EQ(len, NSRING_PACKET);
    CHECK(memcmp(out, big, NSRING_PACKET) == 0);
    CHECK_EQ(r.count, 0);
    CHECK_EQ(nsring_pop(&r, out, sizeof out, &len), NSRING_BAD);

    /* a QMI jumbo payload (NSP_QMI_MAX_JUMBO) is rejected before enqueue, never truncated into malformed */
    static uint8_t jumbo[NSP_QMI_MAX_JUMBO];
    memset(jumbo, 0x5a, sizeof jumbo);
    CHECK_EQ(nsring_push(&r, jumbo, NSP_QMI_MAX_JUMBO), NSRING_OVERSIZED);
    CHECK_EQ(r.count, 0);
    CHECK_EQ(nsring_push(&r, 0, 1), NSRING_BAD);
    CHECK_EQ(nsring_push(&r, big, 0), NSRING_BAD);
    CHECK_EQ(nsring_push(0, big, 4), NSRING_BAD);

    /* FIFO wrap-around and full rejection */
    for (uint32_t i = 0; i < NSRING_SLOTS; ++i) {
        const uint8_t pkt[4] = {(uint8_t)i, 0xaa, 0xbb, 0xcc};
        CHECK_EQ(nsring_push(&r, pkt, sizeof pkt), NSRING_OK);
    }
    CHECK_EQ(r.count, NSRING_SLOTS);
    CHECK_EQ(nsring_push(&r, big, 4), NSRING_FULL);
    uint8_t small[4] = {0, 0, 0, 0};
    CHECK_EQ(nsring_pop(&r, small, sizeof small, &len), NSRING_OK);
    CHECK_EQ(len, 4); CHECK_EQ(small[0], 0); CHECK_EQ(small[1], 0xaa);
    const uint8_t extra[4] = {8, 1, 2, 3};
    CHECK_EQ(nsring_push(&r, extra, sizeof extra), NSRING_OK);
    for (uint32_t i = 1; i <= NSRING_SLOTS; ++i) {
        CHECK_EQ(nsring_pop(&r, small, sizeof small, &len), NSRING_OK);
        CHECK_EQ(len, 4);
        CHECK_EQ(small[0], i == NSRING_SLOTS ? 8 : (uint32_t)i);
    }
    CHECK_EQ(r.count, 0);
    CHECK_EQ(nsring_pop(&r, small, sizeof small, &len), NSRING_BAD);

    /* too-small output leaves the packet queued; bad arguments do not consume it */
    CHECK_EQ(nsring_push(&r, big, 8), NSRING_OK);
    CHECK_EQ(nsring_pop(&r, out, 4, &len), NSRING_BAD);
    CHECK_EQ(r.count, 1);
    CHECK_EQ(nsring_pop(&r, 0, sizeof out, &len), NSRING_BAD);
    CHECK_EQ(nsring_pop(&r, out, sizeof out, 0), NSRING_BAD);
    CHECK_EQ(nsring_pop(&r, out, sizeof out, &len), NSRING_OK);
    CHECK_EQ(len, 8);
    CHECK(memcmp(out, big, 8) == 0);

    /* conn travels with the packet; the wrapper stores conn 0 */
    const uint8_t ca[4] = {1, 2, 3, 4};
    const uint8_t cb[4] = {5, 6, 7, 8};
    uint32_t conn = 99;
    CHECK_EQ(nsring_push_conn(&r, 3, ca, sizeof ca), NSRING_OK);
    CHECK_EQ(nsring_push_conn(&r, 7, cb, sizeof cb), NSRING_OK);
    CHECK_EQ(nsring_pop_conn(&r, out, sizeof out, &len, &conn), NSRING_OK);
    CHECK_EQ(len, 4);
    CHECK_EQ(conn, 3u);
    CHECK(memcmp(out, ca, 4) == 0);
    CHECK_EQ(nsring_pop_conn(&r, out, sizeof out, &len, &conn), NSRING_OK);
    CHECK_EQ(conn, 7u);
    CHECK_EQ(nsring_push(&r, ca, sizeof ca), NSRING_OK);
    conn = 99;
    CHECK_EQ(nsring_pop_conn(&r, out, sizeof out, &len, &conn), NSRING_OK);
    CHECK_EQ(conn, 0u);
}

#ifdef NUWA_SENSORS_KIT_INTEROP
static void test_kit_interop(void)
{
    const NspSuid suid = {0x1122334455667788ull, 0x99aabbccddeeff00ull};
    const QshSuid qsuid = {suid.low, suid.high};
    const uint8_t payload[5] = {1, 2, 3, 4, 5};
    uint8_t ours[256], kit[256], alt[256];

    /* The kits' QMI/QSH constants agree with NuwaSensorsProto.h. */
    CHECK_EQ(QSH_SNS_CLIENT_SVC_ID, NSP_QMI_SERVICE);
    CHECK_EQ(QSH_QMI_TYPE_REQ, NSP_QMI_REQUEST);
    CHECK_EQ(QSH_QMI_TYPE_RESP, NSP_QMI_RESPONSE);
    CHECK_EQ(QSH_QMI_TYPE_IND, NSP_QMI_INDICATION);
    CHECK_EQ(QSH_SNS_CLIENT_REQ_MSG, NSP_QMI_REQ);
    CHECK_EQ(QSH_SNS_CLIENT_REPORT_IND, NSP_QMI_REPORT);
    CHECK_EQ(QSH_SNS_CLIENT_JUMBO_IND, NSP_QMI_JUMBO_REPORT);
    CHECK_EQ(QSH_MSGID_STD_ATTR_REQ, NSP_MSG_ATTR_REQ);
    CHECK_EQ(QSH_MSGID_STD_FLUSH_REQ, NSP_MSG_FLUSH_REQ);
    CHECK_EQ(QSH_MSGID_CLIENT_DISABLE_REQ, NSP_MSG_DISABLE_REQ);
    CHECK_EQ(QSH_MSGID_SUID_REQ, NSP_MSG_SUID_REQ);
    CHECK_EQ(QSH_MSGID_SUID_EVENT, NSP_MSG_SUID_EVENT);
    CHECK_EQ(QSH_MSGID_STD_SENSOR_CFG, NSP_MSG_SENSOR_CONFIG);
    CHECK_EQ(QSH_MSGID_STD_ON_CHANGE_CFG, NSP_MSG_ON_CHANGE_CONFIG);
    CHECK_EQ(QSH_MSGID_STD_SENSOR_EVENT, NSP_MSG_SENSOR_EVENT);
    CHECK_EQ(QSH_CLIENT_PROC_APSS, NSP_PROC_APSS);
    CHECK_EQ(QSH_DELIVERY_WAKEUP, NSP_DELIVERY_WAKEUP);
    CHECK_EQ(QSH_DELIVERY_NO_WAKEUP, NSP_DELIVERY_NO_WAKEUP);
    CHECK(QSH_SUID_LOOKUP_LOW == nsp_suid_lookup.low && QSH_SUID_LOOKUP_HIGH == nsp_suid_lookup.high);
    CHECK(qsh_suid_eq((QshSuid){nsp_suid_lookup.low, nsp_suid_lookup.high},
                      (QshSuid){QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}));

    /* sns_client_request_msg: our APSS + WAKEUP request is byte-identical to the kit's explicit encoder. */
    const uint32_t n1 = nsp_build_client_request(ours, sizeof ours, &suid, NSP_MSG_SENSOR_CONFIG,
                                                 NSP_DELIVERY_WAKEUP, payload, sizeof payload, -1);
    const size_t k1 = qsh_pb_encode_client_req_ex(kit, sizeof kit, qsuid, NSP_MSG_SENSOR_CONFIG,
                                                  QSH_CLIENT_PROC_APSS, QSH_DELIVERY_WAKEUP, payload, sizeof payload);
    CHECK_EQ(n1, k1);
    CHECK_EQ(n1, 40);
    CHECK(memcmp(ours, kit, n1) == 0);

    /* The kit default wrapper is SSC + NO_WAKEUP (proc byte 28, delivery byte 30); the nuwa hub needs APSS + WAKEUP. */
    const size_t k1b = qsh_pb_encode_client_req(alt, sizeof alt, qsuid, NSP_MSG_SENSOR_CONFIG, payload, sizeof payload);
    CHECK_EQ(k1b, k1);
    CHECK_EQ(ours[28], QSH_CLIENT_PROC_APSS);
    CHECK_EQ(alt[28], QSH_CLIENT_PROC_SSC);
    CHECK_EQ(ours[30], QSH_DELIVERY_WAKEUP);
    CHECK_EQ(alt[30], QSH_DELIVERY_NO_WAKEUP);
    CHECK(memcmp(ours, alt, 28) == 0);

    /* sns_std_sensor_config { float sample_rate = 1 } inner payload and the full request. */
    const uint32_t rate = fb(5.0f);
    uint8_t cfg_ours[16], cfg_kit[16];
    const uint32_t cn = nsp_build_sensor_config(cfg_ours, sizeof cfg_ours, rate);
    qshpb_writer iw;
    qshpb_writer_init(&iw, cfg_kit, sizeof cfg_kit);
    CHECK_EQ(qshpb_put_fixed32(&iw, 1u, rate), QSHPB_OK);
    CHECK_EQ(cn, iw.pos);
    CHECK_EQ(cn, 5);
    CHECK(memcmp(cfg_ours, cfg_kit, cn) == 0);
    const uint32_t n2 = nsp_build_client_request(ours, sizeof ours, &suid, NSP_MSG_SENSOR_CONFIG,
                                                 NSP_DELIVERY_WAKEUP, cfg_ours, cn, -1);
    const size_t k2 = qsh_pb_encode_sensor_cfg_ex(kit, sizeof kit, qsuid, rate,
                                                  QSH_CLIENT_PROC_APSS, QSH_DELIVERY_WAKEUP);
    CHECK_EQ(n2, k2);
    CHECK(memcmp(ours, kit, n2) == 0);

    /* SUID lookup: identical except register_updates (ours sets it for SUID updates; the kit hardcodes false). */
    uint8_t inner[64];
    const uint32_t il = nsp_build_suid_req(inner, sizeof inner, "ambient_light", 1, 1);
    const uint32_t n3 = nsp_build_client_request(ours, sizeof ours, &nsp_suid_lookup, NSP_MSG_SUID_REQ,
                                                 NSP_DELIVERY_WAKEUP, inner, il, -1);
    const size_t k3 = qsh_pb_encode_suid_lookup_ex(kit, sizeof kit, "ambient_light", 1,
                                                   QSH_CLIENT_PROC_APSS, QSH_DELIVERY_WAKEUP);
    CHECK_EQ(n3, k3);
    CHECK_EQ(n3, 54);
    CHECK(memcmp(ours, kit, 51) == 0);
    CHECK_EQ(ours[51], 1);
    CHECK_EQ(kit[51], 0);
    CHECK(memcmp(ours + 52, kit + 52, n3 - 52) == 0);

    /* QMI SNS_CLIENT_REQ_V01 framing: ours appends the 4-byte jumbo TLV 0x10 (0); the kit sends no jumbo TLV. */
    uint8_t qmi[256];
    const uint32_t qn0 = nsp_build_qmi_request(qmi, sizeof qmi, 9, cfg_ours, cn, -1);
    const size_t qk = qsh_qmi_encode_sns_req(kit, sizeof kit, 9, cfg_ours, (uint16_t)cn);
    CHECK_EQ(qn0, qk);
    CHECK(memcmp(qmi, kit, qk) == 0);
    const uint32_t qn1 = nsp_build_qmi_request(qmi, sizeof qmi, 9, cfg_ours, cn, 0);
    CHECK_EQ(qn1, qk + 4);
    /* Only the QMI message length (bytes 5-6) grows by the 4-byte jumbo TLV; the rest of the frame is identical. */
    CHECK(memcmp(qmi, kit, 5) == 0);
    CHECK_EQ((uint32_t)qmi[5] | (uint32_t)qmi[6] << 8, ((uint32_t)kit[5] | (uint32_t)kit[6] << 8) + 4u);
    CHECK(memcmp(qmi + 7, kit + 7, qk - 7) == 0);
    CHECK_EQ(qmi[qn1 - 4], 0x10);
    CHECK_EQ(qmi[qn1 - 3], 0x01);
    CHECK_EQ(qmi[qn1 - 2], 0x00);
    CHECK_EQ(qmi[qn1 - 1], 0x00);

    /* f32 -> lux: the two integer conversions agree for finite values; the kit clamps in sheng_als_mlux_to_lux and
     * nuwa clamps in nsh_light_lux, both at the 100000-lux ceiling. */
    struct {uint32_t bits; uint32_t lux;} cases[] = {
        {fb(100.0f), 100u}, {fb(0.5f), 1u}, {fb(12345.678f), 12346u}, {0u, 0u},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint32_t mlux = 0;
        CHECK(qsh_f32_bits_to_millilux(cases[i].bits, &mlux));
        CHECK_EQ(sheng_als_mlux_to_lux(mlux), cases[i].lux);
        CHECK_EQ(nsp_f32_lux(cases[i].bits, 1000), cases[i].lux);
        CHECK_EQ(nsh_light_lux((int32_t)nsp_f32_lux(cases[i].bits, 1000)), cases[i].lux);
    }
    uint32_t mlux = 0;
    CHECK(!qsh_f32_bits_to_millilux(fb(-1.0f), &mlux));
    CHECK(!qsh_f32_bits_to_millilux(0x7f800000u, &mlux));
    CHECK(!qsh_f32_bits_to_millilux(0xff800000u, &mlux));
    CHECK(!qsh_f32_bits_to_millilux(0x7fc00000u, &mlux));
    CHECK_EQ(nsp_f32_lux(fb(-1.0f), 1000), 0);
    CHECK_EQ(nsh_light_lux((int32_t)nsp_f32_lux(0x7f800000u, 1000)), 0);
    /* 200000 lux: the kit clamps mlux at 100000000 (SHENG_ALS_MAX_MILLILUX) and lux in sheng_als_mlux_to_lux; our
     * codec keeps it and nsh_light_lux clamps the HID value to 100000. */
    CHECK(qsh_f32_bits_to_millilux(fb(200000.0f), &mlux));
    CHECK_EQ(mlux, SHENG_ALS_MAX_MILLILUX);
    CHECK_EQ(sheng_als_mlux_to_lux(mlux), SHENG_ALS_HID_MAX_LUX);
    CHECK_EQ(nsp_f32_lux(fb(200000.0f), 1000), 200000);
    CHECK_EQ(nsh_light_lux((int32_t)nsp_f32_lux(fb(200000.0f), 1000)), SHENG_ALS_HID_MAX_LUX);
    CHECK_EQ(sheng_als_mlux_to_lux(103499u), 103);
    CHECK_EQ(sheng_als_mlux_to_lux(103500u), 104);
    CHECK_EQ(sheng_als_mlux_to_lux(0xffffffffu), SHENG_ALS_HID_MAX_LUX);
    CHECK_EQ(qsh_f32_bits_to_millilux(fb(100.0f), &mlux), 1);
    CHECK_EQ(mlux, 100000u);

    /* Kit ALS HID policy: identity/event type agree; the report-interval filter is not wired into nuwa yet. */
    CHECK_EQ(SHENG_ALS_HID_USAGE_PAGE_APPLE_VENDOR, 0xff00);
    CHECK_EQ(SHENG_ALS_HID_USAGE_ALS, 4);
    CHECK_EQ(SHENG_ALS_HID_EVENT_TYPE_ALS, NSH_EVENT_AMBIENT_LIGHT);
    CHECK_EQ(SHENG_ALS_HID_MAX_LUX, 100000);
    const NuwaHidKind *light = nsh_kind(NSH_KIND_LIGHT);
    CHECK(light && light->page == SHENG_ALS_HID_USAGE_PAGE_APPLE_VENDOR && light->usage == SHENG_ALS_HID_USAGE_ALS);
    ShengAlsHidFilter f;
    sheng_als_hid_filter_init(&f, 0u);
    CHECK_EQ(f.report_interval_us, SHENG_ALS_HID_DEFAULT_INTERVAL_US);
    CHECK_EQ(f.report_interval_us, 250000);
    CHECK_EQ(sheng_als_hid_filter_accept(&f, 100u, 1000u), 1);
    CHECK_EQ(sheng_als_hid_filter_accept(&f, 100u, 1050u), 0);
    CHECK_EQ(sheng_als_hid_filter_accept(&f, 101u, 1050u), 1);
    CHECK_EQ(sheng_als_hid_filter_accept(&f, 101u, 1050u + 250000u), 1);
    CHECK_EQ(sheng_als_hid_filter_accept(&f, SHENG_ALS_HID_MAX_LUX + 5u, 1050u + 250000u), 1);
    CHECK_EQ(f.last_lux, SHENG_ALS_HID_MAX_LUX);
    CHECK_EQ(sheng_als_clamp_report_interval_us(0u), SHENG_ALS_HID_DEFAULT_INTERVAL_US);
    CHECK_EQ(sheng_als_clamp_report_interval_us(1u), SHENG_ALS_HID_MIN_INTERVAL_US);
    CHECK_EQ(sheng_als_clamp_report_interval_us(50000u), 50000);
    CHECK_EQ(sheng_als_clamp_report_interval_us(0xffffffffu), SHENG_ALS_HID_MAX_INTERVAL_US);
    sheng_als_hid_filter_set_interval(&f, 1u);
    CHECK_EQ(f.report_interval_us, SHENG_ALS_HID_MIN_INTERVAL_US);

    /* built-in display container UUID (FNV-1a, UUID v5 bits): golden vectors for a later kUSBContainerID wiring. */
    char uuid[37];
    sheng_als_format_container_uuid(0x123456789abcdef0ull, uuid);
    CHECK(strcmp(uuid, "DF425A65-57A3-5E81-9E2B-DDF757DECD38") == 0);
    CHECK_EQ(strlen(uuid), 36);
    CHECK_EQ(uuid[14], '5');
    sheng_als_format_container_uuid(0, uuid);
    CHECK(strcmp(uuid, "2FF8CF9B-F12E-5990-8E08-C41910E3203D") == 0);

    /* sns_client_event_msg cross-parse: both decode the 1025 sensor event; ours keeps the timestamp, the kit drops it. */
    TestEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.msg = NSP_MSG_SENSOR_EVENT;
    ev.timestamp = 123456789ull;
    NspOut po;
    nsp_out_init(&po, ev.payload, sizeof ev.payload);
    nsp_put_fixed32(&po, 1, fb(100.0f));
    nsp_put_fixed32(&po, 1, 0u);
    nsp_put_fixed32(&po, 1, fb(2.0f));
    nsp_put_varint(&po, 2, 3);
    ev.length = nsp_out_len(&po);
    uint8_t msg[256];
    const uint32_t mlen = build_events_message(msg, sizeof msg, &suid, &ev, 1);

    NspEvents ne;
    NspEvent e;
    CHECK_EQ(nsp_events_open(&ne, msg, mlen), 0);
    CHECK(ne.has_suid && nsp_suid_equal(&ne.suid, &suid));
    CHECK_EQ(nsp_events_next(&ne, &e), 1);
    CHECK_EQ(e.msg_id, NSP_MSG_SENSOR_EVENT);
    CHECK_EQ(e.timestamp, 123456789ull);
    NspSensorEvent se;
    CHECK_EQ(nsp_parse_sensor_event(e.payload, e.length, &se), 0);
    CHECK_EQ(se.count, 3);
    CHECK_EQ(se.data[0], fb(100.0f));
    CHECK_EQ(se.status, 3);
    CHECK_EQ(nsp_events_next(&ne, &e), 0);

    QshEventParsed qe;
    CHECK_EQ(qsh_pb_parse_client_event(msg, mlen, &qe), 0);
    CHECK_EQ(qe.ev_count, 1);
    CHECK_EQ(qe.last_msg_id, NSP_MSG_SENSOR_EVENT);
    CHECK_EQ(qe.data_count, 3);
    CHECK_EQ(qe.data_bits[0], fb(100.0f));
    CHECK_EQ(qe.accuracy, 3);
    CHECK_EQ(qsh_f32_bits_to_millilux(qe.data_bits[0], &mlux), 1);
    CHECK_EQ(sheng_als_mlux_to_lux(mlux), 100);
}
#endif

#ifdef NUWA_SENSORS_QSH_RPC
/* ---- QcomQshSensors FastRPC file service + SSCPACK1 parser (S1.1) ----
 * Vendored drivers/QcomQshSensors (UniXNU/QcomQshSensors c6d6e7a): pure-C SSCPACK1 pack parser and the
 * adsp_default_listener / apps_std / apps_mem reverse file service driven through a mock SsrOps table. */
#include "SensorsPack.h"
#include "SensorsRpc.h"

typedef struct {
    const char *name;
    const char *data;
    uint32_t size;
    uint32_t flags;
} QshPackFile;

static void qsh_put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void qsh_put64(uint8_t *p, uint64_t v)
{
    qsh_put32(p, (uint32_t)v);
    qsh_put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t qsh_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t qsh_le64(const uint8_t *p)
{
    return (uint64_t)qsh_le32(p) | (uint64_t)qsh_le32(p + 4) << 32;
}

/* Builds an SSCPACK1 image from entries already sorted bytewise by name. */
static uint32_t qsh_pack_build(uint8_t *out, uint32_t cap, const QshPackFile *files, unsigned count)
{
    if (!count || count > SSP_MAX_ENTRIES) return 0;
    uint32_t names = 0, data = 0;
    for (unsigned i = 0; i < count; ++i) {
        names += (uint32_t)strlen(files[i].name) + 1u;
        if (!(files[i].flags & SSP_DIRECTORY)) data += files[i].size;
    }
    const uint32_t table = (uint32_t)count * SSP_ENTRY;
    if (names > SSP_MAX_NAMES) return 0;
    const uint32_t total = SSP_HEADER + table + names + data;
    if (total > cap) return 0;
    memset(out, 0, total);
    memcpy(out, "SSCPACK1", 8);
    qsh_put32(out + 8, (uint32_t)count);
    qsh_put32(out + 12, names);
    qsh_put64(out + 16, total);
    uint32_t name_at = 0, data_at = SSP_HEADER + table + names;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t len = (uint32_t)strlen(files[i].name) + 1u;
        memcpy(out + SSP_HEADER + table + name_at, files[i].name, len);
        uint8_t *e = out + SSP_HEADER + (uint32_t)i * SSP_ENTRY;
        qsh_put32(e + 16, name_at);
        qsh_put32(e + 20, files[i].flags);
        if (!(files[i].flags & SSP_DIRECTORY)) {
            qsh_put64(e, data_at);
            qsh_put64(e + 8, files[i].size);
            if (files[i].size) memcpy(out + data_at, files[i].data, files[i].size);
            data_at += files[i].size;
        }
        name_at += len;
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < table + names; ++i) sum += out[SSP_HEADER + i];
    qsh_put32(out + 24, sum);
    return total;
}

static void qsh_pack_resum(uint8_t *pack, const SspHeader *h)
{
    const uint32_t bytes = ssp_table_bytes(h);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < bytes; ++i) sum += pack[SSP_HEADER + i];
    qsh_put32(pack + 24, sum);
}

static void qsh_test_pack(void)
{
    static const QshPackFile two[] = {
        {"/vendor", 0, 0, SSP_DIRECTORY},
        {"/vendor/a.json", "ok", 2, 0},
    };
    static const QshPackFile unsorted[] = {
        {"/vendor/a.json", "ok", 2, 0},
        {"/vendor", 0, 0, SSP_DIRECTORY},
    };
    static uint8_t pack[512], work[512];
    const uint32_t total = qsh_pack_build(pack, (uint32_t)sizeof pack, two, 2);
    CHECK(total > 0);
    SspHeader h;
    CHECK_EQ(ssp_header(pack, total, &h), 0);
    CHECK_EQ(h.count, 2);
    CHECK_EQ(h.names, (uint32_t)sizeof "/vendor" + (uint32_t)sizeof "/vendor/a.json");
    CHECK_EQ(h.total, (uint64_t)total);
    CHECK_EQ(ssp_header(pack, SSP_HEADER - 1, &h), -1);
    memcpy(work, pack, total);
    work[0] = 'X';
    CHECK_EQ(ssp_header(work, total, &h), -1);

    const uint32_t data_start = SSP_HEADER + 2u * SSP_ENTRY + (uint32_t)sizeof "/vendor" +
                                (uint32_t)sizeof "/vendor/a.json";
    SspPack p;
    CHECK_EQ(ssp_open(&p, &h, pack + SSP_HEADER), 0);
    CHECK_EQ(ssp_find(&p, "/vendor"), 0);
    CHECK_EQ(ssp_find(&p, "/vendor/a.json"), 1);
    CHECK_EQ(ssp_find(&p, "/vendor/b.json"), -1);
    SspEntry e;
    ssp_entry(&p, 1u, &e);
    CHECK_EQ(e.offset, data_start);
    CHECK_EQ(e.size, 2);
    CHECK_EQ(e.flags, 0);
    CHECK(strcmp(e.name, "/vendor/a.json") == 0);
    ssp_entry(&p, 0u, &e);
    CHECK_EQ(e.flags, (uint32_t)SSP_DIRECTORY);
    CHECK_EQ(e.size, 0);
    uint32_t cursor = 0;
    const char *leaf = 0;
    CHECK_EQ(ssp_child(&p, 0u, &cursor, &e, &leaf), 1);
    CHECK(leaf && strcmp(leaf, "a.json") == 0);
    CHECK(strcmp(e.name, "/vendor/a.json") == 0);
    CHECK_EQ(ssp_child(&p, 0u, &cursor, &e, &leaf), 0);
    CHECK_EQ(ssp_child(&p, 99u, &cursor, &e, &leaf), 0);

    /* checksum mismatch */
    memcpy(work, pack, total);
    work[SSP_HEADER] ^= 0x40;
    CHECK_EQ(ssp_open(&p, &h, work + SSP_HEADER), -1);

    /* unsorted names */
    const uint32_t unsorted_len = qsh_pack_build(work, (uint32_t)sizeof work, unsorted, 2);
    CHECK(unsorted_len > 0);
    SspHeader hu;
    CHECK_EQ(ssp_header(work, unsorted_len, &hu), 0);
    CHECK_EQ(ssp_open(&p, &hu, work + SSP_HEADER), -1);

    /* file slice running past the end of the file */
    memcpy(work, pack, total);
    qsh_put64(work + SSP_HEADER + SSP_ENTRY, data_start);
    qsh_put64(work + SSP_HEADER + SSP_ENTRY + 8, (uint64_t)total);
    qsh_pack_resum(work, &h);
    CHECK_EQ(ssp_open(&p, &h, work + SSP_HEADER), -1);

    /* file offset inside the header */
    memcpy(work, pack, total);
    qsh_put64(work + SSP_HEADER + SSP_ENTRY, 32);
    qsh_put64(work + SSP_HEADER + SSP_ENTRY + 8, 2);
    qsh_pack_resum(work, &h);
    CHECK_EQ(ssp_open(&p, &h, work + SSP_HEADER), -1);

    /* directory with a non-zero offset */
    memcpy(work, pack, total);
    qsh_put64(work + SSP_HEADER, 1);
    qsh_pack_resum(work, &h);
    CHECK_EQ(ssp_open(&p, &h, work + SSP_HEADER), -1);

    /* canonicalisation: aliases, dot segments, clamping, capacity */
    char canon[SSP_PATH];
    int n = ssp_path("/system/vendor/./a.json", 23u, canon, sizeof canon);
    CHECK(n > 0 && strcmp(canon, "/vendor/a.json") == 0);
    n = ssp_path("/persist/sensors/registry", (uint32_t)strlen("/persist/sensors/registry"), canon, sizeof canon);
    CHECK(n > 0 && strcmp(canon, "/mnt/vendor/persist/sensors/registry") == 0);
    n = ssp_path("/vendor//etc/../a.json", (uint32_t)strlen("/vendor//etc/../a.json"), canon, sizeof canon);
    CHECK(n > 0 && strcmp(canon, "/vendor/a.json") == 0);
    n = ssp_path("/../../vendor/a.json", (uint32_t)strlen("/../../vendor/a.json"), canon, sizeof canon);
    CHECK(n > 0 && strcmp(canon, "/vendor/a.json") == 0);
    n = ssp_path("/vendor/", (uint32_t)strlen("/vendor/"), canon, sizeof canon);
    CHECK(n > 0 && strcmp(canon, "/vendor") == 0);
    n = ssp_path("/", 1u, canon, sizeof canon);
    CHECK(n == 1 && strcmp(canon, "/") == 0);
    CHECK_EQ(ssp_path("vendor/a.json", (uint32_t)strlen("vendor/a.json"), canon, sizeof canon), -1);
    CHECK_EQ(ssp_path("/vendor/a.json", 0u, canon, sizeof canon), -1);
    char tiny[5];
    CHECK_EQ(ssp_path("/vendor/a.json", (uint32_t)strlen("/vendor/a.json"), tiny, sizeof tiny), -1);

    SspPack empty;
    memset(&empty, 0, sizeof empty);
    CHECK_EQ(ssp_find(&empty, "/vendor"), -1);
    cursor = 0;
    CHECK_EQ(ssp_child(&empty, 0u, &cursor, &e, &leaf), 0);
}

static void qsh_test_pack_file(const char *path)
{
    static uint8_t buf[1u << 20];
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("SKIP nuwa sensors qsh pack: cannot open %s\n", path);
        return;
    }
    const size_t size = fread(buf, 1, sizeof buf, f);
    fclose(f);
    CHECK(size > SSP_HEADER);
    SspHeader h;
    const int hrc = ssp_header(buf, (uint32_t)size, &h);
    CHECK_EQ(hrc, 0);
    if (hrc) return;
    CHECK_EQ(h.total, (uint64_t)size);
    if (h.total != 194080u) printf("NOTE nuwa sensors qsh pack: %s is not the nuwa OS3.0.312.0.WMBCNXM pack (194080 B)\n", path);
    CHECK_EQ(h.total, 194080u);
    CHECK_EQ(h.count, 69u);
    SspPack p;
    CHECK_EQ(ssp_open(&p, &h, buf + SSP_HEADER), 0);
    unsigned files = 0, dirs = 0;
    for (uint32_t i = 0; i < p.count; ++i) {
        SspEntry e;
        ssp_entry(&p, i, &e);
        if (e.flags & SSP_DIRECTORY) dirs++; else files++;
    }
    CHECK_EQ(files, 61u);
    CHECK_EQ(dirs, 8u);
    static const char *const spot[] = {
        "/odm/etc/sensors/config/sm8550_default_sensors.json",
        "/odm/etc/sensors/config/lightSensorConfig.json",
        "/vendor/etc/sensors/hals.conf",
        "/vendor/etc/sensors/sns_reg_config",
        "/vendor/etc/sensors/config/chre_dynamic_sensors.json",
    };
    for (unsigned i = 0; i < sizeof spot / sizeof spot[0]; ++i) {
        const int idx = ssp_find(&p, spot[i]);
        CHECK(idx >= 0);
        if (idx >= 0) {
            SspEntry e;
            ssp_entry(&p, (uint32_t)idx, &e);
            CHECK_EQ(e.flags, 0u);
            CHECK(e.size > 0);
            CHECK(e.offset >= SSP_HEADER && e.offset + e.size <= h.total);
        }
    }
    const int hals = ssp_find(&p, "/vendor/etc/sensors/hals.conf");
    if (hals >= 0) {
        SspEntry e;
        ssp_entry(&p, (uint32_t)hals, &e);
        CHECK(e.size >= 8 && memcmp(buf + e.offset, "sensors.", 8) == 0);
    }
    const int def = ssp_find(&p, "/odm/etc/sensors/config/sm8550_default_sensors.json");
    if (def >= 0) {
        SspEntry e;
        ssp_entry(&p, (uint32_t)def, &e);
        CHECK(e.size > 0 && buf[e.offset] == '{');
    }
    char canon[SSP_PATH];
    const char *alias = "/system/vendor/etc/sensors/hals.conf";
    CHECK(ssp_path(alias, (uint32_t)strlen(alias), canon, sizeof canon) > 0);
    CHECK(strcmp(canon, "/vendor/etc/sensors/hals.conf") == 0);
    CHECK(ssp_find(&p, canon) >= 0);
    const char *pdir = "/persist/sensors/registry/registry";
    CHECK(ssp_path(pdir, (uint32_t)strlen(pdir), canon, sizeof canon) > 0);
    CHECK(strcmp(canon, "/mnt/vendor/persist/sensors/registry/registry") == 0);
}

enum {
    QshKindAttach, QshKindOpen, QshKindRegister, QshKindClose, QshKindInit2, QshKindNext2, QshKindMmap,
    QshKindOther, QshKindCount
};

typedef struct {
    uint8_t *base;
    uint32_t used, cap;
} QshRpcPool;

typedef struct {
    SsrCore *core;
    uint8_t *arena;
    const uint8_t *pack;
    uint32_t pack_len;
    int pack_state;
    QshRpcPool *pool;
    uint32_t pending_handle, pending_sc, pending_len;
    int has_call;
    int inject_stray_before, inject_stray_after, inject_wrong_pd;
    int32_t last_result;
    uint32_t last_out_len;
    uint8_t last_out[4096];
    uint64_t mmap_pa;
    uint32_t sends, bad_msg;
    uint32_t attach_pid, attach_proc, open_pid;
    int open_name_ok;
    uint32_t kinds[32];
    unsigned kind_count;
    unsigned kind_tally[QshKindCount];
} QshRpcDsp;

static uint64_t qsh_mock_now(void *ctx) { (void)ctx; return 1000ULL; }
static void qsh_mock_wait(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }
static void qsh_mock_trace(void *ctx, const char *line) { (void)ctx; (void)line; }
static void qsh_mock_publish(void *ctx) { (void)ctx; }
static int qsh_mock_prepare(void *ctx) { (void)ctx; return 0; }

static int qsh_mock_pack_size(void *ctx, uint64_t *size)
{
    QshRpcDsp *d = (QshRpcDsp *)ctx;
    if (d->pack_state == SsrPackOk) {
        *size = d->pack_len;
        return SsrPackOk;
    }
    return d->pack_state;
}

static int qsh_mock_pack_read(void *ctx, uint64_t offset, void *to, uint32_t length)
{
    QshRpcDsp *d = (QshRpcDsp *)ctx;
    if (d->pack_state != SsrPackOk || !d->pack || offset > d->pack_len || length > d->pack_len - offset) return -1;
    memcpy(to, d->pack + offset, length);
    return 0;
}

static void *qsh_mock_alloc(void *ctx, uint32_t bytes)
{
    QshRpcDsp *d = (QshRpcDsp *)ctx;
    QshRpcPool *pool = d->pool;
    const uint32_t need = (bytes + 7u) & ~7u;
    if (!pool || need > pool->cap - pool->used) return 0;
    void *p = pool->base + pool->used;
    pool->used += need;
    memset(p, 0, need);
    return p;
}

static int qsh_mock_send(void *ctx, const uint8_t *message, uint32_t length)
{
    QshRpcDsp *d = (QshRpcDsp *)ctx;
    d->sends++;
    if (length != SSR_MESSAGE) d->bad_msg++;
    if (length < SSR_MESSAGE) return -1;
    const uint64_t call_ctx = qsh_le64(message + 8);
    const uint32_t pid = qsh_le32(message);
    const uint32_t proc = qsh_le32(message + 4);
    const uint32_t handle = qsh_le32(message + 16);
    const uint32_t sc = qsh_le32(message + 20);
    const uint32_t method = (sc >> 24) & 0x1fu;
    if ((call_ctx & 0xffu) != SSR_PD_SENSORS) d->bad_msg++;
    unsigned kind = QshKindOther;
    if (handle == 1 && method == 0) {
        kind = QshKindAttach;
        d->attach_pid = pid;
        d->attach_proc = proc;
    } else if (handle == 0 && method == 0) {
        kind = QshKindOpen;
        d->open_pid = pid;
        d->open_name_ok = memcmp(d->arena + 0x400 + 16, "adsp_default_listener", 22u) == 0;
        qsh_put32(d->arena + 0x800, 99u);
        qsh_put32(d->arena + 0x804, 0u);
    } else if (handle == 3 && method == 4) {
        kind = QshKindNext2;
        d->last_result = (int32_t)qsh_le32(d->arena + 0x404);
        d->last_out_len = qsh_le32(d->arena + 0x408);
        if (d->last_out_len && d->last_out_len <= sizeof d->last_out)
            memcpy(d->last_out, d->arena + 0x10000, d->last_out_len);
        if (d->has_call) {
            qsh_put32(d->arena + 0x800, 0x1234u);
            qsh_put32(d->arena + 0x804, d->pending_handle);
            qsh_put32(d->arena + 0x808, d->pending_sc);
            qsh_put32(d->arena + 0x80c, d->pending_len);
            d->has_call = 0;
        } else {
            uint8_t rsp[12];
            qsh_put64(rsp, call_ctx);
            qsh_put32(rsp + 8, (uint32_t)SSR_EINTERRUPTED);
            ssr_core_receive(d->core, rsp, (uint32_t)sizeof rsp);
            return 0;
        }
    } else if (handle == 1 && method == 4) {
        kind = QshKindMmap;
        qsh_put64(d->arena + 0x800, d->mmap_pa);
    } else if (handle == 99 && method == 0) {
        kind = QshKindRegister;
    } else if (handle == 0 && method == 1) {
        kind = QshKindClose;
    } else if (handle == 3 && method == 3) {
        kind = QshKindInit2;
    }
    if (d->kind_count < sizeof d->kinds / sizeof d->kinds[0]) d->kinds[d->kind_count++] = (uint32_t)kind;
    d->kind_tally[kind]++;
    {
        uint8_t rsp[12];
        if (d->inject_stray_before) {
            qsh_put64(rsp, 0xdead0000ULL | SSR_PD_SENSORS);
            qsh_put32(rsp + 8, 77u);
            ssr_core_receive(d->core, rsp, (uint32_t)sizeof rsp);
            d->inject_stray_before = 0;
        }
        if (d->inject_wrong_pd) {
            uint8_t bad[12];
            qsh_put64(bad, call_ctx ^ 1u);
            qsh_put32(bad + 8, 0x7777u);
            ssr_core_receive(d->core, bad, (uint32_t)sizeof bad);
            d->inject_wrong_pd = 0;
        }
        qsh_put64(rsp, call_ctx);
        qsh_put32(rsp + 8, 0u);
        ssr_core_receive(d->core, rsp, (uint32_t)sizeof rsp);
        if (d->inject_stray_after) {
            qsh_put64(rsp, 0xbeef0000ULL | SSR_PD_SENSORS);
            qsh_put32(rsp + 8, 88u);
            ssr_core_receive(d->core, rsp, (uint32_t)sizeof rsp);
            d->inject_stray_after = 0;
        }
    }
    return 0;
}

static SsrOps qsh_rpc_ops = {
    0, qsh_mock_now, qsh_mock_send, qsh_mock_wait, qsh_mock_trace, qsh_mock_publish, qsh_mock_prepare,
    qsh_mock_pack_size, qsh_mock_pack_read, qsh_mock_alloc
};

static void qsh_rpc_start(QshRpcDsp *d, SsrCore *core, uint8_t *arena, uint8_t *bounce, QshRpcPool *pool,
                          const uint8_t *pack, uint32_t pack_len, int pack_state)
{
    memset(d, 0, sizeof *d);
    d->core = core;
    d->arena = arena;
    d->pack = pack;
    d->pack_len = pack_len;
    d->pack_state = pack_state;
    d->pool = pool;
    d->mmap_pa = 0x12345000ULL;
    qsh_rpc_ops.context = d;
    const SsrConfig cfg = {arena, 0xd0800000ULL, SSR_ARENA_BYTES, bounce, 4242u, 4u, 1u};
    ssr_core_init(core, &qsh_rpc_ops, &cfg);
    ssr_core_channel(core, 1);
    for (int i = 0; i < 20 && core->status.stage != SsrStListen; ++i) ssr_core_step(core);
}

static uint32_t qsh_pack_call(uint8_t *blob, const uint8_t *const *in, const uint32_t *in_n, unsigned in_c,
                              const uint32_t *out_n, unsigned out_c)
{
    uint32_t at = 0;
    for (unsigned i = 0; i < in_c; ++i) {
        qsh_put32(blob + at, in_n[i]);
        at += 4;
        if (in_n[i]) {
            at = (at + 7u) & ~7u;
            memcpy(blob + at, in[i], in_n[i]);
            at += in_n[i];
        }
    }
    for (unsigned i = 0; i < out_c; ++i) {
        qsh_put32(blob + at, out_n[i]);
        at += 4;
    }
    return at;
}

static int32_t qsh_rpc_invoke(QshRpcDsp *d, uint32_t handle, uint32_t sc, uint32_t in_len)
{
    d->pending_handle = handle;
    d->pending_sc = sc;
    d->pending_len = in_len;
    d->has_call = 1;
    ssr_core_step(d->core);
    d->has_call = 0;
    ssr_core_step(d->core);
    return d->last_result;
}

static int32_t qsh_rpc_raw(QshRpcDsp *d, uint32_t handle, uint32_t sc, const uint8_t *const *in,
                           const uint32_t *in_n, unsigned in_c, const uint32_t *out_n, unsigned out_c)
{
    const uint32_t len = qsh_pack_call(d->arena + 0x1000, in, in_n, in_c, out_n, out_c);
    return qsh_rpc_invoke(d, handle, sc, len);
}

static int32_t qsh_rpc_std(QshRpcDsp *d, uint32_t sc, const uint8_t *const *in, const uint32_t *in_n,
                           unsigned in_c, const uint32_t *out_n, unsigned out_c)
{
    return qsh_rpc_raw(d, 1u, sc, in, in_n, in_c, out_n, out_c);
}

/* Out buffer index of the last reply (the blob repeats each out buffer's length up front, 8-byte aligned). */
static const uint8_t *qsh_out_buf(const QshRpcDsp *d, unsigned index)
{
    uint32_t at = 0;
    for (unsigned i = 0; i <= index; ++i) {
        if (at + 4u > d->last_out_len) return 0;
        const uint32_t n = qsh_le32(d->last_out + at);
        at += 4u;
        if (!n) {
            if (i == index) return d->last_out + at;
            continue;
        }
        at = (at + 7u) & ~7u;
        if (i == index) return at + n <= d->last_out_len ? d->last_out + at : 0;
        at += n;
    }
    return 0;
}

static int32_t qsh_rpc_stat(QshRpcDsp *d, const char *path, uint32_t *mode)
{
    uint8_t m31[4];
    qsh_put32(m31, 31u);
    const uint8_t *in[2] = {m31, (const uint8_t *)path};
    const uint32_t in_n[2] = {4u, (uint32_t)strlen(path) + 1u};
    const uint32_t out_n[1] = {96u};
    const int32_t rc = qsh_rpc_std(d, (31u << 24) | (2u << 16) | (1u << 8), in, in_n, 2, out_n, 1);
    if (mode) {
        const uint8_t *o = rc == SSR_OK ? qsh_out_buf(d, 0) : 0;
        *mode = o ? qsh_le32(o + 24) : 0u;
    }
    return rc;
}

static int32_t qsh_rpc_open_file(QshRpcDsp *d, const char *path, const char *mode, uint32_t *fd)
{
    uint8_t zero4[4] = {0, 0, 0, 0};
    const uint8_t *in[3] = {zero4, (const uint8_t *)path, (const uint8_t *)mode};
    const uint32_t in_n[3] = {4u, (uint32_t)strlen(path) + 1u, (uint32_t)strlen(mode) + 1u};
    const uint32_t out_n[1] = {4u};
    const int32_t rc = qsh_rpc_std(d, (0u << 24) | (3u << 16) | (1u << 8), in, in_n, 3, out_n, 1);
    if (rc == SSR_OK && fd) {
        const uint8_t *o = qsh_out_buf(d, 0);
        *fd = o ? qsh_le32(o) : 0u;
    }
    return rc;
}

static int32_t qsh_rpc_read_file(QshRpcDsp *d, uint32_t fd, uint32_t asked, uint8_t *buf, uint32_t *got)
{
    uint8_t hdr[8];
    qsh_put32(hdr, fd);
    qsh_put32(hdr + 4, asked);
    const uint8_t *in[1] = {hdr};
    const uint32_t in_n[1] = {8u};
    const uint32_t out_n[2] = {8u, asked};
    const int32_t rc = qsh_rpc_std(d, (4u << 24) | (1u << 16) | (2u << 8), in, in_n, 1, out_n, 2);
    if (got) *got = 0;
    if (rc == SSR_OK) {
        const uint8_t *o0 = qsh_out_buf(d, 0);
        const uint8_t *o1 = qsh_out_buf(d, 1);
        const uint32_t n = o0 ? qsh_le32(o0) : 0u;
        if (got) *got = n;
        if (buf && o1 && n <= asked) memcpy(buf, o1, n);
    }
    return rc;
}

static int32_t qsh_rpc_write_file(QshRpcDsp *d, uint32_t fd, const void *data, uint32_t n)
{
    uint8_t hdr[8];
    qsh_put32(hdr, fd);
    qsh_put32(hdr + 4, n);
    const uint8_t *in[2] = {hdr, (const uint8_t *)data};
    const uint32_t in_n[2] = {8u, n};
    const uint32_t out_n[1] = {8u};
    return qsh_rpc_std(d, (5u << 24) | (2u << 16) | (1u << 8), in, in_n, 2, out_n, 1);
}

static int32_t qsh_rpc_close_file(QshRpcDsp *d, uint32_t fd)
{
    uint8_t fdn[4];
    qsh_put32(fdn, fd);
    const uint8_t *in[1] = {fdn};
    const uint32_t in_n[1] = {4u};
    return qsh_rpc_std(d, (3u << 24) | (1u << 16), in, in_n, 1, 0, 0);
}

static int32_t qsh_rpc_exists(QshRpcDsp *d, const char *path, int *found)
{
    uint8_t zero4[4] = {0, 0, 0, 0};
    const uint8_t *in[2] = {zero4, (const uint8_t *)path};
    const uint32_t in_n[2] = {4u, (uint32_t)strlen(path) + 1u};
    const uint32_t out_n[1] = {1u};
    const int32_t rc = qsh_rpc_std(d, (22u << 24) | (2u << 16) | (1u << 8), in, in_n, 2, out_n, 1);
    if (found) {
        const uint8_t *o = rc == SSR_OK ? qsh_out_buf(d, 0) : 0;
        *found = o ? (int)o[0] : 0;
    }
    return rc;
}

static int32_t qsh_rpc_open_env(QshRpcDsp *d, const char *env, const char *name, const char *mode, uint32_t *fd)
{
    uint8_t zero4[4] = {0, 0, 0, 0};
    const uint8_t *in[5] = {zero4, (const uint8_t *)env, (const uint8_t *)"/", (const uint8_t *)name,
                            (const uint8_t *)mode};
    const uint32_t in_n[5] = {4u, (uint32_t)strlen(env) + 1u, 2u, (uint32_t)strlen(name) + 1u,
                              (uint32_t)strlen(mode) + 1u};
    const uint32_t out_n[1] = {4u};
    const int32_t rc = qsh_rpc_std(d, (19u << 24) | (5u << 16) | (1u << 8), in, in_n, 5, out_n, 1);
    if (rc == SSR_OK && fd) {
        const uint8_t *o = qsh_out_buf(d, 0);
        *fd = o ? qsh_le32(o) : 0u;
    }
    return rc;
}

static int32_t qsh_rpc_open_iface(QshRpcDsp *d, const char *name, uint32_t *handle)
{
    uint8_t zero4[4] = {0, 0, 0, 0};
    const uint8_t *in[2] = {zero4, (const uint8_t *)name};
    const uint32_t in_n[2] = {4u, (uint32_t)strlen(name) + 1u};
    const uint32_t out_n[2] = {8u, 8u};
    const int32_t rc = qsh_rpc_raw(d, 0u, (0u << 24) | (2u << 16) | (2u << 8), in, in_n, 2, out_n, 2);
    if (rc == SSR_OK && handle) {
        const uint8_t *o = qsh_out_buf(d, 0);
        *handle = o ? qsh_le32(o) : 0u;
    }
    return rc;
}

static int32_t qsh_rpc_mem(QshRpcDsp *d, uint32_t rflags, uint32_t bytes, uint32_t *dsp_pa)
{
    uint8_t mem_in[32];
    memset(mem_in, 0, sizeof mem_in);
    qsh_put32(mem_in + 8, rflags);
    qsh_put64(mem_in + 24, bytes);
    const uint8_t *in[1] = {mem_in};
    const uint32_t in_n[1] = {32u};
    const uint32_t out_n[1] = {16u};
    const int32_t rc = qsh_rpc_raw(d, 2u, (2u << 24) | (1u << 16) | (1u << 8), in, in_n, 1, out_n, 1);
    if (rc == SSR_OK && dsp_pa) {
        const uint8_t *o = qsh_out_buf(d, 0);
        *dsp_pa = o ? qsh_le32(o + 8) : 0u;
    }
    return rc;
}

static void qsh_test_rpc(void)
{
    static const QshPackFile rfiles[] = {
        {"/vendor", 0, 0, SSP_DIRECTORY},
        {"/vendor/etc", 0, 0, SSP_DIRECTORY},
        {"/vendor/etc/sensors", 0, 0, SSP_DIRECTORY},
        {"/vendor/etc/sensors/config", 0, 0, SSP_DIRECTORY},
        {"/vendor/etc/sensors/config/test.json", "{\"a\":1}", 7, 0},
    };
    static uint8_t pack[4096];
    static uint8_t arena[SSR_ARENA_BYTES];
    static uint8_t bounce[SSR_BOUNCE];
    static uint8_t pool[4u << 20];
    static SsrCore core;
    QshRpcPool memory = {pool, 0, (uint32_t)sizeof pool};
    QshRpcDsp d;
    const uint32_t plen = qsh_pack_build(pack, (uint32_t)sizeof pack, rfiles,
                                         (unsigned)(sizeof rfiles / sizeof rfiles[0]));
    CHECK(plen > 0);
    qsh_rpc_start(&d, &core, arena, bounce, &memory, pack, plen, SsrPackOk);
    CHECK_EQ(core.status.stage, SsrStListen);
    CHECK_EQ(d.kind_count, 5u);
    CHECK_EQ(d.kinds[0], (uint32_t)QshKindAttach);
    CHECK_EQ(d.kinds[1], (uint32_t)QshKindOpen);
    CHECK_EQ(d.kinds[2], (uint32_t)QshKindRegister);
    CHECK_EQ(d.kinds[3], (uint32_t)QshKindClose);
    CHECK_EQ(d.kinds[4], (uint32_t)QshKindInit2);
    CHECK_EQ(d.sends, 5u);
    CHECK_EQ(d.bad_msg, 0u);
    CHECK_EQ(d.attach_pid, 0u);
    CHECK_EQ(d.attach_proc, 4242u);
    CHECK_EQ(d.open_pid, 4242u);
    CHECK_EQ(d.open_name_ok, 1);
    CHECK_EQ(core.status.attaches, 1u);

    const char reg_dir[] = "/mnt/vendor/persist/sensors/registry/registry";
    const char soc_path[] = "/sys/devices/soc0/hw_platform";
    const char pack_path[] = "/vendor/etc/sensors/config/test.json";
    uint32_t mode = 0, fd = 0, got = 0;
    uint8_t buf[32];

    /* seeded defaults (absent from the pack) + a pack file read end to end */
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK_EQ(mode, 040755u);
    CHECK_EQ(core.status.stage, SsrStServing);
    CHECK_EQ(qsh_rpc_open_file(&d, pack_path, "r", &fd), SSR_OK);
    CHECK(fd >= 16u);
    CHECK_EQ(qsh_rpc_read_file(&d, fd, 7u, buf, &got), SSR_OK);
    CHECK_EQ(got, 7u);
    CHECK(memcmp(buf, "{\"a\":1}", 7u) == 0);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    CHECK_EQ(qsh_rpc_open_file(&d, soc_path, "r", &fd), SSR_OK);
    got = 0;
    CHECK_EQ(qsh_rpc_read_file(&d, fd, 4u, buf, &got), SSR_OK);
    CHECK_EQ(got, 4u);
    CHECK(memcmp(buf, "MTP\n", 4u) == 0);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);

    /* unknown file: EFAILED and the first missing path recorded */
    const uint32_t missing_before = core.status.missing;
    CHECK_EQ(qsh_rpc_open_file(&d, "/vendor/etc/sensors/config/missing.json", "r", &fd), SSR_EFAILED);
    CHECK_EQ(core.status.missing, missing_before + 1u);
    CHECK(strstr(core.status.note, "missing.json") != 0);

    /* remotectl open: apps_std / apps_mem map to handles 1/2, anything else is -5 */
    uint32_t iface = 0;
    CHECK_EQ(qsh_rpc_open_iface(&d, "no_such_interface", &iface), -5);
    CHECK_EQ(qsh_rpc_open_iface(&d, "apps_std", &iface), SSR_OK);
    CHECK_EQ(iface, 1u);
    CHECK_EQ(qsh_rpc_open_iface(&d, "apps_mem", &iface), SSR_OK);
    CHECK_EQ(iface, 2u);

    /* relative fopen_with_env resolves through ADSP_LIBRARY_PATH; write modes are refused */
    CHECK_EQ(qsh_rpc_open_env(&d, "ADSP_LIBRARY_PATH", "test.json", "r", &fd), SSR_OK);
    CHECK(fd >= 16u);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    const uint32_t refused_before = core.status.refused;
    CHECK_EQ(qsh_rpc_open_env(&d, "ADSP_LIBRARY_PATH", "test.json", "w", &fd), SSR_EUNSUPPORTED);
    CHECK_EQ(core.status.refused, refused_before + 1u);

    /* writable RAM overlay for the persist registry (never the pack) */
    const char reg_file[] = "/mnt/vendor/persist/sensors/registry/registry/test_reg";
    CHECK_EQ(qsh_rpc_open_file(&d, reg_file, "w", &fd), SSR_OK);
    CHECK_EQ(qsh_rpc_write_file(&d, fd, "reg=1", 5u), SSR_OK);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    CHECK_EQ(qsh_rpc_open_file(&d, reg_file, "r", &fd), SSR_OK);
    got = 0;
    CHECK_EQ(qsh_rpc_read_file(&d, fd, 5u, buf, &got), SSR_OK);
    CHECK_EQ(got, 5u);
    CHECK(memcmp(buf, "reg=1", 5u) == 0);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    int found = 0;
    CHECK_EQ(qsh_rpc_exists(&d, reg_file, &found), SSR_OK);
    CHECK_EQ(found, 1);
    CHECK_EQ(qsh_rpc_exists(&d, pack_path, &found), SSR_OK);
    CHECK_EQ(found, 1);
    CHECK_EQ(qsh_rpc_exists(&d, "/vendor/etc/sensors/config/nope.json", &found), SSR_OK);
    CHECK_EQ(found, 0);

    /* apps_mem map64: pages come from the arena heap; bad flags / over-quota are ENOMEMORY */
    uint32_t dsp_pa = 0;
    CHECK_EQ(core.status.heap_used, 0u);
    CHECK_EQ(qsh_rpc_mem(&d, 0x1000u, 0x2000u, &dsp_pa), SSR_OK);
    CHECK_EQ(core.status.heap_used, 0x2000u);
    CHECK_EQ(dsp_pa, 0x12345000u);
    CHECK_EQ(d.kind_tally[QshKindMmap], 1u);
    CHECK_EQ(qsh_rpc_mem(&d, 0x1000u, 0x600000u, &dsp_pa), SSR_ENOMEMORY);
    CHECK_EQ(core.status.heap_used, 0x2000u);
    CHECK_EQ(qsh_rpc_mem(&d, 0x0u, 0x1000u, &dsp_pa), SSR_ENOMEMORY);

    /* a response carrying another PD byte in its context is dropped (stray), the matching one still answers */
    const uint32_t stray_before_wrong = core.stray;
    d.inject_wrong_pd = 1;
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK(core.stray >= stray_before_wrong + 1u);
    CHECK_EQ(core.rx_dropped, 0u);

    /* GLINK bounce: the session is forgotten, defaults re-seeded from the same pack */
    ssr_core_channel(&core, 0);
    ssr_core_step(&core);
    CHECK_EQ(core.status.stage, SsrStChannel);
    ssr_core_channel(&core, 1);
    for (int i = 0; i < 20 && core.status.stage != SsrStListen; ++i) ssr_core_step(&core);
    CHECK_EQ(core.status.stage, SsrStListen);
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK_EQ(mode, 040755u);
    CHECK_EQ(qsh_rpc_open_file(&d, soc_path, "r", &fd), SSR_OK);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    CHECK_EQ(qsh_rpc_open_file(&d, pack_path, "r", &fd), SSR_OK);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);

    /* stray before and after the real response: both counted, zero drops */
    const uint32_t stray_before = core.stray;
    d.inject_stray_before = 1;
    d.inject_stray_after = 1;
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK(core.stray >= stray_before + 2u);
    CHECK_EQ(core.rx_dropped, 0u);

    /* the rx ring wraps cleanly across more than SSR_RX_SLOTS calls */
    int wrap_ok = 1;
    for (unsigned i = 0; i < SSR_RX_SLOTS + 8u; ++i) {
        if (qsh_rpc_stat(&d, reg_dir, &mode) != SSR_OK) {
            wrap_ok = 0;
            break;
        }
    }
    CHECK_EQ(wrap_ok, 1);
    CHECK_EQ(core.rx_dropped, 0u);

    /* absent pack: seed_runtime_defaults alone provides soc0 + the persist registry directory */
    memory.used = 0;
    qsh_rpc_start(&d, &core, arena, bounce, &memory, 0, 0, SsrPackAbsent);
    CHECK_EQ(core.status.stage, SsrStListen);
    CHECK_EQ(core.pack.count, 0u);
    CHECK_EQ(d.kind_count, 5u);
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK_EQ(mode, 040755u);
    CHECK_EQ(qsh_rpc_open_file(&d, soc_path, "r", &fd), SSR_OK);
    got = 0;
    CHECK_EQ(qsh_rpc_read_file(&d, fd, 4u, buf, &got), SSR_OK);
    CHECK_EQ(got, 4u);
    CHECK(memcmp(buf, "MTP\n", 4u) == 0);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);
    CHECK_EQ(qsh_rpc_open_file(&d, pack_path, "r", &fd), SSR_EFAILED);
    CHECK_EQ(qsh_rpc_open_file(&d, reg_file, "w", &fd), SSR_OK);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);

    ssr_core_channel(&core, 0);
    ssr_core_step(&core);
    CHECK_EQ(core.status.stage, SsrStChannel);
    ssr_core_channel(&core, 1);
    for (int i = 0; i < 20 && core.status.stage != SsrStListen; ++i) ssr_core_step(&core);
    CHECK_EQ(core.status.stage, SsrStListen);
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK_EQ(mode, 040755u);
    CHECK_EQ(qsh_rpc_open_file(&d, soc_path, "r", &fd), SSR_OK);
    CHECK_EQ(qsh_rpc_close_file(&d, fd), SSR_OK);

    const uint32_t stray_before2 = core.stray;
    d.inject_stray_before = 1;
    d.inject_stray_after = 1;
    CHECK_EQ(qsh_rpc_stat(&d, reg_dir, &mode), SSR_OK);
    CHECK(core.stray >= stray_before2 + 2u);
    CHECK_EQ(core.rx_dropped, 0u);
    int wrap_ok2 = 1;
    for (unsigned i = 0; i < SSR_RX_SLOTS + 8u; ++i) {
        if (qsh_rpc_stat(&d, reg_dir, &mode) != SSR_OK) {
            wrap_ok2 = 0;
            break;
        }
    }
    CHECK_EQ(wrap_ok2, 1);
    CHECK_EQ(core.rx_dropped, 0u);
}
#endif

static void test_core_rate_and_conn(void)
{
    NuwaSnsConfig cfg;
    DecodedRequest r;
    uint16_t txn = 0;
    const NspSuid sa = {0x11, 0x22};
    const uint32_t wide[] = {fb(10.0f), fb(200.0f)};

    /* Two published rates are a continuous range: 25 Hz stays 25 Hz instead of jumping to 200. */
    accel_only(&cfg);
    cfg.motion_hz = 0;
    Hub h;
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 1, 1);
    complete_lookup(&h, "accel", &sa);
    txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    send_attrs(&h, &sa, txn, "accel", 1, NSP_STREAM_STREAMING, wide, 2);
    nuwa_sns_core_demand(&h.core, NSK_ACCEL, 40000);
    txn = expect_request(&h, &sa, NSP_MSG_SENSOR_CONFIG);
    CHECK_EQ(hub_sent(&h, &txn, &r), 0);
    CHECK_EQ(r.payload_length, 5);
    CHECK_EQ(r.payload[0], 0x0d);
    CHECK_EQ(get32t(r.payload + 1), fb(25.0f));
    CHECK(get32t(r.payload + 1) != fb(200.0f));

    /* Compass rotv is capped at 50 Hz inside a [1, 400] range, and a menu entirely above 50 Hz falls back to its low rate. */
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.motion_hz = 0;
    cfg.log = 0;
    cfg.compass = 1;
    cfg.hid_mask = 0;
    cfg.type[NSK_ACCEL][0] = 0;
    cfg.type[NSK_GYRO][0] = 0;
    cfg.type[NSK_LIGHT][0] = 0;
    cfg.type[NSK_PROX][0] = 0;
    cfg.type[NSK_MAGCAL][0] = 0;
    const NspSuid sr = {0x33, 0x44};
    const uint32_t rotv_range[] = {fb(1.0f), fb(400.0f)};
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 1, 1);
    complete_lookup(&h, "rotv", &sr);
    txn = expect_request(&h, &sr, NSP_MSG_ATTR_REQ);
    send_attrs(&h, &sr, txn, "rotv", 1, NSP_STREAM_STREAMING, rotv_range, 2);
    txn = expect_request(&h, &sr, NSP_MSG_SENSOR_CONFIG);
    CHECK_EQ(hub_sent(&h, &txn, &r), 0);
    CHECK_EQ(get32t(r.payload + 1), fb(50.0f));

    const uint32_t rotv_high[] = {fb(100.0f), fb(200.0f), fb(400.0f)};
    hub_init(&h, &cfg);
    nuwa_sns_core_server(&h.core, 1, 3, 0x100, 1, 1);
    complete_lookup(&h, "rotv", &sr);
    txn = expect_request(&h, &sr, NSP_MSG_ATTR_REQ);
    send_attrs(&h, &sr, txn, "rotv", 1, NSP_STREAM_STREAMING, rotv_high, 3);
    txn = expect_request(&h, &sr, NSP_MSG_SENSOR_CONFIG);
    CHECK_EQ(hub_sent(&h, &txn, &r), 0);
    CHECK_EQ(get32t(r.payload + 1), fb(100.0f));

    /* With send_conn, lookup stays on conn 0 and two sensor ATTR requests can be in flight together. */
    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.motion_hz = 25;
    cfg.log = 0;
    cfg.hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO;
    cfg.type[NSK_LIGHT][0] = 0;
    cfg.type[NSK_PROX][0] = 0;
    hub_init(&h, &cfg);
    h.ops.send_conn = hub_send_conn;
    nuwa_sns_core_server(&h.core, 1, 4, 0x100, 1, 1);
    CHECK_EQ(h.tx_conn[0], 0u);
    reply_lookup(&h, "accel");
    CHECK_EQ(h.tx_conn[h.tx_count - 1], 0u);
    reply_lookup(&h, "gyro");
    const NspSuid sg = {0x55, 0x66};
    hub_suid_event(&h, "accel", &sa);
    CHECK_EQ(h.tx_conn[h.tx_count - 1], 1u + NSK_ACCEL);
    txn = expect_request(&h, &sa, NSP_MSG_ATTR_REQ);
    hub_suid_event(&h, "gyro", &sg);
    CHECK_EQ(h.tx_conn[h.tx_count - 1], 1u + NSK_GYRO);
    CHECK(h.core.conn[1u + NSK_ACCEL].pending);
    CHECK(h.core.conn[1u + NSK_GYRO].pending);
    uint8_t buf[32];
    const uint32_t n = build_response_qmi(buf, sizeof buf, txn, 0, 0, 0);
    nuwa_sns_core_receive_conn(&h.core, 1u + NSK_ACCEL, buf, n);
    CHECK(!h.core.conn[1u + NSK_ACCEL].pending);
    CHECK(h.core.conn[1u + NSK_GYRO].pending);
}

int main(int argc, char **argv)
{
    const char *pack = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--pack") == 0 && i + 1 < argc) {
            pack = argv[++i];
        } else {
            printf("FAIL nuwa sensors host: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }
    const char *qsh_note = "";
#ifdef NUWA_SENSORS_QSH_RPC
    qsh_note = ", qsh";
#endif
    test_proto();
    test_hid();
    test_mode_decode();
    test_compass_basic();
    test_pack_rpc();
    test_ring();
    test_orientation();
    test_core_basic();
    test_core_proximity_hid();
    test_core_magnetometer();
    test_core_modes_and_demands();
    test_core_errors();
    test_core_rate_and_conn();
    test_report_without_suid();
    test_lookup_per_kind();
    test_qrtr_client_ports();
    test_qrtr_sensor();
#ifdef NUWA_SENSORS_KIT_INTEROP
    test_kit_interop();
#endif
#ifdef NUWA_SENSORS_QSH_RPC
    qsh_test_pack();
    if (pack) qsh_test_pack_file(pack);
    else printf("SKIP nuwa sensors qsh pack: no --pack given\n");
    qsh_test_rpc();
#else
    (void)pack;
    if (pack) printf("SKIP nuwa sensors qsh pack: QSH RPC sources not compiled in\n");
#endif
    if (g_failures) {
        printf("FAIL nuwa sensors host: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
#ifdef NUWA_SENSORS_KIT_INTEROP
    printf("PASS nuwa sensors host: %d checks (protocol, float, axes, hid, kit, pack, rpc, orientation, core, qrtr, ring%s)\n", g_checks, qsh_note);
#else
    printf("PASS nuwa sensors host: %d checks (protocol, float, axes, hid, pack, rpc, orientation, core, qrtr, ring%s)\n", g_checks, qsh_note);
#endif
    return 0;
}
