# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build provenance and dependency isolation checks against a fresh build."""
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ['PLAN_B_REMOTE_TEST_BUILD'])
spec = importlib.util.spec_from_file_location('builder', ROOT / 'tools/native-build.py')
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
check_spec = importlib.util.spec_from_file_location('checker', ROOT / 'tools/check.py')
checker = importlib.util.module_from_spec(check_spec)
check_spec.loader.exec_module(checker)


def staged_file(command):
    options = dict(arg.split('=', 1) for arg in command if arg.startswith('--') and '=' in arg)
    return Path(options['--dir']) / options['--out']


def isolated_env(prefix):
    return dict(os.environ, PKG_CONFIG_PATH='', PKG_CONFIG_SYSROOT_DIR='',
                PKG_CONFIG_ALLOW_SYSTEM_LIBS='1',
                PKG_CONFIG_LIBDIR=str(prefix / 'lib/pkgconfig') + ':' +
                str(prefix / 'share/pkgconfig'))


def audit(prefix):
    if list(prefix.rglob('*.so*')):
        raise ValueError('shared object in target prefix')
    env = isolated_env(prefix)
    packages = ['wayland-server', 'wayland-client', 'libffi', 'libdrm',
                'xkbcommon', 'pixman-1', 'zlib', 'wlroots-0.20', 'xcb', 'xau',
                'xcb-composite', 'xcb-res', 'xcb-xfixes', 'xcb-ewmh', 'xcb-icccm']
    for package in packages:
        flags = subprocess.check_output(['pkg-config', '--static', '--libs', package],
                                        env=env, text=True)
        for flag in shlex.split(flags):
            if flag.startswith('-L') and not Path(flag[2:]).is_relative_to(prefix):
                raise ValueError('foreign library directory: ' + flag)
        location = subprocess.check_output(['pkg-config', '--variable=prefix', package],
                                           env=env, text=True).strip()
        if Path(location) != prefix:
            raise ValueError('foreign package: ' + package)


