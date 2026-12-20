#!/usr/bin/env python3
# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Copy explicit release sources and archive cache, then run the offline full gate."""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import signal
import subprocess
import time

ROOT=Path(__file__).resolve().parents[1]

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir',required=True,type=Path,help='new unused directory; retained with logs')
    p.add_argument('--source-cache',type=Path,default=ROOT/'source-cache')
    a=p.parse_args();dest=a.work_dir.resolve();dest.mkdir(parents=True,exist_ok=False)
    source=dest/'plan-b-remote';source.mkdir()
    paths=(ROOT/'packaging/source-files.txt').read_text().splitlines()+(ROOT/'tools/release-sources.txt').read_text().splitlines()
    manifest={}
    for name in paths:
        f=ROOT/name
        if Path(name).is_absolute() or '..' in Path(name).parts or f.is_symlink() or not f.is_file():raise ValueError('invalid release source: '+name)
        out=source/name;out.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(f,out)
        manifest[name]=hashlib.sha256(out.read_bytes()).hexdigest()
    cache=source/'source-cache';cache.mkdir()
    # Copy bytes; do not retain links into the working checkout or siblings.
    for f in sorted(a.source_cache.resolve().iterdir()):
        if f.is_file() and not f.is_symlink():shutil.copyfile(f,cache/f.name)
    (dest/'source-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    start=time.time()
    with (dest/'check-all.log').open('wb') as log:
        child=subprocess.Popen([source/'tools/check','all'],cwd=source,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        try:rc=child.wait(timeout=3600)
        except (KeyboardInterrupt,subprocess.TimeoutExpired):
            # tools/check catches KeyboardInterrupt in bounded() and settles
            # its separate owned build/test sessions before returning 124.
            os.killpg(child.pid,signal.SIGINT)
            try:child.wait(timeout=20)
            except subprocess.TimeoutExpired:os.killpg(child.pid,signal.SIGKILL);child.wait()
            rc=124
    record=dict(command='tools/check all',cwd=str(source),exit=rc,startedAt=start,completedAt=time.time(),platform=list(os.uname()),source=manifest)
    client=source/'build/client/viewer/plan-b-remote'
    selection=source/'build/last-deps.txt'
    for name,f in [('client',client),('host',Path(selection.read_text().strip())/'host/plan-b-remote-host' if selection.exists() else None)]:
        if f and f.exists():record[name+'SHA256']=hashlib.sha256(f.read_bytes()).hexdigest()
    for tool,args in [('python3',['--version']),('cc',['--version']),('ccache',['--version']),('meson',['--version']),('ninja',['--version']),('cmake',['--version']),('ssh',['-V'])]:
        try:
            r=subprocess.run([tool,*args],capture_output=True,timeout=5)
            record[tool]=(r.stdout+r.stderr).decode(errors='replace').splitlines()[:1]
        except (OSError,subprocess.TimeoutExpired) as error:record[tool]={'unavailable':str(error)}
    text=(dest/'check-all.log').read_text(errors='replace')
    record['suites']=re.findall(r'^Ran \d+ tests? in [0-9.]+s$',text,re.M)
    record['failureSummaries']=re.findall(r'^(?:FAIL:|ERROR:|FAIL |FAILED|Traceback).*$',text,re.M)
    record['log']=str(dest/'check-all.log')
    (dest/'result.json').write_text(json.dumps(record,indent=2)+'\n')
    print(json.dumps({k:v for k,v in record.items() if k!='source'}),flush=True)
    return rc

if __name__=='__main__':raise SystemExit(main())
