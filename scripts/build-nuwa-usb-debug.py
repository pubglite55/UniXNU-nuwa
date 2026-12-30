#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build libQcomXnuUsbDebug.a for Xiaomi 13 Pro (nuwa, SM8550) from XNU's real compile record."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path.cwd().resolve()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
USB_ROOT = (ROOT / 'refer/QcomXnuUsbDebug').resolve()
OUT = ROOT / 'build/qcom-usb-debug'
COMPILE_RECORD = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT/pe_kprintf.o.json'
KERNEL_UNSTRIPPED = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped'

SOC_PROFILE = 'soc/Sm8550.h'
UPSTREAM_UNITS = (
    'kernel/QcomXnuUsbDebug.c',
    'kernel/QcomUsbScreenshot.c',
    'kernel/QcomUsbDiagSteps.c',
    'usb/Dwc3.c',
    'soc/QcomUsbQualify.c',
    'soc/QcomUsbDmaDomain.c',
)
GLUE_SOURCE = DEVICE / 'package/BootUsbDebugGlue.c'

ALLOWED_IMPORTS = {
    '_PE_halt_restart',
    '_PE_parse_boot_argn',
    '_boot_cpu_id',
    '_cpu_number',
    '_master_cpu',
    '_ml_io_map',
    '_ml_static_vtop',
    '___stack_chk_guard',
    '___stack_chk_fail',
    '_bzero',
    '___bzero',
    '_memcpy',
    '_memset',
    '_memset_pattern16',
}

REQUIRED_EXPORTS = {
    '_qcom_usb_debug_' + name
    for name in (
        'init',
        'write',
        'putc',
        'poll',
        'panic_prepare',
        'panic_drain',
        'stop',
        'get_status',
        'control_start',
        'control_take_reboot',
        'control_arm_reboot',
        'control_take_diag',
        'control_poll_diag',
        'control_run_diag',
        'control_complete_diag',
        'control_reboot_failed',
        'wait_drained',
        'register_screenshot',
        'register_framebuffer',
        'set_screenshot_buffer',
    )
}


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_flags(record: dict) -> tuple[list[str], Path]:
    args = record['arguments']
    if not isinstance(args, list) or not args or not all(isinstance(a, str) for a in args):
        raise ValueError('compile record must contain a string arguments array')
    cwd = Path(record['directory']).resolve()
    source = Path(record['file'])
    source = (source if source.is_absolute() else cwd / source).resolve()
    if not cwd.is_dir() or not source.is_file():
        raise ValueError(f'reference directory/source unavailable: {cwd} / {source}')
    consumes = {
        '-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file',
        '--serialize-diagnostics', '-serialize-diagnostics',
    }
    discard = {
        '-c', '-fsyntax-only', '-M', '-MM', '-MD', '-MMD', '-MP', '-MG',
        '-save-temps', '-save-temps=obj',
    }
    flags = [args[0]]
    i = 1
    while i < len(args):
        a = args[i]
        if a in consumes:
            if i + 1 >= len(args):
                raise ValueError('truncated output/dependency option')
            i += 2
            continue
        if a in discard or a == record['file'] or a == str(source):
            i += 1
            continue
        if not a.startswith('-') and (cwd / a).resolve() == source:
            i += 1
            continue
        if any(a.startswith(p) and len(a) > len(p) for p in ('-o', '-MF', '-MT', '-MQ', '-MJ')):
            i += 1
            continue
        flags.append(a)
        i += 1
    return flags, cwd


def find_tool(name: str, compiler: str) -> str:
    found = shutil.which(name)
    if found:
        return found
    for prefix in ('/opt/homebrew/opt/llvm/bin', '/usr/local/opt/llvm/bin'):
        candidate = Path(prefix) / name
        if candidate.is_file():
            return str(candidate)
    sibling = Path(compiler).with_name(name)
    if sibling.is_file():
        return str(sibling)
    raise SystemExit(f'{name} not found in PATH or LLVM toolchain')


