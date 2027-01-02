// SPDX-License-Identifier: BSD-2-Clause
// The cellular bridge: the IOKit side of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl and one
// AppleBasebandPCIInterface per channel, with the user-client classes the sandbox knows them by) over this SoC's modem. ABM and
// BBUpdater talk to these as to an MHI modem; the QMUX channels go to the modem's QMI services over QRTR (coachz_bb_qmux.h), the
// sahara channel is answered by a device end that reads and drops the firmware it is offered (coachz_bb_sahara.h), and the board
// methods are answered by coachz_bb_control.h. Started only with /chosen/coachz-baseband (tools/xnu_screen.py --baseband).
//
// Threads: the Wi-Fi thread owns QRTR (bsd/dev/coachz_wifi.c): it hands modem messages to coachz_baseband_qrtr and sends what
// coachz_baseband_poll gives it. User threads only queue. One lock covers the bridge state and the queues; user memory is copied
// outside it, and asynchronous reads complete on a thread call.
#include "../../../package/NuwaBasebandGate.h"
#include <pexpert/pexpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/thread_call.h>
#include <kern/clock.h>

#include "QcomSdx70Diag.h"

#include "coachz_bb_qmux.h"
#include "MarbleHostFrames.h"
#include "MarbleNasDelivery.h"
extern "C" { volatile uint32_t native_xigua_frames[12],native_xigua_signal_delivery[2][20]; }
#include "coachz_bb_sahara.h"
#include "coachz_bb_control.h"
#include "coachz_bb_channels.h"
#include "MarbleDataPort.h"
#include "MarbleBsp18.h"
#include "coachz_bb_pdp.h"
#include "coachz_bb_esim.h"

#define BB_FRAME_MAX (64u * 1024u)       // one read or write: a QMUX frame, a SAHARA packet or a READ_DATA answer
// Frames waiting for ABM, per channel. At boot the 53 clients' registrations and indications arrive faster than ABM reads; with 64 the
// queue overflowed every boot (5 to 22 frames), a lost VOICE answer made CommCenter reset the baseband (ATCS_TIMEOUT) and lost UIM and
// NAS frames left the SIM and registration state stale until the SIM was reinserted. A dropped frame is a lost answer: keep room.
#define BB_QUEUE 1024u
#define BB_READS 8u                      // asynchronous reads waiting for a frame, per channel
#include "XiguaBasebandQueueBounds.h"
#include "XiguaBasebandControlContext.h"
#include "XiguaBasebandTx.h"
#define BB_TX XBB_TX_LIMIT                        // QMI messages waiting for the Wi-Fi thread
#define BB_SYNC_READ_SECONDS 30u

// Use the same post-PBL image as xigua. Mav23 also supplies xbl_cfg.elf.
#include "MarbleSaharaImages.h"
extern "C" { volatile uint32_t native_xigua_sahara[10]; }

namespace {
struct bb_frame { uint32_t len; uint8_t *data; };
struct bb_read { OSAsyncReference64 reference; IOMemoryDescriptor *memory; uint32_t len; void *owner; };
struct bb_channel {
  bb_frame frames[BB_QUEUE];
  uint32_t head, count;
  bb_read reads[BB_READS];
  uint32_t reads_waiting;
  void *owner;
  uint32_t opens, frames_in, frames_out, frames_dropped, bytes_in, bytes_out;
};
struct bb_tx { uint32_t local_port, node, port, len; uint8_t *data; uint32_t generation; };
}

static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static thread_call_t bb_sahara_start_call;
struct bb_sahara_start_completion {
  OSAsyncReference64 reference;
  uint64_t ready_at;
  uint32_t generation;
  uint32_t direction;
  IOReturn status;
};
static bb_sahara_start_completion bb_sahara_starts[8];
static unsigned bb_sahara_start_count;
static struct cbq_bridge bb_qmux;
static struct cbs_device bb_sahara;
static struct cbc_state bb_control;
static bb_channel *bb_ch;
static bb_tx *bb_txq;
static uint32_t bb_tx_head,bb_tx_count,bb_tx_dropped,bb_tx_bytes,bb_tx_peak,bb_tx_peak_bytes;
static uint32_t bb_tx_invalid,bb_tx_full,bb_tx_byte_refused,bb_tx_alloc_failed,bb_tx_control_failed;
static void bb_pending_add(const bb_tx &entry){
  bb_txq[(bb_tx_head+bb_tx_count++)%XBB_TX_LIMIT]=entry;
  bb_tx_bytes+=entry.len;
  if(bb_tx_count>bb_tx_peak)bb_tx_peak=bb_tx_count;
  if(bb_tx_bytes>bb_tx_peak_bytes)bb_tx_peak_bytes=bb_tx_bytes;
}
static void bb_txq_remove_at(uint32_t off)
{
  const uint32_t idx = (bb_tx_head + off) % XBB_TX_LIMIT;
  bb_tx_bytes -= bb_txq[idx].len;
  if (off == 0) {
    bb_tx_head = (bb_tx_head + 1u) % XBB_TX_LIMIT;
  } else {
    for (uint32_t i = off; i + 1u < bb_tx_count; i++)
      bb_txq[(bb_tx_head + i) % XBB_TX_LIMIT] = bb_txq[(bb_tx_head + i + 1u) % XBB_TX_LIMIT];
  }
  bb_tx_count--;
}
static int (*bb_send)(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length);
static int (*bb_del_client)(uint32_t local_port);
static int bb_published;
static uint32_t bb_private_seen[64], bb_private_count, bb_ctl_logged;
using MarbleOutputFrame = uint8_t[BB_FRAME_MAX];
static MarbleOutputFrame *bb_output_frame;
#define bb_out (*bb_output_frame)
     // answers built under the lock
static struct cbp_client bb_pdp_clients[CBQ_MAX_CLIENTS];
static uint32_t bb_pdp_owners[CBQ_MAX_CLIENTS];
static struct cbd_setup bb_data;         // the data port setup ModemManager runs for IPA (coachz_bb_data.h)
static int bb_data_slot[2] = { -1, -1 }; // the bridge's own DPM and WDA clients
static uint32_t bb_endpoint_fixes, bb_activations;
static uint8_t bb_fix[2048];
static struct cbe bb_esim;
static int bb_esim_slot = -1;
static bb_tx *bb_uim_held;
static uint32_t bb_uim_head, bb_uim_count, bb_uim_bytes;
static uint8_t bb_uim_cid[BB_TX];
static uint8_t *bb_esim_in, *bb_esim_resp;
#define BB_ESIM_BYTES (1024u * 1024u)

static uint64_t bb_now_ms64(void)
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return ns / 1000000ull;
}

static uint32_t bb_now_ms(void)
{
  return (uint32_t)bb_now_ms64();
}

extern "C" {
int coachz_baseband_enabled(void);
void coachz_baseband_configure(int (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), int (*del_client)(uint32_t));
void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port);
int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size);
void coachz_baseband_poll(void);
void coachz_baseband_report(unsigned second);
}

// ------------------------------------------------------------------ device tree
static OSData *bb_chosen(const char *path, const char *key)
{
  IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
  if (!entry) return nullptr;
  OSData *value = OSDynamicCast(OSData, entry->getProperty(key));
  if (value) value->retain();
  entry->release();
  return value;
}

extern "C" int coachz_baseband_enabled(void)
{
  static int cached = -1;
  if (cached < 0) {
    int bb = 0;
    const int present = PE_parse_boot_argn("baseband", &bb, sizeof(bb));
    /* /chosen/coachz-baseband alone must not publish. nuwa gates on baseband= boot-arg. */
    cached = nuwa_baseband_enabled_value(present, bb);
  }
  return cached;
}

// ------------------------------------------------------------------ queues (bb_lock held)
static void bb_complete(thread_call_param_t, thread_call_param_t);
static void bb_complete_sahara_start(thread_call_param_t, thread_call_param_t);

static void bb_init(void)
{
  if (bb_lock) return;
  bb_lock = IOLockAlloc();
  bb_ch = static_cast<bb_channel *>(IOMallocData(sizeof(bb_channel) * CBH_PUBLISHED));
  if (bb_ch) bzero(bb_ch, sizeof(bb_channel) * CBH_PUBLISHED);
  bb_output_frame = static_cast<MarbleOutputFrame *>(IOMallocData(BB_FRAME_MAX));
  bb_complete_call = thread_call_allocate(bb_complete, nullptr);
  bb_sahara_start_call = thread_call_allocate(bb_complete_sahara_start, nullptr);
  bb_txq = static_cast<bb_tx *>(IOMallocData(sizeof(bb_tx)*BB_TX*2));
  if (bb_txq) bb_uim_held=bb_txq+BB_TX;
  cbq_init(&bb_qmux);
  bb_esim_in = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  bb_esim_resp = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  cbe_init(&bb_esim, bb_esim_in, bb_esim_in ? BB_ESIM_BYTES : 0,
           bb_esim_resp, bb_esim_resp ? BB_ESIM_BYTES : 0);
  // Read-only eUICC answers (coachz_bb_esim.h): preserve 16 KiB per entry.
  const uint32_t cache_bytes = CBE_CACHE_ENTRIES * 16384u;
  uint8_t *cache = static_cast<uint8_t *>(IOMallocData(cache_bytes));
  cbe_set_cache(&bb_esim, cache, cache ? cache_bytes : 0);
  cbc_init(&bb_control);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
}

// Probe: QMI header fields of each message (service, type, message, transaction, length, QMI error), never TLV contents, so no APN,
// ICCID, APDU or address reaches the log. UIM, VINYL and WDS print every message; other services the first 6 of a kind, then each
// power of two. A budget keeps the log ring from filling; the periodic report says how many lines it held back.
#define BB_TRACE_KINDS 512u
#define BB_TRACE_BUDGET 6000u
static uint64_t bb_trace_key[BB_TRACE_KINDS];
static uint32_t bb_trace_count[BB_TRACE_KINDS], bb_trace_lines, bb_trace_held;
static void bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
  if (!service || n < 7u) return;   // CTL has its own SDU layout and its own lines
  const uint32_t type = sdu[0], txn = cbd_rd16(sdu + 1), message = cbd_rd16(sdu + 3);
  const uint32_t error = type == 2u ? (cbd_sdu_ok(sdu, n) ? cbd_error(sdu, n) : 0xfffeu) : 0u;
  const uint64_t key = 1u + ((uint64_t)((uint32_t)dir[0] << 8 | (uint32_t)dir[4]) << 48 |(uint64_t)service << 40 | (uint64_t)type << 32 |
    (uint64_t)message << 16 | error);
  uint32_t count = 0;
  for (uint32_t i = 0, at = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 55) % BB_TRACE_KINDS; i < BB_TRACE_KINDS; i++, at = (at + 1) % BB_TRACE_KINDS) {
    if (bb_trace_key[at] != key && bb_trace_key[at]) continue;
    bb_trace_key[at] = key;
    count = ++bb_trace_count[at];
    break;
  }
  const bool always = service == CBE_SVC_UIM || service == CBE_SVC_VINYL || service == CBD_SVC_WDS;
  if (!always && count > 6u && (count & (count - 1u))) return;
  if (bb_trace_lines >= BB_TRACE_BUDGET) { bb_trace_held++; return; }
  bb_trace_lines++;
  printf("COACHZ qmi: %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x n %u t %u\n",
         dir, channel, service, cid, type, message, txn, n, error, count, bb_now_ms());
}
// A QMUX frame (I/F type 1, length, flags, service, client id, then the SDU).
static void bb_trace_frame(const char *dir, uint32_t channel, const uint8_t *frame, uint32_t len)
{
  if (len >= CBQ_HDR + 7u && frame[0] == 1u) bb_trace(dir, channel, frame[4], frame[5], frame + CBQ_HDR, len - CBQ_HDR);
}

