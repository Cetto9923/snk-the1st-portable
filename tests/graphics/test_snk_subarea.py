"""nvn_subarea.h: 收缩 renderArea 的判定必须是保守的——只放行原点对齐、严格更小的子矩形。

放行错误会让 pass 只加载/回写一块，区域外的像素保持旧内容，表现为缺块或缺边。
所以这里逐项覆盖放行与拒绝路径，以及越界检测。
"""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]

PROGRAM = r"""
#include <cassert>
#include <cstdio>
#include "nvn_subarea.h"

static void bounds(const float vp[4], const int sc[4], long w, long h, int want_ok,
                   int wx, int wy, int ww, int wh) {
    int b[4] = {-1, -1, -1, -1};
    int ok = nvn_draw_bounds(vp, sc, w, h, b);
    if (ok != want_ok) { std::fprintf(stderr, "bounds ok=%d want=%d\n", ok, want_ok); assert(0); }
    if (ok && (b[0] != wx || b[1] != wy || b[2] != ww || b[3] != wh)) {
        std::fprintf(stderr, "bounds got %d,%d,%dx%d want %d,%d,%dx%d\n", b[0], b[1], b[2], b[3], wx, wy, ww, wh);
        assert(0);
    }
}

int main() {
    const int full[4] = {0, 0, 1600, 900};

    // 720p 第二档：视口是原点的整数子矩形，剪裁区仍然是整张。
    const float vp720[4] = {0.f, 0.f, 1280.f, 720.f};
    bounds(vp720, full, 1600, 900, 1, 0, 0, 1280, 720);

    // 掌机布局 640x360。
    const float vp360[4] = {0.f, 0.f, 640.f, 360.f};
    bounds(vp360, full, 1600, 900, 1, 0, 0, 640, 360);

    // 剪裁区更小：取交集。
    const int sc_small[4] = {0, 0, 1000, 600};
    bounds(vp720, sc_small, 1600, 900, 1, 0, 0, 1000, 600);

    // 非整数视口向外取整，但不得超出附件。
    const float vp_frac[4] = {0.f, 0.f, 1280.5f, 720.25f};
    bounds(vp_frac, full, 1600, 900, 1, 0, 0, 1281, 721);

    // 视口超出附件：夹到附件。
    const float vp_big[4] = {0.f, 0.f, 2000.f, 1200.f};
    bounds(vp_big, full, 1600, 900, 1, 0, 0, 1600, 900);

    // 负偏移视口（Y 翻转）按上下边取整后仍然正确。
    const float vp_flip[4] = {0.f, 900.f, 1280.f, -720.f};
    bounds(vp_flip, full, 1600, 900, 1, 0, 180, 1280, 720);

    // 空交集：整段都在附件外。
    const int sc_out[4] = {0, -500, 1600, 100};
    bounds(vp720, sc_out, 1600, 900, 0, 0, 0, 0, 0);

    // 放行条件：原点对齐且严格更小。
    const int sub[4] = {0, 0, 1280, 720};
    assert(nvn_subarea_candidate(sub, 1600, 900) == 1);
    assert(nvn_subarea_candidate(full, 1600, 900) == 0);          // 整张没有收缩意义
    const int offset[4] = {8, 0, 1280, 720};
    assert(nvn_subarea_candidate(offset, 1600, 900) == 0);        // 非原点
    const int offset_y[4] = {0, 4, 1280, 720};
    assert(nvn_subarea_candidate(offset_y, 1600, 900) == 0);
    const int too_wide[4] = {0, 0, 1601, 720};
    assert(nvn_subarea_candidate(too_wide, 1600, 900) == 0);      // 超出附件
    const int empty[4] = {0, 0, 0, 720};
    assert(nvn_subarea_candidate(empty, 1600, 900) == 0);
    // 只在一个轴更小也成立（例如 1600x720 的宽幅 pass）。
    const int wide[4] = {0, 0, 1600, 720};
    assert(nvn_subarea_candidate(wide, 1600, 900) == 1);

    // 越界检测：完全包含、贴边、越界一个像素。
    assert(nvn_rect_contains(0, 0, 1280, 720, 0, 0, 1280, 720) == 1);
    assert(nvn_rect_contains(0, 0, 1280, 720, 0, 0, 1280, 721) == 0);
    assert(nvn_rect_contains(0, 0, 1280, 720, 1, 0, 1279, 720) == 1);
    assert(nvn_rect_contains(0, 0, 1280, 720, 0, 0, 0, 720) == 0);
    assert(nvn_rect_contains(0, 0, 0, 720, 0, 0, 0, 720) == 0);   // 空矩形不被包含

    std::printf("nvn_subarea: all assertions passed\n");
    return 0;
}
"""


class SubAreaTests(unittest.TestCase):
    def test_subarea_contract(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "t_subarea.cpp"
            src.write_text(PROGRAM)
            exe = pathlib.Path(tmp) / "t_subarea"
            cc = subprocess.run(
                ["c++", "-std=c++17", "-O1", "-Wall", "-I", str(ROOT / "src/graphics/nvn_vulkan/nvn"),
                 str(src), "-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(cc.returncode, 0, cc.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("all assertions passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
