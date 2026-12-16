project('ssh-wayremote', 'c', version: '0.1.0', meson_version: '>=1.3',
  default_options: ['c_std=c11', 'warning_level=3', 'werror=true'])
python = import('python').find_installation('python3')
keymap = custom_target('embedded-keymap', input: 'host/us.xkb', output: 'us-keymap.h',
  command: [python, files('tools/embed-keymap.py'), '@INPUT@', '@OUTPUT@'])
executable('ssh-wayremote-host', 'host/main.c', keymap,
  c_args: ['-DWLR_USE_UNSTABLE', '-DXKB_VERSION="' + dependency('xkbcommon', static: true).version() + '"'],
  dependencies: [dependency('wlroots-0.20', version: '=0.20.3', static: true),
    dependency('zlib', static: true)], install: false)
