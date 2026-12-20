# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded local process/socket ownership tests; run in a private /tmp mount."""
import ctypes
import fcntl
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import time
import unittest

# Never operate on a real account runtime when invoked outside tools/check.
parent_namespace = os.environ.get('PLAN_B_REMOTE_TEST_PARENT_PID_NS')
if not parent_namespace or os.readlink('/proc/self/ns/pid') == parent_namespace or not any(
        line.split()[4] == '/tmp' and ' - tmpfs ' in line
        for line in Path('/proc/self/mountinfo').read_text().splitlines()):
    raise SystemExit('owner checks require tools/check owner private PID namespace and /tmp mount')

BUILD = Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
BINARY = BUILD / 'host/plan-b-remote-host'
CLIENT = BUILD / 'host/windows-client'
# Adopt detached grandchildren, so cleanup observes exit and reaps each owner.
assert ctypes.CDLL(None, use_errno=True).prctl(36, 1, 0, 0, 0) == 0


class Owner(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix='owner-', dir='/tmp'))
        self.env = dict(os.environ, XDG_RUNTIME_DIR=str(self.root))
        self.path = Path(f'/tmp/plan-b-remote-{os.getuid()}')
        self.pids = set()
        self.launchers = []

    def wait(self, condition, seconds=5):
        deadline = time.monotonic() + seconds
        while not condition():
            if time.monotonic() > deadline:
                self.fail('bounded observation expired')
            time.sleep(.005)

    def children(self, pid):
        try:
            return [int(p) for p in Path(f'/proc/{pid}/task/{pid}/children').read_text().split()]
        except FileNotFoundError:
            return []

    def tearDown(self):
        # All owned launchers and owners settle even after an assertion fails.
        self.pids.update(self.children(os.getpid()))
        for process in self.launchers:
            self.pids.update(self.children(process.pid))
            if process.poll() is None:
                process.kill()
            process.wait(timeout=3)
            if process.stdout:
                process.stdout.close()
        for pid in self.pids:
            try:
                os.kill(pid, signal.SIGCONT)
                os.kill(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        deadline = time.monotonic() + 3
        pending = set(self.pids)
        while pending and time.monotonic() < deadline:
            for pid in list(pending):
                try:
                    result = os.waitpid(pid, os.WNOHANG)
                    if result[0]:
                        pending.remove(pid)
                except ChildProcessError:
                    pending.remove(pid)
            time.sleep(.005)
        for pid in pending:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
        evidence = BUILD / 'owner-evidence' / self._testMethodName
        evidence.mkdir(parents=True, exist_ok=True)
        for source in self.path.glob('*'):
            if source.is_file() and not source.is_socket():
                shutil.copyfile(source, evidence / source.name)
        (evidence / 'cleanup.txt').write_text(f'owners={sorted(self.pids)} pending=0 launchers={len(self.launchers)}\n')
        shutil.rmtree(self.root)
        shutil.rmtree(self.path, ignore_errors=True)

    def run_host(self, *args, env=None):
        result = subprocess.run([BINARY, *args], env=env or self.env, capture_output=True,
                                text=True, timeout=10)
        return result

    def start(self, *program):
        result = self.run_host('start', '--', *(program or ('/bin/sleep', '600')))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('detached instance=', result.stdout)
        pid = int(re.search(r'pid=(\d+)', result.stdout)[1])
        self.pids.add(pid)
        return pid, result.stdout

    def end(self, pid):
        os.kill(pid, signal.SIGTERM)
        self.assertEqual(os.waitpid(pid, 0)[1], 0)
        self.pids.remove(pid)
        self.assertFalse((self.path / 'control').exists())
        self.assertFalse((self.path / 'plan-b-remote-0').exists())

    def launch_paused(self):
        # A diagnostic timer withholds the offer while dispatch stays live.
        process = subprocess.Popen([BINARY, 'start', '--test-start-delay-ms', '60000',
                                    '--', '/bin/sleep', '600'], env=self.env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.launchers.append(process)
        self.wait(lambda: bool(self.children(process.pid)))
        pid = self.children(process.pid)[0]
        self.pids.add(pid)
        self.wait(lambda: (self.path / 'plan-b-remote-0').exists())
        return process, pid

    def test_racing_creation_has_one_owner_socket_app_and_generation(self):
        self.env['WLR_XWAYLAND'] = '/absent-Xwayland'
        processes = [subprocess.Popen([BINARY, 'start', '--', CLIENT, str(self.root / 'app.log'), '1', 'none'],
                     env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) for _ in range(12)]
        self.launchers.extend(processes)
        outputs = []
        diagnostics = []
        for process in processes:
            text, error = process.communicate(timeout=10)
            self.assertEqual(process.returncode, 0, error)
            outputs.append(text)
            if error:
                diagnostics.append(error)
        self.assertEqual(len(diagnostics), 1, diagnostics)
        self.assertIn('Xwayland executable not found', diagnostics[0])
        self.assertEqual(len(set(outputs)), 1, outputs)
        pid = int(re.search(r'pid=(\d+)', outputs[0])[1]); self.pids.add(pid)
        self.wait(lambda: (self.root / 'app.log').exists())
        self.assertEqual(len(self.children(pid)), 1)
        self.assertEqual((self.root / 'app.log').read_text().count('inherited=0 null_stdio=1'), 1)
        self.assertEqual(self.run_host('status').stdout, outputs[0])
        self.end(pid)

    def test_detached_descriptors_session_lock_and_repeated_start(self):
        sentinel = self.root / 'ssh-descriptor'
        with sentinel.open('w') as stream:
            result = subprocess.run([BINARY, 'start', '--', '/bin/sleep', '600'], env=self.env,
                                    pass_fds=(stream.fileno(),), capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        pid = int(re.search(r'pid=(\d+)', result.stdout)[1]); self.pids.add(pid)
        self.assertEqual(os.getsid(pid), pid)
        stat = Path(f'/proc/{pid}/stat').read_text().split()
        self.assertEqual(stat[6], '0')  # no controlling terminal
        links = [os.readlink(fd) for fd in Path(f'/proc/{pid}/fd').iterdir()]
        self.assertNotIn(str(sentinel), links)
        self.assertEqual(os.readlink(f'/proc/{pid}/fd/0'), '/dev/null')
        self.assertEqual(os.readlink(f'/proc/{pid}/fd/1'), str(self.path / 'owner.log'))
        child = self.children(pid)[0]
        self.assertEqual(len(list(Path(f'/proc/{child}/fd').iterdir())), 3)
        inode = (self.path / 'owner.lock').stat().st_ino
        self.assertEqual(self.run_host('start').stdout, result.stdout)
        self.end(pid)
        pid2, output = self.start()
        self.assertNotEqual(output, result.stdout)
        self.assertEqual((self.path / 'owner.lock').stat().st_ino, inode)
        self.end(pid2)

    def test_missing_runtime_uses_private_stable_fallback(self):
        pid, output = self.start()
        self.env.pop('XDG_RUNTIME_DIR')
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o700)
        self.assertEqual(self.run_host('status').stdout, output)
        self.end(pid)

    def test_unsafe_runtime_symlinks_modes_and_long_paths_fail_closed(self):
        for mode in (0o755, 0o777):
            self.root.chmod(mode)
            self.assertNotEqual(self.run_host('start').returncode, 0)
        self.root.chmod(0o700)
        link = self.root / 'link'; link.symlink_to(self.root, target_is_directory=True)
        env = dict(self.env, XDG_RUNTIME_DIR=str(link))
        self.assertNotEqual(self.run_host('start', env=env).returncode, 0)
        env['XDG_RUNTIME_DIR'] = '/tmp/' + 'a' * 110
        self.assertNotEqual(self.run_host('start', env=env).returncode, 0)
        self.assertFalse(self.path.exists())

    def test_unsafe_lock_and_endpoints_fail_closed(self):
        self.path.mkdir(mode=0o700)
        target = self.root / 'unrelated'; target.write_text('preserve')
        lock = self.path / 'owner.lock'; lock.symlink_to(target)
        self.assertNotEqual(self.run_host('start').returncode, 0)
        lock.unlink()
        endpoint = self.path / 'control'; endpoint.symlink_to(target)
        self.assertNotEqual(self.run_host('start', '--', '/bin/sleep', '600').returncode, 0)
        self.assertTrue(endpoint.is_symlink())
        self.assertEqual(target.read_text(), 'preserve')

    def test_stale_socket_recovery_requires_lock_and_new_instance(self):
        self.path.mkdir(mode=0o700)
        stale = socket.socket(socket.AF_UNIX); stale.bind(str(self.path / 'control')); stale.close()
        (self.path / 'control').chmod(0o600)
        pid, _ = self.start()
        inode = (self.path / 'control').stat().st_ino
        self.run_host('start')
        self.assertEqual((self.path / 'control').stat().st_ino, inode)
        self.end(pid)

    def test_start_retries_a_transient_discovery_lock(self):
        self.path.mkdir(mode=0o700)
        with (self.path / 'owner.lock').open('w') as lock:
            os.fchmod(lock.fileno(), 0o600)
            fcntl.flock(lock, fcntl.LOCK_EX)
            process = subprocess.Popen([BINARY, 'start', '--', '/bin/sleep', '600'],
                                       env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            self.launchers.append(process)
            self.assertIn('starting', self.run_host('status').stdout)
            self.assertIsNone(process.poll())
            fcntl.flock(lock, fcntl.LOCK_UN)
            text = process.communicate(timeout=10)[0]
        self.assertEqual(process.returncode, 0, text)
        pid = int(re.search(r'pid=(\d+)', text)[1]); self.pids.add(pid)
        self.end(pid)

    def test_unresponsive_or_unsafe_endpoint_is_error_not_starting(self):
        self.path.mkdir(mode=0o700)
        with (self.path / 'owner.lock').open('w') as lock:
            os.fchmod(lock.fileno(), 0o600)
            fcntl.flock(lock, fcntl.LOCK_EX)
            endpoint = self.path / 'control'
            endpoint.symlink_to(self.root)
            self.assertNotEqual(self.run_host('status').returncode, 0)
            endpoint.unlink()
            with socket.socket(socket.AF_UNIX) as silent:
                silent.bind(str(endpoint)); endpoint.chmod(0o600); silent.listen()
                before = time.monotonic()
                result = self.run_host('start')
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('unresponsive', result.stderr)
                self.assertLess(time.monotonic() - before, 2)

    def test_status_race_does_not_prevent_creation(self):
        statuses = [subprocess.Popen([BINARY, 'status'], env=self.env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True) for _ in range(20)]
        self.launchers.extend(statuses)
        pid, _ = self.start()
        for process in statuses:
            text = process.communicate(timeout=10)[0]
            self.assertEqual(process.returncode, 0, text)
            self.assertRegex(text, 'absent|starting|detached')
        self.end(pid)

    def test_stale_socket_during_held_startup_lock_is_retried(self):
        self.path.mkdir(mode=0o700)
        stale = socket.socket(socket.AF_UNIX); stale.bind(str(self.path / 'control')); stale.close()
        (self.path / 'control').chmod(0o600)
        with (self.path / 'owner.lock').open('w') as lock:
            os.fchmod(lock.fileno(), 0o600)
            fcntl.flock(lock, fcntl.LOCK_EX)
            process = subprocess.Popen([BINARY, 'start', '--', '/bin/sleep', '600'],
                                       env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            self.launchers.append(process)
            try:
                with self.assertRaises(subprocess.TimeoutExpired):
                    process.communicate(timeout=.1)
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            text = process.communicate(timeout=10)[0]
        self.assertEqual(process.returncode, 0, text)
        pid = int(re.search(r'pid=(\d+)', text)[1]); self.pids.add(pid)
        self.end(pid)

    def test_stale_socket_with_twelve_simultaneous_starts(self):
        # An explicit opt-out must keep even the creating launcher quiet.
        self.env['PLAN_B_REMOTE_XWAYLAND'] = '0'
        self.path.mkdir(mode=0o700)
        for _ in range(8):
            stale = socket.socket(socket.AF_UNIX); stale.bind(str(self.path / 'control')); stale.close()
            (self.path / 'control').chmod(0o600)
            processes = [subprocess.Popen([BINARY, 'start', '--', '/bin/sleep', '600'], env=self.env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) for _ in range(12)]
            self.launchers.extend(processes)
            outputs = []
            for process in processes:
                text = process.communicate(timeout=10)[0]
                self.assertEqual(process.returncode, 0, text)
                outputs.append(text)
            self.assertEqual(len(set(outputs)), 1, outputs)
            pid = int(re.search(r'pid=(\d+)', outputs[0])[1]); self.pids.add(pid)
            self.assertEqual(len(self.children(pid)), 1)
            self.end(pid)

    def test_initial_exec_failure_withholds_ready_and_allows_restart(self):
        self.assertNotEqual(self.run_host('start', '--', '/missing-executable').returncode, 0)
        self.assertIn('absent', self.run_host('status').stdout)
        self.assertFalse((self.path / 'control').exists())
        self.assertFalse((self.path / 'plan-b-remote-0').exists())
        pid, _ = self.start(); self.end(pid)

    def test_dying_launcher_aborts_unpublished_owner(self):
        process, pid = self.launch_paused()
        self.assertIn('starting', self.run_host('status').stdout)
        process.kill(); process.wait(timeout=3)
        self.wait(lambda: not (self.path / 'control').exists())
        os.waitpid(pid, 0); self.pids.remove(pid)
        self.assertIn('absent', self.run_host('status').stdout)

    def test_slow_readiness_times_out_and_transients_settle(self):
        process, pid = self.launch_paused()
        self.assertIn('starting', self.run_host('status').stdout)
        self.assertNotEqual(process.wait(timeout=9), 0)
        self.assertFalse(Path(f'/proc/{pid}').exists())
        self.pids.remove(pid)
        self.assertFalse((self.path / 'control').exists())
        self.assertIn('absent', self.run_host('status').stdout)


if __name__ == '__main__':
    unittest.main(verbosity=2)
