// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only harness for the Nuwa NAS registration / signal relay:
//   - production MarbleNasBridge.inc + MarbleNasState.inc + MarbleNasOwner.inc
//   - production CommCenterSignalBinding.inc (compiled at macro 0 and 1)
//   - production MarbleRadioStatus.h (DMS online gate)
// Compiles the real .inc/.h files against small host stubs (no kext, no
// device, no modem). The relay/binding answers are inspected byte-for-byte.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../commcenter/coachz_bb_qmux.h"
#include "../commcenter/coachz_bb_channels.h"
#include "../commcenter/MarbleHostFrames.h"
#include "../commcenter/MarbleNasDelivery.h"
#include "../commcenter/XiguaBasebandControlContext.h"

#define BB_FRAME_MAX (64u * 1024u)
using MarbleOutputFrame = uint8_t[BB_FRAME_MAX];
static MarbleOutputFrame bb_out_storage;
static MarbleOutputFrame *bb_output_frame = &bb_out_storage;
#define bb_out (*bb_output_frame)

static struct cbq_bridge bb_qmux;
static XiguaBasebandControlContext bb_native_control;

// ---------------------------------------------------------------- host stubs
static void *IOMallocData(unsigned long n) { return std::malloc(n); }
static bool g_alias = false;
static bool g_voice = false;
static uint32_t g_now = 1000;
static bool g_tx_ok = true;
static int g_tx_limit = 1 << 20;

struct Push { uint32_t channel; std::vector<uint8_t> data; };
struct Tx { uint32_t local_port, node, port; std::vector<uint8_t> data; };
static std::vector<Push> g_pushes;
static std::vector<Tx> g_tx;

static uint32_t bb_now_ms(void) { return g_now; }
static bool bb_xigua_alias_allowed(void) { return g_alias; }
static bool mtCellularVoice(unsigned, unsigned) { return g_voice; }
static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
    g_pushes.push_back({channel, std::vector<uint8_t>(data, data + len)});
}
static bool bb_queue_tx(uint32_t local_port, uint32_t node, uint32_t port,
                        const uint8_t *data, uint32_t len)
{
    if (!g_tx_ok || (int)g_tx.size() >= g_tx_limit) return false;
    g_tx.push_back({local_port, node, port, std::vector<uint8_t>(data, data + len)});
    return true;
}

// externs referenced by MarbleNasBridge.inc / MarbleNasState.inc /
// MarbleNasOwner.inc (the connection defines the rest itself).
extern "C" {
volatile int32_t native_xigua_nas2[16];
volatile int32_t native_xigua_nas_routes[2][12];
volatile int32_t native_xigua_nas[16];
volatile int32_t native_xigua_voice[40];
volatile int32_t native_xigua_voice2[40];
volatile uint32_t native_xigua_nas_starting;
volatile uint32_t native_xigua_carrier[16];
volatile uint64_t native_xigua_socket_cookie[2];
volatile uint64_t native_xigua_confirmed_empty[2];
}

#include "../commcenter/MarbleNasBridge.inc"
#include "../commcenter/CommCenterSignalBinding.inc"
#include "../commcenter/MarbleRadioStatus.h"

// ---------------------------------------------------------------- test infra
static int g_checks, g_failures;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static std::vector<uint8_t> qmi_sdu(uint8_t flags, uint16_t txn, uint16_t msg,
                                    const std::vector<uint8_t> &tlvs = {})
{
    std::vector<uint8_t> v = {flags, (uint8_t)txn, (uint8_t)(txn >> 8),
                              (uint8_t)msg, (uint8_t)(msg >> 8),
                              (uint8_t)tlvs.size(), (uint8_t)(tlvs.size() >> 8)};
    v.insert(v.end(), tlvs.begin(), tlvs.end());
    return v;
}

static std::vector<uint8_t> tlv(uint8_t type, const std::vector<uint8_t> &val)
{
    std::vector<uint8_t> v = {type, (uint8_t)val.size(), (uint8_t)(val.size() >> 8)};
    v.insert(v.end(), val.begin(), val.end());
    return v;
}

