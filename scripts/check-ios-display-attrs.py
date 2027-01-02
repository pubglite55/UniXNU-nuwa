#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-verify iOS 18 display attribute/color/mode publication and fixture ABI bindings."""
import argparse
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def require(value, reason):
    if not value:
        raise SystemExit('FAIL: ' + reason)


def discriminator(name):
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


EXPECTED_PAIRS = {
    'setDisplayDevice': ['opaque289_156203', 'Ej'],
    'setDigitalOutMode': ['opaque291_220910', 'Ejj'],
    'setColorRemapMode': ['opaque312_238157', 'Ej'],
    'getColorRemapMode': ['opaque313_224351', 'EPj'],
    'protectionBits': ['opaque263_161875', 'Ev'],
}
IOS_FIXTURES = {
    'legacy-display-22G100-d64ap.json': (
        {'setDisplayDevice': 183, 'setDigitalOutMode': 185, 'setColorRemapMode': 206,
         'getColorRemapMode': 207, 'protectionBits': 254},
        '0xfffffff009d28d4c'),
    'legacy-display-22G100-d93ap.json': (
        {'setDisplayDevice': 183, 'setDigitalOutMode': 185, 'setColorRemapMode': 206,
         'getColorRemapMode': 207, 'protectionBits': 254},
        '0xfffffff00a29a50c'),
    'legacy-display-24A446.json': (
        {'setDisplayDevice': 185, 'setDigitalOutMode': 187, 'setColorRemapMode': 208,
         'getColorRemapMode': 209, 'protectionBits': 263},
        '0xfffffe000a292da8'),
    'legacy-display-24A446-d94ap.json': (
        {'setDisplayDevice': 185, 'setDigitalOutMode': 187, 'setColorRemapMode': 208,
         'getColorRemapMode': 209, 'protectionBits': 263},
        '0xfffffff00a193a28'),
}


def check_fixtures():
    scripts = ROOT / 'scripts'
    for name, (methods, hotplug) in IOS_FIXTURES.items():
        data = json.loads((scripts / name).read_text(encoding='utf-8'))
        slots = [(int(t, 16), int(d, 16)) for t, d in data['slots']]
        for label, slot in methods.items():
            require(data['methods'].get(label) == slot, f'{name}: method {label} slot {data["methods"].get(label)} != {slot}')
            require(data['names'].get(label) == EXPECTED_PAIRS[label], f'{name}: name {label} != {EXPECTED_PAIRS[label]}')
            require(slot not in data['leaves'], f'{name}: method slot {slot} is also a leaf')
            placeholder, suffix = EXPECTED_PAIRS[label]
            mangled = f'_ZN25IOMobileFramebufferLegacy{len(placeholder)}{placeholder}{suffix}'
            require(discriminator(mangled) == slots[slot][1],
                    f'{name}: {label} discriminator {discriminator(mangled):#x} != slot {slot} diversity {slots[slot][1]:#x}')
        for base, (placeholder, suffix) in data['names'].items():
            mangled = f'_ZN25IOMobileFramebufferLegacy{len(placeholder)}{placeholder}{suffix}'
            slot = data['methods'].get(base) or int(base[len('opaque'):])
            require(discriminator(mangled) == slots[slot][1],
                    f'{name}: name {base} diversity mismatch at slot {slot}')
        require(data['bindings'].get('_native_legacy_hotplug_notify') == hotplug,
                f'{name}: _native_legacy_hotplug_notify binding mismatch')
    macos = json.loads((scripts / 'legacy-display-26C5035r.json').read_text(encoding='utf-8'))
    require('protectionBits' not in macos['methods'], 'macOS fixture must not define NATIVE_LEGACY_PROTECTION_BITS')
    require(macos['methods'].get('setGammaTable') == 307 and macos['methods'].get('swapSetColorMatrix') == 343,
            'macOS fixture gamma/color-matrix slots changed')
    require(macos['bindings'].get('_native_legacy_hotplug_notify') == '0xfffffe000ac2e954',
            'macOS fixture hotplug binding changed')
    for script in ('build-nuwa-legacy-display-27.py', 'build-gop-legacy-display-27.py'):
        text = (scripts / script).read_text(encoding='utf-8')
        require("PROTOTYPES = {**PROTOTYPES, **abi.get('prototypes', {})}" in text,
                f'{script}: PROTOTYPES merge missing')
        for decl in ("'setDisplayDevice': 'IOReturn setDisplayDevice(uint32_t)'",
                     "'setDigitalOutMode': 'IOReturn setDigitalOutMode(uint32_t,uint32_t)'",
                     "'setColorRemapMode': 'IOReturn setColorRemapMode(uint32_t)'",
                     "'getColorRemapMode': 'IOReturn getColorRemapMode(uint32_t *)'",
                     "'protectionBits': 'uint64_t protectionBits()'"):
            require(decl in text, f'{script}: missing prototype {decl}')
        require("'#define NATIVE_LEGACY_PROTECTION_BITS 1\\n' if 'protectionBits' in abi['methods'] else ''" in text,
                f'{script}: conditional PROTECTION_BITS define missing')
    print('  OK: fixture methods/names/discriminators/bindings and builder definitions match')


