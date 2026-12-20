#!/usr/bin/env python3
# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a static Linux x86-64 foot using the verified host's Dyne musl inputs."""
import argparse
import gzip
import hashlib
import io
import tarfile
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('builder', ROOT / 'tools/native-build.py')
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
pins = ROOT / 'tools/foot-sources.json'


def sources(offline):
    (ROOT / 'source-cache').mkdir(exist_ok=True)
    archives = {}
    for name, row in json.loads(pins.read_text()).items():
        path = ROOT / 'source-cache' / row['url'].split('/')[-1]
        if not path.exists():
            if offline:
                raise RuntimeError(f'offline terminal source missing: {path}')
            builder.fetch_archive(path, row['url'], row['sha256'])
        if hashlib.sha256(path.read_bytes()).hexdigest() != row['sha256']:
            raise RuntimeError(f'terminal source digest mismatch: {path}')
        archives[name] = path
    return archives


def compile_foot(host, work, archives):
    inputs = json.loads((host/'build-inputs.json').read_text())['inputs']
    compiler = Path(inputs['compiler'])
    if inputs['target'] != 'x86_64' or hashlib.sha256(compiler.read_bytes()).hexdigest() != inputs['compiler_sha256']:
        raise ValueError('expected verified Linux x86-64 compiler')
    prefix = work / 'prefix'
    env = dict(PATH=f"{prefix}/bin:{host}/native/bin:{compiler.parent}:/usr/bin:/bin",
               HOME=str(work), LC_ALL='C.UTF-8', PKG_CONFIG_PATH=str(prefix/'lib/pkgconfig'),
               PKG_CONFIG_LIBDIR=f"{host}/target/lib/pkgconfig:{host}/target/share/pkgconfig")
    def run(*cmd, cwd=work):
        subprocess.run(cmd, check=True, cwd=cwd, env=env)

    src = {}
    for name, path in archives.items():
        src[name] = work / ('src-' + name)
        if name == 'fonts-dejavu-mono':
            run('dpkg-deb', '-x', path, src[name])
        else:
            builder.extract_source(path, src[name], hashlib.sha256(path.read_bytes()).hexdigest())

    run(src['gperf']/'configure', '--prefix='+str(prefix))
    run('make', '-j4')
    run('make', 'install')
    run('cmake', '-S', src['expat']/'expat', '-B', 'expat', '-G', 'Ninja',
        '-DCMAKE_INSTALL_PREFIX='+str(prefix), '-DCMAKE_INSTALL_LIBDIR=lib',
        '-DCMAKE_C_COMPILER='+str(compiler), '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXE_LINKER_FLAGS=-static',
        '-DEXPAT_SHARED_LIBS=OFF', '-DEXPAT_BUILD_EXAMPLES=OFF', '-DEXPAT_BUILD_TOOLS=OFF',
        '-DEXPAT_BUILD_TESTS=OFF', '-DEXPAT_BUILD_DOCS=OFF', '-DEXPAT_BUILD_FUZZERS=OFF')
    run('cmake', '--build', 'expat', '--target', 'install', '--parallel', '4')

    def meson(name, *options):
        run('meson', 'setup', name, src[name], '--prefix', prefix, '--libdir=lib',
            '--native-file', host/'native.ini', '--cross-file', host/'musl.ini',
            '--default-library=static', '--buildtype=release', '--wrap-mode=nofallback',
            '-Dauto_features=disabled', '-Dwerror=false', *options)
        run('meson', 'compile', '-C', name, '-j4')
        run('meson', 'install', '-C', name, '--no-rebuild')

    meson('tllist')
    meson('freetype', '-Dzlib=system')
    meson('fontconfig', '-Dcache-build=disabled')
    meson('fcft', '-Dsvg-backend=none')
    meson('foot', '-Dtests=false', '-Dthemes=false', '-Dime=false', '-Dutmp-backend=none',
          '-Dterminfo=disabled', '-Ddefault-terminfo=xterm-256color')
    terminal = prefix / 'bin/foot'
    run('x86_64-linux-musl-strip', terminal)
    elf = subprocess.check_output(['readelf', '-l', '-d', terminal], text=True)
    if 'INTERP' in elf or '(NEEDED)' in elf:
        raise ValueError('terminal must be static')
    run(terminal, '--version')


def package(host, work, notices):
    files = {
        'foot': (work/'prefix/bin/foot').read_bytes(),
        'fonts/DejaVuSansMono.ttf': (work/'src-fonts-dejavu-mono/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf').read_bytes(),
        'fonts.conf': b'<fontconfig><dir prefix="relative">fonts</dir><cachedir prefix="xdg">fontconfig</cachedir></fontconfig>\n',
        'run-foot': b"""#!/bin/sh
dir=${0%/*}
# libxkbcommon needs a readable include directory for context creation.
# The compositor sends a complete keymap, so no host XKB files are used.
export XKB_CONFIG_ROOT="$dir" FONTCONFIG_FILE="$dir/fonts.conf"
exec "$dir/foot" --config=/dev/null --font="DejaVu Sans Mono:size=12" -w 830x450 /bin/sh -c 'unset FONTCONFIG_FILE XKB_CONFIG_ROOT; exec "${SHELL:-/bin/sh}"'
""",
    }
    for path in notices:
        files['notices/'+path.name] = path.read_bytes()
    files['SHA256SUMS'] = ''.join(f'{hashlib.sha256(data).hexdigest()}  {name}\n'
                                  for name, data in files.items()).encode()
    output = work/'foot.tar.gz'
    with output.open('wb') as stream, gzip.GzipFile(filename='', fileobj=stream, mode='wb', mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode='w') as archive:
            for name, data in files.items():
                entry = tarfile.TarInfo(name)
                entry.mode = 0o700 if name in ('foot','run-foot') else 0o600
                entry.size = len(data)
                archive.addfile(entry, io.BytesIO(data))
    output.replace(host/output.name)


def build(host, archives):
    notices = [ROOT/'notices'/name for name in (
        'expat-COPYING', 'fcft-LICENSE', 'fontconfig-COPYING', 'fonts-dejavu-mono-copyright',
        'foot-LICENSE', 'freetype-FTL.TXT', 'tllist-LICENSE', 'libxkbcommon-LICENSE',
        'wayland-COPYING', 'wayland-protocols-COPYING', 'libffi-LICENSE', 'musl-COPYRIGHT',
        'zlib-LICENSE', 'GCC-COPYING.RUNTIME', 'GPL-3')]
    digest = hashlib.sha256()
    for path in [Path(__file__), pins, host/'build-inputs.json', host/'musl.ini', host/'native.ini', *notices]:
        digest.update(path.name.encode())
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    archive, receipt = host/'foot.tar.gz', host/'foot.receipt'
    def fingerprint():
        return digest.hexdigest() + ' ' + hashlib.sha256(archive.read_bytes()).hexdigest()
    if archive.is_file() and receipt.is_file() and receipt.read_text() == fingerprint():
        return
    with tempfile.TemporaryDirectory(dir=host, prefix='foot-') as name:
        work = Path(name)
        compile_foot(host, work, archives)
        package(host, work, notices)
        receipt.write_text(fingerprint())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--offline', action='store_true')
    parser.add_argument('--host-build-dir', type=Path)
    args = parser.parse_args()
    archives = sources(args.offline)
    if args.host_build_dir:
        host = args.host_build_dir.resolve()
        build(host, archives)
