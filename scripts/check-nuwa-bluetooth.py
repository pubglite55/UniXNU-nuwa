#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-test the nuwa 22G100 Bluetooth controller with the resolved component headers."""
import argparse
import hashlib
import importlib.util
import json
import plistlib
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / 'package'
PROFILE = 'ios-18.6.2-22G100-d93ap'


def require(condition, message):
    if not condition:
        raise ValueError(message)


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


# Paths and launch users from the 22G100 launchd cache. This only checks
# packaging. The kernel's per-boot lite policy is tested separately.
SYSTEM = '/System/Library/'
PRIVATE = SYSTEM + 'PrivateFrameworks/'
SERVICES = {
    'bluetoothd': '/usr/sbin/bluetoothd',
    'BlueTool': '/usr/sbin/BlueTool',
    'bluetoothuserd': '/usr/libexec/bluetoothuserd',
    'mobile.installd': '/usr/libexec/installd',
    'appstored': PRIVATE + 'AppStoreDaemon.framework/Support/appstored',
    'storekitd': SYSTEM + 'Frameworks/StoreKit.framework/Support/storekitd',
    'identityservicesd': PRIVATE + 'IDS.framework/identityservicesd.app/identityservicesd',
    'accountsd': SYSTEM + 'Frameworks/Accounts.framework/accountsd',
    'akd': PRIVATE + 'AuthKit.framework/akd',
    'cloudd': PRIVATE + 'CloudKitDaemon.framework/Support/cloudd',
    'bird': PRIVATE + 'iCloudDriveCore.framework/bird',
}


