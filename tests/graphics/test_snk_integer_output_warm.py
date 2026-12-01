import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

from test_snk_integer_outputs import shader_words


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
struct {int device;struct {bool shaderStorageImageExtendedFormats;} enabled_core;} cfg;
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
using IntegerBufferFormats=std::vector<std::pair<uint32_t,uint32_t>>;
constexpr uint32_t VK_FORMAT_R16_UINT=70,VK_FORMAT_R32_UINT=98;
namespace xbg_integer_buffer_detail {
struct Instruction {size_t at;uint16_t op,count;};
struct Analysis {std::vector<Instruction> instructions;};
static bool parse(const std::vector<uint32_t>&,Analysis&) {return false;}
static bool type(const std::vector<uint32_t>&,const Analysis&,uint32_t,uint16_t,size_t&) {return false;}
}
static int xbg_spirv_integer_buffer_rewrite(std::vector<uint32_t>&,uint32_t) {return 0;}
static bool narrow_rewrite(std::vector<uint32_t>&,uint32_t,const char*,const char*) {return false;}
static bool position_precise=true;
static size_t xbg_spirv_precise(std::vector<uint32_t>&) {return 0;}
static int shader_reuse=0;
static uint64_t shaders_reused=0,shader_reuse_mismatches=0;
static bool ab_off(const char*) {return false;}
using TypedStorageFormats=std::vector<std::pair<uint32_t,uint32_t>>;
using VertexInputFormats=TypedStorageFormats;
static const std::string snk_grass_compute_key;
static bool snk_grass_arguments_audited(const std::vector<uint32_t>&) {return false;}
static void validate_capabilities(const std::vector<uint32_t>&,uint32_t) {}
struct XbgTypedStorageRequest {uint32_t binding,format;};
static int xbg_typed_storage_declare(std::vector<uint32_t>&,const std::vector<XbgTypedStorageRequest>&,size_t&,int&,std::vector<uint32_t>&,bool) {return 0;}
static int xbg_spirv_linear_sample(std::vector<uint32_t>&,const std::vector<uint32_t>&) {return 0;}
static uint32_t xbg_spirv_image_format(uint32_t format) {return format;}
static int xbg_spirv_vertex_input(std::vector<uint32_t>&,const VertexInputFormats&) {return 0;}
static bool xbg_shader_identity(const std::string &identity,std::string &base,
        IntegerBufferFormats &integer,TypedStorageFormats *typed,VertexInputFormats *vertex,
        TypedStorageFormats *linear) {
    if(identity.size()!=16 || identity.find_first_not_of("0123456789abcdef")!=std::string::npos)return false;
    base=identity;integer.clear();if(typed)typed->clear();if(vertex)vertex->clear();if(linear)linear->clear();return true;
}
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
bool take_rewritten(const std::string&,const std::vector<uint32_t>&,std::vector<uint32_t>&) {return false;}
void reject_reuse() {assert(false);}
void retain_rewritten(const std::string &key,std::vector<uint32_t> input,const std::vector<uint32_t> &output) {
    assert(key==base);rewritten[key]=input;
    assert(input==output);
}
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
