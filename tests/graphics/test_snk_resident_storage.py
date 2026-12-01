import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENGINE = ROOT / 'src/graphics/nvn_vulkan/engine'


def block(source, signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class ResidentStorageRegistryTests(unittest.TestCase):
    def test_exact_registry_leases_supersede_and_pool_lifetime(self):
        program = r'''
#include "xbg_resident_storage.h"
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>

struct Owner {
    uint64_t value;
    explicit Owner(uint64_t value):value(value){}
};
struct View {
    void *mapped;
    uint64_t offset;
    size_t size;
};
static View view_for(const std::shared_ptr<Owner> &owner, uint64_t offset=0) {
    return {owner.get(),offset,xbg_resident_storage::target_bytes};
}
static std::shared_ptr<Owner> owner(uint64_t value) {
    return std::make_shared<Owner>(value);
}

int main() {
    using Registry = xbg_resident_storage::Registry<Owner,View>;
    Registry registry;
    auto a=owner(1);
    assert(!registry.publish(xbg_resident_storage::target_address-1,
        xbg_resident_storage::target_bytes,1,1,registry.generation(),
        xbg_resident_storage::target_writer_key,a,view_for(a)));
    assert(!registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes-1,1,1,registry.generation(),
        xbg_resident_storage::target_writer_key,a,view_for(a)));
    assert(!registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,1,1,registry.generation(),
        "wrong",a,view_for(a)));
    assert(!registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,1,1,registry.generation()+1,
        xbg_resident_storage::target_writer_key,a,view_for(a)));
    assert(!registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,1,0,registry.generation(),
        xbg_resident_storage::target_writer_key,a,view_for(a)));
    assert(registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,7,11,registry.generation(),
        xbg_resident_storage::target_writer_key,a,view_for(a,8)));
    assert(registry.generation()==1 && registry.live());
    std::shared_ptr<Owner> lease;
    View lease_view{};
    assert(registry.lookup(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,registry.generation(),
        xbg_resident_storage::target_writer_key,1,lease,lease_view));
    assert(lease==a && lease_view.mapped==a.get());
    lease.reset();
    lease_view={};
    assert(!registry.lookup(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,registry.generation(),
        xbg_resident_storage::target_writer_key,16,lease,lease_view));
    assert(registry.lookup(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,registry.generation(),
        xbg_resident_storage::target_writer_key,1,lease,lease_view));

    // A/B: the consumer lease of A stays alive, B remains published, and an
    // old A publish cannot release B.
    std::weak_ptr<Owner> weak_a=a;
    const uint64_t epoch_b=registry.supersede();
    assert(!registry.live() && !weak_a.expired());
    auto b=owner(2);
    assert(registry.publish(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,9,12,epoch_b,
        xbg_resident_storage::target_writer_key,b,view_for(b)));
    assert(!registry.release_if_owner(a));
    assert(registry.live());
    a.reset();
    lease_view={};
    lease.reset();
    assert(weak_a.expired());
    std::shared_ptr<Owner> lease_b;
    assert(registry.lookup(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,registry.generation(),
        xbg_resident_storage::target_writer_key,1,lease_b,lease_view));
    assert(lease_b==b);

    // A range outside the target pool cannot remove the current entry.
    assert(!registry.drop_pool(xbg_resident_storage::target_address+
        xbg_resident_storage::target_bytes,xbg_resident_storage::target_bytes));
    assert(registry.live() && registry.current()->owner==b);
    assert(registry.drop_pool(xbg_resident_storage::target_address+
        xbg_resident_storage::target_bytes-1,2));
    assert(!registry.live() && lease_b==b);
    lease_b.reset();
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'resident.cpp').write_text(program)
            executable = path / 'resident'
            built = subprocess.run([
                shutil.which('clang++') or 'c++', '-std=c++17',
                '-fsanitize=address,undefined', '-I', str(ENGINE),
                str(path / 'resident.cpp'), '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)


class ResidentStorageIntegrationTests(unittest.TestCase):
    def test_baseline_publish_order_and_fallbacks(self):
        source = (ENGINE / 'xbg_game.cpp').read_text()
        baseline = block(source, 'bool establish_clean_baseline(uint64_t &stamp){')
        create = block(source, 'std::shared_ptr<OwnedIndirectBuffer> create_producer_owner(')
        apply = block(source, 'void apply_writeback(PendingWriteback &write){')
        publish = block(source, 'bool publish(PendingWriteback &write){')

        add = baseline.index('xbg_dirty_add')
        protect = baseline.index('nvn_dirty_protect', add)
        stamp = baseline.index('nvn_dirty_now()', protect)
        self.assertLess(add, stamp)
        self.assertLess(protect, stamp)
        copy = create.index('std::memcpy')
        self.assertGreater(create.index('nvn_dirty_since',copy),copy)
        self.assertGreater(apply.index('nvn_dirty_since'),
                           apply.index('if(write.resident_owner)'))
        invalidate = apply.index('invalidate_cpu_range')
        copy = apply.index('memcpy',invalidate)
        self.assertLess(invalidate,copy)
        self.assertLess(copy,apply.index('resident_storage::publish',copy))
        self.assertLess(publish.index('std::memcmp'),publish.index('registry.publish'))
        self.assertIn('resident_baseline_stamp',apply)
        self.assertIn('release_if_owner',apply)
        self.assertIn('static_cast<const Slot*>(write.slot)->generation',apply)

    def test_consumer_order_entry_points_and_owner_leases(self):
        source = (ENGINE / 'xbg_game.cpp').read_text()
        snapshot = block(source,
            'Buffer snapshot_slow(uint64_t address,size_t bytes,VkDeviceSize align){')
        self.assertLess(snapshot.index('pending_view('),
                        snapshot.index('resident_storage::lookup('))
        self.assertLess(snapshot.index('resident_storage::lookup('),
                        snapshot.index('storage_cache::snapshot('))
        self.assertLess(snapshot.index('storage_cache::snapshot('),
                        snapshot.index('wtrack::snapshot('))

        pending = block(source,
            'bool pending_view(uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out,')
        overlay = block(source,
            'bool storage_writeback_overlay(uint64_t address,uint64_t bytes,Buffer &out){')
        partial = block(source,
            'std::shared_ptr<OwnedIndirectBuffer> partial_overlay_check(')
        for body in (pending,overlay,partial):
            self.assertIn('resident_owner',body)
            self.assertIn('retire.objects.push_back',body)
        # A moved-from shared_ptr is empty even when the reader now owns it.
        # Only the alternative slot-backed path can need a reuse guard.
        self.assertRegex(pending, r'push_back\(std::move\(retained\)\);\s*else if\(w->slot!=')
        self.assertRegex(overlay, r'push_back\(std::move\(retained\)\);\s*else if\(write.slot!=')
        self.assertIn('std::shared_ptr<void> retained=w->owner;',pending)
        self.assertIn('if(!retained && w->resident_owner)retained=w->resident_owner;',pending)
        self.assertIn('std::shared_ptr<void> retained=write.owner;',overlay)
        self.assertIn('const auto &source=pending_writebacks[copy.index].buffer;',overlay)
        self.assertNotIn('live_pending[copy.index]',overlay)
        self.assertIn('if(!retained && write.resident_owner)retained=write.resident_owner;',overlay)
        self.assertIn('retire.objects.push_back(std::move(retained))',overlay)
        self.assertIn('std::shared_ptr<void> retained=w.owner;',partial)
        self.assertIn('if(!retained && w.resident_owner)retained=w.resident_owner;',partial)
        self.assertIn('retire.objects.push_back(std::move(retained))',partial)

        self.assertIn('resident_storage::enabled()',source)
        descriptors = block(source,
            'void descriptors(Descriptors &out,Commands &commands,bool compute){')
        self.assertIn('out.resident_owner.reset();',descriptors)
        self.assertIn(
            'out.resident_address=out.resident_bytes=out.resident_baseline_stamp=0;',
            descriptors)
        lookup = block(source,
            'bool lookup(uint64_t address,size_t bytes,VkDeviceSize align,Buffer &out){')
        self.assertIn('invalidate_range(address,bytes,"untracked");',lookup)
        self.assertIn('invalidate_range(address,bytes,"cpu_write");',lookup)
        build = block(source,
            'void descriptors_build(Descriptors &out,Commands &commands,bool compute,size_t total_elements,unsigned raw_dmode){')
        self.assertIn('std::shared_ptr<OwnedIndirectBuffer> producer_owner;',build)
        self.assertIn('producer_owner=resident_storage::create_producer_owner(',build)
        self.assertIn('if(producer_owner)b=out.keep(producer_owner->view);',build)
        self.assertIn('else b=out.keep(readback_buffer(bytes,nullptr,0,false));',build)
        self.assertNotIn('producer_owner?producer_owner:pending_owner',build)
        self.assertNotIn('out.resident_owner=pending_owner',build)
        self.assertLess(build.index('vkCmdCopyBuffer(cmd,view.buffer,b->buffer'),
                        build.index('out.resident_owner=producer_owner;'))
        self.assertIn('bool enabled(){return mode && exact_device;}',source)
        self.assertIn('resident_storage::drop_pool(uintptr_t(p),pit->second)',source)
        self.assertIn('resident_storage::release("pressure")',source)
        reclaim = block(source,
            'void reclaim_memory_caches(unsigned level,bool preserve_warm=false,bool system_pressure=false){')
        self.assertLess(reclaim.index('if(level>=1)resident_storage::release("pressure");'),
                        reclaim.index('if(level>=2)vcache::release();'))
        self.assertIn('resident_storage::release("shutdown")',source)
        self.assertIn('vcache::enabled || storage_cache::mode || resident_storage::enabled()',
                      source)
        self.assertIn('if(!writebacks[i].resident_owner &&',source)
        self.assertIn('if(!w.resident_owner &&',source)
        self.assertIn('if(i<pending_writebacks.size() && pending_writebacks[i].resident_owner)return false;',
                      source)

    def test_exact_device_and_opt_out_marker(self):
        source = (ENGINE / 'xbg_game.cpp').read_text()
        init = block(source,
            'extern "C" int xbg_game_initialize(const xbg_game_config *c,char *error,size_t bytes){')
        self.assertIn('std::strcmp(readback_model,"ROD2-W69")==0',init)
        self.assertIn('properties.vendorID==0x5143',init)
        self.assertIn('properties.deviceID==0x43030b00',init)
        self.assertIn('properties.driverVersion==0x802fa02e',init)
        self.assertIn('resident_storage::exact_device=readback_chunk_pool_enabled',init)
        self.assertIn('resident_storage::mode=resident_storage::exact_device?1:0',init)
        self.assertIn('gfx-resident-storage',init)

    def test_only_potentially_overlapping_deletions_drain(self):
        invalidate = block((ENGINE / 'xbg_game.cpp').read_text(),
            'extern "C" void xbg_legacy_pool_invalidate(void *p,size_t bytes){')
        program = r'''
#include "xbg_writeback_policy.h"
#include "xbg_resident_storage.h"
#include <cassert>
#include <mutex>

static std::recursive_mutex mutex;
static unsigned drains, drops;
static uint64_t dropped_base, dropped_bytes;
void gfx_drain() { ++drains; }
namespace resident_storage {
void drop_pool(uint64_t base, uint64_t bytes) {
    ++drops;
    assert(drains == drops);
    dropped_base = base;
    dropped_bytes = bytes;
}
}
''' + invalidate + r'''
int main() {
    const auto begin = xbg_resident_storage::target_address;
    const auto bytes = xbg_resident_storage::target_bytes;
    const auto end = begin + bytes;
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(begin-16),16);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(end),16);
    assert(!drains && !drops);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(begin-1),2);
    assert(drains==1 && dropped_base==begin-1 && dropped_bytes==2);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(begin),bytes);
    assert(drains==2 && dropped_bytes==bytes);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(end-1),16);
    assert(drains==3 && dropped_base==end-1 && dropped_bytes==16);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(begin),0);
    assert(drains==4 && dropped_bytes==0);
    xbg_legacy_pool_invalidate(reinterpret_cast<void *>(UINTPTR_MAX-1),4);
    assert(drains==5 && drops==5 && dropped_bytes==0);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            executable = pathlib.Path(folder) / 'pool-finalize'
            subprocess.run(['c++', '-std=c++17', '-I', str(ENGINE), '-x', 'c++',
                            '-', '-o', str(executable)], input=program, text=True, check=True)
            subprocess.run([str(executable)], check=True)

    def test_synchronous_pool_finalize_and_tracker_reuse(self):
        source = (ENGINE / 'xbg_game.cpp').read_text()
        self.assertIn('xbg_legacy_pool_invalidate(memory,bytes);',
                      (ROOT / 'src/graphics/nvn_device/nvn_engine.c').read_text())
        invalidate = block(source,
            'extern "C" void xbg_legacy_pool_invalidate(void *p,size_t bytes){')
        self.assertLess(invalidate.index('gfx_drain();'),
                        invalidate.index('resident_storage::drop_pool'))
        self.assertLess(invalidate.index('std::lock_guard<std::recursive_mutex> lock(mutex);'),
                        invalidate.index('resident_storage::drop_pool'))
        self.assertNotIn('gfx_is_worker',invalidate)
        self.assertNotIn('if(!gfx_async',invalidate)
        self.assertIn('RESIDENT_STORAGE_POOL rejected=flags',source)

        dirty = (ROOT / 'src/graphics/nvn_vulkan/xbg_dirty.c').read_text()
        add = block(dirty,'void xbg_dirty_add(const void *memory, size_t bytes) {')
        remove = block(dirty,'void xbg_dirty_remove(const void *memory) {')
        self.assertIn('if (candidate->begin == begin && candidate->end == end) {',add)
        self.assertNotIn('!atomic_load(&candidate->live) &&',add)
        match = remove.index('if (atomic_load(&range->live) && range->memory == (uintptr_t)memory) {')
        self.assertNotIn('break;',remove[match:])


if __name__ == '__main__':
    unittest.main()
