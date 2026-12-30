// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the SM8550 MDSS/DPU 9.0 INTF_1_TEAR VBlank IRQ constants and
// Samsung E6 DCS standby/wakeup commands in package/NuwaPanelCore.h.
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "../NuwaPanelCore.h"

static unsigned checks;

#define CHECK(x) do { \
    if (!(x)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        std::exit(1); \
    } \
    ++checks; \
} while (0)

static void test_registers(void)
{
    using namespace nuwa_panel;
    CHECK(kMdssBase == 0x0ae00000ull);
    CHECK(kMdssSize == 0x2000u);
    CHECK(kMdssHwIntrStatus == 0x010u);
    CHECK(kMdssIntrMdpBit == (1u << 0));
    CHECK(kMdpIntrEnOff == 0x1010u);
    CHECK(kMdpIntrClearOff == 0x1018u);
    CHECK(kIntf1Base == 0x0ae36000ull);
    CHECK(kIntf1Bytes == 0x1000u);
    CHECK(kIntf1TearIntrEn == 0x800u);
    CHECK(kIntf1TearIntrStatus == 0x804u);
    CHECK(kIntf1TearIntrClear == 0x808u);
    CHECK(kIntf1TearRdPtrBit == (1u << 2));
    CHECK(kMdssGicIntid == 32u + 83u);
    CHECK(kMdssGicIntid == 115u);
    CHECK(kDsiStatus == 0x008u);
    CHECK(kDsiDmaSchedule == 0x390u);
    CHECK(kDsiIntStatusBits == 0x55115501u);
    CHECK(kPanelMinLevel == 4u);
    CHECK(kPanelMaxLevel == 0x7ffu);
    CHECK(kPanelDefaultLevel == 0x280u);
    // GIC_SPI 83 -> INTID 32+83; MDP tear physical page = MDP base 0x0ae01000 + 0x35800 = 0x0ae36800.
    CHECK(kIntf1Base + kIntf1TearIntrEn == 0x0ae36800ull);
    CHECK(kMdssBase + kMdssHwIntrStatus == 0x0ae00010ull);
    CHECK(kMdssBase + kMdpIntrEnOff == 0x0ae01010ull);
    CHECK(kMdssBase + kMdpIntrClearOff == 0x0ae01018ull);
}

static void test_irq_helpers(void)
{
    using namespace nuwa_panel;
    CHECK(!mdssStatusIsMdp(0u));
    CHECK(mdssStatusIsMdp(kMdssIntrMdpBit));
    CHECK(mdssStatusIsMdp(kMdssIntrMdpBit | (1u << 4)));
    CHECK(!mdssStatusIsMdp(kMdssIntrMdpBit << 1));

    CHECK(!tearStatusSawEvent(0u));
    CHECK(tearStatusSawEvent(kIntf1TearRdPtrBit));
    CHECK(tearStatusSawEvent(kIntf1TearRdPtrBit | 0x101u));
    CHECK(!tearStatusSawEvent(~kIntf1TearRdPtrBit));

    CHECK(tearIrqEnableBits(0u, true) == kIntf1TearRdPtrBit);
    CHECK(tearIrqEnableBits(0x100u, true) == 0x104u);
    CHECK(tearIrqEnableBits(0xffffffu, true) == 0xffffffu);
    CHECK(tearIrqEnableBits(0xffffffu, false) == (0xffffffu & ~kIntf1TearRdPtrBit));
    CHECK(tearIrqEnableBits(0x101u, false) == 0x101u);

    CHECK(!vblankSpuriousFault(0u));
    CHECK(!vblankSpuriousFault(256u));
    CHECK(vblankSpuriousFault(257u));
    CHECK(vblankSpuriousFault(0xffffffffu));
}

