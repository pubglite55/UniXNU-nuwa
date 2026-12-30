#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Verify the merged Ath12kWifi per-radio reg.c ranges and BSS IE TLV clipping."""
import argparse
import ast
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/Ath12kWifi'
REG_PATCHES = ['ath12k-reg-5ghz-range.patch', 'ath12k-reg-ranges-per-radio.patch']

HARNESS = r'''
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;

enum {
    NL80211_BAND_2GHZ = 0,
    NL80211_BAND_5GHZ = 1,
    NL80211_BAND_60GHZ = 2,
    NL80211_BAND_6GHZ = 3,
    NUM_NL80211_BANDS = 4,
};

enum {
    WMI_HOST_WLAN_2GHZ_CAP = 1,
    WMI_HOST_WLAN_5GHZ_CAP = 2,
};

#define max(a, b) ((a) > (b) ? (a) : (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define MHZ_TO_KHZ(f) ((f) * 1000u)
#define KHZ_TO_MHZ(f) ((f) / 1000u)

#define MAX_RADIOS 3
struct ath12k_reg_freq { u32 start_freq, end_freq; };
struct bands { struct ath12k_reg_freq two, five, six; };
struct ath12k_wmi_hal_reg_capabilities_ext_arg {
    u32 low_2ghz_chan, high_2ghz_chan;
    u32 low_5ghz_chan, high_5ghz_chan;
};
struct ath12k_band_cap { u32 phy_id; };
struct ath12k_pdev_cap {
    u32 supported_bands;
    struct ath12k_band_cap band[NUM_NL80211_BANDS];
};
struct ath12k_pdev { struct ath12k_pdev_cap cap; };
struct ath12k_hw_params { bool single_pdev_only; };
struct ath12k_base {
    const struct ath12k_hw_params *hw_params;
    struct ath12k_wmi_hal_reg_capabilities_ext_arg hal_reg_cap[MAX_RADIOS];
    struct ath12k_reg_freq reg_freq_2ghz[MAX_RADIOS];
    struct ath12k_reg_freq reg_freq_5ghz[MAX_RADIOS];
    struct ath12k_reg_freq reg_freq_6ghz[MAX_RADIOS];
};
struct ath12k {
    struct ath12k_base *ab;
    struct ath12k_pdev *pdev;
    u32 pdev_idx;
    bool supports_6ghz;
    struct ath12k_reg_freq freq_range, updates[3];
    unsigned n_updates;
};

/* One rule per populated band: exercise the real reset and rule destinations
 * from ath12k_reg_build_regd(), not WMI decoding or rule aggregation. */
static void ath12k_reg_update_freq_range(struct ath12k_reg_freq *dest,
                                         const struct ath12k_reg_freq *rule) {
    *dest = *rule;
}

static void install_rules(struct ath12k_base *ab, u32 phy_id, struct bands rules) {
    const struct { u32 phy_id; } event = { phy_id }, *reg_info = &event;
    const struct ath12k_reg_freq *reg_rule;
    RESET_RANGES
    if (rules.two.end_freq) {
        reg_rule = &rules.two;
        WRITE_2G
    }
    if (rules.five.end_freq) {
        reg_rule = &rules.five;
        WRITE_5G
    }
    if (rules.six.end_freq) {
        reg_rule = &rules.six;
        WRITE_6G
    }
}

static void ath12k_mac_update_freq_range(struct ath12k *ar, u32 freq_low, u32 freq_high) {
    assert(ar->n_updates < 3);
    ar->updates[ar->n_updates++] = (struct ath12k_reg_freq){ freq_low, freq_high };
    if (!(freq_low && freq_high)) return;
    if (ar->freq_range.start_freq || ar->freq_range.end_freq) {
        ar->freq_range.start_freq = min(ar->freq_range.start_freq, MHZ_TO_KHZ(freq_low));
        ar->freq_range.end_freq = max(ar->freq_range.end_freq, MHZ_TO_KHZ(freq_high));
    } else {
        ar->freq_range.start_freq = MHZ_TO_KHZ(freq_low);
        ar->freq_range.end_freq = MHZ_TO_KHZ(freq_high);
    }
}

static bool chan_in_range(const struct ath12k *ar, u32 mhz) {
    return mhz >= KHZ_TO_MHZ(ar->freq_range.start_freq) &&
           mhz <= KHZ_TO_MHZ(ar->freq_range.end_freq);
}

static void run_upstream_buggy(struct ath12k *ar, struct bands rules) {
    struct {
        const struct ath12k_hw_params *hw_params;
        struct ath12k_wmi_hal_reg_capabilities_ext_arg *hal_reg_cap;
        struct ath12k_reg_freq reg_freq_2ghz, reg_freq_5ghz, reg_freq_6ghz;
    } original = { ar->ab->hw_params, ar->ab->hal_reg_cap, rules.two, rules.five, rules.six },
      *ab = &original;
    u32 supported_bands = ar->pdev->cap.supported_bands;
    struct ath12k_wmi_hal_reg_capabilities_ext_arg *reg_cap = &ab->hal_reg_cap[ar->pdev_idx];
    u32 phy_id, freq_low, freq_high;
    ar->n_updates = 0;
    ar->freq_range.start_freq = 0;
    UPSTREAM_BODY
}

static void run_patched(struct ath12k *ar) {
    struct ath12k_base *ab = ar->ab;
    u32 supported_bands = ar->pdev->cap.supported_bands;
    struct ath12k_wmi_hal_reg_capabilities_ext_arg *reg_cap = &ab->hal_reg_cap[ar->pdev_idx];
    u32 phy_id, freq_low, freq_high;
    ar->n_updates = 0;
    ar->freq_range.start_freq = 0;
    PATCHED_BODY
}

/* Check each interval, not just the envelope: 2 + 6 GHz can hide missing 5 GHz.
 * These bounds do not grant channel permissions (DFS, NO_IR, DISABLED). */
static void check_ranges(struct ath12k *ar, struct bands want) {
    const struct ath12k_reg_freq ranges[] = { want.two, want.five, want.six };
    unsigned n = 0;
    u32 start = 0, end = 0;
    run_patched(ar);
    for (unsigned i = 0; i < 3; ++i) {
        if (!ranges[i].end_freq) continue;
        assert(n < ar->n_updates);
        assert(ar->updates[n].start_freq == ranges[i].start_freq);
        assert(ar->updates[n].end_freq == ranges[i].end_freq);
        if (n == 0) start = ranges[i].start_freq;
        end = ranges[i].end_freq;
        ++n;
    }
    assert(ar->n_updates == n);
    assert(ar->freq_range.start_freq == MHZ_TO_KHZ(start));
    assert(ar->freq_range.end_freq == MHZ_TO_KHZ(end));
}

static size_t clip_ie_tlv(const u8 *data, size_t len, size_t cap) {
    size_t kept = 0, limit = len < cap ? len : cap;
    while (kept + 2 <= limit && kept + 2 + data[kept + 1] <= limit)
        kept += 2 + data[kept + 1];
    return kept;
}

int main(void) {
    const struct bands cn = { { 2402, 2482 }, { 5170, 5835 }, { 0, 0 } };
    const struct bands tri = { cn.two, cn.five, { 5925, 7125 } };
    const struct bands other = { { 2410, 2460 }, { 5735, 5815 }, { 5945, 6425 } };
    const struct bands empty = { 0 };
    const struct ath12k_hw_params single = { .single_pdev_only = true };
    struct ath12k_base ab = {
        .hw_params = &single,
        .hal_reg_cap = {
            [0] = { 2402, 2494, 4910, 7125 },
        },
    };
    struct ath12k_pdev pdev = {
        .cap = {
            .supported_bands = WMI_HOST_WLAN_2GHZ_CAP | WMI_HOST_WLAN_5GHZ_CAP,
            .band = { [NL80211_BAND_2GHZ] = { 0 }, [NL80211_BAND_5GHZ] = { 0 } },
        },
    };
    struct ath12k ar = { .ab = &ab, .pdev = &pdev, .pdev_idx = 0, .supports_6ghz = true };

    /* 1. Shared PHY: switch the same pdev to CN without retaining stale 6 GHz. */
    run_upstream_buggy(&ar, cn);
    assert(chan_in_range(&ar, 2412) && !chan_in_range(&ar, 5180) && !chan_in_range(&ar, 5745));
    install_rules(&ab, 0, tri);
    check_ranges(&ar, tri);
    install_rules(&ab, 0, cn);
    check_ranges(&ar, cn);
    assert(chan_in_range(&ar, 2412) && chan_in_range(&ar, 5180) && chan_in_range(&ar, 5745));
    assert(chan_in_range(&ar, 5825) && !chan_in_range(&ar, 5955));

    /* 2. Split HAL PHYs on one pdev. Rule writes use the event phy_id,
     * reads use pdev_idx. Do not assume firmware remaps one into the other. */
    ab.hal_reg_cap[0] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 2402, 2494, 0, 0 };
    ab.hal_reg_cap[1] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 4910, 5895 };
    ab.hal_reg_cap[2] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 5925, 7125 };
    pdev.cap.band[NL80211_BAND_5GHZ].phy_id = 1;
    pdev.cap.band[NL80211_BAND_6GHZ].phy_id = 2;
    run_upstream_buggy(&ar, cn);
    assert(ar.freq_range.start_freq == 0 && ar.freq_range.end_freq == 0);
    install_rules(&ab, 1, other);
    check_ranges(&ar, cn);
    install_rules(&ab, 0, tri);
    check_ranges(&ar, tri);
    install_rules(&ab, 0, empty);
    check_ranges(&ar, empty);

    /* 3. Two pdevs with overlapping HAL capabilities and distinct rule sets. */
    const struct ath12k_hw_params multi = { .single_pdev_only = false };
    ab.hw_params = &multi;
    ab.hal_reg_cap[0] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 2402, 2494, 4910, 7125 };
    ab.hal_reg_cap[1] = ab.hal_reg_cap[0];
    struct ath12k_pdev pdev1 = pdev;
    struct ath12k ar1 = { .ab = &ab, .pdev = &pdev1, .pdev_idx = 1, .supports_6ghz = true };
    check_ranges(&ar1, other);
    install_rules(&ab, 0, cn);
    check_ranges(&ar1, other);
    install_rules(&ab, 1, tri);
    check_ranges(&ar, cn);
    check_ranges(&ar1, tri);

    /* A 6 GHz-only HAL intersection must become empty on a CN update. */
    ab.hal_reg_cap[0] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 5150, 5895 };
    ab.hal_reg_cap[1] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 5925, 7125 };
    pdev.cap.supported_bands = pdev1.cap.supported_bands = WMI_HOST_WLAN_5GHZ_CAP;
    ar.supports_6ghz = false;
    check_ranges(&ar, (struct bands){ .five = cn.five });
    check_ranges(&ar1, (struct bands){ .six = tri.six });
    install_rules(&ab, 1, cn);
    check_ranges(&ar1, empty);
    check_ranges(&ar, (struct bands){ .five = cn.five });

    /* 4. Wi-Fi 6 beacon IE (>384B) preserved in 1536B buffer; >1536B clipped on TLV boundary. */
    u8 big[1600];
    memset(big, 0, sizeof big);
    size_t pos = 0;
    for (int i = 0; i < 6; i++) { big[pos] = 221; big[pos + 1] = 200; pos += 202; } /* 1212B */
    big[pos] = 255; big[pos + 1] = 26; big[pos + 2] = 35; pos += 28; /* 1240B: HE Cap past 384B */
    assert(clip_ie_tlv(big, pos, 1536) == 1240);
    big[pos] = 221; big[pos + 1] = 250; pos += 252; /* 1492B */
    big[pos] = 221; big[pos + 1] = 100; pos += 102; /* 1594B: crosses 1536B cap */
    assert(clip_ie_tlv(big, pos, 1536) == 1492);
    puts("PASS: ath12k per-radio ranges (shared/split PHY, CN no 6 GHz, pdev isolation) and 1536B TLV IE clipping");
    return 0;
}
'''


