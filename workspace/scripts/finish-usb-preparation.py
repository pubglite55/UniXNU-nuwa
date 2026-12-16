#!/usr/bin/env python3
"""One-shot CI download and offline packaging; never controls a phone.
Run only after the CI watcher completes. A non-successful or wrong-revision run
is refused. Outputs are new directories; no original image is overwritten.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT / 'work/UniXNU-nuwa'
REMOTE = 'pubglite55/UniXNU-nuwa'
OS = 'ios-18.6.2-22G100'


def run(*cmd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode:
        raise RuntimeError(f'{cmd[0]} failed ({p.returncode}): {p.stderr.decode(errors="replace")[-6000:]}')
    return p.stdout


def require(ok, message):
    if not ok:
        raise ValueError(message)


def one(paths, description):
    paths = list(paths)
    require(len(paths) == 1, f'Expected one {description}, got {len(paths)}')
    return paths[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--run-id', required=True)
    p.add_argument('--revision', required=True)
    a = p.parse_args()
    require(a.run_id.isdigit() and re.fullmatch('[0-9a-f]{40}', a.revision), 'Require CI run ID and full SHA')
    state = json.loads(run('gh', 'run', 'view', a.run_id, '--repo', REMOTE,
                          '--json', 'status,conclusion,headSha,event,url,jobs'))
    require(state['headSha'] == a.revision, 'CI revision mismatch')
    require(state['event'] == 'workflow_dispatch', 'Require explicit workflow_dispatch')
    require(state['status'] == 'completed' and state['conclusion'] == 'success', 'CI has not completed successfully; nothing downloaded')
    job = one((j for j in state['jobs'] if j['name'] == 'package'), 'package job')
    for name in ['test device QcomDwc3 host logic', 'test device SMMU bypass host logic']:
        step = one((s for s in job.get('steps', []) if s['name'] == name), name)
        require(step['conclusion'] == 'success', f'{name} did not pass')
    destination = ROOT / 'downloads' / f'{OS}-{a.revision[:7]}' / f'ci-{a.run_id}'
    require(not destination.exists(), 'Destination already exists; inspect it rather than overwrite')
    destination.mkdir(parents=True)
    (destination/'ci-provenance.json').write_text(json.dumps(state, indent=2)+'\n')
    board_bytes = run('git', '-C', str(REPO), 'show', f'{a.revision}:board.toml')
    board = tomllib.loads(board_bytes.decode())
    args = board['payload']['kernel_args']
    require(len(' '.join(args).encode()) == 995 and 'usb=2' in args and 'log-sys=1' in args and 'log-audio=1' in args,
            'Unexpected diagnostic arguments')
    require('aks-sls=3' not in args, 'Unexpected lock-state override: source default is 0, not equivalent to 3')
    require('charge-auth=0' in args and 'cpufreq-frame-ms=0' in args, 'Baseline power parameters changed')
    board_path = destination/'board-pinned.toml'
    board_path.write_bytes(board_bytes)
    for name in [f'images-{OS}', f'logs-{OS}']:
        print(f'Downloading {name} from CI {a.run_id}', flush=True)
        run('gh', 'run', 'download', a.run_id, '--repo', REMOTE, '--name', name, '--dir', str(destination/name))
    images = destination/f'images-{OS}'
    boot = one(images.rglob('boot.img'), 'boot image')
    payload = one(images.rglob('payload.img'), 'payload image')
    require('nuwa_ios18' in boot.parts and OS in boot.parts and 'nuwa_ios18' in payload.parts,
            'Unexpected artifact profile/path')
    logs = list((destination/f'logs-{OS}').rglob('*.log'))
    zero_stub = []
    for log in logs:
        text = log.read_text(encoding='utf-8', errors='replace')
        refs = re.findall(r'unresolved closure references:\s*(\d+)', text)
        stubs = re.findall(r'stubbed functions:\s*(\d+)', text)
        if refs or stubs:
            require(all(int(n) == 0 for n in refs+stubs), f'Unresolved/stubbed code in {log.name}')
        if refs and stubs:
            zero_stub.append(str(log.relative_to(destination)))
    require(zero_stub, 'No log proves zero unresolved closure references and zero stubbed functions')
    output = destination/'usb-audio-smmu-flash'
    cmd = [sys.executable, '-B', str(ROOT/'scripts/prepare-usb-flash.py'),
           '--boot', str(boot), '--payload', str(payload), '--board', str(board_path),
           '--output', str(output), '--revision', a.revision, '--run-id', a.run_id]
    print('Verifying and preparing independent image pair', flush=True)
    result = run(*cmd)
    report = json.loads((output/'_verification.json').read_text())
    require(report['verified_offline'] and not report['hardware_verified'], 'Unexpected verification state')
    (destination/'preparation-complete.json').write_text(json.dumps({
        'source_revision': a.revision, 'ci_run_id': a.run_id, 'zero_stub_logs': zero_stub,
        'verified_pair': str(output), 'automatic_flash': False, 'hardware_verified': False,
        'outputs': report['outputs']}, indent=2)+'\n')
    print(result.decode(), flush=True)
    print('PREPARED ONLY: no phone commands were executed.')


if __name__ == '__main__':
    main()
