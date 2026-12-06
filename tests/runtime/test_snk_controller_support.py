import pathlib
import re
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class ControllerSupportContractTests(unittest.TestCase):
    def test_result_is_filled_with_one_connected_player(self):
        source = (ROOT / "src/runtime/hle/snk_hle.c").read_text()
        start = source.index("static uint64_t snk_show_controller_support(")
        end = source.index("/* nn::fs::DeleteFile", start)
        implementation = source[start:end]

        self.assertIn("void *result_info", implementation)
        self.assertIn("const void *argument", implementation)
        self.assertIn("memset(bytes, 0, 16)", implementation)
        self.assertIn("memcpy(bytes, &players, sizeof(players))", implementation)
        self.assertIn(
            "memcpy(bytes + 4, &selected_id, sizeof(selected_id))",
            implementation,
        )
        self.assertIn("uint32_t selected_id = 0x20", implementation)
        self.assertIn("if (minimum > players) players = 0", implementation)
        self.assertIn("static bool logged", implementation)
        self.assertIn(
            "__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED)",
            implementation,
        )
        self.assertIn("repeated calls are quiet", implementation)

        symbol = (
            "_ZN2nn3hid21ShowControllerSupportEPNS0_27"
            "ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"
        )
        registration = re.search(
            r'\{\s*"' + re.escape(symbol) + r'"\s*,\s*'
            r"\(uintptr_t\)&snk_show_controller_support\s*,\s*"
            r"(\d+)\s*,\s*(\d+)\s*\}",
            source,
        )
        self.assertIsNotNone(registration)
        self.assertEqual(registration.groups(), ("2", "1"))
        self.assertNotIn(
            '"_ZN2nn3hid21ShowControllerSupport'
            'ERKNS0_20ControllerSupportArgE"',
            source,
        )


if __name__ == "__main__":
    unittest.main()