class Dependencies(unittest.TestCase):
    def test_host_regeneration_preserves_receipt(self):
        # A real application Meson regeneration must remain reusable by the
        # guarded builder. Never refresh a receipt around an unvalidated build.
        out = BUILD / 'host'
        receipt = json.loads((out / 'build-recipe.json').read_text())
        files = ['build.ninja', 'meson-private/coredata.dat']
        self.assertTrue(builder.reuse_configuration(receipt['command'], out, files))
        # A generated Ninja regeneration dependency: only its mtime changes,
        # so the pre-build content-based receipt must still validate.
        os.utime(out / 'meson-private/coredata.dat', None)
        result = checker.build_host(BUILD, 'host-regeneration.log')
        self.assertEqual(result, 0, 'see ' + str(BUILD / 'host-regeneration.log'))
        self.assertIn('Regenerating build files', (BUILD / 'host-regeneration.log').read_text())
        self.assertTrue(builder.reuse_configuration(receipt['command'], out, files))

    def test_unmarked_build_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            path = Path(directory)
            (path / 'pixman').mkdir()
            (path / 'pixman/build.ninja').write_text('legacy source: pixman-0.44.2')
            before = builder.tree_digest(path)
            with self.assertRaisesRegex(RuntimeError, 'unmarked build outputs'):
                builder.admit_build(path, {'recipe': 'current'})
            self.assertEqual(builder.tree_digest(path), before)
            self.assertFalse((path / 'build-inputs.json').exists())

    def test_legacy_identity_rejected(self):
        # Reproduces the incorrectly stamped old tree: top hashes match but no
        # schema/ownership proof or configuration receipts exist.
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            path = Path(directory)
            inputs = {'sources.json': 'same', 'musl.ini.in': 'same', 'toolchain.json': 'same'}
            (path / 'build-inputs.json').write_text(json.dumps(inputs))
            (path / 'Makefile').write_text('old configured output')
            before = builder.tree_digest(path)
            with self.assertRaisesRegex(RuntimeError, 'unverified or changed build identity'):
                builder.admit_build(path, inputs)
            self.assertEqual(builder.tree_digest(path), before)

    def test_recipe_change_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            path = Path(directory)
            builder.admit_build(path, {'native-build.py': 'old recipe'})
            before = builder.tree_digest(path)
            with self.assertRaisesRegex(RuntimeError, 'changed build identity'):
                builder.admit_build(path, {'native-build.py': 'new recipe'})
            self.assertEqual(builder.tree_digest(path), before)

    def test_unreceipted_config_rejected(self):
        for filename in ['Makefile', 'build.ninja']:
            with self.subTest(configuration=filename), tempfile.TemporaryDirectory(dir=BUILD) as directory:
                path = Path(directory)
                (path / filename).write_text('preexisting configuration')
                before = builder.tree_digest(path)
                with self.assertRaisesRegex(RuntimeError, 'unreceipted configuration'):
                    builder.reuse_configuration(['configure', 'new-source'], path, [filename])
                self.assertEqual(builder.tree_digest(path), before)

    def test_changed_config_rejected(self):
        for filename in ['Makefile', 'build.ninja']:
            with self.subTest(configuration=filename), tempfile.TemporaryDirectory(dir=BUILD) as directory:
                path = Path(directory)
                command = ['configure', 'source-0.46.4']
                (path / filename).write_text('verified source-0.46.4')
                builder.record_configuration(command, path, [filename])
                (path / filename).write_text('changed source-0.44.2')
                with self.assertRaisesRegex(RuntimeError, 'changed configuration'):
                    builder.reuse_configuration(command, path, [filename])
                (path / filename).write_text('verified source-0.46.4')
                with self.assertRaisesRegex(RuntimeError, 'changed configuration'):
                    builder.reuse_configuration(['configure', 'different-options'], path, [filename])

    def test_valid_config_repeat(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            path = Path(directory)
            command = ['configure', 'pinned-source']
            self.assertFalse(builder.reuse_configuration(command, path, ['Makefile']))
            (path / 'Makefile').write_text('verified configuration')
            builder.record_configuration(command, path, ['Makefile'])
            before = builder.tree_digest(path)
            self.assertTrue(builder.reuse_configuration(command, path, ['Makefile']))
            self.assertEqual(builder.tree_digest(path), before)

    def test_partial_extraction_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            target = Path(directory) / 'partial'
            target.mkdir()
            with self.assertRaisesRegex(RuntimeError, 'incomplete source extraction'):
                builder.extract_source(None, target, 'fixture')

    def test_changed_extraction_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            archive = Path(directory) / 'test.tar'
            with tarfile.open(archive, 'w') as stream:
                info = tarfile.TarInfo('root/file')
                info.size = 4
                stream.addfile(info, io.BytesIO(b'good'))
            target = Path(directory) / 'source'
            builder.extract_source(archive, target, 'fixture')
            builder.extract_source(archive, target, 'fixture')
            (target / 'file').write_bytes(b'changed')
            with self.assertRaisesRegex(RuntimeError, 'changed source extraction'):
                builder.extract_source(archive, target, 'fixture')

    def test_target_isolation(self):
        audit(BUILD / 'target')

    def download_fixture(self, directory, body):
        root = Path(directory)
        (root / 'tools').mkdir()
        row = dict(name='demo', version='1', file='demo.tar', url='https://example.invalid/demo.tar',
                   mirror='https://mirror.invalid/demo.tar',
                   sha256=hashlib.sha256(body).hexdigest())
        (root / 'tools/sources.json').write_text(json.dumps([row]))
        return root

    def test_download_retries_timeout(self):
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode='w') as archive:
            archive.addfile(tarfile.TarInfo('demo/file'))
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            root = self.download_fixture(directory, data.getvalue())
            def download(command, *, check, timeout):
                self.assertEqual(command[0], 'aria2c')
                self.assertTrue(check)
                self.assertGreater(timeout, 0)
                self.assertIn('--no-conf=true', command)
                self.assertIn('--checksum=sha-256=' + hashlib.sha256(data.getvalue()).hexdigest(), command)
                if command[-1].startswith('https://example.invalid/'):
                    raise subprocess.CalledProcessError(2, command)
                staged_file(command).write_bytes(data.getvalue())

            with mock.patch.object(builder, 'ROOT', root), mock.patch('time.sleep'), \
                    mock.patch('subprocess.run', side_effect=download) as fetch:
                paths = builder.sources(root / 'cache', root / 'src', False)
                self.assertEqual([call.args[0][-1] for call in fetch.call_args_list],
                                 ['https://example.invalid/demo.tar', 'https://mirror.invalid/demo.tar'])
                self.assertTrue((paths['demo'] / 'file').is_file())
                builder.sources(root / 'cache', root / 'src', True)
                self.assertEqual(fetch.call_count, 2)

    def test_download_failures_do_not_poison_cache(self):
        # aria2 can report a bad checksum as a generic (1) or specific (32)
        # failure. Even a transfer reporting success must pass our own hash.
        for code, attempts in [(2, 3), (29, 3), (3, 1), (1, 1), (32, 1), (0, 1)]:
            with self.subTest(code=code), tempfile.TemporaryDirectory(dir=BUILD) as directory:
                root = self.download_fixture(directory, b'expected')
                def download(command, **kwargs):
                    staged_file(command).write_bytes(b'corrupt')
                    if code:
                        raise subprocess.CalledProcessError(code, command)

                with mock.patch.object(builder, 'ROOT', root), mock.patch('time.sleep'), \
                        mock.patch('subprocess.run', side_effect=download) as fetch:
                    with self.assertRaises(subprocess.CalledProcessError if code else RuntimeError):
                        builder.sources(root / 'cache', root / 'src', False)
                    self.assertEqual(fetch.call_count, attempts)
                    self.assertEqual(list((root / 'cache').iterdir()), [])

    def test_bad_digest_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            cache = Path(directory) / 'cache'
            cache.mkdir()
            row = json.loads((ROOT / 'tools/sources.json').read_text())[0]
            (cache / row['file']).write_bytes(b'corrupt archive')
            with self.assertRaisesRegex(RuntimeError, 'digest mismatch'):
                builder.sources(cache, Path(directory) / 'src', True)

    def test_xwayland_missing_and_corrupt_cache(self):
        pin = json.loads((ROOT / 'tools/xwayland.json').read_text())
        with tempfile.TemporaryDirectory() as name:
            cache = Path(name)
            with self.assertRaisesRegex(RuntimeError, 'offline Xwayland missing'):
                builder.xwayland_payload('arm_hf', cache, True, cache)
            (cache / pin['targets']['arm_hf']['file']).write_bytes(b'wrong')
            with self.assertRaisesRegex(RuntimeError, 'Xwayland digest mismatch'):
                builder.xwayland_payload('arm_hf', cache, True, cache)
            self.assertFalse((cache / 'target').exists())

    def test_offline_missing_source_rejected(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            with self.assertRaisesRegex(RuntimeError, 'offline source missing'):
                builder.sources(Path(directory), Path(directory) / 'src', True)

    def test_native_fallback_rejected(self):
        # A target-only search cannot find installed native wayland-server.
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            result = subprocess.run(['pkg-config', '--exists', 'wayland-server'],
                                    env=isolated_env(Path(directory)), check=False)
            self.assertNotEqual(result.returncode, 0)

    def test_foreign_library_rejected(self):
        prefix = BUILD / 'target'
        pc = prefix / 'lib/pkgconfig/xkbcommon.pc'
        original = pc.read_bytes()
        try:
            pc.write_bytes(original + b'\nLibs: -L/usr/lib/x86_64-linux-gnu -lxkbcommon\n')
            with self.assertRaisesRegex(ValueError, 'foreign library'):
                audit(prefix)
        finally:
            pc.write_bytes(original)

    def test_features(self):
        rows = json.loads((BUILD / 'wlroots/meson-info/intro-buildoptions.json').read_text())
        options = {row['name']: row['value'] for row in rows}
        for name in ['backends', 'renderers', 'allocators']:
            self.assertEqual(options[name], [])
        for name in ['session', 'color-management', 'xcb-errors', 'libliftoff']:
            self.assertEqual(options[name], 'disabled')
        self.assertEqual(options['xwayland'], 'enabled')
        config = (BUILD / 'wlroots/include/wlr/config.h').read_text()
        self.assertIn('#define WLR_HAS_XWAYLAND 1', config)
        self.assertNotIn('#define WLR_HAS_DRM_BACKEND 1', config)
        self.assertFalse(options['examples'])
        archive = subprocess.check_output(['nm', str(BUILD / 'target/lib/libwlroots-0.20.a')],
                                          text=True, stderr=subprocess.DEVNULL)
        for symbol in ['wlr_headless_backend_create', 'wlr_pixman_renderer_create',
                       'wlr_shm_allocator_create']:
            self.assertIn(' T ' + symbol, archive)

    def test_native_scanner_and_musl_compiles(self):
        inputs = json.loads((BUILD / 'build-inputs.json').read_text())['inputs']
        self.assertEqual(inputs['target'], 'x86_64')
        root = Path(os.environ.get('DYNE_MUSL_ROOT', '/opt/dyne/gcc-musl'))
        self.assertEqual(Path(inputs['compiler']), root.resolve() / 'bin/x86_64-linux-musl-gcc')
        for name in ['wayland-target', 'drm', 'xkb', 'pixman', 'wlroots', 'host']:
            rows = json.loads((BUILD / name / 'compile_commands.json').read_text())
            self.assertGreater(len(rows), 0)
            for row in rows:
                self.assertIn(inputs['compiler'], row['command'])
                if shutil.which('ccache'):
                    self.assertIn('ccache', row['command'])
        ninja = (BUILD / 'wlroots/build.ninja').read_text()
        self.assertIn(str(BUILD / 'native/bin/wayland-scanner'), ninja)
        self.assertNotIn('/usr/bin/wayland-scanner', ninja)


if __name__ == '__main__':
    unittest.main(verbosity=2)
