#!/usr/bin/env python3
"""Minimal flattened-device-tree dumper (no dtc needed on Windows).

  python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb splash memory chosen
  python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb --list
  python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb "panel@0"

The parser itself lives in scripts/fdt.py so the checks can share it.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fdt  # noqa: E402


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    nodes = fdt.parse(Path(argv[1]).read_bytes())
    if '--list' in argv:
        for path, _ in nodes:
            print(path)
        return 0
    needles = [a for a in argv[2:] if not a.startswith('-')]
    for path, props in nodes:
        if needles and not any(n.lower() in path.lower() for n in needles):
            continue
        print(path)
        for key in sorted(props):
            value = fdt.decode(props[key])
            if len(value) > 200:
                value = value[:200] + '...'
            print('    %-34s %s' % (key, value))
        print()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
