# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare current composed snapshots to an independent per-pixel RGB oracle."""
import re
import subprocess
import unittest
import windows
import scene


def oracle(font, x=40, y=50, updated=False, cursor=None):
    rgb=bytearray(bytes.fromhex('204080')*(1280*720))
    def rectangle(x,y,w,h,color):
        for row in range(max(y,0),min(y+h,720)):
            for col in range(max(x,0),min(x+w,1280)):
                pos=(row*1280+col)*3
                rgb[pos:pos+3]=color
    rectangle(x,y,160,100,bytes.fromhex('cc2200'))
    for row,line in enumerate(('010','101','111','101','101')):
        for col,bit in enumerate(line):
            if bit=='1': rectangle(x+4+col*font,y+4+row*font,font,font,b'\xff'*3)
    rectangle(x+10,y+10,40,40,bytes.fromhex('0000ff'))
    rectangle(x+20,y+20,40,40,bytes.fromhex('ffff00' if updated else 'ff00ff'))
    if cursor:
        # Independent literal geometry, not parsed from the host header.
        for row,line in enumerate(('#.......','##......','#w#.....','#ww#....',
                '#www#...','#wwww#..','#wwwww#.','#ww#####',
                '#w#w#...','##.w#...','#..#w#..','...##...')):
            for col,value in enumerate(line):
                if value!='.': rectangle(cursor[0]+col,cursor[1]+row,1,1,
                                         b'\x00'*3 if value=='#' else b'\xff'*3)
    return windows.HEADER+rgb


class Capture(unittest.TestCase):
    setUp=windows.Windows.setUp
    tearDown=windows.Windows.tearDown
    read_log=scene.Scene.read_log
    wait_for=scene.Scene.wait_for
    stop=scene.Scene.stop
    start=windows.Windows.start
    host_command=windows.Windows.host_command
    command=windows.Windows.command
    app_log=windows.Windows.app_log
    spawn=windows.Windows.spawn

    def image(self,name,expected):
        self.wait_for(lambda: bool(list(self.snapshots.glob('*.ppm'))) and
            sorted(self.snapshots.glob('*.ppm'))[-1].read_bytes()==expected)
        (self.root/(name+'-expected.ppm')).write_bytes(expected)
        (self.root/(name+'-actual.ppm')).write_bytes(sorted(self.snapshots.glob('*.ppm'))[-1].read_bytes())

    def exercise(self,font):
        process=self.start()
        self.spawn('fixture',1,False,'capture'+str(font))
        self.image('subsurfaces-font'+str(font),oracle(font))
        # An attachment reads owned storage twice with no app commit in between.
        self.command('snapshot'); before=(self.snapshots/'current.rgb').read_bytes()
        self.command('snapshot'); self.assertEqual((self.snapshots/'current.rgb').read_bytes(),before)
        self.assertEqual(before,oracle(font))
        generations=re.findall(r'SNAPSHOT generation=(\d+)',self.read_log())
        self.assertEqual(generations[-1],generations[-2])
        # The number of initial commits varies with compositor scheduling.
        # Only a successful readback writes a new frame after this failure.
        initial_frames = set(self.snapshots.glob('*.ppm'))
        self.command('read-fail')
        self.wait_for(lambda:'CAPTURE readback failed' in self.read_log())
        self.wait_for(lambda: set(self.snapshots.glob('*.ppm')) - initial_frames)
        self.command('snapshot')
        self.assertEqual((self.snapshots/'current.rgb').read_bytes(),before)
        self.assertGreater(int(re.findall(r'SNAPSHOT generation=(\d+)',self.read_log())[-1]),int(generations[-1]))
        self.command('cursor',400,400); self.image('cursor-one',oracle(font,cursor=(400,400)))
        self.command('cursor',1276,715); self.image('cursor-clipped',oracle(font,cursor=(1276,715)))
        self.command('cursor',1300,800)
        # Move completely offscreen and update a synchronized subsurface there.
        self.command('motion',150,130); self.command('button',272,1)
        self.wait_for(lambda:'REQUEST move accepted' in self.read_log())
        self.command('motion',1450,930)
        self.command('key',48,1); self.command('key',48,0)
        self.wait_for(lambda:'OFFSCREEN update' in self.app_log('fixture'))
        # The held grab returns that same surface, including its offscreen update.
        self.command('motion',150,130)
        self.image('returned-update',oracle(font,updated=True,cursor=(150,130)))
        self.command('motion',1370,790); self.command('button',272,0)
        self.image('clipped-window',oracle(font,x=1260,y=710,updated=True))
        self.command('close'); self.wait_for(lambda:self.read_log().count('REAP pid=')==1)
        self.stop(process)
        self.assertIn('remaining=0',self.read_log())

    def test_composed_font_1(self): self.exercise(1)
    def test_composed_font_2(self): self.exercise(2)

    def test_startup_failed_read_retries_without_app_paint(self):
        process=self.start('--test-read-failures','1')
        self.assertIn('CAPTURE readback failed generation=0',self.read_log())
        self.assertIn('READY ',self.read_log()); self.stop(process)

    def test_persistent_startup_failure_is_bounded(self):
        result=subprocess.run(self.host_command('--test-read-failures','100'),env=self.env,
                              capture_output=True,text=True,timeout=5)
        (self.root/'persistent-failure.log').write_text(result.stdout+result.stderr)
        self.assertEqual(result.returncode,1)
        self.assertNotIn('READY ',result.stdout)
        self.assertEqual(result.stderr.count('CAPTURE readback failed'),4)
        self.assertIn('CAPTURE retries exhausted',result.stderr)
        self.assertFalse((self.root/'plan-b-remote-0').exists())


if __name__=='__main__': unittest.main(verbosity=2)
