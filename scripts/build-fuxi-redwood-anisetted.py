#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Cross-compile MbedTLS v3.6.2 + apple-auth v0.1.6 (+ store-v1-md patch) and fuxi-anisetted for arm64e iOS."""
import argparse
import concurrent.futures
import hashlib
import os
import shutil
import stat
import subprocess
import tarfile
import tempfile
import urllib.request
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]

APPLE_AUTH_REPO = 'https://github.com/apple-auth/apple-auth.git'
APPLE_AUTH_TAG = 'v0.1.6'
APPLE_AUTH_COMMIT = 'e8d4002c6eb51944d5aa05b0f45d035205939e0b'

MBEDTLS_URL = 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2'
MBEDTLS_SHA256 = '8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca'

APPLE_AUTH_CORE_SOURCES = [
    'src/adi/core.cpp',
    'src/adi/key_derivation.cpp',
    'src/adi/file_key/mutation.cpp',
    'src/adi/state.cpp',
    'src/adi/otp.cpp',
    'src/adi/mac.cpp',
    'src/adi/android.cpp',
    'src/adi/ios.cpp',
    'src/adi/parameters.cpp',
    'src/adi/provisioning.cpp',
    'src/adi/provisioning/mixer.cpp',
    'src/adi/provisioning/seed.cpp',
    'src/crypto/crypto.cpp',
    'src/store/core.cpp',
]

STATIC_EXPORT_H = """#ifndef APPLE_AUTH_EXPORT_H
#define APPLE_AUTH_EXPORT_H
#define APPLE_AUTH_EXPORT
#define APPLE_AUTH_NO_EXPORT
#define APPLE_AUTH_DEPRECATED
#define APPLE_AUTH_DEPRECATED_EXPORT
#define APPLE_AUTH_DEPRECATED_NO_EXPORT
#endif
"""

IOS_ARM64E_CC_WRAPPER = """#!/bin/sh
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
        -mmacosx-version-min=*|-mmacos-version-min=*)
            continue
            ;;
    esac
    escaped=$(printf "%s" "$arg" | sed "s/'/'\\\\''/g")
    out="$out '$escaped'"
done
eval "exec xcrun clang -target \\"$IOS_CLANG_TARGET\\" -isysroot \\"$IOS_SDK\\" $out"
"""


def download_verified(url: str, dest: Path, expected_sha256: str) -> None:
    req = urllib.request.Request(url, headers={'User-Agent': 'UniXNU-nuwa-build/1.0'})
    with urllib.request.urlopen(req, timeout=120) as resp, dest.open('wb') as out:
        shutil.copyfileobj(resp, out)
    actual = hashlib.sha256(dest.read_bytes()).hexdigest()
    if expected_sha256 and actual != expected_sha256:
        raise SystemExit(f'SHA-256 mismatch for {url}: got {actual}, expected {expected_sha256}')


