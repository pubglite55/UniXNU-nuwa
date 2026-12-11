/* SPDX-License-Identifier: MIT
 * Xiaomi 13 Pro (nuwa, SM8550) board glue for QcomXnuUsbDebug.
 *
 * Supplies the board-owned hooks referenced by QcomXnuUsbDebug.c without
 * introducing unresolved weak imports on arm64e PAC links:
 *   - qcom_reset_request(mode): verified SM8550 PSCI SYSTEM_RESET SMC conduit.
 *   - fuxi_audio_diag_run / fuxi_audio_diag_resources / fuxi_modem_diag_resources:
 *     refuse unimplemented audio/modem diagnostic ladder steps cleanly.
 */
#include <stdint.h>

int qcom_reset_request(int mode);
int fuxi_audio_diag_run(unsigned int step);
unsigned int fuxi_audio_diag_resources(void);
unsigned int fuxi_modem_diag_resources(void);

int
qcom_reset_request(int mode)
{
    (void)mode;
    __asm__ volatile(
        "msr daifset, #15\n"
        "movz w0, #9\n"
        "movk w0, #0x8400, lsl #16\n"
        "mov x1, xzr\n"
        "mov x2, xzr\n"
        "mov x3, xzr\n"
        "dsb sy\n"
        "smc #0\n"
        ::: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
            "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
            "x16", "x17", "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}

int
fuxi_audio_diag_run(unsigned int step)
{
    (void)step;
    return -1; /* SXNU_DIAG_REFUSED */
}

unsigned int
fuxi_audio_diag_resources(void)
{
    return 0u;
}

unsigned int
fuxi_modem_diag_resources(void)
{
    return 0u;
}
