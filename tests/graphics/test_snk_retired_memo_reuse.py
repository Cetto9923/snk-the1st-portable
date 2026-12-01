import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def block(source, signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class RetiredMemoReuseTests(unittest.TestCase):
    def test_actual_retirement_reuses_capacity_and_clears_old_bindings(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        definitions = '\n'.join(block(source, signature) + ';' for signature in (
            'struct RegisteredTexture{', 'struct MemoImage {', 'struct DescMemo{'))
        start = source.index('constexpr size_t desc_memo_spare_limit=')
        end = source.index('size_t desc_memo_local[', start)
        spare = source[start:end]
        drain = block(source, 'void memo_drain_retired()')
        start = source.index('        DescMemo dm{};')
        end = source.index('        dm.persistent=', start)
        rebuild = source[start:end]
        self.assertIn('desc_memo_spare.clear();', block(source, 'void destroy_slots()'))
        program = r'''
#include "nvn_obj.h"
#include <cassert>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>
using VkDescriptorSet=uint64_t;
using VkDescriptorSetLayout=uint64_t;
using VkPipelineLayout=uint64_t;
using VkBuffer=uint64_t;
using VkDeviceSize=uint64_t;
struct LayoutEntry {uint64_t layout;};
struct Image {};
''' + definitions + r'''
constexpr unsigned kMaxSlots=2;
std::unordered_map<uint64_t,DescMemo> desc_memo_retired[kMaxSlots];
''' + spare + drain + r'''
LayoutEntry layout{9};
struct Output {
    const LayoutEntry *entry=&layout;
    uint64_t set=42,pipeline_layout=17;
    std::vector<uint32_t> dynamic_offsets{256};
} out;
std::vector<MemoImage> desc_memo_images;
std::vector<DescMemo::Dyn> desc_memo_dyn;
std::vector<DescMemo::Texel> desc_memo_texel;
DescMemo rebuild_entry(){
    const struct { size_t elements; } counts{7};
''' + rebuild + r'''
    return dm;
}
int main(){
    DescMemo old{};
    old.entry=&layout;old.set=12;old.pipeline_layout=8;old.persistent=true;
    old.dynamic_offsets.assign(16,1);
    old.dyn.resize(12);old.dyn[0].generation=11;
    RegisteredTexture registered{};
    tex_t texture{};Image image{};
    for(unsigned i=0;i<3;++i)old.images.emplace_back(&texture,&image,&registered,7);
    old.texel.resize(2);
    old.stor.push_back({100,1024,3,256,11});
    old.tex_ids.push_back({8,reinterpret_cast<void*>(100)});
    old.checked_gen=123;
    auto *offset_storage=old.dynamic_offsets.data();auto *dyn_storage=old.dyn.data();
    const size_t stor_capacity=old.stor.capacity(),ids_capacity=old.tex_ids.capacity();
    desc_memo_retired[1].emplace(1,std::move(old));
    memo_drain_retired();
    assert(desc_memo_retired[1].empty() && desc_memo_spare.size()==1);
    assert(desc_memo_spare.back().dynamic_offsets.data()==offset_storage);
    desc_memo_dyn.push_back({1,3,512,true,0,0,0,22});
    auto fresh=rebuild_entry();
    assert(desc_memo_spare.empty());
    assert(fresh.entry==out.entry && fresh.set==42 && fresh.pipeline_layout==17);
    assert(fresh.dynamic_offsets==out.dynamic_offsets);
    assert(fresh.reserve==54);
    assert(fresh.dynamic_offsets.data()==offset_storage && fresh.dyn.data()==dyn_storage);
    assert(fresh.dyn.size()==1 && fresh.dyn[0].generation==22);
    assert(fresh.images.empty() && fresh.texel.empty());
    assert(fresh.stor.empty() && fresh.tex_ids.empty() && fresh.checked_gen==0);
    assert(fresh.stor.capacity()==stor_capacity && fresh.tex_ids.capacity()==ids_capacity);
    // Exhausted storage follows the normal construction path.
    auto allocated=rebuild_entry();
    assert(allocated.set==42 && allocated.dyn[0].generation==22);
    assert(allocated.checked_gen==0 && allocated.stor.empty());
    // Both the per-present drain and retained-record count stay bounded.
    for(unsigned i=0;i<800;++i)desc_memo_retired[0].emplace(i,DescMemo{});
    memo_drain_retired();
    assert(desc_memo_retired[0].size()==288 && desc_memo_spare.size()==512);
    memo_drain_retired();
    assert(desc_memo_retired[0].empty() && desc_memo_spare.size()==512);
    for(unsigned i=0;i<800;++i)desc_memo_retired[1].emplace(i,DescMemo{});
    memo_drain_retired();memo_drain_retired();
    assert(desc_memo_retired[1].empty() && desc_memo_spare.size()==512);
    for(unsigned i=0;i<512;++i){
        fresh=rebuild_entry();
        assert(fresh.set==42 && fresh.dynamic_offsets==out.dynamic_offsets);
        assert(fresh.dyn.size()==1 && fresh.dyn[0].generation==22);
        assert(fresh.stor.empty() && fresh.tex_ids.empty() && fresh.checked_gen==0);
    }
    assert(desc_memo_spare.empty());
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'retired_memo.cpp').write_text(program)
            executable = path / 'retired_memo'
            built = subprocess.run([
                'clang++', '-std=c++17', '-fsanitize=address,undefined',
                '-I', str(ROOT / 'src/graphics/nvn_vulkan/nvn'),
                str(path / 'retired_memo.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
