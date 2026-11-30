import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class OwnedBufferPoolTests(unittest.TestCase):
    def test_cold_initialization_reads_incoming_configuration(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('extern "C" int xbg_game_initialize(')
        end = source.index('#ifdef DM_COMPLETION_WAIT_SELFTEST', start)
        initialize = source[start:end] + 'return 0;}'
        program = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
struct xbg_game_config {
    size_t size;uint64_t physical,device,queue;
    const char *shader_directory;uint64_t fence_timeout_ns;
};
xbg_game_config cfg{};
std::recursive_mutex mutex;
bool initialized=false,memory_profile_counts=false,owned_pool_enabled=false;
unsigned stream_chunk_pool_mode=0;
bool stream_chunk_split_enabled=false;
unsigned stream_keep_chunks=3,readback_keep_chunks=1;
struct SlotArenaChurn {} slot_arena_churn;
void xbg_logf(const char*,...){}
''' + initialize + r'''
int main(int argc,char **argv){
    assert(argc==4 && cfg.shader_directory==nullptr);
    xbg_game_config incoming{sizeof(incoming),1,2,3,argv[1],1000000};
    char error[128];assert(xbg_game_initialize(&incoming,error,sizeof(error))==0);
    assert(owned_pool_enabled==bool(std::atoi(argv[2])));
    assert(readback_keep_chunks==unsigned(std::atoi(argv[3])));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'initialize.cpp'
            executable = path / 'initialize'
            code.write_text(program)
            result = subprocess.run([
                shutil.which('clang++') or 'c++', '-std=c++17',
                '-fsanitize=address,undefined', str(code), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            marker = path / 'gfx-owned-buffer-pool'
            marker.write_text('1')
            for value in (1, 0):
                if not value:
                    marker.rename(path / 'gfx-owned-buffer-pool.disabled')
                retention = path / 'gfx-readback-keep-chunks'
                for requested, expected in (('1', 1), ('2', 2), ('3', 3), ('0', 1), ('4', 1), ('bad', 1)):
                    retention.write_text(requested)
                    result = subprocess.run([str(executable), str(path / 'shaders'), str(value), str(expected)],
                                            capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                retention.rename(path / f'retention-disabled-{value}')
                result = subprocess.run([str(executable), str(path / 'shaders'), str(value), '1'],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_actual_pool_waits_for_last_owner_and_bounds_memory(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('bool owned_pool_enabled=false;')
        end = source.index('// Diagnostic only:', start)
        pool = source[start:end]
        self.assertIn('destroy_slots();owned_pool_enabled=false;owned_pool_release();', source)
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>
using VkDeviceSize=uint64_t;
struct ArenaChunk {
    uint64_t buffer=0,memory=0;
    uint8_t *mapped=nullptr;
    uint64_t size=0,allocation_size=0;
    bool coherent=true;
    uint64_t generation=0;
};
struct Buffer {
    uint64_t buffer,memory,offset;size_t size;void *mapped;bool coherent;
    uint64_t allocation_size,generation;
};
uint64_t next_buffer_generation=0,next_handle=0,created=0,destroyed=0;
std::unordered_map<uint64_t,std::unique_ptr<uint8_t[]>> allocations;
struct Arena {
    ArenaChunk make(size_t bytes){
        auto handle=++next_handle;auto memory=std::make_unique<uint8_t[]>(bytes);
        ArenaChunk chunk{handle,handle,memory.get(),bytes,(bytes+16383)&~uint64_t(16383),true,++next_buffer_generation};
        allocations.emplace(handle,std::move(memory));++created;return chunk;
    }
    static void destroy(ArenaChunk &chunk){
        assert(allocations.erase(chunk.buffer)==1);++destroyed;chunk={};
    }
};
''' + pool + r'''
int main(){
    {
        OwnedIndirectBuffer buffer(1280);
        assert(buffer.view.generation==buffer.chunk.generation && owned_pool.empty());
    }
    assert(created==destroyed && allocations.empty());
    owned_pool_enabled=true;
    auto producer=std::make_shared<OwnedIndirectBuffer>(1280);
    auto old_handle=producer->view.buffer,old_generation=producer->view.generation;
    std::memset(producer->view.mapped,0x31,1280);
    std::vector<std::shared_ptr<OwnedIndirectBuffer>> gpu_readers{producer};
    producer.reset();assert(owned_pool.empty());
    auto other=std::make_shared<OwnedIndirectBuffer>(1280);
    assert(other->view.buffer!=old_handle);
    std::memset(other->view.mapped,0x42,1280);
    assert(static_cast<uint8_t*>(gpu_readers[0]->view.mapped)[0]==0x31);
    gpu_readers.clear();assert(owned_pool.size()==1);
    auto reused=std::make_shared<OwnedIndirectBuffer>(1280);
    assert(reused->view.buffer==old_handle && reused->view.generation>old_generation);
    assert(reused->view.generation==reused->chunk.generation && owned_pool.empty());
    other.reset();reused.reset();assert(owned_pool.size()==2 && owned_pool_hits==1);
    {
        OwnedIndirectBuffer different_size(1284);
        assert(different_size.view.buffer!=old_handle);
    }
    owned_pool_release();assert(owned_pool_bytes==0 && allocations.empty());
    // Count limit applies even when each allocation consumes a single page.
    std::vector<std::shared_ptr<OwnedIndirectBuffer>> buffers;
    for(unsigned i=0;i<owned_pool_limit+72;++i)buffers.push_back(std::make_shared<OwnedIndirectBuffer>(1280));
    const auto latest_released=buffers.back()->view.buffer;
    for(auto &buffer:buffers)buffer.reset();
    buffers.clear();assert(owned_pool.size()==owned_pool_limit);
    assert(std::any_of(owned_pool.begin(),owned_pool.end(),[&](const ArenaChunk &chunk){return chunk.buffer==latest_released;}));
    assert(owned_pool_bytes<=owned_pool_budget);
    owned_pool_release();assert(allocations.empty());
    // Physical allocation sizes, including alignment, count toward the budget.
    for(unsigned i=0;i<20;++i)buffers.push_back(std::make_shared<OwnedIndirectBuffer>(1u<<20));
    buffers.clear();assert(owned_pool_bytes==owned_pool_budget && owned_pool.size()==16);
    const auto count=owned_pool.size();
    {OwnedIndirectBuffer too_large((1u<<20)+1);}
    assert(owned_pool.size()==count && owned_pool_bytes==owned_pool_budget);
    auto live=std::make_shared<OwnedIndirectBuffer>(1280);
    owned_pool_enabled=false;owned_pool_release();
    assert(allocations.size()==1 && owned_pool.empty());
    live.reset();assert(allocations.empty() && created==destroyed && owned_pool_bytes==0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'owned_pool.cpp'
            code.write_text(program)
            executable = path / 'owned_pool'
            result = subprocess.run([
                shutil.which('clang++') or 'c++', '-std=c++17',
                '-fsanitize=address,undefined', str(code), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
