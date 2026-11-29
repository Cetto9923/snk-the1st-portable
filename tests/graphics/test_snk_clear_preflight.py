import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class ClearPreflightTests(unittest.TestCase):
    def test_actual_fold_preflight_and_partial_3d_slice_calculation(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('    if(fold_clear_slot>=0){')
        end = source.index('    p.width=plan.width;', start)
        preflight = source[start:end]
        first_image = source.index('Image &im=get_image(targets[slot],false);', start)
        self.assertLess(end, first_image)
        start = source.index('    const uint32_t clear_slices=')
        end = source.index('    bool preserve=', start)
        slices = source[start:end]
        program = r'''
#include "src/graphics/nvn_vulkan/engine/xbg_framebuffer.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
static void need(bool p,const char*) {assert(p);}
static unsigned image_marks=0;
static bool prepare(const xbg_framebuffer_extent &plan,
        const std::array<xbg_framebuffer_attachment,9> &extents,int fold_clear_slot,bool soft) {
''' + preflight + r'''
    ++image_marks;return true;
}
struct View {bool set_layers;uint32_t min_layer,nlayers;};
struct Image {struct {struct {unsigned target;} d;} source;uint32_t depth,layers;};
static bool partial(const Image &target_image,const View *target_view,uint32_t clear_level) {
''' + slices + r'''
    return partial_view;
}
int main() {
    std::array<xbg_framebuffer_attachment,9> extents{};
    extents[0]={1,64,64,1,32,0,1,0,32,1};
    extents[8]={1,64,64,1,1,0,1,0,1,1};
    xbg_framebuffer_extent plan{};uint32_t bad;
    assert(!xbg_framebuffer_plan_layered(extents.data(),9,1024,1024,&plan,&bad));
    assert(!prepare(plan,extents,0,true) && image_marks==0);
    assert(prepare(plan,extents,8,true) && image_marks==1);
    extents[8]={};
    assert(!xbg_framebuffer_plan_layered(extents.data(),9,1024,1024,&plan,&bad));
    assert(prepare(plan,extents,0,true) && image_marks==2);
    plan.width=32;assert(!prepare(plan,extents,0,true) && image_marks==2);
    Image volume{{{2}},16,1};
    assert(!partial(volume,nullptr,0));
    View view{true,4,3};assert(partial(volume,&view,0));
    view={true,0,8};assert(!partial(volume,&view,1));
    view={true,1,0};assert(partial(volume,&view,1));
    view={true,0,1};assert(!partial(volume,&view,4));
    Image array{{{3}},1,6};
    view={true,0,6};assert(!partial(array,&view,0));
    view={true,1,5};assert(partial(array,&view,0));
    view={true,0,0};assert(!partial(array,&view,0));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'clear.cpp').write_text(program)
            subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                            '-I', str(ROOT), str(path / 'clear.cpp'), '-x', 'c++',
                            str(ROOT / 'src/graphics/nvn_vulkan/engine/xbg_framebuffer.c'),
                            '-o', str(path / 'clear')], check=True)
            subprocess.run([str(path / 'clear')], check=True)


if __name__ == '__main__':
    unittest.main()
