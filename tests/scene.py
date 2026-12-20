# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real wl_shm/xdg-shell connections and independent committed RGB oracle."""
import os
from pathlib import Path
import signal
import shutil
import subprocess
import tempfile
import time
import unittest

BUILD = Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
BINARY = BUILD / 'host/plan-b-remote-host'
CLIENT = BUILD / 'host/scene-client'


def isolated(binary, root, *args):
    # Match the L1 runtime: private writable SHM and no display/assets/devices.
    return ['bwrap', '--unshare-user', '--unshare-ipc', '--unshare-net', '--unshare-uts',
            '--die-with-parent', '--new-session',
            '--ro-bind', str(binary), '/binary', '--tmpfs', '/tmp',
            '--dir', '/dev', '--tmpfs', '/dev/shm', '--bind', str(root), str(root),
            '--', '/binary', *args]


class Scene(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='plan-b-remote-scene-', dir='/tmp')
        self.root = Path(self.directory.name)
        self.env = {'XDG_RUNTIME_DIR': str(self.root), 'WAYLAND_DISPLAY': 'plan-b-remote-0',
                    'PATH': '/usr/bin:/bin', 'DISPLAY': ':invalid'}
        self.processes = []
        self.host_pid = None

    def tearDown(self):
        if self.host_pid is not None:
            try:
                os.kill(self.host_pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        for process in reversed(self.processes):
            if process.poll() is None:
                process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=3)
            if process.stdout:
                process.stdout.close()
        evidence = BUILD / 'scene-evidence'
        evidence.mkdir(exist_ok=True)
        retained = Path(tempfile.mkdtemp(prefix=self._testMethodName + '-', dir=evidence))
        shutil.copytree(self.root, retained, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('plan-b-remote-0', 'plan-b-remote-0.lock'))
        print('retained scene evidence:', retained, flush=True)
        self.directory.cleanup()

    def start(self, *args):
        self.log = (self.root / 'host.log').open('w+')
        self.addCleanup(self.log.close)
        process = subprocess.Popen(isolated(BINARY, self.root, '--desktop', *args), env=self.env,
                                   stdout=self.log, stderr=subprocess.STDOUT)
        self.processes.append(process)
        self.wait_for(lambda: 'READY ' in self.read_log() or process.poll() is not None)
        self.assertIsNone(process.poll(), self.read_log())
        self.assertIn('READY wayland=plan-b-remote-0 size=1280x720 scale=1 outputs=1', self.read_log())
        self.host_pid = int(self.read_log().split(' pid=')[1].splitlines()[0])
        return process

    def read_log(self):
        return (self.root / 'host.log').read_text()

    def wait_for(self, condition):
        deadline = time.monotonic() + 5
        while not condition():
            if time.monotonic() > deadline:
                self.fail('bounded observation expired: ' + self.read_log())
            time.sleep(0.01)

    def stop(self, process, sig=signal.SIGTERM):
        os.kill(self.host_pid, sig)
        self.assertEqual(process.wait(timeout=5), 0, self.read_log())
        self.host_pid = None
        self.assertFalse((self.root / 'plan-b-remote-0').exists())
        self.assertFalse((self.root / 'plan-b-remote-0.lock').exists())
        self.assertIn('outputs_destroyed=1', self.read_log())
        self.assertIn('fds_before=3 fds_after=3', self.read_log())

    def test_committed_frames_callbacks_unmap_and_reconnect(self):
        snapshots = self.root / 'pixels'
        snapshots.mkdir()
        process = self.start('--snapshots', str(snapshots))
        for cycle in range(2):
            client = subprocess.run(isolated(CLIENT, self.root), env=self.env, capture_output=True,
                                    text=True, timeout=5)
            (self.root / f'client-{cycle}.log').write_text(client.stdout + client.stderr)
            self.assertEqual(client.returncode, 0, client.stdout + client.stderr)
            self.assertIn('REGISTRY compositor shm xdg-shell output=1 seat=1 subcompositor=1', client.stdout)
            self.assertIn('CONFIGURE ACK', client.stdout)
            self.assertEqual(client.stdout.count('FRAME '), 3)
            times = [int(line.split('time=')[1]) for line in client.stdout.splitlines()
                     if line.startswith('FRAME ')]
            self.assertEqual(times, sorted(times))
            self.assertIn('UNMAP DESTROY', client.stdout)
            self.wait_for(lambda: f'UNMAP count={cycle + 1}' in self.read_log())
            self.wait_for(lambda: sorted(snapshots.glob('*.ppm'))[-1].read_bytes() ==
                          b'P6\n1280 720\n255\n' + bytes.fromhex('204080') * (1280 * 720))
        # Wait for the final buffer removal to be composed before shutdown.
        header = b'P6\n1280 720\n255\n'
        background = bytes.fromhex('204080') * (1280 * 720)
        self.wait_for(lambda: sorted(snapshots.glob('*.ppm'))[-1].read_bytes() == header + background)
        self.stop(process)
        frames = [path.read_bytes() for path in sorted(snapshots.glob('*.ppm'))]
        expected = [header + background]
        for color in ('cc2200', '22cc44', '2244cc'):
            pixels = bytearray(background)
            for y in range(50, 150):
                start = (y * 1280 + 40) * 3
                pixels[start:start + 160 * 3] = bytes.fromhex(color) * 160
            expected.append(header + pixels)
        for index, frame in enumerate(frames):
            self.assertTrue(frame in expected, f'committed image {index} differs from every RGB oracle')
        for index, frame in enumerate(expected):
            self.assertTrue(frame in frames, f'RGB oracle {index} never appeared in a commit')
        # Collapse duplicate idle/background commits and assert successive colors.
        sequence = []
        for frame in frames:
            index = expected.index(frame)
            if not sequence or sequence[-1] != index:
                sequence.append(index)
        self.assertEqual(sequence, [0, 1, 2, 3, 0, 1, 2, 3, 0])
        self.assertIn('STOP maps=2 unmaps=2 destroys=2', self.read_log())
        print(f'scene observations: {len(frames)} committed images; '
              f'{len(frames) * 921600} pixels; 2 connections; 6 frame callbacks', flush=True)

    def test_failed_initialization_withholds_readiness(self):
        result = subprocess.run(isolated(BINARY, self.root, '--desktop', '--fail-init'), env=self.env,
                                capture_output=True, text=True, timeout=5)
        (self.root / 'failure.log').write_text(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('STOP maps=0', result.stdout)
        self.assertNotIn('READY ', result.stdout)
        self.assertFalse((self.root / 'plan-b-remote-0').exists())
        self.assertFalse((self.root / 'plan-b-remote-0.lock').exists())

    def test_sigint_teardown_and_private_socket_collision(self):
        process = self.start()
        result = subprocess.run(isolated(BINARY, self.root, '--desktop'), env=self.env,
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertNotIn('READY ', result.stdout)
        self.assertTrue((self.root / 'plan-b-remote-0').is_socket())
        self.stop(process, signal.SIGINT)

    def test_output_unplug(self):
        process = self.start()
        client_log = (self.root / 'client.log').open('w+')
        self.addCleanup(client_log.close)
        client = subprocess.Popen(isolated(CLIENT, self.root, '--hold'), env=self.env,
                                  stdout=client_log, stderr=subprocess.STDOUT)
        self.processes.append(client)
        self.wait_for(lambda: 'MAP count=1' in self.read_log())
        self.stop(process, signal.SIGUSR1)
        client.wait(timeout=5)
        self.assertIn('STOP maps=1 unmaps=1 destroys=1', self.read_log())

    def test_failed_first_snapshot_withholds_readiness(self):
        result = subprocess.run(isolated(BINARY, self.root, '--desktop', '--snapshots',
                                        str(self.root / 'absent')), env=self.env,
                                capture_output=True, text=True, timeout=5)
        (self.root / 'failure.log').write_text(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('STOP maps=0', result.stdout)
        self.assertNotIn('READY ', result.stdout)
        self.assertFalse((self.root / 'plan-b-remote-0').exists())

    def test_rejects_nonprivate_runtime(self):
        self.root.chmod(0o755)
        result = subprocess.run(isolated(BINARY, self.root, '--desktop'), env=self.env,
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertIn('private owner-only XDG_RUNTIME_DIR', result.stderr)
        self.assertNotIn('READY ', result.stdout)
        self.assertFalse((self.root / 'plan-b-remote-0').exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
