# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real high-entropy repaint pressure, bounded ACKs and lease/worker isolation."""
import array
import fcntl
import json
import os
from pathlib import Path
import re
import select
import signal
import socket
import struct
import subprocess
import termios
import time
import unittest
import owner
import relay
import wire
import windows

BUILD=owner.BUILD
FIELDS=('jobs','completed','discarded','stalls','queued','queue_peak','packet_peak','packet_cap','queue_cap',
        'callbacks','generation','job_active','worker_waiting','frame','awaiting_ack','pending')


def noise_rgb(seed):
    rgb=bytearray(bytes.fromhex('204080')*(1280*720))
    for y in range(670):
        line=bytearray(1240*3)
        for x in range(1240):
            v=(y*1240+x)^((seed*0x9e3779b9)&0xffffffff)
            v^=v>>16;v=(v*0x7feb352d)&0xffffffff
            v^=v>>15;v=(v*0x846ca68b)&0xffffffff;v^=v>>16
            line[x*3]=v>>16&255;line[x*3+1]=v>>8&255;line[x*3+2]=v&255
        offset=((y+50)*1280+40)*3;rgb[offset:offset+len(line)]=line
    return bytes(rgb)


class Pacing(unittest.TestCase):
    wait=owner.Owner.wait
    children=owner.Owner.children
    run_host=owner.Owner.run_host
    start=owner.Owner.start
    end=owner.Owner.end
    attach=wire.Sender.attach

    def setUp(self):
        owner.Owner.setUp(self)
        self.env['PLAN_B_REMOTE_TESTING']='1'
        self.evidence=BUILD/'pacing-evidence'/self._testMethodName;self.evidence.mkdir(parents=True,exist_ok=True)
        self.observed=[];self.serial=0

    def tearDown(self):
        # Always release a held worker before owned process teardown, including
        # assertion failure. Every launcher is then waited and every pipe closed.
        try:
            if self.path.exists():
                try: self.metrics(1,0)
                except (OSError,EOFError,AssertionError): pass
            for path in self.root.glob('*.log'): (self.evidence/path.name).write_bytes(path.read_bytes())
            (self.evidence/'observations.json').write_text(json.dumps(self.observed,indent=2))
            owner.Owner.tearDown(self)
        finally:
            for process in self.launchers:
                for stream in (process.stdin,process.stdout,process.stderr):
                    if stream: stream.close()

    def metrics(self,action=0,value=0):
        with socket.socket(socket.AF_UNIX) as stream:
            stream.settimeout(5);stream.connect(str(self.path/'control'))
            greeting=relay.line(stream)
            generation=bytes.fromhex(re.search(rb'instance=([0-9a-f]{32})',greeting)[1].decode())
            stream.sendall(relay.frame(11,generation,body=struct.pack('!II',action,value)))
            header=relay.HEADER.unpack(relay.exact(stream,48))
            self.assertEqual((header[1],header[3]),(0x800b,64))
            result=dict(zip(FIELDS,struct.unpack('!16I',relay.exact(stream,64))))
            self.assertLessEqual(result['queued'],result['packet_cap']+result['queue_cap'])
            self.assertLessEqual(result['queue_peak'],result['packet_cap']+result['queue_cap'])
            return result

    def start_noise(self):
        pid,_=self.start(BUILD/'host/scene-client','--noise',str(self.root/'noise.log'))
        self.wait(lambda:(self.root/'noise.log').exists() and (self.root/'noise.log').read_text().count('CALLBACK')>=3)
        self.noise_pid=self.children(pid)[0]
        return pid

    def pause_noise(self):
        os.kill(self.noise_pid,signal.SIGUSR1)
        self.wait(lambda:'PAUSED seed=' in (self.root/'noise.log').read_text())
        return int(re.search(r'PAUSED seed=(\d+)',(self.root/'noise.log').read_text())[1])

    def send(self,process,generation,lease,kind,body=b''):
        process.stdin.write(relay.frame(kind,generation,lease,body));process.stdin.flush()

    def read_frame(self,process,throttle=0):
        data=bytearray();deadline=time.monotonic()+5
        while True:
            self.assertLess(time.monotonic(),deadline,'bounded frame read expired')
            self.assertTrue(select.select([process.stdout],[],[],1)[0])
            chunk=os.read(process.stdout.fileno(),65536)
            self.assertTrue(chunk,'EOF mid-DCS')
            data.extend(chunk)
            end=re.search(rb'\x1b\[=([0-9]{1,6})n$',data[-16:])
            if end: return bytes(data),int(end[1])
            if throttle: time.sleep(throttle)
            self.assertLess(len(data),4_700_000)

    def cross_decode(self,stream,expected,name,modes=('guard','reference')):
        (self.evidence/(name+'.stream')).write_bytes(stream)
        (self.evidence/(name+'-expected.ppm')).write_bytes(windows.HEADER+expected)
        for mode in modes:
            output=self.evidence/(name+'-'+mode+'.rgb');replies=self.evidence/(name+'-'+mode+'.replies')
            result=subprocess.run([BUILD/'host/wire-decoder',mode,'1280','720','160','45',output,replies],
                input=wire.QUERY+stream,capture_output=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(output.read_bytes(),expected)
            (self.evidence/(name+'-'+mode+'-actual.ppm')).write_bytes(windows.HEADER+output.read_bytes())

    def status_latency(self):
        before=time.monotonic();result=self.run_host('status');elapsed=time.monotonic()-before
        self.assertEqual(result.returncode,0,result.stderr);self.assertLess(elapsed,.5)
        return elapsed

    def pipe_pressure(self,process):
        capacity=fcntl.fcntl(process.stdout,fcntl.F_SETPIPE_SZ,4096)
        def filled():
            count=array.array('i',[0]);fcntl.ioctl(process.stdout,termios.FIONREAD,count,True)
            # A one-page pipe loses POLLOUT after its first occupied page even
            # when the write is smaller than its nominal byte capacity.
            return count[0]>0
        self.wait(filled)
        self.wait(lambda:self.metrics()['queued']>1_000_000)
        time.sleep(.1)
        before=self.metrics();time.sleep(.05);after=self.metrics()
        self.assertEqual(after['pending'],before['pending'],'frame drain must stall while stdout is unread')
        self.assertGreater(before['pending'],1_000_000)
        count=array.array('i',[0]);fcntl.ioctl(process.stdout,termios.FIONREAD,count,True)
        self.observed.append(dict(pressureReadable=count[0],capacity=capacity,stalledBefore=before,stalledAfter=after))
        return capacity

    def test_pointer_motion_bandwidth(self):
        log=self.root/'pointer.log'
        pid,_=self.start(owner.CLIENT,str(log),'1','none')
        self.wait(lambda:log.exists() and 'PAINT top' in log.read_text())
        results=[]
        for mask in (5,15):
            offer=f'\x1b[=1;{mask};96s\x1b[?63;4c'.encode()
            process,generation,lease=self.attach(offer)
            first,frame=self.read_frame(process)
            self.send(process,generation,lease,9,b'\x1b[=1n')
            self.wait(lambda:not self.metrics()['awaiting_ack'])
            if mask==15:
                # The prior lease left a visible software cursor. Its old
                # image must be absent even from this lease's first frame.
                expected=windows.oracle([(1,40,50,160,100,False)])[len(windows.HEADER):]
                self.cross_decode(first,expected,'cursor-free')
            before=self.metrics()
            received=0
            offset=len(log.read_text())
            for i in range(12):
                self.send(process,generation,lease,7,struct.pack('!III',2,60+i*10,70+i*5))
                point=f'{20+i*10}.00 {20+i*5}.00'
                self.wait(lambda:point in log.read_text()[offset:])
                if select.select([process.stdout],[],[],.09)[0]:
                    packet,frame=self.read_frame(process)
                    received+=len(packet)
                    self.send(process,generation,lease,9,f'\x1b[={frame}n'.encode())
            after=self.metrics()
            results.append(dict(mask=mask,bytes=received,frames=frame-1,
                jobs=after['jobs']-before['jobs'],captures=after['generation']-before['generation']))
            process.stdin.close();self.assertEqual(process.wait(timeout=3),0)
            self.wait(lambda:'detached' in self.run_host('status').stdout)
        (self.evidence/'pointer.json').write_text(json.dumps(results))
        self.assertGreater(results[0]['bytes'],0)
        self.assertEqual(results[1],dict(mask=15,bytes=0,frames=0,jobs=0,captures=0))
        self.end(pid)

    def test_slow_reads_coalesce_damage_and_ignore_premature_and_foreign_ack(self):
        pid=self.start_noise();process,generation,lease=self.attach()
        capacity=self.pipe_pressure(process);before=self.metrics()
        self.send(process,generation,lease,9,b'\x1b[=1n')  # guessed before complete write
        time.sleep(.15);after=self.metrics()
        self.assertEqual(after['jobs'],before['jobs']);self.assertEqual(after['awaiting_ack'],1)
        self.assertGreater(after['callbacks'],before['callbacks'])
        latency=self.status_latency()
        first,id1=self.read_frame(process,.0005);self.assertEqual(id1,1)
        self.assertGreater(len(first),3_000_000)
        held=self.metrics();self.send(process,generation,lease,3)
        self.send(process,generation,lease,9,b'\x1b[=999n')
        time.sleep(.15);self.assertEqual(self.metrics()['jobs'],held['jobs'])
        seed=self.pause_noise()
        self.send(process,generation,lease,9,b'\x1b[=1n')
        second,id2=self.read_frame(process);self.assertEqual(id2,2)
        self.assertRegex(second,rb'^\x1bP=1;40;50;1240;670;')
        self.send(process,generation,lease,9,b'\x1b[=2n')
        self.cross_decode(first+second,noise_rgb(seed),'coalesced-latest')
        final=self.metrics()
        rss=int(re.search(r'VmRSS:\s+(\d+)',Path(f'/proc/{pid}/status').read_text())[1])
        self.assertLess(rss,128*1024)
        self.observed.append(dict(pipeCapacity=capacity,firstBytes=len(first),secondBytes=len(second),
            before=before,after=after,final=final,statusSeconds=latency,rssKiB=rss,pauseSeed=seed))
        process.stdin.close();self.assertEqual(process.wait(timeout=3),0);self.end(pid)

    def test_missing_ack_expires_despite_ping_and_decode_failure_detaches(self):
        pid=self.start_noise();process,generation,lease=self.attach()
        first,id1=self.read_frame(process);self.assertEqual(id1,1)
        before=self.metrics();started=time.monotonic()
        while process.poll() is None and time.monotonic()-started<4.5:
            try:
                self.send(process,generation,lease,3)
                self.send(process,generation,lease,9,b'\x1b[=999n')
            except BrokenPipeError: break
            time.sleep(.1)
        self.assertEqual(process.wait(timeout=1),7);process.stdin.close()
        elapsed=time.monotonic()-started;self.assertGreater(elapsed,2);self.assertLess(elapsed,4.5)
        after=self.metrics();self.assertEqual(after['stalls'],before['stalls']+1)
        self.assertEqual(after['jobs'],before['jobs']);self.assertGreater(after['callbacks'],before['callbacks'])
        self.assertIn('detached',self.run_host('status').stdout)
        seed=self.pause_noise()
        # A profile-5 peer has no negotiated scroll rejection channel.
        again,generation,lease=self.attach(b'\x1b[=1;5;96s\x1b[?63;4c')
        fresh,id1=self.read_frame(again)
        self.assertEqual(id1,1);self.cross_decode(fresh,noise_rgb(seed),'after-stall-full')
        self.send(again,generation,lease,9,b'\x1b[=1x')
        self.assertEqual(again.wait(timeout=3),6);again.stdin.close()
        self.assertIn('detached',self.run_host('status').stdout);self.assertEqual(self.children(pid),[self.noise_pid])
        self.observed.append(dict(before=before,after=after,stallSeconds=elapsed,pauseSeed=seed))
        self.end(pid)

    def test_death_mid_dcs_detached_updates_and_idle_full_reset(self):
        pid=self.start_noise();process,_,_=self.attach()
        capacity=self.pipe_pressure(process)
        partial=relay.exact(process.stdout,128)
        self.assertIn(b'\x1bP=1;0;0;1280;720;',partial)
        self.assertNotIn(b'\x1b\\',partial[partial.index(b'\x1bP=1;0;0;1280;720;'):])
        process.kill();process.wait(timeout=3);process.stdin.close()
        self.wait(lambda:'detached' in self.run_host('status').stdout)
        self.wait(lambda:not self.metrics()['job_active'])
        before=self.metrics();time.sleep(.2);after=self.metrics()
        self.assertEqual(before['jobs'],after['jobs']);self.assertGreater(after['callbacks'],before['callbacks'])
        seed=self.pause_noise();again,generation,lease=self.attach();fresh,frame=self.read_frame(again)
        self.assertEqual(frame,1);self.assertRegex(fresh,rb'\x1bP=1;0;0;1280;720;')
        self.send(again,generation,lease,9,b'\x1b[=1n')
        self.cross_decode(fresh,noise_rgb(seed),'idle-reset')
        self.observed.append(dict(pipeCapacity=capacity,partialHex=partial.hex(),detachedBefore=before,detachedAfter=after,pauseSeed=seed))
        again.stdin.close();self.assertEqual(again.wait(timeout=3),0);self.end(pid)

    def test_late_worker_isolation_and_actual_frame_id_wrap(self):
        pid,_=self.start(owner.CLIENT,str(self.root/'a.log'),'1','none')
        self.wait(lambda:(self.root/'a.log').exists() and 'PAINT top' in (self.root/'a.log').read_text())
        self.metrics(1,1);first,_,_=self.attach()
        try:
            self.wait(lambda:self.metrics()['worker_waiting']==1)
            held=self.metrics();first.kill();first.wait(timeout=3);first.stdin.close()
            self.wait(lambda:'detached' in self.run_host('status').stdout)
            again,generation,lease=self.attach()
            self.assertEqual(self.metrics()['jobs'],held['jobs'])
        finally: self.metrics(1,0)
        full,frame=self.read_frame(again);self.assertEqual(frame,1)
        expected=windows.oracle([(1,40,50,160,100,False)])[len(windows.HEADER):]
        self.cross_decode(full,expected,'fresh-after-late-worker')
        self.send(again,generation,lease,9,b'\x1b[=1n')
        self.wait(lambda:self.metrics()['awaiting_ack']==0)
        self.assertGreaterEqual(self.metrics()['discarded'],1)
        self.metrics(2,999998)
        self.assertEqual(self.run_host('exec','--',owner.CLIENT,str(self.root/'b.log'),'2','none').returncode,0)
        high,frame=self.read_frame(again);self.assertEqual(frame,999999)
        self.send(again,generation,lease,9,b'\x1b[=999999n')
        self.assertEqual(self.run_host('exec','--',owner.CLIENT,str(self.root/'c.log'),'1','none').returncode,0)
        wrapped,frame=self.read_frame(again);self.assertEqual(frame,1)
        self.send(again,generation,lease,9,b'\x1b[=1n')
        # The unmodified reference decoder accepts the deliberately seeded jump.
        self.cross_decode(full+high+wrapped,expected,'wrapped',modes=('reference',))
        self.observed.append(dict(held=held,settled=self.metrics(),frameIds=[1,999999,1]))
        again.stdin.close();self.assertEqual(again.wait(timeout=3),0);self.end(pid)

    def closing_under_pressure(self,kind):
        pid=self.start_noise()
        if kind!='detach':
            self.assertEqual(self.run_host('exec','--',BUILD/'host/process-client',str(self.root/'stubborn.log'),'ignore').returncode,0)
            self.wait(lambda:(self.root/'stubborn.log').exists())
        self.assertEqual(self.run_host('exec','--',owner.CLIENT,str(self.root/'keys.log'),'1','none').returncode,0)
        self.wait(lambda:(self.root/'keys.log').exists() and 'KEYBOARD enter' in (self.root/'keys.log').read_text())
        managed=self.children(pid)
        process,generation,lease=self.attach();capacity=self.pipe_pressure(process)
        before=self.metrics();time.sleep(.15);after=self.metrics()
        self.assertGreater(after['callbacks'],before['callbacks'])
        latency=self.status_latency();self.send(process,generation,lease,3)
        self.send(process,generation,lease,7,struct.pack('!III',1,30,1))
        self.send(process,generation,lease,7,struct.pack('!III',1,30,0))
        self.wait(lambda:'COUNTER 1 pid=' in (self.root/'keys.log').read_text())
        started=time.monotonic()
        if kind=='signal': process.send_signal(signal.SIGINT)
        else: self.send(process,generation,lease,6 if kind=='detach' else 8)
        process.stdin.close();self.assertEqual(process.wait(timeout=5),0)
        elapsed=time.monotonic()-started
        if kind=='detach':
            self.assertLess(elapsed,.8);self.assertIn('detached',self.run_host('status').stdout)
            self.assertEqual(self.children(pid),managed);self.end(pid)
        else:
            self.assertGreater(elapsed,.8);self.assertIn('absent',self.run_host('status').stdout)
            self.assertEqual(os.waitpid(pid,0)[1],0);self.pids.remove(pid)
        self.observed.append(dict(kind=kind,pipeCapacity=capacity,before=before,after=after,
            statusSeconds=latency,closeSeconds=elapsed,relayExit=process.returncode))

    def test_explicit_quit_with_unread_stdout_confirms_cleanup(self): self.closing_under_pressure('quit')
    def test_terminal_sigint_with_unread_stdout_confirms_cleanup(self): self.closing_under_pressure('signal')
    def test_detach_with_unread_stdout_confirms_release(self): self.closing_under_pressure('detach')


if __name__=='__main__': unittest.main(verbosity=2)