def build_mbedcrypto(work: Path, sdk: str, clang_target: str, out_lib: Path, out_inc: Path) -> None:
    tarball = work / 'mbedtls-3.6.2.tar.bz2'
    download_verified(MBEDTLS_URL, tarball, MBEDTLS_SHA256)
    src_root = work / 'mbedtls-src'
    src_root.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tarball, 'r:bz2') as tf:
        tf.extractall(src_root)
    subdirs = [p for p in src_root.iterdir() if p.is_dir()]
    if len(subdirs) != 1:
        raise SystemExit(f'Unexpected mbedtls tarball layout in {src_root}')
    mbed_dir = subdirs[0]

    wrapper = work / 'ios-arm64e-clang'
    wrapper.write_text(IOS_ARM64E_CC_WRAPPER, encoding='utf-8')
    wrapper.chmod(wrapper.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    build_dir = work / 'mbedtls-build'
    env = dict(os.environ, IOS_SDK=sdk, IOS_CLANG_TARGET=clang_target)
    gen = ['-G', 'Ninja'] if shutil.which('ninja') else []
    subprocess.run([
        'cmake', '-S', str(mbed_dir), '-B', str(build_dir), *gen,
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
    subprocess.run(['cmake', '--build', str(build_dir), '--target', 'mbedcrypto', '--parallel', str(jobs)], env=env, check=True)

    built_lib = build_dir / 'library/libmbedcrypto.a'
    if not built_lib.is_file():
        raise SystemExit(f'Missing built libmbedcrypto.a at {built_lib}')
    lipo = subprocess.check_output(['lipo', '-info', str(built_lib)], text=True).strip()
    print(f'Built MbedTLS crypto archive: {lipo}')
    if 'arm64e' not in lipo:
        raise SystemExit(f'Expected arm64e libmbedcrypto.a, got: {lipo}')

    shutil.copy2(built_lib, out_lib)
    if out_inc.exists():
        shutil.rmtree(out_inc)
    shutil.copytree(mbed_dir / 'include', out_inc)


def build_apple_auth(work: Path, sdk: str, clang_target: str, mbed_inc: Path, patch_path: Path, out_lib: Path, out_inc: Path) -> None:
    src_dir = work / 'apple-auth-src'
    subprocess.run(
        ['git', 'clone', '--depth', '1', '--branch', APPLE_AUTH_TAG, APPLE_AUTH_REPO, str(src_dir)],
        check=True,
    )
    head = subprocess.check_output(['git', '-C', str(src_dir), 'rev-parse', 'HEAD'], text=True).strip()
    if head != APPLE_AUTH_COMMIT:
        raise SystemExit(f'apple-auth {APPLE_AUTH_TAG} commit mismatch: got {head}, expected {APPLE_AUTH_COMMIT}')
    subprocess.run(['git', '-C', str(src_dir), 'apply', str(patch_path)], check=True)

    gen_inc = work / 'apple-auth-gen-inc'
    (gen_inc / 'apple_auth').mkdir(parents=True, exist_ok=True)
    (gen_inc / 'apple_auth/export.h').write_text(STATIC_EXPORT_H, encoding='utf-8')

    obj_dir = work / 'apple-auth-obj'
    obj_dir.mkdir(parents=True, exist_ok=True)

    def compile_one(rel: str) -> Path:
        src = src_dir / rel
        if not src.is_file():
            raise SystemExit(f'Missing apple-auth source: {src}')
        obj = obj_dir / (rel.replace('/', '_') + '.o')
        subprocess.run([
            'xcrun', 'clang++',
            '-target', clang_target,
            '-isysroot', sdk,
            '-std=c++20', '-O2', '-g0',
            '-DAPPLE_AUTH_STATIC_DEFINE',
            f'-I{src_dir / "include"}',
            f'-I{gen_inc}',
            f'-I{src_dir / "src"}',
            f'-I{mbed_inc}',
            '-c', str(src),
            '-o', str(obj),
        ], check=True)
        return obj

    workers = max(1, min(len(APPLE_AUTH_CORE_SOURCES), int(os.environ.get('NUWA_BUILD_JOBS', '2'))))
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        objs = list(ex.map(compile_one, APPLE_AUTH_CORE_SOURCES))

    tmp_lib = obj_dir / 'libapple_auth_adi.a'
    subprocess.run(['libtool', '-static', '-o', str(tmp_lib), *[str(o) for o in objs]], check=True)
    lipo = subprocess.check_output(['lipo', '-info', str(tmp_lib)], text=True).strip()
    print(f'Built apple-auth ADI+Store archive: {lipo}')
    if 'arm64e' not in lipo:
        raise SystemExit(f'Expected arm64e libapple_auth_adi.a, got: {lipo}')

    if tmp_lib.resolve() != out_lib.resolve():
        shutil.copy2(tmp_lib, out_lib)
    if out_inc.exists():
        shutil.rmtree(out_inc)
    shutil.copytree(src_dir / 'include/apple_auth', out_inc / 'apple_auth')
    shutil.copy2(gen_inc / 'apple_auth/export.h', out_inc / 'apple_auth/export.h')


def ensure_static_deps(cache_dir: Path, sdk: str, clang_target: str, patch_path: Path) -> tuple[Path, Path, Path, Path]:
    mbed_lib = cache_dir / 'libmbedcrypto.a'
    aa_lib = cache_dir / 'libapple_auth_adi.a'
    mbed_inc = cache_dir / 'mbed-include'
    aa_inc = cache_dir / 'aa-include'
    stamp = cache_dir / 'stamp.txt'
    want_stamp = f'{clang_target}:{APPLE_AUTH_COMMIT}:{MBEDTLS_SHA256}:{hashlib.sha256(patch_path.read_bytes()).hexdigest()}\n'

    if (mbed_lib.is_file() and aa_lib.is_file() and
            (mbed_inc / 'mbedtls/md.h').is_file() and
            (aa_inc / 'apple_auth/core.hpp').is_file() and
            stamp.is_file() and stamp.read_text(encoding='utf-8') == want_stamp):
        print(f'Using cached Redwood Anisette static deps: {cache_dir}')
        return aa_lib, mbed_lib, aa_inc, mbed_inc

    cache_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='nuwa-redwood-deps-', dir=cache_dir) as td:
        work = Path(td)
        tmp_mbed_lib = work / 'libmbedcrypto.a'
        tmp_mbed_inc = work / 'mbed-include'
        tmp_aa_lib = work / 'libapple_auth_adi.a'
        tmp_aa_inc = work / 'aa-include'

        build_mbedcrypto(work, sdk, clang_target, tmp_mbed_lib, tmp_mbed_inc)
        build_apple_auth(work, sdk, clang_target, tmp_mbed_inc, patch_path, tmp_aa_lib, tmp_aa_inc)

        for dst in (mbed_inc, aa_inc):
            if dst.exists():
                shutil.rmtree(dst)
        shutil.move(str(tmp_mbed_inc), str(mbed_inc))
        shutil.move(str(tmp_aa_inc), str(aa_inc))
        shutil.move(str(tmp_mbed_lib), str(mbed_lib))
        shutil.move(str(tmp_aa_lib), str(aa_lib))
        stamp.write_text(want_stamp, encoding='utf-8')

    return aa_lib, mbed_lib, aa_inc, mbed_inc


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target', choices=('ios18', 'ios27'), default='ios18',
                        help='Target iOS ABI (ios18 -> arm64e-apple-ios18.0, ios27 -> arm64e-apple-ios27.0)')
    parser.add_argument('--cache-dir', type=Path, default=None,
                        help='Cache directory for arm64e libapple_auth_adi.a and libmbedcrypto.a')
    parser.add_argument('--output', type=Path, required=True,
                        help='Output path for arm64e fuxi-anisetted executable')
    parser.add_argument('--self-test-patch', type=Path, default=None,
                        help='Verify apple-auth-store-v1-md.patch and core source list against a local apple-auth checkout')
    args = parser.parse_args()

    patch_path = DEVICE / 'patches/apple-auth-store-v1-md.patch'
    if not patch_path.is_file():
        raise SystemExit(f'Missing {patch_path}')

    if args.self_test_patch is not None:
        src_dir = args.self_test_patch.expanduser().resolve()
        subprocess.run(['git', '-C', str(src_dir), 'apply', '--check', str(patch_path)], check=True)
        for rel in APPLE_AUTH_CORE_SOURCES:
            if not (src_dir / rel).is_file():
                raise SystemExit(f'Missing apple-auth core source in checkout: {rel}')
        print(f'PASS: apple-auth-store-v1-md.patch and {len(APPLE_AUTH_CORE_SOURCES)} core sources verified')
        return

    src = DEVICE / 'package/fuxi-anisetted.mm'
    if not src.is_file():
        raise SystemExit(f'Missing {src}')

    clang_target = 'arm64e-apple-ios18.0' if args.target == 'ios18' else 'arm64e-apple-ios27.0'
    cache_dir = (args.cache_dir or (DEVICE / f'.cache/redwood-anisette-{args.target}')).expanduser().resolve()
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    aa_lib, mbed_lib, aa_inc, mbed_inc = ensure_static_deps(cache_dir, sdk, clang_target, patch_path)

    out = args.output.expanduser().resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        'xcrun', 'clang++',
        '-target', clang_target,
        '-isysroot', sdk,
        '-std=c++20', '-O2', '-g0', '-fobjc-arc',
        '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-deprecated-declarations',
        '-DAPPLE_AUTH_STATIC_DEFINE',
        f'-I{aa_inc}',
        f'-I{mbed_inc}',
        str(src), str(aa_lib), str(mbed_lib),
        '-framework', 'Foundation',
        '-framework', 'Security',
        '-o', str(out),
    ], check=True)
    out.chmod(0o755)
    lipo = subprocess.check_output(['lipo', '-info', str(out)], text=True).strip()
    print(f'Built {out}: {lipo}')
    if 'arm64e' not in lipo:
        raise SystemExit(f'Expected arm64e fuxi-anisetted executable, got: {lipo}')


if __name__ == '__main__':
    main()
