#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Static and host-harness checks for AdrenoMetal's YCbCr matrix default.

Reconstructs `defaultSurfaceYCbCrMatrix` and `surfaceYCbCrMatrix` from the added hunk of
patches/adrenometal/0012-ycbcr-matrix-default-bt709.patch, compiles them with mock
CoreFoundation/IOSurface stand-ins, and verifies explicit matrix mappings plus the
BT.709 default for untagged HD 420v/x420 surfaces. Also checks that VtHost Dpba/Epba
set IOSurfaceProperties through one helper: HD 8-bit 420v gets ITU_R_709_2, while SD and
10-bit x420 stay empty.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_PATCH = ROOT / 'patches/adrenometal/0012-ycbcr-matrix-default-bt709.patch'


def find_cxx():
    for name in ('clang++', 'g++'):
        found = shutil.which(name)
        if found:
            return name, found
    return None, None


def require(condition, message):
    if not condition:
        raise SystemExit(f'check-ycbcr-matrix: FAILED: {message}')


def patched_functions(patch_path):
    data = patch_path.read_bytes()
    require(b'\r\n' not in data, f'{patch_path.name} must be LF-only')
    text = data.decode('utf-8')
    require('diff --git a/NativeBridgeMetalFrontend.mm b/NativeBridgeMetalFrontend.mm' in text,
            'patch must target NativeBridgeMetalFrontend.mm')
    require('+++ b/NativeBridgeMetalFrontend.mm' in text, 'patch missing +++ header')
    body = []
    for line in text.splitlines():
        if line.startswith(('@@', '---', '+++', 'diff --git', 'index ')):
            continue
        if line.startswith(' '):
            body.append(line[1:])
        elif line.startswith('+'):
            body.append(line[1:])
        elif line.startswith('-'):
            continue
        elif line == '':
            body.append('')
        else:
            raise SystemExit(f'check-ycbcr-matrix: unexpected patch line: {line!r}')
    joined = '\n'.join(body)
    start = joined.find('// Default for a YCbCr surface whose IOSurfaceYCbCrMatrix property is absent or unknown.')
    require(start >= 0, 'patch hunk missing YCbCr default comment')
    end = joined.find('\nstatic uint32_t surfaceSeed', start)
    require(end > start, 'patch hunk missing end of surfaceYCbCrMatrix')
    functions = joined[start:end].strip('\n')
    for needle in ('defaultSurfaceYCbCrMatrix', '0x34323076u', '0x78343230u', 'maxDim>=960?1:0',
                   'ITU_R_601_4', 'SMPTE_C', 'SMPTE_240M_1995', 'IOSurfaceGetPixelFormat(surface)'):
        require(needle in functions, f'patched function text missing {needle!r}')
    return functions


def check_vthost_attributes():
    vt = (ROOT / 'drivers/QcomIris/kernel/VtHost.cpp').read_text(encoding='utf-8')
    dec = vt[vt.index('void pixelBufferAttributes(Session *s) {'):vt.index('// What the decoder is not given')]
    enc = vt[vt.index('void encoderPixelBufferAttributes(Session *s)'):vt.index('// esta: the encoder')]
    for name, body in (('Dpba', dec), ('Epba', enc)):
        require('p->string("IOSurfaceProperties")' in body, f'{name} missing IOSurfaceProperties key')
        require('surfaceProperties(p, s)' in body, f'{name} must build IOSurfaceProperties through surfaceProperties()')
        require('YCbCrMatrix' not in body, f'{name} must not inline the YCbCr matrix policy')
    helper_start = vt.index('constexpr uint32_t kHdYcbcrMatrixMinDimension = 960;')
    helper = vt[helper_start:vt.index('// Epba:', helper_start)]
    for needle in ('bool defaultHdYcbcrMatrix(const Session *s)',
                   'if (!s || s->tenBit) return false;',
                   's->width > s->height ? s->width : s->height',
                   'maxDimension >= kHdYcbcrMatrixMinDimension',
                   'int surfaceProperties(Plist *p, const Session *s)',
                   'p->dict(nullptr, nullptr, 0)',
                   'p->string("IOSurfaceYCbCrMatrix")',
                   'p->string("ITU_R_709_2")',
                   'return p->dict(keys, values, 1);'):
        require(needle in helper, f'VtHost surfaceProperties helper missing {needle!r}')


def run_harness(functions, cxx, compiler):
    harness = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct MockType {
    int type;
};
struct MockString : MockType {
    const char *text;
};
using CFTypeRef = const void *;
using CFTypeID = unsigned long;
using IOSurfaceRef = const struct MockSurface *;

struct MockSurface {
    uint32_t format;
    size_t width;
    size_t height;
    CFTypeRef matrix;
};

static unsigned gReleases = 0;
static MockString gStrings[32];
static unsigned gStringCount = 0;

static const MockString *mockString(const char *text) {
    for (unsigned i = 0; i < gStringCount; ++i)
        if (!strcmp(gStrings[i].text, text)) return &gStrings[i];
    if (gStringCount >= sizeof gStrings / sizeof gStrings[0]) abort();
    gStrings[gStringCount] = MockString{MockType{1}, text};
    return &gStrings[gStringCount++];
}

#define CFSTR(s) mockString(s)