[[maybe_unused]] static std::vector<uint8_t> cat(std::vector<uint8_t> a, const std::vector<uint8_t> &b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

struct Fix {
    int host_slot, owner_slot;
    uint32_t node, port;
    uint8_t host_cid, host_channel;
};

static void reset_nas_state(void)
{
    if (!mnAllocate()) { std::printf("mnAllocate failed\n"); std::exit(2); }
    std::memset(mnStorage, 0, sizeof *mnStorage);
    mnStorage->relay_serial = kNasRelayBase;
}

static void reset_signal_binding(void)
{
    std::memset(bb_signal_binding, 0, sizeof bb_signal_binding);
    bb_signal_pending = 0;
    bb_signal_reports = 0;
}

static void zap(volatile void *p, size_t n)
{
    volatile uint8_t *b = static_cast<volatile uint8_t *>(p);
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static Fix reset_fixture(uint8_t channel = 0)
{
    g_pushes.clear();
    g_tx.clear();
    g_tx_ok = true;
    g_tx_limit = 1 << 20;
    g_alias = false;
    g_voice = false;
    g_now = 1000;
    cbq_init(&bb_qmux);
    Fix f{};
    f.node = 0x10;
    f.port = 0x20;
    f.host_channel = channel;
    if (!cbq_server_new(&bb_qmux, kNasService, 1, f.node, f.port)) std::exit(2);
    f.host_slot = cbq_client_alloc(&bb_qmux, channel, kNasService);
    f.owner_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, kNasService);
    if (f.host_slot < 0 || f.owner_slot < 0) std::exit(2);
    f.host_cid = bb_qmux.client[f.host_slot].cid;
    bb_native_control = XiguaBasebandControlContext{7, 0, 1};
    zap(native_xigua_nas2, sizeof native_xigua_nas2);
    zap(native_xigua_nas_routes, sizeof native_xigua_nas_routes);
    zap(native_xigua_nas, sizeof native_xigua_nas);
    zap(native_xigua_voice, sizeof native_xigua_voice);
    zap(native_xigua_voice2, sizeof native_xigua_voice2);
    zap(native_xigua_carrier, sizeof native_xigua_carrier);
    zap(native_xigua_confirmed_empty, sizeof native_xigua_confirmed_empty);
    zap(native_xigua_socket_cookie, sizeof native_xigua_socket_cookie);
    reset_nas_state();
    reset_signal_binding();
    for (auto &s : mnServing) s = {};
    for (auto &p : mnPresentation) p = {};
    std::memset(mnGeneration, 0, sizeof mnGeneration);
    std::memset(mnBindUnavailable, 0, sizeof mnBindUnavailable);
    std::memset(mnInterest, 0, sizeof mnInterest);
    std::memset(mnSystemTime, 0, sizeof mnSystemTime);
    std::memset(mnSignalTime, 0, sizeof mnSignalTime);
    std::memset(bb_nas_client_sub, 0, sizeof bb_nas_client_sub);
    native_xigua_nas2[0] = 1;
    native_xigua_nas_routes[0][0] = 0x101;
    native_xigua_socket_cookie[0] = (uint64_t(0x55) << 32) | 0x101;
    native_xigua_carrier[3] = 1u;
    return f;
}

static void set_owner(const Fix &f, unsigned sub, uint32_t route)
{
    auto &o = bb_nas_state.owners[sub];
    o = {};
    o.epoch = bb_native_control.epoch;
    o.route = route;
    o.owner_generation = bb_qmux.generation[f.owner_slot];
    o.client.local_port = CBQ_PORT_BASE + (uint32_t)f.owner_slot;
    o.client.node = f.node;
    o.client.port = f.port;
    o.client.epoch = bb_native_control.epoch;
    o.client.sub = sub;
    o.client.bound = true;
    o.registered = true;
    native_xigua_nas_routes[sub][0] = route;
    native_xigua_socket_cookie[sub] = (uint64_t(0x55) << 32) | route;
    native_xigua_carrier[3] |= (1u << sub);
}

static cbq_result host_req(const Fix &f, const std::vector<uint8_t> &sdu, int slot = -1)
{
    cbq_result r = {};
    r.kind = CBQ_TO_MODEM;
    r.len = (uint32_t)sdu.size();
    r.node = f.node;
    r.port = f.port;
    r.local_port = CBQ_PORT_BASE + (uint32_t)(slot < 0 ? f.host_slot : slot);
    r.channel = f.host_channel;
    r.service = kNasService;
    r.cid = f.host_cid;
    return r;
}

static NasRelay relay_entry(uint16_t modem_txn, uint16_t host_txn, uint16_t msg,
                            uint16_t slot, uint32_t generation, uint8_t sub, uint32_t sent)
{
    NasRelay e = {};
    e.modem_txn = modem_txn;
    e.host_txn = host_txn;
    e.message = msg;
    e.slot = slot;
    e.generation = generation;
    e.sub = sub;
    e.sent_ms = sent;
    return e;
}

// QMI response answer pushed by bb_nas_relay_answer / mnFinishRelays:
// [QMUX][type=2][txn][msg][bodylen=7][TLV 2 len 4 result(2) error(2)]
static bool is_unavailable_answer(const Push &p, uint16_t txn, uint16_t msg, uint32_t want_channel)
{
    if (p.channel != want_channel) return false;
    const auto &d = p.data;
    if (d.size() != CBQ_HDR + 7u + 7u) return false;
    if (d[0] != CBQ_IF_TYPE || d[3] != CBQ_FLAG_SERVICE || d[4] != kNasService) return false;
    if (rd16(&d[1]) + 1u != d.size()) return false;
    const uint8_t *s = &d[CBQ_HDR];
    if (s[0] != CBQ_QMI_RESPONSE || rd16(s + 1) != txn || rd16(s + 3) != msg) return false;
    if (rd16(s + 5) != 7u) return false;
    if (s[7] != 2u || rd16(s + 8) != 4u) return false;
    if (rd16(s + 10) != 1u || rd16(s + 12) != kNasInformationUnavailable) return false;
    return true;
}

// -------------------------------------------------- MarbleNasBridge: relays
static void test_finish_relays_on_rebind(void)
{
    Fix f = reset_fixture(0);
    auto &host = bb_nas_state.hosts[f.host_slot];
    host = {};
    host.sub = 0;
    mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
    mnBindUnavailable[f.host_slot] = false;

    const int other_slot = (f.host_slot == 0) ? 1 : 0;
    bb_nas_state.relay[0] = relay_entry(0x9001, 0x1234, kNasGetSignal, (uint16_t)f.host_slot,
                                       bb_qmux.generation[f.host_slot], 0, g_now);
    bb_nas_state.relay[1] = relay_entry(0x9002, 0x2222, QmNasSystemInfo, (uint16_t)other_slot,
                                       bb_qmux.generation[other_slot], 0, g_now);
    bb_nas_state.relay[2] = relay_entry(0x9003, 0x3333, kNasGetSignal, (uint16_t)f.host_slot,
                                       bb_qmux.generation[f.host_slot], 1, g_now); // stale sub

    // Rebind the host to sub 1 while owner[1] is not registered.
    std::vector<uint8_t> bind = {0, 0x55, 0, 0x45, 0, 4, 0, 1, 1, 0, 1};
    cbq_result r = host_req(f, bind);
    CHECK(marbleNasHost(r, bind.data()) == true);

    // 1) the pending relayed 0x4f on this slot is answered with 74, not dropped.
    CHECK(g_pushes.size() == 2);
    if (g_pushes.size() >= 1)
        CHECK(is_unavailable_answer(g_pushes[0], 0x1234, kNasGetSignal, CBH_QMUX1));
    // 2) the rebind itself is answered with 74 (owner[1] unregistered).
    if (g_pushes.size() >= 2)
        CHECK(is_unavailable_answer(g_pushes[1], 0x55, QmNasBind, CBH_QMUX1));
    // The relay table entries were all consumed without a stray answer.
    CHECK(bb_nas_state.relay[0].modem_txn == 0);
    CHECK(bb_nas_state.relay[1].modem_txn == 0x9002); // another slot is not this bind's relay
    CHECK(bb_nas_state.relay[2].modem_txn == 0);
    CHECK(host.sub == 1);
    CHECK(mnBindUnavailable[f.host_slot] == true);

    // Negative: a relay whose host binding no longer matches is dropped
    // silently (mnRelayCurrent false), never answered.
    Fix g = reset_fixture(0);
    bb_nas_state.hosts[g.host_slot].sub = 0;
    mnGeneration[g.host_slot] = bb_qmux.generation[g.host_slot];
    mnBindUnavailable[g.host_slot] = false;
    bb_nas_state.relay[0] = relay_entry(0x9004, 0x4444, kNasGetSignal, (uint16_t)g.host_slot,
                                       bb_qmux.generation[g.host_slot], 1, g_now); // mismatched sub
    // Bind again to sub 1: missing=true, host.sub cycles 0->1; mnRelayCurrent sees host.sub==0
    // at the moment mnFinishRelays runs, before host is reset.
    std::vector<uint8_t> bind2 = {0, 0x56, 0, 0x45, 0, 4, 0, 1, 1, 0, 1};
    cbq_result r2 = host_req(g, bind2);
    CHECK(marbleNasHost(r2, bind2.data()) == true);
    // No relay answer for 0x4444: only the rebind answer is pushed.
    CHECK(g_pushes.size() == 1);
    if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], 0x56, QmNasBind, CBH_QMUX1));
    CHECK(bb_nas_state.relay[0].modem_txn == 0);

    // Negative: relay on a different slot is not touched by this slot's rebind.
    Fix h = reset_fixture(0);
    bb_nas_state.hosts[h.host_slot].sub = 0;
    mnGeneration[h.host_slot] = bb_qmux.generation[h.host_slot];
    const int other2 = (h.host_slot == 0) ? 1 : 0;
    bb_nas_state.relay[0] = relay_entry(0x9005, 0x5555, kNasGetSignal, (uint16_t)other2,
                                       bb_qmux.generation[other2], 0, g_now);
    std::vector<uint8_t> bind3 = {0, 0x57, 0, 0x45, 0, 4, 0, 1, 1, 0, 1};
    cbq_result r3 = host_req(h, bind3);
    CHECK(marbleNasHost(r3, bind3.data()) == true);
    CHECK(bb_nas_state.relay[0].modem_txn == 0x9005); // still pending for the other slot
    CHECK(g_pushes.size() == 1);                      // only the bind answer
}