def extract_body(text, signature):
    start = text.index(signature)
    brace = text.index('{', start)
    depth = 0
    for pos in range(brace, len(text)):
        if text[pos] == '{':
            depth += 1
        elif text[pos] == '}':
            depth -= 1
            if depth == 0:
                return text[start:pos + 1]
    raise AssertionError('unbalanced braces for ' + signature)


def check_source(source):
    text = source.read_text(encoding='utf-8')
    require('#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS' in text, 'missing macOS guard')
    require('colorRemapMode=0;' in text, 'colorRemapMode default 0 missing')
    require('colorRemapMode=6' not in text, 'colorRemapMode=6 must not be restored')
    require('CA_DISPLAY_EDR_HEADROOM' not in text, 'forbidden CA_DISPLAY_EDR_HEADROOM reference')
    start_body = extract_body(text, 'bool start(IOService *provider)')
    require('publishOneLayer' not in start_body, 'publishOneLayer() must not be called in start()')
    register_body = extract_body(text, 'void registerService(IOOptionBits options=0)')
    require('publishOneLayer();' in register_body, 'publishOneLayer() missing from registerService()')
    require(register_body.index('publishOneLayer();') < register_body.index('IOService::registerService(options)'),
            'publishOneLayer() must run before IOService::registerService')
    require(text.count('publishOneLayer();') == 1, 'publishOneLayer() must be called exactly once')
    decl = 'extern "C" void native_legacy_hotplug_notify(void *display,uint64_t state);'
    require(decl + '\n#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS\n// macOS:' in text,
            'hotplug declaration must sit outside the macOS conditional block')
    require('if(valid)native_legacy_hotplug_notify(this,1);\n#else\n' in text,
            'iOS startHardware branch not present')
    require('#if defined(NATIVE_LEGACY_PROTECTION_BITS) && NATIVE_LEGACY_PROTECTION_BITS\n' in text and
            '    uint64_t protectionBits() override {return 0;}\n#endif' in text,
            'guarded protectionBits=0 override missing')

    marker = '#if !defined(NATIVE_LEGACY_MACOS) || !NATIVE_LEGACY_MACOS\n'
    start = text.index(marker, text.index('#undef LEAF'))
    end = text.index('\n#endif\n};', start)
    ios_block = text[start + len(marker):end]
    require('setGammaTable' not in ios_block and 'swapSetColorMatrix' not in ios_block,
            'iOS must leave setGammaTable/swapSetColorMatrix as kIOReturnUnsupported')
    for forbidden in ('ProductAttributes', 'Transport', 'IOMFBMaxSrcPixels', 'IOMFBScalingLimits',
                      'IOMFBUUID', 'ColorElements', 'TimingElements', 'DPTimingModeId',
                      'IOMFBSupportsICC', 'CA_DISPLAY_EDR_HEADROOM'):
        require(f'"{forbidden}"' not in ios_block, f'forbidden iOS key {forbidden}')
    expected_keys = {
        'SupportsPQEOTF', 'DefaultColorSpaceIsSRGB', 'Chromaticity', 'DefaultWhitePoint', 'DisplayAttributes',
        'NativeFormatHorizontalPixels', 'NativeFormatVerticalPixels', 'PreciseAspectRatio',
        'ContinuousFrequencySupport', 'SupportsStandby', 'X', 'Y', 'Red', 'Green', 'Blue', 'Gamma',
        'DisplayWidth', 'DisplayHeight',
    }
    literals = re.findall(r'"(?:\\.|[^"\\])*"', ios_block)
    quoted = {s[1:-1] for s in literals}
    require(quoted == expected_keys | {'__DATA_CONST,__const'},
            f'iOS string literals must all be section constants; got {sorted(quoted - expected_keys)}')
    section_attr = '__attribute__((section("__DATA_CONST,__const")))'
    require(ios_block.count(section_attr) == len(expected_keys),
            f'expected {len(expected_keys)} __DATA_CONST,__const key declarations, got {ios_block.count(section_attr)}')
    print('  OK: source static checks (publishOneLayer timing, iOS-only block, __DATA_CONST,__const keys)')

    layer_body = extract_body(text, 'void publishOneLayer()')
    ios_clean = ios_block.replace(' ' + section_attr, '').replace(' override', '')
    layer_clean = layer_body.replace(' override', '')

    harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

