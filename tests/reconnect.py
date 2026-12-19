"""Release CLI + real foot + independent OpenSSH sessions in private namespaces."""
import base64
import ctypes
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import select
import signal
import socket
import struct
import subprocess
import tempfile
import time
import unittest
import zlib
import ssh
import relay
import wire
import pacing
from input import X11
import viewer

BUILD=ssh.BUILD
CLIENT=ssh.CLIENT
EVIDENCE=BUILD/'reconnect-evidence'
EVIDENCE.mkdir(exist_ok=True)


def interactive_shell_pid(foot_pid, proc=Path('/proc')):
    children=proc/f'{foot_pid}/task/{foot_pid}/children'
    for pid in children.read_text().split():
        try:
            cmdline=(proc/pid/'cmdline').read_bytes()
        except (FileNotFoundError, ProcessLookupError):
            continue  # A startup helper exited during discovery.
        if cmdline==b'/bin/sh\0-i\0':
            return int(pid)
    return None


class ShellDiscovery(unittest.TestCase):
    def test_skip_transient_children_before_interactive_shell(self):
        with tempfile.TemporaryDirectory() as root:
            proc=Path(root)
            children=proc/'10/task/10/children'
            children.parent.mkdir(parents=True)
            children.write_text('11 12 ')
            (proc/'12').mkdir()
            (proc/'12/cmdline').write_bytes(b'/bin/sh\0/helper\0add\0')
            self.assertIsNone(interactive_shell_pid(10,proc))
            children.write_text('11 12 13 ')
            (proc/'13').mkdir()
            (proc/'13/cmdline').write_bytes(b'/bin/sh\0-i\0')
            self.assertEqual(interactive_shell_pid(10,proc),13)


