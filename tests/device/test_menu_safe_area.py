#!/usr/bin/env python3
"""Compile and run the production menu geometry on the host JVM."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class MenuSafeAreaTests(unittest.TestCase):
    def test_centered_game_and_safe_menu_across_viewports(self):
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

    def test_phone_hit_targets_have_clearance_at_multiple_window_sizes(self):
        source = ROOT / 'src/android/app/java/org/snk/the1st'
        contract = ROOT / 'tests/device/PhoneTouchLayoutContract.java'
        with tempfile.TemporaryDirectory() as directory:
            subprocess.run(['javac', '--release', '8', '-d', directory,
                            str(source / 'MenuSafeArea.java'), str(source / 'PhoneTouchLayout.java'),
                            str(contract)], check=True)
            subprocess.run(['java', '-ea', '-cp', directory,
                            'org.snk.the1st.PhoneTouchLayoutContract'], check=True)

    def test_production_touch_pad_calls_shared_contract(self):
        activity = (ROOT / 'src/android/app/java/org/snk/the1st/GameActivity.java').read_text()
        self.assertIn('MenuSafeArea.place(', activity)
        self.assertIn('MenuSafeArea.fitWidth(availableWidth, availableHeight)', activity)
        self.assertIn('Gravity.CENTER);', activity)
        self.assertNotIn('surfaceParams.rightMargin', activity)
        self.assertNotIn('updateMenuRail', activity)


if __name__ == '__main__':
    unittest.main()