// -------------------------------------------------- MarbleNasBridge: resume
struct Interest {
    uint64_t epoch;
    uint32_t node, port;
    uint8_t sub, events;
};

static void set_interest(int slot, const Interest &in)
{
    mnInterest[slot].epoch = in.epoch;
    mnInterest[slot].node = in.node;
    mnInterest[slot].port = in.port;
    mnInterest[slot].sub = in.sub;
    mnInterest[slot].events = in.events;
}

static void test_resume_events(void)
{
    const uint64_t epoch = 7;
    const uint8_t signal_bit = 1, system_bit = 2, serving_bit = 4, opname_bit = 8, ims_bit = 16;

    // (a) events=0 still resumes binding once carrier is ready (upstream f7d03b1:
    // answer NAS requests made before bind even without prior event subscriptions).
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, 0});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        mnResumeEvents();
        CHECK(bb_nas_state.hosts[f.host_slot].explicit_bind == true);
        CHECK(mnBindUnavailable[f.host_slot] == false);
        CHECK(mnInterest[f.host_slot].epoch == 0);
        CHECK(mnInterest[f.host_slot].events == 0);
    }

    // (b) signal-only subscription with a missing signal indication: resume
    // restores the binding and forces a fresh 0x4f read.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        auto &o = bb_nas_state.owners[0];
        o.system_size = 64;
        o.system_time = g_now;
        o.signal_size = 0;             // stale/missing signal
        o.signal_due = false;
        o.due = 12345;
        o.plmn_valid = true;
        o.opname_queried = false;
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, signal_bit});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        auto &h = bb_nas_state.hosts[f.host_slot];
        h = {};
        h.sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        const int32_t before = native_xigua_nas_routes[0][9];
        mnResumeEvents();
        CHECK(h.explicit_bind == true);
        CHECK(h.requests_logical_primary == true);
        CHECK(h.bound_secondary == false);
        CHECK(h.signal_client == true && h.signal_proxied == true);
        CHECK(h.subscribed == false && h.serving_subscribed == false);
        CHECK(mnBindUnavailable[f.host_slot] == false);
        CHECK(mnInterest[f.host_slot].epoch == 0);
        CHECK(bb_nas_client_sub[f.host_slot] == 0);
        CHECK(native_xigua_nas_routes[0][9] == before + 1);
        CHECK(o.signal_due == true);
        CHECK(o.due == g_now);
        CHECK(mnPresentation[0].refreshSystem == false);
        CHECK(native_xigua_nas_routes[0][9] == before + 1);
    }

    // (c) system+signal stale with known PLMN: force a system refresh too.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        auto &o = bb_nas_state.owners[0];
        o.system_size = 0;
        o.signal_size = 0;
        o.plmn_valid = true;
        o.opname_queried = false;
        o.signal_due = false;
        o.due = 12345;
        mnPresentation[0] = {};
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, (uint8_t)(signal_bit | system_bit)});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        mnResumeEvents();
        CHECK(mnBindUnavailable[f.host_slot] == false);
        CHECK(o.due == g_now);
        CHECK(o.signal_due == false);
        CHECK(mnPresentation[0].refreshSystem == true);
    }

    // (d) fresh cached system and signal: resume without scheduling a read.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        auto &o = bb_nas_state.owners[0];
        o.system_size = 64;
        o.system_time = g_now;
        o.signal_size = 16;
        o.signal_time = g_now;
        o.due = 12345;
        o.signal_due = false;
        mnPresentation[0] = {};
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, (uint8_t)(signal_bit | system_bit)});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        mnResumeEvents();
        CHECK(mnBindUnavailable[f.host_slot] == false);
        CHECK(o.due == 12345);
        CHECK(o.signal_due == false);
        CHECK(mnPresentation[0].refreshSystem == false);
    }

    // (e) stale signal while a signal read is already pending: mark due but
    // do not re-arm the owner timer.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        auto &o = bb_nas_state.owners[0];
        o.system_size = 64;
        o.system_time = g_now;
        o.signal_size = 0;
        o.signal_pending = true;
        o.due = 12345;
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, signal_bit});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        mnResumeEvents();
        CHECK(o.signal_due == true);
        CHECK(o.due == 12345);
    }

    // (f) owner not registered yet: keep waiting, keep the interest.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        bb_nas_state.owners[0].registered = false;
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, signal_bit});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        mnResumeEvents();
        CHECK(mnBindUnavailable[f.host_slot] == true);
        CHECK(mnInterest[f.host_slot].epoch == epoch);
        CHECK(bb_nas_state.hosts[f.host_slot].explicit_bind == false);
    }

    // (g) a bind is still waiting: do not resume early.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, signal_bit});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = true;
        bb_nas_state.waiting[f.host_slot].txn = 0x1234;
        mnResumeEvents();
        CHECK(mnBindUnavailable[f.host_slot] == true);
        CHECK(mnInterest[f.host_slot].epoch == epoch);
        bb_nas_state.waiting[f.host_slot].txn = 0;
    }

    // (h) bind not unavailable: stale interest is discarded, host untouched.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        set_interest(f.host_slot, {epoch, f.node, f.port, 0, (uint8_t)(signal_bit | serving_bit | opname_bit | ims_bit)});
        mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
        bb_nas_state.hosts[f.host_slot] = {};
        bb_nas_state.hosts[f.host_slot].sub = 0;
        mnBindUnavailable[f.host_slot] = false;
        mnResumeEvents();
        CHECK(mnInterest[f.host_slot].epoch == 0);
        CHECK(bb_nas_state.hosts[f.host_slot].explicit_bind == false);
    }
}

