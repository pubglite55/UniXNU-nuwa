#!/usr/bin/env python3
"""Static and patch-apply validation for UniXNU/NativeMetal iOS 18.6.2 (22G100) migration."""
import argparse
import io
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[1]
EXPECTED_NM_REV = '2ff51c48d99817a3ae586108388e8a3af4cd219b'
EXPECTED_PATCHES = (
    '0001-ios18-publish-marker-sdk-and-runtime-compat.patch',
    '0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch',
    '0003-air-to-nir-legacy-store-old-and-inline-inttoptr-sampler.patch',
    '0004-ios18-camera-photos-xr10-and-compressed-fixes.patch',
    '0005-nil-texture-diagnostics.patch',
    '0006-ios18-ycbcr-520-540-and-csc-fingerprint.patch',
    '0007-nuwa-ios18-wallpaper-guard-optin.patch',
    '0008-ios18-gles-a740-coherency-color-and-bilinear-scanout.patch',
    '0009-nuwa-ios18-ycbcr444-csc-reflect-gles-and-perf.patch',
    '0010-nuwa-ycbcr-import.patch',
    '0011-nuwa-compositor.patch',
)


def require(cond, msg):
    if not cond:
        raise SystemExit(f'check-nativemetal-migration: FAILED: {msg}')


