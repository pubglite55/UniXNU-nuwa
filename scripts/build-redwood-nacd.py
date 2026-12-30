#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Cross-compile Redwood redwood_nacd (iOS 18 arm64) against Unicorn 2.1.1 and the WindySha/iOSStore NAC subset."""
import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]

IOSSTORE_REPO = 'https://github.com/WindySha/iOSStore.git'
IOSSTORE_PIN = '9883225cbacb7af257477d009eaa2ef1dda2abba'
IOSSTORE_CPP = 'app/src/main/cpp'

# 38 sources from the donor scripts/userland/build_nacd_deps.sh SRCS array (lines 91-104).
IOSSTORE_SRCS = (
    'assets/apfs.cpp', 'assets/decmpfs.cpp', 'assets/dyld_cache.cpp', 'assets/dyld_export.cpp',
    'assets/lzbitmap.cpp', 'assets/lzfse.cpp', 'assets/sap_aea.cpp', 'assets/sap_archive.cpp',
    'assets/sap_remote.cpp', 'assets/sap_system_os.cpp',
    'core/bytes.cpp', 'core/compress.cpp', 'core/crypto.cpp', 'core/crypto_aes.cpp',
    'core/crypto_p256.cpp', 'core/crypto_rsa.cpp', 'core/der.cpp', 'core/error.cpp',
    'core/fmt.cpp', 'core/fs.cpp', 'core/http.cpp', 'core/io.cpp', 'core/json.cpp',
    'core/log.cpp', 'core/operation.cpp', 'core/strings.cpp', 'core/timeutil.cpp',
    'core/url.cpp', 'core/zip.cpp',
    'emu/unicorn_engine.cpp',
    'sap/arm64_compat.cpp', 'sap/machfixups.cpp', 'sap/machimage.cpp',
    'sap/sap_images.cpp', 'sap/sap_machine.cpp', 'sap/sap_prelinked.cpp',
    'sap/sap_shims.cpp', 'sap/sap_util.cpp',
)

CLANG_TARGET = 'arm64-apple-ios18.0'

ENTITLEMENTS = {
    'com.apple.private.security.no-container': True,
    'dynamic-codesigning': True,
    'com.apple.security.cs.allow-jit': True,
    'com.apple.security.cs.allow-unsigned-executable-memory': True,
}


def cdhash_of(binary: Path) -> str:
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'signed binary has no CDHash: {binary}')
    return match.group(1)


def load_unicorn_builder():
    """Load scripts/build-fuxi-sapd.py (hyphenated name) and return its ensure_unicorn_archive()."""
    script = DEVICE / 'scripts/build-fuxi-sapd.py'
    if not script.is_file():
        raise SystemExit(f'Missing Unicorn builder script: {script}')
    spec = importlib.util.spec_from_file_location('build_fuxi_sapd', script)
    if spec is None or spec.loader is None:
        raise SystemExit(f'Cannot load Unicorn builder script: {script}')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    ensure = getattr(module, 'ensure_unicorn_archive', None)
    if ensure is None:
        raise SystemExit(f'{script} does not define ensure_unicorn_archive(cache_dir, sdk)')
    return ensure


def git_out(args: list[str]) -> tuple[int, str, str]:
    res = subprocess.run(['git', *args], capture_output=True, text=True)
    return res.returncode, res.stdout.strip(), res.stderr.strip()


