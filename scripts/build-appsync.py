#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build the nuwa AppSync adapter (iOS 18.6.2 22G100 / iOS 27) for all user applications.

Reuses UniXNU/scripts/appsync/{Signing.m,Signing.h,appinst.m,macho.py,signer.py}
with package/NuwaAppSync.m against the OS executables (installd,
MobileInstallationHelperService, SpringBoard) without patching backboardd.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
DYLIB = '/usr/lib/UniXNUAppSync.dylib'
HELPER = (
    'System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/'
    'com.apple.MobileInstallationHelperService.xpc'
)
SPRINGBOARD = 'System/Library/CoreServices/SpringBoard.app'
SPRINGBOARD_COPY = 'coreservices/SpringBoard.app'
TARGETS = {
    'usr/libexec/installd': 'libexec/installd',
    HELPER + '/com.apple.MobileInstallationHelperService':
        'helper/com.apple.MobileInstallationHelperService',
    SPRINGBOARD + '/SpringBoard': 'coreservices/SpringBoard.app/SpringBoard',
}
MACHO = (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf')
FOUNDATION = b'/System/Library/Frameworks/Foundation.framework/Foundation'


def run(*args, capture=False, env=None):
    return subprocess.run(
        [str(arg) for arg in args],
        check=True,
        capture_output=capture,
        text=capture,
        env=env,
    )


def sha(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def details(path: Path) -> dict:
    result = run('codesign', '-d', '--verbose=4', path, capture=True).stderr
    return {
        name: re.search(r'^' + key + r'=(.+)$', result, re.M)[1]
        for name, key in (('cdhash', 'CDHash'), ('identifier', 'Identifier'))
    }


def entitlements(path: Path) -> dict:
    value = run('codesign', '-d', '--entitlements', ':-', path, capture=True).stdout
    return plistlib.loads(value.encode()) if value.strip() else {}


def sign(path: Path, identifier=None, entitlement_file=None):
    options = (
        ['--identifier', identifier] if identifier
        else ['--preserve-metadata=identifier,entitlements,flags']
    )
    if entitlement_file:
        options += ['--entitlements', str(entitlement_file)]
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--digest-algorithm', 'sha256', *options, path)
    run('codesign', '--verify', '--strict', path)


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def foundation_versions(data: bytes) -> tuple[int, int]:
    """Read (current_version, compatibility_version) of Foundation LC_LOAD_DYLIB from a thin Mach-O."""
    count, size = struct.unpack_from('<II', data, 16)
    end = 32 + size
    at = 32
    for _ in range(count):
        cmd, length = struct.unpack_from('<II', data, at)
        if cmd == 0xc and length >= 24:
            off, _, cur, compat = struct.unpack_from('<4I', data, at + 8)
            if 24 <= off < length and data[at + off:at + length].split(b'\0', 1)[0] == FOUNDATION:
                return cur, compat
        at += length
    raise ValueError('Foundation LC_LOAD_DYLIB not found')


def fmt_version(packed: int) -> str:
    major = (packed >> 16) & 0xffff
    minor = (packed >> 8) & 0xff
    patch = packed & 0xff
    return f'{major}.{minor}.{patch}'


def build(unixnu: Path, os_root: Path, output: Path, target: str = 'ios18', build_id: str = '22G100'):
    appsync_root = unixnu / 'scripts/appsync'
    macho_mod = load_module('unixnu_appsync_macho', appsync_root / 'macho.py')
    signer_mod = load_module('unixnu_appsync_signer', appsync_root / 'signer.py')
    appsync_src = DEVICE / 'package/NuwaAppSync.m'
    if not appsync_src.is_file():
        raise SystemExit(f'Missing {appsync_src}')

    clang_target = 'arm64e-apple-ios18.0' if target == 'ios18' else 'arm64e-apple-ios27.0'

    output.mkdir(parents=True, exist_ok=True)
    (output / 'report.json').unlink(missing_ok=True)

    patched = {}
    original_shas = {}
    min_cur = None
    max_compat = 0
    for source, dest in TARGETS.items():
        src_path = os_root / source
        if not src_path.is_file():
            raise SystemExit(f'Missing AppSync OS executable: {src_path}')
        raw = src_path.read_bytes()
        cur, compat = foundation_versions(raw)
        min_cur = cur if min_cur is None else min(min_cur, cur)
        max_compat = max(max_compat, compat)
        digest = hashlib.sha256(raw).hexdigest()
        original_shas[source] = digest
        patched[dest] = macho_mod.add_dylib(raw, DYLIB, digest)

    # dyld requires dylib.compatibility_version <= client.current_version and
    # dylib.current_version >= client.compatibility_version.
    dylib_compat = min(min_cur, 300 << 16)
    dylib_current = max(max_compat, (5027 << 16) | 69)

    with tempfile.TemporaryDirectory(prefix='build-', dir=output) as temporary:
        work = Path(temporary)
        for directory in ('lib', 'libexec', 'helper', SPRINGBOARD_COPY):
            (work / directory).mkdir(parents=True)

        sdk = run('xcrun', '--sdk', 'iphoneos', '--show-sdk-path', capture=True).stdout.strip()
        flags = [
            '-target', clang_target, '-isysroot', sdk, '-fobjc-arc', '-O2',
            '-Wall', '-Wextra', '-Werror', '-I', str(appsync_root), '-framework', 'Foundation',
        ]

        run(
            'xcrun', 'clang', *flags, '-dynamiclib',
            appsync_src, appsync_root / 'Signing.m',
            '-install_name', DYLIB,
            '-Wl,-reexport_framework,Foundation',
            f'-Wl,-compatibility_version,{fmt_version(dylib_compat)}',
            f'-Wl,-current_version,{fmt_version(dylib_current)}',
            '-o', work / 'lib/UniXNUAppSync.dylib',
        )
        sign(work / 'lib/UniXNUAppSync.dylib', 'org.unixnu.appsync')

        prev_env = os.environ.get('UNIXNU_APPSYNC_TARGET')
        os.environ['UNIXNU_APPSYNC_TARGET'] = clang_target
        try:
            signing = signer_mod.build(work / 'lib' / signer_mod.LIBRARY)
        finally:
            if prev_env is None:
                os.environ.pop('UNIXNU_APPSYNC_TARGET', None)
            else:
                os.environ['UNIXNU_APPSYNC_TARGET'] = prev_env
        sign(work / 'lib' / signer_mod.LIBRARY, 'org.unixnu.ldid')
        shutil.copytree(Path(signing['cache']) / 'licenses', work / 'libexec/appsync-licenses')

        run('xcrun', 'clang', *flags, appsync_root / 'appinst.m', '-o', work / 'libexec/unixnu-appinst')
        entitlement_file = work / 'appinst-entitlements.plist'
        entitlement_file.write_bytes(plistlib.dumps({
            'application-identifier': 'org.unixnu.appinst',
            'platform-application': True,
            'com.apple.private.mobileinstall.allowedSPI': ['Install', 'InstallForLaunchServices'],
            'com.apple.security.exception.mach-lookup.global-name': ['com.apple.mobile.installd'],
        }))
        sign(work / 'libexec/unixnu-appinst', 'org.unixnu.appinst', entitlement_file)

        for source, dest in ((HELPER, 'helper'), (SPRINGBOARD, SPRINGBOARD_COPY)):
            src_dir = os_root / source
            if not src_dir.is_dir():
                raise SystemExit(f'Missing AppSync OS bundle directory: {src_dir}')
            shutil.copytree(src_dir, work / dest, dirs_exist_ok=True)
            (work / dest / 'UniXNUAppSync.runtime').write_text(f'{build_id}\n')

        originals = {}
        for source, dest in TARGETS.items():
            original, target_bin = os_root / source, work / dest
            before = entitlements(original)
            identity = details(original)['identifier']
            target_bin.write_bytes(patched[dest])
            target_bin.chmod(0o755)
            sign(target_bin)
            if entitlements(target_bin) != before or details(target_bin)['identifier'] != identity:
                raise ValueError('OS entitlements or identifier changed: ' + source)
            originals[source] = dict(sha256=original_shas[source], entitlements_preserved=True)

        files = {}
        for relative in ['lib/UniXNUAppSync.dylib', 'lib/' + signer_mod.LIBRARY, 'libexec/unixnu-appinst', *patched]:
            path = work / relative
            files[relative] = dict(details(path), sha256=sha(path))

        system_executables = {}
        for original_dir, directory in ((HELPER, 'helper'), (SPRINGBOARD, SPRINGBOARD_COPY)):
            for path in (work / directory).rglob('*'):
                if not path.is_file() or path.relative_to(work).as_posix() in files:
                    continue
                with path.open('rb') as stream:
                    magic = stream.read(4)
                if magic in MACHO:
                    original = os_root / original_dir / path.relative_to(work / directory)
                    if sha(path) != sha(original):
                        raise ValueError('nested system executable changed: ' + str(path))
                    system_executables['appsync/' + path.relative_to(work).as_posix()] = sha(original)

        report = dict(
            target=target,
            build=build_id,
            clang_target=clang_target,
            foundation_compat=fmt_version(dylib_compat),
            foundation_current=fmt_version(dylib_current),
            hardware_verified=False,
            originals=originals,
            files=files,
            scope='all-user-bundles',
            dynamic_user_trust=True,
            signature_repair=True,
            signer=signing,
            system_executables=system_executables,
            directories={f'appsync/{name}': name for name in ('lib', 'libexec', 'helper', 'coreservices')},
        )
        for directory in ('lib', 'libexec', 'helper', 'coreservices'):
            previous = output / directory
            if previous.exists():
                shutil.rmtree(previous)
            shutil.move(work / directory, previous)
        (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')

    print(
        f'PASS: nuwa AppSync {build_id} adapter built ({len(files)} signed files, '
        f'{len(system_executables)} nested system Mach-Os, Foundation {fmt_version(dylib_compat)}/{fmt_version(dylib_current)})'
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, required=True, help='Path to the UniXNU checkout')
    parser.add_argument('--os-root', type=Path, required=True, help='Mounted OS image root')
    parser.add_argument('--output', type=Path, required=True, help='Output directory for AppSync artifacts')
    parser.add_argument('--target', choices=('ios18', 'ios27'), default='ios18')
    parser.add_argument('--build', default='22G100')
    args = parser.parse_args()
    build(args.unixnu.resolve(), args.os_root.resolve(), args.output.resolve(), args.target, args.build)


if __name__ == '__main__':
    main()
