#!/usr/bin/env python3
"""Verify Ath12kWifi patch stack (0001..0006), 5 GHz regd range fix, and BSS IE TLV clipping."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <assert.h>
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

struct freq_range { u32 start_freq, end_freq; };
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
    struct ath12k_wmi_hal_reg_capabilities_ext_arg hal_reg_cap[4];
    struct freq_range reg_freq_2ghz, reg_freq_5ghz, reg_freq_6ghz;
};
struct ath12k {
    struct ath12k_base *ab;
    struct ath12k_pdev *pdev;
    u32 pdev_idx;
    bool supports_6ghz;
    struct freq_range freq_range;
};

static void ath12k_mac_update_freq_range(struct ath12k *ar, u32 freq_low, u32 freq_high) {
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

static void run_upstream_buggy(struct ath12k *ar) {
    struct ath12k_base *ab = ar->ab;
    u32 supported_bands = ar->pdev->cap.supported_bands;
    struct ath12k_wmi_hal_reg_capabilities_ext_arg *reg_cap = &ab->hal_reg_cap[ar->pdev_idx];
    u32 phy_id, freq_low, freq_high;
    ar->freq_range.start_freq = 0;
    ar->freq_range.end_freq = 0;
    if (supported_bands & WMI_HOST_WLAN_2GHZ_CAP) {
        if (ab->hw_params->single_pdev_only) {
            phy_id = ar->pdev->cap.band[WMI_HOST_WLAN_2GHZ_CAP].phy_id;
            reg_cap = &ab->hal_reg_cap[phy_id];
        }
        freq_low = max(reg_cap->low_2ghz_chan, ab->reg_freq_2ghz.start_freq);
        freq_high = min(reg_cap->high_2ghz_chan, ab->reg_freq_2ghz.end_freq);
        ath12k_mac_update_freq_range(ar, freq_low, freq_high);
    }
    if (supported_bands & WMI_HOST_WLAN_5GHZ_CAP && !ar->supports_6ghz) {
        if (ab->hw_params->single_pdev_only) {
            phy_id = ar->pdev->cap.band[WMI_HOST_WLAN_5GHZ_CAP].phy_id;
            reg_cap = &ab->hal_reg_cap[phy_id];
        }
        freq_low = max(reg_cap->low_5ghz_chan, ab->reg_freq_5ghz.start_freq);
        freq_high = min(reg_cap->high_5ghz_chan, ab->reg_freq_5ghz.end_freq);
        ath12k_mac_update_freq_range(ar, freq_low, freq_high);
    }
    if (supported_bands & WMI_HOST_WLAN_5GHZ_CAP && ar->supports_6ghz) {
        freq_low = max(reg_cap->low_5ghz_chan, ab->reg_freq_6ghz.start_freq);
        freq_high = min(reg_cap->high_5ghz_chan, ab->reg_freq_6ghz.end_freq);
        ath12k_mac_update_freq_range(ar, freq_low, freq_high);
    }
}

static void run_patched(struct ath12k *ar) {
    struct ath12k_base *ab = ar->ab;
    u32 supported_bands = ar->pdev->cap.supported_bands;
    struct ath12k_wmi_hal_reg_capabilities_ext_arg *reg_cap = &ab->hal_reg_cap[ar->pdev_idx];
    u32 phy_id, freq_low, freq_high;
    ar->freq_range.start_freq = 0;
    ar->freq_range.end_freq = 0;
    PATCHED_BODY
}

static size_t clip_ie_tlv(const u8 *data, size_t len, size_t cap) {
    size_t kept = 0, limit = len < cap ? len : cap;
    while (kept + 2 <= limit && kept + 2 + data[kept + 1] <= limit)
        kept += 2 + data[kept + 1];
    return kept;
}

int main(void) {
    /* 1. WCN7850 single_pdev_only, shared phy_id=0, CN regd (no 6 GHz). */
    const struct ath12k_hw_params single = { .single_pdev_only = true };
    struct ath12k_base ab = {
        .hw_params = &single,
        .hal_reg_cap = {
            [0] = { 2402, 2494, 4910, 7125 },
        },
        .reg_freq_2ghz = { 2402, 2482 },
        .reg_freq_5ghz = { 5170, 5835 },
        .reg_freq_6ghz = { 0, 0 },
    };
    struct ath12k_pdev pdev = {
        .cap = {
            .supported_bands = WMI_HOST_WLAN_2GHZ_CAP | WMI_HOST_WLAN_5GHZ_CAP,
            .band = { [NL80211_BAND_2GHZ] = { 0 }, [NL80211_BAND_5GHZ] = { 0 } },
        },
    };
    struct ath12k ar = { .ab = &ab, .pdev = &pdev, .pdev_idx = 0, .supports_6ghz = true };

    /* Negative: upstream drops 5 GHz completely in CN. */
    run_upstream_buggy(&ar);
    assert(chan_in_range(&ar, 2412) && !chan_in_range(&ar, 5180) && !chan_in_range(&ar, 5745));

    /* Positive: patched keeps 2.4 GHz + 5 GHz (5180..5825). */
    run_patched(&ar);
    assert(KHZ_TO_MHZ(ar.freq_range.start_freq) == 2402 && KHZ_TO_MHZ(ar.freq_range.end_freq) == 5835);
    assert(chan_in_range(&ar, 2412) && chan_in_range(&ar, 5180) && chan_in_range(&ar, 5260) && chan_in_range(&ar, 5745) && chan_in_range(&ar, 5825));

    /* 2. WCN7850 single_pdev_only with split phy_id=0 (2G) and phy_id=1 (5G+6G). */
    ab.hal_reg_cap[0] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 2402, 2494, 0, 0 };
    ab.hal_reg_cap[1] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 4910, 7125 };
    pdev.cap.band[NL80211_BAND_2GHZ].phy_id = 0;
    pdev.cap.band[NL80211_BAND_5GHZ].phy_id = 1;
    /* Upstream indexed band[WMI_HOST_WLAN_2GHZ_CAP=1] -> phy_id=1 (2G=0..0!), wiping even 2G! */
    run_upstream_buggy(&ar);
    assert(ar.freq_range.start_freq == 0 && ar.freq_range.end_freq == 0);
    /* Patched CN: 2402..5835. */
    run_patched(&ar);
    assert(KHZ_TO_MHZ(ar.freq_range.start_freq) == 2402 && KHZ_TO_MHZ(ar.freq_range.end_freq) == 5835);
    /* Patched US (with 6 GHz): 2402..7125. */
    ab.reg_freq_6ghz = (struct freq_range){ 5925, 7125 };
    run_patched(&ar);
    assert(KHZ_TO_MHZ(ar.freq_range.start_freq) == 2402 && KHZ_TO_MHZ(ar.freq_range.end_freq) == 7125);
    assert(chan_in_range(&ar, 5180) && chan_in_range(&ar, 6115));

    /* 3. Multi-pdev chip keeps 5 GHz and 6 GHz pdevs isolated. */
    const struct ath12k_hw_params multi = { .single_pdev_only = false };
    ab.hw_params = &multi;
    ab.hal_reg_cap[0] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 5150, 5895 };
    ab.hal_reg_cap[1] = (struct ath12k_wmi_hal_reg_capabilities_ext_arg){ 0, 0, 5925, 7125 };
    pdev.cap.supported_bands = WMI_HOST_WLAN_5GHZ_CAP;
    ar.pdev_idx = 0; ar.supports_6ghz = false;
    run_patched(&ar);
    assert(KHZ_TO_MHZ(ar.freq_range.start_freq) == 5170 && KHZ_TO_MHZ(ar.freq_range.end_freq) == 5835);
    ar.pdev_idx = 1; ar.supports_6ghz = true;
    run_patched(&ar);
    assert(KHZ_TO_MHZ(ar.freq_range.start_freq) == 5925 && KHZ_TO_MHZ(ar.freq_range.end_freq) == 7125);
    ab.reg_freq_6ghz = (struct freq_range){ 0, 0 };
    run_patched(&ar);
    assert(ar.freq_range.start_freq == 0 && ar.freq_range.end_freq == 0);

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
    puts("PASS: ath12k 5 GHz regd range (single_pdev_only CN/US + multi-pdev) and 1536B TLV IE clipping");
    return 0;
}
'''


def extract_patched_reg_body(patch_text: str) -> str:
    body_lines = []
    in_hunk = False
    for line in patch_text.splitlines():
        if line.startswith('@@'):
            in_hunk = True
            continue
        if not in_hunk:
            continue
        if line.startswith('--- ') or line.startswith('+++ '):
            continue
        if line.startswith('-'):
            continue
        if line.startswith('+') or line.startswith(' '):
            raw = line[1:]
            if '/* If one of the radios' in raw:
                break
            body_lines.append(raw)
    return '\n'.join(body_lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work-dir', type=Path, required=True)
    parser.add_argument('--cc', default='clang')
    parser.add_argument('--reg-c', type=Path, default=None, help='Optional upstream Linux v7.0.14 reg.c for exact patch check')
    args = parser.parse_args()

    args.work_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / 'ath12k'
        stage.mkdir()
        tar = subprocess.run(['git', '-c', 'core.autocrlf=false', '-C', str(ROOT / 'drivers/Ath12kWifi'), 'archive', '--format=tar', 'HEAD'],
                             check=True, capture_output=True)
        subprocess.run(['tar', '-xf', '-', '-C', str(stage)], input=tar.stdout, check=True)
        patches = sorted((ROOT / 'patches/ath12kwifi').glob('*.patch'))
        assert len(patches) >= 6, f'expected >=6 ath12kwifi patches, found {len(patches)}'
        for p in patches:
            subprocess.run(['git', 'apply', str(p)], cwd=stage, check=True)

        reg_patch = stage / 'tools/patches/ath12k-reg-5ghz-range.patch'
        assert reg_patch.is_file(), '0005 did not create tools/patches/ath12k-reg-5ghz-range.patch'
        apply_py = (stage / 'tools/apply-ath12k-patches.py').read_text(encoding='utf-8')
        assert '"ath12k-reg-5ghz-range.patch"' in apply_py
        abi_h = (stage / 'include/nw_abi.h').read_text(encoding='utf-8')
        assert 'uint8_t ie[1536];' in abi_h
        mainline_c = (stage / 'src/nw_mainline.c').read_text(encoding='utf-8')
        assert 'while (kept + 2 <= limit && kept + 2 + ies->data[kept + 1] <= limit)' in mainline_c

        if args.reg_c and args.reg_c.is_file():
            reg_stage = Path(tmp) / 'reg-stage'
            reg_stage.mkdir()
            (reg_stage / 'reg.c').write_bytes(args.reg_c.read_bytes())
            subprocess.run(['git', 'apply', '--check', '-p1', str(reg_patch)], cwd=reg_stage, check=True)
            print('PASS: ath12k-reg-5ghz-range.patch applies cleanly with zero fuzz to Linux v7.0.14 reg.c')

        body = extract_patched_reg_body(reg_patch.read_text(encoding='utf-8'))
        assert 'NL80211_BAND_2GHZ' in body and 'NL80211_BAND_5GHZ' in body and 'single_pdev_only' in body

    c_src = args.work_dir / 'ath12k-reg-5ghz.c'
    c_src.write_text(HARNESS.replace('PATCHED_BODY', body), encoding='utf-8')
    exe = c_src.with_suffix('.exe' if sys.platform == 'win32' else '')
    flags = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']
    subprocess.run([args.cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', *flags, str(c_src), '-o', str(exe)], check=True)
    subprocess.run([str(exe.resolve())], check=True)


if __name__ == '__main__':
    main()
