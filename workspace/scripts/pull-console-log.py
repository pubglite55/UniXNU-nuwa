#!/usr/bin/env python3
"""Extract the persistent console log that the kernel flushes to the tail of the OS window.

The nuwa kernel writes a 4 MiB ring (and a 4 KiB header) at the end of the OS window of the
SHNGROOT userdata image:

    +0x100000                          OS window (5,635,081,728 bytes)
    ...     [6, 4 KiB header][4 MiB ring]   <- at 5,635,081,728 - 4 MiB - 4 KiB

Pull it without a serial port:

    # on the device (recovery / TWRP):
    adb shell dd if=/dev/block/by-name/userdata of=/tmp/userdata.bin bs=32M
    adb pull /tmp/userdata.bin

    # on the host:
    python3 scripts/pull-console-log.py userdata.bin

The ring is printed as text after the last wrapped byte; a partial tail reads as garbage and is
reported instead of printed.
"""
import argparse
import struct
import sys

OS_WINDOW_OFFSET = 0x100000
OS_WINDOW_BYTES = 5_635_081_728
RING_BYTES = 4 << 20
HEADER_BYTES = 4096
MAGIC = b"NUWALOG"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image", help="userdata image (raw, or a dd of the partition)")
    parser.add_argument("--raw", action="store_true", help="print the ring bytes as-is instead of text")
    args = parser.parse_args()

    base = OS_WINDOW_OFFSET + OS_WINDOW_BYTES - RING_BYTES - HEADER_BYTES
    with open(args.image, "rb") as handle:
        handle.seek(base)
        header = handle.read(HEADER_BYTES)
        if len(header) < HEADER_BYTES or header[:7] != MAGIC:
            raise SystemExit(f"no console log at 0x{base:x} (header magic {header[:7]!r})")
        version, ring = struct.unpack_from("<II", header, 8)
        total, flushed = struct.unpack_from("<QQ", header, 16)
        handle.seek(base + HEADER_BYTES)
        data = handle.read(ring)

    usable = min(total, ring)
    start = (total - usable) % ring
    ordered = data[start:] + data[:start]
    if args.raw:
        sys.stdout.buffer.write(ordered)
        return
    text = ordered.decode("utf-8", "replace")
    if "\ufffd" in text[:200]:
        print("# warning: the ring looks partially wrapped; the start may be stale\n", file=sys.stderr)
    sys.stdout.write(text)


if __name__ == "__main__":
    main()
