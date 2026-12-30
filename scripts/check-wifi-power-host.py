#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Exercise nuwa's display worker, AWDL sleep and boot ASPM gates without IOKit or PCIe."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def section(source, start, end):
    at = source.index(start)
    return source[at:source.index(end, at)]


MOCK = r'''
#include <cassert>
#include <cstdio>
#include "WifiAwdl.h"
#include "WifiAwdlCore.h"

using thread_call_param_t = void *;
using thread_call_t = void (*)(void *, void *);
enum { THREAD_CALL_PRIORITY_HIGH = 1, THREAD_CALL_OPTIONS_ONCE = 2 };
static thread_call_t pending;
static bool failAlloc, locked, onPanelThread;
static unsigned drains;
static thread_call_t thread_call_allocate_with_options(thread_call_t cb, void *p, int pri, int flags) {
  assert(!onPanelThread && !p && pri == THREAD_CALL_PRIORITY_HIGH && flags == THREAD_CALL_OPTIONS_ONCE);
  return failAlloc ? nullptr : cb;
}
static void thread_call_enter(thread_call_t cb) { assert(cb); pending = cb; }
static void thread_call_cancel_wait(thread_call_t cb) {
  assert(cb && !onPanelThread && !locked); pending = nullptr; ++drains;
}
static void runPending() {
  assert(pending); auto cb = pending; pending = nullptr; cb(nullptr, nullptr); assert(!locked);
}
static bool gAwdlStarted = true;
static bool *gAwdlLock = &locked;
static sheng_awdl_ioctl_state state, *gAwdlState = &state;
static sheng_awdl_ops kAwdlOps{};
static void IOLockLock(bool *lock) { assert(!onPanelThread && !*lock); *lock = true; }
static void IOLockUnlock(bool *lock) { assert(*lock); *lock = false; }
extern "C" void sheng_wifi_awdl_sleep_quiesce() {
  IOLockLock(gAwdlLock); sheng_awdl_handle_sleep(gAwdlState, &kAwdlOps); IOLockUnlock(gAwdlLock);
}
'''

TEST = r'''
static void panel(bool on) {
  onPanelThread = true; nuwa_wifi_display_power(on); onPanelThread = false;
}
int main() {
  const uint8_t mac[] = {2, 1, 2, 3, 4, 5};
  sheng_awdl_state_init(&state, mac);
  panel(false); assert(!pending && state.power_on);
  failAlloc = true; sheng_wifi_display_start(); assert(!pending);
  sheng_wifi_sleep_radio(1); assert(!state.power_on && !drains);
  sheng_wifi_sleep_radio(0); assert(state.power_on);
  failAlloc = false; sheng_wifi_display_start(); runPending(); assert(!state.power_on);
  panel(true); panel(false); panel(true); assert(!state.power_on);
  runPending(); assert(state.power_on && !state.sleeping);
  panel(true); assert(!pending);
  panel(false); runPending(); panel(true);
  assert(pending && state.sleeping);
  sheng_wifi_sleep_radio(1); assert(drains == 1 && !pending && state.sleeping);
  panel(false); panel(true); runPending(); assert(state.sleeping && !state.power_on);
  sheng_wifi_sleep_radio(0); assert(state.power_on && !pending);
  sheng_wifi_sleep_radio(1); panel(false); runPending(); sheng_wifi_sleep_radio(0);
  assert(!state.power_on); panel(true); runPending(); assert(state.power_on);
  sheng_awdl_handle_radio_power(&state, &kAwdlOps, 0);
  panel(false); runPending(); panel(true); runPending(); assert(!state.power_on);
  sheng_wifi_sleep_radio(1); sheng_wifi_sleep_radio(0); assert(!state.power_on);
  constexpr uint32_t l1 = 1u << 11;
  assert(sheng_pcie_aspm_l1_supported(l1, l1));
  assert(!sheng_pcie_aspm_l1_supported(0, l1) && !sheng_pcie_aspm_l1_supported(l1, 0));
  assert(sheng_pcie_aspm_l1_word(0xa5a5u, 1) == 0xa5a6u);
  assert(sheng_pcie_aspm_l1_word(0xa5a6u, 0) == 0xa5a4u);
  puts("PASS: async display coalescing, early/OOM, synchronous sleep, wake veto, explicit radio-off and ASPM L1");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--module', type=Path, default=ROOT / 'drivers/Ath12kWifi')
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    args = parser.parse_args()
    package = ROOT / 'package'
    net = (package / 'WifiNet.cpp').read_text(encoding='utf-8')
    awdl = (package / 'WifiAwdl.cpp').read_text(encoding='utf-8')
    probe = (package / 'WifiProbe.cpp').read_text(encoding='utf-8')
    cpu = (package / 'CpuFreqProbe.cpp').read_text(encoding='utf-8')
    assert 'if (nuwa_wifi_display_power) nuwa_wifi_display_power(on);' in cpu
    assert awdl.index('enabled != 1') < awdl.index('gAwdlStarted = true') < awdl.index('sheng_wifi_display_start();')
    assert 'registerSleepWakeInterest(awdlSleepInterest' in awdl and 'sheng_wifi_sleep_radio(1);' in awdl
    boot = section(probe, 'if (!netDone && nw_wifi_stats.stage >= 4)', 'netStart();')
    assert '"wifi-aspm"' in boot and '!r && wantAspm && gMsiAttached' in boot
    assert 'gAspmSupported' in boot and 'sheng_wifi_aspm_control(1, 1)' in boot
    source = (MOCK + section(awdl, 'extern "C" void sheng_wifi_awdl_panel_power(',
                             'extern "C" void sheng_wifi_awdl_start(')
              + section(net, 'static thread_call_t gDisplayPowerCall;', '// Called once the module')
              + section(probe, '#define SHENG_PCIE_LNKCAP_ASPM_L1', 'IOLock *gAspmLock;') + TEST)
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / 'power.cpp'
        cpp.write_text(source, encoding='utf-8')
        exe = Path(tmp) / ('power.exe' if os.name == 'nt' else 'power')
        for std in ('c++17', 'gnu++2b'):
            subprocess.run([args.cxx, '-std=' + std, '-Wall', '-Wextra', '-Werror', '-O1',
                            '-I', str(package), '-I', str(args.module.resolve() / 'include'),
                            str(cpp), '-o', str(exe)], check=True)
            print(std, subprocess.check_output([str(exe)], text=True).strip())


if __name__ == '__main__':
    main()
