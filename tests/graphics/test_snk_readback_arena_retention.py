import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class ReadbackArenaRetentionTests(unittest.TestCase):
    def test_actual_slot_keeps_large_readback_chunks_reusable(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('struct Arena {')
        fields = source[start:source.index('    ArenaChunk make(', start)]
        start = source.index('    Buffer alloc(size_t n){', start)
        allocate = source[start:source.index('    // reset() keeps', start)]
        slot_arenas = re.search(r'Arena stream,readback(?:\{[^}]+\})?;', source).group()
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>
using VkDeviceSize=uint64_t;
constexpr VkDeviceSize arena_chunk_bytes=4ull<<20,arena_alignment=256;
static void need(bool p,const char*) {assert(p);}
struct ArenaChunk {
    uint64_t size=0,used=0,buffer=0,memory=0,allocation_size=0,generation=0;
    uint8_t *mapped=nullptr;bool coherent=true;
};
struct Buffer {
    uint64_t buffer=0,memory=0,offset=0,size=0,allocation_size=0,generation=0;
    uint8_t *mapped=nullptr;bool coherent=true;
};
std::vector<std::unique_ptr<uint8_t[]>> allocations;
''' + fields + r'''
    ArenaChunk make(VkDeviceSize bytes) {
        allocations.push_back(std::make_unique<uint8_t[]>(bytes));
        ArenaChunk chunk;chunk.size=chunk.allocation_size=bytes;
        chunk.buffer=chunk.memory=chunk.generation=allocations.size();
        chunk.mapped=allocations.back().get();return chunk;
    }
''' + allocate + r'''
};
struct Slot {''' + slot_arenas + r'''};
int main() {
    Slot slot;
    assert(slot.stream.chunk_bytes==4ull<<20);
    assert(slot.readback.chunk_bytes==32ull<<20);
    auto stream=slot.stream.alloc(1024),readback=slot.readback.alloc(1024);
    assert(stream.allocation_size==4ull<<20 && readback.allocation_size==32ull<<20);
    auto next=slot.readback.alloc(16ull<<20);
    assert(next.buffer==readback.buffer && next.offset==1024);
    assert(next.generation==readback.generation);
    auto large=slot.stream.alloc((33ull<<20)+1);
    assert(large.allocation_size==((33ull<<20)+256));
    assert(large.generation!=stream.generation && large.offset==0);
    slot=Slot{};
    assert(slot.stream.chunk_bytes==4ull<<20 && slot.readback.chunk_bytes==32ull<<20);
    slot.stream.split_large_stream_chunks=true;
    auto normal_first=slot.stream.alloc(1024);
    auto dedicated=slot.stream.alloc(7ull<<20);
    auto normal_next=slot.stream.alloc(1024);
    assert(dedicated.buffer!=normal_first.buffer && dedicated.offset==0);
    assert(normal_next.buffer==normal_first.buffer && normal_next.offset==1024);
    auto large_first_again=slot.stream.alloc(8ull<<20);
    auto normal_last=slot.stream.alloc(1024);
    assert(large_first_again.buffer!=dedicated.buffer);
    assert(normal_last.buffer==normal_first.buffer && normal_last.offset==2048);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'chunks.cpp'
            code.write_text(program)
            executable = path / 'chunks'
            subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                            str(code), '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)

    def test_actual_trim_preserves_guarded_oversized_chunks(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('    template<class Protected> void trim(Protected protect,')
        end = source.index('    static void destroy(ArenaChunk', start)
        trim = source[start:end]
        start_constant = source.index('#ifdef __ANDROID__\nconstexpr VkDeviceSize arena_chunk_bytes=')
        end_constant = source.index('#endif', start_constant) + len('#endif')
        constants = source[start_constant:end_constant]
        start = source.index('        const auto stream_before=s.stream.chunks.size();')
        end = source.index('        if(texel_memo_enabled', start)
        recording_trim = source[start:end]
        declarations_start = source.index('unsigned stream_keep_chunks=')
        declarations_end = source.index('bool owned_pool_enabled=', declarations_start)
        declarations = source[declarations_start:declarations_end]
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>
using VkDeviceSize=uint64_t;
''' + constants + r'''
#ifdef __ANDROID__
static_assert(arena_chunk_bytes==4ull<<20);
#else
static_assert(arena_chunk_bytes==32ull<<20);
#endif
using VkBuffer=unsigned;
struct ArenaChunk {
    uint64_t size=0;
    unsigned buffer=0;
    uint64_t allocation_size=size,used=0,generation=0;
};
uint64_t next_buffer_generation=0;
std::vector<unsigned> destroyed;
bool recycle_readback_chunk(const ArenaChunk &chunk);
struct Arena {
    VkDeviceSize chunk_bytes=arena_chunk_bytes;
    std::vector<ArenaChunk> chunks;
    size_t current=0,keep_chunks=3;
    unsigned stream_reuse_mode=0;
    bool split_large_stream_chunks=false,reuse_readback_chunks=false;
    uint64_t *profile_allocations=nullptr,*profile_large_allocations=nullptr;
    static void destroy(ArenaChunk &chunk){destroyed.push_back(chunk.buffer);}
''' + trim + r'''
};
struct Slot {struct XRange {VkBuffer buffer;};Arena stream,readback;std::vector<XRange> guard;};
''' + declarations + r'''
bool memory_profile_counts=true, ab_disabled=false;
bool ab_off(const char *){return ab_disabled;}
void begin_recording(Slot &s){
''' + recording_trim + r'''
}
int main(){
    Slot slot;
    slot.readback.chunks={{arena_chunk_bytes,1},{arena_chunk_bytes+4096,2},
                         {arena_chunk_bytes,3},{arena_chunk_bytes+8192,4}};
    slot.guard={{2}};
    begin_recording(slot);
    assert((destroyed==std::vector<unsigned>{3,4}));
    assert(slot.readback.chunks.size()==2 && slot.readback.chunks[1].buffer==2);
    for(unsigned i=0;i<1000;++i)begin_recording(slot);
    assert(destroyed.size()==2 && slot.readback.chunks.size()==2);
    slot.guard.clear();begin_recording(slot);
    assert(destroyed.back()==2 && slot.readback.chunks.size()==1);
    slot.readback.chunks.insert(slot.readback.chunks.end(),{
        {arena_chunk_bytes,5},{arena_chunk_bytes,6},{arena_chunk_bytes+4096,7}});
    slot.guard={{1},{7}};readback_keep_chunks=2;
    begin_recording(slot);
    assert(slot.readback.chunks.size()==4 && destroyed.size()==3);
    slot.guard.clear();begin_recording(slot);
    assert((destroyed==std::vector<unsigned>{3,4,2,6,7}));
    assert(slot.readback.chunks.size()==2);
    readback_keep_chunks=1;begin_recording(slot);
    assert(destroyed.back()==5 && slot.readback.chunks.size()==1);
    for(unsigned i=1;i<=9;++i)slot.stream.chunks.push_back({arena_chunk_bytes,10+i});
    slot.stream.chunks.push_back({arena_chunk_bytes+4096,20});
    stream_keep_chunks=8;begin_recording(slot);
    assert(slot.stream.chunks.size()==8 && destroyed.back()==20);
    assert(slot_arena_churn.stream_trimmed==2 && slot_arena_churn.readback_trimmed==6);
    assert(slot.stream.profile_allocations==&slot_arena_churn.stream_allocated);
    stream_keep_chunks=3;begin_recording(slot);
    assert(slot.stream.chunks.size()==3 && slot_arena_churn.stream_trimmed==7);
    constexpr VkDeviceSize mib=1ull<<20;
    {
        slot.stream.chunk_bytes=4*mib;
        slot.stream.chunks={{4*mib,21},{4*mib,22},{4*mib,23}};
        slot.stream.chunks.push_back({10*mib,30});
        slot.stream.chunks.push_back({11*mib,31});
        slot.stream.chunks.push_back({33*mib,32});
        stream_chunk_pool_mode=1;begin_recording(slot);
        assert(slot.stream.chunks.size()==3 && slot.stream.stream_reuse_mode==1);
        assert(destroyed.back()==32 && stream_pool_bytes==21*mib);
        assert(take_stream_chunk(12*mib).buffer==0 && stream_pool_bytes==21*mib);
        ArenaChunk returned=take_stream_chunk(10*mib);
        assert(returned.buffer==30 && returned.generation==1 && returned.used==0);
        assert(stream_pool_bytes==11*mib && slot_arena_churn.stream_pool_hits==1);
        for(unsigned i=0;i<20;++i)slot.stream.chunks.push_back({8*mib,40+i});
        begin_recording(slot);
        assert(stream_pool_bytes<=stream_pool_budget && retired_stream_chunks.size()<=stream_pool_limit);
        assert(retired_stream_chunks.back().buffer==59);
        release_stream_chunk_pool();
        assert(retired_stream_chunks.empty() && stream_pool_bytes==0);
        stream_chunk_pool_mode=2;
        slot.stream.chunks.insert(slot.stream.chunks.end(),{{4*mib,81},{4*mib,82}});
        begin_recording(slot);
        assert(slot.stream.chunks.size()==3 && slot.stream.stream_reuse_mode==2);
        assert(stream_pool_bytes==8*mib && retired_stream_chunks.size()==2);
        assert(take_stream_chunk(4*mib).buffer==81 && stream_pool_bytes==4*mib);
        release_stream_chunk_pool();
        assert(retired_stream_chunks.empty() && stream_pool_bytes==0);
    }
    {
        slot.readback.chunk_bytes=ordinary_readback_chunk;
        slot.readback.chunks={
            {ordinary_readback_chunk,90},{grass_large_readback,91},{ordinary_readback_chunk,92},
            {grass_large_readback+4096,93}};
        slot.guard={{91}};
        readback_chunk_pool_enabled=true;
        begin_recording(slot);
        assert(slot.readback.reuse_readback_chunks && slot.readback.chunks.size()==2);
        assert(retired_readback_chunks.size()==1 && readback_pool_bytes==ordinary_readback_chunk);
        assert(take_readback_chunk(grass_large_readback).buffer==0 && destroyed.back()==93);
        slot.guard.clear();begin_recording(slot);
        assert(retired_readback_chunks.size()==2 && readback_pool_bytes<=readback_pool_budget);
        assert(take_readback_chunk(grass_large_readback).buffer==91);
        assert(take_readback_chunk(ordinary_readback_chunk).buffer==92);
        assert(slot_arena_churn.readback_pool_hits==2 && readback_pool_bytes==0);
        assert(recycle_readback_chunk({grass_large_readback,94}));
        assert(recycle_readback_chunk({grass_large_readback,95}));
        assert(retired_readback_chunks.size()==1 && destroyed.back()==94);
        release_readback_chunk_pool();
        assert(retired_readback_chunks.empty() && readback_pool_bytes==0 && destroyed.back()==95);
        ab_disabled=true;
        slot.readback.chunks.push_back({grass_large_readback,96});
        begin_recording(slot);
        assert(!slot.readback.reuse_readback_chunks && destroyed.back()==96);
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'readback_retention.cpp'
            code.write_text(program)
            executable = path / 'readback_retention'
            result = subprocess.run([
                shutil.which('clang++') or 'c++', '-std=c++17',
                '-fsanitize=address,undefined', str(code), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            subprocess.run(['clang++', '-std=c++17', '-D__ANDROID__',
                            '-fsanitize=address,undefined', str(code), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            code.write_text(program.replace('return range.buffer==buffer;', 'return false;'))
            subprocess.run(['clang++', '-std=c++17', str(code), '-o', str(executable)], check=True)
            negative = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertNotEqual(negative.returncode, 0, 'unprotected GPU buffer was released')


if __name__ == '__main__':
    unittest.main()
