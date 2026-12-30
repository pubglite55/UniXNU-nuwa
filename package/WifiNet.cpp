// SPDX-License-Identifier: BSD-2-Clause-Patent
// The WiFi module's network side: the Ethernet interface the system routes through, the registry entries by which the wireless daemon and
// the network configuration find a wireless interface, and the Apple80211 requests (ioctls on that interface) the daemon uses to scan,
// join and read state. Nothing here talks to the radio: it calls the module's station interface (nw_abi.h) and turns what it answers into
// the structures the system's wireless framework reads.
//
// Layouts below are those the framework reads and writes; where a field's meaning is not known it is left zero. Every request is written
// to the log (type, direction, length) and a request that is not handled is refused, so which ones the framework needs shows in the log.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include "WifiAwdl.h"
#include "WifiAwdlIoucRing.h"
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <sys/kern_event.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_ether.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <net/if_types.h>
#include <netinet/in.h>
#include <sys/kpi_mbuf.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <sys/systm.h>
#include <stdarg.h>
#include "nw_abi.h"
#include "nw_control_endpoint.h"
#include "WifiScan.h"
#include "WifiScanResult.h"
#include "WifiScanPolicy.h"
#include "WifiProtocol.h"
static_assert(SHENG_WIFI_SCAN_FREQUENCIES == NW_WIFI_SCAN_FREQUENCIES_MAX, "the frequencies a scan request carries");

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// macOS: en0 is ShengEthernet (an IOEthernetController of the original IONetworkingFamily, ShengEthernet.cpp), which carries this
// module's frames; the family's IONetworkInterface, IONetworkStack and IO80211 classes exist there, so none is defined here, and no
// ifnet of its own is made. The interface's ifnet exists once the network configuration has named it.
#define SHENG_WIFI_ETHERNET 1
extern "C" bool sheng_ethernet_wifi_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                           int (*kernelRequest)(unsigned long, void *, void *, uint32_t));
extern "C" void sheng_ethernet_wifi_link(bool up);
extern "C" ifnet_t sheng_ethernet_ifnet(void);
#else
#define SHENG_WIFI_ETHERNET 0
#endif
extern "C" void native_wifi_logf(int level, const char *fmt, ...);
extern "C" int sheng_wifi_file(const char *name, const uint8_t **data, size_t *size);
extern "C" void sheng_wifi_wake(void);   // WifiProbe.cpp: the WiFi thread sends the queued frame now

#define SIOCSA80211 0x802869c8UL   // _IOW('i', 200, struct apple80211req)
#define SIOCGA80211 0xc02869c9UL   // _IOWR('i', 201, struct apple80211req)

// (the header declares it without C linkage; the symbol is the C one)
extern "C" int sheng_kev_post(struct kev_msg *) __asm__("_kev_post_msg");
extern "C" int boot_kthread_report(const char *name, char *out, unsigned size);   // BootUiTraceProbe.c
extern "C" unsigned boot_cpu_kick(char *out, unsigned size);                      // BootUiTraceProbe.c

namespace {

struct apple80211req {
  char req_if_name[16];
  int32_t req_type;
  int32_t req_val;
  uint32_t req_len;
  uint32_t req_kernel;   // the layout's padding: nonzero when req_data is a kernel buffer (a user client's request); an ioctl clears it
  user_addr_t req_data;
};
static_assert(sizeof(apple80211req) == 40 && __builtin_offsetof(apple80211req, req_data) == 32, "request layout");

// request types
enum {
  kSsid = 1, kAuthType = 2, kCipherKey = 3, kChannel = 4, kPowerSave = 5, kTxPower = 7, kRate = 8, kBssid = 9, kScanReq = 10, kScanResult = 11,
  kCardCaps = 12, kState = 13, kPhyMode = 14, kOpMode = 15, kRssi = 16, kNoise = 17, kPower = 19, kAssociate = 20, kAssociateResult = 21,
  kDisassociate = 22, kSupportedChannels = 27, kLocale = 28, kDeauth = 29, kDriverVersion = 43, kHardwareVersion = 44, kCountryCode = 51,
  kRadioInfo = 54, kScanReqMultiple = 86, kScanCacheClear = 90, kCurrentNetwork = 103, kRssiBounds = 106, kChannelsInfo = 207, kHwSupportedChannels = 254,
  kAbortScan = 382, kSetProperty = 383, kHeartbeat = 481, kExternalPowerState = 483,
};
// The scan request's type field (offset 0x34): 3 asks for the results already held; the framework reads them at once, without waiting
// for the scan-done event.
enum { kScanTypeCached = 3 };
// events
enum { kEvPowerChanged = 1, kEvSsidChanged = 2, kEvBssidChanged = 3, kEvLinkChanged = 4, kEvAssocDone = 9, kEvScanDone = 10 };
// results of an association, as the framework numbers them
enum { kAssocPending = 0, kAssocOk = 1, kAssocFailed = 2, kAssocTimeout = 9, kAssocBadKey = 21 };

// 24A446 _dispatchAsyncAssocEvent reads ten 52-byte AP records followed by
// result at 0x214 and its validity flag at 0x218. An empty event is unsafe.
struct assoc_event27 {
  uint8_t attempts[10][52];
  uint32_t reserved[2], reason, result, has_result;
};
static_assert(sizeof(assoc_event27) == 540 && __builtin_offsetof(assoc_event27, result) == 0x214 &&
              __builtin_offsetof(assoc_event27, has_result) == 0x218, "24A446 association event");

using channel = sheng_wifi_channel;
struct channels_list { uint32_t version, count; channel list[401]; uint32_t unused; };           // 4824 bytes
// APPLE80211_IOC_CHANNELS_INFO (type 207, 0x2720 = 10016 bytes on iOS 18 / macOS 13+).
struct channels_info_native {
  uint8_t reserved0[8];
  uint8_t country[4];
  uint16_t count;
  uint16_t channelSpec[400];
  uint8_t channel[400];
  uint8_t indoor[400];
  uint8_t dfs[400];
  uint8_t passive[400];
  uint8_t supports40MHz[400];
  uint8_t supports80MHz[400];
  uint8_t reserved1[2];
  uint32_t firmwareChannelSpec[400];
  uint32_t channelBitmap[400];
  uint8_t reserved2[0x2720 - 0x1910];
};
static_assert(sizeof(channels_info_native) == 0x2720 &&
              __builtin_offsetof(channels_info_native, country) == 8 &&
              __builtin_offsetof(channels_info_native, count) == 0x0c &&
              __builtin_offsetof(channels_info_native, channelSpec) == 0x0e &&
              __builtin_offsetof(channels_info_native, channel) == 0x32e &&
              __builtin_offsetof(channels_info_native, dfs) == 0x64e &&
              __builtin_offsetof(channels_info_native, passive) == 0x7de &&
              __builtin_offsetof(channels_info_native, supports40MHz) == 0x96e &&
              __builtin_offsetof(channels_info_native, supports80MHz) == 0xafe &&
              __builtin_offsetof(channels_info_native, firmwareChannelSpec) == 0xc90 &&
              __builtin_offsetof(channels_info_native, channelBitmap) == 0x12d0, "channels_info layout");
using scan_result = sheng_wifi_scan_result;                                                       // 0x8e8 bytes (WifiScanResult.h)
struct assoc_parameters {
  uint32_t ssid_length; uint8_t ssid[32]; uint8_t bssid[6], unused[2];
  uint32_t key_version, key_length, key_cipher; uint16_t key_flags, key_index; uint8_t key[64];
};
struct assoc_request {                                                                            // legacy: 592 bytes
  uint32_t version; uint16_t mode, auth_lower, auth_upper, unused;
  assoc_parameters network; uint8_t rest[0x250 - 0x88];
};
// 24A446 IO80211 __performAssociation uses 32-bit authentication fields. The network
// prefix moves by four bytes; the trailing fields also grow. Both requests use version 1.
struct assoc_request27 {                                                                          // 656 bytes
  uint32_t version; uint16_t mode, unused; uint32_t auth_lower, auth_upper;
  assoc_parameters network; uint8_t rest[0x290 - 0x8c];
};
// 22G100 IO80211 (0x210387ad8): 0x384 bytes. Only the prefix through key[64]
// is shared with 24A446. The two opaque tails need not have the same layout.
struct assoc_request_900 {
  uint32_t version; uint16_t mode, unused; uint32_t auth_lower, auth_upper;
  assoc_parameters network; uint8_t rest[0x384 - 0x8c];
};
struct link_event { uint8_t down, unused0[3]; int32_t rssi; uint16_t snr, noise; uint8_t unused1[4]; uint8_t involuntary, unused2[3]; uint32_t reason, subreason; uint8_t unused3[4]; };
// 22G100 CoreWiFi (CWFXPCRequestProxy.m:2257) requires a 24-byte APPLE80211_M_BSSID_CHANGED
// payload and reads BSSIDChangedReason (uint32_t) at offset +0x14.
struct bssid_changed_event { uint32_t version; uint8_t bssid[6]; uint8_t reserved[10]; uint32_t reason; };
static_assert(sizeof(bssid_changed_event) == 24 && __builtin_offsetof(bssid_changed_event, reason) == 0x14, "22G100 bssid changed event");
static_assert(sizeof(scan_result) == SHENG_WIFI_SCAN_RESULT_BYTES && __builtin_offsetof(scan_result, ssid_length) == 0x60 &&
              __builtin_offsetof(scan_result, age_ms) == 0x84 && __builtin_offsetof(scan_result, elements) == SHENG_WIFI_SCAN_ELEMENTS &&
              __builtin_offsetof(scan_result, timestamp) == SHENG_WIFI_SCAN_TIMESTAMP, "scan result layout");
static_assert(sizeof(assoc_parameters) == 0x7c && __builtin_offsetof(assoc_parameters, key) == 0x3c &&
              __builtin_offsetof(assoc_parameters, key_length) == 0x30 &&
              __builtin_offsetof(assoc_parameters, key_cipher) == 0x34, "association network prefix");
static_assert(sizeof(assoc_request) == 592 && __builtin_offsetof(assoc_request, network) == 0x0c, "legacy association layout");
static_assert(sizeof(assoc_request27) == 656 && __builtin_offsetof(assoc_request27, network) == 0x10, "24A446 association layout");
static_assert(sizeof(assoc_request_900) == 900 && __builtin_offsetof(assoc_request_900, mode) == 4 &&
              __builtin_offsetof(assoc_request_900, auth_lower) == 8 && __builtin_offsetof(assoc_request_900, auth_upper) == 12 &&
              __builtin_offsetof(assoc_request_900, network) == 0x10 && __builtin_offsetof(assoc_request_900, rest) == 0x8c &&
              __builtin_offsetof(assoc_parameters, ssid) == 4 && __builtin_offsetof(assoc_parameters, bssid) == 0x24 &&
              __builtin_offsetof(assoc_parameters, key_version) == 0x2c, "22G100 association layout");
static_assert(sizeof(channels_list) == 4824, "channel list layout");
static_assert(sizeof(link_event) == 32, "link event layout");

ifnet_t gIf;
uint8_t gMac[6];
lck_grp_t *gGrp;
lck_mtx_t *gLock;
bool gPower = true;
bool gLinkSuppressed;   // hide the old station snapshot while an explicit disconnect drains
bool gKeepJoin;         // wifi-aj=2: the unattended test join owns the association; the wireless daemon's disconnects are not carried out
bool gKeyed;   // the last join used a passphrase
uint32_t gAuthLower, gAuthUpper; // preserve the OS-requested authentication type; never infer authorization
uint32_t gLastAuthLower, gLastAuthUpper; // restore metadata only after a real authorized automatic reconnect
uint32_t gRxFrames, gRxErrors; int gRxLastError;
uint32_t gRxNoBuffer, gRxChains, gRxLongest;   // frames dropped for want of a buffer, frames that took a chain, the longest frame
mbuf_t gRxHead, gRxTail;
mbuf_t gRxSpare;         // spare packets of the batch being received (WiFi thread only)
mbuf_t gRxSpareParked;   // the same list between two batches: the next batch takes it back, the traffic thread frees it once receive is quiet
uint32_t gRxBulkAllocations, gRxAllocRetries;
uint32_t gRxPendingPackets, gRxPendingBytes, gRxBatches, gRxLargestBatch;
uint32_t gRxBatchSizes[7];   // batches of 1, 2-3, 4-7, 8-15, 16-31, 32-63 and 64 frames
uint32_t gTxRefused;         // frames the module's transmit queue did not take
// log-wifi=1: the time each stage of a received frame takes on the WiFi thread (mach time units) and the order of TCP segments.
bool gRxProfile;
struct { uint64_t alloc, copy, input; } gRxTime;
struct { unsigned count, kicks, cleared, longest; bool kicked; } gStall;   // input thread stalls (check_input)   // frames handed to the stack, refused ones and the last refusal
int gAssocResult = kAssocPending;
bool gAssocModern, gAssoc900;
bool gJoinPending;
unsigned gScanCursor, gScanning;
// When the channels were last scanned on the air and since when the link is up (WifiScanPolicy.h), in ms of the clock that counts sleep.
sheng_wifi_air gAir;
uint64_t gLinkUpMs;
uint64_t gLastHwScanDoneMs;
bool gHwScanActive;
int32_t gLastRssiDbm = -95;
uint32_t gConnectedApPhyCaps = WIFI_PHY_NONE;
nw_bss_info gConnectedBss;
bool gConnectedBssValid;
bool gAwdlEnabled;  // BSS zero: AWDL stays off unless publish_awdl0 runs (boot-arg awdl=1 only)
uint64_t continuous_ms() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &ns); return ns / 1000000; }
bool gUserJoin;  // the wireless daemon joined, left or switched the radio itself: the unattended test join steps aside
uint32_t gAssociateRequested;  // atomic: the wireless daemon asked for a join since the last power-on; gates the boot auto-join nudge
uint32_t gLogged[256 / 32];

void log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log(int level, const char *fmt, ...) {
  char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
  native_wifi_logf(level, "%s", line);
}

// ---- events to the framework: class IEEE 802.11 (6), subclass 1, data starting with the interface name ----
void post_event(uint32_t code, const void *payload, size_t length) {
  char name[16] = "en0";
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = 6; msg.kev_subclass = 1; msg.event_code = code;
  msg.dv[0].data_length = sizeof name; msg.dv[0].data_ptr = name;
  msg.dv[1].data_length = static_cast<uint32_t>(length); msg.dv[1].data_ptr = const_cast<void *>(payload);
  const int error = sheng_kev_post(&msg);
  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);
}
// link state for the network configuration: the interface's flags and the stack's own link events
void post_link(bool up) {
  gLinkUpMs = up ? continuous_ms() : 0;
#if SHENG_WIFI_ETHERNET
  sheng_ethernet_wifi_link(up);   // the family posts the link events and sets the interface's flags
#else
  if (!gIf) return;
  ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
  struct { struct net_event_data data; } payload; memset(&payload, 0, sizeof payload);
  payload.data.if_family = IFNET_FAMILY_ETHERNET; payload.data.if_unit = 0; snprintf(payload.data.if_name, sizeof payload.data.if_name, "en");
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = KEV_NETWORK_CLASS; msg.kev_subclass = KEV_DL_SUBCLASS; msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
  msg.dv[0].data_length = sizeof payload; msg.dv[0].data_ptr = &payload;
  sheng_kev_post(&msg);
#endif
}

void update_if_baudrate(bool up, uint32_t tx_rate_100kbps, uint32_t active_phy) {
#if !SHENG_WIFI_ETHERNET
  if (!gIf) return;
  ifnet_set_baudrate(gIf, wifi_proto_link_baudrate_bps(up, tx_rate_100kbps, active_phy));
#else
  (void)up; (void)tx_rate_100kbps; (void)active_phy;
#endif
}