def archive_driver(stage: Path):
    # A linked worktree can share the pinned objects without a submodule checkout.
    git = ['git', '-c', 'core.autocrlf=false']
    if (DRIVER / '.git').exists():
        git += ['-C', str(DRIVER)]
        rev = 'HEAD'
    else:
        common = subprocess.check_output(['git', 'rev-parse', '--git-common-dir'], cwd=ROOT, text=True).strip()
        repo = ROOT / common / 'modules/drivers/Ath12kWifi'
        if not repo.is_dir():
            sys.exit('Initialize drivers/Ath12kWifi before running this gate')
        git += ['--git-dir', str(repo)]
        rev = subprocess.check_output(['git', 'rev-parse', 'HEAD:drivers/Ath12kWifi'], cwd=ROOT, text=True).strip()
    tar = subprocess.check_output([*git, 'archive', '--format=tar', rev])
    subprocess.run(['tar', '-xf', '-', '-C', str(stage)], input=tar, check=True)


def offline_reg_c(original_patch: str) -> str:
    """Recover only the upstream context from the driver's *unmodified* patch.

    The host gate runs before Linux is fetched. Its original per-radio patch
    covers all reg.c hunks of both device patches. Leave unrelated lines blank.
    """
    section = original_patch.split('--- a/reg.c\n+++ b/reg.c\n', 1)[1].split('\n--- ', 1)[0]
    lines = []
    for hunk in section.split('@@ -')[1:]:
        header, *diff = hunk.splitlines()
        start, count = map(int, header.split()[0].split(','))
        before = [line[1:] for line in diff if line.startswith((' ', '-'))]
        if len(before) != count or start <= len(lines):
            raise ValueError(f'Invalid upstream reg.c hunk: {header}')
        lines.extend([''] * (start - 1 - len(lines)))
        lines.extend(before)
    return '\n'.join(lines) + '\n'


