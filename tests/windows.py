# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise actual xdg-shell requests, seat focus and isolated direct launches."""
import os
from pathlib import Path
import signal
import subprocess
import unittest
import scene

BINARY, BUILD = scene.BINARY, scene.BUILD

CLIENT = BUILD / 'host/windows-client'
HEADER = b'P6\n1280 720\n255\n'


def oracle(windows, cursor=None, font=1):
    rgb = bytearray(bytes.fromhex('204080') * (1280 * 720))
    for color, x, y, width, height, popup in windows:
        value = bytes.fromhex('cc2200' if color == 1 else '22cc44')
        for row in range(y, y + height):
            rgb[(row * 1280 + x) * 3:(row * 1280 + x + width) * 3] = value * width
        glyph = ('010', '101', '111', '101', '101') if color == 1 else ('110', '101', '110', '101', '110')
        for gy, line in enumerate(glyph):
            for gx, bit in enumerate(line):
                if bit == '1':
                    for dy in range(font):
                        for dx in range(font):
                            px,py=gx*font+dx+4,gy*font+dy+4
                            if px<width and py<height:
                                offset = ((y + py) * 1280 + x + px) * 3
                                rgb[offset:offset + 3] = b'\xff\xff\xff'
        if popup:
            for row in range(y + 20, y + 44):
                rgb[(row * 1280 + x + 20) * 3:(row * 1280 + x + 60) * 3] = bytes.fromhex('eecc00') * 40
    if cursor:
        for row,line in enumerate(('#.......','##......','#w#.....','#ww#....',
                '#www#...','#wwww#..','#wwwww#.','#ww#####',
                '#w#w#...','##.w#...','#..#w#..','...##...')):
            for col,value in enumerate(line):
                x,y=cursor[0]+col,cursor[1]+row
                if value!='.' and 0<=x<1280 and 0<=y<720:
                    pos=(y*1280+x)*3;rgb[pos:pos+3]=b'\0'*3 if value=='#' else b'\xff'*3
    return HEADER + rgb


