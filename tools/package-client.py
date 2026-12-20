#!/usr/bin/env python3
# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Publish matching source, dependency inputs and notices beside the client."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
client, build = map(Path, sys.argv[1:])
inventory = json.loads(subprocess.check_output([client.resolve(), '--payload-info']))
host = (build / 'host/plan-b-remote-host').read_bytes()
if inventory['sha256'] != hashlib.sha256(host).hexdigest() or inventory['size'] != len(host):
    raise ValueError('client payload differs from selected tested host; rebuild client')
terminal = build / 'foot.tar.gz'
if inventory['foot_sha256'] != hashlib.sha256(terminal.read_bytes()).hexdigest():
    raise ValueError('client terminal differs from selected build')
delivery = client.parent / 'delivery'
delivery.mkdir(exist_ok=True)
shutil.copyfile(terminal, delivery / terminal.name)
paths = (ROOT / 'packaging/source-files.txt').read_text().splitlines()
# Acceptance tooling is part of the corresponding source, including archive builds.
paths += (ROOT / 'tools/release-sources.txt').read_text().splitlines()
(delivery / 'notices').mkdir(exist_ok=True)
for relative in paths:
    if relative.startswith('notices/'):
        shutil.copyfile(ROOT / relative, delivery / relative)
for name in ['sources.json', 'xwayland.json', 'foot-sources.json', 'toolchain.json', 'musl.ini.in']:
    shutil.copyfile(ROOT / 'tools' / name, delivery / name)
shutil.copyfile(build / 'build-inputs.json', delivery / 'build-inputs.json')
inventory['client_sha256'] = hashlib.sha256(client.read_bytes()).hexdigest()
inventory['head'] = None
if (ROOT / '.git').exists() and shutil.which('git'):
    result = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=ROOT, capture_output=True, text=True)
    if result.returncode == 0:
        inventory['head'] = result.stdout.strip()
# Explicit release inputs work in a source archive without Git and never sweep
# unrelated files into the published source archive.
source_hashes = {}
with tarfile.open(delivery / 'corresponding-source.tar.gz', 'w:gz') as archive:
    for relative in paths:
        path = ROOT / relative
        if Path(relative).is_absolute() or '..' in Path(relative).parts or path.is_symlink() or not path.is_file():
            raise ValueError('invalid or missing release source: ' + relative)
        archive.add(path, arcname='plan-b-remote/' + relative, recursive=False)
        source_hashes[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
inventory['source_files'] = source_hashes
inventory['source_archive_sha256'] = hashlib.sha256((delivery / 'corresponding-source.tar.gz').read_bytes()).hexdigest()
(delivery / 'manifest.json').write_text(json.dumps(inventory, indent=2, sort_keys=True) + '\n')
