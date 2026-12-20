# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Observe the deployed ELF in an empty namespace with only scratch SHM."""
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import runpy
import shutil
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
BINARY = BUILD / 'host/plan-b-remote-host'


def limits():
    resource.setrlimit(resource.RLIMIT_NOFILE, (256, 256))


def isolated(binary, argument='--self-test', shm=True):
    command = ['bwrap', '--unshare-all', '--die-with-parent', '--new-session', '--clearenv',
               '--ro-bind', str(binary), '/host', '--tmpfs', '/tmp', '--dir', '/dev']
    if shm:
        command += ['--tmpfs', '/dev/shm']
    command += ['--chdir', '/tmp', '--', '/host', argument]
    return subprocess.run(command, capture_output=True, text=True, timeout=15,
                          preexec_fn=limits, check=False)


class StaticHost(unittest.TestCase):
    def test_elf(self):
        headers = subprocess.check_output(['readelf', '-h', '-l', '-d', BINARY], text=True)
        self.assertRegex(headers, r'Machine:\s+Advanced Micro Devices X86-64')
        self.assertNotRegex(headers, r'\bINTERP\b|\bNEEDED\b')

    def test_standalone_release_refuses_wrong_architecture_or_version(self):
        release = runpy.run_path(str(ROOT / 'tools/release-host'))
        self.assertEqual(set(release['TARGETS']), set(json.loads(
            (ROOT / 'tools/toolchain.json').read_text())['targets']))
        for target in ('arm_hf', 'arm_64', 'riscv_64'):
            with self.subTest(target=target), self.assertRaisesRegex(ValueError, 'wrong ELF target'):
                release['verify'](BINARY, target, '0.0.0')
        with self.assertRaisesRegex(ValueError, 'version mismatch'):
            release['verify'](BINARY, 'x86_64', 'wrong-version')
        with self.assertRaisesRegex(ValueError, 'statically linked'):
            release['verify'](Path('/usr/bin/true'), 'x86_64', '0.0.0')

    def test_keymap_provenance(self):
        provenance = json.loads((ROOT / 'tools/keymap-source.json').read_text())
        data = (ROOT / provenance['output']).read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), provenance['output_sha256'])
        self.assertNotRegex(data.decode(), r'\binclude\s+"')
        self.assertTrue((ROOT / 'notices/xkeyboard-config-COPYING').is_file())

    def test_relocated_isolated_pixels_and_cleanup(self):
        # Independent RGB oracle for a #204080 background and the original 8x12 arrow.
        expected = bytearray(bytes.fromhex('204080') * (1280 * 720))
        arrow = ['#.......', '##......', '#w#.....', '#ww#....', '#www#...', '#wwww#..',
                 '#wwwww#.', '#ww#####', '#w#w#...', '##.w#...', '#..#w#..', '...##...']
        for y, row in enumerate(arrow):
            for x, cell in enumerate(row):
                if cell == '.':
                    continue
                offset = ((y + 16) * 1280 + x + 16) * 3
                expected[offset:offset + 3] = b'\xff\xff\xff' if cell == 'w' else b'\0\0\0'
        crc = f'{zlib.crc32(expected):08x}'
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            binary = Path(directory) / 'relocated-host'
            shutil.copyfile(BINARY, binary)
            binary.chmod(0o700)
            for cycle in range(5):
                with self.subTest(cycle=cycle):
                    result = isolated(binary)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual(result.stderr, '')
                    self.assertIn('result=PASS size=1280x720 frames=1 pixels=921600 mismatches=0', result.stdout)
                    self.assertIn('keymap=us cursor=builtin output=headless-pixman-shm destroyed=1', result.stdout)
                    self.assertIn('fds_before=3 fds_after=3', result.stdout)
                    self.assertIn('rgb_crc32=' + crc, result.stdout)
                    self.assertIn('popup_parent=PASS', result.stdout)
            print('runtime observations: 5 cycles; 4608000 mapped pixels; CRC32=' + crc,
                  flush=True)

    def test_missing_scratch_shm_fails_cleanly(self):
        result = isolated(BINARY, shm=False)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('result=FAIL', result.stdout)
        self.assertIn('destroyed=1 fds_before=3 fds_after=3', result.stdout)

    def test_cli_and_versions(self):
        result = isolated(BINARY, '--version')
        self.assertEqual(result.returncode, 0, result.stderr)
        for version in ['wlroots=0.20.3', 'wayland=1.24.0', 'pixman=0.46.4',
                        'zlib=1.3.1', 'xkbcommon=1.8.1']:
            self.assertIn(version, result.stdout)
        result = isolated(BINARY, '--bad-option')
        self.assertEqual(result.returncode, 2)
        self.assertIn('usage:', result.stderr)


if __name__ == '__main__':
    unittest.main(verbosity=2)
