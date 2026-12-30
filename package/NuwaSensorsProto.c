/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Qualcomm sensor client service wire helpers: see NuwaSensorsProto.h. */
#include "NuwaSensorsProto.h"

const NspSuid nsp_suid_lookup = {0xababababababababull, 0xababababababababull};

int nsp_suid_equal(const NspSuid *a, const NspSuid *b)
{
    return a && b && a->low == b->low && a->high == b->high;
}

static uint16_t le16(const uint8_t *p) {return (uint16_t)(p[0] | (uint16_t)p[1] << 8);}
static uint32_t le32(const uint8_t *p) {return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16;}
static uint64_t le64(const uint8_t *p) {return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;}
static void put16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);}

/* ---- protobuf encoder ---- */
void nsp_out_init(NspOut *o, uint8_t *buf, uint32_t cap)
{
    o->buf = buf;
    o->cap = buf ? cap : 0;
    o->len = 0;
    o->overflow = 0;
}

static void out_byte(NspOut *o, uint8_t value)
{
    if (o->overflow || o->len >= o->cap) {o->overflow = 1; return;}
    o->buf[o->len++] = value;
}

static unsigned varint_size(uint64_t value)
{
    unsigned n = 1;
    while (value >= 0x80) {value >>= 7; ++n;}
    return n;
}

static void out_varint(NspOut *o, uint64_t value)
{
    while (value >= 0x80) {
        out_byte(o, (uint8_t)(value | 0x80));
        value >>= 7;
    }
    out_byte(o, (uint8_t)value);
}

void nsp_put_tag(NspOut *o, uint32_t field, uint32_t wire)
{
    out_varint(o, (uint64_t)field << 3 | (wire & 7u));
}

void nsp_put_varint(NspOut *o, uint32_t field, uint64_t value)
{
    nsp_put_tag(o, field, NSP_VARINT);
    out_varint(o, value);
}

void nsp_put_int(NspOut *o, uint32_t field, int64_t value)
{
    nsp_put_tag(o, field, NSP_VARINT);
    out_varint(o, (uint64_t)value);   /* two's complement: a negative int32/enum is ten bytes */
}

void nsp_put_fixed32(NspOut *o, uint32_t field, uint32_t value)
{
    nsp_put_tag(o, field, NSP_I32);
    for (unsigned i = 0; i < 4; ++i) out_byte(o, (uint8_t)(value >> (8 * i)));
}

void nsp_put_fixed64(NspOut *o, uint32_t field, uint64_t value)
{
    nsp_put_tag(o, field, NSP_I64);
    for (unsigned i = 0; i < 8; ++i) out_byte(o, (uint8_t)(value >> (8 * i)));
}

void nsp_put_bytes(NspOut *o, uint32_t field, const void *data, uint32_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    nsp_put_tag(o, field, NSP_LEN);
    out_varint(o, length);
    if (!bytes && length) {o->overflow = 1; return;}
    for (uint32_t i = 0; i < length; ++i) out_byte(o, bytes[i]);
}

void nsp_put_string(NspOut *o, uint32_t field, const char *text)
{
    uint32_t n = 0;
    while (text && text[n] && n < 0xffffu) ++n;
    nsp_put_bytes(o, field, text, n);
}

uint32_t nsp_out_begin(NspOut *o, uint32_t field)
{
    nsp_put_tag(o, field, NSP_LEN);
    const uint32_t mark = o->len;
    out_byte(o, 0);   /* the length, one byte for now */
    return o->overflow ? 0xffffffffu : mark;
}

void nsp_out_end(NspOut *o, uint32_t mark)
{
    if (o->overflow || mark == 0xffffffffu || mark >= o->len) {o->overflow = 1; return;}
    const uint32_t length = o->len - mark - 1;
    const unsigned need = varint_size(length);
    if (need > 1) {
        const uint32_t extra = need - 1;
        if (o->len + extra > o->cap) {o->overflow = 1; return;}
        for (uint32_t i = o->len; i > mark + 1; --i) o->buf[i - 1 + extra] = o->buf[i - 1];
        o->len += extra;
    }
    uint64_t value = length;
    for (unsigned i = 0; i < need; ++i) {
        o->buf[mark + i] = (uint8_t)((value & 0x7fu) | (i + 1 < need ? 0x80u : 0));
        value >>= 7;
    }
}