def verify_native_services(files, check_audio_plugin=True):
    entries = {name: (mode, body) for name, mode, body in files}
    require(len(entries) == len(files), 'duplicate addon path')

    def member(path, expected_mode=0o644):
        mode, body = entries.get(path, (None, None))
        require(mode == expected_mode and body, 'missing, empty or wrong mode: ' + path)
        return body

    # Verify 22G100 Bluetooth userspace adapter, Apple ID compat layer, and AppSync overlay.
    member('bluetooth-bin/BlueTool', 0o755)
    member('bluetooth-bin/bluetoothd', 0o755)
    member('bluetooth-bin/QcaBluetooth.runtime', 0o644)
    member('bluetooth-lib/QcaBTType0.dylib', 0o755)
    member('bluetooth-lib/libFuxiAppleID.dylib', 0o755)
    member('wifi-bin/fuxi-anisetted', 0o755)
    member('wifi-bin/unixnu-shd', 0o755)
    member('daemons/org.unixnu.fuxi.anisetted.plist', 0o644)
    member('daemons/org.unixnu.shell.plist', 0o644)
    member('appsync/lib/UniXNUAppSync.dylib', 0o755)
    member('appsync/lib/libunixnu-ldid.dylib', 0o755)
    member('appsync/libexec/installd', 0o755)
    member('appsync/libexec/unixnu-appinst', 0o755)
    member('appsync/helper/com.apple.MobileInstallationHelperService', 0o755)
    member('appsync/helper/UniXNUAppSync.runtime', 0o644)
    member('appsync/coreservices/SpringBoard.app/SpringBoard', 0o755)
    member('appsync/coreservices/SpringBoard.app/UniXNUAppSync.runtime', 0o644)

    cache = member('xpc/launchd.plist')
    member('xpc/launchd.plist.sig')
    jobs = plistlib.loads(cache)['LaunchDaemons']
    labels = [job.get('Label') for job in jobs.values()]
    for name, path in SERVICES.items():
        label = 'com.apple.' + name
        job = jobs.get(SYSTEM + 'LaunchDaemons/' + label + '.plist', {})
        require(job.get('Label') == label and labels.count(label) == 1, 'missing or duplicate ' + label)
        require(not job.get('Disabled') and job.get('MachServices'), 'inactive launchd job ' + label)
        user = '_installd' if name == 'mobile.installd' else ('root' if name == 'BlueTool' else 'mobile')
        require(job.get('UserName') == user, 'unexpected launch user for ' + label)
        argv = job.get('ProgramArguments')
        require(isinstance(argv, list) and argv[:1] == [path] and job.get('Program', path) == path,
                'unexpected executable for ' + label)
    ani_job = jobs.get(SYSTEM + 'LaunchDaemons/org.unixnu.fuxi.anisetted.plist', {})
    require(ani_job.get('Label') == 'org.unixnu.fuxi.anisetted' and ani_job.get('UserName') == 'root' and
            ani_job.get('ProgramArguments', [])[:1] == ['/usr/libexec/fuxi-anisetted'],
            'missing or invalid org.unixnu.fuxi.anisetted launchd job')
    shell_job = jobs.get(SYSTEM + 'LaunchDaemons/org.unixnu.shell.plist', {})
    require(shell_job.get('Label') == 'org.unixnu.shell' and labels.count('org.unixnu.shell') == 1 and
            shell_job.get('UserName') == 'root' and
            shell_job.get('ProgramArguments') == ['/usr/libexec/unixnu-shd'] and
            shell_job.get('RunAtLoad') is True and
            shell_job.get('KeepAlive') == {'SuccessfulExit': False} and
            shell_job.get('ThrottleInterval') == 3 and
            shell_job.get('EnablePressuredExit') is False and
            shell_job.get('ProcessType') == 'Adaptive',
            'missing or invalid org.unixnu.shell launchd job')
    require(plistlib.loads(member('daemons/org.unixnu.shell.plist')) == shell_job,
            'org.unixnu.shell daemon plist differs from launchd cache')
    if check_audio_plugin:
        plugin = 'audio/BTAudioHALPlugin.driver/'
        info = plistlib.loads(member(plugin + 'Info.plist'))
        require(info.get('CFBundleIdentifier') == 'com.apple.audio.BTAudioHALPlugin' and
                info.get('CFBundleExecutable') == 'BTAudioHALPlugin', 'invalid Bluetooth audio plugin')
        member(plugin + 'BTAudioHALPlugin', 0o755)
        member(plugin + '_CodeSignature/CodeResources')
    print(f'PASS: {len(SERVICES)} native job definitions, 22G100 Bluetooth/AppSync/AppleID/root-shell overlays'
          + (' and audio bundle' if check_audio_plugin else ' (system audio HAL unshadowed)') + ' (packaging only)')
    return dict(launchd_sha256=hashlib.sha256(cache).hexdigest(), checked_jobs=sorted(SERVICES),
                audio_plugin_bundled=bool(check_audio_plugin))


