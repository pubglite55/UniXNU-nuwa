#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build /System/Library/MediaCapture/H16ISP.mediacapture for nuwa iOS 18.6.2 (22G100 / D64AP).

Staged into gpuaddon.bin under camera/MediaCapture/H16ISP.mediacapture and camera/D64/<plists>
so patches/xnu-11417/nuwa-camera-d64-mount.patch exposes them under /System/Library/MediaCapture
and /System/Library/PrivateFrameworks/CMCapture.framework/D64 for cameracaptured when the kernel
publishes IOKit class "AppleH16CamIn" (ProbeCameraDriverService entry 0 on 22G100, drained before
H13 so the dyld shared cache's Apple H13ISP.mediacapture cannot shadow us).

usage: build-camera-hal.py OUTPUT_DIR [ios18] --os-root OS_MOUNT [--plists-source DIR]
"""
import argparse
import hashlib
import importlib.util
import json
import re
import shutil
import subprocess
from pathlib import Path

BUNDLE_ID = 'org.unixnu.nuwa.isp.mediacapture'


def load_sanitizer(device):
    path = device / 'scripts/sanitize-camera-d64.py'
    spec = importlib.util.spec_from_file_location('sanitize_camera_d64', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def find_plists(args):
    if args.plists_source:
        candidates = [args.plists_source]
    elif args.os_root:
        candidates = [
            args.os_root / 'System/Library/PrivateFrameworks/CMCapture.framework/D64',
            args.os_root / 'System/Cryptexes/OS/System/Library/PrivateFrameworks/CMCapture.framework/D64',
            args.os_root / 'private/preboot/Cryptexes/OS/System/Library/PrivateFrameworks/CMCapture.framework/D64',
        ]
    else:
        raise SystemExit('build-camera-hal.py needs --os-root or --plists-source')
    for candidate in candidates:
        if candidate.is_dir() and any(candidate.glob('*.plist')):
            return candidate
    raise SystemExit('D64 CMCapture plists not found in: ' + ', '.join(str(c) for c in candidates))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output_dir', type=Path, help='Directory where MediaCapture/, D64/ and report.json are written')
    parser.add_argument('target', choices=('ios18',), default='ios18', nargs='?')
    parser.add_argument('--os-root', type=Path, help='Mounted decrypted OS image root (from build-boot-runtime.py)')
    parser.add_argument('--plists-source', type=Path, help='Direct path to CMCapture.framework/D64 plists (host tests)')
    args = parser.parse_args()

    device = Path(__file__).resolve().parents[1]
    out_dir = args.output_dir.expanduser().resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    mc_dir = out_dir / 'MediaCapture'
    d64_dir = out_dir / 'D64'
    for d in (mc_dir, d64_dir):
        if d.exists():
            shutil.rmtree(d)
    mc_dir.mkdir(parents=True, exist_ok=True)
    d64_dir.mkdir(parents=True, exist_ok=True)

    # 1. Sanitize the original D64 plists (Path B1).
    plists_source = find_plists(args)
    sanitizer = load_sanitizer(device)
    sanitize_report = sanitizer.sanitize_dir(plists_source, d64_dir, path_b1=True)

    # 2. Compile the native H16ISP.mediacapture dylib (arm64e, iOS 18.6.2).
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    src = device / 'camera/NuwaIspCapture.m'
    vcp_cfg = device / 'camera/vcp_hevc.cfg'
    dylib = mc_dir / 'H16ISP.mediacapture'
    subprocess.run([
        'xcrun', 'clang',
        '-target', 'arm64e-apple-ios18.0',
        '-isysroot', sdk,
        '-I', str(device / 'camera'),
        '-I', str(device / 'package'),
        '-O2', '-g0',
        '-fobjc-arc',
        '-fvisibility=hidden',
        '-Wall', '-Wextra', '-Werror',
        '-dynamiclib',
        '-install_name', '/System/Library/MediaCapture/H16ISP.mediacapture',
        '-framework', 'Foundation',
        '-framework', 'CoreFoundation',
        '-framework', 'CoreMedia',
        '-framework', 'CoreVideo',
        '-framework', 'IOSurface',
        str(src),
        '-o', str(dylib),
    ], check=True)

    exports = subprocess.check_output(['nm', '-gU', str(dylib)], text=True)
    for symbol in ('_H16ISPCaptureDeviceCreate', '_H13ISPCaptureDeviceCreate', '_ISPCaptureDeviceCreate'):
        if symbol not in exports.split():
            raise SystemExit(f'Missing exported {symbol} in {dylib}')

    header = dylib.read_bytes()[:16]
    magic = int.from_bytes(header[0:4], 'little')
    cputype = int.from_bytes(header[4:8], 'little')
    subtype = int.from_bytes(header[8:12], 'little') & 0xffffff
    if (magic, cputype, subtype) != (0xfeedfacf, 0x100000c, 2):
        raise SystemExit(f'Unexpected Mach-O header for arm64e-apple-ios18.0: '
                         f'{(hex(magic), hex(cputype), subtype)}')

    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', BUNDLE_ID, str(dylib),
    ], check=True)

    if vcp_cfg.is_file():
        dst_cfg = mc_dir / 'vcp_hevc.cfg'
        shutil.copy2(vcp_cfg, dst_cfg)
        dst_cfg.chmod(0o644)
    else:
        raise SystemExit(f'Missing VCPHEVC config: {vcp_cfg}')

    info = subprocess.run(['codesign', '-dvvv', str(dylib)], capture_output=True, text=True, check=True)
    match = re.search(r'^CDHash=([0-9a-f]{40})$', info.stderr, re.M)
    if not match:
        raise SystemExit(f'codesign -dvvv reported no CDHash for {dylib}:\n{info.stderr}')
    cdhash = match.group(1)

    report = {
        'bundle_id': BUNDLE_ID,
        'plugin': dylib.name,
        'target': args.target,
        'cdhash': cdhash,
        'sha256': hashlib.sha256(dylib.read_bytes()).hexdigest(),
        'size': dylib.stat().st_size,
        'd64_plists': sanitize_report,
        'directories': {
            'camera/MediaCapture': 'MediaCapture',
            'camera/D64': 'D64',
        },
    }
    (out_dir / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Built {dylib} ({report["size"]} bytes, cdhash={cdhash}); staged {sanitize_report["plist_count"]} D64 plists')


if __name__ == '__main__':
    main()