uint32_t nsp_out_len(const NspOut *o)
{
    return o->overflow ? 0 : o->len;
}

/* ---- protobuf decoder ---- */
void nsp_in_init(NspIn *in, const uint8_t *data, uint32_t length)
{
    in->p = data;
    in->end = data ? data + length : data;
    in->error = 0;
}

static int in_fail(NspIn *in)
{
    in->error = 1;
    return -1;
}

static int in_varint(NspIn *in, uint64_t *value)
{
    uint64_t v = 0;
    for (unsigned shift = 0; shift < 70; shift += 7) {
        if (in->p >= in->end) return in_fail(in);
        const uint8_t b = *in->p++;
        if (shift == 63 && b > 1) return in_fail(in);   /* more than 64 bits */
        v |= (uint64_t)(b & 0x7fu) << shift;
        if (!(b & 0x80u)) {*value = v; return 0;}
    }
    return in_fail(in);
}

int nsp_next(NspIn *in, uint32_t *field, uint32_t *wire)
{
    uint64_t tag = 0;
    if (in->error) return -1;
    if (in->p >= in->end) return 0;
    if (in_varint(in, &tag)) return -1;
    if (tag >> 3 == 0 || tag >> 3 > 0x1fffffffu) return in_fail(in);
    *field = (uint32_t)(tag >> 3);
    *wire = (uint32_t)(tag & 7u);
    return 1;
}

int nsp_varint_value(NspIn *in, uint32_t wire, uint64_t *value)
{
    if (wire != NSP_VARINT) return in_fail(in);
    return in_varint(in, value);
}

int nsp_fixed32_value(NspIn *in, uint32_t wire, uint32_t *value)
{
    if (wire != NSP_I32 || in->end - in->p < 4) return in_fail(in);
    *value = (uint32_t)in->p[0] | (uint32_t)in->p[1] << 8 | (uint32_t)in->p[2] << 16 | (uint32_t)in->p[3] << 24;
    in->p += 4;
    return 0;
}

int nsp_fixed64_value(NspIn *in, uint32_t wire, uint64_t *value)
{
    if (wire != NSP_I64 || in->end - in->p < 8) return in_fail(in);
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) v |= (uint64_t)in->p[i] << (8 * i);
    *value = v;
    in->p += 8;
    return 0;
}

int nsp_bytes_value(NspIn *in, uint32_t wire, const uint8_t **data, uint32_t *length)
{
    uint64_t n = 0;
    if (wire != NSP_LEN || in_varint(in, &n)) return in_fail(in);
    if (n > (uint64_t)(in->end - in->p)) return in_fail(in);
    *data = in->p;
    *length = (uint32_t)n;
    in->p += n;
    return 0;
}

int nsp_skip(NspIn *in, uint32_t wire)
{
    uint64_t v = 0;
    const uint8_t *data = 0;
    uint32_t n = 0;
    switch (wire) {
    case NSP_VARINT: return in_varint(in, &v);
    case NSP_I64: if (in->end - in->p < 8) return in_fail(in); in->p += 8; return 0;
    case NSP_I32: if (in->end - in->p < 4) return in_fail(in); in->p += 4; return 0;
    case NSP_LEN: return nsp_bytes_value(in, wire, &data, &n);
    default: return in_fail(in);   /* groups (3, 4) and reserved wire types */
    }
}

int nsp_fixed32_values(NspIn *in, uint32_t wire, uint32_t *out, unsigned max, unsigned *count, unsigned *more)
{
    uint32_t value = 0;
    if (wire == NSP_I32) {
        if (nsp_fixed32_value(in, wire, &value)) return -1;
        if (*count < max) out[(*count)++] = value;
        else if (more) (*more)++;
        return 0;
    }
    const uint8_t *data = 0;
    uint32_t n = 0;
    if (wire != NSP_LEN || nsp_bytes_value(in, wire, &data, &n) || (n % 4u)) return in_fail(in);
    for (uint32_t i = 0; i < n; i += 4) {
        value = (uint32_t)data[i] | (uint32_t)data[i + 1] << 8 | (uint32_t)data[i + 2] << 16 | (uint32_t)data[i + 3] << 24;
        if (*count < max) out[(*count)++] = value;
        else if (more) (*more)++;
    }
    return 0;
}

