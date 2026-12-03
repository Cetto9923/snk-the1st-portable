import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class ComputeWarmTests(unittest.TestCase):
    def test_real_compute_replay_checks_stage_identity_flags_and_failure(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        reader = source[source.index('struct Reader{'):source.index('\nVkPipelineLayout make_layout(', source.index('struct Reader{'))]
        begin = source.index('bool build_compute(const Rec &rec,Reader &r,VkPipelineLayout layout)')
        end = source.index('\nbool build(const Rec &rec)', begin)
        function = source[begin:end]
        program = r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
using VkPipelineLayout=int;using VkPipeline=int;using VkShaderStageFlagBits=int;using VkResult=int;
const int VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO=1,VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO=2;
const int VK_SHADER_STAGE_COMPUTE_BIT=32,VK_NULL_HANDLE=0,VK_SUCCESS=0;
struct Stage{int sType=0,flags=0,stage=0,module=0;const char *pName=nullptr;};
struct VkComputePipelineCreateInfo{int sType=0,layout=0,flags=0;Stage stage;};
struct Rec{std::vector<std::string> keys;std::vector<uint32_t> words;};
struct xbg_shader_header{uint32_t magic,version,stage;};
using IntegerBufferFormats=std::vector<int>;using TypedStorageFormats=std::vector<int>;using VertexInputFormats=std::vector<int>;
struct{int device=0;}cfg;int pipeline_cache=0;std::atomic<bool> memory_constrained{false};
std::atomic<int> compiled{0};const uint64_t compile_ns=1000;std::mutex mu;std::map<std::string,int> ready;
int stage=5,creations=0,destroyed=0,result=0;
uint64_t fnv(const std::string &){return 0x200000001ULL;}
bool xbg_shader_identity(const std::string &key,std::string &base,IntegerBufferFormats&,TypedStorageFormats*,VertexInputFormats*,TypedStorageFormats*){base=key;return key.size()==16;}
bool read_shader_bundle(const std::string&,std::vector<uint8_t>&b,void*){xbg_shader_header h{0x31534758,1,uint32_t(stage)};b.resize(sizeof(h));memcpy(b.data(),&h,sizeof(h));return true;}
int load_module(const std::string&){return 9;}
uint64_t timing_clock(){return 0;}
int create_compute_pipeline_resilient(int,int,int,const VkComputePipelineCreateInfo *i,void*,int *p){assert(i->stage.module==9);++creations;*p=7;return result;}
void vkDestroyPipeline(int,int,void*){++destroyed;}
void xbg_logf(const char*,...){}
''' + reader + '\n' + function + r'''
int main(){
 Rec rec{{"0123456789abcdef"},{0,0,32,1,2}};
 auto run=[&]{Reader r{rec.words.data(),rec.words.size()};return build_compute(rec,r,1);};
 assert(run() && creations==1 && ready.size()==1);
 assert(run() && creations==2 && destroyed==1); // duplicate pipeline is destroyed
 rec.words[2]=1;assert(!run() && creations==2);rec.words[2]=32;
 rec.words[3]=2;assert(!run() && creations==2);rec.words[3]=1;
 rec.words.push_back(0);assert(!run() && creations==2);rec.words.pop_back();
 rec.words[0]=1;assert(!run() && creations==2);rec.words[0]=0;
 stage=4;assert(!run() && creations==2);stage=5;
 result=-1;assert(!run() && creations==3 && destroyed==2);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'test.cpp').write_text(program)
            subprocess.run(['c++', '-std=c++17', '-pthread', str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)


if __name__ == '__main__':
    unittest.main()
