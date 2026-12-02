#!/usr/bin/env python3
"""Build the isolated measurement APK from the canonical app sources, reproducibly.

The isolated variant exists so a benchmark install can be told apart from the
delivery install: its application id, version name and label differ, nothing
else does. Its manifest and resources are derived here from
src/android/app/gamewindow on every build instead of being kept as a second
copy that drifts, so the same commit always yields the same inputs.

Every run writes a build-identity record next to the APK: commit, dirty state,
input hashes, package, versions, signer certificate, APK hash and size. The
record is what a later device read-back is compared against.

This script never installs anything and never touches a device.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
ANDROID = '{http://schemas.android.com/apk/res/android}'
CANONICAL_APP = ROOT / 'src/android/app/gamewindow'
DEFAULT_PACKAGE = 'org.snk.the1st.isolated'
DEFAULT_LABEL = 'SNK 隔离测试版'
DEFAULT_VERSION_NAME = '0.2-isolated'
DEFAULT_VERSION_CODE = '11'


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def read_signer_certificate(apk):
    """Return the signing certificate digest, or None when apksigner is absent."""
    sdk = Path(os.environ.get('ANDROID_SDK_ROOT') or os.environ.get('ANDROID_HOME')
               or Path.home() / 'Library/Android/sdk')
    candidates = sorted((sdk / 'build-tools').glob('*/apksigner'), reverse=True)
    if not candidates:
        return None
    result = subprocess.run([str(candidates[0]), 'verify', '--print-certs', str(apk)],
                            capture_output=True, text=True)
    if result.returncode:
        return None
    for line in result.stdout.splitlines():
        if 'certificate SHA-256 digest' in line:
            return line.split(':', 1)[1].strip()
    return None


def git(*arguments):
    return subprocess.run(['git', '-C', str(ROOT), *arguments],
                          capture_output=True, text=True, check=True).stdout.strip()


def stage_manifest(stage, package, version_name, version_code, label, shared_game_data=False):
    """Derive the isolated manifest from the canonical one.

    Only identity changes: application id, versions, and a literal label on the
    application and its activities so the launcher shows the variant without
    touching the shared string resources. Isolated builds can opt in to the
    canonical storage permission to read an existing shared game directory
    while keeping saves and render caches under their own application ID.
    """
    tree = ET.parse(CANONICAL_APP / 'AndroidManifest.xml')
    root = tree.getroot()
    root.set('package', package)
    root.set(ANDROID + 'versionCode', version_code)
    root.set(ANDROID + 'versionName', version_name)
    if not shared_game_data:
        for permission in list(root.findall('uses-permission')):
            if permission.get(ANDROID + 'name') == 'android.permission.MANAGE_EXTERNAL_STORAGE':
                root.remove(permission)
    for application in root.findall('application'):
        application.set(ANDROID + 'label', label)
        for activity in application.findall('activity'):
            activity.set(ANDROID + 'label', label)
        for provider in application.findall('provider'):
            if provider.get(ANDROID + 'name') == 'org.snk.the1st.ReportFileProvider':
                provider.set(ANDROID + 'authorities', package + '.diagnostic-reports')
    ET.register_namespace('android', ANDROID[1:-1])
    out = stage / 'AndroidManifest.xml'
    tree.write(out, encoding='utf-8', xml_declaration=True)
    return out


def stage_resources(stage, package):
    """Copy the canonical resources and retarget the package-bound values.

    The launcher shortcut names its target package literally; it must follow
    the isolated application id or the shortcut opens the delivery app.
    """
    res = stage / 'res'
    shutil.copytree(CANONICAL_APP / 'res', res)
    shortcut = res / 'xml/report_shortcuts.xml'
    text = shortcut.read_text(encoding='utf-8')
    text = re.sub(r'android:targetPackage="[^"]*"',
                  f'android:targetPackage="{package}"', text)
    shortcut.write_text(text, encoding='utf-8')
    return res


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package', default=DEFAULT_PACKAGE)
    parser.add_argument('--label', default=DEFAULT_LABEL)
    parser.add_argument('--version-name', default=DEFAULT_VERSION_NAME)
    parser.add_argument('--version-code', default=DEFAULT_VERSION_CODE)
    parser.add_argument('--apk-name', default=None)
    parser.add_argument('--out', type=Path, default=ROOT / '.local/android-apk')
    parser.add_argument('--stage', type=Path, default=ROOT / '.local/build/isolated-variant')
    parser.add_argument('--shared-game-data', action='store_true',
                        help='Keep the permission for reading a shared game directory during isolated QA')
    args = parser.parse_args()

    apk_name = args.apk_name or f'snk-the1st-isolated-{args.version_name}-arm64.apk'
    stage = args.stage.resolve()
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)

    manifest = stage_manifest(stage, args.package, args.version_name, args.version_code, args.label,
                              args.shared_game_data)
    res = stage_resources(stage, args.package)

    env = os.environ.copy()
    env.update(
        FFRS_APP_MANIFEST=str(manifest),
        FFRS_APP_RES=str(res),
        FFRS_APK_DIR=str(args.out.resolve()),
        FFRS_APK_NAME=apk_name,
        FFRS_ANDROID_LOG_DIR=str(ROOT / '.local/logs/android-isolated'),
    )
    print(f'package={args.package} versionName={args.version_name} versionCode={args.version_code}')
    print(f'manifest={manifest}')
    print(f'resources={res}')
    build = subprocess.run(['bash', str(ROOT / 'scripts/android/build_game_window_apk.sh')],
                           cwd=ROOT, env=env)
    if build.returncode:
        print(f'BUILD_FAILED exit={build.returncode}', file=sys.stderr)
        return build.returncode

    apk = args.out.resolve() / apk_name
    cert = read_signer_certificate(apk)
    record = {
        'schema': 'snk.build-identity.v1',
        'built_at': subprocess.run(['date', '-u', '+%Y-%m-%dT%H:%M:%SZ'],
                                   capture_output=True, text=True).stdout.strip(),
        'worktree': str(ROOT),
        'branch': git('rev-parse', '--abbrev-ref', 'HEAD'),
        'head': git('rev-parse', 'HEAD'),
        'dirty': git('status', '--porcelain'),
        'variant': 'isolated',
        'package': args.package,
        'versionName': args.version_name,
        'versionCode': args.version_code,
        'label': args.label,
        'apk': str(apk),
        'apk_bytes': apk.stat().st_size,
        'apk_sha256': sha256_file(apk),
        'signer_certificate_sha256': cert,
        'inputs': {
            'manifest_sha256': sha256_file(manifest),
            'resources': {str(p.relative_to(res)): sha256_file(p)
                          for p in sorted(res.rglob('*')) if p.is_file()},
            'signing_keystore': sha256_file(ROOT / '.local/signing/gamewindow-debug.p12')
            if (ROOT / '.local/signing/gamewindow-debug.p12').is_file() else None,
        },
        'build_logs': str(ROOT / '.local/logs/android-isolated'),
        'device_execution': 'NOT_RUN',
        'note': 'Record identifies inputs and output only; it does not claim the APK was installed.',
    }
    identity = apk.with_suffix('.identity.json')
    identity.write_text(json.dumps(record, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    print(f'apk={apk}')
    print(f'sha256={record["apk_sha256"]}')
    print(f'identity={identity}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
