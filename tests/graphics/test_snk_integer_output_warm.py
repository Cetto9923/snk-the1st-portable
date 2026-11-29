import pathlib
import subprocess
import tempfile
import unittest

from test_snk_integer_outputs import shader_words


ROOT = pathlib.Path(__file__).resolve().parents[2]


class IntegerOutputWarmTests(unittest.TestCase):
    def test_actual_runtime_and_warm_module_identity_and_words(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        rewrite_start = source.index('bool spv_integer_outputs(')
        runtime_end = source.index('Shader *load_shader(', rewrite_start)
        load_start = source.index('bool output_module_key(')
        load_end = source.index('struct Reader{', load_start)
        program = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
using VkShaderModule=void*;
constexpr VkShaderModule VK_NULL_HANDLE=nullptr;
constexpr int VK_SUCCESS=0, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO=1;
struct VkShaderModuleCreateInfo {int sType;size_t codeSize;const uint32_t *pCode;};
struct {int device;} cfg;
struct Shader {std::string key;std::vector<uint32_t> spv;};
struct xbg_shader_header {uint32_t magic,version,stage,spirv_bytes,binding_count,input_count,c1_bytes;};
struct xbg_shader_binding {uint32_t binding;};
static std::vector<uint32_t> original;
static std::map<VkShaderModule,std::vector<uint32_t>> created;
static std::string requested;
static uint32_t stage=4;
static unsigned reads=0,rewrites=0;
static const std::string base="0123456789abcdef";
static int vkCreateShaderModule(int,const VkShaderModuleCreateInfo *ci,void*,VkShaderModule *out) {
    *out=reinterpret_cast<void*>(created.size()+1);
    created[*out]={ci->pCode,ci->pCode+ci->codeSize/4};return 0;
}
static void vkDestroyShaderModule(int,VkShaderModule,void*) {assert(false);}
static void xbg_logf(const char*,...) {}
static bool read_shader_bundle(const std::string &key,std::vector<uint8_t> &bytes,void*) {
    requested=key;++reads;if(key!=base)return false;
    xbg_shader_header h{0x31534758,1,stage,uint32_t(original.size()*4),0,0,0};
    bytes.resize(sizeof(h)+h.spirv_bytes);memcpy(bytes.data(),&h,sizeof(h));
    memcpy(bytes.data()+sizeof(h),original.data(),h.spirv_bytes);return true;
}
static void spv_override(const std::string &key,std::vector<uint32_t>&) {assert(key==base);rewrites=1;}
static void rewrite_step(std::vector<uint32_t>&,uint32_t,const char *key,const char*) {assert(key==base);++rewrites;}
#define snk_sort_rewrite rewrite_step
#define snk_exposure_rewrite rewrite_step
#define boss_interface_rewrite rewrite_step
#define snk_counter_rewrite rewrite_step
#define histogram_sync_rewrite rewrite_step
#define stencil_rewrite rewrite_step
#define quad_rewrite rewrite_step
#define warp_rewrite rewrite_step
static void tidy_rewrite(std::vector<uint32_t>&) {assert(rewrites==9);++rewrites;}
static int xbg_spirv_integer_vertex_inputs(std::vector<uint32_t>&,uint32_t) {return 0;}
namespace warm {
std::mutex mu;
std::unordered_map<std::string,VkShaderModule> modules;
std::map<VkShaderModule,std::string> registered;
std::unordered_map<std::string,std::vector<uint32_t>> rewritten;
bool keep_rewritten=true;
void register_module(VkShaderModule m,const std::string &key) {registered[m]=key;}
}
''' + source[rewrite_start:runtime_end] + r'''
namespace warm {
''' + source[load_start:load_end] + r'''
}
int main() {
    original={''' + ','.join(map(str, shader_words(0x28))) + r'''};
    Shader sh{base,original};
    auto live=integer_output_module(&sh,4);assert(live);
    assert(warm::registered.at(live)==base+"/output/4");
    assert(integer_output_module(&sh,4)==live);
    auto rebuilt=warm::load_module(warm::registered.at(live));assert(rebuilt);
    assert(created.at(live)==created.at(rebuilt));assert(requested==base);
    assert(warm::rewritten.empty());assert(rewrites==10);
    auto again=warm::load_module(base+"/output/4");assert(again==rebuilt && reads==1);
    auto other=integer_output_module(&sh,8);assert(other && other!=live);
    assert(warm::registered.at(other)==base+"/output/8");
    auto other_rebuilt=warm::load_module(base+"/output/8");
    assert(other_rebuilt && other_rebuilt!=rebuilt);
    assert(created.at(other)==created.at(other_rebuilt));
    auto plain=warm::load_module(base);assert(plain && plain!=rebuilt);
    assert(created.at(plain)==original && warm::rewritten.at(base)==original);
    assert(!warm::load_module(base+"/output/4",1));
    for(const auto &suffix:{"/output/0","/output/04","/output/3","/output/65536",
            "/output/42949672964","/output/-4","/output/4x","/output/4/4",
            "/output/","/vertex/1"}) {
        unsigned before=reads;assert(!warm::load_module(base+suffix));assert(reads==before);
    }
    assert(!warm::load_module("g123456789abcdef/output/4"));
    warm::modules.clear();stage=0;assert(!warm::load_module(base+"/output/4"));
    assert(warm::load_module(base,1));
    warm::modules.clear();stage=4;
    assert(!warm::load_module(base+"/output/1")); // No location0 output to rewrite.
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'warm.cpp').write_text(program)
            subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                            str(path / 'warm.cpp'), '-o', str(path / 'warm')], check=True)
            subprocess.run([str(path / 'warm')], check=True)


if __name__ == '__main__':
    unittest.main()
