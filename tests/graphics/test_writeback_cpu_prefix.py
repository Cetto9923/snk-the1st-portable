import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class WritebackPrefixTests(unittest.TestCase):
    def test_cpu_prefix_gpu_suffix_and_ordered_storage_merge(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('    if(why==4){', source.index('void cpu_access(uint64_t address,uint64_t bytes,unsigned why){'))
        trim = source[start:source.index('    if(why==3){', start)]
        start = source.index('bool storage_writeback_overlay(')
        overlay = source[start:source.index('void descriptors_build(', start)]
        program = r'''
#include "xbg_writeback_policy.h"
#include <array>
#include <cassert>
#include <cstring>
#include <memory>
#include <vector>
using VkDeviceSize=uint64_t;
using VkCommandBuffer=int;
struct Buffer {uint8_t *buffer=nullptr;uint64_t offset=0,size=0;void *mapped=nullptr;};
struct Viewed {uint8_t *buffer;uint64_t begin,end;};
struct Slot {bool recording=false,xview=false;int cmd=1;std::vector<Viewed> viewed;struct {std::vector<std::shared_ptr<void>> objects;}retire;};
Slot slots[2];unsigned slot_index=1,xviews=0;
struct Pending {
    uint64_t addr,bytes;Buffer buffer;const void *slot;
    std::shared_ptr<void> indirect,owner;uint64_t trace_id=0,modified_bytes=0;
    bool snk_cull_metadata=false;const char *writer_key=nullptr;std::shared_ptr<void> snk_cull_patch;
};
std::vector<Pending> pending_writebacks;
struct NVNcounterData {uint64_t a,b;};
struct Report {uint64_t addr;};std::vector<Report> pending_reports;
struct Image{};bool image_alias=false;
template<class F>void for_images_overlapping(uint64_t,uint64_t,F function){if(image_alias){Image image;function(image);}}
struct VkBufferCopy {uint64_t srcOffset,dstOffset,size;};
std::array<uint8_t,4096> destination;
unsigned copies=0,allocations=0;
Buffer readback_buffer(uint64_t bytes,const void *data,uint64_t count){
    ++allocations;assert(count==bytes && bytes<=2048);std::memcpy(destination.data()+256,data,count);
    return {destination.data(),256,bytes,destination.data()+256};
}
void end_open_pass(){}
void full_barrier(int){}
void vkCmdCopyBuffer(int,uint8_t *source,uint8_t *target,unsigned count,const VkBufferCopy *copy){
    assert(count==1);++copies;std::memcpy(target+copy->dstOffset,source+copy->srcOffset,copy->size);
}
void trim(uint64_t address,uint64_t bytes){unsigned why=4;
''' + trim + r'''
}
''' + overlay + r'''
int main(){
    std::array<uint8_t,128> cpu,gpu,newer;
    cpu.fill(1);gpu.fill(7);newer.fill(9);
    uint64_t address=reinterpret_cast<uint64_t>(cpu.data());
    slots[1].recording=true;
    auto owner=std::make_shared<int>(1);
    pending_writebacks.push_back({address,96,{gpu.data(),0,96,gpu.data()},&slots[0],owner,owner,0,0,true,nullptr,owner});
    trim(address,88);
    assert(pending_writebacks.size()==1);
    const auto &tail=pending_writebacks[0];
    assert(tail.addr==address+88 && tail.bytes==8 && tail.buffer.offset==88 && tail.buffer.size==8);
    assert(tail.buffer.mapped==gpu.data()+88 && tail.owner==owner && !tail.indirect && !tail.snk_cull_metadata && !tail.snk_cull_patch);
    std::memset(cpu.data(),3,88);
    Buffer merged;
    assert(storage_writeback_overlay(address,96,merged));
    assert(copies==1 && allocations==1 && slots[1].retire.objects.size()==1);
    for(unsigned i=0;i<96;++i)assert(static_cast<uint8_t *>(merged.mapped)[i]==(i<88?3:7));
    // Later writebacks replace only their own intersection in original order.
    pending_writebacks.push_back({address+92,4,{newer.data(),0,4,newer.data()},&slots[0]});
    assert(storage_writeback_overlay(address,96,merged));
    for(unsigned i=0;i<96;++i)assert(static_cast<uint8_t *>(merged.mapped)[i]==(i<88?3:i<92?7:9));
    assert(slots[0].viewed.size()==1 && slots[0].viewed[0].begin==0 && slots[0].viewed[0].end==4 && slots[1].xview);
    pending_writebacks.clear();
    auto reset=[&](uint64_t modified=0){pending_writebacks={{address,96,{gpu.data(),0,96,gpu.data()},&slots[0],{},owner,0,modified}};};
    reset(88);trim(address,88);assert(pending_writebacks.empty());
    reset(92);trim(address,88);assert(pending_writebacks[0].modified_bytes==4);
    reset();trim(address,96);assert(pending_writebacks.empty());
    reset();trim(address-4,92);assert(pending_writebacks[0].addr==address+88);
    reset();image_alias=true;trim(address,88);assert(pending_writebacks[0].bytes==96);image_alias=false;
    reset();trim(address,87);assert(pending_writebacks[0].bytes==96);
    reset();trim(address+4,84);assert(pending_writebacks[0].bytes==96);
    // Unsupported overlays leave allocation, commands and lifetime records untouched.
    unsigned before=copies,allocated=allocations;
    pending_reports.push_back({address+8});assert(!storage_writeback_overlay(address,96,merged));pending_reports.clear();
    pending_writebacks[0].buffer.offset=1;assert(!storage_writeback_overlay(address,96,merged));
    pending_writebacks[0].buffer.offset=0;pending_writebacks[0].buffer.size=92;assert(!storage_writeback_overlay(address,96,merged));
    reset();slots[1].recording=false;assert(!storage_writeback_overlay(address,96,merged));slots[1].recording=true;
    assert(!storage_writeback_overlay(address,95,merged));
    assert(copies==before && allocations==allocated);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'prefix.cpp').write_text(program)
            subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'src/graphics/nvn_vulkan/engine'),
                            str(path / 'prefix.cpp'), '-o', str(path / 'prefix')],
                           check=True, capture_output=True)
            subprocess.run([str(path / 'prefix')], check=True, capture_output=True)


if __name__ == '__main__':
    unittest.main()
