#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build the Redwood FairPlay daemon, decryptor, and arm64e install hooks for nuwa."""
import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import stat
import subprocess
import tarfile
import tempfile
import urllib.request
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
PACKAGE = DEVICE / 'package'

MBEDTLS_URL = 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2'
MBEDTLS_SHA256 = '8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca'
C_TARGET = 'arm64-apple-ios18.0'
DYLIB_TARGET = 'arm64e-apple-ios18.0'
STORE_INSTALL_NAME = '/usr/lib/libNuwaFairPlayStore.dylib'
INSTALL_INSTALL_NAME = '/usr/lib/libNuwaFairPlayInstall.dylib'
LAUNCHD_LABEL = 'org.unixnu.redwood.fpd'
DAEMON_PATH = '/usr/libexec/redwood_fpd'
STATE_DIR = '/private/var/db/fuxi-redwood-adi/fairplay'

SOURCES = (
    'redwood_fpdec.c',
    'redwood_fpdec.h',
    'redwood_fpd.mm',
    'redwood_fp_enroll.cpp',
    'redwood_fp_enroll.h',
    'redwood_fp_enroll_assets.h',
    'NuwaFairPlayHooksCore.h',
    'NuwaFairPlayStore.mm',
    'NuwaFairPlayInstall.m',
)

DAEMON_ENTITLEMENTS = {
    'com.apple.private.security.no-container': True,
}

FPDEC_SOURCES = ('redwood_fpdec.c',)
FPD_SOURCES = ('redwood_fpd.mm', 'redwood_fp_enroll.cpp')
STORE_SOURCES = ('NuwaFairPlayStore.mm',)
INSTALL_SOURCES = ('NuwaFairPlayInstall.m',)
FPDEC_FLAGS = ('-std=c11', '-O2', '-g0', '-Wall', '-Wextra')
FPD_FLAGS = ('-std=c++20', '-O2', '-g0', '-fobjc-arc', '-Wall', '-Wextra')
STORE_FLAGS = ('-dynamiclib', '-std=c++20', '-O2', '-g0', '-fobjc-arc', '-Wall', '-Wextra', '-Werror', '-Wl,-not_for_dyld_shared_cache')
INSTALL_FLAGS = ('-dynamiclib', '-O2', '-g0', '-fobjc-arc', '-Wall', '-Wextra', '-Werror', '-Wl,-not_for_dyld_shared_cache')
FPD_FRAMEWORKS = ('Foundation', 'Security')
HOOK_FRAMEWORKS = ('Foundation',)

LAUNCHD_JOB = {
    'Label': LAUNCHD_LABEL,
    'ProgramArguments': [DAEMON_PATH],
    'RunAtLoad': True,
    'KeepAlive': True,
    'EnablePressuredExit': False,
    'ProcessType': 'Adaptive',
    'JetsamProperties': {
        'ActiveSoftMemoryLimit': 96,
        'InactiveHardMemoryLimit': 64,
        'JetsamMemoryLimit': 96,
        'JetsamPriority': 100,
    },
    'ThrottleInterval': 3,
    'UserName': 'root',
}


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def run_checked(command: list[str], what: str) -> str:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).strip()
        raise SystemExit(f'{what} failed:\n{detail}')
    return result.stdout.strip()


def cdhash_of(binary: Path) -> str:
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'signed binary has no CDHash: {binary}')
    return match.group(1)


def require_arch(binary: Path, wanted: str) -> str:
    detail = run_checked(['lipo', '-info', str(binary)], f'lipo -info {binary.name}')
    if wanted == 'arm64':
        valid = 'arm64e' not in detail and re.search(r'\barm64\b', detail) is not None
    else:
        valid = wanted in detail
    if not valid:
        raise SystemExit(f'Expected {wanted} architecture for {binary}, got: {detail}')
    return detail


