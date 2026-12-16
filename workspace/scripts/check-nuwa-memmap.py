#!/usr/bin/env python3
"""Cross-check nuwaPkg's MemoryMapLib.c against na nuwa device tree's /reserved-memory.

This is the nuwa analogue of UniXNU-sheng's scripts/check-sheng.py: that one compares the
compiled sheng device tree with the UEFI memory map, so a stale or copied map is caught
before anything is flashed. Server-side it needs `fdtget`; this version parses the DTB
directly so it also runs on Windows.

Checks
  1. every no-map / reserved region of the DTB appears in the UEFI map with `Reserv`
  2. map rows are 4 KiB aligned and non-overlapping
  3. prints the values board.toml needs (FD window, stack, display carveout) so they can be
     copied without guessing

  python scripts/check-nuwa-memmap.py \
      --dtb refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb \
      --memmap refs/nuwaPkg/MemoryMapLib.c
"""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fdt  # noqa: E402

ROW = re.compile(
    r'\{\s*"([^"]+)"\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*([^}]+)\}')


def load_map(path):
    """Parse EFI_MEMORY_REGION_DESCRIPTOR rows.

    The remaining fields after size are: HobOption, ResourceType, ResourceAttribute,
    MemoryType, ArmAttribute -- 'Reserv' belongs to MemoryType, so keep them all.
    """
    rows = []
    for match in ROW.finditer(Path(path).read_text(encoding='utf-8', errors='replace')):
        fields = [f.strip() for f in match.group(4).split(',')]
        rows.append({
            'name': match.group(1),
            'base': int(match.group(2), 16),
            'size': int(match.group(3), 16),
            'fields': fields,
            'memory_type': fields[3] if len(fields) > 3 else '',
        })
    return rows


def dtb_reservations(path):
    nodes = fdt.parse(Path(path).read_bytes())
    found = []
    for node_path, props in nodes:
        if not node_path.startswith('/reserved-memory/'):
            continue
        if 'reg' not in props:
            continue
        for base, size in fdt.reg_pairs(props['reg']):
            if size == 0:
                continue
            found.append((node_path.rsplit('/', 1)[-1], base, size))
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dtb', type=Path, required=True)
    parser.add_argument('--memmap', type=Path, required=True)
    args = parser.parse_args(argv)

    rows = load_map(args.memmap)
    reservations = dtb_reservations(args.dtb)
    errors = []

    if not rows:
        errors.append('MemoryMapLib: no descriptor rows parsed (format changed?)')
    if not reservations:
        errors.append('DTB: no /reserved-memory reg entries found')

    reserved_rows = [(r['name'], r['base'], r['size']) for r in rows
                     if 'Reserv' in r['memory_type']]

    # 1. every DTB reservation must be covered by a Reserv row
    for name, base, size in reservations:
        covered = any(b <= base and base + size <= b + s for _, b, s in reserved_rows)
        if not covered:
            errors.append(f'DTB reservation not in the UEFI map: {name} @ {base:#x}+{size:#x}')

    # 2. alignment and overlap on every row
    for index, row in enumerate(rows):
        if not row['size'] or row['base'] % 4096 or row['size'] % 4096:
            errors.append(f"unaligned or empty region: {row['name']}")
        for other in rows[index + 1:]:
            if max(row['base'], other['base']) < min(row['base'] + row['size'],
                                                    other['base'] + other['size']):
                errors.append(f"overlap: {row['name']} <-> {other['name']}")

    interesting = {
        'UEFI FD': None, 'UEFI Stack': None, 'Display Reserved': None,
        'Display Demura': None, 'Kernel': None, 'DXE Heap': None,
    }
    for row in rows:
        if row['name'] in interesting and interesting[row['name']] is None:
            interesting[row['name']] = row

    print(f'UEFI map rows        : {len(rows)}')
    print(f'DTB reservations     : {len(reservations)}')
    print()
    print('board.toml 需要的值（来自 nuwaPkg 自己的 MemoryMapLib.c）：')
    for name, row in interesting.items():
        if row:
            print(f'  {name:<18} {row["base"]:#010x}  size {row["size"]:#09x}'
                  f'  -> 0x{row["base"]:x} + 0x{row["size"]:x}')
        else:
            print(f'  {name:<18} (not present)')
    print()

    if errors:
        print(f'FAIL: {len(errors)} problem(s)')
        for item in errors:
            print('  -', item)
        return 1
    print('OK: memory map and device tree agree')
    return 0


if __name__ == '__main__':
    sys.exit(main())