void post_link_down(bool involuntary, int reason) {
  post_link(false);
  update_if_baudrate(false, 0u, WIFI_PHY_NONE);
  link_event ev{}; ev.down = 1; ev.rssi = gLastRssiDbm < 0 ? gLastRssiDbm : -95;
  ev.noise = static_cast<uint16_t>(-95);
  ev.snr = wifi_proto_snr_from_rssi(ev.rssi, -95);
  ev.involuntary = involuntary; ev.reason = static_cast<uint32_t>(reason);
  gLastRssiDbm = -95;
  gConnectedBssValid = false;
  gConnectedApPhyCaps = WIFI_PHY_NONE;
  post_event(kEvLinkChanged, &ev, sizeof ev);
  post_event(kEvSsidChanged, nullptr, 0);
  bssid_changed_event bev{}; bev.version = 1; bev.reason = static_cast<uint32_t>(reason);
  post_event(kEvBssidChanged, &bev, sizeof bev);
}
void post_association_result() {
  if (gAssocModern) {
    assoc_event27 event{}; event.result = gAssocResult; event.has_result = 1;
    nw_wifi_status current; nw_wifi_status_get(&current);
    // For a non-scalar event, 22G100 reads ten 44-byte records at +0x10
    // (0x210394780), then GETs kAssociateResult (0x210394afc). Keep the
    // 540-byte envelope and the 24A446 result fields, but place the AP correctly.
    memcpy(event.attempts[0] + (gAssoc900 ? 0x10 : 0), current.bssid, 6);
    post_event(kEvAssocDone, &event, sizeof event);
  } else post_event(kEvAssocDone, nullptr, 0);
}
void disconnect_user() {
  // The unattended test join (wifi-aj=2) keeps its network: the wireless daemon, which did not make this association, asks to
  // leave it within seconds (run108: joined three times, "link lost: reason 3" four times, no address).
  if (gKeepJoin) { log(6, "wifi-net: a disconnect request is not carried out (wifi-aj=2)"); return; }
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  gUserJoin = true; gLinkSuppressed = true; gAssocResult = kAssocFailed;
  __atomic_store_n(&gLastAuthLower, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gLastAuthUpper, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gAuthLower, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gAuthUpper, 0u, __ATOMIC_RELEASE);
  gKeyed = false;
  nw_wifi_disconnect();
  sheng_wifi_wake();
  // A requested disconnect suppresses the station's link_lost callback. Notify
  // both BSD and Apple80211 here, before asynchronous firmware teardown completes.
  log(6, "wifi-net: explicit link down");
  post_link_down(false, 0);
  if (pending) post_association_result();
}
int drain_disconnect() {
  disconnect_user(); sheng_wifi_wake();
  // Ioctls run on the requesting process, independently of the station worker.
  // Do not replace its one-slot DISCONNECT request with CONNECT before teardown.
  for (unsigned waited = 0; waited < 2000; waited += 10) {
    nw_wifi_status current; nw_wifi_status_get(&current);
    if (current.state < NW_STA_AUTH) return 0;
    IOSleep(10);
  }
  log(4, "wifi-net: disconnect did not drain within 2000 ms");
  return ETIMEDOUT;
}
void visible_status(nw_wifi_status &st) {
  nw_wifi_status_get(&st);
  if (!gPower || gLinkSuppressed) {
    st.state = NW_STA_IDLE; st.ssid_len = 0; memset(st.ssid, 0, sizeof st.ssid);
    memset(st.bssid, 0, sizeof st.bssid); st.freq_mhz = 0; st.signal_dbm = 0;
  }
}

