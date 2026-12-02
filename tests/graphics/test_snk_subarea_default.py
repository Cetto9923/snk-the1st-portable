"""子矩形 renderArea 的默认值契约。

真机实测它只省附件带宽、GPU 时间不变（14.6 → 14.6 ms），而收缩之后内置的全屏
masked clear（MaskedClear::encode 用整张视口画三角形）会落在 renderArea 外被裁掉。
收益为零、风险非零，因此默认必须关闭；需要时用 marker `gfx-subarea=1` 打开。

这里只锁默认值与 marker 名称，行为由 test_snk_subarea.py 覆盖。
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/graphics/nvn_vulkan/engine/xbg_game.cpp"


class SubAreaDefaultTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = SOURCE.read_text(encoding="utf-8")

    def test_disabled_by_default(self):
        self.assertIn("bool subarea_enabled=false;", self.text)
        self.assertNotIn("bool subarea_enabled=true;", self.text)

    def test_marker_still_can_enable_it(self):
        # The reader must keep working so support can A/B it on a device.
        self.assertIn('"/gfx-subarea"', self.text)
        match = re.search(r'/gfx-subarea"\)[\s\S]{0,160}?subarea_enabled=fgetc\(w\)!=\'0\'', self.text)
        self.assertIsNotNone(match, "gfx-subarea marker should still set subarea_enabled")

    def test_pixel_dropping_path_needs_a_proof_before_default_on(self):
        # The docstring in nvn_subarea.h is the only written justification path; keep it present.
        header = (ROOT / "src/graphics/nvn_vulkan/nvn/nvn_subarea.h").read_text(encoding="utf-8")
        self.assertIn("越界", header)


if __name__ == "__main__":
    unittest.main()
