/* Page-generation tracking adapted from nxnative/dm/gfx/nvn/nvn_dirty.c.
 * Copyright (c) 2026 seedds
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#include "xbg_dirty.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { PAGE_WRITABLE, PAGE_PROTECTED, PAGE_BUSY, PAGE_RELEASED };
enum { MAX_RANGES = 65536 };

typedef struct {
    uintptr_t memory, begin, end;
    size_t pages;
    _Atomic unsigned char *state;
    _Atomic uint64_t *generation;
    _Atomic int live;
} dirty_range;

/* Published descriptors never move. Reuse retains the same immutable page
 * bounds and atomically advances every page generation before publication. */
static dirty_range *ranges[MAX_RANGES];
static _Atomic unsigned range_count;
static _Atomic unsigned readers;
static _Atomic int enabled, usable;
static _Atomic uint64_t generation = 1;
static uint64_t registrations;
static size_t page_bytes;
static pthread_mutex_t range_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local unsigned last_range;
_Static_assert(ATOMIC_CHAR_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2,
               "The signal path requires lock-free atomics");

static int enter(void) {
    if (!atomic_load(&enabled)) return 0;
    atomic_fetch_add(&readers, 1);
    if (atomic_load(&enabled)) return 1;
    atomic_fetch_sub(&readers, 1);
    return 0;
}

static void leave(void) { atomic_fetch_sub(&readers, 1); }

static int valid_span(uintptr_t address, size_t bytes) {
    return bytes && address <= UINTPTR_MAX - bytes;
}

static int contains(const dirty_range *range, uintptr_t address, size_t bytes) {
    return atomic_load(&range->live) && address >= range->begin &&
           address <= range->end && bytes <= range->end - address;
}

static dirty_range *find_span(uintptr_t address, size_t bytes) {
    unsigned count = atomic_load_explicit(&range_count, memory_order_acquire);
    if (!valid_span(address, bytes)) return NULL;
    if (last_range < count && contains(ranges[last_range], address, bytes))
        return ranges[last_range];
    for (unsigned i = 0; i < count; ++i) {
        if (contains(ranges[i], address, bytes)) {
            last_range = i;
            return ranges[i];
        }
    }
    return NULL;
}

static uint64_t monotonic_ns(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000000000ull + (uint64_t)time.tv_nsec;
}

/* A protection change publishes BUSY before mprotect and its final state after
 * mprotect. A host pre-write racing protection must wait and retry the page. */
static int wait_page(dirty_range *range, size_t page) {
    uint64_t deadline = monotonic_ns() + 2000000000ull;
    unsigned spins = 0;
    while (atomic_load(&range->state[page]) == PAGE_BUSY) {
        if ((++spins & 1023u) == 0) {
            if (monotonic_ns() >= deadline) return 0;
            sched_yield();
        }
    }
    return 1;
}

static void stamp_page(dirty_range *range, size_t page) {
    atomic_store(&range->generation[page], atomic_fetch_add(&generation, 1) + 1);
    /* Invalidate a clock sampled between the increment and generation store. */
    atomic_fetch_add(&generation, 1);
}

/* One fetch_add advances the clock for a whole run instead of two per page, so
 * the hot writeback/protect paths stop contending on the global counter. Every
 * page still receives a strictly increasing generation above any clock sampled
 * before this call: page i gets base+2i+1 while the clock lands on base+2N, so
 * a reader that samples afterwards never mistakes the stamp for a new write. */
static void stamp_run(dirty_range *range, size_t first, size_t count) {
    if (!count) return;
    uint64_t base = atomic_fetch_add(&generation, 2 * (uint64_t)count);
    for (size_t i = 0; i < count; ++i)
        atomic_store(&range->generation[first + i], base + 2 * (uint64_t)i + 1);
}

static int release_page(dirty_range *range, size_t page) {
    for (;;) {
        unsigned char state = PAGE_PROTECTED;
        if (atomic_compare_exchange_strong(&range->state[page], &state, PAGE_BUSY)) {
            void *memory = (void *)(range->begin + page * page_bytes);
            int result = mprotect(memory, page_bytes, PROT_READ | PROT_WRITE);
            if (result) {
                atomic_store(&usable, 0);
                atomic_store(&range->state[page], PAGE_PROTECTED);
                return 0;
            }
            stamp_page(range, page);
            atomic_store(&range->state[page], PAGE_RELEASED);
            return 1;
        }
        if (state != PAGE_BUSY) return state == PAGE_RELEASED;
        if (!wait_page(range, page)) return 0;
    }
}

