# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Observe clean/forced owner exit and owned child cleanup in private namespaces."""
import json
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import unittest
import owner
import relay

BINARY, BUILD, CLIENT = owner.BINARY, owner.BUILD, owner.CLIENT
PROCESS = BUILD / 'host/process-client'


class Signals(unittest.TestCase):
    children = owner.Owner.children
    wait = owner.Owner.wait
    run_host = owner.Owner.run_host
    start = owner.Owner.start
    app = relay.Relay.app
    log = relay.Relay.log
    key = relay.Relay.key
    peer = relay.Relay.peer
    wait_detached = relay.Relay.wait_detached

    def setUp(self):
        owner.Owner.setUp(self)
        self.observed = []

    def tearDown(self):
        evidence = BUILD / 'signals-evidence' / self._testMethodName
        evidence.mkdir(parents=True, exist_ok=True)
        (evidence / 'observations.json').write_text(json.dumps(self.observed, indent=2) + '\n')
        if self.path.is_dir():
            for path in self.root.iterdir():
                if path.is_file() and not path.is_symlink():
                    shutil.copyfile(path, self.path / ('fixture-' + path.name))
            (self.path / 'observations.json').write_text(json.dumps(self.observed, indent=2) + '\n')
        for process in self.launchers:
            for stream in (process.stdin, process.stderr):
                if stream and not stream.closed:
                    stream.close()
        owner.Owner.tearDown(self)

    def owner_log(self):
        path = self.path / 'owner.log'
        return path.read_text() if path.exists() else ''

    def process_app(self, mode):
        report = self.root / 'process.log'
        pid, ready = self.start(PROCESS, str(report), mode)
        expected = {'PARENT', 'ORPHAN', 'GRANDCHILD'} if mode == 'tree' else {'PARENT', 'ORPHAN'} if mode == 'orphan' else {'STUBBORN'}
        def roles():
            return dict(re.findall(r'^(\w+) pid=(\d+) parent=\d+$', report.read_text(), re.M)) if report.exists() else {}
        self.wait(lambda: expected <= roles().keys())
        observed = roles()
        pids = [int(observed[role]) for role in sorted(expected)]
        self.assertEqual(len(set(pids)), len(expected))
        self.observed.append({'fixture': report.read_text(), 'owner': pid, 'ready': ready})
        return pid, pids, ready

    def outcome(self, ready):
        generation = bytes.fromhex(re.search(r'instance=([0-9a-f]{32})', ready)[1])
        path = self.path / 'outcomes'
        if not path.exists():
            return None
        data = path.read_bytes(); self.assertEqual(data[:4], b'WRE1')
        count = struct.unpack_from('!I', data, 4)[0]
        self.assertLessEqual(count, 16); self.assertEqual(len(data), 8 + count * 20)
        for offset in range(8, len(data), 20):
            if data[offset:offset + 16] == generation:
                return struct.unpack_from('!I', data, offset + 16)[0]
        return None

    def settled(self, pid, apps, ready, status=0):
        _, result = os.waitpid(pid, 0)
        self.pids.remove(pid)
        self.assertEqual(os.waitstatus_to_exitcode(result), status)
        self.assertFalse((self.path / 'control').exists())
        self.assertFalse((self.path / 'plan-b-remote-0').exists())
        self.assertFalse((self.path / 'plan-b-remote-0.lock').exists())
        self.assertIn('absent', self.run_host('status').stdout)
        for app in apps:
            self.assertFalse(Path(f'/proc/{app}').exists(), f'child not reaped: {app}')
        self.assertEqual(self.outcome(ready), 0)
        self.observed.append({'owner': pid, 'exit': status, 'apps': apps, 'remaining': 0, 'outcome': 0})

    def test_owner_sigint_detached_closes_real_wayland_app_and_endpoints(self):
        pid, app, ready = self.app()
        os.kill(pid, signal.SIGINT)
        self.settled(pid, [app], ready)
        self.assertIn('SHUTDOWN reason=130', self.owner_log())

    def test_owner_sigterm_attached_closes_viewer_and_real_app(self):
        pid, app, ready = self.app(); peer = self.peer().attach()
        os.kill(pid, signal.SIGTERM)
        self.assertEqual(peer.socket.recv(1), b'')
        self.settled(pid, [app], ready)
        self.assertIn('SHUTDOWN reason=143', self.owner_log())

    def test_physical_control_c_is_delivered_to_app_without_stopping_owner(self):
        pid, app, ready = self.app(); peer = self.peer().attach()
        for key, pressed in ((29, 1), (46, 1), (46, 0), (29, 0)):
            self.key(peer, pressed, key)
        self.wait(lambda: 'KEY 46 0' in self.log())
        self.assertIn('attached', self.run_host('status').stdout)
        self.assertEqual(self.children(pid), [app])
        os.kill(pid, signal.SIGTERM); self.settled(pid, [app], ready)

    def test_viewer_quit_and_independent_stop_attached_and_detached(self):
        for kind in ('quit', 'attached-stop', 'detached-stop'):
            pid, app, ready = self.app()
            if kind != 'detached-stop':
                peer = self.peer().attach()
            if kind == 'quit':
                self.assertEqual(peer.send(8)[0], 0)
            else:
                self.assertEqual(self.run_host('stop').returncode, 0)
            self.settled(pid, [app], ready)
            (self.root / 'app.log').unlink()

    def test_term_and_kill_just_relay_preserve_app_and_counter(self):
        pid, app, ready = self.app()
        for counter, number in enumerate((signal.SIGTERM, signal.SIGKILL), 1):
            process = subprocess.Popen([BINARY, 'attach'], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            self.launchers.append(process); self.assertIn(b'lease=', relay.line(process.stdout))
            process.send_signal(number)
            self.assertEqual(process.wait(timeout=3), -number); process.stdin.close()
            self.wait_detached()
            peer = self.peer().attach(); self.key(peer); self.key(peer, 0)
            self.wait(lambda: f'COUNTER {counter} pid={app}' in self.log())
            self.assertEqual(peer.send(6)[0], 0); peer.close(); self.wait_detached()
            self.assertEqual(self.children(pid), [app])
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.settled(pid, [app], ready)

    def test_stubborn_child_escalates_and_status_reports_stopping(self):
        pid, apps, ready = self.process_app('ignore')
        process = subprocess.Popen([BINARY, 'stop'], env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.launchers.append(process)
        self.wait(lambda: f'APP_SIGNAL pid={apps[0]} signal=15' in self.owner_log())
        self.assertTrue(Path(f'/proc/{apps[0]}').exists())
        self.assertIn('stopping', self.run_host('status').stdout)
        self.assertNotEqual(self.run_host('exec', '--', '/bin/true').returncode, 0)
        self.assertNotEqual(self.run_host('attach').returncode, 0)
        self.assertEqual(process.wait(timeout=5), 0)
        self.settled(pid, apps, ready)
        self.assertIn('signal=9', self.owner_log())

    def test_descendants_in_new_sessions_are_adopted_escalated_and_reaped(self):
        pid, apps, ready = self.process_app('tree')
        before = time.monotonic()
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertLess(time.monotonic() - before, 2.5)
        self.settled(pid, apps, ready)
        self.assertIn('adopted=2 tracking_failed=0', self.owner_log())

    def test_orphaned_application_descendant_remains_owned_until_shutdown(self):
        pid, apps, ready = self.process_app('orphan')
        self.wait(lambda: 'ADOPT pid=' in self.owner_log())
        self.assertIn('detached', self.run_host('status').stdout)
        self.assertEqual(len(self.children(pid)), 1)
        os.kill(pid, signal.SIGTERM)
        self.settled(pid, apps, ready)

    def test_application_forced_disconnect_leaves_empty_desktop_running(self):
        pid, app, ready = self.app()
        os.kill(app, signal.SIGKILL)
        self.wait(lambda: not self.children(pid))
        self.assertIn('detached', self.run_host('status').stdout)
        self.assertEqual(self.run_host('exec', '--', CLIENT, str(self.root / 'next.log'), '1', 'none').returncode, 0)
        apps = self.children(pid)
        self.assertEqual(len(apps), 1); self.assertNotEqual(apps, [app])
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.settled(pid, apps, ready)

    def test_sigkill_owner_stale_pid_metadata_never_signals_unrelated_process(self):
        pid, ready = self.start('/bin/sleep', '600'); child = self.children(pid)[0]
        sentinel = subprocess.Popen(['/bin/sleep', '600']); self.launchers.append(sentinel)
        (self.path / 'pid').write_text(str(sentinel.pid))
        old_inode = (self.path / 'owner.lock').stat().st_ino
        old_control = (self.path / 'control').stat().st_ino
        os.kill(pid, signal.SIGKILL)
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), -9); self.pids.remove(pid)
        self.assertIsNone(self.outcome(ready))
        self.assertIn('absent', self.run_host('status').stdout)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.assertTrue((self.path / 'control').exists())
        self.assertTrue(Path(f'/proc/{child}').exists()); self.assertIsNone(sentinel.poll())
        new_pid, new_ready = self.start()
        self.assertNotEqual(new_ready, ready)
        self.assertEqual((self.path / 'owner.lock').stat().st_ino, old_inode)
        self.assertNotEqual((self.path / 'control').stat().st_ino, old_control)
        new_app = self.children(new_pid)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.settled(new_pid, new_app, new_ready)
        self.assertTrue(Path(f'/proc/{child}').exists()); self.assertIsNone(sentinel.poll())
        self.observed.append({'forcedOwner': pid, 'survivingOldApp': child, 'unrelatedSentinel': sentinel.pid})

    def test_sigkill_attached_owner_disconnects_wayland_and_restart_is_new_desktop(self):
        pid, app, ready = self.app(); peer = self.peer().attach()
        os.kill(pid, signal.SIGKILL)
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), -9); self.pids.remove(pid)
        self.assertEqual(peer.socket.recv(1), b'')
        self.wait(lambda: Path(f'/proc/{app}/stat').read_text().split()[2] == 'Z')
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(app, 0)[1]), 4)
        self.assertIsNone(self.outcome(ready)); self.assertIn('absent', self.run_host('status').stdout)
        shutil.copyfile(self.root / 'app.log', self.path / 'forced-app.log')
        (self.root / 'app.log').unlink()
        new_pid, new_app, new_ready = self.app()
        self.assertNotEqual(new_ready, ready); self.assertNotEqual(new_app, app)
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.settled(new_pid, [new_app], new_ready)

    def test_forced_owner_death_during_pending_stop_returns_interrupted(self):
        pid, apps, ready = self.process_app('ignore')
        process = subprocess.Popen([BINARY, 'stop'], env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.launchers.append(process)
        self.wait(lambda: f'APP_SIGNAL pid={apps[0]} signal=15' in self.owner_log())
        os.kill(pid, signal.SIGKILL)
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), -9); self.pids.remove(pid)
        self.assertEqual(process.wait(timeout=5), 8)
        self.assertIsNone(self.outcome(ready))
        self.assertTrue(Path(f'/proc/{apps[0]}').exists())
        self.assertEqual(self.run_host('stop').returncode, 0)
        self.observed.append({'forcedOwner': pid, 'pendingStopExit': 8, 'survivingOldApp': apps})

    def test_forced_owner_death_during_viewer_quit_returns_interrupted(self):
        pid, apps, ready = self.process_app('ignore')
        process = subprocess.Popen([BINARY, 'attach'], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.launchers.append(process); self.assertIn(b'lease=', relay.line(process.stdout))
        process.send_signal(signal.SIGINT)
        self.wait(lambda: f'APP_SIGNAL pid={apps[0]} signal=15' in self.owner_log())
        os.kill(pid, signal.SIGKILL)
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), -9); self.pids.remove(pid)
        self.assertEqual(process.wait(timeout=5), 8); process.stdin.close()
        self.assertIsNone(self.outcome(ready))
        self.observed.append({'forcedOwner': pid, 'viewerQuitExit': 8, 'survivingOldApp': apps})

    def test_daemon_without_proc_refuses_creation_and_foreground_remains_supported(self):
        # A separate private mount intentionally omits proc. The foreground
        # desktop has an existing compatibility path; a persistent owner may
        # not claim descendant ownership without its kernel child list.
        script = '''
import json, os, select, signal, subprocess, sys, time
from pathlib import Path
binary = sys.argv[1]
version = subprocess.run([binary, '--version'], capture_output=True, text=True, timeout=3)
start = subprocess.run([binary, 'start', '--', '/bin/sleep', '600'], capture_output=True, text=True, timeout=5)
runtime = Path('/tmp') / ('plan-b-remote-' + str(os.getuid()))
log = (runtime / 'owner.log').read_text()
status = subprocess.run([binary, 'status'], capture_output=True, text=True, timeout=3)
foreground_runtime = Path('/tmp/foreground'); foreground_runtime.mkdir(mode=0o700)
foreground = subprocess.Popen([binary, '--desktop', '--', '/bin/sleep', '600'],
    env=dict(os.environ, XDG_RUNTIME_DIR=str(foreground_runtime)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
lines = b''; ready = False; deadline = time.monotonic() + 3
try:
    while time.monotonic() < deadline and foreground.poll() is None:
        if select.select([foreground.stdout], [], [], .1)[0]:
            value = os.read(foreground.stdout.fileno(), 4096)
            lines += value
            if b'READY ' in lines:
                ready = True; break
finally:
    if foreground.poll() is None:
        foreground.send_signal(signal.SIGTERM)
    try:
        tail = foreground.communicate(timeout=3)[0]
    except subprocess.TimeoutExpired:
        foreground.kill(); tail = foreground.communicate(timeout=3)[0]
print(json.dumps({'versionExit': version.returncode, 'version': version.stdout,
    'startExit': start.returncode, 'ownerLog': log, 'statusExit': status.returncode,
    'status': status.stdout, 'foregroundReady': ready, 'foregroundExit': foreground.returncode,
    'foregroundLog': (lines + tail).decode()}))
'''
        result = subprocess.run(['bwrap', '--unshare-user', '--unshare-ipc', '--unshare-net', '--unshare-uts',
            '--unshare-pid', '--die-with-parent', '--new-session', '--ro-bind', '/', '/',
            '--tmpfs', '/tmp', '--tmpfs', '/proc', '--dev', '/dev', '--tmpfs', '/dev/shm',
            '--', sys.executable, '-c', script, BINARY],
            env={**self.env, 'XDG_RUNTIME_DIR': ''}, capture_output=True, text=True, timeout=12)
        self.assertEqual(result.returncode, 0, result.stderr)
        evidence = json.loads(result.stdout)
        self.assertEqual(evidence['versionExit'], 0); self.assertIn('wlroots=0.20.3', evidence['version'])
        self.assertEqual(evidence['startExit'], 1)
        self.assertIn('owner requires proc child ownership tracking', evidence['ownerLog'])
        self.assertNotIn('READY ', evidence['ownerLog'])
        self.assertEqual(evidence['statusExit'], 0); self.assertIn('absent', evidence['status'])
        self.assertTrue(evidence['foregroundReady'], evidence['foregroundLog'])
        self.assertEqual(evidence['foregroundExit'], 0, evidence['foregroundLog'])
        self.observed.append(evidence)


if __name__ == '__main__':
    unittest.main(verbosity=2)
