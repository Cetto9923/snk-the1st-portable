import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class MemoryPoolRangeContractTests(unittest.TestCase):
    def test_complete_ranges_flags_finalize_and_overflow(self):
        program = r'''
#include "nvn_memory_pool.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

static void *device_handle;
static void *last_engine_add;
static size_t last_engine_add_bytes;
static void *last_engine_del;
static size_t last_engine_del_bytes;

int nvn_device_is_ready(const void *device) {
    return device == device_handle;
}
void nvn_engine_pool_add(void *memory, size_t bytes) {
    last_engine_add=memory;
    last_engine_add_bytes=bytes;
}
void nvn_engine_pool_del(void *memory, size_t bytes) {
    last_engine_del_bytes=bytes;
    last_engine_del=memory;
}
int nvn_engine_ready(void) {
    return 1;
}
void nvn_command_buffer_retire_source_memory(void *memory, size_t bytes) {
    (void)memory;
    (void)bytes;
}
void nvn_memory_pool_builder_set_defaults(void *builder);
void nvn_memory_pool_builder_set_device(void *builder, void *device);
void nvn_memory_pool_builder_set_storage(void *builder, void *storage,
                                         uint64_t size);
void nvn_memory_pool_builder_set_flags(void *builder, int flags);
int nvn_memory_pool_initialize(void *pool, const void *builder);
void nvn_memory_pool_finalize(void *pool);

static void initialize_pool(void *pool, void *builder, void *storage,
                            uint64_t bytes, uint32_t flags) {
    nvn_memory_pool_builder_set_defaults(builder);
    nvn_memory_pool_builder_set_device(builder, device_handle);
    nvn_memory_pool_builder_set_storage(builder, storage, bytes);
    nvn_memory_pool_builder_set_flags(builder, (int)flags);
    assert(nvn_memory_pool_initialize(pool, builder));
}

static void assert_range(const void *address, size_t bytes, const void *base,
                         uint64_t pool_bytes, uint32_t flags) {
    uint64_t actual_base=0, actual_pool_bytes=0;
    uint32_t actual_flags=0;
    assert(nvn_memory_pool_range_info((uint64_t)(uintptr_t)address, bytes,
        &actual_base, &actual_pool_bytes, &actual_flags));
    assert(actual_base==(uint64_t)(uintptr_t)base);
    assert(actual_pool_bytes==pool_bytes);
    assert(actual_flags==flags);
}

int main(void) {
    static unsigned char storage[128] __attribute__((aligned(64)));
    unsigned char *first_storage=storage;
    unsigned char *second_storage=storage+64;
    unsigned char builder_a[64]={0}, builder_b[64]={0};
    unsigned char pool_a[64]={0}, pool_b[64]={0};
    uint64_t base=UINT64_MAX,pool_bytes=UINT64_MAX;
    uint32_t flags=UINT32_MAX;

    device_handle=&pool_a;
    initialize_pool(pool_a,builder_a,first_storage,64,0xa2u);
    initialize_pool(pool_b,builder_b,second_storage,64,0xa2u);
    assert(last_engine_add==second_storage && last_engine_add_bytes==64);

    assert_range(first_storage,64,first_storage,64,0xa2u);
    assert_range(first_storage,1,first_storage,64,0xa2u);
    assert_range(first_storage+63,1,first_storage,64,0xa2u);
    assert_range(second_storage,1,second_storage,64,0xa2u);

    // A range must be wholly inside one pool. Touching either neighbouring
    // pool, the byte after a pool, or an unmapped gap is not a match.
    assert(!nvn_memory_pool_range_info((uint64_t)(uintptr_t)(first_storage+
        63),2,&base,&pool_bytes,&flags));
    assert(!nvn_memory_pool_range_info((uint64_t)(uintptr_t)first_storage,
        65,&base,&pool_bytes,&flags));
    assert(!nvn_memory_pool_range_info((uint64_t)(uintptr_t)(first_storage+
        64),128,&base,&pool_bytes,&flags));
    assert(!nvn_memory_pool_range_info((uint64_t)(uintptr_t)first_storage,0,
        &base,&pool_bytes,&flags));
    assert(!nvn_memory_pool_range_info(UINT64_MAX,2,&base,&pool_bytes,&flags));
    assert(!nvn_memory_pool_range_info(UINT64_MAX-63,64,&base,
        &pool_bytes,&flags));

    // Optional outputs may be omitted without changing the answer.
    assert(nvn_memory_pool_range_info((uint64_t)(uintptr_t)first_storage,
        64,NULL,NULL,NULL));

    nvn_memory_pool_finalize(pool_a);
    assert(last_engine_del==first_storage && last_engine_del_bytes==64);
    assert(!nvn_memory_pool_range_info((uint64_t)(uintptr_t)first_storage,1,
        &base,&pool_bytes,&flags));
    assert_range(second_storage,64,second_storage,64,0xa2u);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'range.c').write_text(program)
            executable = path / 'range'
            built = subprocess.run([
                shutil.which('clang') or 'cc', '-std=c11', '-Wall', '-Wextra',
                '-Werror', '-fsanitize=address,undefined',
                '-I', str(ROOT / 'src/graphics/nvn_device'),
                str(path / 'range.c'),
                str(ROOT / 'src/graphics/nvn_device/nvn_memory_pool.c'),
                '-lpthread', '-o', str(executable),
            ], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)


if __name__ == '__main__':
    unittest.main()
