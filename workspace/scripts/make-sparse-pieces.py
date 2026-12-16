#!/usr/bin/env python3
"""Split a raw partition image into Android sparse files small enough for a 32/64-bit host.

Why: fastboot loads the whole file into memory before sending. This machine has ~6 GB of free
commit, so the 7.8 GiB userdata image cannot be flashed in one shot (32-bit fastboot dies with
std::bad_alloc, 64-bit with "Failed reading from userdata"). A sparse file is read chunk by chunk
and forwarded to the bootloader with absolute block offsets, so feeding several small sparse
files -- each carrying only its own slice as a RAW chunk and DONT_CARE for the rest -- writes the
whole partition in sequential passes.

Layout per piece: DONT_CARE(before) | RAW(slice) | DONT_CARE(after), total_blks == partition blocks.

Usage:
  python3 scripts/make-sparse-pieces.py --image .tmp/userdata-root.img --partition-bytes 240597577728 \
      --out-dir .tmp/sparse --pieces 4
"""
import argparse
import json
import os
import struct

SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_DONT_CARE = 0xCAC3


def write_piece(path, raw_path, start_block, block_count, total_blocks, block_size):
    before = start_block
    after = total_blocks - start_block - block_count
    chunks = []
    if before:
        chunks.append((CHUNK_DONT_CARE, before, 0))
    chunks.append((CHUNK_RAW, block_count, block_count * block_size))
    if after:
        chunks.append((CHUNK_DONT_CARE, after, 0))

    with open(path, "wb") as out, open(raw_path, "rb") as raw:
        header = struct.pack("<IHHHHIIII", SPARSE_MAGIC, 1, 0, 28, 12, block_size,
                             total_blocks, len(chunks), 0)
        out.write(header)
        raw.seek(start_block * block_size)
        remaining = block_count * block_size
        for kind, chunk_blocks, data_bytes in chunks:
            out.write(struct.pack("<HHII", kind, 0, chunk_blocks, 12 + data_bytes))
            if kind == CHUNK_RAW:
                while remaining:
                    data = raw.read(min(8 << 20, remaining))
                    if not data:
                        raise SystemExit("short read from image")
                    out.write(data)
                    remaining -= len(data)
    return os.path.getsize(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--image", required=True)
    parser.add_argument("--partition-bytes", type=int, required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--pieces", type=int, default=4)
    parser.add_argument("--block-size", type=int, default=4096)
    args = parser.parse_args()

    image_bytes = os.path.getsize(args.image)
    block_size = args.block_size
    image_blocks = image_bytes // block_size
    total_blocks = args.partition_bytes // block_size
    if image_bytes % block_size:
        raise SystemExit("image is not block aligned")
    os.makedirs(args.out_dir, exist_ok=True)

    per_piece = (image_blocks + args.pieces - 1) // args.pieces
    manifest = {"image": args.image, "image_bytes": image_bytes, "block_size": block_size,
                "partition_blocks": total_blocks, "pieces": []}
    for index in range(args.pieces):
        start = index * per_piece
        count = min(per_piece, image_blocks - start)
        if count <= 0:
            break
        path = os.path.join(args.out_dir, f"piece-{index + 1:02d}.simg")
        size = write_piece(path, args.image, start, count, total_blocks, block_size)
        manifest["pieces"].append({"file": path, "start_block": start, "blocks": count,
                                   "raw_bytes": count * block_size, "sparse_bytes": size})
        print(f"piece {index + 1}: blocks {start}..{start + count - 1} "
              f"({count * block_size / 2**30:.2f} GiB raw) -> {size / 2**20:.1f} MiB sparse")
    with open(os.path.join(args.out_dir, "pieces.json"), "w") as handle:
        json.dump(manifest, handle, indent=2)
        handle.write("\n")
    print(f"{len(manifest['pieces'])} pieces in {args.out_dir}")


if __name__ == "__main__":
    main()
