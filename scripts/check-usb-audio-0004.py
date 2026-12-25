#!/usr/bin/env python3
"""0004 baseline + 0006/0007/0008/0009 USB/audio/touch/usb-debug gates; no devices or termios."""
import argparse
import ast
import struct
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tomllib


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--qcom', type=Path, required=True, help='QcomDwc3 tree after all patches')
    p.add_argument('--work-dir', type=Path, required=True)
    p.add_argument('--cc', default='cc')
    p.add_argument('--cxx', default='c++')
    a = p.parse_args()
    root = Path(__file__).resolve().parents[1]
    a.work_dir.mkdir(parents=True, exist_ok=True)
    pins = {
        '0001-nuwa-usb2-and-ios18-offsets.patch': '194044b723b956a88edf5fded7501b003d20f2b7e233021462fc2077f1e372a9',
        '0002-ios18-smmu-adopt-own-context.patch': '32eeed53cf1300c680ce1a67bd8a21008d4d7b8fd3ec06533a56dde9aa5c2f7e',
        '0003-smmu-checked-programming.patch': '527617b8e58d8a91cb55f58cfe4ab548fdef4aee9c04302b2997e93ec55eb40c',
        '0004-combined-usb-pm-and-audio-i2c.patch': '6e8ef50eea5615a945e0edc0db26d47fefb6fac27295e59c5d0adb729406905a',
    }
    for name, sha in pins.items():
        assert hashlib.sha256((root/'patches/qcomdwc3'/name).read_bytes()).hexdigest() == sha, name
    board = tomllib.loads((root/'board.toml').read_text())
    args = board['payload']['kernel_args']
    assert len(' '.join(args).encode()) == 714
    assert not any(arg.startswith('offline-') for arg in args)
    assert {'usb=2', 'aks-sls=3', 'log-sys=1', 'log-audio=1', 'charge-auth=0', 'cpufreq-boost-ms=350', 'cpufreq-frame-ms=180'} <= set(args)
    extra = {e['id']: e for e in board['payload'].get('extra_entries', [])}
    assert 'xnu-usb-debug' in extra
    dbg_drop = set(extra['xnu-usb-debug'].get('drop_args', []))
    dbg_add = list(extra['xnu-usb-debug'].get('add_args', []))
    dbg_add_names = {x.split('=', 1)[0] for x in dbg_add}
    dbg_args = [x for x in args if x.split('=', 1)[0] not in (dbg_drop | dbg_add_names)] + dbg_add
    assert len(' '.join(dbg_args).encode()) < 1000
    assert {'qcom-usb-debug=1', 'qcom-usb-ctl=1'} <= set(dbg_args) and 'usb=2' not in dbg_args
    cpp = (a.qcom/'QcomDwc3.cpp').read_text()
    assert '#ifdef XDCI_DESIRED_POWER\n    uint32_t XDCI_DESIRED_POWER' in cpp
    assert '[[maybe_unused]] static volatile bool gDeviceStackAllowed' in cpp
    methods = [line.strip() for line in cpp.splitlines() if 'uint32_t read(uint32_t offset)' in line or 'void write(uint32_t offset' in line]
    assert len(methods) == 2 and all('XDCI_OFF_VA' in m and '0x450' not in m for m in methods)
    assert 'PMinit(' not in cpp and 'registerPowerDriver(' not in cpp
    audio = (root/'package/AudioProbe.cpp').read_text()
    assert all(f'transferFailed(amp, b, {i}, act)' in audio for i in (1, 2, 3))
    assert 'transfer(amp, b, address, act, &value)' in audio
    assert 'audio_i2c_publish(words, amp, CS35_AMPS, native_audio_i2c, native_audio_i2c_amp)' in audio
    assert 'wr32(resets[i], 4, 0);' in audio and 'wr32(resets[i], 0, 1u << 12 | 1u << 9 | 7u << 6);' in audio
    assert 'zeroDevice(gAudio.bufferVa, kBufferBytes);' in audio and 'copyToDevice(dst, period, kPeriodBytes);' in audio
    assert 'kLeadFrames = 6 * kPeriodFrames' in audio
    assert 'for (unsigned i = 0; i < 2; ++i) wr32(resets[i], 4, 1u << 1);' in audio
    assert 'if (!setupAmps())' in audio

    def build_run(name, source, compiler, standard, suffix):
        src = a.work_dir/(name+suffix)
        exe = a.work_dir/(name+('.exe' if sys.platform == 'win32' else ''))
        src.write_text(source, encoding='utf-8')
        subprocess.run([compiler, '-std='+standard, '-Wall', '-Wextra', '-Werror', '-I'+str(root/'package'), str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe.resolve())], check=True)

    abi = json.loads((root/'scripts/usb-xdci-22G100.json').read_text())
    # Reuse the builder's actual discriminator, without executing its build-time globals.
    tree = ast.parse((root/'scripts/build-nuwa-legacy-display-27.py').read_text())
    fn = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'discriminator')
    ns = {'struct': struct}
    exec(compile(ast.Module(body=[fn], type_ignores=[]), '<builder discriminator>', 'exec'), ns)
    for i in range(abi.get('base_slots', 168), len(abi['slots'])):
        m = abi['methods'][str(i)]
        name = m['name']
        suffix = {'': 'v', 'uint32_t': 'j'}[m['parameters']]
        mangled = f'_ZN12AppleUSBXDCI{len(name)}{name}E{suffix}'
        assert ns['discriminator'](mangled) == int(abi['slots'][i][1], 16), (i, mangled)
    # Negative regression: the rejected cross-OS guesses must NOT match these slots.
    for i, name, suffix in ((177, 'goOnBus', 'b'), (204, 'cableConnect', 'v'), (205, 'cableDisconnect', 'v')):
        assert ns['discriminator'](f'_ZN12AppleUSBXDCI{len(name)}{name}E{suffix}') != int(abi['slots'][i][1], 16)
    assert not (root/'patches/qcomdwc3/0005-usb-standard-bringup.patch').exists()
    assert not (root/'patches/qcomdwc3/0005-usb-gated-cable.patch').exists()
    patch7 = root/'patches/qcomdwc3/0007-nuwa-eusb2-repeater-and-usb2-guard.patch'
    assert patch7.exists()
    phy = (a.qcom/'QcomEusb2Phy.h').read_text()
    assert '{0x5b, 0x02}' in phy and '{0x50, 0x00}' in phy
    assert '"standardMuxOnly", 16' in cpp and '"standardBringup"' not in cpp
    assert 'if (!gSuperSpeed) return;' in cpp
    assert 'IOReturn cable(bool connected)' in cpp and 'goOnBus(' not in cpp and 'cableConnect(' not in cpp
    assert 'XDCI_DESIRED_POWER' not in abi['macros'].values()
    assert '#define CS35_MAX_STEPS 56' in (root/'package/ShengCs35l43.h').read_text()
    assert 'com.apple.fairplayd.H2' in (root/'package/BootWatchdogPolicy.c').read_text()
    assert 'nuwa_cpufreq_wake' in (root/'package/HidInputProbe.cpp').read_text()
    assert 'nuwa_cpufreq_wake' in (root/'package/CpuFreqProbe.cpp').read_text()
    assert 'nuwa_gpu_dcvs_wake' in (root/'package/GpuPowerProbe.cpp').read_text()
    assert 'keepaliveIntervalAbs' in (root/'package/NuwaFtm5Touch.cpp').read_text()
    usb_probe = (root/'package/UsbProbe.cpp').read_text()
    assert 'qcom-usb-debug' in usb_probe and 'com.apple.driver.AppleUSBDeviceMux' in usb_probe
    series = (root/'patches/xnu-11417/series').read_text().splitlines()
    assert 'nuwa-qcom-usb-debug.patch' in series
    assert (root/'scripts/build-nuwa-usb-debug.py').is_file()
    patch6 = root/'patches/qcomdwc3/0006-ucsi-role-debounce.patch'
    assert patch6.exists()
    assert hashlib.sha256(patch6.read_bytes()).hexdigest() == 'cb836fbd140f9587a28c45e6342cfe13b1bd87f91c60250de7cf492b97023ca4'
    role_header = (a.qcom/'QcomUsbRole.h').read_text()
    assert 'kQcomUsbRoleStableSamples = 3' in role_header
    assert 'kQcomUsbRoleSampleIntervalMs = 100' in role_header
    assert 'kQcomUsbRoleStableWindowMs = 200' in role_header
    assert 'qcom_usb_role_step(&gRoleDebounce, role, roleTimeMs())' in cpp
    assert 'if (gRoleDebounce.samples)' in cpp
    patch8 = root/'patches/qcomdwc3/0008-nuwa-bc12-apsd-gate.patch'
    assert patch8.exists()
    patch8_text = patch8.read_text()
    assert 'spmiWrite' not in patch8_text and '0x2945' not in patch8_text  # read-only PM8550B APSD gate
    assert '#include "NuwaUsbHotplugCore.h"' in cpp and 'native_usb_apsd[8]' in cpp
    assert 'usb-apsd' in cpp and 'nuwa-usb-force' in cpp
    assert 'apsdReadSample' in cpp and 'apsdGateStep' in cpp and 'nuwa_usb_hp_step(&gApsd.hp' in cpp
    patch9 = root/'patches/qcomdwc3/0009-nuwa-usb-retimer-board-gate.patch'
    assert patch9.exists()
    assert '#include "NuwaUsbRetimerCore.h"' in cpp
    assert 'ps5169RetimerAllowed()' in cpp and 'nuwa_usb_retimer_decision(&signals)' in cpp
    assert 'usb-retimer' in cpp and 'qcom,sn-nci' in cpp and 'sbu_uart_en_ctrl' in cpp
    patch9_text = patch9.read_text()
    assert '+    if (!ps5169RetimerAllowed()) return false;' in patch9_text
    assert '+    if (!ps5169RetimerAllowed()) return;' in patch9_text
    assert (root/'package/NuwaUsbRetimerCore.h').is_file()
    assert 'nuwa_usb_retimer_decision' in (root/'package/NuwaUsbRetimerCore.h').read_text()
    assert 'role-suppressed=' in (root/'package/BootLog.c').read_text()
    assert '[usb apsd]' in (root/'package/BootLog.c').read_text() and '[usb mtbf]' in (root/'package/BootLog.c').read_text()
    assert 'sheng_battmgr_keepalive' in (root/'package/tests/battmgr_host.c').read_text()
    for va in (int(abi['private_offsets']['va'], 16), 0x450):
        source = '''#include <stdint.h>
#include <assert.h>
#include <string.h>
static void barrier() {}
#define XDCI_OFF_VA OFFSET
struct alignas(16) Device {uint8_t storage[0x500]; METHODS};
int main() {
    Device d = {};
    uint32_t regs[4] = {11, 22, 33, 44};
    volatile uint32_t *ptr = regs;
    memcpy(reinterpret_cast<uint8_t *>(&d) + XDCI_OFF_VA, &ptr, sizeof ptr);
    assert(d.read(4) == 22); d.write(8, 77);
    assert(regs[2] == 77 && regs[0] == 11 && regs[3] == 44);
}
'''.replace('OFFSET', str(va)).replace('METHODS', '\n'.join(methods))
        build_run('abi_'+hex(va), source, a.cxx, 'c++17', '.cpp')

    failure = re.search(r'bool transferFailed\(.*?\n}', audio, re.S).group(0)
    source = r'''#include "AudioI2cDiag.h"
#include "ShengCs35l43.h"
#include <assert.h>
#include <type_traits>
using Publish = int (*)(const uint32_t *, unsigned, unsigned, volatile uint32_t *, volatile uint32_t (*)[24]);
static_assert(std::is_same<decltype(&audio_i2c_publish), Publish>::value,
              "publication keeps volatile pointees and the 24-word amplifier stride");
static uint32_t read_reg(void *, uint32_t reg) {return reg;}
static uint32_t rd32(uintptr_t, uint32_t reg) {return reg;}
struct {GeniI2c bus[2]; uintptr_t i2cDiagPins[4];} gAudio;
volatile uint32_t native_audio_i2c[16], native_audio_i2c_amp[CS35_AMPS][24];
volatile int32_t native_audio_stats[16];
FAILURE
int main() {
    Cs35Action act = {}; act.length = 4; act.read_length = 4; act.bytes[3] = 4;
    GeniI2c &g = gAudio.bus[0]; g.io.read = read_reg;
    g.failure_valid = 1; g.failure_phase = GeniWriteDone; g.error = GeniErrBus;
    g.address = 0x40; g.failure_gp_length = 17;
    assert(!transferFailed(0, 0, 2, act));
    g.address = 0x42; g.failure_gp_length = 19;
    assert(!transferFailed(1, 0, 2, act));
    assert(native_audio_stats[13] == 2);
    assert(((native_audio_i2c_amp[0][0] >> 8) & 255) == 0x40);
    assert(((native_audio_i2c_amp[1][0] >> 8) & 255) == 0x42);
    assert(native_audio_i2c_amp[0][16] == 17 && native_audio_i2c_amp[1][16] == 19);
    assert(native_audio_i2c_amp[0][19] == 4 && native_audio_i2c_amp[1][20] == 0x40004);
    assert(native_audio_i2c[0] == native_audio_i2c_amp[1][0]);
}
'''.replace('FAILURE', failure)
    # AudioProbe's production recipe uses gnu++2b. C++17 alone missed Apple's
    # -Wdeprecated-volatile error on volatile array parameters in AudioI2cDiag.h.
    for standard in ('c++17', 'gnu++2b'):
        build_run('actual_audio_failure_'+standard, source, a.cxx, standard, '.cpp')

    boot = (root/'package/BootLog.c').read_text()
    rows = re.findall(r'snprintf\(row, sizeof row, "\[(?:usb pm|audio-i2c|audio-i2c-amp)\].*?;', boot, re.S)
    assert len(rows) == 5
    tags = boot[boot.index('static const struct {const char *prefix; uint8_t group;} log_tags[]'):boot.index('static void log_groups_read(void)')]
    source = r'''#include <assert.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
enum {LogGpu, LogDisplay, LogWifi, LogAudio, LogInput, LogPower, LogVideo, LogSys, LogGroups};
TAGS
static int checked_snprintf(char *row, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int n = vsnprintf(row, cap, fmt, ap); va_end(ap);
    assert(n >= 0 && (size_t)n < cap); return n;
}
int main(void) {
    unsigned amp = 5;
    uint32_t native_usb_pm[8], native_audio_i2c[24];
    memset(native_usb_pm, 0xff, sizeof native_usb_pm); memset(native_audio_i2c, 0xff, sizeof native_audio_i2c);
    const uint32_t *d = native_audio_i2c;
    {char row[200]; USBROW}
    {char row[240]; AUDIOROWS}
    assert(log_tag_group("usb pm]") == LogSys);
    assert(log_tag_group("audio-i2c]") == LogAudio);
    assert(log_tag_group("audio-i2c-amp]") == LogAudio);
    puts("0004/0005 actual ABI accessors, max-width BootLog rows and log groups PASS");
    return 0;
}
'''.replace('TAGS', tags).replace('USBROW', rows[0].replace('snprintf', 'checked_snprintf')).replace('AUDIOROWS', '\n'.join(rows[1:]).replace('snprintf', 'checked_snprintf'))
    build_run('bootlog_0004_rows', source, a.cc, 'c11', '.c')
    cs35_test = r'''#include "NuwaCs35l41.c"
#include <assert.h>
static int has_step(const Cs35Step *s, unsigned n, uint8_t op, uint32_t reg, uint32_t mask, uint32_t val) {
    for (unsigned i = 0; i < n; ++i)
        if (s[i].op == op && s[i].reg == reg && s[i].mask == mask && s[i].value == val) return 1;
    return 0;
}
int main(void) {
    Cs35Step s[CS35_MAX_STEPS];
    unsigned n0 = cs35_init_program(s, 0);
    assert(n0 > 0 && n0 <= CS35_MAX_STEPS);
    assert(s[0].op == Cs35Read && s[0].reg == 0x00000000u);
    assert(s[1].op == Cs35Read && s[1].reg == 0x00000004u);
    assert(has_step(s, n0, Cs35Write, CS41_SFT_RESET, 0, 0x5A000000u));
    assert(has_step(s, n0, Cs35Write, CS41_TST_FS_MON0, 0, 52u | (84u << 12)));
    unsigned nup = cs35_power_up_program(s);
    assert(nup > 0 && nup <= CS35_MAX_STEPS);
    assert(has_step(s, nup, Cs35Write, CS41_IRQ1_STATUS1, 0, CS41_PUP_DONE));
    unsigned ndn = cs35_power_down_program(s);
    assert(ndn > 0 && ndn <= CS35_MAX_STEPS);
    assert(has_step(s, ndn, Cs35Write, CS41_IRQ1_STATUS1, 0, CS41_PDN_DONE));
    return 0;
}
'''
    build_run('nuwa_cs35l41_test', cs35_test, a.cc, 'c11', '.c')
    print('0001-0004/0006/0007/0008/0009 hashes, 105 XDCI private-slot diversities, NuwaCs35l41 host test, actual audio failure function (C++17 + gnu++2b) and board args PASS')


if __name__ == '__main__':
    main()
