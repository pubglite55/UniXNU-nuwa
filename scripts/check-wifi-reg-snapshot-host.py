#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Compile WifiNet's actual regulatory reader, filter and 207 serializer without XNU or RF."""
import argparse
import ast
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

MOCK = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "nw_abi.h"

static bool held;
static bool *gLock = &held;
static unsigned calls, reports;
static uint64_t now_ms = 10000;
static char country_code[3] = "CN";
static nw_wifi_channel rows[NW_WIFI_CHANNELS_MAX];
static int count;
static void lck_mtx_lock(bool *p) { assert(!*p); *p = true; }
static void lck_mtx_unlock(bool *p) { assert(*p); *p = false; }
static uint64_t continuous_ms() { return now_ms; }
static void log(int, const char *s, ...) { assert(!held && strstr(s, "stale")); ++reports; }
extern "C" int nw_wifi_channels_get(nw_wifi_channel *dst, int capacity, char *cc) {
  assert(held && dst && capacity == NW_WIFI_CHANNELS_MAX && cc);
  ++calls;
  memcpy(cc, country_code, 3);
  if (count > 0 && count <= capacity) memcpy(dst, rows, count * sizeof(*dst));
  return count;
}
'''

TEST = r'''
static reg_snapshot result;
static channels_info_native info;
static void read_once(bool fresh, bool powered = true) {
  nw_wifi_channel raw[NW_WIFI_CHANNELS_MAX]{};
  const unsigned before = calls;
  assert(read_regulatory(result, raw, powered) == fresh);
  assert(!held && calls == before + (powered ? 1u : 0u));
  assert(result.stale == !fresh && gLastReg.stale == !fresh);
  if (fresh) fill_channels_info_native(info, result);
}
static nw_wifi_channel channel(unsigned mhz, uint32_t restrictions = 0) {
  nw_wifi_channel c{};
  c.freq_mhz = mhz;
  c.band = mhz < 3000 ? NW_BAND_2GHZ : NW_BAND_5GHZ;
  c.flags = restrictions;
  return c;
}
int main() {
  read_once(false);
  assert(!result.count && reports == 1);
  count = 4;
  for (int i = 0; i < count; ++i) rows[i] = channel(5180 + 20*i);
  read_once(true);
  assert(info.count == 4 && !memcmp(info.country, "CN", 3));
  assert(info.channelSpec[0] == 0xd024 && info.firmwareChannelSpec[0] == 0xd024);
  for (unsigned i = 0; i < info.count; ++i)
    assert(info.supports40MHz[i] && info.supports80MHz[i] && info.channelBitmap[i] == 7);

  // A country or flags-only change must take effect even at the very same timestamp.
  memcpy(country_code, "US", 3);
  rows[2].flags = NW_CHAN_NO_80MHZ;
  read_once(true);
  assert(info.count == 4 && !memcmp(info.country, "US", 3));
  for (unsigned i = 0; i < info.count; ++i) assert(!info.supports80MHz[i] && info.channelBitmap[i] == 3);
  rows[2].flags = NW_CHAN_NO_HT40P;
  read_once(true);
  assert(!info.supports40MHz[2] && !info.supports40MHz[3] && !info.supports80MHz[0]);
  rows[2].flags = NW_CHAN_NO_HT40M;
  read_once(true);
  assert(info.supports40MHz[2] && info.supports80MHz[2]);
  rows[1].orig_flags = NW_CHAN_NO_HT40M;
  read_once(true);
  assert(!info.supports40MHz[0] && info.channelBitmap[0] == 1 && !info.supports80MHz[2]);
  rows[1].orig_flags = NW_CHAN_RADAR;
  read_once(true);
  assert(info.count == 3 && info.channel[1] == 44 && !info.supports40MHz[0] && !info.supports80MHz[2]);
  assert(!info.channel[3] && !info.channelBitmap[3]);

  // A transient failure keeps only the last verified diagnostic view, never a fresh result.
  count = 0;
  now_ms += 3999;
  read_once(false);
  assert(result.count == 3 && !memcmp(result.cc, "US", 3) && reports == 2);
  ++now_ms;
  read_once(false);
  assert(!result.count && !result.cc[0] && reports == 2);
  count = 1;
  read_once(true);
  --now_ms;
  count = -1;
  read_once(false);
  assert(!result.count);
  count = NW_WIFI_CHANNELS_MAX + 1;
  read_once(false);
  count = 1;
  for (const char *bad : {"XX", "us", "U0", "US!"}) {
    memcpy(country_code, bad, 3);
    read_once(false);
  }
  // Distinguish a usable pre-11d world table from missing, malformed and all-restricted data.
  memcpy(country_code, "00", 3);
  count = 0;
  read_once(false);
  rows[0] = channel(5260, NW_CHAN_RADAR);
  rows[1] = channel(2412, NW_CHAN_NO_IR);
  rows[2] = channel(2417, NW_CHAN_DISABLED);
  rows[3] = channel(2437, NW_CHAN_NO_20MHZ);
  rows[4] = channel(5240, NW_CHAN_INDOOR);
  count = 5;
  read_once(false);
  rows[count++] = channel(2462);
  read_once(true);
  assert(!memcmp(info.country, "XX", 3) && info.count == 1 && info.channel[0] == 11);
  memcpy(country_code, "JP", 3);
  read_once(true);
  assert(!memcmp(info.country, "JP", 3) && info.count == 2);
  read_once(false, false);
  assert(!result.count && !result.cc[0]);

  // Duplicates cannot resurrect a vetoed channel, regardless of order or flag source.
  count = 2;
  for (unsigned flag : {unsigned(NW_CHAN_DISABLED), unsigned(NW_CHAN_NO_IR), unsigned(NW_CHAN_RADAR),
                        unsigned(NW_CHAN_NO_20MHZ), 1u << 31}) {
    for (int i : {0, 1}) {
      rows[0] = rows[1] = channel(5745);
      rows[i].flags = flag;
      read_once(true);
      assert(!info.count && !gLastReg.count);
      rows[i].flags = 0;
      rows[i].orig_flags = flag;
      read_once(true);
      assert(!info.count && !gLastReg.count);
    }
  }
  rows[0] = channel(2412);
  rows[1] = channel(2432);
  read_once(true);
  assert(info.count == 2 && info.channel[0] == 1 && info.supports40MHz[0] && !info.supports80MHz[0]);
  rows[1].flags = NW_CHAN_INDOOR;
  read_once(true);
  assert(info.indoor[1] == 1 && !info.supports40MHz[0]);
  rows[0] = channel(2484);
  rows[1] = channel(5825);
  read_once(true);
  assert(info.channel[0] == 14 && info.channel[1] == 165 && info.channelBitmap[1] == 1);

  count = NW_WIFI_CHANNELS_MAX;
  for (auto &c : rows) c = channel(5260, NW_CHAN_RADAR);
  rows[0] = channel(2413);
  rows[1] = channel(5955); rows[1].band = NW_BAND_6GHZ;
  rows[2] = channel(5180); rows[2].band = NW_BAND_2GHZ;
  rows[3] = channel(5181);
  rows[4] = channel(2412); rows[4].reserved = 1;
  rows[5] = channel(5500, NW_CHAN_NO_IR);
  for (int i = 0; i < 4; ++i) rows[count-1-i] = channel(5745 + i*20);
  read_once(true);
  assert(info.count == 4 && info.channel[0] == 161 && info.channel[3] == 149 && info.supports80MHz[3]);
  printf("PASS: %u bounded reads; country, restrictions, grouped widths, duplicates, stale/expiry and power-off\n", calls);
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--module', type=Path, default=ROOT / 'drivers/Ath12kWifi',
                        help='Ath12kWifi checkout containing include/nw_abi.h')
    parser.add_argument('--work-dir', type=Path, help='retain generated test sources and executables')
    args = parser.parse_args()
    include = args.module.resolve() / 'include'
    if not (include / 'nw_abi.h').is_file():
        parser.error('missing nw_abi.h; initialize Ath12kWifi or pass --module for a checkout of the pinned revision')
    build = ast.parse((ROOT / 'scripts/build-ath12k-wifi.py').read_text(encoding='utf-8'))
    keep = next(ast.literal_eval(n.value) for n in build.body if isinstance(n, ast.Assign)
                and any(isinstance(t, ast.Name) and t.id == 'keep' for t in n.targets))
    if '_nw_wifi_channels_get' not in keep:
        raise SystemExit('missing board ABI export: _nw_wifi_channels_get')
    source = (ROOT / 'package/WifiNet.cpp').read_text(encoding='utf-8')
    layout = source[source.index('struct channels_info_native {'):source.index('using scan_result =')]
    helpers = source[source.index('struct reg_snapshot {'):source.index('// Apple80211 locale response')]
    with tempfile.TemporaryDirectory() as tmp:
        out = (args.work_dir or Path(tmp)).resolve()
        out.mkdir(parents=True, exist_ok=True)
        cpp = out / 'wifi-reg-snapshot.cpp'
        cpp.write_text(MOCK + layout + helpers + TEST, encoding='utf-8')
        for std in ('c++17', 'gnu++2b'):
            exe = out / ('wifi-reg-' + std + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([args.cxx, '-std=' + std, '-Wall', '-Wextra', '-Werror', '-O1',
                            '-I', str(include), str(cpp), '-o', str(exe)], check=True)
            print(std, subprocess.check_output([str(exe)], text=True).strip())


if __name__ == '__main__':
    main()
