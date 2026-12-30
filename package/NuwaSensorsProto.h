/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Qualcomm sensor client service (QMI service 0x190, SSC/QSH "sns_client") wire helpers for nuwa:
 * protobuf wire format, the QMI frames and the sns_client messages, plus integer-only float
 * conversions (the kernel builds with -mgeneral-regs-only). Protocol facts are from the public
 * Qualcomm sensinghub/fastrpc interfaces; nothing here touches hardware. Host-tested by
 * package/tests/nuwa_sensors_host.c. */
#ifndef NUWA_SENSORS_PROTO_H
#define NUWA_SENSORS_PROTO_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- protobuf wire format (proto2) ---- */
enum { NSP_VARINT = 0, NSP_I64 = 1, NSP_LEN = 2, NSP_I32 = 5 };

typedef struct {
    uint8_t *buf;
    uint32_t cap, len;
    int overflow;
} NspOut;

void nsp_out_init(NspOut *o, uint8_t *buf, uint32_t cap);
void nsp_put_tag(NspOut *o, uint32_t field, uint32_t wire);
void nsp_put_varint(NspOut *o, uint32_t field, uint64_t value);
void nsp_put_int(NspOut *o, uint32_t field, int64_t value);
void nsp_put_fixed32(NspOut *o, uint32_t field, uint32_t value);
void nsp_put_fixed64(NspOut *o, uint32_t field, uint64_t value);
void nsp_put_bytes(NspOut *o, uint32_t field, const void *data, uint32_t length);
void nsp_put_string(NspOut *o, uint32_t field, const char *text);
/* Nested message: nsp_out_begin writes the tag and returns a mark for nsp_out_end. */
uint32_t nsp_out_begin(NspOut *o, uint32_t field);
void nsp_out_end(NspOut *o, uint32_t mark);
/* Encoded length, 0 after an overflow. */
uint32_t nsp_out_len(const NspOut *o);

typedef struct {
    const uint8_t *p, *end;
    int error;
} NspIn;

void nsp_in_init(NspIn *in, const uint8_t *data, uint32_t length);
/* 1 field, 0 end, -1 malformed. */
int nsp_next(NspIn *in, uint32_t *field, uint32_t *wire);
int nsp_varint_value(NspIn *in, uint32_t wire, uint64_t *value);
int nsp_fixed32_value(NspIn *in, uint32_t wire, uint32_t *value);
int nsp_fixed64_value(NspIn *in, uint32_t wire, uint64_t *value);
int nsp_bytes_value(NspIn *in, uint32_t wire, const uint8_t **data, uint32_t *length);
int nsp_skip(NspIn *in, uint32_t wire);
int nsp_fixed32_values(NspIn *in, uint32_t wire, uint32_t *out, unsigned max, unsigned *count, unsigned *more);

/* ---- QMI service 400 (sns_client) ---- */
#define NSP_QMI_SERVICE 0x190u
#define NSP_QMI_HEADER 7u
#define NSP_QMI_MAX_PAYLOAD 1000u
#define NSP_QMI_MAX_JUMBO 10240u
enum { NSP_QMI_REQUEST = 0, NSP_QMI_RESPONSE = 2, NSP_QMI_INDICATION = 4 };
enum { NSP_QMI_REQ = 0x20, NSP_QMI_REPORT = 0x21, NSP_QMI_JUMBO_REPORT = 0x22 };

enum {
    NSP_MSG_ATTR_REQ = 1, NSP_MSG_FLUSH_REQ = 2, NSP_MSG_DEBUG_REQ = 3, NSP_MSG_DISABLE_REQ = 10,
    NSP_MSG_ATTR_EVENT = 128, NSP_MSG_FLUSH_EVENT = 129, NSP_MSG_ERROR_EVENT = 130,
    NSP_MSG_SUID_REQ = 512, NSP_MSG_SUID_EVENT = 768, NSP_MSG_SUID_DONE_EVENT = 769,
    NSP_MSG_SENSOR_CONFIG = 513, NSP_MSG_ON_CHANGE_CONFIG = 514,
    NSP_MSG_SENSOR_EVENT = 1025, NSP_MSG_PROXIMITY_EVENT = 769, NSP_MSG_PROXIMITY_RECURRENT = 1031,
    NSP_MSG_CAL_EVENT = 1022, /* sns_cal_event: sns_mag_cal bias (field 1) and accuracy (field 4) */
};
enum {
    NSP_ATTR_NAME = 0, NSP_ATTR_VENDOR = 1, NSP_ATTR_TYPE = 2, NSP_ATTR_AVAILABLE = 3, NSP_ATTR_VERSION = 4,
    NSP_ATTR_API = 5, NSP_ATTR_RATES = 6, NSP_ATTR_FIFO_SIZE = 8, NSP_ATTR_DRI = 13, NSP_ATTR_STREAM_TYPE = 16,
    NSP_ATTR_HW_ID = 18, NSP_ATTR_PHYSICAL_SENSOR = 21,
};
enum { NSP_STREAM_STREAMING = 0, NSP_STREAM_ON_CHANGE = 1 };
enum { NSP_DELIVERY_WAKEUP = 0, NSP_DELIVERY_NO_WAKEUP = 1 };
enum { NSP_PROC_APSS = 1 };
enum { NSP_PROXIMITY_FAR = 0, NSP_PROXIMITY_NEAR = 1 };

typedef struct {
    uint64_t low, high;
} NspSuid;
extern const NspSuid nsp_suid_lookup;   /* the SUID sensor itself: 0xabababababababab twice */
int nsp_suid_equal(const NspSuid *a, const NspSuid *b);