static void mnQueued(unsigned,uint8_t *,unsigned);
static void bb_enqueue_owned(uint32_t channel,uint8_t *copy,uint32_t len)
{
  if (channel==CBH_QMUX1 || channel==CBH_QMUX2) {
    marbleNasDelivery(copy,len,native_xigua_signal_delivery[channel==CBH_QMUX2]);
    mnQueued(channel==CBH_QMUX2,copy,len);
  }
  bb_channel *c=&bb_ch[channel];
  c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
  c->frames_out++;
  c->bytes_out += len;
  IOLockWakeup(bb_lock, c, false);
  if (c->reads_waiting && bb_complete_call) thread_call_enter(bb_complete_call);
}

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
  if (channel == CBH_QMUX1 || channel == CBH_QMUX2) {
    if (!marbleHostFrame(data,len)) { ++native_xigua_frames[2]; return; }
    ++native_xigua_frames[channel==CBH_QMUX2];
    if (data[4]==3 && data[6]==2 && cbq_rd16(data+9)==0x4d) ++native_xigua_frames[3];
    bb_trace_frame("to-host", channel == CBH_QMUX1 ? 1u : 2u, data, len);
  }
  bb_channel *c = &bb_ch[channel];
  uint8_t *copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || c->count == BB_QUEUE) {
    if (copy) IOFreeData(copy, len);
    // Probe: which answer was lost (header fields only).
    if (c->frames_dropped < 32u)
      printf("COACHZ baseband: dropped frame for ABM on channel %u (%s, %u queued, %u bytes) svc 0x%x type %u msg 0x%x\n", channel,
             copy ? "queue full" : "no memory", c->count, len, len > 4 ? data[4] : 0u, len > CBQ_HDR ? data[CBQ_HDR] : 0u,
             len > CBQ_HDR + 4 ? (uint32_t)(data[CBQ_HDR + 3] | data[CBQ_HDR + 4] << 8) : 0u);
    c->frames_dropped++;
    return;
  }
  memcpy(copy, data, len);
  bb_enqueue_owned(channel,copy,len);
}

static bb_frame bb_pop(uint32_t channel)
{
  bb_channel *c = &bb_ch[channel];
  bb_frame f = { 0, nullptr };
  if (!c->count) return f;
  f = c->frames[c->head];
  c->head = (c->head + 1) % BB_QUEUE;
  c->count--;
  return f;
}

static void bb_flush(uint32_t channel)
{
  for (bb_frame f = bb_pop(channel); f.data; f = bb_pop(channel)) IOFreeData(f.data, f.len);
}

// A QMI message for the modem, sent by the Wi-Fi thread from coachz_baseband_poll.
static bool bb_queue_tx(uint32_t local_port,uint32_t node,uint32_t port,const uint8_t *data,uint32_t len)
{
  const uint32_t slot=local_port-CBQ_PORT_BASE;
  const bool control=slot<CBQ_MAX_CLIENTS&&bb_qmux.client[slot].used&&bb_qmux.client[slot].channel==CBQ_INTERNAL;
  enum XbbTxAdmission allowed=data?xbb_tx_admit(bb_tx_count+bb_uim_count,bb_tx_bytes+bb_uim_bytes,len,control):XbbTxInvalid;
  if(slot>=CBQ_MAX_CLIENTS || !bb_qmux.client[slot].used) allowed=XbbTxInvalid;
  if(allowed!=XbbTxAccept){
    bb_tx_dropped++;if(control)bb_tx_control_failed++;
    if(allowed==XbbTxFull)bb_tx_full++;else if(allowed==XbbTxBytes)bb_tx_byte_refused++;else bb_tx_invalid++;
    return false;
  }
  uint8_t *copy=static_cast<uint8_t *>(IOMallocData(len));
  if(!copy){bb_tx_dropped++;bb_tx_alloc_failed++;if(control)bb_tx_control_failed++;return false;}
  memcpy(copy,data,len);bb_pending_add({local_port,node,port,len,copy,bb_qmux.generation[slot]});
  if(control)bb_trace("int-tx",0,bb_qmux.client[slot].service,bb_qmux.client[slot].cid,data,len);
  return true;
}

// BBUEUR13Loader pushes the SBL with SendImage on pbl, frees that transport, opens sahara and waits 40 s for the loaded SBL's HELLO there. So the
// HELLO goes out when sahara opens after a SendImage.
static bool bb_boot_image_sent;
// Per-boot PBL telemetry. Keep only selector counts and sizes, never image contents or addresses.
// 0..12 selectors, 13 unknown, 14 async images, 15 reply errors, 16..20 register sizes,
// 21 last image size, 22 last async reply status, 23 SAHARA HELLO count.
static uint32_t bb_pbl_stats[24] __attribute__((used));
extern "C" { volatile uint32_t native_xigua_transport[32]; }
static inline void marble_transport_count(unsigned i)
{
  __atomic_fetch_add(&native_xigua_transport[i], 1u, __ATOMIC_RELAXED);
}

static void bb_sahara_restart(void)
{
  struct cbs_out o;
  __atomic_fetch_add(&native_xigua_transport[16], bb_ch[CBH_SAHARA].count, __ATOMIC_RELAXED);
  bb_flush(CBH_SAHARA);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
  __atomic_fetch_add(&bb_pbl_stats[23], 1u, __ATOMIC_RELAXED);
  cbs_start(&bb_sahara, &o);
  native_xigua_sahara[0] = bb_sahara.images[0];
  ++native_xigua_sahara[1];
  for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
  if (bb_ch[CBH_SAHARA].count) marble_transport_count(17);
  printf("COACHZ baseband: sahara hello\n");
}

static void bb_private_note(uint32_t service, uint32_t message)
{
  const uint32_t key = service << 16 | (message & 0xffff);
  for (uint32_t i = 0; i < bb_private_count; i++)
    if (bb_private_seen[i] == key) return;
  if (bb_private_count < 64) bb_private_seen[bb_private_count++] = key;
  printf("COACHZ baseband: private QMI service 0x%x message 0x%x answered not supported\n", service, message);
}

// ------------------------------------------------------------------ data port setup (bb_lock held)
static void bb_data_step(void)
{
  uint8_t sdu[128];
  uint32_t service = 0;
  const uint32_t n = cbd_next(&bb_data, sdu, sizeof sdu, &service);
  if (!n) {
    printf("COACHZ baseband: data port: DPM open %s 0x%x; WDA set data format error 0x%x, link %d, uplink %d, downlink %d (asked %u), %d datagrams, %d bytes\n",
           bb_data.has_dpm ? "error" : "skipped, no service,", bb_data.dpm_error, bb_data.wda_error, (int)bb_data.llp, (int)bb_data.ul_dap,
           (int)bb_data.dl_dap, cbd_daps[bb_data.dap_index], (int)bb_data.dl_datagrams, (int)bb_data.dl_size);
    return;
  }
  int *slot = &bb_data_slot[service == CBD_SVC_DPM ? 0 : 1];
  if (*slot < 0) *slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, service);
  const struct cbq_server *server = cbq_server_find(&bb_qmux, service);
  if (*slot < 0 || !server) {
    printf("COACHZ baseband: data port: no client for service %u\n", service);
    bb_data.step = CBD_DONE;
    return;
  }
  if(!bb_queue_tx(CBQ_PORT_BASE+(uint32_t)*slot,server->node,server->port,sdu,n)){
    if(service==CBD_SVC_DPM)bb_data.dpm_error=0xffffu;else bb_data.wda_error=0xffffu;
    bb_data.get_verified=0;bb_data.step=CBD_DONE;
    printf("XIGUA baseband QMI queue: required data setup enqueue refused service=%u\n",service);
  }
}

static void bb_data_start(void)
{
  if (bb_data.step != CBD_IDLE) return;
  bb_data.has_dpm = cbq_server_find(&bb_qmux, CBD_SVC_DPM) != nullptr;
  bb_data.has_wda = cbq_server_find(&bb_qmux, CBD_SVC_WDA) != nullptr;
  bb_data_step();
}

// WDS is still entirely owned by CommCenter. Observe only wire lifecycle facts, never credentials or addresses.
static void bb_pdp_note(uint32_t local_port, uint32_t cid, uint32_t channel, const uint8_t *sdu, uint32_t n)
{
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot >= CBQ_MAX_CLIENTS || !cbd_sdu_ok(sdu, n)) return;
  const uint32_t owner = 1u + cid + (channel << 8);
  if (bb_pdp_owners[slot] != owner) {
    bzero(&bb_pdp_clients[slot], sizeof bb_pdp_clients[slot]);
    bb_pdp_clients[slot].family = 4; // WDS default family, overridden by Set IP Family or Start Network
    bb_pdp_owners[slot] = owner;
  }
  cbp_client &c = bb_pdp_clients[slot];
  if (cbp_observe(&c, sdu, n))
    printf("COACHZ pdp: WDS type %u message 0x%x txn %u mux %u family %u active %u error %u address-fields %u\n",
      sdu[0], cbd_rd16(sdu + 3), cbd_rd16(sdu + 1), c.mux, c.family, c.active,
      sdu[0] == 2 ? cbd_error(sdu, n) : 0, c.settings);
  const bool start_failed = sdu[0] == 2 && cbd_rd16(sdu + 3) == CBP_START && cbd_error(sdu, n);
  if (start_failed || (sdu[0] == 4 && cbd_rd16(sdu + 3) == CBP_STATUS && !c.active)) {
    // libqmi WDS 0x20 responses and 0x22 indications use the same call-end TLVs.
    uint32_t reason_size = 0, verbose_size = 0;
    const uint8_t *reason = cbd_find(sdu, n, 0x10, &reason_size);
    const uint8_t *verbose = cbd_find(sdu, n, 0x11, &verbose_size);
    printf("COACHZ pdp: %s cid %u channel %u mux %u family %u reason-present %u reason %u verbose-present %u type %u code %d\n",
      start_failed ? "start failed" : "disconnected", cid, channel, c.mux, c.family, reason && reason_size == 2u,
      reason && reason_size == 2u ? cbd_rd16(reason) : 0u, verbose && verbose_size == 4u,
      verbose && verbose_size == 4u ? cbd_rd16(verbose) : 0u,
      verbose && verbose_size == 4u ? static_cast<int16_t>(cbd_rd16(verbose + 2)) : 0);
  }
}

#include "MarbleCommCenter.inc"
#include "MarbleDataOwner.inc"
#include "MarbleWdsOwner.inc"
#include "MarbleNasBridge.inc"
extern "C" { volatile uint32_t native_xigua_voice_host[2][12]; }
#include "MarbleVoiceBindings.inc"
#include "MarblePdc.inc"
#include "CommCenterAttachProfile.inc"
#include "CommCenterUimRecovery.inc"
static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu);