def verify_firmware(unixnu, work, runtime):
    spec = importlib.util.spec_from_file_location('addon', unixnu / 'scripts/addon-add-dir.py')
    addon = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(addon)
    manifest = json.loads((ROOT / 'firmware/bluetooth/manifest.json').read_text())['files']
    stage = ROOT / 'scripts/stage-bluetooth-firmware.py'
    output = work / 'stage'
    run(sys.executable, stage, output)
    report = json.loads((output / 'report.json').read_text())
    prefix = report['firmware_prefix']
    require(prefix == 'firmware/qca' and report['files'] == manifest, 'incorrect QCA output')
    directory = output / report['directory']
    require(directory == output / prefix, 'firmware_tools directory mismatch')
    if runtime:
        request = json.loads((runtime / 'request.json').read_text())
        require((request['target'], request['build']) == ('ios18', '22G100'), 'wrong runtime profile')
        packed = Path(json.loads((runtime / 'generated.json').read_text())['gpu_addon'])
    else:
        original, packed = work / 'before.bin', work / 'after.bin'
        addon.write(original, [('test/keep', 0o644, b'unchanged')])
        run(sys.executable, unixnu / 'scripts/addon-add-dir.py', original, packed, prefix, directory)
    files = addon.read(packed)
    if not runtime:
        require(('test/keep', 0o644, b'unchanged') in files, 'existing addon entry changed')
    names = [name for name, _, _ in files if name.startswith(prefix + '/')]
    require(sorted(names) == sorted(prefix + '/' + f for f in manifest), 'unexpected QCA file list')
    for name, _, body in files:
        if name in names:
            pin = manifest[Path(name).name]
            require(len(body) == pin['bytes'] and hashlib.sha256(body).hexdigest() == pin['sha256'], name)
    # A failed restage must not leave a success report available for the next builder.
    bad = work / 'bad'
    bad.mkdir()
    for name in manifest:
        (bad / name).write_bytes((directory / name).read_bytes())
    path = bad / next(iter(manifest))
    path.write_bytes(path.read_bytes()[:-1])
    result = subprocess.run([sys.executable, stage, output, '--source', bad, '--no-fetch'],
                            capture_output=True, text=True)
    require(result.returncode and 'identity mismatch' in result.stderr and not (output / 'report.json').exists(),
            'corrupt firmware not rejected cleanly')
    return (verify_native_services(files, check_audio_plugin=bool(
        request.get('audio_tool') and 'BTAudioHALPlugin.driver' in request.get('audio_system_plugins', ())))
        if runtime else None)


