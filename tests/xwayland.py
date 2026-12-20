# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real host Xwayland, mixed windows and optional-runtime behavior in Bubblewrap."""
import os
import json
from pathlib import Path
import shutil
import subprocess
import unittest
import windows
import owner
import relay
import re

class Xwayland(windows.Windows):
    # Inherit harness only, not the Wayland-only test expectations about DISPLAY.
    test_windows_popup_move_resize_focus_close_and_new_launch = None
    test_initial_argv_and_missing_executable = None
    test_child_setup_failure_reports_error_and_cleans_up = None

    @classmethod
    def setUpClass(cls):
        # Use the pinned server as an installed executable for precedence tests.
        root = Path(__file__).resolve().parents[1]
        pins = json.loads((root / 'tools/xwayland.json').read_text())
        cls.runtime = windows.BUILD / 'installed-xwayland'
        if 'PLAN_B_REMOTE_X11_RUNTIME' in os.environ:
            cls.runtime = Path(os.environ['PLAN_B_REMOTE_X11_RUNTIME']).resolve()
        else:
            (cls.runtime / 'bin').mkdir(parents=True, exist_ok=True)
            server = cls.runtime / 'bin/Xwayland'
            shutil.copyfile(root / 'source-cache' / pins['targets']['x86_64']['file'], server)
            server.chmod(0o755)
        cls.fixture = windows.BUILD / 'x11-client'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        str(Path(__file__).with_name('x11-client.c')), '-lX11', '-o', str(cls.fixture)], check=True)

    def host_command(self, *args, null=True):
        return [shutil.which('bwrap'), '--unshare-user', '--unshare-ipc', '--unshare-net', '--unshare-uts',
                '--die-with-parent', '--new-session', '--ro-bind', '/usr', '/usr',
                '--ro-bind', '/etc', '/etc',
                *getattr(self, 'masks', []),
                '--symlink', 'usr/lib', '/lib', '--symlink', 'usr/lib64', '/lib64',
                '--symlink', 'usr/bin', '/bin', '--ro-bind', str(self.runtime), '/xrt',
                '--ro-bind', str(windows.BINARY), '/host', '--ro-bind', str(windows.CLIENT), '/fixture',
                '--ro-bind', str(self.fixture), '/xfixture', '--tmpfs', '/tmp', '--proc', '/proc',
                '--dev', '/dev', '--tmpfs', '/dev/shm', '--bind', str(self.root), str(self.root),
                '--', '/host', '--desktop', *args]

    def setUp(self):
        super().setUp()
        self.env['HOME']=str(self.root)
        self.env.update(PATH='/xrt/bin:/usr/bin:/bin', LD_LIBRARY_PATH='/xrt/lib/x86_64-linux-gnu',
                        DISPLAY=':invalid', XAUTHORITY='/unrelated-authority')

    def xspawn(self, name='x'):
        self.command('spawn', '/xfixture', str(self.root / (name+'.log')))
        self.wait_for(lambda: 'PAINT' in self.app_log(name))
        self.assertIn('authority=unset', self.app_log(name))
        self.assertNotIn(':invalid', self.app_log(name))

    def pixel(self, x, y, color):
        def matches():
            files=sorted(self.snapshots.glob('*.ppm'))
            return bool(files) and files[-1].read_bytes()[len(windows.HEADER)+(y*1280+x)*3:len(windows.HEADER)+(y*1280+x)*3+3] == bytes.fromhex(color)
        self.wait_for(matches)

    def test_embedded_without_system_server_or_keyboard_tools(self):
        self.env['PATH'] = '/usr/bin:/bin'
        self.masks = ['--tmpfs', '/usr/share/X11/xkb']
        for path in ('/usr/bin/Xwayland', '/usr/local/bin/Xwayland', '/usr/bin/xkbcomp',
                     '/usr/libexec/Xwayland', '/usr/lib/xorg/Xwayland'):
            if Path(path).exists():
                self.masks += ['--ro-bind', '/dev/null', path]
        process = self.start()
        self.assertIn('XWAYLAND embedded version=', self.read_log())
        self.assertNotIn('ADOPT', self.read_log())
        self.xspawn()
        self.pixel(80, 90, 'cc2200')
        self.command('key', 30, 1)
        self.command('key', 30, 0)
        self.wait_for(lambda: 'KEY 38 0' in self.app_log('x'))
        self.command('spawn', '/usr/bin/xeyes')
        self.wait_for(lambda: 'FOCUS title=xeyes' in self.read_log())
        self.stop(process)
        self.assertIn('remaining=0', self.read_log())

    def test_xeyes_from_foot_with_restricted_ssh_path(self):
        # A non-interactive SSH login can omit ~/.local/bin from PATH.
        local = self.root / '.local/bin'
        local.mkdir(parents=True)
        server = local / 'Xwayland'
        server.write_text('#!/bin/sh\nexec /xrt/bin/Xwayland "$@"\n')
        server.chmod(0o700)
        tools = self.root / 'bin'
        tools.mkdir()
        for name in ('xeyes', 'xkbcomp'):
            (tools / name).symlink_to('/usr/bin/' + name)
        self.env.update(PATH=str(tools), LC_ALL='C.UTF-8')
        process = self.start('--', '/usr/bin/foot', '--config=/dev/null', '/bin/sh', '-i')
        self.assertNotIn('XWAYLAND embedded', self.read_log())
        self.assertIn('XWAYLAND lazy display=:', self.read_log())
        self.wait_for(lambda: 'MAP count=1' in self.read_log())
        for key in (45, 18, 21, 18, 31, 28):  # xeyes, Enter
            self.command('key', key, 1)
            self.command('key', key, 0)
        self.wait_for(lambda: 'FOCUS title=xeyes' in self.read_log() and 'MAP count=2' in self.read_log())
        self.stop(process)

    def test_mixed_focus_input_move_resize_popup_and_cleanup(self):
        process=self.start()
        self.assertNotIn('XWAYLAND embedded', self.read_log())
        self.assertIn('XWAYLAND lazy display=:',self.read_log())
        self.assertNotIn('ADOPT',self.read_log()) # no process until first X connection
        self.xspawn()
        self.pixel(80,90,'cc2200')
        self.command('spawn','/fixture',str(self.root/'wl.log'),'2','none')
        self.wait_for(lambda: 'PAINT top' in self.app_log('wl'))
        self.pixel(80,90,'22cc44')
        self.cycle(); self.wait_for(lambda: self.app_log('x').count('FOCUS')>=2)
        self.pixel(80,90,'cc2200')
        self.command('key',30,1);self.command('key',30,0)
        self.wait_for(lambda:'KEY 38 0' in self.app_log('x'))
        self.command('motion',90,110);self.command('button',272,1)
        self.wait_for(lambda:'REQUEST move accepted' in self.read_log())
        self.command('motion',190,190);self.command('button',272,0)
        self.wait_for(lambda:'CONFIGURE 140,130 160x100' in self.app_log('x'))
        self.command('motion',290,220);self.command('button',272,1)
        self.wait_for(lambda:'REQUEST resize accepted' in self.read_log())
        self.command('motion',330,250);self.command('button',272,0)
        self.wait_for(lambda:'200x130' in self.app_log('x'))
        self.command('key',25,1);self.command('key',25,0)
        self.pixel(165,155,'eecc00')
        self.command('key',25,1);self.command('key',25,0)
        self.wait_for(lambda:self.app_log('x').count('POPUP')==2)
        self.command('close');self.wait_for(lambda:'CLOSE' in self.app_log('x'))
        self.wait_for(lambda:'KEYBOARD enter' in self.app_log('wl'))
        self.xspawn('again')
        self.stop(process)
        self.assertIn('remaining=0',self.read_log())
        self.assertIn('tracking_failed=0',self.read_log())

    def test_alt_drags_on_undecorated_x11_window(self):
        process=self.start()
        self.xspawn()
        self.pixel(80,90,'cc2200')
        self.command('motion',90,110)
        self.command('key',56,1)
        self.command('button',272,1)
        self.command('motion',190,190)
        self.command('button',272,0)
        self.wait_for(lambda:'CONFIGURE 140,130 160x100' in self.app_log('x'))
        self.command('button',273,1)
        self.command('motion',230,220)
        self.command('button',273,0)
        self.command('key',56,0)
        self.wait_for(lambda:'CONFIGURE 140,130 200x130' in self.app_log('x'))
        self.pixel(320,245,'cc2200')
        self.assertNotIn('BUTTON ',self.app_log('x'))
        self.stop(process)

    def test_opt_out_and_missing_runtime_preserve_wayland_and_clear_display(self):
        for mode in ('disabled','missing'):
            with self.subTest(mode=mode):
                self.sequence=0
                if mode=='disabled': self.env['PLAN_B_REMOTE_XWAYLAND']='0'
                else:
                    self.env.pop('PLAN_B_REMOTE_XWAYLAND',None)
                    self.env['WLR_XWAYLAND']='/absent-Xwayland'
                process=self.start()
                self.assertIn('XWAYLAND '+('disabled' if mode=='disabled' else 'unavailable'),self.read_log())
                self.command('spawn','/fixture',str(self.root/(mode+'.log')),'1','none')
                self.wait_for(lambda:'PAINT top' in self.app_log(mode))
                self.assertIn('parent_display=unset',self.app_log(mode))
                self.command('spawn','/xfixture',str(self.root/'no-x.log'))
                self.wait_for(lambda:'NO_DISPLAY' in self.app_log('no-x'))
                self.assertIn('display=unset',self.app_log('no-x'))
                self.stop(process)

