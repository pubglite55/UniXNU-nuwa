/* SPDX-License-Identifier: BSD-2-Clause-Patent */
static void mvFormatCalls(uint8_t *calls,unsigned sub) {
    // QMI VOICE All Call Status TLV 1 has seven bytes per call. Apply the
    // compatibility convention only to ordinary LTE (4) / NR (8) voice-over-IP (2).
    // Emergency, supplementary, non-LTE and other call types keep their fields.
    for (unsigned i = 0; i < calls[0]; ++i) {
        auto *call = calls + 1 + 7 * i;
        if (call[2] != 2 || (call[4] != 4 && call[4] != 8)) continue;
        call[2] = 0;
        call[4] = 2;
        ++native_xigua_call_ui[sub];
    }
}
