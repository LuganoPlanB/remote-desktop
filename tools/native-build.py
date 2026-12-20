#!/usr/bin/env python3
# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pinned native scanner and musl target builder; no system installation."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zlib

ROOT = Path(__file__).resolve().parent.parent
TOOLCHAIN = json.loads((ROOT / 'tools/toolchain.json').read_text())


def run(args, cwd, env):
    print('+', shlex.join(map(str, args)), flush=True)
    subprocess.run(list(map(str, args)), cwd=cwd, env=env, check=True)


def tree_digest(directory):
    digest = hashlib.sha256()
    for path in sorted(directory.rglob('*')):
        digest.update(str(path.relative_to(directory)).encode() + b'\0')
        if path.is_symlink():
            digest.update(b'L' + os.readlink(path).encode())
        elif path.is_file():
            digest.update(b'F' + hashlib.sha256(path.read_bytes()).digest())
        else:
            digest.update(b'D')
        digest.update(str(path.lstat().st_mode).encode() + b'\0')
    return digest.hexdigest()


def extract_source(archive, target, archive_digest):
    marker = target.with_name(target.name + '.extracted.json')
    if target.exists():
        if not marker.exists():
            raise RuntimeError(f'incomplete source extraction: {target}; use a fresh build directory')
        identity = json.loads(marker.read_text())
        if identity != {'archive': archive_digest, 'tree': tree_digest(target)}:
            raise RuntimeError(f'changed source extraction: {target}; use a fresh build directory')
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.extract-', dir=target.parent) as directory:
        stage = Path(directory) / 'source'
        stage.mkdir()
        with tarfile.open(archive) as source:
            for member in source.getmembers():
                parts = Path(member.name).parts
                if len(parts) < 2:
                    continue
                member.name = str(Path(*parts[1:]))
                source.extract(member, stage, filter='data')
        identity = {'archive': archive_digest, 'tree': tree_digest(stage)}
        stage.rename(target)
        marker.write_text(json.dumps(identity) + '\n')


fetch_archive = runpy.run_path(str(ROOT / 'tools/download.py'))['fetch_archive']


def sources(cache, dest, offline):
    result = {}
    for row in json.loads((ROOT / 'tools/sources.json').read_text()):
        archive = cache / row['file']
        if not archive.exists():
            if offline:
                raise RuntimeError(f'offline source missing: {archive}')
            fetch_archive(archive, row['url'], row['sha256'], row.get('mirror'))
        elif hashlib.sha256(archive.read_bytes()).hexdigest() != row['sha256']:
            raise RuntimeError(f'source digest mismatch: {archive}')
        target = dest / (row['name'] + '-' + row['version'])
        extract_source(archive, target, row['sha256'])
        result[row['name']] = target
    return result


def xwayland_payload(target, cache, offline, build):
    """Pin one compressed XLibre executable inside the matching host."""
    release = json.loads((ROOT / 'tools/xwayland.json').read_text())
    row = release['targets'][target]
    binary = cache / row['file']
    if not binary.exists():
        if offline:
            raise RuntimeError(f'offline Xwayland missing: {binary}')
        url = f"https://github.com/dyne/xwayland/releases/download/v{release['version']}/{binary.name}"
        fetch_archive(binary, url, row['sha256'])
    data = binary.read_bytes()
    if hashlib.sha256(data).hexdigest() != row['sha256']:
        raise RuntimeError(f'Xwayland digest mismatch: {binary}')
    compressed = zlib.compress(data, 9)
    header = build / 'target/include/xwayland-payload.h'
    header.parent.mkdir(parents=True, exist_ok=True)
    # Generate a private header only for the host translation unit.
    content = (f'#define XWAYLAND_VERSION "{release["version"]}"\n'
               f'#define XWAYLAND_SIZE {len(data)}UL\n'
               'static const unsigned char xwayland_z[] = {\n' +
               ',\n'.join(','.join(map(str, compressed[i:i+32]))
                           for i in range(0, len(compressed), 32)) + '\n};\n')
    if not header.exists() or header.read_text() != content:
        header.write_text(content)


def write_json(path, value):
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, delete=False) as output:
        temporary = Path(output.name)
        try:
            json.dump(value, output, indent=2)
            output.write('\n')
            output.close()
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)