/* ---- SSC requests ---- */
uint32_t nsp_build_suid_req(uint8_t *out, uint32_t cap, const char *data_type, int register_updates, int default_only)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    nsp_put_string(&o, 1, data_type ? data_type : "");   /* required, even when empty (every type) */
    nsp_put_varint(&o, 2, register_updates ? 1u : 0u);
    nsp_put_varint(&o, 3, default_only ? 1u : 0u);
    return nsp_out_len(&o);
}

uint32_t nsp_build_sensor_config(uint8_t *out, uint32_t cap, uint32_t rate_bits)
{
    NspOut o;
    nsp_out_init(&o, out, cap);
    nsp_put_fixed32(&o, 1, rate_bits);
    return nsp_out_len(&o);
}

uint32_t nsp_build_client_request(uint8_t *out, uint32_t cap, const NspSuid *suid, uint32_t msg_id, uint32_t delivery,
                                  const uint8_t *payload, uint32_t payload_length, int64_t batch_period_us)
{
    NspOut o;
    if (!suid) return 0;
    nsp_out_init(&o, out, cap);
    uint32_t mark = nsp_out_begin(&o, 1);                 /* suid */
    nsp_put_fixed64(&o, 1, suid->low);
    nsp_put_fixed64(&o, 2, suid->high);
    nsp_out_end(&o, mark);
    nsp_put_fixed32(&o, 2, msg_id);                       /* msg_id */
    mark = nsp_out_begin(&o, 3);                          /* susp_config: both fields required */
    nsp_put_varint(&o, 1, NSP_PROC_APSS);
    nsp_put_varint(&o, 2, delivery);
    nsp_out_end(&o, mark);
    mark = nsp_out_begin(&o, 4);                          /* request: required, even empty */
    if (batch_period_us >= 0) {
        const uint32_t batching = nsp_out_begin(&o, 1);
        nsp_put_varint(&o, 1, (uint64_t)batch_period_us);
        nsp_out_end(&o, batching);
    }
    if (payload_length) nsp_put_bytes(&o, 2, payload, payload_length);
    nsp_out_end(&o, mark);
    return nsp_out_len(&o);
}

uint32_t nsp_build_qmi_request(uint8_t *out, uint32_t cap, uint16_t transaction, const uint8_t *message, uint32_t length,
                               int jumbo)
{
    const uint32_t total = NSP_QMI_HEADER + 3 + 2 + length + (jumbo >= 0 ? 4u : 0u);
    if (!out || !message || !length || length > NSP_QMI_MAX_PAYLOAD || total > cap) return 0;
    out[0] = NSP_QMI_REQUEST;
    put16(out + 1, transaction);
    put16(out + 3, NSP_QMI_REQ);
    put16(out + 5, total - NSP_QMI_HEADER);
    out[7] = 0x01;
    put16(out + 8, length + 2);
    put16(out + 10, length);
    for (uint32_t i = 0; i < length; ++i) out[12 + i] = message[i];
    if (jumbo >= 0) {
        uint8_t *p = out + 12 + length;
        p[0] = 0x10;
        put16(p + 1, 1);
        p[3] = jumbo ? 1 : 0;
    }
    return total;
}

/* ---- QMI parsing ---- */
int nsp_qmi_parse(const uint8_t *data, uint32_t length, NspQmi *m)
{
    if (!data || !m || length < NSP_QMI_HEADER) return -1;
    m->type = data[0];
    m->transaction = le16(data + 1);
    m->message = le16(data + 3);
    m->length = le16(data + 5);
    if (m->length > length - NSP_QMI_HEADER) return -1;
    m->tlvs = data + NSP_QMI_HEADER;
    return 0;
}