/* Release a contiguous run with one mprotect instead of one per page. Each page
 * is still claimed individually through the PAGE_BUSY CAS protocol, so a fault
 * handler that owns a page truncates the run at that page and keeps its claim.
 * The run stops at the first page that is not PROTECTED (already released or
 * writable) or loses its CAS. Returns the number of pages finalised. */
static size_t release_run(dirty_range *range, size_t first, size_t count) {
    size_t claimed = 0;
    while (claimed < count) {
        unsigned char state = PAGE_PROTECTED;
        if (!atomic_compare_exchange_strong(&range->state[first + claimed], &state, PAGE_BUSY))
            break;
        ++claimed;
    }
    if (!claimed) return 0;
    void *memory = (void *)(range->begin + first * page_bytes);
    int result = mprotect(memory, claimed * page_bytes, PROT_READ | PROT_WRITE);
    if (result) {
        /* The tracker is disabled, so a uniform PROTECTED marker matches the
         * rollback release_page() performed for a failed single page. */
        atomic_store(&usable, 0);
        for (size_t i = 0; i < claimed; ++i)
            atomic_store(&range->state[first + i], PAGE_PROTECTED);
        return claimed;
    }
    /* Stamp before publishing RELEASED, exactly as release_page() does: a page
     * visible as released must already carry a generation above any clock a
     * concurrent reader could have sampled. */
    stamp_run(range, first, claimed);
    for (size_t i = 0; i < claimed; ++i)
        atomic_store(&range->state[first + i], PAGE_RELEASED);
    return claimed;
}

static void prepare_range(dirty_range *range, uintptr_t address, size_t bytes) {
    uintptr_t begin = address > range->begin ? address : range->begin;
    uintptr_t end = address + bytes < range->end ? address + bytes : range->end;
    if (begin >= end) return;
    size_t first = (begin - range->begin) / page_bytes;
    size_t last = (end - 1 - range->begin) / page_bytes;
    size_t page = first;
    while (page <= last) {
        size_t claimed = release_run(range, page, last - page + 1);
        if (claimed) { page += claimed; continue; }
        /* The boundary page is not claimable: a fault handler owns it (BUSY) or
         * it is already released/writable. Stamp it and advance, as the original
         * per-page loop did unconditionally. A neighbouring pool may share the
         * physical page, so its removal or a host write invalidates every range
         * that maps it. */
        unsigned char state = atomic_load(&range->state[page]);
        if (state == PAGE_BUSY && !wait_page(range, page)) atomic_store(&usable, 0);
        stamp_page(range, page);
        ++page;
    }
}

void xbg_dirty_enable(int value) {
    pthread_mutex_lock(&range_mutex);
    unsigned count = atomic_load(&range_count);
    for (unsigned i = 0; i < count; ++i)
        if (atomic_load(&ranges[i]->live))
            prepare_range(ranges[i], ranges[i]->begin, ranges[i]->end - ranges[i]->begin);
    atomic_store(&enabled, 0);
    while (atomic_load(&readers)) sched_yield();
    for (unsigned i = 0; i < count; ++i) {
        dirty_range *range = ranges[i];
        free(range->state);
        free(range->generation);
        free(range);
    }
    atomic_store(&range_count, 0);
    page_bytes = (size_t)sysconf(_SC_PAGESIZE);
    registrations = 0;
    atomic_store(&usable, value != 0);
    atomic_store(&enabled, value != 0);
    pthread_mutex_unlock(&range_mutex);
}

