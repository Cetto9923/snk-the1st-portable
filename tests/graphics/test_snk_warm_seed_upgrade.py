import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class WarmSeedUpgradeTests(unittest.TestCase):
    def test_history_and_seed_are_combined_without_writing_history(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('    std::unordered_set<std::string> seed_seen;', source.index('void seed(){'))
        end = source.index('    xbg_logf("NVN warm list=', start)
        code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>
struct Rec { std::vector<std::string> keys; std::vector<uint32_t> words; };
struct XbgPipelineKey { static const unsigned Capacity=4096; };
struct { const char *shader_directory; } cfg;
std::vector<Rec> recs;
std::unordered_set<std::string> known;
std::string root;
std::string list_path(){return root+"/vk-pipeline-list.bin";}
void load(){
''' + source[start:end] + r'''
}
void put(FILE *f,uint32_t v){assert(fwrite(&v,4,1,f)==1);}
void record(FILE *f,uint32_t word){
    put(f,0x57504c58);put(f,1);put(f,1);assert(fwrite("a",1,1,f)==1);put(f,1);put(f,word);
}
int main(int argc,char **argv){
    assert(argc==2);root=argv[1];cfg.shader_directory=argv[1];
    std::string history=list_path(),seed=root+"/vk-pipeline-list.seed";
    FILE *f=fopen(history.c_str(),"wb");assert(f);record(f,11);fclose(f);
    f=fopen(seed.c_str(),"wb");assert(f);record(f,11);record(f,22);put(f,0);fclose(f);
    f=fopen((root+"/vk-pipeline-list.bundled").c_str(),"wb");assert(f);record(f,22);record(f,33);fclose(f);
    load();assert(recs.size()==3);assert(recs[0].words[0]==11);assert(recs[1].words[0]==22);assert(recs[2].words[0]==33);
    uint32_t only_seed=22;assert(!known.count(std::string(reinterpret_cast<const char*>(&only_seed),4)));
    f=fopen(history.c_str(),"rb");assert(f);fseek(f,0,SEEK_END);assert(ftell(f)==21);fclose(f);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp = pathlib.Path(tmp) / 'test.cpp'
            binary = pathlib.Path(tmp) / 'test'
            cpp.write_text(code)
            subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(binary)], check=True)
            subprocess.run([str(binary), tmp], check=True)


if __name__ == '__main__':
    unittest.main()