const uint8_t *nsp_qmi_tlv(const NspQmi *m, uint8_t type, uint32_t *size)
{
    for (uint32_t at = 0; at + 3 <= m->length;) {
        const uint32_t n = le16(m->tlvs + at + 1);
        if (n > m->length - at - 3) return 0;
        if (m->tlvs[at] == type) {
            *size = n;
            return m->tlvs + at + 3;
        }
        at += 3 + n;
    }
    return 0;
}

int nsp_qmi_response(const NspQmi *m, NspQmiResponse *r)
{
    uint32_t n = 0;
    if (!m || !r) return -1;
    *r = (NspQmiResponse){0, 0, 0, 0, 0, 0};
    const uint8_t *result = nsp_qmi_tlv(m, 0x02, &n);
    if (!result || n < 4) return -1;
    r->result = le16(result);
    r->error = le16(result + 2);
    const uint8_t *client = nsp_qmi_tlv(m, 0x10, &n);
    if (client && n >= 8) {r->has_client = 1; r->client_id = le64(client);}
    const uint8_t *status = nsp_qmi_tlv(m, 0x11, &n);
    if (status && n >= 4) {r->has_status = 1; r->status = le32(status);}
    return 0;
}

int nsp_response_ok(const NspQmiResponse *r)
{
    return r && r->result == 0 && r->error == 0 && (!r->has_status || r->status == 0);
}

int nsp_qmi_report(const NspQmi *m, int *has_client, uint64_t *client_id, const uint8_t **message, uint32_t *length)
{
    uint32_t n = 0;
    if (!m || !has_client || !client_id || !message || !length) return -1;
    const uint8_t *client = nsp_qmi_tlv(m, 0x01, &n);
    *has_client = client && n >= 8;
    *client_id = *has_client ? le64(client) : 0;
    const uint8_t *events = nsp_qmi_tlv(m, 0x02, &n);
    if (!events || n < 2) return -1;
    const uint32_t count = le16(events);
    const uint32_t limit = m->message == NSP_QMI_JUMBO_REPORT ? NSP_QMI_MAX_JUMBO : NSP_QMI_MAX_PAYLOAD;
    if (count > n - 2 || count > limit) return -1;
    *message = events + 2;
    *length = count;
    return 0;
}

/* ---- sns_client_event_msg ---- */
static int read_suid(const uint8_t *p, uint32_t n, NspSuid *suid)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    *suid = (NspSuid){0, 0};
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 1 && wire == NSP_I64) {if (nsp_fixed64_value(&in, wire, &suid->low)) return -1;}
        else if (field == 2 && wire == NSP_I64) {if (nsp_fixed64_value(&in, wire, &suid->high)) return -1;}
        else if (nsp_skip(&in, wire)) return -1;
    }
    return r < 0 ? -1 : 0;
}

int nsp_events_open(NspEvents *e, const uint8_t *message, uint32_t length)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    if (!e || !message) return -1;
    e->has_suid = 0;
    e->suid = (NspSuid){0, 0};
    nsp_in_init(&in, message, length);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 1 && wire == NSP_LEN) {
            const uint8_t *p = 0;
            uint32_t n = 0;
            if (nsp_bytes_value(&in, wire, &p, &n) || read_suid(p, n, &e->suid)) return -1;
            e->has_suid = 1;
        } else if (nsp_skip(&in, wire)) {
            return -1;
        }
    }
    if (r < 0) return -1;
    nsp_in_init(&e->in, message, length);
    return 0;
}

int nsp_events_next(NspEvents *e, NspEvent *ev)
{
    uint32_t field = 0, wire = 0;
    int r;
    while ((r = nsp_next(&e->in, &field, &wire)) == 1) {
        if (field != 2 || wire != NSP_LEN) {
            if (nsp_skip(&e->in, wire)) return -1;
            continue;
        }
        const uint8_t *p = 0;
        uint32_t n = 0;
        if (nsp_bytes_value(&e->in, wire, &p, &n)) return -1;
        NspIn in;
        *ev = (NspEvent){0, 0, 0, 0};
        nsp_in_init(&in, p, n);
        int s;
        while ((s = nsp_next(&in, &field, &wire)) == 1) {
            if (field == 1 && wire == NSP_I32) {if (nsp_fixed32_value(&in, wire, &ev->msg_id)) return -1;}
            else if (field == 2 && wire == NSP_I64) {if (nsp_fixed64_value(&in, wire, &ev->timestamp)) return -1;}
            else if (field == 3 && wire == NSP_LEN) {if (nsp_bytes_value(&in, wire, &ev->payload, &ev->length)) return -1;}
            else if (nsp_skip(&in, wire)) return -1;
        }
        return s < 0 ? -1 : 1;
    }
    return r;
}

