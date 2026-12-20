# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Native SDL rendered-pixel matrix and bounded injected/real relay lifecycle."""
import ctypes as C
import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import tempfile
import time
import unittest
import base64
import zlib
import owner

ROOT=Path(__file__).resolve().parents[1]
BIN=ROOT/'build/client/viewer/plan-b-remote'
SCENARIO=BIN.with_name('viewer-scenario')
EVIDENCE=owner.BUILD/'viewer-evidence';EVIDENCE.mkdir(exist_ok=True)


def read_display(fd):
    # Xvfb writes the digits and newline separately. Closing after the first
    # write can make the server abort with EPIPE during startup.
    deadline = time.monotonic() + 5
    digits = bytearray()
    with os.fdopen(fd, 'rb', buffering=0) as pipe:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([pipe], [], [], remaining)[0]:
                raise TimeoutError('Xvfb did not finish writing its display number')
            byte = pipe.read(1)
            if byte == b'\n' and digits:
                return ':' + digits.decode('ascii')
            if not byte.isdigit() or len(digits) >= 10:
                raise ValueError('invalid or incomplete Xvfb display number')
            digits.extend(byte)


class DisplayNumber(unittest.TestCase):
    def test_requires_complete_line(self):
        for data in (b'42\n', b'42', b'', b'\n', b'x\n'):
            with self.subTest(data=data):
                reader, writer = os.pipe()
                with os.fdopen(writer, 'wb') as pipe:
                    pipe.write(data)
                if data == b'42\n':
                    self.assertEqual(read_display(reader), ':42')
                else:
                    with self.assertRaises(ValueError):
                        read_display(reader)


