#!/usr/bin/env python3
"""Extract and verify Apple Music arm64-v8a FairPlay SAP ELF libraries (libCoreFP.so, libstoreapi.so).

Accepts a .zip, .apk, nested .apks/.xapk, or .tar/.tar.gz/.tgz archive (or a directory).
Only stages libCoreFP.so and libstoreapi.so needed by on-device fuxi-sapd.
"""
import argparse
import io
import shutil
import struct
import tarfile
import zipfile
from pathlib import Path

REQUIRED = ('libCoreFP.so', 'libstoreapi.so')
WANTED = set(REQUIRED)


def verify_aarch64_elf(name: str, data: bytes) -> None:
    if len(data) < 64 or data[:4] != b'\x7fELF':
        raise SystemExit(f'{name}: not an ELF binary')
    ei_class = data[4]
    ei_data = data[5]
    e_machine = struct.unpack_from('<H', data, 18)[0]
    if ei_class != 2 or ei_data != 1 or e_machine != 183:
        raise SystemExit(
            f'{name}: expected ELF64 little-endian AArch64 (class=2 data=1 machine=183), '
            f'got class={ei_class} data={ei_data} machine={e_machine}'
        )


def collect_from_zip_bytes(raw: bytes, found: dict[str, bytes], depth: int = 0) -> None:
    if depth > 2:
        return
    with zipfile.ZipFile(io.BytesIO(raw)) as zf:
        for info in zf.infolist():
            if info.is_dir():
                continue
            base = Path(info.filename).name
            if base in WANTED and ('arm64-v8a' in info.filename or base not in found):
                found[base] = zf.read(info)
            elif depth < 2 and base.endswith('.apk') and ('arm64' in base.lower() or 'config' in base.lower() or base == 'base.apk'):
                collect_from_zip_bytes(zf.read(info), found, depth + 1)


def collect_from_archive(src: Path) -> dict[str, bytes]:
    found: dict[str, bytes] = {}
    if src.is_dir():
        for p in sorted(src.rglob('*.so')):
            if p.name in WANTED:
                found[p.name] = p.read_bytes()
        return found

    raw = src.read_bytes()
    if raw[:4] == b'PK\x03\x04':
        collect_from_zip_bytes(raw, found, depth=0)
        return found

    try:
        with tarfile.open(fileobj=io.BytesIO(raw), mode='r:*') as tf:
            for member in tf.getmembers():
                if not member.isfile():
                    continue
                base = Path(member.name).name
                if base in WANTED:
                    f = tf.extractfile(member)
                    if f is not None:
                        found[base] = f.read()
    except tarfile.TarError as exc:
        raise SystemExit(f'Unsupported fp-engines archive format ({src}): {exc}') from exc
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='Path to .zip/.apk/.apks/.xapk/.tar.gz archive or directory')
    parser.add_argument('output', type=Path, help='Output directory for verified .so libraries')
    args = parser.parse_args()

    src = args.source.expanduser().resolve()
    if not src.exists():
        raise SystemExit(f'Missing source: {src}')

    found = collect_from_archive(src)
    missing = [name for name in REQUIRED if name not in found]
    if missing:
        raise SystemExit(
            f'Missing required Apple Music arm64-v8a libraries in {src}: {", ".join(missing)} '
            f'(found: {", ".join(sorted(found)) or "none"})'
        )

    out = args.output.expanduser().resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    for name in REQUIRED:
        blob = found[name]
        verify_aarch64_elf(name, blob)
        (out / name).write_bytes(blob)
        print(f'Verified {name}: {len(blob)} bytes (ELF64 AArch64)')


if __name__ == '__main__':
    main()