def admit_build(build, inputs):
    """Never attach a new identity to pre-existing or legacy configured outputs."""
    marker = build / 'build-inputs.json'
    expected = {'schema': 2, 'directory': str(build.resolve()), 'inputs': inputs}
    if marker.exists():
        if json.loads(marker.read_text()) != expected:
            raise RuntimeError(f'unverified or changed build identity: {build}; use a fresh --build-dir')
        return
    # tools/check opens its log in a newly allocated build directory before launch.
    existing = [path for path in build.iterdir() if path.name != 'build.log' or not path.is_file()]
    if existing:
        raise RuntimeError(f'unmarked build outputs: {build}; preserve them and use a fresh --build-dir')
    write_json(marker, expected)


def configuration_identity(command, out, files):
    return {'command': list(map(str, command)), 'configuration': {
        name: hashlib.sha256((out / name).read_bytes()).hexdigest() for name in files}}


def reuse_configuration(command, out, files):
    """Validate the actual saved configuration before skipping setup."""
    receipt = out / 'build-recipe.json'
    if not out.exists() or not any(out.iterdir()):
        return False
    if not receipt.exists():
        raise RuntimeError(f'unreceipted configuration: {out}; use a fresh --build-dir')
    try:
        current = configuration_identity(command, out, files)
    except FileNotFoundError as error:
        raise RuntimeError(f'incomplete configuration: {out}; use a fresh --build-dir') from error
    if json.loads(receipt.read_text()) != current:
        raise RuntimeError(f'changed configuration: {out}; use a fresh --build-dir')
    return True


