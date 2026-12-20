# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Embed the fixed bootstrap command; variable arguments never enter shell text."""
import json
from pathlib import Path
import sys

script = Path(sys.argv[1]).read_text()
command = 'sh -c ' + "'" + script.replace("'", "'\\''") + "'"
Path(sys.argv[2]).write_text('static const char ssh_bootstrap[] = ' + json.dumps(command) + ';\n')