def validate_plan() -> None:
    missing = [str(PACKAGE / name) for name in SOURCES if not (PACKAGE / name).is_file()]
    if missing:
        raise SystemExit('Missing Redwood FairPlay build inputs:\n  ' + '\n  '.join(missing))
    if C_TARGET != 'arm64-apple-ios18.0' or DYLIB_TARGET != 'arm64e-apple-ios18.0':
        raise SystemExit('Unexpected Redwood FairPlay target mapping')
    inventory = (
        (FPDEC_SOURCES, FPDEC_FLAGS, C_TARGET, ()),
        (FPD_SOURCES, FPD_FLAGS, C_TARGET, FPD_FRAMEWORKS),
        (STORE_SOURCES, STORE_FLAGS, DYLIB_TARGET, HOOK_FRAMEWORKS),
        (INSTALL_SOURCES, INSTALL_FLAGS, DYLIB_TARGET, HOOK_FRAMEWORKS),
    )
    if tuple(item[0] for item in inventory) != (FPDEC_SOURCES, FPD_SOURCES, STORE_SOURCES, INSTALL_SOURCES):
        raise SystemExit('Invalid Redwood FairPlay compile inventory')
    if ('-std=c11' not in FPDEC_FLAGS or '-std=c++20' not in FPD_FLAGS or
            '-dynamiclib' not in STORE_FLAGS or '-dynamiclib' not in INSTALL_FLAGS or
            '-Werror' not in STORE_FLAGS or '-Werror' not in INSTALL_FLAGS or
            '-Werror' in FPDEC_FLAGS or '-Werror' in FPD_FLAGS):
        raise SystemExit('Invalid Redwood FairPlay compile standards, warning policy, or dylib mode')
    if FPD_FRAMEWORKS != ('Foundation', 'Security') or HOOK_FRAMEWORKS != ('Foundation',):
        raise SystemExit('Invalid Redwood FairPlay framework link inventory')
    if not all((PACKAGE / source).is_file() for source in FPDEC_SOURCES + FPD_SOURCES + STORE_SOURCES + INSTALL_SOURCES):
        raise SystemExit('Compile inventory references a missing source')
    if len(MBEDTLS_SHA256) != 64 or not re.fullmatch(r'[0-9a-f]{64}', MBEDTLS_SHA256):
        raise SystemExit('Invalid pinned MbedTLS SHA-256')
    if 'mbedtls-3.6.2' not in MBEDTLS_URL:
        raise SystemExit('MbedTLS URL is not pinned to 3.6.2')
    if STORE_INSTALL_NAME != '/usr/lib/libNuwaFairPlayStore.dylib':
        raise SystemExit('Unexpected FairPlay Store install name')
    if INSTALL_INSTALL_NAME != '/usr/lib/libNuwaFairPlayInstall.dylib':
        raise SystemExit('Unexpected FairPlay Install install name')
    if not LAUNCHD_LABEL.startswith('org.unixnu.'):
        raise SystemExit('Redwood fpd launchd label must start with org.unixnu.')
    if LAUNCHD_JOB.get('Label') != LAUNCHD_LABEL or LAUNCHD_JOB.get('ProgramArguments') != [DAEMON_PATH]:
        raise SystemExit('Invalid Redwood fpd launchd job')
    if (LAUNCHD_JOB.get('UserName') != 'root' or LAUNCHD_JOB.get('RunAtLoad') is not True or
            LAUNCHD_JOB.get('KeepAlive') is not True or LAUNCHD_JOB.get('ThrottleInterval') != 3):
        raise SystemExit('Redwood fpd launchd job must run as root at load and keep alive')
    if STATE_DIR != '/private/var/db/fuxi-redwood-adi/fairplay':
        raise SystemExit('Unexpected Redwood FairPlay state directory')


def download_verified(url: str, destination: Path, expected_sha256: str) -> None:
    request = urllib.request.Request(url, headers={'User-Agent': 'UniXNU-nuwa-build/1.0'})
    with urllib.request.urlopen(request, timeout=120) as response, destination.open('wb') as output:
        shutil.copyfileobj(response, output)
    actual = sha256_file(destination)
    if actual != expected_sha256:
        raise SystemExit(f'MbedTLS SHA-256 mismatch: got {actual}, expected {expected_sha256}')