// A request for the modem, with the data port named as this modem has it.
static void bb_to_modem(const struct cbq_result &r, const uint8_t *sdu)
{
  if (bb_native_power_block_radio_request(r,sdu)) return;
  if (maHostReset(r,sdu)) return;
  if (mpRequest(r,sdu)) return;
  if (!cbd_board_request_allowed(r.service,sdu,r.len) || !bb_embedded_host_allowed(r.service,sdu,r.len)) {
    const uint32_t n=cbq_private_answer(sdu,r.service,r.cid,CBQ_ERR_NOT_SUPPORTED,nullptr,0,bb_out,sizeof bb_out);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1,bb_out,n);
    return;
  }
  if (bb_attach_answer(r, sdu)) return;
  if (mdHost(r,sdu) || marbleNasHost(r, sdu)) return;
  if (r.service == CBD_SVC_WDS) bb_pdp_note(r.local_port, r.cid, r.channel, sdu, r.len);
  if (r.service == CBE_SVC_UIM && bb_esim.route_failed) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_INTERNAL, nullptr, 0, bb_out, BB_FRAME_MAX);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    return;
  }
  if (r.service == CBE_SVC_UIM && bb_esim_in && bb_esim_resp &&
      (bb_esim.freeze || (!bb_esim.slots.known && r.len >= 7 && cbd_rd16(sdu + 3) == CBE_UIM_GET_CARD_STATUS))) {
    uint8_t *copy = xbb_tx_admit(bb_tx_count+bb_uim_count,bb_tx_bytes+bb_uim_bytes,r.len,0)==XbbTxAccept ? static_cast<uint8_t *>(IOMallocData(r.len)) : nullptr;
    if (copy) {
      memcpy(copy, sdu, r.len);
      const uint32_t slot = (bb_uim_head + bb_uim_count++) % BB_TX;
      bb_uim_held[slot] = { r.local_port, r.node, r.port, r.len, copy, bb_qmux.generation[r.local_port-CBQ_PORT_BASE] };
      bb_uim_bytes+=r.len;
      bb_uim_cid[slot] = r.cid;
    } else {
      const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE, nullptr, 0, bb_out, BB_FRAME_MAX);
      if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    }
    return;
  }
  const struct cbd_fix f = cbd_endpoint_fix(r.service, sdu, r.len, bb_fix, sizeof bb_fix);
  if (!f.len) {
    if (bb_queue_tx(r.local_port, r.node, r.port, sdu, r.len)) {
      bb_attach_record_request(r, sdu);
      bb_sim_request(r, sdu);
      bb_uim_recovery_request(r, sdu);
      bb_voice_bind_sent(r, sdu, sdu);
    }
    return;
  }
  if (bb_endpoint_fixes++ < 8)
    printf("COACHZ baseband: data port: service %u message 0x%x endpoint %u/%u %s %u/%u\n", r.service, (uint32_t)(sdu[3] | sdu[4] << 8),
           f.before_type, f.before_interface, f.inserted ? "added as" : "now", CBD_EP_EMBEDDED, CBD_EP_INTERFACE);
  bb_queue_tx(r.local_port, r.node, r.port, bb_fix, f.len);
}

// eSIM control runs on the same QRTR owner as the other QMI traffic (bb_lock held).
// Only explicit VINYL commands may switch slots or send an APDU. Idle discovery reads slot status.
static void bb_esim_step(void)
{
  if (!bb_esim_in || !bb_esim_resp) return;
  const struct cbq_server *server = cbq_server_find(&bb_qmux, CBE_SVC_UIM);
  if (!server) return;
  if (bb_esim_slot < 0) bb_esim_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, CBE_SVC_UIM);
  if (bb_esim_slot < 0) return;
  const uint32_t now = bb_now_ms();
  while (!bb_esim.freeze && !bb_esim.route_failed && (bb_esim.slots.known || (bb_esim.step == CBE_S_IDLE && bb_esim.txn)) &&
         bb_uim_count && bb_tx_count < BB_TX) {
    bb_tx &held = bb_uim_held[bb_uim_head];
    const uint32_t index = held.local_port - CBQ_PORT_BASE;
    bb_uim_bytes-=held.len;
    if (index < CBQ_MAX_CLIENTS && bb_qmux.client[index].used && bb_qmux.client[index].service == CBE_SVC_UIM &&
        bb_qmux.generation[index]==held.generation && bb_qmux.client[index].cid == bb_uim_cid[bb_uim_head]) {
      const auto &client = bb_qmux.client[index];
      const cbq_result request = {CBQ_TO_MODEM, held.len, held.node, held.port, held.local_port,
                                  client.channel, client.service, client.cid};
      bb_sim_request(request, held.data);
      bb_uim_recovery_request(request, held.data);
      bb_pending_add(held);
    } else IOFreeData(held.data, held.len);
    bb_uim_head = (bb_uim_head + 1) % BB_TX; bb_uim_count--;
  }
  for (uint32_t i = 0; i < CBE_JOBS; i++) {
    struct cbe_job *j = &bb_esim.job[i];
    if (j->state && cbq_client_find(&bb_qmux, j->channel, CBE_SVC_VINYL, j->cid) < 0) {
      if ((int)i == bb_esim.active) cbe_finish(&bb_esim, 1, CBE_R_INACTIVE, 0, now);
      else j->state = CBE_J_FREE;
    }
  }
  if (bb_esim.session && bb_esim.active < 0 &&
      cbq_client_find(&bb_qmux, bb_esim.session_channel, CBE_SVC_VINYL, bb_esim.session_cid) < 0)
    cbe_session_release(&bb_esim, now, 2);
  cbe_tick(&bb_esim, now);
  if (bb_esim.req_len) {
    const uint32_t queued = bb_tx_count;
    bb_queue_tx(CBQ_PORT_BASE + (uint32_t)bb_esim_slot, server->node, server->port, bb_esim.req, bb_esim.req_len);
    if (bb_tx_count != queued) bb_esim.req_len = 0;
  }
  for (uint32_t i = 0; i < 4 && bb_esim.done_pending; i++) {
    const struct cbe_job *done = &bb_esim.done;
    if (cbq_client_find(&bb_qmux, done->channel, CBE_SVC_VINYL, done->cid) < 0) {
      if (bb_esim.step == CBE_S_IDLE) bb_esim.done_pending = 0;
      break;
    }
    const uint32_t channel = done->channel ? CBH_QMUX2 : CBH_QMUX1;
    if (bb_ch[channel].count == BB_QUEUE) break;
    const uint32_t chunk = bb_esim.done_chunk, pending = bb_esim.done_pending, queued = bb_ch[channel].count;
    uint8_t qmux = 0;
    const uint32_t n = cbe_output(&bb_esim, &qmux, bb_out, BB_FRAME_MAX);
    if (!n) break;
    bb_push(channel, bb_out, n);
    if (bb_ch[channel].count == queued) { bb_esim.done_chunk = chunk; bb_esim.done_pending = (uint8_t)pending; break; }
  }
  struct cbe_event event;
  while (cbe_take_event(&bb_esim, &event))
    printf("COACHZ baseband: esim event %u a%u b%u c%u d%u e%u\n", event.kind, event.a, event.b, event.c, event.d, event.e);
}

#include "MarbleCarrier.inc"
#include "MarbleCarrierRead.inc"
#include "MarbleMfse.h"
extern "C" { volatile uint32_t native_xigua_mfse[8]; }

// A private request the bridge answers itself: 1 when it did.
static int bb_private_answer(uint32_t channel, const struct cbq_result &r, const uint8_t *sdu)
{
  const uint32_t message = (uint32_t)(sdu[3] | sdu[4] << 8);
  if (r.service==0x2cu) {
    const uint32_t n=marbleMfse(r,sdu,bb_out,BB_FRAME_MAX);
    ++native_xigua_mfse[n?(message==0x20?1:2):3];
    if (!n) return 0;
    bb_push(channel,bb_out,n);
    return 1;
  }
  if (r.service == CBE_SVC_VINYL) {
    const uint32_t n = bb_esim_in && bb_esim_resp ?
      cbe_host(&bb_esim, r.channel, r.cid, sdu, r.len, bb_out, BB_FRAME_MAX, bb_now_ms()) :
      cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_NO_MEMORY, nullptr, 0, bb_out, BB_FRAME_MAX);
    if (!n) return 0;
    if (n != CBE_DEFERRED) bb_push(channel, bb_out, n);
    return 1;
  }
  // Carrier bundle files (coachz_bb_data.h): accepted and dropped, each segment acknowledged with the next segment number.
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SEND_FILE) {
    struct cbd_file_segment f;
    if (!cbd_bsp_file_segment(sdu, r.len, &f)) return 0;
    mpClear();
    ++native_xigua_mfse[4];
    uint8_t tlvs[8];
    const uint32_t t = cbd_bsp_file_answer(&f, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, BB_FRAME_MAX);
    if (n) bb_push(channel, bb_out, n);
    if (f.segment + 1u == f.count) {
      // The file is complete: report it received as an Apple modem does (FileTransferStatus), or CommCenter times out after 22 s.
      ++native_xigua_mfse[5];
      uint8_t done[12];
      const uint32_t d = cbd_bsp_file_done(&f, done, sizeof done);
      const uint32_t m = cbq_private_indication(CBD_BSP_FILE_TRANSFER_STATUS, r.service, r.cid, done, d, bb_out, BB_FRAME_MAX);
      if (m) bb_push(channel, bb_out, m);
      printf("COACHZ baseband: carrier file type %u taken (%u segments, last %u bytes), dropped, transfer status sent\n", f.type, f.count, f.bytes);
    }
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_CHIP_INFO) {
    uint8_t tlvs[12];
    const uint32_t t = cbd_bsp_chip_info(cbs_effective_chip_id(), CBS_SERIAL, tlvs, sizeof tlvs);
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, t, bb_out, BB_FRAME_MAX);
    if (n) bb_push(channel, bb_out, n);
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_SET_CONFIG) {
    ++native_xigua_mfse[6];
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, nullptr, 0, bb_out, BB_FRAME_MAX);
    if (n) bb_push(channel, bb_out, n);
    printf("COACHZ baseband: baseband config (SetConfig) taken\n");
    return 1;
  }
  if (r.service == CBD_SVC_BSP && message == CBD_BSP_ACTIVATION_REGISTER) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, 0, 0, bb_out, BB_FRAME_MAX);
    if (n) bb_push(channel, bb_out, n);
    if (n) mcRegister(channel, r);
    return 1;
  }
  return 0;
}

