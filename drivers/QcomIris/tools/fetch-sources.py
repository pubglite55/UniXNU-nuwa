#!/usr/bin/env python3
"""Fetch the pinned Linux files of tools/source-lock.json into deps/linux and verify their SHA-256 digests.

Files already present with the pinned digest are kept. Usage: fetch-sources.py [--offline]
"""
import hashlib
import json
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

root = Path(__file__).resolve().parents[1]
lock = json.loads((root / 'tools/source-lock.json').read_text())['linux']
deps = root / 'deps/linux'
offline = '--offline' in sys.argv[1:]

def candidate_urls(path):
    ref, commit = lock['ref'], lock['commit']
    return [
        f"{lock['url']}/plain/{path}?h={ref}",
        f"https://raw.githubusercontent.com/gregkh/linux/{commit}/{path}",
        f"https://raw.githubusercontent.com/gregkh/linux/{ref}/{path}",
    ]

def fetch(url):
    last = None
    for attempt in range(3):
        try:
            request = urllib.request.Request(url, headers={'User-Agent': 'unixnu-fetch/1'})
            with urllib.request.urlopen(request, timeout=60) as response:
                return response.read()
        except urllib.error.HTTPError as exc:
            last = exc
            if exc.code < 500:
                break
        except Exception as exc:
            last = exc
        time.sleep(1 + attempt)
    raise last

for path, digest in lock['files'].items():
    target = deps / path
    if target.exists() and hashlib.sha256(target.read_bytes()).hexdigest() == digest:
        continue
    if offline:
        raise SystemExit(f'missing or changed: {target}')
    errors = []
    data = None
    for url in candidate_urls(path):
        try:
            candidate = fetch(url)
        except Exception as exc:
            errors.append(f'{url}: {exc}')
            continue
        actual = hashlib.sha256(candidate).hexdigest()
        if actual != digest:
            errors.append(f'{url}: sha256 {actual}, pinned {digest}')
            continue
        data = candidate
        break
    if data is None:
        raise SystemExit(f'{path}: all mirrors failed:\n' + '\n'.join(errors))
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    print(f'fetched {path}')
print(f"Linux {lock['ref']} ({lock['commit'][:12]}): {len(lock['files'])} files verified in {deps}")
