/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure board/DT policy for the QcomDwc3 PS5169 SuperSpeed retimer.
 *
 * On Xiaomi 13 Pro (nuwa) the PS5169 assumptions conflict with real hardware:
 *   - i2c@a80000 address 0x28 is NXP SN-NCI NFC (qcom,sn-nci), not a PS5169;
 *   - TLMM GPIO7 is sbu_uart_en for Type-C audio, not the retimer reset.
 * Boards that require PS5169 (e.g. sheng) must keep the existing retimer path.
 * This header has no IOKit dependency so host tests can exercise every input.
 */
#ifndef NUWA_USB_RETIMER_CORE_H
#define NUWA_USB_RETIMER_CORE_H

#include <stdbool.h>
#include <stdint.h>

enum NuwaUsbRetimerDecision {
    kNuwaUsbRetimerAllow = 0,
    kNuwaUsbRetimerDenyUsb2Only,
    kNuwaUsbRetimerDenyBoardNuwa,
    kNuwaUsbRetimerDenyNfcAt0x28,
    kNuwaUsbRetimerDenySbuUartGpio7,
    kNuwaUsbRetimerDenyBootArg,
};

struct NuwaUsbRetimerSignals {
    bool usb2Only;         /* build compiled with NUWA_USB2_ONLY */
    bool boardNuwa;        /* DT compatible/model identifies xiaomi,nuwa */
    bool hasPs5169;        /* reserved explicit DT marker; default allow already preserves PS5169 boards */
    bool hasNfcAt0x28;     /* DT qcom,sn-nci at i2c@a80000@0x28 */
    bool hasSbuUartGpio7;  /* DT sbu_uart_en pinmux uses gpio7 */
    int bootRetimer;       /* -1 unspecified, 0 usb-retimer=0, 1 usb-retimer=1 */
};

/* Exact NUL-separated token match used for DT compatible/model/pins properties. */
static inline bool nuwa_usb_dt_token_match(const char *data, unsigned length, const char *token)
{
    if (!data || !token || !token[0])
        return false;
    unsigned tokenLen = 0;
    while (token[tokenLen])
        ++tokenLen;
    unsigned i = 0;
    while (i < length) {
        const unsigned start = i;
        while (i < length && data[i] != '\0')
            ++i;
        const unsigned tokenLength = i - start;
        if (tokenLength == tokenLen) {
            unsigned k = 0;
            while (k < tokenLen && data[start + k] == token[k])
                ++k;
            if (k == tokenLen)
                return true;
        }
        if (i < length)
            ++i;
    }
    return false;
}

static inline int nuwa_usb_retimer_decision(const struct NuwaUsbRetimerSignals *signals)
{
    if (!signals)
        return kNuwaUsbRetimerAllow;
    if (signals->usb2Only)
        return kNuwaUsbRetimerDenyUsb2Only;
    if (signals->bootRetimer == 0)
        return kNuwaUsbRetimerDenyBootArg;
    if (signals->boardNuwa)
        return kNuwaUsbRetimerDenyBoardNuwa;
    if (signals->hasNfcAt0x28)
        return kNuwaUsbRetimerDenyNfcAt0x28;
    if (signals->hasSbuUartGpio7)
        return kNuwaUsbRetimerDenySbuUartGpio7;
    /* Unknown boards keep the historical PS5169 path; an explicit PS5169 marker is
     * informational and does not override the nuwa/NFC/SBU conflict denials above. */
    (void)signals->hasPs5169;
    return kNuwaUsbRetimerAllow;
}

static inline bool nuwa_usb_retimer_allowed(const struct NuwaUsbRetimerSignals *signals)
{
    return nuwa_usb_retimer_decision(signals) == kNuwaUsbRetimerAllow;
}

#endif
