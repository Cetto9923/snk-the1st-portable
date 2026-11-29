import pathlib
import shutil
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]


class CubeStorageViewTests(unittest.TestCase):
    def test_actual_descriptor_preserves_subresources_and_sampled_cube(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('                    view_t storage_view{};')
        end = source.index('                    if(capture_tone_metadata)', start)
        selection = source[start:end]
        program = r'''
#include <cassert>
#include <cstdint>
constexpr unsigned VK_DESCRIPTOR_TYPE_STORAGE_IMAGE=3;
constexpr unsigned VK_IMAGE_LAYOUT_GENERAL=1;
struct view_t {
    bool set_target=false,set_levels=false,set_layers=false,set_format=false;
    int target=0,base_level=0,nlevels=0,min_layer=0,nlayers=0,format=0;
};
struct Texture {struct {int target;} d;};
struct Registered {bool has_view=false;view_t view;};
struct Binding {unsigned type,flags;};
struct Info {int imageView=0;unsigned imageLayout=0;};
struct Image {
    Texture texture;view_t selected;bool selected_view=false,storage=false;
    int view(const view_t *v,bool attachment,bool is_storage){
        assert(!attachment);storage=is_storage;selected_view=v!=nullptr;
        selected=v?*v:view_t{};
        return v && v->set_target?v->target:texture.d.target;
    }
};
#define DESC_CALL(scope,expression) (expression)
Info descriptor(Image &im,const Texture &texture,const Registered &registered,Binding b){
    Info ii;
''' + selection + r'''
    return ii;
}
int main(){
    constexpr unsigned array_2d=(1u<<31)|(1u<<12)|(1u<<8);
    for(int target:{8,9}){
        Image image;image.texture.d.target=target;
        Registered registered;
        auto result=descriptor(image,image.texture,registered,{3,array_2d});
        assert(result.imageView==4 && result.imageLayout==1 && image.storage);
        assert(image.selected_view && image.selected.set_target);
        result=descriptor(image,image.texture,registered,{1,array_2d});
        assert(result.imageView==target && !image.selected_view && !image.storage);
        for(unsigned flags:{0u,(1u<<31)|(3u<<8),(1u<<31)|(1u<<8)}){
            result=descriptor(image,image.texture,registered,{3,flags});
            assert(result.imageView==target && !image.selected_view);
        }
        registered.has_view=true;
        registered.view={true,true,true,true,target,2,1,6,6,37};
        result=descriptor(image,image.texture,registered,{3,array_2d});
        assert(result.imageView==4 && image.selected.set_levels && image.selected.set_layers);
        assert(image.selected.base_level==2 && image.selected.nlevels==1);
        assert(image.selected.min_layer==6 && image.selected.nlayers==6);
        assert(image.selected.set_format && image.selected.format==37);
        assert(registered.view.target==target);
        result=descriptor(image,image.texture,registered,{1,array_2d});
        assert(result.imageView==target && image.selected.min_layer==6);
        registered.view.target=1;
        result=descriptor(image,image.texture,registered,{3,array_2d});
        assert(result.imageView==1);
    }
    Image image;image.texture.d.target=1;
    Registered registered;registered.has_view=true;
    registered.view.set_target=true;registered.view.target=8;
    assert(descriptor(image,image.texture,registered,{3,array_2d}).imageView==4);
    registered.has_view=false;
    for(int target:{0,1,2,3,4,5,6,7}){
        image.texture.d.target=target;
        assert(descriptor(image,image.texture,registered,{3,array_2d}).imageView==target);
        assert(!image.selected_view);
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            code = path / 'cube_storage.cpp'
            code.write_text(program)
            executable = path / 'cube_storage'
            result = subprocess.run([
                shutil.which('clang++') or 'c++', '-std=c++17',
                '-include', 'initializer_list', '-fsanitize=address,undefined',
                str(code), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