def ensure_iosstore_checkout(iosstore_dir: Path) -> Path:
    """Clone/fetch WindySha/iOSStore and check out the pinned commit; return the cpp source root."""
    if not (iosstore_dir / '.git').exists():
        if iosstore_dir.exists() and any(iosstore_dir.iterdir()):
            raise SystemExit(
                f'{iosstore_dir} exists but is not a git checkout; remove it or pass another --iosstore-dir')
        iosstore_dir.parent.mkdir(parents=True, exist_ok=True)
        print(f'Cloning {IOSSTORE_REPO} -> {iosstore_dir}')
        res = subprocess.run(['git', 'clone', IOSSTORE_REPO, str(iosstore_dir)],
                             capture_output=True, text=True)
        if res.returncode != 0:
            raise SystemExit(f'git clone {IOSSTORE_REPO} failed:\n{res.stderr.strip()}')

    code, head, _ = git_out(['-C', str(iosstore_dir), 'rev-parse', 'HEAD'])
    if code != 0 or head != IOSSTORE_PIN:
        print(f'Checking out iOSStore pin {IOSSTORE_PIN} (current {head or "unknown"})')
        code, _, err = git_out(['-C', str(iosstore_dir), 'fetch', '--depth', '1', 'origin', IOSSTORE_PIN])
        if code != 0:
            # Fall back to a full fetch: the pin may be reachable from a branch tip.
            git_out(['-C', str(iosstore_dir), 'fetch', 'origin'])
        code, _, err = git_out(['-C', str(iosstore_dir), 'checkout', '--force', IOSSTORE_PIN])
        if code != 0:
            raise SystemExit(f'Failed to check out iOSStore pin {IOSSTORE_PIN}: {err}')

    code, head, err = git_out(['-C', str(iosstore_dir), 'rev-parse', 'HEAD'])
    if code != 0 or head != IOSSTORE_PIN:
        raise SystemExit(f'iOSStore checkout is {head or "unknown"}, expected pin {IOSSTORE_PIN}: {err}')

    cpp = iosstore_dir / IOSSTORE_CPP
    if not cpp.is_dir():
        raise SystemExit(f'iOSStore checkout is missing {IOSSTORE_CPP}: {iosstore_dir}')
    missing = [rel for rel in IOSSTORE_SRCS if not (cpp / rel).is_file()]
    if missing:
        raise SystemExit(f'iOSStore pin {IOSSTORE_PIN} is missing {len(missing)} expected sources: '
                         f'{", ".join(missing[:6])}')
    return cpp


def compile_iosstore_objects(cpp: Path, inc_dir: Path, sdk: str, obj_dir: Path) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)

    def compile_one(rel: str) -> Path:
        obj = obj_dir / (rel.replace('/', '_')[:-4] + '.o')
        cmd = [
            'xcrun', 'clang++',
            '-target', CLANG_TARGET,
            '-isysroot', sdk,
            '-std=c++20', '-O2', '-g0',
            f'-I{cpp}',
            f'-I{inc_dir}',
            '-c', str(cpp / rel),
            '-o', str(obj),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f'Failed to compile iOSStore source {rel}:\n{res.stderr.strip()}')
        return obj

    workers = max(1, min(len(IOSSTORE_SRCS), int(os.environ.get('NUWA_BUILD_JOBS', '2'))))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(compile_one, rel) for rel in IOSSTORE_SRCS]
        objs = []
        for fut in futures:
            try:
                objs.append(fut.result())
            except RuntimeError as exc:
                raise SystemExit(str(exc))
    return objs


