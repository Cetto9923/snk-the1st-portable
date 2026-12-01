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
        start = source.index('void full_barrier(VkCommandBuffer cmd){')
        barrier = source[start:source.index('\n//', start)]
        start = source.index('if(pending_view(base,bytes,1,view)){')
        descriptor_copy = source[start + source[start:].index('{') + 1:source.index('else if(storage_writeback_overlay(', start)].rsplit('}', 1)[0]
        program = r'''
#include "xbg_writeback_policy.h"
#include <array>
#include <cassert>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>
using VkDeviceSize=uint64_t;
using VkCommandBuffer=int;
struct Buffer {uint8_t *buffer=nullptr;uint64_t offset=0,size=0;void *mapped=nullptr;};
struct OwnedIndirectBuffer {Buffer view;};
struct Viewed {uint8_t *buffer;uint64_t begin,end;};
struct Slot {bool recording=false,xview=false;int cmd=1;std::vector<Viewed> viewed;struct {std::vector<std::shared_ptr<void>> objects;}retire;};
Slot slots[2];unsigned slot_index=1,xviews=0;
struct Shader {std::string key;};
struct State {Shader *shader[6]{};} state;
struct {bool active=false,probe=false;} capture;
bool provenance_file=false;int g_ui_moff=0;
struct Pending {
    uint64_t addr,bytes;Buffer buffer;const void *slot;
    std::shared_ptr<void> indirect,owner;uint64_t trace_id=0,modified_bytes=0;
    bool snk_cull_metadata=false;const char *writer_key=nullptr;std::shared_ptr<void> snk_cull_patch;
    std::shared_ptr<OwnedIndirectBuffer> resident_owner;uint64_t resident_slot_serial=0;
    uint64_t resident_registry_generation=0,resident_baseline_stamp=0;
    bool resident_invalidated=false;
};
std::vector<Pending> pending_writebacks;
struct NVNcounterData {uint64_t a,b;};
struct Report {uint64_t addr;};std::vector<Report> pending_reports;
namespace xbg_resident_storage {
constexpr uint64_t target_address=0x1000;
constexpr uint64_t target_bytes=96;
constexpr char target_writer_key[]="resident-writer";
}
namespace resident_storage {
std::function<std::shared_ptr<OwnedIndirectBuffer>(uint64_t &)> create_producer_owner=
    [](uint64_t &stamp)->std::shared_ptr<OwnedIndirectBuffer>{
    stamp=0;
    return {};
};
}
struct Image{};bool image_alias=false;
template<class F>void for_images_overlapping(uint64_t,uint64_t,F function){if(image_alias){Image image;function(image);}}
struct VkBufferCopy {uint64_t srcOffset,dstOffset,size;};
std::array<uint8_t,4096> destination;
unsigned copies=0,allocations=0;
Buffer readback_buffer(uint64_t bytes,const void *data=nullptr,uint64_t count=0,bool zero=true){
    ++allocations;assert(bytes<=2048);
    if(data){assert(count==bytes);std::memcpy(destination.data()+256,data,count);}
    else assert(!count && !zero);
    return {destination.data(),256,bytes,destination.data()+256};
}
void end_open_pass(){}
constexpr int VK_STRUCTURE_TYPE_MEMORY_BARRIER=1;
constexpr unsigned VK_ACCESS_MEMORY_WRITE_BIT=1,VK_ACCESS_MEMORY_READ_BIT=2;
constexpr unsigned VK_PIPELINE_STAGE_ALL_COMMANDS_BIT=4;
struct VkMemoryBarrier {int sType;void *pNext=nullptr;unsigned srcAccessMask=0,dstAccessMask=0;};
uint64_t write_seq=1,barrier_seq=0,last_finish_ops=~0ull,barrier_by[64]={};
unsigned cur_op=0,barriers=0;
struct {uint64_t ops=1;} perf;
bool copy_pending=false;
void vkCmdPipelineBarrier(int,unsigned before,unsigned after,unsigned flags,unsigned count,
    const VkMemoryBarrier *barrier,unsigned,const void *,unsigned,const void *){
    assert(before==VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && after==VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    assert(flags==0 && count==1 && barrier->srcAccessMask==VK_ACCESS_MEMORY_WRITE_BIT);
    assert(barrier->dstAccessMask==(VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT));
    copy_pending=false;++barriers;
}
''' + barrier + r'''
void vkCmdCopyBuffer(int,uint8_t *source,uint8_t *target,unsigned count,const VkBufferCopy *copy){
    assert(count==1 && !copy_pending);copy_pending=true;++copies;std::memcpy(target+copy->dstOffset,source+copy->srcOffset,copy->size);
}
Slot &recording_slot(){return slots[slot_index];}
struct Descriptors {
    Buffer stored;std::shared_ptr<OwnedIndirectBuffer> resident_owner;
    uint64_t resident_address=0,resident_bytes=0,resident_baseline_stamp=0;
    Buffer *keep(Buffer value){stored=value;return &stored;}
};
Descriptors descriptor_copy(Buffer view,uint64_t bytes,uint64_t base,bool compute=false){
    Descriptors out;Buffer *b;
''' + descriptor_copy + r'''
    out.stored=*b;
    return out;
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
    assert(!copy_pending && barriers==2);
    for(unsigned i=0;i<96;++i)assert(static_cast<uint8_t *>(merged.mapped)[i]==(i<88?3:7));
    // Later writebacks replace only their own intersection in original order.
    pending_writebacks.push_back({address+92,4,{newer.data(),0,4,newer.data()},&slots[0]});
    assert(storage_writeback_overlay(address,96,merged));
    assert(!copy_pending && barriers==4);
    for(unsigned i=0;i<96;++i)assert(static_cast<uint8_t *>(merged.mapped)[i]==(i<88?3:i<92?7:9));
    // Both overlays retain the owned suffix. Only the four slot-backed
    // bytes from the newer write need guarding when the producer reuses its arena.
    assert(slots[1].retire.objects.size()==2 && slots[1].retire.objects[0]==owner &&
           slots[1].retire.objects[1]==owner);
    assert(slots[0].viewed.size()==1 && slots[1].xview);
    assert(slots[0].viewed[0].begin==0 && slots[0].viewed[0].end==4);
    pending_writebacks.clear();
    slots[1].retire.objects.clear();
    auto resident_write_owner=std::make_shared<OwnedIndirectBuffer>();
    Pending resident_write{};
    resident_write.addr=address;resident_write.bytes=96;
    resident_write.buffer={gpu.data(),0,96,gpu.data()};resident_write.slot=&slots[0];
    resident_write.resident_owner=resident_write_owner;
    pending_writebacks.push_back(resident_write);
    assert(storage_writeback_overlay(address,96,merged));
    assert(slots[1].retire.objects.size()==1);
    assert(slots[1].retire.objects[0]==resident_write_owner);
    assert(slots[0].viewed.size()==1);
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
    // Exercise the actual pending-view descriptor path that SyncVal reported.
    // Both calls run inside one Commands operation, so perf.ops stays fixed.
    Buffer input{gpu.data(),0,96,gpu.data()};
    unsigned prior_barriers=barriers;
    auto ordinary=descriptor_copy(input,96,address);
    assert(ordinary.resident_owner==nullptr);
    assert(!copy_pending && barriers==prior_barriers+1);
    descriptor_copy(input,96,address);
    assert(!copy_pending && barriers==prior_barriers+2);

    // A resident producer reuses the previous pending view only as input.
    // The current dispatch writes a fresh owner buffer, which is what the
    // pending writeback publishes after its fence.
    state.shader[5]=&*new Shader{"resident-writer"};
    auto fresh=std::make_shared<OwnedIndirectBuffer>();
    fresh->view=Buffer{destination.data(),2048,96,destination.data()+2048};
    bool requested=false;
    resident_storage::create_producer_owner=[&](uint64_t &stamp)->std::shared_ptr<OwnedIndirectBuffer>{
        requested=true;
        stamp=17;
        return fresh;
    };
    auto resident=descriptor_copy(input,96,xbg_resident_storage::target_address,true);
    assert(requested && fresh->view.mapped==destination.data()+2048);
    assert(resident.resident_owner==fresh);
    assert(resident.stored.buffer==fresh->view.buffer &&
           resident.stored.mapped==fresh->view.mapped);
    assert(reinterpret_cast<const void *>(resident.resident_owner.get())!=
           reinterpret_cast<const void *>(owner.get()));

    // If the fresh producer cannot be created, the old pending owner remains
    // a copy source only. The new output must be an independent readback
    // buffer and must not be eligible for resident publication.
    resident_storage::create_producer_owner=
        [](uint64_t &stamp)->std::shared_ptr<OwnedIndirectBuffer>{
        stamp=0;
        return {};
    };
    const unsigned before_fallback_copies=copies;
    const unsigned before_fallback_allocations=allocations;
    auto fallback=descriptor_copy(input,96,xbg_resident_storage::target_address,true);
    assert(fallback.resident_owner==nullptr);
    assert(fallback.stored.buffer==destination.data() &&
           fallback.stored.mapped==destination.data()+256);
    assert(copies==before_fallback_copies+1);
    assert(allocations==before_fallback_allocations+1);
    assert(!copy_pending);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'prefix.cpp').write_text(program)
            built = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'src/graphics/nvn_vulkan/engine'),
                            str(path / 'prefix.cpp'), '-o', str(path / 'prefix')],
                           capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(path / 'prefix')], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)


if __name__ == '__main__':
    unittest.main()
