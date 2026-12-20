# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real X11 SDL events -> leased WR_INPUT -> Wayland fixture + window pixels."""
import ctypes as C
import json
import os
from pathlib import Path
import signal
import re
import struct
import subprocess
import time
import unittest
import owner
import viewer
import windows
import relay

ROOT=viewer.ROOT;BUILD=owner.BUILD
EVIDENCE=BUILD/'input-evidence';EVIDENCE.mkdir(exist_ok=True)


class Image(C.Structure):
    _fields_=[('width',C.c_int),('height',C.c_int),('xoffset',C.c_int),('format',C.c_int),('data',C.c_void_p),
              ('byte_order',C.c_int),('bitmap_unit',C.c_int),('bitmap_bit_order',C.c_int),('bitmap_pad',C.c_int),
              ('depth',C.c_int),('bytes_per_line',C.c_int),('bits_per_pixel',C.c_int),
              ('red_mask',C.c_ulong),('green_mask',C.c_ulong),('blue_mask',C.c_ulong)]

class Attributes(C.Structure):
    _fields_=[('x',C.c_int),('y',C.c_int),('width',C.c_int),('height',C.c_int),('border',C.c_int),('depth',C.c_int),
              ('visual',C.c_void_p),('root',C.c_ulong),('class_',C.c_int),('bit_gravity',C.c_int),('win_gravity',C.c_int),
              ('backing_store',C.c_int),('backing_planes',C.c_ulong),('backing_pixel',C.c_ulong),('save_under',C.c_int),
              ('colormap',C.c_ulong),('map_installed',C.c_int),('map_state',C.c_int),('all_event_masks',C.c_long),
              ('your_event_mask',C.c_long),('do_not_propagate_mask',C.c_long),('override_redirect',C.c_int),('screen',C.c_void_p)]


