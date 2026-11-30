#!/usr/bin/env python3
"""Install an APK and prove the installed bytes are the bytes that were built.

`adb install` reporting Success is not evidence: it can land on a different
application id, and a version-name match says nothing about content. This tool
requires an identity record from build_isolated_apk.py (or an explicit
--expect-sha256), installs, then reads the installed base.apk back off the
device and compares its hash with the local file.

Exit codes: 0 = installed bytes match; 3 = device read-back differs; 4 = the
package is not present after install; 5 = the device cannot hash the file
(older shell), in which case the pull-based fallback is used.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


def run(command, **kwargs):
    return subprocess.run(command, capture_output=True, text=True, **kwargs)


def sha256_local(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apk', type=Path, required=True)
    parser.add_argument('--identity', type=Path,
                        help='identity record written by build_isolated_apk.py')
    parser.add_argument('--expect-sha256', help='expected APK hash when no identity record is given')
    parser.add_argument('--serial', required=True)
    parser.add_argument('--adb', default='adb')
    args = parser.parse_args()

    apk = args.apk.resolve()
    if not apk.is_file():
        sys.exit(f'BLOCKED_INPUT: {apk} does not exist')
    local_sha = sha256_local(apk)

    package = None
    if args.identity:
        record = json.loads(args.identity.read_text(encoding='utf-8'))
        package = record['package']
        if record['apk_sha256'] != local_sha:
            sys.exit(f'BLOCKED_INPUT: {apk.name} is not the file the identity record describes '
                     f'(record {record["apk_sha256"]}, file {local_sha})')
    if args.expect_sha256 and args.expect_sha256 != local_sha:
        sys.exit(f'BLOCKED_INPUT: expected {args.expect_sha256}, file is {local_sha}')

    base = [args.adb, '-s', args.serial]
    state = run(base + ['get-state'])
    if state.returncode or state.stdout.strip() != 'device':
        sys.exit(f'BLOCKED_DEVICE: {args.serial} is not ready: {state.stdout}{state.stderr}')

    if package is None:
        sys.exit('BLOCKED_INPUT: pass --identity so the package id comes from the '
                 'build record instead of being guessed')

    install = run(base + ['install', '--no-incremental', '-r', str(apk)])
    print(install.stdout.strip())
    print(install.stderr.strip())
    if install.returncode:
        sys.exit(f'INSTALL_FAILED exit={install.returncode}')

    path_out = run(base + ['shell', f'pm path {package}'])
    if path_out.returncode or not path_out.stdout.strip():
        sys.exit(f'BLOCKED_INPUT: {package} is not installed after install returned success')
    installed = path_out.stdout.strip().splitlines()[0].split(':', 1)[1].strip()
    print(f'installed_base={installed}')

    device_sha = run(base + ['shell', f'sha256sum {installed}'])
    if device_sha.returncode == 0 and device_sha.stdout.strip():
        readback = device_sha.stdout.split()[0]
        source = 'sha256sum'
    else:
        pulled = Path('/tmp') / f'snk-readback-{local_sha[:12]}.apk'
        pull = run(base + ['pull', installed, str(pulled)])
        if pull.returncode:
            sys.exit(f'READBACK_FAILED: cannot hash or pull {installed}')
        readback = sha256_local(pulled)
        source = f'pull:{pulled}'
        pulled.unlink(missing_ok=True)

    updated = run(base + ['shell', f'dumpsys package {package} | grep -E "lastUpdateTime|versionName"'])
    print(updated.stdout.strip())

    report = {
        'package': package,
        'serial': args.serial,
        'local_apk': str(apk),
        'local_sha256': local_sha,
        'installed_base': installed,
        'installed_sha256': readback,
        'readback_method': source,
        'match': readback == local_sha,
    }
    print(json.dumps(report, indent=2, ensure_ascii=False))
    if not report['match']:
        sys.exit(3)
    print('SAME_BYTES: installed base.apk equals the built APK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
