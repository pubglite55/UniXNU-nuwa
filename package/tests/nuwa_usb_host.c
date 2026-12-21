/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests of the pure PS5169 retimer board/DT gate (package/NuwaUsbRetimerCore.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaUsbRetimerCore.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static struct NuwaUsbRetimerSignals base_signals(void)
{
    struct NuwaUsbRetimerSignals s;
    memset(&s, 0, sizeof s);
    s.bootRetimer = -1;
    return s;
}

int main(void)
{
    CHECK(kNuwaUsbRetimerAllow == 0 && kNuwaUsbRetimerDenyUsb2Only == 1 &&
          kNuwaUsbRetimerDenyBoardNuwa == 2 && kNuwaUsbRetimerDenyNfcAt0x28 == 3 &&
          kNuwaUsbRetimerDenySbuUartGpio7 == 4 && kNuwaUsbRetimerDenyBootArg == 5);

    /* Unknown/legacy board with no conflict markers keeps the PS5169 path. */
    struct NuwaUsbRetimerSignals s = base_signals();
    CHECK(nuwa_usb_retimer_allowed(&s));
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerAllow);
    s.hasPs5169 = true;
    CHECK(nuwa_usb_retimer_allowed(&s));
    CHECK(nuwa_usb_retimer_decision(NULL) == kNuwaUsbRetimerAllow);

    /* sheng-like board (explicit PS5169, no NFC/SBU conflict) preserves PS5169. */
    s = base_signals();
    s.hasPs5169 = true;
    CHECK(nuwa_usb_retimer_allowed(&s));

    /* nuwa DTB compatible/model disables PS5169 even when compiled without NUWA_USB2_ONLY. */
    s = base_signals();
    s.boardNuwa = true;
    CHECK(!nuwa_usb_retimer_allowed(&s));
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyBoardNuwa);

    /* Conflict markers alone disable PS5169 on any board. */
    s = base_signals();
    s.hasNfcAt0x28 = true;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyNfcAt0x28);
    s = base_signals();
    s.hasSbuUartGpio7 = true;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenySbuUartGpio7);

    /* Build-time USB2-only is always denied, even with bootRetimer=1. */
    s = base_signals();
    s.usb2Only = true;
    s.bootRetimer = 1;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyUsb2Only);

    /* Explicit usb-retimer=0 disables PS5169 on an otherwise legacy board. */
    s = base_signals();
    s.bootRetimer = 0;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyBootArg);
    s.bootRetimer = 1;
    CHECK(nuwa_usb_retimer_allowed(&s));

    /* Explicit PS5169 marker cannot override nuwa/NFC/SBU conflict denials. */
    s = base_signals();
    s.hasPs5169 = true;
    s.boardNuwa = true;
    s.bootRetimer = 1;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyBoardNuwa);
    s = base_signals();
    s.hasPs5169 = true;
    s.hasNfcAt0x28 = true;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenyNfcAt0x28);
    s = base_signals();
    s.hasPs5169 = true;
    s.hasSbuUartGpio7 = true;
    CHECK(nuwa_usb_retimer_decision(&s) == kNuwaUsbRetimerDenySbuUartGpio7);

    /* DT property token matching follows NUL-separated compatible/model/pins strings. */
    const char compat[] = "xiaomi,nuwa\0qcom,sm8550\0";
    CHECK(nuwa_usb_dt_token_match(compat, (unsigned)(sizeof compat - 1), "xiaomi,nuwa"));
    CHECK(nuwa_usb_dt_token_match(compat, (unsigned)(sizeof compat - 1), "qcom,sm8550"));
    CHECK(!nuwa_usb_dt_token_match(compat, (unsigned)(sizeof compat - 1), "xiaomi,nuwa-extra"));
    CHECK(!nuwa_usb_dt_token_match(compat, (unsigned)(sizeof compat - 1), "nuwa"));
    const char pins[] = "gpio7\0";
    CHECK(nuwa_usb_dt_token_match(pins, (unsigned)(sizeof pins - 1), "gpio7"));
    CHECK(!nuwa_usb_dt_token_match(pins, (unsigned)(sizeof pins - 1), "gpio70"));
    CHECK(!nuwa_usb_dt_token_match(NULL, 0, "gpio7"));
    CHECK(!nuwa_usb_dt_token_match(pins, (unsigned)(sizeof pins - 1), ""));
    /* Truncated data without trailing NUL still matches the complete token. */
    CHECK(nuwa_usb_dt_token_match("gpio7", 5, "gpio7"));

    printf("PASS nuwa usb retimer: %u checks\n", checks);
    return 0;
}
