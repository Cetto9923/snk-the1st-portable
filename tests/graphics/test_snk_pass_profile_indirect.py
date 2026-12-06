import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


def extract(source, signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class PassProfileIndirectTests(unittest.TestCase):
    def test_indirect_groups_are_unknown_without_cpu_fallback(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        function = extract(
            source,
            'int pass_prof_compute_begin(VkCommandBuffer cmd,const p_dispatch &p){',
        )
        program = r'''
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
using VkCommandBuffer=int;
struct p_dispatch {int32_t x,y,z;uint64_t caller,ind;};
struct Shader {std::string key;};
static Shader shader;const char *snk_grass_compute_key="grass";
static struct {Shader *shader[6]={};} state;
static bool pass_prof_grass_only=false;
struct PassRec {
    uint32_t q0=0,q1=0,w=0,h=0,att=0,fmt=0,draws0=0,draws1=0,x=0,y=0,z=0;
    bool compute=false;std::string first,last;
};
struct Slot {std::vector<PassRec> prof_recs;};
static Slot slots[4];static unsigned slot_index=0;
static int pass_prof_reserve(VkCommandBuffer){
    slots[slot_index].prof_recs.emplace_back();
    return 0;
}
''' + function + r'''
static void check_dispatch(int x,int y,int z,uint64_t indirect,uint32_t expected_x){
    slots[slot_index].prof_recs.clear();
    state.shader[5]=&shader;shader.key="compute";
    p_dispatch dispatch{x,y,z,0,indirect};
    assert(pass_prof_compute_begin(0,dispatch)==0);
    const PassRec &record=slots[slot_index].prof_recs[0];
    assert(record.compute && record.first=="compute");
    assert(record.x==expected_x);
    if(indirect)assert(record.y==UINT32_MAX && record.z==UINT32_MAX);
    else assert(record.y==uint32_t(y) && record.z==uint32_t(z));
}
int main(){
    check_dispatch(8,4,2,0,8);
    check_dispatch(0,0,0,0x1100,UINT32_MAX);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source_path = pathlib.Path(directory) / 'pass_profile_indirect.cpp'
            source_path.write_text(program)
            executable = source_path.with_suffix('')
            compiled = subprocess.run(
                ['clang++', '-std=c++17', '-fsanitize=address,undefined',
                 str(source_path), '-o', str(executable)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)

        self.assertNotIn(
            'provenance_file || pass_prof_enabled || g_ui_moff',
            source,
        )
        self.assertNotIn(
            '!provenance_file && !pass_prof_enabled && g_ui_moff',
            source,
        )
        self.assertNotIn(
            'provenance_file || pass_prof_enabled || draw_detail',
            source,
        )


if __name__ == '__main__':
    unittest.main()
