# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real loopback OpenSSH, synthetic account, empty homes and test-only trust."""
import base64
import ctypes
import fcntl
import pty
import select
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import sys
import time
import unittest

ROOT=Path(__file__).resolve().parents[1]
BUILD=Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
VERSION=(ROOT/'VERSION').read_text().strip()
HOST=BUILD/'host/plan-b-remote-host'
CLIENT=ROOT/'build/client/viewer/plan-b-remote'
if os.readlink('/proc/self/ns/pid')==os.environ.get('PLAN_B_REMOTE_TEST_PARENT_PID_NS') or not os.environ.get('PLAN_B_REMOTE_TEST_PARENT_PID_NS'):
    raise SystemExit('SSH checks require tools/check ssh isolated namespaces')
assert ctypes.CDLL(None).prctl(36,1,0,0,0)==0
EVIDENCE=BUILD/'ssh-evidence';EVIDENCE.mkdir(exist_ok=True)


def run(*args,env=None,timeout=35):
    return subprocess.run(list(map(str,args)),capture_output=True,env=env,timeout=timeout)


class SSH(unittest.TestCase):
    def wait(self,condition,seconds=6):
        end=time.monotonic()+seconds
        while not condition():
            if time.monotonic()>end:self.fail('bounded observation expired')
            time.sleep(.01)

    def setUp(self):
        self.root=Path(tempfile.mkdtemp(prefix='ssh-'))
        self.home=Path('/tmp/remote');self.home.mkdir(exist_ok=True);self.home.chmod(0o700)
        Path('/tmp/local').mkdir(exist_ok=True)
        Path('/run/sshd').mkdir(exist_ok=True)
        uid,gid=os.getuid(),os.getgid()
        Path('/etc/passwd').write_text(f'demo:x:{uid}:{gid}:Fixture:/tmp/remote:/bin/sh\n')
        Path('/etc/group').write_text(f'demo:x:{gid}:\n')
        Path('/etc/nsswitch.conf').write_text('passwd: files\ngroup: files\nshadow: files\n')
        for name in ['host','identity']:
            result=run('ssh-keygen','-q','-t','ed25519','-N','','-f',self.root/name)
            self.assertEqual(result.returncode,0,result.stderr)
        listener=socket.socket();listener.bind(('127.0.0.1',0));self.port=listener.getsockname()[1];listener.close()
        self.server_config=self.root/'sshd_config'
        self.server_config.write_text(f'''Port {self.port}
ListenAddress 127.0.0.1
HostKey {self.root}/host
PidFile {self.root}/sshd.pid
AuthorizedKeysFile {self.root}/identity.pub
StrictModes no
UsePAM no
PasswordAuthentication no
KbdInteractiveAuthentication no
PubkeyAuthentication yes
LogLevel VERBOSE
SetEnv LANG=C.UTF-8
''')
        self.known=self.root/'known_hosts'
        self.known.write_text(f'[127.0.0.1]:{self.port} '+(self.root/'host.pub').read_text())
        self.config=self.root/'config'
        self.config.write_text(f'''Host fixture
 HostName 127.0.0.1
 Port {self.port}
 User demo
 IdentityFile {self.root}/identity
 IdentitiesOnly yes
 BatchMode yes
 StrictHostKeyChecking yes
 UserKnownHostsFile {self.known}
 GlobalKnownHostsFile /dev/null
 LogLevel ERROR
''')
        self.server_log=(self.root/'sshd.log').open('wb')
        self.server=subprocess.Popen(['/usr/sbin/sshd','-D','-e','-f',self.server_config],stdout=self.server_log,stderr=subprocess.STDOUT)
        self.children=[]
        def listening():
            try:
                with socket.create_connection(('127.0.0.1',self.port),.1):return True
            except OSError:return False
        self.wait(listening)
        self.digest=hashlib.sha256(HOST.read_bytes()).hexdigest()
        self.directory=self.home/'.local/lib/plan-b-remote'
        self.installed=self.directory/(f'host-{VERSION}-'+self.digest)

    def tearDown(self):
        # Stop only the owner in this private PID/runtime namespace. Adopted
        # children are reaped after owned sshd/clients settle.
        run(HOST,'stop',timeout=10)
        for child in self.children:
            if child.poll() is None:child.terminate()
            try:child.communicate(timeout=3)
            except subprocess.TimeoutExpired:child.kill();child.communicate(timeout=3)
        self.server.terminate();self.server.wait(timeout=5);self.server_log.close()
        deadline=time.monotonic()+3
        while time.monotonic()<deadline:
            try:
                pid,status=os.waitpid(-1,os.WNOHANG)
                if not pid:time.sleep(.01)
            except ChildProcessError:break
        target=EVIDENCE/self._testMethodName;target.mkdir(exist_ok=True)
        shutil.copyfile(self.root/'sshd.log',target/'sshd.log')
        (target/'cleanup.json').write_text(json.dumps({'owner_status':run(HOST,'status').stdout.decode(),'upload_temps':list(map(str,self.directory.glob('.upload.*'))),'sshd_reaped':self.server.returncode is not None}))
        shutil.rmtree(self.root);shutil.rmtree(self.home)
        shutil.rmtree(Path(f'/tmp/plan-b-remote-{os.getuid()}'),ignore_errors=True)

    def cli(self,*args,config=None):
        return run(CLIENT,'--ssh-config',config or self.config,*args)

    def restart_with_path(self,path,system=True):
        self.server.terminate();self.server.wait(timeout=5)
        search=str(path)+(':/usr/bin:/bin' if system else '')
        self.server_config.write_text(self.server_config.read_text().replace('SetEnv LANG=C.UTF-8',f'SetEnv LANG=C.UTF-8 PATH={search}'))
        self.server=subprocess.Popen(['/usr/sbin/sshd','-D','-e','-f',self.server_config],stdout=self.server_log,stderr=subprocess.STDOUT)
        def listening():
            try:
                with socket.create_connection(('127.0.0.1',self.port),.1):return True
            except OSError:return False
        self.wait(listening)

    def restrict_to_bootstrap_tools(self):
        # Exclude system foot even when installed on the CI runner.
        tools=self.home/'bin';tools.mkdir()
        for name in 'sh uname id mkdir stat sha256sum flock mktemp dd timeout tar gzip mv wc rm chmod base64 sleep cat'.split():
            (tools/name).symlink_to(shutil.which(name))
        self.restart_with_path(tools,system=False)

    def test_missing_xwayland_warns_only_at_creation(self):
        # sshd uses the first SetEnv directive. Keep the override alongside
        # LANG and PATH so a runner's installed Xwayland cannot mask this case.
        self.server_config.write_text(self.server_config.read_text().replace(
            'SetEnv LANG=C.UTF-8', 'SetEnv LANG=C.UTF-8 WLR_XWAYLAND=/absent-Xwayland'))
        self.restart_with_path('/usr/bin')
        probe = run('ssh', '-F', self.config, 'fixture', 'printenv WLR_XWAYLAND')
        self.assertEqual(probe.stdout, b'/absent-Xwayland\n', probe.stderr)
        result = self.cli('start', 'fixture', '--', '/bin/sleep', '600')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b'Xwayland executable not found', result.stderr)
        self.assertIn(b'detached instance=', result.stdout)
        again = self.cli('start', 'fixture')
        self.assertEqual(again.stdout, result.stdout)
        self.assertEqual(again.stderr, b'')

    def test_corrupt_or_interrupted_terminal_never_published(self):
        self.restrict_to_bootstrap_tools()
        self.assertEqual(self.cli('status','fixture').returncode,0)
        self.assertFalse(list(self.directory.glob('foot-*')))
        data=(BUILD/'foot.tar.gz').read_bytes()
        digest=hashlib.sha256(data).hexdigest()
        # The last case passes the archive check but fails the file manifest.
        for payload in (data[:4096], data[:-1]+bytes([data[-1]^1]), data):
            child=self.bootstrap_for_digest(self.digest,HOST)
            child.stdin.write(b'PBRARGS/1 start 0\n');child.stdin.flush()
            self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 foot\n')
            child.stdin.write(f'PBRFOOT/1 {digest} {len(data)} {"0"*64}\n'.encode());child.stdin.flush()
            self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 foot-upload\n')
            out,err=child.communicate(payload,timeout=30)
            self.assertNotEqual(child.returncode,0,(out,err))
            self.assertIn(b'foot verification failed',err)
            for pattern in ('.upload.*','.foot.*','foot-*'):
                self.assertFalse(list(self.directory.glob(pattern)))
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_first_upload_cache_hit_status_and_stop(self):
        result=self.cli('status','fixture')
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual(result.stdout,b'PLAN-B-REMOTE/1 absent\n');self.assertEqual(result.stderr,b'')
        self.assertEqual(self.installed.read_bytes(),HOST.read_bytes())
        self.assertEqual(self.installed.stat().st_mode&0o777,0o700)
        stamp=self.installed.stat().st_mtime_ns
        result=self.cli('start','fixture','--','/bin/sleep','600')
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertIn(b'detached instance=',result.stdout)
        again=self.cli('status','fixture');self.assertEqual(again.stdout,result.stdout)
        extra=self.cli('exec','fixture','--','/bin/sleep','600')
        self.assertEqual(extra.returncode,0,extra.stderr);self.assertRegex(extra.stdout,rb'^EXEC pid=[0-9]+\n$')
        self.assertEqual(self.cli('status','fixture').stdout,result.stdout)
        self.assertEqual(self.installed.stat().st_mtime_ns,stamp)
        self.assertEqual(self.cli('stop','fixture').returncode,0)
        self.assertEqual(self.cli('stop','fixture').returncode,0)

    def test_concurrent_empty_home_one_upload_one_owner(self):
        for _ in range(6):
            self.children.append(subprocess.Popen([CLIENT,'--ssh-config',self.config,'start','fixture','--','/bin/sleep','600'],stdout=subprocess.PIPE,stderr=subprocess.PIPE))
        outputs=[]
        for child in self.children:
            out,err=child.communicate(timeout=35);self.assertEqual(child.returncode,0,err);outputs.append(out)
        self.assertEqual(len(set(outputs)),1)
        self.assertEqual(len(list(self.directory.glob('host-*'))),1)
        self.assertEqual(list(self.directory.glob('.upload.*')),[])

    def test_remote_viewer_detach_quit_signal_and_loss(self):
        from input import X11
        from viewer import Viewer, read_display
        ready,writer=os.pipe();xlog=(self.root/'xvfb.log').open('wb')
        xvfb=subprocess.Popen(['Xvfb','-displayfd',str(writer),'-screen','0','1280x720x24','-nolisten','tcp'],pass_fds=(writer,),stdout=xlog,stderr=xlog)
        self.children.append(xvfb)
        os.close(writer)
        self.addCleanup(xlog.close)
        self.addCleanup(lambda: (xvfb.terminate(),xvfb.wait(timeout=5)) if xvfb.poll() is None else None)
        self.env=dict(os.environ,DISPLAY=read_display(ready),SDL_VIDEODRIVER='x11')
        result=self.cli('start','fixture','--','/bin/sleep','600');self.assertEqual(result.returncode,0,result.stderr)
        identity=result.stdout.split(b'instance=')[1]
        def begin(default=False):
            args=['fixture','--','/bin/sleep','600'] if default else ['attach','fixture']
            child=subprocess.Popen([CLIENT,'--ssh-config',self.config,*args],env=self.env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
            self.children.append(child)
            # SDL creates helper windows before the viewer can accept input.
            # Wait for the mapped viewer and its first desktop pixel.
            display=X11(self.env['DISPLAY'])
            try:
                # Read the Xvfb root while SDL replaces its startup window.
                display.window=display.root
                self.wait(lambda:display.image(1,1)==bytes.fromhex('204080'))
                display.window=0
                self.wait(display.find)
                display.focus(display.window)
            finally:
                display.close()
            self.assertIn(b'attached instance=',run(HOST,'status').stdout)
            return child
        child=begin()
        second=run(CLIENT,'--ssh-config',self.config,'attach','fixture',env=self.env)
        self.assertEqual(second.returncode,4,second.stderr);self.assertEqual(second.stdout,b'')
        self.assertIn(b'BUSY',second.stderr)
        Viewer.shortcut(self,'D');out,err=child.communicate(timeout=10)
        self.assertEqual(child.returncode,0,err);self.assertEqual(out,b'')
        self.assertEqual(run(HOST,'status').stdout.split(b'instance=')[1],identity)
        child=begin();child.kill();child.communicate(timeout=5)
        self.wait(lambda:b'detached instance=' in run(HOST,'status').stdout)
        self.assertEqual(run(HOST,'status').stdout.split(b'instance=')[1],identity)
        child=begin();Viewer.shortcut(self,'Q');out,err=child.communicate(timeout=10)
        self.assertEqual(child.returncode,0,err);self.assertEqual(out,b'');self.assertIn(b'stop confirmed',err)
        child=begin(True);os.killpg(child.pid,signal.SIGINT);out,err=child.communicate(timeout=10)
        self.assertEqual(child.returncode,0,err);self.assertEqual(out,b'');self.assertIn(b'stop confirmed',err)
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_literal_empty_newline_arguments_locale_and_stderr(self):
        script=self.home/'app.py'
        script.write_text('import os,sys,json,time\nopen(sys.argv[1],"w").write(json.dumps([sys.argv[2:],os.getenv("LC_ALL"),os.getenv("LANG")]))\ntime.sleep(600)\n')
        args=['','line\n\n',"' ; $(touch /tmp/INJECTED) * ? \\",'-leading']
        path=self.home/'args.json'
        result=self.cli('start','fixture','--','/usr/bin/python3',script,path,*args)
        self.assertEqual(result.returncode,0,result.stderr);self.wait(path.exists)
        actual=json.loads(path.read_text());self.assertEqual(actual[0],args)
        self.assertNotEqual(actual[1],'C');self.assertEqual(actual[2],'C.UTF-8');self.assertFalse(Path('/tmp/INJECTED').exists())
        rc=self.home/'.ssh/rc';rc.parent.mkdir();rc.write_text('echo startup-noise\necho remote-diagnostic >&2\n')
        result=self.cli('status','fixture');self.assertEqual(result.returncode,0,result.stderr)
        self.assertNotIn(b'startup-noise',result.stdout)
        self.assertIn(b'startup-noise',result.stderr);self.assertIn(b'remote-diagnostic',result.stderr)

    def bootstrap(self):
        script=(CLIENT.parent/'bootstrap.sh').read_text()
        command="sh -c '"+script.replace("'","'\\''")+"'"
        child=subprocess.Popen(['ssh','-T','-F',self.config,'fixture',command],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        self.children.append(child)
        self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 Linux x86_64\n')
        child.stdin.write(f'PBRPAYLOAD/1 {self.digest} {HOST.stat().st_size}\n'.encode());child.stdin.flush()
        self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 upload\n')
        return child

    def test_interrupted_and_corrupt_upload_cleanup(self):
        for corrupt in [False,True]:
            child=self.bootstrap();data=bytearray(HOST.read_bytes())
            if corrupt:data[len(data)//2]^=128
            else:data=data[:1000]
            out,err=child.communicate(bytes(data),timeout=30)
            self.assertNotEqual(child.returncode,0,(out,err))
            self.assertFalse(self.installed.exists())
            self.assertEqual(list(self.directory.glob('.upload.*')),[])
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_cache_verification_permissions_and_version_mismatch_preserve_owner(self):
        result=self.cli('start','fixture','--','/bin/sleep','600');self.assertEqual(result.returncode,0,result.stderr)
        original=result.stdout
        self.installed.chmod(0o755)
        result=self.cli('stop','fixture');self.assertNotEqual(result.returncode,0)
        self.assertIn(b'cached host verification failed',result.stderr)
        self.installed.chmod(0o700)
        backup=self.root/'executing-host';self.installed.rename(backup)
        data=bytearray(HOST.read_bytes());data[-1]^=1
        self.installed.write_bytes(data);self.installed.chmod(0o700)
        result=self.cli('stop','fixture');self.assertNotEqual(result.returncode,0)
        self.assertIn(b'cached host verification failed',result.stderr)
        self.assertEqual(run(HOST,'status').stdout,original)
        self.installed.unlink();backup.rename(self.installed)
        # Change the cached inode without touching the executing owner inode.
        other=self.root/'other';other.write_bytes(HOST.read_bytes()+b'new-version');other.chmod(0o700)
        newer=hashlib.sha256(other.read_bytes()).hexdigest()
        child=self.bootstrap_for_digest(newer,other)
        request=b'PBRARGS/1 stop 0\n'
        out,err=child.communicate(request,timeout=10)
        self.assertNotEqual(child.returncode,0)
        self.assertIn(b'version mismatch',err)
        self.assertEqual(run(HOST,'status').stdout,original)

    def bootstrap_for_digest(self,digest,binary):
        self.directory.mkdir(parents=True,exist_ok=True);self.directory.chmod(0o700)
        installed=self.directory/(f'host-{VERSION}-'+digest);shutil.copyfile(binary,installed);installed.chmod(0o700)
        script=(CLIENT.parent/'bootstrap.sh').read_text();command="sh -c '"+script.replace("'","'\\''")+"'"
        child=subprocess.Popen(['ssh','-T','-F',self.config,'fixture',command],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE);self.children.append(child)
        self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 Linux x86_64\n')
        child.stdin.write(f'PBRPAYLOAD/1 {digest} {binary.stat().st_size}\n'.encode());child.stdin.flush()
        self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 cached\n');self.assertEqual(child.stdout.readline(),b'PBRBOOT/1 staged\n')
        return child

    def test_unwritable_directory_denied_login_and_changed_host_key(self):
        self.directory.mkdir(parents=True);self.directory.chmod(0o500)
        result=self.cli('start','fixture','--','/bin/sleep','600');self.assertNotEqual(result.returncode,0)
        self.directory.chmod(0o700)
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')
        denied=self.root/'denied';denied.write_text(self.config.read_text().replace('User demo','User nobody'))
        result=self.cli('start','fixture',config=denied);self.assertNotEqual(result.returncode,0)
        self.known.write_text(f'[127.0.0.1]:{self.port} '+(self.root/'identity.pub').read_text())
        result=self.cli('start','fixture');self.assertNotEqual(result.returncode,0)
        self.assertIn(b'HOST IDENTIFICATION HAS CHANGED',result.stderr)
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_unsupported_cpu_stops_before_upload(self):
        fake=self.root/'fakebin';fake.mkdir()
        uname=fake/'uname'
        uname.write_text('#!/bin/sh\nif [ "$1" = -m ]; then echo aarch64; else exec /usr/bin/uname "$@"; fi\n');uname.chmod(0o700)
        self.restart_with_path(fake)
        result=self.cli('start','fixture','--','/bin/sleep','600')
        self.assertNotEqual(result.returncode,0)
        self.assertIn(b'unsupported remote platform',result.stderr)
        self.assertFalse(self.directory.exists())
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_killed_client_during_slow_upload_cannot_launch_app(self):
        fake=self.root/'fakebin';fake.mkdir()
        dd=fake/'dd';dd.write_text('#!/bin/sh\nsleep 2\nexec /usr/bin/dd "$@"\n');dd.chmod(0o700)
        self.restart_with_path(fake)
        app=self.home/'launched'
        child=subprocess.Popen([CLIENT,'--ssh-config',self.config,'start','fixture','--',BUILD/'host/process-client',app,'direct'],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        self.children.append(child)
        self.wait(lambda:bool(list(self.directory.glob('.upload.*'))))
        self.assertTrue(all(path.stat().st_size==0 for path in self.directory.glob('.upload.*')))
        child.kill();child.communicate(timeout=6)
        self.wait(lambda:not list(self.directory.glob('.upload.*')),seconds=7)
        self.assertFalse(app.exists())
        self.assertEqual(run(HOST,'status').stdout,b'PLAN-B-REMOTE/1 absent\n')

    def test_management_preserves_descriptor_flags_and_internal_tty_rejected(self):
        source=(self.root/'stdin').open('wb+');target=(self.root/'stdout').open('wb+')
        try:
            before=[fcntl.fcntl(f.fileno(),fcntl.F_GETFL) for f in [source,target]]
            result=subprocess.run([CLIENT,'--ssh-config',self.config,'status','fixture'],stdin=source,stdout=target,stderr=subprocess.PIPE,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual([fcntl.fcntl(f.fileno(),fcntl.F_GETFL) for f in [source,target]],before)
            self.assertEqual(source.tell(),0)
        finally:source.close();target.close()
        master,slave=pty.openpty()
        try:
            result=subprocess.run([CLIENT,'--ssh-relay',self.config,'fixture','attach'],stdout=slave,stderr=subprocess.PIPE,timeout=5)
            self.assertEqual(result.returncode,2)
            self.assertIn(b'requires a pipe',result.stderr)
        finally:os.close(master);os.close(slave)

    def test_interactive_host_trust_uses_foreground_tty(self):
        unknown=self.root/'unknown_hosts';unknown.write_text('')
        config=self.root/'ask-config'
        config.write_text(self.config.read_text().replace('BatchMode yes','BatchMode no').replace('StrictHostKeyChecking yes','StrictHostKeyChecking ask').replace(str(self.known),str(unknown)))
        pid,master=pty.fork()
        if not pid:
            os.execv(CLIENT,[str(CLIENT),'--ssh-config',str(config),'status','fixture'])
            os._exit(127)
        output=bytearray();done=False
        try:
            end=time.monotonic()+8
            while b'Are you sure you want to continue connecting' not in output and time.monotonic()<end:
                if select.select([master],[],[],.2)[0]:output.extend(os.read(master,4096))
            self.assertIn(b'Are you sure you want to continue connecting',output)
            os.write(master,b'no\n')
            end=time.monotonic()+5
            while time.monotonic()<end:
                observed,status=os.waitpid(pid,os.WNOHANG)
                if observed:
                    done=True;self.assertNotEqual(status,0);break
                if select.select([master],[],[],.1)[0]:
                    try:output.extend(os.read(master,4096))
                    except OSError:pass
            self.assertTrue(done,'client did not settle after refused trust')
            self.assertFalse(self.directory.exists())
        finally:
            if not done:
                os.kill(pid,signal.SIGKILL);os.waitpid(pid,0)
            os.close(master)


if __name__=='__main__':unittest.main(verbosity=2)