/* ---- event payloads ---- */
int nsp_parse_sensor_event(const uint8_t *p, uint32_t n, NspSensorEvent *ev)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    uint64_t v = 0;
    int r;
    if (!ev) return -1;
    ev->count = ev->more = 0;
    ev->status = -1;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 1 && (wire == NSP_I32 || wire == NSP_LEN)) {
            if (nsp_fixed32_values(&in, wire, ev->data, NSP_MAX_DATA, &ev->count, &ev->more)) return -1;
        } else if (field == 2 && wire == NSP_VARINT) {
            if (nsp_varint_value(&in, wire, &v)) return -1;
            ev->status = (int64_t)v;
        } else if (nsp_skip(&in, wire)) {
            return -1;
        }
    }
    return r < 0 ? -1 : 0;
}

int nsp_parse_cal_event(const uint8_t *p, uint32_t n, NspCalEvent *ev)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    uint64_t v = 0;
    int r;
    if (!ev) return -1;
    ev->bias[0] = ev->bias[1] = ev->bias[2] = 0;
    ev->count = ev->more = 0;
    ev->status = -1;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field == 1 && (wire == NSP_I32 || wire == NSP_LEN)) {
            if (nsp_fixed32_values(&in, wire, ev->bias, 3u, &ev->count, &ev->more)) return -1;
        } else if (field == 4 && wire == NSP_VARINT) {
            if (nsp_varint_value(&in, wire, &v)) return -1;
            ev->status = (int64_t)v;
        } else if (nsp_skip(&in, wire)) {
            return -1;
        }
    }
    return r < 0 ? -1 : 0;
}

int nsp_parse_proximity_event(const uint8_t *p, uint32_t n, NspProximityEvent *ev)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    uint64_t v = 0;
    int r;
    if (!ev) return -1;
    ev->type = -1;
    ev->raw_adc = 0;
    ev->status = -1;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field >= 1 && field <= 3 && wire == NSP_VARINT) {
            if (nsp_varint_value(&in, wire, &v)) return -1;
            if (field == 1) ev->type = (int64_t)v;
            else if (field == 2) ev->raw_adc = v;
            else ev->status = (int64_t)v;
        } else if (nsp_skip(&in, wire)) {
            return -1;
        }
    }
    return r < 0 || (ev->type != NSP_PROXIMITY_FAR && ev->type != NSP_PROXIMITY_NEAR) ? -1 : 0;
}

static void copy_text(char *to, uint32_t size, const uint8_t *from, uint32_t n)
{
    uint32_t i = 0;
    if (!to || !size) return;
    for (; i < n && i + 1 < size; ++i) to[i] = from[i] >= 32 && from[i] < 127 ? (char)from[i] : '.';
    to[i] = 0;
}

int nsp_parse_suid_event(const uint8_t *p, uint32_t n, NspSuidEvent *ev)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    if (!ev) return -1;
    ev->data_type[0] = 0;
    ev->count = ev->more = 0;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        const uint8_t *bytes = 0;
        uint32_t size = 0;
        if (field == 1 && wire == NSP_LEN) {
            if (nsp_bytes_value(&in, wire, &bytes, &size)) return -1;
            copy_text(ev->data_type, sizeof ev->data_type, bytes, size);
        } else if (field == 2 && wire == NSP_LEN) {
            NspSuid suid;
            if (nsp_bytes_value(&in, wire, &bytes, &size) || read_suid(bytes, size, &suid)) return -1;
            if (ev->count < NSP_MAX_SUIDS) ev->suid[ev->count++] = suid;
            else ev->more++;
        } else if (nsp_skip(&in, wire)) {
            return -1;
        }
    }
    return r < 0 ? -1 : 0;
}

