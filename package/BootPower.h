// SPDX-License-Identifier: MIT
#ifndef SHENG_BOOT_POWER_H
#define SHENG_BOOT_POWER_H
#include <stdint.h>

enum { BootPowerOff = 0x84000008u, BootPowerReset = 0x84000009u };

/* PSCI FEATURES returns a non-negative bitmask when the call is supported, or
 * a negative error (NOT_SUPPORTED = -1, INVALID_PARAMS = -2). */
static int boot_power_feature_available(int64_t status) {
  return status >= 0;
}

/* Notifications must not issue a firmware transition. The platform calls this
 * only after XNU has synchronized filesystems and completed driver shutdown. */
static int boot_power_dispatch(unsigned type, int off_available, int reset_available,
                               int (*invoke)(uint32_t)) {
  (void)off_available;
  switch (type) {
    case kPEHaltCPU:
    case kPEUPSDelayHaltCPU:
      /* SYSTEM_OFF can succeed even when FEATURES reports it unsupported, and
       * a refused halt freezes IOPlatformExpert in a while(1) loop. Always try
       * the firmware power-off once; invoke returns -1 if it comes back. */
      return invoke(BootPowerOff);
    case kPERestartCPU:
    case kPEPanicRestartCPU:
    case kPEPanicRestartCPUNoCallouts:
      return reset_available ? invoke(BootPowerReset) : -1;
    case kPEPanicSync:
    case kPEPagingOff:
    case kPEPanicBegin:
    case kPEPanicEnd:
    case kPEPanicDiagnosticsDone:
    case kPEPanicDiagnosticsInProgress:
      return 0;
    default:
      return -1;
  }
}
#endif