// ---- what the module tells us ----
void finish_scan(bool fromHw) {
  if (fromHw) {
    gHwScanActive = false;
    gLastHwScanDoneMs = continuous_ms();
  }
  __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
  gScanCursor = 0;
  post_event(kEvScanDone, nullptr, 0);
}
void on_scan_done() { finish_scan(true); }
// A scan answered from the cache finishes after the time a short scan takes: answered at once, the daemon asks again straight away.
thread_call_t gCachedScan;
void cached_scan_done(thread_call_param_t, thread_call_param_t) { finish_scan(false); }
void on_connect_done(int result) {
  if (!gPower || gLinkSuppressed) {
    log(6, "wifi-net: ignore join completion after explicit disconnect: %d", result);
    return;
  }
  nw_wifi_status snapshot; nw_wifi_status_get(&snapshot);
  if (result == NW_RES_OK && snapshot.state != NW_STA_UP) {
    log(6, "wifi-net: ignore authorization without an active link"); return;
  }
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  // A late failure after a completed join must not overwrite a newer visible result.
  if (!pending && result != NW_RES_OK) {
    log(6, "wifi-net: ignore nonpending join failure: %d", result);
    return;
  }
  gAssocResult = result == NW_RES_OK ? kAssocOk : result == NW_RES_BAD_KEY ? kAssocBadKey : result == NW_RES_TIMEOUT ? kAssocTimeout : kAssocFailed;
  uint32_t activePhy = WIFI_PHY_NONE;
  int32_t liveRssi = -95;
  if (result == NW_RES_OK) {
    if (!pending && !__atomic_load_n(&gAuthLower, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&gAuthLower, __atomic_load_n(&gLastAuthLower, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
      __atomic_store_n(&gAuthUpper, __atomic_load_n(&gLastAuthUpper, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    }
    __atomic_store_n(&gLastAuthLower, __atomic_load_n(&gAuthLower, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&gLastAuthUpper, __atomic_load_n(&gAuthUpper, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    bool foundBss = false;
    static nw_bss_info matched;
    memset(&matched, 0, sizeof matched);
    for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i) {
      if (!nw_wifi_bss_get(i, &matched) && !memcmp(matched.bssid, snapshot.bssid, 6)) {
        gConnectedBss = matched;
        gConnectedBssValid = true;
        foundBss = true;
        break;
      }
    }
    if (!foundBss && !(gConnectedBssValid && !memcmp(gConnectedBss.bssid, snapshot.bssid, 6))) {
      gConnectedBssValid = false;
    }
    gConnectedApPhyCaps = gConnectedBssValid
      ? wifi_proto_detect_ie_phy_caps(gConnectedBss.ie, gConnectedBss.ie_len)
      : WIFI_PHY_NONE;
    liveRssi = snapshot.signal_dbm < 0 ? snapshot.signal_dbm
             : (gConnectedBssValid && gConnectedBss.signal_dbm < 0 ? gConnectedBss.signal_dbm : -60);
    gLastRssiDbm = liveRssi;
    activePhy = wifi_proto_active_phy_mode(true, snapshot.freq_mhz, snapshot.tx_rate_100kbps, gConnectedApPhyCaps);
    update_if_baudrate(true, snapshot.tx_rate_100kbps, activePhy);
  } else {
    __atomic_store_n(&gLastAuthLower, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gLastAuthUpper, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gAuthLower, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gAuthUpper, 0u, __ATOMIC_RELEASE);
    gKeyed = false;
    gConnectedBssValid = false;
    gConnectedApPhyCaps = WIFI_PHY_NONE;
    gLastRssiDbm = -95;
    update_if_baudrate(false, 0u, WIFI_PHY_NONE);
  }
  log(6, "wifi-net: join finished: module result %d code %d raw %u freq %u phy 0x%x", result, gAssocResult, snapshot.state, snapshot.freq_mhz, activePhy);
  post_link(result == NW_RES_OK);
  if (pending) post_association_result();
  if (result == NW_RES_OK) {
    post_event(kEvSsidChanged, nullptr, 0);
    bssid_changed_event bev{}; bev.version = 1; memcpy(bev.bssid, snapshot.bssid, 6);
    post_event(kEvBssidChanged, &bev, sizeof bev);
    link_event ev; memset(&ev, 0, sizeof ev);
    ev.rssi = liveRssi; ev.noise = static_cast<uint16_t>(-95); ev.snr = wifi_proto_snr_from_rssi(liveRssi, -95);
    post_event(kEvLinkChanged, &ev, sizeof ev);
  }
}
void on_link_lost(int reason) {
  if (!gPower || gLinkSuppressed) return;
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  log(6, "wifi-net: link lost: reason %d pending %d", reason, pending ? 1 : 0);
  if (pending) {
    __atomic_store_n(&gLastAuthLower, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gLastAuthUpper, 0u, __ATOMIC_RELEASE);
  }
  gAssocResult = kAssocFailed;
  __atomic_store_n(&gAuthLower, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gAuthUpper, 0u, __ATOMIC_RELEASE);
  gKeyed = false;
  post_link_down(true, reason);
  if (pending) post_association_result();
}
void on_link_update(const nw_wifi_status *status) {
  if (!gPower || gLinkSuppressed || status->state != NW_STA_UP || status->signal_dbm >= 0) return;
  gLastRssiDbm = status->signal_dbm;
  const uint32_t phy = wifi_proto_active_phy_mode(true, status->freq_mhz, status->tx_rate_100kbps, gConnectedApPhyCaps);
  update_if_baudrate(true, status->tx_rate_100kbps, phy);
  link_event event{}; event.rssi = status->signal_dbm;
  event.noise = static_cast<uint16_t>(-95); event.snr = wifi_proto_snr_from_rssi(status->signal_dbm, -95);
  post_event(kEvLinkChanged, &event, sizeof event);
}
// What the address configuration exchanges, as it crosses the interface: DHCP messages (type, transaction, offered address) and ARP, the first
// ones of each direction, and per-kind counts for the traffic line.
struct Kinds { uint32_t arp, ip4, dhcp, ip6, other; } gKindsIn, gKindsOut;
void note_frame(const uint8_t *e, size_t n, bool out) {
  Kinds &k = out ? gKindsOut : gKindsIn; const unsigned type = n >= 14 ? (e[12] << 8 | e[13]) : 0; const char *dir = out ? "out" : "in";
  if (type == 0x0806) {
    k.arp++; static unsigned shown[2];
    if (n >= 42 && shown[out]++ < 12) log(6, "wifi-net: arp %s op %u %u.%u.%u.%u asks %u.%u.%u.%u", dir, e[21], e[28], e[29], e[30], e[31], e[38], e[39], e[40], e[41]);
    return; }
  if (type == 0x86dd) { k.ip6++; return; }
  if (type != 0x0800 || n < 34) { k.other++; return; }
  k.ip4++; const uint8_t *ip = e + 14; const unsigned ihl = (ip[0] & 15) * 4;
  if (ip[9] != 17 || n < 14 + ihl + 8) return;
  const uint8_t *udp = ip + ihl; const unsigned sp = udp[0] << 8 | udp[1], dp = udp[2] << 8 | udp[3];
  if (!((sp == 67 || sp == 68) && (dp == 67 || dp == 68))) return;
  k.dhcp++; const uint8_t *b = udp + 8; const size_t bl = n - (b - e); unsigned msg = 0;
  for (size_t o = 240; bl >= 240 && o + 2 <= bl && b[o] != 255; o += b[o] ? 2 + b[o + 1] : 1) if (b[o] == 53 && o + 2 < bl) { msg = b[o + 2]; break; }
  static unsigned shown[2]; if (shown[out]++ < 24 && bl >= 240)
    log(6, "wifi-net: dhcp %s type %u xid %02x%02x%02x%02x flags %02x%02x to %02x:%02x:%02x:%02x:%02x:%02x yiaddr %u.%u.%u.%u", dir, msg, b[4], b[5], b[6], b[7], b[10], b[11],
        e[0], e[1], e[2], e[3], e[4], e[5], b[16], b[17], b[18], b[19]);
  // An offer or acknowledgement: the network settings the server hands out (mask, router, name servers, lease), to tell a server that
  // gives no IPv4 name server from a client that drops one.
  if (out || (msg != 2 && msg != 5)) return;
  char opts[124]; int at = 0;   // fits the 160-byte log line
  for (size_t o = 240; o + 2 <= bl && b[o] != 255 && at >= 0 && at < static_cast<int>(sizeof opts) - 24; o += b[o] ? 2 + b[o + 1] : 1) {
    if (!b[o]) continue;
    const unsigned code = b[o], len = b[o + 1]; const uint8_t *v = b + o + 2;
    if (o + 2 + len > bl) break;
    if ((code == 1 || code == 3 || code == 6 || code == 54) && len >= 4)
      for (unsigned i = 0; i + 4 <= len && at < static_cast<int>(sizeof opts) - 24; i += 4)
        at += snprintf(opts + at, sizeof opts - at, " %u=%u.%u.%u.%u", code, v[i], v[i + 1], v[i + 2], v[i + 3]);
    else if (code == 51 && len == 4) at += snprintf(opts + at, sizeof opts - at, " 51=%u", v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3]);
    else at += snprintf(opts + at, sizeof opts - at, " %u", code);
  }
  log(6, "wifi-net: dhcp %s type %u options%s", dir, msg, opts);
}
// Receive measurements (log-wifi=1; nothing is read or counted without it).
inline uint64_t rx_now() { return gRxProfile ? mach_absolute_time() : 0; }
// Whether TCP segments reach the stack in sequence order, and how old a gap in the sequence is when its first byte arrives. A frame the
// radio delivered late (a retry inside the block acknowledgement window) follows within milliseconds; a segment lost before the radio,
// or dropped on this board, comes back with the sender's retransmission a round trip later. Flows are told apart by a hash of the
// source address and the ports; the eight most recent are followed, and of each only its oldest open gap.
struct TcpFlow { uint32_t key, next, gap, stamp; uint64_t opened; };
struct { uint32_t inOrder, ahead, late, clock, closed[5]; TcpFlow flow[8]; } gTcp;
void note_order(const uint8_t *e, size_t n) {
  if (n < 14 + 20 + 20) return;
  const unsigned type = e[12] << 8 | e[13]; const uint8_t *ip = e + 14, *tcp; uint32_t key; unsigned payload;
  if (type == 0x0800) {
    const unsigned ihl = (ip[0] & 15) * 4, total = ip[2] << 8 | ip[3];
    if (ip[0] >> 4 != 4 || ihl < 20 || ip[9] != 6 || (ip[6] & 0x3f) || ip[7] || n < 14 + ihl + 20) return;   // TCP, not a fragment
    tcp = ip + ihl; const unsigned header = ihl + (tcp[12] >> 4) * 4;
    if (total < header) return;
    payload = total - header; memcpy(&key, ip + 12, 4);
  } else if (type == 0x86dd) {
    const unsigned length = ip[4] << 8 | ip[5];
    if (ip[0] >> 4 != 6 || ip[6] != 6 || n < 14 + 40 + 20) return;   // TCP right after the fixed header
    tcp = ip + 40; const unsigned header = (tcp[12] >> 4) * 4;
    if (length < header) return;
    payload = length - header; memcpy(&key, ip + 20, 4);
  } else return;
  if (!payload) return;
  uint32_t ports; memcpy(&ports, tcp, 4); key = (key ^ ports) * 2654435761u; if (!key) key = 1;
  const uint32_t seq = static_cast<uint32_t>(tcp[4]) << 24 | tcp[5] << 16 | tcp[6] << 8 | tcp[7], end = seq + payload;
  TcpFlow *flow = nullptr, *oldest = &gTcp.flow[0];
  for (TcpFlow &f : gTcp.flow) {
    if (f.key == key) { flow = &f; break; }
    if (static_cast<int32_t>(f.stamp - oldest->stamp) < 0) oldest = &f;
  }
  const uint32_t stamp = ++gTcp.clock;
  if (!flow) { *oldest = TcpFlow{key, end, 0, stamp, 0}; return; }
  flow->stamp = stamp;
  const int32_t ahead = static_cast<int32_t>(seq - flow->next);
  if (ahead == 0) { gTcp.inOrder++; flow->next = end; return; }
  if (ahead > 0) {   // sequence space was skipped: a gap opens
    gTcp.ahead++;
    if (!flow->opened) { flow->opened = mach_absolute_time(); flow->gap = flow->next; }
    flow->next = end; return;
  }
  gTcp.late++;       // below the highest byte seen: a late or repeated segment
  if (flow->opened && static_cast<int32_t>(seq - flow->gap) <= 0 && static_cast<int32_t>(end - flow->gap) > 0) {
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - flow->opened, &ns);
    gTcp.closed[ns < 2000000 ? 0 : ns < 10000000 ? 1 : ns < 50000000 ? 2 : ns < 150000000 ? 3 : 4]++;
    flow->opened = 0;
  }
  if (static_cast<int32_t>(end - flow->next) > 0) flow->next = end;
}
void free_rx_list(mbuf_t list) {
  while (list) {
    mbuf_t packet = list; list = mbuf_nextpkt(packet);
    mbuf_setnextpkt(packet, nullptr); mbuf_freem(packet);
  }
}
// The traffic thread, once a second: spare packets that no batch took back during that second go back to the system.
void age_rx_spares() {
  static uint32_t seen;
  const uint32_t batches = gRxBatches;
  if (batches == seen) free_rx_list(__atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL));
  seen = batches;
}
void flush_rx() {
  if (gRxHead) {
    mbuf_t packets = gRxHead; const uint32_t count = gRxPendingPackets, bytes = gRxPendingBytes;
    gRxHead = gRxTail = nullptr; gRxPendingPackets = gRxPendingBytes = 0;
    struct ifnet_stat_increment_param inc{}; inc.packets_in = count; inc.bytes_in = bytes;
    const uint64_t began = rx_now();
    const errno_t error = ifnet_input(gIf, packets, &inc);
    gRxTime.input += rx_now() - began;
    gRxBatches++; if (count > gRxLargestBatch) gRxLargestBatch = count;
    gRxBatchSizes[count >= 64 ? 6 : count >= 32 ? 5 : count >= 16 ? 4 : count >= 8 ? 3 : count >= 4 ? 2 : count >= 2 ? 1 : 0]++;
    if (error) { gRxErrors += count; gRxLastError = error; } else gRxFrames += count;
  }
  // The spare packets of a refill (at most 15) wait for the next batch instead of being freed and allocated again around every
  // batch of a few frames. They are parked where the traffic thread finds them: it frees them when a second passes without a batch.
  if (gRxSpare) {
    free_rx_list(__atomic_exchange_n(&gRxSpareParked, gRxSpare, __ATOMIC_ACQ_REL));
    gRxSpare = nullptr;
  }
}
mbuf_t allocate_rx(size_t length) {
  if (length <= 2048) {
    if (!gRxSpare) gRxSpare = __atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL);
    if (!gRxSpare) {
      unsigned chunks = 1;
      if (!mbuf_allocpacket_list(16, MBUF_DONTWAIT, 2048, &chunks, &gRxSpare)) gRxBulkAllocations++;
    }
    if (gRxSpare) {
      mbuf_t packet = gRxSpare; gRxSpare = mbuf_nextpkt(packet);
      mbuf_setnextpkt(packet, nullptr); return packet;
    }
  }
  mbuf_t packet = nullptr;
  if (mbuf_allocpacket(MBUF_DONTWAIT, length, nullptr, &packet)) return nullptr;
  return packet;
}
void note_packet(void *context, size_t length, nw_packet_reader reader, bool out) {
  uint8_t header[64]; const size_t peek = length < sizeof(header) ? length : sizeof(header);
  if (reader(context, 0, header, peek)) return;
  bool dhcp = false;
  if (peek >= 42 && header[12] == 8 && header[13] == 0 && header[23] == 17) {
    const unsigned offset = 14 + (header[14] & 15) * 4;
    if (offset + 4 <= peek) {
      const unsigned source = header[offset] << 8 | header[offset + 1], destination = header[offset + 2] << 8 | header[offset + 3];
      dhcp = (source == 67 || source == 68) && (destination == 67 || destination == 68);
    }
  }
  if (dhcp && length <= 2000) {
    uint8_t frame[2000]; if (!reader(context, 0, frame, length)) note_frame(frame, length, out);
  } else note_frame(header, peek, out);
}
void on_rx_packet(void *context, size_t length, nw_packet_reader reader) {
#if SHENG_WIFI_ETHERNET
  if (!gIf) gIf = sheng_ethernet_ifnet();
#endif
  if (!gIf || length < 14) return;
  // Two bytes ahead of the Ethernet header put the IP header on a 4-byte boundary. The packet may come back as a chain (a frame larger
  // than one cluster, or no large cluster free): each buffer gets only what fits in it. Setting the whole length on the first one (as
  // before) let the stack read past that buffer's end (i469: a data abort in m_copydata reading across a page).
  enum : size_t { Align = 2 };
  const uint64_t began = rx_now();
  mbuf_t m = allocate_rx(length + Align);
  if (!m && gRxHead) {
    // Hand already received packets to the input thread before retrying once.
    flush_rx(); gRxAllocRetries++; m = allocate_rx(length + Align);
  }
  if (!m) { gRxNoBuffer++; return; }
  const uint64_t allocated = rx_now();
  if (length > gRxLongest) gRxLongest = static_cast<uint32_t>(length);
  if (mbuf_next(m)) gRxChains++;
  size_t done = 0; bool first = true;
  for (mbuf_t n = m; n; n = mbuf_next(n)) {
    size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
    if (first) { if (room < Align + 14) break; mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + mbuf_leadingspace(n) + Align, 0); room -= Align; }
    const size_t take = length - done < room ? length - done : room;
    if (reader(context, done, mbuf_data(n), take)) { done = 0; break; }
    mbuf_setlen(n, take); done += take; first = false;
  }
  if (done != length) { gRxNoBuffer++; mbuf_freem(m); return; }
  gRxTime.alloc += allocated - began; gRxTime.copy += rx_now() - allocated;
  // What the frame is, read from the copy and not a second time from the module's buffer: that one is device memory, which this
  // board maps uncached for the CPU. The first buffer holds the whole frame unless it took a chain.
  const uint8_t *frame = static_cast<const uint8_t *>(mbuf_data(m)); const size_t held = mbuf_len(m);
  note_frame(frame, held, false);
  if (gRxProfile) note_order(frame, held);
  mbuf_pkthdr_setlen(m, length); mbuf_pkthdr_setrcvif(m, gIf);
#if !SHENG_WIFI_ETHERNET
  bpf_tap_in(gIf, DLT_EN10MB, m, nullptr, 0);
#endif
  mbuf_pkthdr_setheader(m, mbuf_data(m)); mbuf_adj(m, 14);   // the stack wants the Ethernet header apart from the payload
  mbuf_setnextpkt(m, nullptr);
  if (gRxTail) mbuf_setnextpkt(gRxTail, m); else gRxHead = m;
  gRxTail = m; gRxPendingPackets++; gRxPendingBytes += static_cast<uint32_t>(length);
  if (gRxPendingPackets >= 64) flush_rx();
}
int flat_read(void *context, size_t offset, void *destination, size_t length) { memcpy(destination, static_cast<uint8_t *>(context) + offset, length); return 0; }
void on_rx(const uint8_t *eth, size_t length) { on_rx_packet(const_cast<uint8_t *>(eth), length, flat_read); }
const struct nw_wifi_events gEvents = {
  on_scan_done, on_connect_done, on_link_lost, on_rx, flush_rx, on_rx_packet, on_link_update,
  nullptr,  // rx_packet_ex optional; station RX stays on on_rx_packet. AWDL frames use nw_wifi_awdl_events.
};

// ---- the interface ----
int mbuf_read(void *context, size_t offset, void *destination, size_t length) { return mbuf_copydata(static_cast<mbuf_t>(context), offset, length, destination); }
void mbuf_release(void *context) { mbuf_freem(static_cast<mbuf_t>(context)); }
errno_t if_output(ifnet_t, mbuf_t m) {
  size_t length = mbuf_pkthdr_len(m);
  if (length >= 14 && length <= 2000) {
    // The frame's kind, read in place when its first buffer holds all of it (an acknowledgement does).
    if (mbuf_len(m) >= length) note_frame(static_cast<const uint8_t *>(mbuf_data(m)), length, true);
    else note_packet(m, length, mbuf_read, true);
#if !SHENG_WIFI_ETHERNET
    if (gIf) bpf_tap_out(gIf, DLT_EN10MB, m, nullptr, 0);
#endif
    // A refused frame is counted (the traffic line shows the count); the first ones are also written out.
    if (nw_wifi_tx_packet(m, length, mbuf_read, mbuf_release)) { if (gTxRefused++ < 8) log(6, "wifi-net: a frame was dropped (queue full)"); }
    else {ifnet_stat_increment_out(gIf, 1, static_cast<uint32_t>(length), 0); sheng_wifi_wake(); return 0;}
  }
  mbuf_freem(m);
  return 0;
}
void if_event_stub(ifnet_t, const struct kev_msg *) {}
#if SHENG_WIFI_ETHERNET
int ethernet_output(mbuf_t m) { return if_output(gIf, m); }
#endif

// ---- Apple80211 ----
void fill_channel(channel &c, uint32_t mhz) {
  c.version = 1;
  if (mhz >= 4900) { c.channel = (mhz - 5000) / 5; c.flags = 0x2 | 0x10; } else { c.channel = mhz == 2484 ? 14 : (mhz - 2407) / 5; c.flags = 0x2 | 0x8; }
}
// The time the network was heard goes out with the record: now on the clock that counts sleep, less the age (WifiScanResult.h).
void fill_result(scan_result &r, const nw_bss_info &b, uint32_t requestBytes) {
  memset(&r, 0, sizeof r); r.version = 1; fill_channel(r.ch, b.freq_mhz); r.noise_known = 1; r.noise = -95; r.rssi = b.signal_dbm; r.snr = b.signal_dbm + 95;
  r.beacon_interval = b.beacon_int; r.capability = b.caps; memcpy(r.bssid, b.bssid, 6); r.ssid_length = b.ssid_len; memcpy(r.ssid, b.ssid, 32);
  uint64_t now = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &now);
  const size_t cleanIe = wifi_proto_clean_ie_len(b.ie, b.ie_len, sheng_wifi_scan_elements_room(requestBytes));
  sheng_wifi_scan_result_stamp(&r, b.ie, cleanIe, b.age_ms, now, requestBytes);
  r.rate_count = 0;
}
int copy_out(const apple80211req &rq, const void *src, size_t size) {
  if (rq.req_len == 0 || !rq.req_data) return EINVAL;
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
// A get that gives no buffer takes a single value in req_val; one with a buffer gets {version, value}.
int answer_value(apple80211req &rq, uint32_t value) {
  if (rq.req_len == 0 || !rq.req_data) { rq.req_val = static_cast<int32_t>(value); return 0; }
  const uint32_t w[2] = { 1, value }; return copy_out(rq, w, sizeof w);
}
// The raw bytes, their length in req_len.
int answer_bytes(apple80211req &rq, const void *src, uint32_t size) {
  if (!rq.req_data) return EINVAL;
  const uint32_t n = rq.req_len < size ? rq.req_len : size; rq.req_len = size;
  // A request the kernel made (the user client's) carries a kernel buffer: copyout refuses it with EFAULT.
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
int copy_in(const apple80211req &rq, void *dst, size_t size) {
  if (!rq.req_data) return EINVAL;
  memset(dst, 0, size);
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(dst, reinterpret_cast<const void *>(rq.req_data), n); return 0; }
  return copyin(rq.req_data, dst, n);
}
// 22G100 names are length-delimited bytes. Accept printable ASCII, NUL and
// well-formed UTF-8 without interpreting padding or normalizing the network name.
bool valid_association_ssid(const uint8_t *bytes, unsigned length) {
  for (unsigned i = 0; i < length;) {
    const uint8_t first = bytes[i++];
    if (first == 0 || (first >= 0x20 && first <= 0x7e)) continue;
    if (first < 0xc2 || first > 0xf4) return false;
    const unsigned extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (length - i < extra) return false;
    // Exclude C1 controls, overlong encodings, surrogates and values above U+10FFFF.
    if ((first == 0xc2 && bytes[i] < 0xa0) || (first == 0xe0 && bytes[i] < 0xa0) ||
        (first == 0xed && bytes[i] >= 0xa0) || (first == 0xf0 && bytes[i] < 0x90) ||
        (first == 0xf4 && bytes[i] >= 0x90)) return false;
    for (unsigned j = 0; j < extra; ++j) if ((bytes[i++] & 0xc0) != 0x80) return false;
  }
  return true;
}
const char *association_error(uint32_t version, const assoc_parameters &a, bool ios18) {
  if (version != 1) return "ver";
  if (!a.ssid_length || a.ssid_length > sizeof a.ssid) return "slen";
  if (ios18 && !valid_association_ssid(a.ssid, a.ssid_length)) return "ssid";
  if (a.key_length > sizeof a.key) return "klen";
  // Never fall back to open for an unrecognized cipher or missing key.
  switch (a.key_cipher) {
  case 0: return a.key_length == 0 ? nullptr : "klen";
  case 6: return a.key_length == 32 ? nullptr : "klen";
  case 10: return a.key_length >= 8 && a.key_length <= 63 ? nullptr : "klen";
  default: return "ciph";
  }
}
// One SHLOG line (pLog keeps 100 characters). In [0,0x90) show only the header
// through ssid_length and the three key metadata words. ** masks both gaps,
// including SSID/BSSID, all key material and the start of the opaque tail.
void log_association_prefix(uint32_t length, const void *wire, const char *error) {
  const unsigned network = length == sizeof(assoc_request) ? 0x0c : 0x10;
  const unsigned header = network + __builtin_offsetof(assoc_parameters, ssid);
  const unsigned meta = network + __builtin_offsetof(assoc_parameters, key_version);
  const auto *bytes = static_cast<const uint8_t *>(wire);
  static const char hex[] = "0123456789abcdef";
  char text[2 * (0x14 + 12) + 1];
  for (unsigned i = 0; i < header + 12; ++i) {
    const uint8_t b = bytes[i < header ? i : meta + (i - header)];
    text[2*i] = hex[b >> 4]; text[2*i+1] = hex[b & 15];
  }
  text[2 * (header + 12)] = 0;
  log(error ? 4 : 6, "wifi-net: a%u %s 00:%.*s ** %02x:%s **", length, error ? error : "ok",
      static_cast<int>(2 * header), text, meta, text + 2 * header);
}
int copy_association(const apple80211req &rq, assoc_parameters &out, uint32_t &authLower, uint32_t &authUpper) {
  const bool legacy = rq.req_len == sizeof(assoc_request);
  const bool ios18 = rq.req_len == sizeof(assoc_request_900);
  if (!legacy && !ios18 && rq.req_len != sizeof(assoc_request27)) {
    log(4, "wifi-net: unsupported association layout: %u bytes", rq.req_len);
    return EINVAL;
  }
  // Read the known prefix once. Neither modern layout needs its opaque tail on the kernel stack.
  union { assoc_request old; assoc_request27 current; } wire;
  const size_t prefix = legacy ? __builtin_offsetof(assoc_request, rest) : __builtin_offsetof(assoc_request27, rest);
  int error = copy_in(rq, &wire, prefix);
  if (!error) {
    const auto &network = legacy ? wire.old.network : wire.current.network;
    const char *invalid = association_error(legacy ? wire.old.version : wire.current.version, network, ios18);
    static bool logged900;
    if (invalid || (ios18 && !__atomic_exchange_n(&logged900, true, __ATOMIC_RELAXED)))
      log_association_prefix(rq.req_len, &wire, invalid);
    if (invalid) error = EINVAL;
    else {
      out = network;
      authLower = legacy ? wire.old.auth_lower : wire.current.auth_lower;
      authUpper = legacy ? wire.old.auth_upper : wire.current.auth_upper;
      log(6, "wifi-net: join auth lower %x upper %x", authLower, authUpper);
    }
  }
  memset(&wire, 0, prefix);
  return error;
}
unsigned gResultsShown;
// The regulatory country as published with the wiphy channels, never a SET hint or a nearby AP's IE.
static uint8_t gExtPowerState;
struct reg_snapshot {
  char cc[3];
  bool stale;
  unsigned count;
  struct { uint16_t mhz, flags; } rows[NW_WIFI_CHANNELS_MAX];
};
static_assert(NW_WIFI_CHANNELS_MAX <= 400, "both Apple80211 channel reply capacities");
static reg_snapshot gLastReg;
static uint64_t gLastRegMs;

static bool filter_regulatory(reg_snapshot &reg, const nw_wifi_channel *raw, int n) {
  if (n <= 0 || n > NW_WIFI_CHANNELS_MAX || reg.cc[2]) return false;
  // Before the first 11d scan the driver can publish a world table. Keep its restrictions,
  // report no specific country and require at least one usable row. No table is not world.
  const bool world = reg.cc[0] == '0' && reg.cc[1] == '0';
  if (world) memcpy(reg.cc, "XX", 3);
  else if (reg.cc[0] < 'A' || reg.cc[0] > 'Z' || reg.cc[1] < 'A' || reg.cc[1] > 'Z' ||
           (reg.cc[0] == 'X' && reg.cc[1] == 'X')) return false;
  reg.count = 0;
  for (int i = 0; i < n; ++i) {
    const auto &c = raw[i];
    const uint32_t f = c.freq_mhz;
    // Only represent exact 20 MHz primaries on the two bands supported by WifiScan.h.
    if (c.band == NW_BAND_2GHZ) {
      if (f != 2484 && !(f >= 2412 && f <= 2472 && (f - 2412) % 5 == 0)) continue;
    } else if (c.band == NW_BAND_5GHZ) {
      if (!((f >= 5180 && f <= 5320 && (f - 5180) % 20 == 0) ||
            (f >= 5500 && f <= 5720 && (f - 5500) % 20 == 0) ||
            (f >= 5745 && f <= 5825 && (f - 5745) % 20 == 0))) continue;
    } else continue;
    // Merge duplicates before filtering: even a later disabled record must veto an earlier one.
    unsigned j = 0;
    while (j < reg.count && reg.rows[j].mhz != f) ++j;
    if (j == reg.count) reg.rows[reg.count++] = {static_cast<uint16_t>(f), 0};
    const uint32_t flags = c.flags | c.orig_flags;
    constexpr uint32_t restrictions = NW_CHAN_NO_HT40P | NW_CHAN_NO_HT40M | NW_CHAN_NO_80MHZ |
                                      NW_CHAN_NO_160MHZ | NW_CHAN_INDOOR | NW_CHAN_NO_HE;
    // Treat unknown bits as a veto too, rather than silently granting a new capability.
    constexpr uint32_t blocked = NW_CHAN_DISABLED | NW_CHAN_NO_20MHZ | NW_CHAN_NO_IR | NW_CHAN_RADAR;
    if (c.reserved || (flags & blocked) || (flags & ~(blocked | restrictions))) reg.rows[j].flags |= NW_CHAN_DISABLED;
    else reg.rows[j].flags |= static_cast<uint16_t>(flags);
  }
  unsigned kept = 0;
  for (unsigned i = 0; i < reg.count; ++i) {
    if (reg.rows[i].flags & NW_CHAN_DISABLED) continue;
    if (world && (reg.rows[i].flags & NW_CHAN_INDOOR)) continue;
    reg.rows[kept++] = reg.rows[i];
  }
  reg.count = kept;
  return !world || kept != 0;  // a known country's fully restricted snapshot supersedes the old list too
}

// The driver refreshes its own snapshot on ready, scan completion and ~2 s worker ticks. Copy both
// fields once per GET. Serialize publication, not allocation or copyout. Old data is diagnostic only:
// neither Apple80211 layout has a verified stale bit, so never serialize the last good list on error.
static bool read_regulatory(reg_snapshot &reg, nw_wifi_channel *raw, bool powered) {
  memset(&reg, 0, sizeof reg);
  if (!gLock) return false;
  lck_mtx_lock(gLock);
  const int n = powered ? nw_wifi_channels_get(raw, NW_WIFI_CHANNELS_MAX, reg.cc) : 0;
  const uint64_t now = continuous_ms();
  const bool fresh = filter_regulatory(reg, raw, n);
  const bool report = !fresh && !gLastReg.stale;
  if (fresh) {
    gLastReg = reg;
    gLastRegMs = now;
  } else {
    // Expire on access after two driver refresh periods, on clock rollback or power-off.
    if (!powered || now < gLastRegMs || now - gLastRegMs >= 4000) memset(&gLastReg, 0, sizeof gLastReg);
    gLastReg.stale = true;
    reg = gLastReg;
  }
  lck_mtx_unlock(gLock);
  if (report) log(4, "wifi-net: regulatory stale n=%d last=%.2s/%u", n, reg.cc, reg.count);
  return fresh;
}

static void fill_channels_info_native(channels_info_native &info, const reg_snapshot &reg) {
  memset(&info, 0, sizeof info);
  memcpy(info.country, reg.cc, 3);
  // A wider channel needs every constituent 20 MHz primary, with matching indoor restrictions.
  auto flags_at = [&](unsigned f, unsigned indoor) -> unsigned {
    for (unsigned i = 0; i < reg.count; ++i)
      if (reg.rows[i].mhz == f && (reg.rows[i].flags & NW_CHAN_INDOOR) == indoor) return reg.rows[i].flags;
    return ~0u;
  };
  for (unsigned n = 0; n < reg.count; ++n) {
    const unsigned f = reg.rows[n].mhz, flags = reg.rows[n].flags, indoor = flags & NW_CHAN_INDOOR;
    const bool five = f >= 5000;
    const unsigned ch = five ? (f - 5000u) / 5u : (f == 2484u ? 14u : (f - 2407u) / 5u);
    const unsigned base = f >= 5745 ? 5745u : 5180u;  // 5 GHz 40/80 MHz block alignment
    const bool lower = !five || ((f - base) % 40 == 0);
    const bool upper = !five || !lower;
    const bool ht40 = (lower && !(flags & NW_CHAN_NO_HT40P) && !(flags_at(f + 20, indoor) & NW_CHAN_NO_HT40M)) ||
                      (upper && !(flags & NW_CHAN_NO_HT40M) && !(flags_at(f - 20, indoor) & NW_CHAN_NO_HT40P));
    bool vht80 = five && ht40;
    if (vht80) {
      const unsigned first = f - (f - base) % 80;
      for (unsigned offset = 0; offset < 80; offset += 20) {
        const unsigned direction = offset % 40 ? NW_CHAN_NO_HT40M : NW_CHAN_NO_HT40P;
        if (flags_at(first + offset, indoor) & (NW_CHAN_NO_80MHZ | direction)) vht80 = false;
      }
    }
    const uint16_t spec = static_cast<uint16_t>(ch | (five ? 0xd000u : 0x1000u));
    info.channelSpec[n] = spec;
    info.firmwareChannelSpec[n] = spec;
    info.channel[n] = static_cast<uint8_t>(ch);
    info.indoor[n] = indoor != 0;
    info.supports40MHz[n] = ht40;
    info.supports80MHz[n] = vht80;
    info.channelBitmap[n] = 1u | (ht40 ? 2u : 0u) | (vht80 ? 4u : 0u);
  }
  info.count = static_cast<uint16_t>(reg.count);
}
// Apple80211 locale response, based on the fuxi port's mapping. This candidate
// reports ROW for an unannounced country ("XX"); it does not change the firmware
// regulatory domain or prove why a user-space join was refused. Validate on-device.
uint32_t country_locale(const char cc[2]) {
  if (cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z') return 0;   // unknown
  if ((cc[0] == 'U' && cc[1] == 'S') || (cc[0] == 'C' && cc[1] == 'A')) return 1;   // FCC
  if (cc[0] == 'J' && cc[1] == 'P') return 3;   // Japan
  if (cc[0] == 'K' && cc[1] == 'R') return 4;   // Korea
  if ((cc[0] == 'C' && cc[1] == 'N') || (cc[0] == 'H' && cc[1] == 'K') || (cc[0] == 'T' && cc[1] == 'W') ||
      (cc[0] == 'S' && cc[1] == 'G') || (cc[0] == 'A' && cc[1] == 'U')) return 5;   // APAC
  if ((cc[0] == 'G' && cc[1] == 'B') || (cc[0] == 'D' && cc[1] == 'E') || (cc[0] == 'F' && cc[1] == 'R') ||
      (cc[0] == 'E' && cc[1] == 'S') || (cc[0] == 'I' && cc[1] == 'T') || (cc[0] == 'N' && cc[1] == 'L')) return 2;   // ETSI
  return 6;   // ROW (also "XX": no verified driver country yet)
}
int map_state(unsigned s) { switch (s) { case NW_STA_SCANNING: return 1; case NW_STA_AUTH: return 2; case NW_STA_ASSOC: case NW_STA_KEYS: return 3; case NW_STA_UP: return 4; default: return 0; } }

int apple80211(bool set, apple80211req &rq) {
  nw_wifi_status st;
  if (!set && (rq.req_type == kLocale || rq.req_type == kCountryCode || rq.req_type == kSupportedChannels ||
               rq.req_type == kHwSupportedChannels || rq.req_type == kChannelsInfo)) nw_wifi_status_get(&st);
  else visible_status(st);
  const int type = rq.req_type;
  // Reuse the heap buffers for raw driver rows and their compact, per-request filtered snapshot.
  struct Out {
    union { uint8_t raw[5120]; channels_list chans; scan_result res; nw_wifi_channel driver[NW_WIFI_CHANNELS_MAX]; };
    union { nw_bss_info bss; reg_snapshot reg; };
  };
  Out *outp = static_cast<Out *>(IOMallocData(sizeof(Out)));
  if (!outp) return ENOMEM;
  memset(outp, 0, sizeof(Out));
  struct Free { Out *p; ~Free() { IOFreeData(p, sizeof(Out)); } } freeOut{outp};
  Out &out = *outp;
  uint32_t *w = reinterpret_cast<uint32_t *>(out.raw);
  if (set) {
    switch (type) {
    case kPower: {
      uint32_t in[6]; if (copy_in(rq, in, sizeof in)) return EFAULT;
      const bool requested = in[2] != 0;
      nw_wifi_status physical; nw_wifi_status_get(&physical);
      // Repeating ON during AUTH/KEYS/UP must not call nw_wifi_power(): that API
      // clears the connection and cancels the pending supplicant request even when
      // the value has not changed. OFF remains idempotent after its first request.
      if (requested == gPower && (!requested || physical.state != NW_STA_OFF)) {
        log(6, "wifi-net: unchanged power %u raw %u (no reset)", requested ? 1u : 0u, physical.state);
        return 0;
      }
      gUserJoin = true; gPower = requested;
      __atomic_store_n(&gAssociateRequested, 0u, __ATOMIC_RELEASE);
      memset(&gAir, 0, sizeof gAir);
      gLastHwScanDoneMs = 0;
      gHwScanActive = false;
      log(6, "wifi-net: power set %u", in[2]);
      if (!gPower) disconnect_user();
      nw_wifi_power(gPower); sheng_wifi_wake(); post_event(kEvPowerChanged, nullptr, 0);
      return 0;
    }
    case kScanReq: case kScanReqMultiple: {
      if (!gPower) return ENETDOWN;
      if (gLinkSuppressed) {
        nw_wifi_status current; nw_wifi_status_get(&current);
        if (current.state >= NW_STA_AUTH) return EBUSY; // preserve pending teardown
      }
      // The channels asked for go with it (WifiScan.h sheng_wifi_scan_frequencies): every band took longer than the scan is waited for.
      uint32_t ssidLength = 0, scanType = 0, frequencies = 0, mhz[SHENG_WIFI_SCAN_FREQUENCIES]; const uint8_t *ssid = nullptr;
      if (type == kScanReq) {
        const uint32_t copied = SHENG_WIFI_SCAN_ONE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        if (copy_in(rq, out.raw, copied)) return EFAULT;
        memcpy(&ssidLength, out.raw + 16, 4); ssid = out.raw + 20; memcpy(&scanType, out.raw + 0x34, 4);
        frequencies = sheng_wifi_scan_frequencies(out.raw, rq.req_len < copied ? rq.req_len : copied, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT,
                                                  SHENG_WIFI_SCAN_ONE_CHANNELS, mhz);
      } else {
        // Names the networks (WifiScan.h): what airportd sends for a saved network it counts as hidden. The names stay in out.raw,
        // behind the channels read.
        const uint32_t copied = SHENG_WIFI_SCAN_MULTIPLE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        static_assert(0x600 >= SHENG_WIFI_SCAN_MULTIPLE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY &&
                      0x600 + sizeof(sheng_wifi_scan_multiple) <= sizeof(out.raw), "parsed names fit behind the request");
        if (copy_in(rq, out.raw, copied)) return EFAULT;
        sheng_wifi_scan_multiple *names = reinterpret_cast<sheng_wifi_scan_multiple *>(out.raw + 0x600);
        const uint32_t held = rq.req_len < copied ? rq.req_len : copied;
        const int bad = sheng_wifi_scan_multiple_parse(out.raw, held, names);
        if (!bad) frequencies = sheng_wifi_scan_frequencies(out.raw, held, SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, SHENG_WIFI_SCAN_MULTIPLE_CHANNELS, mhz);
        if (bad) return EINVAL;
        scanType = names->scan_type; sheng_wifi_scan_multiple_target(names, &ssid, &ssidLength);
      }
      { static unsigned said; if (said++ < 32) log(6, "wifi-net: scan request: scan type %u, ssid length %u, ch %u, %d networks held", scanType, ssidLength, frequencies, nw_wifi_bss_count()); }
      // Cached scan (type 3): because kCardCaps advertises kEvScanDone (bit 46), IO80211 waits up to 20 s for
      // the event; schedule a 20 ms cached completion unless an on-air scan is already running.
      if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) {
        gScanCursor = 0; gResultsShown = 24;
        if (!__atomic_load_n(&gScanning, __ATOMIC_ACQUIRE)) {
          if (!gCachedScan) gCachedScan = thread_call_allocate(cached_scan_done, nullptr);
          gScanning = 1; gHwScanActive = false;
          uint64_t at; clock_interval_to_deadline(20, kMillisecondScale, &at);
          thread_call_enter_delayed(gCachedScan, at);
        }
        return 0;
      }
      // A join under way or a new link keeps the channel: off it the access point's handshake frames and the DHCP answers are missed. On
      // a settled link the scan goes on the air unless its channels were just there (WifiScanPolicy.h). Otherwise the daemon gets the
      // held results.
      const uint64_t now = continuous_ms();
      if (st.state != NW_STA_UP) gLinkUpMs = 0; else if (!gLinkUpMs) gLinkUpMs = now;
      const sheng_wifi_link link = st.state == NW_STA_UP ? ShengWifiLinkUp : st.state >= NW_STA_AUTH ? ShengWifiLinkJoining : ShengWifiLinkNone;
      if (!sheng_wifi_scan_on_air(&gAir, link, now - gLinkUpMs, nw_wifi_bss_count() > 0, mhz, frequencies, now)) {
        if (!gCachedScan) gCachedScan = thread_call_allocate(cached_scan_done, nullptr);
        static unsigned answered; if (++answered <= 8 || answered % 64 == 0) log(6, "wifi-net: scan %u while joined: answered from the cache", answered);
        gScanning = 1; gHwScanActive = false; gScanCursor = 0; gResultsShown = 24; uint64_t at; clock_interval_to_deadline(2000, kMillisecondScale, &at); thread_call_enter_delayed(gCachedScan, at); return 0; }
      // (a request that meets a scan under way is merged into it by the module, and its own channels may not be visited)
      const bool merged = __atomic_load_n(&gScanning, __ATOMIC_ACQUIRE) != 0;
      if (!merged) {
        const uint32_t cooldown = wifi_proto_scan_cooldown_ms(gLastHwScanDoneMs, now, NUWA_WIFI_SCAN_COOLDOWN_MS);
        if (cooldown) IOSleep(cooldown);
      }
      const uint64_t airNow = continuous_ms();
      gScanning = 1; gHwScanActive = true; gScanCursor = 0; gResultsShown = link == ShengWifiLinkNone ? 0 : 24;
      int result = nw_wifi_scan_frequencies(ssid && ssidLength && ssidLength <= 32 ? ssid : nullptr, ssid && ssidLength <= 32 ? ssidLength : 0,
                                            frequencies ? mhz : nullptr, frequencies);
      if (result) {
        gHwScanActive = false;
        __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
        log(4, "wifi-net: scan submission failed: %d (ch=%u)", result, frequencies);
        return ENETDOWN;
      }
      if (!merged) sheng_wifi_air_mark(&gAir, mhz, frequencies, airNow);
      sheng_wifi_wake(); return 0; }
    case kAssociate: {
      assoc_parameters a{};
      uint32_t authLower = 0, authUpper = 0;
      struct Clear { assoc_parameters &p; ~Clear() { memset(&p, 0, sizeof p); } } clear{a};
      int error = copy_association(rq, a, authLower, authUpper); if (error) return error;
      const bool hasBssid = (a.bssid[0] | a.bssid[1] | a.bssid[2] | a.bssid[3] | a.bssid[4] | a.bssid[5]) != 0;
      const bool hasKey = a.key_length != 0;
      if (!gPower) return ENETDOWN;
      // Consult the physical snapshot too: a just-requested disconnect may not
      // have drained yet, even though getters already report the link as down.
      nw_wifi_status current; nw_wifi_status_get(&current);
      if (current.state >= NW_STA_AUTH) {
        // A matching name does not authenticate the supplied credential.
        // Each explicit request must obtain its own authorization result.
        log(6, "wifi-net: switching network: draining state %u", current.state);
        int error = drain_disconnect(); if (error) return error;
        if (!gPower) return ENETDOWN;
      }
      char pass[65]; memset(pass, 0, sizeof pass); if (hasKey) memcpy(pass, a.key, a.key_length);
      // cipher 6: the daemon already derived the pairwise master key (32 bytes); the module takes it as 64 hex digits
      unsigned keyLength = a.key_length;
      if (hasKey && a.key_cipher == 6 && a.key_length == 32) { static const char hex[] = "0123456789abcdef"; for (int i = 0; i < 32; i++) { pass[2 * i] = hex[a.key[i] >> 4]; pass[2 * i + 1] = hex[a.key[i] & 15]; } keyLength = 64; }
      gAssocResult = kAssocPending; gAssocModern = rq.req_len != sizeof(assoc_request);
      gAssoc900 = rq.req_len == sizeof(assoc_request_900);
      __atomic_store_n(&gLastAuthLower, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&gLastAuthUpper, 0u, __ATOMIC_RELEASE);
      gUserJoin = true; gLinkSuppressed = false;
      __atomic_store_n(&gAssociateRequested, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&gAuthLower, authLower ? authLower : 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&gAuthUpper, authUpper ? authUpper : (hasKey ? 0x10u : 0u), __ATOMIC_RELEASE);
      __atomic_store_n(&gJoinPending, true, __ATOMIC_RELEASE);
      // Snapshot the target AP's BSS (including real RSN/WPA IEs) before join/scan-cache-clear
      // so kCurrentNetwork preserves exact security IEs even if the live scan cache is cleared.
      {
        nw_bss_info cand{};
        nw_bss_info best{};
        bool haveBest = false;
        for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i) {
          if (nw_wifi_bss_get(i, &cand)) continue;
          if (hasBssid) {
            if (!memcmp(cand.bssid, a.bssid, 6)) {
              best = cand;
              haveBest = true;
              break;
            }
          } else if (a.ssid_length > 0 && cand.ssid_len == a.ssid_length && !memcmp(cand.ssid, a.ssid, a.ssid_length)) {
            if (!haveBest || cand.signal_dbm > best.signal_dbm) {
              best = cand;
              haveBest = true;
            }
          }
        }
        if (haveBest) {
          gConnectedBss = best;
          gConnectedBssValid = true;
          gConnectedApPhyCaps = wifi_proto_detect_ie_phy_caps(best.ie, best.ie_len);
        }
      }
      log(6, "wifi-net: join: layout %u, ssid length %u, bssid given %d, key length %u cipher %u", rq.req_len, a.ssid_length, hasBssid, a.key_length, a.key_cipher);
      gKeyed = hasKey; int r = nw_wifi_connect(a.ssid, a.ssid_length, hasBssid ? a.bssid : nullptr, hasKey ? pass : nullptr, hasKey ? keyLength : 0);
      if (!r) sheng_wifi_wake();
      else {
        gAssocResult = kAssocFailed; __atomic_store_n(&gJoinPending, false, __ATOMIC_RELEASE);
        __atomic_store_n(&gAuthLower, 0u, __ATOMIC_RELEASE); __atomic_store_n(&gAuthUpper, 0u, __ATOMIC_RELEASE);
        gConnectedBssValid = false;
        gKeyed = false;
        log(4, "wifi-net: join submission refused: %d", r);
      }
      memset(pass, 0, sizeof pass); memset(&a, 0, sizeof a);
      return r ? EINVAL : 0; }
    case kDisassociate: case kDeauth: log(6, "wifi-net: leave"); disconnect_user(); return 0;
    case kScanCacheClear:
      memset(&gAir, 0, sizeof gAir);
      gLastHwScanDoneMs = 0;
      gScanCursor = 0;
      return 0;
    case kCountryCode: return 0;  // acknowledge the hint; only the driver publishes the effective country
    case kLocale: case kPowerSave: case kCipherKey: return 0;
    case kAuthType: {
      uint32_t at[3] = {0u, 0u, 0u};
      if (rq.req_len >= sizeof(at) && rq.req_data && !copy_in(rq, at, sizeof(at))) {
        if (at[1]) __atomic_store_n(&gAuthLower, at[1], __ATOMIC_RELEASE);
        if (at[2]) __atomic_store_n(&gAuthUpper, at[2], __ATOMIC_RELEASE);
      }
      return 0;
    }
    case kAbortScan: return 0;   // accepted; a running scan still runs to its end (seconds) and reports it
    case kSetProperty: {
      // Apple80211SetProperty (383): wifid sends XML property plists; accept them so its state machine advances.
      uint8_t head[512];
      if (copy_in(rq, head, sizeof head)) return EFAULT;
      char key[64] = "?";
      for (size_t i = 8; i + 6 < sizeof head && head[i]; i++) {
        if (!memcmp(head + i, "<key>", 5)) {
          size_t k = 0; i += 5;
          while (i < sizeof head && head[i] != '<' && head[i] != '\0' && k + 1 < sizeof key) key[k++] = static_cast<char>(head[i++]);
          key[k] = 0; break;
        }
      }
      static char seen[16][64]; static unsigned seenCount; bool known = false;
      for (unsigned i = 0; i < seenCount; i++) if (!strcmp(seen[i], key)) known = true;
      if (!known) { if (seenCount < 16) strlcpy(seen[seenCount++], key, sizeof seen[0]); log(6, "wifi-net: property %s set (accepted)", key); }
      return 0;
    }
    case kHeartbeat: return 0;
    case kExternalPowerState: {
      uint8_t ext = 0;
      if (rq.req_len >= 1 && rq.req_data && !copy_in(rq, &ext, 1)) {
        gExtPowerState = ext ? 1u : 0u;
      }
      return 0;
    }
    default: return EOPNOTSUPP;
    }
  }
  switch (type) {
  case kPower: w[0] = 1; w[1] = 1; w[2] = gPower && st.state != NW_STA_OFF ? 1 : 0; return copy_out(rq, w, 24);
  case kState: {
    unsigned state = gPower && !gLinkSuppressed ? static_cast<unsigned>(map_state(st.state)) : 0u;
    if (gPower && !gLinkSuppressed && __atomic_load_n(&gJoinPending, __ATOMIC_ACQUIRE) && state < 2u) state = 2u;
    return answer_value(rq, state);
  }
  case kOpMode: return answer_value(rq, 1);   // station
  case kAuthType: w[0] = 1;
    w[1] = gPower && !gLinkSuppressed ? __atomic_load_n(&gAuthLower, __ATOMIC_ACQUIRE) : 0u;
    w[2] = gPower && !gLinkSuppressed ? __atomic_load_n(&gAuthUpper, __ATOMIC_ACQUIRE) : 0u;
    w[3] = 0; return copy_out(rq, w, 16); // type metadata only; link success still requires NW_STA_UP
  case kPowerSave: return answer_value(rq, 0);
  case kCardCaps: sheng_wifi_caps_fill(out.raw); return answer_bytes(rq, out.raw, SHENG_WIFI_CAPS_BYTES);   // WifiScan.h
  case kPhyMode:
    w[0] = 1;
    w[1] = WIFI_PHY_SUPPORTED_MASK;
    w[2] = wifi_proto_active_phy_mode(st.state == NW_STA_UP, st.freq_mhz, st.tx_rate_100kbps, gConnectedApPhyCaps);
    return copy_out(rq, w, 12);
  case kSsid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.ssid, st.ssid_len);
  case kBssid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.bssid, 6);
  case kChannel: if (st.state < NW_STA_AUTH) return ENOENT; w[0] = 1; fill_channel(*reinterpret_cast<channel *>(out.raw + 4), st.freq_mhz); return copy_out(rq, w, 16);
  case kRssi: case kNoise: {   // {version, radios, unit (0: dBm), per chain[4], aggregate, extension per chain[4], its aggregate}
    if (type == kRssi && st.state != NW_STA_UP) return ENOENT;
    int32_t rssi = static_cast<int32_t>(st.signal_dbm);
    if (type == kRssi && rssi >= 0) rssi = gLastRssiDbm < 0 ? gLastRssiDbm : -60;
    const uint32_t v = static_cast<uint32_t>(type == kRssi ? rssi : -95);
    w[0] = 1; w[1] = 1; w[2] = 0; for (int i = 3; i < 13; i++) w[i] = v; return copy_out(rq, w, 13 * 4); }
  case kRate: return answer_value(rq, st.state == NW_STA_UP ? st.tx_rate_100kbps / 10 : 0);
  case kTxPower: return answer_value(rq, 15);
  case kDriverVersion: case kHardwareVersion: { const char *v = type == kDriverVersion ? "nativewifi 1" : "WCN7850"; strlcpy(reinterpret_cast<char *>(out.raw), v, 256); return copy_out(rq, out.raw, 256); }
  case kAssociateResult: return answer_value(rq, static_cast<uint32_t>(gAssocResult));
  case kRssiBounds: {   // {version, rssi_min, rssi_max, rssi_threshold} in dBm; without this 22G100 wifid keeps threshold=+7 and rejects all auto-join candidates
    const int32_t bounds[4] = { 1, -100, -10, -85 };
    return copy_out(rq, bounds, sizeof bounds); }
  case kLocale: case kCountryCode: case kSupportedChannels: case kHwSupportedChannels: case kChannelsInfo: {
    const bool fresh = read_regulatory(out.reg, out.driver, gPower && st.state != NW_STA_OFF);
    const char *cc = fresh ? out.reg.cc : "XX";
    if (type == kLocale) return answer_value(rq, country_locale(cc));
    if (type == kCountryCode) return answer_bytes(rq, cc, 3);
    if (!fresh) return EAGAIN;
    if (type != kChannelsInfo) {
      memset(&out.chans, 0, sizeof out.chans);  // overwrites the raw driver snapshot, including unused slots
      out.chans.version = 1;
      out.chans.count = out.reg.count;
      for (unsigned i = 0; i < out.reg.count; ++i) {
        fill_channel(out.chans.list[i], out.reg.rows[i].mhz);
        if (!(out.reg.rows[i].flags & NW_CHAN_INDOOR)) out.chans.list[i].flags |= 0x80;
      }
      return copy_out(rq, &out.chans, sizeof out.chans);
    }
    channels_info_native *ci = static_cast<channels_info_native *>(IOMallocData(sizeof(channels_info_native)));
    if (!ci) return ENOMEM;
    struct FreeCi { channels_info_native *p; ~FreeCi() { IOFreeData(p, sizeof(channels_info_native)); } } freeCi{ci};
    fill_channels_info_native(*ci, out.reg);
    return copy_out(rq, ci, sizeof(*ci)); }
  case kExternalPowerState: return answer_value(rq, gExtPowerState ? 1u : 0u);
  case kScanResult: {
    // A held network that has not been heard for a minute is passed over (WifiScanPolicy.h).
    nw_bss_info &b = out.bss; const int count = nw_wifi_bss_count();
    do {
      if (gScanCursor >= static_cast<unsigned>(count) || nw_wifi_bss_get(static_cast<int>(gScanCursor), &b)) { gScanCursor = 0; return EIO; }   // after the last record
      gScanCursor++;
    } while (sheng_wifi_held_stale(b.age_ms));
    fill_result(out.res, b, rq.req_len);
    if (gResultsShown < 24) { ++gResultsShown; log(6, "wifi-net: scan result %u: %u MHz, %d dBm, %.*s", gScanCursor, b.freq_mhz, b.signal_dbm, b.ssid_len, reinterpret_cast<const char *>(b.ssid)); }
    return copy_out(rq, &out.res, sizeof out.res); }
  case kCurrentNetwork: {
    if (st.state < NW_STA_ASSOC) return ENOENT;
    auto resolveRssi = [&](int32_t bssRssi) -> int16_t {
      if (st.signal_dbm < 0) return static_cast<int16_t>(st.signal_dbm);
      if (bssRssi < 0) return static_cast<int16_t>(bssRssi);
      return static_cast<int16_t>(gLastRssiDbm < 0 ? gLastRssiDbm : -60);
    };
    nw_bss_info &b = out.bss; const int count = nw_wifi_bss_count();
    for (int i = 0; i < count; i++) if (!nw_wifi_bss_get(i, &b) && !memcmp(b.bssid, st.bssid, 6)) {
      gConnectedBss = b;
      gConnectedBssValid = true;
      gConnectedApPhyCaps = wifi_proto_detect_ie_phy_caps(b.ie, b.ie_len);
      fill_result(out.res, b, rq.req_len);
      const int16_t curRssi = resolveRssi(b.signal_dbm);
      out.res.rssi = curRssi;
      out.res.snr = static_cast<int16_t>(wifi_proto_snr_from_rssi(curRssi, -95));
      return copy_out(rq, &out.res, sizeof out.res);
    }
    if (gConnectedBssValid && !memcmp(gConnectedBss.bssid, st.bssid, 6)) {
      b = gConnectedBss; b.age_ms = 0;
      fill_result(out.res, b, rq.req_len);
      const int16_t curRssi = resolveRssi(b.signal_dbm);
      out.res.rssi = curRssi;
      out.res.snr = static_cast<int16_t>(wifi_proto_snr_from_rssi(curRssi, -95));
      return copy_out(rq, &out.res, sizeof out.res);
    }
    uint64_t nowNs = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &nowNs);
    const int16_t curRssi = resolveRssi(0);
    wifi_proto_synthesize_current_network(&out.res, reinterpret_cast<const uint8_t *>(st.ssid),
                                          static_cast<uint8_t>(st.ssid_len <= 32 ? st.ssid_len : 32),
                                          reinterpret_cast<const uint8_t *>(st.bssid), st.freq_mhz,
                                          curRssi, gKeyed, nowNs, rq.req_len);
    return copy_out(rq, &out.res, sizeof out.res); }
  default: return EOPNOTSUPP;
  }
}

