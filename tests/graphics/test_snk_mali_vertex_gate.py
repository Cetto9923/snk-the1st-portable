import pathlib
import shutil
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class IntegerVertexGate(unittest.TestCase):
    def test_live_variant_and_warm_vendor_gate(self):
        compiler = shutil.which('clang++') or shutil.which('c++')
        if compiler is None:
            self.skipTest('a C++ compiler is required')

        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        live_start = source.index('uint32_t vertex_format_class(VkFormat viewed){')
        live_end = source.index('samp_par sampler_parameters(', live_start)
        live = source[live_start:live_end]

        build_start = source.index('bool build(const Rec &rec){')
        warm_start = source.index(
            '    if((properties.vendorID==0x13b5 || properties.vendorID==0x5143) &&',
            build_start,
        )
        warm_end = source.index(
            '    VkPipelineInputAssemblyStateCreateInfo a', warm_start
        )
        warm = source[warm_start:warm_end]

        program = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using VkShaderModule = uint64_t;
enum VkFormat : uint32_t {
    VK_FORMAT_R8_UINT,
    VK_FORMAT_R8G8_UINT,
    VK_FORMAT_R8G8B8_UINT,
    VK_FORMAT_R8G8B8A8_UINT,
    VK_FORMAT_R16_UINT,
    VK_FORMAT_R16G16_UINT,
    VK_FORMAT_R16G16B16_UINT,
    VK_FORMAT_R16G16B16A16_UINT,
    VK_FORMAT_R32_UINT,
    VK_FORMAT_R32G32_UINT,
    VK_FORMAT_R32G32B32_UINT,
    VK_FORMAT_R32G32B32A32_UINT,
    VK_FORMAT_A2B10G10R10_UINT_PACK32,
    VK_FORMAT_R8_SINT,
    VK_FORMAT_R8G8_SINT,
    VK_FORMAT_R8G8B8_SINT,
    VK_FORMAT_R8G8B8A8_SINT,
    VK_FORMAT_R16_SINT,
    VK_FORMAT_R16G16_SINT,
    VK_FORMAT_R16G16B16_SINT,
    VK_FORMAT_R16G16B16A16_SINT,
    VK_FORMAT_R32_SINT,
    VK_FORMAT_R32G32_SINT,
    VK_FORMAT_R32G32B32_SINT,
    VK_FORMAT_R32G32B32A32_SINT,
    VK_FORMAT_R32_SFLOAT
};
constexpr unsigned VK_SHADER_STAGE_VERTEX_BIT = 1;

struct va_st { unsigned fmt:8, rest:24; };
struct XbgRasterFacts { uint32_t outputs = 0; };
using VertexInputFormats = std::vector<std::pair<uint32_t, uint32_t>>;
using VkDeviceSize = uint64_t;
using Buffer = uint32_t;
struct RegisteredTexture {};
struct Image {};
struct VertexInputState {
    struct Shader *shader[5]{};
    uint32_t attrib[16]{};
};
struct Shader {
    std::string key = "vertex";
    std::string identity = "vertex";
    uint32_t stage = 0;
    VkShaderModule module = 11;
    std::vector<uint32_t> bindings;
    std::vector<uint32_t> inputs;
    std::vector<uint32_t> input_classes;
    std::vector<uint8_t> c1;
    std::set<uint32_t> storage_writes;
    uint64_t storage_writes_mask = 0;
    bool has_storage_bindings = false;
    bool discards = false;
    XbgRasterFacts raster{};
    std::map<uint32_t, uint32_t> storage_image_formats;
    std::map<uint32_t, uint32_t> storage_binding_info;
    std::set<uint32_t> typed_storage_rewritten;
    std::vector<uint32_t> module_words;
    std::vector<uint32_t> spv;
    std::set<uint32_t> filter_independent_bindings;
    std::map<VertexInputFormats, std::unique_ptr<Shader>> vertex_variants;
    std::set<VertexInputFormats> unsupported_vertex_inputs;
    struct {
        void *pool = nullptr;
    } texture_pool;
    mutable uint64_t vin_cached_gen = 0;
    mutable Shader *vin_cached_result = nullptr;
    void count_uniform_bindings() {}
};