// One write from ABM on a channel, after its bytes were copied in.
static void bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
  bb_channel *c = &bb_ch[channel];
  c->frames_in++;
  c->bytes_in += len;
  if (channel == CBH_SAHARA) {
    const enum cbs_state before = bb_sahara.state;
    for (uint32_t at = 0; at < len && bb_sahara.state != CBS_FAILED;) {
      struct cbs_out o;
      const uint32_t used = cbs_receive(&bb_sahara, data + at, len - at, &o);
      for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
      if (!used) break;
      at += used;
    }
    // Keep only protocol counts across reopen and power-cycle. No payload bytes.
    auto *stats = native_xigua_sahara;
    stats[2] = bb_sahara.last_command;
    stats[3] = bb_sahara.host_mode;
    stats[4] = bb_sahara.host_status;
    stats[5] = bb_sahara.requests;
    stats[6] = uint32_t(bb_sahara.bytes);
    if (before == CBS_WAIT_HELLO_RESP && bb_sahara.state != before) ++stats[7];
    if (bb_sahara.state != before && bb_sahara.state == CBS_FINISHED) ++stats[8];
    if (bb_sahara.state != before && bb_sahara.state == CBS_FAILED) ++stats[9];
    if (bb_sahara.state != before && bb_sahara.state == CBS_COMMAND)
      printf("COACHZ baseband: sahara command mode\n");
    if (bb_sahara.state != before && (bb_sahara.state == CBS_FINISHED || bb_sahara.state == CBS_FAILED || bb_sahara.state == CBS_WAIT_DONE))
      printf("COACHZ baseband: sahara %s, image %u of %u (id 0x%x), host mode %u status %u, last command %u, %u requests, %llu bytes\n",
             bb_sahara.state == CBS_FINISHED ? "finished" : bb_sahara.state == CBS_FAILED ? "failed" : "image read",
             bb_sahara.image_index + 1, bb_sahara.image_count, bb_sahara.images[bb_sahara.image_index], bb_sahara.host_mode,
             bb_sahara.host_status, bb_sahara.last_command, bb_sahara.requests, bb_sahara.bytes);
    return;
  }
  if (channel==CBH_REFS) ++native_xigua_mfse[7];
  if (channel != CBH_QMUX1 && channel != CBH_QMUX2) return;   // counted above, nothing behind it yet
  const uint32_t qmux = channel == CBH_QMUX1 ? 0 : 1;
  bb_trace_frame("host", qmux + 1u, data, len);
  const struct cbq_result r = cbq_from_host(&bb_qmux, qmux, data, len, bb_out, BB_FRAME_MAX);
  switch (r.kind) {
  case CBQ_TO_HOST:
    bb_push(channel, bb_out, r.len);
    if (r.service==0x2cu && r.local_port && cbq_rd16(data+CBQ_HDR+2)==CBQ_CTL_GET_CLIENT_ID)
      ++native_xigua_mfse[0];
    // The first WDS client ABM takes: set the data port up as ModemManager does before its first bind,
    // unless IPA INIT_DRIVER is still in flight (MarbleDataOwner will run DPM/WDA as soon as it completes).
    if (r.service == CBD_SVC_WDS && r.local_port && cbq_rd16(data + CBQ_HDR + 2) == CBQ_CTL_GET_CLIENT_ID &&
        !(native_xigua_data[0] && marble_data_ipa_deferring()))
      bb_data_start();
    if (bb_qmux.ctl_other != bb_ctl_logged) {
      bb_ctl_logged = bb_qmux.ctl_other;
      printf("COACHZ baseband: CTL message 0x%x accepted without action\n", (uint32_t)(data[CBQ_HDR + 2] | data[CBQ_HDR + 3] << 8));
    }
    break;
  case CBQ_TO_MODEM:
    // Apple's report configuration this modem's firmware does not know (coachz_bb_data.h): accepted here, not forwarded.
    if (cbd_vendor_reporting(r.service, data + CBQ_HDR, r.len)) {
      const uint32_t n = cbq_private_answer(data + CBQ_HDR, r.service, r.cid, 0, nullptr, 0, bb_out, BB_FRAME_MAX);
      if (n) bb_push(channel, bb_out, n);
      break;
    }
    bb_to_modem(r, data + CBQ_HDR);
    break;
  case CBQ_PRIVATE: {
    const uint8_t *sdu = data + CBQ_HDR;
    if (bb_private_answer(channel, r, sdu)) break;
    bb_private_note(r.service, (uint32_t)(sdu[3] | sdu[4] << 8));
    const uint32_t n = cbq_private_unsupported(sdu, r.service, r.cid, bb_out, BB_FRAME_MAX);
    if (n) bb_push(channel, bb_out, n);
    break;
  }
  case CBQ_DROP:
    break;
  }
}

// ------------------------------------------------------------------ asynchronous completions
// IOUserClient::sendAsyncResult64 is a protected static; this never-instantiated subclass only forwards to it.
class CoachzBasebandAsync : public IOUserClient {
public:
  static IOReturn send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
  {
    return sendAsyncResult64(reference, result, args, count);
  }
};

// The stock channel start owns an async completion. Finish after leaving the user-client method.
static void bb_complete_sahara_start(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    IOLockLock(bb_lock);
    if (!bb_sahara_start_count) {
      IOLockUnlock(bb_lock);
      return;
    }
    const uint64_t deadline = bb_sahara_starts[0].ready_at;
    uint64_t now;
    clock_get_uptime(&now);
    if (now < deadline) {
      thread_call_enter_delayed(bb_sahara_start_call, deadline);
      IOLockUnlock(bb_lock);
      return;
    }
    bb_sahara_start_completion completion = bb_sahara_starts[0];
    memmove(bb_sahara_starts, bb_sahara_starts + 1, --bb_sahara_start_count * sizeof completion);
    const bb_channel &channel = bb_ch[CBH_SAHARA];
    if (!channel.owner || channel.opens != completion.generation) completion.status = kIOReturnAborted;
    IOLockUnlock(bb_lock);

    const IOReturn sent = CoachzBasebandAsync::send(completion.reference, completion.status, nullptr, 0);
    marble_transport_count(18 + completion.direction);
    if (completion.status) marble_transport_count(20);
    if (sent) marble_transport_count(21);
    IOUserClient::releaseAsyncReference64(completion.reference);
    static unsigned seen;
    if (__atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED) < 24) {
      printf("COACHZ baseband: sahara start direction=%u status=0x%x send=0x%x\n",
             completion.direction, unsigned(completion.status), unsigned(sent));
    }
  }
}

static IOReturn bb_queue_sahara_start(IOExternalMethodArguments *args, void *owner)
{
  if (args->scalarInputCount != 1 || args->scalarInput[0] > 1) return kIOReturnBadArgument;
  if (!bb_sahara_start_call) return kIOReturnNoResources;
  IOLockLock(bb_lock);
  const bb_channel &channel = bb_ch[CBH_SAHARA];
  if (channel.owner != owner || bb_sahara_start_count == sizeof bb_sahara_starts / sizeof *bb_sahara_starts) {
    IOLockUnlock(bb_lock);
    return kIOReturnNoResources;
  }
  bb_sahara_start_completion &completion = bb_sahara_starts[bb_sahara_start_count++];
  memset(&completion, 0, sizeof completion);
  memcpy(completion.reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  completion.generation = channel.opens;
  completion.direction = (uint32_t)args->scalarInput[0];
  completion.status = kIOReturnSuccess;
  clock_interval_to_deadline(1, kMillisecondScale, &completion.ready_at);
  thread_call_enter_delayed(bb_sahara_start_call, bb_sahara_starts[0].ready_at);
  IOLockUnlock(bb_lock);
  return kIOReturnSuccess;
}

static void bb_cancel_sahara_start(IOExternalMethodArguments *args, void *owner)
{
  if (args->scalarInputCount != 1 || args->scalarInput[0] > 1) return;
  IOLockLock(bb_lock);
  const bb_channel &channel = bb_ch[CBH_SAHARA];
  if (channel.owner == owner) {
    for (unsigned i = 0; i < bb_sahara_start_count; ++i) {
      bb_sahara_start_completion &entry = bb_sahara_starts[i];
      if (entry.generation == channel.opens && entry.direction == args->scalarInput[0])
        entry.status = kIOReturnAborted;
    }
  }
  IOLockUnlock(bb_lock);
}

static void bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
  io_user_reference_t args[1] = { 0 };
  if (data && read->memory) {
    const uint32_t n = len < read->len ? len : read->len;
    args[0] = read->memory->writeBytes(0, data, n);
    if (len > read->len) result = kIOReturnOverrun;
  }
  if (read->memory) {
    read->memory->complete();
    read->memory->release();
    read->memory = nullptr;
  }
  CoachzBasebandAsync::send(read->reference, result, args, 1);
}

static void bb_complete(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    bb_read read;
    bb_frame frame = { 0, nullptr };
    bool found = false;
    IOLockLock(bb_lock);
    for (uint32_t c = 0; c < CBH_PUBLISHED && !found; c++) {
      bb_channel *ch = &bb_ch[c];
      if (!ch->reads_waiting || !ch->count) continue;
      read = ch->reads[0];
      memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof ch->reads[0]);
      frame = bb_pop(c);
      if (c == CBH_SAHARA) marble_transport_count(22);
      found = true;
    }
    IOLockUnlock(bb_lock);
    if (!found) return;
    bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
    IOFreeData(frame.data, frame.len);
  }
}

// Every read a client has waiting ends with `result` (close, abort).
static void bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
  bb_read ended[BB_READS];
  uint32_t n = 0;
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[channel];
  for (uint32_t i = 0; i < ch->reads_waiting;) {
    if (!owner || ch->reads[i].owner == owner) {
      ended[n++] = ch->reads[i];
      memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof ch->reads[0]);
    } else {
      i++;
    }
  }
  IOLockWakeup(bb_lock, ch, false);
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < n; i++) bb_finish_read(&ended[i], result, nullptr, 0);
}

// ------------------------------------------------------------------ user memory
static uint8_t *bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
  if (!len || len > BB_FRAME_MAX) return nullptr;
  IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
  uint8_t *copy = static_cast<uint8_t *>(IOMallocData(len));
  bool ok = memory && copy && memory->prepare() == kIOReturnSuccess;
  if (ok) {
    ok = memory->readBytes(0, copy, len) == len;
    memory->complete();
  }
  OSSafeReleaseNULL(memory);
  if (!ok && copy) {
    IOFreeData(copy, len);
    copy = nullptr;
  }
  return copy;
}

static bool bb_async(IOExternalMethodArguments *args) { return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference; }

static IOReturn bb_reply(IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
  io_user_reference_t values[2] = { a, b };
  OSAsyncReference64 reference;
  memset(reference, 0, sizeof reference);
  memcpy(reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  return CoachzBasebandAsync::send(reference, result, values, count);
}

// Persistent diagnostic counters surviving msgbuf wraps.
static uint32_t bb_ctrl_opens[XIGUA_CTRL_COUNT];
static uint32_t bb_baseband_opens, bb_if_uc_pci, bb_if_uc_acipc;
static uint64_t bb_ctl_sel_mask;
static uint32_t bb_ctl_power_on, bb_ctl_power_off, bb_ctl_reset_calls, bb_ctl_last_sel;
extern "C" { extern volatile int32_t native_xigua_bbfw[8] __attribute__((weak)); }

// ------------------------------------------------------------------ AppleBasebandPCIInterface
class AppleBasebandPCIUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIUserClient)
  task_t fTask;
  uint32_t fChannel;
public:
  bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
  {
    fTask = task;
    return IOUserClient::initWithTask(task, security, type, properties);
  }
  void setChannel(uint32_t channel) { fChannel = channel; }
  IOReturn clientClose() override
  {
    closeChannel();
    terminate();
    return kIOReturnSuccess;
  }
  void closeChannel()
  {
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    IOLockLock(bb_lock);
    if (bb_ch[fChannel].owner == this) bb_ch[fChannel].owner = nullptr;
    IOLockUnlock(bb_lock);
  }
  IOReturn write(IOExternalMethodArguments *args);
  IOReturn read(IOExternalMethodArguments *args);
  IOReturn readRegister(IOExternalMethodArguments *args);
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(AppleBasebandPCIUserClient, IOUserClient)

// V57AP Seatbelt-permitted ACIPC interface UserClient (100% compatible with AppleBasebandPCIUserClient).
class IOAppleConvergedIPCBBUserClient : public AppleBasebandPCIUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCBBUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCBBUserClient, AppleBasebandPCIUserClient)

IOReturn AppleBasebandPCIUserClient::write(IOExternalMethodArguments *args)
{
  uint8_t *copy = nullptr;
  uint32_t len = 0;
  if (bb_async(args)) {
    if (args->scalarInputCount < 2) return kIOReturnBadArgument;
    len = (uint32_t)args->scalarInput[1];
    copy = bb_copy_in(fTask, args->scalarInput[0], len);
  } else if (args->structureInputDescriptor) {
    IOMemoryDescriptor *memory = args->structureInputDescriptor;
    len = (uint32_t)memory->getLength();
    copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    bool ok = copy && memory->prepare() == kIOReturnSuccess;
    if (ok) {
      ok = memory->readBytes(0, copy, len) == len;
      memory->complete();
    }
    if (!ok && copy) {
      IOFreeData(copy, len);
      copy = nullptr;
    }
  } else if (args->structureInput && args->structureInputSize) {
    len = args->structureInputSize;
    copy = len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (copy) memcpy(copy, args->structureInput, len);
  }
  if (!copy) return kIOReturnBadArgument;
  IOLockLock(bb_lock);
  bb_host_write(fChannel, copy, len);
  const bool needKick = (fChannel == CBH_QMUX1 || fChannel == CBH_QMUX2);
  IOLockUnlock(bb_lock);
  if (needKick) xigua_baseband_tx_kick();
  IOFreeData(copy, len);
  if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 1, len);
  return kIOReturnSuccess;
}