def main() -> None:
    if not USB_ROOT.is_dir():
        raise SystemExit(f'QcomXnuUsbDebug refer checkout missing: {USB_ROOT}; run "unixnu fetch"')
    profile = (USB_ROOT / SOC_PROFILE).resolve()
    if USB_ROOT not in profile.parents or not profile.is_file():
        raise SystemExit(f'SoC profile missing inside QcomXnuUsbDebug: {profile}')
    if not COMPILE_RECORD.is_file():
        raise SystemExit(f'XNU compile record missing: {COMPILE_RECORD}')
    if not GLUE_SOURCE.is_file():
        raise SystemExit(f'nuwa USB debug glue source missing: {GLUE_SOURCE}')

    record_bytes = COMPILE_RECORD.read_bytes()
    record = json.loads(record_bytes.decode().rstrip().rstrip(','))
    flags, cwd = compile_flags(record)
    if not any('arm64' in f or 'aarch64' in f for f in flags):
        raise SystemExit('QcomXnuUsbDebug requires ARM64 XNU compile record flags')

    ar = shutil.which('llvm-ar') or find_tool('llvm-ar', flags[0])
    nm = find_tool('llvm-nm', flags[0])

    OUT.mkdir(parents=True, exist_ok=True)
    report_path = OUT / 'build-report.json'
    previous_archive_sha = None
    if report_path.is_file():
        try:
            previous_archive_sha = json.loads(report_path.read_text()).get('archive_sha256')
        except (OSError, ValueError):
            previous_archive_sha = None

    # Stage a build-private copy so we keep fileset __DATA within D64AP budget
    # without touching refer/QcomXnuUsbDebug:
    #   1. Shrink static log ring from 4 MiB to 64 KiB.
    #   2. Move the 16 MiB static screenshot buffer out of __DATA BSS into an IOKit-allocated
    #      buffer supplied at runtime via qcom_usb_debug_set_screenshot_buffer().
    staged = OUT / 'src'
    if staged.exists():
        shutil.rmtree(staged)
    shutil.copytree(USB_ROOT, staged, ignore=shutil.ignore_patterns('.git', 'tests', 'tools', 'docs', 'patches'))

    buf_hdr = staged / 'kernel/QcomUsbBuffer.h'
    buf_text = buf_hdr.read_text()
    old_log_def = '#define SOC_USB_LOG_BUFFER_BYTES (4u * 1024u * 1024u)'
    if old_log_def not in buf_text:
        raise SystemExit(f'Expected {old_log_def!r} in {buf_hdr}')
    buf_hdr.write_text(buf_text.replace(old_log_def, '#define SOC_USB_LOG_BUFFER_BYTES (64u * 1024u)', 1))

    shot_src = staged / 'kernel/QcomUsbScreenshot.c'
    shot_text = shot_src.read_text()
    old_pixels = 'static uint8_t pixels[QUD_SCREENSHOT_MAX_BYTES];'
    new_pixels = (
        'static uint8_t *pixels;\n'
        'static size_t pixels_capacity;\n'
        'void qcom_usb_debug_set_screenshot_buffer(uint8_t *buffer, size_t bytes);\n'
        'void qcom_usb_debug_set_screenshot_buffer(uint8_t *buffer, size_t bytes)\n'
        '{\n'
        '    pixels = buffer;\n'
        '    pixels_capacity = buffer ? bytes : 0u;\n'
        '}'
    )
    old_capture = 'if (!provider(provider_cookie, pixels, sizeof(pixels), &w, &h) || !dimensions(w, h)) return -2;'
    new_capture = (
        'if (!pixels || !pixels_capacity) return -1;\n'
        '    if (!provider(provider_cookie, pixels, pixels_capacity, &w, &h) || !dimensions(w, h) ||\n'
        '        (uint64_t)w * h * 3u > pixels_capacity) return -2;'
    )
    if old_pixels not in shot_text or old_capture not in shot_text:
        raise SystemExit(f'Unexpected QcomUsbScreenshot.c layout in {shot_src}')
    shot_src.write_text(shot_text.replace(old_pixels, new_pixels, 1).replace(old_capture, new_capture, 1))

    defines = [
        '-I' + str(staged),
        '-I' + str(staged / 'kernel'),
        '-I' + str(staged / 'include'),
        f'-DQUD_SOC_HEADER="{SOC_PROFILE}"',
        '-Wno-reserved-identifier',
        '-Wno-pre-c11-compat',
        '-Wno-switch-default',
        '-Wno-missing-designated-field-initializers',
        '-Wno-unknown-warning-option',
    ]

    units = [(staged / u, Path(u).stem) for u in UPSTREAM_UNITS]
    units.append((GLUE_SOURCE, GLUE_SOURCE.stem))
    objects: list[str] = []
    source_hashes = {
        str(p.relative_to(USB_ROOT)): sha256_file(p)
        for p in sorted(USB_ROOT.rglob('*'))
        if p.is_file() and p.suffix in ('.c', '.h')
    }
    source_hashes['package/BootUsbDebugGlue.c'] = sha256_file(GLUE_SOURCE)
    source_hashes['scripts/build-nuwa-usb-debug.py'] = sha256_file(Path(__file__).resolve())

    for src, stem in units:
        if not src.is_file():
            raise SystemExit(f'missing source unit: {src}')
        obj = OUT / f'{stem}.o'
        log_path = OUT / f'{stem}.log'
        cmd = [*flags, *defines, '-c', str(src), '-o', str(obj)]
        proc = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log_path.write_bytes(proc.stdout)
        if proc.returncode != 0:
            raise SystemExit(f'Failed compiling {src} (exit {proc.returncode}):\n{proc.stdout.decode(errors="replace")}')
        objects.append(str(obj))

    archive = OUT / 'libQcomXnuUsbDebug.a'
    archive.unlink(missing_ok=True)
    subprocess.run([ar, 'rcs', str(archive), *objects], check=True)

    def symbols(mode: str) -> set[str]:
        lines = subprocess.check_output([nm, mode, '--extern-only', str(archive)], text=True).splitlines()
        return {line.split()[-1] for line in lines if line.strip() and not line.endswith(':')}

    defined = symbols('--defined-only')
    external = symbols('--undefined-only') - defined
    unexpected = external - ALLOWED_IMPORTS
    if unexpected:
        raise SystemExit(f'Unexpected external XNU imports in libQcomXnuUsbDebug.a: {sorted(unexpected)}')
    missing_exports = REQUIRED_EXPORTS - defined
    if missing_exports:
        raise SystemExit(f'Missing public QcomXnuUsbDebug exports: {sorted(missing_exports)}')

    native_imports = subprocess.check_output([nm, '--undefined-only', str(OUT / 'QcomXnuUsbDebug.o')], text=True)
    if any(s in native_imports for s in ('QcomUsbEnterIdentityDma', 'QcomUsbRestoreDma')):
        raise SystemExit('Identity DMA fallback unexpectedly referenced by QcomXnuUsbDebug.o')

    archive_sha = sha256_file(archive)
    report = {
        'soc': SOC_PROFILE,
        'compile_record_sha256': hashlib.sha256(record_bytes).hexdigest(),
        'archive_sha256': archive_sha,
        'external_imports': sorted(external),
        'public_exports': sorted(REQUIRED_EXPORTS),
        'source_sha256': source_hashes,
    }
    report_path.write_text(json.dumps(report, indent=2) + '\n')

    if archive_sha != previous_archive_sha:
        KERNEL_UNSTRIPPED.unlink(missing_ok=True)

    print(f'Built nuwa QcomXnuUsbDebug archive ({len(units)} units, {len(external)} XNU imports, sha256 {archive_sha[:16]}...)')


if __name__ == '__main__':
    main()
