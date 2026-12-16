#!/usr/bin/env python3
"""Read-only independent validation of a completed 0004 USB PM + audio I2C candidate."""
import argparse
import re
import hashlib
import json
from pathlib import Path
import subprocess
import tomllib

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--run-id', required=True)
parser.add_argument('--revision', required=True)
cli = parser.parse_args()
if not cli.run_id.isdigit() or not re.fullmatch('[0-9a-f]{40}', cli.revision):
    parser.error('Require numeric CI run ID and full 40-character revision')
RUN, SHA = cli.run_id, cli.revision
BASE = ROOT/f'downloads/ios-18.6.2-22G100-{SHA[:7]}/ci-{RUN}'
PAIR = BASE/'usb-audio-smmu-flash'
SEVEN = Path(r'C:\Program Files\7-Zip\7z.exe')

def require(ok, msg):
    if not ok:
        raise RuntimeError(msg)

def member(name):
    p = subprocess.run([str(SEVEN), 'x', '-so', str(PAIR/'payload.img'), name], capture_output=True)
    require(p.returncode == 0 and p.stdout, f'Cannot extract {name}')
    return p.stdout

complete = json.loads((BASE/'preparation-complete.json').read_text())
report = json.loads((PAIR/'_verification.json').read_text())
require(complete['source_revision'] == report['source_revision'] == SHA, 'Wrong revision')
require(complete['ci_run_id'] == report['ci_run_id'] == RUN, 'Wrong CI run')
require(complete['automatic_flash'] is False and complete['hardware_verified'] is False, 'Unexpected execution flags')
require(report['verified_offline'] and report['args_bytes'] == 995, 'Offline report mismatch')
args = report['args'].split()
for arg in ['usb=2', 'log-sys=1', 'log-audio=1', 'charge-auth=0', 'cpufreq-frame-ms=0']:
    require(arg in args, 'Missing '+arg)
require('aks-sls=3' not in args, 'Lock-state override unexpectedly present')
kernel = member(r'EFI\UniXNU\Payloads\kernel.macho')
markers = {
    'usb_pm_log': b'[usb pm]',
    'usb_pm_symbol': b'_native_usb_pm',
    'audio_i2c_log': b'[audio-i2c]',
    'audio_i2c_symbol': b'_native_audio_i2c',
    'audio_smmu_log': b'[audio-smmu]',
    'audio_smmu_symbol': b'_native_audio_smmu',
    'audio_stats_symbol': b'_native_audio_stats',
    'usb_stats_symbol': b'_native_usb_stats',
    'usb_failure_step': b'qcom-dwc3: SMMU context readback step=%u',
    'usb_shared_refusal': b'own context shared, refusing',
}
found = {name: marker in kernel for name, marker in markers.items()}
require(all(found.values()), 'Missing linked diagnostic marker(s): '+repr(found))
embedded = tomllib.loads(member(r'EFI\UniXNU\unixnu.toml').decode())
xnu_entries = [e for e in embedded['entry'] if e.get('type') == 'xnu']
require(xnu_entries and all(e.get('args') == report['args'] for e in xnu_entries), 'TOML XNU args differ or entry missing')
outputs = {}
for key in ['boot_a', 'boot_b']:
    entry = report['outputs'][key]
    image = PAIR/entry['file']
    with image.open('rb') as f:
        digest = hashlib.file_digest(f, 'sha256').hexdigest()
    require(digest == entry['sha256'] and image.stat().st_size == entry['bytes'], key+' size/hash mismatch')
    outputs[key] = {'bytes': entry['bytes'], 'sha256': digest}
result = {'passed': True, 'source_revision': SHA, 'ci_run_id': RUN, 'markers': found,
          'args_bytes': 995, 'outputs': outputs, 'hardware_verified': False}
(BASE/'_independent-diagnostics-verification.json').write_text(json.dumps(result, indent=2)+'\n')
print(json.dumps(result, indent=2))