IOReturn AppleBasebandPCIUserClient::read(IOExternalMethodArguments *args)
{
  if (bb_async(args)) {
    if (args->scalarInputCount < 2 || !args->scalarInput[1]) return kIOReturnBadArgument;
    bb_read r;
    memset(&r, 0, sizeof r);
    memcpy(r.reference, args->asyncReference, sizeof(io_user_reference_t) *
           (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
    r.len = (uint32_t)args->scalarInput[1];
    r.owner = this;
    r.memory = IOMemoryDescriptor::withAddressRange(args->scalarInput[0], r.len, kIODirectionIn, fTask);
    if (!r.memory || r.memory->prepare() != kIOReturnSuccess) {
      OSSafeReleaseNULL(r.memory);
      return kIOReturnVMError;
    }
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool queued = ch->reads_waiting < BB_READS;
    if (queued) ch->reads[ch->reads_waiting++] = r;
    if (queued && ch->count && bb_complete_call) thread_call_enter(bb_complete_call);
    IOLockUnlock(bb_lock);
    if (!queued) {
      r.memory->complete();
      r.memory->release();
      return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
  }
  // synchronous: the next frame, waiting up to BB_SYNC_READ_SECONDS
  uint64_t deadline = 0;
  clock_interval_to_deadline(BB_SYNC_READ_SECONDS, kSecondScale, &deadline);
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[fChannel];
  int waited = THREAD_AWAKENED;
  while (!ch->count && ch->owner == this && waited == THREAD_AWAKENED)
    waited = IOLockSleepDeadline(bb_lock, ch, deadline, THREAD_INTERRUPTIBLE);
  bb_frame frame = bb_pop(fChannel);
  if (fChannel == CBH_SAHARA && frame.data) marble_transport_count(23);
  IOLockUnlock(bb_lock);
  if (!frame.data) return waited == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
  IOReturn result = kIOReturnSuccess;
  if (args->structureOutputDescriptor) {
    IOMemoryDescriptor *memory = args->structureOutputDescriptor;
    const uint32_t room = (uint32_t)memory->getLength(), n = frame.len < room ? frame.len : room;
    if (memory->prepare() == kIOReturnSuccess) {
      memory->writeBytes(0, frame.data, n);
      memory->complete();
      args->structureOutputDescriptorSize = n;
    } else {
      result = kIOReturnVMError;
    }
    if (frame.len > room) result = kIOReturnOverrun;
  } else if (args->structureOutput) {
    const uint32_t n = frame.len < args->structureOutputSize ? frame.len : args->structureOutputSize;
    memcpy(args->structureOutput, frame.data, n);
    if (frame.len > args->structureOutputSize) result = kIOReturnOverrun;
    args->structureOutputSize = n;
  } else {
    result = kIOReturnBadArgument;
  }
  IOFreeData(frame.data, frame.len);
  return result;
}

// IOABPClass::readRegister: one scalar, the register, and a structure output of the size asked for.
IOReturn AppleBasebandPCIUserClient::readRegister(IOExternalMethodArguments *args)
{
  if (args->scalarInputCount < 1) return kIOReturnBadArgument;
  const uint32_t reg = (uint32_t)args->scalarInput[0];   // pbl
  static uint32_t seen;
  if (fChannel == CBH_PBL && reg < 5)
    __atomic_store_n(&bb_pbl_stats[16 + reg], args->structureOutputDescriptor ?
                     (uint32_t)args->structureOutputDescriptor->getLength() : (uint32_t)args->structureOutputSize, __ATOMIC_RELAXED);
  if (reg < 32 && !(__atomic_fetch_or(&seen, 1u << reg, __ATOMIC_RELAXED) & (1u << reg)))
    printf("COACHZ baseband: %s register %u read, %u bytes\n", cbh_published[fChannel], reg,
           args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength() : args->structureOutputSize);
  if (args->structureOutput && args->structureOutputSize) {
    cbs_read_register(reg, static_cast<uint8_t *>(args->structureOutput), args->structureOutputSize);
    return kIOReturnSuccess;
  }
  if (IOMemoryDescriptor *memory = args->structureOutputDescriptor) {
    const uint32_t size = (uint32_t)memory->getLength();
    if (!size || size > BB_FRAME_MAX) return kIOReturnBadArgument;
    uint8_t *data = static_cast<uint8_t *>(IOMallocData(size));
    if (!data) return kIOReturnNoMemory;
    cbs_read_register(reg, data, size);
    IOReturn result = memory->prepare();
    if (result == kIOReturnSuccess) {
      memory->writeBytes(0, data, size);
      memory->complete();
      args->structureOutputDescriptorSize = size;
    }
    IOFreeData(data, size);
    return result;
  }
  return kIOReturnBadArgument;
}

// Selectors and shapes: coachz_bb_channels.h (libIOABP's IOConnectCall* sites).
IOReturn AppleBasebandPCIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
  if (!args) return kIOReturnBadArgument;
  if (fChannel == CBH_SAHARA) {
    marble_transport_count(selector < 13 ? selector : 13);
    if (selector == 3) marble_transport_count(bb_async(args) ? 14 : 15);
  } else if (fChannel == CBH_QMUX1 || fChannel == CBH_QMUX2) {
    if (selector < 4) marble_transport_count(24 + 4 * (fChannel == CBH_QMUX2) + selector);
  }
  if (fChannel == CBH_PBL)
    __atomic_fetch_add(&bb_pbl_stats[selector < 13 ? selector : 13], 1u, __ATOMIC_RELAXED);
  switch (selector) {
  case 0: {   // open
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool free_channel = !ch->owner || ch->owner == this;
    if (free_channel) {
      ch->owner = this;
      if (!ch->opens++) printf("COACHZ baseband: %s opened\n", cbh_published[fChannel]);
      if (fChannel == CBH_SAHARA && bb_boot_image_sent) {
        bb_boot_image_sent = false;
        bb_sahara_restart();
      }
    }
    IOLockUnlock(bb_lock);
    return free_channel ? kIOReturnSuccess : kIOReturnExclusiveAccess;
  }
  case 1:     // close
    closeChannel();
    return kIOReturnSuccess;
  case 2:
    return write(args);
  case 3:
    return read(args);
  case 4:     // sendImage (BHI): the modem is already running; the image is accepted and dropped
    printf("COACHZ baseband: %s sendImage %llu bytes dropped\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull);
    IOLockLock(bb_lock);
    if (fChannel == CBH_PBL) bb_boot_image_sent = true;
    IOLockUnlock(bb_lock);
    if (fChannel == CBH_PBL)
      __atomic_store_n(&bb_pbl_stats[21], args->scalarInputCount > 1 ? (uint32_t)args->scalarInput[1] : 0u, __ATOMIC_RELAXED);
    if (bb_async(args)) {
      IOReturn status = bb_reply(args, kIOReturnSuccess, 2, args->scalarInputCount > 1 ? args->scalarInput[1] : 0, 0);
      if (fChannel == CBH_PBL) {
        __atomic_fetch_add(&bb_pbl_stats[14], 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&bb_pbl_stats[22], (uint32_t)status, __ATOMIC_RELAXED);
        if (status != kIOReturnSuccess) __atomic_fetch_add(&bb_pbl_stats[15], 1u, __ATOMIC_RELAXED);
      }
    }
    return kIOReturnSuccess;
  case 5:
    return readRegister(args);
  case 6:     // abort channel: pending reads end
    if (fChannel == CBH_SAHARA) bb_cancel_sahara_start(args, this);
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 7:     // start channel
    if (fChannel == CBH_SAHARA && bb_async(args)) return bb_queue_sahara_start(args, this);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 9:     // map shared memory: nothing here reads it
  case 10:    // unmap
  case 12:    // deregister time event
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 11:    // register time event: none is ever sent
    return kIOReturnSuccess;
  default:    // 8 time sync: no time base behind this channel
    printf("COACHZ baseband: channel %s selector %u unsupported\n", cbh_published[fChannel], selector);
    return kIOReturnUnsupported;
  }
}

class AppleBasebandPCIInterface : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    setProperty("ABPInterfaceUnit", 0ull, 32);
    setProperty("IOUserClientClass", "AppleBasebandPCIUserClient");
    return setProperty(CBH_PROTOCOL_KEY, cbh_published[channel]);
  }
  // IOABPClass::start_nl puts ABPInterfaceProtocol straight in the IOServiceMatching dictionary. IOKit does not compare a key it does not know: the
  // family's matchPropertyTable does, and without it every client gets whichever channel comes first.
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject(CBH_PROTOCOL_KEY));
    return !wanted || wanted->isEqualTo(cbh_published[fChannel]);
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    __atomic_fetch_add(&bb_if_uc_pci, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      printf("COACHZ baseband: first user client on %s\n", cbh_published[fChannel]);
    AppleBasebandPCIUserClient *client = OSTypeAlloc(AppleBasebandPCIUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService)

// V57AP abm-helper Seatbelt-permitted BHI (pbl/sahara) and MHI (qmux*/other) PCI interface subclasses.
class AppleBasebandPCIBHIInterface : public AppleBasebandPCIInterface {
  OSDeclareDefaultStructors(AppleBasebandPCIBHIInterface)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIBHIInterface, AppleBasebandPCIInterface)

class AppleBasebandPCIMHIInterface : public AppleBasebandPCIInterface {
  OSDeclareDefaultStructors(AppleBasebandPCIMHIInterface)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMHIInterface, AppleBasebandPCIInterface)

// ------------------------------------------------------------------ AppleBasebandPCIControl
class AppleBasebandPCIControlUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIControlUserClient)
  OSAsyncReference64 fLogs;
  bool fLogsPending;
public:
  void endLogs()
  {
    if (!fLogsPending) return;
    fLogsPending = false;
    io_user_reference_t none[1] = { 0 };
    CoachzBasebandAsync::send(fLogs, kIOReturnAborted, none, 1);
  }
  IOReturn clientClose() override
  {
    endLogs();
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    switch (selector) {
    case 0:   // open
    case 3:   // logger tune
      return kIOReturnSuccess;
    case 1:   // close
      endLogs();
      return kIOReturnSuccess;
    case 2:   // read logs: there are none; the request waits until close
      if (!bb_async(args) || fLogsPending) return kIOReturnBadArgument;
      memset(fLogs, 0, sizeof fLogs);
      memcpy(fLogs, args->asyncReference, sizeof(io_user_reference_t) *
             (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
      fLogsPending = true;
      return kIOReturnSuccess;
    default:
      return kIOReturnUnsupported;
    }
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControlUserClient, IOUserClient)

// V57AP Seatbelt-permitted ACIPC control UserClients (identical selectors/behavior to PCI control UC).
class IOAppleConvergedIPCControlUserClient : public AppleBasebandPCIControlUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCControlUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCControlUserClient, AppleBasebandPCIControlUserClient)

class IOAppleConvergedIPCBBControlUserClient : public IOAppleConvergedIPCControlUserClient {
  OSDeclareDefaultStructors(IOAppleConvergedIPCBBControlUserClient)
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCBBControlUserClient, IOAppleConvergedIPCControlUserClient)

template <class Client>
static IOReturn bb_open(IOService *service, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
  if (!out) return kIOReturnBadArgument;
  *out = nullptr;
  Client *client = OSTypeAlloc(Client);
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(task, security, type, properties) || !client->attach(service)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(service)) {
    client->detach(service);
    client->release();
    return kIOReturnError;
  }
  *out = client;
  return kIOReturnSuccess;
}

class AppleBasebandPCIControl : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIControl)
public:
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    return bb_xigua_register_control(XIGUA_CTRL_PCI, this);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!__atomic_fetch_add(&bb_ctrl_opens[XIGUA_CTRL_PCI], 1u, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleBasebandPCIControl\n");
    return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService)

