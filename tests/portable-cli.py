# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the packaged console client with real OpenSSH against a loopback protocol fixture."""
import base64
import hashlib
import io
import tarfile
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

import paramiko

ROOT = Path(__file__).resolve().parents[1]
CLIENT, HOST = (Path(arg).absolute() for arg in sys.argv[1:3])
ARCH = sys.argv[3]
VERSION = (ROOT / 'VERSION').read_text().strip()
COMMAND = [CLIENT] if os.name == 'nt' or sys.platform == 'darwin' else [os.environ['WINELOADER'], CLIENT]


class Server(paramiko.ServerInterface):
    """No shell, system accounts or credentials. Accept one test channel."""
    def __init__(self):
        self.started = threading.Event()

    def check_auth_none(self, username):
        return paramiko.AUTH_SUCCESSFUL if username == 'fixture' else paramiko.AUTH_FAILED

    def check_channel_request(self, kind, chanid):
        if kind == 'session' and chanid == 0:
            return paramiko.OPEN_SUCCEEDED
        return paramiko.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED

    def check_channel_exec_request(self, channel, command):
        self.command = command
        self.started.set()
        return True


class PortableCLI(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def cli(self, *args, code=0):
        result = subprocess.run([*COMMAND, *args], cwd=self.work, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, code, result.stderr)
        return result.stdout

    def test_console_and_extraction(self):
        image = CLIENT.read_bytes()
        if sys.platform == 'darwin':
            cpu = {'x86_64': 0x01000007, 'arm64': 0x0100000c}[ARCH]
            self.assertEqual(struct.unpack_from('<II', image), (0xfeedfacf, cpu))
            self.assertEqual(struct.unpack_from('<I', image, 12)[0], 2)  # MH_EXECUTE
        else:
            pe = struct.unpack_from('<I', image, 60)[0]
            cpu = {'x86_64': 0x8664, 'arm64': 0xaa64}[ARCH]
            self.assertEqual(struct.unpack_from('<4sH', image, pe), (b'PE\0\0', cpu))
            self.assertEqual(struct.unpack_from('<H', image, pe+24+68)[0], 3)  # Windows CUI
        self.assertIn(b'--ssh-config', self.cli('--help'))
        version = self.cli('--version').decode()
        self.assertEqual(version.split()[:2], ['plan-b-remote', VERSION])
        self.assertIn('GPLv3+', version)
        info = json.loads(self.cli('--payload-info'))
        self.assertEqual(info['sha256'], hashlib.sha256(HOST.read_bytes()).hexdigest())
        xwl = json.loads((ROOT / 'tools/xwayland.json').read_text())
        self.assertEqual(info['xwayland_version'], xwl['version'])
        self.assertEqual(info['xwayland_sha256'], xwl['targets']['x86_64']['sha256'])
        target = 'host with spaces 雪'
        self.cli('--extract-host', target)
        self.assertEqual((self.work / target).read_bytes(), HOST.read_bytes())
        (self.work / target).write_bytes(b'preserve')
        self.cli('--extract-host', target, code=1)
        self.assertEqual((self.work / target).read_bytes(), b'preserve')
        self.cli('exec', 'fixture', code=2)
        self.cli('status', '-bad', code=2)

    def session(self, verb, *args):
        key = paramiko.RSAKey.generate(2048)
        listener = socket.create_server(('127.0.0.1', 0))
        self.addCleanup(listener.close)
        listener.settimeout(15)
        (self.work / 'known_hosts').write_text('fixture ssh-rsa ' + key.get_base64() + '\n')
        config = 'ssh config'
        (self.work / config).write_text(
            'Host fixture\n HostName 127.0.0.1\n User fixture\n'
            f' Port {listener.getsockname()[1]}\n HostKeyAlias fixture\n'
            ' UserKnownHostsFile known_hosts\n StrictHostKeyChecking yes\n'
            ' BatchMode yes\n IdentitiesOnly yes\n IdentityAgent none\n')
        command = [*COMMAND, '--ssh-config', config, verb, 'fixture']
        if args:
            command.extend(['--', *args])
        child = subprocess.Popen(command, cwd=self.work, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        def cleanup():
            if child.poll() is None:
                child.kill()
            child.communicate(timeout=5)
        self.addCleanup(cleanup)
        try:
            sock, _ = listener.accept()
        except TimeoutError:
            if child.poll() is not None:
                self.fail(child.communicate()[1])
            raise
        transport = paramiko.Transport(sock)
        self.addCleanup(transport.close)
        transport.add_server_key(key)
        server = Server()
        transport.start_server(server=server)
        channel = transport.accept(10)
        self.assertIsNotNone(channel)
        self.assertTrue(server.started.wait(10))
        script = (ROOT / 'client/bootstrap.sh').read_text().replace('@WR_VERSION@', VERSION)
        self.assertEqual(server.command, ("sh -c '" + script.replace("'", "'\\''") + "'").encode())
        channel.settimeout(15)
        stream = channel.makefile('rb')
        self.addCleanup(stream.close)
        channel.sendall(b'PBRBOOT/1 Linux x86_64\n')
        host = HOST.read_bytes()
        header = f'PBRPAYLOAD/1 {hashlib.sha256(host).hexdigest()} {len(host)}\n'
        self.assertEqual(stream.readline(), header.encode())
        if args:
            channel.sendall(b'PBRBOOT/1 upload\n')
            self.assertEqual(stream.read(len(host)), host)
        else:
            channel.sendall(b'PBRBOOT/1 cached\n')
        channel.sendall(b'PBRBOOT/1 staged\n')
        self.assertEqual(stream.readline(), f'PBRARGS/1 {verb} {len(args)}\n'.encode())
        for arg in args:
            raw = arg.encode()
            self.assertEqual(stream.readline(), str(len(raw)).encode() + b' ' + base64.b64encode(raw) + b'\n')
        if args == ('foot',):
            channel.sendall(b'PBRBOOT/1 foot\n')
            magic, digest, size, manifest = stream.readline().split()
            self.assertEqual(magic, b'PBRFOOT/1')
            self.assertTrue(0 < int(size) <= 16777216)
            channel.sendall(b'PBRBOOT/1 foot-upload\n')
            data = stream.read(int(size))
            self.assertEqual(hashlib.sha256(data).hexdigest().encode(), digest)
            with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
                sums = archive.extractfile('SHA256SUMS').read()
                self.assertEqual(hashlib.sha256(sums).hexdigest().encode(), manifest)
                self.assertIn(b'  foot\n', sums)
                self.assertIn(b'  fonts/DejaVuSansMono.ttf\n', sums)
        channel.sendall(b'PBRBOOT/1 run\n')
        return child, channel, stream

    def test_ssh_upload_and_literal_arguments(self):
        child, channel, _ = self.session('exec', 'app', '', 'line\n\n', 'snow 雪', 'a "b" & c\\', '-x')
        channel.sendall(b'EXEC pid=123\n')
        channel.send_exit_status(0)
        channel.close()
        out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b'EXEC pid=123\n'), err)

    def test_terminal_upload(self):
        child, channel, _ = self.session('exec', 'foot')
        channel.sendall(b'EXEC pid=123\n')
        channel.send_exit_status(0)
        channel.close()
        out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b'EXEC pid=123\n'), err)

    def test_cached_viewer_and_connection_loss(self):
        child, channel, stream = self.session('attach')
        channel.sendall(b'PLAN-B-REMOTE/1 attached instance=' + b'01'*16 + b' lease=' + b'02'*16 + b'\n')
        # The SDL viewer sends a leased ping only after opening its window.
        for _ in range(32):
            # SDL may report initial pointer motion before the first ping.
            header = stream.read(48)
            self.assertEqual(header[:4], b'WR01')
            self.assertEqual(header[16:], b'\x01'*16 + b'\x02'*16)
            kind, reserved, size, padding = struct.unpack('>HHII', header[4:16])
            self.assertEqual((reserved, padding), (0, 0))
            if kind == 3:
                self.assertEqual(size, 0)
                break
            self.assertEqual((kind, size), (7, 12))
            self.assertEqual(len(stream.read(size)), size)
        else:
            self.fail('missing viewer ping')
        channel.send_exit_status(0)
        channel.close()
        _, err = child.communicate(timeout=10)
        self.assertEqual(child.returncode, 1, err)


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0]], verbosity=2)
