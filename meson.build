# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
project('plan-b-remote', 'c', version: files('VERSION'), meson_version: '>=1.3',
  default_options: ['c_std=c11', 'warning_level=3', 'werror=true'])
python = import('python').find_installation('python3')
keymap = custom_target('embedded-keymap', input: 'host/us.xkb', output: 'us-keymap.h',
  command: [python, files('tools/embed-keymap.py'), '@INPUT@', '@OUTPUT@'])
executable('plan-b-remote-host', 'host/main.c', 'host/embedded-xwayland.c', 'host/desktop.c', 'host/menu.c', 'host/capture.c', 'host/apps.c', 'host/owner.c', 'host/session.c', 'host/relay.c', 'common/wire.c', keymap,
  c_args: ['-DWLR_USE_UNSTABLE', '-DWR_VERSION="' + meson.project_version() + '"',
           '-DXKB_VERSION="' + dependency('xkbcommon', static: true).version() + '"'],
  dependencies: [dependency('wlroots-0.20', version: '=0.20.3', static: true),
    dependency('zlib', static: true), dependency('threads')], install: false)
scanner = find_program(join_paths(get_option('prefix'), '..', 'native', 'bin', 'wayland-scanner'), native: true)
protocols = dependency('wayland-protocols', version: '>=1.47')
xdg_xml = join_paths(protocols.get_variable(pkgconfig: 'pkgdatadir'), 'stable', 'xdg-shell', 'xdg-shell.xml')
xdg_header = custom_target('xdg-shell-client-header', input: xdg_xml,
  output: 'xdg-shell-client-protocol.h', command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
xdg_code = custom_target('xdg-shell-code', input: xdg_xml,
  output: 'xdg-shell-protocol.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
executable('scene-client', 'tests/scene-client.c', xdg_header, xdg_code,
  dependencies: dependency('wayland-client', static: true), install: false)
executable('windows-client', 'tests/windows-client.c', xdg_header, xdg_code,
  dependencies: [dependency('wayland-client', static: true), dependency('xkbcommon', static: true)], install: false)
executable('process-client', 'tests/process-client.c', install: false)
executable('capture-unit', 'tests/capture-unit.c', 'host/capture.c',
  c_args: ['-DWLR_USE_UNSTABLE'],
  dependencies: dependency('wlroots-0.20', version: '=0.20.3', static: true), install: false)
vt_sources = files('client/vendor/ssh-desktop/vt/vt.c', 'client/vendor/ssh-desktop/sixel/sixel.c',
  'client/vendor/ssh-desktop/sixel/palette.c')
decoder = static_library('decoder', 'client/decoder.c', 'common/wire.c', vt_sources,
  include_directories: include_directories('client/vendor/ssh-desktop'),
  dependencies: dependency('zlib', static: true))
executable('wire-decoder', 'tests/wire-decoder.c', link_with: decoder,
  include_directories: include_directories('client/vendor/ssh-desktop'),
  dependencies: dependency('zlib', static: true), install: false)
executable('wire-tool', 'tests/wire-tool.c', 'common/wire.c',
  dependencies: dependency('zlib', static: true), install: false)
