#!/usr/bin/env python3
"""python tests/nuwa_ycbcr_import.py PATH_TO_NATIVEMETAL_AFTER_0009

Apply only 0010 to a disposable copy. Accept an already patched tree as well.
Uses local git and CXX (default g++); no Apple SDK, network or device needed.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
REL = Path('objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm')
PATCH = ROOT / 'patches/nativemetal/0010-nuwa-ycbcr-import.patch'


def apply(source, tmp):
    original = source.read_text(encoding='utf-8')
    target = tmp / REL
    target.parent.mkdir(parents=True)
    target.write_bytes(original.encode('utf-8'))
    cmd = ['git', '-c', 'core.autocrlf=false', 'apply', '--whitespace=error',
           '--directory=' + tmp.relative_to(ROOT).as_posix(), '--include=*/' + REL.as_posix()]

    def git(*args):
        subprocess.run([*cmd, *args, str(PATCH)], cwd=ROOT, check=True)

    if 'nm_v2_ycbcr_combined_request(' not in original:
        git('--check')
        git()
    git('-R', '--check')
    return target.read_text(encoding='utf-8')


def extract(src):
    def between(start, end):
        pos = src.index(start)
        return src[pos:src.index(end, pos)]

    def func(start):
        return between(start, '\n}') + '\n}\n'

    # Run original C++ logic. Substitute only Objective-C method / block syntax and
    # properties on the fake descriptors. Dispatch is serial in this fixture.
    refresh = func('- (void)nmRefreshYCbCrCpuFromIOSurfaceForced:(BOOL)forced {')
    refresh = refresh.replace(refresh.splitlines()[0], 'void NMV2Texture::refresh(BOOL forced) {')
    refresh = refresh.replace('^(size_t part)', '[=](size_t part)').replace('self,', 'this,')
    route = between('    uint16_t ycbcrFmt = NM_FMT_NONE;', '    if (ycbcrCpuMode != 0u) {')
    route = route.replace('    const uint64_t rawMtlFmt = (uint64_t)desc.pixelFormat;', '')
    route += '    return {ycbcrFmt, ycbcrCpuMode, ycbcrCpuFullRange, combined, isAppleYcbcrRgbFmt, isYcbcrSrgbFmt};\n'
    view = between('    const BOOL isP010 = (ycbcrFmt == NM_FMT_YCBCR_P010);', '    NMV2YcbcrRgbEntry *entry = nil;')
    view += '    return {rgbMtlFmt, rgbViewFmt, rgbNmFmt};\n'
    parts = [func('static inline BOOL nm_v2_u64_ranges_overlap('),
             func('static BOOL nm_v2_copy_2d_rows_safe('),
             between('struct NMV2YcbcrPlane {', '#if NM_V2_HAS_AIR_COMPILER'),
             func('static inline uint64_t nm_v2_ycbcr_sample_hash('),
             between('struct NMV2YCbCrCpuCoeffs {', 'static inline uint8_t nm_v2_query_ycbcr_cpu_matrix('),
             func('static inline uint8_t nm_v2_query_ycbcr_cpu_matrix('),
             func('static void nm_v2_convert_ycbcr_2p_rows('),
             func('static BOOL nm_v2_ycbcr_upload_cpu(NMV2Texture *tex, size_t w, size_t h) {'), refresh,
             between('struct NMV2YcbcrCscParams {', '@interface NMV2YcbcrRgbEntry'),
             func('static inline uint32_t nm_v2_ycbcr_csc_params_for_iosurface('),
             between('static inline BOOL nm_v2_is_ycbcr_apple_rgb_fmt(', 'enum class NMV2YcbcrPath'),
             'Route route(size_t planeCount, size_t plane, OSType surfFourCC, uint64_t rawMtlFmt) {\n' + route + '}',
             'View view(uint16_t ycbcrFmt, const Descriptor &desc) {\n' + view + '}']
    # ObjC-only glue: verify ordering on both branches, not a model of the shader.
    wrap = func('static NMV2Texture *nm_v2_wrap_ycbcr_rgb_texture(')
    assert 'return srcYcbcrTex;' not in wrap
    assert 'wrapped->_desc.pixelFormat = rgbViewFmt;' in wrap
    assert 'wrapped->_nmPixelFormat = rgbNmFmt;' in wrap
    assert wrap.count('nm_v2_init_swizzle_from_channels(desc.swizzle, wrapped->_swizzle)') == 1
    assert 'if (!entry->_hasConverted.load(std::memory_order_acquire)) return nil;' in wrap
    assert 'src.sample(s, uv).gbr' in src
    assert 'const BOOL ycbcrShaderMatrix = bindBiPlanarYCbCr &&' in src
    assert 'const BOOL convertBiPlanarYCbCr = bindBiPlanarYCbCr && !ycbcrShaderMatrix;' in src
    assert 'if (convertBiPlanarYCbCr && !useV546YcbcrDirect)' in src
    assert 'if (convertBiPlanarYCbCr && !useV546YcbcrShadow)' in src
    for kind in ('Direct', 'Shadow'):
        branch = between('const BOOL useV546Ycbcr' + kind, 'return rgb;')
        assert 'tex->_desc.swizzle = MTLTextureSwizzleChannelsDefault;' in branch
        assert 'nm_v2_wrap_ycbcr_rgb_texture(' in branch
        assert 'outDesc.pixelFormat = cscDstMtlFmt;' in branch
        assert 'nm_v2_init_swizzle_from_channels' not in branch.rsplit('tex->_res = activeInfo;', 1)[1]
    cpu = between('    if (ycbcrCpuMode != 0u) {', '    const BOOL bindBiPlanarYCbCr = combined')
    assert 'bd.swizzle = desc.swizzle;' in cpu
    assert cpu.index('nmRefreshYCbCrCpuFromIOSurfaceForced:YES') < cpu.index('ycbcr_cpu_init_failed') < cpu.index('return tex;')
    return '\n'.join(parts).replace('_desc.', '_desc->')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='NativeMetal root or NativeAdrenoMetalV2.mm')
    args = parser.parse_args()
    source = args.source / REL if args.source.is_dir() else args.source
    with tempfile.TemporaryDirectory(prefix='nuwa_ycbcr_', dir=TESTS) as name:
        tmp = Path(name)
        code = extract(apply(source, tmp))
        (tmp / 'actual.inc').write_bytes(code.encode('utf-8'))
        exe = tmp / 'host.exe'
        env = dict(os.environ, TEMP=name, TMP=name, TMPDIR=name)
        for std in ('c++17', 'gnu++2b'):
            subprocess.run([os.getenv('CXX', 'g++'), '-std=' + std, '-Wall', '-Wextra', '-Werror',
                            '-O2', '-I', name, str(TESTS / 'nuwa_ycbcr_import.cpp'), '-o', str(exe)],
                           check=True, cwd=tmp, env=env)
            subprocess.run([str(exe)], check=True, cwd=tmp, env=env)
            print('PASS:', std, flush=True)


if __name__ == '__main__':
    main()
