#!/usr/bin/env python3
"""Verify a release directory against its manifest and SHA-256 sidecar files."""
import argparse
import hashlib
import json
import re
from pathlib import Path
import sys


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def parse_sidecar(path):
    fields = path.read_text(encoding="utf-8").split()
    if len(fields) != 2 or not re.fullmatch(r"[0-9a-fA-F]{64}", fields[0]):
        raise ValueError(f"invalid checksum sidecar: {path}")
    return fields[0].lower(), fields[1].removeprefix("*").removeprefix("./")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path)
    parser.add_argument("--allow-incomplete-data", action="store_true")
    parser.add_argument("--apk-name", default="snk-the1st-game-window-debug.apk")
    args = parser.parse_args()
    if Path(args.apk_name).name != args.apk_name or not args.apk_name.endswith(".apk"):
        parser.error("--apk-name must be an APK filename")
    root = args.release.resolve()
    failures = []

    apk = root / args.apk_name
    apk_sidecar = root / (apk.name + ".sha256")
    if not apk.is_file():
        failures.append("missing APK")
    elif not apk_sidecar.is_file():
        failures.append("missing APK checksum sidecar")
    else:
        expected, name = parse_sidecar(apk_sidecar)
        if name != apk.name:
            failures.append(f"APK sidecar names {name}, expected {apk.name}")
        actual = sha256(apk)
        if actual != expected:
            failures.append(f"APK checksum mismatch: {actual}")

    manifest_path = root / "data-manifest.json"
    manifest = {}
    if manifest_path.is_file():
        try:
            document = json.loads(manifest_path.read_text(encoding="utf-8"))
            if not isinstance(document, dict):
                raise ValueError("expected an object")
            manifest = document
        except (OSError, ValueError) as error:
            failures.append(f"invalid data manifest: {error}")
    data_zip = root / "SNK-data.zip"
    data_sidecar = root / "SNK-data.zip.sha256"
    if data_zip.is_file():
        if not data_sidecar.is_file():
            failures.append("missing data ZIP checksum sidecar")
        else:
            expected, name = parse_sidecar(data_sidecar)
            if name != data_zip.name:
                failures.append(f"data sidecar names {name}, expected {data_zip.name}")
            actual = sha256(data_zip)
            if actual != expected:
                failures.append(f"data ZIP checksum mismatch: {actual}")
            if manifest.get("zip_sha256") and manifest["zip_sha256"] != actual:
                failures.append("data ZIP checksum differs from manifest")
            if manifest.get("zip_bytes") not in (None, data_zip.stat().st_size):
                failures.append("data ZIP size differs from manifest")
    elif not args.allow_incomplete_data:
        failures.append("missing SNK-data.zip")

    readme = root / "README-HONOR.md"
    if readme.is_file() and apk.is_file():
        text = readme.read_text(encoding="utf-8").lower()
        actual = sha256(apk)
        if actual not in text:
            failures.append("README-HONOR.md does not contain the actual APK checksum")

    report = {
        "release": str(root),
        "apk": str(apk),
        "apk_sha256": sha256(apk) if apk.is_file() else None,
        "data_zip_present": data_zip.is_file(),
        "allow_incomplete_data": args.allow_incomplete_data,
        "failures": failures,
        "status": "pass" if not failures else "fail",
    }
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