// if_ioctl's interface argument for a request whose data is a kernel buffer (wifi_kernel_request).
static const ifnet_t kKernelRequest = reinterpret_cast<ifnet_t>(static_cast<uintptr_t>(1));
errno_t if_ioctl(ifnet_t ifp, unsigned long cmd, void *data) {
  switch (cmd) {
  case SIOCGA80211: case SIOCSA80211: {
    apple80211req *rq = static_cast<apple80211req *>(data);
    if (ifp != kKernelRequest) rq->req_kernel = 0;   // the caller of an ioctl owns those bytes
    const uint32_t len = rq->req_len; const int32_t val = rq->req_val;
    int e = apple80211(cmd == SIOCSA80211, *rq);
    // every request with its answer, for the first few hundred; then a type's first one only
    static unsigned shown; const int type = rq->req_type; const bool first = type >= 0 && type < 256 && !(gLogged[type / 32] & (1u << (type % 32)));
    if (type >= 0 && type < 256) gLogged[type / 32] |= 1u << (type % 32);
    const bool joinState = type == kAssociate || type == kAssociateResult || type == kAuthType || type == kState || type == kDisassociate;
    if (joinState) {
      nw_wifi_status current; visible_status(current);
      log(6, "wifi-net: state op %d %c ret %d sta %u pending %u res %d rssi %d", type,
          cmd == SIOCSA80211 ? 'S' : 'G', e, current.state,
          __atomic_load_n(&gJoinPending, __ATOMIC_ACQUIRE), gAssocResult, current.signal_dbm);
    }
    // (uc: through the interface's user client, which hands the caller this result; ioctl: the caller sees -1 and errno)
    if (shown < 300 || first || joinState) { ++shown; log(6, "wifi-net: request %u: %s type %d %s len %u val %d -> %d (len %u val %d)", shown, ifp == kKernelRequest ? "uc" : "ioctl", type, cmd == SIOCSA80211 ? "set" : "get", len, val, e, rq->req_len, rq->req_val); }
    return e;
  }
  case SIOCGIFMEDIA: {
    struct ifmediareq *m = static_cast<struct ifmediareq *>(data);
    nw_wifi_status st; visible_status(st);
    // the framework lists wireless interfaces by this media type
    m->ifm_current = IFM_IEEE80211 | IFM_AUTO; m->ifm_mask = 0; m->ifm_status = IFM_AVALID | (st.state == NW_STA_UP ? IFM_ACTIVE : 0);
    m->ifm_active = IFM_IEEE80211 | IFM_AUTO; m->ifm_count = 1;
    return 0;
  }
  case SIOCSIFFLAGS: case SIOCSIFMTU: case SIOCADDMULTI: case SIOCDELMULTI: case SIOCSIFADDR: case SIOCDIFADDR: case SIOCSIFMEDIA: return 0;
  default: { static unsigned said; if (said++ < 16) log(6, "wifi-net: interface request %lx not handled", cmd); return EOPNOTSUPP; }
  }
}

