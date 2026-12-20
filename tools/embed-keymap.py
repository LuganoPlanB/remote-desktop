# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Embed the checked-in fully expanded XKB map; never consult system XKB data."""
from pathlib import Path
import sys

data = Path(sys.argv[1]).read_bytes() + b'\0'
Path(sys.argv[2]).write_text('static const char default_keymap[] = {\n' +
    '\n'.join(','.join(str(byte) for byte in data[offset:offset + 24]) + ','
              for offset in range(0, len(data), 24)) + '\n};\n')