// -------------------------------------------- MarbleNasState: registration
static void test_note_serving_and_system(void)
{
    // Serving-system TLV 1: registration, cs_attach, ps_attach, ?, rat_count, rats...
    auto serving_sdu = [](uint8_t reg, uint8_t cs, uint8_t ps, const std::vector<uint8_t> &rats) {
        std::vector<uint8_t> val = {reg, cs, ps, 0, (uint8_t)rats.size()};
        val.insert(val.end(), rats.begin(), rats.end());
        return qmi_sdu(4, 0, 0x24, tlv(1, val));
    };

    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        auto sdu = serving_sdu(1, 1, 1, {8}); // LTE registered + PS
        bb_nas_note_serving(0, sdu.data(), (unsigned)sdu.size(), 4321);
        CHECK(mnServing[0].registration == 1);
        CHECK(mnServing[0].cs_attach == 1);
        CHECK(mnServing[0].ps_attach == 1);
        CHECK(mnServing[0].registered == 4321);
    }
    // NR (12) is also a data RAT.
    {
        Fix f = reset_fixture(0);
        auto sdu = serving_sdu(1, 1, 1, {12});
        bb_nas_note_serving(0, sdu.data(), (unsigned)sdu.size(), 4322);
        CHECK(mnServing[0].registered == 4322);
        (void)f;
    }
    // Negative: registration not confirmed, PS not attached, or no data RAT
    // must not mark the slot registered.
    {
        Fix f = reset_fixture(0);
        auto not_reg = serving_sdu(0, 1, 1, {8});
        bb_nas_note_serving(0, not_reg.data(), (unsigned)not_reg.size(), 100);
        CHECK(mnServing[0].registered == 0);
        auto no_ps = serving_sdu(1, 1, 0, {8});
        bb_nas_note_serving(0, no_ps.data(), (unsigned)no_ps.size(), 100);
        CHECK(mnServing[0].registered == 0);
        auto no_data_rat = serving_sdu(1, 1, 1, {7}); // LTE-only RAT 7 is not data (8/12)
        bb_nas_note_serving(0, no_data_rat.data(), (unsigned)no_data_rat.size(), 100);
        CHECK(mnServing[0].registered == 0);
        auto empty = serving_sdu(1, 1, 1, {});
        bb_nas_note_serving(0, empty.data(), (unsigned)empty.size(), 100);
        CHECK(mnServing[0].registered == 0);
        (void)f;
    }

    // bb_nas_note_system: only a packet service (service=true_service=2,
    // domain 2/3) on an active owner marks registration, and only with the
    // owner's client ready.
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        QmServiceState radio = {};
        radio.lte = {2, 2, 2};
        bb_nas_note_system(0, radio, 555);
        CHECK(mnServing[0].registration == 1);
        CHECK(mnServing[0].ps_attach == 1);
        CHECK(mnServing[0].registered == 555);
    }
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        QmServiceState lte_nodomain = {};
        lte_nodomain.lte = {2, 2, 1};
        bb_nas_note_system(0, lte_nodomain, 555);
        CHECK(mnServing[0].registered == 0);
        QmServiceState nr = {};
        nr.nr = {2, 2, 3};
        bb_nas_note_system(0, nr, 556);
        CHECK(mnServing[0].registered == 556);
    }
    {
        Fix f = reset_fixture(0);
        set_owner(f, 0, 0x101);
        bb_nas_state.owners[0].client.bound = false; // owner client not bound/active
        QmServiceState radio = {};
        radio.lte = {2, 2, 2};
        bb_nas_note_system(0, radio, 555);
        CHECK(mnServing[0].registered == 0);
    }
}

// ------------------------------------- CommCenterSignalBinding.inc behavior
static std::vector<uint8_t> signal_request_sdu(uint16_t txn)
{
    return qmi_sdu(0, txn, kNasSignalInfo);
}