// ---- registry entries (see the top of the file in the build: the classes are registered late) ----
}  // namespace
#if !SHENG_WIFI_ETHERNET

class IO80211Controller;
IO80211Controller *gWlanController;
class IO80211Controller : public IOService { OSDeclareDefaultStructors(IO80211Controller); };
OSDefineMetaClassAndStructors(IO80211Controller, IOService);
class IONetworkInterface : public IOService { OSDeclareDefaultStructors(IONetworkInterface); };
OSDefineMetaClassAndStructors(IONetworkInterface, IOService);
// The system's network configuration and wireless daemon tell a wireless interface by its class name.
class IO80211Interface : public IONetworkInterface {
  OSDeclareDefaultStructors(IO80211Interface);
 public:
  IOReturn newUserClient(task_t, void *, UInt32 type, OSDictionary *, IOUserClient **) APPLE_KEXT_OVERRIDE {
    static unsigned said; if (said++ < 4) log(6, "wifi-net: a user client of type %u was asked for: none offered (ioctl path)", static_cast<unsigned>(type));
    return kIOReturnUnsupported;
  }
};
OSDefineMetaClassAndStructors(IO80211Interface, IONetworkInterface);

// The network configuration's interface namer waits for a service of this class, opens it and only then publishes that IOKit is quiet;
// everything that lists interfaces (the wireless daemon among them) waits for that. Interfaces here are named when they are made, so the
// commands it sends (as properties of its connection) are only logged.
class IONetworkStackUserClient : public IOUserClient {
  OSDeclareDefaultStructors(IONetworkStackUserClient);
 public:
  IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE {
    static unsigned said;
    if (said++ < 16) {
      char text[200] = "?";
      if (OSSerialize *s = OSSerialize::withCapacity(512)) { if (properties && properties->serialize(s)) strlcpy(text, s->text(), sizeof text); s->release(); }
      log(6, "wifi-net: network stack command %s", text);
    }
    return kIOReturnSuccess;
  }
  IOReturn clientClose() APPLE_KEXT_OVERRIDE { terminate(); return kIOReturnSuccess; }
};
OSDefineMetaClassAndStructors(IONetworkStackUserClient, IOUserClient);
class IONetworkStack : public IOService {
  OSDeclareDefaultStructors(IONetworkStack);
 public:
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE {
    IONetworkStackUserClient *client = OSTypeAlloc(IONetworkStackUserClient);
    if (!client || !client->initWithTask(task, security, type)) { OSSafeReleaseNULL(client); return kIOReturnNoMemory; }
    if (!client->attach(this)) { client->release(); return kIOReturnError; }
    if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
    log(6, "wifi-net: the network stack was opened (type %u)", static_cast<unsigned>(type));
    *handler = client; return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(IONetworkStack, IOService);

namespace {

IOService *publish(IOService *service, IOService *provider, const char *name) {
  if (!service || !service->attach(provider)) { OSSafeReleaseNULL(service); return nullptr; }
  service->setName(name);
  if (!service->start(provider)) { service->detach(provider); service->release(); return nullptr; }
  service->registerService();
  return service;
}
void publish_registry(const char *ifname) {
  IOService *platform = IOService::getPlatform();
  if (IONetworkStack *stack = OSTypeAlloc(IONetworkStack)) {
    if (!stack->init() || !publish(stack, platform, "IONetworkStack")) log(3, "wifi-net: the network stack service did not start"); else stack->release(); }
  IO80211Controller *controller = OSTypeAlloc(IO80211Controller);
  IO80211Interface *wlan = OSTypeAlloc(IO80211Interface);
  if (!platform || !controller || !wlan || !controller->init() || !wlan->init()) { OSSafeReleaseNULL(controller); OSSafeReleaseNULL(wlan); log(3, "wifi-net: registry objects not made"); return; }
  if (OSData *mac = OSData::withBytes(gMac, 6)) { controller->setProperty("IOMACAddress", mac); mac->release(); }
  controller->setProperty("IOBuiltin", true);
  controller = static_cast<IO80211Controller *>(publish(controller, platform, "ShengWLANController"));
  if (!controller) { wlan->release(); log(3, "wifi-net: the controller did not start"); return; }
  gWlanController = controller;
  controller->retain();
  wlan->setProperty("IOInterfaceName", ifname); wlan->setProperty("BSD Name", ifname); wlan->setProperty("IOInterfaceNamePrefix", "en");
  if (OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32)) { wlan->setProperty("IOInterfaceType", n); n->release(); }
  if (OSNumber *n = OSNumber::withNumber(0ULL, 32)) { wlan->setProperty("IOInterfaceUnit", n); n->release(); }
  wlan->setProperty("IOBuiltin", true); wlan->setProperty("IOPrimaryInterface", true); wlan->setProperty("IO80211InterfaceRole", "Infrastructure");
  if (!publish(wlan, controller, "ShengWLAN")) log(3, "wifi-net: the interface service did not start"); else wlan->release();
  controller->release();
}

}  // namespace

namespace {
ifnet_t gAwdlIf;
uint8_t gAwdlMac[6];
bool gAwdlLink;
bool gAwdlIfUp;
int (*gAwdlOutput)(mbuf_t);
int (*gAwdlRequest)(unsigned long, void *);
int (*gAwdlKernelRequest)(unsigned long, void *, void *, uint32_t);
IOLock *gAwdlEventPipeLock;

IOLock *awdlEventPipeLock() {
  IOLock *lock = __atomic_load_n(&gAwdlEventPipeLock, __ATOMIC_ACQUIRE);
  if (lock) return lock;
  IOLock *candidate = IOLockAlloc();
  if (!candidate) return nullptr;
  if (!__atomic_compare_exchange_n(&gAwdlEventPipeLock, &lock, candidate, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    IOLockFree(candidate);
    return lock;
  }
  return candidate;
}

bool nuwaAwdlBootEnabled() {
  unsigned enabled = 0;
  if (!PE_parse_boot_argn("awdl", &enabled, sizeof enabled) || enabled != 1) return false;
  return true;
}
}  // namespace

class IO80211APIUserClient;
namespace {
IO80211APIUserClient *gAwdlEventPipeClients;
}  // namespace

// Native Apple80211 IOUserClient for awdl0 (IOServiceOpen type 0): delivers
// IOConnectCallStructMethod requests (selector 0), shared-memory event pipe
// ring setup/teardown (selectors 2, 3, 4 + clientMemoryForType 1 & 2), and
// capability probes (selectors 1, 5, 7) to wifip2pd / sharingd / wifid.
class IO80211APIUserClient : public IOUserClient {
  OSDeclareDefaultStructors(IO80211APIUserClient);
  enum { kInputSize = 0x3c30, kRequestAt = 0x3c08, kDataAt = 8, kDataMax = 0x3c00 };
  bool administrator = false;
  IOBufferMemoryDescriptor *eventRingBuffer = nullptr;
  IOBufferMemoryDescriptor *eventRingState = nullptr;
  OSAsyncReference64 eventAsyncRef = {};
  bool eventHaveAsyncRef = false;
  bool eventPipeRegistered = false;
  uint16_t eventSeq = 0;
  IO80211APIUserClient *eventPipeNext = nullptr;

