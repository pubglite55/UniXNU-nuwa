#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Test the host-only memory probe's SDK selection without requiring Xcode."""
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[1] / 'scripts'
sys.path.insert(0, str(SCRIPTS))
host_compiler = runpy.run_path(str(SCRIPTS / 'check-16k-memory.py'))['host_compiler']


class MemorySDK(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(sys, 'platform', 'darwin'))
        self.query = self.enterContext(patch.object(subprocess, 'check_output'))
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory(prefix='nuwa SDK '))).resolve()

    def fixture(self, name, missing=''):
        root = self.base / name
        headers = root / 'usr/include'
        headers.mkdir(parents=True)
        for header in ('assert.h', 'stdio.h', 'stdlib.h'):
            if header != missing:
                (headers / header).touch()
        return str(root)

    def test_isolate_target_settings(self):
        mobile = dict(SDKROOT='iPhoneOS.sdk', IPHONEOS_DEPLOYMENT_TARGET='18.0', CPATH='target/include',
                      C_INCLUDE_PATH='target/include', LIBRARY_PATH='target/lib')
        with patch.dict(os.environ, {**mobile, 'DEVELOPER_DIR': 'selected Xcode'}, clear=True):
            for name in ('MacOSX.sdk', 'MacOSX15.5.sdk'):
                sdk = self.fixture(name)
                self.query.return_value = sdk + '\n'
                args, env = host_compiler('/selected toolchain/clang')
                self.assertEqual(args, ['/selected toolchain/clang', '-isysroot', sdk])
                self.assertEqual(self.query.call_args.args, (['xcrun', '--sdk', 'macosx', '--show-sdk-path'],))
                self.assertTrue(self.query.call_args.kwargs.get('env') is env)
                self.assertEqual(env['DEVELOPER_DIR'], 'selected Xcode')
                self.assertFalse(mobile.keys() & env.keys())
                self.assertEqual({k: os.environ[k] for k in mobile}, mobile)

    def test_reject_bad_sdk(self):
        for sdk in ('', 'MacOSX.sdk', self.fixture('iPhoneOS18.sdk'), str(self.base / 'MacOSX16.sdk')):
            self.query.return_value = sdk
            with self.subTest(sdk=sdk), self.assertRaisesRegex(ValueError, 'macOS SDK'):
                host_compiler('clang')
        for index, header in enumerate(('assert.h', 'stdio.h', 'stdlib.h')):
            self.query.return_value = self.fixture(f'MacOSX15.{index}.sdk', missing=header)
            with self.subTest(header=header), self.assertRaisesRegex(ValueError, 'missing host header'):
                host_compiler('clang')
        self.query.side_effect = subprocess.CalledProcessError(1, 'xcrun')
        with self.assertRaises(subprocess.CalledProcessError):
            host_compiler('clang')

    def test_non_darwin(self):
        for platform in ('linux', 'win32'):
            with patch.object(sys, 'platform', platform):
                self.assertEqual(host_compiler('gcc'), (['gcc'], None))
        self.query.assert_not_called()


if __name__ == '__main__':
    unittest.main()
