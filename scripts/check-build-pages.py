#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Collect D64AP/22G100 build evidence in a NEW logs/page-evidence/ directory.

Run once on the macOS builder, after packaging. Only real generated files and
Mach-O measurements qualify; there is no fallback to config, logs or cache hits.
A successful static audit says nothing about the running phone.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys


SCRIPTS = Path(__file__).resolve().parent
PROFILE = 'ios-18.6.2-22G100'
MODE = 'CONFIG_XNU_ARM64_16K_PAGES'
STACK = {'DEVELOPMENT': 32768, 'RELEASE': 16384}
IMAGES = {'kernel': 'kernel/kernel.macho', 'boot': 'boot/boot.img',
          'payload': 'payload/payload.img', 'cust': 'payload/cust.img'}


class InvalidEvidence(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise InvalidEvidence(message)


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def document(path):
    result = json.loads(path.read_bytes())
    require(isinstance(result, dict), f'{path.name}: expected an object')
    return result


def request_page(built):
    # Match the last definition in the effective .config, not the defconfig.
    page = None
    for line in (built / '.config').read_text(encoding='utf-8').splitlines():
        line = line.strip()
        if line.startswith(MODE + '='):
            page = {'y': 16384, 'n': 4096}.get(line.split('=', 1)[1])
        elif re.fullmatch(r'#\s*' + MODE + ' is not set', line):
            page = 4096
    require(page is not None, f'.config: missing/invalid {MODE}')
    return page


def assym(path, evidence_dir, variant):
    # osfmk/conf/Makefile.template generates the primary and _NUM variants
    # from the same genassym.o output. Both definitions must be present once.
    data = path.read_bytes()
    fields = ('PGSHIFT', 'PGBYTES', 'KERNEL_STACK_SIZE')
    values = {}
    for line in data.decode('ascii').splitlines():
        if not line.strip():
            continue
        match = re.fullmatch(r'\s*#define\s+(\w+)\s+[#\$]?(-?[0-9]+)\s*', line)
        require(match, 'unexpected non-numeric genassym output')
        name, number = match.groups()
        if name.removesuffix('_NUM') in fields:
            require(name not in values, f'duplicate {name}')
            values[name] = int(number)
    # Do not copy compiler environments, source paths, .config or command dumps.
    (evidence_dir / f'{variant}-assym.s').write_bytes(data)
    for name in fields:
        require(name in values and values[name] == values.get(name + '_NUM'),
                f'missing or conflicting {name} and {name}_NUM')
    return {**{k: values[k] for k in fields}, 'assym_sha256': hashlib.sha256(data).hexdigest()}


def reference(xnu, evidence_dir):
    # Resolve the precise LTO build from the pinned reference builder's own
    # content key. Never follow an arbitrary metadata path or pick the newest.
    folder = xnu / 'fileset-reference'
    final = folder / 'mach.release.bcm2837.unstripped.noctf'
    record = document(final.with_suffix('.json'))
    inputs = record['inputs']
    key = hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()
    build = folder / ('lto-' + key[:16])
    require(Path(record['build']).resolve() == build.resolve(), 'RELEASE build path/key mismatch')
    obj = build / 'lto-obj/RELEASE_ARM64_BCM2837'
    values = assym(obj / 'osfmk/RELEASE/assym.s', evidence_dir, 'RELEASE')
    require(inputs == document(build / 'inputs.json') and inputs['mode'] == 'lto'
            and inputs['target'] == 'ios' and inputs['versions']['UNIXNU_XNU_VERSION'] == '11417.140.69',
            'RELEASE inputs/mode or XNU version mismatch')
    # CFLAGS and config describe the request, not the compiler's answer.
    # Preserve only the mode; never put raw inputs/environment in artifacts.
    flag = inputs['environment']['XNU_ARM64_16K_PAGES']
    commands = json.loads((build / 'lto-command.json').read_bytes())
    options = [s.split('=', 1)[1] for s in commands if s.startswith('CFLAGS_EXTRA=')]
    require(flag in ('0', '1') and len(options) == 1 and 'KERNEL_CONFIGS=RELEASE' in commands,
            'missing RELEASE page flag or command')
    defines = [opt for opt in options[0].split() if opt.startswith(('-DXNU_ARM64_16K_PAGES', '-UXNU_ARM64_16K_PAGES'))]
    require(defines == (['-DXNU_ARM64_16K_PAGES=1'] if flag == '1' else []),
            'conflicting RELEASE page request and CFLAGS')
    values['requested_cpu_page'] = 16384 if flag == '1' else 4096
    digest = sha256(final)
    require(digest == record['sha256'] == sha256(obj / 'mach.release.bcm2837.unstripped'),
            'RELEASE reference does not match the linked image and record')
    values.update(reference_sha256=digest, inputs_sha256=key)
    return values


def prelink(built):
    text = (built / 'logs/prelink.log').read_text(encoding='utf-8', errors='replace')
    counts = re.findall(r'unresolved closure references:\s*(\d+);\s*stubbed functions:\s*(\d+)(?=\s*(?:;|$))', text, re.M)
    require(counts and len(counts) == text.count('unresolved closure references:') == text.count('stubbed functions:')
            and all(pair == ('0', '0') for pair in counts), 'missing, malformed or non-zero prelink counts')
    return dict(unresolved=int(counts[-1][0]), stubbed=int(counts[-1][1]))


def package(built):
    manifest = document(built / 'package.manifest.json')
    require((manifest['device'], manifest['os_profile'], manifest['configuration']) ==
            ('nuwa', PROFILE, 'nuwa_ios18_defconfig'), 'wrong device, profile or defconfig')
    hashes = {}
    for name, relative in IMAGES.items():
        path = built / relative
        record = document(path.with_suffix('.json')) if name == 'cust' else manifest['outputs'][path.name]
        require(path.stat().st_size == record['bytes'] > 0, f'{name}: size mismatch')
        hashes[name] = sha256(path)
        require(hashes[name] == record['sha256'], f'{name}: manifest digest mismatch')
    return hashes


def inspect_images(built, expected, evidence_dir, result):
    binary_path = evidence_dir / 'binary.json'
    cmd = [sys.executable, '-B', str(SCRIPTS / 'check-kernel-pages.py'),
           '--expect', str(expected), '--report', str(binary_path)]
    if expected == 16384:
        # BCM2837 uses a 47-bit user root and a separate 39-bit kernel root.
        cmd.append('--require-split')
    for name, relative in IMAGES.items():
        cmd.extend(('--' + name, str(built / relative)))
    proc = subprocess.run(cmd, stdout=subprocess.DEVNULL)
    report = document(binary_path)
    measured = report.get('binary_cpu_page')
    if measured in (4096, 16384):
        result['binary_cpu_page'] = measured
    require(proc.returncode == 0 and report.get('ok') is True and report.get('errors') == [] and measured == expected
            and report.get('requested_cpu_page') == expected, 'Mach-O gate failed (see binary.json)')
    payload = document(built / 'payload/payload.json')
    hashes = result['image_sha256']
    require(payload['kernel_sha256'] == hashes['kernel'] and payload['payload_sha256'] == hashes['payload']
            == report['images']['payload']['payload_sha256'] == report['images']['boot']['payload_sha256'],
            'payload report or boot ramdisk does not match the package')
    # The entry probe can change the staged kernel. Check both identities;
    # only the three copies of the *staged* kernel must be identical.
    for name in IMAGES:
        image = report['images'][name]
        if expected == 16384:
            require(image.get('split_16k') is True, f'{name}: no verified split-root evidence')
        digest = hashes['kernel'] if name == 'kernel' else payload['payload_kernel_sha256']
        require(re.fullmatch('[0-9a-f]{64}', digest) and image['kernel_sha256'] == digest
                and image['binary_cpu_page'] == expected, f'{name}: kernel digest or CPU page mismatch')
    result['embedded_kernel_sha256'] = payload['payload_kernel_sha256']


def check_build(built, expected, cc):
    evidence = built / 'logs/page-evidence'
    evidence.mkdir(parents=True, exist_ok=False)
    result = dict(ok=False, expected_cpu_page=expected, requested_cpu_page=None,
                  compiled_cpu_page=None, binary_cpu_page=None, runtime_cpu_page=None,
                  runtime_user_page=None, errors=[])

    def collect(label, function, *args, **kwargs):
        # Keep independent diagnostics on a failed build, without echoing
        # untrusted input lines, compiler flags, credentials or environment.
        try:
            return function(*args, **kwargs)
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
            reason = str(exc) if isinstance(exc, InvalidEvidence) else type(exc).__name__
            if isinstance(exc, OSError) and exc.filename:
                reason += ' ' + Path(exc.filename).name
            result['errors'].append(f'{label}: {reason}')
            return None

    result['requested_cpu_page'] = collect('effective .config', request_page, built)
    if result['requested_cpu_page'] != expected:
        result['errors'].append('effective .config does not request the expected CPU page')
    request = collect('runtime request', document, built / 'runtime/request.json') or {}
    result['runtime_request_page'] = request.get('page_size') if request.get('page_size') in (4096, 16384) else None
    if (request.get('target'), request.get('build'), result['runtime_request_page']) != ('ios18', '22G100', expected):
        result['errors'].append('runtime build request is missing or inconsistent')
    xnu = built / 'tree/build/xnu'
    dev = xnu / 'ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/assym.s'
    result['DEVELOPMENT'] = collect('DEVELOPMENT', assym, dev, evidence, 'DEVELOPMENT')
    result['RELEASE'] = collect('RELEASE', reference, xnu, evidence)
    for variant, stack in STACK.items():
        values = result[variant]
        if values and (values['PGSHIFT'] != expected.bit_length() - 1 or values['PGBYTES'] != expected
                       or values['KERNEL_STACK_SIZE'] != stack):
            result['errors'].append(f'{variant}: wrong PGSHIFT, PGBYTES or KERNEL_STACK_SIZE')
    dev_values, rel_values = result['DEVELOPMENT'], result['RELEASE']
    if rel_values and rel_values['requested_cpu_page'] != expected:
        result['errors'].append('RELEASE command did not request the expected CPU page')
    if (dev_values and rel_values and dev_values['PGBYTES'] == rel_values['PGBYTES'] in (4096, 16384)
            and dev_values['PGSHIFT'] == rel_values['PGSHIFT'] == dev_values['PGBYTES'].bit_length() - 1):
        result['compiled_cpu_page'] = dev_values['PGBYTES']
    result['prelink'] = collect('prelink', prelink, built)
    result['image_sha256'] = collect('package', package, built)
    collect('binary', inspect_images, built, expected, evidence, result)
    for script in ('check-xnu-pages.py', 'check-16k-memory.py'):
        cmd = [sys.executable, '-B', str(SCRIPTS / script), '--xnu', str(built / 'tree/refer/xnu'), '--cc', cc]
        with (evidence / (Path(script).stem + '.log')).open('xb') as log:
            status = collect(script, subprocess.run, cmd, stdout=log, stderr=subprocess.STDOUT)
        if not status or status.returncode != 0:
            result['errors'].append(f'{script}: source/host gate failed')
    result['ok'] = not result['errors']
    (evidence / 'summary.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--built', required=True, type=Path, help='fresh out/nuwa/<profile>/<defconfig stem>')
    parser.add_argument('--expect', required=True, type=int, choices=(4096, 16384))
    parser.add_argument('--cc', default='clang')
    args = parser.parse_args()
    try:
        result = check_build(args.built.resolve(strict=True), args.expect, args.cc)
    except OSError as exc:
        parser.error(f'expected fresh output and writable logs/page-evidence: {type(exc).__name__}')
    print(json.dumps(result, indent=2))
    return 0 if result['ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
