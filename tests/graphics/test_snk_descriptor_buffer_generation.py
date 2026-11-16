import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class DescriptorBufferGenerationTests(unittest.TestCase):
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