 public:
  bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE {
    if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
    administrator = clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
    return true;
  }
  void haltEventPipe() {
    OSAsyncReference64 oldRef = {};
    bool releaseOld = false;
    IOLock *lock = __atomic_load_n(&gAwdlEventPipeLock, __ATOMIC_ACQUIRE);
    if (lock) {
      IOLockLock(lock);
      if (eventPipeRegistered) {
        for (IO80211APIUserClient **cur = &gAwdlEventPipeClients; *cur; cur = &(*cur)->eventPipeNext) {
          if (*cur == this) {
            *cur = eventPipeNext;
            break;
          }
        }
        eventPipeNext = nullptr;
        eventPipeRegistered = false;
      }
      if (eventHaveAsyncRef) {
        memcpy(oldRef, eventAsyncRef, sizeof(oldRef));
        memset(eventAsyncRef, 0, sizeof(eventAsyncRef));
        eventHaveAsyncRef = false;
        releaseOld = true;
      }
      IOLockUnlock(lock);
    }
    if (releaseOld) releaseAsyncReference64(oldRef);
  }
  IOReturn initEventPipe() {
    IOLock *lock = awdlEventPipeLock();
    if (!lock) return kIOReturnNoMemory;
    IOBufferMemoryDescriptor *ring = nullptr;
    IOBufferMemoryDescriptor *state = nullptr;
    IOLockLock(lock);
    const bool needAlloc = !eventRingBuffer || !eventRingState;
    IOLockUnlock(lock);
    if (needAlloc) {
      const IOOptionBits memOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                   static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
      ring = IOBufferMemoryDescriptor::inTaskWithOptions(
          kernel_task, memOpts, SHENG_AWDL_IOUC_RING_BYTES, page_size);
      state = IOBufferMemoryDescriptor::inTaskWithOptions(
          kernel_task, memOpts, SHENG_AWDL_IOUC_STATE_BYTES, page_size);
      if (!ring || !state) {
        OSSafeReleaseNULL(ring);
        OSSafeReleaseNULL(state);
        return kIOReturnNoMemory;
      }
    }
    IOLockLock(lock);
    if (!eventRingBuffer && ring) {
      eventRingBuffer = ring;
      ring = nullptr;
    }
    if (!eventRingState && state) {
      eventRingState = state;
      state = nullptr;
    }
    if (eventRingBuffer) memset(eventRingBuffer->getBytesNoCopy(), 0, eventRingBuffer->getLength());
    if (eventRingState) memset(eventRingState->getBytesNoCopy(), 0, eventRingState->getLength());
    eventSeq = 0;
    if (!eventPipeRegistered) {
      eventPipeNext = gAwdlEventPipeClients;
      gAwdlEventPipeClients = this;
      eventPipeRegistered = true;
    }
    IOLockUnlock(lock);
    OSSafeReleaseNULL(ring);
    OSSafeReleaseNULL(state);
    return kIOReturnSuccess;
  }
  IOReturn registerEventAsync(IOExternalMethodArguments *args) {
    if (!args || !args->asyncReference || args->asyncWakePort == MACH_PORT_NULL) return kIOReturnBadArgument;
    IOLock *lock = awdlEventPipeLock();
    if (!lock) return kIOReturnNoMemory;
    OSAsyncReference64 nextRef = {};
    const uint32_t count = args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count;
    memcpy(nextRef, args->asyncReference, count * sizeof(io_user_reference_t));
    OSAsyncReference64 oldRef = {};
    bool releaseOld = false;
    IOLockLock(lock);
    if (eventHaveAsyncRef) {
      memcpy(oldRef, eventAsyncRef, sizeof(oldRef));
      releaseOld = true;
    }
    memcpy(eventAsyncRef, nextRef, sizeof(eventAsyncRef));
    eventHaveAsyncRef = true;
    if (!eventPipeRegistered && eventRingBuffer && eventRingState) {
      eventPipeNext = gAwdlEventPipeClients;
      gAwdlEventPipeClients = this;
      eventPipeRegistered = true;
    }
    IOLockUnlock(lock);
    if (releaseOld) releaseAsyncReference64(oldRef);
    return kIOReturnSuccess;
  }
  void pushAwdlEventLocked(uint32_t code, const void *payload, size_t length, uint64_t sec, uint64_t usec) {
    if (!eventRingBuffer || !eventRingState) return;
    uint8_t *ring = static_cast<uint8_t *>(eventRingBuffer->getBytesNoCopy());
    auto *state = static_cast<volatile sheng_awdl_iouc_ring_state *>(eventRingState->getBytesNoCopy());
    if (!ring || !state) return;
    if (sheng_awdl_iouc_ring_write(ring, static_cast<uint32_t>(eventRingBuffer->getLength()),
                                   state, &eventSeq, code, "awdl0", payload, length, sec, usec) &&
        eventHaveAsyncRef) {
      sendAsyncResult64WithOptions(eventAsyncRef, kIOReturnSuccess, nullptr, 0, kIOUserNotifyOptionCanDrop);
    }
  }
  IO80211APIUserClient *nextEventPipeClient() const { return eventPipeNext; }
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE {
    if (!options || !memory) return kIOReturnUnsupported;
    IOLock *lock = __atomic_load_n(&gAwdlEventPipeLock, __ATOMIC_ACQUIRE);
    if (!lock) return kIOReturnNotReady;
    IOReturn rc = kIOReturnBadArgument;
    IOLockLock(lock);
    if (type == 1 && eventRingBuffer) {
      *options = kIOMapReadOnly;
      eventRingBuffer->retain();
      *memory = eventRingBuffer;
      rc = kIOReturnSuccess;
    } else if (type == 2 && eventRingState) {
      *options = 0;
      eventRingState->retain();
      *memory = eventRingState;
      rc = kIOReturnSuccess;
    }
    IOLockUnlock(lock);
    return rc;
  }
  IOReturn clientClose() APPLE_KEXT_OVERRIDE {
    haltEventPipe();
    terminate();
    return kIOReturnSuccess;
  }
  void free() APPLE_KEXT_OVERRIDE {
    haltEventPipe();
    OSSafeReleaseNULL(eventRingBuffer);
    OSSafeReleaseNULL(eventRingState);
    IOUserClient::free();
  }
  static IOReturn answerByte(IOExternalMethodArguments *args, uint8_t value) {
    if (!args->structureOutput || args->structureOutputSize < 1) return kIOReturnBadArgument;
    *static_cast<uint8_t *>(args->structureOutput) = value;
    args->structureOutputSize = 1;
    return kIOReturnSuccess;
  }
  IOReturn request(IOExternalMethodArguments *args) {
    int (*handler)(unsigned long, void *, void *, uint32_t) = gAwdlKernelRequest;
    if (!handler) return ENXIO;
    uint8_t *input = static_cast<uint8_t *>(IOMallocData(kInputSize));
    if (!input) return kIOReturnNoMemory;
    IOReturn result = kIOReturnBadArgument;
    bool have = false;
    if (IOMemoryDescriptor *in = args->structureInputDescriptor) {
      if (in->getLength() == kInputSize && in->prepare() == kIOReturnSuccess) {
        have = in->readBytes(0, input, kInputSize) == kInputSize;
        in->complete();
      }
    } else if (args->structureInput && args->structureInputSize == kInputSize) {
      memcpy(input, args->structureInput, kInputSize);
      have = true;
    }
    if (have) {
      uint32_t code = 0, sent = 0, length = 0;
      memcpy(&code, input, 4);
      memcpy(&sent, input + 4, 4);
      memcpy(&length, input + kRequestAt + 24, 4);
      const bool set = code == SIOCSA80211;
      const uint32_t room = args->structureOutputDescriptor ? args->structureOutputDescriptorSize : args->structureOutputSize;
      if (!length) {
        if (set) length = sent;
        else if (sent) length = sent < room ? sent : room;
        else if (room > 4) length = room < kDataMax ? room : static_cast<uint32_t>(kDataMax);
        memcpy(input + kRequestAt + 24, &length, 4);
      }
      if ((set || code == SIOCGA80211) && length <= kDataMax && sent <= kDataMax) {
        if (set && !administrator) {
          static unsigned privLog;
          if (privLog++ < 8) log(4, "wifi-awdl: uc set rejected (not admin)");
          result = kIOReturnNotPrivileged;
        } else {
          if (sent < length) memset(input + kDataAt + sent, 0, length - sent);
          result = static_cast<IOReturn>(handler(code, input + kRequestAt, input + kDataAt, length));
          if (!result && !set) {
            uint32_t value = 0;
            memcpy(&value, input + kRequestAt + 20, 4);
            memcpy(&length, input + kRequestAt + 24, 4);
            if (length > kDataMax) length = kDataMax;
            const void *from = length ? static_cast<const void *>(input + kDataAt) : &value;
            const uint32_t bytes = length ? length : 4;
            if (IOMemoryDescriptor *out = args->structureOutputDescriptor) {
              const uint32_t n = bytes < args->structureOutputDescriptorSize ? bytes : args->structureOutputDescriptorSize;
              if (out->prepare() != kIOReturnSuccess) result = kIOReturnVMError;
              else {
                if (out->writeBytes(0, from, n) != n) result = kIOReturnVMError;
                else args->structureOutputDescriptorSize = n;
                out->complete();
              }
            } else if (args->structureOutput) {
              const uint32_t n = bytes < args->structureOutputSize ? bytes : args->structureOutputSize;
              memcpy(args->structureOutput, from, n);
              args->structureOutputSize = n;
            }
          }
        }
      }
    }
    IOFreeData(input, kInputSize);
    return result;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                          IOExternalMethodDispatch *, OSObject *, void *) APPLE_KEXT_OVERRIDE {
    switch (selector) {
    case 0: return request(args);
    case 1: return answerByte(args, 1);
    case 2: return registerEventAsync(args);
    case 3: return initEventPipe();
    case 4:
      haltEventPipe();
      return kIOReturnSuccess;
    case 5: return answerByte(args, 1);
    case 7: return answerByte(args, 0);
    default: return kIOReturnUnsupported;
    }
  }
};
OSDefineMetaClassAndStructors(IO80211APIUserClient, IOUserClient);

class IO80211P2PInterface : public IO80211Interface {
  OSDeclareDefaultStructors(IO80211P2PInterface);
 public:
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE {
    if (type != 0 || !handler) return kIOReturnUnsupported;
    if (!gAwdlKernelRequest) return kIOReturnNotReady;
    IO80211APIUserClient *client = OSTypeAlloc(IO80211APIUserClient);
    if (!client || !client->initWithTask(owningTask, securityID, type)) {
      OSSafeReleaseNULL(client);
      return kIOReturnNoMemory;
    }
    if (!client->attach(this)) { client->release(); return kIOReturnError; }
    if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
    *handler = client;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(IO80211P2PInterface, IO80211Interface);

namespace {
errno_t awdl_if_output(ifnet_t, mbuf_t m) {
  int (*output)(mbuf_t) = gAwdlOutput;
  if (output) return static_cast<errno_t>(output(m));
  if (m) mbuf_freem(m);
  return ENOBUFS;
}

errno_t awdl_if_ioctl(ifnet_t ifp, unsigned long cmd, void *data) {
  switch (cmd) {
  case SIOCGA80211: case SIOCSA80211: {
    int (*request)(unsigned long, void *) = gAwdlRequest;
    if (!request || !data) return ENXIO;
    return static_cast<errno_t>(request(cmd, data));
  }
  case SIOCGIFMEDIA: {
    struct ifmediareq *m = static_cast<struct ifmediareq *>(data);
    m->ifm_current = IFM_IEEE80211 | IFM_AUTO;
    m->ifm_mask = 0;
    m->ifm_status = IFM_AVALID | (gAwdlLink ? IFM_ACTIVE : 0);
    m->ifm_active = IFM_IEEE80211 | IFM_AUTO;
    m->ifm_count = 1;
    return 0;
  }
  case SIOCSIFFLAGS: {
    const bool up = ifp && ((ifnet_flags(ifp) & IFF_UP) != 0);
    if (up != gAwdlIfUp) {
      gAwdlIfUp = up;
      sheng_wifi_awdl_radio_power(up ? 1 : 0);
    }
    return 0;
  }
  case SIOCSIFMTU: case SIOCADDMULTI: case SIOCDELMULTI: case SIOCSIFADDR: case SIOCDIFADDR: case SIOCSIFMEDIA: return 0;
  default: return EOPNOTSUPP;
  }
}

void post_awdl_link(bool up) {
  gAwdlLink = up;
  if (!gAwdlIf) return;
  ifnet_set_flags(gAwdlIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
  struct { struct net_event_data data; } payload; memset(&payload, 0, sizeof payload);
  payload.data.if_family = IFNET_FAMILY_ETHERNET; payload.data.if_unit = 0;
  snprintf(payload.data.if_name, sizeof payload.data.if_name, "awdl");
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = KEV_NETWORK_CLASS;
  msg.kev_subclass = KEV_DL_SUBCLASS; msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
  msg.dv[0].data_length = sizeof payload; msg.dv[0].data_ptr = &payload;
  sheng_kev_post(&msg);
}

void publish_awdl0(const uint8_t primary_mac[6]) {
  if (gAwdlIf || !gWlanController || !primary_mac) return;
  memcpy(gAwdlMac, primary_mac, 6);
  // Matches Ath12kWifi nw_p2p_derive_mac(primary, 1) and WifiAwdlCore.h sheng_awdl_derive_mac().
  gAwdlMac[0] = static_cast<uint8_t>(((gAwdlMac[0] ^ 0x04u) & 0xfcu) | 0x02u);

  struct ifnet_init_eparams p; memset(&p, 0, sizeof p);
  p.ver = IFNET_INIT_CURRENT_VERSION; p.len = sizeof p;
  p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
  p.name = "awdl"; p.unit = 0;
  p.family = IFNET_FAMILY_ETHERNET; p.subfamily = IFNET_SUBFAMILY_WIFI; p.type = IFT_ETHER;
  p.output = awdl_if_output; p.demux = ether_demux; p.add_proto = ether_add_proto;
  p.del_proto = ether_del_proto; p.check_multi = ether_check_multi; p.framer = ether_frameout;
  p.ioctl = awdl_if_ioctl; p.event = if_event_stub;
  static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  p.broadcast_addr = bcast; p.broadcast_len = 6;
  ifnet_t ifp = nullptr;
  errno_t e = ifnet_allocate_extended(&p, &ifp);
  if (e || !ifp) { log(3, "wifi-awdl: ifnet allocation failed: %d", e); return; }
  ifnet_set_mtu(ifp, 1500);
  ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff);
  ifnet_set_baudrate(ifp, 1000000000ULL);
  ifnet_set_hdrlen(ifp, 14);
  ifnet_set_addrlen(ifp, 6);
  // IFEF_LOCALNET_PRIVATE | IFEF_IPV6_ND6ALT | IFEF_RESTRICTED_RECV | IFEF_AWDL | IFEF_NOACKPRI
  constexpr uint32_t kAwdlEflags = 0x003e0000u;
  ifnet_set_eflags(ifp, kAwdlEflags, kAwdlEflags);
  e = ifnet_attach(ifp, nullptr);
  if (e) { log(3, "wifi-awdl: ifnet attach failed: %d", e); ifnet_release(ifp); return; }
  ifnet_set_lladdr(ifp, gAwdlMac, 6);
  e = bpf_attach(ifp, DLT_EN10MB, 14, nullptr, nullptr);
  if (e) log(4, "wifi-awdl: bpf attach failed: %d", e);
  gAwdlIf = ifp;
  gAwdlIfUp = true;
  ifnet_set_flags(ifp, IFF_UP, IFF_UP);

  IO80211P2PInterface *p2p = OSTypeAlloc(IO80211P2PInterface);
  if (!p2p || !p2p->init()) {
    OSSafeReleaseNULL(p2p);
    log(3, "wifi-awdl: IO80211P2PInterface alloc failed");
    return;
  }
  p2p->setProperty("IOInterfaceName", "awdl0");
  p2p->setProperty("BSD Name", "awdl0");
  p2p->setProperty("IOInterfaceNamePrefix", "awdl");
  if (OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32)) { p2p->setProperty("IOInterfaceType", n); n->release(); }
  if (OSNumber *n = OSNumber::withNumber(0ULL, 32)) { p2p->setProperty("IOInterfaceUnit", n); n->release(); }
  if (OSData *mac = OSData::withBytes(gAwdlMac, 6)) { p2p->setProperty("IOMACAddress", mac); mac->release(); }
  p2p->setProperty("IOBuiltin", true);
  p2p->setProperty("IO80211VirtualInterfaceRole", "AirLink");
  p2p->setProperty("NativeSandboxGrantProcess", "wifid,airportd,sharingd,wifivelocityd,wifip2pd,rapportd");
  if (!publish(p2p, gWlanController, "ShengAWDL")) {
    log(3, "wifi-awdl: IO80211P2PInterface did not start");
    return;
  }
  p2p->release();
  gAwdlEnabled = true;
  log(6, "wifi-awdl: awdl0 is up, mac %02x:%02x:%02x:%02x:%02x:%02x, eflags 0x%x",
      gAwdlMac[0], gAwdlMac[1], gAwdlMac[2], gAwdlMac[3], gAwdlMac[4], gAwdlMac[5],
      static_cast<unsigned>(ifnet_eflags(ifp)));
}

}  // namespace
extern "C" bool sheng_ethernet_awdl_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                           int (*kernelRequest)(unsigned long, void *, void *, uint32_t)) {
  if (!gAwdlIf || !output) return false;
  gAwdlLink = false;
  gAwdlRequest = request;
  gAwdlKernelRequest = kernelRequest;
  gAwdlOutput = output;
  post_awdl_link(false);
  return true;
}
extern "C" void sheng_ethernet_awdl_link(bool up) { post_awdl_link(up); }
extern "C" ifnet_t sheng_ethernet_awdl_ifnet(void) { return gAwdlIf; }
extern "C" bool sheng_ethernet_awdl_mac(uint8_t out[6]) {
  if (!gAwdlIf || !out) return false;
  memcpy(out, gAwdlMac, 6);
  return true;
}
extern "C" void sheng_ethernet_awdl_post_event(uint32_t code, const void *payload, size_t length) {
  IOLock *lock = __atomic_load_n(&gAwdlEventPipeLock, __ATOMIC_ACQUIRE);
  if (!lock) return;
  clock_sec_t sec = 0;
  clock_usec_t usec = 0;
  clock_get_calendar_microtime(&sec, &usec);
  IOLockLock(lock);
  for (IO80211APIUserClient *c = gAwdlEventPipeClients; c; c = c->nextEventPipeClient()) {
    c->pushAwdlEventLocked(code, payload, length, static_cast<uint64_t>(sec), static_cast<uint64_t>(usec));
  }
  IOLockUnlock(lock);
}

#endif  // !SHENG_WIFI_ETHERNET
namespace {

// en0's IPv4 addresses and packet counts, for the log.
void log_traffic() {
  if (!gIf) return;
  char text[64] = "none"; ifaddr_t *list = nullptr;
  if (!ifnet_get_address_list_family(gIf, &list, AF_INET) && list) {
    if (list[0]) { struct sockaddr_in a; memset(&a, 0, sizeof a);
      if (!ifaddr_address(list[0], reinterpret_cast<struct sockaddr *>(&a), sizeof a)) { const uint8_t *b = reinterpret_cast<const uint8_t *>(&a.sin_addr); snprintf(text, sizeof text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); } }
    ifnet_free_address_list(list); }
  struct ifnet_stats_param stats; memset(&stats, 0, sizeof stats); ifnet_stat(gIf, &stats);
  char tx[160]; nw_wifi_tx_reasons(tx, sizeof tx);
  log(6, "wifi-net: en0 address %s, packets in %llu out %llu; frames to the stack %u, refused %u (last %d)", text, static_cast<unsigned long long>(stats.packets_in),
      static_cast<unsigned long long>(stats.packets_out), gRxFrames, gRxErrors, gRxLastError);
  log(6, "wifi-net: tx %s", tx);
  log(6, "wifi-net: in arp %u ip4 %u dhcp %u ip6 %u other %u", gKindsIn.arp, gKindsIn.ip4, gKindsIn.dhcp, gKindsIn.ip6, gKindsIn.other);
  log(6, "wifi-net: out arp %u ip4 %u dhcp %u ip6 %u other %u", gKindsOut.arp, gKindsOut.ip4, gKindsOut.dhcp, gKindsOut.ip6, gKindsOut.other);
  log(6, "wifi-net: input stalls %u, kicks %u, cleared after a kick %u, longest %u s", gStall.count, gStall.kicks, gStall.cleared, gStall.longest);
  log(6, "wifi-net: rx no buffer %u, chained %u, longest frame %u; tx refused %u", gRxNoBuffer, gRxChains, gRxLongest, gTxRefused);
  log(6, "wifi-net: rx batches %u largest %u", gRxBatches, gRxLargestBatch);
  log(6, "wifi-net: batch 1:%u 2:%u 4:%u 8:%u 16:%u 32:%u 64:%u", gRxBatchSizes[0], gRxBatchSizes[1], gRxBatchSizes[2], gRxBatchSizes[3],
      gRxBatchSizes[4], gRxBatchSizes[5], gRxBatchSizes[6]);
  if (gRxProfile) {
    // Of the WiFi thread's time (WifiProbe's "worker ... active-permille"): what this side of a received frame takes.
    uint64_t alloc = 0, copy = 0, input = 0;
    absolutetime_to_nanoseconds(gRxTime.alloc, &alloc); absolutetime_to_nanoseconds(gRxTime.copy, &copy); absolutetime_to_nanoseconds(gRxTime.input, &input);
    log(6, "wifi-net: rx time ms: buffers %llu copy %llu input %llu", static_cast<unsigned long long>(alloc / 1000000),
        static_cast<unsigned long long>(copy / 1000000), static_cast<unsigned long long>(input / 1000000));
    log(6, "wifi-net: tcp segments in order %u, ahead of a gap %u, late %u", gTcp.inOrder, gTcp.ahead, gTcp.late);
    log(6, "wifi-net: tcp gaps closed after <2ms %u <10ms %u <50ms %u <150ms %u more %u", gTcp.closed[0], gTcp.closed[1], gTcp.closed[2],
        gTcp.closed[3], gTcp.closed[4]);
    // Where the interface's input thread stands at this moment (its frames are those of its last switch away from a processor).
    char where[240];
    if (!boot_kthread_report("dlil_input_en0", where, sizeof where))
      for (size_t at = 0, n = strlen(where); at < n; at += 80) log(6, "wifi-net: input at %u: %.80s", static_cast<unsigned>(at / 80), where + at);
  }
  nw_buffer_stats buffers{}; nw_wifi_buffer_stats_get(&buffers);
  log(6, "wifi-net: buffers live %llu peak %llu dma-alloc %llu failed %llu",
      static_cast<unsigned long long>(buffers.live_dma), static_cast<unsigned long long>(buffers.peak_dma),
      static_cast<unsigned long long>(buffers.dma_allocations), static_cast<unsigned long long>(buffers.allocation_failures));
  log(6, "wifi-net: buffers clones %llu cow %llu expand %llu copied-bytes %llu",
      static_cast<unsigned long long>(buffers.clones), static_cast<unsigned long long>(buffers.cow),
      static_cast<unsigned long long>(buffers.expansions), static_cast<unsigned long long>(buffers.copied_bytes));
  log(6, "wifi-net: dma pool hits %llu misses %llu cached %llu bytes in %llu blocks",
      static_cast<unsigned long long>(buffers.pool_hits), static_cast<unsigned long long>(buffers.pool_misses),
      static_cast<unsigned long long>(buffers.pool_cached_bytes), static_cast<unsigned long long>(buffers.pool_cached_blocks));
  log(6, "wifi-net: rx bulk allocations %u pressure retries %u", gRxBulkAllocations, gRxAllocRetries);
}

// The interface's input thread made runnable and then never run while frames kept coming (i468: from 231 s on, a priority 81 thread with no
// stack, so the DHCP answers never reached the client and the lease was lost). Checked every second: on a stall where that thread is, and
// every processor asked to check its ASTs again, which is what a preemption signal that never arrived would have done.
void check_input() {
  static uint64_t lastIn; static uint32_t lastFrames; static unsigned stalled;
  struct ifnet_stats_param stats; memset(&stats, 0, sizeof stats); ifnet_stat(gIf, &stats);
  const bool moving = stats.packets_in != lastIn, offered = gRxFrames != lastFrames;
  lastIn = stats.packets_in; lastFrames = gRxFrames;
  if (moving) {
    if (stalled) { if (gStall.kicked) gStall.cleared++; log(6, "wifi-net: input moves again after %u s%s", stalled, gStall.kicked ? " and a kick" : ""); }
    stalled = 0; gStall.kicked = false; return;
  }
  if (!offered) return;   // nothing new handed over: an idle link, not a stall
  if (++stalled > gStall.longest) gStall.longest = stalled;
  if (stalled == 1) gStall.count++;
  if (stalled > 3) return;   // reported and kicked twice; the per-ten-seconds line keeps the counts
  char where[240];
  if (boot_kthread_report("dlil_input_en0", where, sizeof where)) log(6, "wifi-net: input thread not found");
  else for (size_t at = 0, n = strlen(where); at < n; at += 90) log(6, "wifi-net: input thread %u: %.90s", static_cast<unsigned>(at / 90), where + at);
  if (stalled < 2) return;   // one quiet second can be a slow thread
  char cpus[240]; const unsigned sent = boot_cpu_kick(cpus, sizeof cpus); gStall.kicks++; gStall.kicked = true;
  for (size_t at = 0, n = strlen(cpus); at < n; at += 90) log(6, "wifi-net: kick %u (%u sent) %u: %.90s", gStall.kicks, sent, static_cast<unsigned>(at / 90), cpus + at);
}

// IOKit's busy services: the network configuration waits for IOKit to be quiet before it names interfaces, and the wireless daemon waits
// for that. Logged each round until the registry is quiet once; leaves first (a busy service whose children are all quiet).
void log_busy() {
  static bool quietSeen; if (quietSeen) return;
  IOService *root = IOService::getServiceRoot(); if (!root) return;
  const UInt32 busy = root->getBusyState();
  if (!busy) { quietSeen = true; log(6, "wifi-net: IOKit is quiet"); return; }
  char line[110]; int at = snprintf(line, sizeof line, "wifi-net: IOKit busy %u:", static_cast<unsigned>(busy)); unsigned shown = 0;
  if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
    while (OSObject *o = it->getNextObject()) {
      IOService *svc = OSDynamicCast(IOService, o); if (!svc || !svc->getBusyState()) continue;
      bool busyChild = false;
      if (OSIterator *ch = svc->getChildIterator(gIOServicePlane)) { while (OSObject *c = ch->getNextObject()) { IOService *cs = OSDynamicCast(IOService, c); if (cs && cs->getBusyState()) { busyChild = true; break; } } ch->release(); }
      if (busyChild) continue;
      if (at < static_cast<int>(sizeof line) - 2) at += snprintf(line + at, sizeof line - at, " %s(%s)", svc->getName(), svc->getMetaClass()->getClassName());
      if (++shown >= 6) break;
    }
    it->release();
  }
  log(6, "%s", line);
}

// While joined, every 10 s: the address, the packet counts and the kinds of traffic (whoever made the join).
void trafficLog(void *, wait_result_t) {
  uint32_t diagnostics = 0; PE_parse_boot_argn("log-wifi", &diagnostics, sizeof diagnostics);
  unsigned readySec = 0;
  for (unsigned second = 1;; ++second) {
    IOSleep(1000); nw_wifi_status st; nw_wifi_status_get(&st);
    age_rx_spares();
#if SHENG_WIFI_ETHERNET
    if (!gIf) { gIf = sheng_ethernet_ifnet(); if (!gIf) continue; }
#endif
    // Nudge wifid's auto-join at 2 s / 8 s / 15 s once en0, the radio and the supplicant are up, if it has not asked for a join yet.
    if (gIf && gPower && st.state >= NW_STA_IDLE && st.state < NW_STA_AUTH &&
        __atomic_load_n(&gAssociateRequested, __ATOMIC_ACQUIRE) == 0u) {
      ++readySec;
      if (readySec == 2u || readySec == 8u || readySec == 15u) {
        log(6, "wifi-net: auto-join nudge at %us (no join request yet)", readySec);
        post_event(kEvPowerChanged, nullptr, 0);
      }
    } else {
      readySec = 0;
    }
    if (diagnostics && second % 10 == 0) {
      nw_control_stats control{}; nw_wifi_control_stats_get(&control);
      log(6, "wifi-net: control session %llu opened %llu closed %llu", static_cast<unsigned long long>(control.active_session),
          static_cast<unsigned long long>(control.connections), static_cast<unsigned long long>(control.disconnections));
      log(6, "wifi-net: control rx %u tx %u accepted %llu dispatched %llu last %u status %u", control.rx_items, control.tx_items,
          static_cast<unsigned long long>(control.accepted), static_cast<unsigned long long>(control.dispatched), control.last_operation, control.last_status);
    }
    if (st.state != NW_STA_UP) continue;
    check_input(); if (second % 10 == 0) log_traffic();
  }
}

// Unattended testing: when the firmware container holds a file named join.txt (the network name on the first line, the key on the second) the
// board joins that network by itself once a scan has found it, with the call the wireless daemon's join makes. Without the file nothing happens.
void autoJoin(void *, wait_result_t) {
  char ssid[33] = {}, psk[65] = {};
  const uint8_t *file = nullptr; size_t length = 0;
  if (sheng_wifi_file("join.txt", &file, &length) || !file || !length) { thread_terminate(current_thread()); return; }
  { size_t i = 0, o = 0; while (i < length && file[i] != '\n' && o < 32) ssid[o++] = static_cast<char>(file[i++]);
    while (i < length && file[i] != '\n') ++i; ++i; o = 0;
    while (i < length && file[i] != '\n' && o < 64) psk[o++] = static_cast<char>(file[i++]); }
  const bool hasPsk = psk[0] != 0; const size_t sl = strlen(ssid), pl = strlen(psk);
  uint32_t mode = 0; PE_parse_boot_argn("wifi-aj", &mode, sizeof mode);
  const bool keep = mode == 2;
  gKeepJoin = keep;
  log(6, "wifi-net: auto join of a network with a %zu byte name and a %zu byte key", sl, pl);
  for (unsigned round = 0; round < 40; ++round) {
    IOSleep(3000);
    log_busy();
    // wifi-aj=2 keeps joining beside the wireless daemon: an unattended run needs the network before that daemon can join one.
    if (gUserJoin && !keep) { log(6, "wifi-net: auto join stops: the wireless daemon took over"); break; }
    nw_wifi_status st; nw_wifi_status_get(&st);
    if (st.state == NW_STA_UP) continue;   // the traffic thread logs the address and the packets
    if (st.state >= NW_STA_AUTH) continue;
    bool found = false;
    if (nw_bss_info *b = static_cast<nw_bss_info *>(IOMallocData(sizeof *b))) {
      for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i)
        if (!nw_wifi_bss_get(i, b) && b->ssid_len == sl && !memcmp(b->ssid, ssid, sl)) { found = true; break; }
      IOFreeData(b, sizeof *b);
    }
    log(6, "wifi-net: auto join round %u: %d networks seen, wanted one %s", round, nw_wifi_bss_count(), found ? "found" : "not found");
    if (found) { gKeyed = hasPsk; const int r = nw_wifi_connect(reinterpret_cast<const uint8_t *>(ssid), sl, nullptr, hasPsk ? psk : nullptr, hasPsk ? pl : 0); log(6, "wifi-net: auto join requested: %d", r); }
    else nw_wifi_scan(nullptr, 0);
  }
  memset(psk, 0, sizeof psk);
  thread_terminate(current_thread());
}

}  // namespace