def verify_board(unixnu):
    sys.path.insert(0, str(unixnu / 'scripts'))
    from unixnu.profiles import merge
    board = tomllib.loads((ROOT / 'board.toml').read_text())
    overrides = board.pop('os_overrides')
    for name in (PROFILE, 'ios-27.0.1-24A446'):
        effective = merge(board, overrides[name])
        payload = effective['payload']
        runtime = payload['runtime']
        enabled = name == PROFILE
        require(('QcaBluetooth' in effective['components']['include']) == enabled, name + ' component')
        owner = effective['kernel']['embedded_components'].get('QcaBluetooth')
        require(owner == ('build-nuwa-legacy-display-27.py' if enabled else None), name + ' archive')
        if enabled:
            require(effective['kernel']['archives'].count(owner) == 1, 'Bluetooth build owner')
            if 'audio_system_plugins' in runtime:
                require('BTAudioHALPlugin.driver' in runtime['audio_system_plugins'], 'missing system BT audio plugin')
            require(runtime.get('bluetooth_tool') == 'scripts/build-bluetooth-userspace.py' and
                    runtime.get('bluetooth_target') == 'ios18', 'missing 22G100 Bluetooth userspace builder')
            require(runtime.get('appleid_tool') == 'scripts/build-appleid-userspace.py' and
                    runtime.get('appleid_target') == 'ios18', 'missing 22G100 Apple ID userspace builder')
            require(runtime.get('appsync') is True and runtime.get('appsync_tool') == 'scripts/build-appsync.py',
                    'missing 22G100 AppSync userspace builder')
        else:
            require(not runtime.get('bluetooth_tool'), name + ' unexpected Bluetooth tool')
            require(not runtime.get('appleid_tool'), name + ' unexpected Apple ID tool')
            require(not runtime.get('appsync'), name + ' unexpected AppSync flag')
        base = payload['kernel_args']
        require([arg for arg in base if arg.startswith('bluetooth=')] == (['bluetooth=1'] if enabled else []),
                name + ' boot mode')
        require(not any(arg.startswith('nuwa-ids=') for arg in base), 'default boot leaves IDS active')
        extras = payload.get('extra_entries', [])
        ids = [entry for entry in extras if entry['id'] == 'xnu-ids']
        require(len(ids) == int(enabled), name + ' IDS isolation menu')
        for entry in extras:
            opts = [arg for arg in entry['add_args'] if arg.startswith('nuwa-ids=')]
            require(opts == (['nuwa-ids=0'] if entry in ids else []), name + ' IDS selection')
        if enabled:
            require('lite=1' in base and ids[0]['add_args'] == ['nuwa-ids=0'] and not ids[0]['drop_args'],
                    'IDS isolation entry must preserve every other boot option')
            lines = [base, base + payload['install']['confirm_args']]
            for entry in extras:
                drop = set(entry['drop_args']) | {a.split('=', 1)[0] for a in entry['add_args']}
                lines.append([a for a in base if a.split('=', 1)[0] not in drop] + entry['add_args'])
            require(all(len(' '.join(line).encode()) < 1000 for line in lines), 'kernel argument overflow')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir', required=True, type=Path)
    p.add_argument('--unixnu', type=Path, default=ROOT.parent / 'UniXNU')
    p.add_argument('--runtime', type=Path, help='also inspect the final runtime addon from this build')
    p.add_argument('--soc', type=Path)
    p.add_argument('--qca', type=Path)
    p.add_argument('--smmu', type=Path)
    p.add_argument('--cc', default='clang')
    p.add_argument('--cxx', default='clang++')
    p.add_argument('--no-sanitize', action='store_true')
    a = p.parse_args()
    tree = a.unixnu.resolve()
    soc = (a.soc or tree / 'kits/Sm8550Platform').resolve()
    qca = (a.qca or tree / 'drivers/QcaBluetooth').resolve()
    smmu = (a.smmu or tree / 'kits/ArmSmmu4K').resolve()
    flags = ['-Wall', '-Wextra', '-Werror']
    if not a.no_sanitize:
        flags.append('-fsanitize=address,undefined')
    a.work_dir.mkdir(parents=True, exist_ok=True)
    a.work_dir = a.work_dir.resolve()
    report = a.work_dir / 'report.json'
    report.unlink(missing_ok=True)
    verify_board(tree)
    source = (PKG / 'BluetoothProbe.cpp').read_text()
    with tempfile.TemporaryDirectory(dir=a.work_dir) as td:
        work = Path(td)
        services = verify_firmware(tree, work, a.runtime)
        for name, sources in [('platform', [soc / 'Sm8550GeniUart.c', soc / 'Sm8550QupDma.c',
                                            smmu / 'ArmSmmu4K.c', PKG / 'tests/bluetooth_platform.c']),
                              ('trace', [PKG / 'tests/bluetooth_hci_trace.c'])]:
            run(a.cc, '-std=c11', *flags, '-I', soc, '-I', smmu, *sources, '-o', work / name)
            run(work / name)
        # Keep the actual board functions unchanged. Only the OS and the hardware are simulated.
        fragments = [('constexpr unsigned kRx=', 'bool map('), ('int attachDma()', 'int stopEngine()'),
                     ('int powerOn()', 'int requestPower(')]
        extracted = []
        for begin, end in fragments:
            start = source.index(begin)
            extracted.append(source[start:source.index(end, start)])
        (work / 'nuwa-bt-functions.inc').write_text('\n'.join(extracted))
        for std in ('c++17', 'gnu++2b'):
            run(a.cxx, '-std=' + std, *flags, '-I', PKG, '-I', soc, '-I', qca / 'include', '-I', work,
                PKG / 'tests/bluetooth_controller.cpp', '-o', work / 'controller')
            run(work / 'controller')
            run(sys.executable, ROOT / 'scripts/check-wcn-power.py', '--cxx', a.cxx, '--standard', std,
                '--work-dir', work / ('power-' + std), *(['--no-sanitize'] if a.no_sanitize else []))
    report.write_text(json.dumps(dict(passed=True, hardware_verified=False, sanitizers=not a.no_sanitize,
                                      built_addon_checked=bool(a.runtime), native_services=services,
                                      probe_sha256=hashlib.sha256(source.encode()).hexdigest()), indent=2)+'\n')
    print('PASS: 22G100 controller, 24A446 isolation, QCA firmware and addon')


if __name__ == '__main__':
    main()
