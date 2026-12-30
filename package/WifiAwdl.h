/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Kernel entry points for software AWDL (awdl0). */
#ifndef SHENG_WIFI_AWDL_H
#define SHENG_WIFI_AWDL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void sheng_wifi_awdl_start(const uint8_t primary_mac[6]);
void sheng_wifi_awdl_sleep_quiesce(void);
void sheng_wifi_awdl_radio_power(int on);
void sheng_wifi_awdl_panel_power(int on);
void sheng_wifi_display_start(void);
void sheng_wifi_sleep_radio(int sleeping);

#ifdef __cplusplus
}
#endif

#endif /* SHENG_WIFI_AWDL_H */