// Rows for the board log (none before the network side started): what the receive path handed to the stack, the sizes of its
// batches and, with log-wifi=1, where its time on the WiFi thread went and in which order TCP segments arrived (note_order).
extern "C" unsigned sheng_wifi_rx_rows(char rows[][120], unsigned max) {
  unsigned n = 0;
  if (!gGrp) return 0;
  if (n < max) snprintf(rows[n++], 120, "frames %u refused %u/%d nobuf %u batches %u refills %u retries %u chained %u tx-refused %u", gRxFrames, gRxErrors,
                        gRxLastError, gRxNoBuffer, gRxBatches, gRxBulkAllocations, gRxAllocRetries, gRxChains, gTxRefused);
  if (n < max) snprintf(rows[n++], 120, "batch 1:%u 2:%u 4:%u 8:%u 16:%u 32:%u 64:%u", gRxBatchSizes[0], gRxBatchSizes[1], gRxBatchSizes[2],
                        gRxBatchSizes[3], gRxBatchSizes[4], gRxBatchSizes[5], gRxBatchSizes[6]);
  if (!gRxProfile) return n;
  uint64_t alloc = 0, copy = 0, input = 0;
  absolutetime_to_nanoseconds(gRxTime.alloc, &alloc); absolutetime_to_nanoseconds(gRxTime.copy, &copy); absolutetime_to_nanoseconds(gRxTime.input, &input);
  if (n < max) snprintf(rows[n++], 120, "time ms buffers %llu copy %llu input %llu | tcp in-order %u ahead %u late %u", static_cast<unsigned long long>(alloc / 1000000),
                        static_cast<unsigned long long>(copy / 1000000), static_cast<unsigned long long>(input / 1000000), gTcp.inOrder, gTcp.ahead, gTcp.late);
  if (n < max) snprintf(rows[n++], 120, "tcp gaps closed after <2ms %u <10ms %u <50ms %u <150ms %u more %u", gTcp.closed[0], gTcp.closed[1], gTcp.closed[2],
                        gTcp.closed[3], gTcp.closed[4]);
  return n;
}