static void test_signal_binding(void)
{
    // needs_binding: 0x4f with empty TLVs always needs the auto bind.
    {
        Fix f = reset_fixture(0);
        auto sdu = signal_request_sdu(0x11);
        cbq_result r = host_req(f, sdu);
        CHECK(bb_signal_needs_binding(r, sdu.data(), kNasSignalInfo) == true);
        auto with_tlv = qmi_sdu(0, 0x11, kNasSignalInfo, tlv(1, {0}));
        cbq_result r2 = host_req(f, with_tlv);
        CHECK(bb_signal_needs_binding(r2, with_tlv.data(), kNasSignalInfo) == false);
        auto sys = qmi_sdu(0, 0x12, QmNasSystemInfo);
        cbq_result r3 = host_req(f, sys);
        auto reg = qmi_sdu(0, 0x13, 3, tlv(0x18, {1}));
        cbq_result r4 = host_req(f, reg);
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
        CHECK(bb_signal_needs_binding(r3, sys.data(), QmNasSystemInfo) == true);
        CHECK(bb_signal_needs_binding(r4, reg.data(), 3) == true);
        auto reg_off = qmi_sdu(0, 0x14, 3, tlv(0x18, {0}));
        cbq_result r5 = host_req(f, reg_off);
        CHECK(bb_signal_needs_binding(r5, reg_off.data(), 3) == false);
        auto reg_other = qmi_sdu(0, 0x15, 3, tlv(0x19, {1}));
        cbq_result r6 = host_req(f, reg_other);
        CHECK(bb_signal_needs_binding(r6, reg_other.data(), 3) == false);
        CHECK(xigua_commcenter_signal_binding_version == 2u);
#else
        CHECK(bb_signal_needs_binding(r3, sys.data(), QmNasSystemInfo) == false);
        CHECK(bb_signal_needs_binding(r4, reg.data(), 3) == false);
        CHECK(xigua_commcenter_signal_binding_version == 1u);
#endif
    }

    // Auto-bind flow: buffer up to 4 requests while the synthetic bind
    // (txn 0xfffe, sub 1) is in flight, then flush them on a success reply.
    {
        Fix f = reset_fixture(0);
        g_alias = true;
        auto s11 = signal_request_sdu(0x11);
        cbq_result r = host_req(f, s11);
        CHECK(bb_signal_request(r, s11.data()) == true);
        CHECK(g_tx.size() == 1);
        if (!g_tx.empty()) {
            const auto &b = g_tx[0].data;
            CHECK(g_tx[0].local_port == CBQ_PORT_BASE + (uint32_t)f.host_slot);
            CHECK(g_tx[0].node == f.node && g_tx[0].port == f.port);
            CHECK(b.size() == 11 && b[0] == 0);
            CHECK(rd16(&b[1]) == kSignalBindTxn);
            CHECK(rd16(&b[3]) == kNasBind);
            CHECK(rd16(&b[5]) == 4 && b[7] == 1 && b[8] == 1 && b[9] == 0 && b[10] == 1);
        }
        CHECK(bb_signal_pending == 1);
        CHECK(bb_signal_binding[f.host_slot].issued == 1);
        CHECK(bb_signal_binding[f.host_slot].count == 1);
        CHECK(bb_signal_binding[f.host_slot].node == f.node);
        CHECK(bb_signal_binding[f.host_slot].peer == f.port);

        for (uint16_t txn = 0x12; txn <= 0x14; ++txn) {
            auto s = signal_request_sdu(txn);
            cbq_result rr = host_req(f, s);
            CHECK(bb_signal_request(rr, s.data()) == true);
        }
        CHECK(g_tx.size() == 1);
        CHECK(bb_signal_binding[f.host_slot].count == 4);
        // Duplicate transaction id is not buffered twice.
        auto dup = signal_request_sdu(0x13);
        cbq_result rd = host_req(f, dup);
        CHECK(bb_signal_request(rd, dup.data()) == true);
        CHECK(bb_signal_binding[f.host_slot].count == 4);
        // Fifth distinct request overflows the 4-entry buffer -> error 74.
        auto over = signal_request_sdu(0x15);
        cbq_result ro = host_req(f, over);
        CHECK(bb_signal_request(ro, over.data()) == true);
        CHECK(bb_signal_binding[f.host_slot].count == 4);
        CHECK(g_pushes.size() == 1);
        if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], 0x15, kNasSignalInfo, CBH_QMUX1));

        // Success bind reply: result TLV 2 len 4, code 0, error 0.
        std::vector<uint8_t> ok = {2, 0xfe, 0xff, 0x45, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};
        cbq_result rr = host_req(f, ok);
        CHECK(bb_signal_reply(rr, f.node, f.port, ok.data(), (uint32_t)ok.size()) == true);
        CHECK(bb_signal_binding[f.host_slot].count == 0);
        CHECK(bb_signal_binding[f.host_slot].verified == 1);
        CHECK(bb_signal_pending == 0);
        CHECK(g_tx.size() == 5);
        if (g_tx.size() == 5) {
            const uint16_t want[] = {0x11, 0x12, 0x13, 0x14};
            for (unsigned i = 0; i < 4; ++i) {
                CHECK(rd16(&g_tx[1 + i].data[1]) == want[i]);
                CHECK(rd16(&g_tx[1 + i].data[3]) == kNasSignalInfo);
                CHECK(g_tx[1 + i].data.size() == 7);
            }
        }
        CHECK(g_pushes.size() == 1);
        // Verified alias: later 0x4f requests pass through to the normal relay.
        auto after = signal_request_sdu(0x16);
        cbq_result ra = host_req(f, after);
        CHECK(bb_signal_request(ra, after.data()) == false);
        CHECK(bb_signal_binding[f.host_slot].count == 0);
    }

    // Failure reply: buffered requests are answered with error 74; the
    // binding is not marked verified.
    {
        Fix f = reset_fixture(0);
        g_alias = true;
        auto s = signal_request_sdu(0x21);
        cbq_result r = host_req(f, s);
        CHECK(bb_signal_request(r, s.data()) == true);
        std::vector<uint8_t> fail = {2, 0xfe, 0xff, 0x45, 0, 7, 0, 2, 4, 0, 1, 0, 74, 0};
        cbq_result rr = host_req(f, fail);
        CHECK(bb_signal_reply(rr, f.node, f.port, fail.data(), (uint32_t)fail.size()) == true);
        CHECK(bb_signal_binding[f.host_slot].verified == 0);
        CHECK(bb_signal_binding[f.host_slot].count == 0);
        CHECK(bb_signal_pending == 0);
        CHECK(g_tx.size() == 1); // only the synthetic bind; nothing flushed
        CHECK(g_pushes.size() == 1);
        if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], 0x21, kNasSignalInfo, CBH_QMUX1));
        // After a failed bind: macro 0 lets the request through to the normal
        // relay path; macro 1 answers unavailable immediately.
        auto next = signal_request_sdu(0x22);
        cbq_result rn = host_req(f, next);
        const bool handled = bb_signal_request(rn, next.data());
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
        CHECK(handled == true);
        CHECK(g_pushes.size() == 2);
        if (g_pushes.size() == 2) CHECK(is_unavailable_answer(g_pushes[1], 0x22, kNasSignalInfo, CBH_QMUX1));
#else
        CHECK(handled == false);
        CHECK(g_pushes.size() == 1);