// V57AP abm-helper Seatbelt-permitted MAV control subclass (parallel to AppleBasebandPCIMAVPDPManager).
class AppleBasebandPCIMAVControl : public AppleBasebandPCIControl {
  OSDeclareDefaultStructors(AppleBasebandPCIMAVControl)
public:
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    return bb_xigua_register_control(XIGUA_CTRL_PCI_MAV, this);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!__atomic_fetch_add(&bb_ctrl_opens[XIGUA_CTRL_PCI_MAV], 1u, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleBasebandPCIMAVControl\n");
    return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVControl, AppleBasebandPCIControl)

// iOS 18/27 (Mav20..Mav25) ACIPC equivalents of AppleBasebandPCIControl / AppleBasebandPCIInterface.
class IOAppleConvergedIPCControl : public IOService {
  OSDeclareDefaultStructors(IOAppleConvergedIPCControl)
public:
  bool init(OSDictionary *dict = nullptr) override
  {
    if (!IOService::init(dict)) return false;
    setProperty("ACIPCControlVariant", "cellular");
    return true;
  }
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    return bb_xigua_register_control(XIGUA_CTRL_ACIPC, this);
  }
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchVariant(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchVariant(table);
  }
  bool matchVariant(OSDictionary *table) const
  {
    OSString *wanted = table ? OSDynamicCast(OSString, table->getObject("ACIPCControlVariant")) : nullptr;
    return !wanted || wanted->isEqualTo("cellular");
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!__atomic_fetch_add(&bb_ctrl_opens[XIGUA_CTRL_ACIPC], 1u, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on IOAppleConvergedIPCControl\n");
    return bb_open<IOAppleConvergedIPCControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCControl, IOService)

class AppleConvergedIPCBBControl : public IOAppleConvergedIPCControl {
  OSDeclareDefaultStructors(AppleConvergedIPCBBControl)
public:
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    return bb_xigua_register_control(XIGUA_CTRL_ACIPC_BB, this);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!__atomic_fetch_add(&bb_ctrl_opens[XIGUA_CTRL_ACIPC_BB], 1u, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleConvergedIPCBBControl\n");
    return bb_open<IOAppleConvergedIPCBBControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleConvergedIPCBBControl, IOAppleConvergedIPCControl)

class IOAppleConvergedIPCInterface : public IOService {
  OSDeclareDefaultStructors(IOAppleConvergedIPCInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    return setProperty("ACIPCInterfaceProtocol", cbh_published[channel]) &&
           setProperty("ACIPCInterfaceProviderDevice", "cellular");
  }
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject("ACIPCInterfaceProtocol"));
    OSString *dev = OSDynamicCast(OSString, table->getObject("ACIPCInterfaceProviderDevice"));
    if (dev && !dev->isEqualTo("cellular")) return false;
    return !wanted || wanted->isEqualTo(cbh_published[fChannel]);
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    __atomic_fetch_add(&bb_if_uc_acipc, 1u, __ATOMIC_RELAXED);
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      printf("COACHZ baseband: first ACIPC user client on %s\n", cbh_published[fChannel]);
    IOAppleConvergedIPCBBUserClient *client = OSTypeAlloc(IOAppleConvergedIPCBBUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(IOAppleConvergedIPCInterface, IOService)

// ------------------------------------------------------------------ AppleBaseband
class AppleBasebandUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    uint64_t out[4] = { 0 };
    uint32_t nout = args->scalarOutputCount < 4 ? args->scalarOutputCount : 4;
    IOLockLock(bb_lock);
    const int result = cbc_call(&bb_control, selector, args->scalarInput, args->scalarInputCount, out, &nout);
    const bool reset=selector==CBC_RESET_MODEM || selector==CBC_POWERCYCLE;
    bb_ctl_last_sel = selector;
    if (selector < 64u) bb_ctl_sel_mask |= (1ull << selector);
    if (selector == CBC_POWER && !result) {
      if (bb_control.powered) bb_ctl_power_on++;
      else bb_ctl_power_off++;
    }
    if (reset && !result) bb_ctl_reset_calls++;
    auto *abp=native_xigua_abp;
    if (abp[0]) {
      if (selector==CBC_RESET_MODEM) maCount(1);
      if (selector==CBC_POWERCYCLE) maCount(2);
      if (selector==CBC_POWER) maCount(3);
      if (selector==CBC_GET_RESET) maCount(4);
      abp[16]=bb_control.resets;abp[17]=bb_control.calls;
      abp[18]=bb_control.unsupported;abp[19]=bb_control.last_unsupported;
    }
    const bool needKick = (!result && bb_native_control.epoch && (reset || selector == CBC_POWER));
    if (needKick) {
      const unsigned retire = xigua_baseband_boot_power_gate_update(
          reset ? 1u : 0u, selector==CBC_POWER ? 1u : 0u,
          bb_control.powered ? 1u : 0u, bb_native_boot_ready_seen ? 1u : 0u,
          bb_abp_reset.pending ? 1u : 0u, &bb_native_boot_power_gated);
      if (retire) {
        if (abp[0]) bb_native_boot_retire();
        else bb_native_boot_mode_event(0xff);
      }
      bb_native_power_request(selector);
      if (reset) maReset();
    }
    if (!result && selector==CBC_GET_RESET && bb_abp_reset.pending && nout) {
      out[0]=1;maCount(20);
    }
    if (!result && (reset || (selector==CBC_POWER && args->scalarInputCount && args->scalarInput[0])) &&
        !bb_abp_reset.pending) {
      bb_boot_image_sent=false;
      bb_flush(CBH_SAHARA);
    }
    IOLockUnlock(bb_lock);
    if (needKick) xigua_baseband_tx_kick();
    if (result == CBC_UNSUPPORTED) printf("COACHZ baseband: AppleBaseband selector %u unsupported\n", selector);
    for (uint32_t i = 0; i < nout; i++) args->scalarOutput[i] = out[i];
    args->scalarOutputCount = nout;
    return result;
  }
};
OSDefineMetaClassAndStructors(AppleBasebandUserClient, IOUserClient)

class AppleBaseband : public IOService {
  OSDeclareDefaultStructors(AppleBaseband)
public:
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider)) return false;
    setProperty("BasebandChipID", uint64_t(cbs_effective_chip_id()), 32);
    setProperty("BasebandRadioType", "SDX70");
    setProperty("PCIDriverIsUp", kOSBooleanTrue);
    return true;
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    if (!__atomic_fetch_add(&bb_baseband_opens, 1u, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleBaseband\n");
    return bb_open<AppleBasebandUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService)

#include "MarblePdp.cpp"
#include "MarbleCellular.inc"

// ------------------------------------------------------------------ the data plane's kernel services
// ABM's data::TransportService calls ApplePDPHelperInterface::getInstance()->enableMetadataTrailer() without a null check, and getInstance
// is null without an AppleIPAppender service to open. ApplePDPHelper picks its variant by which PDP manager is registered; this is the Mav
// one. Nothing is behind them until pdp_ip exists: every AppleIPAppender method (0 addFlow ... 20 registerFilterRuleCallBack, libApplePDPHelper)
// succeeds with zeroed outputs, and the first use of each selector is logged.
class AppleIPAppenderUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleIPAppenderUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    // Capture the first call shape for each helper operation, including the traffic gate.
    // Payloads can contain network identities. Record only sizes and counts.
    static uint32_t shapes_seen;
    if (selector < 32 && !(__atomic_fetch_or(&shapes_seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ pdp: appender selector %u scalar-in %u scalar-out %u struct-in %llu struct-out %llu descriptor-in %llu descriptor-out %llu\n",
        selector, args->scalarInputCount, args->scalarOutputCount,
        static_cast<unsigned long long>(args->structureInputSize), static_cast<unsigned long long>(args->structureOutputSize),
        static_cast<unsigned long long>(args->structureInputDescriptor ? args->structureInputDescriptor->getLength() : 0),
        static_cast<unsigned long long>(args->structureOutputDescriptor ? args->structureOutputDescriptor->getLength() : 0));
    if (selector == 16) {
      if (args->scalarInputCount != 2) return kIOReturnBadArgument;
      return bb_pdp_block(static_cast<uint32_t>(args->scalarInput[0]), static_cast<uint32_t>(args->scalarInput[1]));
    }
    static uint32_t seen;
    if (selector < 32 && !(__atomic_fetch_or(&seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ baseband: AppleIPAppender selector %u answered with zeros\n", selector);
    for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
    if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
    if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(AppleIPAppenderUserClient, IOUserClient)

class AppleIPAppender : public IOService {
  OSDeclareDefaultStructors(AppleIPAppender)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED))
      printf("COACHZ baseband: first user client on AppleIPAppender\n");
    return bb_open<AppleIPAppenderUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService)

// libPCITransport's pci::event::PDPListener matches the base class, ApplePDPHelper the leaf and AppleBasebandPCIPDPManager.
class AppleBasebandPCIPDPManagerBase : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManagerBase)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManagerBase, IOService)

class AppleBasebandPCIPDPManager : public AppleBasebandPCIPDPManagerBase {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase)

class AppleBasebandPCIMAVPDPManager : public AppleBasebandPCIPDPManager {
  OSDeclareDefaultStructors(AppleBasebandPCIMAVPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager)

// ------------------------------------------------------------------ publication and the Wi-Fi thread's entry points
template <class Service>
static Service *bb_publish(IOService *provider, uint32_t channel = ~0u)
{
  Service *service = OSTypeAlloc(Service);
  bool ok = service && service->init();
  if (ok && channel != ~0u) {
    if (AppleBasebandPCIInterface *interface = OSDynamicCast(AppleBasebandPCIInterface, service))
      ok = interface->setup(channel);
    else if (IOAppleConvergedIPCInterface *acipc = OSDynamicCast(IOAppleConvergedIPCInterface, service))
      ok = acipc->setup(channel);
    else
      ok = false;
  }
  ok = ok && service->attach(provider);
  if (ok && !service->start(provider)) {
    service->detach(provider);
    ok = false;
  }
  if (!ok) {
    OSSafeReleaseNULL(service);
    return nullptr;
  }
  service->registerService();
  return service;
}

// The modem's QRTR is up (GLINK started): publish the services ABM looks for. `send` and `del_client` run on the Wi-Fi thread only.
extern "C" void coachz_baseband_configure(int (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), int (*del_client)(uint32_t))
{
  if (!coachz_baseband_enabled() || bb_published) return;
  bb_init();
  if (!bb_lock || !bb_ch || !bb_output_frame || !bb_txq || !bb_complete_call) return;
  if (!mnAllocate()) return;
  bb_pdp_init();
  bb_send = send;
  bb_del_client = del_client;
  IOService *provider = IOService::getResourceService();
  int made = 0;
  bool attachedDt = false;
  if (provider) {
    IORegistryEntry *dtEntry = IORegistryEntry::fromPath("/baseband", gIODTPlane);
    IOService *dtProvider = OSDynamicCast(IOService, dtEntry);
    IOService *service = nullptr;
    if (dtProvider) {
      service = bb_publish<AppleBaseband>(dtProvider);
      if (service) attachedDt = true;
    }
    if (!service) service = bb_publish<AppleBaseband>(provider);
    OSSafeReleaseNULL(dtEntry);
    IOLockLock(bb_lock);
    bb_baseband_service = service;
    IOLockUnlock(bb_lock);
    made += service != nullptr;
  }
  /* Publish a single AppleBasebandPCIMAVControl (subclass of AppleBasebandPCIControl, so
   * IOServiceMatching for either class finds exactly 1 service) and V57AP-native BHI/MHI
   * PCI interfaces only — stock V57AP kernel has no IOAppleConvergedIPC kext. */
  made += provider && bb_publish<AppleBasebandPCIMAVControl>(provider);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) {
    if (c == CBH_PBL || c == CBH_SAHARA)
      made += provider && bb_publish<AppleBasebandPCIBHIInterface>(provider, c);
    else
      made += provider && bb_publish<AppleBasebandPCIMHIInterface>(provider, c);
  }
  made += provider && bb_publish<AppleBasebandPCIMAVPDPManager>(provider);
  made += provider && bb_publish<AppleIPAppender>(provider);
  bb_published = 1;
  printf("COACHZ baseband: %d of %u services published (AppleBaseband@%s, AppleBasebandPCIMAVControl, %u BHI/MHI channels, PDP manager, AppleIPAppender)\n",
         made, 4u + CBH_PUBLISHED, attachedDt ? "/baseband" : "IOResources", CBH_PUBLISHED);
}

extern "C" void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
  if (!coachz_baseband_enabled()) return;
  bb_init();
  IOLockLock(bb_lock);
  const auto *previous=cbq_server_find(&bb_qmux,service);
  if ((service==CBD_SVC_DPM || service==CBD_SVC_WDA) && previous &&
      previous->instance==(version_instance>>8) && (previous->node!=node || previous->port!=port)) {
    marble_data_retire();
    cbq_server_del(&bb_qmux,service,previous->node,previous->port);
  }
  cbq_server_new(&bb_qmux, service, version_instance, node, port);
  IOLockUnlock(bb_lock);
}

/* The QMI services the modem announced, as service:instance in hex. */
extern "C" int coachz_baseband_services_text(char *out, size_t capacity)
{
  int at = 0;
  if (!bb_lock) return 0;
  IOLockLock(bb_lock);
  for (unsigned i = 0; i < CBQ_MAX_SERVERS; i++) {
    const auto &server = bb_qmux.server[i];
    if (server.present && at < (int)capacity)
      at += snprintf(out + at, capacity - (size_t)at, "%s%x:%x", at ? " " : "", server.service, server.instance);
  }
  IOLockUnlock(bb_lock);
  return at;
}

extern "C" void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  if (service==9) bb_voice_peer_removed(node,port);
  if (service==0x24 || service==CBD_SVC_UIM) mpClear();
  if (service == CBD_SVC_UIM) {
    const auto *server=cbq_server_find(&bb_qmux, service);
    if (server && server->node==node && server->port==port) { bb_uim_recovery_reset(); mcUimGone(); }
  }
  marbleNasServiceGone(service, node, port);
  cbq_server_del(&bb_qmux, service, node, port);
  if (service==CBD_SVC_DPM || service==CBD_SVC_WDA) marble_data_retire();
  if (service == CBD_SVC_WDS) {
    bb_attach_peer_removed(node, port);
    bzero(bb_pdp_clients, sizeof bb_pdp_clients);
  }
  IOLockUnlock(bb_lock);
}

// QRTR data for one of the bridge's client ports: 1 when the port is the bridge's.
extern "C" int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size)
{
  if (dst_port < CBQ_PORT_BASE || dst_port >= CBQ_PORT_BASE + CBQ_MAX_CLIENTS) return 0;
  if (!bb_lock) return 1;
  IOLockLock(bb_lock);
  const auto &target = bb_qmux.client[dst_port-CBQ_PORT_BASE];
  const auto *peer = target.used ? cbq_server_find(&bb_qmux,target.service) : nullptr;
  if (!peer || peer->port!=src_port || peer->node!=src_node || !body ||
      size<CBQ_SDU_HDR || cbq_rd16(static_cast<const uint8_t *>(body)+5)!=size-CBQ_SDU_HDR) {
    bb_qmux.dropped++; IOLockUnlock(bb_lock); return 1;
  }
  const struct cbq_result r = cbq_from_modem(&bb_qmux, dst_port, src_node, static_cast<const uint8_t *>(body), size, bb_out, BB_FRAME_MAX);
  if (r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL) {
    bb_trace("int-rx", 0, r.service, r.cid, static_cast<const uint8_t *>(body), size);
    if (bb_uim_recovery_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) ||
        mcReadReply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) ||
        mdReply(r,src_port,static_cast<const uint8_t *>(body),size) ||
        maReply(r,static_cast<const uint8_t *>(body),size) ||
        bb_nas_state_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) ||
        mtReply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) || bb_embedded_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) ||
        bb_native_boot_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size) ||
        bb_native_power_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)) {
      IOLockUnlock(bb_lock); return 1;
    }
    if (bb_esim_slot >= 0 && dst_port == CBQ_PORT_BASE + (uint32_t)bb_esim_slot) {
      cbe_answer(&bb_esim, static_cast<const uint8_t *>(body), size, bb_now_ms());
    } else if ((r.service==CBD_SVC_DPM || r.service==CBD_SVC_WDA) &&
               int(dst_port-CBQ_PORT_BASE)==bb_data_slot[r.service==CBD_SVC_DPM?0:1]) {
      marble_data_answer(r.service,static_cast<const uint8_t *>(body),size);
    }
  } else if (r.kind == CBQ_TO_HOST) {
    if (r.service == CBD_SVC_WDS) {
      bb_pdp_note(dst_port, r.cid, r.channel, static_cast<const uint8_t *>(body), size);
      bb_attach_observe(r, src_port, static_cast<const uint8_t *>(body), size);
    }
    mdObserve(r,src_port,static_cast<const uint8_t *>(body),size);
    mpObserve(r,src_port,static_cast<const uint8_t *>(body),size);
    bb_uim_recovery_observe(r,src_node,src_port,static_cast<const uint8_t *>(body),size);
    bb_voice_status_reply(r,src_node,src_port,bb_out+CBQ_HDR,size);
    // A temporary eUICC card-status indication is not the restored logical SIM.
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    if (bb_esim.freeze && r.service == CBE_SVC_UIM && size >= 7 &&
        sdu[0] == CBQ_QMI_INDICATION && cbd_rd16(sdu + 3) == 0x32u) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    const uint32_t fixed = cbe_card_status_fix(&bb_esim, r.service,
      static_cast<const uint8_t *>(body), size, bb_fix, sizeof bb_fix);
    // xigua cba129f: keep the physical UIM untouched. Expose the provisioned
    // USIM to the host only after it is ready, with matching GW indices.
    static uint8_t bb_csim_fix[2048];
    const uint8_t *view=fixed?bb_fix:sdu;
    uint32_t bytes=fixed?fixed:size;
    if (r.service==CBE_SVC_UIM) {
      if (!bb_esim.freeze && !bb_esim.route_failed) bb_uim_recovery_card(view, bytes);
      const uint32_t out=mcUsimView(view,bytes,bb_csim_fix,sizeof bb_csim_fix);
      if (out) { view=bb_csim_fix; bytes=out; }
    }
    if (view!=sdu) {
      cbq_frame_header(bb_out,bytes,r.service,r.cid);
      memcpy(bb_out+CBQ_HDR,view,bytes);
    }
    bb_push(r.channel==0?CBH_QMUX1:CBH_QMUX2,bb_out,CBQ_HDR+bytes);
    bb_sim_answer(r, sdu, size);   // after the answer itself: bb_activation_indicate reuses bb_out
  }
  IOLockUnlock(bb_lock);
  return 1;
}