static VertexInputState state;
static bool ab_disabled = false;
static int rewrite_result = 1;
static unsigned rewrites = 0, module_creates = 0, registrations = 0;
static std::map<VkShaderModule, std::string> registered_modules;

static bool ab_off(const char *) { return ab_disabled; }
static void need(bool value, const char *) { assert(value); }
static VkFormat format(uint32_t value) { return VkFormat(value); }
static uint32_t integer_vertex_format_kind(uint32_t value) {
    return uint32_t(value) >= VK_FORMAT_R8_UINT &&
                   uint32_t(value) <= VK_FORMAT_A2B10G10R10_UINT_PACK32 ? 1u :
           uint32_t(value) >= VK_FORMAT_R8_SINT &&
                   uint32_t(value) <= VK_FORMAT_R32G32B32A32_SINT ? 2u : 0u;
}
static int xbg_spirv_vertex_input(
    std::vector<uint32_t> &words,
    const VertexInputFormats &formats) {
    ++rewrites;
    assert(!formats.empty());
    words.push_back(0xdecafbad);
    return rewrite_result;
}
static int xbg_vertex_input_classes(
    const uint32_t *, size_t, uint32_t *inputs, size_t count, uint32_t *classes) {
    for (size_t i = 0; i < count; ++i) {
        inputs[i] = i;
        classes[i] = 0;
    }
    return 0;
}
static void validate_capabilities(const std::vector<uint32_t> &, uint32_t) {}
static XbgRasterFacts xbg_spirv_raster_facts(const uint32_t *, size_t, uint32_t) {
    return {};
}
static std::set<uint32_t> xbg_spirv_filter_independent(const std::vector<uint32_t> &) {
    return {};
}
static void prepare_linear_sample_source(Shader &, const std::vector<uint32_t> &) {}
static void prepare_shader_dispatch_flags(Shader &) {}
static void shader_load_anchor(const std::string &, uint32_t, uint64_t, uint64_t) {}
static uint64_t shader_monotonic_ns() { return 1; }
static void xbg_logf(const char *, ...) {}
[[maybe_unused]] static VkShaderModule VK_NULL_HANDLE = 0;
struct {
    struct {
        uint64_t load() const { return 1; }
    } presents;
} stats;
struct {
    uint32_t device = 1;
} cfg;
struct VkShaderModuleCreateInfo {
    size_t codeSize = 0;
    const uint32_t *pCode = nullptr;
};
constexpr uint32_t VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 1;
#define VK(call) do { assert((call) == 0); } while (0)
static int vkCreateShaderModule(
    uint32_t, const VkShaderModuleCreateInfo *info, const void *, VkShaderModule *out) {
    assert(info->codeSize >= 4 && info->pCode);
    ++module_creates;
    *out = 1000 + module_creates;
    return 0;
}
namespace warm {
static std::mutex mu;
static std::unordered_map<std::string, VkShaderModule> modules;
static void register_module(VkShaderModule module, const std::string &identity) {
    ++registrations;
    registered_modules[module] = identity;
}
}
''' + live + r'''

struct Rec { std::vector<std::string> keys; };
struct {
    uint32_t vendorID = 0;
} properties;
struct Attribute {
    uint32_t location;
    uint32_t format;
};
static std::vector<Attribute> va;
static unsigned ns = 2;
static struct Stage {
    unsigned stage;
    VkShaderModule module;
} st[2];
static unsigned warm_calls = 0, warm_kinds = 0;
static std::string warm_key;
static VkShaderModule load_module(const std::string &key, uint32_t kinds) {
    ++warm_calls;
    warm_key = key;
    warm_kinds = kinds;
    return kinds ? 2000 + kinds : 11;
}
static bool warm_build(const Rec &rec) {
''' + warm + r'''
    return true;
}