#endif
    }

    // Expiry: a bind that is never answered expires at 3000 ms.
    {
        Fix f = reset_fixture(0);
        g_alias = true;
        auto s = signal_request_sdu(0x31);
        cbq_result r = host_req(f, s);
        CHECK(bb_signal_request(r, s.data()) == true);
        g_now = 3999;
        bb_signal_expire();
        CHECK(bb_signal_binding[f.host_slot].count == 1);
        CHECK(g_pushes.empty());
        g_now = 4000; // sent at 1000 -> 3000 ms elapsed
        bb_signal_expire();
        CHECK(bb_signal_binding[f.host_slot].count == 0);
        CHECK(bb_signal_pending == 0);
        CHECK(g_pushes.size() == 1);
        if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], 0x31, kNasSignalInfo, CBH_QMUX1));
    }

    // Aliasing disabled: signal requests are never intercepted.
    {
        Fix f = reset_fixture(0);
        g_alias = false;
        auto s = signal_request_sdu(0x41);
        cbq_result r = host_req(f, s);
        CHECK(bb_signal_request(r, s.data()) == false);
        CHECK(g_tx.empty());
        CHECK(bb_signal_binding[f.host_slot].issued == 0);
    }

    // Explicit 0x45 bind: takes over, never auto-binds, and resolves any
    // buffered requests as unavailable.
    {
        Fix f = reset_fixture(0);
        g_alias = true;
        auto s = signal_request_sdu(0x51);
        cbq_result r = host_req(f, s);
        CHECK(bb_signal_request(r, s.data()) == true); // auto-bind started, buffered
        std::vector<uint8_t> bind = {0, 0x52, 0, 0x45, 0, 4, 0, 1, 1, 0, 0};
        cbq_result rb = host_req(f, bind);
        CHECK(bb_signal_request(rb, bind.data()) == false);
        CHECK(bb_signal_binding[f.host_slot].explicit_bind == 1);
        CHECK(bb_signal_binding[f.host_slot].count == 0);
        CHECK(bb_signal_pending == 0);
        CHECK(g_pushes.size() == 1);
        if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], 0x51, kNasSignalInfo, CBH_QMUX1));
    }
    // Invalid explicit bind (sub > 1) does not lock the explicit-bind state.
    {
        Fix f = reset_fixture(0);
        g_alias = true;
        std::vector<uint8_t> bad = {0, 0x53, 0, 0x45, 0, 4, 0, 1, 1, 0, 2};
        cbq_result rb = host_req(f, bad);
        CHECK(bb_signal_request(rb, bad.data()) == false);
        CHECK(bb_signal_binding[f.host_slot].explicit_bind == 0);
        // And the explicit txn used by the synthetic bind is rejected once issued.
        auto s = signal_request_sdu(0x54);
        cbq_result r = host_req(f, s);
        CHECK(bb_signal_request(r, s.data()) == true);
        std::vector<uint8_t> dup_bind = {0, 0xfe, 0xff, 0x45, 0, 4, 0, 1, 1, 0, 0};
        cbq_result rdup = host_req(f, dup_bind);
        CHECK(bb_signal_request(rdup, dup_bind.data()) == true);
        CHECK(g_pushes.size() == 1);
        if (!g_pushes.empty()) CHECK(is_unavailable_answer(g_pushes[0], kSignalBindTxn, kNasBind, CBH_QMUX1));
    }
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
    // Registration observation helper is compiled in at macro 1 only.
    {
        Fix f = reset_fixture(0);
        auto sys = qmi_sdu(2, 0x61, QmNasSystemInfo,
                           cat(tlv(0x14, {2, 2, 2}), tlv(0x19, std::vector<uint8_t>(29, 0))));
        cbq_result r = host_req(f, sys);
        bb_nas_registration_observe(r, sys.data(), (unsigned)sys.size());
    }
#endif
}

// -------------------------------------------------- MarbleRadioStatus.h gate
static void test_radio_can_online(void)
{
    volatile int32_t dms_off[8] = {1, 1, 0, 3, -1, -1, 0, 0};
    volatile int32_t dms_off_zero[8] = {1, 1, 0, 3, 0, 0, 0, 0};
    volatile int32_t dms_lpm[8] = {1, 1, 0, 1, -1, -1, 0, 0};
    volatile int32_t dms_reason[8] = {1, 1, 0, 3, 1, -1, 0, 0};
    volatile int32_t dms_hwr[8] = {1, 1, 0, 3, -1, 1, 0, 0};
    volatile int32_t dms_online[8] = {1, 1, 0, 0, -1, -1, 0, 0};

    volatile int32_t uim_slot1[8] = {1, 1, 0, 2, 1, 0, 1, 0};
    volatile int32_t uim_slot1_unprov[8] = {1, 1, 0, 2, 1, 0, 1, 0xffff};
    volatile int32_t uim_slot2_only[8] = {1, 1, 0, 2, 0, 0, 0, 0xffff};
    volatile int32_t uim_err[8] = {1, 1, 52, 2, 0, 0, 0, 0xffff};

    // Slot-1 physical SIM: the existing gate is unchanged.
    CHECK(marble_radio_can_online(dms_off, uim_slot1) == 1);
    CHECK(marble_radio_can_online_uim(dms_off_zero, uim_slot1, 0u) == 1);
    CHECK(marble_radio_can_online_uim(dms_lpm, uim_slot1, 0u) == 0);
    CHECK(marble_radio_can_online_uim(dms_reason, uim_slot1, 0u) == 0);
    CHECK(marble_radio_can_online_uim(dms_hwr, uim_slot1, 0u) == 0);
    CHECK(marble_radio_can_online_uim(dms_online, uim_slot1, 0u) == 0);
    CHECK(marble_radio_can_online_uim(dms_off, uim_slot1_unprov, 0u) == 0);

    // Slot-2-only USIM: only msSecondaryOnly()-verified ready may go online,
    // and never past a DMS hardware/offline restriction.
    CHECK(marble_radio_can_online(dms_off, uim_slot2_only) == 0);
    CHECK(marble_radio_can_online_uim(dms_off, uim_slot2_only, 0u) == 0);
    CHECK(marble_radio_can_online_uim(dms_off, uim_slot2_only, 1u) == 1);
    CHECK(marble_radio_can_online_uim(dms_off_zero, uim_slot2_only, 1u) == 1);
    CHECK(marble_radio_can_online_uim(dms_lpm, uim_slot2_only, 1u) == 0);
    CHECK(marble_radio_can_online_uim(dms_reason, uim_slot2_only, 1u) == 0);
    CHECK(marble_radio_can_online_uim(dms_hwr, uim_slot2_only, 1u) == 0);
    CHECK(marble_radio_can_online_uim(dms_online, uim_slot2_only, 1u) == 0);
    CHECK(marble_radio_can_online_uim(dms_off, uim_err, 1u) == 0);
}

// ------------------------- NAS owner registration + system/signal indication
static cbq_result modem_reply(uint32_t owner_local_port, uint32_t node, uint32_t port,
                              const std::vector<uint8_t> &sdu)
{
    cbq_result r = {};
    r.kind = CBQ_TO_HOST;
    r.len = (uint32_t)sdu.size();
    r.node = node;
    r.port = port;
    r.local_port = owner_local_port;
    r.channel = CBQ_INTERNAL;
    r.service = kNasService;
    r.cid = 0;
    return r;
}

static bool sdu_has_msg(const std::vector<uint8_t> &frame, uint8_t flags, uint16_t msg)
{
    if (frame.size() < CBQ_HDR + 7u) return false;
    if (frame[0] != CBQ_IF_TYPE || frame[3] != CBQ_FLAG_SERVICE || frame[4] != kNasService) return false;
    if (rd16(&frame[1]) + 1u != frame.size()) return false;
    const uint8_t *s = &frame[CBQ_HDR];
    return s[0] == flags && rd16(s + 3) == msg && rd16(s + 5) == frame.size() - CBQ_HDR - 7u;
}