static void test_dcs_standby(void)
{
    using namespace nuwa_panel;
    CHECK(kDcsDisplayOff == 0x28u);
    CHECK(kDcsSleepIn == 0x10u);
    CHECK(kDcsSleepOut == 0x11u);
    CHECK(kDcsDisplayOn == 0x29u);

    uint32_t words[8] = {};
    const DcsCmd off = makeShortDcs(kDcsDisplayOff);
    CHECK(off.dt == 0x05u && off.len == 1u && off.data[0] == 0x28u);
    CHECK(packDcsWords(off, words, 8u) == 1u);
    CHECK(words[0] == 0x80050028u);

    const DcsCmd slp = makeShortDcs(kDcsSleepIn);
    CHECK(packDcsWords(slp, words, 8u) == 1u);
    CHECK(words[0] == 0x80050010u);

    const DcsCmd out = makeShortDcs(kDcsSleepOut);
    CHECK(packDcsWords(out, words, 8u) == 1u);
    CHECK(words[0] == 0x80050011u);

    const DcsCmd on = makeShortDcs(kDcsDisplayOn);
    CHECK(packDcsWords(on, words, 8u) == 1u);
    CHECK(words[0] == 0x80050029u);

    // Brightness 0 (0x39, 3 bytes: 0x51 0x00 0x00) is sent before 0x28/0x10 standby.
    const DcsCmd b0 = makeBrightnessCmd(0u);
    CHECK(b0.dt == 0x39u && b0.len == 3u && b0.data[0] == 0x51u && b0.data[1] == 0u && b0.data[2] == 0u);
    CHECK(packDcsWords(b0, words, 8u) == 2u);
    CHECK(words[0] == 0xc0390003u);
    CHECK(words[1] == 0x00000051u);

    // Existing 120Hz DBV gate remains: 80-nit threshold is DBV 328.
    CHECK(kPeakRefreshDbvThreshold == 328u);
    CHECK(!wantsPeakRefresh(0u));
    CHECK(!wantsPeakRefresh(328u));
    CHECK(wantsPeakRefresh(329u));

    // Manual 120Hz DCS sequence (nuwa-panel-hz=120 default) & TE vsync halving.
    CHECK(sizeof(kFixTe120) / sizeof(kFixTe120[0]) == 6u);
    CHECK(sizeof(kManual120) / sizeof(kManual120[0]) == 18u);
    for (size_t i = 0; i < sizeof(kManual120) / sizeof(kManual120[0]); ++i) {
        CHECK(packDcsWords(kManual120[i], words, 8u) >= 1u);
    }
    CHECK(halveVsyncCount(0x00030000u) == 0x00018000u);
    CHECK(halveVsyncCount(0x80030000u) == 0x80018000u);

    // M2_PANEL_PA DBV deadband sanitization and normal-mode clamp (preserving 0 = off).
    CHECK(sanitizeDbv(0u) == 0u);
    CHECK(sanitizeDbv(1u) == 4u);
    CHECK(sanitizeDbv(4u) == 4u);
    CHECK(sanitizeDbv(325u) == 325u);
    CHECK(sanitizeDbv(326u) == 325u);
    CHECK(sanitizeDbv(328u) == 325u);
    CHECK(sanitizeDbv(329u) == 332u);
    CHECK(sanitizeDbv(331u) == 332u);
    CHECK(sanitizeDbv(332u) == 332u);
    CHECK(sanitizeDbv(0x7ffu) == 0x7ffu);
    CHECK(sanitizeDbv(0xfffu) == 0x7ffu);

    // 16-pulse 1920 Hz PWM hysteresis thresholds.
    CHECK(wantsEm16Pulse(-1, 325u));
    CHECK(wantsEm16Pulse(-1, 328u));
    CHECK(!wantsEm16Pulse(-1, 329u));
    CHECK(wantsEm16Pulse(1, 335u));
    CHECK(!wantsEm16Pulse(1, 336u));
    CHECK(!wantsEm16Pulse(0, 326u));
    CHECK(wantsEm16Pulse(0, 325u));

    // Wake-path awake DBV clamp and EM pulse state restoration after timing switch.
    CHECK(sanitizeAwakeDbv(0u) == kPanelMinLevel);
    CHECK(sanitizeAwakeDbv(1u) == kPanelMinLevel);
    CHECK(sanitizeAwakeDbv(326u) == 325u);
    CHECK(sanitizeAwakeDbv(330u) == 332u);
    CHECK(sanitizeAwakeDbv(0x7ffu) == 0x7ffu);
    CHECK(panelModeUsesEm16(120u));
    CHECK(panelModeUsesEm16(121u));
    CHECK(!panelModeUsesEm16(122u));
    CHECK(!panelModeUsesEm16(1u));
    CHECK(em16PulseStateAfterWake(120u, 325u) == 1);
    CHECK(em16PulseStateAfterWake(120u, 326u) == 0);
    CHECK(em16PulseStateAfterWake(121u, kPanelMinLevel) == 1);
    CHECK(em16PulseStateAfterWake(121u, 336u) == 0);
    CHECK(em16PulseStateAfterWake(122u, 100u) == -1);
    CHECK(em16PulseStateAfterWake(1u, 100u) == -1);

    // Probe-failure / missed FIX TE timing retry predicates.
    CHECK(shouldRetryPanelTiming(0u, 120u, false));
    CHECK(shouldRetryPanelTiming(0u, 121u, false));
    CHECK(shouldRetryPanelTiming(0u, 122u, false));
    CHECK(!shouldRetryPanelTiming(0u, 1u, false));
    CHECK(!shouldRetryPanelTiming(0u, 120u, true));
    CHECK(shouldRetryPanelTiming(120u, 120u, false));
    CHECK(shouldRetryPanelTiming(121u, 121u, false));
    CHECK(!shouldRetryPanelTiming(120u, 120u, true));
    CHECK(!shouldRetryPanelTiming(122u, 122u, false));
    CHECK(!shouldRetryPanelTiming(121u, 120u, false));

    // Atomic 12-command EM-cycle 16-pulse / 3-pulse builder (manual & auto modes).
    DcsCmd em[12] = {};
    CHECK(buildEmCycle16PulseCmds(true, true, 200u, em) == 12u);
    for (unsigned i = 0; i < 12u; ++i) CHECK(packDcsWords(em[i], words, 8u) >= 1u);
    CHECK(em[1].data[0] == 0xBDu && em[1].data[1] == 0x21u && em[1].data[2] == 0x8Fu);
    CHECK(em[7].data[0] == 0x65u && em[7].data[1] == 0x04u);
    CHECK(em[9].data[0] == 0x51u && em[9].data[1] == 0x00u && em[9].data[2] == 0xC8u);

    CHECK(buildEmCycle16PulseCmds(false, true, 512u, em) == 12u);
    for (unsigned i = 0; i < 12u; ++i) CHECK(packDcsWords(em[i], words, 8u) >= 1u);
    CHECK(em[1].data[0] == 0xBDu && em[1].data[1] == 0x21u && em[1].data[2] == 0x82u);
    CHECK(em[7].data[0] == 0x65u && em[7].data[1] == 0x01u);
    CHECK(em[9].data[0] == 0x51u && em[9].data[1] == 0x02u && em[9].data[2] == 0x00u);

    CHECK(buildEmCycle16PulseCmds(true, false, 200u, em) == 12u);
    CHECK(em[1].data[0] == 0xBDu && em[1].data[1] == 0x21u && em[1].data[2] == 0x0Fu);
    CHECK(em[7].data[0] == 0x65u && em[7].data[1] == 0x04u);
    CHECK(buildEmCycle16PulseCmds(false, false, 512u, em) == 12u);
    CHECK(em[1].data[0] == 0xBDu && em[1].data[1] == 0x21u && em[1].data[2] == 0x02u);
    CHECK(em[7].data[0] == 0x65u && em[7].data[1] == 0x01u);
}