/* ---- request builders (encoded length, 0 when it did not fit) ---- */
uint32_t nsp_build_suid_req(uint8_t *out, uint32_t cap, const char *data_type, int register_updates, int default_only);
uint32_t nsp_build_sensor_config(uint8_t *out, uint32_t cap, uint32_t rate_bits);
uint32_t nsp_build_client_request(uint8_t *out, uint32_t cap, const NspSuid *suid, uint32_t msg_id, uint32_t delivery,
                                  const uint8_t *payload, uint32_t payload_length, int64_t batch_period_us);
uint32_t nsp_build_qmi_request(uint8_t *out, uint32_t cap, uint16_t transaction, const uint8_t *message, uint32_t length,
                               int jumbo);

/* ---- QMI parsing ---- */
typedef struct {
    uint8_t type;
    uint16_t transaction, message;
    const uint8_t *tlvs;
    uint32_t length;
} NspQmi;
int nsp_qmi_parse(const uint8_t *data, uint32_t length, NspQmi *m);
const uint8_t *nsp_qmi_tlv(const NspQmi *m, uint8_t type, uint32_t *size);

typedef struct {
    uint16_t result, error;
    int has_client;
    uint64_t client_id;
    int has_status;
    uint32_t status;
} NspQmiResponse;
int nsp_qmi_response(const NspQmi *m, NspQmiResponse *r);
int nsp_response_ok(const NspQmiResponse *r);
int nsp_qmi_report(const NspQmi *m, int *has_client, uint64_t *client_id, const uint8_t **message, uint32_t *length);

/* ---- sns_client_event_msg ---- */
typedef struct {
    uint32_t msg_id;
    uint64_t timestamp;   /* QTimer ticks (19.2 MHz) */
    const uint8_t *payload;
    uint32_t length;
} NspEvent;

typedef struct {
    NspSuid suid;
    int has_suid;
    NspIn in;
} NspEvents;
int nsp_events_open(NspEvents *e, const uint8_t *message, uint32_t length);
/* 1 event, 0 end, -1 malformed. */
int nsp_events_next(NspEvents *e, NspEvent *ev);

/* ---- event payloads ---- */
#define NSP_MAX_DATA 8u
typedef struct {
    uint32_t data[NSP_MAX_DATA];   /* IEEE-754 float bits */
    unsigned count, more;
    int64_t status;
} NspSensorEvent;
int nsp_parse_sensor_event(const uint8_t *p, uint32_t n, NspSensorEvent *ev);

/* sns_cal_event. bias[] is IEEE-754 binary32 bits (uT for sns_mag_cal). status is 0..3, or -1 if absent.
 * nsp_parse_sensor_event already keeps up to NSP_MAX_DATA (8) values, so a rotv quaternion (4) fits. */
typedef struct {
    uint32_t bias[3];
    unsigned count, more;
    int64_t status;
} NspCalEvent;
int nsp_parse_cal_event(const uint8_t *p, uint32_t n, NspCalEvent *ev);

typedef struct {
    int64_t type;                  /* NSP_PROXIMITY_FAR / _NEAR */
    uint64_t raw_adc;
    int64_t status;
} NspProximityEvent;
int nsp_parse_proximity_event(const uint8_t *p, uint32_t n, NspProximityEvent *ev);

#define NSP_MAX_SUIDS 4u
#define NSP_TYPE_MAX 32u
typedef struct {
    char data_type[NSP_TYPE_MAX];
    NspSuid suid[NSP_MAX_SUIDS];
    unsigned count, more;
} NspSuidEvent;
int nsp_parse_suid_event(const uint8_t *p, uint32_t n, NspSuidEvent *ev);

#define NSP_MAX_RATES 16u
typedef struct {
    unsigned seen;
    char name[32], vendor[32], type[NSP_TYPE_MAX], api[48];
    int available, physical, dri;
    int64_t version, stream_type, fifo_size, hw_id;
    uint32_t rates[NSP_MAX_RATES];   /* Hz, float bits */
    unsigned rate_count;
} NspAttrs;
void nsp_attrs_clear(NspAttrs *a);
int nsp_parse_attr_event(const uint8_t *p, uint32_t n, NspAttrs *a);

int nsp_parse_error_event(const uint8_t *p, uint32_t n, int64_t *error);

/* ---- integer-only conversions of IEEE-754 float bits ---- */
#define NSP_STANDARD_GRAVITY_X100000 980665LL
int64_t nsp_f32_scale(uint32_t bits, int64_t num, int64_t den, int shift, int64_t lo, int64_t hi);
uint32_t nsp_f32_from_ratio(uint64_t num, uint64_t den);
int32_t nsp_f32_milli(uint32_t bits);
int nsp_f32_positive(uint32_t bits);
/* m/s^2 -> 16.16 g in iOS's sign convention (at rest the vector points down: face up z = -1). */
int32_t nsp_f32_accel_g(uint32_t bits);
int32_t nsp_f32_fixed(uint32_t bits);
int32_t nsp_f32_pressure_kpa(uint32_t bits);
uint32_t nsp_f32_lux(uint32_t bits, uint32_t permille);

/* ---- axis maps (boot-time placement policy) ---- */
typedef struct {
    uint8_t src[3];
    uint8_t neg[3];
} NspAxes;
void nsp_axes_identity(NspAxes *a);
int nsp_axes_valid(const NspAxes *a);
void nsp_axes_apply(const NspAxes *a, const int32_t in[3], int32_t out[3]);
int nsp_axes_parse(const char *text, NspAxes *accel, NspAxes *gyro, NspAxes *mag);

#ifdef __cplusplus
}
#endif
#endif
