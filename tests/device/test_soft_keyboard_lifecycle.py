from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
ACTIVITY = ROOT / "src/android/app/java/org/snk/the1st/GameActivity.java"
NATIVE = ROOT / "src/android/native/game_window_jni.cpp"
BRIDGE = ROOT / "src/android/app/java/org/snk/the1st/GameWindowNative.java"


class SoftKeyboardLifecycleTests(unittest.TestCase):
    def test_java_cancel_and_activity_lifecycle_complete_the_native_request(self):
        activity = ACTIVITY.read_text(encoding="utf-8")
        for marker in (
            "setOnCancelListener",
            "setOnDismissListener",
            "cancelActiveSoftKeyboard();",
            "completeSwkbd(requestId, false, null)",
        ):
            self.assertIn(marker, activity)
        self.assertGreaterEqual(activity.count("cancelActiveSoftKeyboard();"), 2)

    def test_native_requests_are_generation_checked_and_reject_reentry(self):
        native = NATIVE.read_text(encoding="utf-8")
        bridge = BRIDGE.read_text(encoding="utf-8")
        self.assertIn("uint64_t g_swkbd_request_id", native)
        self.assertIn(
            '"(JLjava/lang/String;Ljava/lang/String;)V"', native)
        self.assertIn("if (g_swkbd_pending) {", native)
        self.assertIn("g_swkbd_request_id == request_id", native)
        self.assertIn(
            "completeSwkbd(long requestId, boolean accepted, String text)",
            bridge,
        )


if __name__ == "__main__":
    unittest.main()