def parse_unified_hunks(patch_text, patch_name):
    lines = patch_text.splitlines()
    path = None
    hunks = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('diff --git '):
            match = re.match(r'^diff --git a/(.+) b/(.+)$', line)
            require(match is not None, f'{patch_name} has malformed diff header: {line}')
            path = match.group(2)
            i += 1
            continue
        if not line.startswith('@@ '):
            i += 1
            continue
        match = re.match(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@(?: .*)?$', line)
        require(match is not None, f'{patch_name} has malformed hunk header: {line}')
        old_expected = int(match.group(2) or '1')
        new_expected = int(match.group(4) or '1')
        body = []
        old_seen = 0
        new_seen = 0
        i += 1
        while i < len(lines) and not lines[i].startswith('@@ ') and not lines[i].startswith('diff --git '):
            body_line = lines[i]
            if body_line.startswith('\\ No newline at end of file'):
                body.append(body_line)
            elif body_line.startswith(' '):
                old_seen += 1
                new_seen += 1
                body.append(body_line)
            elif body_line.startswith('-'):
                old_seen += 1
                body.append(body_line)
            elif body_line.startswith('+'):
                new_seen += 1
                body.append(body_line)
            else:
                require(False, f'{patch_name} has malformed hunk body line: {body_line!r}')
            i += 1
        require(old_seen == old_expected and new_seen == new_expected,
                f'{patch_name} hunk for {path} declares -{old_expected}/+{new_expected} '
                f'but contains -{old_seen}/+{new_seen} lines')
        hunks.append({'path': path, 'header': line, 'body': body})
    require(hunks, f'{patch_name} contains no unified hunks')
    return hunks


def materialize_hunk(hunk):
    return '\n'.join(line[1:] for line in hunk['body'] if line.startswith((' ', '+')))


def check_poster_mapping(compat, device, label):
    install_count = compat.count('nuwaInstallIos18PixelFormatCompat();')
    require(install_count == 1,
            f'{label} poster layer fallback must have exactly one installation site (got {install_count})')

    guard_start = compat.find('static bool nuwaIsIos18AegirPoster(void)')
    format_start = compat.find('MTLPixelFormat nuwaIos18PosterFormat(MTLPixelFormat format)')
    install_start = compat.find('static void nuwaInstallIos18PixelFormatCompat(void)')
    require(min(guard_start, format_start, install_start) >= 0 and guard_start < format_start < install_start,
            f'{label} poster guard/format/setter functions are missing or out of order')
    guard = compat[guard_start:format_start]
    format_fn = compat[format_start:install_start]
    install_fn = compat[install_start:]
    require(re.search(
        r'return\s+name\s*&&\s*strstr\(name,\s*"Poster"\)\s*!=\s*nullptr\s*&&\s*'
        r'\[NSProcessInfo processInfo\]\.operatingSystemVersion\.majorVersion\s*==\s*18\s*;',
        guard, re.S) is not None,
        f'{label} fallback guard must require a Poster process and iOS major version 18')

    cases = re.findall(r'^\s*case\s+([^:]+):', format_fn, re.M)
    expected_cases = [
        '550u', 'MTLPixelFormatBGRA10_XR', 'MTLPixelFormatBGR10_XR',
        '551u', 'MTLPixelFormatBGRA10_XR_sRGB', 'MTLPixelFormatBGR10_XR_sRGB',
    ]
    require(cases == expected_cases,
            f'{label} poster mapper case set/order mismatch: {cases!r}')
    returns = re.findall(
        r'return\s+nuwaIsIos18AegirPoster\(\)\s*\?\s*(MTLPixelFormat\w+)\s*:\s*format\s*;',
        format_fn)
    require(returns == ['MTLPixelFormatBGRA8Unorm', 'MTLPixelFormatBGRA8Unorm_sRGB'],
            f'{label} poster mapper must preserve inputs unless eligible and map XR10 to BGRA8')
    require(re.search(r'default\s*:\s*return\s+format\s*;', format_fn) is not None,
            f'{label} poster mapper must preserve every ordinary/unrecognized format')
    require(re.search(r'if\s*\(!nuwaIsIos18AegirPoster\(\)\)\s*return\s*;', install_fn) is not None and
            'original(object, selector, nuwaIos18PosterFormat(format));' in install_fn and
            'original(object, mtkSel, nuwaIos18PosterFormat(format));' in install_fn,
            f'{label} CAMetalLayer/MTKView setters must be gated and call the shared poster mapper')

    require(re.search(
        r'const\s+MTLPixelFormat\s+posterFmt\s*=\s*nuwaIos18PosterFormat\(desc\.pixelFormat\)\s*;\s*'
        r'if\s*\(posterFmt\s*!=\s*desc\.pixelFormat\)\s*\{\s*'
        r'MTLTextureDescriptor\s*\*compatDesc\s*=\s*\[desc\s+copy\]\s*;\s*'
        r'compatDesc\.pixelFormat\s*=\s*posterFmt\s*;\s*'
        r'return\s*\[self\s+newTextureWithDescriptor:compatDesc\]\s*;\s*\}',
        device, re.S) is not None,
        f'{label} newTextureWithDescriptor must map XR10 via nuwaIos18PosterFormat for iOS 18 Poster processes')

    require(re.search(
        r'MTLPixelFormat\s+reqFmt\s*=\s*ca\.pixelFormat\s*;\s*'
        r'#if\s+!TARGET_OS_OSX\s*&&\s*!defined\(NM_V2_HOST_TEST\)\s*'
        r'extern\s+MTLPixelFormat\s+nuwaIos18PosterFormat\(MTLPixelFormat\)\s*;\s*'
        r'reqFmt\s*=\s*nuwaIos18PosterFormat\(reqFmt\)\s*;\s*#endif\s*'
        r'const\s+MTLPixelFormat\s+physical\s*=\s*nm_v2_is_xr10_mtl_format\(reqFmt\)\s*'
        r'\?\s*MTLPixelFormatRGBA16Float\s*:\s*reqFmt\s*;\s*'
        r'const\s+uint16_t\s+mapped\s*=\s*nm_v2_map_mtl_pixel_format\(\(uint64_t\)physical\)\s*;',
        device, re.S) is not None,
        f'{label} PSO physical format must apply nuwaIos18PosterFormat before nm_v2_is_xr10_mtl_format')

    # Exercise the exact guard/mapping contract without claiming an ObjC build.
    format_map = {
        550: 'MTLPixelFormatBGRA8Unorm',
        'MTLPixelFormatBGRA10_XR': 'MTLPixelFormatBGRA8Unorm',
        'MTLPixelFormatBGR10_XR': 'MTLPixelFormatBGRA8Unorm',
        551: 'MTLPixelFormatBGRA8Unorm_sRGB',
        'MTLPixelFormatBGRA10_XR_sRGB': 'MTLPixelFormatBGRA8Unorm_sRGB',
        'MTLPixelFormatBGR10_XR_sRGB': 'MTLPixelFormatBGRA8Unorm_sRGB',
    }

    def simulate(process_name, os_major, pixel_format):
        if 'Poster' not in process_name or os_major != 18:
            return pixel_format
        return format_map.get(pixel_format, pixel_format)

    simulations = (
        ('AegirPoster', 18, 550, 'MTLPixelFormatBGRA8Unorm'),
        ('WeatherPoster', 18, 'MTLPixelFormatBGRA10_XR', 'MTLPixelFormatBGRA8Unorm'),
        ('MercuryPosterExtension', 18, 'MTLPixelFormatBGR10_XR', 'MTLPixelFormatBGRA8Unorm'),
        ('Unity2025Poster', 18, 551, 'MTLPixelFormatBGRA8Unorm_sRGB'),
        ('CollectionsPoster', 18, 'MTLPixelFormatBGRA10_XR_sRGB', 'MTLPixelFormatBGRA8Unorm_sRGB'),
        ('PosterBoard', 18, 'MTLPixelFormatBGR10_XR_sRGB', 'MTLPixelFormatBGRA8Unorm_sRGB'),
        ('AegirPoster', 17, 550, 550),
        ('WeatherPoster', 19, 551, 551),
        ('SpringBoard', 18, 550, 550),
        ('backboardd', 18, 'MTLPixelFormatBGRA10_XR', 'MTLPixelFormatBGRA10_XR'),
        ('Aweme', 18, 'MTLPixelFormatBGRA10_XR', 'MTLPixelFormatBGRA10_XR'),
        ('MobileSlideShow', 18, 550, 550),
        ('AegirPoster', 18, 'MTLPixelFormatRGBA8Unorm', 'MTLPixelFormatRGBA8Unorm'),
    )
    for process_name, os_major, pixel_format, expected in simulations:
        got = simulate(process_name, os_major, pixel_format)
        require(got == expected,
                f'{label} poster simulation mismatch for {process_name}/iOS {os_major}/'
                f'{pixel_format}: {got!r} != {expected!r}')


def check_poster_sources(root):
    objc = Path(root) / 'objc/NativeAdrenoMetalV2'
    compat = (objc / 'NuwaIos18Compat.mm').read_text(encoding='utf-8')
    device = (objc / 'NativeAdrenoMetalV2.mm').read_text(encoding='utf-8')
    require(compat.rstrip().endswith('\n#endif'), 'NuwaIos18Compat.mm truncated before final #endif')
    check_poster_mapping(compat, device, 'applied NativeMetal')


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
    for needle in ('os_abi = ["ios-18.6.2-22G100", "ios-18.6.2-22G100-d93ap", "ipados-27.0.1-24A446"',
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
    # Verify every 0002 hunk count and each file-tail sentinel; apply --stat alone
    # does not prove that all declared hunk lines are present in the patch text.
    require(t2.endswith('\n'), '0002 patch is missing its final newline (possible truncation)')
    t2_hunks = parse_unified_hunks(t2, EXPECTED_PATCHES[1])
    expected_hunk_paths = [
        'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        'objc/NativeAdrenoMetalV2/NuwaIos18Compat.mm',
        'objc/NativeAdrenoMetalV2/shaders/scanout_convert.ll',
    ]
    require([h['path'] for h in t2_hunks] == expected_hunk_paths,
            f'0002 hunk/file sequence mismatch: {[h["path"] for h in t2_hunks]!r}')
    require(t2_hunks[2]['header'] == f'@@ -0,0 +1,{sum(line.startswith("+") for line in t2_hunks[2]["body"])} @@' and
            t2_hunks[2]['body'][-1] == '+#endif',
            '0002 NuwaIos18Compat.mm hunk length or trailing #endif mismatch')
    require(t2_hunks[3]['header'] == f'@@ -0,0 +1,{sum(line.startswith("+") for line in t2_hunks[3]["body"])} @@' and
            t2_hunks[3]['body'][-1].startswith('+!32 = !{i32 3'),
            '0002 scanout_convert.ll hunk length or trailing metadata mismatch')
    require(t2_hunks[1]['body'][-1].strip().startswith('nm_v2_oslog_err("newRenderPSO -> nil (unsupported color[%lu]'),
            '0002 NativeAdrenoMetalV2.mm final context line missing or truncated')
    compat_from_patch = '\n'.join(line[1:] for line in t2_hunks[2]['body'] if line.startswith('+'))
    device_from_patch = materialize_hunk(t2_hunks[0]) + '\n' + materialize_hunk(t2_hunks[1])
    check_poster_mapping(compat_from_patch, device_from_patch, '0002 patch')
    added_lines = [ln[1:] for ln in t2.splitlines() if ln.startswith('+') and not ln.startswith('+++')]
    added_code = '\n'.join(added_lines)
    added_no_comments = '\n'.join(ln for ln in added_lines if not ln.lstrip().startswith('//'))
    for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
        require(forbidden not in added_no_comments, f'0002 NuwaIos18Compat.mm must not contain {forbidden} (release audit)')
    for needle in (
        '0xe6, 0x2e, 0x07, 0x9c',
        '0x62, 0xa1, 0xb0, 0x03',
        '0x184772a7c',
        'strstr(name, "Poster") != nullptr',
        'operatingSystemVersion.majorVersion == 18',
        'nuwaInstallIos18PixelFormatCompat();',
        'case MTLPixelFormatBGRA10_XR:',
        'case MTLPixelFormatBGRA10_XR_sRGB:',
        'case MTLPixelFormatBGR10_XR:',
        'case MTLPixelFormatBGR10_XR_sRGB:',
        'nuwaIsIos18AegirPoster() ? MTLPixelFormatBGRA8Unorm : format;',
        'nuwaIsIos18AegirPoster() ? MTLPixelFormatBGRA8Unorm_sRGB : format;',
        'setColorPixelFormat:',
        'const MTLPixelFormat posterFmt = nuwaIos18PosterFormat(desc.pixelFormat);',
        'reqFmt = nuwaIos18PosterFormat(reqFmt);',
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
        '550 => PixelFormat::Bgra8Unorm as u16',
        'nm_v2_ensure_pxg_ycbcr_matrix_setup',
        'nuwaSpringBoardCompatCtor',
    ):
        require(needle in t4, f'0004 missing expected token: {needle}')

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
        '_ycbcrCscLastSampleHash',
        'nm_v2_ycbcr_csc_sample_hash',
        'nm_v2_is_ycbcr_apple_rgb_fmt',
        'nm_v2_is_ycbcr_srgb_mtl_fmt',
        'rawMtlFmt == 520u',
        'rawMtlFmt >= 540u && rawMtlFmt <= 548u',
        'useV546YcbcrDirect',
        'useV546YcbcrShadow',
        'NM_FMT_RGBA8_UNORM_SRGB',
        'NM_FMT_BGRA8_UNORM_SRGB',
    ):
        require(needle in t6, f'0006 missing expected token: {needle}')

    t7 = patch_texts[EXPECTED_PATCHES[6]]
    t7_added = '\n'.join(
        ln[1:] for ln in t7.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    t7_no_comments = '\n'.join(ln for ln in t7_added.splitlines() if not ln.lstrip().startswith('//'))
    for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
        require(forbidden not in t7_no_comments, f'0007 must not contain {forbidden}')
    for needle in (
        'nuwa_ios18_poster_guard_mode',
        'MercuryPosterExtension',
        'PosterBoard',
        'NUWA_MERCURY_GPU_ENABLE',
        'mercury-gpu=0',
        'wallpaper-freeze=1',
        'nuwa-mercury-guard skip',
        'nuwa-wallpaper-freeze armed',
        'nuwaSkipGpuSubmit',
        'gNuwaWallpaperFrozen',
    ):
        require(needle in t7_added, f'0007 missing expected token: {needle}')

    t8 = patch_texts[EXPECTED_PATCHES[7]]
    for required_file in (
        'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        'objc/NativeAdrenoMetalV2/shaders/scanout_convert.ll',
        'rust/native-metal-v2-ffi/src/lib.rs',
    ):
        require(f'diff --git a/{required_file} b/{required_file}' in t8,
                f'0008 missing file hunk: {required_file}')
    t8_added = '\n'.join(
        ln[1:] for ln in t8.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    t8_no_comments = '\n'.join(ln for ln in t8_added.splitlines() if not ln.lstrip().startswith('//'))
    for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
        require(forbidden not in t8_no_comments, f'0008 must not contain {forbidden}')
    for needle in (
        'OpenGLES.framework/libGLVMPlugin.dylib',
        '/usr/lib/libLLVM.dylib',
        'oglCodeGenServiceInitialize',
        'oglCodeGenServiceGenerateIR',
        'GLIR codegen ios18 fallback unavailable',
        'staging BO; A2D takes the x/y origins',
        '_stagedTiledCopyFromTexture:s',
        'nm_v2_xr10_is_2p_a8',
        '(uint64_t)fmt == 550ULL',
        'mtlFmt == 551u',
        'nm_v2_b3a8_alpha_plane',
        'nm_v2_shadow_b3a8_alpha_plane',
        'alphaPlane',
        'rawMtlFmt == 520u;',
        'BOOL forceUpload',
        'tex->_iosurfaceRoot->_res.token_id, 0u, 0u',
        '550 => PixelFormat::Rgba16Float as u16',
        '551 => PixelFormat::Rgba16Float as u16',
        '2x2 bilinear',
        '%w00 = mul i32',
        '%sx0 = select i1',
    ):
        require(needle in t8_added, f'0008 missing expected token: {needle}')

    t9 = patch_texts[EXPECTED_PATCHES[8]]
    t9_added = '\n'.join(
        ln[1:] for ln in t9.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    t9_no_comments = '\n'.join(ln for ln in t9_added.splitlines() if not ln.lstrip().startswith('//'))
    for forbidden in ('@synchronized', '@try', '@catch', '@throw'):
        require(forbidden not in t9_no_comments, f'0009 must not contain {forbidden}')
    for needle in (
        '0x34343466u',
        'nm_v2_is_poster_or_wallpaper_proc',
        'gNmWsExternalUpdateTid',
        'nm_v2_is_ws_update_thread',
        'strongSelf->_pipelineCache.count > 384u',
        '(1u << 1) | (1u << 2) | (1u << 3) | (1u << 4)',
        'struct NMAsyncPipelinePool',
        '_ycbcrCpuIosurface',
        'nm_v2_convert_ycbcr_2p_rows',
        'nmRefreshYCbCrCpuFromIOSurfaceForced:',
        '_writesIoSurface',
        'NM_CG_SURFACE_WAIT',
        'kMinMmapBytes',
        'MADV_DONTNEED',
        'OpenGLES.framework/libLLVM.dylib',
        'newRenderPSO:vs',
        'newRenderPSO:fs',
        'newComputePSO:cs',
        '[descriptor copy]',
    ):
        require(needle in t9_added, f'0009 missing expected token: {needle}')

    for name, tokens in zip(EXPECTED_PATCHES[9:11], (
        ('nm_v2_ycbcr_locked_planes', 'nm_v2_ycbcr_upload_cpu', 'nm_v2_ycbcr_combined_request',
         'wrapped->_desc.pixelFormat = rgbViewFmt;', 'ycbcr_import path=',
         'ycbcrShaderMatrix', 'convertBiPlanarYCbCr',
         'NMV2YcbcrPath::RawDirect', 'NMV2YcbcrPath::RawShadow',
         'NMV2YcbcrPath::V546Direct', 'NMV2YcbcrPath::V546Shadow'),
        ('nm_v2_short_ubo_grows', '_vsShortUboMask', '_fsShortUboMask',
         'declUboSz, &packedBytes', 'setBlendColorRed:0.0f'),
    )):
        hunks = parse_unified_hunks(patch_texts[name], name)
        added = '\n'.join(line[1:] for h in hunks for line in h['body'] if line.startswith('+'))
        for token in tokens:
            require(token in added, f'{name} missing {token}')
        for token in ('@synchronized', '@try', '@catch', '@throw', 'waitUntilCompleted'):
            require(token not in added, f'{name} adds prohibited operation: {token}')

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
        pm4_src = (nm_src / 'cpp/pm4-a740/src/ib_writer.cpp').read_text(encoding='utf-8')
        for token in ('NATIVE_METAL_DISABLE_FAST_CLEAR_SYNC', 'NATIVE_METAL_DISABLE_CS_TEX_UCHE',
                      'disable_cs_tex_uche', 'disable_fast_clear_sync'):
            require(token in pm4_src,
                    f'NativeMetal upstream missing expected A740 coherency token: {token}')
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
