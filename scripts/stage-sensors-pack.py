#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Stage the nuwa SSCPACK1 sensor registry pack for the Data addon, under the path package/NuwaSensorsFastRpc.cpp reads
at boot (/private/var/ngpu/firmware/sensors/pack.bin). The pack is the pinned firmware/sensors/pack.bin copy described
by firmware/sensors/manifest.json (SSCPACK1 built from the nuwa OS3.0.312.0.WMBCNXM super.img odm/etc/sensors/config
and vendor/etc/sensors); this script only checks it against its size and SHA-256 and copies it. OUTPUT gets <prefix>/
and report.json (firmware_prefix/directory firmware/sensors, file pack.bin)."""
import argparse
import hashlib
import json
import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('output', type=Path)
p.add_argument('--source', type=Path, default=None, help='pack to stage (default firmware/sensors/pack.bin)')
a = p.parse_args()
manifest = json.loads((root / 'firmware/sensors/manifest.json').read_text(encoding='utf-8'))
# The kernel glue's path fixes the addon prefix and file name; keep the two in step.
glue = (root / 'package/NuwaSensorsFastRpc.cpp').read_text(encoding='utf-8')
match = re.search(r'^const char kPackAddon\[\] = "/private/var/ngpu/([^"]+)";$', glue, re.M)
if not match:
    raise SystemExit('package/NuwaSensorsFastRpc.cpp: kPackAddon path not found')
path = match.group(1)
prefix, name = path.rsplit('/', 1)
if prefix != 'firmware/sensors' or name not in manifest.get('files', {}):
    raise SystemExit(f'kPackAddon {path} does not match firmware/sensors/manifest.json')
expected = manifest['files'][name]
source = a.source if a.source is not None else root / 'firmware/sensors' / name
if not source.is_file():
    raise SystemExit(f'{source} is missing: the pinned sensor pack must exist before packaging')
data = source.read_bytes()
if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
    raise SystemExit(f'{source}: size or SHA-256 differs from firmware/sensors/manifest.json')
out = a.output.resolve()
(out / 'report.json').unlink(missing_ok=True)
destination = out / prefix
destination.mkdir(parents=True, exist_ok=True)
(destination / name).write_bytes(data)
(out / 'report.json').write_text(json.dumps(dict(
    staged=True, firmware_prefix=prefix, directory=prefix, file=name, bytes=len(data), sha256=expected['sha256'],
    source_manifest='firmware/sensors/manifest.json', rom=manifest.get('rom'), hardware_verified=False), indent=2) + '\n',
    encoding='utf-8')
print('Staged sensor pack: ' + str(destination / name))