class Session(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        Xwayland.setUpClass.__func__(cls)
    setUp = owner.Owner.setUp
    tearDown = owner.Owner.tearDown
    children = owner.Owner.children
    wait = owner.Owner.wait
    run_host = owner.Owner.run_host
    start = owner.Owner.start

    def test_owner_reconnect_and_stop_with_live_x11(self):
        self.env.update(HOME=str(self.root), PATH=str(self.runtime/'bin')+':/usr/bin:/bin',
                        LD_LIBRARY_PATH=str(self.runtime/'lib/x86_64-linux-gnu'), DISPLAY=':invalid')
        events = self.root / 'x.log'
        pid, ready = self.start(self.fixture, str(events))
        try:
            self.wait(lambda: events.exists() and {'PAINT', 'FOCUS'} <= set(events.read_text().splitlines()))
        except AssertionError as error:
            # The private /tmp and its X11 log disappear at teardown.
            for path in (events, self.path / 'owner.log'):
                detail = path.read_text(errors='replace') if path.exists() else '<missing>'
                error.add_note(f'{path.name}\n{detail[-4096:]}')
            raise
        # Configure and focus events may still arrive while the viewer reconnects.
        # Track the live X11 client independently of its asynchronous event log.
        def x11_clients():
            return [child for child in self.children(pid)
                    if Path(f'/proc/{child}/exe').resolve() == self.fixture.resolve()]

        clients = x11_clients()
        self.assertEqual(len(clients), 1)
        for _ in range(2):
            peer=relay.Peer(self.path).attach()
            self.addCleanup(peer.close)
            self.assertEqual(peer.send(3)[0],0) # release lease; application persists
            peer.close()
            self.assertEqual(self.run_host('status').stdout, ready)
            self.assertEqual(x11_clients(), clients)
        self.assertEqual(self.run_host('stop').returncode,0)
        self.assertEqual(os.waitpid(pid,0)[1],0)
        self.pids.remove(pid)
        self.assertFalse((self.path/'control').exists())
        log=(self.path/'owner.log').read_text()
        self.assertIn('remaining=0',log)
        self.assertIn('tracking_failed=0',log)
        before,after=re.search(r'fds_before=(\d+) fds_after=(\d+)',log).groups()
        self.assertEqual(before,after)

    def test_account_config_disables_xwayland_for_owner(self):
        config=self.root/'.config/plan-b-remote';config.mkdir(parents=True)
        (config/'xwayland').write_text('0\n')
        self.env.update(HOME=str(self.root),PATH=str(self.runtime/'bin')+':/usr/bin:/bin')
        self.env.pop('PLAN_B_REMOTE_XWAYLAND',None)
        pid,_=self.start(owner.CLIENT,str(self.root/'native.log'),'1','none')
        self.wait(lambda:(self.root/'native.log').exists() and 'PAINT top' in (self.root/'native.log').read_text())
        self.assertIn('XWAYLAND disabled',(self.path/'owner.log').read_text())
        self.assertEqual(self.run_host('stop').returncode,0)
        self.assertEqual(os.waitpid(pid,0)[1],0);self.pids.remove(pid)

if __name__=='__main__': unittest.main(verbosity=2)
