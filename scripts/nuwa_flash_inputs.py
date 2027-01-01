# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Read a single extracted GitHub Actions package run for nuwa D64AP (4 KiB).

The Actions artifacts retain variable-depth path prefixes. Only the artifact
names and unique member basenames are stable. Never execute a downloaded file,
trust a runner's absolute path, or pick the first of several matching files.
"""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tomllib


REPO = Path(__file__).resolve().parents[1]
PROFILE = 'ios-18.6.2-22G100'
PINS = {
    'package:main': '6a8a3639b16b2bae452034e3701b03d8d9a4b111',
    'soc:sm8550': '69cbd21c3b1172c7f5263ac5720302331170791c',
    'refer:xnu': '43a90889846e00bfb5cf1d255cdc0a701a1e05a4',
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha256_file(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read_json(path):
    require(path.is_file() and path.stat().st_size < 8 * 1024**2, f'Invalid JSON input: {path}')
    return json.loads(path.read_bytes())


def artifact(base, name):
    folder = base / f'{name}-{PROFILE}'
    require(folder.is_dir() and folder.resolve() == folder, f'Missing or redirected artifact: {folder}')
    return folder


def member(folder, name):
    hits = list(folder.rglob(name))
    require(len(hits) == 1, f'Expected exactly one {name} under {folder}, found {len(hits)}')
    path = hits[0]
    require(path.is_file() and not path.is_symlink() and path.resolve() == path,
            f'Not an ordinary artifact file: {path}')
    return path


def source(revision, name):
    return subprocess.check_output(['git', '-C', str(REPO), 'show', f'{revision}:{name}']).decode('utf-8')


def check_run(run, revision, run_id):
    require(re.fullmatch('[0-9a-f]{40}', revision) and re.fullmatch('[1-9][0-9]*', run_id),
            'Use the full commit and numeric Actions run ID (not the run number)')
    require(run['workflowName'] == 'package' and run['event'] == 'workflow_dispatch'
            and run['status'] == 'completed' and run['conclusion'] == 'success',
            'Expected a successful manual package run')
    require(run['headBranch'] == 'a-track-ios18' and run['headSha'] == revision
            and str(run['databaseId']) == run_id, 'Run ID, branch or commit does not match')


def check_prelink(text):
    results = re.findall(r'unresolved closure references:\s*(\d+);\s*stubbed functions:\s*(\d+)\b', text)
    require(results == [('0', '0')], 'Missing, ambiguous or non-zero prelink counts')


def installation(base):
    folder = artifact(base, 'installation-seed')
    recorded = read_json(member(folder, 'inputs.json'))
    digest = sha256_file(member(folder, 'data.dbr'))
    require(isinstance(recorded['data_volume_uuid'], str) and recorded['data_volume_uuid'].strip()
            and digest == recorded['inputs']['data_ramdisk']['sha256'],
            'Data seed does not match its inputs.json')
    return recorded, digest


def root_files(base):
    images = artifact(base, 'images')
    report = member(images, 'unixnu-root-v2.json')
    a, b = artifact(base, 'unixnu-pieces-a'), artifact(base, 'unixnu-pieces-b')
    pieces = {}
    for num in range(1, 33):
        name = f'piece-{num:02d}.simg'
        pieces[name] = member(a if num <= 16 else b, name)
    require(sum(1 for folder in (a, b) for _ in folder.rglob('*.simg')) == 32,
            'Unexpected extra sparse files; use a clean download directory')
    return report, member(a, 'pieces.json'), pieces


def resolve_actions(base, revision, run_id, mode, previous, baseband):
    base = base.resolve(strict=True)
    require(mode in ('new', 'update'), 'Choose new or update')
    require((mode == 'update') == (previous is not None),
            'Only update requires --previous (the original installation download directory)')
    check_run(read_json(base / 'run.json'), revision, run_id)
    head = subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip()
    require(head == revision, 'Check out the exact Actions source commit before packaging')
    images, logs = artifact(base, 'images'), artifact(base, 'logs')
    man = read_json(member(images, 'package.manifest.json'))
    require((man['device'], man['os_profile'], man['configuration']) ==
            ('nuwa', PROFILE, 'nuwa_ios18_defconfig'), 'Not a nuwa iOS 18 D64AP package')
    for key, expected in {**PINS, 'package:device': revision}.items():
        require(man['revisions'][key] == expected, f'Revision mismatch: {key}')
    board = tomllib.loads(source(revision, 'board.toml'))
    require(board['arch']['page_size'] == 4096 and board['board']['name'] == 'nuwa'
            and board['board']['os_profile'] == PROFILE, 'Wrong board or CPU page configuration')
    series = source(revision, 'patches/xnu-11417/series').splitlines()
    expected = [line.strip().split('/')[-1] for line in series if line.strip() and not line.lstrip().startswith('#')]
    require(expected and [p.split('/')[-1] for p in man['patches']] == expected, 'Wrong XNU patch order')
    args = board['payload']['kernel_args']
    if baseband:
        require(args.count('sensors=1011') == 1 and 'baseband=1' not in args, 'Unexpected baseband anchor')
        args.insert(args.index('sensors=1011') + 1, 'baseband=1')
    command_line = ' '.join(args)
    require(man['kernel_command_line'] == command_line
            and len(command_line.encode()) == man['kernel_command_line_bytes'] < 1000,
            'Boot arguments differ from the commit and --baseband selection (usb_debug must be off)')
    check_prelink(member(logs, 'prelink.log').read_text(encoding='utf-8'))
    for name in ('archive-17-build-nuwa-usb-debug.log', 'archive-19-build-nuwa-legacy-display-27.log'):
        require(member(logs, name).stat().st_size > 0, f'Empty archive log: {name}')
    seed, digest = installation(base)
    require(seed['data_volume_uuid'] == man['runtime']['data_volume_uuid'] and
            all(seed['inputs'][k]['sha256'] == man['runtime']['inputs'][k]
                for k in ('data_ramdisk', 'gpu_addon', 'trust_cache')), 'Runtime input mismatch')
    if previous is not None:
        previous = previous.resolve(strict=True)
        require(not previous.samefile(base), 'An update needs an independent installation backup')
        old, old_digest = installation(previous)
        require(old_digest == digest and old['data_volume_uuid'] == seed['data_volume_uuid'],
                'Existing installation Data identity mismatch; do not initialize a new seed')
    # An update can omit *all* root artifacts. Never mix halves from two runs.
    has_root = (any(base.glob('unixnu-pieces-*')) or any(images.rglob('unixnu-root-v2.json'))
                or any(images.rglob('userdata-root.json')))
    report, index, pieces = root_files(base if has_root or mode == 'new' else previous)
    boot = member(images, 'boot.img')
    for path in (boot, member(images, 'kernel.macho')):
        item = man['outputs'][path.name]
        require(path.stat().st_size == item['bytes'] and sha256_file(path) == item['sha256'],
                f'Manifest mismatch: {path.name}')
    cust = member(images, 'cust.img')
    layout = read_json(member(images, 'cust.json'))
    require(layout['image'] == 'cust.img' and layout['bytes'] == cust.stat().st_size
            and layout['sector_bytes'] == 4096 and layout['sha256'] == sha256_file(cust),
            'cust.img does not match cust.json')
    return board, boot, cust, report, index, pieces, man, layout['sha256']
