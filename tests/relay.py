# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the local wire, real app progress, and bounded relay lifetimes."""
import concurrent.futures
import os
from pathlib import Path
import re
import select
import signal
import socket
import struct
import subprocess
import threading
import time
import unittest
import owner

BINARY, BUILD, CLIENT = owner.BINARY, owner.BUILD, owner.CLIENT
ZERO = bytes(16)
HEADER = struct.Struct('!4sHHII16s16s')


def frame(kind, generation, lease=ZERO, body=b''):
    return HEADER.pack(b'WR01', kind, 0, len(body), 0, generation, lease) + body


def exact(stream, size):
    data = b''
    while len(data) < size:
        if hasattr(stream, 'recv'):
            value = stream.recv(size - len(data))
        else:
            if not select.select([stream], [], [], 5)[0]:
                raise TimeoutError('bounded pipe read expired')
            value = os.read(stream.fileno(), size - len(data))
        if not value:
            raise EOFError('peer closed mid-record')
        data += value
    return data


def line(stream):
    value = b''
    while not value.endswith(b'\n'):
        value += exact(stream, 1)
        assert len(value) < 200
    return value


def response(stream):
    header = HEADER.unpack(exact(stream, HEADER.size))
    assert header[:1] == (b'WR01',) and header[2:5] == (0, 12, 0), header
    return header, struct.unpack('!III', exact(stream, 12))


class Peer:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(5)
        self.socket.connect(str(path / 'control'))
        line = b''
        while not line.endswith(b'\n'):
            line += exact(self.socket, 1)
            assert len(line) < 160
        self.generation = bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})', line)[1].decode())
        self.lease = ZERO

    def send(self, kind, body=b'', fragmented=False, generation=None, lease=None):
        data = frame(kind, generation or self.generation, self.lease if lease is None else lease, body)
        if fragmented:
            for byte in data:
                self.socket.sendall(bytes([byte]))
        else:
            self.socket.sendall(data)
        header, result = response(self.socket)
        assert header[1] == 0x8000 | kind
        if kind == 1 and not result[0]:
            self.lease = header[6]
        return result

    def attach(self):
        assert self.send(1)[0] == 0
        assert self.send(2)[0] == 0
        return self

    def close(self):
        self.socket.close()


