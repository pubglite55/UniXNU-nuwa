/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

struct XiguaVoiceCall {
    uint32_t epoch;
    uint8_t id, state, direction, sub;
};
struct XiguaVoiceCallTable {
    // The serialized modem/peer owner publishes; the PCM worker only reads.
    alignas(8) uint64_t calls[16];
    uint32_t epoch, overflow, revision;
};
static inline bool xigua_voice_terminal(unsigned state) { return state == 8 || state == 9; }
static inline uint64_t xigua_voice_pack(XiguaVoiceCall call) {
    return (uint64_t(call.epoch) << 32) | call.id | (uint32_t(call.state) << 8) |
           (uint32_t(call.direction) << 16) | (uint32_t(call.sub) << 24);
}
static inline XiguaVoiceCall xigua_voice_unpack(uint64_t value) {
    return {uint32_t(value >> 32), uint8_t(value), uint8_t(value >> 8),
            uint8_t(value >> 16), uint8_t(value >> 24)};
}
static inline bool xigua_voice_media_needed(XiguaVoiceCall call) {
    return call.epoch && (call.state == 3 ||
           (call.direction == 1 && (call.state == 1 || call.state == 5)));
}
static inline uint32_t xigua_voice_new_epoch(XiguaVoiceCallTable &table) {
    uint32_t previous = __atomic_load_n(&table.epoch, __ATOMIC_RELAXED);
    for (unsigned retry = 0; retry < 32 && previous != UINT32_MAX; ++retry)
        if (__atomic_compare_exchange_n(&table.epoch, &previous, previous + 1, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return previous + 1;
    return 0;
}
static inline bool xigua_voice_call_update(XiguaVoiceCallTable &table,
    uint32_t encoded_id, uint32_t state, uint32_t direction) {
    const uint32_t id = encoded_id & 0xffu;
    const uint32_t sub = (encoded_id >> 8) & 0xffu;
    if (!id || sub > 1 || (encoded_id >> 16) || !state || state > 9 || (direction != 1 && direction != 2))
        return false;
    for (unsigned retry = 0; retry < 32; ++retry) {
        unsigned selected = 16, reusable = 16;
        uint64_t expected = 0, reusable_value = 0;
        for (unsigned index = 0; index < 16; ++index) {
            const uint64_t value = __atomic_load_n(&table.calls[index], __ATOMIC_ACQUIRE);
            const auto call = xigua_voice_unpack(value);
            if (value && call.id == id && call.sub == sub) { selected = index; expected = value; break; }
            if (reusable == 16 && (!value || xigua_voice_terminal(call.state))) {
                reusable = index; reusable_value = value;
            }
        }
        if (selected == 16) { selected = reusable; expected = reusable_value; }
        if (selected == 16) break;
        const auto old = xigua_voice_unpack(expected);
        uint32_t epoch = old.epoch;
        if (!expected || old.id != id || old.sub != sub ||
            (xigua_voice_terminal(old.state) && !xigua_voice_terminal(state)))
            epoch = xigua_voice_new_epoch(table);
        if (!epoch) break;
        const uint64_t desired = xigua_voice_pack({epoch, uint8_t(id), uint8_t(state),
                                                   uint8_t(direction), uint8_t(sub)});
        if (desired == expected) return true;
        if (__atomic_compare_exchange_n(&table.calls[selected], &expected, desired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
    }
    __atomic_add_fetch(&table.overflow, 1u, __ATOMIC_RELAXED);
    return false;
}
// All Call Status is an authoritative list, including an empty list.
// Each call's ID encodes call_id | (sub << 8) where sub is 0 (SIM 1) or 1 (SIM 2).
static inline bool xigua_voice_calls_snapshot(XiguaVoiceCallTable &table,
    const uint32_t *calls, unsigned count) {
    if (count > 16 || (count && !calls)) return false;
    for (unsigned index = 0; index < count; ++index) {
        const uint32_t *call = calls + index * 3;
        const uint32_t id = call[0] & 0xffu;
        const uint32_t sub = (call[0] >> 8) & 0xffu;
        if (!id || sub > 1 || (call[0] >> 16) || !call[1] || call[1] > 9 ||
            (call[2] != 1 && call[2] != 2)) return false;
        for (unsigned previous = 0; previous < index; ++previous)
            if (calls[previous * 3] == call[0]) return false;
    }
    __atomic_add_fetch(&table.revision, 1u, __ATOMIC_ACQ_REL);
    // Remove absent IDs before inserting new ones so a full table can turn over.
    for (auto &entry : table.calls) {
        const auto old = xigua_voice_unpack(__atomic_load_n(&entry, __ATOMIC_RELAXED));
        const uint32_t old_key = uint32_t(old.id) | (uint32_t(old.sub) << 8);
        bool present = false;
        for (unsigned index = 0; index < count; ++index)
            if (calls[index * 3] == old_key) present = true;
        if (!present) __atomic_store_n(&entry, 0ULL, __ATOMIC_RELAXED);
    }
    bool accepted = true;
    for (unsigned index = 0; index < count; ++index)
        accepted = xigua_voice_call_update(table, calls[index * 3], calls[index * 3 + 1],
                                           calls[index * 3 + 2]) && accepted;
    __atomic_add_fetch(&table.revision, 1u, __ATOMIC_RELEASE);
    return accepted;
}
static inline void xigua_voice_calls_reset(XiguaVoiceCallTable &table) {
    xigua_voice_calls_snapshot(table, nullptr, 0);
}
// -1 means publication is in progress, not that the selected call ended.
static inline int xigua_voice_call_read(const XiguaVoiceCallTable &table,
    XiguaVoiceCall selected, XiguaVoiceCall *current) {
    const unsigned revision = __atomic_load_n(&table.revision, __ATOMIC_ACQUIRE);
    if (revision & 1) return -1;
    XiguaVoiceCall result = {};
    for (const auto &entry : table.calls) {
        const auto call = xigua_voice_unpack(__atomic_load_n(&entry, __ATOMIC_ACQUIRE));
        if (call.id == selected.id && call.sub == selected.sub &&
            call.epoch == selected.epoch && call.epoch) {
            result = call;
            break;
        }
    }
    if (__atomic_load_n(&table.revision, __ATOMIC_ACQUIRE) != revision) return -1;
    if (current) *current = result;
    return result.epoch ? 1 : 0;
}
static inline bool xigua_voice_call_current(const XiguaVoiceCallTable &table,
    XiguaVoiceCall selected, XiguaVoiceCall *current) {
    return xigua_voice_call_read(table, selected, current) == 1;
}
static inline bool xigua_voice_call_select(const XiguaVoiceCallTable &table, XiguaVoiceCall *selected) {
    const unsigned revision = __atomic_load_n(&table.revision, __ATOMIC_ACQUIRE);
    if (revision & 1) return false;
    XiguaVoiceCall outgoing = {};
    for (const auto &entry : table.calls) {
        const auto call = xigua_voice_unpack(__atomic_load_n(&entry, __ATOMIC_ACQUIRE));
        if (!xigua_voice_media_needed(call)) continue;
        if (call.state == 3) { outgoing = call; break; }
        if (!outgoing.epoch) outgoing = call;
    }
    if (__atomic_load_n(&table.revision, __ATOMIC_ACQUIRE) != revision) return false;
    *selected = outgoing;
    return outgoing.epoch != 0;
}