using IOReturn = int32_t;
static constexpr IOReturn kIOReturnSuccess = 0;
static constexpr IOReturn kIOReturnBadArgument = -536870206;
static constexpr IOReturn kIOReturnUnsupported = -536870201;

struct OSObject {
    int refs = 1;
    virtual ~OSObject() = default;
    virtual void retain() { ++refs; }
    virtual void release() { if (--refs == 0) delete this; }
};

struct OSNumber : OSObject {
    unsigned long long value;
    unsigned bits;
    OSNumber(unsigned long long v, unsigned b) : value(v), bits(b) {}
    static OSNumber *withNumber(unsigned long long v, unsigned b) { return new OSNumber(v, b); }
};

struct OSBoolean : OSObject {
    bool value;
    explicit OSBoolean(bool v) : value(v) {}
    void retain() override {}
    void release() override {}
};
static OSBoolean gFalse(false), gTrue(true);
static OSBoolean *const kOSBooleanFalse = &gFalse;
static OSBoolean *const kOSBooleanTrue = &gTrue;

struct OSDictionary : OSObject {
    std::map<std::string, OSObject *> items;
    ~OSDictionary() override {
        for (auto &kv : items) kv.second->release();
    }
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary(); }
    bool setObject(const char *key, const OSObject *obj) {
        if (!key || !obj) return false;
        auto it = items.find(key);
        if (it != items.end()) { it->second->release(); items.erase(it); }
        OSObject *p = const_cast<OSObject *>(obj);
        p->retain();
        items[key] = p;
        return true;
    }
};

#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)

struct Display {
    uint32_t dimW = 1440, dimH = 3200;
    std::map<std::string, OSObject *> props;
    ~Display() {
        for (auto &kv : props) kv.second->release();
    }
    OSObject *get(const char *key) const {
        auto it = props.find(key);
        return it == props.end() ? nullptr : it->second;
    }
    bool setProperty(const char *key, OSObject *obj) {
        if (!key || !obj) return false;
        auto it = props.find(key);
        if (it != props.end()) { it->second->release(); props.erase(it); }
        obj->retain();
        props[key] = obj;
        return true;
    }
    bool setProperty(const char *key, unsigned long long value, unsigned bits) {
        OSNumber *n = OSNumber::withNumber(value, bits);
        bool ok = n && setProperty(key, static_cast<OSObject *>(n));
        if (n) n->release();
        return ok;
    }
    void getDisplayDimensions(uint32_t *w, uint32_t *h) { *w = dimW; *h = dimH; }
''' + '\n' + layer_clean + '\n' + ios_clean + r'''
};

static OSDictionary *asDict(OSObject *o) { return dynamic_cast<OSDictionary *>(o); }
static unsigned long long asNum(OSObject *o) {
    OSNumber *n = dynamic_cast<OSNumber *>(o);
    assert(n != nullptr);
    return n->value;
}
static bool asBool(OSObject *o) {
    OSBoolean *b = dynamic_cast<OSBoolean *>(o);
    assert(b != nullptr);
    return b->value;
}
static void checkPoint(OSDictionary *d, uint32_t x, uint32_t y) {
    assert(d != nullptr && d->items.size() == 2);
    assert(asNum(d->items.at("X")) == x);
    assert(asNum(d->items.at("Y")) == y);
}

