#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
version=2.1.3
checksum=a9f83e0cf47d694ed2cea0ae995d5cf7411060d9d4b680610430d03d6b20ea27
archive="${FFRS_SWAPPY_AAR:-${root}/.local/downloads/games-frame-pacing-${version}.aar}"
destination="${root}/.local/third-party/androidx-frame-pacing-${version}"
if [[ ! -f "${archive}" ]]; then
    mkdir -p "$(dirname "${archive}")"
    download="$(mktemp "$(dirname "${archive}")/.swappy-download.XXXXXX")"
    curl -fsSL --retry 2 --max-time 120 \
        "https://dl.google.com/dl/android/maven2/androidx/games/games-frame-pacing/${version}/games-frame-pacing-${version}.aar" \
        -o "${download}"
    mv "${download}" "${archive}"
fi
python3 - "${archive}" "${destination}" "${checksum}" <<'PY'
import hashlib
import pathlib
import sys
import zipfile

archive, destination = map(pathlib.Path, sys.argv[1:3])
expected = sys.argv[3]
if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
    raise SystemExit(f'Unexpected Frame Pacing archive checksum: {archive}')
prefix = 'prefab/modules/swappy_static/'
with zipfile.ZipFile(archive) as package:
    for name in package.namelist():
        if not name.startswith(prefix) or name.endswith('/'):
            continue
        relative = name[len(prefix):]
        if not relative.startswith(('include/', 'libs/android.arm64-v8a/')):
            continue
        output = destination / relative
        data = package.read(name)
        if output.exists() and output.read_bytes() != data:
            raise SystemExit(f'Changed dependency file preserved: {output}')
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(data)
(destination / 'ORIGIN.txt').write_text(
    f'AndroidX Games Frame Pacing 2.1.3\nSHA256 {expected}\n'
    'Copyright 2018 The Android Open Source Project\nApache License 2.0\n'
    'https://dl.google.com/dl/android/maven2/androidx/games/games-frame-pacing/2.1.3/\n')
PY
if [[ ! -s "${destination}/LICENSE.txt" ]]; then
    curl -fsSL --retry 2 --max-time 30 https://raw.githubusercontent.com/android/games-samples/main/LICENSE \
        -o "${destination}/LICENSE.txt"
fi
printf '%s\n' "${destination}"
