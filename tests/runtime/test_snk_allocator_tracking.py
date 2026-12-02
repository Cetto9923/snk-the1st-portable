import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class AllocatorTrackingTests(unittest.TestCase):
    def test_full_tracking_table_overflows_and_realloc_preserves_data(self):
        source = (ROOT / 'src/runtime/hle/snk_hle.c').read_text()
        definitions = source.index('#ifndef SNK_ALLOC_TRACK_CAP')
        allocator = source.index('static void *snk_allocator_allocate(')
        reallocate_end = source.index('\n}', source.index(
            'static void *snk_allocator_reallocate(', allocator)) + 2
        program = r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

struct snk_allocator;
static bool heap_trace_enabled(void) { return false; }
static void heap_trace_alloc(void *object, void *block, size_t size, bool region,
                             const void *caller, const struct snk_allocator *entry) {
    (void)object; (void)block; (void)size; (void)region; (void)caller; (void)entry;
}
static void heap_trace_free(void *object, void *block, size_t size, bool hit, bool guest) {
    (void)object; (void)block; (void)size; (void)hit; (void)guest;
}

struct snk_allocator_free_block {
    uint64_t offset;
    uint64_t size;
    struct snk_allocator_free_block *next;
};
struct snk_allocator {
    void *object;
    void *base;
    uint64_t capacity;
    uint64_t used;
    uint64_t bump;
    struct snk_allocator_free_block *free_list;
    bool initialized;
    struct snk_allocator *next;
};
static pthread_mutex_t s_alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static struct snk_allocator *s_allocators;
static uint64_t snk_heap_budget(void) { return 0; }
static struct snk_allocator *allocator_entry(void *object, bool create) {
    pthread_mutex_lock(&s_alloc_lock);
    struct snk_allocator *entry = s_allocators;
    while (entry && entry->object != object) entry = entry->next;
    if (!entry && create) {
        entry = calloc(1, sizeof(*entry));
        if (entry) {
            entry->object = object;
            entry->next = s_allocators;
            s_allocators = entry;
        }
    }
    pthread_mutex_unlock(&s_alloc_lock);
    return entry;
}
static bool allocator_owns_locked(const struct snk_allocator *entry, const void *block) {
    if (!entry || !entry->base || !entry->capacity) return false;
    uintptr_t base = (uintptr_t)entry->base;
    uintptr_t value = (uintptr_t)block;
    return value >= base && value - base < entry->capacity;
}
static struct snk_allocator *allocator_owner_locked(const void *block) {
    for (struct snk_allocator *entry = s_allocators; entry; entry = entry->next)
        if (allocator_owns_locked(entry, block)) return entry;
    return NULL;
}
static void allocator_free_guest_locked(struct snk_allocator *entry, const void *block, size_t size) {
    if (!entry || !allocator_owns_locked(entry, block)) return;
    struct snk_allocator_free_block *node = malloc(sizeof(*node));
    if (!node) return;
    node->offset = (uint64_t)((uintptr_t)block - (uintptr_t)entry->base);
    node->size = size;
    node->next = entry->free_list;
    entry->free_list = node;
    if (entry->used >= size) entry->used -= size; else entry->used = 0;
}
''' + source[definitions:source.index('static size_t snk_usable_size(')] + \
            source[allocator:reallocate_end] + r'''
int main(void) {
    static struct snk_allocator allocator;
    allocator = (struct snk_allocator){.base = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                                                    -1, 0), .capacity = 4096,
                                      .initialized = true};
    assert(allocator.base != MAP_FAILED);
    void *allocator_object = &allocator;
    allocator.object = allocator_object;
    allocator.next = s_allocators;
    s_allocators = &allocator;

    assert(allocator_entry(allocator_object, true) == &allocator);
    void *blocks[8] = {0};
    for (unsigned i = 0; i < 8; ++i) {
        blocks[i] = snk_allocator_allocate(allocator_object, 16, 16);
        assert(blocks[i] != NULL);
    }
    assert(s_alloc_track_overflow != NULL);
    size_t old_size = 0;
    bool guest = false;
    assert(track_find(blocks[7], &old_size, &guest));
    assert(old_size == 16 && guest);

    memset(blocks[7], 0x5a, 16);
    void *grown = snk_allocator_reallocate(allocator_object, blocks[7], 48);
    assert(grown != NULL);
    for (unsigned i = 0; i < 16; ++i) assert(((unsigned char *)grown)[i] == 0x5a);
    assert(track_find(blocks[7], NULL, NULL) == false);
    assert(track_find(grown, &old_size, &guest) && old_size == 48 && guest);
    assert(snk_allocator_reallocate(allocator_object, (void *)((char *)allocator.base + 2048),
                                     32) == NULL);

    for (unsigned i = 0; i < 7; ++i) assert(snk_allocator_free(allocator_object, blocks[i]) == 0);
    assert(snk_allocator_free(allocator_object, grown) == 0);
    while (s_alloc_track_overflow) {
        struct alloc_tracker_overflow *next = s_alloc_track_overflow->next;
        free(s_alloc_track_overflow);
        s_alloc_track_overflow = next;
    }
    while (allocator.free_list) {
        struct snk_allocator_free_block *next = allocator.free_list->next;
        free(allocator.free_list);
        allocator.free_list = next;
    }
    munmap(allocator.base, 4096);
    puts("allocator_tracking overflow=ok realloc_copy=ok unknown_null=ok");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'allocator_tracking.c').write_text(program)
            executable = path / 'allocator_tracking'
            subprocess.run([
                'clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                '-Wno-unused-function',
                '-fsanitize=address,undefined', '-DSNK_ALLOC_TRACK_CAP=4',
                str(path / 'allocator_tracking.c'), '-pthread', '-o', str(executable),
            ], check=True, capture_output=True)
            result = subprocess.run([str(executable)], check=True,
                                    capture_output=True, text=True)
            self.assertIn('overflow=ok realloc_copy=ok unknown_null=ok', result.stdout)


if __name__ == '__main__':
    unittest.main()