// On the Wi-Fi thread: control-plane state machines, guaranteed DEL_CLIENT, then non-HoL QMI TX.
extern "C" void coachz_baseband_poll(void)
{
  if (!bb_lock || !bb_send) return;
  uint32_t released[16], r = 0, port;
  IOLockLock(bb_lock);
  const unsigned reset_message=maPoll();
  if (bb_native_control.epoch) { marble_control_poll(); marbleNasPoll(); mcPoll(); mcReadPoll(); marble_data_poll(); marbleWdsPoll(); mtPoll(); }
  if (native_xigua_voice2[0]) mvPoll();
  const unsigned boot_message=maBootEvent(bb_native_boot_event());
  IOService *reset_service=bb_baseband_service;
  bb_esim_step();
  if (!bb_esim.freeze && !bb_esim.route_failed) bb_uim_recovery_poll();
  // Peek pending DEL_CLIENT ports without clearing release_pending until delivery succeeds.
  unsigned next_rel = 0;
  while (bb_del_client && r < 16 && (port = cbq_peek_release(&bb_qmux, next_rel))) {
    released[r++] = port;
    next_rel = (port - CBQ_PORT_BASE) + 1u;
  }
  IOLockUnlock(bb_lock);
  if ((reset_message || boot_message) && reset_service) {
    const unsigned msg=reset_message?reset_message:boot_message;
    const auto result=reset_service->messageClients(msg);
    if (msg==kAbpAliveDetected) {
      native_xigua_control[12]=native_xigua_control[12]+1;
      native_xigua_control[13]=unsigned(result);
    }
    if (reset_message) native_xigua_abp[msg==kAbpResetDetected?8:12]=unsigned(result);
  }
  if (r) {
    uint32_t completed[16], c = 0;
    for (uint32_t i = 0; i < r; i++) {
      if (bb_del_client(released[i]) == 0) completed[c++] = released[i];
      else break;
    }
    if (c) {
      IOLockLock(bb_lock);
      for (uint32_t i = 0; i < c; i++) cbq_complete_release(&bb_qmux, completed[i]);
      IOLockUnlock(bb_lock);
    }
  } else {
    // Drain up to 16 runnable frames per poll with per-destination FIFO non-HoL discipline.
    struct { uint32_t node, port; } blocked[16];
    uint32_t blocked_n = 0;
    for (uint32_t step = 0; step < 16; step++) {
      bb_tx cand = {};
      uint32_t cand_off = 0;
      bool found = false;
      IOLockLock(bb_lock);
      for (uint32_t off = 0; off < bb_tx_count; ) {
        const uint32_t idx = (bb_tx_head + off) % XBB_TX_LIMIT;
        const bb_tx queued = bb_txq[idx];
        const uint32_t slot = queued.local_port - CBQ_PORT_BASE;
        if (!(slot < bb_qmux.modem_slots && bb_qmux.client[slot].used &&
              bb_qmux.generation[slot] == queued.generation)) {
          bb_txq_remove_at(off);
          IOFreeData(queued.data, queued.len);
          continue;
        }
        bool dst_blocked = false;
        for (uint32_t b = 0; b < blocked_n; b++) {
          if (blocked[b].node == queued.node && blocked[b].port == queued.port) {
            dst_blocked = true;
            break;
          }
        }
        if (dst_blocked) {
          off++;
          continue;
        }
        cand = queued;
        cand_off = off;
        found = true;
        break;
      }
      IOLockUnlock(bb_lock);
      if (!found) break;

      const int rc = bb_send(cand.local_port, cand.node, cand.port, cand.data, cand.len);
      if (rc == 0) {
        IOLockLock(bb_lock);
        if (cand_off < bb_tx_count) {
          const uint32_t idx = (bb_tx_head + cand_off) % XBB_TX_LIMIT;
          if (bb_txq[idx].data == cand.data) bb_txq_remove_at(cand_off);
        }
        IOLockUnlock(bb_lock);
        IOFreeData(cand.data, cand.len);
      } else if (rc == -EAGAIN) {
        if (blocked_n < 16) {
          blocked[blocked_n].node = cand.node;
          blocked[blocked_n].port = cand.port;
          blocked_n++;
        } else {
          break;
        }
      } else {
        IOLockLock(bb_lock);
        if (cand_off < bb_tx_count) {
          const uint32_t idx = (bb_tx_head + cand_off) % XBB_TX_LIMIT;
          if (bb_txq[idx].data == cand.data) bb_txq_remove_at(cand_off);
        }
        bb_tx_dropped++;
        IOLockUnlock(bb_lock);
        IOFreeData(cand.data, cand.len);
      }
    }
  }
  xigua_baseband_tx_poll();
  MarbleLink::poll(bb_pdp_ifaces[0].ifp);
}

