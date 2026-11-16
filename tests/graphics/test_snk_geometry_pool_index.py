import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENGINE = ROOT / 'src/graphics/nvn_vulkan/engine'


class GeometryPoolIndexTests(unittest.TestCase):
    def test_actual_cache_overlap_reuse_flush_and_retired_buffers(self):
        source = (ENGINE / 'xbg_game.cpp').read_text()
        start = source.index('namespace vcache {\nbool enabled=')
        end = source.index('// Read-only storage versions', start)
        cache = source[start:end]
        program = r'''
#include "xbg_writeback_policy.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <unordered_map>
#include <vector>
using VkDeviceSize=uint64_t;
struct Buffer {void *mapped=nullptr;size_t size=0;void flush(){}};
struct ArenaChunk {uint8_t *mapped=nullptr;};
struct Arena {
    std::vector<ArenaChunk> chunks;
    size_t current=0;uint64_t used_total=0,peak=0;
    Buffer alloc(size_t bytes){
        auto memory=new uint8_t[bytes];chunks.push_back({memory});
        used_total+=bytes;peak=std::max(peak,used_total);
        return {memory,bytes};
    }
    static void destroy(ArenaChunk &chunk){delete[] chunk.mapped;chunk.mapped=nullptr;}
};
namespace wtrack {
struct Region {std::atomic<uint64_t> begin{0},end{0};};
std::atomic<unsigned> nregions{0};Region regions[1];
}
std::vector<std::function<void()>> retired;
void retire_handle(std::function<void()> callback){retired.push_back(std::move(callback));}
uint64_t slot_serial=100,stamp=1;
bool tracked=true,changed=false;
int nvn_dirty_since(const void*,size_t,uint64_t){return changed;}
int nvn_dirty_tracked(const void*,size_t){return tracked;}
void nvn_dirty_protect(const void*,size_t){}
uint64_t nvn_dirty_now(){return stamp;}
''' + cache + r'''
void verify_index(){
    assert(vcache::map.size()==vcache::ranges.size());
    for(const auto &item:vcache::map){
        assert(vcache::ranges.count(item.first)==1);
        assert(item.first.second<=vcache::longest_range);
    }
}
int main(){
    using Key=std::pair<uint64_t,uint64_t>;
    std::set<Key> expected;
    auto add=[&](uint64_t address,uint64_t bytes){
        vcache::entry(address,bytes);expected.insert({address,bytes});
    };
    auto drop=[&](uint64_t address,uint64_t bytes){
        vcache::drop_pool(address,bytes);
        for(auto it=expected.begin();it!=expected.end();){
            if(xbg_wb_overlaps(address,bytes,it->first,it->second))it=expected.erase(it);
            else ++it;
        }
        assert(vcache::ranges==expected);verify_index();
    };
    // A pool can overlap a range beginning before the pool, including a
    // longer predecessor hidden behind shorter, disjoint entries.
    add(1000,8000);add(4000,256);add(5000,256);add(5000,512);
    add(8000,256);add(9000,256);add(9000,256);
    drop(6000,2000);
    assert(!vcache::map.count({1000,8000}));
    assert(vcache::map.count({8000,256}));
    drop(8000,256);drop(9000,1);drop(0,1);
    add(0,512);drop(0,1);
    add(UINT64_MAX-4096,1024);drop(UINT64_MAX-3500,512);
    // Randomized operations compare the real index with a full overlap scan.
    std::mt19937 random(173);
    for(unsigned i=0;i<4000;++i)add(random()%1000000,256+random()%8192);
    for(unsigned i=0;i<500;++i){
        add(random()%1000000,256+random()%8192);
        drop(random()%1000000,1+random()%4096);
    }
    vcache::release();expected.clear();verify_index();assert(vcache::longest_range==0);
    // Actual lookups populate the index on the non-caching fallback too.
    Buffer output;tracked=false;
    assert(!vcache::lookup(10000,1024,output));verify_index();
    assert(vcache::map.at({10000,1024}).state==vcache::UNTRACKED);
    vcache::drop_pool(10000,1024);assert(vcache::map.empty());
    tracked=true;
    std::vector<uint8_t> memory(4096,0x31);
    const uint64_t address=uint64_t(memory.data());
    assert(vcache::lookup(address,1024,output));Buffer old=output;
    assert(std::memcmp(old.mapped,memory.data(),1024)==0);
    changed=true;memory[0]=0x42;++stamp;
    assert(!vcache::lookup(address,1024,output));
    vcache::drop_pool(address,1024);verify_index();
    changed=false;
    assert(vcache::lookup(address,1024,output));
    assert(output.mapped!=old.mapped && static_cast<uint8_t*>(old.mapped)[0]==0x31);
    assert(static_cast<uint8_t*>(output.mapped)[0]==0x42);
    // A budget flush clears both indices. GPU readers keep their arena until
    // the existing retirement callback runs, including an already-dropped key.
    vcache::arena.used_total=vcache::budget;
    assert(vcache::lookup(address+2048,1024,output));verify_index();
    assert(vcache::ranges.size()==1 && !vcache::map.count({address,1024}));
    assert(static_cast<uint8_t*>(old.mapped)[0]==0x31);
    assert(retired.size()==1);
    for(auto &callback:retired)callback();retired.clear();
    vcache::release();verify_index();assert(vcache::longest_range==0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            temporary = pathlib.Path(directory)
            cpp = temporary / 'geometry_pool_index.cpp'
            executable = temporary / 'geometry_pool_index'
            cpp.write_text(program)
            subprocess.run([shutil.which('clang++') or 'c++', '-std=c++17',
                            '-fsanitize=address,undefined', '-I', str(ENGINE),
                            str(cpp), '-o', str(executable)], check=True, capture_output=True)
            subprocess.run([str(executable)], check=True, capture_output=True)


if __name__ == '__main__':
    unittest.main()
