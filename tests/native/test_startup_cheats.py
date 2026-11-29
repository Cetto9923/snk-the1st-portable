"""Exercise production patch loading against a self-owned synthetic NSO."""
import ctypes
import errno
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]


class Result(ctypes.Structure):
    _fields_ = [("status", ctypes.c_int), ("native_error", ctypes.c_int),
                ("cleanup_error", ctypes.c_int)]


class StartupCheats(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        output = ROOT / ".local" / "tests"
        output.mkdir(parents=True, exist_ok=True)
        cls.temporary = tempfile.TemporaryDirectory(prefix="startup-cheats-", dir=output)
        cls.output = Path(cls.temporary.name)
        library = cls.output / "loader.dylib"
        diagnostic = cls.output / "unused-diagnostic.c"
        diagnostic.write_text("#include <stdlib.h>\nvoid snk_hle_dump_allocators(void) { abort(); }\n")
        subprocess.run(["clang", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                        "-DNSO_LOADER_TESTING", str(ROOT / "src/runtime/nso/nso_loader.c"),
                        str(diagnostic), "-o", str(library)], check=True)
        cls.loader = ctypes.CDLL(str(library))
        cls.loader.nso_load_file.argtypes = [ctypes.c_char_p, ctypes.c_void_p,
                                             ctypes.c_char_p, ctypes.c_size_t]
        cls.loader.nso_load_file.restype = ctypes.c_void_p
        cls.loader.nso_base.argtypes = [ctypes.c_void_p]
        cls.loader.nso_base.restype = ctypes.c_uint64
        cls.loader.nso_apply_startup_patch_file.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        cls.loader.nso_apply_startup_patch_file.restype = Result
        cls.loader.nso_set_live_cheats.argtypes = [ctypes.c_char_p, ctypes.c_uint32,
                                                  ctypes.POINTER(ctypes.c_int)]
        cls.loader.nso_set_live_cheats.restype = Result
        cls.loader.nso_entry_address.argtypes = [ctypes.c_void_p, ctypes.c_uint64,
                                                ctypes.POINTER(ctypes.c_uint64)]
        cls.loader.nso_entry_address.restype = Result
        cls.loader.nso_require_executor.argtypes = [ctypes.c_void_p]
        cls.loader.nso_free.argtypes = [ctypes.c_void_p]
        cls.loader.nso_loader_test_vm.argtypes = [ctypes.c_void_p] * 3
        spec = importlib.util.spec_from_file_location("loader_fixture", ROOT / "tests/native/test_loader.py")
        fixture = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(fixture)
        cls.image = cls.output / "fixture.nso"
        fixture.fixture(cls.image)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def setUp(self):
        error = ctypes.create_string_buffer(256)
        self.module = self.loader.nso_load_file(bytes(self.image), None, error, len(error))
        self.assertTrue(self.module, error.value)
        self.base = self.loader.nso_base(self.module)

    def tearDown(self):
        self.loader.nso_loader_test_vm(None, None, None)
        self.loader.nso_free(self.module)
        # Keep an intentionally different-build pending request from influencing
        # subsequent fixtures. Each real startup supplies its own matching build.
        applied = ctypes.c_int()
        self.loader.nso_set_live_cheats(b"f" * 32, 0, ctypes.byref(applied))

    def apply(self, rows, build_id="0" * 32, size="100"):
        plan = self.output / "patch.plan"
        plan.write_text("NSO-TEXT-PATCHES-1\n" + build_id + "\n" + size + "\n" + rows)
        return self.loader.nso_apply_startup_patch_file(self.module, bytes(plan))

    def word(self, offset):
        return ctypes.c_uint32.from_address(self.base + offset).value

    def apply_live(self, initial=1, metadata=None, rows=None, module=None):
        plan = self.output / "live.plan"
        metadata = metadata or f"180 7 6 {initial:x}"
        if rows is None:
            rows = "80 0 d503201f\n180 0 0\n184 0 0\n"
        plan.write_text("NSO-TEXT-PATCHES-2\n" + "0" * 32 + "\n100\n" + metadata + "\n" + rows)
        return self.loader.nso_apply_startup_patch_file(module or self.module, bytes(plan))

    def set_mask(self, mask, build_id=b"0" * 32):
        applied = ctypes.c_int(-1)
        result = self.loader.nso_set_live_cheats(build_id, mask, ctypes.byref(applied))
        return result, applied.value

    def live_mask(self):
        pointer = ctypes.c_uint64.from_address(self.base + 0x180).value
        self.assertTrue(pointer)
        return ctypes.c_uint32.from_address(pointer).value

    def test_disabled_plan_and_missing_file_are_noops(self):
        self.assertEqual(self.apply("").status, 0)
        missing = self.output / "missing.plan"
        self.assertEqual(self.loader.nso_apply_startup_patch_file(self.module, bytes(missing)).status, 0)
        self.assertEqual(self.word(0x80), 0)

    def test_text_padding_and_expected_guards(self):
        self.assertEqual(self.apply("80 0 d503201f\n84 0 0\n180 0 d503201f\n").status, 0)
        self.assertEqual(self.word(0x80), 0xd503201f)
        self.assertEqual(self.word(0x180), 0xd503201f)
        self.assertEqual(self.word(0x84), 0)

    def test_wrong_build_and_text_size(self):
        self.assertNotEqual(self.apply("80 0 d503201f\n", build_id="1" * 32).status, 0)
        self.assertNotEqual(self.apply("80 0 d503201f\n", size="101").status, 0)
        self.assertEqual(self.word(0x80), 0)

    def test_late_mismatch_does_not_apply_earlier_word(self):
        self.assertNotEqual(self.apply("80 0 d503201f\n84 1 2\n").status, 0)
        self.assertEqual(self.word(0x80), 0)

    def test_duplicates_unsorted_unaligned_and_nontext_are_rejected(self):
        for rows in ["80 0 1\n80 0 2\n", "84 0 1\n80 0 2\n",
                     "81 0 1\n", "4000 30444f4d 0\n", "fffffffffffffffc 0 1\n"]:
            with self.subTest(rows=rows):
                self.assertNotEqual(self.apply(rows).status, 0)
                self.assertEqual(self.word(0x80), 0)

    def test_malformed_and_oversized_values_do_not_partially_apply(self):
        for suffix in ["garbage\n", "84 0 100000000\n", "84 -1 0\n", "84 0 0 extra\n"]:
            with self.subTest(suffix=suffix):
                self.assertNotEqual(self.apply("80 0 1\n" + suffix).status, 0)
                self.assertEqual(self.word(0x80), 0)

    def test_record_limit(self):
        rows = "".join(f"{0x100 + i * 4:x} 0 1\n" for i in range(1025))
        self.assertNotEqual(self.apply(rows).status, 0)
        self.assertEqual(self.word(0x100), 0)

    def test_published_module_rejects_patching(self):
        self.loader.nso_require_executor(self.module)
        self.assertNotEqual(self.apply("80 0 1\n").status, 0)
        self.assertEqual(self.word(0x80), 0)

    def fail_protection_call(self, failure, live=False):
        system = ctypes.CDLL(None, use_errno=True)
        system.mprotect.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int]
        calls = [0]
        callback_type = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                                         ctypes.c_int, use_errno=True)

        def protect(address, size, permissions):
            calls[0] += 1
            if calls[0] == failure:
                ctypes.set_errno(errno.EACCES)
                return -1
            return system.mprotect(address, size, permissions)

        callback = callback_type(protect)
        self.loader.nso_loader_test_vm(None, callback, None)
        result = self.apply_live() if live else self.apply("80 0 d503201f\n")
        self.loader.nso_loader_test_vm(None, None, None)
        return result

    def test_write_permission_failure_preserves_text(self):
        self.assertNotEqual(self.fail_protection_call(1).status, 0)
        self.assertEqual(self.word(0x80), 0)

    def test_execute_permission_failure_invalidates_module(self):
        self.assertNotEqual(self.fail_protection_call(2).status, 0)
        address = ctypes.c_uint64()
        self.assertNotEqual(self.loader.nso_entry_address(self.module, 0x80, ctypes.byref(address)).status, 0)

    def test_live_published_updates_keep_executable_bytes_and_permissions(self):
        self.assertEqual(self.apply_live().status, 0)
        self.assertEqual(self.live_mask(), 1)
        self.loader.nso_require_executor(self.module)
        code = ctypes.string_at(self.base, 0x200)
        calls = []
        callback_type = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
                                         ctypes.c_int)

        def reject_protection(address, size, permissions):
            calls.append((address, size, permissions))
            return -1

        callback = callback_type(reject_protection)
        self.loader.nso_loader_test_vm(None, callback, None)
        for mask in [2, 4, 0, 1, 0]:
            result, applied = self.set_mask(mask)
            self.assertEqual((result.status, applied), (0, 1))
            self.assertEqual(self.live_mask(), mask)
            self.assertEqual(ctypes.string_at(self.base, 0x200), code)
        self.assertEqual(calls, [])

    def test_live_invalid_build_bits_and_exclusive_choices_preserve_state(self):
        self.assertEqual(self.apply_live().status, 0)
        for mask, build in [(2, b"1" * 32), (8, b"0" * 32), (6, b"0" * 32)]:
            with self.subTest(mask=mask, build=build):
                result, applied = self.set_mask(mask, build)
                self.assertNotEqual(result.status, 0)
                self.assertEqual(applied, 0)
                self.assertEqual(self.live_mask(), 1)

    def test_live_metadata_and_pointer_guards_preflight_all_words(self):
        for metadata, rows in [
                ("184 7 6 1", None), ("80 7 6 1", None),
                ("180 7 6 6", None), ("180 7 8 1", None),
                ("180 0 0 0", None), ("180 7 6 8", None),
                ("180 7 6 1", "80 0 1\n180 0 0\n"),
                ("180 7 6 1", "80 0 1\n180 0 1\n184 0 0\n")]:
            with self.subTest(metadata=metadata, rows=rows):
                self.assertNotEqual(self.apply_live(metadata=metadata, rows=rows).status, 0)
                self.assertEqual(self.word(0x80), 0)
                self.assertEqual(self.word(0x180), 0)

    def test_queued_choice_is_applied_during_matching_initialization(self):
        result, applied = self.set_mask(4)
        self.assertEqual((result.status, applied), (0, 0))
        self.assertEqual(self.apply_live(initial=1).status, 0)
        self.assertEqual(self.live_mask(), 4)

    def test_invalid_queued_choice_rejects_initialization_without_patch(self):
        result, applied = self.set_mask(8)
        self.assertEqual((result.status, applied), (0, 0))
        self.assertNotEqual(self.apply_live().status, 0)
        self.assertEqual(self.word(0x80), 0)
        self.assertEqual(self.apply_live().status, 0)
        self.assertEqual(self.live_mask(), 1)

    def test_second_live_owner_is_rejected_without_mutating_its_image(self):
        self.assertEqual(self.apply_live().status, 0)
        error = ctypes.create_string_buffer(256)
        other = self.loader.nso_load_file(bytes(self.image), None, error, len(error))
        self.assertTrue(other, error.value)
        try:
            result = self.apply_live(module=other)
            self.assertNotEqual(result.status, 0)
            self.assertEqual(result.native_error, errno.EBUSY)
            other_base = self.loader.nso_base(other)
            self.assertEqual(ctypes.c_uint32.from_address(other_base + 0x80).value, 0)
            self.assertEqual(self.set_mask(2)[0].status, 0)
            self.assertEqual(self.live_mask(), 2)
        finally:
            self.loader.nso_free(other)

    def test_concurrent_live_updates_preserve_valid_atomic_choices(self):
        self.assertEqual(self.apply_live().status, 0)
        failures = []

        def update(seed):
            for i in range(60):
                result, applied = self.set_mask([0, 1, 2, 4][(seed + i) % 4])
                if result.status or applied != 1:
                    failures.append((result.status, applied))

        threads = [threading.Thread(target=update, args=(i,)) for i in range(4)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(failures, [])
        self.assertIn(self.live_mask(), [0, 1, 2, 4])

    def test_release_removes_owner_before_future_mask_requests(self):
        self.assertEqual(self.apply_live().status, 0)
        self.loader.nso_free(self.module)
        self.module = None
        result, applied = self.set_mask(2)
        self.assertEqual((result.status, applied), (0, 0))

    def test_live_protection_failure_never_publishes_mask_owner(self):
        self.assertNotEqual(self.fail_protection_call(2, live=True).status, 0)
        result, applied = self.set_mask(1)
        self.assertEqual((result.status, applied), (0, 0))
        address = ctypes.c_uint64()
        self.assertNotEqual(self.loader.nso_entry_address(self.module, 0x80, ctypes.byref(address)).status, 0)

    def test_concurrent_release_and_mask_updates_do_not_retain_freed_owner(self):
        self.assertEqual(self.apply_live().status, 0)
        failures = []
        started = threading.Event()

        def update():
            started.set()
            for mask in [0, 1, 2, 4] * 30:
                result, applied = self.set_mask(mask)
                if result.status or applied not in [0, 1]:
                    failures.append((result.status, applied))

        worker = threading.Thread(target=update)
        worker.start()
        started.wait()
        self.loader.nso_free(self.module)
        self.module = None
        worker.join()
        self.assertEqual(failures, [])
        self.assertEqual(self.set_mask(0)[1], 0)


if __name__ == "__main__":
    unittest.main()