def record_configuration(command, out, files):
    write_json(out / 'build-recipe.json', configuration_identity(command, out, files))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target', choices=TOOLCHAIN['targets'], default='x86_64')
    parser.add_argument('--offline', action='store_true')
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build')
    parser.add_argument('--source-cache', type=Path, default=ROOT / 'source-cache')
    parser.add_argument('--verify-sources', action='store_true')
    args = parser.parse_args()
    build = args.build_dir.resolve()
    build.mkdir(parents=True, exist_ok=True)
    inputs = {name: hashlib.sha256((ROOT / 'tools' / name).read_bytes()).hexdigest()
              for name in ['native-build.py', 'download.py', 'xwayland.json', 'sources.json', 'musl.ini.in', 'toolchain.json']}
    for tool in ['cc', 'ccache', 'meson', 'ninja', 'pkg-config', 'make']:
        resolved = shutil.which(tool)
        inputs['tool:' + tool] = {'path': resolved, 'sha256':
            hashlib.sha256(Path(resolved).read_bytes()).hexdigest() if resolved else None}
    target = TOOLCHAIN['targets'][args.target]
    triple = target['triple']
    root = Path(os.environ.get('DYNE_MUSL_ROOT', TOOLCHAIN['root'])).resolve()
    compiler = root / 'bin' / (triple + '-gcc')
    pin = target
    # Preserve the original local x86-64 build on the preinstalled toolchain.
    if (args.target == 'x86_64' and 'DYNE_MUSL_ROOT' not in os.environ and compiler.is_file()
            and hashlib.sha256(compiler.read_bytes()).hexdigest() == TOOLCHAIN['legacy_x86_64']['compiler_sha256']):
        pin = TOOLCHAIN['legacy_x86_64']
    inputs.update(target=args.target, compiler=str(compiler),
                  compiler_sha256=pin['compiler_sha256'], tree_sha256=pin['tree_sha256'])
    admit_build(build, inputs)
    src = sources(args.source_cache.resolve(), build / 'sources', args.offline)
    xwayland_payload(args.target, args.source_cache.resolve(), args.offline, build)
    if args.verify_sources:
        print(f'PASS source digests: {len(src)+1}')
        return
    if (hashlib.sha256(compiler.read_bytes()).hexdigest() != pin['compiler_sha256'] or
            tree_digest(root) != pin['tree_sha256']):
        raise RuntimeError('pinned Dyne musl compiler or toolchain tree digest mismatch')
    env = os.environ.copy()
    # Ignore ambient flags/search paths that could admit native libraries.
    for key in ('CC', 'CXX', 'CFLAGS', 'CPPFLAGS', 'LDFLAGS', 'LIBRARY_PATH',
                'CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'PKG_CONFIG_PATH',
                'PKG_CONFIG_SYSROOT_DIR', 'PKG_CONFIG_LIBDIR'):
        env.pop(key, None)
    env['LC_ALL'] = 'C'
    prefix = build / 'target'
    native = build / 'native'
    jobs = str(min(os.cpu_count() or 2, 8))
    cache = shutil.which('ccache')
    cc = ([cache] if cache else []) + [str(compiler)]
    native_cc = ([cache] if cache else []) + [shutil.which('cc')]
    bison = build / 'bison-native'
    bison_command = [src['bison'] / 'configure', '--prefix=' + str(native), '--disable-nls']
    make_config = ['Makefile', 'config.status']
    if not reuse_configuration(bison_command, bison, make_config):
        bison.mkdir(exist_ok=True)
        run(bison_command, bison, dict(env, CC=shlex.join(native_cc)))
        record_configuration(bison_command, bison, make_config)
    run(['make', '-j' + jobs], bison, env)
    run(['make', 'install'], bison, env)
    env['PATH'] = os.pathsep.join([str(native / 'bin'), str(root / 'bin'), env['PATH']])
    env['PKG_CONFIG_PATH'] = ''
    env['PKG_CONFIG_LIBDIR'] = str(prefix / 'lib/pkgconfig') + ':' + str(prefix / 'share/pkgconfig')
    # Native dependency resolution is explicit and independent of target pkg-config.
    native_pc = build / 'native-pkg-config'
    native_pc.write_text('#!/bin/sh\nunset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR\n'
                         'export PKG_CONFIG_LIBDIR=' + shlex.quote(str(native / 'lib/pkgconfig') +
                         ':' + str(native / 'share/pkgconfig') +
                         ':/usr/lib/x86_64-linux-gnu/pkgconfig:/usr/share/pkgconfig') +
                         '\nexec /usr/bin/pkg-config "$@"\n')
    native_pc.chmod(0o755)
    native_file = build / 'native.ini'
    native_file.write_text('[binaries]\nc = ' + repr(native_cc) + '\npkg-config = ' + repr(str(native_pc)) + '\n')
    cross = build / 'musl.ini'
    cross.write_text((ROOT / 'tools/musl.ini.in').read_text()
                     .replace('@CC@', repr(cc))
                     .replace('@BIN_PREFIX@', str(root / 'bin' / triple))
                     .replace('@CPU@', target['cpu'])
                     .replace('@WRAPPER@', 'false' if args.target == 'x86_64' else 'true')
                     .replace('@PKG_CONFIG_LIBDIR@', repr(env['PKG_CONFIG_LIBDIR'].split(':'))))
    def meson(name, source, options=(), target=True):
        out = build / name
        command = ['meson', 'setup', out, source, '--prefix', prefix if target else native,
                   '--libdir=lib', '--buildtype=release', '--wrap-mode=nofallback',
                   '--default-library=static', '--native-file', native_file,
                   *(['--cross-file', cross] if target else []), *options]
        files = ['build.ninja', 'meson-private/coredata.dat']
        if not reuse_configuration(command, out, files):
            run(command, ROOT, env)
            record_configuration(command, out, files)
        run(['meson', 'compile', '-C', out, '-j', jobs], ROOT, env)
        run(['meson', 'install', '-C', out, '--no-rebuild'], ROOT, env)
        # A successful Meson regeneration during compile can update these bytes.
        record_configuration(command, out, files)
    meson('wayland-native', src['wayland'], ['-Dlibraries=false', '-Dscanner=true',
          '-Dtests=false', '-Ddocumentation=false', '-Ddtd_validation=false'], False)
    ffi = build / 'ffi-target'
    ffi_command = [src['libffi'] / 'configure', '--host=' + triple, '--prefix=' + str(prefix),
                   '--libdir=' + str(prefix / 'lib'), '--disable-shared', '--enable-static',
                   '--disable-docs', '--disable-multi-os-directory']
    if not reuse_configuration(ffi_command, ffi, make_config):
        ffi.mkdir(exist_ok=True)
        ffi_env = dict(env, CC=shlex.join(cc), LDFLAGS='-static')
        run(ffi_command, ffi, ffi_env)
        record_configuration(ffi_command, ffi, make_config)
    run(['make', '-j' + jobs], ffi, env)
    run(['make', 'install'], ffi, env)
    meson('wayland-target', src['wayland'], ['-Dscanner=false', '-Dtests=false',
          '-Ddocumentation=false', '-Ddtd_validation=false'])
    meson('protocols', src['wayland-protocols'], ['-Dtests=false'])
    meson('drm', src['libdrm'], ['-Dauto_features=disabled', '-Dtests=false',
          '-Dintel=disabled', '-Dradeon=disabled', '-Damdgpu=disabled', '-Dnouveau=disabled'])
    meson('xkb', src['libxkbcommon'], ['-Denable-tools=false', '-Denable-x11=false',
          '-Denable-wayland=false', '-Denable-docs=false', '-Denable-xkbregistry=false',
          '-Denable-bash-completion=false', '-Dxkb-config-root=/nonexistent',
          '-Dxkb-config-extra-path=/nonexistent', '-Dx-locale-root=/nonexistent'])
    meson('pixman', src['pixman'], ['-Dtests=disabled', '-Ddemos=disabled',
          '-Dgtk=disabled', '-Dlibpng=disabled'])
    zlib = build / 'zlib-target'
    zlib_command = [src['zlib'] / 'configure', '--static', '--prefix=' + str(prefix)]
    if not reuse_configuration(zlib_command, zlib, ['Makefile']):
        zlib.mkdir(exist_ok=True)
        run(zlib_command, zlib,
            dict(env, CC=shlex.join(cc), AR=triple + '-ar', RANLIB=triple + '-ranlib', LDFLAGS='-static'))
        record_configuration(zlib_command, zlib, ['Makefile'])
    run(['make', '-j' + jobs], zlib, env)
    run(['make', 'install'], zlib, env)
    # These libraries provide the X11 window manager. The server is a separate ELF.
    def autotools(name, options=()):
        out = build / (name + '-target')
        command = [src[name] / 'configure', '--host=' + triple,
                   '--prefix=' + str(prefix), '--libdir=' + str(prefix / 'lib'),
                   '--disable-shared', '--enable-static', *options]
        if not reuse_configuration(command, out, make_config):
            out.mkdir(exist_ok=True)
            run(command, out, dict(env, CC=shlex.join(cc), LDFLAGS='-static'))
            record_configuration(command, out, make_config)
        run(['make', '-j' + jobs], out, env)
        run(['make', 'install'], out, env)
    # XLibre's pinned snapshots ship Meson definitions, without generated configure scripts.
    meson('xorgproto-target', src['xorgproto'])
    meson('xau-target', src['xau'])
    autotools('xcb-proto')
    autotools('xcb', ['--disable-doxygen-doc', '--disable-devel-docs',
                     '--without-doxygen', '--disable-screensaver', '--disable-xinput',
                     '--enable-composite', '--enable-res', '--disable-xdmcp'])
    autotools('xcb-util-wm')
    # wlroots consumes Xwayland build metadata for flags and the runtime name.
    # Declare the modern listenfd interface, without requiring a build-host
    # executable or allowing native X libraries into the target prefix.
    (prefix / 'lib/pkgconfig/xwayland.pc').write_text(
        'prefix=' + str(prefix) + '\n'
        'xwayland=Xwayland\nhave_listenfd=true\n'
        'Name: Xwayland runtime contract\nDescription: Optional system Xwayland\n'
        'Version: 21.1.0\n')
    meson('wlroots', src['wlroots'], ['-Dbackends=[]', '-Drenderers=[]', '-Dallocators=[]',
          '-Dsession=disabled', '-Dcolor-management=disabled', '-Dxwayland=enabled',
          '-Dxcb-errors=disabled', '-Dlibliftoff=disabled', '-Dexamples=false'])
    meson('host', ROOT)
    notices = build / 'notices'
    notices.mkdir(exist_ok=True)
    for name, path in src.items():
        for pattern in ('COPYING*', 'LICENSE*'):
            for notice in path.glob(pattern):
                if notice.is_file():
                    shutil.copyfile(notice, notices / (name + '-' + notice.name))
    shutil.copyfile(src['zlib'] / 'README', notices / 'zlib-README')
    print('PASS build: pinned musl static target and native scanner')


if __name__ == '__main__':
    main()
