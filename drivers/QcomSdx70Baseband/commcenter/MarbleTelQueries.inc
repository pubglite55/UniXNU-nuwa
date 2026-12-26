/* SPDX-License-Identifier: BSD-2-Clause-Patent */
enum TelephonyReply { ReadImei, BindSubscription, ReadDmsSubscription, ReadRegistration, ReadServices,
                      ReadEnabled, ReadSmsReady, ReadSmsCenter };

struct TelephonyQuery {
    unsigned service;
    uint16_t message;
    TelephonyReply reply;
    uint8_t subscription;
};

constexpr TelephonyQuery kTelephonyQueries[] = {
    {0x02, 0x25, ReadImei, 0},
    {0x02, 0x54, BindSubscription, 2}, {0x02, 0x55, ReadDmsSubscription, 2},
    {0x02, 0x25, ReadImei, 2},
    {0x21, 0x33, BindSubscription, 0}, {0x21, 0x20, ReadRegistration, 0}, {0x21, 0x21, ReadServices, 0},
    {0x21, 0x33, BindSubscription, 1}, {0x21, 0x20, ReadRegistration, 1}, {0x21, 0x21, ReadServices, 1},
    {0x12, 0x98, BindSubscription, 0}, {0x12, 0x90, ReadEnabled, 0},
    {0x12, 0x98, BindSubscription, 1}, {0x12, 0x90, ReadEnabled, 1},
    {0x05, 0x4c, BindSubscription, 0}, {0x05, 0x5c, ReadSmsReady, 0}, {0x05, 0x34, ReadSmsCenter, 0},
    {0x05, 0x4c, BindSubscription, 1}, {0x05, 0x5c, ReadSmsReady, 1}, {0x05, 0x34, ReadSmsCenter, 1},
};
constexpr unsigned kTelephonyProbeCount = sizeof kTelephonyQueries / sizeof *kTelephonyQueries;