void xbg_dirty_add(const void *memory, size_t bytes) {
    uintptr_t address = (uintptr_t)memory;
    if (!memory || !valid_span(address, bytes)) return;
    pthread_mutex_lock(&range_mutex);
    unsigned count = atomic_load(&range_count);
    if (!atomic_load(&enabled) ||
        address + bytes > UINTPTR_MAX - (page_bytes - 1)) {
        pthread_mutex_unlock(&range_mutex);
        return;
    }
    uintptr_t begin = address - address % page_bytes;
    uintptr_t end = (address + bytes + page_bytes - 1) / page_bytes * page_bytes;
    dirty_range *range = NULL;
    for (unsigned i = 0; i < count; ++i) {
        dirty_range *candidate = ranges[i];
        if (candidate->begin == begin && candidate->end == end) {
            range = candidate;
            break;
        }
    }
    int fresh = range == NULL;
    if (fresh && count == MAX_RANGES) { pthread_mutex_unlock(&range_mutex); return; }
    if (fresh) range = calloc(1, sizeof(*range));
    if (fresh && range) {
        range->memory = address;
        range->begin = begin;
        range->end = end;
        range->pages = (range->end - range->begin) / page_bytes;
        range->state = calloc(range->pages, sizeof(*range->state));
        range->generation = calloc(range->pages, sizeof(*range->generation));
    }
    if (!range || !range->state || !range->generation) {
        if (range) { free(range->state); free(range->generation); free(range); }
        pthread_mutex_unlock(&range_mutex);
        return;
    }
    range->memory = address;
    uint64_t stamp = atomic_fetch_add(&generation, 1) + 1;
    for (size_t page = 0; page < range->pages; ++page) {
        if (fresh) {
            atomic_init(&range->state[page], PAGE_WRITABLE);
            atomic_init(&range->generation[page], stamp);
        } else {
            atomic_store(&range->generation[page], stamp);
        }
    }
    if (fresh) atomic_init(&range->live, 1);
    else atomic_store(&range->live, 1);
    if (fresh) {
        ranges[count] = range;
        atomic_store_explicit(&range_count, count + 1, memory_order_release);
    }
    ++registrations;
    pthread_mutex_unlock(&range_mutex);
}

void xbg_dirty_remove(const void *memory) {
    pthread_mutex_lock(&range_mutex);
    unsigned count = atomic_load(&range_count);
    for (unsigned i = 0; i < count; ++i) {
        dirty_range *range = ranges[i];
        if (atomic_load(&range->live) && range->memory == (uintptr_t)memory) {
            /* Every range sharing a boundary page must observe it becoming RW. */
            for (unsigned j = 0; j < count; ++j)
                if (atomic_load(&ranges[j]->live))
                    prepare_range(ranges[j], range->begin, range->end - range->begin);
            atomic_store(&range->live, 0);
        }
    }
    pthread_mutex_unlock(&range_mutex);
}

int xbg_dirty_write_begin(void *memory, size_t bytes) {
    if (!valid_span((uintptr_t)memory, bytes) || !atomic_load(&enabled)) return 0;
    pthread_mutex_lock(&range_mutex);
    if (!atomic_load(&enabled)) { pthread_mutex_unlock(&range_mutex); return 0; }
    unsigned count = atomic_load_explicit(&range_count, memory_order_acquire);
    for (unsigned i = 0; i < count; ++i)
        if (atomic_load(&ranges[i]->live)) prepare_range(ranges[i], (uintptr_t)memory, bytes);
    return 1;
}

void xbg_dirty_write_end(int lease) {
    if (lease) pthread_mutex_unlock(&range_mutex);
}

int xbg_dirty_fault(void *address, int is_write) {
    if (!is_write || !enter()) return 0;
    int handled = 0;
    uintptr_t value = (uintptr_t)address;
    unsigned count = atomic_load_explicit(&range_count, memory_order_acquire);
    for (unsigned i = 0; i < count; ++i) {
        dirty_range *range = ranges[i];
        if (atomic_load(&range->live) && value >= range->begin && value < range->end) {
            size_t page = (value - range->begin) / page_bytes;
            handled |= release_page(range, page);
        }
    }
    if (handled) for (unsigned i = 0; i < count; ++i) {
        dirty_range *range = ranges[i];
        if (atomic_load(&range->live) && value >= range->begin && value < range->end)
            stamp_page(range, (value - range->begin) / page_bytes);
    }
    leave();
    return handled;
}

int nvn_dirty_tracked(const void *address, size_t bytes) {
    if (!enter()) return 0;
    int tracked = atomic_load(&usable) && find_span((uintptr_t)address, bytes) != NULL;
    leave();
    return tracked;
}

uint64_t nvn_dirty_now(void) { return atomic_load(&generation); }

/* Longest run protected by a single mprotect. Bounded so the pre-claim states
 * fit on the stack for an exact rollback; a 512-page (2 MiB) run already turns
 * thousands of syscalls into a handful. */
enum { MAX_PROTECT_RUN = 512 };