/* sns_std_attr_value {repeated data {oneof: 1 subtype, 2 str, 3 flt, 4 sint, 5 boolean}} */
typedef struct {
    uint32_t kind;
    const uint8_t *bytes;
    uint32_t size;
    uint32_t flt;
    int64_t sint;
} AttrDatum;

static int attr_values(const uint8_t *p, uint32_t n, AttrDatum *out, unsigned max, unsigned *count)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    *count = 0;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field != 1 || wire != NSP_LEN) {
            if (nsp_skip(&in, wire)) return -1;
            continue;
        }
        const uint8_t *data = 0;
        uint32_t size = 0;
        if (nsp_bytes_value(&in, wire, &data, &size)) return -1;
        AttrDatum d = {0, 0, 0, 0, 0};
        NspIn one;
        nsp_in_init(&one, data, size);
        int s;
        while ((s = nsp_next(&one, &field, &wire)) == 1) {
            uint64_t v = 0;
            if ((field == 1 || field == 2) && wire == NSP_LEN) {if (nsp_bytes_value(&one, wire, &d.bytes, &d.size)) return -1;}
            else if (field == 3 && wire == NSP_I32) {if (nsp_fixed32_value(&one, wire, &d.flt)) return -1;}
            else if (field == 4 && wire == NSP_I64) {if (nsp_fixed64_value(&one, wire, &v)) return -1; d.sint = (int64_t)v;}
            else if (field == 5 && wire == NSP_VARINT) {if (nsp_varint_value(&one, wire, &v)) return -1; d.sint = v != 0;}
            else {if (nsp_skip(&one, wire)) return -1; continue;}
            d.kind = field;
        }
        if (s < 0) return -1;
        if (d.kind && *count < max) out[(*count)++] = d;
    }
    return r < 0 ? -1 : 0;
}

void nsp_attrs_clear(NspAttrs *a)
{
    uint8_t *b = (uint8_t *)a;
    for (uint32_t i = 0; i < sizeof *a; ++i) b[i] = 0;
    a->available = a->physical = a->dri = -1;
    a->version = a->stream_type = a->fifo_size = a->hw_id = -1;
}

static void attribute(NspAttrs *a, int64_t id, const uint8_t *value, uint32_t size)
{
    AttrDatum d[NSP_MAX_RATES];
    unsigned n = 0;
    if (attr_values(value, size, d, NSP_MAX_RATES, &n) || !n) return;
    a->seen++;
    switch (id) {
    case NSP_ATTR_NAME: if (d[0].kind == 2) copy_text(a->name, sizeof a->name, d[0].bytes, d[0].size); break;
    case NSP_ATTR_VENDOR: if (d[0].kind == 2) copy_text(a->vendor, sizeof a->vendor, d[0].bytes, d[0].size); break;
    case NSP_ATTR_TYPE: if (d[0].kind == 2) copy_text(a->type, sizeof a->type, d[0].bytes, d[0].size); break;
    case NSP_ATTR_API: if (d[0].kind == 2) copy_text(a->api, sizeof a->api, d[0].bytes, d[0].size); break;
    case NSP_ATTR_AVAILABLE: if (d[0].kind == 5) a->available = (int)d[0].sint; break;
    case NSP_ATTR_PHYSICAL_SENSOR: if (d[0].kind == 5) a->physical = (int)d[0].sint; break;
    case NSP_ATTR_DRI: if (d[0].kind == 5) a->dri = (int)d[0].sint; break;
    case NSP_ATTR_VERSION: if (d[0].kind == 4) a->version = d[0].sint; break;
    case NSP_ATTR_STREAM_TYPE: if (d[0].kind == 4) a->stream_type = d[0].sint; break;
    case NSP_ATTR_FIFO_SIZE: if (d[0].kind == 4) a->fifo_size = d[0].sint; break;
    case NSP_ATTR_HW_ID: if (d[0].kind == 4) a->hw_id = d[0].sint; break;
    case NSP_ATTR_RATES:
        a->rate_count = 0;
        for (unsigned i = 0; i < n; ++i)
            if (d[i].kind == 3 && a->rate_count < NSP_MAX_RATES) a->rates[a->rate_count++] = d[i].flt;
        break;
    default:
        break;
    }
}

