#!/usr/bin/env python3
"""Host-test the nuwa 22G100 Bluetooth controller with the resolved component headers."""
import argparse
import hashlib
import importlib.util
import json
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / 'package'
PROFILE = 'ios-18.6.2-22G100'


def require(condition, message):
    if not condition:
        raise ValueError(message)


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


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
            require('BTAudioHALPlugin.driver' in runtime['audio_system_plugins'], 'missing system BT audio plugin')
            require(not runtime.get('bluetooth_tool'), 'unsupported 24A446 userspace on 22G100')
        require(('scripts/stage-bluetooth-firmware.py' in runtime.get('firmware_tools', [])) == enabled,
                name + ' firmware selection')
        base = payload['kernel_args']
        require([arg for arg in base if arg.startswith('bluetooth=')] == (['bluetooth=2'] if enabled else []),
                name + ' boot mode')
        if enabled:
            lines = [base, base + payload['install']['confirm_args']]
            for entry in payload.get('extra_entries', []):
                lines.append([a for a in base if a.split('=')[0] not in entry['drop_args']] + entry['add_args'])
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
        verify_firmware(tree, work, a.runtime)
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
                                      built_addon_checked=bool(a.runtime),
                                      probe_sha256=hashlib.sha256(source.encode()).hexdigest()), indent=2)+'\n')
    print('PASS: 22G100 controller, 24A446 isolation, QCA firmware and addon')


if __name__ == '__main__':
    main()