static CFTypeRef IOSurfaceCopyValue(IOSurfaceRef surface, const MockString *) {
    return surface ? surface->matrix : nullptr;
}
static CFTypeID CFStringGetTypeID(void) { return 1; }
static CFTypeID CFGetTypeID(CFTypeRef value) {
    return value ? (CFTypeID)static_cast<const MockType *>(value)->type : 0;
}
static unsigned char CFEqual(CFTypeRef a, CFTypeRef b) {
    const MockType *ma = static_cast<const MockType *>(a);
    const MockType *mb = static_cast<const MockType *>(b);
    if (!ma || !mb || ma->type != 1 || mb->type != 1) return 0;
    return !strcmp(static_cast<const MockString *>(a)->text, static_cast<const MockString *>(b)->text);
}
static void CFRelease(CFTypeRef) { ++gReleases; }
static uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef surface) { return surface ? surface->format : 0; }
static size_t IOSurfaceGetWidth(IOSurfaceRef surface) { return surface ? surface->width : 0; }
static size_t IOSurfaceGetHeight(IOSurfaceRef surface) { return surface ? surface->height : 0; }

''' + functions + r'''

#define CHECK(x) do { if (!(x)) { std::printf("ycbcr-matrix: FAILED %s:%d %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main() {
    const uint32_t f420v = 0x34323076u, fx420 = 0x78343230u, f420f = 0x34323066u, fxf20 = 0x78663230u, fx422 = 0x78343232u;
    /* Untagged video-range decoder surfaces: SD stays BT.601, HD (max dimension >= 960) is BT.709. */
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 384, 224) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 640, 480) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 720, 480) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 720, 576) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 960, 540) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 1280, 720) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 1920, 1080) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 720, 1280) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 1124, 1124) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(f420v, 3840, 2160) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(fx420, 720, 480) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(fx420, 1124, 1124) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(fx420, 1280, 720) == 1);
    CHECK(defaultSurfaceYCbCrMatrix(fx420, 3840, 2160) == 1);
    /* Full-range camera/photo formats keep BT.601 by default even at large sizes. */
    CHECK(defaultSurfaceYCbCrMatrix(f420f, 1920, 1080) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(f420f, 4032, 3024) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(fxf20, 4032, 3024) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(fx422, 1920, 1080) == 0);
    CHECK(defaultSurfaceYCbCrMatrix(0x42475241u, 1440, 3200) == 0);   /* 'BGRA' */
    /* Explicit IOSurfaceYCbCrMatrix values win over the default. */
    MockSurface s{};
    s.matrix = mockString("ITU_R_709_2");
    s.format = f420f; s.width = 720; s.height = 480;
    CHECK(surfaceYCbCrMatrix(&s) == 1);
    s.matrix = mockString("ITU_R_2020");
    s.format = f420v; s.width = 3840; s.height = 2160;
    CHECK(surfaceYCbCrMatrix(&s) == 2);
    s.matrix = mockString("ITU_R_601_4");
    s.format = f420v; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    s.matrix = mockString("SMPTE_C");
    s.format = fx420; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    s.matrix = mockString("SMPTE_240M_1995");
    s.format = f420v; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    /* Unknown strings and non-string values fall back to the surface default. */
    s.matrix = mockString("UNRECOGNIZED");
    s.format = fx420; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 1);
    s.format = f420f; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    MockType other{2};
    s.matrix = &other; s.format = f420v; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 1);
    /* Missing property: HD 420v/x420 -> BT.709, SD and full-range formats -> BT.601. */
    s.matrix = nullptr;
    s.format = f420v; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 1);
    s.format = fx420; s.width = 1124; s.height = 1124;
    CHECK(surfaceYCbCrMatrix(&s) == 1);
    s.format = f420v; s.width = 720; s.height = 480;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    s.format = f420f; s.width = 1920; s.height = 1080;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    s.format = 0x42475241u; s.width = 1440; s.height = 3200;
    CHECK(surfaceYCbCrMatrix(&s) == 0);
    CHECK(gReleases == 8);   /* 5 strings + unknown string + non-string (null not released) */
    std::printf("ycbcr-matrix: AdrenoMetal frontend mapping/default harness passed (BT.709 HD 420v/x420, explicit tags, BT.601 SD/full-range)\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='nuwa-ycbcr-matrix-') as temp:
        source = Path(temp) / 'harness.cpp'
        exe = Path(temp) / ('harness.exe' if os.name == 'nt' else 'harness')
        source.write_text(harness, encoding='utf-8', newline='\n')
        flags = [compiler, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror']
        if os.name != 'nt' and os.path.basename(compiler).startswith('clang'):
            flags.append('-fsanitize=address,undefined')
        subprocess.run([*flags, str(source), '-o', str(exe)], check=True, timeout=120)
        subprocess.run([str(exe)], check=True, timeout=30)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--patch', type=Path, default=DEFAULT_PATCH)
    parser.add_argument('--cxx', help='C++ compiler (default: clang++ or g++)')
    args = parser.parse_args()
    patch = args.patch.resolve()
    require(patch.is_file(), f'missing patch {patch}')
    functions = patched_functions(patch)
    check_vthost_attributes()
    if args.cxx:
        compiler = shutil.which(args.cxx) or args.cxx
        require(Path(compiler).is_file() or shutil.which(compiler), f'C++ compiler not found: {args.cxx}')
    else:
        _, compiler = find_cxx()
        require(compiler is not None, 'neither clang++ nor g++ found in PATH')
    run_harness(functions, Path(compiler).name, compiler)
    print('PASS: AdrenoMetal 0012 YCbCr matrix default (BT.709 HD 420v/x420, explicit tags, BT.601 SD/full-range) and VtHost HD 8-bit 420v IOSurfaceYCbCrMatrix default')


if __name__ == '__main__':
    main()
