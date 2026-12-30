// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host unit tests for WifiProtocol.h (synthesized current-network RSN IE, PHY caps, clean IE TLV).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "WifiProtocol.h"

int main(void) {
  const uint8_t ssid[] = "TestWpa2Net";
  const uint8_t bssid[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  struct sheng_wifi_scan_result r;

  // 1. Keyed fallback synthesis MUST emit Privacy=1 AND a valid 22-byte WPA2-PSK AES-CCMP RSN IE
  //    (never empty IEs, which CoreWiFi parses as WEP / "Weak Security").
  wifi_proto_synthesize_current_network(&r, ssid, (uint8_t)(sizeof(ssid) - 1u), bssid,
                                        5180u, -52, true, 1000000000ULL,
                                        SHENG_WIFI_SCAN_RESULT_BYTES);
  assert(r.version == 1u);
  assert(r.ch.channel == 36u);
  assert((r.ch.flags & SHENG_WIFI_CHANNEL_5GHZ) != 0u);
  assert(r.capability == 0x0011u);
  assert(r.ssid_length == sizeof(ssid) - 1u);
  assert(memcmp(r.ssid, ssid, r.ssid_length) == 0);
  assert(memcmp(r.bssid, bssid, 6u) == 0);
  assert(r.elements_length == 22u);
  assert(r.elements[0] == 0x30u);  // RSN IE tag
  assert(r.elements[1] == 0x14u);  // 20-byte body
  assert(r.elements[2] == 0x01u && r.elements[3] == 0x00u);  // RSN version 1
  // Group cipher CCMP (00:0f:ac:04), pairwise CCMP (00:0f:ac:04), AKM PSK (00:0f:ac:02).
  assert(r.elements[4] == 0x00u && r.elements[5] == 0x0fu && r.elements[6] == 0xacu && r.elements[7] == 0x04u);
  assert(r.elements[8] == 0x01u && r.elements[9] == 0x00u);
  assert(r.elements[10] == 0x00u && r.elements[11] == 0x0fu && r.elements[12] == 0xacu && r.elements[13] == 0x04u);
  assert(r.elements[14] == 0x01u && r.elements[15] == 0x00u);
  assert(r.elements[16] == 0x00u && r.elements[17] == 0x0fu && r.elements[18] == 0xacu && r.elements[19] == 0x02u);
  assert(wifi_proto_clean_ie_len(r.elements, r.elements_length, r.elements_length) == 22u);

  // 2. Open network synthesis emits Privacy=0 and 0 IE bytes.
  wifi_proto_synthesize_current_network(&r, ssid, (uint8_t)(sizeof(ssid) - 1u), bssid,
                                        2437u, -64, false, 2000000000ULL,
                                        SHENG_WIFI_SCAN_RESULT_BYTES);
  assert(r.ch.channel == 6u);
  assert((r.ch.flags & SHENG_WIFI_CHANNEL_2GHZ) != 0u);
  assert(r.capability == 0x0001u);
  assert(r.elements_length == 0u);

  // 3. Short caller buffer clips elements cleanly without OOB.
  wifi_proto_synthesize_current_network(&r, ssid, (uint8_t)(sizeof(ssid) - 1u), bssid,
                                        5180u, -52, true, 3000000000ULL,
                                        SHENG_WIFI_SCAN_ELEMENTS);
  assert(r.elements_length == 0u);

  // 4. Clean IE length drops torn trailing TLV.
  const uint8_t torn[25] = {
    0x30u, 0x14u, 0x01u, 0x00u, 0x00u, 0x0fu, 0xacu, 0x04u,
    0x01u, 0x00u, 0x00u, 0x0fu, 0xacu, 0x04u, 0x01u, 0x00u,
    0x00u, 0x0fu, 0xacu, 0x02u, 0x00u, 0x00u,
    0xddu, 0x10u, 0x00u  // truncated vendor IE claiming 16 bytes
  };
  assert(wifi_proto_clean_ie_len(torn, sizeof(torn), sizeof(torn)) == 22u);

  puts("wifi_protocol_host: PASS (RSN IE synthesis, open synthesis, short buffer, TLV clipping)");
  return 0;
}