static void test_dsi_int_w1c(void)
{
    using namespace nuwa_panel;
    CHECK((kDsiIntStatusBits & kDsiIntError) != 0u);
    CHECK((kDsiIntStatusBits & kDsiIntDmaDone) != 0u);
    CHECK(!dsiIntHasError(0u));
    CHECK(!dsiIntHasError(kDsiIntDmaDone));
    CHECK(dsiIntHasError(kDsiIntError));
    CHECK(dsiIntHasError(kDsiIntError | kDsiIntDmaDone));

    // W1C ack writes set status bits back as 1 (clear) and preserves enable bits.
    CHECK(dsiIntW1cAck(0u) == 0u);
    CHECK(dsiIntW1cAck(kDsiIntError) == kDsiIntError);
    CHECK(dsiIntW1cAck(kDsiIntError | kDsiIntDmaDone) == (kDsiIntError | kDsiIntDmaDone));
    const uint32_t enableOnly = 0x00000002u;
    const uint32_t withError = enableOnly | kDsiIntError | kDsiIntDmaDone;
    CHECK(dsiIntW1cAck(withError) == withError);
    CHECK((dsiIntW1cAck(withError) & ~kDsiIntStatusBits) == enableOnly);
    CHECK((dsiIntW1cAck(withError) & kDsiIntStatusBits) == (kDsiIntError | kDsiIntDmaDone));
}

