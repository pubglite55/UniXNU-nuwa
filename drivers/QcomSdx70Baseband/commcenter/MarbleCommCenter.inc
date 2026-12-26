// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bridge to breezeczz/unixnu-xigua, cba129f. See xigua/UPSTREAM.json.
// Included after bb_queue_tx and bb_push, with all state serialized by bb_lock.
#include "XiguaBasebandBootState.h"
static IOService *bb_pci_control, *bb_baseband_service;
static XiguaBootstageSync bb_bootstage_sync;
static unsigned bb_pci_bootstage;
static XiguaBasebandControlContext bb_native_control;
extern "C" {
volatile uint32_t native_xigua_control[20];
}
static int bb_xigua_apply_bootstage(void *service, unsigned stage)
{
  if (!service) return 0;
  auto *s = static_cast<IOService *>(service);
  s->setProperty("BasebandInReset", stage == 0u ? kOSBooleanTrue : kOSBooleanFalse);
  return s->setProperty("bootstage", uint64_t(stage), 32) ? 1 : 0;
}
static bool bb_xigua_register_control(unsigned slot, IOService *service)
{
  if (!service || slot >= XIGUA_CTRL_COUNT) return false;
  IOLockLock(bb_lock);
  if (slot == XIGUA_CTRL_PCI || (slot == XIGUA_CTRL_PCI_MAV && !bb_pci_control)) bb_pci_control = service;
  const bool ok = xigua_bootstage_sync_register(&bb_bootstage_sync, slot, service, bb_xigua_apply_bootstage) != 0u;
  IOLockUnlock(bb_lock);
  return ok;
}
// The stock ABP/ACIPC control services publish a 32-bit bootstage. Both iOS
// readers consider values below two down; the stock driver uses three for
// its completed transition. Keep all 4 control services (AppleBasebandPCIControl,
// AppleConvergedIPCBBControl, IOAppleConvergedIPCControl, AppleBasebandPCIMAVControl)
// synchronized together.
static void bb_xigua_publish_bootstage(unsigned stage)
{
  if (stage == bb_pci_bootstage) return;
  const unsigned updated = xigua_bootstage_sync_publish(&bb_bootstage_sync, stage, bb_xigua_apply_bootstage);
  if (updated && bb_bootstage_sync.published == stage) {
    bb_pci_bootstage = stage;
    printf("XIGUA ABP bootstage: stage=%u services=%u time_ms=%u\n", stage, updated, bb_now_ms());
  }
}

#include "MarbleAbpOwner.inc"
#include "CommCenterBootState.inc"
#include "MarblePowerWake.inc"

extern "C" void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  bb_native_control={epoch,deadline_ms,admitted};
  const uint64_t now=bb_now_ms64();
  if (bb_abp_reset.pending && !maCurrent()) maCancel();
  bb_native_power_context_updated(now);
  bb_native_boot_context_updated(now);
  IOLockUnlock(bb_lock);
}

static void marble_control_poll()
{
  // Re-arm the read-only observation window after the upstream query budget.
  // Preserve the transaction counter and client instead of recycling its port.
  if (bb_native_boot.queries>=kNativeBootQueryLimit && !bb_native_boot.pending &&
      bb_now_ms()>=bb_native_boot.next_query) bb_native_boot.queries=0;
  bb_native_power_poll();
  bb_native_boot_poll();
  auto *v=native_xigua_control;
  v[0]=uint32_t(bb_native_control.epoch);
  v[1]=bb_native_control.admitted;
  v[2]=bb_pci_bootstage;
  v[3]=bb_native_boot.queries;
  v[4]=bb_native_boot.known;
  v[5]=bb_native_boot.mode;
  v[6]=bb_native_power_requests;
  v[7]=unsigned(bb_native_power.phase);
  v[8]=bb_native_power_ledger.sets;
  v[9]=bb_native_power_ledger.error;
  v[10]=bb_control.powered;
  v[11]=bb_abp_reset.pending || !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms64());
  v[14]=bb_tx_dropped;
  v[15]=bb_tx_peak;
  v[16]=bb_tx_peak_bytes;
  v[17]=bb_qmux.dropped;
  v[18]=bb_tx_control_failed;
  v[19]=bb_qmux.modem_slots;
}
