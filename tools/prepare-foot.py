#!/usr/bin/env python3
"""Extract pinned Debian amd64 foot into a private build tree (never install)."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import urllib.request

ROOT=Path(__file__).resolve().parents[1]
# Debian trixie Packages.xz authenticated by Debian archive InRelease, 2026-12-16.
PACKAGES=[
 ('foot_1.21.0-2_amd64.deb','pool/main/f/foot/','8170fbd28c85e02a72af32393c2b2d420a2ff91264b12218f6d2c819419d44e2'),
 ('libfcft4t64_3.3.1-1_amd64.deb','pool/main/f/fcft/','306d595314f20069ca95ebac52a1cdc39d85b209a54684a473518b5733c34104'),
 ('libutf8proc3_2.9.0-1+b2_amd64.deb','pool/main/u/utf8proc/','d26d6916c35a74bc6a0d51e6efef222c3c096405a8fb65a229fd33ebad3ad500')]

def prepare(build=None,download=False,cache_only=False):
    cache=ROOT/'source-cache';cache.mkdir(exist_ok=True)
    archives=[]
    for name,pool,digest in PACKAGES:
        archive=cache/name
        if not archive.exists() and download:
            temporary=archive.with_suffix('.download')
            try:
                with urllib.request.urlopen('https://deb.debian.org/debian/'+pool+name,timeout=45) as src,temporary.open('wb') as out:
                    shutil.copyfileobj(src,out)
                if hashlib.sha256(temporary.read_bytes()).hexdigest()!=digest:raise ValueError('bad foot package digest: '+name)
                temporary.replace(archive)
            finally:temporary.unlink(missing_ok=True)
        if not archive.exists():raise RuntimeError('missing real foot; install foot normally or run python3 tools/prepare-foot.py --download --cache-only')
        if hashlib.sha256(archive.read_bytes()).hexdigest()!=digest:raise ValueError('bad foot package digest: '+name)
        archives.append(archive)
    if cache_only:return cache
    target=build/'foot-runtime';target.mkdir(parents=True,exist_ok=True)
    for archive in archives:
        subprocess.run(['dpkg-deb','--extract',archive,target],check=True,timeout=20)
    return target

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--download',action='store_true');p.add_argument('--build-dir',type=Path)
    p.add_argument('--cache-only',action='store_true',help='verify/download packages without creating a build tree')
    a=p.parse_args()
    if not a.cache_only and a.build_dir is None:p.error('--build-dir is required unless --cache-only is given')
    print(prepare(a.build_dir.resolve() if a.build_dir else None,a.download,a.cache_only))