class X11:
    def __init__(self,display):
        self.x=C.CDLL('libX11.so.6');self.xt=C.CDLL('libXtst.so.6')
        signatures={'XOpenDisplay':([C.c_char_p],C.c_void_p),'XCloseDisplay':([C.c_void_p],C.c_int),
                    'XDefaultRootWindow':([C.c_void_p],C.c_ulong),'XFlush':([C.c_void_p],C.c_int),
                    'XGrabServer':([C.c_void_p],C.c_int),'XUngrabServer':([C.c_void_p],C.c_int),
                    'XQueryTree':([C.c_void_p,C.c_ulong,C.POINTER(C.c_ulong),C.POINTER(C.c_ulong),C.POINTER(C.POINTER(C.c_ulong)),C.POINTER(C.c_uint)],C.c_int),
                    'XFetchName':([C.c_void_p,C.c_ulong,C.POINTER(C.c_char_p)],C.c_int),'XFree':([C.c_void_p],C.c_int),
                    'XResizeWindow':([C.c_void_p,C.c_ulong,C.c_uint,C.c_uint],C.c_int),
                    'XMoveWindow':([C.c_void_p,C.c_ulong,C.c_int,C.c_int],C.c_int),
                    'XGetWindowAttributes':([C.c_void_p,C.c_ulong,C.POINTER(Attributes)],C.c_int),
                    'XSetInputFocus':([C.c_void_p,C.c_ulong,C.c_int,C.c_ulong],C.c_int),
                    'XKeysymToKeycode':([C.c_void_p,C.c_ulong],C.c_uint),
                    'XGetImage':([C.c_void_p,C.c_ulong,C.c_int,C.c_int,C.c_uint,C.c_uint,C.c_ulong,C.c_int],C.POINTER(Image)),
                    'XDestroyImage':([C.POINTER(Image)],C.c_int)}
        for name,(args,result) in signatures.items():
            f=getattr(self.x,name);f.argtypes=args;f.restype=result
        self.xt.XTestFakeKeyEvent.argtypes=[C.c_void_p,C.c_uint,C.c_int,C.c_ulong]
        self.xt.XTestFakeButtonEvent.argtypes=[C.c_void_p,C.c_uint,C.c_int,C.c_ulong]
        self.xt.XTestFakeMotionEvent.argtypes=[C.c_void_p,C.c_int,C.c_int,C.c_int,C.c_ulong]
        self.d=self.x.XOpenDisplay(display.encode());assert self.d
        self.root=self.x.XDefaultRootWindow(self.d);self.window=0

    def find(self):
        root=C.c_ulong();parent=C.c_ulong();children=C.POINTER(C.c_ulong)();count=C.c_uint()
        self.window=0
        self.x.XQueryTree(self.d,self.root,C.byref(root),C.byref(parent),C.byref(children),C.byref(count))
        for i in range(count.value):
            name=C.c_char_p()
            if self.x.XFetchName(self.d,children[i],C.byref(name)) and name.value==b'plan-b-remote':
                attrs=Attributes()
                if self.x.XGetWindowAttributes(self.d,children[i],C.byref(attrs)) and attrs.map_state==2 and attrs.width>=1000:
                    self.window=children[i]
                    self.size=(attrs.width,attrs.height)
            if name:self.x.XFree(name)
        self.x.XFree(children);return self.window

    def flush(self):self.x.XFlush(self.d);time.sleep(.035)
    def key(self,symbol,down):
        code=self.x.XKeysymToKeycode(self.d,symbol if isinstance(symbol,int) else ord(symbol))
        assert code;self.xt.XTestFakeKeyEvent(self.d,code,down,0);self.flush()
    def type(self,text):
        for char in text:self.key(char,1);self.key(char,0)
    def motion(self,x,y):self.xt.XTestFakeMotionEvent(self.d,0,x,y,0);self.flush()
    def button(self,b,down):self.xt.XTestFakeButtonEvent(self.d,b,down,0);self.flush()
    def focus(self,window):self.x.XSetInputFocus(self.d,window,1,0);self.flush()
    def resize(self,w,h):self.x.XResizeWindow(self.d,self.window,w,h);self.flush()
    def discover_image(self):
        # SDL can unmap or replace its startup window between an attributes
        # query and XGetImage. Hold the private Xvfb only for that snapshot.
        self.x.XGrabServer(self.d)
        try:
            if not self.find():
                return b''
            w,h=self.size
            image=self.x.XGetImage(self.d,self.window,0,0,w,h,~0,2)
        finally:
            self.x.XUngrabServer(self.d)
            self.x.XFlush(self.d)
        return self._pixels(image,w,h)

    def image(self,w,h):
        image=self.x.XGetImage(self.d,self.window,0,0,w,h,~0,2)
        return self._pixels(image,w,h)

    def _pixels(self,image,w,h):
        assert image, f'cannot capture {w}x{h} from X11 window {self.window}'
        s=image.contents;assert s.bits_per_pixel==32 and s.byte_order==0
        stride=s.bytes_per_line
        raw=C.string_at(s.data,stride*h);self.x.XDestroyImage(image)
        rgb=bytearray(w*h*3)
        for y in range(h):
            row=raw[y*stride:y*stride+w*4]
            rgb[y*w*3:(y+1)*w*3:3]=row[2::4]
            rgb[y*w*3+1:(y+1)*w*3:3]=row[1::4]
            rgb[y*w*3+2:(y+1)*w*3:3]=row[0::4]
        return bytes(rgb)
    def close(self):self.x.XCloseDisplay(self.d)