def make_compiler_wrapper(path: Path) -> None:
    content = '''#!/bin/sh
set -e
out=""
skip_next=0
for arg in "$@"; do
    if [ "$skip_next" = "1" ]; then
        skip_next=0
        continue
    fi
    case "$arg" in
        -arch|-isysroot)
            skip_next=1
            continue
            ;;
        -miphoneos-version-min=*|-mios-version-min=*|-mmacosx-version-min=*|-mmacos-version-min=*)
            continue
            ;;
    esac
    escaped=$(printf "%s" "$arg" | sed "s/'/'\\\\''/g")
    out="$out '$escaped'"
done
eval "exec xcrun clang -target \\"$IOS_CLANG_TARGET\\" -isysroot \\"$IOS_SDK\\" $out"
'''
    path.write_text(content, encoding='utf-8', newline='\n')
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def build_mbedcrypto(work: Path, sdk: str, out_library: Path, out_include: Path) -> None:
    tarball = work / 'mbedtls-3.6.2.tar.bz2'
    download_verified(MBEDTLS_URL, tarball, MBEDTLS_SHA256)
    source_root = work / 'mbedtls-source'
    source_root.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tarball, 'r:bz2') as archive:
        members = archive.getmembers()
        for member in members:
            name = Path(member.name)
            if name.is_absolute() or '..' in name.parts:
                raise SystemExit(f'Unsafe path in pinned MbedTLS archive: {member.name}')
        archive.extractall(source_root, members=members)
    subdirs = [entry for entry in source_root.iterdir() if entry.is_dir()]
    if len(subdirs) != 1:
        raise SystemExit(f'Unexpected MbedTLS archive layout under {source_root}')
    source = subdirs[0]

    wrapper = work / 'ios-arm64-clang'
    make_compiler_wrapper(wrapper)
    build_dir = work / 'mbedtls-build'
    env = dict(os.environ, IOS_SDK=sdk, IOS_CLANG_TARGET=C_TARGET)
    generator = ['-G', 'Ninja'] if shutil.which('ninja') else []
    subprocess.run([
        'cmake', '-S', str(source), '-B', str(build_dir), *generator,
        '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_SYSTEM_NAME=Darwin',
        f'-DCMAKE_OSX_SYSROOT={sdk}',
        '-DCMAKE_OSX_DEPLOYMENT_TARGET=',
        f'-DCMAKE_C_COMPILER={wrapper}',
        '-DENABLE_TESTING=OFF',
        '-DENABLE_PROGRAMS=OFF',
        '-DUSE_SHARED_MBEDTLS_LIBRARY=OFF',
        '-DUSE_STATIC_MBEDTLS_LIBRARY=ON',
    ], env=env, check=True)
    jobs = max(1, int(os.environ.get('NUWA_BUILD_JOBS', '2')))
    subprocess.run([
        'cmake', '--build', str(build_dir), '--target', 'mbedcrypto',
        '--parallel', str(jobs),
    ], env=env, check=True)

    built = build_dir / 'library' / 'libmbedcrypto.a'
    if not built.is_file():
        raise SystemExit(f'Missing built MbedTLS archive: {built}')
    require_arch(built, 'arm64')
    shutil.copy2(built, out_library)
    shutil.copytree(source / 'include', out_include)


