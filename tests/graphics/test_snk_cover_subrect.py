"""nvn_cover 的全覆盖证明：整块视口与原点对齐的整数子矩形都必须被判为覆盖。

第二档渲染（如 720p 视口落在 1600x900 目标内）就是子矩形布局；判错会导致
跳过 LOAD 后画面缺内容，所以这里同时覆盖拒绝路径。
"""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class CoverSubrectTests(unittest.TestCase):
    def test_origin_aligned_integral_subrect_is_covered(self):
        program = r'''
#include <cassert>
#include <cstdio>
#include "nvn_cover.h"

// A screen quad in NDC covering [-1,1]^2, as a 4-vertex strip (two triangles).
static const float quad[4][4] = {
    {-1.f, -1.f, 0.f, 1.f}, {1.f, -1.f, 0.f, 1.f},
    {-1.f, 1.f, 0.f, 1.f}, {1.f, 1.f, 0.f, 1.f}};

int main() {
    const int sc_full[4] = {0, 0, 1600, 900};
    // Whole block, exactly as before.
    const float vp_full[4] = {0.f, 0.f, 1600.f, 900.f};
    assert(nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_full, 1, sc_full, 1600, 900));
    // Second-tier viewport: origin-aligned integral sub-rectangle inside the target.
    const float vp_720[4] = {0.f, 0.f, 1280.f, 720.f};
    assert(nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_720, 1, sc_full, 1600, 900));
    // Handheld layout the game itself uses.
    const float vp_handheld[4] = {0.f, 0.f, 640.f, 360.f};
    assert(nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_handheld, 1, sc_full, 1600, 900));
    // Rejections: non-origin offset, oversized, non-integral, and scissor too small for the viewport.
    const float vp_offset[4] = {8.f, 0.f, 1280.f, 720.f};
    assert(!nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_offset, 1, sc_full, 1600, 900));
    const float vp_too_wide[4] = {0.f, 0.f, 1601.f, 720.f};
    assert(!nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_too_wide, 1, sc_full, 1600, 900));
    const float vp_fractional[4] = {0.f, 0.f, 1280.5f, 720.f};
    assert(!nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_fractional, 1, sc_full, 1600, 900));
    const float vp_zero[4] = {0.f, 0.f, 0.f, 0.f};
    assert(!nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_zero, 1, sc_full, 1600, 900));
    const int sc_small[4] = {0, 0, 1024, 720};
    assert(!nvn_cover(quad, 4, NVN_COVER_TRIANGLE_STRIP, NVN_COVER_CULL_NONE, 1, 1, vp_720, 1, sc_small, 1600, 900));
    // A triangle that cannot cover the square is still rejected for both layouts.
    const float small[3][4] = {{-.5f, -.5f, 0.f, 1.f}, {.5f, -.5f, 0.f, 1.f}, {-1.f, 1.f, 0.f, 1.f}};
    assert(!nvn_cover(small, 3, NVN_COVER_TRIANGLES, NVN_COVER_CULL_NONE, 1, 1, vp_full, 1, sc_full, 1600, 900));
    assert(!nvn_cover(small, 3, NVN_COVER_TRIANGLES, NVN_COVER_CULL_NONE, 1, 1, vp_720, 1, sc_full, 1600, 900));
    printf("cover sub-rect: all cases passed\n");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'cover.cpp').write_text(program)
            executable = path / 'cover'
            build = subprocess.run([
                'clang++', '-std=c++17', '-O1', '-fsanitize=address,undefined',
                '-I', str(ROOT / 'src/graphics/nvn_vulkan/nvn'),
                str(path / 'cover.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr + run.stdout)


if __name__ == '__main__':
    unittest.main()