class Relay(unittest.TestCase):
    setUp = owner.Owner.setUp
    tearDown = owner.Owner.tearDown
    wait = owner.Owner.wait
    children = owner.Owner.children
    run_host = owner.Owner.run_host
    start = owner.Owner.start
    end = owner.Owner.end

    def peer(self):
        peer = Peer(self.path)
        self.addCleanup(peer.close)
        return peer

    def app(self):
        pid, line = self.start(CLIENT, str(self.root / 'app.log'), '1', 'none')
        self.wait(lambda: 'KEYBOARD enter' in self.log())
        app = self.children(pid)[0]
        return pid, app, line

    def log(self):
        path = self.root / 'app.log'
        return path.read_text() if path.exists() else ''

    def key(self, peer, state=1, key=30):
        self.assertEqual(peer.send(7, struct.pack('!III', 1, key, state))[0], 0)

    def wait_detached(self):
        self.wait(lambda: 'detached' in self.run_host('status').stdout)

    def test_noncreating_verbs_and_idempotent_stop(self):
        self.assertFalse(self.path.exists())
        self.assertEqual(self.run_host('connect', '--bad-option').returncode, 2)
        self.assertIn('absent', self.run_host('status').stdout)
        self.assertEqual(self.run_host('attach').returncode, 3)
        self.assertEqual(self.run_host('exec', '--', '/bin/true').returncode, 3)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertFalse(self.path.exists())

    def test_stop_during_startup_reports_busy_without_claiming_shutdown(self):
        process = subprocess.Popen([BINARY, 'start', '--test-start-delay-ms', '1200', '--', '/bin/sleep', '600'],
                                   env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.launchers.append(process)
        self.wait(lambda: 'instance=pending' in self.run_host('status').stdout)
        self.assertEqual(self.run_host('stop').returncode, 4)
        text = process.communicate(timeout=5)[0]
        self.assertEqual(process.returncode, 0, text)
        pid = int(re.search(r'pid=(\d+)', text)[1]); self.pids.add(pid)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)
        self.assertIn('absent', self.run_host('status').stdout)

    def test_immediate_repeated_stop_succeeds_without_waitpid_between_commands(self):
        for _ in range(8):
            pid, _ = self.start()
            first = self.run_host('stop')
            second = self.run_host('stop')
            self.assertEqual((first.returncode, second.returncode), (0, 0), first.stderr + second.stderr)
            self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)

    def test_simultaneous_stops_wait_for_shutdown_proof(self):
        for _ in range(8):
            pid, _ = self.start()
            gate = threading.Barrier(2)
            def stop():
                gate.wait(timeout=2)
                return self.run_host('stop').returncode
            with concurrent.futures.ThreadPoolExecutor(2) as pool:
                results = list(pool.map(lambda _: stop(), range(2)))
            self.assertEqual(results, [0, 0])
            self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)

    def test_racing_reservation_busy_during_negotiation_and_midrecord_drop(self):
        pid, app, _ = self.app()
        peers = [self.peer(), self.peer()]
        gate = threading.Barrier(2)
        def reserve(peer):
            gate.wait(timeout=2)
            return peer.send(1)[0]
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            codes = list(pool.map(reserve, peers))
        self.assertEqual(sorted(codes), [0, 4])
        winner = peers[codes.index(0)]
        self.assertIn('attached', self.run_host('status').stdout)
        self.assertEqual(self.run_host('start').returncode, 0)
        self.assertEqual(self.run_host('attach').returncode, 4)
        self.assertEqual(self.run_host('exec', '--', '/bin/true').returncode, 0)
        self.assertEqual(winner.send(2)[0], 0)
        self.key(winner); self.key(winner, 0)
        self.wait(lambda: f'COUNTER 1 pid={app}' in self.log())
        winner.socket.sendall(frame(7, winner.generation, winner.lease, struct.pack('!III', 1, 30, 1))[:53])
        winner.close(); self.wait_detached()
        next_peer = self.peer().attach(); self.key(next_peer); self.key(next_peer, 0)
        self.wait(lambda: f'COUNTER 2 pid={app}' in self.log())
        self.assertIn(f'pid={pid}', self.run_host('status').stdout)
        self.end(pid)

    def test_fragmented_and_batched_records_are_dispatched_without_extra_byte(self):
        pid, app, _ = self.app(); peer = self.peer()
        self.assertEqual(peer.send(1, fragmented=True)[0], 0)
        self.assertEqual(peer.send(2, fragmented=True)[0], 0)
        self.assertEqual(peer.send(7, struct.pack('!III', 1, 30, 1), fragmented=True)[0], 0)
        self.key(peer, 0)
        batch = b''.join(frame(7, peer.generation, peer.lease, struct.pack('!III', 1, 30, value)) for value in (1, 0, 1, 0, 1))
        peer.socket.sendall(batch + frame(3, peer.generation, peer.lease))
        peer.socket.settimeout(.75)
        for _ in range(6):
            self.assertEqual(response(peer.socket)[1][0], 0)
        self.wait(lambda: f'COUNTER 4 pid={app}' in self.log())
        self.end(pid)

    def test_generation_and_connection_bound_lease_reject_stale_input(self):
        pid, _, _ = self.app(); current = self.peer().attach()
        attacker = self.peer()
        self.assertEqual(attacker.send(7, struct.pack('!III', 1, 30, 1), lease=current.lease)[0], 5)
        old = self.peer()
        self.assertEqual(old.send(1, generation=bytes.fromhex('ff' * 16))[0], 5)
        self.assertNotIn('COUNTER', self.log())
        self.assertEqual(current.send(3)[0], 0)
        current.send(6); self.wait_detached()
        new = self.peer().attach()
        self.assertNotEqual(new.lease, current.lease)
        self.assertEqual(new.send(7, struct.pack('!III', 1, 30, 1), lease=current.lease)[0], 5)
        self.wait_detached(); self.end(pid)

    def test_silent_partial_negotiation_and_heartbeat_expiry(self):
        pid, _, _ = self.app()
        silent = self.peer(); self.assertEqual(silent.socket.recv(1), b'')
        partial = self.peer(); partial.socket.sendall(b'WR0')
        self.assertEqual(partial.socket.recv(1), b'')
        reserved = self.peer(); self.assertEqual(reserved.send(1)[0], 0)
        self.assertEqual(reserved.socket.recv(1), b''); self.wait_detached()
        viewer = self.peer().attach()
        self.assertEqual(viewer.socket.recv(1), b''); self.wait_detached()
        live = self.peer().attach()
        for _ in range(8):
            time.sleep(.45)
            self.assertEqual(live.send(3)[0], 0)
        self.assertIn('attached', self.run_host('status').stdout)
        self.end(pid)

    def test_bad_magic_lengths_flags_and_malformed_argv_are_bounded(self):
        pid, _, _ = self.app()
        for magic, flags, length in [(b'BAD1', 0, 0), (b'WR01', 1, 0), (b'WR01', 0, 65537)]:
            peer = self.peer()
            peer.socket.sendall(HEADER.pack(magic, 1, flags, length, 0, peer.generation, ZERO))
            self.assertEqual(response(peer.socket)[1][0], 6)
            self.assertEqual(peer.socket.recv(1), b'')
        for body in [b'', struct.pack('!I', 65), struct.pack('!II', 1, 100), struct.pack('!II', 1, 1) + b'\0']:
            self.assertEqual(self.peer().send(4, body)[0], 6)
        self.assertIn('detached', self.run_host('status').stdout)
        self.end(pid)

    def test_exec_argv_failure_and_new_app_after_last_exit(self):
        pid, app, _ = self.app()
        other = self.root / 'other.log'
        values = ('two words', '; touch SENTINEL', '$HOME', '', 'line\nbreak')
        result = self.run_host('exec', '--', CLIENT, str(other), '2', 'none', *values)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.wait(lambda: other.exists() and 'KEYBOARD enter' in other.read_text())
        for index, value in enumerate(values, 4):
            self.assertIn(f'ARG {index} {value.encode().hex()}\n', other.read_text())
        self.assertEqual(self.run_host('exec', '--', '/missing-app').returncode, 1)
        self.assertFalse((self.root / 'SENTINEL').exists())
        for child in self.children(pid):
            os.kill(child, signal.SIGTERM)
        self.wait(lambda: not self.children(pid))
        self.assertIn('detached', self.run_host('status').stdout)
        self.assertEqual(self.run_host('exec', '--', CLIENT, str(self.root / 'new.log'), '1', 'none').returncode, 0)
        self.assertNotIn(app, self.children(pid))
        self.end(pid)

    def test_repeated_reconnect_preserves_real_app_pid_and_counter(self):
        pid, app, _ = self.app()
        for count in range(1, 6):
            peer = self.peer().attach(); self.key(peer); self.key(peer, 0)
            self.wait(lambda: f'COUNTER {count} pid={app}' in self.log())
            self.assertEqual(peer.send(6)[0], 0); peer.close(); self.wait_detached()
            self.assertEqual(self.children(pid), [app])
        self.end(pid)

    def test_cli_default_connect_proxy_eof_death_and_stop(self):
        pid, app, _ = self.app()
        process = subprocess.Popen([BINARY], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.launchers.append(process)
        greeting = line(process.stdout)
        generation = bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})', greeting)[1].decode())
        lease = bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})', greeting)[1].decode())
        process.stdin.write(frame(7, generation, lease, struct.pack('!III', 1, 30, 1))); process.stdin.flush()
        self.assertEqual(exact(process.stdout,8), b'\x1b[=1s\x1b[c')
        self.wait(lambda: f'COUNTER 1 pid={app}' in self.log())
        process.kill(); process.wait(timeout=3); process.stdin.close(); process.stderr.close()
        self.wait_detached()
        next_process = subprocess.Popen([BINARY, 'attach'], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.launchers.append(next_process)
        self.assertIn(b'lease=', line(next_process.stdout))
        next_process.stdin.close(); self.assertEqual(next_process.wait(timeout=3), 0)
        self.wait_detached()
        self.assertEqual(self.children(pid), [app])
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)
        self.assertEqual(self.run_host('stop').returncode, 0)

    def test_cli_connect_creates_once_and_terminal_interrupt_requests_stop(self):
        process = subprocess.Popen([BINARY, 'connect', '--', CLIENT, str(self.root / 'app.log'), '1', 'none'],
                                   env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.launchers.append(process)
        self.assertIn(b'lease=', line(process.stdout))
        self.wait(lambda: bool(self.children(os.getpid())))
        status = self.run_host('status'); pid = int(re.search(r'pid=(\d+)', status.stdout)[1]); self.pids.add(pid)
        process.send_signal(signal.SIGINT)
        self.assertEqual(process.wait(timeout=5), 0)
        process.stdin.close()
        self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)
        self.assertIn('absent', self.run_host('status').stdout)

    def test_real_relay_silent_open_stdin_and_partial_record_expire(self):
        pid, app, _ = self.app()
        for partial in (False, True):
            process = subprocess.Popen([BINARY, 'attach'], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            self.launchers.append(process)
            greeting = line(process.stdout)
            if partial:
                generation = bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})', greeting)[1].decode())
                lease = bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})', greeting)[1].decode())
                process.stdin.write(frame(7, generation, lease, struct.pack('!III', 1, 30, 1))[:53]); process.stdin.flush()
            self.assertEqual(process.wait(timeout=5), 7 if partial else 0)
            process.stdin.close(); self.wait_detached()
            self.assertEqual(self.children(pid), [app])
        self.assertNotIn('COUNTER', self.log())
        self.end(pid)

    def test_delayed_old_relay_interrupt_cannot_stop_new_generation(self):
        pid, _, _ = self.app()
        process = subprocess.Popen([BINARY, 'attach'], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.launchers.append(process); self.assertIn(b'lease=', line(process.stdout))
        process.send_signal(signal.SIGSTOP)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertEqual(os.waitpid(pid, 0)[1], 0); self.pids.remove(pid)
        new_pid, new_status = self.start()
        process.send_signal(signal.SIGINT); process.send_signal(signal.SIGCONT)
        self.assertEqual(process.wait(timeout=3), 8)
        process.stdin.close()
        self.assertEqual(self.run_host('status').stdout, new_status)
        self.end(new_pid)

    def test_nonreading_viewer_backpressure_does_not_block_control_or_hold_lease(self):
        pid, app, _ = self.app(); peer = self.peer().attach()
        peer.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        peer.socket.settimeout(1)
        flood = frame(3, peer.generation, peer.lease) * 10000
        def send_flood():
            try:
                peer.socket.sendall(flood)
            except (TimeoutError, BrokenPipeError, ConnectionResetError):
                pass
        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            future = pool.submit(send_flood)
            self.assertIn(f'pid={pid}', self.run_host('status').stdout)
            future.result(timeout=3)
        self.wait_detached()
        self.assertEqual(self.children(pid), [app])
        self.assertEqual(self.peer().attach().send(3)[0], 0)
        self.end(pid)


if __name__ == '__main__':
    unittest.main(verbosity=2)