static void test_registration_and_signal_chain(void)
{
    Fix f = reset_fixture(0);
    auto &host = bb_nas_state.hosts[f.host_slot];
    host = {};
    host.sub = 0;
    mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
    mnBindUnavailable[f.host_slot] = false;
    bb_nas_state.owners[0].due = 0; // poll immediately opens the owner bind

    // 1) first poll: the bridge binds the internal NAS owner (0x45, sub 0).
    marbleNasPoll();
    CHECK(g_tx.size() == 1);
    if (g_tx.size() == 1) {
        const auto &b = g_tx[0].data;
        CHECK(b.size() == 11 && b[0] == 0 && rd16(&b[1]) == 1 && rd16(&b[3]) == QmNasBind);
        CHECK(b[7] == 1 && b[8] == 1 && b[10] == 0);
    }
    auto &o = bb_nas_state.owners[0];
    const uint32_t owner_port = o.client.local_port;
    CHECK(owner_port >= CBQ_PORT_BASE);
    CHECK(o.client.pending == true && o.client.bound == false && o.registered == false);

    // 2) modem accepts the bind: the owner is bound, not yet registered.
    std::vector<uint8_t> bind_ok = {2, 1, 0, 0x45, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};
    cbq_result rb = modem_reply(owner_port, f.node, f.port, bind_ok);
    CHECK(bb_nas_state_reply(rb, f.node, f.port, bind_ok.data(), (uint32_t)bind_ok.size()) == true);
    CHECK(o.client.bound == true && o.client.pending == false);
    CHECK(o.registered == false);

    // 3) next poll sends the full event subscription (0x18/0x19/0x13/0x1e).
    marbleNasPoll();
    CHECK(g_tx.size() == 2);
    if (g_tx.size() == 2) {
        const auto &s = g_tx[1].data;
        CHECK(s.size() == 23 && rd16(&s[1]) == 2 && rd16(&s[3]) == 3 && rd16(&s[5]) == 16);
        CHECK(s[7] == 0x18 && s[8] == 1 && s[11] == 0x19 && s[12] == 1 &&
              s[15] == 0x13 && s[16] == 1 && s[19] == 0x1e && s[20] == 1);
    }
    CHECK(o.register_pending == true && o.register_attempts == 1);

    // 4) subscribe ack: registered, and the host may now receive state.
    std::vector<uint8_t> sub_ok = {2, 2, 0, 3, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};
    cbq_result rs = modem_reply(owner_port, f.node, f.port, sub_ok);
    CHECK(bb_nas_state_reply(rs, f.node, f.port, sub_ok.data(), (uint32_t)sub_ok.size()) == true);
    CHECK(o.registered == true && o.register_pending == false);

    // 5) next poll requests system info (0x4d).
    marbleNasPoll();
    CHECK(g_tx.size() == 3);
    if (g_tx.size() == 3) {
        const auto &s = g_tx[2].data;
        CHECK(s.size() == 7 && rd16(&s[1]) == 3 && rd16(&s[3]) == QmNasSystemInfo);
    }
    CHECK(o.pending == true);

    // 6) system info response: LTE packet service + domain, host subscribed.
    host.subscribed = true;
    const size_t push_before = g_pushes.size();
    std::vector<uint8_t> sys = qmi_sdu(2, 3, QmNasSystemInfo,
        cat(tlv(2, {0, 0, 0, 0}), cat(tlv(0x14, {2, 2, 0}), tlv(0x19, {1, 2}))));
    cbq_result ry = modem_reply(owner_port, f.node, f.port, sys);
    CHECK(bb_nas_state_reply(ry, f.node, f.port, sys.data(), (uint32_t)sys.size()) == true);
    CHECK(o.pending == false && o.signal_due == true);
    CHECK(mnServing[0].registration == 1 && mnServing[0].ps_attach == 1);
    CHECK(mnServing[0].registered == g_now);
    CHECK(g_pushes.size() == push_before + 1);
    if (g_pushes.size() == push_before + 1)
        CHECK(sdu_has_msg(g_pushes.back().data, 4, kNasSystemIndication));

    // 7) next poll asks for signal info (0x4f) because the request set signal_due.
    marbleNasPoll();
    CHECK(g_tx.size() == 4);
    if (g_tx.size() == 4) {
        const auto &s = g_tx[3].data;
        CHECK(s.size() == 7 && rd16(&s[1]) == 4 && rd16(&s[3]) == kNasGetSignal);
    }
    CHECK(o.signal_pending == true && o.signal_due == false);

    // 8) 0x4f response with a real LTE RSRP (-80 dBm) publishes a 0x51
    //    indication to the subscribed CommCenter client.
    host.signal_client = true;
    const size_t push_sig = g_pushes.size();
    std::vector<uint8_t> sig = qmi_sdu(2, 4, kNasGetSignal,
        cat(tlv(2, {0, 0, 0, 0}), tlv(0x14, {0x00, 0x00, 0xB0, 0xFF, 0, 0})));
    cbq_result rg = modem_reply(owner_port, f.node, f.port, sig);
    CHECK(bb_nas_state_reply(rg, f.node, f.port, sig.data(), (uint32_t)sig.size()) == true);
    CHECK(o.signal_pending == false);
    CHECK(o.signal_size == 16);
    CHECK(g_pushes.size() == push_sig + 1);
    if (g_pushes.size() == push_sig + 1) {
        const auto &p = g_pushes.back();
        CHECK(p.channel == CBH_QMUX1);
        CHECK(sdu_has_msg(p.data, 4, kNasSignalIndication));
        const uint8_t *s = &p.data[CBQ_HDR];
        CHECK(s[7] == 0x14 && rd16(s + 8) == 6 && rd16(s + 12) == 0xFFB0);
    }

    // 9) A fresh 0x51 indication with valid RSRP is stored and forwarded once;
    //    the same cached indication is not re-sent by bb_nas_ack_consumers.
    const size_t push_ind = g_pushes.size();
    std::vector<uint8_t> ind = qmi_sdu(4, 0, kNasSignalIndication,
        tlv(0x14, {0x00, 0x00, 0xC0, 0xFF, 0, 0}));
    cbq_result ri = modem_reply(owner_port, f.node, f.port, ind);
    CHECK(bb_nas_state_reply(ri, f.node, f.port, ind.data(), (uint32_t)ind.size()) == true);
    CHECK(g_pushes.size() == push_ind + 1);
    if (g_pushes.size() == push_ind + 1)
        CHECK(sdu_has_msg(g_pushes.back().data, 4, kNasSignalIndication));
    const uint8_t *si = g_pushes.empty() ? nullptr : &g_pushes.back().data[CBQ_HDR];
    if (si) CHECK(rd16(si + 12) == 0xFFC0);
    // Cached indication re-ack does not duplicate the frame.
    const size_t after_ind = g_pushes.size();
    bb_nas_ack_consumers();
    CHECK(g_pushes.size() == after_ind);

    // 10) A malformed/invalid signal indication (RSRP 0 is out of range) is
    //     rejected and never reaches the host.
    std::vector<uint8_t> bad = qmi_sdu(4, 0, kNasSignalIndication,
        tlv(0x14, {0x00, 0x00, 0x00, 0x00, 0, 0}));
    const uint32_t signal_deliveries = native_xigua_nas_delivery[0][3];
    cbq_result rbad = modem_reply(owner_port, f.node, f.port, bad);
    CHECK(bb_nas_state_reply(rbad, f.node, f.port, bad.data(), (uint32_t)bad.size()) == true);
    CHECK(g_pushes.size() == after_ind);
    CHECK(o.signal_size == 16);
    CHECK(native_xigua_nas_delivery[0][3] == signal_deliveries);
}