// Panel changes are hints for awdl0 only. Never touch the station, take the
// AWDL lock or vote on the display workloop, even before attach or on OOM.
static thread_call_t gDisplayPowerCall;
static uint32_t gDisplayPowerWant = 1u;
static uint32_t gWifiSystemSleeping;

static void wifiDisplayPowerAsync(thread_call_param_t, thread_call_param_t) {
  if (!__atomic_load_n(&gWifiSystemSleeping, __ATOMIC_ACQUIRE))
    sheng_wifi_awdl_panel_power(__atomic_load_n(&gDisplayPowerWant, __ATOMIC_ACQUIRE));
}

extern "C" void nuwa_wifi_display_power(bool on) {
  const uint32_t want = on ? 1u : 0u;
  if (__atomic_exchange_n(&gDisplayPowerWant, want, __ATOMIC_SEQ_CST) == want) return;
  if (thread_call_t call = __atomic_load_n(&gDisplayPowerCall, __ATOMIC_SEQ_CST))
    thread_call_enter(call);
}

// Published once after successful AWDL attach. Replay an early panel-off hint.
extern "C" void sheng_wifi_display_start(void) {
  thread_call_t call = thread_call_allocate_with_options(
      wifiDisplayPowerAsync, nullptr, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
  if (!call) return;
  __atomic_store_n(&gDisplayPowerCall, call, __ATOMIC_SEQ_CST);
  if (!__atomic_load_n(&gDisplayPowerWant, __ATOMIC_SEQ_CST)) thread_call_enter(call);
}

extern "C" void sheng_wifi_sleep_radio(int sleeping) {
  thread_call_t call = __atomic_load_n(&gDisplayPowerCall, __ATOMIC_ACQUIRE);
  if (sleeping) {
    // Block new wakes and drain an in-flight panel vote before acknowledging sleep.
    __atomic_store_n(&gWifiSystemSleeping, 1u, __ATOMIC_RELEASE);
    if (call) thread_call_cancel_wait(call);
    sheng_wifi_awdl_sleep_quiesce();
  } else {
    // With no worker, ignore panel hints rather than stranding AWDL after wake.
    const uint32_t want = __atomic_load_n(&gDisplayPowerWant, __ATOMIC_SEQ_CST);
    if (!call || want) sheng_wifi_awdl_panel_power(1);
    __atomic_store_n(&gWifiSystemSleeping, 0u, __ATOMIC_SEQ_CST);
    if (call && want != __atomic_load_n(&gDisplayPowerWant, __ATOMIC_SEQ_CST)) thread_call_enter(call);
  }
}

// Called once the module has a station interface and a hardware address.
extern "C" void sheng_wifi_net_start(const uint8_t mac[6]) {
  if (gIf) return;
#if SHENG_WIFI_ETHERNET
  if (gGrp) return;   // the ifnet comes later there
#endif
  memcpy(gMac, mac, 6);
  gGrp = lck_grp_alloc_init("wifi-net", LCK_GRP_ATTR_NULL); gLock = lck_mtx_alloc_init(gGrp, LCK_ATTR_NULL);
  { uint32_t diagnostics = 0; PE_parse_boot_argn("log-wifi", &diagnostics, sizeof diagnostics); gRxProfile = diagnostics != 0; }
#if SHENG_WIFI_ETHERNET
  (void)if_event_stub;
  // ShengEthernet starts with the late probes, long before the module's firmware is up; it is waited for a little all the same.
  // Its interface hands the wireless framework's Apple80211 requests to the same handler as the module's own interface elsewhere.
  int (*const request)(unsigned long, void *) = [](unsigned long cmd, void *data) -> int { return if_ioctl(nullptr, cmd, data); };
  // The same request from the interface's user client: the 40-byte request and its data in a kernel buffer of `capacity` bytes.
  int (*const kernelRequest)(unsigned long, void *, void *, uint32_t) = [](unsigned long cmd, void *req, void *buffer, uint32_t capacity) -> int {
    if (cmd != SIOCGA80211 && cmd != SIOCSA80211) return EOPNOTSUPP;
    apple80211req rq; memcpy(&rq, req, sizeof rq);
    rq.req_kernel = 1; rq.req_data = reinterpret_cast<user_addr_t>(buffer);
    if (rq.req_len > capacity) rq.req_len = capacity;
    if (!rq.req_len) rq.req_data = 0;
    const int e = if_ioctl(kKernelRequest, cmd, &rq);
    static_cast<apple80211req *>(req)->req_val = rq.req_val; static_cast<apple80211req *>(req)->req_len = rq.req_len;
    return e;
  };
  bool attached = false;
  for (unsigned waited = 0; !(attached = sheng_ethernet_wifi_attach(ethernet_output, request, kernelRequest)) && waited < 30000; waited += 100) IOSleep(100);
  if (!attached) { log(3, "wifi-net: no Ethernet controller (ethernet=1) to carry the module's frames"); return; }
  gIf = sheng_ethernet_ifnet();
  nw_wifi_set_events(&gEvents);
  { uint32_t aj = 0; PE_parse_boot_argn("wifi-aj", &aj, sizeof aj);
    thread_t t = nullptr; if (aj && kernel_thread_start(autoJoin, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    t = nullptr; if (kernel_thread_start(trafficLog, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t); }
  log(6, "wifi-net: carried by en0 (ShengEthernet), hardware address %02x:%02x:%02x:%02x:%02x:%02x, ifnet %s", mac[0], mac[1], mac[2], mac[3],
      mac[4], mac[5], gIf ? "attached" : "not yet named");
#else
  struct ifnet_init_eparams p; memset(&p, 0, sizeof p);
  p.ver = IFNET_INIT_CURRENT_VERSION; p.len = sizeof p; p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO; p.name = "en"; p.unit = 0; p.family = IFNET_FAMILY_ETHERNET; p.subfamily = IFNET_SUBFAMILY_WIFI; p.type = IFT_ETHER;
  p.output = if_output; p.demux = ether_demux; p.add_proto = ether_add_proto; p.del_proto = ether_del_proto; p.check_multi = ether_check_multi; p.framer = ether_frameout;
  p.ioctl = if_ioctl; p.event = if_event_stub; static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }; p.broadcast_addr = bcast; p.broadcast_len = 6;
  // Without NX_NOAUTO the stack puts a compatibility nexus in front of a Wi-Fi "en" interface, and its input no longer goes through the
  // interface's own input thread.
  ifnet_t ifp = nullptr; errno_t e = ifnet_allocate_extended(&p, &ifp);
  if (e || !ifp) { log(3, "wifi-net: ifnet allocation failed: %d", e); return; }
  ifnet_set_mtu(ifp, 1500); ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff); ifnet_set_baudrate(ifp, 54000000ULL);
  ifnet_set_hdrlen(ifp, 14); ifnet_set_addrlen(ifp, 6); ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI, IFEF_ENQUEUE_MULTI);
  e = ifnet_attach(ifp, nullptr);
  if (e) { log(3, "wifi-net: ifnet attach failed: %d", e); ifnet_release(ifp); return; }
  ifnet_set_lladdr(ifp, mac, 6);
  // A driver of its own interface attaches the packet filter itself: the DHCP client sends through it while the interface has no address.
  e = bpf_attach(ifp, DLT_EN10MB, 14, nullptr, nullptr); if (e) log(3, "wifi-net: packet filter attach failed: %d", e);
  gIf = ifp; ifnet_set_flags(ifp, IFF_UP, IFF_UP);
  nw_wifi_set_events(&gEvents);
  publish_registry("en0");
  if (nuwaAwdlBootEnabled()) publish_awdl0(mac);
  // Unattended test credentials are used only with an explicit opt-in.
  { uint32_t aj = 0; PE_parse_boot_argn("wifi-aj", &aj, sizeof aj);
    thread_t t = nullptr; if (aj && kernel_thread_start(autoJoin, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    t = nullptr; if (kernel_thread_start(trafficLog, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t); }
  log(6, "wifi-net: en0 is up, hardware address %02x:%02x:%02x:%02x:%02x:%02x, capabilities 0x%x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
      ifnet_capabilities_enabled(ifp));
#endif
}
