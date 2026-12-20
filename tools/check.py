#!/usr/bin/env python3
# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run named checks with bounded subprocess lifetimes and retained build logs."""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def selected_build():
    selection = ROOT / 'build/last-deps.txt'
    if selection.exists():
        return Path(selection.read_text().strip())
    return ROOT / ('build' if (ROOT / 'build/build-inputs.json').exists() else 'build/host-build')


def bounded(args, env, timeout, output=None):
    # This process owns a newly created session/group, including build children.
    process = subprocess.Popen(args, cwd=ROOT, env=env, stdout=output,
                               stderr=subprocess.STDOUT if output else None,
                               start_new_session=True)
    try:
        return process.wait(timeout=timeout)
    except (subprocess.TimeoutExpired, KeyboardInterrupt):
        os.killpg(process.pid, signal.SIGTERM)
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
        print('FAIL check interrupted or timed out; owned build group stopped', file=sys.stderr)
        return 124


def deps():
    (ROOT / 'build').mkdir(exist_ok=True)
    build = Path(tempfile.mkdtemp(prefix='deps-', dir=ROOT / 'build'))
    log = build / 'build.log'
    print('deps fresh offline build:', build, flush=True)
    # Poison ambient native search paths; the builder must clear them.
    env = dict(os.environ, PKG_CONFIG_PATH='/usr/lib/x86_64-linux-gnu/pkgconfig')
    with log.open('wb') as output:
        result = bounded([ROOT / 'tools/build-host', '--offline', '--build-dir', build],
                         env, 1200, output)
    if result:
        print(f'FAIL fresh build exit={result}; full log: {log}', file=sys.stderr)
        return result
    (ROOT / 'build/last-deps.txt').write_text(str(build) + '\n')
    return bounded([sys.executable, ROOT / 'tests/deps.py'],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 120)


def build_host(build, log_name):
    """Use the builder's admission and receipt refresh for focused checks."""
    (ROOT / 'build').mkdir(exist_ok=True)
    log = (build if (build / 'build-inputs.json').exists() else ROOT / 'build') / log_name
    with log.open('wb') as output:
        result = bounded([ROOT / 'tools/build-host', '--offline', '--build-dir', build],
                         os.environ.copy(), 120, output)
    if result:
        print(f'FAIL host build exit={result}; full log: {log}', file=sys.stderr)
    return result


def static(build=None):
    if build is None:
        build = selected_build()
    result = build_host(build, 'static-build.log')
    if result:
        return result
    return bounded([sys.executable, ROOT / 'tests/static.py'],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 120)


def all_checks():
    result = deps()
    if not result:
        result = static()
    if not result:
        result = scene()
    if not result:
        result = windows()
    if not result:
        result = owner(None, 'xwayland')
    if not result:
        result = owner()
    if not result:
        result = relay()
    if not result:
        result = signals()
    if not result:
        result = capture()
    if not result:
        result = wire()
    if not result:
        result = pacing()
    if not result:
        result=viewer()
    if not result:
        result = input_checks()
    if not result:
        result = payload()
    if not result:
        result = ssh_checks()
    if not result:
        result = reconnect()
    return result if result else docs()


def scene(build=None):
    if build is None:
        build = selected_build()
    result = build_host(build, 'scene-build.log')
    if result:
        return result
    return bounded([sys.executable, ROOT / 'tests/scene.py'],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 120)