int main() {
    {
        Display d;
        assert(d.publishDisplayAttributesIOS(1440, 3200));
        assert(d.props.size() == 1);
        OSDictionary *attrs = asDict(d.get("DisplayAttributes"));
        assert(attrs != nullptr);
        assert(attrs->items.size() == 9);
        assert(asBool(attrs->items.at("SupportsPQEOTF")) == false);
        assert(asBool(attrs->items.at("DefaultColorSpaceIsSRGB")) == false);
        assert(asBool(attrs->items.at("SupportsStandby")) == true);
        assert(asNum(attrs->items.at("NativeFormatHorizontalPixels")) == 1440);
        assert(asNum(attrs->items.at("NativeFormatVerticalPixels")) == 3200);
        assert(asNum(attrs->items.at("PreciseAspectRatio")) == ((uint64_t)1440 << 16) / 3200);
        assert(asNum(attrs->items.at("ContinuousFrequencySupport")) == 3);
        OSDictionary *chrom = asDict(attrs->items.at("Chromaticity"));
        assert(chrom != nullptr && chrom->items.size() == 3);
        checkPoint(asDict(chrom->items.at("Red")), 41943, 21627);
        checkPoint(asDict(chrom->items.at("Green")), 19661, 39322);
        checkPoint(asDict(chrom->items.at("Blue")), 9830, 3932);
        OSDictionary *white = asDict(attrs->items.at("DefaultWhitePoint"));
        assert(white != nullptr && white->items.size() == 3);
        assert(asNum(white->items.at("X")) == 20493);
        assert(asNum(white->items.at("Y")) == 21561);
        assert(asNum(white->items.at("Gamma")) == 144179);
        for (const char *bad : {"ProductAttributes", "Transport", "IOMFBMaxSrcPixels", "IOMFBScalingLimits",
                                "IOMFBUUID", "ColorElements", "TimingElements", "DPTimingModeId",
                                "IOMFBSupportsICC", "CA_DISPLAY_EDR_HEADROOM"}) {
            assert(d.get(bad) == nullptr && attrs->items.find(bad) == attrs->items.end());
        }
        uint32_t mode = 99;
        assert(d.getColorRemapMode(&mode) == kIOReturnSuccess && mode == 0);
        assert(d.getColorRemapMode(nullptr) == kIOReturnBadArgument);
        assert(d.setColorRemapMode(6) == kIOReturnSuccess);
        assert(d.getColorRemapMode(&mode) == kIOReturnSuccess && mode == 6);
        assert(d.setColorRemapMode(0) == kIOReturnSuccess);
        assert(d.getColorRemapMode(&mode) == kIOReturnSuccess && mode == 0);
        assert(d.setDisplayDevice(0) == kIOReturnSuccess);
        assert(d.setDisplayDevice(0xffffffffu) == kIOReturnSuccess);
        assert(d.setDigitalOutMode(0, 0) == kIOReturnSuccess);
        assert(asNum(d.get("DisplayWidth")) == 1440 && asNum(d.get("DisplayHeight")) == 3200);
        d.dimW = 1284; d.dimH = 2778;
        assert(d.setDigitalOutMode(0xdeadbeefu, 0xcafebabeu) == kIOReturnSuccess);
        assert(asNum(d.get("DisplayWidth")) == 1284 && asNum(d.get("DisplayHeight")) == 2778);
        d.dimW = 1206; d.dimH = 2622;
        assert(d.setDigitalOutMode(0, 0) == kIOReturnSuccess);
        assert(asNum(d.get("DisplayWidth")) == 1206 && asNum(d.get("DisplayHeight")) == 2622);
    }
    {
        Display d;
        d.publishOneLayer();
        OSDictionary *layers = asDict(d.get("IOMFBNumLayers"));
        assert(layers != nullptr && layers->items.size() == 1);
        assert(asNum(layers->items.at("MaxNumLayers")) == 1);
    }
    std::puts("  OK: iOS display attributes/mode/remap/device/layer host harness passed");
    return 0;
}
'''
    compiler = os.environ.get('CXX', 'g++')
    with tempfile.TemporaryDirectory(prefix='ios-display-attrs-') as directory:
        root = Path(directory)
        (root / 'test.cpp').write_text(harness, encoding='utf-8')
        exe = root / ('test.exe' if os.name == 'nt' else 'test')
        subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', str(root / 'test.cpp'), '-o', str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, help='Path to patched NativeLegacyDisplay.cpp')
    args = parser.parse_args()
    source = args.source
    if source is None:
        for candidate in (
            ROOT / 'NativeLegacyDisplay.cpp',
            ROOT.parent / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
            ROOT.parents[1] / '.tmp/GopFramebuffer-upstream/NativeLegacyDisplay.cpp',
        ):
            if candidate.is_file():
                source = candidate
                break
    check_fixtures()
    if source is None:
        print('  NOTE: NativeLegacyDisplay.cpp not present; skipped source checks and host harness')
    else:
        require(source.is_file(), f'source not found: {source}')
        check_source(source.resolve())
    print('PASS: iOS display attributes, color remap, mode and IOMFBNumLayers checks')


if __name__ == '__main__':
    main()