class Windows(unittest.TestCase):
    read_log = scene.Scene.read_log
    wait_for = scene.Scene.wait_for
    stop = scene.Scene.stop

    def tearDown(self):
        self.fifo.unlink(missing_ok=True)
        scene.Scene.tearDown(self)

    def setUp(self):
        scene.Scene.setUp(self)
        self.fifo = self.root / 'control'
        os.mkfifo(self.fifo, 0o600)
        self.snapshots = self.root / 'pixels'
        self.snapshots.mkdir()
        self.sequence = 0
        self.pointer_cursor=None
        # Deliberately hostile display overrides; apps must receive private values.
        self.env['WAYLAND_DISPLAY'] = 'hostile-parent'
        self.env['WAYLAND_SOCKET'] = '999'

    def host_command(self, *args, null=True):
        command = ['bwrap', '--unshare-user', '--unshare-ipc', '--unshare-net', '--unshare-uts',
                   '--die-with-parent', '--new-session', '--ro-bind', str(BINARY), '/host',
                   '--ro-bind', str(CLIENT), '/fixture', '--tmpfs', '/tmp',
                   '--dev' if null else '--dir', '/dev', '--tmpfs', '/dev/shm',
                   '--bind', str(self.root), str(self.root)]
        return command + ['--', '/host', '--desktop', *args]

    def start(self, *args):
        self.log = (self.root / 'host.log').open('w+')
        self.addCleanup(self.log.close)
        process = subprocess.Popen(self.host_command('--test-control', str(self.fifo),
                                   '--snapshots', str(self.snapshots), *args), env=self.env,
                                   stdout=self.log, stderr=subprocess.STDOUT)
        self.processes.append(process)
        self.wait_for(lambda: 'READY ' in self.read_log() or process.poll() is not None)
        self.assertIsNone(process.poll(), self.read_log())
        ready = next(line for line in self.read_log().splitlines() if line.startswith('READY '))
        self.host_pid = int(ready.rsplit('pid=', 1)[1])
        return process

    def command(self, *fields):
        if fields[0] in ('motion','cursor'):
            x,y=map(int,fields[1:]);self.pointer_cursor=(x,y) if 0<=x<1280 and 0<=y<720 else None
        record = ('\t'.join(map(str, fields)) + '\n').encode()
        fd = os.open(self.fifo, os.O_WRONLY | os.O_NONBLOCK)
        try:
            self.assertEqual(os.write(fd, record), len(record))
        finally:
            os.close(fd)
        self.sequence += 1
        self.wait_for(lambda: f'CONTROL sequence={self.sequence} errno=0' in self.read_log())

    def app_log(self, name):
        path = self.root / (name + '.log')
        return path.read_text() if path.exists() else ''

    def spawn(self, name, color, popup=False, *literals):
        self.command('spawn', '/fixture', str(self.root / (name + '.log')), color,
                     'popup' if popup else 'none', *literals)
        self.wait_for(lambda: 'KEYBOARD enter' in self.app_log(name))
        if popup:
            self.wait_for(lambda: 'PAINT popup' in self.app_log(name))
        else:
            self.wait_for(lambda: 'PAINT top' in self.app_log(name))
        self.assertIn('inherited=0 null_stdio=1', self.app_log(name))
        self.assertIn('term_blocked=0 int_blocked=0 chld_blocked=0', self.app_log(name))
        self.assertIn(f'runtime={self.root} display=plan-b-remote-0 parent_display=unset wayland_socket=unset', self.app_log(name))

    def image(self, name, windows):
        expected = oracle(windows,self.pointer_cursor)
        def matches():
            files = sorted(self.snapshots.glob('*.ppm'))
            return bool(files) and files[-1].read_bytes() == expected
        self.wait_for(matches)
        (self.root / (name + '.ppm')).write_bytes(expected)
        # Retain the actual committed image separately, not only the oracle.
        (self.root / (name + '-actual.ppm')).write_bytes(sorted(self.snapshots.glob('*.ppm'))[-1].read_bytes())

    def cycle(self):
        for key, pressed in [(56, 1), (59, 1), (59, 0), (56, 0)]:
            self.command('key', key, pressed)

    def test_windows_popup_move_resize_focus_close_and_new_launch(self):
        process = self.start()
        literals = ('two words', '; touch SENTINEL', '$HOME', '`id`', '', '"quotes\'"', '\\literal')
        self.spawn('a', 1, False, *literals)
        self.image('one-window', [(1, 40, 50, 160, 100, False)])
        for index, value in enumerate(literals, 4):
            self.assertIn(f'ARG {index} {value.encode().hex()}\n', self.app_log('a'))
        self.spawn('b', 2, True)
        self.image('popup-parented', [(1, 40, 50, 160, 100, False), (2, 40, 50, 160, 100, True)])
        self.assertIn('POPUP geometry=20,20 40x24', self.app_log('b'))
        self.cycle()
        self.wait_for(lambda: self.app_log('a').count('KEYBOARD enter') == 2)
        self.image('cycled-a', [(2, 40, 50, 160, 100, True), (1, 40, 50, 160, 100, False)])
        self.cycle()
        self.wait_for(lambda: self.app_log('b').count('KEYBOARD enter') == 2)
        for name in ('a', 'b'):
            self.assertNotIn('ENTER_KEY 59\n', self.app_log(name))
            self.assertNotIn('KEY 59 ', self.app_log(name))
        # Alt+Escape is delivered; it never terminates this compositor.
        for key, pressed in [(56, 1), (1, 1), (1, 0), (56, 0)]:
            self.command('key', key, pressed)
        self.wait_for(lambda: 'KEY 1 0' in self.app_log('b'))
        self.assertIsNone(process.poll())
        self.command('motion', 150, 130)
        self.command('button', 272, 1)
        self.wait_for(lambda: 'REQUEST move accepted' in self.read_log())
        self.command('motion', 250, 210)
        self.command('button', 272, 0)
        self.image('moved-popup', [(1, 40, 50, 160, 100, False), (2, 140, 130, 160, 100, True)])
        self.command('motion', 290, 220)
        self.command('button', 272, 1)
        self.wait_for(lambda: 'REQUEST resize accepted' in self.read_log())
        self.command('motion', 330, 250)
        self.command('button', 272, 0)
        self.wait_for(lambda: 'CONFIGURE 200x130' in self.app_log('b'))
        self.image('resized-popup', [(1, 40, 50, 160, 100, False), (2, 140, 130, 200, 130, True)])
        self.cycle()
        self.command('close')
        self.wait_for(lambda: 'CLOSE' in self.app_log('a') and 'UNMAP count=1' in self.read_log())
        self.wait_for(lambda: self.read_log().count('REAP pid=') == 1)
        self.assertNotIn('CLOSE', self.app_log('b'))
        self.wait_for(lambda: self.app_log('b').count('KEYBOARD enter') >= 3)
        self.image('first-exited', [(2, 140, 130, 200, 130, True)])
        self.command('close')
        self.wait_for(lambda: 'UNMAP count=2' in self.read_log() and self.read_log().count('REAP pid=') == 2)
        self.image('empty', [])
        self.spawn('c', 1)
        self.image('new-launch', [(1, 40, 50, 160, 100, False)])
        self.command('close')
        self.wait_for(lambda: self.read_log().count('REAP pid=') == 3)
        self.command('spawn', '/absent-executable')
        self.wait_for(lambda: 'errno=2' in self.read_log() and self.read_log().count('REAP pid=') == 4)
        self.assertFalse((self.root / 'SENTINEL').exists())
        self.stop(process)
        self.assertIn('APPS launched=3 exec_errors=1 reaped=4 remaining=0', self.read_log())
        self.assertIn('STOP maps=3 unmaps=3 destroys=3', self.read_log())

    def test_initial_argv_and_missing_executable(self):
        process = self.start('--', '/fixture', str(self.root / 'initial.log'), '1', 'none', 'literal\nnewline', '')
        self.wait_for(lambda: 'KEYBOARD enter' in self.app_log('initial'))
        self.assertIn('ARG 4 ' + b'literal\nnewline'.hex(), self.app_log('initial'))
        self.command('close')
        self.wait_for(lambda: self.read_log().count('REAP pid=') == 1)
        self.stop(process)
        result = subprocess.run(self.host_command('--', '/absent-executable'), env=self.env,
                                capture_output=True, text=True, timeout=5)
        (self.root / 'initial-failure.log').write_text(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertNotIn('READY ', result.stdout)
        self.assertIn('exec_errors=1 reaped=1 remaining=0', result.stdout)
        self.assertFalse((self.root / 'plan-b-remote-0').exists())

    def test_child_setup_failure_reports_error_and_cleans_up(self):
        # Omit /dev/null while retaining SHM: compositor initializes but the
        # direct child's stdio setup must fail before exec, without READY.
        result = subprocess.run(self.host_command('--', '/fixture', str(self.root / 'bad.log'),
                                '1', 'none', null=False), env=self.env,
                                capture_output=True, text=True, timeout=5)
        (self.root / 'setup-failure.log').write_text(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertNotIn('READY ', result.stdout)
        self.assertIn('EXEC pid=', result.stdout)
        self.assertIn('errno=2', result.stdout)
        self.assertIn('exec_errors=1 reaped=1 remaining=0', result.stdout)
        self.assertFalse((self.root / 'bad.log').exists())
        self.assertFalse((self.root / 'plan-b-remote-0').exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
