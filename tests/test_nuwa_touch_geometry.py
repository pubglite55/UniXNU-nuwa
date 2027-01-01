#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host regression for the FTM5/HID/D93-vs-D64 touch and GOP scanout geometry.

python -B tests/test_nuwa_touch_geometry.py [--gop DIR] [--device DIR]
                                            [--cc gcc] [--cxx g++]

Verifies, from source and pure headers only (no device, USB, IOKit or target):
  * FTM5 raw 1440x3200 (or 14400x32000) scales linearly onto the 30480x20320
    HID axes, and NativeHidInput maps that to the 0..32767 report; the reported
    point is therefore a linear fraction of the physical panel.
  * GOP cover geometry: D93 1206x2622 -> 1180x2622 at x=13; D64 1284x2778 ->
    1250x2778 at x=17; full-frame blit (dpu-scale=0, topology rejected, rotated,
    unusable stride) maps the whole srcRect to the 1440x3200 panel, not cover.
  * Alignment: linear touch matches the full-frame branch exactly; the cover
    branch has a linear error, 0 at the centre and +-srcX logical pixels at the
    left/right edges (+-13 D93, +-17 D64), vertically 0 on both canvases.
  * Differential: a fixed crop applied unconditionally on the FTM5 side fixes at
    most one branch and breaks the others (D93 fixed crop: 13 px error on D93
    full-frame, 74 px on D64 cover, 91 px on D64 full-frame). Production touch
    sources must not contain such a constant.
  * Preserved behaviour: +-1 HID X keep-alive dither, tap-to-wake in physical
    panel space, wake/sleep hooks and the touch-flip/super calibration args.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
PATCH_DIR = 'patches/gopframebuffer'
GEOMETRY = 'NativeDpuGeometry.h'

# Branch markers that must exist in the GOP patch series (0016/0019): the scaler
# is armed only under the scaler/two-pipe/non-rotated topology checks; dpuScaled
# needs a full canvas rect; the dstFull blit path stretches srcRect to the full
# panel instead of cover-cropping.
GOP_MARKERS = (
    'computeScaleGeometry',
    'dpu-scale',
    'dpu-aspect',
    'video.v_width!=1440 || video.v_height!=3200',
    'video.v_rotate',
    'src0!=half || src1!=half',
    'outX1>panelW/2',
    'linearRgb32',
    'dpuScale=true;dpuPanelW=panelW;dpuPanelH=panelH;',
    'directFault=true;',
    'const bool dpuScaled=!nativeFull && fullSourceCanvas && sourceStride<=0xffffu &&',
    'const bool fullSourceCanvas=dstFull && !srcRect[0] && !srcRect[1];',
    'if(dstFull) {',
    'scanDst[0]=0;scanDst[1]=0;scanDst[2]=dstW;scanDst[3]=dstH;',
    'flipScaled(directSlots[slot].iova,uint32_t(sourceStride),srcW,srcH);',
    'if(!native_dpu_geom::geometryValid(geom,canvasW,canvasH))return;',
)

# Touch sources must stay in physical-panel space: no canvas/crop constants.
TOUCH_SOURCES = ('package/NuwaFtm5Core.h', 'package/NuwaFtm5Touch.cpp', 'package/NuwaTapToWakeCore.h')
TOUCH_FORBIDDEN = ('1180', '1250', '1206', '2622', '1284', '2778', 'srcX',
                   'computeScaleGeometry', 'dpuAspect', 'NativeDpuGeometry')
TOUCH_PRESERVED = {
    'package/NuwaFtm5Core.h': (
        'NUWA_FTM5_HID_MAX_X = 30480',
        'NUWA_FTM5_HID_MAX_Y = 20320',
        'NUWA_FTM5_SUPER_MAX_X = 14400',
        'NUWA_FTM5_SUPER_MAX_Y = 32000',
        'NUWA_FTM5_STD_MAX_X = 1440',
        'NUWA_FTM5_STD_MAX_Y = 3200',
    ),
    'package/NuwaFtm5Touch.cpp': (
        'ditherPhase',
        'maybeKeepalive',
        'if (dither) x = (x + 1 < NUWA_FTM5_HID_MAX_X) ? (x + 1) : (x - 1);',
        'nuwa_ftm5_pack_raw',
        'kTapWakePowerMask',
        'nuwa_touch_on_display_sleep',
        'nuwa_touch_on_display_wake',
        '"touch-flip-x"',
        '"touch-flip-y"',
        '"touch-super"',
        '"tap-to-wake"',
    ),
    'package/NuwaTapToWakeCore.h': (
        '#define NUWA_TTW_X_MAX          1440',
        '#define NUWA_TTW_Y_MAX          3200',
        '#define NUWA_TTW_EDGE_X         50',
        '#define NUWA_TTW_EDGE_Y         112',
    ),
}


