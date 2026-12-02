"""缺少线性过滤能力时的契约：必须降级，不能中止进程。

报告 SNK-report-20261202-151823（HONOR REP-AN00 / SM8475 / Adreno 730）在
`NVN sampler linear filtering unsupported ... format=0x16 vk=103` 处 FATAL 退出，
Vulkan 格式 103 是 R32G32_SFLOAT。这类差异在多设备上很常见，属于兼容性问题，
不是程序错误。所以：

1. 32 位浮点格式的线性采样候选必须包含 R32G32_SFLOAT，由着色器改写承担双线性；
2. 改写不成立时退回原着色器；
3. 采样器最终仍缺线性能力时降级为最近点并只在头几次记录；
4. 源码里不得再出现把这件事当致命错误的路径。
"""
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/graphics/nvn_vulkan/engine/xbg_game.cpp"


class SamplerLinearFallbackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = SOURCE.read_text(encoding="utf-8")

    def test_r32g32_sfloat_is_a_linear_sample_candidate(self):
        start = self.text.index("Shader *linear_sample_variant(Shader &base)")
        end = self.text.index("struct LinearSampleSelection", start)
        body = self.text[start:end]
        self.assertIn("VK_FORMAT_R32G32_SFLOAT", body)
        self.assertIn("VK_FORMAT_R32_SFLOAT", body)

    def test_candidate_uses_the_bound_view_format(self):
        start = self.text.index("Shader *linear_sample_variant(Shader &base)")
        end = self.text.index("struct LinearSampleSelection", start)
        body = self.text[start:end]
        self.assertIn("formats.push_back({binding.binding, sampled_format})", body)
        # The linear capability must be asked about the format actually sampled.
        self.assertIn("format_properties(sampled_format).optimalTilingFeatures", body)

    def test_rewrite_declining_keeps_the_original_shader(self):
        start = self.text.index("Shader *linear_sample_variant(Shader &base)")
        end = self.text.index("struct LinearSampleSelection", start)
        body = self.text[start:end]
        self.assertIn("if (!xbg_spirv_linear_sample(words, bindings))", body)
        self.assertIn("return &base;", body)
        self.assertNotIn('need(xbg_spirv_linear_sample(words, bindings), "Float32 linear sampling source changed shape")', body)

    def test_missing_linear_filtering_degrades_instead_of_aborting(self):
        self.assertNotIn("NVN sampler linear filtering unsupported", self.text)
        start = self.text.index("VkSampler sampler_slow(const samp_par &p,Image &im,VkFormat viewed,bool integer_border){")
        end = self.text.index("void fill_driver", start)
        body = self.text[start:end]
        self.assertIn("VK_FILTER_NEAREST", body)
        self.assertIn("no_linear_samples", body)
        # Every failure path in this function must log, not die.
        self.assertNotIn("xbg_fatalf", body.replace(
            "if(result)xbg_fatalf(\"NVN sampler %s result=%d", ""))


if __name__ == "__main__":
    unittest.main()
