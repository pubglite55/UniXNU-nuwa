#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Exercise the host runner as a subprocess with isolated argument-recording children."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


CHECKS = ('scripts/check-xnu-pages.py', 'scripts/check-16k-memory.py', 'tests/test_xnu_mpidr.py',
          'tests/test_xnu_idle.py', 'tests/test_xnu_block_split.py', 'tests/test_xnu_clusters.py',
          'tests/test_xnu_counters.py')
HELPERS = ('scripts/xnu_pages.py', 'scripts/extract-ios18-abi.py', 'tests/xnu_cluster_harness.cpp')
CHILD = '''from pathlib import Path
import json, sys
name = Path(__file__).relative_to(Path.cwd()).as_posix()
with Path('calls').open('a', encoding='utf-8') as out:
    print(json.dumps([name, sys.flags.optimize, sys.dont_write_bytecode, sys.argv[1:]]), file=out)
print('child output:', name)
if Path('fail').exists() and Path('fail').read_text() == name:
    print('child diagnostic', file=sys.stderr)
    sys.exit(17)
'''


class HostRunner(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.repo = self.base / 'test tree'
        self.device = self.base / 'board inputs'
        for item in CHECKS + HELPERS:
            for tree, body in ((self.repo, CHILD), (self.device, 'raise SystemExit(81)')):
                path = tree / item
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(body, encoding='utf-8')
        self.entry = self.repo / 'tests/run_xnu_host.py'
        shutil.copyfile(Path(__file__).with_name('run_xnu_host.py'), self.entry)
        self.args = []
        for key, name, rel in (('xnu', 'XNU', '.git/HEAD'), ('unixnu', 'UniXNU', 'scripts/unixnu/devicetree.py'),
                               ('armcpu', 'Arm Cpu', 'ArmCpu.cpp'), ('dtb', 'hardware.dtb', ''),
                               ('device', self.device.name, 'board.toml')):
            path = self.base / name / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'input for routing tests')
            self.args.extend(('--' + key, name))
        for key in ('cc', 'cxx', 'nm'):
            self.args.extend(('--' + key, sys.executable))

    def invoke(self, optimize=False):
        return subprocess.run([sys.executable, '-B', *(['-O'] if optimize else []), self.entry, *self.args],
                              cwd=self.base, text=True, capture_output=True)

    def calls(self):
        path = self.repo / 'calls'
        return [json.loads(line) for line in path.read_text(encoding='utf-8').splitlines()] if path.exists() else []

    def test_trusted_entries_and_exact_arguments(self):
        proc = self.invoke(optimize=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn('no target build', proc.stdout)
        self.assertEqual([r[0] for r in self.calls()], list(CHECKS))
        for i, (name, optimized, no_bytecode, argv) in enumerate(self.calls()):
            self.assertEqual((optimized, no_bytecode), (1, True))
            options = dict(zip(argv[::2], argv[1::2], strict=True))
            keys = {'--device', '--xnu', '--cc'}
            if i in (2, 5):
                keys.update(('--unixnu', '--armcpu', '--dtb'))
            if i in (3, 5):
                keys.add('--cxx')
            if i == 3:
                keys.add('--nm')
            self.assertEqual(len(argv), 2 * len(keys))
            self.assertEqual(set(options), keys, name)
            for key in keys:
                value = self.args[self.args.index(key) + 1]
                self.assertEqual(Path(options[key]), self.base / value)

    def test_stops_at_first_failure_and_preserves_output(self):
        (self.repo / 'fail').write_text(CHECKS[2])
        proc = self.invoke()
        self.assertEqual(proc.returncode, 17)
        self.assertIn('child diagnostic', proc.stderr)
        self.assertIn(CHECKS[2], proc.stderr)
        self.assertIn('child output: ' + CHECKS[2], proc.stdout)
        self.assertNotIn('PASS:', proc.stdout)
        self.assertEqual([r[0] for r in self.calls()], list(CHECKS[:3]))

    def test_counter_failure_after_successful_registration(self):
        (self.repo / 'fail').write_text('tests/test_xnu_counters.py')
        proc = self.invoke()
        self.assertEqual(proc.returncode, 17)
        self.assertIn('test_xnu_counters.py', proc.stderr)
        self.assertNotIn('PASS:', proc.stdout)
        self.assertEqual([r[0] for r in self.calls()], list(CHECKS))

    def test_missing_check_never_uses_device_script(self):
        for relative in CHECKS[-2:]:
            with self.subTest(relative=relative):
                missing = self.repo / relative
                missing.unlink()
                proc = self.invoke()
                self.assertEqual(proc.returncode, 2)
                self.assertIn(relative, proc.stderr)
                self.assertFalse(self.calls())
                missing.write_text(CHILD, encoding='utf-8')

    def test_missing_helpers_fail_before_running_any_check(self):
        for helper in HELPERS:
            with self.subTest(helper=helper):
                missing = self.repo / helper
                missing.write_bytes(b'')
                proc = self.invoke()
                self.assertEqual(proc.returncode, 2)
                self.assertIn(helper, proc.stderr)
                self.assertFalse(self.calls())
                missing.write_text(CHILD, encoding='utf-8')

    def test_mandatory_inputs_and_tools(self):
        original = self.args.copy()
        for key in ('--xnu', '--unixnu', '--armcpu', '--dtb'):
            with self.subTest(missing=key):
                i = original.index(key)
                self.args = original[:i] + original[i + 2:]
                self.assertEqual(self.invoke().returncode, 2)
        for key in ('--xnu', '--unixnu', '--armcpu', '--dtb', '--device', '--cc', '--cxx', '--nm'):
            with self.subTest(invalid=key):
                self.args = original.copy()
                self.args[original.index(key) + 1] = str(self.base / 'missing-file')
                proc = self.invoke()
                self.assertEqual(proc.returncode, 2)
                self.assertIn(key, proc.stderr)
        self.assertFalse(self.calls())


if __name__ == '__main__':
    unittest.main()