def require(ok, reason):
    if not ok:
        raise SystemExit('FAIL: ' + reason)


def patch_texts(device):
    paths = sorted((device / PATCH_DIR).glob('*.patch'))
    require(paths, f'no patches under {PATCH_DIR}')
    return [(p.name, p.read_text(encoding='utf-8', errors='replace')) for p in paths]


def extract_geometry_header(patches, out_dir):
    """Apply the NativeDpuGeometry.h hunks of the sorted patch series to an empty file."""
    lines = []
    seen = False
    for name, text in patches:
        marker = f'diff --git a/{GEOMETRY} b/{GEOMETRY}'
        if marker not in text:
            continue
        seen = True
        section = text[text.index(marker):]
        nxt = section.find('\ndiff --git ', 1)
        if nxt != -1:
            section = section[:nxt]
        for hunk in re.finditer(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@[^\n]*\n((?:(?!^@@ |^diff --git ).*\n?)*)',
                                section, re.M):
            old_start = int(hunk.group(1))
            old_count = int(hunk.group(2) or '1')
            body = hunk.group(5).splitlines()
            old = [ln[1:] for ln in body if ln.startswith((' ', '-'))]
            new = [ln[1:] for ln in body if ln.startswith((' ', '+'))]
            require(len(old) == old_count, f'{name}: {GEOMETRY} hunk old count mismatch')
            if old_count == 0:
                require(old_start == 0 and not lines, f'{name}: unexpected insert into {GEOMETRY}')
                lines = new
            else:
                lo = old_start - 1
                require(lo >= 0 and lo + old_count <= len(lines), f'{name}: hunk out of range')
                require(lines[lo:lo + old_count] == old, f'{name}: hunk context mismatch')
                lines[lo:lo + old_count] = new
    require(seen and lines, f'{GEOMETRY} not produced by the patch series')
    header = out_dir / GEOMETRY
    header.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    return header


def check_geometry_header(header):
    text = header.read_text(encoding='utf-8')
    require('#define NATIVE_DPU_GEOMETRY_SEAM 1' in text, '0019 seam geometry not applied')
    require('computeScaleGeometry' in text and 'geometryValid' in text, 'geometry helpers missing')
    require('preserveAspect' in text and 'pipeFetchX' in text and 'phaseInitX' in text,
            'cover/seam geometry markers missing')


def check_gop_sources(device, patches, gop_dir):
    combined = '\n'.join(text for _, text in patches)
    for marker in GOP_MARKERS:
        require(marker in combined, f'GOP patch series missing branch marker: {marker!r}')
    # dstFull must map the complete srcRect to the physical panel; the cover crop
    # is computed only by computeScaleGeometry for the scaler branch.
    require('dstW=(uint32_t)video.v_width,dstH=(uint32_t)video.v_height' in combined,
            'physical panel dimensions from PE_current_console missing')
    require('dpuPanelW/2,dpuPanelH' in combined, 'two-pipe half-panel scaler output missing')
    if gop_dir:
        source = gop_dir / 'NativeLegacyDisplay.cpp'
        require(source.is_file(), f'--gop has no NativeLegacyDisplay.cpp: {gop_dir}')
        text = source.read_text(encoding='utf-8', errors='replace')
        for marker in ('dpu-scale', 'dpu-aspect', 'video.v_rotate', 'src0!=half', 'dstFull',
                       'flipScaled', 'computeScaleGeometry'):
            require(marker in text, f'patched NativeLegacyDisplay.cpp missing {marker!r}')


def check_touch_sources(device):
    for rel in TOUCH_SOURCES:
        path = device / rel
        require(path.is_file(), f'missing {rel}')
        text = path.read_text(encoding='utf-8')
        for word in TOUCH_FORBIDDEN:
            require(word not in text, f'{rel}: unexpected canvas/crop constant {word!r} in touch path')
        for marker in TOUCH_PRESERVED[rel]:
            require(marker in text, f'{rel}: preserved behaviour missing: {marker!r}')
    # No touch boot argument for a fixed crop exists in the reader.
    touch = (device / 'package/NuwaFtm5Touch.cpp').read_text(encoding='utf-8')
    require(not re.search(r'PE_parse_boot_argn\("touch-(?:crop|cover|srcx)', touch),
            'unexpected touch crop boot argument')
    # The display and touch drivers are not cross-wired: FTM5 has no reference to
    # the GOP scaler state or the geometry header.
    core = (device / 'package/NuwaFtm5Core.h').read_text(encoding='utf-8')
    require('native_legacy_direct' not in touch and 'native_legacy_direct' not in core,
            'touch path reads GOP diagnostics directly')