def windows(build=None):
    if build is None:
        build = selected_build()
    result = build_host(build, 'windows-build.log')
    if result:
        return result
    return bounded([sys.executable, ROOT / 'tests/windows.py'],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 120)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('group', choices=['deps', 'static', 'scene', 'windows', 'xwayland', 'owner', 'relay', 'signals', 'capture', 'wire', 'pacing', 'viewer', 'input', 'payload', 'ssh', 'reconnect', 'docs', 'all'])
    parser.add_argument('--build-dir', type=Path, help='existing dependency build for static/scene/windows/owner/relay/signals/capture/wire/pacing checks')
    args = parser.parse_args()
    if args.build_dir and args.group in ('deps', 'all'):
        parser.error('--build-dir cannot be used with deps or all')
    return {'deps': deps, 'static': lambda: static(args.build_dir.resolve() if args.build_dir else None),
            'scene': lambda: scene(args.build_dir.resolve() if args.build_dir else None),
            'windows': lambda: windows(args.build_dir.resolve() if args.build_dir else None),
            'xwayland': lambda: owner(args.build_dir.resolve() if args.build_dir else None, 'xwayland'),
            'owner': lambda: owner(args.build_dir.resolve() if args.build_dir else None),
            'relay': lambda: relay(args.build_dir.resolve() if args.build_dir else None),
            'signals': lambda: signals(args.build_dir.resolve() if args.build_dir else None),
            'capture': lambda: capture(args.build_dir.resolve() if args.build_dir else None),
            'wire': lambda: wire(args.build_dir.resolve() if args.build_dir else None),
            'pacing': lambda: pacing(args.build_dir.resolve() if args.build_dir else None),
            'viewer': lambda: viewer(args.build_dir.resolve() if args.build_dir else None),
            'input': lambda: input_checks(args.build_dir.resolve() if args.build_dir else None),
            'payload': lambda: payload(args.build_dir.resolve() if args.build_dir else None),
            'ssh': lambda: ssh_checks(args.build_dir.resolve() if args.build_dir else None),
            'reconnect': lambda: reconnect(args.build_dir.resolve() if args.build_dir else None),
            'docs': lambda: docs(args.build_dir.resolve() if args.build_dir else None),
            'all': all_checks}[args.group]()


def owner(build=None, group='owner'):
    if build is None:
        build = selected_build()
    result = build_host(build, group + '-build.log')
    if result:
        return result
    return bounded(['bwrap', '--unshare-user', '--unshare-ipc', '--unshare-net', '--unshare-uts',
                    '--unshare-pid', '--die-with-parent', '--new-session',
                    '--ro-bind', '/', '/', '--bind', str(build), str(build),
                    '--tmpfs', '/tmp', '--dev', '/dev', '--tmpfs', '/dev/shm', '--proc', '/proc',
                    '--', sys.executable, ROOT / ('tests/' + group + '.py')],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build),
                        PLAN_B_REMOTE_TEST_PARENT_PID_NS=os.readlink('/proc/self/ns/pid')), 120)


def relay(build=None):
    return owner(build, 'relay')


def signals(build=None):
    return owner(build, 'signals')


def wire(build=None):
    return owner(build, 'wire')


def pacing(build=None):
    return owner(build, 'pacing')


def viewer(build=None,group='viewer'):
    (ROOT / 'build').mkdir(exist_ok=True)
    command = [sys.executable, ROOT / 'tools/build-client', '--offline']
    if build is not None:
        command += ['--host-build-dir', build]
    with (ROOT / 'build/client-build.log').open('wb') as output:
        result = bounded(command,
                         os.environ.copy(), 600, output)
    if result:
        print('FAIL client build; full log: build/client-build.log', file=sys.stderr)
        return result
    return owner(build, group)


def input_checks(build=None):
    return viewer(build,'input')


def payload(build=None):
    (ROOT / 'build').mkdir(exist_ok=True)
    if build is None:
        build = selected_build()
    with (ROOT / 'build/payload-build.log').open('wb') as output:
        result = bounded([sys.executable, ROOT / 'tools/build-client', '--offline',
                          '--host-build-dir', build], os.environ.copy(), 600, output)
    if result:
        print('FAIL payload build; full log: build/payload-build.log', file=sys.stderr)
        return result
    return bounded([sys.executable, ROOT / 'tests/payload.py'],
                   dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 180)


def ssh_checks(build=None):
    build = build or selected_build()
    (ROOT / 'build').mkdir(exist_ok=True)
    with (ROOT / 'build/ssh-build.log').open('wb') as output:
        result = bounded([sys.executable, ROOT / 'tools/build-client', '--offline',
                          '--host-build-dir', build], os.environ.copy(), 600, output)
    if result:
        print('FAIL SSH client build; full log: build/ssh-build.log', file=sys.stderr)
        return result
    # Mount only toolchain/runtime libraries and project deliverables. Real user
    # homes, credentials, network and account databases are absent.
    return bounded(['bwrap', '--unshare-all', '--die-with-parent', '--new-session',
                    '--ro-bind', '/usr', '/usr', '--symlink', 'usr/bin', '/bin',
                    '--symlink', 'usr/sbin', '/sbin', '--symlink', 'usr/lib', '/lib',
                    '--symlink', 'usr/lib64', '/lib64',
                    '--ro-bind', str(ROOT), str(ROOT), '--bind', str(build), str(build),
                    '--tmpfs', '/tmp', '--tmpfs', '/run', '--tmpfs', '/etc',
                    '--dev', '/dev', '--tmpfs', '/dev/shm', '--proc', '/proc',
                    '--clearenv', '--setenv', 'PATH', '/usr/bin:/bin:/usr/sbin',
                    '--setenv', 'LANG', 'C.UTF-8', '--setenv', 'HOME', '/tmp/local',
                    '--setenv', 'PLAN_B_REMOTE_TEST_BUILD', str(build),
                    '--setenv', 'PLAN_B_REMOTE_TEST_PARENT_PID_NS', os.readlink('/proc/self/ns/pid'),
                    '--', sys.executable, ROOT / 'tests/ssh.py'], os.environ.copy(), 240)