class Reconnect(unittest.TestCase):
    wait=ssh.SSH.wait
    cli=ssh.SSH.cli
    restart_with_path=ssh.SSH.restart_with_path

    def setUp(self, *, bundled=False):
        ssh.SSH.setUp(self)
        self.observed=[];self.serial=0
        self.evidence=EVIDENCE/self._testMethodName;self.evidence.mkdir(exist_ok=True)
        self.path=Path(f'/tmp/ssh-wayremote-{os.getuid()}')
        self.helpers=self.home/'helpers';self.helpers.mkdir()
        foot=self.helpers/'foot'
        foot.write_text('#!/bin/sh\n'+('export LD_LIBRARY_PATH=/foot/lib/x86_64-linux-gnu\nexec /foot/bin/foot "$@"\n' if Path('/foot/bin/foot').exists() else 'exec /usr/bin/foot "$@"\n'))
        foot.chmod(0o700)
        self.server_config.write_text(self.server_config.read_text().replace('SetEnv LANG=C.UTF-8','SetEnv LANG=C.UTF-8 SSH_WAYREMOTE_TESTING=1'))
        if bundled:
            ssh.SSH.restrict_to_bootstrap_tools(self)
        else:
            self.restart_with_path(self.helpers)
        # Explicitly forbid hidden masters, PTYs, forwarding and keepalive channels.
        with self.config.open('a') as out:
            out.write(' ControlMaster no\n ControlPath none\n ControlPersist no\n RequestTTY no\n ClearAllForwardings yes\n')
        ready,writer=os.pipe();self.xlog=(self.evidence/'xvfb.log').open('wb')
        self.xvfb=subprocess.Popen(['Xvfb','-displayfd',str(writer),'-screen','0','3000x2000x24','-nolisten','tcp','-noreset'],pass_fds=(writer,),stdout=self.xlog,stderr=self.xlog)
        self.children.append(self.xvfb);os.close(writer)
        self.assertTrue(select.select([ready],[],[],5)[0])
        self.env=dict(os.environ,DISPLAY=':'+os.read(ready,30).decode().strip(),SDL_VIDEODRIVER='x11',SDL_RENDER_DRIVER='software')
        os.close(ready);self.x=X11(self.env['DISPLAY'])
        # SDL briefly maps its startup window before replacing it. X errors from
        # a vanished candidate are recoverable discovery races, not fatal exits.
        self.xerrors=[]
        @ctypes.CFUNCTYPE(ctypes.c_int,ctypes.c_void_p,ctypes.c_void_p)
        def xerror(display,error):
            data=ctypes.string_at(error,40)
            self.xerrors.append(dict(code=data[32],event=data.hex()));return 0
        self.xerror=xerror
        self.x.x.XSetErrorHandler.argtypes=[ctypes.c_void_p]
        self.x.x.XSetErrorHandler(xerror)
        self.observed.append(dict(observedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(),
            clientSHA256=hashlib.sha256(CLIENT.read_bytes()).hexdigest(),
            hostSHA256=self.digest,platform=os.uname()._asdict() if hasattr(os.uname(),'_asdict') else list(os.uname()),
            foot=ssh.run(foot,'--version').stdout.decode(errors='replace')))

    def tearDown(self):
        try:
            for path in self.home.glob('*.log'):
                (self.evidence/path.name).write_bytes(path.read_bytes())
            if self.path.exists():
                for name in ('owner.log','state','outcomes'):
                    source=self.path/name
                    if source.is_file():(self.evidence/name).write_bytes(source.read_bytes())
            (self.evidence/'observations.json').write_text(json.dumps(self.observed,indent=2))
            (self.evidence/'xerrors.json').write_text(json.dumps(self.xerrors))
            self.assertTrue(all(e['code'] in (3,9) for e in self.xerrors),'unexpected X11 error')
            self.x.close();self.xlog.close()
        finally:
            ssh.SSH.tearDown(self)
        # This entire PID/network namespace belongs to this test runner.
        remaining=self.processes()
        live=[p for p,comm,state,parent in remaining if p not in (1,os.getpid()) and state!='Z']
        (self.evidence/'cleanup.json').write_text(json.dumps(dict(live=live,processes=remaining)))
        self.assertEqual(live,[],'test process leak')

    def processes(self):
        result=[]
        for path in Path('/proc').glob('[0-9]*/stat'):
            try:
                fields=path.read_text().split();result.append((int(fields[0]),fields[1],fields[2],int(fields[3])))
            except FileNotFoundError:pass
        return sorted(result)

    def reap(self):
        for pid,comm,state,parent in self.processes():
            if state=='Z' and parent==os.getpid():
                try:os.waitpid(pid,os.WNOHANG)
                except ChildProcessError:pass

    def logout(self):
        def closed():
            self.reap()
            return not any(comm.startswith('(ssh') and pid!=self.server.pid for pid,comm,state,parent in self.processes())
        self.wait(closed,seconds=8)
        established=[line for line in Path('/proc/net/tcp').read_text().splitlines()[1:] if line.split()[3]=='01']
        self.assertEqual(established,[],'a hidden SSH channel remains established')

    def status(self,kind):
        value=self.cli('status','fixture');self.assertEqual(value.returncode,0,value.stderr)
        self.assertIn(kind.encode(),value.stdout);return value.stdout

    def start(self,font=1):
        nonce=os.urandom(16).hex();self.counter=self.home/'counter.log'
        r=self.cli('start','fixture','--',BUILD/'host/reconnect-client',self.counter,nonce,str(font))
        self.assertEqual(r.returncode,0,r.stderr)
        self.identity=r.stdout;self.pid=int(re.search(rb'pid=(\d+)',r.stdout)[1])
        self.wait(lambda:self.counter.exists() and 'FRAME generation=' in self.counter.read_text())
        self.counter_pid=int(re.search(r'pid=(\d+)',self.counter.read_text())[1])
        r=self.cli('exec','fixture','--','foot','--config=/dev/null','-w','830x450','-f',f'DejaVu Sans Mono:pixelsize={16*font}',
                   '/bin/sh','-i')
        self.assertEqual(r.returncode,0,r.stderr)
        self.foot_pid=int(re.search(rb'pid=(\d+)',r.stdout)[1])
        # foot can launch its utmp helper before the interactive shell.
        def shell_ready():
            self.shell_pid=interactive_shell_pid(self.foot_pid)
            return self.shell_pid is not None
        self.wait(shell_ready)
        self.assertEqual(Path(f'/proc/{self.foot_pid}/comm').read_text().strip(),'foot')
        self.sockets={p.name:(p.stat().st_ino,p.stat().st_mode) for p in self.path.iterdir() if p.is_socket()}
        self.install_stamp=(self.installed.stat().st_ino,self.installed.stat().st_mtime_ns)
        self.wait(lambda:self.generation()>2)
        self.logout()
        return nonce

    def generation(self):
        return int(re.findall(r'FRAME generation=(\d+)',self.counter.read_text())[-1])

    def stable(self,nonce):
        self.assertEqual(self.status('detached'),self.identity)
        for role,pid in (('host',self.pid),('counter',self.counter_pid),('foot',self.foot_pid),('shell',self.shell_pid)):
            self.assertTrue(Path(f'/proc/{pid}').exists(),f'{role} pid={pid} exited during reconnect')
        self.assertEqual(self.counter.read_text().count('IDENTITY '),1)
        self.assertIn('nonce='+nonce,self.counter.read_text())
        self.assertEqual(self.sockets,{p.name:(p.stat().st_ino,p.stat().st_mode) for p in self.path.iterdir() if p.is_socket()})
        self.assertEqual((self.installed.stat().st_ino,self.installed.stat().st_mtime_ns),self.install_stamp)
        self.assertEqual(len(list(self.directory.glob('host-*'))),1)

    def wait_for_viewer(self,p,w=1280,h=720):
        def rendered():
            if p.poll() is not None:
                self.fail('viewer exited before first frame: '+repr(p.communicate(timeout=2)))
            # XGetImage can lose a startup window after XGetWindowAttributes.
            # Rediscover the mapped ID until we see actual desktop pixels.
            if not self.x.find():
                return False
            # Resizing during SDL renderer initialization can leave the
            # renderer drawing the original viewport into a smaller window.
            if len(set(self.x.image(*self.x.size,discovering=True)))<=10:
                return False
            if self.x.size!=(w,h):
                self.x.x.XMoveWindow(self.x.d,self.x.window,0,0)
                self.x.resize(w,h)
                return False
            return True
        self.wait(rendered)
        self.x.focus(self.x.window)

    def begin(self,w=1280,h=720,display=1):
        self.serial+=1
        before=time.monotonic()
        p=subprocess.Popen([CLIENT,'--ssh-config',self.config,'attach','fixture'],env=dict(self.env,SDL_VIDEO_X11_SCALING_FACTOR=str(display)),stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
        self.children.append(p)
        self.wait_for_viewer(p,w,h)
        self.observed.append(dict(view=self.serial,width=w,height=h,displayScale=display,reconnectSeconds=time.monotonic()-before))
        return p

    def type(self,text):
        for char in text:
            if char=='>':
                self.x.key(0xffe1,1);self.x.type('.');self.x.key(0xffe1,0)
            elif char=='\n':self.x.key(0xff0d,1);self.x.key(0xff0d,0)
            else:self.x.type(char)

    def image(self,name,w,h):
        (self.evidence/(name+'.ppm')).write_bytes(f'P6\n{w} {h}\n255\n'.encode()+self.x.image(w,h))

    def finish(self,p,code=0):
        out,err=p.communicate(timeout=10)
        (self.evidence/f'client-{self.serial}.log').write_bytes(out+err)
        if code is not None:self.assertEqual(p.returncode,code,err)
        self.assertEqual(out,b'');return err

    def drop_transport(self,p):
        candidates=[];pending=[p.pid]
        while pending:
            pid=pending.pop()
            for child in Path(f'/proc/{pid}/task/{pid}/children').read_text().split():
                child=int(child);pending.append(child)
                if Path(f'/proc/{child}/comm').read_text().strip()=='ssh':candidates.append(child)
        self.assertEqual(len(candidates),1)
        os.kill(candidates[0],signal.SIGKILL)
        self.finish(p,code=None);self.assertNotEqual(p.returncode,0)

    def metrics(self):
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(4);s.connect(str(self.path/'control'))
            generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',relay.line(s))[1].decode())
            s.sendall(relay.frame(11,generation,body=struct.pack('!II',0,0)))
            h=relay.HEADER.unpack(relay.exact(s,48));self.assertEqual(h[1:4],(0x800b,0,64))
            result=dict(zip(pacing.FIELDS,struct.unpack('!16I',relay.exact(s,64))))
            self.assertLessEqual(result['queue_peak'],result['packet_cap']+result['queue_cap'])
            return result

    def raw(self,slow=False):
        p=subprocess.Popen([CLIENT,'--ssh-relay',self.config,'fixture','attach'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        self.children.append(p)
        if slow:fcntl.fcntl(p.stdout,fcntl.F_SETPIPE_SZ,4096)
        greeting=relay.line(p.stdout)
        generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',greeting)[1].decode())
        lease=bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})',greeting)[1].decode())
        self.assertEqual(relay.exact(p.stdout,len(wire.QUERY)),wire.QUERY)
        p.stdin.write(relay.frame(9,generation,lease,wire.REPLIES));p.stdin.flush()
        return p,generation,lease

    def first_frame(self,slow=False):
        noise_pid=None
        if slow:
            noise_log=self.home/'noise.log'
            r=self.cli('exec','fixture','--',BUILD/'host/scene-client','--noise',noise_log)
            self.assertEqual(r.returncode,0,r.stderr)
            noise_pid=int(re.search(rb'pid=(\d+)',r.stdout)[1])
            self.wait(lambda:noise_log.exists() and noise_log.read_text().count('CALLBACK')>2)
        p,g,l=self.raw(slow)
        if slow:
            start=self.generation();a=self.metrics();time.sleep(.45);b=self.metrics()
            self.assertGreater(self.generation(),start);self.assertGreater(b['callbacks'],a['callbacks'])
            self.assertGreater(b['queue_peak'],1_000_000,'reader did not apply meaningful backpressure')
            self.observed.append(dict(slowReaderBefore=a,slowReaderAfter=b))
        stream=bytearray();deadline=time.monotonic()+8
        while not re.search(rb'\x1b\[=1n$',stream[-16:]):
            self.assertLess(time.monotonic(),deadline)
            self.assertTrue(select.select([p.stdout],[],[],2)[0])
            chunk=os.read(p.stdout.fileno(),65536);self.assertTrue(chunk);stream.extend(chunk)
            self.assertLess(len(stream),4_700_000)
            if slow:time.sleep(.001)
        rects=list(re.finditer(rb'\x1bP=1;(\d+);(\d+);(\d+);(\d+);(\d+)r([^\x1b]+)\x1b\\',stream))
        self.assertEqual(len(rects),1)
        r=rects[0];self.assertEqual(tuple(map(int,r.groups()[:4])),(0,0,1280,720))
        compressed=base64.b64decode(r[6]+b'='*((-len(r[6]))%4));self.assertEqual(len(compressed),int(r[5]))
        rgb=zlib.decompress(compressed);self.assertEqual(len(rgb),1280*720*3)
        name=f'frame-{self.serial}-{len(self.observed)}';(self.evidence/(name+'.stream')).write_bytes(wire.QUERY+stream)
        decoded=self.evidence/(name+'.rgb');replies=self.evidence/(name+'.replies')
        result=subprocess.run([BUILD/'host/wire-decoder','reference','1280','720','160','45',decoded,replies],input=wire.QUERY+stream,capture_output=True,timeout=10)
        self.assertEqual(result.returncode,0,result.stderr);self.assertEqual(decoded.read_bytes(),rgb)
        self.assertTrue(replies.read_bytes().endswith(b'\x1b[=1n'))
        self.observed.append(dict(firstFrameBytes=len(stream),fullRectangle=[0,0,1280,720],metrics=self.metrics()))
        p.stdin.write(relay.frame(6,g,l));p.stdin.flush();p.communicate(timeout=8)
        self.assertEqual(p.returncode,0);self.logout()
        if noise_pid:
            self.assertEqual(Path(f'/proc/{noise_pid}/exe').resolve(),(BUILD/'host/scene-client').resolve())
            os.kill(noise_pid,signal.SIGTERM)
            self.wait(lambda:not Path(f'/proc/{noise_pid}').exists())

    def test_one_line_terminal_scroll(self):
        # Fill a real PTY, then advance exactly one row on demand. Hide the
        # blinking text caret so only the terminal contents change.
        script=r"""
from pathlib import Path
import random,time
rng=random.Random(44)
def line():
    return ''.join(chr(rng.randrange(65,91)) for _ in range(60))
print('\033[?25l'+'\n'.join(line() for _ in range(60)),end='',flush=True)
Path('/tmp/remote/filled').touch()
while not Path('/tmp/remote/advance').exists(): time.sleep(.01)
print('\n'+line(),end='',flush=True)
time.sleep(30)
"""
        result=self.cli('start','fixture','--','foot','--config=/dev/null','-w','830x450',
                        '-f','DejaVu Sans Mono:pixelsize=16','/usr/bin/python3','-c',script)
        self.assertEqual(result.returncode,0,result.stderr)
        self.wait(lambda:(self.home/'filled').exists())
        self.wait(lambda:self.metrics()['generation']>=2)
        p,g,l=self.raw()
        first,number=pacing.Pacing.read_frame(self,p)
        self.assertEqual(number,1)
        p.stdin.write(relay.frame(9,g,l,b'\x1b[=1n'));p.stdin.flush()
        (self.home/'advance').touch()
        second,number=pacing.Pacing.read_frame(self,p)
        self.assertEqual(number,2)
        (self.evidence/'scroll.stream').write_bytes(wire.QUERY+first+second)
        self.assertRegex(second,rb'^\x1b\[=1;1;[0-9;]+v')
        p.stdin.write(relay.frame(6,g,l));p.stdin.flush();p.communicate(timeout=8)
        self.assertEqual(p.returncode,0);self.logout()
        # Compare the reconstruction to a fresh, independent full snapshot.
        p,g,l=self.raw();refresh,number=pacing.Pacing.read_frame(self,p)
        self.assertEqual(number,1)
        p.stdin.write(relay.frame(6,g,l));p.stdin.flush();p.communicate(timeout=8)
        self.assertEqual(p.returncode,0)
        def decode(name,stream):
            path=self.evidence/name
            result=subprocess.run([BUILD/'host/wire-decoder','guard','1280','720','160','45',path,
                                   self.evidence/(name+'.replies')],input=wire.QUERY+stream,timeout=10)
            self.assertEqual(result.returncode,0)
            return path.read_bytes()
        new=decode('scrolled',first+second)
        self.assertEqual(new,decode('fresh',refresh))
        old=(self.evidence/'scrolled.frame1.rgb').read_bytes()
        plain=subprocess.check_output([BUILD/'host/wire-tool','delta','1280','720','2','0'],input=old+new,timeout=5)
        self.assertLess(len(second),len(plain))
        self.observed.append(dict(scrollBytes=len(second),plainBytes=len(plain)))
        self.assertEqual(self.cli('stop','fixture').returncode,0)

    def test_partial_terminal_and_counter_24_cycles_matrix(self):
        cycles=0
        for w,h in ((1280,720),(1024,768)):
            for font in (1,2):
                nonce=self.start(font)
                base_fds=None
                base_processes=None
                for display in (1,2):
                    for turn in range(3):
                        name=f'{w}x{h}-f{font}-d{display}-c{turn}'
                        p=self.begin(w,h,display)
                        # Exercise keyboard focus/input against the counter before foot.
                        if turn==0:
                            self.x.key(0xffe9,1);self.x.key(0xffbe,1);self.x.key(0xffbe,0);self.x.key(0xffe9,0)
                            inputs=self.counter.read_text().count('TEXT 61')
                            self.x.type('a');self.wait(lambda:self.counter.read_text().count('TEXT 61')==inputs+1)
                            self.image(name+'-counter-before',w,h)
                            self.x.key(0xffe9,1);self.x.key(0xffbe,1);self.x.key(0xffbe,0);self.x.key(0xffe9,0)
                        self.type('echo half');time.sleep(.15);self.image(name+'-terminal-before',w,h)
                        # Toplevels start at 40,50. Compare the left glyph
                        # columns on every row; the partial command's blinking
                        # cursor lies to their right at both font sizes.
                        def text_region():
                            rgb=self.x.image(w,h);vh=w*720//1280;top=(h-vh)//2
                            return b''.join(rgb[(y*w+int(45*w/1280))*3:(y*w+int(110*w/1280))*3]
                                for y in range(top+int(55*vh/720),top+int(480*vh/720)))
                        partial=text_region()
                        self.assertGreater(len(set(partial)),3,'prompt comparison region contains no glyphs')
                        old=self.generation()
                        if cycles%2:self.drop_transport(p)
                        else:viewer.Viewer.shortcut(self,'D');self.finish(p)
                        self.logout();logout_generation=self.generation()
                        self.wait(lambda:self.generation()>logout_generation+2);self.logout();self.stable(nonce)
                        self.first_frame(slow=cycles==0)
                        p=self.begin(w,h,display);self.image(name+'-terminal-after',w,h)
                        self.assertEqual(text_region(),partial,'terminal partial text changed on reconnect')
                        if turn==0:
                            self.x.key(0xffe9,1);self.x.key(0xffbe,1);self.x.key(0xffbe,0);self.x.key(0xffe9,0)
                            self.image(name+'-counter-after',w,h)
                            self.x.key(0xffe9,1);self.x.key(0xffbe,1);self.x.key(0xffbe,0);self.x.key(0xffe9,0)
                        output=self.home/f'result{cycles}'
                        self.type('way > '+str(output)+'\n')
                        self.wait(lambda:output.exists() and output.read_text()=='halfway\n')
                        self.image(name+'-terminal-finished',w,h)
                        viewer.Viewer.shortcut(self,'D');self.finish(p);self.logout();self.stable(nonce)
                        fds={pid:len(list(Path(f'/proc/{pid}/fd').iterdir())) for pid in (self.pid,self.counter_pid,self.foot_pid,self.shell_pid)}
                        if base_fds is None:base_fds=fds
                        self.assertEqual(fds,base_fds)
                        live=[(pid,comm) for pid,comm,state,parent in self.processes() if state!='Z']
                        if base_processes is None:base_processes=live
                        self.assertEqual(live,base_processes)
                        self.observed.append(dict(cycle=cycles,kind='abrupt' if cycles%2 else 'detach',nonce=nonce,instance=self.identity.decode(),socketInodes=self.sockets,installStamp=self.install_stamp,generationBefore=old,generationAtLogout=logout_generation,generationAfter=self.generation(),fds=fds,processes=live,output=output.read_text(),partialTextSHA256=hashlib.sha256(partial).hexdigest()))
                        cycles+=1
                self.assertEqual(self.cli('stop','fixture').returncode,0);self.logout()
                self.wait(lambda:not Path(f'/proc/{self.pid}').exists() or Path(f'/proc/{self.pid}/stat').read_text().split()[2]=='Z')
                self.reap();self.status('absent')
                (self.evidence/f'{w}x{h}-f{font}-counter.log').write_bytes(self.counter.read_bytes())
        self.assertEqual(cycles,24)

    def test_slow_reader_busy_and_fresh_full_frame(self):
        nonce=self.start()
        self.first_frame(slow=True);self.stable(nonce)
        contenders=[subprocess.Popen([CLIENT,'--ssh-config',self.config,'attach','fixture'],env=self.env,stdout=subprocess.PIPE,stderr=subprocess.PIPE) for _ in range(2)]
        self.children.extend(contenders)
        self.wait(lambda:sum(p.poll() is not None for p in contenders)==1)
        winner=next(p for p in contenders if p.poll() is None)
        loser=next(p for p in contenders if p.poll() is not None)
        out,err=loser.communicate(timeout=5);self.assertEqual(loser.returncode,4,err);self.assertIn(b'BUSY',err)
        p=winner
        self.wait_for_viewer(p)
        viewer.Viewer.shortcut(self,'D');self.finish(p);self.logout()
        self.first_frame();self.stable(nonce)

    def test_lifecycle_and_forced_recovery(self):
        previous=None
        for action in ('quit','stop-detached','terminal-int','term','kill'):
            self.start();identity=self.identity
            if previous:self.assertNotEqual(identity,previous)
            owned=(self.pid,self.counter_pid,self.foot_pid,self.shell_pid)
            if action in ('quit','terminal-int'):
                p=self.begin()
                if action=='quit':viewer.Viewer.shortcut(self,'Q')
                else:os.killpg(p.pid,signal.SIGINT)
                self.assertIn(b'stop confirmed',self.finish(p))
            elif action=='stop-detached':self.assertEqual(self.cli('stop','fixture').returncode,0)
            else:
                self.assertEqual(Path(f'/proc/{self.pid}/exe').resolve(),self.installed)
                os.kill(self.pid,signal.SIGTERM if action=='term' else signal.SIGKILL)
            self.logout()
            # SIGTERM cleanup can outlast SSH logout. After SIGKILL the test
            # runner also inherits the disconnected clients as they exit.
            def all_exited():
                self.reap()
                return all(not Path(f'/proc/{p}').exists() for p in owned)
            self.wait(all_exited)
            self.status('absent')
            self.observed.append(dict(exitPath=action,instance=identity.decode(),remainingOwned=[]))
            previous=identity
        self.start();self.assertNotEqual(self.identity,previous)
        self.assertEqual(self.cli('stop','fixture').returncode,0);self.logout();self.status('absent')


if __name__=='__main__':unittest.main(verbosity=2)
