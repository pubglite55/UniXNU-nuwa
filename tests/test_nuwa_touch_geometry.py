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

HID normalization has two explicitly separated modes:
  * default: model verification. If the pinned drivers/ShengHidInput checkout is
    not present locally, the 30480x20320 -> 0..32767 mapping is only modelled and
    the output says so; a non-pinned local copy is checked for the markers but is
    still reported as non-pinned (model evidence only).
  * --strict-hid: requires the pinned commit's NativeHidInput.cpp to be present
    locally and its version provable (git HEAD of the submodule checkout, or
    --hid-src inside a checkout at the expected commit). Missing, unversioned or
    mismatched sources fail clearly. Nothing is fetched from the network.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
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
    # latchRequest transient: the direct/cover branch requires !latchRequest and
    # kickOnce defers/stages while a latch is pending; rotation is rejected.
    'sourceStride<=0xffffu && !latchRequest) {',
    'if(!nativeFull && !fenceChecked && (!fullSourceCanvas || gpuBypass)',
    'if(latchRequest) {stat(2);return;}',
    'if(!latchRequest && !snapshotPin.hasDeferredRetire())flipStagedNow();',
    'if(gopDirectPipeline)tryStageNext();',
    'video.v_depth!=32 || video.v_rotate ||',
)

# Pinned drivers/ShengHidInput gitlink at bd6aa29 and the markers the pinned
# NativeHidInput.cpp must carry for the model to be pinned-source evidence.
PINNED_HID_COMMIT = '114061452959a547aaa08f9ca5aa54033394ca2f'
HID_MARKERS = (
    'transformCoordinate(xs[i],30480)',
    'transformCoordinate(ys[i],20320)',
    '(long long)value*32767/(maximum-1)',
    '0x26,0xff,0x7f',
    'normalised to 0..32767',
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


def git_status(args, cwd=None):
    """Return (returncode, stdout) or (None, None) when git is unavailable."""
    if shutil.which('git') is None:
        return None, None
    try:
        proc = sp.run(['git', *args], capture_output=True, text=True, cwd=cwd, timeout=15)
    except (OSError, sp.SubprocessError):
        return None, None
    return proc.returncode, proc.stdout.strip()


def git_out(args, cwd=None):
    rc, out = git_status(args, cwd)
    return out if rc == 0 else None


def gitlink_commit(device):
    out = git_out(['-C', str(device), 'ls-tree', 'HEAD', '--', 'drivers/ShengHidInput'])
    if not out:
        return None
    m = re.match(r'160000 commit ([0-9a-f]{40})\tdrivers/ShengHidInput', out)
    return m.group(1) if m else None


def hid_source_version(src):
    """Return (commit, how) only for the clean checked-in NativeHidInput.cpp of its own checkout.

    Commit equality alone is not enough: the canonical relative path of the
    pinned commit is NativeHidInput.cpp, so a dirty worktree (including staged
    edits), an untracked file, a differently named file, or a same-named file in
    a wrong directory of another repo must not pass as pinned source. Normal
    CRLF checkouts stay valid because both git diff and git hash-object apply
    the repository's filters.
    """
    if src.name != 'NativeHidInput.cpp':
        return None, f'file name {src.name!r} is not NativeHidInput.cpp'
    top = git_out(['-C', str(src.parent), 'rev-parse', '--show-toplevel'])
    if not top:
        return None, 'no local git metadata'
    root = Path(top).resolve()
    if os.path.normcase(str(root)) != os.path.normcase(str(src.parent.resolve())):
        return None, f'tracked by outer repo {root.name}, not its own checkout (wrong directory)'
    rel = src.resolve().relative_to(root).as_posix()
    if rel != 'NativeHidInput.cpp':
        return None, f'canonical path is NativeHidInput.cpp, found {rel}'
    rc, _ = git_status(['-C', str(root), 'ls-files', '--error-unmatch', '--', rel])
    if rc != 0:
        return None, f'{rel} is not tracked in this checkout'
    rc, _ = git_status(['-C', str(root), 'diff', '--quiet', 'HEAD', '--', rel])
    if rc != 0:
        return None, f'{rel} differs from HEAD (uncommitted or staged change)'
    head_blob = git_out(['-C', str(root), 'rev-parse', f'HEAD:{rel}'])
    work_blob = git_out(['-C', str(root), 'hash-object', '--', rel])
    if not head_blob or head_blob != work_blob:
        return None, f'{rel} content does not match HEAD blob ({head_blob} vs {work_blob})'
    sha = git_out(['-C', str(root), 'rev-parse', 'HEAD'])
    return (sha, 'clean tracked NativeHidInput.cpp at its checkout root') if sha else (None, 'git HEAD unreadable')


def verify_hid_source(src, expected, strict, quiet=False):
    """Separate pinned-source verification from model-only evidence."""
    def say(msg):
        if not quiet:
            print(msg)
    if not src.is_file():
        if strict:
            raise SystemExit(f'FAIL: strict HID: pinned NativeHidInput.cpp not found locally at {src} '
                             f'(expected commit {expected}); local sources only, no fetch')
        say(f'  NOTE: HID model-only: pinned drivers/ShengHidInput {expected[:12]} is not checked out at {src}; '
            'normalization modelled as 30480x20320 -> 0..32767')
        return 'model-only'
    text = src.read_text(encoding='utf-8', errors='replace')
    missing = [m for m in HID_MARKERS if m not in text]
    if missing:
        raise SystemExit(f'FAIL: {src}: HID normalization markers missing: {missing}')
    sha, how = hid_source_version(src)
    if sha == expected:
        say(f'  HID: pinned-source-verified ({src} @ {sha}, {how})')
        return 'pinned-source-verified'
    if strict:
        raise SystemExit(f'FAIL: strict HID: source at {src} is not pinned commit {expected} '
                         f'(found: {sha or "unknown"} — {how}); local sources only, no fetch')
    say(f'  NOTE: HID model-only: markers verified on non-pinned source ({sha or "unversioned"}, {how}); '
        f'pinned {expected[:12]} not available locally')
    return 'non-pinned-version'


def self_test_strict_hid():
    """Prove the strict/mismatch/missing/unversioned behaviour on a synthetic local fixture."""
    if shutil.which('git') is None:
        print('  NOTE: strict-HID self-test skipped (git not on PATH)')
        return
    fixture = '// synthetic fixture for strict-HID mode tests only\n' + '\n'.join(f'// {m}' for m in HID_MARKERS) + '\n'
    with tempfile.TemporaryDirectory(prefix='nuwa-touch-hid-') as tmp:
        work = Path(tmp).resolve()
        repo = work / 'hid'
        repo.mkdir()
        sp.run(['git', '-C', str(repo), 'init', '-q'], check=True, capture_output=True)
        src = repo / 'NativeHidInput.cpp'
        src.write_text(fixture, encoding='utf-8', newline='\n')
        sp.run(['git', '-C', str(repo), 'add', 'NativeHidInput.cpp'], check=True, capture_output=True)
        sp.run(['git', '-C', str(repo), '-c', 'user.name=fixture', '-c', 'user.email=fixture@example.invalid',
                '-c', 'commit.gpgsign=false', 'commit', '-q', '-m', 'fixture'], check=True, capture_output=True)
        head = git_out(['-C', str(repo), 'rev-parse', 'HEAD'])
        require(head, 'strict-HID self-test: fixture commit failed')

        def expect_reject(label, fn):
            try:
                fn()
            except SystemExit as e:
                require('FAIL: strict HID' in str(e), f'strict-HID self-test: {label} wrong error')
            else:
                raise SystemExit(f'FAIL: strict-HID self-test: {label} was accepted')

        require(verify_hid_source(src, head, strict=True, quiet=True) == 'pinned-source-verified',
                'strict-HID self-test: matching fixture not verified')
        expect_reject('mismatched commit', lambda: verify_hid_source(src, '0' * 40, strict=True, quiet=True))
        expect_reject('missing file', lambda: verify_hid_source(work / 'absent.cpp', head, strict=True, quiet=True))

        # HEAD matches the pin, but the worktree file was edited (markers kept):
        # commit equality alone must not count as pinned-source verification.
        src.write_text(fixture + '// dirty edit\n', encoding='utf-8', newline='\n')
        expect_reject('dirty worktree', lambda: verify_hid_source(src, head, strict=True, quiet=True))
        require(verify_hid_source(src, head, strict=False, quiet=True) == 'non-pinned-version',
                'strict-HID self-test: dirty worktree not reported as non-pinned in default mode')
        # Staged change (index differs from HEAD) is not pinned source either.
        sp.run(['git', '-C', str(repo), 'add', 'NativeHidInput.cpp'], check=True, capture_output=True)
        expect_reject('staged change', lambda: verify_hid_source(src, head, strict=True, quiet=True))
        sp.run(['git', '-C', str(repo), 'reset', '-q', 'HEAD', '--', 'NativeHidInput.cpp'],
               check=True, capture_output=True)
        src.write_text(fixture, encoding='utf-8', newline='\n')
        require(verify_hid_source(src, head, strict=True, quiet=True) == 'pinned-source-verified',
                'strict-HID self-test: restored fixture not verified')

        # Untracked file with the same content and markers inside the pinned repo.
        other = repo / 'NotTheSource.cpp'
        other.write_text(fixture, encoding='utf-8', newline='\n')
        expect_reject('untracked other file', lambda: verify_hid_source(other, head, strict=True, quiet=True))
        # Tracked but wrongly named file in the same pinned repository.
        sp.run(['git', '-C', str(repo), 'add', 'NotTheSource.cpp'], check=True, capture_output=True)
        sp.run(['git', '-C', str(repo), '-c', 'user.name=fixture', '-c', 'user.email=fixture@example.invalid',
                '-c', 'commit.gpgsign=false', 'commit', '-q', '-m', 'other'], check=True, capture_output=True)
        head2 = git_out(['-C', str(repo), 'rev-parse', 'HEAD'])
        require(head2, 'strict-HID self-test: second fixture commit failed')
        expect_reject('tracked other file', lambda: verify_hid_source(other, head2, strict=True, quiet=True))
        require(verify_hid_source(other, head2, strict=False, quiet=True) == 'non-pinned-version',
                'strict-HID self-test: wrong file name not reported as non-pinned')
        require(verify_hid_source(src, head2, strict=True, quiet=True) == 'pinned-source-verified',
                'strict-HID self-test: clean tracked source rejected after second commit')

        # Local copy outside any checkout stays model-only in default mode.
        loose = work / 'loose.cpp'
        loose.write_text(fixture, encoding='utf-8', newline='\n')
        require(verify_hid_source(loose, head2, strict=False, quiet=True) == 'non-pinned-version',
                'strict-HID self-test: unversioned copy not reported as non-pinned')
        expect_reject('unversioned strict', lambda: verify_hid_source(loose, head2, strict=True, quiet=True))

        # Same-named file in a wrong directory of another repo (tracked in the
        # outer repo's tree, not a checkout rooted at the file's directory).
        other_repo = work / 'outer'
        wrong_dir = other_repo / 'drivers' / 'ShengHidInput'
        wrong_dir.mkdir(parents=True)
        sp.run(['git', '-C', str(other_repo), 'init', '-q'], check=True, capture_output=True)
        wrong = wrong_dir / 'NativeHidInput.cpp'
        wrong.write_text(fixture, encoding='utf-8', newline='\n')
        sp.run(['git', '-C', str(other_repo), 'add', 'drivers/ShengHidInput/NativeHidInput.cpp'],
               check=True, capture_output=True)
        sp.run(['git', '-C', str(other_repo), '-c', 'user.name=fixture', '-c', 'user.email=fixture@example.invalid',
                '-c', 'commit.gpgsign=false', 'commit', '-q', '-m', 'outer'], check=True, capture_output=True)
        outer_head = git_out(['-C', str(other_repo), 'rev-parse', 'HEAD'])
        expect_reject('same name wrong dir', lambda: verify_hid_source(wrong, outer_head, strict=True, quiet=True))
        require(verify_hid_source(wrong, outer_head, strict=False, quiet=True) == 'non-pinned-version',
                'strict-HID self-test: wrong-dir copy not reported as non-pinned')

        # A normal CRLF checkout (core.autocrlf=true) of the pinned content must
        # still verify: git diff and git hash-object apply the repository filters.
        crlf = work / 'crlf'
        crlf.mkdir()
        sp.run(['git', '-C', str(crlf), 'init', '-q'], check=True, capture_output=True)
        sp.run(['git', '-C', str(crlf), 'config', 'core.autocrlf', 'true'], check=True, capture_output=True)
        crlf_src = crlf / 'NativeHidInput.cpp'
        crlf_src.write_text(fixture.replace('\n', '\r\n'), encoding='utf-8', newline='')
        sp.run(['git', '-C', str(crlf), 'add', 'NativeHidInput.cpp'], check=True, capture_output=True)
        sp.run(['git', '-C', str(crlf), '-c', 'user.name=fixture', '-c', 'user.email=fixture@example.invalid',
                '-c', 'commit.gpgsign=false', 'commit', '-q', '-m', 'crlf'], check=True, capture_output=True)
        crlf_head = git_out(['-C', str(crlf), 'rev-parse', 'HEAD'])
        require(b'\r\n' in crlf_src.read_bytes(), 'strict-HID self-test: CRLF fixture is not CRLF on disk')
        require(verify_hid_source(crlf_src, crlf_head, strict=True, quiet=True) == 'pinned-source-verified',
                'strict-HID self-test: normal CRLF checkout rejected')
        crlf_src.write_text(fixture.replace('\n', '\r\n') + '// dirty\r\n', encoding='utf-8', newline='')
        expect_reject('CRLF dirty worktree', lambda: verify_hid_source(crlf_src, crlf_head, strict=True, quiet=True))
    print('  strict-HID self-test: verified/mismatch/missing/dirty/staged/wrong-file/wrong-dir/CRLF/unversioned '
          'all behave as specified (synthetic fixture)')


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
    parser.add_argument('--hid-src', type=Path,
                        help='NativeHidInput.cpp to verify (default: <device>/drivers/ShengHidInput/NativeHidInput.cpp)')
    parser.add_argument('--hid-commit', default=None,
                        help=f'expected drivers/ShengHidInput commit (default: device gitlink or {PINNED_HID_COMMIT})')
    parser.add_argument('--strict-hid', action='store_true',
                        help='require the pinned NativeHidInput.cpp locally; fail on missing, unversioned or mismatch')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
    args = parser.parse_args()
    device = args.device.resolve()
    patches = patch_texts(device)
    gitlink = gitlink_commit(device)
    expected = args.hid_commit or gitlink or PINNED_HID_COMMIT
    pin_source = '--hid-commit' if args.hid_commit else ('device gitlink' if gitlink else 'constant')
    if gitlink and expected != gitlink:
        raise SystemExit(f'FAIL: expected HID commit {expected} disagrees with device gitlink {gitlink}')
    print(f'  HID expected pin: {expected} ({pin_source}); mode: '
          f'{"strict pinned-source" if args.strict_hid else "model-allowed"}')
    hid_src = (args.hid_src.resolve() if args.hid_src
               else device / 'drivers/ShengHidInput/NativeHidInput.cpp')
    hid_status = verify_hid_source(hid_src, expected, args.strict_hid)
    self_test_strict_hid()
    with tempfile.TemporaryDirectory(prefix='nuwa-touch-geom-hdr-') as tmp:
        header = extract_geometry_header(patches, Path(tmp).resolve())
        check_geometry_header(header)
        check_gop_sources(device, patches, args.gop.resolve() if args.gop else None)
        check_touch_sources(device)
        check_board(device)
        build_and_run(device, header.parent, args.cc, args.cxx)
    label = hid_status if hid_status == 'pinned-source-verified' else \
        f'{hid_status} (model evidence only; pinned source not verified)'
    print(f'PASS: nuwa touch/display geometry host checks (HID: {label}; source + pure headers only; '
          'no device, target link or hardware verified)')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, sp.SubprocessError) as e:
        print(f'nuwa touch geometry: {e}', file=sys.stderr)
        sys.exit(2)