def docs(build=None):
    return reconnect(build, 'docs')


def reconnect(build=None, group='reconnect'):
    build = build or selected_build()
    result = build_host(build, 'reconnect-build.log')
    if result:
        return result
    # Compile the test-only counter with the same pinned target archives.
    import shlex
    env = dict(os.environ, PKG_CONFIG_PATH='', PKG_CONFIG_LIBDIR=str(build / 'target/lib/pkgconfig'))
    flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', '--static', 'wayland-client', 'xkbcommon'], env=env, text=True)
    inputs = json.loads((build / 'build-inputs.json').read_text())['inputs']
    compiler = [inputs['compiler']]
    import shutil
    if shutil.which('ccache'):
        compiler.insert(0, shutil.which('ccache'))
    result = bounded([*compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-static',
                      '-I' + str(build / 'host'), ROOT / 'tests/reconnect-client.c',
                      build / 'host/xdg-shell-protocol.c', *shlex.split(flags),
                      '-o', build / 'host/reconnect-client'], env, 60)
    if result:
        return result
    result = payload(build)
    if result:
        return result
    # Use installed foot where present; otherwise extract only digest-pinned packages.
    runtime = None
    if not Path('/usr/bin/foot').is_file():
        import importlib.util
        spec = importlib.util.spec_from_file_location('prepare_foot', ROOT / 'tools/prepare-foot.py')
        module = importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
        runtime = module.prepare(build)
    mounts = ['--ro-bind', '/etc/fonts', '/etc/fonts']
    if group == 'docs':
        for path in ('/usr/bin/Xwayland', '/usr/local/bin/Xwayland', '/usr/libexec/Xwayland',
                     '/usr/lib/xorg/Xwayland'):
            if Path(path).exists():
                mounts += ['--ro-bind', '/dev/null', path]
    if runtime:
        mounts += ['--ro-bind', str(runtime / 'usr'), '/foot']
    return bounded(['bwrap', '--unshare-all', '--die-with-parent', '--new-session',
                    '--ro-bind', '/usr', '/usr', '--symlink', 'usr/bin', '/bin',
                    '--symlink', 'usr/sbin', '/sbin', '--symlink', 'usr/lib', '/lib',
                    '--symlink', 'usr/lib64', '/lib64',
                    '--ro-bind', str(ROOT), str(ROOT), '--bind', str(build), str(build),
                    '--tmpfs', '/tmp', '--tmpfs', '/run', '--tmpfs', '/etc', *mounts,
                    '--dev', '/dev', '--tmpfs', '/dev/shm', '--proc', '/proc',
                    '--clearenv', '--setenv', 'PATH', '/usr/bin:/bin:/usr/sbin',
                    '--setenv', 'LANG', 'C.UTF-8', '--setenv', 'HOME', '/tmp/local',
                    '--setenv', 'PLAN_B_REMOTE_TEST_BUILD', str(build),
                    '--setenv', 'PLAN_B_REMOTE_TEST_PARENT_PID_NS', os.readlink('/proc/self/ns/pid'),
                    '--', sys.executable, ROOT / ('tests/' + group + '.py')], os.environ.copy(), 600)


def capture(build=None):
    if build is None:
        build = selected_build()
    result = build_host(build, 'capture-build.log')
    if not result:
        result = bounded([build / 'host/capture-unit'], os.environ.copy(), 10)
    if not result:
        result = bounded([sys.executable, ROOT / 'tests/capture.py'],
                         dict(os.environ, PLAN_B_REMOTE_TEST_BUILD=str(build)), 120)
    return result


if __name__ == '__main__':
    sys.exit(main())
