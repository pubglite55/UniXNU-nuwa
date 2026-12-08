#!/usr/bin/env python3
"""0004 ABI and actual BootLog row checks; no device calls or termios dependency."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tomllib


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--qcom', type=Path, required=True, help='QcomDwc3 tree after all four patches')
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
    }
    for name, sha in pins.items():
        assert hashlib.sha256((root/'patches/qcomdwc3'/name).read_bytes()).hexdigest() == sha, name
    args = tomllib.loads((root/'board.toml').read_text())['payload']['kernel_args']
    assert len(' '.join(args).encode()) == 995
    assert {'usb=2', 'log-sys=1', 'log-audio=1', 'charge-auth=0', 'cpufreq-frame-ms=0'} <= set(args)
    cpp = (a.qcom/'QcomDwc3.cpp').read_text()
    assert '#ifdef XDCI_DESIRED_POWER\n    uint32_t XDCI_DESIRED_POWER' in cpp
    assert '[[maybe_unused]] static volatile bool gDeviceStackAllowed' in cpp
    methods = [line.strip() for line in cpp.splitlines() if 'uint32_t read(uint32_t offset)' in line or 'void write(uint32_t offset' in line]
    assert len(methods) == 2 and all('XDCI_OFF_VA' in m and '0x450' not in m for m in methods)
    assert 'PMinit(' not in cpp and 'registerPowerDriver(' not in cpp
    audio = (root/'package/AudioProbe.cpp').read_text()
    assert all(f'transferFailed(b, {i})' in audio for i in (1, 2, 3))
    assert 'wr32(resets[i], 4, 0);' in audio and 'wr32(resets[i], 0, 1u << 9 | 7u << 6);' in audio
    assert 'for (unsigned i = 0; i < 2; ++i) wr32(resets[i], 4, 1u << 1);' in audio
    assert 'if (!setupAmps())' in audio

    def build_run(name, source, compiler, standard, suffix):
        src = a.work_dir/(name+suffix)
        exe = a.work_dir/(name+('.exe' if sys.platform == 'win32' else ''))
        src.write_text(source, encoding='utf-8')
        subprocess.run([compiler, '-std='+standard, '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe.resolve())], check=True)

    abi = json.loads((root/'scripts/usb-xdci-22G100.json').read_text())
    assert 'XDCI_DESIRED_POWER' not in abi['macros'].values()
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

    boot = (root/'package/BootLog.c').read_text()
    rows = re.findall(r'snprintf\(row, sizeof row, "\[(?:usb pm|audio-i2c)\].*?;', boot, re.S)
    assert len(rows) == 3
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
    uint32_t native_usb_pm[8], native_audio_i2c[16];
    memset(native_usb_pm, 0xff, sizeof native_usb_pm); memset(native_audio_i2c, 0xff, sizeof native_audio_i2c);
    const uint32_t *d = native_audio_i2c;
    {char row[200]; USBROW}
    {char row[240]; AUDIOROWS}
    assert(log_tag_group("usb pm]") == LogSys);
    assert(log_tag_group("audio-i2c]") == LogAudio);
    puts("0004 actual ABI accessors, max-width BootLog rows and log groups PASS");
    return 0;
}
'''.replace('TAGS', tags).replace('USBROW', rows[0].replace('snprintf', 'checked_snprintf')).replace('AUDIOROWS', '\n'.join(rows[1:]).replace('snprintf', 'checked_snprintf'))
    build_run('bootlog_0004_rows', source, a.cc, 'c11', '.c')
    print('0001-0003 hashes, 22G100 optional slot guard, audio failure wiring and 995 B args PASS')


if __name__ == '__main__':
    main()
