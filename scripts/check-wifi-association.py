#!/usr/bin/env python3
"""Exercise WifiNet's production association decoder with fixed wire fixtures."""
import argparse
import sys
from pathlib import Path
import hashlib
import json
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--work-dir', type=Path, default=root / 'build/wifi-association')
parser.add_argument('--cxx', default='clang++')
parser.add_argument('--standard', default='c++17', choices=('c++17', 'gnu++2b'))
parser.add_argument('--no-sanitize', action='store_true', help='For hosts without sanitizer runtimes; report explicitly')
args = parser.parse_args()
out = args.work_dir
out.mkdir(parents=True, exist_ok=True)
source = (root / 'package/WifiNet.cpp').read_text()


def section(start, end):
    return source.split(start, 1)[1].split(end, 1)[0]


types = 'struct assoc_parameters {' + section('struct assoc_parameters {', 'struct link_event')
assertions = 'static_assert(sizeof(assoc_parameters)' + section(
    'static_assert(sizeof(assoc_parameters)', 'static_assert(sizeof(channels_list)')
decoder = 'int copy_in(' + section('int copy_in(', 'unsigned gResultsShown;')
join = 'int associate(apple80211req &rq) {' + section('case kAssociate: {', 'case kDisassociate:')
events = section('// events\n', 'using channel')
link_type = 'struct link_event {' + section('struct link_event {', 'static_assert(sizeof(scan_result)')
notifications = 'void post_event(' + section('void post_event(', '// ---- what the module tells us ----')
callbacks = 'void on_connect_done(' + section('void on_connect_done(', '// What the address configuration exchanges')
power = 'int power(apple80211req &rq) {' + section('case kPower: {', 'case kScanReq:')
power_get = 'int power_get(apple80211req &rq) { nw_wifi_status st; visible_status(st); uint32_t w[6]{}; w[0]' + section('case kPower: w[0]', 'case kState:') + '}\n'
scan = 'int scan(apple80211req &rq, uint32_t type = kScanReq) { struct Out { uint8_t raw[5120]; } out{}; nw_wifi_status st; visible_status(st);' + section('case kScanReq: case kScanReqMultiple: {', 'case kAssociate:')
auth = 'int auth(apple80211req &rq) { uint32_t w[4]{}; w[0]' + section('case kAuthType: w[0]', 'case kPowerSave:') + '}\n'
state_get = 'int state_get(apple80211req &rq) { nw_wifi_status st; visible_status(st);' + section('case kState:', 'case kOpMode:') + '}\n'

prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <cstdarg>
#include <vector>
#include "nw_abi.h"
#include "WifiScan.h"
#include "WifiScanPolicy.h"
#include "WifiProtocol.h"
using test_user_addr_t = uintptr_t;
#define user_addr_t test_user_addr_t
struct apple80211req { uint32_t req_len; user_addr_t req_data; uint32_t req_kernel = 0; };
static bool copy_fault, gUserJoin, gKeyed, gKeepJoin, had_bssid, had_key;
static sheng_wifi_air gAir;
static uint64_t gLinkUpMs, gLastHwScanDoneMs, mock_now_ms = 100000;
static bool gHwScanActive, gConnectedBssValid;
static int32_t gLastRssiDbm = -95;
static uint32_t gConnectedApPhyCaps = WIFI_PHY_NONE;
static nw_bss_info gConnectedBss;
[[maybe_unused]] static char gLastCountry[3];
static uint64_t continuous_ms() { return mock_now_ms; }
static constexpr uint32_t kScanReq = 10, kScanTypeCached = 3;
static bool gPower = true, gLinkSuppressed, gAssocModern, gAssoc900, gJoinPending;
static uint32_t gAssociateRequested;
static int gAssocResult, calls, connect_error;
static uint32_t gAuthLower, gAuthUpper, gLastAuthLower, gLastAuthUpper;
static int map_state(unsigned s) { switch (s) {case NW_STA_SCANNING:return 1;case NW_STA_AUTH:return 2;case NW_STA_ASSOC:case NW_STA_KEYS:return 3;case NW_STA_UP:return 4;default:return 0;} }
static int disconnects;
static bool disconnect_queued, hold_disconnect;
static unsigned sleep_ms;
static nw_wifi_status physical;
static void nw_wifi_status_get_mock(nw_wifi_status *st) { *st = physical; }
static void nw_wifi_disconnect_mock() { ++disconnects; disconnect_queued = true; }
static int power_calls, last_power;
static void nw_wifi_power_mock(int enabled) { power_calls++; last_power = enabled; }
static void sheng_wifi_wake() {}
static unsigned gScanning, gScanCursor, gResultsShown, scan_calls;
static int scan_error;
static void *gCachedScan;
static unsigned cached_scan_scheduled, last_cached_delay_ms;
static constexpr int kMillisecondScale = 1;
static void cached_scan_done(void *, void *) {}
static void *thread_call_allocate(void (*)(void *, void *), void *) { return reinterpret_cast<void *>(1); }
static void clock_interval_to_deadline(unsigned ms, int, uint64_t *value) { last_cached_delay_ms = ms; *value = ms; }
static void thread_call_enter_delayed(void *, uint64_t) { cached_scan_scheduled++; }
static int mock_bss_count = 0;
static int nw_wifi_bss_count_mock() { return mock_bss_count; }
#ifndef nw_wifi_bss_get
static int nw_wifi_bss_get_mock(int, nw_bss_info *) { return -1; }
#define nw_wifi_bss_get nw_wifi_bss_get_mock
#endif
static int nw_wifi_scan_mock(const uint8_t *, size_t length) { assert(length <= 32); scan_calls++; return scan_error; }
#define nw_wifi_bss_count nw_wifi_bss_count_mock
static int nw_wifi_scan_frequencies_mock(const uint8_t *ssid, size_t length, const uint32_t *, size_t) {
    return nw_wifi_scan_mock(ssid, length);
}
#define nw_wifi_scan_frequencies nw_wifi_scan_frequencies_mock
static void IOSleep(unsigned ms) {
    sleep_ms += ms;
    mock_now_ms += ms;
    if (disconnect_queued && !hold_disconnect) { physical.state = NW_STA_IDLE; disconnect_queued = false; }
}
#define nw_wifi_status_get nw_wifi_status_get_mock
#define nw_wifi_disconnect nw_wifi_disconnect_mock
#define nw_wifi_power nw_wifi_power_mock
// Stand-ins for the BSD event sink; production event serialization runs below.
static int gIf = 1;
static constexpr unsigned IFF_RUNNING = 0x40;
static constexpr unsigned KEV_VENDOR_APPLE = 1, KEV_NETWORK_CLASS = 1, KEV_DL_SUBCLASS = 2;
static constexpr unsigned KEV_DL_LINK_ON = 16, KEV_DL_LINK_OFF = 17, IFNET_FAMILY_ETHERNET = 2;
static unsigned if_flags;
static uint64_t if_baudrate;
struct net_event_data { uint32_t if_family, if_unit; char if_name[16]; };
struct kev_msg {
    uint32_t vendor_code, kev_class, kev_subclass, event_code;
    struct { uint32_t data_length; void *data_ptr; } dv[5];
};
struct Event { uint32_t cls, code; std::vector<uint8_t> data; };
static std::vector<Event> sent;
static int ifnet_set_flags(int, unsigned flags, unsigned mask) {
    if_flags = (if_flags & ~mask) | (flags & mask); return 0;
}
static int ifnet_set_baudrate(int, uint64_t bps) {
    if_baudrate = bps; return 0;
}
static int sheng_kev_post(kev_msg *msg) {
    Event event{msg->kev_class, msg->event_code, {}};
    for (auto &v : msg->dv) {
      if (!v.data_length) break;
      auto p = static_cast<uint8_t *>(v.data_ptr); event.data.insert(event.data.end(), p, p + v.data_length);
    }
    sent.push_back(event); return 0;
}
static uint8_t seen_ssid[32], seen_bssid[6];
static char seen_key[64];
static size_t seen_ssid_length, seen_key_length;
static char last_dump[160];
static unsigned accepted_dumps, rejected_dumps;
static void log(int level, const char *fmt, ...) {
    char line[160]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    assert(!strstr(line, "fixture!") && !strstr(line, "6669787475726521"));
    assert(!strstr(line, "0001020304050607") && !strstr(line, "021122334455"));
    if (strncmp(line, "wifi-net: a900 ", sizeof("wifi-net: a900 ") - 1)) return;
    assert(n > 0 && n <= 97);  // allow for the timestamp and level in SHLOG
    if (level == 6) ++accepted_dumps;
    else { assert(level == 4); ++rejected_dumps; }
    memcpy(last_dump, line, n + 1);
}
static int copyin(user_addr_t src, void *dst, size_t size) {
    if (copy_fault) return EFAULT;
    memcpy(dst, reinterpret_cast<const void *>(src), size); return 0;
}
static int copy_out(const apple80211req &rq, const void *src, size_t size) {
    memcpy(reinterpret_cast<void *>(rq.req_data), src, rq.req_len < size ? rq.req_len : size); return 0;
}
static int answer_value(apple80211req &rq, uint32_t value) {
    memcpy(reinterpret_cast<void *>(rq.req_data), &value, sizeof value); return 0;
}
static int nw_wifi_connect_mock(const uint8_t *ssid, size_t length, const uint8_t *bssid,
                           const char *key, size_t key_length) {
    ++calls; seen_ssid_length = length; seen_key_length = key_length;
    assert(length <= sizeof seen_ssid && key_length <= sizeof seen_key);
    memcpy(seen_ssid, ssid, length); had_bssid = bssid != nullptr; had_key = key != nullptr;
    if (bssid) memcpy(seen_bssid, bssid, 6);
    if (key) memcpy(seen_key, key, key_length);
    if (!connect_error) physical.state = NW_STA_AUTH;
    return connect_error;
}
#define nw_wifi_connect nw_wifi_connect_mock
'''
fixtures = r'''
static uint8_t wire[900];
static void put32(unsigned offset, uint32_t value) { memcpy(wire + offset, &value, 4); }
static apple80211req fixture(unsigned length, unsigned key_length, unsigned cipher) {
    memset(wire, 0, sizeof wire); calls = 0; copy_fault = false; connect_error = 0;
    gUserJoin = false; gKeyed = false; gPower = true; gLinkSuppressed = false; gJoinPending = false;
    physical = {}; physical.state = NW_STA_IDLE; sent.clear(); disconnects = 0; if_flags = 0;
    gAuthLower = gAuthUpper = gLastAuthLower = gLastAuthUpper = 0;
    disconnect_queued = hold_disconnect = false; sleep_ms = 0;
    // Fixed wire offsets independent of the driver's structure definitions.
    const bool modern = length == 656 || length == 900;
    put32(0, 1);
    put32(modern ? 0x10 : 0x0c, 8);
    memcpy(wire + (modern ? 0x14 : 0x10), "test-net", 8);
    memcpy(wire + (modern ? 0x34 : 0x30), "\x02\x11\x22\x33\x44\x55", 6);
    put32(modern ? 0x3c : 0x38, 1);
    put32(modern ? 0x40 : 0x3c, key_length);
    put32(modern ? 0x44 : 0x40, cipher);
    for (unsigned i = 0; i < 64; ++i) wire[(modern ? 0x4c : 0x48) + i] = uint8_t(i);
    return {length, reinterpret_cast<user_addr_t>(wire)};
}
static void check_22g100() {
    // A bad frame cannot consume the one-time success dump or disturb a live station.
    auto rq = fixture(900, 0, 99);
    physical.state = NW_STA_UP;
    assert(associate(rq) == EINVAL && !calls && !disconnects && !gJoinPending);
    assert(rejected_dumps == 1 && !accepted_dumps && strstr(last_dump, "a900 ciph"));
    for (bool fixed : {false, true}) {
        rq = fixture(900, 8, 10);
        put32(4, 2); put32(8, 0x12340001); put32(12, 0x56780010);
        put32(0x10, 3); memset(wire + 0x14, 0, 32); memcpy(wire + 0x14, "902", 3);
        if (!fixed) memset(wire + 0x34, 0, 6);
        memcpy(wire + 0x4c, "fixture!", 8);
        memset(wire + 0x8c, 0xee, sizeof wire - 0x8c);
        assert(associate(rq) == 0 && calls == 1 && gJoinPending && gAssocModern && gAssociateRequested == 1u);
        assert(gAuthLower == 0x12340001 && gAuthUpper == 0x56780010);
        assert(seen_ssid_length == 3 && !memcmp(seen_ssid, "902", 3));
        assert(had_bssid == fixed && (!fixed || !memcmp(seen_bssid, wire + 0x34, 6)));
        assert(had_key && seen_key_length == 8 && !memcmp(seen_key, "fixture!", 8));
        assert(accepted_dumps == 1 && !strcmp(last_dump,
          "wifi-net: a900 ok 00:0100000002000000010034121000785603000000 ** 3c:01000000080000000a000000 **"));
    }
    for (unsigned c : {1u, 0x1fu, 0x7fu, 0x80u, 0xffu}) {
        rq = fixture(900, 32, 6); wire[0x15] = uint8_t(c);
        unsigned before = rejected_dumps;
        assert(associate(rq) == EINVAL && !calls && !gUserJoin && !gJoinPending);
        assert(rejected_dumps == before + 1 && strstr(last_dump, "a900 ssid"));
    }
    // Chinese, a two-byte and a four-byte character. Padding is not part of the SSID.
    const uint8_t name[] = {0xe5,0xae,0xb6,0xe5,0xba,0xad,0xc3,0xa9,0xf0,0x9f,0x93,0xb6};
    for (unsigned n : {12u,32u}) {
        rq = fixture(900, 32, 6); put32(0x10, n);
        memset(wire + 0x14, 0xff, 32); memset(wire + 0x14, 'x', n-sizeof name);
        memcpy(wire + 0x14 + n-sizeof name, name, sizeof name);
        assert(associate(rq) == 0 && seen_ssid_length == n && !memcmp(seen_ssid, wire+0x14, n));
    }
    for (const char *bad : {"\xc2\x80", "\xc0\x80", "\xe0\x80\x80", "\xe5\xae", "\xe5\xae!",
                            "\xed\xa0\x80", "\xf0\x8f\xbf\xbf", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80"}) {
        rq = fixture(900, 32, 6); put32(0x10, static_cast<uint32_t>(strlen(bad)));
        memcpy(wire + 0x14, bad, strlen(bad));
        assert(associate(rq) == EINVAL && !calls && !gJoinPending);
    }
    for (unsigned n : {1u, 32u}) {
        rq = fixture(900, 0, 0); put32(0x10, n);
        memset(wire + 0x14, 0, 32); wire[0x14] = ' '; wire[0x14 + n - 1] = '~';
        assert(associate(rq) == 0 && seen_ssid_length == n && !had_key);
    }
    assert(accepted_dumps == 1);
}
int main() {
    check_22g100();
    for (unsigned length : {592u, 656u, 900u}) {
        const unsigned shift = length == 592 ? 0 : 4;
        auto rq = fixture(length, 32, 6);
        assert(associate(rq) == 0 && calls == 1 && gUserJoin && gKeyed);
        assert(seen_ssid_length == 8 && !memcmp(seen_ssid, "test-net", 8));
        assert(had_bssid && !memcmp(seen_bssid, "\x02\x11\x22\x33\x44\x55", 6));
        assert(had_key && seen_key_length == 64);
        assert(!memcmp(seen_key, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 64));

        for (unsigned n : {8u, 63u}) {
            rq = fixture(length, n, 10); memset(wire + 0x48 + shift, 'p', n);
            assert(associate(rq) == 0 && calls == 1 && seen_key_length == n);
            assert(!memcmp(seen_key, wire + 0x48 + shift, n));
        }
        rq = fixture(length, 0, 0); memset(wire + 0x30 + shift, 0, 6);
        assert(associate(rq) == 0 && calls == 1 && !had_key && !had_bssid && !gKeyed);
        for (unsigned n : {1u, 7u, 64u, 65u}) {
            rq = fixture(length, n, 10); assert(associate(rq) == EINVAL && calls == 0);
            if (length == 900) assert(strstr(last_dump, "a900 klen"));
        }
        for (unsigned cipher : {6u, 10u, 99u}) {
            rq = fixture(length, 0, cipher); assert(associate(rq) == EINVAL && calls == 0);
        }
        rq = fixture(length, 31, 6); assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 32); assert(associate(rq) == EINVAL && calls == 0);
        for (unsigned n : {0u, 33u}) {
            rq = fixture(length, 32, 6); put32(0x0c + shift, n);
            assert(associate(rq) == EINVAL && calls == 0);
            if (length == 900) assert(strstr(last_dump, "a900 slen"));
        }
        rq = fixture(length, 32, 6); put32(0, 2);
        assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 6); rq.req_data = 0;
        assert(associate(rq) == EINVAL && calls == 0);
        rq = fixture(length, 32, 6); copy_fault = true;
        assert(associate(rq) == EFAULT && calls == 0);
        rq = fixture(length, 32, 6); connect_error = -1;
        assert(associate(rq) == EINVAL && calls == 1);
    }
    for (unsigned n : {0u, 136u, 591u, 593u, 655u, 657u, 899u, 901u}) {
        auto rq = fixture(656, 32, 6); rq.req_len = n;
        assert(associate(rq) == EINVAL && calls == 0);
    }
    auto rq = fixture(656, 32, 6);
    // Duplicate power ON must not reset an active join, keys exchange or live link.
    uint32_t on_wire[6]={1,1,1}; apple80211req on_request={sizeof on_wire,reinterpret_cast<user_addr_t>(on_wire)};
    for (unsigned phase : {NW_STA_IDLE,NW_STA_AUTH,NW_STA_KEYS,NW_STA_UP}) {
        physical.state=phase; gJoinPending=true;
        const int before=power_calls;
        assert(power(on_request)==0 && power_calls==before && physical.state==phase && gJoinPending);
    }
    gJoinPending=false;physical.state=NW_STA_IDLE;
    assert(associate(rq) == 0);
    uint32_t state_word=99;apple80211req state_request={sizeof state_word,reinterpret_cast<user_addr_t>(&state_word)};
    assert(state_get(state_request)==0 && state_word==2);
    physical.state=NW_STA_IDLE;assert(state_get(state_request)==0 && state_word==2); // accepted request remains joining
    gLinkSuppressed=true;assert(state_get(state_request)==0 && state_word==0);gLinkSuppressed=false;
    physical.state = NW_STA_UP; physical.ssid_len = 8;
    memcpy(physical.ssid, "test-net", 8);
    memcpy(physical.bssid, "\x02\x11\x22\x33\x44\x55", 6);
    on_connect_done(NW_RES_OK);
    assert(gAssocResult == 1 && (if_flags & IFF_RUNNING));
    assert(sent.size() == 5 && sent[1].cls == 6 && sent[1].code == 9);
    assert(sent[1].data.size() == 556 && !memcmp(sent[1].data.data(), "en0\0", 4));
    assert(sent[3].cls == 6 && sent[3].code == 3 && sent[3].data.size() == 16 + 24);
    assert(!memcmp(sent[3].data.data() + 16 + 4, physical.bssid, 6));
    // A 656-byte join after a 900-byte one restores the 24A446 AP record offset.
    assert(!memcmp(sent[1].data.data() + 16, physical.bssid, 6));
    // Offsets and result mapping are from the actual 24A446 IO80211 consumer.
    uint32_t actual, valid;
    memcpy(&actual, sent[1].data.data() + 16 + 0x214, 4);
    memcpy(&valid, sent[1].data.data() + 16 + 0x218, 4);
    assert(actual == 1 && valid == 1);
    int32_t result = -1;
    // Even a same-name request must authenticate; never synthesize success.
    sent.clear(); const int queued = calls;
    assert(associate(rq) == 0 && calls == queued + 1 && gAssocResult == 0);
    for (const auto &event : sent) assert(event.code != 9 || event.cls != 6);
    // Switching targets drains the previous connection before queuing another join.
    wire[0x14] = 'X'; sent.clear();
    assert(associate(rq) == 0 && calls == queued + 2 && disconnects == 2 && sleep_ms == 20);
    assert(physical.state == NW_STA_AUTH && !gLinkSuppressed && seen_ssid[0] == 'X');
    wire[0x14] = 't'; physical.state = NW_STA_UP; wire[0x34] ^= 1; hold_disconnect = true;
    const unsigned before_sleep = sleep_ms;
    assert(associate(rq) == ETIMEDOUT && calls == queued + 2 && sleep_ms - before_sleep == 2000);
    wire[0x34] ^= 1; hold_disconnect = false; disconnect_queued = false;
    gLinkSuppressed = false; calls = queued; sent.clear(); disconnects = 0;
    physical.state = NW_STA_KEYS; gAssocResult = 2;
    assert(associate(rq) == 0 && calls == queued + 1 && gAssocResult == 0);
    for (const auto &event : sent) assert(event.code != 9 || event.cls != 6);
    calls = queued; sent.clear(); disconnects = 0;
    // Power-off publishes a voluntary link-down and hides the asynchronous old snapshot.
    physical.state = NW_STA_UP;
    uint32_t off[6] = {1, 1, 0}; apple80211req pr = {sizeof off, reinterpret_cast<user_addr_t>(off)};
    assert(power(pr) == 0 && disconnects == 1 && !gPower && gLinkSuppressed && gAssociateRequested == 0u);
    assert(power_calls == 1 && last_power == 0);
    assert(!(if_flags & IFF_RUNNING) && sent.size() == 6);
    assert(sent[0].cls == 1 && sent[0].code == KEV_DL_LINK_OFF);
    assert(sent[1].cls == 6 && sent[1].code == 4 && sent[1].data.size() == 48);
    assert(sent[1].data[16] == 1 && sent[1].data[32] == 0);
    assert(sent[2].code == 2 && sent[3].code == 3 && sent[4].code == 9 && sent[5].code == 1);
    nw_wifi_status visible; visible_status(visible);
    assert(visible.state == NW_STA_IDLE && !visible.ssid_len && !visible.bssid[0]);
    sent.clear(); on_connect_done(NW_RES_OK);
    assert(sent.empty() && !(if_flags & IFF_RUNNING));
    assert(associate(rq) == ENETDOWN && calls == queued);
    off[2] = 1; assert(power(pr) == 0 && gPower && gAssociateRequested == 0u);
    assert(power_calls == 2 && last_power == 1);
    visible_status(visible); assert(visible.state == NW_STA_IDLE);
    assert(associate(rq) == 0 && calls == queued + 1 && !gLinkSuppressed && gAssociateRequested == 1u); // drain, then rejoin
    physical.state = NW_STA_UP; on_connect_done(NW_RES_OK);
    sent.clear(); disconnect_user(); assert(!(if_flags & IFF_RUNNING) && sent.size() == 4);
    gLinkSuppressed = false; sent.clear(); on_link_lost(16);
    assert(sent.size() == 4 && sent[1].data[32] == 1 && gAssocResult == 2);
    memcpy(&result, sent[1].data.data() + 36, 4); assert(result == 16);
    assert(sent[3].cls == 6 && sent[3].code == 3 && sent[3].data.size() == 16 + 24);
    uint32_t bssid_reason = 0; memcpy(&bssid_reason, sent[3].data.data() + 16 + 0x14, 4); assert(bssid_reason == 16);
    uint32_t authentication[4] = {}; apple80211req ar = {sizeof authentication, reinterpret_cast<user_addr_t>(authentication)};
    gAuthLower = 1; gAuthUpper = 0x10; assert(auth(ar) == 0);
    assert(authentication[0] == 1 && authentication[1] == 1 && authentication[2] == 0x10 && authentication[3] == 0);
    ar.req_len = 12; authentication[3] = 123; gAuthUpper = 0;
    assert(auth(ar) == 0 && authentication[2] == 0 && authentication[3] == 123);
    gPower = true; gLinkSuppressed = false; physical.state = NW_STA_OFF;
    uint32_t radio[6]{}; apple80211req rr = {sizeof radio, reinterpret_cast<user_addr_t>(radio)};
    assert(power_get(rr) == 0 && radio[2] == 0);
    physical.state = NW_STA_IDLE; assert(power_get(rr) == 0 && radio[2] == 1);
    uint8_t scan_wire[128]{}; apple80211req sr = {sizeof scan_wire, reinterpret_cast<user_addr_t>(scan_wire)};
    gLastHwScanDoneMs = 0; gScanning = 0; mock_bss_count = 0;
    scan_error = -1; assert(scan(sr) == ENETDOWN && scan_calls == 1 && !gScanning && !gHwScanActive);
    assert(gAir.every_ms == 0); // failed scan must not poison air-scan cache
    // Back-to-back 5 GHz scan within 80 ms of last hw scan waits remaining cooldown.
    gLastHwScanDoneMs = mock_now_ms - 28;
    const unsigned sleep_before_cd = sleep_ms;
    scan_error = 0; assert(scan(sr) == 0 && scan_calls == 2 && gScanning && gHwScanActive);
    assert(sleep_ms - sleep_before_cd == NUWA_WIFI_SCAN_COOLDOWN_MS - 28);
    // Cached scan (type 3) schedules 20 ms completion event instead of stalling wifid.
    gScanning = 0; gHwScanActive = false; mock_bss_count = 2; cached_scan_scheduled = 0; last_cached_delay_ms = 0;
    uint32_t cached_type = kScanTypeCached; memcpy(scan_wire + 0x34, &cached_type, 4);
    assert(scan(sr) == 0 && scan_calls == 2 && cached_scan_scheduled == 1 && last_cached_delay_ms == 20 && gScanning == 1);
    memset(scan_wire + 0x34, 0, 4); mock_bss_count = 0; gScanning = 0;
    gPower = false; assert(scan(sr) == ENETDOWN && scan_calls == 2);
    gPower = true; gLinkSuppressed = false; gAssocModern = true; physical.state = NW_STA_IDLE;
    sent.clear(); on_connect_done(NW_RES_OK);
    assert(sent.empty()); // A callback cannot manufacture authorization from an idle snapshot.
    gJoinPending = true; on_connect_done(NW_RES_BAD_KEY);
    assert(!(if_flags & IFF_RUNNING) && gAssocResult == 21 && sent.size() == 2);
    assert(sent[1].code == 9 && sent[1].data.size() == 556);
    memcpy(&actual, sent[1].data.data() + 16 + 0x214, 4);
    memcpy(&valid, sent[1].data.data() + 16 + 0x218, 4); assert(actual == 21 && valid == 1);
    assert(gAuthLower == 0 && gAuthUpper == 0);
    // Preserve the request's auth metadata across all three layouts.
    for (unsigned length : {592u, 656u, 900u}) {
        rq = fixture(length, 32, 6);
        if (length != 592) { put32(8, 1); put32(12, 0x20); }
        else { uint16_t lower = 1, upper = 0x20; memcpy(wire+6, &lower, 2); memcpy(wire+8, &upper, 2); }
        assert(associate(rq) == 0 && gAuthLower == 1 && gAuthUpper == 0x20);
        authentication[0] = authentication[1] = authentication[2] = authentication[3] = 99;
        ar.req_len = 16; assert(auth(ar) == 0 && authentication[1] == 1 && authentication[2] == 0x20);
        sent.clear(); on_link_lost(7);
        assert(!gJoinPending && gAssocResult == kAssocFailed && gAuthLower == 0 && gAuthUpper == 0);
        assert(sent.size() == 5 && sent.back().code == kEvAssocDone);
        if (length != 592) {
            assert(sent.back().data.size() == 16 + 540);
            memcpy(&actual, sent.back().data.data()+16+0x214,4);
            memcpy(&valid, sent.back().data.data()+16+0x218,4);
            assert(actual == kAssocFailed && valid == 1);
        } else assert(sent.back().data.size() == 16);
        sent.clear(); on_connect_done(NW_RES_REJECTED); assert(sent.empty());
        gLinkSuppressed = true; on_link_lost(7); assert(sent.empty());
    }
    rq = fixture(656,32,6); put32(8,1);put32(12,0x20);assert(associate(rq)==0);
    physical.state=NW_STA_UP;on_connect_done(NW_RES_OK);
    sent.clear();physical.state=NW_STA_IDLE;on_link_lost(8);
    assert(gAuthLower==0 && gAuthUpper==0 && gLastAuthUpper==0x20);
    sent.clear();physical.state=NW_STA_UP;on_connect_done(NW_RES_OK);
    assert(gAuthLower==1 && gAuthUpper==0x20);
    for(const auto &e:sent)assert(e.code!=kEvAssocDone || e.cls!=6);
    disconnect_user();assert(gLastAuthLower==0 && gLastAuthUpper==0);
    assert(accepted_dumps == 1);
    puts("PASS: 592/656/900-byte layouts, 902, redacted diagnostics, auth metadata, simulated joins, interrupted-join completion, stale failure suppression, unauthorized callback rejection and power-off/leave (station substituted; no hardware verification)");
}
'''
unit = prefix + '#include <initializer_list>\n' + events + types + link_type + assertions + decoder + notifications + callbacks + power + power_get + state_get + scan + auth + join + fixtures
(out / 'test.cpp').write_text(unit)
exe = out / ('test.exe' if sys.platform == 'win32' else 'test')
subprocess.run([args.cxx, '-std='+args.standard, '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                *([] if args.no_sanitize else ['-fsanitize=address,undefined']), '-I', str(root / 'drivers/Ath12kWifi/include'), '-I', str(root / 'package'),
                str(out / 'test.cpp'), '-o', str(exe)], check=True)
subprocess.run([str(exe.resolve())], check=True)
(out / 'report.json').write_text(json.dumps({
    'passed': True, 'source_sha256': hashlib.sha256(source.encode()).hexdigest(),
    'copyin_and_station_substituted': True, 'hardware_verified': False,
    'sanitizers': not args.no_sanitize, 'standard': args.standard, 'compiler': args.cxx,
}, indent=2) + '\n')