extern "C" void coachz_baseband_report(unsigned second)
{
  if (!bb_lock || !bb_published) return;
  bb_pdp_report(second);
  IOLockLock(bb_lock);
  uint32_t clients = 0, servers = 0;
  for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
  for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
  printf("COACHZ baseband: %u s: %u QMI services, %u clients, dropped %u/%u; sahara state %u, %u executes, %u requests; board calls %u (%u unsupported); data port step %u, %u endpoints named, %u activations\n",
         second, servers, clients, bb_qmux.dropped, bb_tx_dropped, bb_sahara.state, bb_sahara.executes, bb_sahara.requests, bb_control.calls, bb_control.unsupported,
         bb_data.step, bb_endpoint_fixes, bb_activations);
  printf("COACHZ baseband: %u s: bootstage %u powered %u gate %u bb_opens %u ctl_mask 0x%llx (pwr %u/%u rst %u last %u) ctrl_opens pci=%u mav=%u acbb=%u ac=%u uc pci=%u ac=%u; pbl open=%u reg=%u(%u,%u,%u,%u,%u) img=%u(%u B) hello=%u\n",
         second, bb_pci_bootstage, (unsigned)bb_control.powered, bb_native_boot_power_gated,
         __atomic_load_n(&bb_baseband_opens, __ATOMIC_RELAXED),
         (unsigned long long)bb_ctl_sel_mask, bb_ctl_power_on, bb_ctl_power_off, bb_ctl_reset_calls, bb_ctl_last_sel,
         __atomic_load_n(&bb_ctrl_opens[XIGUA_CTRL_PCI], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_ctrl_opens[XIGUA_CTRL_PCI_MAV], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_ctrl_opens[XIGUA_CTRL_ACIPC_BB], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_ctrl_opens[XIGUA_CTRL_ACIPC], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_if_uc_pci, __ATOMIC_RELAXED),
         __atomic_load_n(&bb_if_uc_acipc, __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[0], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[5], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[16], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[17], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[18], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[19], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[20], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[4], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[21], __ATOMIC_RELAXED),
         __atomic_load_n(&bb_pbl_stats[23], __ATOMIC_RELAXED));
  volatile int32_t *const bbfw = native_xigua_bbfw;
  if (bbfw && bbfw[0])
    printf("COACHZ baseband: %u s: bbfw rc=%d total=%d present=%d extracted=%d ticket=%d chosen=%d active=%d\n",
           second, (int)bbfw[1], (int)bbfw[2], (int)bbfw[3], (int)bbfw[4], (int)bbfw[5], (int)bbfw[6], (int)bbfw[7]);
  printf("COACHZ qmi: %u s: %u trace lines, %u held back by the budget\n", second, bb_trace_lines, bb_trace_held);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) {
    const bb_channel *ch = &bb_ch[c];
    if (ch->opens)
      printf("COACHZ baseband: %s: opens %u, in %u frames %u bytes, out %u frames %u bytes, dropped %u, queued %u, reads waiting %u\n",
             cbh_published[c], ch->opens, ch->frames_in, ch->bytes_in, ch->frames_out, ch->bytes_out, ch->frames_dropped, ch->count,
             ch->reads_waiting);
  }
  IOLockUnlock(bb_lock);
}

static void bb_diag_set_u32(OSDictionary *dict, const char *key, uint32_t value)
{
  OSNumber *n = OSNumber::withNumber(uint64_t(value), 32);
  if (n) {
    dict->setObject(key, n);
    n->release();
  }
}

static void bb_diag_set_i32(OSDictionary *dict, const char *key, int32_t value)
{
  OSNumber *n = OSNumber::withNumber(static_cast<uint64_t>(static_cast<int64_t>(value)), 32);
  if (n) {
    dict->setObject(key, n);
    n->release();
  }
}

static void bb_diag_set_str(OSDictionary *dict, const char *key, const char *value)
{
  OSString *s = OSString::withCString(value ? value : "");
  if (s) {
    dict->setObject(key, s);
    s->release();
  }
}

extern "C" void coachz_baseband_publish_diag(const struct QcomSdx70Diag *d)
{
  if (!d || !bb_lock) return;
  IOLockLock(bb_lock);
  IOService *svc = bb_baseband_service;
  if (svc) svc->retain();
  IOLockUnlock(bb_lock);
  if (!svc) return;

  OSDictionary *dict = OSDictionary::withCapacity(40);
  if (!dict) {
    svc->release();
    return;
  }

  bb_diag_set_u32(dict, "uim_valid", d->uim_valid);
  bb_diag_set_u32(dict, "num_cards", d->num_cards);
  bb_diag_set_u32(dict, "gw0_idx", d->gw0_idx);
  bb_diag_set_u32(dict, "gw1_idx", d->gw1_idx);
  bb_diag_set_u32(dict, "c1x0_idx", d->c1x0_idx);
  bb_diag_set_u32(dict, "c1x1_idx", d->c1x1_idx);
  bb_diag_set_i32(dict, "dms_mode", d->dms_mode);
  bb_diag_set_i32(dict, "dms_off_reason", d->dms_off_reason);
  bb_diag_set_i32(dict, "dms_hw_restricted", d->dms_hw_restricted);
  bb_diag_set_i32(dict, "dms_rc", d->dms_rc);
  bb_diag_set_i32(dict, "uim_rc", d->uim_rc);
  bb_diag_set_str(dict, "radio_skip_reason", d->radio_skip_reason[0] ? d->radio_skip_reason : "none");
  bb_diag_set_str(dict, "mpss_crash", d->mpss_crash[0] ? d->mpss_crash : "none");

  char buf[192];
  for (unsigned i = 0; i < 2u; ++i) {
    const struct QcomSdx70DiagCard &c = d->card[i];
    snprintf(buf, sizeof(buf),
             "s=%d err=%d n=%d a0=%d/%d a1=%d/%d upin=%d pin=%d sim=%d sub=%d",
             (int)c.card_state, (int)c.error_code, (int)c.num_apps,
             (int)c.app0_type, (int)c.app0_state,
             (int)c.app1_type, (int)c.app1_state,
             (int)c.upin_state, (int)c.pin1_state,
             (int)c.sim_state, (int)c.sim_sub);
    bb_diag_set_str(dict, i == 0u ? "c0" : "c1", buf);
  }

  snprintf(buf, sizeof(buf), "n=%u s0=%u/%u/%u s1=%u/%u/%u r=0x%x/0x%x rc=%d",
           d->slot_count,
           unsigned(d->slot_presence[0]), unsigned(d->slot_active[0]), unsigned(d->slot_logical[0]),
           unsigned(d->slot_presence[1]), unsigned(d->slot_active[1]), unsigned(d->slot_logical[1]),
           unsigned(d->route[0]), unsigned(d->route[1]), (int)d->slot_rc);
  bb_diag_set_str(dict, "slots", buf);

  snprintf(buf, sizeof(buf), "any=%u pri=%u sec=%u sec_only=%u mask=%u",
           unsigned(d->uim_ready_any), unsigned(d->uim_ready_pri),
           unsigned(d->uim_ready_sec), unsigned(d->secondary_only),
           unsigned(d->sim_ready_mask));
  bb_diag_set_str(dict, "uim_rdy", buf);

  snprintf(buf, sizeof(buf), "ok=%u bad=%u tx=%u rx=%u",
           d->uim_ok, d->uim_bad, d->uim_tx, d->uim_rx);
  bb_diag_set_str(dict, "uim_counts", buf);

  snprintf(buf, sizeof(buf), "tx=%u rx=%u slot=%d mode=%d rc=%d",
           d->uim_prov_tx, d->uim_prov_rx, (int)d->uim_prov_slot,
           (int)d->uim_prov_mode, (int)d->uim_prov_rc);
  bb_diag_set_str(dict, "uim_prov", buf);

  snprintf(buf, sizeof(buf), "dms=%u/%u uim=%u/%u",
           d->dms_tx, d->dms_rx, d->uim_tx, d->uim_rx);
  bb_diag_set_str(dict, "radio_counts", buf);

  snprintf(buf, sizeof(buf), "en=%u att=%d rc=%d ipa_ntf=%u adm=%u pwr=%u rst=%u sec=%u",
           unsigned(d->online_enabled), (int)d->online_attempts, (int)d->online_last_rc,
           unsigned(d->ipa_notify_ready), unsigned(d->admitted),
           unsigned(d->powered), unsigned(d->abp_reset), d->radio_seconds);
  bb_diag_set_str(dict, "online", buf);

  qcom_sdx70_diag_format_link(d, buf, sizeof(buf));
  bb_diag_set_str(dict, "link", buf);

  qcom_sdx70_diag_format_smp2p(d, buf, sizeof(buf));
  bb_diag_set_str(dict, "smp2p_val", buf);

  qcom_sdx70_diag_format_wan(d, buf, sizeof(buf));
  bb_diag_set_str(dict, "wan", buf);

  qcom_sdx70_diag_format_smmu(d, buf, sizeof(buf));
  bb_diag_set_str(dict, "smmu", buf);

  qcom_sdx70_diag_format_ipa_hw(d, buf, sizeof(buf));
  bb_diag_set_str(dict, "ipa_hw", buf);

  snprintf(buf, sizeof(buf), "o=%u r=%u w=%u e=%u",
           d->rmtfs_opens, d->rmtfs_reads, d->rmtfs_writes, d->rmtfs_errors);
  bb_diag_set_str(dict, "rmtfs", buf);

  snprintf(buf, sizeof(buf), "rrq=%u wrq=%u unl=%u err=%u opt=0x%x",
           d->tftp_rrq, d->tftp_wrq, d->tftp_unlink, d->tftp_err, d->tftp_opt_mask);
  bb_diag_set_str(dict, "tftp_ops", buf);

  bb_diag_set_u32(dict, "tftp_hits", d->tftp_hits);
  bb_diag_set_u32(dict, "tftp_misses", d->tftp_misses);
  bb_diag_set_i32(dict, "tftp_last_miss_rc", d->tftp_last_miss_rc);

  OSArray *hits = OSArray::withCapacity(d->tftp_hit_count ? d->tftp_hit_count : 1u);
  if (hits) {
    for (uint32_t i = 0; i < d->tftp_hit_count && i < QCOM_SDX70_DIAG_TFTP_HITS_MAX; ++i) {
      OSString *path = OSString::withCString(d->tftp_hit_paths[i]);
      if (path) {
        hits->setObject(path);
        path->release();
      }
    }
    dict->setObject("tftp_hit_paths", hits);
    hits->release();
  }

  OSArray *misses = OSArray::withCapacity(d->tftp_miss_count ? d->tftp_miss_count : 1u);
  if (misses) {
    for (uint32_t i = 0; i < d->tftp_miss_count && i < QCOM_SDX70_DIAG_TFTP_MISSES_MAX; ++i) {
      OSString *path = OSString::withCString(d->tftp_miss_paths[i]);
      if (path) {
        misses->setObject(path);
        path->release();
      }
    }
    dict->setObject("tftp_miss_paths", misses);
    misses->release();
  }

  svc->setProperty("Sdx70Diag", dict);
  dict->release();
  svc->release();
}

extern "C" void __GLOBAL__sub_I_coachz_baseband_cpp(void) __asm__("__GLOBAL__sub_I_coachz_baseband.cpp") __attribute__((weak));
extern "C" void coachz_baseband_static_init(void)
{
  if (__GLOBAL__sub_I_coachz_baseband_cpp) __GLOBAL__sub_I_coachz_baseband_cpp();
}
extern "C" void qcom_sdx70_baseband_static_init(void)
{
  coachz_baseband_static_init();
}