int nsp_parse_attr_event(const uint8_t *p, uint32_t n, NspAttrs *a)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    if (!a) return -1;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        if (field != 1 || wire != NSP_LEN) {
            if (nsp_skip(&in, wire)) return -1;
            continue;
        }
        const uint8_t *attr = 0;
        uint32_t size = 0;
        if (nsp_bytes_value(&in, wire, &attr, &size)) return -1;
        NspIn one;
        int64_t id = -1;
        const uint8_t *value = 0;
        uint32_t value_size = 0;
        int s;
        nsp_in_init(&one, attr, size);
        while ((s = nsp_next(&one, &field, &wire)) == 1) {
            uint64_t v = 0;
            if (field == 1 && wire == NSP_VARINT) {if (nsp_varint_value(&one, wire, &v)) return -1; id = (int64_t)v;}
            else if (field == 2 && wire == NSP_LEN) {if (nsp_bytes_value(&one, wire, &value, &value_size)) return -1;}
            else if (nsp_skip(&one, wire)) return -1;
        }
        if (s < 0) return -1;
        if (id >= 0 && value) attribute(a, id, value, value_size);
    }
    return r < 0 ? -1 : 0;
}

int nsp_parse_error_event(const uint8_t *p, uint32_t n, int64_t *error)
{
    NspIn in;
    uint32_t field = 0, wire = 0;
    int r;
    if (!error) return -1;
    *error = -1;
    nsp_in_init(&in, p, n);
    while ((r = nsp_next(&in, &field, &wire)) == 1) {
        uint64_t v = 0;
        if (field == 1 && wire == NSP_VARINT) {if (nsp_varint_value(&in, wire, &v)) return -1; *error = (int64_t)v;}
        else if (nsp_skip(&in, wire)) return -1;
    }
    return r < 0 ? -1 : 0;
}

/* ---- integer-only float conversions ---- */
#define NSP_INT64_TOP 0x7fffffffffffffffll

