# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the shipped embedded host and deliberate malformed build fixtures."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import tarfile
import unittest
import zlib
from static import isolated

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
HOST = BUILD / 'host/plan-b-remote-host'
CLIENT = ROOT / 'build/client/viewer/plan-b-remote'


def run(*args, **kwargs):
    return subprocess.run(list(map(str, args)), capture_output=True, timeout=30, **kwargs)


class Payload(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=BUILD)
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def test_inventory_extract_versions_and_isolated_selftest(self):
        # A client-only bind hides the entire source/build tree and all payloads.
        command = ['bwrap', '--unshare-all', '--die-with-parent', '--ro-bind', '/', '/',
                   '--tmpfs', str(ROOT.parent), '--tmpfs', '/tmp',
                   '--ro-bind', str(CLIENT), '/tmp/client', '--', '/tmp/client', '--payload-info']
        result = run(*command)
        self.assertEqual(result.returncode, 0, result.stderr)
        info = json.loads(result.stdout)
        self.assertEqual((info['os'], info['cpu'], info['protocol']), ('linux', 'x86_64', 1))
        version = (ROOT / 'VERSION').read_text().strip()
        self.assertEqual(info['version'], version)
        for binary in (CLIENT, HOST):
            banner = run(binary, '--version').stdout.decode()
            self.assertTrue(banner.startswith(binary.name + ' '))
            self.assertIn('Copyright (C) 2026-2027 Denis Roio, Plan-B foundation', banner)
            self.assertIn('GPLv3+', banner)
        self.assertEqual(run(CLIENT, '--version').stdout.decode().split()[1], version)
        self.assertIn('version=' + version, run(HOST, '--version').stdout.decode().split())
        self.assertEqual(info['size'], HOST.stat().st_size)
        release = json.loads((ROOT / 'tools/xwayland.json').read_text())
        xwl = release['targets']['x86_64']
        self.assertEqual(info['xwayland_version'], release['version'])
        self.assertEqual(info['xwayland_sha256'], xwl['sha256'])
        server = (ROOT / 'source-cache' / xwl['file']).read_bytes()
        self.assertTrue(zlib.compress(server, 9) in HOST.read_bytes())
        terminal=(BUILD/'foot.tar.gz').read_bytes()
        self.assertEqual(info['foot_sha256'], hashlib.sha256(terminal).hexdigest())
        self.assertEqual((CLIENT.parent/'delivery/foot.tar.gz').read_bytes(),terminal)
        self.assertIn(terminal,CLIENT.read_bytes())
        self.assertEqual(info['sha256'], hashlib.sha256(HOST.read_bytes()).hexdigest())
        relocated = self.root / 'client'
        shutil.copyfile(CLIENT, relocated); relocated.chmod(0o700)
        output = self.root / 'host with spaces'
        result = run('bwrap', '--unshare-all', '--die-with-parent', '--ro-bind', '/', '/',
                     '--tmpfs', str(ROOT.parent), '--tmpfs', '/tmp',
                     '--ro-bind', str(relocated), '/tmp/client',
                     '--bind', str(self.root), '/tmp/result', '--', '/tmp/client',
                     '--extract-host', '/tmp/result/host with spaces')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(output.read_bytes(), HOST.read_bytes())
        self.assertEqual(output.stat().st_mode & 0o777, 0o700)
        headers = run('readelf', '-h', '-l', '-d', output).stdout.decode()
        self.assertIn('Advanced Micro Devices X86-64', headers)
        self.assertNotRegex(headers, r'\bINTERP\b|\bNEEDED\b')
        self.assertEqual(run(output, '--version').stdout, run(HOST, '--version').stdout)
        result = isolated(output)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('result=PASS', result.stdout)

    def test_unsupported_target_and_existing_path(self):
        output = self.root / 'host'
        for osname, cpu in [('linux', 'aarch64'), ('darwin', 'x86_64')]:
            self.assertEqual(run(CLIENT, '--extract-host', output, osname, cpu).returncode, 2)
            self.assertFalse(output.exists())
        output.write_bytes(b'preserve')
        self.assertEqual(run(CLIENT, '--extract-host', output).returncode, 1)
        self.assertEqual(output.read_bytes(), b'preserve')

    def test_corruption_rejected_before_output(self):
        compressed = zlib.compress(HOST.read_bytes(), 9)
        data = bytearray(CLIENT.read_bytes())
        offset = data.find(compressed)
        self.assertGreaterEqual(offset, 0)
        data[offset + len(compressed)//2] ^= 128
        broken = self.root / 'broken'; broken.write_bytes(data); broken.chmod(0o700)
        output = self.root / 'host'
        result = run(broken, '--extract-host', output)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b'integrity failure', result.stderr)
        self.assertFalse(output.exists())

    def test_missing_and_dynamic_payload_rejected(self):
        for binary in [self.root / 'missing', Path('/bin/true')]:
            result = run('python3', ROOT/'tools/embed-host.py', binary, self.root/'header', BUILD/'foot.tar.gz')
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse((self.root/'header').exists())
        result = run('cmake', '-S', ROOT/'client', '-B', self.root/'cmake',
                     '-DSDL3_DIR='+str(ROOT/'build/client/sdl'), '-DWR_HOST_BINARY='+str(self.root/'missing'))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'WR_HOST_BINARY', result.stderr)

    def test_digest_mismatch_rejected_before_output(self):
        digest=hashlib.sha256(HOST.read_bytes()).hexdigest().encode()
        data=CLIENT.read_bytes()
        self.assertIn(digest,data)
        changed=(b'0' if digest[:1]!=b'0' else b'1')+digest[1:]
        broken=self.root/'digest-mismatch'
        broken.write_bytes(data.replace(digest,changed));broken.chmod(0o700)
        result=run(broken,'--extract-host',self.root/'host')
        self.assertEqual(result.returncode,1,result.stderr)
        self.assertIn(b'integrity failure',result.stderr)
        self.assertFalse((self.root/'host').exists())

    def test_stale_build_regenerates(self):
        # Exercise the actual client dependency graph against an isolated host copy.
        fixture = self.root/'fixture'; fixture.mkdir()
        host = fixture/'host'; shutil.copyfile(HOST, host);host.chmod(0o700)
        with host.open('ab') as stream: stream.write(b'timestamp-regression-A')
        output=fixture/'build'
        for command in [('cmake','-S',ROOT/'client','-B',output,
                         '-DSDL3_DIR='+str(ROOT/'build/client/sdl'),'-DWR_HOST_BINARY='+str(host),
                         '-DWR_FOOT_ARCHIVE='+str(BUILD/'foot.tar.gz'),
                         '-DCMAKE_C_COMPILER_LAUNCHER=ccache'),
                        ('cmake','--build',output,'--target','plan-b-remote','--parallel','4')]:
            result=run(*command);self.assertEqual(result.returncode,0,result.stderr)
        first=(output/'host-payload.h').read_bytes()
        # Preserve size and restore an older timestamp: mtime is not identity.
        data=host.read_bytes();host.write_bytes(data[:-1]+b'B')
        stamp=(output/'host-payload.h').stat().st_mtime-60
        os.utime(host,(stamp,stamp))
        result=run('cmake','--build',output,'--target','plan-b-remote','--parallel','4');self.assertEqual(result.returncode,0,result.stderr)
        self.assertNotEqual((output/'host-payload.h').read_bytes(),first)
        result=run(output/'plan-b-remote','--extract-host',fixture/'extracted')
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual((fixture/'extracted').read_bytes(),host.read_bytes())

    def test_package_rejects_mismatched_host(self):
        build=self.root/'selected';(build/'host').mkdir(parents=True)
        (build/'host/plan-b-remote-host').write_bytes(HOST.read_bytes()+b'different')
        result=run('python3',ROOT/'tools/package-client.py',CLIENT,build)
        self.assertNotEqual(result.returncode,0)
        self.assertIn(b'differs from selected tested host',result.stderr)

    def test_source_archive_without_git_and_no_unrelated_files(self):
        with tarfile.open(CLIENT.parent/'delivery/corresponding-source.tar.gz') as archive:
            archive.extractall(self.root,filter='data')
        source=self.root/'plan-b-remote'
        self.assertEqual((source/'VERSION').read_bytes(), (ROOT/'VERSION').read_bytes())
        (source/'private-user-file').write_text('must not ship')
        (source/'notices/local.note').write_text('must not ship either')
        client=self.root/'client';shutil.copyfile(CLIENT,client);client.chmod(0o700)
        result=run('python3',source/'tools/package-client.py',client,BUILD)
        self.assertEqual(result.returncode,0,result.stderr)
        info=json.loads((self.root/'delivery/manifest.json').read_text())
        self.assertIsNone(info['head'])
        self.assertNotIn('private-user-file',info['source_files'])
        self.assertNotIn('notices/local.note',info['source_files'])
        self.assertFalse((self.root/'delivery/notices/local.note').exists())

    def test_distribution_source_and_notices(self):
        delivery=CLIENT.parent/'delivery'
        info=json.loads((delivery/'manifest.json').read_text())
        self.assertEqual(info['client_sha256'],hashlib.sha256(CLIENT.read_bytes()).hexdigest())
        self.assertEqual(info['source_archive_sha256'],hashlib.sha256((delivery/'corresponding-source.tar.gz').read_bytes()).hexdigest())
        for name in ('client/payload.c', 'LICENSE', 'tools/screenshots.py', 'docs/README.md'):
            self.assertIn(name, info['source_files'])
        self.assertTrue((delivery/'notices/ssh-desktop-GPL-3.0').is_file())
        self.assertTrue((delivery/'build-inputs.json').is_file())


if __name__ == '__main__':
    unittest.main(verbosity=2)
