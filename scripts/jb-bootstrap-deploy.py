#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Draft host uploader for the minimal rootless /var/jb bootstrap over unixnu-shd.

Reads `.tmp/jb-bootstrap/FILELIST.tsv` and the matching `jbroot/` tree (produced
by jb-ext, board #51) and deploys directories, regular files, symlinks, modes
and owners to the canonical trust root (default /private/var/jb.app/jb, with
/private/var/jb -> jb.app/jb) using only unixnu-shd built-in commands:

  mkdir -p <dir...>
  put <path> <nbytes>\n<raw bytes>   (then mv temporary -> final)
  symlink [-f] <target> <link>
  chown <uid>:<gid> <path...>
  chmod <octal> <path...>
  rm -rf <path>                      (cleanup best effort)

Transport: the host talks to a unixnu-shd TCP listener on the device loopback
(127.0.0.1:2223 by default; port 2222 is reserved for Dropbear) reachable
through usbmuxd.  Pass --start-forward to launch
`pymobiledevice3 usbmux forward <local-port> <port>` automatically; otherwise a
forward is expected to be running already.

Safety: DRY-RUN is the default.  --apply is required to open a socket or spawn
a forward.  This script never flashes or reboots the device and this draft was
not executed against a device by its author.  Note that running files from
/private/var/jb.app/jb still requires the Phase 2 kernel AMFI/trustcache path.
"""
import argparse
import hashlib
import os
import posixpath
import re
import shutil
import socket
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKSPACE = ROOT.parents[1] if len(ROOT.parents) >= 2 else ROOT
FILELIST_COLUMNS = ['path', 'kind', 'mode', 'uid', 'gid', 'owner', 'size', 'sha256', 'target']
MAX_LINE_BYTES = 3500
MAX_BATCH_ITEMS = 24
PUT_CHUNK = 65536


class DeployError(RuntimeError):
    pass


@dataclass(frozen=True)
class Entry:
    path: str
    kind: str
    mode: int
    uid: int
    gid: int
    size: int
    sha256: str
    target: str


def parse_mode(value: str) -> int:
    digits = value[2:] if value.startswith(('0o', '0O')) else value
    if not digits or any(ch not in '01234567' for ch in digits):
        raise DeployError(f'invalid octal mode: {value!r}')
    mode = int(digits, 8)
    if mode < 0 or mode > 0o7777:
        raise DeployError(f'mode out of range: {value!r}')
    return mode


def parse_uint(value: str, label: str) -> int:
    if not value or not value.isdigit():
        raise DeployError(f'invalid {label}: {value!r}')
    parsed = int(value, 10)
    if parsed > 0xffffffff:
        raise DeployError(f'{label} out of range: {value!r}')
    return parsed


def clean_rel_path(raw: str) -> str:
    if not raw or raw.startswith('/') or '\x00' in raw or '\n' in raw or '\r' in raw:
        raise DeployError(f'invalid tree path: {raw!r}')
    parts = raw.split('/')
    if any(part in ('', '.', '..') for part in parts):
        raise DeployError(f'unsafe tree path: {raw!r}')
    return '/'.join(parts)


def clean_symlink_target(raw: str) -> str:
    if not raw or '\x00' in raw or '\n' in raw or '\r' in raw:
        raise DeployError(f'invalid symlink target: {raw!r}')
    return raw


def clean_device_root(raw: str) -> str:
    if not raw or not raw.startswith('/') or '\x00' in raw or '\n' in raw or '\r' in raw:
        raise DeployError(f'device root must be an absolute path: {raw!r}')
    root = posixpath.normpath(raw)
    if root == '/':
        raise DeployError('refusing to use / as --device-root')
    return root


def load_filelist(path: Path) -> list:
    if not path.is_file():
        raise DeployError(f'missing FILELIST: {path}')
    lines = path.read_text(encoding='utf-8').splitlines()
    if not lines:
        raise DeployError(f'empty FILELIST: {path}')
    header = lines[0].split('\t')
    if header != FILELIST_COLUMNS:
        raise DeployError(f'unexpected FILELIST header: {header!r}')
    entries = []
    seen = set()
    for lineno, line in enumerate(lines[1:], 2):
        if not line.strip():
            continue
        cols = line.split('\t')
        if len(cols) != len(FILELIST_COLUMNS):
            raise DeployError(f'{path}:{lineno}: expected {len(FILELIST_COLUMNS)} columns, got {len(cols)}')
        raw_path, kind, mode_s, uid_s, gid_s, _owner, size_s, sha, target = cols
        rel = clean_rel_path(raw_path)
        if rel in seen:
            raise DeployError(f'{path}:{lineno}: duplicate path {rel}')
        seen.add(rel)
        if kind not in ('dir', 'file', 'symlink'):
            raise DeployError(f'{path}:{lineno}: unsupported kind {kind!r}')
        mode = parse_mode(mode_s)
        uid = parse_uint(uid_s, 'uid')
        gid = parse_uint(gid_s, 'gid')
        size = parse_uint(size_s, 'size')
        if kind == 'file':
            if not re.fullmatch(r'[0-9a-fA-F]{64}', sha):
                raise DeployError(f'{path}:{lineno}: invalid sha256 for {rel}')
            sha = sha.lower()
            target = ''
        elif kind == 'symlink':
            if size != 0:
                raise DeployError(f'{path}:{lineno}: symlink size must be 0: {rel}')
            target = clean_symlink_target(target)
            sha = ''
        else:
            target = ''
            if size != 0 or sha:
                raise DeployError(f'{path}:{lineno}: directory must have size 0 and empty sha256: {rel}')
        entries.append(Entry(rel, kind, mode, uid, gid, size, sha, target))
    return entries


def select_entries(entries: list, single: str, device_root: str) -> list:
    if not single:
        return list(entries)
    raw = single.replace('\\', '/')
    if raw == device_root:
        raw = ''
    elif raw.startswith(device_root + '/'):
        raw = raw[len(device_root) + 1:]
    elif raw.startswith('/'):
        raise DeployError(f'--single absolute path is outside {device_root}: {single!r}')
    raw = raw.lstrip('/')
    if not raw:
        raise DeployError('--single must name an entry below --device-root')
    if '..' in raw.split('/') or '\n' in raw or '\r' in raw:
        raise DeployError(f'invalid --single path: {single!r}')
    by_path = {entry.path: entry for entry in entries}
    wanted = []
    parts = raw.split('/')
    for index in range(1, len(parts)):
        ancestor = '/'.join(parts[:index])
        if ancestor in by_path:
            wanted.append(by_path[ancestor])
    if raw not in by_path:
        raise DeployError(f'path not found in FILELIST: {single!r}')
    wanted.append(by_path[raw])
    return wanted


def verify_host(entries: list, jbroot: Path) -> None:
    if not jbroot.is_dir():
        raise DeployError(f'missing jbroot directory: {jbroot}')
    for entry in entries:
        host = jbroot.joinpath(*entry.path.split('/'))
        if entry.kind == 'dir':
            if host.is_symlink() or not host.is_dir():
                raise DeployError(f'host dir missing or wrong type: {entry.path}')
        elif entry.kind == 'file':
            if host.is_symlink() or not host.is_file():
                raise DeployError(f'host file missing or wrong type: {entry.path}')
            stat = host.stat()
            if stat.st_size != entry.size:
                raise DeployError(f'host size mismatch for {entry.path}: {stat.st_size} != {entry.size}')
            if entry.sha256:
                digest = hashlib.sha256()
                with host.open('rb') as handle:
                    for chunk in iter(lambda: handle.read(1024 * 1024), b''):
                        digest.update(chunk)
                if digest.hexdigest() != entry.sha256:
                    raise DeployError(f'host sha256 mismatch for {entry.path}')
        else:
            if not host.is_symlink():
                raise DeployError(f'host symlink missing: {entry.path}')
            actual = os.readlink(host).replace('\\', '/')
            if actual != entry.target:
                raise DeployError(f'host symlink target mismatch for {entry.path}: {actual!r} != {entry.target!r}')


def quote_arg(value: str) -> str:
    if value == '':
        return "''"
    if all(ch not in " \t\n\r'\"\\" for ch in value):
        return value
    return "'" + value.replace("'", "'\\''") + "'"


def command_line(parts: list) -> str:
    return ' '.join(quote_arg(part) for part in parts)


def iter_batches(prefix: list, items: list):
    batch = []
    for item in items:
        trial = batch + [item]
        line = command_line(prefix + trial)
        if batch and (len(trial) > MAX_BATCH_ITEMS or len(line.encode('utf-8')) > MAX_LINE_BYTES):
            yield prefix + batch
            batch = [item]
            line = command_line(prefix + batch)
        else:
            batch = trial
        if len(line.encode('utf-8')) > MAX_LINE_BYTES:
            raise DeployError(f'command line exceeds {MAX_LINE_BYTES} bytes: {line[:120]}...')
    if batch:
        yield prefix + batch


class ShellClient:
    def __init__(self, host: str, port: int, token: str):
        self.host = host
        self.port = port
        self.token = token
        self.sock = None
        self.buffer = bytearray()
        self.banner = ''

    def connect(self) -> None:
        self.sock = socket.create_connection((self.host, self.port), timeout=10.0)
        self.sock.settimeout(300.0)
        try:
            self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError:
            pass
        self.banner = self.read_line()
        if not self.banner.startswith('__READY__ '):
            raise DeployError(f'unexpected unixnu-shd banner: {self.banner!r}')
        auth_required = False
        for field in self.banner.split():
            if field.startswith('auth='):
                auth_required = field.split('=', 1)[1] == '1'
        if auth_required:
            if not self.token:
                raise DeployError('device requires AUTH token; pass --token, --token-file or UNIXNU_SHELL_TOKEN')
            if any(ch in self.token for ch in ' \t\r\n'):
                raise DeployError('AUTH token contains whitespace')
            self.send_text('AUTH ' + self.token + '\n')
            reply = self.read_line()
            if reply != '__AUTH__ ok':
                raise DeployError(f'device rejected AUTH: {reply!r}')

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def send_text(self, text: str) -> None:
        if self.sock is None:
            raise DeployError('socket is not connected')
        self.sock.sendall(text.encode('utf-8'))

    def send_bytes(self, data: bytes) -> None:
        if self.sock is None:
            raise DeployError('socket is not connected')
        self.sock.sendall(data)

    def _recv(self) -> bytes:
        if self.sock is None:
            raise DeployError('socket is not connected')
        chunk = self.sock.recv(8192)
        if not chunk:
            raise DeployError('device closed the connection')
        return chunk

    def read_line_bytes(self) -> bytes:
        while True:
            index = self.buffer.find(b'\n')
            if index >= 0:
                line = bytes(self.buffer[:index])
                del self.buffer[:index + 1]
                if line.endswith(b'\r'):
                    line = line[:-1]
                return line
            if len(self.buffer) > 65536:
                raise DeployError('device response line too long')
            self.buffer.extend(self._recv())

    def read_line(self) -> str:
        return self.read_line_bytes().decode('utf-8', 'replace')

    def read_until_done(self) -> tuple:
        output = []
        while True:
            line = self.read_line()
            if line.startswith('__DONE__ '):
                parts = line.split()
                if len(parts) != 2:
                    raise DeployError(f'malformed command terminator: {line!r}')
                try:
                    code = int(parts[1], 10)
                except ValueError as exc:
                    raise DeployError(f'malformed command rc: {line!r}') from exc
                return code, output
            output.append(line)

    def run_cmd(self, *args: str) -> list:
        self.send_text(command_line(list(args)) + '\n')
        code, output = self.read_until_done()
        if code != 0:
            detail = ' | '.join(output[:3])
            raise DeployError(f'device command failed rc={code}: {args[0]} {detail}')
        return output

    def put_file(self, local_path: Path, remote_path: str, size: int) -> None:
        self.send_text('put ' + quote_arg(remote_path) + ' ' + str(size) + '\n')
        remaining = size
        with local_path.open('rb') as handle:
            while remaining > 0:
                chunk = handle.read(min(PUT_CHUNK, remaining))
                if not chunk:
                    raise DeployError(f'short local read: {local_path}')
                self.send_bytes(chunk)
                remaining -= len(chunk)
        code, output = self.read_until_done()
        if code != 0:
            detail = ' | '.join(output[:3])
            raise DeployError(f'put failed rc={code} for {remote_path}: {detail}')


def default_bootstrap_dir() -> Path:
    for candidate in (WORKSPACE / '.tmp/jb-bootstrap', ROOT / '.tmp/jb-bootstrap'):
        if candidate.is_dir():
            return candidate
    return WORKSPACE / '.tmp/jb-bootstrap'


def find_pymobiledevice3(explicit: str) -> str:
    candidates = []
    if explicit:
        candidates.append(explicit)
    env = os.environ.get('PYMOBILEDEVICE3', '')
    if env:
        candidates.append(env)
    found = shutil.which('pymobiledevice3')
    if found:
        candidates.append(found)
    for suffix in ('pymobiledevice3.exe', 'pymobiledevice3'):
        for base in (WORKSPACE / '.tools/ios-diag/Scripts', WORKSPACE / '.tools/ios-diag/bin',
                     ROOT / '.tools/ios-diag/Scripts', ROOT / '.tools/ios-diag/bin'):
            path = base / suffix
            if path.is_file():
                candidates.append(str(path))
    for candidate in candidates:
        if Path(candidate).is_file() or shutil.which(candidate):
            return candidate
    raise DeployError('pymobiledevice3 not found; pass --pymobiledevice3 or run a manual usbmux forward')


def start_forward(args) -> subprocess.Popen:
    tool = find_pymobiledevice3(args.pymobiledevice3)
    command = [tool, 'usbmux', 'forward', str(args.local_port), str(args.port)]
    print('starting forward:', ' '.join(command))
    return subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def connect_device(args, forward):
    attempts = 60 if forward is not None else 1
    last_error = None
    for attempt in range(attempts):
        if forward is not None and forward.poll() is not None:
            raise DeployError(f'pymobiledevice3 usbmux forward exited rc={forward.returncode}')
        client = ShellClient(args.host, args.local_port, resolve_token(args))
        try:
            client.connect()
            return client
        except DeployError:
            client.close()
            raise
        except OSError as exc:
            client.close()
            last_error = exc
            if attempt + 1 < attempts:
                time.sleep(0.1)
    raise DeployError(f'cannot connect to {args.host}:{args.local_port}: {last_error}')


def resolve_token(args) -> str:
    if args.token is not None:
        return args.token
    if args.token_file:
        path = Path(args.token_file)
        if not path.is_file():
            raise DeployError(f'missing token file: {path}')
        return path.read_text(encoding='utf-8').splitlines()[0].strip()
    return os.environ.get('UNIXNU_SHELL_TOKEN') or os.environ.get('NUWA_SHELL_TOKEN') or ''


def plan_groups(entries: list, device_root: str) -> dict:
    dirs = sorted((e for e in entries if e.kind == 'dir'), key=lambda e: e.path)
    files = sorted((e for e in entries if e.kind == 'file'), key=lambda e: e.path)
    symlinks = sorted((e for e in entries if e.kind == 'symlink'), key=lambda e: e.path)
    modes = {}
    owners = {}
    for entry in dirs + files:
        remote = posixpath.join(device_root, entry.path)
        modes.setdefault(entry.mode, []).append(remote)
        if entry.uid != 0 or entry.gid != 0:
            owners.setdefault((entry.uid, entry.gid), []).append(remote)
    return {'dirs': dirs, 'files': files, 'symlinks': symlinks, 'modes': modes, 'owners': owners}


def describe(args, entries: list, groups: dict) -> None:
    files_bytes = sum(e.size for e in groups['files'])
    print(f'DRY-RUN: device_root={args.device_root} jb_link={args.jb_link or "(disabled)"} '
          f'host={args.host}:{args.local_port} device_port={args.port}')
    if args.jb_link and not args.no_jb_link:
        print(f'jb_link: preflight symlink {args.jb_link} -> {posixpath.relpath(args.device_root, posixpath.dirname(args.jb_link))}')
    print(f'entries={len(entries)} dirs={len(groups["dirs"])} files={len(groups["files"])} '
          f'files_bytes={files_bytes} symlinks={len(groups["symlinks"])}')
    print(f'chmod_groups={len(groups["modes"])} chown_groups={len(groups["owners"])} '
          f'chown_paths={sum(len(v) for v in groups["owners"].values())}')
    print('order: jb_link preflight -> mkdir -p -> put+mv files -> symlink -> chown -> chmod')
    if args.verbose:
        for entry in entries:
            detail = entry.target if entry.kind == 'symlink' else (f'size={entry.size}' if entry.kind == 'file' else '')
            print(f'  {entry.kind:7s} {entry.mode:04o} {entry.uid}:{entry.gid} {entry.path} {detail}'.rstrip())
    else:
        sample = entries[:5]
        for entry in sample:
            print(f'  sample {entry.kind} {entry.path}')
        if len(entries) > len(sample):
            print(f'  ... {len(entries) - len(sample)} more entries (use --verbose to list all)')


def ensure_jb_link(args, client: ShellClient) -> None:
    if args.no_jb_link or not args.jb_link:
        return
    link = args.jb_link
    target = posixpath.relpath(args.device_root, posixpath.dirname(link))
    if link == args.device_root:
        raise DeployError('--jb-link must differ from --device-root')
    try:
        output = client.run_cmd('stat', link)
    except DeployError as exc:
        if 'No such file or directory' not in str(exc):
            raise
        output = []
    if output:
        mode_field = next((tok.split('=', 1)[1] for tok in output[0].split() if tok.startswith('mode=')), '')
        if not mode_field.startswith('l'):
            raise DeployError(f'refusing to replace non-symlink {link} (mode={mode_field or "?"}); migrate it first')
        # Never call symlink -f on a path whose existing symlink could not be read back.
        print(f'jb_link: existing symlink {link} -> updating to {target}')
        client.run_cmd('rm', '-f', link)
    else:
        print(f'jb_link: creating symlink {link} -> {target}')
    client.run_cmd('symlink', target, link)


def deploy(args, entries: list, groups: dict, client: ShellClient) -> None:
    dirs = groups['dirs']
    files = groups['files']
    symlinks = groups['symlinks']
    modes = groups['modes']
    owners = groups['owners']
    temp_suffix = f'.unixnu-tmp-{os.getpid()}'
    print(f'APPLY: {client.banner} -> {args.device_root}')

    # 0. Canonical trust layout: /private/var/jb -> jb.app/jb symlink preflight.
    ensure_jb_link(args, client)

    # 1. Directories: device root plus every directory entry (mkdir -p is idempotent).
    dir_paths = [args.device_root]
    seen_dirs = {args.device_root}
    for entry in dirs:
        remote = posixpath.join(args.device_root, entry.path)
        if remote not in seen_dirs:
            seen_dirs.add(remote)
            dir_paths.append(remote)
    for entry in files + symlinks:
        parent = posixpath.dirname(posixpath.join(args.device_root, entry.path))
        if parent not in seen_dirs:
            seen_dirs.add(parent)
            dir_paths.append(parent)
    batches = 0
    for batch in iter_batches(['mkdir', '-p'], dir_paths):
        client.run_cmd(*batch)
        batches += 1
    print(f'directories: {len(dir_paths)} paths in {batches} mkdir -p commands')

    # 2. Regular files: put to a sibling temporary name, then rename into place.
    local_root = Path(args.jbroot)
    for index, entry in enumerate(files, 1):
        remote = posixpath.join(args.device_root, entry.path)
        temp_remote = remote + temp_suffix
        local_path = local_root.joinpath(*entry.path.split('/'))
        try:
            client.put_file(local_path, temp_remote, entry.size)
            client.run_cmd('mv', temp_remote, remote)
        except DeployError:
            try:
                client.run_cmd('rm', '-f', temp_remote)
            except DeployError:
                pass
            raise
        if args.verbose and (index == 1 or index % 250 == 0 or index == len(files)):
            print(f'  uploaded {index}/{len(files)} {entry.path}')
    print(f'files: {len(files)} uploaded')

    # 3. Symlinks: target comes verbatim from FILELIST (absolute /var/jb or relative).
    # Never pass -f here: if a destination already exists as a real directory, symlink
    # must fail instead of replacing anything inside the deployed tree.
    for entry in symlinks:
        remote = posixpath.join(args.device_root, entry.path)
        client.run_cmd('symlink', entry.target, remote)
    print(f'symlinks: {len(symlinks)} created')

    # 4. Owner assignments (root-created entries default 0:0; only non-root need calls).
    for (uid, gid), paths in sorted(owners.items()):
        for batch in iter_batches(['chown', f'{uid}:{gid}'], paths):
            client.run_cmd(*batch)
    if owners:
        print(f'owners: {sum(len(v) for v in owners.values())} paths updated')
    else:
        print('owners: all entries are 0:0 (root defaults)')

    # 5. Modes last, after all writes/symlinks/owners (preserves setuid/sticky bits).
    for mode in sorted(modes):
        paths = modes[mode]
        octal = format(mode, 'o')
        for batch in iter_batches(['chmod', octal], paths):
            client.run_cmd(*batch)
    print(f'modes: {len(modes)} mode groups ({sum(len(v) for v in modes.values())} paths) applied')
    print('DONE: deployment complete; /var/jb runtime trust/exec still requires Phase 2 kernel AMFI/trustcache')


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--bootstrap-dir', type=Path, default=None,
                        help='default: .tmp/jb-bootstrap under the workspace or repo root')
    parser.add_argument('--jbroot', type=Path, default=None)
    parser.add_argument('--filelist', type=Path, default=None)
    parser.add_argument('--device-root', default='/private/var/jb.app/jb')
    parser.add_argument('--jb-link', default='/private/var/jb',
                        help='symlink path that must point at --device-root (default /private/var/jb)')
    parser.add_argument('--no-jb-link', action='store_true',
                        help='skip the --jb-link preflight/symlink creation')
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=2223, help='device listener port behind usbmux forward')
    parser.add_argument('--local-port', type=int, default=2223, help='host port connected to (usbmux forward source)')
    parser.add_argument('--token', default=None)
    parser.add_argument('--token-file', default=None)
    parser.add_argument('--single', default=None, help='deploy one FILELIST entry (plus ancestor dirs), e.g. usr/bin/dash')
    parser.add_argument('--force', action='store_true',
                        help='deprecated no-op: symlinks never overwrite existing entries; remove targets explicitly first')
    parser.add_argument('--no-verify-host', action='store_true', help='skip local size/sha256/symlink verification')
    parser.add_argument('--verbose', action='store_true')
    mode_group = parser.add_mutually_exclusive_group()
    mode_group.add_argument('--dry-run', action='store_true', help='print plan only (default unless --apply)')
    mode_group.add_argument('--apply', action='store_true', help='actually connect and deploy (not run by author)')
    parser.add_argument('--start-forward', action='store_true', help='spawn pymobiledevice3 usbmux forward <local-port> <port>')
    parser.add_argument('--pymobiledevice3', default='', help='path to pymobiledevice3 for --start-forward')
    return parser


def run(args) -> int:
    args.device_root = clean_device_root(args.device_root)
    if args.jb_link:
        args.jb_link = clean_device_root(args.jb_link)
    if args.port < 1 or args.port > 65535 or args.local_port < 1 or args.local_port > 65535:
        raise DeployError('ports must be in 1..65535')
    bootstrap_dir = (args.bootstrap_dir or default_bootstrap_dir()).resolve()
    jbroot = (args.jbroot or bootstrap_dir / 'jbroot').resolve()
    filelist = (args.filelist or bootstrap_dir / 'FILELIST.tsv').resolve()
    args.jbroot = jbroot
    entries = load_filelist(filelist)
    selected = select_entries(entries, args.single, args.device_root)
    if not args.no_verify_host:
        verify_host(selected, jbroot)
    groups = plan_groups(selected, args.device_root)
    if not args.apply:
        describe(args, selected, groups)
        return 0

    forward = start_forward(args) if args.start_forward else None
    client = None
    try:
        client = connect_device(args, forward)
        deploy(args, selected, groups, client)
        return 0
    finally:
        if client is not None:
            client.close()
        if forward is not None and forward.poll() is None:
            forward.terminate()
            try:
                forward.wait(timeout=3)
            except subprocess.TimeoutExpired:
                forward.kill()
                forward.wait(timeout=3)


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    try:
        return run(args)
    except (DeployError, OSError) as exc:
        print(f'ERROR: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
