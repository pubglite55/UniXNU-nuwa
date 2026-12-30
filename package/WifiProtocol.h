// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Apple80211 PHY mode, scan cooldown, and current-network synthesis helpers for WifiNet.cpp.
// Pure, freestanding C11/C++17 helpers so host tests validate exact logic without kernel headers.
#ifndef NUWA_WIFI_PROTOCOL_H
#define NUWA_WIFI_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif
#include "WifiScan.h"
#include "WifiScanResult.h"

#ifdef __cplusplus
extern "C" {
#endif

// Standard Apple80211 PHY mode bitmask values.
enum WifiApplePhyMode {
  WIFI_PHY_NONE = 0x0u,
  WIFI_PHY_11A  = 0x2u,
  WIFI_PHY_11B  = 0x4u,
  WIFI_PHY_11G  = 0x8u,
  WIFI_PHY_11N  = 0x10u,
  WIFI_PHY_11AC = 0x20u,
  WIFI_PHY_11AX = 0x40u,
  WIFI_PHY_SUPPORTED_MASK = 0x1u | 0x2u | 0x4u | 0x8u | 0x10u | 0x20u | 0x40u,
};

// Minimum cooldown between back-to-back WCN7850 on-air hardware scans (ms).
// Prevents WCN7850 "received scan start failure event" when wifid fires a 5 GHz
// batch immediately (~28 ms) after a 2.4 GHz batch completes.
#define NUWA_WIFI_SCAN_COOLDOWN_MS 80u

static inline uint32_t wifi_proto_scan_cooldown_ms(uint64_t last_hw_scan_done_ms, uint64_t now_ms,
                                                   uint32_t min_gap_ms) {
  if (!last_hw_scan_done_ms || now_ms < last_hw_scan_done_ms) return 0u;
  const uint64_t elapsed = now_ms - last_hw_scan_done_ms;
  return elapsed >= min_gap_ms ? 0u : (uint32_t)(min_gap_ms - elapsed);
}

static inline void wifi_proto_fill_channel(struct sheng_wifi_channel *c, uint32_t mhz) {
  c->version = 1u;
  if (mhz >= 5005u && mhz <= 5980u) {
    c->channel = (mhz - 5000u) / 5u;
    c->flags = 0x2u | SHENG_WIFI_CHANNEL_5GHZ;
  } else if (mhz == 2484u) {
    c->channel = 14u;
    c->flags = 0x2u | SHENG_WIFI_CHANNEL_2GHZ;
  } else if (mhz >= 2412u && mhz <= 2472u) {
    c->channel = (mhz - 2407u) / 5u;
    c->flags = 0x2u | SHENG_WIFI_CHANNEL_2GHZ;
  } else {
    c->channel = 0u;
    c->flags = 0u;
  }
}

static inline uint16_t wifi_proto_snr_from_rssi(int32_t rssi_dbm, int32_t noise_dbm) {
  if (rssi_dbm >= 0 || rssi_dbm <= noise_dbm) return 0u;
  const int32_t diff = rssi_dbm - noise_dbm;
  return (uint16_t)(diff > 95 ? 95 : diff);
}

// Return the longest complete 802.11 IE TLV prefix fitting within both ie_len and max_bytes.
// Prevents delivering a torn trailing TLV to CoreWiFi when a Wi-Fi 6/7 beacon is clipped.
static inline size_t wifi_proto_clean_ie_len(const uint8_t *ie, size_t ie_len, size_t max_bytes) {
  if (!ie) return 0u;
  const size_t limit = ie_len < max_bytes ? ie_len : max_bytes;
  size_t kept = 0u;
  while (kept + 2u <= limit) {
    const size_t step = 2u + (size_t)ie[kept + 1u];
    if (kept + step > limit) break;
    kept += step;
  }
  return kept;
}

// Parse standard 802.11 HT (45), VHT (191), and HE (255 ext 35) capability IEs from a beacon/probe-response.
static inline uint32_t wifi_proto_detect_ie_phy_caps(const uint8_t *ie, size_t ie_len) {
  if (!ie) return WIFI_PHY_NONE;
  uint32_t caps = WIFI_PHY_NONE;
  for (size_t o = 0; o + 2u <= ie_len; ) {
    const uint8_t id = ie[o];
    const uint8_t len = ie[o + 1u];
    if (o + 2u + len > ie_len) break;
    if (id == 45u && len >= 26u) {
      caps |= WIFI_PHY_11N;
    } else if (id == 191u && len >= 12u) {
      caps |= WIFI_PHY_11AC;
    } else if (id == 255u && len >= 2u && ie[o + 2u] == 35u) {
      caps |= WIFI_PHY_11AX;
    }
    o += 2u + len;
  }
  return caps;
}

static inline uint32_t wifi_proto_active_phy_mode(bool connected, uint32_t freq_mhz, uint32_t tx_rate_100kbps,
                                                  uint32_t ap_phy_caps) {
  if (!connected) return WIFI_PHY_NONE;
  // 802.11ax (Wi-Fi 6): HE capability advertised by AP, or live PHY rate above 2x2 80 MHz 11ac (866.7 Mbps).
  if ((ap_phy_caps & WIFI_PHY_11AX) || tx_rate_100kbps >= 8670u) return WIFI_PHY_11AX;
  if (freq_mhz >= 4900u) {
    if ((ap_phy_caps & WIFI_PHY_11AC) || tx_rate_100kbps >= 1500u) return WIFI_PHY_11AC;
    if ((ap_phy_caps & WIFI_PHY_11N) || tx_rate_100kbps > 540u || ap_phy_caps == WIFI_PHY_NONE) return WIFI_PHY_11N;
    return WIFI_PHY_11A;
  }
  if ((ap_phy_caps & WIFI_PHY_11N) || tx_rate_100kbps > 540u || ap_phy_caps == WIFI_PHY_NONE) return WIFI_PHY_11N;
  return WIFI_PHY_11G;
}

static inline uint64_t wifi_proto_link_baudrate_bps(bool connected, uint32_t tx_rate_100kbps, uint32_t active_phy_mode) {
  if (!connected) return 54000000ull;
  if (tx_rate_100kbps > 0u) return (uint64_t)tx_rate_100kbps * 100000ull;
  switch (active_phy_mode) {
    case WIFI_PHY_11AX: return 1200000000ull;
    case WIFI_PHY_11AC: return 866700000ull;
    case WIFI_PHY_11N:  return 150000000ull;
    default:            return 54000000ull;
  }
}

// Synthesize a minimal valid Apple80211 scan_result from live station status when the
// connected AP is no longer in the live scan cache (e.g. after cache clear or eviction).
static inline void wifi_proto_synthesize_current_network(struct sheng_wifi_scan_result *r,
                                                         const uint8_t *ssid, uint8_t ssid_len,
                                                         const uint8_t bssid[6], uint32_t freq_mhz,
                                                         int32_t signal_dbm, bool keyed, uint64_t now_ns,
                                                         uint32_t request_bytes) {
  memset(r, 0, sizeof(*r));
  r->version = 1u;
  wifi_proto_fill_channel(&r->ch, freq_mhz);
  r->noise_known = 1u;
  r->noise = -95;
  r->rssi = (int16_t)(signal_dbm < 0 ? signal_dbm : -60);
  r->snr = (int16_t)wifi_proto_snr_from_rssi(r->rssi, -95);
  r->beacon_interval = 100u;
  r->capability = (uint16_t)(0x0001u | (keyed ? 0x0010u : 0x0000u));  // ESS [+ Privacy]
  if (bssid) memcpy(r->bssid, bssid, 6u);
  const uint8_t sl = ssid && ssid_len <= 32u ? ssid_len : 0u;
  r->ssid_length = sl;
  if (sl) memcpy(r->ssid, ssid, sl);
  // Standard 22-byte WPA2-PSK AES-CCMP RSN IE (ID 0x30, len 20: version 1, group CCMP,
  // 1 pairwise CCMP, 1 AKM PSK, caps 0x0000). Emitting Privacy=1 with an empty IE makes
  // CoreWiFi classify the network as WEP ("Weak Security" / security=0x15) on fallback.
  static const uint8_t kWpa2PskRsnIe[22] = {
    0x30u, 0x14u, 0x01u, 0x00u,
    0x00u, 0x0fu, 0xacu, 0x04u,
    0x01u, 0x00u, 0x00u, 0x0fu, 0xacu, 0x04u,
    0x01u, 0x00u, 0x00u, 0x0fu, 0xacu, 0x02u,
    0x00u, 0x00u,
  };
  static const uint8_t kEmptyIe[1] = {0};
  if (keyed) {
    sheng_wifi_scan_result_stamp(r, kWpa2PskRsnIe, sizeof(kWpa2PskRsnIe), 0u, now_ns, request_bytes);
  } else {
    sheng_wifi_scan_result_stamp(r, kEmptyIe, 0u, 0u, now_ns, request_bytes);
  }
}

#ifdef __cplusplus
}
#endif

#endif  // NUWA_WIFI_PROTOCOL_H