void nvn_dirty_protect(const void *address, size_t bytes) {
    pthread_mutex_lock(&range_mutex);
    dirty_range *range = atomic_load(&enabled) && atomic_load(&usable)
        ? find_span((uintptr_t)address, bytes) : NULL;
    if (range) {
        size_t first = ((uintptr_t)address - range->begin) / page_bytes;
        size_t last = ((uintptr_t)address + bytes - 1 - range->begin) / page_bytes;
        size_t page = first;
        while (page <= last) {
            /* Claim the longest run of pages that are neither already protected
             * nor owned by a fault handler, then protect it with one mprotect. */
            unsigned char previous[MAX_PROTECT_RUN];
            size_t claimed = 0;
            while (page + claimed <= last && claimed < MAX_PROTECT_RUN) {
                unsigned char state = atomic_load(&range->state[page + claimed]);
                if (state == PAGE_PROTECTED || state == PAGE_BUSY) break;
                if (!atomic_compare_exchange_strong(&range->state[page + claimed], &state, PAGE_BUSY))
                    break;
                previous[claimed++] = state;
            }
            if (claimed) {
                int result = mprotect((void *)(range->begin + page * page_bytes),
                                      claimed * page_bytes, PROT_READ);
                if (result) atomic_store(&usable, 0);
                /* Success marks every claimed page PROTECTED; on failure the
                 * tracker is disabled, so restore the exact pre-claim state the
                 * per-page loop would have left behind. */
                for (size_t i = 0; i < claimed; ++i)
                    atomic_store(&range->state[page + i], result ? previous[i] : PAGE_PROTECTED);
                page += claimed;
                continue;
            }
            /* The run stopped before claiming this page. */
            unsigned char state = atomic_load(&range->state[page]);
            if (state == PAGE_PROTECTED) { ++page; continue; }
            if (state == PAGE_BUSY) {
                /* A fault handler owns the page. Wait for it to finish, then
                 * retry protection: skipping it would leave the page released
                 * and unprotected, so later CPU writes would go unseen. */
                if (!wait_page(range, page)) { atomic_store(&usable, 0); break; }
                continue;
            }
            /* The CAS lost a race: the winning thread changed the state since it
             * was sampled, so reload it on the next iteration. The mutex and the
             * single owner of each BUSY page bound this to a few retries. */
        }
    }
    pthread_mutex_unlock(&range_mutex);
}

int nvn_dirty_since(const void *address, size_t bytes, uint64_t stamp) {
    if (!bytes) return 0;
    if (!enter()) return 1;
    dirty_range *range = atomic_load(&usable) ? find_span((uintptr_t)address, bytes) : NULL;
    int dirty = range == NULL;
    if (range) {
        size_t first = ((uintptr_t)address - range->begin) / page_bytes;
        size_t last = ((uintptr_t)address + bytes - 1 - range->begin) / page_bytes;
        for (size_t page = first; page <= last; ++page)
            if (atomic_load(&range->generation[page]) > stamp) { dirty = 1; break; }
    }
    leave();
    return dirty;
}

/* Same conservative answer as nvn_dirty_since for each page-sized slice,
 * but hold one reader lease for the whole batch. Ranges may overlap, so use
 * find_span for each slice just as the individual calls do. */
int nvn_dirty_since_page_mask(const void *address, size_t bytes, uint64_t stamp,
                              unsigned char *mask, size_t count) {
    uintptr_t begin = (uintptr_t)address;
    if (!mask || !valid_span(begin, bytes)) return 0;
    if (!enter()) return 0;
    size_t first_offset = begin % page_bytes;
    if (bytes > SIZE_MAX - first_offset ||
        count != (first_offset + bytes - 1) / page_bytes + 1) {
        leave();
        return 0;
    }
    uintptr_t cursor = begin, end = begin + bytes;
    for (size_t i = 0; i < count; ++i) {
        size_t n = page_bytes - cursor % page_bytes;
        if (n > end - cursor) n = end - cursor;
        dirty_range *range = atomic_load(&enabled) && atomic_load(&usable)
            ? find_span(cursor, n) : NULL;
        size_t page = range ? (cursor - range->begin) / page_bytes : 0;
        mask[i] = !range || atomic_load(&range->generation[page]) > stamp;
        cursor += n;
    }
    leave();
    return 1;
}

void nvn_dirty_slot_stats(int *live, int *used, uint64_t *adds) {
    pthread_mutex_lock(&range_mutex);
    *used = (int)atomic_load(&range_count);
    *live = 0;
    for (int i = 0; i < *used; ++i) *live += atomic_load(&ranges[i]->live) != 0;
    *adds = registrations;
    pthread_mutex_unlock(&range_mutex);
}
