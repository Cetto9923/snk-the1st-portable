import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class DescriptorBufferGenerationTests(unittest.TestCase):
    def test_identical_buffer_rebind_keeps_driver_table_generation(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        begin = source.index('            auto &bound=(h.op==OP_BIND_UBO?')
        end = source.index('            if(scene_rt_dump_enabled)', begin)
        binding = source[begin:end]
        program = r'''
#include <cassert>
#include <cstdint>
struct Range {uint64_t address=0,size=0;};
struct {Range ub[6][16],sb[6][16];} state;
uint64_t buf_gen[6]{};
constexpr int OP_BIND_UBO=1,OP_BIND_SSBO=2;
void bind(int operation,int stage,int index,uint64_t address,uint64_t size) {
    struct {int op;} h{operation};
    struct {int stage,index;uint64_t addr,size;} a{stage,index,address,size};
''' + binding + r'''
}
int main() {
    for(int stage=0;stage<6;++stage) {
        for(int index=0;index<16;++index) {
            for(int operation:{OP_BIND_UBO,OP_BIND_SSBO}) {
                uint64_t before=buf_gen[stage];
                bind(operation,stage,index,1000+index,64);
                assert(buf_gen[stage]==before+1);
                for(int repeat=0;repeat<100;++repeat)
                    bind(operation,stage,index,1000+index,64);
                assert(buf_gen[stage]==before+1);
                bind(operation,stage,index,1000+index,128);
                assert(buf_gen[stage]==before+2);
                bind(operation,stage,index,2000+index,128);
                assert(buf_gen[stage]==before+3);
                bind(operation,stage,index,0,0);
                assert(buf_gen[stage]==before+4);
                bind(operation,stage,index,0,0);
                assert(buf_gen[stage]==before+4);
                const Range &bound=(operation==OP_BIND_UBO?state.ub:state.sb)[stage][index];
                assert(bound.address==0 && bound.size==0);
            }
        }
        assert(buf_gen[stage]==128);
    }
}
'''
        program = '#include <initializer_list>\n' + program
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'binding.cpp').write_text(program)
            executable = path / 'binding'
            built = subprocess.run([
                'clang++', '-std=c++17', '-fsanitize=address,undefined',
                str(path / 'binding.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_reused_handles_invalidate_actual_descriptor_memo_checks(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('struct Buffer {')
        end = source.index('    VkMappedMemoryRange cache_range()', start)
        buffer = source[start:end] + '};'
        support = source[source.index('if(!blk.same_allocation('):]
        support = support[:support.index('{')]
        uniform = source[source.index('if(fi>=fresh.size()'):]
        uniform = uniform[:uniform.index('{')]
        storage = source[source.index('if(!b.same_allocation(st.buffer'):]
        storage = storage[:storage.index('{')]
        # Check both the allocation producers and memo capture, so replacing
        # an object propagates its identity through the normal entry points.
        for fragment in (
            'c.generation=++next_buffer_generation;',
            'b.generation=c.generation;return b;',
            'chunk.allocation_size,chunk.generation};',
            'v.generation=++next_buffer_generation;',
            'out.generation=pick->generation;return true;',
            'st.second->offset,st.second->generation});',
            'uint8_t(b.source==XBG_SOURCE_DRIVER0?0:1),buffer->generation});',
        ):
            self.assertIn(fragment, source)
        program = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
using VkBuffer=uint64_t;
using VkDeviceMemory=uint64_t;
using VkDeviceSize=uint64_t;
''' + buffer + r'''
static bool support_valid(const Buffer &blk,uint64_t handle,uint64_t generation) {
    struct {uint64_t buffer,generation;} d{handle,generation};
    ''' + support + r'''return false;return true;
}
static bool uniform_valid(const Buffer &buffer,uint64_t handle,uint64_t generation) {
    struct {uint64_t order,buffer,generation;} d{9,handle,generation};
    std::vector<std::pair<uint64_t,Buffer>> fresh{{9,buffer}};size_t fi=0;
    ''' + uniform + r'''return false;return true;
}
static bool storage_valid(const Buffer &b,uint64_t handle,uint64_t generation,uint64_t offset) {
    struct {uint64_t buffer,generation,offset;} st{handle,generation,offset};
    ''' + storage + r'''return false;return true;
}
int main() {
    Buffer old;old.buffer=23;old.memory=31;old.generation=1;old.offset=256;
    Buffer reused=old;reused.generation=2;
    Buffer other=old;other.buffer=24;
    for(const Buffer &current:{old,reused,other}) {
        const bool valid=current.buffer==old.buffer && current.generation==old.generation;
        assert(support_valid(current,old.buffer,old.generation)==valid);
        assert(uniform_valid(current,old.buffer,old.generation)==valid);
        assert(storage_valid(current,old.buffer,old.generation,old.offset)==valid);
        Buffer moved=current;moved.offset+=256;
        assert(uniform_valid(moved,old.buffer,old.generation)==valid);
        assert(!storage_valid(moved,old.buffer,old.generation,old.offset));
    }
    for(uint64_t generation=2;generation<10000;++generation) {
        reused.generation=generation;
        assert(!support_valid(reused,old.buffer,old.generation));
        assert(!uniform_valid(reused,old.buffer,old.generation));
        assert(!storage_valid(reused,old.buffer,old.generation,old.offset));
        assert(storage_valid(reused,reused.buffer,generation,reused.offset));
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'generation.cpp').write_text(program)
            executable = path / 'generation'
            built = subprocess.run([
                'clang++', '-std=c++17', '-fsanitize=address,undefined',
                str(path / 'generation.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