def reg_series(stage: Path):
    # Read the build tool's actual ordering without running its source fetch.
    tool = stage / 'tools/apply-ath12k-patches.py'
    for stmt in ast.parse(tool.read_text(encoding='utf-8')).body:
        if isinstance(stmt, ast.Assign) and any(isinstance(t, ast.Name) and t.id == 'patches' for t in stmt.targets):
            names = [name for name, targets in ast.literal_eval(stmt.value) if 'reg.c' in targets]
            if names != REG_PATCHES:
                raise ValueError(f'Unexpected reg.c patch order: {names}')
            return [stage / 'tools/patches' / name for name in names]
    raise ValueError(f'Missing patch list in {tool}')


def update_body(source: str) -> str:
    start = source.index('ar->freq_range.end_freq = 0;')
    return source[start:source.index('/* If one of the radios', start)]


def build_harness(upstream: str, merged: str) -> str:
    harness = HARNESS.replace('UPSTREAM_BODY', update_body(upstream))
    harness = harness.replace('PATCHED_BODY', update_body(merged))
    reset = merged.index('/* Reset start and end frequency for each band')
    end = merged.index('/* Update reg_rules[] below', reset)
    harness = harness.replace('RESET_RANGES', merged[reset:end])
    for band, marker in [('2G', 'ath12k_get_bw_reg_flags(reg_info->max_bw_2g);'),
                         ('5G', 'ath12k_get_bw_reg_flags(reg_info->max_bw_5g);'),
                         ('6G', 'flags |= NL80211_RRF_PSD;')]:
        start = merged.index(marker, end) + len(marker)
        end = merged.index('} else', start)
        harness = harness.replace('WRITE_' + band, merged[start:end])
    return harness


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work-dir', type=Path, required=True)
    parser.add_argument('--cc', default='clang')
    parser.add_argument('--reg-c', type=Path, help='Use upstream Linux v7.0.14 reg.c instead of offline hunk context')
    args = parser.parse_args()
    if args.reg_c is not None and not args.reg_c.is_file():
        parser.error(f'not a file: {args.reg_c}')

    args.work_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / 'ath12k'
        stage.mkdir()
        archive_driver(stage)
        reg_c = args.reg_c or DRIVER / 'deps/linux/drivers/net/wireless/ath/ath12k/reg.c'
        if reg_c.is_file():
            upstream = reg_c.read_text(encoding='utf-8')
            origin = str(reg_c)
        else:
            original = stage / 'tools/patches' / REG_PATCHES[1]
            upstream = offline_reg_c(original.read_text(encoding='utf-8'))
            origin = 'offline upstream hunk context'

        patches = sorted((ROOT / 'patches/ath12kwifi').glob('*.patch'))
        if not {f'{n:04d}' for n in range(1, 9)} <= {p.name.split('-')[0] for p in patches}:
            sys.exit('Expected Ath12kWifi device patches 0001..0008')
        for p in patches:
            subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', str(p)], cwd=stage, check=True)

        abi_h = (stage / 'include/nw_abi.h').read_text(encoding='utf-8')
        assert 'uint8_t ie[1536];' in abi_h
        mainline_c = (stage / 'src/nw_mainline.c').read_text(encoding='utf-8')
        assert 'while (kept + 2 <= limit && kept + 2 + ies->data[kept + 1] <= limit)' in mainline_c

        reg_stage = Path(tmp) / 'reg-stage'
        reg_stage.mkdir()
        source = reg_stage / 'reg.c'
        source.write_bytes(upstream.encode('utf-8'))
        for patch in reg_series(stage):
            subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', '-p1', '--include=reg.c', str(patch)],
                           cwd=reg_stage, check=True)
        harness = build_harness(upstream, source.read_text(encoding='utf-8'))
        print(f'PASS: 0005 + 0008 applied to reg.c ({origin})', flush=True)

    c_src = args.work_dir / 'ath12k-reg-5ghz.c'
    c_src.write_text(harness, encoding='utf-8')
    exe = c_src.with_suffix('.exe' if sys.platform == 'win32' else '')
    flags = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']
    subprocess.run([args.cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', *flags, str(c_src), '-o', str(exe)], check=True)
    subprocess.run([str(exe.resolve())], check=True)


if __name__ == '__main__':
    main()
