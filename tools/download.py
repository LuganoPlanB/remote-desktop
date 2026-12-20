# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Download one pinned build input with aria2, then publish it atomically."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def fetch_archive(archive, url, digest, mirror=None):
    archive.parent.mkdir(parents=True, exist_ok=True)
    for attempt, endpoint in enumerate((url, mirror or url, url), start=1):
        with tempfile.TemporaryDirectory(dir=archive.parent) as directory:
            temporary = Path(directory) / archive.name
            command = [
                'aria2c', '--no-conf=true', '--no-netrc=true', '--follow-torrent=false',
                '--follow-metalink=false', '--auto-file-renaming=false', '--max-tries=1',
                '--connect-timeout=15', '--timeout=60', '--summary-interval=0',
                '--console-log-level=warn', '--file-allocation=none',
                '--checksum=sha-256=' + digest, '--dir=' + directory,
                '--out=' + archive.name, endpoint,
            ]
            try:
                subprocess.run(command, check=True, timeout=300)
            except FileNotFoundError as error:
                raise RuntimeError('install aria2 (aria2c) to download build inputs') from error
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                # Retry timeouts, slow transfers, network/DNS and HTTP errors.
                # Never retry a checksum failure, local file error or interrupt.
                code = getattr(error, 'returncode', 2)
                print(f'{endpoint}: aria2 attempt {attempt}/3 failed ({code})', file=sys.stderr)
                if attempt == 3 or code not in (2, 5, 6, 19, 22, 29):
                    raise
                time.sleep(2 ** (attempt - 1))
                continue
            with temporary.open('rb') as stream:
                if hashlib.file_digest(stream, 'sha256').hexdigest() != digest:
                    raise RuntimeError(f'source digest mismatch: {archive}')
            temporary.replace(archive)
            return


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url')
    parser.add_argument('sha256')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    fetch_archive(args.output, args.url, args.sha256)