def ensure_mbedcrypto(cache_dir: Path, sdk: str) -> tuple[Path, Path]:
    cache_dir.mkdir(parents=True, exist_ok=True)
    library = cache_dir / 'libmbedcrypto.a'
    include = cache_dir / 'mbed-include'
    stamp = cache_dir / 'stamp.json'
    expected = {
        'target': C_TARGET,
        'mbedtls_sha256': MBEDTLS_SHA256,
        'cmake_target': 'mbedcrypto',
        'build_type': 'Release',
    }
    if library.is_file() and (include / 'mbedtls' / 'aes.h').is_file() and stamp.is_file():
        try:
            saved = json.loads(stamp.read_text(encoding='utf-8'))
            if all(saved.get(key) == value for key, value in expected.items()) and saved.get('archive_sha256') == sha256_file(library):
                require_arch(library, 'arm64')
                print(f'Using cached MbedTLS arm64 archive: {library}')
                return library, include
        except (OSError, ValueError):
            pass

    with tempfile.TemporaryDirectory(prefix='nuwa-redwood-fp-', dir=cache_dir) as temporary:
        work = Path(temporary)
        candidate_library = work / 'libmbedcrypto.a'
        candidate_include = work / 'mbed-include'
        build_mbedcrypto(work, sdk, candidate_library, candidate_include)
        archive_hash = sha256_file(candidate_library)

        next_include = cache_dir / 'mbed-include.new'
        if next_include.exists():
            shutil.rmtree(next_include)
        shutil.copytree(candidate_include, next_include)
        if include.exists():
            shutil.rmtree(include)
        next_include.replace(include)
        os.replace(candidate_library, library)
        expected['archive_sha256'] = archive_hash
        stamp.write_text(json.dumps(expected, indent=2) + '\n', encoding='utf-8', newline='\n')
    return library, include


def sign_binary(binary: Path, identifier: str, entitlements: Path | None = None) -> str:
    command = ['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', identifier]
    if entitlements is not None:
        command.extend(['--entitlements', str(entitlements)])
    command.append(str(binary))
    subprocess.run(command, check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    return cdhash_of(binary)


def build_one(command: list[str], what: str) -> None:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).strip()
        raise SystemExit(f'{what} failed:\n{detail}')


