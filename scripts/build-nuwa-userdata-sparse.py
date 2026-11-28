#!/usr/bin/env python3
"""Build chunked, zstd-compressed Android sparse pieces for nuwa's iOS 27.0.1 SHNGROOT v2 userdata."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path
from types import SimpleNamespace

BLOCK = 4096
MIB = 1 << 20
CHUNK = 8 * MIB
SPARSE_MAGIC = 0xED26FF3A
RAW, FILL, DONT_CARE = 0xCAC1, 0xCAC2, 0xCAC3
MAX_RAW_BLOCKS = 4096  # 16 MiB per RAW chunk
ZERO_BLOCK = bytes(BLOCK)

LOG_RESERVE_BLOCKS = 1024 * 256  # NativeUfs kDefaultReserveMiB = 1024 MiB
LOG_TAIL_BLOCKS = 32 * 256       # NativeUfs log window = last 32 MiB
DATA_CLEAR_HEAD_BLOCKS = 64 * 256  # Clear first 64 MiB of persistent 180 GiB Data window


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while buf := f.read(CHUNK):
            h.update(buf)
    return h.hexdigest()


def parse_vroot_header(header_path: Path) -> dict:
    data = header_path.read_bytes()
    if len(data) != 544 or data[:8] != b'VROOT01\x00':
        raise SystemExit(f'{header_path}: invalid VROOT01 header (len={len(data)})')
    ver, hdr_b, blk_b, flags = struct.unpack_from('<IIII', data, 8)
    img_b, cnt = struct.unpack_from('<QQ', data, 24)
    gen = struct.unpack_from('<Q', data, 152)[0]
    if ver != 1 or blk_b != BLOCK or cnt != (img_b + BLOCK - 1) // BLOCK:
        raise SystemExit(f'{header_path}: unexpected VROOT geometry')
    return {
        'image_bytes': img_b,
        'block_count': cnt,
        'generation': gen,
        'image_sha256': data[56:88].hex(),
        'table_sha256': data[88:120].hex(),
        'key_sha256': data[120:152].hex(),
    }


def make_shngroot_v2_header(entries: list[tuple[str, int, int, int, int, bytes]], image_bytes: int) -> bytes:
    """Build 4096-byte SHNGROOT v2 manifest: (name, offset, size, block_size, flags, sha256_digest)."""
    if len(entries) > 8:
        raise ValueError('SHNGROOT supports at most 8 entries')
    header = bytearray(BLOCK)
    header[0:8] = b'SHNGROOT'
    struct.pack_into('<IIQ', header, 8, 2, len(entries), image_bytes)
    for idx, (name, offset, size, blk_sz, flags, digest) in enumerate(entries):
        if len(digest) != 32:
            raise ValueError(f'{name}: digest must be 32 bytes')
        struct.pack_into('<32sQQII32s40s', header, 24 + 128 * idx,
                         name.encode('ascii'), offset, size, blk_sz, flags, digest, bytes(40))
    header[4064:4096] = hashlib.sha256(bytes(header[:4064])).digest()
    return bytes(header)


class SingleSparseWriter:
    """Emit a single self-contained Android sparse image covering total_blks."""

    def __init__(self, path: Path, total_blks: int):
        self.path = path
        self.total_blks = total_blks
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.out = self.path.open('wb')
        self.out.write(bytes(28))
        self.chunks = 0
        self.cursor = 0
        self.payload_bytes = 28
        self.raw = bytearray()
        self.raw_blocks = 0
        self.zero_run = 0

    def _emit_dont_care(self, count: int) -> None:
        if count <= 0:
            return
        self.out.write(struct.pack('<HHII', DONT_CARE, 0, count, 12))
        self.chunks += 1
        self.cursor += count
        self.payload_bytes += 12

    def flush_raw(self) -> None:
        if self.raw_blocks:
            chunk_bytes = 12 + len(self.raw)
            self.out.write(struct.pack('<HHII', RAW, 0, self.raw_blocks, chunk_bytes))
            self.out.write(self.raw)
            self.chunks += 1
            self.payload_bytes += chunk_bytes
            self.raw.clear()
            self.raw_blocks = 0

    def flush_zero(self) -> None:
        if self.zero_run:
            self.out.write(struct.pack('<HHII', FILL, 0, self.zero_run, 16))
            self.out.write(bytes(4))
            self.chunks += 1
            self.payload_bytes += 16
            self.zero_run = 0

    def skip_to(self, target_blk: int) -> None:
        if target_blk < self.cursor:
            raise ValueError(f'backward seek in sparse stream: {target_blk} < {self.cursor}')
        if target_blk > self.cursor:
            self.flush_raw()
            self.flush_zero()
            self._emit_dont_care(target_blk - self.cursor)

    def write_zero_blocks(self, count: int) -> None:
        if count <= 0:
            return
        self.flush_raw()
        self.zero_run += count
        self.cursor += count

    def write_blocks(self, buf: bytes | memoryview) -> None:
        if len(buf) % BLOCK != 0:
            raise ValueError(f'unaligned buffer size {len(buf)}')
        mv = memoryview(buf)
        for off in range(0, len(mv), BLOCK):
            blk = mv[off:off + BLOCK]
            if blk == ZERO_BLOCK:
                self.flush_raw()
                self.zero_run += 1
            else:
                self.flush_zero()
                self.raw.extend(blk)
                self.raw_blocks += 1
                if self.raw_blocks == MAX_RAW_BLOCKS:
                    self.flush_raw()
            self.cursor += 1

    def close(self) -> int:
        self.flush_raw()
        self.flush_zero()
        if self.cursor < self.total_blks:
            self._emit_dont_care(self.total_blks - self.cursor)
        if self.cursor != self.total_blks:
            raise AssertionError(f'{self.path}: cursor {self.cursor} != total_blks {self.total_blks}')
        size = self.out.tell()
        self.out.seek(0)
        self.out.write(struct.pack('<IHHHHIIII', SPARSE_MAGIC, 1, 0, 28, 12,
                                   BLOCK, self.total_blks, self.chunks, 0))
        self.out.close()
        return size


class ChunkedSparseWriter:
    """Split contiguous or gapped block writes across multiple standalone sparse pieces and zstd each finished piece."""

    def __init__(self, work_dir: Path, total_blks: int, max_piece_bytes: int, compress: bool = True):
        self.work_dir = work_dir
        self.work_dir.mkdir(parents=True, exist_ok=True)
        self.total_blks = total_blks
        self.max_piece_bytes = max_piece_bytes
        self.compress = compress
        self.writer: SingleSparseWriter | None = None
        self.piece_idx = 0
        self.piece_start_blk = 0
        self.cursor = 0
        self.pieces: list[dict] = []

    def _open_piece(self, start_blk: int) -> None:
        self.piece_idx += 1
        name = f'piece-{self.piece_idx:02d}.simg'
        self.writer = SingleSparseWriter(self.work_dir / name, self.total_blks)
        self.piece_start_blk = start_blk
        self.writer.skip_to(start_blk)
        self.cursor = start_blk

    def _roll_if_needed(self) -> None:
        if self.writer is None:
            return
        pending = len(self.writer.raw)
        if self.writer.payload_bytes + pending >= self.max_piece_bytes:
            self.finish_piece()

    def finish_piece(self) -> None:
        if self.writer is None:
            return
        end_blk = self.writer.cursor
        raw_path = self.writer.path
        raw_bytes = self.writer.close()
        self.writer = None
        if self.compress:
            subprocess.run(['zstd', '-3', '-T0', '-q', '--rm', str(raw_path)], check=True)
            final_path = raw_path.with_suffix('.simg.zst')
        else:
            final_path = raw_path
        self.pieces.append({
            'file': final_path,
            'name': final_path.name,
            'raw_name': raw_path.name,
            'start_block': self.piece_start_blk,
            'end_block': end_blk,
            'raw_bytes': raw_bytes,
            'compressed_bytes': final_path.stat().st_size,
            'sha256': sha256_file(final_path),
        })
        print(f'closed {final_path.name}: blocks [{self.piece_start_blk}, {end_blk}), '
              f'raw={raw_bytes >> 20} MiB, final={final_path.stat().st_size >> 20} MiB', flush=True)

    def seek_block(self, target_blk: int) -> None:
        if target_blk < self.cursor:
            raise ValueError(f'backward seek: {target_blk} < {self.cursor}')
        if self.writer is None:
            self._open_piece(target_blk)
        else:
            self.writer.skip_to(target_blk)
            self.cursor = target_blk

    def write_zero_blocks(self, count: int) -> None:
        if count <= 0:
            return
        if self.writer is None:
            self._open_piece(self.cursor)
        self.writer.write_zero_blocks(count)
        self.cursor += count
        self._roll_if_needed()

    def write_blocks(self, buf: bytes | memoryview) -> None:
        if len(buf) % BLOCK != 0:
            raise ValueError(f'unaligned write: {len(buf)}')
        mv = memoryview(buf)
        off = 0
        while off < len(mv):
            if self.writer is None:
                self._open_piece(self.cursor)
            # Feed in bounded slices (<= 16 MiB) so piece rolling stays close to max_piece_bytes
            room = max(BLOCK, self.max_piece_bytes - (self.writer.payload_bytes + len(self.writer.raw)))
            step = min(len(mv) - off, max(BLOCK, ((room + BLOCK - 1) // BLOCK) * BLOCK), 16 * MIB)
            self.writer.write_blocks(mv[off:off + step])
            self.cursor += step // BLOCK
            off += step
            self._roll_if_needed()


def attach_dmg(dmg: Path) -> tuple[str, int]:
    info = plistlib.loads(subprocess.run(['hdiutil', 'imageinfo', '-plist', str(dmg)],
                                         capture_output=True, check=True).stdout)
    total = int(info['Size Information']['Total Bytes'])
    out = subprocess.run(['hdiutil', 'attach', '-nomount', '-readonly', '-noverify', '-noautofsck', str(dmg)],
                         capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r'(/dev/disk\d+)\s', line)
        if m:
            return m.group(1), total
    raise RuntimeError(f'could not attach {dmg}')


def build_manifest_piece(path: Path, total_blks: int, data_gib: int, header_bytes: bytes) -> int:
    data_blks = data_gib * (1 << 30) // BLOCK
    data_store_first = total_blks - LOG_RESERVE_BLOCKS - data_blks
    tail_first = total_blks - LOG_TAIL_BLOCKS
    if data_store_first <= 4000000 or data_store_first + DATA_CLEAR_HEAD_BLOCKS >= tail_first:
        raise AssertionError(f'unexpected data_store_first={data_store_first}')

    w = SingleSparseWriter(path, total_blks)
    w.write_blocks(header_bytes)
    w.write_zero_blocks((MIB // BLOCK) - 1)  # finish [0, 1 MiB) padding
    w.skip_to(data_store_first)
    w.write_zero_blocks(DATA_CLEAR_HEAD_BLOCKS)
    w.skip_to(tail_first)
    w.write_zero_blocks(LOG_TAIL_BLOCKS)
    return w.close()


def verify_sparse_file(path: Path, expected_total_blks: int) -> tuple[int, list[tuple[int, int, int]]]:
    """Parse sparse file headers/chunks without loading payload into RAM; return (total_blks, chunk_list)."""
    chunks = []
    with path.open('rb') as f:
        hdr = f.read(28)
        magic, maj, minv, fh, ch, blk, tot, cnt, crc = struct.unpack('<IHHHHIIII', hdr)
        if magic != SPARSE_MAGIC or maj != 1 or fh != 28 or ch != 12 or blk != BLOCK or tot != expected_total_blks:
            raise AssertionError(f'{path}: bad sparse header {magic:#x} blk={blk} tot={tot}')
        seen_blks = 0
        for _ in range(cnt):
            ct, _, cblks, csz = struct.unpack('<HHII', f.read(12))
            if ct == RAW:
                if csz != 12 + cblks * BLOCK:
                    raise AssertionError(f'{path}: bad RAW chunk bytes {csz}')
                f.seek(cblks * BLOCK, 1)
            elif ct == FILL:
                if csz != 16:
                    raise AssertionError(f'{path}: bad FILL chunk bytes {csz}')
                f.seek(4, 1)
            elif ct == DONT_CARE:
                if csz != 12:
                    raise AssertionError(f'{path}: bad DONT_CARE chunk bytes {csz}')
            else:
                raise AssertionError(f'{path}: unknown chunk type {ct:#x}')
            chunks.append((ct, seen_blks, seen_blks + cblks))
            seen_blks += cblks
        if seen_blks != expected_total_blks or f.read(1) != b'':
            raise AssertionError(f'{path}: block sum {seen_blks} != {expected_total_blks}')
    return seen_blks, chunks


def run_self_test() -> None:
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        total_blks = 58739643
        writer = ChunkedSparseWriter(root / 'pieces', total_blks, max_piece_bytes=64 * 1024, compress=False)
        writer.seek_block(256)
        # Write 40 blocks (~160 KiB mixed raw + zeros) to force >= 2 pieces
        buf = bytearray()
        for i in range(40):
            if i % 5 == 0:
                buf.extend(ZERO_BLOCK)
            else:
                buf.extend(bytes([i & 0xFF]) * BLOCK)
        writer.write_blocks(bytes(buf[:30 * BLOCK]))
        writer.write_zero_blocks(5)
        writer.write_blocks(bytes(buf[35 * BLOCK:]))
        writer.finish_piece()

        assert len(writer.pieces) >= 2, f'expected split pieces, got {len(writer.pieces)}'
        covered = []
        for p in writer.pieces:
            tot, ch = verify_sparse_file(p['file'], total_blks)
            assert tot == total_blks
            non_dc = [(s, e) for ct, s, e in ch if ct != DONT_CARE]
            assert non_dc[0][0] == p['start_block'] and non_dc[-1][1] == p['end_block']
            covered.append((p['start_block'], p['end_block']))
        assert covered[0][0] == 256 and covered[-1][1] == 256 + 40
        for i in range(len(covered) - 1):
            assert covered[i][1] == covered[i + 1][0]

        dummy_entries = [
            ('OS', MIB, 100 * BLOCK, 512, 1, b'\x11' * 32),
            ('SystemOS', 2 * MIB, 50 * BLOCK, 512, 1, b'\x22' * 32),
            ('OS.vroot', 3 * MIB, 2 * BLOCK, 4096, 3, b'\x33' * 32),
            ('SystemOS.vroot', 4 * MIB, 1 * BLOCK, 4096, 3, b'\x44' * 32),
        ]
        hdr = make_shngroot_v2_header(dummy_entries, 5 * MIB)
        assert hdr[:8] == b'SHNGROOT'
        assert struct.unpack_from('<IIQ', hdr, 8) == (2, 4, 5 * MIB)
        assert hdr[4064:4096] == hashlib.sha256(hdr[:4064]).digest()

        mpath = root / 'piece-manifest.simg'
        build_manifest_piece(mpath, total_blks, 180, hdr)
        tot, ch = verify_sparse_file(mpath, total_blks)
        assert tot == total_blks
        print(f'self-test PASS: {len(writer.pieces)} data pieces + manifest verified across {total_blks} blocks')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path)
    parser.add_argument('--device', type=Path)
    parser.add_argument('--out', type=Path)
    parser.add_argument('--max-piece-mib', type=int, default=1200)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()

    if args.self_test:
        run_self_test()
        return
    if not (args.unixnu and args.device and args.out):
        parser.error('--unixnu, --device, and --out are required unless --self-test is set')

    unixnu_dir = args.unixnu.resolve()
    device_dir = args.device.resolve()
    out_dir = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    sys.path.insert(0, str(unixnu_dir / 'scripts'))
    from unixnu.ipsw import Ipsw

    board = tomllib.loads((device_dir / 'board.toml').read_text(encoding='utf-8'))
    os_name = board['board']['os_profile']
    profile = tomllib.loads((unixnu_dir / 'profiles/os' / os_name / 'profile.toml').read_text(encoding='utf-8'))

    userdata_spec = board['userdata']
    first_lba = int(userdata_spec['first_lba'])
    last_lba = int(userdata_spec['last_lba'])
    lba_bytes = int(userdata_spec.get('lba_bytes', BLOCK))
    if lba_bytes != BLOCK:
        raise SystemExit(f'expected lba_bytes=4096, got {lba_bytes}')
    total_blks = last_lba - first_lba + 1
    partition_bytes = total_blks * BLOCK

    data_gib = int(board.get('payload', {}).get('runtime', {}).get('data_gib', 180))
    policy_dir = device_dir / 'scripts/policies' / os_name
    os_pin = parse_vroot_header(policy_dir / 'OS/manifest.header.bin')
    sys_pin = parse_vroot_header(policy_dir / 'SystemOS/manifest.header.bin')
    pins = {'OS': (profile['ipsw'].get('windows_components', {}).get('OS', 'OS') if isinstance(profile.get('ipsw'), dict) else 'OS', os_pin),
            'SystemOS': ('Cryptex1,SystemOS', sys_pin)}
    for w in profile.get('userdata', {}).get('windows', []):
        if w['name'] in pins:
            pins[w['name']] = (w['component'], pins[w['name']][1])

    merged_board = {
        'ipsw': profile['ipsw'],
        'userdata': profile.get('userdata', {'windows': [
            {'name': 'OS', 'component': pins['OS'][0]},
            {'name': 'SystemOS', 'component': pins['SystemOS'][0]},
        ]}),
        'root': profile.get('root', {}),
    }
    ctx = SimpleNamespace(board=merged_board, out_root=out_dir / 'ipsw-cache')
    ipsw = Ipsw(ctx, spec=profile['ipsw']['url'])

    pieces_dir = out_dir / 'pieces'
    vroot_dir = out_dir / 'vroot'
    vroot_dir.mkdir(parents=True, exist_ok=True)
    writer = ChunkedSparseWriter(pieces_dir, total_blks, args.max_piece_mib * MIB, compress=True)

    manifest_entries: list[tuple[str, int, int, int, int, bytes]] = []
    window_reports = []
    object_reports = []
    vroot_files: list[tuple[str, Path, int, bytes]] = []

    cursor_bytes = MIB  # reserve [0, 1 MiB) for SHNGROOT v2 header written last in piece-manifest.simg
    for win_name in ('OS', 'SystemOS'):
        component, pin = pins[win_name]
        dmg = ipsw.disk_image(component)
        aea_path = ipsw.cache / (dmg.name + '.aea')
        if aea_path.is_file():
            aea_path.unlink()

        dev, size = attach_dmg(dmg)
        try:
            if size != pin['image_bytes'] or size % BLOCK != 0:
                raise SystemExit(f'{win_name}: dmg size {size} != signed header {pin["image_bytes"]}')
            offset_bytes = cursor_bytes
            writer.seek_block(offset_bytes // BLOCK)

            whole_sha = hashlib.sha256()
            table_sha = hashlib.sha256()
            vroot_path = vroot_dir / f'{win_name}.vroot'
            raw_dev = dev.replace('/dev/disk', '/dev/rdisk')
            done = 0
            with open(raw_dev, 'rb', buffering=0) as rfd, vroot_path.open('wb') as vfd:
                while done < size:
                    want = min(CHUNK, size - done)
                    buf = rfd.read(want)
                    if len(buf) != want:
                        raise SystemExit(f'{win_name}: short read at {done} (got {len(buf)}/{want})')
                    whole_sha.update(buf)
                    mv = memoryview(buf)
                    vbuf = bytearray(len(mv) // BLOCK * 32)
                    for i in range(len(mv) // BLOCK):
                        d = hashlib.sha256(mv[i * BLOCK:(i + 1) * BLOCK]).digest()
                        vbuf[i * 32:(i + 1) * 32] = d
                    table_sha.update(vbuf)
                    vfd.write(vbuf)
                    writer.write_blocks(mv)
                    done += want
            if done != size:
                raise SystemExit(f'{win_name}: done {done} != {size}')
            aligned_bytes = (size + MIB - 1) // MIB * MIB
            if aligned_bytes > size:
                writer.write_zero_blocks((aligned_bytes - size) // BLOCK)
            cursor_bytes += aligned_bytes

            got_img_sha = whole_sha.hexdigest()
            got_tbl_sha = table_sha.hexdigest()
            if got_img_sha != pin['image_sha256']:
                raise SystemExit(f'{win_name}: image sha256 {got_img_sha} != {pin["image_sha256"]}')
            if got_tbl_sha != pin['table_sha256']:
                raise SystemExit(f'{win_name}: table sha256 {got_tbl_sha} != {pin["table_sha256"]}')
            print(f'{win_name}: {size} bytes @ {offset_bytes:#x} img_sha & tbl_sha VERIFIED', flush=True)

            manifest_entries.append((win_name, offset_bytes, size, 512, 1, whole_sha.digest()))
            window_reports.append({'name': win_name, 'offset': offset_bytes, 'size': size, 'sha256': got_img_sha})
            vroot_files.append((f'{win_name}.vroot', vroot_path, vroot_path.stat().st_size, table_sha.digest()))
        finally:
            subprocess.run(['hdiutil', 'detach', dev], capture_output=True)
            if dmg.is_file():
                dmg.unlink()

    # Write <window>.vroot hash table data objects (flags=3, block_size=4096) after windows
    for obj_name, vpath, vsize, obj_digest in vroot_files:
        offset_bytes = cursor_bytes
        writer.seek_block(offset_bytes // BLOCK)
        with vpath.open('rb') as f:
            while buf := f.read(CHUNK):
                rem = len(buf) % BLOCK
                if rem:
                    buf += bytes(BLOCK - rem)
                writer.write_blocks(buf)
        aligned_bytes = (vsize + MIB - 1) // MIB * MIB
        written_blks = (vsize + BLOCK - 1) // BLOCK
        pad_blks = (aligned_bytes // BLOCK) - written_blks
        if pad_blks > 0:
            writer.write_zero_blocks(pad_blks)
        cursor_bytes += aligned_bytes
        manifest_entries.append((obj_name, offset_bytes, vsize, 4096, 3, obj_digest))
        object_reports.append({'name': obj_name, 'offset': offset_bytes, 'size': vsize, 'sha256': obj_digest.hex()})
        vpath.unlink()
        print(f'object {obj_name}: {vsize} bytes @ {offset_bytes:#x}', flush=True)

    writer.finish_piece()

    image_bytes = cursor_bytes
    if image_bytes > partition_bytes:
        raise SystemExit(f'image_bytes {image_bytes} > partition_bytes {partition_bytes}')

    manifest_dir = out_dir / 'manifest'
    manifest_dir.mkdir(parents=True, exist_ok=True)
    header_bytes = make_shngroot_v2_header(manifest_entries, image_bytes)
    manifest_piece = manifest_dir / 'piece-manifest.simg'
    manifest_raw_bytes = build_manifest_piece(manifest_piece, total_blks, data_gib, header_bytes)

    # Distribute data pieces round-robin into bucket-1..bucket-4
    for b in range(1, 5):
        (out_dir / f'bucket-{b}').mkdir(parents=True, exist_ok=True)
    bucket_map = {}
    for idx, p in enumerate(writer.pieces):
        bnum = (idx % 4) + 1
        dst = out_dir / f'bucket-{bnum}' / p['name']
        shutil.move(str(p['file']), str(dst))
        p['file'] = dst
        p['bucket'] = f'userdata-ios27-bucket-{bnum}'
        bucket_map[p['name']] = p['bucket']

    sums_lines = [f'{sha256_file(manifest_piece)}  piece-manifest.simg']
    for p in writer.pieces:
        sums_lines.append(f'{p["sha256"]}  {p["name"]}')
    (manifest_dir / 'SHA256SUMS.txt').write_text('\n'.join(sums_lines) + '\n', encoding='utf-8')

    report = {
        'board': board['board']['name'],
        'os_profile': os_name,
        'first_lba': first_lba,
        'last_lba': last_lba,
        'total_blocks': total_blks,
        'userdata_bytes': partition_bytes,
        'image_bytes': image_bytes,
        'manifest_sha256': hashlib.sha256(header_bytes).hexdigest(),
        'data_gib': data_gib,
        'windows': window_reports,
        'objects': object_reports,
        'pieces': [{k: v for k, v in p.items() if k != 'file'} for p in writer.pieces],
        'manifest_piece': {
            'name': 'piece-manifest.simg',
            'bytes': manifest_raw_bytes,
            'sha256': sha256_file(manifest_piece),
        },
        'flash_order': [p['raw_name'] for p in writer.pieces] + ['piece-manifest.simg'],
    }
    (manifest_dir / 'userdata-root.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'DONE: {len(writer.pieces)} zst data pieces + piece-manifest.simg ({manifest_raw_bytes} B)')


if __name__ == '__main__':
    main()