static int64_t clamp64(int64_t v, int64_t lo, int64_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

int64_t nsp_f32_scale(uint32_t bits, int64_t num, int64_t den, int shift, int64_t lo, int64_t hi)
{
    const uint32_t exponent = (bits >> 23) & 0xffu, fraction = bits & 0x7fffffu;
    const int negative = (int)(bits >> 31) ^ (num < 0);
    if (den <= 0) return clamp64(0, lo, hi);
    if (exponent == 0xff) return fraction ? clamp64(0, lo, hi) : (negative ? lo : hi);
    uint64_t mant = exponent ? (fraction | 0x800000u) : fraction;
    int power = (exponent ? (int)exponent - 150 : -149) + shift;
    const uint64_t magnitude_num = num < 0 ? (uint64_t)0 - (uint64_t)num : (uint64_t)num;
    if (!mant || !magnitude_num) return clamp64(0, lo, hi);
    uint64_t product = mant * magnitude_num;
    uint64_t result;
    if (power >= 0) {
        if (power > 62 || product > ((uint64_t)NSP_INT64_TOP >> power)) return negative ? lo : hi;
        product <<= power;
        result = (product + (uint64_t)den / 2) / (uint64_t)den;
    } else {
        int k = -power;
        if (k > 62) return clamp64(0, lo, hi);
        if (k > 31) {
            const int drop = k - 31;
            product = (product + ((uint64_t)1 << (drop - 1))) >> drop;
            k = 31;
        }
        const uint64_t divisor = (uint64_t)den << k;
        result = (product + divisor / 2) / divisor;
    }
    if (result > (uint64_t)NSP_INT64_TOP) return negative ? lo : hi;
    const int64_t value = negative ? -(int64_t)result : (int64_t)result;
    return clamp64(value, lo, hi);
}

uint32_t nsp_f32_from_ratio(uint64_t num, uint64_t den)
{
    if (!num || !den || num >> 32 || den >> 32) return 0;
    int e = 0;
    while (num < (den << 23)) {num <<= 1; e--;}
    while (num >= (den << 24)) {den <<= 1; e++;}
    uint64_t q = num / den;
    const uint64_t r = num % den;
    if (2 * r > den || (2 * r == den && (q & 1))) q++;
    if (q == (1u << 24)) {q >>= 1; e++;}
    const int biased = e + 23 + 127;
    if (biased >= 0xff) return 0x7f800000u;
    if (biased <= 0) return 0;
    return (uint32_t)biased << 23 | (uint32_t)(q & 0x7fffffu);
}

int32_t nsp_f32_milli(uint32_t bits)
{
    return (int32_t)nsp_f32_scale(bits, 1000, 1, 0, -0x7fffffffll - 1, 0x7fffffffll);
}

int nsp_f32_positive(uint32_t bits)
{
    return !(bits >> 31) && ((bits >> 23) & 0xffu) != 0xffu && (bits & 0x7fffffffu) != 0;
}

int32_t nsp_f32_accel_g(uint32_t bits)
{
    return (int32_t)nsp_f32_scale(bits, -100000, NSP_STANDARD_GRAVITY_X100000, 16, -0x7fffffffll - 1, 0x7fffffffll);
}

int32_t nsp_f32_fixed(uint32_t bits)
{
    return (int32_t)nsp_f32_scale(bits, 1, 1, 16, -0x7fffffffll - 1, 0x7fffffffll);
}

int32_t nsp_f32_pressure_kpa(uint32_t bits)
{
    return (int32_t)nsp_f32_scale(bits, 1, 10, 16, -0x7fffffffll - 1, 0x7fffffffll);
}

uint32_t nsp_f32_lux(uint32_t bits, uint32_t permille)
{
    /* NaN/Inf never describe a light level (the SM8550 QSH ALS kit returns 0 for non-finite millilux). */
    if (((bits >> 23) & 0xffu) == 0xffu) return 0;
    return (uint32_t)nsp_f32_scale(bits, permille, 1000, 0, 0, 0x7fffffffll);
}

/* ---- axis maps ---- */
void nsp_axes_identity(NspAxes *a)
{
    if (!a) return;
    for (uint8_t i = 0; i < 3; ++i) {a->src[i] = i; a->neg[i] = 0;}
}

int nsp_axes_valid(const NspAxes *a)
{
    unsigned seen = 0;
    if (!a) return 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (a->src[i] > 2 || a->neg[i] > 1) return 0;
        seen |= 1u << a->src[i];
    }
    return seen == 7;
}

void nsp_axes_apply(const NspAxes *a, const int32_t in[3], int32_t out[3])
{
    for (unsigned i = 0; i < 3; ++i) {
        const int32_t v = in[a->src[i] % 3];
        out[i] = a->neg[i] ? (v == -0x7fffffff - 1 ? 0x7fffffff : -v) : v;
    }
}

int nsp_axes_parse(const char *text, NspAxes *accel, NspAxes *gyro, NspAxes *mag)
{
    NspAxes maps[3];
    int given[3] = {0, 0, 0};
    unsigned at = 0;
    if (!text || !accel || !gyro || !mag) return -1;
    for (unsigned i = 0; i < 3; ++i) maps[i] = *(i == 0 ? accel : i == 1 ? gyro : mag);
    while (text[at]) {
        const char which = text[at++];
        const int k = which == 'a' ? 0 : which == 'g' ? 1 : which == 'm' ? 2 : -1;
        if (k < 0 || given[k]) return -1;
        NspAxes m;
        nsp_axes_identity(&m);
        for (unsigned i = 0; i < 3; ++i) {
            const char sign = text[at], axis = sign ? text[at + 1] : 0;
            if ((sign != '+' && sign != '-') || axis < 'x' || axis > 'z') return -1;
            m.neg[i] = sign == '-';
            m.src[i] = (uint8_t)(axis - 'x');
            at += 2;
        }
        if (!nsp_axes_valid(&m)) return -1;
        maps[k] = m;
        given[k] = 1;
        if (text[at] == ',' || text[at] == '.') {
            at++;
            if (!text[at]) return -1;
        } else if (text[at]) {
            return -1;
        }
    }
    if (!given[0] && !given[1] && !given[2]) return -1;
    *accel = maps[0];
    *gyro = maps[1];
    *mag = maps[2];
    return 0;
}