static void test_aod_sequences(void)
{
    using namespace nuwa_panel;
    constexpr size_t kEnterCount = sizeof(kDozeLbmEnter) / sizeof(kDozeLbmEnter[0]);
    constexpr size_t kExitCount = sizeof(kDozeLbmExit) / sizeof(kDozeLbmExit[0]);
    CHECK(kEnterCount == 6u);
    CHECK(kExitCount == 13u);
    CHECK(kDozeLbmDbv == 0x14u);
    CHECK(kDozeLbmDbv >= kPanelMinLevel && kDozeLbmDbv <= kPanelMaxLevel);
    CHECK(sanitizeDbv(kDozeLbmDbv) == kDozeLbmDbv);
    CHECK(kNormalToAodTransitionDbv == 0x70Au);
    CHECK(kDozeHbmDbv == 0xF5u);

    // Enter table is the DTBO mi,mdss-dsi-doze-lbm-command: 0x51 07 0A transition write,
    // BB 31 / F7 0F / 53 24 low-power setup, 0x51 00 F6 final DBV.
    CHECK(kDozeLbmEnter[0].dt == 0x39u && kDozeLbmEnter[0].len == 3u);
    CHECK(kDozeLbmEnter[0].data[0] == 0x51u && kDozeLbmEnter[0].data[1] == 0x07u && kDozeLbmEnter[0].data[2] == 0x0Au);
    CHECK(kDozeLbmEnter[1].data[0] == 0xF0u && kDozeLbmEnter[1].data[1] == 0x5Au && kDozeLbmEnter[1].data[2] == 0x5Au);
    CHECK(kDozeLbmEnter[2].data[0] == 0xBBu && kDozeLbmEnter[2].data[1] == 0x31u);
    CHECK(kDozeLbmEnter[3].data[0] == 0xF7u && kDozeLbmEnter[3].data[1] == 0x0Fu);
    CHECK(kDozeLbmEnter[4].data[0] == 0x53u && kDozeLbmEnter[4].data[1] == 0x24u);
    CHECK(kDozeLbmEnter[5].data[0] == 0x51u && kDozeLbmEnter[5].data[1] == 0x00u && kDozeLbmEnter[5].data[2] == 0xF6u);

    // Exit table is the DTBO mi,mdss-dsi-doze-lbm-nolp-command (141 B): WRCTRLD 0x20,
    // DBV 0x14, the 16-pulse BD 10 00 20 ... pattern and the closing F0 A5 A5.
    CHECK(kDozeLbmExit[0].data[0] == 0x53u && kDozeLbmExit[0].data[1] == 0x20u);
    CHECK(kDozeLbmExit[1].data[0] == 0x51u && kDozeLbmExit[1].data[1] == 0x00u && kDozeLbmExit[1].data[2] == 0x14u);
    CHECK(kDozeLbmExit[7].len == 15u && kDozeLbmExit[7].data[0] == 0xBDu && kDozeLbmExit[7].data[1] == 0x10u);
    CHECK(kDozeLbmExit[12].data[0] == 0xF0u && kDozeLbmExit[12].data[1] == 0xA5u && kDozeLbmExit[12].data[2] == 0xA5u);

    // Every AOD command must encode into the DSI TPG FIFO word limit used by sendSequence.
    uint32_t words[8] = {};
    for (size_t i = 0; i < kEnterCount; ++i) CHECK(packDcsWords(kDozeLbmEnter[i], words, 8u) >= 1u);
    for (size_t i = 0; i < kExitCount; ++i) CHECK(packDcsWords(kDozeLbmExit[i], words, 8u) >= 1u);
    // The 0x51 0x14 AOD brightness command itself is a normal 3-byte 0x39 write.
    const DcsCmd aodDbv = makeBrightnessCmd(kDozeLbmDbv);
    CHECK(aodDbv.dt == 0x39u && aodDbv.len == 3u && aodDbv.data[0] == 0x51u && aodDbv.data[1] == 0x00u &&
          aodDbv.data[2] == 0x14u);
}

int main(void)
{
    test_registers();
    test_irq_helpers();
    test_dcs_standby();
    test_dsi_int_w1c();
    test_aod_sequences();
    std::printf("PASS: nuwa_panel_vblank_host (%u checks)\n", checks);
    return 0;
}
