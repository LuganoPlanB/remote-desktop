# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check operator examples with the release CLI and an empty loopback account."""
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import struct
import zlib
import shlex
import shutil
import subprocess
import tempfile
import time
import unittest
import reconnect
import ssh
import viewer

ROOT=ssh.ROOT
EVIDENCE=ssh.BUILD/'docs-evidence';EVIDENCE.mkdir(exist_ok=True)


class Docs(unittest.TestCase):
    def test_help_and_documented_examples(self):
        help=ssh.run(ssh.CLIENT,'--help');self.assertEqual(help.returncode,0)
        text=help.stdout.decode()
        for verb in ('connect','start','attach','status','exec','stop'):
            self.assertIn(verb,text)
            bad=ssh.run(ssh.CLIENT,verb);self.assertEqual(bad.returncode,2)
        for flag in ('--help','--version','--payload-info'):
            r=ssh.run(ssh.CLIENT,flag);self.assertEqual(r.returncode,0)
            (EVIDENCE/(flag[2:]+'.txt')).write_bytes(r.stdout+r.stderr)
        info=json.loads(ssh.run(ssh.CLIENT,'--payload-info').stdout)
        self.assertEqual(info['sha256'],hashlib.sha256(ssh.HOST.read_bytes()).hexdigest())
        for file in ['README.md', 'BUILD.md', *sorted((ROOT/'docs').glob('*.md'))]:
            data=(ROOT/file).read_text()
            for label,target in re.findall(r'\[([^]]+)\]\(([^)]+)\)',data):
                if '://' not in target:self.assertTrue((ROOT/file).parent.joinpath(target.split('#')[0]).exists(),(file,target))
        self.assertIn('echo half',(ROOT/'README.md').read_text())
        self.assertIn('ControlMaster no', (ROOT/'tests/reconnect.py').read_text())
        # Exercise every published CLI example through the actual argument
        # parser. A local transport refuses viewers and acknowledges management;
        # this grammar check cannot contact a documentation target.
        examples=[]
        with tempfile.TemporaryDirectory(prefix='docs-cli-') as name:
            stub=Path(name)/'relay'
            stub.write_text('#!/usr/bin/python3\nimport sys\nif sys.argv[1] in ("attach","connect"):sys.exit(3)\nprint("PLAN-B-REMOTE/1 absent")\n')
            stub.chmod(0o700)
            for file in ('README.md', 'docs/operator.md', 'docs/getting-started.md',
                         'docs/troubleshooting.md', 'docs/using.md', 'docs/delivery.md'):
                for block in re.findall(r'```sh\n(.*?)```',(ROOT/file).read_text(),re.S):
                    for line in block.splitlines():
                        args=shlex.split(line,comments=True)
                        if not args or args[0]!='plan-b-remote':continue
                        if args[1:] in (['--help'],['--version'],['--payload-info']):
                            result=ssh.run(ssh.CLIENT,*args[1:])
                        else:
                            self.assertIn('user@host',args,(file,line))
                            actual=['local' if value=='user@host' else value for value in args[1:]]
                            result=ssh.run(ssh.CLIENT,'--relay',stub,*actual)
                        self.assertNotEqual(result.returncode,2,(file,line,result.stderr))
                        examples.append(dict(file=file,command=line,exit=result.returncode))
        self.assertGreaterEqual(len(examples),10)
        (EVIDENCE/'examples.json').write_text(json.dumps(examples,indent=2))

    def test_pinned_foot_cache_and_fresh_nested_extraction(self):
        with tempfile.TemporaryDirectory(prefix='docs-foot-') as name:
            root=Path(name);(root/'tools').mkdir()
            script=root/'tools/prepare-foot.py';shutil.copyfile(ROOT/'tools/prepare-foot.py',script)
            missing=ssh.run('python3',script,'--cache-only')
            self.assertNotEqual(missing.returncode,0)
            self.assertIn(b'python3 tools/prepare-foot.py --download --cache-only',missing.stderr)
            cache=root/'source-cache'
            original=ROOT/'source-cache'
            for archive in original.glob('*.deb'):shutil.copyfile(archive,cache/archive.name)
            # The isolated runtime may use installed foot instead of cached packages.
            if not list(cache.glob('foot_*.deb')):
                # Installed-foot users need no optional Debian package cache.
                installed=ssh.run('/usr/bin/foot','--version')
                self.assertEqual(installed.returncode,0,installed.stderr)
                (EVIDENCE/'foot-preparation.log').write_bytes(missing.stderr+installed.stdout+b'Optional pinned-cache success/extraction not selected; installed foot used.\n')
                return
            verified=ssh.run('python3',script,'--cache-only');self.assertEqual(verified.returncode,0,verified.stderr)
            self.assertFalse((root/'build').exists())
            target=root/'new/nested/build'
            r=ssh.run('python3',script,'--build-dir',target);self.assertEqual(r.returncode,0,r.stderr)
            self.assertTrue((target/'foot-runtime/usr/bin/foot').is_file())
            archive=next(cache.glob('foot_*.deb'));archive.write_bytes(archive.read_bytes()+b'corrupt')
            corrupt=ssh.run('python3',script,'--cache-only')
            self.assertNotEqual(corrupt.returncode,0);self.assertIn(b'bad foot package digest',corrupt.stderr)
            (EVIDENCE/'foot-preparation.log').write_bytes(missing.stderr+verified.stdout+r.stdout+corrupt.stderr)

    def test_bundled_foot_and_window_controls(self):
        f=reconnect.Reconnect('runTest');f._testMethodName='bundled_foot'
        f.setUp(bundled=True)
        try:
            result=f.cli('start','fixture')
            self.assertEqual(result.returncode,0,result.stderr)
            terminal,=f.directory.glob('foot-*')
            stamp=(terminal/'foot').stat().st_ino
            p=f.begin()
            x=f.x
            x.x.XMoveWindow(x.d,x.window,0,0);x.flush()
            f.type('echo bundled > /tmp/remote/result\n')
            f.wait(lambda:(f.home/'result').exists() and (f.home/'result').read_text()=='bundled\n')

            def pixel(xpos,ypos):
                offset=(ypos*1280+xpos)*3
                return x.image(1280,720)[offset:offset+3].hex()

            # Show only this synthetic account's displays and a short key guide.
            # Wait for the colored shell prompt before capturing the frame.
            (f.home/'demo').write_text(r"""
cd
printf '\033[2J\033[H\033]0;plan-b-remote\007'
printf '\n   \033[1;36mplan-b-remote\033[0m\n\n'
printf '   Wayland     %s\n   X11         %s\n\n' "$WAYLAND_DISPLAY" "$DISPLAY"
printf '   \033[1mWindows\033[0m\n\n'
printf '   Alt + F1           Switch windows\n   Alt + Space        Open the window menu\n\n'
printf '   Alt + left drag    Move a window\n   Alt + right drag   Resize a window\n\n'
printf '   \033[1mSession\033[0m\n\n'
printf '   Ctrl + Shift + D   Detach and leave apps running\n'
printf '   Ctrl + Shift + Q   Stop the remote desktop\n\n'
PS1=$(printf '   \033[38;2;51;209;204mremote\033[0m $ ')
""")
            (f.home/'bin/xeyes').write_text('#!/bin/sh\nexec /usr/bin/xeyes -geometry 280x160+920+320\n')
            (f.home/'bin/xeyes').chmod(0o700)
            f.type('. /tmp/remote/demo\n')
            f.wait(lambda: bytes.fromhex('33d1cc') in x.image(1280,720))
            f.image('terminal',1280,720)
            self.assertEqual(pixel(180,60),'ffffff')
            x.motion(610,61);x.button(3,1);x.button(3,0)
            f.wait(lambda:pixel(680,64)=='172232')
            f.image('menu',1280,720)
            x.key(0xff1b,1);x.key(0xff1b,0)
            f.wait(lambda:pixel(680,64)=='ffffff')
            # foot initiates xdg_toplevel.move on the titlebar subsurface
            # after motion. Keep the button held through the request.
            x.motion(260,61);x.button(1,1);x.motion(270,65)
            f.wait(lambda:'REQUEST move accepted' in (f.path/'owner.log').read_text())
            x.motion(370,145);x.button(1,0)
            f.wait(lambda:pixel(180,135)=='ffffff')
            self.assertEqual(pixel(180,60),'204080')
            f.image('moved',1280,720)
            # Resize by dragging the right decoration outwards.
            x.motion(983,250);x.button(1,1)
            f.wait(lambda:'REQUEST resize accepted' in (f.path/'owner.log').read_text())
            x.motion(1083,250);x.button(1,0)
            f.wait(lambda:pixel(1030,270)=='242424')
            f.image('resized',1280,720)
            # Real SSH, a fresh home, the bundled Foot shell and no system Xwayland.
            self.assertIn('XWAYLAND embedded version=', (f.path/'owner.log').read_text())
            f.type('xeyes\n')
            f.wait(lambda: 'FOCUS title=xeyes' in (f.path/'owner.log').read_text())
            # Wait for the white of an eye in the X11 window, beyond Foot.
            f.wait(lambda: pixel(1150,400)=='ffffff')
            f.image('x11',1280,720)
            self.check_screenshots(f.evidence)
            (f.evidence/'first.log').write_bytes((f.path/'owner.log').read_bytes())
            viewer.Viewer.shortcut(f,'D');f.finish(p);f.logout()
            self.assertEqual(f.cli('stop','fixture').returncode,0)
            result=f.cli('start','fixture')
            self.assertEqual(result.returncode,0,result.stderr)
            second=f.cli('exec','fixture','--','foot')
            self.assertEqual(second.returncode,0,second.stderr)
            f.wait(lambda:'MAP count=2' in (f.path/'owner.log').read_text())
            self.assertEqual((terminal/'foot').stat().st_ino,stamp)
            self.assertEqual(f.cli('stop','fixture').returncode,0)
            (terminal/'run-foot').write_text('exit 0\n')
            result=f.cli('start','fixture')
            self.assertNotEqual(result.returncode,0)
            self.assertIn(b'cached foot verification failed',result.stderr)
            f.status('absent')
        finally:f.tearDown()

    def check_screenshots(self, source):
        exporter = runpy.run_path(str(ROOT/'tools/screenshots.py'))
        with tempfile.TemporaryDirectory() as name:
            output = Path(name)
            exporter['export'](source, output, ssh.VERSION)
            expected = {'plan-b-remote-' + scene + '.png' for scene in ('terminal', 'menu', 'x11')}
            self.assertEqual({p.name for p in output.iterdir()}, expected | {'screenshots.json'})
            manifest = json.loads((output/'screenshots.json').read_text())
            self.assertEqual(manifest['version'], ssh.VERSION)
            self.assertEqual({item['file'] for item in manifest['images']}, expected)
            for item in manifest['images']:
                self.assertTrue(item['alt'])
                data = (output/item['file']).read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest(), item['sha256'])
                self.assertEqual(data[:8], b'\x89PNG\r\n\x1a\n')
                self.assertEqual(struct.unpack_from('>2I', data, 16), (1280, 720))
                # Decode the single, unfiltered RGB data chunk and compare every pixel.
                self.assertEqual(data[37:41], b'IDAT')
                pixels = zlib.decompress(data[41:41+struct.unpack_from('>I', data, 33)[0]])
                frame = source/(Path(item['file']).stem.split('-')[-1] + '.ppm')
                rows = frame.read_bytes().split(b'\n', 3)[-1]
                self.assertEqual(pixels, b''.join(b'\0'+rows[i:i+3840] for i in range(0,len(rows),3840)))
            with self.assertRaises(ValueError):
                exporter['png'](b'P6\n1280 720\n255\ntruncated')

    def test_readme_empty_home_default_connect_resume_exec_and_stop(self):
        f=reconnect.Reconnect('runTest');f._testMethodName='docs_empty_home'
        f.setUp()
        try:
            self.assertFalse(f.directory.exists(),'walkthrough must start without a host cache')
            self.assertFalse(f.path.exists(),'walkthrough must start without a session')
            p=subprocess.Popen([ssh.CLIENT,'--ssh-config',f.config,'fixture'],env=f.env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
            f.children.append(p)
            f.wait_for_viewer(p)
            attached=f.status('attached')
            self.assertFalse(list(f.directory.glob('foot-*')))
            stamp=(f.installed.stat().st_ino,f.installed.stat().st_mtime_ns)
            f.type('cd\n');f.type('echo half');time.sleep(.15)
            f.image('readme-partial',1280,720)
            viewer.Viewer.shortcut(f,'D');f.finish(p);f.logout()
            self.assertEqual(f.status('detached'),attached.replace(b'attached',b'detached'))
            p=f.begin()
            # Capture output at an absolute writable path, then display it too.
            output=f.home/'documented-result'
            f.type('way > '+str(output)+'\n')
            f.wait(lambda:output.exists() and output.read_text()=='halfway\n')
            f.type('cat '+str(output)+'\n');time.sleep(.15);f.image('readme-completed',1280,720)
            self.assertEqual((f.installed.stat().st_ino,f.installed.stat().st_mtime_ns),stamp)
            viewer.Viewer.shortcut(f,'D');f.finish(p);f.logout()
            extra=f.cli('exec','fixture','--','foot');self.assertEqual(extra.returncode,0,extra.stderr)
            self.assertRegex(extra.stdout,rb'^EXEC pid=\d+\n$')
            self.assertEqual(f.cli('stop','fixture').returncode,0);f.status('absent');f.logout()
            self.assertEqual(f.cli('stop','fixture').returncode,0)
            for args in (['start','fixture','--','foot'],['start','fixture','--','/usr/bin/foot' if Path('/usr/bin/foot').exists() else 'foot','--config=/dev/null']):
                r=f.cli(*args);self.assertEqual(r.returncode,0,r.stderr)
                f.status('detached');self.assertEqual(f.cli('stop','fixture').returncode,0)
            (EVIDENCE/'walkthrough.json').write_text(json.dumps(dict(initialState=attached.decode(),output=output.read_text(),cacheStamp=stamp,exit=0)))
        finally:f.tearDown()


if __name__=='__main__':unittest.main(verbosity=2)
