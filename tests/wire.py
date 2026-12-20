# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Byte-level profile guards, pinned VT oracle, and actual lease sender streams."""
import base64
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
import owner
import relay
import windows

BUILD=owner.BUILD
ROOT=Path(__file__).resolve().parents[1]
QUERY=b'\x1b[=1s\x1b[c'
REPLIES=b'\x1b[=1;15;96s\x1b[?63;4c'
GOLDEN=b'\x1bP=1;0;0;3;4;44reJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVk1dQVFIGAB5+Anc\x1b\\'


def prefix(width=3,height=4,columns=3,rows=4):
    return QUERY+b'\x1b[=1;5s'+f'\x1b[=1;{width};{height};{columns};{rows}t'.encode()


def rectangle(raw,x=0,y=0,w=3,h=4,z=None):
    z=zlib.compress(raw) if z is None else z
    return f'\x1bP=1;{x};{y};{w};{h};{len(z)}r'.encode()+base64.b64encode(z).rstrip(b'=')+b'\x1b\\'


class Codec(unittest.TestCase):
    def setUp(self):
        root=BUILD/'wire-evidence';root.mkdir(exist_ok=True)
        self.root=Path(tempfile.mkdtemp(prefix=self._testMethodName+'-',dir=root));self.serial=0

    def decode(self,stream,mode='guard',geometry=(3,4,3,4)):
        self.serial+=1; output=self.root/f'{mode}-{self.serial}.rgb'; replies=self.root/f'{mode}-{self.serial}.replies'
        (self.root/f'{mode}-{self.serial}.stream').write_bytes(stream)
        result=subprocess.run([BUILD/'host/wire-decoder',mode,*map(str,geometry),output,replies],
                              input=stream,capture_output=True,timeout=5)
        (self.root/f'{mode}-{self.serial}.log').write_bytes(result.stdout+result.stderr)
        return result.returncode,output.read_bytes() if output.exists() else None,replies.read_bytes()

    def encode(self,rgb,width,height,x,y,w,h,frame):
        result=subprocess.run([BUILD/'host/wire-tool','encode',*map(str,(width,height,x,y,w,h,frame))],
                              input=rgb,capture_output=True,timeout=5)
        self.assertEqual(result.returncode,0,result.stderr)
        return result.stdout

    def test_spec_payload_and_partial_sender_cross_decode(self):
        expected=bytes(range(36)); stream=prefix()+GOLDEN+b'\x1b[=1n'
        for mode in ('guard','reference'):
            code,rgb,replies=self.decode(stream,mode)
            self.assertEqual((code,rgb,replies),(0,expected,REPLIES+b'\x1b[=1n'))
        changed=bytearray(expected);changed[12:15]=b'\xff\x00\x80';changed[21:24]=b'\x00\xff\x80'
        stream+=self.encode(changed,3,4,1,1,1,2,2)
        for mode in ('guard','reference'):
            self.assertEqual(self.decode(stream,mode),(0,bytes(changed),REPLIES+b'\x1b[=1n\x1b[=2n'))

    def test_lossless_scroll_and_exposed_bands(self):
        import random
        rng=random.Random(44)
        w,h=320,192
        geometry=(w,h,40,12)
        old=rng.randbytes(w*h*3)
        setup=prefix(*geometry).replace(b';5s',b';7s')+b'\x1b[=1w'
        base=setup+self.encode(old,w,h,0,0,w,h,1)
        def delta(new,scroll=True):
            result=subprocess.run([BUILD/'host/wire-tool','delta',str(w),str(h),'2',str(int(scroll))],
                                  input=old+new,capture_output=True,timeout=5)
            self.assertEqual(result.returncode,0,result.stderr)
            return result.stdout
        self.assertEqual(delta(old),b'')
        measurements=[]
        for first,source,rows in ((0,16,176),(16,0,176),(8,24,160)):
            new=bytearray(rng.randbytes(len(old)))
            new[first*w*3:(first+rows)*w*3]=old[source*w*3:(source+rows)*w*3]
            packet=delta(new)
            normal=delta(new,False)
            self.assertTrue(packet.startswith(f'\x1b[=1;1;0;0;{w};{h};{first};{rows};{source}v'.encode()))
            self.assertLess(len(packet),len(normal)//4)
            measurements.append(dict(rows=rows,copy=len(packet),rgb=len(normal)))
            for mode in ('guard','reference'):
                code,rgb,replies=self.decode(base+packet,mode,geometry)
                self.assertEqual(code,0)
                self.assertEqual(rgb,bytes(new))
                self.assertEqual(replies,REPLIES+b'\x1b[=1n\x1b[=2n')
            stale=packet.replace(b'=1;1;',b'=1;2;',1)
            code,rgb,replies=self.decode(base+stale,'guard',geometry)
            self.assertEqual((code,rgb,replies),(0,old,REPLIES+b'\x1b[=1n\x1b[=2x'))
            code,rgb,replies=self.decode(base+stale+self.encode(new,w,h,0,0,w,h,3),'guard',geometry)
            self.assertEqual((code,rgb,replies),(0,bytes(new),REPLIES+b'\x1b[=1n\x1b[=2x\x1b[=3n'))
            for invalid in (packet.replace(b';320;',b';321;',1),
                            packet.split(b'v',1)[0]+b'v\x1b[=2n',
                            packet.replace(b'P=1;0;',b'P=1;1;',1)):
                code,rgb,replies=self.decode(base+invalid,'guard',geometry)
                self.assertEqual(code,2)
                self.assertEqual(rgb,old)
                self.assertEqual(replies,REPLIES+b'\x1b[=1n')
        # Unrelated changes and sparse damage still use an ordinary RGB patch.
        new=bytearray(old);new[0]^=1;new[-1]^=1
        self.assertEqual(delta(new),delta(new,False))
        new=rng.randbytes(len(old))
        self.assertEqual(delta(new),delta(new,False))
        (self.root/'scroll.json').write_text(json.dumps(measurements))

    def test_fragmented_st_and_cancel_never_ack_uncommitted_pixels(self):
        # The harness feeds one byte at a time, including the fragmented ST.
        for end in (GOLDEN[:-1],GOLDEN[:-2]+b'\x18\x1b[=1n',GOLDEN[:-2]+b'\x1a\x1b[=1n'):
            for mode in ('guard','reference'):
                _,rgb,replies=self.decode(prefix()+end,mode)
                self.assertIsNone(rgb);self.assertEqual(replies,REPLIES)

    def test_invalid_rgb_never_ack_or_change_canvas(self):
        raw=bytes(range(36))
        variants=[GOLDEN.replace(b'eJx',b'!Jx'),GOLDEN[:-2]+b'=\x1b\\',
            GOLDEN.replace(b'Anc',b'And'),rectangle(raw,z=zlib.compress(raw)[:-1]+b'\x00'),
            rectangle(raw,z=zlib.compress(raw)+b'x'),rectangle(raw,z=zlib.compress(raw)*2),
            rectangle(raw,x=1),rectangle(raw,w=0),rectangle(raw,h=4097),rectangle(raw,x=-1),
            GOLDEN.replace(b';44r',b';99999999r'),GOLDEN.replace(b';44r',b';0r'),
            rectangle(raw[:3],w=1,h=1)]
        for index,value in enumerate(variants):
            with self.subTest(variant=index):
                code,rgb,replies=self.decode(prefix()+value+b'\x1b[=1n')
                self.assertEqual(code,2);self.assertIsNone(rgb);self.assertEqual(replies,REPLIES)

    def test_profile_order_features_geometry_and_duplicate_frames(self):
        variants=[b'\x1b[c'+prefix(),QUERY+b'\x1b[=1;29s',QUERY+b'\x1b[=1;0s',
            prefix().replace(b';3;4;3;4t',b';3;5;3;4t'),prefix()+b'\x1b[=1n',
            prefix()+GOLDEN+b'\x1b[=2n',GOLDEN+b'\x1b[=1n']
        for value in variants:
            with self.subTest(value=value[:32]):
                code,_,replies=self.decode(value)
                self.assertEqual(code,2);self.assertNotIn(b'\x1b[=1n',replies)
        code,rgb,replies=self.decode(prefix()+GOLDEN+b'\x1b[=1n'+GOLDEN+b'\x1b[=1n')
        self.assertEqual(code,2);self.assertEqual(rgb,bytes(range(36)))
        self.assertEqual(replies,REPLIES+b'\x1b[=1n')

    def test_server_reply_order_capabilities_and_decimal_bounds(self):
        for value in (REPLIES,b'\x1b[=1;32773;96s\x1b[?65;1;4c'):
            result=subprocess.run([BUILD/'host/wire-tool','server'],input=value,capture_output=True,timeout=5)
            self.assertEqual(result.returncode,0);self.assertIn(b'stage=2',result.stdout)
        for value in (b'\x1b[?63;4c',b'\x1b[=1;1;96s',b'\x1b[=1;5;47s',
            b'\x1b[=1;000005;96s',b'\x1b[=1;5;000096s',
            b'\x1b[=1;5;96s\x1b[?1;4c',REPLIES+REPLIES,
            REPLIES+b'\x1b[=0000001n',REPLIES+b'\x1b[=1000000n'):
            with self.subTest(value=value):
                result=subprocess.run([BUILD/'host/wire-tool','server'],input=value,capture_output=True,timeout=5)
                self.assertEqual(result.returncode,2)

    def test_import_hashes_and_pinned_provenance(self):
        manifest=json.loads((ROOT/'client/vendor/ssh-desktop/provenance.json').read_text())
        self.assertEqual(manifest['revision'],'9596a9e753f3ac4c03c934a79891bb77c9fcc463')
        self.assertEqual(manifest['repository'],'https://github.com/dyne/sixel-desktop.git')
        self.assertEqual(len(manifest['files']),7)
        for row in manifest['files']:
            self.assertEqual(hashlib.sha256((ROOT/row['path']).read_bytes()).hexdigest(),row['sha256'])


class Sender(unittest.TestCase):
    setUp=owner.Owner.setUp
    def tearDown(self):
        target=BUILD/'wire-evidence'/self._testMethodName;target.mkdir(parents=True,exist_ok=True)
        for path in self.root.glob('*.log'): (target/path.name).write_bytes(path.read_bytes())
        try: owner.Owner.tearDown(self)
        finally:
            for process in self.launchers:
                for stream in (process.stdin,process.stdout,process.stderr):
                    if stream: stream.close()
    wait=owner.Owner.wait
    children=owner.Owner.children
    run_host=owner.Owner.run_host
    start=owner.Owner.start
    end=owner.Owner.end

    def attach(self,offer=REPLIES):
        process=subprocess.Popen([owner.BINARY,'attach'],env=self.env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        self.launchers.append(process);greeting=relay.line(process.stdout)
        generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',greeting)[1].decode())
        lease=bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})',greeting)[1].decode())
        self.assertEqual(relay.exact(process.stdout,len(QUERY)),QUERY)
        process.stdin.write(relay.frame(9,generation,lease,offer));process.stdin.flush()
        return process,generation,lease

    def read_frame(self,process):
        stream=b''
        while not re.search(rb'\x1b\[=[0-9]+n$',stream):
            stream+=relay.exact(process.stdout,1)
            self.assertLess(len(stream),5_000_000)
        self.assertNotIn(b'WR01',stream)
        return stream

    def cross_decode(self,stream,expected,name):
        evidence=BUILD/'wire-evidence'/self._testMethodName;evidence.mkdir(parents=True,exist_ok=True)
        (evidence/(name+'.stream')).write_bytes(stream)
        (evidence/(name+'-expected.ppm')).write_bytes(windows.HEADER+expected)
        for mode in ('reference','guard'):
            output=evidence/(name+'-'+mode+'.rgb');replies=evidence/(name+'-'+mode+'.replies')
            result=subprocess.run([BUILD/'host/wire-decoder',mode,'1280','720','160','45',output,replies],
                                  input=QUERY+stream,capture_output=True,timeout=5)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(output.read_bytes(),expected)
            self.assertEqual(replies.read_bytes(),REPLIES+b'\x1b[=1n'+(b'\x1b[=2n' if b'\x1b[=2n' in stream else b''))
            (evidence/(name+'-'+mode+'-actual.ppm')).write_bytes(windows.HEADER+output.read_bytes())

    def test_negative_scroll_feedback_forces_full_refresh(self):
        pid,_=self.start(owner.CLIENT,str(self.root/'app.log'),'1','none')
        self.wait(lambda:(self.root/'app.log').exists() and 'PAINT top' in (self.root/'app.log').read_text())
        process,generation,lease=self.attach()
        first=self.read_frame(process)
        self.assertIn(b'\x1b[=1;15s',first)
        process.stdin.write(relay.frame(9,generation,lease,b'\x1b[=1x'));process.stdin.flush()
        refresh=self.read_frame(process)
        self.assertTrue(refresh.startswith(b'\x1bP=1;0;0;1280;720;'))
        self.assertTrue(refresh.endswith(b'\x1b[=2n'))
        self.cross_decode(first+refresh,windows.oracle([(1,40,50,160,100,False)])[len(windows.HEADER):],'refresh')
        process.stdin.close();self.assertEqual(process.wait(timeout=3),0)
        self.end(pid)

    def test_real_sender_full_partial_and_idle_attach(self):
        pid,_=self.start(owner.CLIENT,str(self.root/'app.log'),'1','none')
        self.wait(lambda:(self.root/'app.log').exists() and 'PAINT top' in (self.root/'app.log').read_text())
        process,generation,lease=self.attach();first=self.read_frame(process)
        expected=windows.oracle([(1,40,50,160,100,False)])[len(windows.HEADER):]
        self.cross_decode(first,expected,'full')
        # ACK, then change composition by launching another independent app.
        process.stdin.write(relay.frame(9,generation,lease,b'\x1b[=1n'));process.stdin.flush()
        self.assertEqual(self.run_host('exec','--',owner.CLIENT,str(self.root/'other.log'),'2','none').returncode,0)
        second=self.read_frame(process)
        self.assertRegex(second,rb'^\x1bP=1;40;50;160;100;')
        expected=windows.oracle([(2,40,50,160,100,False)])[len(windows.HEADER):]
        self.cross_decode(first+second,expected,'partial')
        process.stdin.close();self.assertEqual(process.wait(timeout=3),0)
        self.wait(lambda:'detached' in self.run_host('status').stdout)
        again,_,_=self.attach();idle=self.read_frame(again)
        self.assertRegex(idle,rb'\x1bP=1;0;0;1280;720;')
        self.cross_decode(idle,expected,'idle-new-lease')
        again.stdin.close();self.assertEqual(again.wait(timeout=3),0)
        self.end(pid)

    def test_incompatible_peer_releases_only_lease(self):
        pid,_=self.start()
        failures=(b'\x1b[?63;4c',b'\x1b[=1;1;96s',b'\x1b[=1;5;47s',
                  b'\x1b[=1;000005;96s',b'\x1b[=1;5;96s\x1b[?1;4c')
        for repeat in range(10):
            for bad in failures:
                process=subprocess.Popen([owner.BINARY,'attach'],env=self.env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
                self.launchers.append(process);greeting=relay.line(process.stdout)
                generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',greeting)[1].decode())
                lease=bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})',greeting)[1].decode())
                self.assertEqual(relay.exact(process.stdout,8),QUERY)
                process.stdin.write(relay.frame(9,generation,lease,bad));process.stdin.flush()
                self.assertEqual(process.wait(timeout=3),6,(repeat,bad));process.stdin.close()
                self.assertEqual(process.stdout.read(),b'')
                process.stderr.close()
                self.assertIn('detached',self.run_host('status').stdout)
        self.assertEqual(len(self.children(pid)),1)
        self.end(pid)

    def test_explicit_quit_through_production_proxy_confirms_stop(self):
        pid,_=self.start();process,generation,lease=self.attach();self.read_frame(process)
        process.stdin.write(relay.frame(8,generation,lease));process.stdin.flush()
        self.assertEqual(process.wait(timeout=5),0);process.stdin.close()
        self.assertEqual(os.waitpid(pid,0)[1],0);self.pids.remove(pid)
        self.assertIn('absent',self.run_host('status').stdout)

    def test_path_search_skips_directory_and_preserves_exec_error(self):
        first=self.root/'first';(first/'sleep').mkdir(parents=True)
        env=dict(self.env,PATH=str(first)+':/bin')
        result=self.run_host('start','--','sleep','30',env=env)
        self.assertEqual(result.returncode,0,result.stderr)
        pid=int(re.search(r'pid=(\d+)',result.stdout)[1]);self.pids.add(pid)
        self.assertEqual(len(self.children(pid)),1);self.end(pid)
        (first/'blocked').mkdir()
        result=self.run_host('start','--','blocked',env=env)
        self.assertNotEqual(result.returncode,0)
        self.assertIn('absent',self.run_host('status').stdout)

    def test_quit_waits_for_confirmed_cleanup_after_stdin_eof_and_half_close(self):
        observations=[]
        for half in (False,True):
            pid,_=self.start(BUILD/'host/process-client',str(self.root/'stubborn.log'),'ignore')
            self.wait(lambda:(self.root/'stubborn.log').exists() and 'STUBBORN' in (self.root/'stubborn.log').read_text())
            writer=None
            if half:
                child_end,writer=socket.socketpair()
                process=subprocess.Popen([owner.BINARY,'attach'],env=self.env,stdin=child_end,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
                child_end.close();self.launchers.append(process)
                greeting=relay.line(process.stdout)
                generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',greeting)[1].decode())
                lease=bytes.fromhex(re.search(rb'lease=([0-9a-f]{32})',greeting)[1].decode())
                self.assertEqual(relay.exact(process.stdout,8),QUERY)
                writer.sendall(relay.frame(9,generation,lease,REPLIES))
            else: process,generation,lease=self.attach()
            self.read_frame(process)
            command=relay.frame(8,generation,lease)
            before=time.monotonic()
            try:
                if half: writer.sendall(command);writer.shutdown(socket.SHUT_WR)
                else: process.stdin.write(command);process.stdin.flush();process.stdin.close()
                self.assertEqual(process.wait(timeout=5),0)
            finally:
                if writer: writer.close()
            elapsed=time.monotonic()-before
            self.assertGreater(elapsed,.8)
            self.assertIn('absent',self.run_host('status').stdout)
            self.assertEqual(os.waitpid(pid,0)[1],0);self.pids.remove(pid)
            observations.append(dict(halfClose=half,elapsed=elapsed,relayExit=process.returncode,ownerExit=0,status='absent'))
        target=BUILD/'wire-evidence'/self._testMethodName;target.mkdir(parents=True,exist_ok=True)
        (target/'observations.json').write_text(json.dumps(observations,indent=2))

    def test_terminal_sigint_during_outstanding_graphics_confirms_stop(self):
        pid,_=self.start();process,_,_=self.attach()
        # Keep the first frame unacknowledged, then exercise the production relay.
        self.read_frame(process);process.send_signal(signal.SIGINT)
        self.assertEqual(process.wait(timeout=5),0);process.stdin.close()
        self.assertEqual(os.waitpid(pid,0)[1],0);self.pids.remove(pid)
        self.assertIn('absent',self.run_host('status').stdout)


if __name__=='__main__': unittest.main(verbosity=2)