def check_board(device):
    board = tomllib.loads((device / 'board.toml').read_text('utf-8'))
    base = board['payload']['kernel_args']
    d93 = board['os_overrides']['ios-18.6.2-22G100-d93ap']['payload']['kernel_args']
    for name, args, w, h in (('D64', base, '1284', '2778'), ('D93', d93, '1206', '2622')):
        require(f'fb-logical-w={w}' in args and f'fb-logical-h={h}' in args,
                f'{name}: logical canvas must stay {w}x{h}')
        require('touch=4' in args and 'touch-hid=1' in args, f'{name}: FTM5 touch args changed')
        require('dpu-scanout=2' in args, f'{name}: direct scanout arg changed')
        require(not any(a.startswith(('dpu-scale=0', 'dpu-aspect=0')) for a in args),
                f'{name}: scaler/cover default disabled')
        require(not any(a.startswith(('touch-crop', 'touch-cover')) for a in args),
                f'{name}: unexpected touch crop arg')
        require('dpu-scale=' not in ' '.join(args) and 'dpu-aspect=' not in ' '.join(args),
                f'{name}: unexpected scaler override')


def check_native_hid(device):
    path = device / 'drivers/ShengHidInput/NativeHidInput.cpp'
    if not path.is_file():
        print('  NOTE: drivers/ShengHidInput submodule not checked out; '
              'HID normalization modelled from the pinned 30480x20320 -> 0..32767 mapping')
        return
    text = path.read_text(encoding='utf-8', errors='replace')
    for marker in ('transformCoordinate(xs[i],30480)', 'transformCoordinate(ys[i],20320)',
                   '(long long)value*32767/(maximum-1)', '0x26,0xff,0x7f',
                   'normalised to 0..32767'):
        require(marker in text, f'NativeHidInput.cpp: HID normalization marker missing: {marker!r}')


def run(cmd, cwd):
    sp.run(cmd, check=True, cwd=cwd)


def execute(cmd, cwd, tag):
    proc = sp.run(cmd, capture_output=True, text=True, cwd=cwd)
    if proc.returncode != 0:
        raise SystemExit(f'FAIL: {tag}: exit {proc.returncode}\n{proc.stdout}{proc.stderr}')
    return proc.stdout.strip()


def build_and_run(device, geom_dir, cc, cxx):
    package = device / 'package'
    with tempfile.TemporaryDirectory(prefix='nuwa-touch-geom-') as tmp:
        work = Path(tmp).resolve()
        exe = work / ('host.exe' if os.name == 'nt' else 'host')
        cexe = work / ('core.exe' if os.name == 'nt' else 'core')
        for std in ('c++17', 'gnu++2b'):
            for opt in ('-O0', '-O2'):
                run([cxx, f'-std={std}', opt, '-Wall', '-Wextra', '-Werror',
                     '-I', str(package), '-I', str(geom_dir),
                     str(HERE / 'nuwa_touch_geometry.cpp'), '-o', str(exe)], work)
                out = execute([str(exe)], work, f'{std} {opt}')
                require('PASS: nuwa_touch_geometry_host' in out, f'{std} {opt}: missing PASS')
                print(f'  {std} {opt}: {out}')
        for opt in ('-O0', '-O2'):
            run([cc, '-std=c11', opt, '-Wall', '-Wextra', '-Werror',
                 '-I', str(package), str(HERE / 'nuwa_touch_core_c.c'), '-o', str(cexe)], work)
            out = execute([str(cexe)], work, f'c11 {opt}')
            require('PASS: nuwa_touch_core_c' in out, f'c11 {opt}: missing PASS')
            print(f'  c11 {opt}: {out}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', type=Path, default=ROOT)
    parser.add_argument('--gop', type=Path, help='Optional patched GopFramebuffer checkout')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
    args = parser.parse_args()
    device = args.device.resolve()
    patches = patch_texts(device)
    with tempfile.TemporaryDirectory(prefix='nuwa-touch-geom-hdr-') as tmp:
        header = extract_geometry_header(patches, Path(tmp).resolve())
        check_geometry_header(header)
        check_gop_sources(device, patches, args.gop.resolve() if args.gop else None)
        check_touch_sources(device)
        check_board(device)
        check_native_hid(device)
        build_and_run(device, header.parent, args.cc, args.cxx)
    print('PASS: nuwa touch/display geometry host checks (source + pure headers only; '
          'no device, target link or hardware verified)')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, sp.SubprocessError) as e:
        print(f'nuwa touch geometry: {e}', file=sys.stderr)
        sys.exit(2)
