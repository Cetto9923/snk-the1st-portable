import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'scripts/distribution/verify_release_evidence.py'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class ReleaseEvidenceTests(unittest.TestCase):
    def test_actual_files_and_checksums_are_required(self):
        with tempfile.TemporaryDirectory() as directory:
            release = Path(directory)
            apk = release / 'snk-the1st-game-window-debug.apk'
            apk.write_bytes(b'apk')
            (release / (apk.name + '.sha256')).write_text(
                f'{digest(apk)}  {apk.name}\n', encoding='utf-8')
            (release / 'README-HONOR.md').write_text(digest(apk), encoding='utf-8')
            result = subprocess.run(
                [str(SCRIPT), str(release), '--allow-incomplete-data'],
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            report = json.loads(result.stdout)
            self.assertEqual(report['status'], 'pass')

            (release / (apk.name + '.sha256')).write_text(
                f'{"0" * 64}  {apk.name}\n', encoding='utf-8')
            result = subprocess.run(
                [str(SCRIPT), str(release), '--allow-incomplete-data'],
                capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('APK checksum mismatch', result.stdout)


if __name__ == '__main__':
    unittest.main()