class Input(unittest.TestCase):
    wait=owner.Owner.wait;children=owner.Owner.children
    setUp=viewer.Viewer.setUp
    run_client=viewer.Viewer.run_client
    shortcut=viewer.Viewer.shortcut
    close_window=viewer.Viewer.close_window
    begin=viewer.Viewer.begin
    finish=viewer.Viewer.finish
    def tearDown(self):
        for path in self.root.glob('*.log'):
            (EVIDENCE/(self._testMethodName+'-'+path.name)).write_bytes(path.read_bytes())
        if hasattr(self,'x'):self.x.close()
        viewer.Viewer.tearDown(self)

    def log(self,name='a'):
        p=self.root/(name+'.log');return p.read_text() if p.exists() else ''
    def app(self,name='a',color=1,popup=False,font=1,start=False):
        r=self.run_client('start' if start else 'exec','local','--',owner.BUILD/'host/windows-client',
                          self.root/(name+'.log'),str(color),'popup' if popup else 'none','input'+str(font))
        self.assertEqual(r.returncode,0,r.stderr);self.wait(lambda:'PAINT top' in self.log(name))
        if popup:self.wait(lambda:'PAINT popup' in self.log(name))

    def attach(self,w=1280,h=720,display=1):
        self.env['SDL_VIDEO_X11_SCALING_FACTOR']=str(display)
        p=self.begin();self.x=X11(self.env['DISPLAY']);time.sleep(.3);self.wait(self.x.find)
        self.x.x.XMoveWindow(self.x.d,self.x.window,0,0);self.x.flush()
        self.x.resize(w,h);self.x.focus(self.x.window);time.sleep(.2)
        return p

    def point(self,x,y,w=1280,h=720):
        vw=w;vh=w*720//1280
        if vh>h:vh=h;vw=h*1280//720
        self.x.motion((w-vw)//2+int((x+.5)*vw/1280),(h-vh)//2+int((y+.5)*vh/720))

    def screenshot(self,name,objects,pointer,w=1280,h=720,font=1):
        source=windows.oracle(objects,None,font)[len(windows.HEADER):]
        vw=w;vh=w*720//1280
        if vh>h:vh=h;vw=h*1280//720
        left=(w-vw)//2;top=(h-vh)//2
        expected=bytearray(w*h*3)
        for y in range(vh):
            sy=int((y+.5)*720/vh)
            for x in range(vw):
                sx=int((x+.5)*1280/vw);a=(sy*1280+sx)*3;b=((y+top)*w+x+left)*3
                expected[b:b+3]=source[a:a+3]
        actual=b''
        deadline=time.monotonic()+5
        while time.monotonic()<deadline:
            actual=self.x.image(w,h)
            if actual==expected:break
            time.sleep(.04)
        prefix=f'P6\n{w} {h}\n255\n'.encode()
        (EVIDENCE/(name+'-actual.ppm')).write_bytes(prefix+actual)
        (EVIDENCE/(name+'-expected.ppm')).write_bytes(prefix+expected)
        mismatches=sum(a!=b for a,b in zip(actual,expected))
        (EVIDENCE/(name+'.oracle')).write_text(json.dumps(dict(width=w,height=h,mismatchedChannels=mismatches,hit=pointer)))
        self.assertEqual(actual,bytes(expected),f'{name}: mismatched channels={mismatches}')

    def test_sdl_wayland_matrix_text_pointer_popup_and_borders(self):
        for w,h in ((1280,720),(1024,768)):
            for display in (1,2):
                for font in (1,2):
                    name=f'{w}x{h}-d{display}-f{font}'
                    with self.subTest(name=name):
                        self.app('a',popup=True,font=font,start=True)
                        p=self.attach(w,h,display)
                        self.x.type('hi')
                        self.x.key(0xffe1,1);self.x.type('a');self.x.key(0xffe1,0)
                        self.x.key(0xffe3,1);self.x.type('c');self.x.key(0xffe3,0)
                        self.wait(lambda:all('TEXT '+s in self.log() for s in ('68','69','41','03')))
                        self.assertIsNone(p.poll())
                        self.point(100,120,w,h);self.x.button(1,1);self.x.button(1,0)
                        self.wait(lambda:'BUTTON 272 0' in self.log())
                        self.x.button(4,1);self.x.button(4,0)
                        self.wait(lambda:'AXIS 0 -15.00' in self.log())
                        self.point(80,80,w,h)
                        self.wait(lambda:'POINTER enter popup' in self.log())
                        self.screenshot(name,[(1,40,50,160,100,True)],(80,80) if w==1280 else (80,80),w,h,font)
                        if h==768:
                            before=self.log().count('BUTTON');self.x.motion(200,20);self.x.button(1,1);self.x.button(1,0)
                            time.sleep(.1);self.assertEqual(self.log().count('BUTTON'),before)
                        self.shortcut('d');self.assertEqual(self.finish(p)[0],0)
                        self.assertNotIn('KEY 32 ',self.log())
                        self.assertEqual(self.run_client('stop','local').returncode,0)
                        (EVIDENCE/(name+'.fixture.log')).write_text(self.log());self.x.close();del self.x

    def test_grabs_focus_reset_move_resize_and_lease_loss(self):
        self.app(start=True);p=self.attach()
        self.point(100,120);self.x.button(1,1);self.point(800,600)
        self.x.button(8,1);self.x.button(8,0)
        self.point(900,650);self.x.button(1,0)
        self.wait(lambda:'BUTTON 272 0' in self.log())
        self.assertIn('MOTION 860.00 600.00',self.log())
        self.point(150,130);self.x.button(2,1)
        self.wait(lambda:'REQUEST move' in self.log())
        self.point(250,210);self.x.button(2,0)
        self.screenshot('moved',[(1,140,130,160,100,False)],(250,210))
        self.point(290,220);self.x.button(3,1)
        self.wait(lambda:'REQUEST resize' in self.log())
        self.point(330,250);self.x.button(3,0)
        self.wait(lambda:'CONFIGURE 200x130' in self.log())
        self.screenshot('resized',[(1,140,130,200,130,False)],(330,250))
        self.x.key(0xffe1,1);self.point(200,180);self.x.button(1,1)
        self.x.focus(self.x.root)
        self.wait(lambda:'KEY 42 0' in self.log() and self.log().count('BUTTON 272 0')>=2)
        self.x.key(0xffe1,0);self.x.button(1,0);self.x.focus(self.x.window)
        self.x.type('a');self.wait(lambda:'TEXT 61' in self.log())
        self.app('b',2);self.x.key(0xffe9,1);self.x.key(0xffbe,1);self.x.key(0xffbe,0);self.x.key(0xffe9,0)
        self.wait(lambda:self.log().count('KEYBOARD enter')>=2)
        self.assertNotIn('KEY 59 ',self.log()+self.log('b'))
        self.x.key(0xffe3,1);self.point(200,180);self.x.button(2,1);self.point(240,220)
        p.kill();self.finish(p)
        self.wait(lambda:'KEY 29 0' in self.log())
        self.x.key(0xffe3,0);self.x.button(2,0);self.x.close();del self.x
        p=self.attach();self.x.type('a')
        self.wait(lambda:self.log().count('TEXT 61')>=2)
        self.point(500,500)
        self.screenshot('reattached-drag-cancelled',[(2,40,50,160,100,False),(1,180,170,200,130,False)],(500,500))
        self.shortcut('q');code,err=self.finish(p);self.assertEqual(code,0,err)

    def test_motion_bursts_keep_button_positions(self):
        self.app(start=True);p=self.attach()
        self.point(60,70)
        self.wait(lambda:'POINTER enter' in self.log())
        offset=len(self.log())
        # Queue two bursts before one SDL poll. The press and release must
        # each retain their own last coordinate, even under backpressure.
        os.kill(p.pid,signal.SIGSTOP)
        try:
            self.wait(lambda:Path(f'/proc/{p.pid}/status').read_text().split('State:\t')[1][0]=='T')
            for start,pressed in ((61,1),(101,0)):
                for x in range(start,start+40):
                    self.x.xt.XTestFakeMotionEvent(self.x.d,0,x,90,0)
                self.x.xt.XTestFakeButtonEvent(self.x.d,1,pressed,0)
            self.x.flush()
        finally:os.kill(p.pid,signal.SIGCONT)
        self.wait(lambda:'BUTTON 272 0' in self.log()[offset:])
        events=self.log()[offset:]
        self.assertRegex(events,r'MOTION 60\.00 40\.00\nBUTTON 272 1')
        self.assertRegex(events,r'MOTION 100\.00 40\.00\nBUTTON 272 0')
        self.assertLess(events.count('MOTION '),10)
        self.shortcut('q');code,err=self.finish(p);self.assertEqual(code,0,err)

    def test_undecorated_window_shortcuts_and_menu(self):
        self.app(start=True);p=self.attach()
        self.point(100,120)
        self.x.key(0xffe9,1)
        self.x.button(1,1);self.point(200,200);self.x.button(1,0)
        self.screenshot('alt-move',[(1,140,130,160,100,False)],(200,200))
        self.x.button(3,1);self.point(240,230);self.x.button(3,0)
        self.x.key(0xffe9,0)
        self.wait(lambda:'CONFIGURE 200x130' in self.log())
        self.screenshot('alt-resize',[(1,140,130,200,130,False)],(240,230))

        def menu():
            self.point(200,170)
            self.x.key(0xffe9,1);self.x.type(' ');self.x.key(0xffe9,0)
            self.wait(lambda:bytes.fromhex('172232')*80 in self.x.image(1280,720))

        menu()
        self.point(230,190);self.x.button(1,1);self.x.button(1,0)
        self.point(270,230);self.x.button(1,1);self.x.button(1,0)
        self.screenshot('menu-move',[(1,180,170,200,130,False)],(270,230))
        menu()
        self.point(230,220);self.x.button(1,1);self.x.button(1,0)
        self.point(270,250);self.x.button(1,1);self.x.button(1,0)
        self.wait(lambda:'CONFIGURE 240x160' in self.log())
        self.screenshot('menu-resize',[(1,180,170,240,160,False)],(270,250))
        self.assertNotIn('BUTTON ',self.log())
        self.assertNotIn('KEY 57 ',self.log())
        menu()
        self.point(230,255);self.x.button(1,1);self.x.button(1,0)
        self.wait(lambda:'CLOSE' in self.log())
        self.shortcut('q');code,err=self.finish(p);self.assertEqual(code,0,err)

    def test_surface_destruction_cancels_ordinary_drag(self):
        self.app(start=True);p=self.attach();self.point(100,120);self.x.button(1,1)
        self.wait(lambda:'BUTTON 272 1' in self.log())
        pid=int(re.search(r'ISOLATION .* pid=(\d+)',self.log())[1])
        self.assertEqual(Path(f'/proc/{pid}/exe').resolve(),(BUILD/'host/windows-client').resolve())
        os.kill(pid,signal.SIGTERM)
        self.app('b',2);self.point(100,120);self.x.button(1,0);self.x.button(1,1);self.x.button(1,0)
        self.wait(lambda:'BUTTON 272 0' in self.log('b'))
        self.screenshot('destroyed-drag',[(2,40,50,160,100,False)],(100,120))
        self.shortcut('q');code,err=self.finish(p);self.assertEqual(code,0,err)

    def test_bounded_input_validation_and_duplicate_edges(self):
        self.app(start=True)
        def peer():
            value=relay.Peer(self.path);self.addCleanup(value.close);return value.attach()
        p=peer()
        for state in (1,1,0,0):self.assertEqual(p.send(7,struct.pack('!III',1,30,state))[0],0)
        self.wait(lambda:'KEY 30 0' in self.log())
        self.assertEqual(self.log().count('KEY 30 1'),1);self.assertEqual(self.log().count('KEY 30 0'),1)
        self.assertEqual(p.send(6)[0],0);p.close()
        for words in ((4,2,120),(4,0,12001),(5,1,0),(1,768,1),(3,280,1),(2,1280,0)):
            p=peer();self.assertEqual(p.send(7,struct.pack('!III',*words))[0],6);p.close()
        p=peer()
        for key in range(1,33):self.assertEqual(p.send(7,struct.pack('!III',1,key,1))[0],0)
        self.assertEqual(p.send(7,struct.pack('!III',1,33,1))[0],6);p.close()
        self.assertEqual(self.run_client('stop','local').returncode,0)

    def test_scaled_edge_clicks_match_visible_pixels(self):
        self.app(start=True);p=self.attach()
        self.point(140,110);self.x.button(2,1)
        self.wait(lambda:'REQUEST move' in self.log())
        self.point(143,110);self.x.button(2,0)
        self.x.resize(1024,768);self.point(400,400,1024,768)
        self.screenshot('scaled-edges',[(1,43,50,160,100,False)],(400,400),1024,768)
        rgb=self.x.image(1024,768)
        self.assertEqual(rgb[(176*1024+34)*3:(176*1024+34)*3+3],bytes.fromhex('cc2200'))
        self.assertEqual(rgb[(176*1024+162)*3:(176*1024+162)*3+3],bytes.fromhex('204080'))
        before=self.log().count('BUTTON 272 1')
        self.x.motion(34,176);self.x.button(1,1);self.x.button(1,0)
        self.wait(lambda:self.log().count('BUTTON 272 1')==before+1)
        self.assertIn('POINTER enter top 0.00 50.00',self.log())
        before=self.log().count('BUTTON')
        self.x.motion(162,176);self.x.button(1,1);self.x.button(1,0);time.sleep(.1)
        self.assertEqual(self.log().count('BUTTON'),before)
        self.shortcut('q');code,err=self.finish(p);self.assertEqual(code,0,err)


if __name__=='__main__':unittest.main(verbosity=2)
