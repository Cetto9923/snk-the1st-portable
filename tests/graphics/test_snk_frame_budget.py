import pathlib
import shutil
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class FrameBudgetTests(unittest.TestCase):
    def test_reinitialize_discards_incomplete_capture(self):
        source = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <ctime>
#include <unistd.h>
bool pass_prof_grass_only, pass_prof_enabled;
uint64_t pass_prof_period, pass_prof_next, pass_prof_until, pass_prof_frame;
void xbg_logf(const char*, ...) {}
#include "src/graphics/nvn_vulkan/engine/xbg_frame_budget.inc"
int main() {
    frame_budget::arm(10, 8, false);
    assert(frame_budget::measures(13));
    frame_budget::add({'S', 13, 1, 0, 0, 0, 0, 0, 0, 0, 0});
    ++frame_budget::pending;
    frame_budget::reset();
    assert(!frame_budget::first && !frame_budget::last);
    assert(!frame_budget::count && !frame_budget::pending && !frame_budget::dropped);
    frame_budget::arm(2, 2, false);
    assert(frame_budget::measures(5) && frame_budget::measures(6));
    assert(!frame_budget::measures(7));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'test.cpp').write_text(source)
            executable = path / 'test'
            subprocess.run([shutil.which('clang++') or 'c++', '-std=c++17',
                            '-fsanitize=address,undefined', '-I', str(ROOT),
                            str(path / 'test.cpp'), '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    unittest.main()