// ---------------- indication accounting, withdrawal, service removal
static void test_indication_accounting_and_withdraw(void)
{
    Fix f = reset_fixture(0);
    auto &host = bb_nas_state.hosts[f.host_slot];
    host = {};
    host.sub = 0;
    mnGeneration[f.host_slot] = bb_qmux.generation[f.host_slot];
    mnBindUnavailable[f.host_slot] = false;
    set_owner(f, 0, 0x101);
    auto &o = bb_nas_state.owners[0];

    // mnQueued counts a 0x4e system indication and tracks the serving cell.
    std::vector<uint8_t> sdu = qmi_sdu(4, 0, kNasSystemIndication, tlv(0x14, {2, 0, 0}));
    std::vector<uint8_t> frame(CBQ_HDR + sdu.size());
    cbq_frame_header(frame.data(), (uint32_t)sdu.size(), kNasService, f.host_cid);
    std::memcpy(&frame[CBQ_HDR], sdu.data(), sdu.size());
    const uint32_t delivered_before = native_xigua_nas_delivery[0][1];
    mnQueued(f.host_channel, frame.data(), (unsigned)frame.size());
    CHECK(native_xigua_nas_delivery[0][1] == delivered_before + 1);
    CHECK(mnPresented[f.host_slot].epoch == bb_native_control.epoch);
    CHECK(mnPresented[f.host_slot].sub == 0);

    // Owner route disappears and the new empty cookie is confirmed: the host
    // receives the explicit loss indication (never a fabricated sample).
    native_xigua_nas_routes[0][0] = 0;
    const uint64_t empty_cookie = (uint64_t(0x56) << 32);
    native_xigua_socket_cookie[0] = empty_cookie;
    native_xigua_confirmed_empty[0] = empty_cookie;
    host.subscribed = true;
    const size_t pushes_before = g_pushes.size();
    mnWithdrawEmpty();
    CHECK(g_pushes.size() == pushes_before + 1);
    CHECK(native_xigua_nas_withdraw[0] == 1);
    CHECK(mnPresented[f.host_slot].epoch == 0);
    if (g_pushes.size() == pushes_before + 1) {
        const uint8_t want[] = {4, 1, 0, kNasSystemIndication, 0, 12, 0,
                                0x14, 3, 0, 0, 0, 0, 0x4c, 3, 0, 0, 0, 0};
        const auto &d = g_pushes.back().data;
        CHECK(d.size() == CBQ_HDR + sizeof want);
        if (d.size() == CBQ_HDR + sizeof want)
            CHECK(std::memcmp(&d[CBQ_HDR], want, sizeof want) == 0);
    }
    // Changing the route back from 0x101 without a confirmed empty cookie
    // leaves the host untouched.
    Fix g = reset_fixture(0);
    bb_nas_state.hosts[g.host_slot].sub = 0;
    mnGeneration[g.host_slot] = bb_qmux.generation[g.host_slot];
    mnBindUnavailable[g.host_slot] = false;
    bb_nas_state.hosts[g.host_slot].signal_client = true;
    set_owner(g, 0, 0x101);
    std::vector<uint8_t> sdu2 = qmi_sdu(4, 0, kNasSystemIndication, tlv(0x14, {2, 0, 0}));
    std::vector<uint8_t> fr2(CBQ_HDR + sdu2.size());
    cbq_frame_header(fr2.data(), (uint32_t)sdu2.size(), kNasService, g.host_cid);
    std::memcpy(&fr2[CBQ_HDR], sdu2.data(), sdu2.size());
    mnQueued(g.host_channel, fr2.data(), (unsigned)fr2.size());
    native_xigua_nas_routes[0][0] = 0;
    const uint64_t not_confirmed = (uint64_t(0x56) << 32);
    native_xigua_socket_cookie[0] = not_confirmed;
    native_xigua_confirmed_empty[0] = (uint64_t(0x55) << 32); // different
    const size_t pushes_g = g_pushes.size();
    mnWithdrawEmpty();
    CHECK(g_pushes.size() == pushes_g);

    // Service removal releases the owner and clears the presentation cache.
    Fix h = reset_fixture(0);
    set_owner(h, 0, 0x101);
    bb_nas_state.hosts[h.host_slot].sub = 0;
    mnGeneration[h.host_slot] = bb_qmux.generation[h.host_slot];
    mnBindUnavailable[h.host_slot] = false;
    std::vector<uint8_t> sdu3 = qmi_sdu(4, 0, kNasSystemIndication, tlv(0x14, {2, 0, 0}));
    std::vector<uint8_t> fr3(CBQ_HDR + sdu3.size());
    cbq_frame_header(fr3.data(), (uint32_t)sdu3.size(), kNasService, h.host_cid);
    std::memcpy(&fr3[CBQ_HDR], sdu3.data(), sdu3.size());
    mnQueued(h.host_channel, fr3.data(), (unsigned)fr3.size());
    CHECK(mnPresented[h.host_slot].epoch != 0);
    CHECK(bb_nas_owner_active(0) == true);
    marbleNasServiceGone(kNasService, h.node, h.port);
    CHECK(bb_nas_owner_active(0) == false);
    CHECK(mnPresented[h.host_slot].epoch == 0);
    CHECK(bb_nas_state.owners[0].client.local_port == 0);
    (void)o;
}

int main(void)
{
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
    std::printf("== NAS signal host, XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING=1 ==\n");
#else
    std::printf("== NAS signal host, XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING=0 ==\n");
#endif
    test_finish_relays_on_rebind();
    test_resume_events();
    test_note_serving_and_system();
    test_registration_and_signal_chain();
    test_indication_accounting_and_withdraw();
    test_signal_binding();
    test_radio_can_online();
    std::printf("%s: %d checks, %d failures\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