int main() {
    Shader base;
    base.inputs = {5};
    base.input_classes = {0};
    base.module_words = {0x07230203};
    base.spv = base.module_words;
    va_st attribute{};
    attribute.fmt = VK_FORMAT_R16_UINT;
    state.attrib[5] = attribute.fmt;

    Shader *selected = vertex_input_variant(base);
    assert(selected != &base);
    assert(selected->module == 1001);
    assert(selected->input_classes[0] == 0);
    assert(selected->module_words.back() == 0xdecafbad);
    assert(base.vertex_variants.size() == 1);
    assert(registered_modules.at(selected->module) == selected->identity);

    // This is a correctness path for every Vulkan vendor, not a vendor hack.
    properties.vendorID = 0x10de;
    assert(vertex_input_variant(base) == selected);
    assert(rewrites == 1 && module_creates == 1 && registrations == 1);

    // Replacing the vertex-attribute table invalidates the generation cache.
    ++state_vattr_gen;
    attribute.fmt = VK_FORMAT_R32_SFLOAT;
    state.attrib[5] = attribute.fmt;
    assert(vertex_input_variant(base) == &base);
    assert(base.vin_cached_gen == state_vattr_gen);
    assert(base.vin_cached_result == &base);
    assert(rewrites == 1);

    // Selection swaps the effective shader only for the draw scope.
    attribute.fmt = VK_FORMAT_R16_UINT;
    state.attrib[5] = attribute.fmt;
    ++state_vattr_gen;
    state.shader[0] = &base;
    {
        VertexInputSelection selection(true);
        assert(state.shader[0] == selected);
    }
    assert(state.shader[0] == &base);
    {
        VertexInputSelection selection(false);
        assert(state.shader[0] == &base);
    }

    // A new typed interface whose recipe is unsupported keeps the original
    // module and is remembered so the failed rewrite is not retried.
    rewrite_result = 0;
    attribute.fmt = VK_FORMAT_R8_SINT;
    state.attrib[5] = attribute.fmt;
    ++state_vattr_gen;
    assert(vertex_input_variant(base) == &base);
    assert(base.unsupported_vertex_inputs.count({{5, 1}}) == 1);
    assert(rewrites == 2);
    base.stage = 4;
    ++state_vattr_gen;
    assert(vertex_input_variant(base) == &base);

    // Warm pipelines gate typed vertex modules to Mali/Adreno. NVIDIA and
    // unknown vendors, already-rewritten identities, and float inputs stay on
    // the original shader.
    va = {{5, VK_FORMAT_R16_UINT}};
    for (uint32_t vendor : {0x13b5u, 0x5143u, 0x10deu, 0u}) {
        properties.vendorID = vendor;
        warm_calls = warm_kinds = 0;
        Rec rec;
        rec.keys = {"vertex", "fragment"};
        st[0] = {VK_SHADER_STAGE_VERTEX_BIT, 11};
        st[1] = {16, 22};
        assert(warm_build(rec));
        const bool gated = vendor == 0x13b5 || vendor == 0x5143;
        assert(warm_calls == unsigned(gated));
        assert(st[0].module == (gated ? 2000u + (1u << 10) : 11u));
        assert(st[1].module == 22);
        if (gated) {
            assert(warm_key == "vertex");
            assert(warm_kinds == (1u << 10));
        }
    }

    properties.vendorID = 0x13b5;
    warm_calls = 0;
    Rec rewritten;
    rewritten.keys = {"vertex:vin1:5_1", "fragment"};
    st[0] = {VK_SHADER_STAGE_VERTEX_BIT, 11};
    st[1] = {16, 22};
    assert(warm_build(rewritten));
    assert(warm_calls == 0 && st[0].module == 11);

    va = {{5, VK_FORMAT_R32_SFLOAT}};
    warm_calls = 0;
    Rec floating;
    floating.keys = {"vertex", "fragment"};
    st[0] = {VK_SHADER_STAGE_VERTEX_BIT, 11};
    st[1] = {16, 22};
    assert(warm_build(floating));
    assert(warm_calls == 0 && st[0].module == 11);
}
'''

        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'gate.cpp').write_text(program)
            subprocess.run(
                [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                 str(path / 'gate.cpp'), '-o', str(path / 'gate')],
                check=True,
            )
            subprocess.run([str(path / 'gate')], check=True)


if __name__ == '__main__':
    unittest.main()