def verify_install_name(binary: Path, expected: str) -> str:
    detail = run_checked(['otool', '-D', str(binary)], f'otool -D {binary.name}')
    names = [line.strip() for line in detail.splitlines() if line.strip()]
    actual = names[-1] if names else ''
    if actual != expected:
        raise SystemExit(f'Install name mismatch for {binary}: got {actual!r}, expected {expected!r}')
    return actual


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEVICE / '.build' / 'redwood-fp',
                        help='Output package tree (bin/, lib/, daemons/, report.json)')
    parser.add_argument('--cache-dir', type=Path, default=DEVICE / '.cache' / 'redwood-fp-arm64',
                        help='Target-specific MbedTLS 3.6.2 arm64 cache')
    parser.add_argument('--report', type=Path, default=None,
                        help='Optional additional JSON report path; defaults to output-dir/report.json')
    parser.add_argument('--check-only', action='store_true',
                        help='Validate build inputs, targets, MbedTLS pin, install names, and launchd plan without Xcode')
    args = parser.parse_args()

    validate_plan()
    if args.check_only:
        print(f'build-redwood-fp: PASS plan ({C_TARGET}, {DYLIB_TARGET}, MbedTLS 3.6.2)')
        return

    try:
        sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    except (FileNotFoundError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f'xcrun --sdk iphoneos --show-sdk-path failed: {exc}')
    if not Path(sdk).is_dir():
        raise SystemExit(f'xcrun returned an invalid iPhoneOS SDK path: {sdk!r}')

    out = args.output_dir.expanduser().resolve()
    bin_dir = out / 'bin'
    lib_dir = out / 'lib'
    daemons_dir = out / 'daemons'
    for directory in (bin_dir, lib_dir, daemons_dir):
        directory.mkdir(parents=True, exist_ok=True)

    cache = args.cache_dir.expanduser().resolve()
    mbed_library, mbed_include = ensure_mbedcrypto(cache, sdk)
    package_include = f'-I{PACKAGE}'
    mbed_include_arg = f'-I{mbed_include}'

    fpdec = bin_dir / 'redwood_fpdec'
    build_one([
        'xcrun', 'clang', '-target', C_TARGET, '-isysroot', sdk,
        *FPDEC_FLAGS, package_include,
        *[str(PACKAGE / name) for name in FPDEC_SOURCES], '-o', str(fpdec),
    ], 'redwood_fpdec compile')
    fpdec.chmod(0o755)

    fpd = bin_dir / 'redwood_fpd'
    fpd_entitlements = out / 'redwood-fpd-entitlements.plist'
    fpd_entitlements.write_bytes(plistlib.dumps(DAEMON_ENTITLEMENTS, sort_keys=True))
    build_one([
        'xcrun', 'clang++', '-target', C_TARGET, '-isysroot', sdk,
        *FPD_FLAGS, package_include, mbed_include_arg,
        *[str(PACKAGE / name) for name in FPD_SOURCES], str(mbed_library),
        *[arg for framework in FPD_FRAMEWORKS for arg in ('-framework', framework)],
        '-o', str(fpd),
    ], 'redwood_fpd compile')
    fpd.chmod(0o755)

    store = lib_dir / 'libNuwaFairPlayStore.dylib'
    build_one([
        'xcrun', 'clang++', '-target', DYLIB_TARGET, '-isysroot', sdk,
        *STORE_FLAGS, '-install_name', STORE_INSTALL_NAME,
        package_include, *[str(PACKAGE / name) for name in STORE_SOURCES],
        *[arg for framework in HOOK_FRAMEWORKS for arg in ('-framework', framework)], '-o', str(store),
    ], 'NuwaFairPlayStore dylib compile')
    store.chmod(0o755)

    install = lib_dir / 'libNuwaFairPlayInstall.dylib'
    build_one([
        'xcrun', 'clang', '-target', DYLIB_TARGET, '-isysroot', sdk,
        *INSTALL_FLAGS, '-install_name', INSTALL_INSTALL_NAME,
        package_include, *[str(PACKAGE / name) for name in INSTALL_SOURCES],
        *[arg for framework in HOOK_FRAMEWORKS for arg in ('-framework', framework)], '-o', str(install),
    ], 'NuwaFairPlayInstall dylib compile')
    install.chmod(0o755)

    jobs = (
        (fpdec, 'org.unixnu.redwood.fpdec', 'arm64', fpd_entitlements),
        (fpd, 'org.unixnu.redwood.fpd', 'arm64', fpd_entitlements),
        (store, 'org.unixnu.fairplay.store', 'arm64e', None),
        (install, 'org.unixnu.fairplay.install', 'arm64e', None),
    )
    cdhashes: dict[str, str] = {}
    architectures: dict[str, str] = {}
    for binary, identifier, architecture, entitlements in jobs:
        cdhashes[binary.name] = sign_binary(binary, identifier, entitlements)
        architectures[binary.name] = require_arch(binary, architecture)

    install_names = {
        store.name: verify_install_name(store, STORE_INSTALL_NAME),
        install.name: verify_install_name(install, INSTALL_INSTALL_NAME),
    }
    job_path = daemons_dir / f'{LAUNCHD_LABEL}.plist'
    job_path.write_bytes(plistlib.dumps(LAUNCHD_JOB, sort_keys=True))

    artifacts = {}
    for path in (fpdec, fpd, store, install, job_path, fpd_entitlements):
        artifacts[path.relative_to(out).as_posix()] = {
            'size': path.stat().st_size,
            'sha256': sha256_file(path),
        }
    report = {
        'tool': 'build-redwood-fp',
        'target': C_TARGET,
        'dylib_target': DYLIB_TARGET,
        'hardware_verified': False,
        'mbedtls': {
            'version': '3.6.2',
            'url': MBEDTLS_URL,
            'sha256': MBEDTLS_SHA256,
            'archive': str(mbed_library),
            'include_dir': str(mbed_include),
        },
        'launchd': {
            'label': LAUNCHD_LABEL,
            'program': DAEMON_PATH,
            'state_dir': STATE_DIR,
            'plist': str(job_path),
        },
        'install_names': install_names,
        'architectures': architectures,
        'cdhashes': cdhashes,
        'artifacts': artifacts,
    }
    report_path = args.report.expanduser().resolve() if args.report is not None else out / 'report.json'
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Built Redwood FairPlay outputs under {out}')
    print(f'Report: {report_path}')


if __name__ == '__main__':
    try:
        main()
    except FileNotFoundError as exc:
        raise SystemExit(f'Required build tool not found (run on macOS with Xcode): {exc}')
