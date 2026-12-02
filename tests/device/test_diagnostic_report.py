"""Verify report collection boundaries and isolated APK sharing identity."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/android/app/java/org/snk/the1st/DiagnosticReport.java"


class DiagnosticReportContract(unittest.TestCase):
    def test_archive_contains_only_allowed_direct_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            logs = root / "logs"
            logs.mkdir()
            (logs / "engine.log").write_text("renderer summary")
            (logs / "unrelated.log").write_text("unrelated")
            save = root / "save.dat"
            save.write_text("private save bytes")
            (logs / "guest_boot.log").symlink_to(save)
            fixture = root / "MakeReport.java"
            fixture.write_text("""
package org.snk.the1st;
import java.io.File;
import java.io.FileOutputStream;
import java.util.Collections;
class MakeReport {
    public static void main(String[] args) throws Exception {
        DiagnosticReport.Result result = DiagnosticReport.write(new FileOutputStream(args[0]),
                "metadata", "exit history", new File(args[1]), null, Collections.emptyList());
        if (!result.ok()) throw new IllegalStateException(result.error);
    }
}
""")
            archive = root / "report.zip"
            subprocess.run(["javac", "-d", directory, str(SOURCE), str(fixture)], check=True)
            subprocess.run(["java", "-cp", directory, "org.snk.the1st.MakeReport",
                            str(archive), str(logs)], check=True)
            with zipfile.ZipFile(archive) as report:
                self.assertIsNone(report.testzip())
                self.assertEqual(set(report.namelist()), {
                    "metadata.txt", "exit-history.txt", "collection.txt", "logs/external/engine.log",
                })
                self.assertEqual(report.read("logs/external/engine.log"), b"renderer summary")
                self.assertIn(b"guest_boot.log skipped=indirect path", report.read("collection.txt"))

    def test_isolated_manifest_uses_a_private_package_specific_provider(self):
        script = ROOT / "scripts/android/build_isolated_apk.py"
        spec = importlib.util.spec_from_file_location("build_isolated_apk", script)
        build = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(build)
        android = build.ANDROID
        with tempfile.TemporaryDirectory() as directory:
            package = "org.snk.the1st.reporttest"
            manifest = build.stage_manifest(Path(directory), package, "test", "1", "测试")
            provider = ET.parse(manifest).find("./application/provider")
            self.assertIsNotNone(provider)
            self.assertEqual(provider.get(android + "authorities"), package + ".diagnostic-reports")
            self.assertEqual(provider.get(android + "exported"), "false")
            self.assertEqual(provider.get(android + "grantUriPermissions"), "true")
            self.assertEqual(provider.get(android + "process"), ":diagnostics")