class Viewer(unittest.TestCase):
    wait=owner.Owner.wait
    children=owner.Owner.children
    def setUp(self):
        owner.Owner.setUp(self)
        self.display_read,self.display_write=os.pipe()
        self.xlog=(EVIDENCE/(self._testMethodName+'-xvfb.log')).open('wb')
        self.xvfb=subprocess.Popen(['Xvfb','-displayfd',str(self.display_write),'-screen','0','3000x2000x24','-nolisten','tcp'],
                                   pass_fds=(self.display_write,),stdout=self.xlog,stderr=self.xlog)
        os.close(self.display_write)
        self.env.update(DISPLAY=read_display(self.display_read),SDL_VIDEODRIVER='x11')
        self.serial=0

    def tearDown(self):
        self.xvfb.terminate();self.xvfb.wait(timeout=5);self.xlog.close()
        owner.Owner.tearDown(self)

    def run_client(self,*args,env=None):
        return subprocess.run([BIN,'--relay',owner.BINARY,*args],env=env or self.env,capture_output=True,timeout=10)

    def begin(self,relay=None,default=False):
        self.serial+=1
        args=['local','--',owner.BUILD/'host/process-client',self.root/'app','direct'] if default else ['attach','local']
        p=subprocess.Popen([BIN,'--relay',relay or owner.BINARY,*args],env=self.env,
                           stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        self.launchers.append(p)
        return p

    def shortcut(self,key):
        x=C.CDLL('libX11.so.6');xt=C.CDLL('libXtst.so.6')
        x.XOpenDisplay.argtypes=[C.c_char_p];x.XOpenDisplay.restype=C.c_void_p
        d=x.XOpenDisplay(self.env['DISPLAY'].encode());self.assertTrue(d)
        x.XKeysymToKeycode.argtypes=[C.c_void_p,C.c_ulong];x.XKeysymToKeycode.restype=C.c_uint
        xt.XTestFakeKeyEvent.argtypes=[C.c_void_p,C.c_uint,C.c_int,C.c_ulong]
        x.XFlush.argtypes=[C.c_void_p];x.XCloseDisplay.argtypes=[C.c_void_p]
        keys=[x.XKeysymToKeycode(d,k) for k in (0xffe3,0xffe1,ord(key))]
        for k in keys:xt.XTestFakeKeyEvent(d,k,1,0)
        for k in reversed(keys):xt.XTestFakeKeyEvent(d,k,0,0)
        x.XFlush(d);x.XCloseDisplay(d)

    def close_window(self):
        x=C.CDLL('libX11.so.6')
        x.XOpenDisplay.argtypes=[C.c_char_p];x.XOpenDisplay.restype=C.c_void_p
        d=x.XOpenDisplay(self.env['DISPLAY'].encode());self.assertTrue(d)
        x.XDefaultRootWindow.argtypes=[C.c_void_p];x.XDefaultRootWindow.restype=C.c_ulong
        x.XQueryTree.argtypes=[C.c_void_p,C.c_ulong,C.POINTER(C.c_ulong),C.POINTER(C.c_ulong),C.POINTER(C.POINTER(C.c_ulong)),C.POINTER(C.c_uint)]
        x.XFetchName.argtypes=[C.c_void_p,C.c_ulong,C.POINTER(C.c_char_p)]
        x.XFree.argtypes=[C.c_void_p]
        root=C.c_ulong();parent=C.c_ulong();children=C.POINTER(C.c_ulong)();count=C.c_uint()
        x.XQueryTree(d,x.XDefaultRootWindow(d),C.byref(root),C.byref(parent),C.byref(children),C.byref(count))
        window=0
        for i in range(count.value):
            name=C.c_char_p()
            if x.XFetchName(d,children[i],C.byref(name)) and name.value==b'plan-b-remote':window=children[i]
            if name:x.XFree(name)
        x.XFree(children);self.assertTrue(window)
        class Message(C.Structure):
            _fields_=[('type',C.c_int),('serial',C.c_ulong),('send_event',C.c_int),('display',C.c_void_p),('window',C.c_ulong),('message_type',C.c_ulong),('format',C.c_int),('data',C.c_long*5)]
        class Event(C.Union):_fields_=[('message',Message),('pad',C.c_long*24)]
        x.XInternAtom.argtypes=[C.c_void_p,C.c_char_p,C.c_int];x.XInternAtom.restype=C.c_ulong
        event=Event();event.message.type=33;event.message.window=window;event.message.display=d
        event.message.message_type=x.XInternAtom(d,b'WM_PROTOCOLS',0);event.message.format=32
        event.message.data[0]=x.XInternAtom(d,b'WM_DELETE_WINDOW',0)
        x.XSendEvent.argtypes=[C.c_void_p,C.c_ulong,C.c_int,C.c_long,C.c_void_p]
        self.assertTrue(x.XSendEvent(d,window,0,0,C.byref(event)))
        x.XFlush.argtypes=[C.c_void_p];x.XCloseDisplay.argtypes=[C.c_void_p]
        x.XFlush(d);x.XCloseDisplay(d)

    def finish(self,p):
        out,err=p.communicate(timeout=9)
        (EVIDENCE/f'{self._testMethodName}-{self.serial}.log').write_bytes(out+err)
        return p.returncode,err

    def fixture(self,mode):
        self.serial+=1
        path=self.root/f'relay-{self.serial}'
        path.write_text('#!/usr/bin/python3\n'+'''import os,sys,time,struct,signal
signal.signal(signal.SIGINT,signal.SIG_IGN)
mode=sys.argv[0].split('-')[-1] if False else '''+repr(mode)+'''
if mode=='busy': sys.exit(4)
if mode=='before': time.sleep(.2);sys.exit(0)
print('PLAN-B-REMOTE/1 attached instance='+'01'*16+' lease='+'02'*16,flush=True)
if mode=='eof': sys.stdout.buffer.write(b'\\x1bP=1;');sys.stdout.flush();sys.exit(0)
if mode=='eof-held': os.close(1);time.sleep(20)
if mode=='blocked': time.sleep(20)
while True:
    h=sys.stdin.buffer.read(48)
    if len(h)!=48:sys.exit(1)
    size=int.from_bytes(h[8:12],'big');sys.stdin.buffer.read(size)
    kind=int.from_bytes(h[4:6],'big')
    if kind==6:sys.exit(0)
    if kind==8:sys.exit(9 if mode=='confirm' else 0)
''')
        path.chmod(0o700)
        return path

    def test_headless_cli_and_literal_argv(self):
        env=dict(self.env,SDL_VIDEODRIVER='unavailable');env.pop('DISPLAY',None)
        status=self.run_client('status','local',env=env)
        self.assertEqual(status.returncode,0);self.assertIn(b'absent',status.stdout)
        self.assertEqual(self.run_client('stop','local',env=env).returncode,0)
        self.assertEqual(self.run_client('attach','local',env=env).returncode,3)
        self.assertEqual(self.run_client('exec','local').returncode,2)
        report=self.root/'literal;$x'
        r=self.run_client('start','local','--',owner.BUILD/'host/process-client',report,'direct',env=env)
        self.assertEqual(r.returncode,0,r.stderr)
        self.wait(report.exists)
        pid=int(report.read_text().split('pid=')[1].split()[0])
        self.assertEqual(Path(f'/proc/{pid}/cmdline').read_bytes().split(b'\0')[1:3],[str(report).encode(),b'direct'])
        self.assertEqual(self.run_client('start','local',env=env).returncode,0)
        self.assertEqual(self.run_client('exec','local','--','/missing',env=env).returncode,1)
        self.assertEqual(self.run_client('stop','local',env=env).returncode,0)
        for args in (['--help'],['--version'],['attach'],['local','--'],['status','local','--','x']):
            r=subprocess.run([BIN,*args],env=env,capture_output=True,timeout=5)
            self.assertEqual(r.returncode,0 if args[0].startswith('--') else 2)

    def test_eof_and_busy_preserve_error(self):
        for mode,code in [('busy',4),('before',1),('eof',1),('eof-held',1)]:
            with self.subTest(mode=mode):
                p=self.begin(self.fixture(mode));self.assertEqual(self.finish(p)[0],code)

    def test_signal_confirmed_and_uncertain(self):
        for mode,code in [('confirm',0),('uncertain',8),('blocked',8),('before',8)]:
            with self.subTest(mode=mode):
                p=self.begin(self.fixture(mode));time.sleep(.12 if mode=='before' else .5);p.send_signal(signal.SIGINT)
                result,err=self.finish(p);self.assertEqual(result,code,err)
                self.assertIn(b'stop confirmed' if not code else b'stop uncertain',err)

    def test_shortcut_detach_and_stalled_close(self):
        for mode in ('confirm','blocked'):
            p=self.begin(self.fixture(mode));time.sleep(.5);start=time.monotonic()
            if mode=='blocked':self.close_window()
            else:self.shortcut('d')
            self.assertEqual(self.finish(p)[0],0);self.assertLess(time.monotonic()-start,2.5)

    def test_real_lease_idle_detach_quit_and_signal(self):
        for action in ('d','q','signal'):
            if action=='signal':self.assertEqual(self.run_client('start','local','--',owner.BUILD/'host/process-client',self.root/'app','direct').returncode,0)
            p=self.begin(default=action=='d');time.sleep(3.5)
            self.assertIsNone(p.poll(),'idle lease expired')
            env=dict(self.env,SDL_VIDEODRIVER='unavailable')
            self.assertEqual(self.run_client('attach','local',env=env).returncode,4)
            if action=='signal':p.send_signal(signal.SIGINT)
            else:self.shortcut(action)
            code,err=self.finish(p);self.assertEqual(code,0,err)
            status=self.run_client('status','local')
            self.assertEqual(status.returncode,0,status.stderr)
            self.assertIn(b'detached' if action=='d' else b'absent',status.stdout)

    def test_rendered_matrix(self):
        for width,height in ((1280,720),(1024,768)):
            for display in (1,2):
                for font in (1,2):
                    with self.subTest(size=(width,height),display=display,font=font):
                        name=f'{width}x{height}-d{display}-f{font}'
                        raw=bytearray(bytes((32,64,128))*(1280*720))
                        # Independent fixture bitmap text, primaries, diagonals and software pointer.
                        for y in range(720):
                            for x in range(1280):
                                color=None
                                if 50<=x<1230 and 80<=y<640:
                                    color=((x//64%2)*255,(y//64%2)*255,((x+y)//64%2)*255)
                                gx=(x-80)//font;gy=(y-100)//font
                                if 0<=gx<120 and 0<=gy<24 and ((gx//6+gy//8)%2==0) and gx%6 in (0,4):color=(255,255,255)
                                if display==1 and 20<=x<32 and 20<=y<36 and x-20<=(y-20)//2:color=(255,255,255) if x==20 or x-20==(y-20)//2 else (0,0,0)
                                if color:raw[(y*1280+x)*3:(y*1280+x)*3+3]=bytes(color)
                        source=EVIDENCE/(name+'.rgb');source.write_bytes(raw)
                        def rectangle(pixels,w,h):
                            compressed=zlib.compress(pixels)
                            return f'\x1bP=1;0;0;{w};{h};{len(compressed)}r'.encode()+base64.b64encode(compressed).rstrip(b'=')+b'\x1b\\'
                        stream=EVIDENCE/(name+'.stream')
                        # The second rectangle is decoded but has no frame marker.
                        # Restoring and drawing must still show the first committed canvas.
                        selection=b'\x1b[=1;13s' if display==2 else b'\x1b[=1;5s'
                        pointer=b'\x1bP=1;0;0;1;0p\x1b\\' if display==2 else b''
                        stream.write_bytes(b'\x1b[=1s\x1b[c'+selection+b'\x1b[=1;1280;720;160;45t'+pointer+
                                           rectangle(raw,1280,720)+b'\x1b[=1n'+rectangle(bytes(16*16*3),16,16))
                        image=EVIDENCE/(name+'.bmp')
                        env=dict(self.env,SDL_VIDEO_X11_SCALING_FACTOR=str(display))
                        r=subprocess.run([SCENARIO,str(width),str(height),stream,image],env=env,capture_output=True,timeout=10)
                        self.assertEqual(r.returncode,0,r.stderr)
                        (EVIDENCE/(name+'.log')).write_bytes(r.stdout+r.stderr)
                        self.assertIn(f'display_scale={display}.0'.encode(),r.stdout)
                        self.assertIn(b'cursor_image=local' if display==2 else b'cursor_image=hidden',r.stdout)
                        data=image.read_bytes();offset=struct.unpack_from('<I',data,10)[0]
                        w,h=struct.unpack_from('<ii',data,18);bits=struct.unpack_from('<H',data,28)[0]
                        self.assertEqual((w,abs(h)),(width,height));self.assertIn(bits,(24,32))
                        stride=((w*bits+31)//32)*4;step=bits//8
                        vw=w;vh=w*720//1280
                        if vh>abs(h):vh=abs(h);vw=vh*1280//720
                        left=(w-vw)//2;top=(abs(h)-vh)//2;mismatches=0
                        for y in range(abs(h)):
                            row=offset+(abs(h)-1-y if h>0 else y)*stride
                            for x in range(w):
                                expected=b'\0\0\0'
                                if left<=x<left+vw and top<=y<top+vh:
                                    sx=int((x-left+.5)*1280/vw);sy=int((y-top+.5)*720/vh)
                                    pos=(sy*1280+sx)*3;expected=bytes(raw[pos:pos+3])
                                at=row+x*step;actual=data[at:at+3][::-1]
                                mismatches+=actual!=expected
                        (EVIDENCE/(name+'.oracle')).write_text(f'actual={w}x{abs(h)} bits={bits} mismatches={mismatches}\n')
                        self.assertEqual(mismatches,0,name)


if __name__=='__main__':unittest.main(verbosity=2)
