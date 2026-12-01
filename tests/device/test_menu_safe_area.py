#!/usr/bin/env python3
"""Compile and run the production menu geometry on the host JVM."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class MenuSafeAreaTests(unittest.TestCase):
    def test_target_and_visible_button_stay_outside_169_content(self):
        source = ROOT / 'src/android/app/java/org/snk/the1st/MenuSafeArea.java'
        contract = ROOT / 'tests/device/MenuSafeAreaContract.java'
        with tempfile.TemporaryDirectory() as directory:
            compile_result = subprocess.run(
                ['javac', '--release', '8', '-d', directory, str(source), str(contract)],
                text=True, capture_output=True)
            self.assertEqual(compile_result.returncode, 0, compile_result.stderr)
            run_result = subprocess.run(
                ['java', '-ea', '-cp', directory, 'org.snk.the1st.MenuSafeAreaContract'],
                text=True, capture_output=True)
            self.assertEqual(run_result.returncode, 0, run_result.stderr)
            self.assertIn('MENU_SAFE_AREA_CONTRACT_OK', run_result.stdout)

    def test_production_touch_pad_calls_shared_contract(self):
        activity = (ROOT / 'src/android/app/java/org/snk/the1st/GameActivity.java').read_text()
        self.assertIn('MenuSafeArea.place(', activity)
        self.assertIn('MenuSafeArea.requireClear(', activity)
        self.assertIn('placement.content, placement.safeArea', activity)
        self.assertIn('surfaceParams.rightMargin = menuRailPx;', activity)
        self.assertIn('Gravity.START | Gravity.CENTER_VERTICAL', activity)
        self.assertIn('int desiredRail = 0;', activity)
        self.assertIn('desiredRail = fallbackRail;', activity)


if __name__ == '__main__':
    unittest.main()
