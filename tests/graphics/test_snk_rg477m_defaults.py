import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def marker_block(source, marker):
    location = source.index('"/' + marker + '"')
    begin = source.rfind('{FILE *', 0, location)
    end = begin + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[begin:end]


class Rg477mDefaultsTests(unittest.TestCase):
    def test_actual_defaults_vendor_gate_and_explicit_marker_precedence(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        begin = source.index('    const char *rg_profile_env=')
        end = source.index('\n', source.index('const bool rg_profile=', begin))
        profile = source[begin:end]
        location = source.index('"/gfx-defer-events"')
        begin = source.rfind('FILE *m=fopen', 0, location)
        end = source.index('{FILE *eg=', begin)
        blocks = source[begin:end] + '\n'
        for marker in ['gfx-vcache', 'gfx-tex-dirty', 'gfx-storage-cache',
                       'gfx-slot-count', 'gfx-perf-sample']:
            blocks += marker_block(source, marker) + '\n'
        start = source.index('bool honor_gt_pro_driver(')
        gate = source[start:source.index('\n}', start) + 2]
        start = source.index('    const char *operation_mode=getenv("FFRS_OPERATION_MODE")')
        docked = source[start:source.index('\n#else', start)]
        start = source.index('    readback_chunk_pool_enabled=std::strcmp(readback_model,')
        writeback = source[start:source.index('    if(!readback_chunk_pool_enabled', start)]
        start = source.index('    stream_chunk_pool_mode=docked_sched?')
        arena = source[start:source.index('\n#endif', start) + len('\n#endif')]
        start = source.index('     FILE *m=fopen((base+"/gfx-codex-early-flush-ms")')
        early = source[start:source.index('     xbg_logf("NVN early flush', start)]
        program = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#define __ANDROID__ 1
struct VkPhysicalDeviceProperties { unsigned vendorID,deviceID,driverVersion;const char *deviceName; };
static VkPhysicalDeviceProperties properties{};
static unsigned stream_chunk_pool_mode,stream_keep_chunks;
static bool stream_chunk_split_enabled,low_ram_compact;
static bool readback_chunk_pool_enabled;
static uint64_t early_flush_ns,early_flush_frame;
namespace vcache {static bool enabled;}
namespace storage_cache {static int mode;}
namespace resident_storage {static bool exact_device;static int mode;}
namespace wbprepare {static bool enabled;}
static int defer_events;static bool tex_dirty,perf_frame_timed;
static bool readback_retire_targeted;
static unsigned slot_count,perf_sample;static uint64_t perf_timed_frames;
static constexpr unsigned kMaxSlots=16;
static constexpr bool nvn_dirty_since=false,nvn_dirty_tracked=false,nvn_dirty_protect=false,nvn_dirty_now=false;
static void xbg_logf(const char*,...){}
''' + gate + r'''
static void configure(const std::string &dir,const char *profile,unsigned vendor,const char *readback_model="",bool low_ram=false){
    struct Config { const char *shader_directory; } config{dir.c_str()};
    const Config *c=&config;
    std::string base=dir.substr(0,dir.find_last_of('/'));
    properties.vendorID=vendor;low_ram_compact=low_ram;setenv("FFRS_PROFILE_RG477M",profile,1);
    size_t cut=dir.find_last_of('/');
''' + profile + '\n' + docked + '\n' + arena + '\n' + writeback + '\n' + blocks + '\n{' + early + '\n}' + r'''
}
static void original(){
    assert(defer_events==0 && !vcache::enabled && !tex_dirty);
    assert(storage_cache::mode==0 && slot_count==16 && perf_sample==32);
}
int main(int argc,char **argv){
    assert(argc==2);std::string dir=std::string(argv[1])+"/shaders";
    configure(dir,"1",0x13b5);
    assert(defer_events==2 && vcache::enabled && tex_dirty);
    assert(storage_cache::mode==1 && slot_count==4 && perf_sample==0 && !perf_frame_timed);
    auto honor=[&](const char *model="ROD2-W69"){configure(dir,"0",0x5143,model);};
    auto scheduling=[&](int events,unsigned pool,bool split,unsigned ms){
        assert(defer_events==events && stream_chunk_pool_mode==pool &&
               stream_chunk_split_enabled==split && early_flush_ns==uint64_t(ms)*1000000);
    };
    setenv("FFRS_OPERATION_MODE","1",1);setenv("FFRS_PROFILE_TABLET","1",1);
    properties={0x5143,0x43030b00,0x802fa02e,"Adreno (TM) 735"};
    honor();scheduling(1,2,true,3);assert(vcache::enabled && tex_dirty && wbprepare::enabled);
    properties.driverVersion++;honor();scheduling(1,2,true,6);assert(!wbprepare::enabled);properties.driverVersion--;
    honor("other");scheduling(1,2,true,6);assert(!wbprepare::enabled);
    // Other Adreno devices & non-RG tablets in Docked mode share Docked scheduling while low_ram disables default caches on non-RG devices.
    properties.deviceName="Adreno (TM) 730";honor("other");scheduling(1,2,true,6);assert(vcache::enabled && tex_dirty);
    configure(dir,"0",0x13b5,"other");scheduling(1,2,true,6);assert(vcache::enabled && tex_dirty && !wbprepare::enabled);
    configure(dir,"0",0x5143,"other",true);assert(!vcache::enabled && !tex_dirty);
    properties={0x8086,0,0,"Host"};setenv("FFRS_PROFILE_TABLET","0",1);
    configure(dir,"0",0x8086,"other");scheduling(0,0,false,0);original();
    properties={0x5143,0x43030b00,0x802fa02e,"Adreno (TM) 735"};setenv("FFRS_PROFILE_TABLET","1",1);
    setenv("FFRS_OPERATION_MODE","0",1);honor();scheduling(0,0,false,0);assert(!wbprepare::enabled);
    unsetenv("FFRS_OPERATION_MODE");honor();scheduling(0,0,false,0);
    setenv("FFRS_OPERATION_MODE","1",1);setenv("FFRS_PROFILE_TABLET","0",1);
    configure(dir,"0",0x13b5,"phone");scheduling(0,0,false,0);
    honor();scheduling(1,2,true,6);setenv("FFRS_PROFILE_TABLET","1",1);
    setenv("DM_GFX_DEFER_EVENTS","2",1);honor();scheduling(2,2,true,3);
    const auto put=[&](const char *name,const char *value){
        std::string path=std::string(argv[1])+"/"+name;
        FILE *file=fopen(path.c_str(),"wb");assert(file);fputs(value,file);fclose(file);
    };
    put("gfx-wb-prepare","0");honor();assert(!wbprepare::enabled);
    put("gfx-wb-prepare","1");honor();assert(wbprepare::enabled);
    honor("other");assert(!wbprepare::enabled);
    properties.driverVersion++;honor();assert(!wbprepare::enabled);
    properties.driverVersion--;
    put("gfx-wb-prepare","invalid");honor();assert(!wbprepare::enabled);
    put("gfx-defer-events","0");put("gfx-stream-chunk-pool","0");
    put("gfx-stream-chunk-split","0");put("gfx-codex-early-flush-ms","0");
    honor();scheduling(0,0,false,0);
    put("gfx-stream-chunk-pool","1");put("gfx-codex-early-flush-ms","17");
    honor();scheduling(0,1,false,17);
    put("gfx-stream-chunk-pool","bad");put("gfx-codex-early-flush-ms","bad");
    honor();scheduling(0,0,false,0);
    unsetenv("DM_GFX_DEFER_EVENTS");
    setenv("FFRS_PROFILE_TABLET","0",1);
    configure(dir,"0",0x8086);original();
    configure(dir,"",0x8086);original();
    configure(dir,"10",0x8086);original();
    const char *names[]={"gfx-defer-events","gfx-vcache","gfx-tex-dirty", "gfx-storage-cache","gfx-slot-count","gfx-perf-sample"};
    const char *values[]={"0","0","0","2","8","7"};
    for(unsigned i=0;i<6;i++){
        std::string path=std::string(argv[1])+"/"+names[i];FILE *file=fopen(path.c_str(),"wb");
        assert(file);fputs(values[i],file);fclose(file);
    }
    setenv("DM_GFX_VCACHE","1",1);setenv("DM_GFX_TEX_DIRTY","1",1);
    setenv("DM_GFX_DEFER_EVENTS","1",1);setenv("DM_GFX_PERF_SAMPLE","1",1);
    configure(dir,"1",0x13b5);
    assert(defer_events==0 && !vcache::enabled && !tex_dirty);
    assert(storage_cache::mode==2 && slot_count==8 && perf_sample==7 && perf_frame_timed);
    configure(dir,"0",0x5143);
    assert(storage_cache::mode==2 && slot_count==8 && !vcache::enabled);
    configure(dir,"0",0x8086);
    assert(storage_cache::mode==0 && slot_count==8);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'defaults.cpp').write_text(program)
            executable = path / 'defaults'
            built = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                                    str(path / 'defaults.cpp'), '-o', str(executable)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            env = os.environ.copy()
            for key in ['DM_GFX_VCACHE', 'DM_GFX_TEX_DIRTY', 'DM_GFX_DEFER_EVENTS', 'DM_GFX_PERF_SAMPLE']:
                env.pop(key, None)
            run = subprocess.run([str(executable), str(path)], env=env, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == '__main__':
    unittest.main()
