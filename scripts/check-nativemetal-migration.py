#!/usr/bin/env python3
"""Static and patch-apply validation for UniXNU/NativeMetal iOS 18.6.2 (22G100) migration."""
import argparse
import io
from pathlib import Path
import subprocess
import tarfile
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_NM_REV = '7b8620cbd28a257d87d67d1ce3298dd4ad7f8911'
EXPECTED_PATCHES = (
    '0001-ios18-publish-marker-sdk-and-runtime-compat.patch',
    '0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch',
    '0003-air-to-nir-legacy-store-old-and-inline-inttoptr-sampler.patch',
    '0004-ios18-camera-photos-xr10-and-compressed-fixes.patch',
    '0005-nil-texture-diagnostics.patch',
    '0006-ios18-ycbcr500-rgba-shadow.patch',
)


def require(cond, msg):
    if not cond:
        raise SystemExit(f'check-nativemetal-migration: FAILED: {msg}')


def check_poster_sources(root):
    objc = Path(root) / 'objc/NativeAdrenoMetalV2'
    compat = (objc / 'NuwaIos18Compat.mm').read_text(encoding='utf-8')
    device = (objc / 'NativeAdrenoMetalV2.mm').read_text(encoding='utf-8')
    require(compat.rstrip().endswith('\n#endif'), 'NuwaIos18Compat.mm truncated before final #endif')
    require(compat.count('nuwaInstallIos18PixelFormatCompat();') == 1,
            'poster layer fallback must have exactly one installation site')
    require('original(object, selector, nuwaIos18PosterFormat(format));' in compat and
            'physical = nuwaIos18PosterFormat(physical);' in device,
            'poster layer and pipeline must both use the same fallback')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--nativemetal', type=Path, default=None,
                        help='Optional UniXNU/NativeMetal checkout directory to validate')
    parser.add_argument('--applied', action='store_true',
                        help='Indicates patches/nativemetal/*.patch are already applied to --nativemetal')
    args = parser.parse_args()

    nm_dir = ROOT / 'patches/nativemetal'
    require(nm_dir.is_dir(), 'patches/nativemetal directory missing')
    found = tuple(p.name for p in sorted(nm_dir.glob('*.patch')))
    require(found == EXPECTED_PATCHES, f'unexpected patches/nativemetal set: {found} != {EXPECTED_PATCHES}')

    patch_texts = {}
    for name in EXPECTED_PATCHES:
        p = nm_dir / name
        raw = p.read_bytes()
        require(b'\r\n' not in raw, f'{name} contains CRLF line endings')
        res = subprocess.run(['git', 'apply', '--stat', str(p)], cwd=ROOT, text=True, capture_output=True)
        require(res.returncode == 0, f'{name} failed git apply --stat:\n{res.stdout}{res.stderr}')
        patch_texts[name] = raw.decode('utf-8')

    p0014 = ROOT / 'unixnu-patches/0014-nuwa-ios18-native-metal.patch'
    require(p0014.is_file(), 'unixnu-patches/0014-nuwa-ios18-native-metal.patch missing')
    raw14 = p0014.read_bytes()
    require(b'\r\n' not in raw14, '0014-nuwa-ios18-native-metal.patch contains CRLF')
    text14 = raw14.decode('utf-8')
    for needle in ('os_abi = ["ios-18.6.2-22G100", "ipados-27.0.1-24A446"',
                   '677cdbbbf86035ee912ffb716b95d8339c5664fe', "'ios18'", 'build-native-metal-plugin.py',
                   'resolve_gpu_backend', 'build_native_plugin', '/System/Library/Frameworks/IOKit.framework/IOKit',
                   'pack_air_mtlb', 'generate_scanout_mtlb_header', 'NUWA_HAS_SCANOUT_MTLB'):
        require(needle in text14, f'0014 missing expected token: {needle}')

    t1 = patch_texts[EXPECTED_PATCHES[0]]
    for needle in (
        'nmv2_ios18_sdk_compat.h',
        'MTLBufferSparseTier',
        'MTLTextureSparseTier',
        'MTLFunctionReflection',
        'iosMarker',
        'nm_v2_iosurface_is_ycbcr_fourcc',
        '/RenderBox.framework/',
        'isRGB10A2GammaSupported',
        'nuwa_ios18_prepare_backboardd_display',
        'nuwa_ios18_start_backboardd_scanout',
        'TARGET_OS_OSX || TARGET_OS_MACCATALYST',
    ):
        require(needle in t1, f'0001 missing expected token: {needle}')

    t2 = patch_texts[EXPECTED_PATCHES[1]]
    # git apply can silently accept a short new-file hunk and drop the tail.
    first = t2.split('\ndiff --git ', 1)[0].splitlines()
    hunk = next(i for i, line in enumerate(first) if line.startswith('@@ '))
    body = first[hunk + 1:]
    require(first[hunk] == f'@@ -0,0 +1,{len(body)} @@' and body[-1] == '+#endif',
            '0002 NuwaIos18Compat.mm hunk length or trailing #endif mismatch')
    added_lines = [ln[1:] for ln in t2.splitlines() if ln.startswith('+') and not ln.startswith('+++')]
    added_code = '\n'.join(added_lines)
    added_no_comments = '\n'.join(ln for ln in added_lines if not ln.lstrip().startswith('//'))
    for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
        require(forbidden not in added_no_comments, f'0002 NuwaIos18Compat.mm must not contain {forbidden} (release audit)')
    for needle in (
        '0xe6, 0x2e, 0x07, 0x9c',
        'strcmp(name, "AegirPoster") == 0',
        'operatingSystemVersion.majorVersion == 18',
        'nuwaInstallIos18PixelFormatCompat();',
        'case MTLPixelFormatBGRA10_XR:',
        'case MTLPixelFormatBGRA10_XR_sRGB:',
        'case MTLPixelFormatBGR10_XR:',
        'case MTLPixelFormatBGR10_XR_sRGB:',
        'nuwaIsIos18AegirPoster() ? MTLPixelFormatBGRA8Unorm : format;',
        'nuwaIsIos18AegirPoster() ? MTLPixelFormatBGRA8Unorm_sRGB : format;',
        'physical = nuwaIos18PosterFormat(physical);',
        '0x18476ea7c',
        '0x37000848',
        'CA_DISABLE_FRAMEBUFFER_COMPRESSION',
        'CA_DISPLAY_EDR_HEADROOM',
        'fuxi-display-power',
        'fuxi-slider',
        'isAODSupported',
        'nuwa_ios18_prepare_backboardd_display',
        'nuwa_ios18_start_backboardd_scanout',
        'NuwaScanoutPresenter',
        'scanout_opaque_scale',
        'scanout_convert_scale',
    ):
        require(needle in added_code, f'0002 missing expected token: {needle}')

    t3 = patch_texts[EXPECTED_PATCHES[2]]
    for needle in (
        'FN_INST_STORE_OLD = 24',
        'case FN_INST_STORE_OLD:',
        'try_decode_legacy_inline_sampler_const',
        'alloc_inline_sampler_ptr',
        '__air_legacy_sampler_inttoptr',
        'PtrKind::InlineSampler',
        'air.write_imageblock_slice_to_texture_2d_array.',
        'write.image_array=is_2d_array;',
    ):
        require(needle in t3, f'0003 missing expected token: {needle}')

    t4 = patch_texts[EXPECTED_PATCHES[3]]
    for needle in (
        'nm_v2_is_imageio_caller',
        'NMV2UnknownReturnType',
        '_emptyFallback',
        'apple_bga_tiled_compressed',
        'nm_v2_is_bc_format(fmt) != 0u',
        '543 => PixelFormat::Rgba16Float as u16',
        'rawMtlFmt >= 540u && rawMtlFmt <= 548u',
        '+        (rawMtlFmt == (uint64_t)MTLPixelFormatInvalid ||',
    ):
        require(needle in t4, f'0004 missing expected token: {needle}')
    t4_added = '\n'.join(
        ln for ln in t4.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    require('500u && rawMtlFmt <= 505u' not in t4_added,
            '0004 must not add 500..505 back into bindBiPlanarYCbCr')

    t5 = patch_texts[EXPECTED_PATCHES[4]]
    for needle in (
        'if (seq >= 2048u || !fmt) return;',
        'nm_v2_note_nil_tex',
        'nm_v2_format_nil_tex_stats',
        'nmv2-niltex total=%llu ovf=%u',
        'niltex=%llu niltex_ovf=%u',
        'fourcc=0x%08x plane=%u/%u',
        'sNilTexOverflow',
    ):
        require(needle in t5, f'0005 missing expected token: {needle}')
    t5_added = '\n'.join(
        ln[1:] for ln in t5.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    nil_tex_calls = []
    pos = 0
    marker = 'nm_v2_log_nil_tex('
    while True:
        idx = t5_added.find(marker, pos)
        if idx < 0:
            break
        depth = 1
        i = idx + len(marker)
        in_str = False
        while i < len(t5_added) and depth > 0:
            ch = t5_added[i]
            if ch == '"' and (i == 0 or t5_added[i - 1] != '\\'):
                in_str = not in_str
            elif not in_str:
                if ch == '(':
                    depth += 1
                elif ch == ')':
                    depth -= 1
            i += 1
        require(depth == 0, '0005 has unterminated nm_v2_log_nil_tex(...) call')
        arg_str = t5_added[idx + len(marker):i - 1]
        if 'const char *' not in arg_str and 'NmV2Device *' not in arg_str:
            args_list = []
            cur = []
            d = 0
            s = False
            for j, ch in enumerate(arg_str):
                if ch == '"' and (j == 0 or arg_str[j - 1] != '\\'):
                    s = not s
                elif not s:
                    if ch == '(':
                        d += 1
                    elif ch == ')':
                        d -= 1
                    elif ch == ',' and d == 0:
                        args_list.append(''.join(cur).strip())
                        cur = []
                        continue
                cur.append(ch)
            if cur:
                args_list.append(''.join(cur).strip())
            nil_tex_calls.append(args_list)
        pos = i
    require(len(nil_tex_calls) >= 27,
            f'0005 expected >= 27 nm_v2_log_nil_tex calls, found {len(nil_tex_calls)}')
    for call_args in nil_tex_calls:
        if any('surfFourCC' in a for a in call_args):
            require(len(call_args) == 9,
                    f'0005 nm_v2_log_nil_tex call with surfFourCC must pass 9 args (got {len(call_args)}): {call_args}')
            require(call_args[5] in ('nullptr', 'st->_dev'),
                    f'0005 nm_v2_log_nil_tex 6th arg (dev) must be nullptr or st->_dev (got {call_args[5]!r}): {call_args}')

    t6 = patch_texts[EXPECTED_PATCHES[5]]
    for needle in (
        'nm_v2_is_ycbcr500_reject_caller',
        '/Tungsten.framework/',
        '/PhotosUICore.framework/',
        'nmv2_objc_runtime_test',
        'nm_v2_resolve_ycbcr_matrix_mode',
        'nm_v2_ycbcr420_to_rgba8_rect',
        'ycbcr500ToRgba',
        'nmv2-ycbcr500-rgba',
    ):
        require(needle in t6, f'0006 missing expected token: {needle}')

    board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))
    require(board['payload']['runtime'].get('gpu_backend') == 'native',
            'board.toml [payload.runtime].gpu_backend must be "native"')
    ios18_comps = board['os_overrides']['ios-18.6.2-22G100']['components']['include']
    require('NativeMetal' in ios18_comps, 'board.toml ios-18.6.2-22G100 components must include NativeMetal')
    ios27_rt = board['os_overrides']['ios-27.0.1-24A446']['payload']['runtime']
    require(ios27_rt.get('gpu_backend') == 'native',
            'board.toml ios-27.0.1-24A446 runtime gpu_backend must be "native"')

    wf = (ROOT / '.github/workflows/package.yml').read_text(encoding='utf-8')
    require('repository: UniXNU/NativeMetal' in wf and f'ref: {EXPECTED_NM_REV}' in wf,
            f'package.yml must pin UniXNU/NativeMetal at {EXPECTED_NM_REV}')
    require('patches/nativemetal/*.patch' in wf, 'package.yml must apply patches/nativemetal/*.patch')

    if args.nativemetal is not None:
        nm_src = args.nativemetal.resolve()
        require(nm_src.is_dir(), f'--nativemetal dir not found: {nm_src}')
        head = subprocess.check_output(['git', '-C', str(nm_src), 'rev-parse', 'HEAD'], text=True).strip()
        require(head == EXPECTED_NM_REV, f'NativeMetal HEAD {head} != {EXPECTED_NM_REV}')
        if args.applied:
            require((nm_src / 'objc/NativeAdrenoMetalV2/NuwaIos18Compat.mm').is_file(),
                    'NuwaIos18Compat.mm missing in applied NativeMetal checkout')
            require((nm_src / 'objc/NativeAdrenoMetalV2/nmv2_ios18_sdk_compat.h').is_file(),
                    'nmv2_ios18_sdk_compat.h missing in applied NativeMetal checkout')
            check_poster_sources(nm_src)
            mm_src = (nm_src / 'objc/NativeAdrenoMetalV2/NuwaIos18Compat.mm').read_text(encoding='utf-8')
            mm_no_comments = '\n'.join(ln for ln in mm_src.splitlines() if not ln.lstrip().startswith('//'))
            for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
                require(forbidden not in mm_no_comments, f'applied NuwaIos18Compat.mm contains {forbidden}')
            v2_lines = (nm_src / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm').read_text(encoding='utf-8').splitlines()
            v2_code = '\n'.join(ln for ln in v2_lines if not ln.lstrip().startswith('//'))
            require('MTLBarrierScopeRenderTargets' not in v2_code,
                    'applied NativeAdrenoMetalV2.mm still references API_UNAVAILABLE(ios) MTLBarrierScopeRenderTargets')
            require('[e textureBarrier]' not in v2_code,
                    'applied NativeAdrenoMetalV2.mm still calls API_UNAVAILABLE(ios) [e textureBarrier]')
        else:
            # Patches are applied sequentially by CI; later patches may depend on
            # context introduced by earlier ones (e.g. 0005 diagnostics after 0004).
            archive = subprocess.run(['git', '-C', str(nm_src), 'archive', 'HEAD'],
                                     check=True, stdout=subprocess.PIPE)
            with tempfile.TemporaryDirectory(prefix='nm-patch-seq-') as tmp:
                with tarfile.open(fileobj=io.BytesIO(archive.stdout)) as tf:
                    tf.extractall(tmp)
                for name in EXPECTED_PATCHES:
                    patch = str((nm_dir / name).resolve())
                    res = subprocess.run(['git', 'apply', '--check', patch], cwd=tmp,
                                         text=True, capture_output=True)
                    require(res.returncode == 0,
                            f'{name} failed sequential git apply --check:\n{res.stdout}{res.stderr}')
                    res = subprocess.run(['git', 'apply', patch], cwd=tmp,
                                         text=True, capture_output=True)
                    require(res.returncode == 0,
                            f'{name} failed sequential git apply:\n{res.stdout}{res.stderr}')
                check_poster_sources(tmp)

    print(f'PASS: NativeMetal iOS 18 migration checks ({len(EXPECTED_PATCHES)} patches, 0014, board.toml, package.yml, zero @synchronized/@try)')


if __name__ == '__main__':
    main()