def build_iosstore_archive(cpp: Path, inc_dir: Path, sdk: str, build_dir: Path) -> Path:
    """Build libipa_nac_ios.a from the pinned iOSStore subset (cached under build_dir)."""
    build_dir.mkdir(parents=True, exist_ok=True)
    archive = build_dir / 'libipa_nac_ios.a'
    stamp_path = build_dir / 'libipa_nac_ios.stamp.json'
    stamp = {
        'pin': IOSSTORE_PIN,
        'target': CLANG_TARGET,
        'sources': list(IOSSTORE_SRCS),
        'flags': ['-std=c++20', '-O2', '-g0'],
    }
    if archive.is_file() and stamp_path.is_file():
        try:
            if json.loads(stamp_path.read_text(encoding='utf-8')) == stamp:
                print(f'Using cached iOSStore NAC archive: {archive}')
                return archive
        except (OSError, ValueError):
            pass

    print(f'Compiling {len(IOSSTORE_SRCS)} WindySha/iOSStore sources -> {archive.name}')
    objs = compile_iosstore_objects(cpp, inc_dir, sdk, build_dir / 'obj')

    tmp_archive = build_dir / 'libipa_nac_ios.a.tmp'
    if tmp_archive.exists():
        tmp_archive.unlink()
    res = subprocess.run(['libtool', '-static', '-o', str(tmp_archive), *[str(o) for o in objs]],
                         capture_output=True, text=True)
    if res.returncode != 0:
        raise SystemExit(f'libtool -static failed:\n{res.stderr.strip()}')
    lipo = subprocess.check_output(['lipo', '-info', str(tmp_archive)], text=True).strip()
    if 'arm64e' in lipo or 'arm64' not in lipo:
        raise SystemExit(f'Expected pure arm64 libipa_nac_ios.a, got: {lipo}')
    tmp_archive.replace(archive)
    stamp_path.write_text(json.dumps(stamp, indent=2) + '\n', encoding='utf-8')
    print(f'Built iOSStore NAC archive: {lipo}')
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True,
                        help='Output path for the arm64 redwood_nacd executable')
    parser.add_argument('--cache-dir', type=Path, default=DEVICE / '.cache/unicorn-ios',
                        help='Unicorn iOS arm64 cache directory (libunicorn_all.a + include)')
    parser.add_argument('--iosstore-dir', type=Path, default=DEVICE / '.cache/iosstore',
                        help='WindySha/iOSStore checkout; cloned/fetched to the pinned commit if absent')
    parser.add_argument('--report', type=Path, default=None,
                        help='Optional JSON report path')
    args = parser.parse_args()

    src = DEVICE / 'package/redwood_nacd.mm'
    if not src.is_file():
        raise SystemExit(f'Missing {src}')

    try:
        sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    except subprocess.CalledProcessError as exc:
        raise SystemExit(f'xcrun --sdk iphoneos --show-sdk-path failed: {exc}')
    if not Path(sdk).is_dir():
        raise SystemExit(f'xcrun returned an invalid iPhoneOS SDK path: {sdk!r}')

    ensure_unicorn_archive = load_unicorn_builder()
    cache_dir = args.cache_dir.expanduser().resolve()
    lib_path, inc_dir = ensure_unicorn_archive(cache_dir, sdk)
    print(f'Unicorn iOS arm64 archive: {lib_path}')

    iosstore_dir = args.iosstore_dir.expanduser().resolve()
    cpp = ensure_iosstore_checkout(iosstore_dir)
    archive = build_iosstore_archive(cpp, inc_dir, sdk, iosstore_dir / 'build')

    out = args.output.expanduser().resolve()
    out.parent.mkdir(parents=True, exist_ok=True)

    print(f'Compiling {src.name} -> {out}')
    compile_cmd = [
        'xcrun', 'clang++',
        '-target', CLANG_TARGET,
        '-isysroot', sdk,
        '-std=c++20', '-O2', '-g0', '-fobjc-arc',
        '-Wall', '-Wextra',
        f'-I{cpp}',
        f'-I{inc_dir}',
        f'-I{DEVICE / "package"}',
        str(src),
        str(archive),
        str(lib_path),
        '-framework', 'Foundation',
        '-framework', 'Security',
        '-lz',
        '-lpthread',
        '-o', str(out),
    ]
    res = subprocess.run(compile_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise SystemExit(f'clang++ failed for {src}:\n{res.stderr.strip()}')
    out.chmod(0o755)

    with tempfile.TemporaryDirectory(prefix='redwood-nacd-') as td:
        ent = Path(td) / 'entitlements.plist'
        ent.write_bytes(plistlib.dumps(ENTITLEMENTS))
        res = subprocess.run([
            'codesign', '--force', '--sign', '-', '--pagesize', '4096',
            '--identifier', 'org.unixnu.redwood.nacd',
            '--entitlements', str(ent),
            str(out),
        ], capture_output=True, text=True)
        if res.returncode != 0:
            raise SystemExit(f'codesign failed:\n{res.stderr.strip()}')
    res = subprocess.run(['codesign', '--verify', '--strict', str(out)], capture_output=True, text=True)
    if res.returncode != 0:
        raise SystemExit(f'codesign --verify --strict failed:\n{res.stderr.strip()}')

    cdhash = cdhash_of(out)
    lipo = subprocess.check_output(['lipo', '-info', str(out)], text=True).strip()
    if 'arm64e' in lipo or 'arm64' not in lipo:
        raise SystemExit(f'Expected pure arm64 redwood_nacd executable, got: {lipo}')

    sha256 = hashlib.sha256(out.read_bytes()).hexdigest()
    size = out.stat().st_size
    print(f'Built {out} ({size} bytes, {lipo})')
    print(f'cdhash: {cdhash}')
    print(f'sha256: {sha256}')

    if args.report is not None:
        report = {
            'tool': 'build-redwood-nacd',
            'output': str(out),
            'target': CLANG_TARGET,
            'size': size,
            'sha256': sha256,
            'cdhash': cdhash,
            'entitlements': sorted(ENTITLEMENTS),
            'unicorn_archive': str(lib_path),
            'unicorn_include': str(inc_dir),
            'iosstore_pin': IOSSTORE_PIN,
            'iosstore_dir': str(iosstore_dir),
            'iosstore_archive': str(archive),
            'iosstore_sources': len(IOSSTORE_SRCS),
            'lipo': lipo,
        }
        report_path = args.report.expanduser().resolve()
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
        print(f'Report: {report_path}')


if __name__ == '__main__':
    try:
        main()
    except FileNotFoundError as exc:
        raise SystemExit(f'Required build tool not found (run on macOS with Xcode): {exc}')
