#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build and stage libFuxiAppleID.dylib (+ Redwood fuxi-anisetted / optional Absinthe relay) for nuwa iOS."""
import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]

MOBILE_GESTALT_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64-ios, arm64e-ios ]
install-name:    '/usr/lib/libMobileGestalt.dylib'
exports:
  - targets:         [ arm64-ios, arm64e-ios ]
    symbols:         [ _MGCopyAnswer ]
...
"""


def cdhash_of(binary: Path) -> str:
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'signed binary has no CDHash: {binary}')
    return match.group(1)


def stage_signed_binary(source: Path, destination: Path, identifier: str, entitlements: Path | None = None) -> str:
    source = source.expanduser().resolve()
    if not source.is_file():
        raise SystemExit(f'Missing FairPlay runtime binary: {source}')
    shutil.copy2(source, destination)
    destination.chmod(0o755)
    command = [
        'codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', identifier,
    ]
    if entitlements is not None:
        command += ['--entitlements', str(entitlements)]
    command.append(str(destination))
    subprocess.run(command, check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(destination)], check=True)
    return cdhash_of(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('target', choices=('ios18', 'ios27', 'ios', 'macos27'))
    parser.add_argument('--absinthe-relay', default='',
                        help='Optional Mac/PC Absinthe relay host[:port] written to etc/absinthe-relay.txt')
    parser.add_argument('--anisetted-bin', type=Path, default=None,
                        help='Prebuilt arm64e fuxi-anisetted executable (Redwood pure C++20 apple-auth)')
    parser.add_argument('--build-anisetted', action='store_true',
                        help='Build Redwood pure C++20 fuxi-anisetted automatically if --anisetted-bin is omitted')
    parser.add_argument('--sapd-bin', type=Path, default=None,
                        help='Optional prebuilt arm64 fuxi-sapd executable (on-device FairPlay SAP Mescal signer)')
    parser.add_argument('--nacd-bin', type=Path, default=None,
                        help='Optional prebuilt arm64 redwood_nacd executable (loopback Redwood NAC/APNS daemon)')
    parser.add_argument('--fp-engines-dir', type=Path, default=None,
                        help='Optional directory containing libCoreFP.so / libstoreapi.so for fuxi-sapd')
    parser.add_argument('--fpdec-bin', type=Path, default=None,
                        help='Optional prebuilt redwood_fpdec arm64 executable')
    parser.add_argument('--fpd-bin', type=Path, default=None,
                        help='Optional prebuilt redwood_fpd arm64 executable')
    parser.add_argument('--fp-store-dylib', type=Path, default=None,
                        help='Optional prebuilt libNuwaFairPlayStore.dylib arm64e dylib')
    parser.add_argument('--fp-install-dylib', type=Path, default=None,
                        help='Optional prebuilt libNuwaFairPlayInstall.dylib arm64e dylib')
    parser.add_argument('--fp-daemon-plist', type=Path, default=None,
                        help='Optional org.unixnu.redwood.fpd.plist launchd job')
    parser.add_argument('--cellular-agent-bin', type=Path, default=None,
                        help='Optional prebuilt signed qcom-cellular daemon for pdp_ip0 configd publication')
    args = parser.parse_args()

    out = args.output.resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    if args.target == 'macos27':
        (out / 'report.json').write_text(json.dumps({'built': False, 'target': args.target, 'directories': {}}, indent=2) + '\n')
        return

    src = DEVICE / 'package/FuxiAppleID.mm'
    if not src.is_file():
        raise SystemExit(f'Missing {src}')

    clang_target = 'arm64e-apple-ios18.0' if args.target == 'ios18' else 'arm64e-apple-ios27.0'
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    tbd = out / 'libMobileGestalt.tbd'
    tbd.write_text(MOBILE_GESTALT_TBD)

    lib_dir = out / 'lib'
    lib_dir.mkdir(parents=True, exist_ok=True)
    dylib = lib_dir / 'libFuxiAppleID.dylib'

    subprocess.run([
        'xcrun', 'clang++',
        '-target', clang_target,
        '-isysroot', sdk,
        '-dynamiclib', '-O2', '-g0',
        '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-deprecated-declarations',
        '-fobjc-arc',
        '-Wl,-not_for_dyld_shared_cache',
        '-install_name', '/usr/lib/libFuxiAppleID.dylib',
        str(src), str(tbd),
        '-framework', 'Foundation',
        '-framework', 'Security',
        '-o', str(dylib),
    ], check=True)
    dylib.chmod(0o755)
    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', 'org.unixnu.fuxi.appleid',
        str(dylib),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(dylib)], check=True)
    dylib_cdhash = cdhash_of(dylib)

    # Merged into bluetooth-lib/ -> union-mounted over /usr/lib by sheng-bluetooth-runtime.patch (bluetooth=1).
    directories = {'bluetooth-lib': 'lib'}
    files = {'lib/libFuxiAppleID.dylib': hashlib.sha256(dylib.read_bytes()).hexdigest()}
    cdhashes = {'libFuxiAppleID.dylib': dylib_cdhash}

    relay = (args.absinthe_relay or os.environ.get('NUWA_ABSINTHE_RELAY', '')).strip()
    if not relay and args.nacd_bin is not None:
        # FuxiAppleID reads /private/var/ngpu/etc/absinthe-relay.txt; point it at the local redwood_nacd.
        relay = '127.0.0.1:19836'
    if relay:
        etc_dir = out / 'etc'
        etc_dir.mkdir(parents=True, exist_ok=True)
        relay_file = etc_dir / 'absinthe-relay.txt'
        relay_file.write_text(relay + '\n')
        directories['etc'] = 'etc'
        files['etc/absinthe-relay.txt'] = hashlib.sha256(relay_file.read_bytes()).hexdigest()

    # Root loopback TCP shell daemon for all non-macOS device targets.
    # Stock iOS 18.6.2 has no /bin/sh; unixnu-shd carries built-in commands plus exec/PTY support.
    # package/NuwaRootShell.c provides a read-only sysctl <name> builtin (sysctlbyname, no write).
    shd_src = DEVICE / 'package/NuwaRootShell.c'
    shd_core = DEVICE / 'package/NuwaRootShellCore.h'
    for required in (shd_src, shd_core):
        if not required.is_file():
            raise SystemExit(f'Missing {required}')
    bin_dir = out / 'bin'
    bin_dir.mkdir(parents=True, exist_ok=True)
    shd_dst = bin_dir / 'unixnu-shd'
    subprocess.run([
        'xcrun', 'clang',
        '-target', clang_target,
        '-isysroot', sdk,
        '-std=c11', '-O2', '-g0',
        '-Wall', '-Wextra', '-Werror',
        str(shd_src),
        '-o', str(shd_dst),
    ], check=True)
    shd_dst.chmod(0o755)
    shd_ent = out / 'shell-entitlements.plist'
    shd_ent.write_bytes(plistlib.dumps({
        'com.apple.private.security.no-container': True,
    }))
    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', '4096',
        '--identifier', 'org.unixnu.shell',
        '--entitlements', str(shd_ent),
        str(shd_dst),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(shd_dst)], check=True)
    cdhashes['unixnu-shd'] = cdhash_of(shd_dst)
    directories['wifi-bin'] = 'bin'
    files['bin/unixnu-shd'] = hashlib.sha256(shd_dst.read_bytes()).hexdigest()

    daemons_dir = out / 'daemons'
    daemons_dir.mkdir(parents=True, exist_ok=True)
    shell_job = {
        'Label': 'org.unixnu.shell',
        'ProgramArguments': [
            '/usr/libexec/unixnu-shd',
        ],
        'RunAtLoad': True,
        'KeepAlive': {'SuccessfulExit': False},
        'EnablePressuredExit': False,
        'ProcessType': 'Adaptive',
        'JetsamProperties': {
            'ActiveSoftMemoryLimit': 32,
            'InactiveHardMemoryLimit': 24,
            'JetsamMemoryLimit': 32,
            'JetsamPriority': 100,
        },
        'ThrottleInterval': 3,
        'UserName': 'root',
    }
    shell_job_path = daemons_dir / 'org.unixnu.shell.plist'
    shell_job_path.write_bytes(plistlib.dumps(shell_job))
    directories['daemons'] = 'daemons'
    files['daemons/org.unixnu.shell.plist'] = hashlib.sha256(shell_job_path.read_bytes()).hexdigest()

    ani_bin = args.anisetted_bin
    if ani_bin is None and args.build_anisetted:
        ani_bin = out / 'build/fuxi-anisetted'
        ani_target = 'ios18' if args.target == 'ios18' else 'ios27'
        subprocess.run([
            sys.executable, str(DEVICE / 'scripts/build-fuxi-redwood-anisetted.py'),
            '--target', ani_target,
            '--output', str(ani_bin),
        ], check=True)

    if ani_bin is not None:
        ani_src = ani_bin.expanduser().resolve()
        if not ani_src.is_file():
            raise SystemExit(f'Missing fuxi-anisetted binary: {ani_src}')
        ani_dst = bin_dir / 'fuxi-anisetted'
        shutil.copy2(ani_src, ani_dst)
        ani_dst.chmod(0o755)
        ani_ent = out / 'anisetted-entitlements.plist'
        ani_ent.write_bytes(plistlib.dumps({
            'com.apple.private.security.no-container': True,
        }))
        subprocess.run([
            'codesign', '--force', '--sign', '-', '--pagesize', '4096',
            '--identifier', 'org.unixnu.fuxi.anisetted',
            '--entitlements', str(ani_ent),
            str(ani_dst),
        ], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(ani_dst)], check=True)
        cdhashes['fuxi-anisetted'] = cdhash_of(ani_dst)
        directories['wifi-bin'] = 'bin'
        files['bin/fuxi-anisetted'] = hashlib.sha256(ani_dst.read_bytes()).hexdigest()

        job = {
            'Label': 'org.unixnu.fuxi.anisetted',
            'ProgramArguments': [
                '/usr/libexec/fuxi-anisetted',
                '--state-dir', '/private/var/db/fuxi-redwood-adi',
            ],
            'RunAtLoad': True,
            'KeepAlive': True,
            'EnablePressuredExit': False,
            'ProcessType': 'Adaptive',
            'JetsamProperties': {
                'ActiveSoftMemoryLimit': 48,
                'InactiveHardMemoryLimit': 32,
                'JetsamMemoryLimit': 48,
                'JetsamPriority': 100,
            },
            'ThrottleInterval': 3,
            'UserName': 'root',
        }
        job_path = daemons_dir / 'org.unixnu.fuxi.anisetted.plist'
        job_path.write_bytes(plistlib.dumps(job))
        directories['daemons'] = 'daemons'
        files['daemons/org.unixnu.fuxi.anisetted.plist'] = hashlib.sha256(job_path.read_bytes()).hexdigest()

    if args.sapd_bin is not None:
        sap_src = args.sapd_bin.expanduser().resolve()
        if not sap_src.is_file():
            raise SystemExit(f'Missing fuxi-sapd binary: {sap_src}')
        sap_dst = bin_dir / 'fuxi-sapd'
        shutil.copy2(sap_src, sap_dst)
        sap_dst.chmod(0o755)
        sap_ent = out / 'sapd-entitlements.plist'
        sap_ent.write_bytes(plistlib.dumps({
            'com.apple.private.security.no-container': True,
            'dynamic-codesigning': True,
            'com.apple.security.cs.allow-jit': True,
            'com.apple.security.cs.allow-unsigned-executable-memory': True,
        }))
        subprocess.run([
            'codesign', '--force', '--sign', '-', '--pagesize', '4096',
            '--identifier', 'org.unixnu.fuxi.sapd',
            '--entitlements', str(sap_ent),
            str(sap_dst),
        ], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(sap_dst)], check=True)
        cdhashes['fuxi-sapd'] = cdhash_of(sap_dst)
        directories['wifi-bin'] = 'bin'
        files['bin/fuxi-sapd'] = hashlib.sha256(sap_dst.read_bytes()).hexdigest()

        sap_job = {
            'Label': 'org.unixnu.fuxi.sapd',
            'ProgramArguments': [
                '/usr/libexec/fuxi-sapd',
                '--lib-dir', '/private/var/ngpu/fp-engines',
                '--state-dir', '/private/var/db/fuxi-redwood-adi',
                '--port', '8099',
            ],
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
            'ThrottleInterval': 5,
            'UserName': 'root',
        }
        sap_job_path = daemons_dir / 'org.unixnu.fuxi.sapd.plist'
        sap_job_path.write_bytes(plistlib.dumps(sap_job))
        directories['daemons'] = 'daemons'
        files['daemons/org.unixnu.fuxi.sapd.plist'] = hashlib.sha256(sap_job_path.read_bytes()).hexdigest()

    if args.nacd_bin is not None:
        nacd_src = args.nacd_bin.expanduser().resolve()
        if not nacd_src.is_file():
            raise SystemExit(f'Missing redwood_nacd binary: {nacd_src}')
        nacd_dst = bin_dir / 'redwood_nacd'
        shutil.copy2(nacd_src, nacd_dst)
        nacd_dst.chmod(0o755)
        nacd_ent = out / 'nacd-entitlements.plist'
        nacd_ent.write_bytes(plistlib.dumps({
            'com.apple.private.security.no-container': True,
            'dynamic-codesigning': True,
            'com.apple.security.cs.allow-jit': True,
            'com.apple.security.cs.allow-unsigned-executable-memory': True,
        }))
        subprocess.run([
            'codesign', '--force', '--sign', '-', '--pagesize', '4096',
            '--identifier', 'org.unixnu.redwood.nacd',
            '--entitlements', str(nacd_ent),
            str(nacd_dst),
        ], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(nacd_dst)], check=True)
        cdhashes['redwood_nacd'] = cdhash_of(nacd_dst)
        directories['wifi-bin'] = 'bin'
        files['bin/redwood_nacd'] = hashlib.sha256(nacd_dst.read_bytes()).hexdigest()

        nacd_job = {
            'Label': 'org.unixnu.redwood.nacd',
            'ProgramArguments': [
                '/usr/libexec/redwood_nacd',
                '--state-dir', '/private/var/db/fuxi-redwood-adi/nac',
                '--port', '19836',
            ],
            'RunAtLoad': True,
            'KeepAlive': True,
            'EnablePressuredExit': False,
            'ProcessType': 'Adaptive',
            'JetsamProperties': {
                'ActiveSoftMemoryLimit': 192,
                'InactiveHardMemoryLimit': 128,
                'JetsamMemoryLimit': 192,
                'JetsamPriority': 100,
            },
            'ThrottleInterval': 3,
            'UserName': 'root',
        }
        nacd_job_path = daemons_dir / 'org.unixnu.redwood.nacd.plist'
        nacd_job_path.write_bytes(plistlib.dumps(nacd_job))
        directories['daemons'] = 'daemons'
        files['daemons/org.unixnu.redwood.nacd.plist'] = hashlib.sha256(nacd_job_path.read_bytes()).hexdigest()

    if args.fp_engines_dir is not None:
        eng_src = args.fp_engines_dir.expanduser().resolve()
        if not eng_src.is_dir():
            raise SystemExit(f'Missing fp-engines directory: {eng_src}')
        eng_dst = out / 'fp-engines'
        shutil.copytree(eng_src, eng_dst)
        directories['fp-engines'] = 'fp-engines'
        for p in sorted(x for x in eng_dst.rglob('*') if x.is_file()):
            files[f'fp-engines/{p.relative_to(eng_dst).as_posix()}'] = hashlib.sha256(p.read_bytes()).hexdigest()

    fp_ent = out / 'redwood-fp-entitlements.plist'
    if any(path is not None for path in (args.fpdec_bin, args.fpd_bin)):
        fp_ent.write_bytes(plistlib.dumps({'com.apple.private.security.no-container': True}))
    if args.fpdec_bin is not None:
        fpdec_dst = bin_dir / 'redwood_fpdec'
        cdhashes['redwood_fpdec'] = stage_signed_binary(args.fpdec_bin, fpdec_dst, 'org.unixnu.redwood.fpdec', fp_ent)
        directories['wifi-bin'] = 'bin'
        files['bin/redwood_fpdec'] = hashlib.sha256(fpdec_dst.read_bytes()).hexdigest()
    if args.fpd_bin is not None:
        fpd_dst = bin_dir / 'redwood_fpd'
        cdhashes['redwood_fpd'] = stage_signed_binary(args.fpd_bin, fpd_dst, 'org.unixnu.redwood.fpd', fp_ent)
        directories['wifi-bin'] = 'bin'
        files['bin/redwood_fpd'] = hashlib.sha256(fpd_dst.read_bytes()).hexdigest()
    if args.fp_store_dylib is not None:
        store_dst = lib_dir / 'libNuwaFairPlayStore.dylib'
        cdhashes['libNuwaFairPlayStore.dylib'] = stage_signed_binary(
            args.fp_store_dylib, store_dst, 'org.unixnu.fairplay.store')
        directories['bluetooth-lib'] = 'lib'
        files['lib/libNuwaFairPlayStore.dylib'] = hashlib.sha256(store_dst.read_bytes()).hexdigest()
    if args.fp_install_dylib is not None:
        install_dst = lib_dir / 'libNuwaFairPlayInstall.dylib'
        cdhashes['libNuwaFairPlayInstall.dylib'] = stage_signed_binary(
            args.fp_install_dylib, install_dst, 'org.unixnu.fairplay.install')
        directories['bluetooth-lib'] = 'lib'
        files['lib/libNuwaFairPlayInstall.dylib'] = hashlib.sha256(install_dst.read_bytes()).hexdigest()
    if args.fp_daemon_plist is not None:
        fp_plist_src = args.fp_daemon_plist.expanduser().resolve()
        if not fp_plist_src.is_file():
            raise SystemExit(f'Missing FairPlay launchd plist: {fp_plist_src}')
        fp_plist_dst = daemons_dir / 'org.unixnu.redwood.fpd.plist'
        shutil.copy2(fp_plist_src, fp_plist_dst)
        directories['daemons'] = 'daemons'
        files['daemons/org.unixnu.redwood.fpd.plist'] = hashlib.sha256(fp_plist_dst.read_bytes()).hexdigest()

    if args.cellular_agent_bin is not None:
        cellular_ent = out / 'cellular-agent-entitlements.plist'
        cellular_ent.write_bytes(plistlib.dumps({'com.apple.private.security.no-container': True}))
        cellular_dst = bin_dir / 'qcom-cellular'
        cdhashes['qcom-cellular'] = stage_signed_binary(
            args.cellular_agent_bin, cellular_dst, 'org.unixnu.qcom.cellular', cellular_ent)
        directories['wifi-bin'] = 'bin'
        files['bin/qcom-cellular'] = hashlib.sha256(cellular_dst.read_bytes()).hexdigest()
        cellular_job = {
            'Label': 'org.unixnu.qcom.cellular',
            'ProgramArguments': ['/usr/libexec/qcom-cellular'],
            'RunAtLoad': True,
            'KeepAlive': True,
            'EnablePressuredExit': False,
            'ProcessType': 'Adaptive',
            'ThrottleInterval': 3,
            'UserName': 'root',
        }
        cellular_job_path = daemons_dir / 'org.unixnu.qcom.cellular.plist'
        cellular_job_path.write_bytes(plistlib.dumps(cellular_job, sort_keys=True))
        directories['daemons'] = 'daemons'
        files['daemons/org.unixnu.qcom.cellular.plist'] = hashlib.sha256(cellular_job_path.read_bytes()).hexdigest()

    report = {
        'built': True,
        'target': args.target,
        'clang_target': clang_target,
        'hardware_verified': False,
        'cdhashes': cdhashes,
        'directories': directories,
        'files': files,
        'absinthe_relay': relay,
        'sapd': args.sapd_bin is not None,
        'nacd': args.nacd_bin is not None,
        'fp_engines': args.fp_engines_dir is not None,
        'cellular_agent': args.cellular_agent_bin is not None,
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Staged Apple ID compatibility runtime ({clang_target}): {out}; '
          f'libFuxiAppleID CDHash {dylib_cdhash}; unixnu-shd CDHash {cdhashes["unixnu-shd"]}')


if __name__ == '__main__':
    main()
