#include "nso_host.h"
#include "address_region.h"
#include "heap_owner.h"
#include "mutex.h"
#include "exit_registry.h"
#include "guest_process.h"
#include "guest_tp.h"
#include "native_window.h"
/* Standalone Event-only contracts need not link the optional MultiWait
 * provider. The owned runtime strongly references it through lookup. */
extern void ffrs_multiwait_notify(void) __attribute__((weak));
extern void ffrs_multiwait_notify_event(void *) __attribute__((weak));
extern int ffrs_multiwait_event_referenced(void *) __attribute__((weak));
extern int ffrs_multiwait_event_waiting(void *) __attribute__((weak));
#include "../nso/native_boundary.h"
#include "../nso/nso_loader.h"
#include "../../graphics/nvn_device/nvn_device.h"
extern void xbg_wtrack_prepare(void *, size_t) __attribute__((weak));
extern int xbg_dirty_write_begin(void *, size_t) __attribute__((weak));
extern void xbg_dirty_write_end(int) __attribute__((weak));
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <pthread.h>
#include <sched.h>
#include <inttypes.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <dlfcn.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__ANDROID__) || (defined(NSO_WITH_CXX_GUARDS) && NSO_WITH_CXX_GUARDS)
/* Official NDK cxxabi.h: AArch64 uses the uint64_t guard ABI. Main's observed
 * LDARB/TBZ bit-0 fast path agrees with that ABI. All state transitions and
 * synchronization belong to the compiler runtime, never to this resolver. */
_Static_assert(sizeof(void*)==8 && _Alignof(uint64_t)==8,"guard bridge requires the verified 64-bit ABI");
extern int __cxa_guard_acquire(uint64_t *guard);
extern void __cxa_guard_release(uint64_t *guard);
extern void __cxa_guard_abort(uint64_t *guard);
#endif
static nso_import_fn extension_resolver;
/* Supplied SDK build 0023a1b0..., offset 0x86670, size 4: RET.
 * This API is a retained link reference, not an OS initialization operation.
 * The logging is diagnostic; no synthetic integer success value is returned. */
static void refer_symbol(const void *symbol) {
    fprintf(stderr,"[hle] nn::util::ReferSymbol(%p): verified SDK link anchor\n",symbol);
}
struct nn_uuid nso_host_generate_uuid(void) {
    uint32_t sp[4];
    arc4random_buf(sp, sizeof(sp));
    uint32_t w10 = sp[0];
    uint32_t w9  = sp[1];
    uint32_t w11 = sp[2];
    uint32_t w12 = sp[3];

    uint32_t w8 = 0x40000000 | (w9 & 0x0fffffff);
    uint64_t x9 = (uint64_t)(w11 & 0x0000ff3f);
    uint64_t x11 = (uint64_t)(w11 >> 16) | ((uint64_t)w12 << 16);
    w8 = (w8 >> 16) | (w8 << 16);
    uint64_t x8 = (uint64_t)w8 | ((uint64_t)w10 << 32);

    uint64_t x11_rev = __builtin_bswap64(x11);
    uint64_t x12 = x11_rev & 0xffffffff00000000ULL;
    uint64_t w11_masked = (x11_rev & 0xffffffffULL) & 0xffff0000ULL;
    uint64_t x0 = __builtin_bswap64(x8);
    x9 = x9 | x12 | w11_masked;
    uint64_t x1 = x9 | 0x80ULL;

    struct nn_uuid u = { .w0 = x0, .w1 = x1 };
    return u;
}
static bool s_time_initialized = false;
uint32_t nso_host_time_initialize(void) {
    s_time_initialized = true;
    return 0;
}
bool nso_host_time_is_initialized(void) {
    return s_time_initialized;
}
uint32_t nso_host_time_get_current_time(int64_t *out) {
    if(!out) return 0x10;
    *out = (int64_t)time(NULL);
    return 0;
}
uint32_t nso_host_time_get_device_location_name(struct nn_location_name *out) {
    if(!out) return 0x10;
    memset(out, 0, sizeof(*out));
    strncpy(out->name, "UTC", sizeof(out->name) - 1);
    return 0;
}
uint32_t nso_host_time_load_timezone_rule(void *rule, const struct nn_location_name *name) {
    (void)name;
    if(rule) memset(rule, 0, 0x1000);
    return 0;
}
int nso_host_time_get_day_of_week(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y/4 - y/100 + y/400 + t[m-1] + d) % 7;
}
uint32_t nso_host_time_to_calendar_time(struct nn_calendar_time *out_cal,
                                        struct nn_calendar_additional_info *out_info,
                                        const int64_t *posix_time,
                                        const void *rule) {
    (void)rule;
    time_t sec = posix_time ? (time_t)*posix_time : time(NULL);
    struct tm tm;
    gmtime_r(&sec, &tm);
    if(out_cal) {
        out_cal->year = (int16_t)(tm.tm_year + 1900);
        out_cal->month = (int8_t)(tm.tm_mon + 1);
        out_cal->day = (int8_t)tm.tm_mday;
        out_cal->hour = (int8_t)tm.tm_hour;
        out_cal->minute = (int8_t)tm.tm_min;
        out_cal->second = (int8_t)tm.tm_sec;
        out_cal->pad = 0;
    }
    if(out_info) {
        memset(out_info, 0, sizeof(*out_info));
        out_info->day_of_week = (uint32_t)tm.tm_wday;
        out_info->day_of_year = (int32_t)tm.tm_yday;
        strncpy(out_info->timezone_name, "UTC", sizeof(out_info->timezone_name) - 1);
        out_info->is_dst = false;
        out_info->utc_offset_seconds = 0;
    }
    return 0;
}
uint64_t nso_host_time_to_calendar_time_in_utc(const int64_t *posix_time) {
    struct nn_calendar_time cal;
    nso_host_time_to_calendar_time(&cal, NULL, posix_time, NULL);
    uint64_t ret = 0;
    memcpy(&ret, &cal, sizeof(ret));
    return ret;
}
int64_t nso_host_os_get_system_tick_frequency(void) {
    return 19200000LL;
}
int64_t nso_host_os_get_system_tick(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 19200000LL + (int64_t)ts.tv_nsec * 19200000LL / 1000000000LL;
}
int64_t nso_host_os_convert_to_timespan(int64_t ticks) {
    /* Match this runtime's GetSystemTick/GetSystemTickFrequency clock domain;
     * a wider intermediate avoids overflowing normal long-lived uptimes. */
    __int128 ns = (__int128)ticks * 1000000000 / nso_host_os_get_system_tick_frequency();
    if (ns > INT64_MAX || ns < INT64_MIN) {
        fputs("[hle] ConvertToTimeSpan: duration outside signed nanosecond range\n", stderr);
        abort();
    }
    return (int64_t)ns;
}
void nso_host_tls_init_noop(void) {
    /* No-op C++ thread_local init for trivial / statically initialized TLS objects */
}

__attribute__((weak)) nb_scope *guest_process_current_boundary(void) {
    return NULL;
}
__attribute__((weak)) int guest_process_current_tls_template(guest_tp_template *out) {
    (void)out;
    return 0;
}
__attribute__((weak)) void guest_process_bind_child_thread(void) {}
__attribute__((weak)) void guest_process_unbind_child_thread(void) {}
__attribute__((weak)) nb_status nb_call_child(nb_scope *scope, void (*guest_entry)(void),
                                              nb_registers *registers, uintptr_t guest_sp) {
    (void)scope; (void)guest_entry; (void)registers; (void)guest_sp;
    return NB_UNSUPPORTED;
}

enum {
    NN_THREAD_TYPE_SIZE = 0x1c0,
    NN_THREAD_STATE_OFFSET = 0x40,
    NN_THREAD_PRIORITY_OFFSET = 0x44,
    NN_THREAD_STACK_OFFSET = 0x48,
    NN_THREAD_STACK_SIZE_OFFSET = 0x58,
    NN_THREAD_ARG_OFFSET = 0x60,
    NN_THREAD_ENTRY_OFFSET = 0x68,
    NN_THREAD_NAME_BUF_OFFSET = 0x180,
    NN_THREAD_NAME_PTR_OFFSET = 0x1a0,
    NN_THREAD_HANDLE_OFFSET = 0x1b0,
    NN_THREAD_ID_OFFSET = 0x1b8,
};

#define MAX_HOST_THREADS NB_MAX_GUEST_THREADS

typedef struct nso_host_thread {
    pthread_t host_thread;
    uint64_t tid;
    void *guest_thread_type;
    void (*guest_entry)(void *);
    void *guest_arg;
    uintptr_t guest_sp;
    size_t guest_stack_size;
    int priority;
    char name[32];
    guest_tp_mirror *tp_mirror;
    nb_scope *boundary_scope;
    pthread_mutex_t mutex;
    pthread_cond_t start_cond;
    pthread_cond_t ready_cond;
    pthread_cond_t done_cond;
    bool ready;
    bool started;
    bool finished;
    bool joined;
    bool joining, destroying;
    unsigned lifecycle_users;
    bool active;
} nso_host_thread;

static pthread_mutex_t s_threads_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_threads_changed = PTHREAD_COND_INITIALIZER;
static nso_host_thread s_host_threads[MAX_HOST_THREADS] = {{0}};
/* This identity belongs to the actual native thread, including its pthread
 * teardown; a newly created thread never inherits it through pthread_t reuse. */
static _Thread_local nso_host_thread *s_current_host_thread;

static uint64_t current_native_tid(void) {
#if defined(__ANDROID__)
    return (uint64_t)gettid();
#elif defined(__APPLE__)
    uint64_t tid = 0;
    pthread_threadid_np(NULL, &tid);
    return tid;
#elif defined(__linux__)
    return (uint64_t)syscall(SYS_gettid);
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

static nso_host_thread *find_thread_locked(const void *thread) {
    if (!thread) return NULL;
    for (int i = 0; i < MAX_HOST_THREADS; i++) {
        if (s_host_threads[i].active && s_host_threads[i].guest_thread_type == thread) {
            return &s_host_threads[i];
        }
    }
    return NULL;
}

/* The ThreadType the host owns for the primary guest thread. A title may
 * ask for the current thread before any thread was created, so the host keeps
 * one object for that case and hands out its address. */
static char s_main_thread_storage[NN_THREAD_TYPE_SIZE];

/* A ThreadType pointer that the host does not own must never be dereferenced:
 * the guest can carry a value that was never a thread object. Only the host
 * owned objects may be read. */
static bool thread_object_owned(const void *thread) {
    if (!thread) return false;
    if (thread == (const void *)s_main_thread_storage) return true;
    pthread_mutex_lock(&s_threads_mutex);
    bool owned = find_thread_locked(thread) != NULL;
    pthread_mutex_unlock(&s_threads_mutex);
    return owned;
}

/* Keep guest worker threads off the highest-frequency prime cores so the
 * graphics translator owns them without migration churn. Excludes all CPUs
 * matching the highest max frequency when the SoC has distinct tiers (e.g.
 * 1+3+4 or 2+6). Opt-out via files/gfx-no-thread-prime-guard. */
static void thread_avoid_prime_core(void) {
#if defined(__ANDROID__)
    static int enabled = -1;
    static unsigned long keep_mask = 0;
    if (enabled < 0) {
        static const char *dirs[] = {
            "/storage/emulated/0/Android/data/org.snk.the1st/files",
            "/sdcard/Android/data/org.snk.the1st/files",
            "/storage/emulated/0/Android/data/org.ffrs.gamewindow/files",
        };
        int c = -1;
        const char *env_dir = getenv("FFRS_APP_FILES_DIR");
        if (env_dir && env_dir[0]) {
            char path[512];
            snprintf(path, sizeof(path), "%s/gfx-no-thread-prime-guard", env_dir);
            FILE *m = fopen(path, "rb");
            if (m) { c = fgetc(m); fclose(m); }
        }
        for (unsigned i = 0; c < 0 && i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
            char path[256];
            snprintf(path, sizeof(path), "%s/gfx-no-thread-prime-guard", dirs[i]);
            FILE *m = fopen(path, "rb");
            if (m) { c = fgetc(m); fclose(m); break; }
        }
        enabled = (c == '0' || c == '1') ? 0 : 1;
        long prime = 0, second = 0;
        long freqs[64] = {0};
        const long ncpu = sysconf(_SC_NPROCESSORS_CONF);
        for (long cpu = 0; cpu < ncpu && cpu < 64; ++cpu) {
            char fpath[128];
            snprintf(fpath, sizeof(fpath), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", cpu);
            FILE *f = fopen(fpath, "rb");
            if (!f) continue;
            long v = 0;
            if (fscanf(f, "%ld", &v) != 1) v = 0;
            fclose(f);
            if (v <= 0) continue;
            freqs[cpu] = v;
            if (v > prime) { second = prime; prime = v; }
            else if (v < prime && v > second) second = v;
        }
        if (prime > 0 && second > 0 && prime > second) {
            unsigned long mask = 0;
            for (long cpu = 0; cpu < ncpu && cpu < 64; ++cpu) {
                if (freqs[cpu] != prime) mask |= 1ul << cpu;
            }
            if (mask) {
                keep_mask = mask;
                fprintf(stderr, "[hle] thread prime-core guard on: prime_khz=%ld keep_mask=0x%lx\n",
                        prime, keep_mask);
            }
        }
    }
    if (!enabled || !keep_mask) return;
    unsigned long mask[128 / sizeof(unsigned long)];
    memset(mask, 0, sizeof(mask));
    mask[0] = keep_mask;
    syscall(__NR_sched_setaffinity, 0, sizeof(mask), mask);
#endif
}

static void *thread_worker(void *arg) {
    nso_host_thread *th = (nso_host_thread *)arg;
    s_current_host_thread=th;
    thread_avoid_prime_core();
    uint64_t tid = current_native_tid();

    pthread_mutex_lock(&th->mutex);
    th->tid = tid;
    if (th->guest_thread_type) {
        *(uint64_t *)((char *)th->guest_thread_type + NN_THREAD_ID_OFFSET) = tid;
    }
    th->ready = true;
    pthread_cond_broadcast(&th->ready_cond);

    while (!th->started) {
        pthread_cond_wait(&th->start_cond, &th->mutex);
    }
    pthread_mutex_unlock(&th->mutex);

    if (guest_process_bind_child_thread) {
        guest_process_bind_child_thread();
    }

    if (th->name[0]) {
#if defined(__ANDROID__)
        pthread_setname_np(pthread_self(), th->name);
#elif defined(__APPLE__)
        pthread_setname_np(th->name);
#endif
    }

    if (th->tp_mirror) {
        guest_tp_bind_current(th->tp_mirror);
        fprintf(stderr, "[hle] thread tid=%" PRIu64 " bound guest TP base=%p span=%zu\n",
                th->tid, (void *)guest_tp_mirror_base(th->tp_mirror), guest_tp_mirror_span(th->tp_mirror));
    }

    /* Guest frames live in the guest stack this thread was handed, not in the
     * host thread stack. The guest stack pointer starts at its top and grows
     * down, so the walkable range runs from the base to that top. */
    if (th->guest_sp && th->guest_stack_size) {
        nso_fault_scope_set_thread_stack(th->guest_sp - th->guest_stack_size, th->guest_sp);
    }

    nb_scope *scope = th->boundary_scope ? th->boundary_scope :
                      (guest_process_current_boundary ? guest_process_current_boundary() : NULL);
    if (scope && nb_call_child) {
        nb_registers pkt = {0};
        pkt.x[0] = (uint64_t)(uintptr_t)th->guest_arg;
        fprintf(stderr, "[hle] child thread tid=%" PRIu64 " entering guest_entry=%p sp=0x%" PRIxPTR " arg=%p\n",
                th->tid, (void *)th->guest_entry, th->guest_sp, th->guest_arg);
        nb_status s = nb_call_child(scope, (void (*)(void))th->guest_entry, &pkt, th->guest_sp);
        fprintf(stderr, "[hle] child thread tid=%" PRIu64 " returned from guest_entry status=%d x0=0x%" PRIx64 "\n",
                th->tid, s, pkt.x[0]);
    } else {
        if (th->guest_entry) {
            th->guest_entry(th->guest_arg);
        }
    }

    /* C++ TLS destructors may call imports and inspect both guest TLS domains.
     * Drain before the host pthread teardown loses those ownership records. */
    nso_exit_registry_thread_finalize();

    if (th->tp_mirror) {
        guest_tp_unbind_current();
        th->tp_mirror = NULL;
    }
    if (guest_process_unbind_child_thread) {
        guest_process_unbind_child_thread();
    }

    pthread_mutex_lock(&th->mutex);
    th->finished = true;
    if (th->guest_thread_type) {
        /* Verified SDK state byte: Created1, Started3, Finished4. */
        *(uint8_t *)((char *)th->guest_thread_type + NN_THREAD_STATE_OFFSET) = 4;
    }
    pthread_cond_broadcast(&th->done_cond);
    pthread_mutex_unlock(&th->mutex);

    return NULL;
}

int32_t nso_host_create_thread(void *thread, void (*entry)(void *), void *arg,
                               void *stack, size_t stack_size, int32_t priority) {
    if (!thread || !entry || !stack || stack_size < 16384) {
        fprintf(stderr, "[hle] CreateThread invalid params: t=%p entry=%p stack=%p size=%zu prio=%d\n",
                thread, (void *)entry, stack, stack_size, priority);
        return 0x64;
    }

    uintptr_t initial_sp = ((uintptr_t)stack + stack_size) & ~15ULL;

    guest_tp_template tpl = {0};
    if (!guest_process_current_tls_template || !guest_process_current_tls_template(&tpl) || tpl.total_size == 0) {
        tpl = (guest_tp_template){
            .initialized_data = NULL,
            .initialized_size = 0,
            .total_size = 0x1019,
            .alignment = 8,
            .reserved_header_size = 0x10,
        };
    }
    guest_tp_mirror *mirror = NULL;
    struct guest_tp_result tpres = guest_tp_mirror_create(&tpl, &mirror);
    if (tpres.status != GUEST_TP_OK || !mirror) {
        fprintf(stderr, "[hle] CreateThread failed to allocate guest TP mirror status=%d\n", tpres.status);
        return 0x64;
    }

    pthread_mutex_lock(&s_threads_mutex);
    if(find_thread_locked(thread)){
        pthread_mutex_unlock(&s_threads_mutex);guest_tp_mirror_free(mirror);
        fprintf(stderr,"[hle] CreateThread refused: live/reserved ThreadType=%p\n",thread);return 0x64;
    }
    nso_host_thread *th = NULL;
    for (int i = 0; i < MAX_HOST_THREADS; i++) {
        if (!s_host_threads[i].active) {
            th = &s_host_threads[i];
            break;
        }
    }
    if (!th) {
        pthread_mutex_unlock(&s_threads_mutex);
        guest_tp_mirror_free(mirror);
        fprintf(stderr, "[hle] CreateThread: out of thread slots\n");
        return 0x64;
    }

    /* A live/reserved record must be rejected before overwriting guest state. */
    memset(thread, 0, NN_THREAD_TYPE_SIZE);
    *(uint8_t *)((char *)thread + NN_THREAD_STATE_OFFSET) = 1;
    *(int16_t *)((char *)thread + NN_THREAD_PRIORITY_OFFSET) = (int16_t)priority;
    *(void **)((char *)thread + NN_THREAD_STACK_OFFSET) = stack;
    *(size_t *)((char *)thread + NN_THREAD_STACK_SIZE_OFFSET) = stack_size;
    *(void **)((char *)thread + NN_THREAD_ARG_OFFSET) = arg;
    *(void **)((char *)thread + NN_THREAD_ENTRY_OFFSET) = (void *)entry;
    ((char *)thread + NN_THREAD_NAME_BUF_OFFSET)[0] = '\0';
    *(const char **)((char *)thread + NN_THREAD_NAME_PTR_OFFSET) = (char *)thread + NN_THREAD_NAME_BUF_OFFSET;
    memset(th, 0, sizeof(*th));
    th->active = true;
    th->guest_thread_type = thread;
    th->guest_entry = entry;
    th->guest_arg = arg;
    th->guest_sp = initial_sp;
    th->guest_stack_size = stack_size;
    th->priority = priority;
    th->tp_mirror = mirror;
    th->boundary_scope = guest_process_current_boundary ? guest_process_current_boundary() : NULL;
    pthread_mutex_init(&th->mutex, NULL);
    pthread_cond_init(&th->start_cond, NULL);
    pthread_cond_init(&th->ready_cond, NULL);
    pthread_cond_init(&th->done_cond, NULL);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1024 * 1024);
    int rc = pthread_create(&th->host_thread, &attr, thread_worker, th);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        th->active = false;
        pthread_mutex_unlock(&s_threads_mutex);
        guest_tp_mirror_free(mirror);
        fprintf(stderr, "[hle] CreateThread: pthread_create failed rc=%d\n", rc);
        return 0x64;
    }

    pthread_mutex_lock(&th->mutex);
    while (!th->ready) {
        pthread_cond_wait(&th->ready_cond, &th->mutex);
    }
    uint64_t tid = th->tid;
    pthread_mutex_unlock(&th->mutex);
    pthread_mutex_unlock(&s_threads_mutex);

    fprintf(stderr, "[hle] nn::os::CreateThread: thread=%p entry=%p arg=%p stack=%p size=0x%zx prio=%d tid=%" PRIu64 "\n",
            thread, (void *)entry, arg, stack, stack_size, priority, tid);
    return 0;
}

int32_t nso_host_create_thread_7(void *thread, void (*entry)(void *), void *arg,
                                 void *stack, size_t stack_size, int32_t priority, int32_t ideal_core) {
    (void)ideal_core;
    return nso_host_create_thread(thread, entry, arg, stack, stack_size, priority);
}

void nso_host_start_thread(void *thread) {
    if (!thread) return;
    pthread_mutex_lock(&s_threads_mutex);
    nso_host_thread *th = find_thread_locked(thread);
    if (th) {
        pthread_mutex_lock(&th->mutex);
        th->started = true;
        *(uint8_t *)((char *)thread + NN_THREAD_STATE_OFFSET) = 3; /* Started */
        pthread_cond_signal(&th->start_cond);
        fprintf(stderr, "[hle] nn::os::StartThread: thread=%p tid=%" PRIu64 "\n", thread, th->tid);
        pthread_mutex_unlock(&th->mutex);
    }
    pthread_mutex_unlock(&s_threads_mutex);
}

/* The global registry protects join ownership and caller pins. The worker's
 * completion predicate stays under its own mutex. Never retain the registry
 * lock across a completion wait or pthread_join: the target/TLS destructors
 * can legitimately call other thread-registry APIs before returning. */
static nso_host_thread *acquire_thread_lifecycle(void *thread,int destroying) {
    pthread_mutex_lock(&s_threads_mutex);
    nso_host_thread *th = find_thread_locked(thread);
    if(th){
        pthread_mutex_lock(&th->mutex);
        bool finished=th->finished;
        pthread_mutex_unlock(&th->mutex);
        uint64_t caller_tid=current_native_tid();
        /* A completed native join can immediately recycle pthread_t/TID even
         * while the record is pinned by another lifecycle caller. TLS record
         * identity also rejects real self waits during pthread teardown after
         * finished was published; do not compare a completed pthread_t. */
        bool self=s_current_host_thread==th;
        if(self || (destroying&&th->destroying)){
            fprintf(stderr,"[hle] invalid thread lifecycle: reason=%s target=%p caller_tid=%" PRIu64 " target_tid=%" PRIu64 " finished=%d joining=%d joined=%d destroying=%d\n",
                self?"self wait/destroy":"concurrent DestroyThread",thread,caller_tid,th->tid,finished?1:0,th->joining?1:0,th->joined?1:0,th->destroying?1:0);abort();
        }
        if(destroying)th->destroying=true;
        th->lifecycle_users++;
    }
    pthread_mutex_unlock(&s_threads_mutex);return th;
}
static void join_thread_once(nso_host_thread *th) {
    pthread_mutex_lock(&th->mutex);
    while (!th->finished) {
        pthread_cond_wait(&th->done_cond, &th->mutex);
    }
    pthread_mutex_unlock(&th->mutex);
    pthread_mutex_lock(&s_threads_mutex);
    while(th->joining&&!th->joined)pthread_cond_wait(&s_threads_changed,&s_threads_mutex);
    if(th->joined){pthread_mutex_unlock(&s_threads_mutex);return;}
    th->joining=true;pthread_mutex_unlock(&s_threads_mutex);
    int result=pthread_join(th->host_thread,NULL);
    pthread_mutex_lock(&s_threads_mutex);
    if(result){fprintf(stderr,"[hle] pthread_join failed: target=%p tid=%" PRIu64 " error=%d\n",th->guest_thread_type,th->tid,result);abort();}
    th->joined=true;th->joining=false;pthread_cond_broadcast(&s_threads_changed);pthread_mutex_unlock(&s_threads_mutex);
}
void nso_host_wait_thread(void *thread) {
    if(!thread)return;nso_host_thread *th=acquire_thread_lifecycle(thread,0);if(!th)return;
    join_thread_once(th);
    pthread_mutex_lock(&s_threads_mutex);
    fprintf(stderr,"[hle] nn::os::WaitThread: thread=%p tid=%" PRIu64 " joined\n",thread,th->tid);
    th->lifecycle_users--;pthread_cond_broadcast(&s_threads_changed);pthread_mutex_unlock(&s_threads_mutex);
}

void nso_host_destroy_thread(void *thread) {
    if (!thread) return;
    nso_host_thread *th=acquire_thread_lifecycle(thread,1);
    if (th) {
        pthread_mutex_lock(&th->mutex);
            fprintf(stderr,"[hle] DestroyThread join begin thread=%p tid=%" PRIu64 " finished=%d\n",thread,th->tid,th->finished?1:0);
        pthread_mutex_unlock(&th->mutex);
        join_thread_once(th);
        pthread_mutex_lock(&s_threads_mutex);
        /* Retain active/reserved identity until every WaitThread pin retires.
         * A second concurrent Destroy is an invalid lifecycle and is refused
         * above, rather than racing two mutex/condition destroyers. */
        while(th->lifecycle_users!=1)pthread_cond_wait(&s_threads_changed,&s_threads_mutex);
        if (th->tp_mirror) {
            guest_tp_mirror_free(th->tp_mirror);
            th->tp_mirror = NULL;
        }
        pthread_mutex_destroy(&th->mutex);
        pthread_cond_destroy(&th->start_cond);
        pthread_cond_destroy(&th->ready_cond);
        pthread_cond_destroy(&th->done_cond);
        th->active = false;
        th->lifecycle_users=0;
        fprintf(stderr, "[hle] nn::os::DestroyThread: thread=%p\n", thread);
        *(uint8_t *)((char *)thread + NN_THREAD_STATE_OFFSET) = 0;
        pthread_cond_broadcast(&s_threads_changed);pthread_mutex_unlock(&s_threads_mutex);
    }
}

void nso_host_set_thread_name(void *thread, const char *name) {
    if (!thread) return;
    char *buf = (char *)thread + NN_THREAD_NAME_BUF_OFFSET;
    strncpy(buf, name ? name : "", 31);
    buf[31] = '\0';
    *(const char **)((char *)thread + NN_THREAD_NAME_PTR_OFFSET) = buf;

    pthread_mutex_lock(&s_threads_mutex);
    nso_host_thread *th = find_thread_locked(thread);
    if (th) {
        strncpy(th->name, buf, 31);
        th->name[31] = '\0';
#if defined(__ANDROID__)
        if (th->started && !th->finished) {
            pthread_setname_np(th->host_thread, th->name);
        }
#endif
    }
    pthread_mutex_unlock(&s_threads_mutex);
    fprintf(stderr, "[hle] nn::os::SetThreadName: thread=%p name='%s'\n", thread, buf);
}

void nso_host_set_thread_name_pointer(void *thread, const char *name) {
    if (!thread) return;
    *(const char **)((char *)thread + NN_THREAD_NAME_PTR_OFFSET) = name;
    fprintf(stderr, "[hle] nn::os::SetThreadNamePointer: thread=%p name='%s'\n", thread, name ? name : "");
}

const char *nso_host_get_thread_name_pointer(const void *thread) {
    if (!thread) return "";
    const char *p = *(const char **)((const char *)thread + NN_THREAD_NAME_PTR_OFFSET);
    return p ? p : "";
}

int32_t nso_host_get_thread_priority(const void *thread) {
    if (!thread) return 16;
    if (!thread_object_owned(thread)) {
        fprintf(stderr, "[hle] nn::os::GetThreadPriority: ThreadType=%p is not a host owned thread object; default priority returned\n",
                thread);
        return 16;
    }
    return *(const int16_t *)((const char *)thread + NN_THREAD_PRIORITY_OFFSET);
}

int32_t nso_host_get_thread_current_priority(const void *thread) {
    return nso_host_get_thread_priority(thread);
}

void nso_host_change_thread_priority(void *thread, int32_t priority) {
    if (!thread) return;
    *(int16_t *)((char *)thread + NN_THREAD_PRIORITY_OFFSET) = (int16_t)priority;
    pthread_mutex_lock(&s_threads_mutex);
    nso_host_thread *th = find_thread_locked(thread);
    if (th) th->priority = priority;
    pthread_mutex_unlock(&s_threads_mutex);
}

uint64_t nso_host_get_thread_id(const void *thread) {
    if (!thread) {
        return current_native_tid();
    }
    if (!thread_object_owned(thread)) {
        fprintf(stderr, "[hle] nn::os::GetThreadId: ThreadType=%p is not a host owned thread object; current native id returned\n",
                thread);
        return current_native_tid();
    }
    uint64_t tid = *(const uint64_t *)((const char *)thread + NN_THREAD_ID_OFFSET);
    if (tid != 0) return tid;
    pthread_mutex_lock(&s_threads_mutex);
    nso_host_thread *th = find_thread_locked(thread);
    if (th && th->tid != 0) tid = th->tid;
    pthread_mutex_unlock(&s_threads_mutex);
    return tid;
}

void nso_host_sleep_thread(int64_t nanoseconds) {
    if (nanoseconds <= 0) return;
    struct timespec ts = {
        .tv_sec = nanoseconds / 1000000000LL,
        .tv_nsec = nanoseconds % 1000000000LL
    };
    nanosleep(&ts, NULL);
}

void nso_host_yield_thread(void) {
    sched_yield();
}

void nso_host_set_thread_core_mask(void *thread, int32_t ideal_core, uint64_t affinity_mask) {
    (void)thread; (void)ideal_core; (void)affinity_mask;
}

void nso_host_get_thread_core_mask(int32_t *out_ideal_core, uint64_t *out_affinity_mask, const void *thread) {
    (void)thread;
    if (out_ideal_core) *out_ideal_core = -1;
    if (out_affinity_mask) *out_affinity_mask = 0x7ULL;
}

uint64_t nso_host_get_thread_available_core_mask(void) {
    return 0x7ULL;
}

void *nso_host_get_current_thread(void) {
    static _Thread_local void *last_logged_thread;
    static _Thread_local bool primary_logged;
    pthread_t self = pthread_self();
    pthread_mutex_lock(&s_threads_mutex);
    for (int i = 0; i < MAX_HOST_THREADS; i++) {
        if (s_host_threads[i].active && pthread_equal(s_host_threads[i].host_thread, self)) {
            void *t = s_host_threads[i].guest_thread_type;
            pthread_mutex_unlock(&s_threads_mutex);
            if (last_logged_thread != t) {
                last_logged_thread = t;
                fprintf(stderr, "[hle] nn::os::GetCurrentThread: registered ThreadType=%p\n", t);
            }
            return t;
        }
    }
    pthread_mutex_unlock(&s_threads_mutex);
    static bool s_main_inited = false;
    if (!primary_logged) {
        primary_logged = true;
        fprintf(stderr, "[hle] nn::os::GetCurrentThread: no registered host thread; primary ThreadType=%p\n",
                (void *)s_main_thread_storage);
    }
    if (!s_main_inited) {
        s_main_inited = true;
        *(uint8_t *)(s_main_thread_storage + NN_THREAD_STATE_OFFSET) = 2; /* Started */
        *(int16_t *)(s_main_thread_storage + NN_THREAD_PRIORITY_OFFSET) = 16;
        *(const char **)(s_main_thread_storage + NN_THREAD_NAME_PTR_OFFSET) = "MainThread";
        *(uint64_t *)(s_main_thread_storage + NN_THREAD_ID_OFFSET) = nso_host_get_thread_id(NULL);
    }
    return s_main_thread_storage;
}

int32_t nso_host_movie_get_thread_priority(void) {
    return 16;
}

void nso_host_movie_set_thread_priority(int32_t p) {
    (void)p;
}

/* movie::SetAllocator: the guest registers its own allocator with the SDK
 * movie library. The retail implementation is a forwarder inside the SDK's
 * movie module (subsdk0); this runtime never loads that module, so no real
 * movie library exists here to read the registration back. The registration is
 * still recorded faithfully, because it is the guest's real state change and
 * a later movie:: stub that actually allocates has to use the allocator the
 * guest chose rather than a host malloc. The guest callbacks are only stored:
 * invoking them from a host stub needs the guest thread and guest TLS context
 * and would corrupt the guest's thread state. */
static movie_alloc_fn s_movie_alloc = NULL;
static movie_free_fn s_movie_free = NULL;
static movie_realloc_fn s_movie_realloc = NULL;
static void *s_movie_allocator_userdata = NULL;

void nso_host_movie_set_allocator(movie_alloc_fn alloc, movie_free_fn free_fn,
                                  movie_realloc_fn realloc_fn, void *userdata) {
    s_movie_alloc = alloc;
    s_movie_free = free_fn;
    s_movie_realloc = realloc_fn;
    s_movie_allocator_userdata = userdata;
    fprintf(stderr, "[hle] movie::SetAllocator: alloc=%p free=%p realloc=%p userdata=%p\n",
            (void *)(uintptr_t)alloc, (void *)(uintptr_t)free_fn,
            (void *)(uintptr_t)realloc_fn, userdata);
}

movie_alloc_fn nso_host_movie_get_allocator(void) {
    return s_movie_alloc;
}

movie_free_fn nso_host_movie_get_deallocator(void) {
    return s_movie_free;
}

movie_realloc_fn nso_host_movie_get_reallocator(void) {
    return s_movie_realloc;
}

void *nso_host_movie_get_allocator_userdata(void) {
    return s_movie_allocator_userdata;
}

/* nv::SetGraphicsAllocator and nv::SetGraphicsDevtoolsAllocator: the guest
 * registers the allocator that the NVN graphics library will use for its
 * heap, once for the graphics library and once for its devtools channel.
 *
 * Both signatures are exactly the shape of the already bound
 * movie::SetAllocator (import 74), and the guest calls the two of them back
 * to back in one straight-line block (0x1434c90 and 0x1434ca4, with only the
 * argument setup in between), so both are reached on every boot.
 *
 * The guest callbacks are only stored, exactly like the movie registration:
 * invoking them from a host stub needs the guest thread and the guest TLS
 * context and would corrupt the guest's thread state. The registration is
 * still recorded faithfully, because it is the guest's real state change and
 * a later NVN stub that actually allocates has to use the allocator the
 * guest chose rather than a host malloc. */
static nv_alloc_fn s_nv_alloc = NULL;
static nv_free_fn s_nv_free = NULL;
static nv_realloc_fn s_nv_realloc = NULL;
static void *s_nv_allocator_userdata = NULL;
static nv_alloc_fn s_nv_devtools_alloc = NULL;
static nv_free_fn s_nv_devtools_free = NULL;
static nv_realloc_fn s_nv_devtools_realloc = NULL;
static void *s_nv_devtools_userdata = NULL;

static void record_nv_allocator(const char *label,nv_alloc_fn alloc,nv_free_fn free_fn,
                                 nv_realloc_fn realloc_fn,void *userdata,
                                 nv_alloc_fn *slot_alloc,nv_free_fn *slot_free,
                                 nv_realloc_fn *slot_realloc,void **slot_userdata) {
    *slot_alloc=alloc;
    *slot_free=free_fn;
    *slot_realloc=realloc_fn;
    *slot_userdata=userdata;
    fprintf(stderr,"[hle] %s: alloc=%p free=%p realloc=%p userdata=%p\n",label,
            (void *)(uintptr_t)alloc,(void *)(uintptr_t)free_fn,
            (void *)(uintptr_t)realloc_fn,userdata);
}

void nso_host_nv_set_graphics_allocator(nv_alloc_fn alloc,nv_free_fn free_fn,
                                         nv_realloc_fn realloc_fn,void *userdata) {
    record_nv_allocator("nv::SetGraphicsAllocator",alloc,free_fn,realloc_fn,userdata,
                        &s_nv_alloc,&s_nv_free,&s_nv_realloc,&s_nv_allocator_userdata);
}

void nso_host_nv_set_graphics_devtools_allocator(nv_alloc_fn alloc,nv_free_fn free_fn,
                                                  nv_realloc_fn realloc_fn,void *userdata) {
    record_nv_allocator("nv::SetGraphicsDevtoolsAllocator",alloc,free_fn,realloc_fn,userdata,
                        &s_nv_devtools_alloc,&s_nv_devtools_free,&s_nv_devtools_realloc,
                        &s_nv_devtools_userdata);
}

nv_alloc_fn nso_host_nv_get_graphics_allocator(void) { return s_nv_alloc; }
nv_free_fn nso_host_nv_get_graphics_deallocator(void) { return s_nv_free; }
nv_realloc_fn nso_host_nv_get_graphics_reallocator(void) { return s_nv_realloc; }
void *nso_host_nv_get_graphics_allocator_userdata(void) { return s_nv_allocator_userdata; }
nv_alloc_fn nso_host_nv_get_graphics_devtools_allocator(void) { return s_nv_devtools_alloc; }
nv_free_fn nso_host_nv_get_graphics_devtools_deallocator(void) { return s_nv_devtools_free; }
nv_realloc_fn nso_host_nv_get_graphics_devtools_reallocator(void) { return s_nv_devtools_realloc; }
void *nso_host_nv_get_graphics_devtools_userdata(void) { return s_nv_devtools_userdata; }

/* nv::InitializeGraphics (main NSO import index 352).
 *
 * The guest hands the NVN library its initialisation parameter block and
 * the size of that block, and the call has a single site (0x1434cb4) whose
 * result is never consumed, so the ABI is two arguments and no return:
 * x0 is the parameter block (the guest passes its own data at module offset
 * 0x82d6000) and x1 is the size (the guest passes 0x800000).
 *
 * The stub records both and does not claim that a graphics device exists:
 * the real NVN device is the T04 Vulkan bridge, which is not in this runtime
 * yet. The recorded values are what the guest actually asked for, so the
 * evidence stays usable once that bridge lands. */
static void *s_nv_initialize_graphics_param = NULL;
static uint64_t s_nv_initialize_graphics_size = 0;

void nso_host_nv_initialize_graphics(void *param,uint64_t size) {
    s_nv_initialize_graphics_param=param;
    s_nv_initialize_graphics_size=size;
    fprintf(stderr,"[hle] nv::InitializeGraphics: param=%p size=0x%" PRIx64 " recorded (no NVN graphics device exists in this runtime yet)\n",param,size);
}

void *nso_host_nv_get_initialize_graphics_param(void) { return s_nv_initialize_graphics_param; }
uint64_t nso_host_nv_get_initialize_graphics_size(void) { return s_nv_initialize_graphics_size; }

/* nvnBootstrapLoader (main NSO import index 353).
 *
 * This is the only NVN symbol the main NSO imports dynamically. Every other
 * NVN entry point is looked up at run time by name, through the
 * nvnDeviceGetProcAddress that this loader hands out. The guest code is
 * Unreal Engine's Switch NVNRHI (Platforms/Switch/Source/Runtime/NVNRHI/Private/
 * NVNManager.cpp) and it drives the loader from five call sites
 * (0x143541c, 0x1435438, 0x143544c, 0x143554c, 0x1435578) with exactly two
 * distinct name strings: "nvnDeviceInitialize" (0x63fd01f) and
 * "nvnDeviceGetProcAddress" (0x636485c).
 *
 * The loader has no mangled name, so it is a C function: one argument (the
 * name) and one result, a function pointer in x0.
 *
 * The device itself lives in src/graphics/nvn_device: the two level
 * dispatch, the builder, the timestamp and the platform backend (a real
 * Vulkan device on Android). What is left here is the import binding and the
 * counters the contract reads.
 *
 * The guest never checks the pointer it gets from nvnDeviceGetProcAddress
 * (the resolver at 0x1430e10 stores it and calls it later), so returning
 * NULL there would send the guest to pc=0. The device layer therefore never
 * returns NULL for a name in the nvn namespace: a name it does not implement
 * yet resolves to a trap that names the missing API and ends the run, and
 * every resolution is logged, because the resulting trace is the NVN surface
 * this game actually uses.
 */

/* nvnDeviceInitialize(nvnDevice*, nvnDeviceBuilder*): the guest reads the
 * low byte of the result and treats zero as failure
 * (0x14354b4: tst w0,#0xff).
 *
 * The device layer answers this. It reports success only when a real device
 * was created: on Android that is a Vulkan device, and on a host build
 * without a Vulkan implementation it reports failure, which is the truth
 * there. When it does report failure the guest raises its own fatal error
 * (Unreal Engine raises LowLevelFatalError at NVNManager.cpp line 1246,
 * "nvnDeviceInitialize failed") and calls nn::diag::detail::AbortImpl (main
 * NSO import index 12) from the failure path at 0x14355a0, whose branch at
 * 0x14355c4 appears in the guest backtrace. */

/* nvnDeviceFinalize(nvnDevice*): also answered by the device layer. */

/* nvnDeviceGetProcAddress(nvnDevice*, const char*): the guest looks every
 * other NVN entry point up by name through this, and never checks the
 * result, so the device layer never answers NULL inside the nvn namespace. */
void *nso_host_nvn_device_get_proc_address(void *device,const char *name) {
    return nvn_device_get_proc_address(device,name);
}

/* nvnBootstrapLoader(const char*): the guest asks for exactly two names.
 * Anything else is reported as not provided rather than silently answered. */
void *nso_host_nvn_bootstrap_loader(const char *name) {
    return nvn_bootstrap_loader(name);
}

uint64_t nso_host_nvn_resolved_count(void) {
    nvn_device_stats stats;
    nvn_device_get_stats(&stats);
    return stats.resolved;
}
uint64_t nso_host_nvn_call_count(void) {
    nvn_device_stats stats;
    nvn_device_get_stats(&stats);
    return stats.calls;
}

static nn_fs_alloc_fn s_fs_alloc = NULL;
static nn_fs_free_fn s_fs_free = NULL;

void nso_host_fs_set_allocator(nn_fs_alloc_fn alloc, nn_fs_free_fn free_fn) {
    s_fs_alloc = alloc;
    s_fs_free = free_fn;
    fprintf(stderr, "[hle] nn::fs::SetAllocator: alloc=%p free=%p\n", (void *)alloc, (void *)free_fn);
}

nn_fs_alloc_fn nso_host_fs_get_allocator(void) {
    return s_fs_alloc;
}

nn_fs_free_fn nso_host_fs_get_deallocator(void) {
    return s_fs_free;
}

int32_t nso_host_fs_query_mount_rom_cache_size(size_t *out_size) {
    if (!out_size) {
        fprintf(stderr, "[hle] nn::fs::QueryMountRomCacheSize: null out pointer\n");
        return 1;
    }
    *out_size = 0x10000; /* 64 KB cache size */
    fprintf(stderr, "[hle] nn::fs::QueryMountRomCacheSize: out_size=%p -> %zu (0x%zx)\n",
            (void *)out_size, *out_size, *out_size);
    return 0;
}

#define NSO_FS_MAX_MOUNTS 128
typedef struct {
    int in_use;
    int writable;
    char name[64];
    void *buffer;
    size_t size;
    char host_path[512];
} nso_fs_mount_entry;

static nso_fs_mount_entry s_fs_mounts[NSO_FS_MAX_MOUNTS];
static char s_fs_save_root[512];

/* This supplied game's NACP (SHA256 35cc8a0860219c72a1e480d6b378e1ee0
 * dc64e5f052569b7ae4e247ebf89a954), offsets 0x3080/0x3088. Field layout:
 * switchbrew/libnx nx/include/switch/nacp.h. These are the title's configured
 * sizes, not made-up free space. Crash-atomic save journaling is not yet
 * implemented; current Commit provides file/directory fsync durability. */
int32_t nso_host_fs_get_save_data_size(int64_t *size, int64_t *journal, const struct nso_local_uid *uid) {
    if (!size || !journal || !uid || !s_fs_save_root[0]) return 0x2a2;
    *size = 0xc00000;
    *journal = 0x100000;
    return 0;
}

int32_t nso_host_fs_set_save_root(const char *path) {
    if (!path || path[0] != '/' || strlen(path) >= sizeof(s_fs_save_root)) return 0x2a2;
    if (s_fs_save_root[0] && strcmp(path, s_fs_save_root)) return 0x2a2;
    strcpy(s_fs_save_root, path);
    return 0;
}

int32_t nso_host_fs_ensure_save_data(const struct nso_local_uid *uid) {
    struct stat st;
    if (!uid || !s_fs_save_root[0]) return 0x2a2;
    if (mkdir(s_fs_save_root, 0700) && errno != EEXIST) return 0x2a2;
    if (lstat(s_fs_save_root, &st) || !S_ISDIR(st.st_mode)) return 0x2a2;
    fprintf(stderr, "[hle] nn::fs::EnsureSaveData: owned local save directory '%s'\n", s_fs_save_root);
    return 0;
}

int32_t nso_host_fs_mount_save_data(const char *name, const struct nso_local_uid *uid) {
    if (!name || !name[0] || strlen(name) >= 64 || strpbrk(name, ":/\\") ||
        nso_host_fs_ensure_save_data(uid)) return 0x2a2;
    int slot = -1;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name)) return 0x2a2;
        if (!s_fs_mounts[i].in_use && slot < 0) slot = i;
    }
    if (slot < 0) return 0x2a2;
    nso_fs_mount_entry *mount = &s_fs_mounts[slot];
    memset(mount, 0, sizeof(*mount));
    strcpy(mount->name, name);
    strcpy(mount->host_path, s_fs_save_root);
    mount->writable = 1;
    mount->in_use = 1;
    fprintf(stderr, "[hle] nn::fs::MountSaveData: %s -> %s (runtime-local offline save)\n", name, mount->host_path);
    return 0;
}

int32_t nso_host_fs_mount_save_data_read_only(const char *name, uint64_t app_id, const struct nso_local_uid *uid) {
    (void)app_id;
    int32_t ret = nso_host_fs_mount_save_data(name, uid);
    fprintf(stderr, "[hle] nn::fs::MountSaveDataReadOnly: name=%s app=%#" PRIx64 " -> %d\n", name ? name : "null", app_id, ret);
    return ret;
}

int32_t nso_host_fs_extend_save_data(const struct nso_local_uid *uid, int64_t save_size, int64_t journal_size) {
    (void)uid; (void)save_size; (void)journal_size;
    fprintf(stderr, "[hle] nn::fs::ExtendSaveData: save_size=%" PRId64 " journal_size=%" PRId64 " -> returning 0\n", save_size, journal_size);
    return 0;
}

int32_t nso_host_fs_mount_rom(const char *name, void *buffer, size_t size) {
    if (!name || !name[0]) {
        fprintf(stderr, "[hle] nn::fs::MountRom: invalid or null name\n");
        return 1;
    }
    if (!buffer) {
        fprintf(stderr, "[hle] nn::fs::MountRom: null buffer pointer\n");
        return 1;
    }
    if (size < 0x10000) {
        fprintf(stderr, "[hle] nn::fs::MountRom: cache size %zu too small (min 65536)\n", size);
        return 1;
    }

    const char *resolved_path = NULL;
    const char *env_path = getenv("NN_FS_ROM_PATH");
    if (!env_path) env_path = getenv("ROMFS_PATH");

    if (env_path && env_path[0] && access(env_path, F_OK) == 0) {
        resolved_path = env_path;
    } else {
        static const char *const candidates[] = {
            "romfs",
            "./romfs",
            ".local/romfs",
            ".local/control_romfs",
            "/data/local/tmp/ffrs-rg477m-efd1123620814764ae32529c18081259/romfs",
            "/data/local/tmp/romfs",
            "."
        };
        for (size_t i = 0; i < sizeof(candidates)/sizeof(candidates[0]); i++) {
            if (access(candidates[i], F_OK) == 0) {
                resolved_path = candidates[i];
                break;
            }
        }
    }

    if (!resolved_path) {
        resolved_path = ".";
    }

    int slot = -1;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
            if (!s_fs_mounts[i].in_use) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        fprintf(stderr, "[hle] nn::fs::MountRom: out of mount slots\n");
        return 1;
    }

    s_fs_mounts[slot].in_use = 1;
    s_fs_mounts[slot].writable = 0;
    strncpy(s_fs_mounts[slot].name, name, sizeof(s_fs_mounts[slot].name) - 1);
    s_fs_mounts[slot].name[sizeof(s_fs_mounts[slot].name) - 1] = '\0';
    s_fs_mounts[slot].buffer = buffer;
    s_fs_mounts[slot].size = size;
    strncpy(s_fs_mounts[slot].host_path, resolved_path, sizeof(s_fs_mounts[slot].host_path) - 1);
    s_fs_mounts[slot].host_path[sizeof(s_fs_mounts[slot].host_path) - 1] = '\0';

    fprintf(stderr, "[hle] nn::fs::MountRom: mounted '%s' buffer=%p size=%zu (0x%zx) host_path='%s'\n",
            name, buffer, size, size, resolved_path);
    return 0;
}

int nso_host_fs_is_rom_mounted(const char *name) {
    if (!name) {
        for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
            if (s_fs_mounts[i].in_use) return 1;
        }
        return 0;
    }
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name)) return 1;
    }
    return 0;
}

const char *nso_host_fs_get_rom_mount_path(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name))
            return s_fs_mounts[i].host_path;
    }
    return NULL;
}

int32_t nso_host_fs_unmount(const char *name) {
    if (!name || !name[0]) {
        fprintf(stderr, "[hle] nn::fs::Unmount: invalid name\n");
        return 1;
    }
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name)) {
            s_fs_mounts[i].in_use = 0;
            fprintf(stderr, "[hle] nn::fs::Unmount: unmounted '%s'\n", name);
            return 0;
        }
    }
    fprintf(stderr, "[hle] nn::fs::Unmount: name '%s' not found\n", name);
    return 0;
}

#define NSO_FS_MAX_OPEN_FILES 128

typedef struct {
    int in_use;
    int fd;
    int mode;
    int dirty;
    int closing;
    uint32_t active_reads;
    int64_t file_size;
    char nn_path[256];
    char host_path[512];
} nso_fs_file_entry;

static nso_fs_file_entry s_fs_open_files[NSO_FS_MAX_OPEN_FILES];
static pthread_mutex_t s_fs_file_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_fs_file_cond = PTHREAD_COND_INITIALIZER;
static uint64_t s_fs_read_total_bytes;
static uint32_t s_fs_read_count;
static int s_fs_closed_write_error;

int nso_host_fs_resolve_path(const char *nn_path, char *out_host_path, size_t out_size) {
    if (!nn_path || !out_host_path || out_size == 0) return -1;

    const char *colon = strchr(nn_path, ':');
    const char *subpath = NULL;
    const char *mount_host_path = NULL;

    if (colon) {
        char mount_name[64];
        size_t mlen = (size_t)(colon - nn_path);
        if (mlen >= sizeof(mount_name)) mlen = sizeof(mount_name) - 1;
        memcpy(mount_name, nn_path, mlen);
        mount_name[mlen] = '\0';

        subpath = colon + 1;
        while (*subpath == '/' || *subpath == '\\') subpath++;

        for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
            if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, mount_name)) {
                mount_host_path = s_fs_mounts[i].host_path;
                break;
            }
        }
        if (!mount_host_path) {
            fprintf(stderr, "[hle] resolve_fs_path: mount '%s' not found for '%s'\n", mount_name, nn_path);
            return -1;
        }
    } else {
        subpath = nn_path;
        while (*subpath == '/' || *subpath == '\\') subpath++;
        for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
            if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, "rom")) {
                mount_host_path = s_fs_mounts[i].host_path;
                break;
            }
        }
        if (!mount_host_path) {
            mount_host_path = ".";
        }
    }

    char norm_subpath[512];
    size_t j = 0;
    for (size_t i = 0; subpath[i] && j + 1 < sizeof(norm_subpath); i++) {
        norm_subpath[j++] = (subpath[i] == '\\') ? '/' : subpath[i];
    }
    norm_subpath[j] = '\0';
    if (subpath[strlen(norm_subpath)] || strstr(norm_subpath, "../") ||
        !strcmp(norm_subpath, "..") || (strlen(norm_subpath) >= 3 &&
        !strcmp(norm_subpath + strlen(norm_subpath) - 3, "/.."))) return -1;

    if (norm_subpath[0] == '\0') {
        snprintf(out_host_path, out_size, "%s", mount_host_path);
    } else {
        if (snprintf(out_host_path, out_size, "%s/%s", mount_host_path, norm_subpath) >= (int)out_size) return -1;
    }
    return 0;
}

static inline int resolve_fs_path(const char *nn_path, char *out_host_path, size_t out_size) {
    return nso_host_fs_resolve_path(nn_path, out_host_path, out_size);
}

static int fs_path_is_writable(const char *path) {
    const char *colon = path ? strchr(path, ':') : NULL;
    if (!colon) return 0;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++) {
        nso_fs_mount_entry *m = &s_fs_mounts[i];
        if (m->in_use && m->writable && strlen(m->name) == (size_t)(colon - path) &&
            !strncmp(path, m->name, (size_t)(colon - path))) return 1;
    }
    return 0;
}

int32_t nso_host_fs_get_free_space_size(int64_t *size, const char *path) {
    char host_path[512];
    struct statvfs stats;
    if (!size || resolve_fs_path(path, host_path, sizeof(host_path)) || statvfs(host_path, &stats)) return 0x2a2;
    *size = (int64_t)stats.f_bavail * stats.f_frsize;
    return 0;
}

static nso_fs_file_entry *allocate_file_slot(void) {
    for (int i = 0; i < NSO_FS_MAX_OPEN_FILES; i++) {
        if (!s_fs_open_files[i].in_use) {
            s_fs_open_files[i].in_use = 1;
            s_fs_open_files[i].fd = -1;
            s_fs_open_files[i].dirty = 0;
            s_fs_open_files[i].closing = 0;
            s_fs_open_files[i].active_reads = 0;
            return &s_fs_open_files[i];
        }
    }
    return NULL;
}

static nso_fs_file_entry *validate_file_handle(nn_fs_file_handle handle) {
    if (!handle.handle) return NULL;
    uintptr_t ptr = (uintptr_t)handle.handle;
    uintptr_t base = (uintptr_t)&s_fs_open_files[0];
    uintptr_t size = sizeof(nso_fs_file_entry);
    if (ptr < base || ptr >= base + NSO_FS_MAX_OPEN_FILES * size) return NULL;
    if ((ptr - base) % size != 0) return NULL;
    nso_fs_file_entry *entry = (nso_fs_file_entry *)handle.handle;
    if (!entry->in_use || entry->closing || entry->fd < 0) return NULL;
    return entry;
}

int32_t nso_host_fs_open_file(nn_fs_file_handle *out_handle, const char *path, int32_t mode) {
    if (!out_handle || !path) {
        fprintf(stderr, "[hle] nn::fs::OpenFile: null pointer argument (out_handle=%p, path=%p)\n",
                (void *)out_handle, (const void *)path);
        return 1;
    }
    if (path[0] == '\0') {
        fprintf(stderr, "[hle] nn::fs::OpenFile: empty path\n");
        return 0x202; /* ResultPathNotFound */
    }
    if ((mode & 2) && !fs_path_is_writable(path)) return 0x2a2;

    char host_path[512];
    if (resolve_fs_path(path, host_path, sizeof(host_path)) != 0) {
        fprintf(stderr, "[hle] nn::fs::OpenFile: path='%s' mode=%d -> resolve mount failed\n", path, mode);
        return 0x202; /* ResultPathNotFound */
    }

    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = allocate_file_slot();
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::OpenFile: path='%s' -> out of file slots\n", path);
        return 1;
    }

    int flags = 0;
    if ((mode & 1) && (mode & 2)) {
        flags = O_RDWR;
    } else if (mode & 2) {
        flags = O_WRONLY;
    } else {
        flags = O_RDONLY;
    }
    if (mode & 4) {
        flags |= O_APPEND;
    }
#if defined(O_CLOEXEC)
    flags |= O_CLOEXEC;
#endif

    int fd = open(host_path, flags);
    if (fd < 0) {
        entry->in_use = 0;
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::OpenFile: path='%s' mode=%d (host_path='%s') -> open failed errno=%d (%s)\n",
                path, mode, host_path, errno, strerror(errno));
        return 0x202; /* ResultPathNotFound */
    }

    struct stat st;
    int64_t fsz = 0;
    if (fstat(fd, &st) == 0) {
        fsz = (int64_t)st.st_size;
    }
    entry->fd = fd;
    entry->mode = mode;
    entry->file_size = fsz;
    strncpy(entry->nn_path, path, sizeof(entry->nn_path) - 1);
    entry->nn_path[sizeof(entry->nn_path) - 1] = '\0';
    strncpy(entry->host_path, host_path, sizeof(entry->host_path) - 1);
    entry->host_path[sizeof(entry->host_path) - 1] = '\0';

    out_handle->handle = (void *)entry;
    pthread_mutex_unlock(&s_fs_file_mutex);

    fprintf(stderr, "[hle] nn::fs::OpenFile: path='%s' mode=%d (host_path='%s') size=%lld -> handle=%p (fd=%d)\n",
            path, mode, host_path, (long long)fsz, (void *)entry, fd);
    return 0;
}

int32_t nso_host_fs_get_file_size(int64_t *out_size, nn_fs_file_handle handle) {
    if (!out_size) {
        fprintf(stderr, "[hle] nn::fs::GetFileSize: null out pointer\n");
        return 1;
    }
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::GetFileSize: invalid file handle %p\n", handle.handle);
        return 1;
    }
    struct stat st;
    if (fstat(entry->fd, &st) == 0) {
        entry->file_size = (int64_t)st.st_size;
    }
    *out_size = entry->file_size;
    pthread_mutex_unlock(&s_fs_file_mutex);
    fprintf(stderr, "[hle] nn::fs::GetFileSize: handle=%p size=%lld\n", handle.handle, (long long)*out_size);
    return 0;
}

typedef struct {
    nso_fs_file_entry *entry;
    ssize_t bytes;
    uint64_t total_bytes;
    uint32_t count;
} nso_fs_read_scope;

/* Also runs if a host thread is cancelled in pread, so close can progress. */
static void nso_fs_finish_read(void *opaque) {
    nso_fs_read_scope *scope = (nso_fs_read_scope *)opaque;
    pthread_mutex_lock(&s_fs_file_mutex);
    scope->entry->active_reads--;
    if (scope->entry->closing && !scope->entry->active_reads) pthread_cond_broadcast(&s_fs_file_cond);
    if (scope->bytes >= 0) {
        s_fs_read_total_bytes += (uint64_t)scope->bytes;
        scope->total_bytes = s_fs_read_total_bytes;
        scope->count = ++s_fs_read_count;
    }
    pthread_mutex_unlock(&s_fs_file_mutex);
}

int32_t nso_host_fs_read_file(size_t *out_bytes_read, nn_fs_file_handle handle, int64_t offset, void *buffer, size_t size) {
    if (!buffer) {
        fprintf(stderr, "[hle] nn::fs::ReadFile: null buffer pointer\n");
        return 1;
    }
    if (offset < 0) {
        fprintf(stderr, "[hle] nn::fs::ReadFile: negative offset %lld\n", (long long)offset);
        return 1;
    }
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::ReadFile: invalid file handle %p\n", handle.handle);
        return 1;
    }
    if (entry->active_reads == UINT32_MAX) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        return 1;
    }
    int fd = entry->fd;
    entry->active_reads++;
    nso_fs_read_scope scope = {entry, -1, 0, 0};
    pthread_mutex_unlock(&s_fs_file_mutex);

    ssize_t n;
    int read_errno;
    pthread_cleanup_push(nso_fs_finish_read, &scope);
    // Kernel writes return EFAULT on tracked read-only pages instead of faulting.
    int dirty_lease = xbg_dirty_write_begin && xbg_dirty_write_end ? xbg_dirty_write_begin(buffer, size) : 0;
    if (size && xbg_wtrack_prepare) xbg_wtrack_prepare(buffer, size);
    n = pread(fd, buffer, size, (off_t)offset);
    read_errno = errno;
    if (xbg_dirty_write_end) xbg_dirty_write_end(dirty_lease);
    scope.bytes = n;
    pthread_cleanup_pop(1);
    errno = read_errno;
    if (n < 0) {
        fprintf(stderr, "[hle] nn::fs::ReadFile: pread failed fd=%d offset=%lld size=%zu errno=%d (%s)\n",
                fd, (long long)offset, size, read_errno, strerror(read_errno));
        return 1;
    }
    if (out_bytes_read) {
        *out_bytes_read = (size_t)n;
    }
    if (scope.count <= 20 || (scope.count & 511) == 0) {
        fprintf(stderr, "[hle] nn::fs::ReadFile: count=%u total_mb=%llu last=[handle=%p offset=%lld req_size=%zu read_bytes=%zd]\n",
                scope.count, (unsigned long long)(scope.total_bytes / (1024 * 1024)),
                handle.handle, (long long)offset, size, n);
    }
    return 0;
}

int32_t nso_host_fs_read_file_no_out(nn_fs_file_handle handle, int64_t offset, void *buffer, size_t size) {
    return nso_host_fs_read_file(NULL, handle, offset, buffer, size);
}

/* pthread_cond_wait reacquires the mutex before cancellation cleanup. */
static void nso_fs_cancel_close_wait(void *opaque) {
    nso_fs_file_entry *entry = (nso_fs_file_entry *)opaque;
    entry->closing = 0;
    pthread_mutex_unlock(&s_fs_file_mutex);
}

void nso_host_fs_close_file(nn_fs_file_handle handle) {
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::CloseFile: invalid file handle %p\n", handle.handle);
        return;
    }
    int fd = entry->fd;
    entry->closing = 1;
    pthread_cleanup_push(nso_fs_cancel_close_wait, entry);
    while (entry->active_reads) pthread_cond_wait(&s_fs_file_cond, &s_fs_file_mutex);
    pthread_cleanup_pop(0);
    char path[256];
    strncpy(path, entry->nn_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';

    int mode = entry->mode;
    int dirty = entry->dirty;
    pthread_mutex_unlock(&s_fs_file_mutex);
    int sync_error = 0;
    if (fd >= 0) {
        if ((mode & 2) && dirty && fsync(fd)) {
            sync_error = 1;
            fprintf(stderr, "[hle] nn::fs::CloseFile: writable file sync failed errno=%d\n", errno);
        }
        if (close(fd) && (mode & 2)) sync_error = 1;
    }
    pthread_mutex_lock(&s_fs_file_mutex);
    if (sync_error) s_fs_closed_write_error = 1;
    entry->in_use = 0;
    entry->fd = -1;
    entry->dirty = 0;
    entry->closing = 0;
    pthread_cond_broadcast(&s_fs_file_cond);
    pthread_mutex_unlock(&s_fs_file_mutex);
    fprintf(stderr, "[hle] nn::fs::CloseFile: closed handle=%p (path='%s')\n", handle.handle, path);
}

int32_t nso_host_fs_flush_file(nn_fs_file_handle handle) {
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::FlushFile: invalid file handle %p\n", handle.handle);
        return 1;
    }
    int fd = entry->fd;
    entry->active_reads++;
    pthread_mutex_unlock(&s_fs_file_mutex);

    int result = fsync(fd);
    pthread_mutex_lock(&s_fs_file_mutex);
    if (entry->active_reads) entry->active_reads--;
    if (entry->closing && !entry->active_reads) pthread_cond_broadcast(&s_fs_file_cond);
    if (!result && entry->in_use && entry->fd == fd) entry->dirty = 0;
    pthread_mutex_unlock(&s_fs_file_mutex);
    if (result) return 0x2a2;
    fprintf(stderr, "[hle] nn::fs::FlushFile: flushed handle=%p\n", handle.handle);
    return 0;
}

int32_t nso_host_fs_set_file_size(nn_fs_file_handle handle, int64_t size) {
    if (size < 0) return 1;
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::SetFileSize: invalid file handle %p\n", handle.handle);
        return 1;
    }
    int fd = entry->fd;
    int res = ftruncate(fd, (off_t)size);
    if (res == 0) {
        entry->file_size = size;
        if (entry->mode & 2) entry->dirty = 1;
    }
    pthread_mutex_unlock(&s_fs_file_mutex);
    fprintf(stderr, "[hle] nn::fs::SetFileSize: handle=%p size=%lld res=%d\n", handle.handle, (long long)size, res);
    return res == 0 ? 0 : 1;
}

int32_t nso_host_fs_write_file(nn_fs_file_handle handle, int64_t offset, const void *data, size_t size, const void *option) {
    (void)option;
    if (!data || offset < 0) return 1;
    pthread_mutex_lock(&s_fs_file_mutex);
    nso_fs_file_entry *entry = validate_file_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_file_mutex);
        fprintf(stderr, "[hle] nn::fs::WriteFile: invalid file handle %p\n", handle.handle);
        return 1;
    }
    int fd = entry->fd;
    if (entry->mode & 2) entry->dirty = 1;
    ssize_t n = pwrite(fd, data, size, (off_t)offset);
    pthread_mutex_unlock(&s_fs_file_mutex);
    if (n < 0 || (size_t)n != size) {
        fprintf(stderr, "[hle] nn::fs::WriteFile: pwrite failed fd=%d size=%zu written=%zd\n", fd, size, n);
        return 1;
    }
    fprintf(stderr, "[hle] nn::fs::WriteFile: handle=%p offset=%lld size=%zu\n", handle.handle, (long long)offset, size);
    return 0;
}

int32_t nso_host_fs_get_entry_type(int32_t *out_entry_type, const char *path) {
    if (!out_entry_type || !path) {
        fprintf(stderr, "[hle] nn::fs::GetEntryType: null pointer argument\n");
        return 1;
    }
    char host_path[512];
    if (resolve_fs_path(path, host_path, sizeof(host_path)) != 0) {
        fprintf(stderr, "[hle] nn::fs::GetEntryType: resolve failed for '%s'\n", path);
        return 0x202; /* ResultPathNotFound */
    }
    struct stat st;
    if (stat(host_path, &st) != 0) {
        fprintf(stderr, "[hle] nn::fs::GetEntryType: path='%s' (host_path='%s') stat failed errno=%d\n",
                path, host_path, errno);
        return 0x202; /* ResultPathNotFound */
    }
    if (S_ISDIR(st.st_mode)) {
        *out_entry_type = 0; /* Directory */
    } else {
        *out_entry_type = 1; /* File */
    }
    fprintf(stderr, "[hle] nn::fs::GetEntryType: path='%s' (host_path='%s') -> %s (%d)\n",
            path, host_path, *out_entry_type == 0 ? "Directory" : "File", *out_entry_type);
    return 0;
}

_Static_assert(sizeof(nn_fs_directory_entry) == 0x310, "nn_fs_directory_entry size must be 0x310");
_Static_assert(offsetof(nn_fs_directory_entry, name) == 0, "name offset");
_Static_assert(offsetof(nn_fs_directory_entry, type) == 0x304, "type offset");
_Static_assert(offsetof(nn_fs_directory_entry, file_size) == 0x308, "file_size offset");

#define NSO_FS_MAX_OPEN_DIRS 64

typedef struct {
    int in_use;
    int mode;
    char nn_path[256];
    char host_path[512];
    nn_fs_directory_entry *entries;
    size_t total_entries;
    size_t cursor;
} nso_fs_dir_entry;

static nso_fs_dir_entry s_fs_open_dirs[NSO_FS_MAX_OPEN_DIRS];
static pthread_mutex_t s_fs_dir_mutex = PTHREAD_MUTEX_INITIALIZER;

static nso_fs_dir_entry *allocate_dir_slot(void) {
    for (int i = 0; i < NSO_FS_MAX_OPEN_DIRS; i++) {
        if (!s_fs_open_dirs[i].in_use) {
            s_fs_open_dirs[i].in_use = 1;
            s_fs_open_dirs[i].entries = NULL;
            s_fs_open_dirs[i].total_entries = 0;
            s_fs_open_dirs[i].cursor = 0;
            return &s_fs_open_dirs[i];
        }
    }
    return NULL;
}

static nso_fs_dir_entry *validate_dir_handle(nn_fs_directory_handle handle) {
    if (!handle.handle) return NULL;
    uintptr_t ptr = (uintptr_t)handle.handle;
    uintptr_t base = (uintptr_t)&s_fs_open_dirs[0];
    uintptr_t size = sizeof(nso_fs_dir_entry);
    if (ptr < base || ptr >= base + NSO_FS_MAX_OPEN_DIRS * size) return NULL;
    if ((ptr - base) % size != 0) return NULL;
    nso_fs_dir_entry *entry = (nso_fs_dir_entry *)handle.handle;
    if (!entry->in_use) return NULL;
    return entry;
}

int32_t nso_host_fs_open_directory(nn_fs_directory_handle *out_handle, const char *path, int32_t mode) {
    if (!out_handle || !path) {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: null pointer argument (out_handle=%p, path=%p)\n",
                (void *)out_handle, (const void *)path);
        return 1;
    }
    if (path[0] == '\0') {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: empty path\n");
        return 0x202; /* ResultPathNotFound */
    }

    char host_path[512];
    if (resolve_fs_path(path, host_path, sizeof(host_path)) != 0) {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' mode=%d -> resolve mount failed\n", path, mode);
        return 0x202; /* ResultPathNotFound */
    }

    struct stat st;
    if (stat(host_path, &st) != 0) {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' mode=%d (host_path='%s') stat failed errno=%d (%s)\n",
                path, mode, host_path, errno, strerror(errno));
        return 0x202; /* ResultPathNotFound */
    }

    if (!S_ISDIR(st.st_mode)) {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' mode=%d (host_path='%s') is not a directory (mode=0%o)\n",
                path, mode, host_path, st.st_mode);
        return 0x202; /* ResultPathNotFound */
    }

    DIR *d = opendir(host_path);
    if (!d) {
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' mode=%d (host_path='%s') opendir failed errno=%d (%s)\n",
                path, mode, host_path, errno, strerror(errno));
        return 0x202;
    }

    /* Pass 1: count matching entries */
    size_t count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;

        char child_path[1024];
        snprintf(child_path, sizeof(child_path), "%s/%s", host_path, de->d_name);
        struct stat cst;
        if (stat(child_path, &cst) != 0) continue;

        int is_dir = S_ISDIR(cst.st_mode);
        if (is_dir && !(mode & 1)) continue;
        if (!is_dir && !(mode & 2)) continue;
        count++;
    }

    nn_fs_directory_entry *entries_buf = NULL;
    if (count > 0) {
        entries_buf = (nn_fs_directory_entry *)calloc(count, sizeof(nn_fs_directory_entry));
        if (!entries_buf) {
            closedir(d);
            fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' calloc failed for %zu entries\n", path, count);
            return 1;
        }

        rewinddir(d);
        size_t idx = 0;
        while ((de = readdir(d)) != NULL && idx < count) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;

            char child_path[1024];
            snprintf(child_path, sizeof(child_path), "%s/%s", host_path, de->d_name);
            struct stat cst;
            if (stat(child_path, &cst) != 0) continue;

            int is_dir = S_ISDIR(cst.st_mode);
            if (is_dir && !(mode & 1)) continue;
            if (!is_dir && !(mode & 2)) continue;

            memset(&entries_buf[idx], 0, sizeof(nn_fs_directory_entry));
            strncpy(entries_buf[idx].name, de->d_name, sizeof(entries_buf[idx].name) - 1);
            entries_buf[idx].name[sizeof(entries_buf[idx].name) - 1] = '\0';
            entries_buf[idx].type = is_dir ? 0 : 1;
            entries_buf[idx].file_size = is_dir ? 0 : (int64_t)cst.st_size;
            idx++;
        }
        count = idx;
    }
    closedir(d);

    pthread_mutex_lock(&s_fs_dir_mutex);
    nso_fs_dir_entry *entry = allocate_dir_slot();
    if (!entry) {
        pthread_mutex_unlock(&s_fs_dir_mutex);
        if (entries_buf) free(entries_buf);
        fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' -> out of directory slots\n", path);
        return 1;
    }

    entry->mode = mode;
    strncpy(entry->nn_path, path, sizeof(entry->nn_path) - 1);
    entry->nn_path[sizeof(entry->nn_path) - 1] = '\0';
    strncpy(entry->host_path, host_path, sizeof(entry->host_path) - 1);
    entry->host_path[sizeof(entry->host_path) - 1] = '\0';
    entry->entries = entries_buf;
    entry->total_entries = count;
    entry->cursor = 0;

    out_handle->handle = (void *)entry;
    pthread_mutex_unlock(&s_fs_dir_mutex);

    fprintf(stderr, "[hle] nn::fs::OpenDirectory: path='%s' mode=%d (host_path='%s') total_entries=%zu -> handle=%p\n",
            path, mode, host_path, count, (void *)entry);
    return 0;
}

int32_t nso_host_fs_get_directory_entry_count(int64_t *out_count, nn_fs_directory_handle handle) {
    if (!out_count) {
        fprintf(stderr, "[hle] nn::fs::GetDirectoryEntryCount: null out_count pointer\n");
        return 1;
    }
    pthread_mutex_lock(&s_fs_dir_mutex);
    nso_fs_dir_entry *entry = validate_dir_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_dir_mutex);
        fprintf(stderr, "[hle] nn::fs::GetDirectoryEntryCount: invalid directory handle %p\n", handle.handle);
        return 1;
    }
    *out_count = (int64_t)entry->total_entries;
    pthread_mutex_unlock(&s_fs_dir_mutex);

    fprintf(stderr, "[hle] nn::fs::GetDirectoryEntryCount: handle=%p -> count=%lld\n",
            handle.handle, (long long)*out_count);
    return 0;
}

int32_t nso_host_fs_read_directory(int64_t *out_entries_read, nn_fs_directory_entry *entries,
                                   nn_fs_directory_handle handle, int64_t max_entries) {
    if (!entries) {
        fprintf(stderr, "[hle] nn::fs::ReadDirectory: null entries buffer\n");
        return 1;
    }
    if (max_entries <= 0) {
        if (out_entries_read) *out_entries_read = 0;
        return 0;
    }
    pthread_mutex_lock(&s_fs_dir_mutex);
    nso_fs_dir_entry *entry = validate_dir_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_dir_mutex);
        fprintf(stderr, "[hle] nn::fs::ReadDirectory: invalid directory handle %p\n", handle.handle);
        return 1;
    }

    size_t available = 0;
    if (entry->cursor < entry->total_entries) {
        available = entry->total_entries - entry->cursor;
    }
    size_t to_read = (size_t)max_entries;
    if (to_read > available) {
        to_read = available;
    }

    for (size_t i = 0; i < to_read; i++) {
        memcpy(&entries[i], &entry->entries[entry->cursor + i], sizeof(nn_fs_directory_entry));
    }
    entry->cursor += to_read;
    size_t cur = entry->cursor;
    size_t tot = entry->total_entries;
    pthread_mutex_unlock(&s_fs_dir_mutex);

    if (out_entries_read) {
        *out_entries_read = (int64_t)to_read;
    }
    fprintf(stderr, "[hle] nn::fs::ReadDirectory: handle=%p req_max=%lld read_entries=%zu (cursor=%zu/%zu)\n",
            handle.handle, (long long)max_entries, to_read, cur, tot);
    return 0;
}

void nso_host_fs_close_directory(nn_fs_directory_handle handle) {
    pthread_mutex_lock(&s_fs_dir_mutex);
    nso_fs_dir_entry *entry = validate_dir_handle(handle);
    if (!entry) {
        pthread_mutex_unlock(&s_fs_dir_mutex);
        fprintf(stderr, "[hle] nn::fs::CloseDirectory: invalid directory handle %p\n", handle.handle);
        return;
    }
    char path[256];
    strncpy(path, entry->nn_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';

    if (entry->entries) {
        free(entry->entries);
        entry->entries = NULL;
    }
    entry->in_use = 0;
    entry->total_entries = 0;
    entry->cursor = 0;
    pthread_mutex_unlock(&s_fs_dir_mutex);

    fprintf(stderr, "[hle] nn::fs::CloseDirectory: closed handle=%p (path='%s')\n", handle.handle, path);
}

int32_t nso_host_fs_create_directory(const char *path) {
    if (!fs_path_is_writable(path)) return 0x2a2;
    if (!path) {
        fprintf(stderr, "[hle] nn::fs::CreateDirectory: null path argument\n");
        return 1;
    }
    char host_path[512];
    if (resolve_fs_path(path, host_path, sizeof(host_path)) != 0) {
        fprintf(stderr, "[hle] nn::fs::CreateDirectory: resolve failed for '%s'\n", path);
        return 0x202;
    }
    struct stat st;
    if (stat(host_path, &st) == 0) {
        fprintf(stderr, "[hle] nn::fs::CreateDirectory: path='%s' already exists (host_path='%s')\n", path, host_path);
        return 0x402; /* ResultPathAlreadyExists */
    }
    if (mkdir(host_path, 0755) != 0) {
        fprintf(stderr, "[hle] nn::fs::CreateDirectory: path='%s' (host_path='%s') mkdir failed errno=%d (%s)\n",
                path, host_path, errno, strerror(errno));
        return 0x202;
    }
    fprintf(stderr, "[hle] nn::fs::CreateDirectory: path='%s' (host_path='%s') created\n", path, host_path);
    return 0;
}

int32_t nso_host_fs_create_file(const char *path, int64_t size) {
    char host_path[512];
    if (size < 0 || !fs_path_is_writable(path) ||
        resolve_fs_path(path, host_path, sizeof(host_path))) return 0x2a2;
    int fd = open(host_path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return errno == EEXIST ? 0x402 : 0x202;
    int result = ftruncate(fd, (off_t)size);
    if (!result && fsync(fd)) result = -1;
    if (close(fd)) result = -1;
    if (result) {
        pthread_mutex_lock(&s_fs_file_mutex);
        s_fs_closed_write_error = 1;
        pthread_mutex_unlock(&s_fs_file_mutex);
    }
    return result ? 0x2a2 : 0;
}

int32_t nso_host_fs_commit_save_data(const char *name) {
    if (!name) return 0x2a2;
    nso_fs_mount_entry *mount = NULL;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; i++)
        if (s_fs_mounts[i].in_use && s_fs_mounts[i].writable && !strcmp(s_fs_mounts[i].name, name))
            mount = &s_fs_mounts[i];
    if (!mount) return 0x2a2;
    pthread_mutex_lock(&s_fs_file_mutex);
    int result = s_fs_closed_write_error ? 0x2a2 : 0;
    for (;;) {
        int closing_writers = 0;
        for (int i = 0; i < NSO_FS_MAX_OPEN_FILES; i++) {
            nso_fs_file_entry *file = &s_fs_open_files[i];
            if (file->in_use && (file->mode & 2) && file->closing) closing_writers++;
        }
        if (!closing_writers) break;
        pthread_cond_wait(&s_fs_file_cond, &s_fs_file_mutex);
    }
    int fds[NSO_FS_MAX_OPEN_FILES];
    nso_fs_file_entry *pinned[NSO_FS_MAX_OPEN_FILES];
    int pinned_count = 0;
    for (int i = 0; i < NSO_FS_MAX_OPEN_FILES; i++) {
        nso_fs_file_entry *file = &s_fs_open_files[i];
        if (!(file->in_use && (file->mode & 2) && !file->closing && file->fd >= 0)) continue;
        file->active_reads++;
        fds[pinned_count] = file->fd;
        pinned[pinned_count] = file;
        pinned_count++;
    }
    pthread_mutex_unlock(&s_fs_file_mutex);
    int synced[NSO_FS_MAX_OPEN_FILES] = {0};
    for (int i = 0; i < pinned_count; i++) {
        if (fsync(fds[i])) result = 0x2a2;
        else synced[i] = 1;
    }
    pthread_mutex_lock(&s_fs_file_mutex);
    for (int i = 0; i < pinned_count; i++) {
        nso_fs_file_entry *file = pinned[i];
        if (synced[i] && file->in_use && file->fd == fds[i]) file->dirty = 0;
        if (file->active_reads) file->active_reads--;
        if (file->closing && !file->active_reads) pthread_cond_broadcast(&s_fs_file_cond);
    }
    pthread_mutex_unlock(&s_fs_file_mutex);
    int fd = open(mount->host_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return 0x2a2;
    if (fsync(fd)) result = 0x2a2;
    if (close(fd)) result = 0x2a2;
    return result;
}

void nso_host_fs_disable_global_file_data_cache(void) {
    fprintf(stderr, "[hle] nn::fs::DisableGlobalFileDataCache\n");
}

void nso_host_fs_enable_global_file_data_cache(void *buffer, size_t size) {
    fprintf(stderr, "[hle] nn::fs::EnableGlobalFileDataCache: buffer=%p size=%zu\n", buffer, size);
}

/* Each locally imported add-on has its original RomFS and a verified title ID.
 * The index is relative to this application's add-on base title ID. */
static int aoc_root_path(char *path, size_t capacity) {
    const char *romfs = getenv("NN_FS_ROM_PATH");
    if (!romfs || !romfs[0]) romfs = getenv("ROMFS_PATH");
    if (!romfs || !romfs[0]) romfs = "romfs";
    int length = snprintf(path, capacity, "%s/../aoc", romfs);
    return length >= 0 && (size_t)length < capacity;
}

static int aoc_content_path(int32_t index, char *path, size_t capacity) {
    if (index < 0 || index > 0x7ff) return 0;
    char root[512], metadata[512], expected[18], actual[18];
    if (!aoc_root_path(root, sizeof(root))) return 0;
    int length = snprintf(metadata, sizeof(metadata), "%s/%d/content-id", root, index);
    if (length < 0 || (size_t)length >= sizeof(metadata)) return 0;
    FILE *file = fopen(metadata, "rb");
    if (!file) return 0;
    size_t bytes = fread(actual, 1, sizeof(actual), file);
    int failed = ferror(file);
    fclose(file);
    snprintf(expected, sizeof(expected), "%016" PRIx64 "\n",
             UINT64_C(0x01001e9023921000) + (uint32_t)index);
    if (failed || bytes != 17 || memcmp(actual, expected, 17)) return 0;
    length = snprintf(path, capacity, "%s/%d/romfs", root, index);
    if (length < 0 || (size_t)length >= capacity) return 0;
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static int aoc_compare_indices(const void *left, const void *right) {
    int32_t a = *(const int32_t *)left, b = *(const int32_t *)right;
    return (a > b) - (a < b);
}

static int32_t aoc_installed_indices(int32_t indices[2048]) {
    char root[512], path[512];
    if (!aoc_root_path(root, sizeof(root))) return 0;
    DIR *directory = opendir(root);
    if (!directory) return 0;
    int32_t count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        char *end;
        errno = 0;
        long index = strtol(entry->d_name, &end, 10);
        if (errno || end == entry->d_name || *end || index < 0 || index > 0x7ff) continue;
        char canonical[16];
        snprintf(canonical, sizeof(canonical), "%ld", index);
        if (strcmp(canonical, entry->d_name)) continue;
        if (aoc_content_path((int32_t)index, path, sizeof(path))) indices[count++] = (int32_t)index;
    }
    closedir(directory);
    qsort(indices, (size_t)count, sizeof(*indices), aoc_compare_indices);
    return count;
}

int32_t nso_host_aoc_count_add_on_content(void) {
    int32_t indices[2048];
    int32_t count = aoc_installed_indices(indices);
    fprintf(stderr, "[hle] nn::aoc::CountAddOnContent: installed=%d\n", count);
    return count;
}

int32_t nso_host_aoc_list_add_on_content(int32_t *out_indices, int32_t offset, int32_t count) {
    if (!out_indices || offset < 0 || count <= 0) return 0;
    int32_t indices[2048];
    int32_t installed = aoc_installed_indices(indices);
    if (offset >= installed) return 0;
    int32_t copied = installed - offset;
    if (copied > count) copied = count;
    memcpy(out_indices, indices + offset, (size_t)copied * sizeof(*indices));
    return copied;
}

int32_t nso_host_fs_query_mount_add_on_content_cache_size(size_t *out_size, int32_t target_index) {
    if (!out_size) {
        fprintf(stderr, "[hle] nn::fs::QueryMountAddOnContentCacheSize: null out_size\n");
        return 1;
    }
    *out_size = 0;
    char path[512];
    return aoc_content_path(target_index, path, sizeof(path)) ? 0 : 0x202;
}

int32_t nso_host_fs_mount_add_on_content(const char *name, int32_t target_index, void *buffer, size_t size) {
    (void)buffer;
    (void)size;
    if (!name || !name[0] || strlen(name) >= sizeof(s_fs_mounts[0].name) ||
        strchr(name, ':') || strchr(name, '/')) return 1;
    char path[512];
    if (!aoc_content_path(target_index, path, sizeof(path))) return 0x202;
    int slot = -1;
    for (int i = 0; i < NSO_FS_MAX_MOUNTS; ++i) {
        if (s_fs_mounts[i].in_use && !strcmp(s_fs_mounts[i].name, name)) {
            if (!s_fs_mounts[i].writable && !strcmp(s_fs_mounts[i].host_path, path)) return 0;
            return 1;
        }
        if (!s_fs_mounts[i].in_use && slot < 0) slot = i;
    }
    if (slot < 0) return 1;
    nso_fs_mount_entry *mount = &s_fs_mounts[slot];
    memset(mount, 0, sizeof(*mount));
    strcpy(mount->name, name);
    strcpy(mount->host_path, path);
    mount->in_use = 1;
    fprintf(stderr, "[hle] nn::fs::MountAddOnContent: index=%d name=%s path=%s\n",
            target_index, name, path);
    return 0;
}

/* nn::os::SystemEvent is a separate SDK object from nn::os::Event: the guest
 * owns the object and hands its address to the SDK calls, while the host owns
 * the signalling state. The host never rewrites the guest object, so the real
 * nn::os::SystemEvent layout stays exactly as the game shipped it. */
typedef struct nso_system_event_entry {
    void *object;
    bool signaled;
    bool initialized;
    struct nso_system_event_entry *next;
} nso_system_event_entry;

static pthread_mutex_t s_system_event_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_system_event_cond = PTHREAD_COND_INITIALIZER;
static nso_system_event_entry *s_system_events = NULL;

static nso_system_event_entry *find_system_event_locked(void *object) {
    for (nso_system_event_entry *e = s_system_events; e; e = e->next) {
        if (e->object == object) return e;
    }
    return NULL;
}

/* Register the object if the SDK handed us one we have not seen. An event the
 * host has not been told about starts unsignaled, exactly like a system event
 * that has never been raised. */
static nso_system_event_entry *borrow_system_event(void *object) {
    if (!object) return NULL;
    pthread_mutex_lock(&s_system_event_mutex);
    nso_system_event_entry *e = find_system_event_locked(object);
    if (!e) {
        e = (nso_system_event_entry *)calloc(1, sizeof(*e));
        if (e) {
            e->object = object;
            e->signaled = false;
            e->initialized = true;
            e->next = s_system_events;
            s_system_events = e;
        }
    }
    pthread_mutex_unlock(&s_system_event_mutex);
    return e;
}

void nso_host_aoc_get_add_on_content_list_changed_event(void *out_event) {
    if (!out_event) {
        fprintf(stderr, "[hle] nn::aoc::GetAddOnContentListChangedEvent: null out_event\n");
        return;
    }
    nso_system_event_entry *e = borrow_system_event(out_event);
    if (!e) {
        fprintf(stderr, "[hle] nn::aoc::GetAddOnContentListChangedEvent: out_event=%p -> out of memory\n",
                (void *)out_event);
        return;
    }
    pthread_mutex_lock(&s_system_event_mutex);
    /* Imported add-ons are installed while the application is stopped. */
    e->signaled = false;
    e->initialized = true;
    pthread_mutex_unlock(&s_system_event_mutex);

    fprintf(stderr, "[hle] nn::aoc::GetAddOnContentListChangedEvent: event=%p -> unsignaled (restart after import)\n",
            (void *)out_event);
}

void nso_host_os_wait_system_event(void *event) {
    nso_system_event_entry *e = borrow_system_event(event);
    if (!e) {
        fprintf(stderr, "[hle] nn::os::WaitSystemEvent: null event\n");
        return;
    }
    static int wait_log_count = 0;
    if (wait_log_count < 10) {
        fprintf(stderr, "[hle] nn::os::WaitSystemEvent: event=%p waiting\n", event);
    }
    pthread_mutex_lock(&s_system_event_mutex);
    while (!e->signaled && e->initialized) {
        pthread_cond_wait(&s_system_event_cond, &s_system_event_mutex);
    }
    bool satisfied = e->signaled;
    if (satisfied) {
        e->signaled = false;
    }
    pthread_mutex_unlock(&s_system_event_mutex);

    if (wait_log_count++ < 10 || (wait_log_count & 255) == 0) {
        fprintf(stderr, "[hle] nn::os::WaitSystemEvent: event=%p %s (count=%d)\n",
                event, satisfied ? "satisfied" : "destroyed while waiting", wait_log_count);
    }
}

void nso_host_os_bind_system_event(void *event) {
    nso_system_event_entry *entry = borrow_system_event(event);
    if (!entry) abort();
    pthread_mutex_lock(&s_system_event_mutex);
    entry->initialized = true; entry->signaled = false;
    pthread_mutex_unlock(&s_system_event_mutex);
}
bool nso_host_os_try_wait_system_event(void *event) {
    nso_system_event_entry *entry = borrow_system_event(event);
    if (!entry) return false;
    pthread_mutex_lock(&s_system_event_mutex);
    bool signaled = entry->initialized && entry->signaled;
    if (signaled) entry->signaled = false;
    pthread_mutex_unlock(&s_system_event_mutex);
    return signaled;
}

void nso_host_os_signal_system_event(void *event) {
    nso_system_event_entry *e = borrow_system_event(event);
    if (!e) {
        fprintf(stderr, "[hle] nn::os::SignalSystemEvent: null event\n");
        return;
    }
    pthread_mutex_lock(&s_system_event_mutex);
    e->signaled = true;
    pthread_cond_broadcast(&s_system_event_cond);
    pthread_mutex_unlock(&s_system_event_mutex);

    static int signal_log_count = 0;
    if (signal_log_count++ < 10 || (signal_log_count & 255) == 0) {
        fprintf(stderr, "[hle] nn::os::SignalSystemEvent: event=%p (count=%d)\n", event, signal_log_count);
    }
}

void nso_host_os_destroy_system_event(void *event) {
    if (!event) {
        fprintf(stderr, "[hle] nn::os::DestroySystemEvent: null event\n");
        return;
    }
    pthread_mutex_lock(&s_system_event_mutex);
    nso_system_event_entry *e = find_system_event_locked(event);
    if (e) {
        e->initialized = false;
        e->signaled = false;
        pthread_cond_broadcast(&s_system_event_cond);
    }
    pthread_mutex_unlock(&s_system_event_mutex);

    fprintf(stderr, "[hle] nn::os::DestroySystemEvent: event=%p\n", event);
}

static bool s_nifm_initialized = false;
int32_t nso_host_nifm_initialize(void) {
    s_nifm_initialized = true;
    fprintf(stderr, "[hle] nn::nifm::Initialize: initialized network interface manager -> returning 0\n");
    return 0;
}

bool nso_host_nifm_is_initialized(void) {
    return s_nifm_initialized;
}

static int32_t s_ldn_state = 0;
int32_t nso_host_ldn_get_state(void) {
    /* nn::ldn::GetState() (main NSO import index 88).
     *
     * The value is settled from the four places the guest reads it, and all
     * of them agree that 0 means "no Nintendo local wireless session":
     *
     *   0x15bd4  the refresh helper returns 0 straight away when the state
     *            is non-zero and only takes its mutex and continues with the
     *            internet path when the state is 0.
     *   0x51dca8 and 0x51ecb8  the guest turns the state into a three-valued
     *            network classification: internet available (3), a local
     *            wireless session (2, state non-zero) or neither (1, state 0).
     *   0x942edc the state is checked before the refresh helper runs.
     *   0x943198 the local wireless IPv4 address is only requested for the
     *            states 3 and 5; state 0 takes the internet path instead.
     *
     * The RG477M is a standalone handheld with no Nintendo local wireless
     * radio and no local wireless session, so 0 is the state it has to
     * report. No enumerator name is claimed for it, because the tree carries
     * no authoritative nn::ldn state list. */
    fprintf(stderr,"[hle] nn::ldn::GetState: state=%d recorded\n",s_ldn_state);
    return s_ldn_state;
}

static bool s_socket_initialized = false;
static void *s_socket_work_buffer = NULL;
static size_t s_socket_work_buffer_size = 0;
static size_t s_socket_allocator_size = 0;
static int32_t s_socket_concurrency = 0;

int32_t nso_host_socket_initialize(void *work_buffer, size_t work_buffer_size, size_t allocator_size, int32_t concurrency) {
    s_socket_initialized = true;
    s_socket_work_buffer = work_buffer;
    s_socket_work_buffer_size = work_buffer_size;
    s_socket_allocator_size = allocator_size;
    s_socket_concurrency = concurrency;
    fprintf(stderr, "[hle] nn::socket::Initialize: buffer=%p size=%zu (0x%zx) alloc_size=%zu (0x%zx) concurrency=%d -> returning 0\n",
            work_buffer, work_buffer_size, work_buffer_size, allocator_size, allocator_size, concurrency);
    return 0;
}

bool nso_host_socket_is_initialized(void) {
    return s_socket_initialized;
}

/* ==========================================================================
 * nn::socket event family: EventFd / EventFdWrite / EventFdRead / Close /
 * GetLastError / Poll.
 *
 * Retail ABI evidence (Nintendo SDK NSO, build_id
 * 0023a1b06130cd795f7bc4613772af0af71c8cfd000000000000000000000000, sha256
 * 9dfd1cc6d3209d857dcafb191736265ac812401ddcc7b49dabf3bc0b114655a9; read
 * offline with scripts/runtime/inspect_nso.py --slice):
 *   nn::socket::EventFd(unsigned long, EventFdFlags)   @ 0x159b70 (4-byte
 *       thunk) -> nn::socket::detail::EventFd @ 0x165df0, which returns the
 *       descriptor in w0, or -1 with errno set on failure.
 *   nn::socket::EventFdWrite(int, unsigned long)       @ 0x159be0:
 *       "sub sp,#0x20 ; str x1,[sp,#8] ; mov w2,#8 ; bl write ; cmp w0,#8 ;
 *       csetm w0,ne" -> exactly 8 bytes are written and the result is 0 on
 *       success, -1 otherwise.
 *   nn::socket::EventFdRead(int, unsigned long*)        @ 0x159b80:
 *       "cbz x1 -> -1 ; str xzr,[x29,#0x18] ; mov w2,#8 ; bl read ;
 *       cmp w0,#8 ; str x8,[x19]" -> exactly 8 bytes are read into the output
 *       word and the result is 0 on success, -1 otherwise.
 *   nn::socket::Close(int) and nn::socket::GetLastError() are the matching
 *       release and error-report entry points.
 *
 * Guest usage (main NSO build_id 736837afd390442ed7c74a7de730e71b, resolved
 * with scripts/runtime/resolve_import_callers.py):
 *   0x109125c  EventFd(0, 4)            -> stores the descriptor, returns fd != -1
 *   0x10912c4  EventFdWrite(fd, 1)      -> post a single signal
 *   0x10912f0  EventFdRead(fd, &local)  -> drain; the return value is discarded
 *   0x1091290  nn::socket::Close(fd)    -> release
 *   0x10912ec  nn::socket::GetLastError() on the write error path
 * The guest polls the descriptor before reading it, so the descriptor only has
 * to be pollable, not blocking.
 *
 * Host mapping and documented coverage:
 *   - The descriptor is a real host descriptor, so nn::socket::Close closes it
 *     and nn::socket::Poll polls it. nn::socket::PollFd is {int fd; short
 *     events; short revents;}, which is layout-identical to POSIX pollfd
 *     (the guest writes fd+events as one 8-byte store and reads revents as a
 *     short at +6), so the guest array is polled in place.
 *   - Linux and Android use the kernel eventfd(2) with EFD_SEMAPHORE and
 *     EFD_NONBLOCK. Other hosts use an equivalent pipe-backed event object
 *     with the same observable behaviour, so the host contract and the device
 *     contract assert identical facts.
 *   - Semaphore (auto-reset) semantics are used because the guest drains with
 *     a single read per posted signal: a plain counter eventfd would consume
 *     two posted signals in one wait and could lose a wake-up.
 *   - The read never blocks. Retail blocks until a signal arrives; the guest
 *     polls first and discards the read result, so an empty read reports
 *     EAGAIN instead of parking the runtime thread.
 *   - nn::socket::EventFdFlags is logged verbatim but not reinterpreted: the
 *     retail mapping lives in the socket-framework service (its no-service
 *     fallback at 0x165d10 fails with EOPNOTSUPP), so no local artifact
 *     states the bit meanings. The guest passes the single value 4.
 * ========================================================================== */

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/eventfd.h>
#define NN_SOCKET_EVENT_BACKEND_EVENTFD 1
#else
#define NN_SOCKET_EVENT_BACKEND_PIPE 1
#endif
#include <poll.h>

enum { NN_SOCKET_EVENT_SLOTS = 64 };
struct nn_socket_event_slot {
    int event_fd;      /* descriptor handed to the guest */
    int aux_fd;        /* pipe write end of the portable backend, else -1 */
    uint64_t counter;  /* pending posts of the portable backend */
    bool token;        /* portable backend: a readability token is queued */
    bool in_use;
};
static struct nn_socket_event_slot s_socket_events[NN_SOCKET_EVENT_SLOTS];
static pthread_mutex_t s_socket_events_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int s_socket_last_error = 0;

static void socket_set_error(int error) {
    s_socket_last_error = error;
    errno = error;
}
static struct nn_socket_event_slot *socket_event_find(int fd) {
    for (size_t i = 0; i < NN_SOCKET_EVENT_SLOTS; i++)
        if (s_socket_events[i].in_use && s_socket_events[i].event_fd == fd) return &s_socket_events[i];
    return NULL;
}
static struct nn_socket_event_slot *socket_event_reserve(int event_fd, int aux_fd) {
    struct nn_socket_event_slot *slot = NULL;
    for (size_t i = 0; i < NN_SOCKET_EVENT_SLOTS; i++) {
        if (!s_socket_events[i].in_use) { slot = &s_socket_events[i]; break; }
    }
    if (!slot) return NULL;
    *slot = (struct nn_socket_event_slot){.event_fd = event_fd, .aux_fd = aux_fd, .in_use = true};
    return slot;
}
static void socket_event_release(struct nn_socket_event_slot *slot) {
    if (slot->aux_fd >= 0) close(slot->aux_fd);
    slot->in_use = false;
    slot->event_fd = -1;
    slot->aux_fd = -1;
    slot->counter = 0;
    slot->token = false;
}

int32_t nso_host_socket_event_fd(uint64_t initval, int32_t flags) {
    int event_fd = -1;
    int aux_fd = -1;
    uint64_t counter = 0;
    bool token = false;
#if defined(NN_SOCKET_EVENT_BACKEND_EVENTFD)
    event_fd = eventfd((unsigned int)initval, EFD_SEMAPHORE | EFD_NONBLOCK);
    if (event_fd < 0) {
        socket_set_error(errno);
        fprintf(stderr, "[hle] nn::socket::EventFd: eventfd(initval=%llu) failed errno=%d (%s) -> returning -1\n",
                (unsigned long long)initval, errno, strerror(errno));
        return -1;
    }
#else
    int fds[2];
    if (pipe(fds) != 0) {
        socket_set_error(errno);
        fprintf(stderr, "[hle] nn::socket::EventFd: pipe failed errno=%d (%s) -> returning -1\n", errno, strerror(errno));
        return -1;
    }
    int flags_now = fcntl(fds[0], F_GETFL, 0);
    if (flags_now >= 0) fcntl(fds[0], F_SETFL, flags_now | O_NONBLOCK);
    event_fd = fds[0];
    aux_fd = fds[1];
    counter = initval;
    if (counter) {
        uint64_t mark = 1;
        if (write(aux_fd, &mark, sizeof(mark)) == (ssize_t)sizeof(mark)) token = true;
    }
#endif
    pthread_mutex_lock(&s_socket_events_mutex);
    struct nn_socket_event_slot *slot = socket_event_reserve(event_fd, aux_fd);
    if (slot) {
        slot->counter = counter;
        slot->token = token;
    }
    pthread_mutex_unlock(&s_socket_events_mutex);
    if (!slot) {
        if (aux_fd >= 0) close(aux_fd);
        close(event_fd);
        socket_set_error(EMFILE);
        fprintf(stderr, "[hle] nn::socket::EventFd: no free event slot -> returning -1\n");
        return -1;
    }
    fprintf(stderr, "[hle] nn::socket::EventFd: initval=%llu flags=0x%x -> descriptor=%d (backend=%s, auto-reset, non-blocking)\n",
            (unsigned long long)initval, (unsigned)flags, event_fd,
#if defined(NN_SOCKET_EVENT_BACKEND_EVENTFD)
            "eventfd"
#else
            "pipe"
#endif
            );
    return event_fd;
}

/* Portable backend: queue one readability token while posts are pending so a
 * poll on the descriptor reports the same readiness as the kernel eventfd. The
 * token travels on the pipe write end; the guest sees the read end. */
#if defined(NN_SOCKET_EVENT_BACKEND_PIPE)
static bool socket_event_post(struct nn_socket_event_slot *slot, uint64_t value) {
    slot->counter += value;
    if (slot->token) return true;
    uint64_t mark = 1;
    if (write(slot->aux_fd, &mark, sizeof(mark)) != (ssize_t)sizeof(mark)) return false;
    slot->token = true;
    return true;
}
#endif

int32_t nso_host_socket_event_fd_write(int32_t fd, uint64_t value) {
    if (fd < 0) {
        socket_set_error(EBADF);
        fprintf(stderr, "[hle] nn::socket::EventFdWrite: invalid descriptor %d -> returning -1\n", fd);
        return -1;
    }
    pthread_mutex_lock(&s_socket_events_mutex);
    struct nn_socket_event_slot *slot = socket_event_find(fd);
    if (slot) {
#if defined(NN_SOCKET_EVENT_BACKEND_EVENTFD)
        uint64_t posted = value;
        ssize_t written = write(fd, &posted, sizeof(posted));
        bool ok = written == (ssize_t)sizeof(posted);
        int error = ok ? 0 : errno;
#else
        bool ok = socket_event_post(slot, value);
        int error = ok ? 0 : errno;
#endif
        pthread_mutex_unlock(&s_socket_events_mutex);
        if (!ok) {
            socket_set_error(error);
            fprintf(stderr, "[hle] nn::socket::EventFdWrite: descriptor=%d value=%llu failed errno=%d (%s) -> returning -1\n",
                    fd, (unsigned long long)value, error, strerror(error));
            return -1;
        }
        fprintf(stderr, "[hle] nn::socket::EventFdWrite: descriptor=%d value=%llu -> posted\n",
                fd, (unsigned long long)value);
        return 0;
    }
    pthread_mutex_unlock(&s_socket_events_mutex);
    /* Not one of ours: fall back to the documented 8-byte write so a foreign
     * descriptor still behaves like the retail entry point. */
    uint64_t posted = value;
    ssize_t written = write(fd, &posted, sizeof(posted));
    if (written != (ssize_t)sizeof(posted)) {
        int error = written < 0 ? errno : EIO;
        socket_set_error(error);
        fprintf(stderr, "[hle] nn::socket::EventFdWrite: descriptor=%d value=%llu foreign write failed errno=%d (%s) -> returning -1\n",
                fd, (unsigned long long)value, error, strerror(error));
        return -1;
    }
    fprintf(stderr, "[hle] nn::socket::EventFdWrite: descriptor=%d value=%llu -> posted (foreign descriptor)\n",
            fd, (unsigned long long)value);
    return 0;
}

int32_t nso_host_socket_event_fd_read(int32_t fd, uint64_t *out_value) {
    if (!out_value) {
        socket_set_error(EFAULT);
        fprintf(stderr, "[hle] nn::socket::EventFdRead: null output pointer -> returning -1\n");
        return -1;
    }
    if (fd < 0) {
        socket_set_error(EBADF);
        fprintf(stderr, "[hle] nn::socket::EventFdRead: invalid descriptor %d -> returning -1\n", fd);
        return -1;
    }
    pthread_mutex_lock(&s_socket_events_mutex);
    struct nn_socket_event_slot *slot = socket_event_find(fd);
    if (slot) {
#if defined(NN_SOCKET_EVENT_BACKEND_EVENTFD)
        uint64_t value = 0;
        ssize_t got = read(fd, &value, sizeof(value));
        bool ok = got == (ssize_t)sizeof(value);
        int error = ok ? 0 : (got < 0 ? errno : EIO);
#else
        bool ok = slot->counter > 0;
        int error = ok ? 0 : EAGAIN;
        uint64_t value = 1;
        if (ok) {
            slot->counter -= 1;
            if (!slot->counter) {
                uint64_t mark = 0;
                ssize_t got = read(slot->event_fd, &mark, sizeof(mark));
                if (got == (ssize_t)sizeof(mark)) slot->token = false;
            }
        }
#endif
        pthread_mutex_unlock(&s_socket_events_mutex);
        if (!ok) {
            socket_set_error(error);
            fprintf(stderr, "[hle] nn::socket::EventFdRead: descriptor=%d no pending signal errno=%d (%s) -> returning -1\n",
                    fd, error, strerror(error));
            return -1;
        }
        *out_value = value;
        fprintf(stderr, "[hle] nn::socket::EventFdRead: descriptor=%d -> value=%llu\n",
                fd, (unsigned long long)value);
        return 0;
    }
    pthread_mutex_unlock(&s_socket_events_mutex);
    uint64_t value = 0;
    ssize_t got = read(fd, &value, sizeof(value));
    if (got != (ssize_t)sizeof(value)) {
        int error = got < 0 ? errno : EIO;
        socket_set_error(error);
        fprintf(stderr, "[hle] nn::socket::EventFdRead: descriptor=%d foreign read failed errno=%d (%s) -> returning -1\n",
                fd, error, strerror(error));
        return -1;
    }
    *out_value = value;
    fprintf(stderr, "[hle] nn::socket::EventFdRead: descriptor=%d -> value=%llu (foreign descriptor)\n",
            fd, (unsigned long long)value);
    return 0;
}

int32_t nso_host_socket_close(int32_t fd) {
    if (fd < 0) {
        socket_set_error(EBADF);
        fprintf(stderr, "[hle] nn::socket::Close: invalid descriptor %d -> returning -1\n", fd);
        return -1;
    }
    /* The guest's nn::socket descriptors are real host descriptors, so a close
     * of 0/1/2 would take the runtime's own standard streams with it. The
     * retail socket namespace never contains them, so refuse instead. */
    if (fd < 3) {
        socket_set_error(EBADF);
        fprintf(stderr, "[hle] nn::socket::Close: descriptor %d is outside the socket namespace -> returning -1\n", fd);
        return -1;
    }
    pthread_mutex_lock(&s_socket_events_mutex);
    struct nn_socket_event_slot *slot = socket_event_find(fd);
    if (slot) socket_event_release(slot);
    pthread_mutex_unlock(&s_socket_events_mutex);
    if (close(fd) != 0) {
        int error = errno;
        socket_set_error(error);
        fprintf(stderr, "[hle] nn::socket::Close: descriptor=%d close failed errno=%d (%s) -> returning -1\n",
                fd, error, strerror(error));
        return -1;
    }
    fprintf(stderr, "[hle] nn::socket::Close: descriptor=%d -> released\n", fd);
    return 0;
}

int32_t nso_host_socket_get_last_error(void) {
    int error = s_socket_last_error;
    fprintf(stderr, "[hle] nn::socket::GetLastError: -> %d (%s)\n", error, error ? strerror(error) : "no error");
    return error;
}

void nso_host_socket_set_last_error(int32_t error) {
    socket_set_error(error);
}

int32_t nso_host_socket_poll(void *fds, uint64_t count, int32_t timeout_ms) {
    if (!fds && count) {
        socket_set_error(EFAULT);
        fprintf(stderr, "[hle] nn::socket::Poll: null descriptor array -> returning -1\n");
        return -1;
    }
    if (count > 65536) {
        socket_set_error(EINVAL);
        fprintf(stderr, "[hle] nn::socket::Poll: descriptor count %llu out of range -> returning -1\n",
                (unsigned long long)count);
        return -1;
    }
    int ready = poll((struct pollfd *)fds, (nfds_t)count, timeout_ms);
    if (ready < 0) {
        int error = errno;
        socket_set_error(error);
        fprintf(stderr, "[hle] nn::socket::Poll: count=%llu timeout_ms=%d failed errno=%d (%s) -> returning -1\n",
                (unsigned long long)count, timeout_ms, error, strerror(error));
        return -1;
    }
    if (ready > 0) {
        fprintf(stderr, "[hle] nn::socket::Poll: count=%llu timeout_ms=%d -> ready=%d\n",
                (unsigned long long)count, timeout_ms, ready);
    }
    return ready;
}

/* nnsocketPoll is the C entry point of the same POSIX poll. The retail SDK
 * signature is nnsocketPoll(struct pollfd *, int nfds, int timeout), which
 * nn::socket::detail::Poll @ 0x164c80 forwards to the socket framework. */
int32_t nso_host_socket_poll_c(void *fds, int32_t count, int32_t timeout_ms) {
    if (count < 0) {
        socket_set_error(EINVAL);
        fprintf(stderr, "[hle] nnsocketPoll: negative descriptor count %d -> returning -1\n", count);
        return -1;
    }
    return nso_host_socket_poll(fds, (uint64_t)count, timeout_ms);
}

static bool s_account_initialized = false;

int32_t nso_host_account_initialize(void) {
    s_account_initialized = true;
    fprintf(stderr, "[hle] nn::account::Initialize: initialized account system -> returning 0\n");
    return 0;
}

bool nso_host_account_is_initialized(void) {
    return s_account_initialized;
}

/* One offline profile owned by this port. This only opens a local identity;
 * save mounts and online account services require their own real backends. */
static const struct nso_local_uid s_local_uid = {{1, UINT64_C(0x464652534c4f434c)}};
/* NACP SHA35cc8a08... save-data owner application ID at +0x3078.
 * Only the port's own application/user directory exists in this backend. */
bool nso_host_fs_is_save_data_existing(uint64_t application,const struct nso_local_uid *uid) {
    struct stat st;
    bool found=application==UINT64_C(0x0100b8a026f14000) && uid &&
        !memcmp(uid,&s_local_uid,sizeof(*uid)) && s_fs_save_root[0] &&
        !lstat(s_fs_save_root,&st) && S_ISDIR(st.st_mode);
    fprintf(stderr,"[save] IsSaveDataExisting application=%#" PRIx64 " local=%d\n",application,found);
    return found;
}
#define LOCAL_USER_HANDLE_MAGIC UINT64_C(0x55534552484e444c)
bool nso_host_account_try_open_preselected_user(struct nso_local_user_handle *out) {
    if (!s_account_initialized || !out) return false;
    out->words[0] = s_local_uid.words[0];
    out->words[1] = s_local_uid.words[1];
    out->words[2] = LOCAL_USER_HANDLE_MAGIC;
    fprintf(stderr, "[hle] nn::account::TryOpenPreselectedUser: opened runtime-local offline profile\n");
    return true;
}

uint32_t nso_host_account_get_user_id(struct nso_local_uid *out, const struct nso_local_user_handle *handle) {
    if (!out || !handle || handle->words[2] != LOCAL_USER_HANDLE_MAGIC ||
        handle->words[0] != s_local_uid.words[0] || handle->words[1] != s_local_uid.words[1]) return 0x2a2;
    *out = s_local_uid;
    return 0;
}

void nso_host_account_close_user(const struct nso_local_user_handle *handle) {
    /* Value handle, no service connection or resource is held (reference
     * hle_account.c CloseUser). */
    (void)handle;
}

static struct nso_local_user_handle s_pushed_users[8];
static int32_t s_pushed_user_count = 0;

int32_t nso_host_account_push_open_users(void) {
    if (s_pushed_user_count < 8) {
        s_pushed_users[s_pushed_user_count].words[0] = s_local_uid.words[0];
        s_pushed_users[s_pushed_user_count].words[1] = s_local_uid.words[1];
        s_pushed_users[s_pushed_user_count].words[2] = LOCAL_USER_HANDLE_MAGIC;
        s_pushed_user_count++;
    }
    fprintf(stderr, "[hle] nn::account::PushOpenUsers: pushed open users (count=%d) -> returning 0\n", (int)s_pushed_user_count);
    return 0;
}

int32_t nso_host_account_pop_open_users(int32_t *out_count, struct nso_local_user_handle *out_handles, int32_t max_handles) {
    int32_t actual = 0;
    if (s_pushed_user_count > 0) {
        s_pushed_user_count--;
        if (out_handles && max_handles > 0) {
            out_handles[0] = s_pushed_users[s_pushed_user_count];
            actual = 1;
        }
    } else {
        if (out_handles && max_handles > 0) {
            out_handles[0].words[0] = s_local_uid.words[0];
            out_handles[0].words[1] = s_local_uid.words[1];
            out_handles[0].words[2] = LOCAL_USER_HANDLE_MAGIC;
            actual = 1;
        }
    }
    if (out_count) {
        *out_count = actual;
    }
    fprintf(stderr, "[hle] nn::account::PopOpenUsers: popped user (out_count=%d, max=%d) -> returning 0\n",
            out_count ? *out_count : -1, (int)max_handles);
    return 0;
}

static bool s_oe_initialized = false;

int32_t nso_host_oe_initialize(void) {
    s_oe_initialized = true;
    fprintf(stderr, "[hle] nn::oe::Initialize: initialized operation environment -> returning 0\n");
    return 0;
}

bool nso_host_oe_is_initialized(void) {
    return s_oe_initialized;
}

nn_settings_language_code nso_host_oe_get_desired_language(void) {
    nn_settings_language_code code = { .code = "en-US" };
    fprintf(stderr, "[hle] nn::oe::GetDesiredLanguage: returning 'en-US'\n");
    return code;
}

static nn_oe_cpu_boost_mode s_oe_cpu_boost_mode = 0;

void nso_host_oe_set_cpu_boost_mode(nn_oe_cpu_boost_mode mode) {
    s_oe_cpu_boost_mode = mode;
    /* On the Switch this selects the title's CPU boost profile. On RG477M the
     * frequency policy belongs to the Android governor (writing cpufreq sysfs
     * needs root), so the request is recorded faithfully and stays visible in
     * the log instead of being dropped silently or faked. */
    fprintf(stderr, "[hle] nn::oe::SetCpuBoostMode: mode=%d recorded (cpu frequency policy stays with the Android governor)\n", (int)mode);
}

nn_oe_cpu_boost_mode nso_host_oe_get_cpu_boost_mode(void) {
    return s_oe_cpu_boost_mode;
}

static bool s_hid_keyboard_initialized = false;
static bool s_hid_mouse_initialized = false;

void nso_host_hid_initialize_keyboard(void) {
    s_hid_keyboard_initialized = true;
    fprintf(stderr, "[hle] nn::hid::InitializeKeyboard: keyboard subsystem initialised\n");
}

bool nso_host_hid_keyboard_initialized(void) {
    return s_hid_keyboard_initialized;
}

void nso_host_hid_initialize_mouse(void) {
    s_hid_mouse_initialized = true;
    fprintf(stderr, "[hle] nn::hid::InitializeMouse: mouse subsystem initialised\n");
}

bool nso_host_hid_mouse_initialized(void) {
    return s_hid_mouse_initialized;
}

static uint32_t s_oe_focus_state = 0;
static pthread_mutex_t s_oe_notification_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_oe_notification_cond = PTHREAD_COND_INITIALIZER;
static bool s_oe_focus_notification_pending;
static bool s_oe_performance_mode_notification = false;
static bool s_oe_operation_mode_notification = false;
static int32_t s_oe_focus_handling_mode = 0;
static bool s_oe_resume_notification = false;
static int64_t s_oe_active_accumulated_ns,s_oe_active_begin_ns;
static bool s_oe_active_running;
static int64_t oe_monotonic_ns(void) {
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))abort();
    return (int64_t)t.tv_sec*1000000000+t.tv_nsec;
}
/* SDK VA408470 returns ConvertToTimeSpan(systemTick - inactiveTickOffsets).
 * Android onResume/focus callbacks start the active interval; onPause supplies
 * Background3. Losing window focus2 while still resumed is not a suspension. */
int64_t nso_host_oe_get_program_total_active_time(void) {
    pthread_mutex_lock(&s_oe_notification_lock);
    int64_t value=s_oe_active_accumulated_ns;
    if(s_oe_active_running)value+=oe_monotonic_ns()-s_oe_active_begin_ns;
    pthread_mutex_unlock(&s_oe_notification_lock);return value;
}

/* Android Back requests are deferred while the game protects a save write.
 * Forced process kills remain Android's responsibility, as on any app. */
static unsigned s_oe_exit_depth;
static bool s_oe_host_exit_pending;
void nso_host_oe_enter_exit_section(void) {
    pthread_mutex_lock(&s_oe_notification_lock);
    if(s_oe_exit_depth==UINT32_MAX)abort();
    s_oe_exit_depth++;
    pthread_mutex_unlock(&s_oe_notification_lock);
}
void nso_host_oe_leave_exit_section(void) {
    pthread_mutex_lock(&s_oe_notification_lock);
    if(!s_oe_exit_depth){fputs("[oe] unbalanced exit handling section\n",stderr);abort();}
    s_oe_exit_depth--;
    pthread_mutex_unlock(&s_oe_notification_lock);
}
bool nso_host_oe_host_exit_ready(bool request) {
    pthread_mutex_lock(&s_oe_notification_lock);
    if(request)s_oe_host_exit_pending=true;
    bool ready=s_oe_host_exit_pending && s_oe_exit_depth==0;
    pthread_mutex_unlock(&s_oe_notification_lock);return ready;
}
uint32_t nso_host_oe_get_current_focus_state(void) {
    pthread_mutex_lock(&s_oe_notification_lock);
    uint32_t state = s_oe_focus_state;
    pthread_mutex_unlock(&s_oe_notification_lock);
    return state;
}

/* The Android Activity is the producer. Focus 1/2/3 and message 15 follow
 * nxnative dm/host/hle_oe.c: InFocus / OutOfFocus / Background. Only modes
 * 1 and 2 request notifications; repeated state invalidations coalesce. */
void nso_host_oe_set_host_focus(uint32_t state) {
    if (state < 1 || state > 3) return;
    pthread_mutex_lock(&s_oe_notification_lock);
    if (s_oe_focus_state != state) {
        bool active=state!=3;
        if(active!=s_oe_active_running){
            int64_t now=oe_monotonic_ns();
            if(active)s_oe_active_begin_ns=now;
            else s_oe_active_accumulated_ns+=now-s_oe_active_begin_ns;
            s_oe_active_running=active;
        }
        s_oe_focus_state = state;
        if (s_oe_focus_handling_mode == 1 || s_oe_focus_handling_mode == 2) {
            s_oe_focus_notification_pending = true;
            pthread_cond_broadcast(&s_oe_notification_cond);
        }
    }
    pthread_mutex_unlock(&s_oe_notification_lock);
}

bool nso_host_oe_try_pop_notification_message(uint32_t *out) {
    if (!out) return false;
    pthread_mutex_lock(&s_oe_notification_lock);
    bool available = s_oe_focus_notification_pending;
    if (available) {
        *out = 15;
        s_oe_focus_notification_pending = false;
    }
    pthread_mutex_unlock(&s_oe_notification_lock);
    return available;
}

uint32_t nso_host_oe_pop_notification_message(void) {
    pthread_mutex_lock(&s_oe_notification_lock);
    while (!s_oe_focus_notification_pending)
        pthread_cond_wait(&s_oe_notification_cond, &s_oe_notification_lock);
    s_oe_focus_notification_pending = false;
    pthread_mutex_unlock(&s_oe_notification_lock);
    return 15;
}

void nso_host_oe_set_performance_mode_changed_notification_enabled(bool enabled) {
    s_oe_performance_mode_notification=enabled;
    fprintf(stderr, "[hle] nn::oe::SetPerformanceModeChangedNotificationEnabled: enabled=%d recorded\n",enabled?1:0);
}

void nso_host_oe_set_operation_mode_changed_notification_enabled(bool enabled) {
    s_oe_operation_mode_notification=enabled;
    fprintf(stderr, "[hle] nn::oe::SetOperationModeChangedNotificationEnabled: enabled=%d recorded\n",enabled?1:0);
}

void nso_host_oe_set_focus_handling_mode(int32_t mode) {
    pthread_mutex_lock(&s_oe_notification_lock);
    s_oe_focus_handling_mode=mode;
    pthread_mutex_unlock(&s_oe_notification_lock);
    fprintf(stderr, "[hle] nn::oe::SetFocusHandlingMode: mode=%d recorded\n",(int)mode);
}

void nso_host_oe_set_resume_notification_enabled(bool enabled) {
    s_oe_resume_notification=enabled;
    fprintf(stderr, "[hle] nn::oe::SetResumeNotificationEnabled: enabled=%d recorded\n",enabled?1:0);
}

bool nso_host_oe_performance_mode_changed_notification_enabled(void) {
    return s_oe_performance_mode_notification;
}

bool nso_host_oe_operation_mode_changed_notification_enabled(void) {
    return s_oe_operation_mode_notification;
}

int32_t nso_host_oe_focus_handling_mode(void) {
    return s_oe_focus_handling_mode;
}

bool nso_host_oe_resume_notification_enabled(void) {
    return s_oe_resume_notification;
}

/* nn::oe performance configuration (main NSO import indexes 239 and 240).
 *
 * nn::oe::SetPerformanceConfiguration(PerformanceMode mode, int clock) is
 * bound as a record-only stub: the guest asks for a performance mode and a
 * clock code, the stub records both, and the real CPU and GPU frequencies
 * stay with the Android governor. Changing them from here is not possible
 * anyway, because the cpufreq sysfs nodes need root, and the already bound
 * nn::oe::SetCpuBoostMode (import 75) follows the same rule.
 *
 * The guest calls SetPerformanceConfiguration from four sites (0x520518,
 * 0x520524, 0x5205bc and 0x5205c8). Each pair of sites loads w0 and w1
 * immediately before the call and never consumes the result, so the ABI is
 * two 32-bit arguments and no return value. The values the guest passes are
 * mode 0 with clock 0x20003 or 0x20004, and then mode 1 with clock 0x10001.
 *
 * nn::oe::GetPerformanceMode() has a single call site (0x5203c4) and its
 * result is compared against 1, so it returns the performance mode that was
 * requested last. Reporting the requested state is what the reference
 * platform does: the guest asks for a mode and then reads it back. The
 * initial value is 0, the mode that has been in effect before the guest
 * asked for anything. */
static int32_t s_oe_performance_mode = 0;
static int32_t s_oe_performance_clock = 0;

void nso_host_oe_set_performance_configuration(int32_t mode,int32_t clock) {
    s_oe_performance_mode=mode;
    s_oe_performance_clock=clock;
    fprintf(stderr,"[hle] nn::oe::SetPerformanceConfiguration: mode=%d clock=0x%x recorded (the real CPU and GPU frequencies stay with the Android governor)\n",(int)mode,(unsigned)clock);
}

int32_t nso_host_oe_get_performance_mode(void) {
    uint32_t op_mode = nso_host_oe_get_operation_mode();
    if (op_mode == 0) {
        fprintf(stderr, "[hle] nn::oe::GetPerformanceMode: mode=0 (clamped by Handheld operation mode)\n");
        return 0;
    }
    fprintf(stderr, "[hle] nn::oe::GetPerformanceMode: mode=%d recorded\n", (int)s_oe_performance_mode);
    return s_oe_performance_mode;
}

int32_t nso_host_oe_performance_clock(void) {
    return s_oe_performance_clock;
}

static uint32_t s_oe_operation_mode = 1;

uint32_t nso_host_oe_get_operation_mode(void) {
    /* The APK supplies its own boot configuration. Standalone diagnostics
     * retain the explicit environment override and the docked default. */
    const char *env = getenv("FFRS_OPERATION_MODE");
    if (env) {
        if (env[0] == '0') s_oe_operation_mode = 0;
        else if (env[0] == '1') s_oe_operation_mode = 1;
    }
    fprintf(stderr,"[hle] nn::oe::GetOperationMode: mode=%u recorded\n",s_oe_operation_mode);
    return s_oe_operation_mode;
}

/* ========================================================================= */
/* nn::os::EventType HLE Implementation                                      */
/* ========================================================================= */

typedef enum {
    NN_OS_EVENT_CLEAR_MODE_MANUAL = 0,
    NN_OS_EVENT_CLEAR_MODE_AUTO   = 1,
} nn_os_event_clear_mode;

struct nso_event_entry {
    void *object;                 /* Guest EventType pointer */
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool signaled;
    uint8_t clear_mode;          /* 0 = manual, 1 = auto */
    bool initialized;
    uint32_t waiters;
    uint32_t users;
    bool dying;
    bool retired;
    uint64_t retire_seq;
    struct nso_event_entry *next;
};

#define EVENT_HASH_SIZE 1024
#define EVENT_HASH_MASK (EVENT_HASH_SIZE - 1)
static inline size_t event_hash(const void *obj) {
    uintptr_t k = (uintptr_t)obj;
    k = (~k) + (k << 18);
    k = k ^ (k >> 31);
    k = k * 21;
    k = k ^ (k >> 11);
    k = k + (k << 6);
    k = k ^ (k >> 22);
    return (size_t)(k & EVENT_HASH_MASK);
}
static pthread_mutex_t s_event_registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_event_release_cond = PTHREAD_COND_INITIALIZER;
static struct nso_event_entry *s_event_buckets[EVENT_HASH_SIZE];
static struct nso_event_entry *s_retired_buckets[EVENT_HASH_SIZE];
static unsigned s_retired_count;
static uint64_t s_retired_seq;
#define EVENT_RETIRED_MAX 1024

static struct nso_event_entry *find_event_locked(void *object) {
    size_t b = event_hash(object);
    struct nso_event_entry *e = s_event_buckets[b];
    while (e && e->object != object) e = e->next;
    return e;
}

static struct nso_event_entry *find_retired_locked(void *object) {
    size_t b = event_hash(object);
    struct nso_event_entry *e = s_retired_buckets[b];
    struct nso_event_entry *found = NULL;
    while (e) {
        if (e->object == object) found = e;
        e = e->next;
    }
    return found;
}

static void retire_event_locked(struct nso_event_entry *e) {
    e->retired = true;
    e->retire_seq = ++s_retired_seq;
    size_t b = event_hash(e->object);
    e->next = s_retired_buckets[b];
    s_retired_buckets[b] = e;
    s_retired_count++;
}

static void trim_retired_events(void) {
    struct nso_event_entry *candidates[16];
    unsigned count = 0;
    pthread_mutex_lock(&s_event_registry_mutex);
    if (s_retired_count > EVENT_RETIRED_MAX) {
        for (size_t b = 0; b < EVENT_HASH_SIZE && count < 16; b++) {
            for (struct nso_event_entry *e = s_retired_buckets[b]; e && count < 16; e = e->next) {
                if (e->users) continue;
                unsigned at = count++;
                while (at > 0 && candidates[at - 1]->retire_seq > e->retire_seq) {
                    candidates[at] = candidates[at - 1];
                    at--;
                }
                candidates[at] = e;
            }
        }
    }
    pthread_mutex_unlock(&s_event_registry_mutex);

    for (unsigned i = 0; i < count; i++) {
        struct nso_event_entry *e = candidates[i];
        if (ffrs_multiwait_event_referenced && ffrs_multiwait_event_referenced(e->object)) continue;
        bool removed = false;
        pthread_mutex_lock(&s_event_registry_mutex);
        size_t b = event_hash(e->object);
        struct nso_event_entry **slot = &s_retired_buckets[b];
        while (*slot && *slot != e) slot = &(*slot)->next;
        if (*slot) {
            *slot = e->next;
            s_retired_count--;
            removed = true;
        }
        pthread_mutex_unlock(&s_event_registry_mutex);
        if (!removed) continue;
        pthread_cond_destroy(&e->cond);
        pthread_mutex_destroy(&e->mutex);
        free(e);
    }
}

static struct nso_event_entry *borrow_event(void *object) {
    if (!object || ((uintptr_t)object & 7)) {
        fprintf(stderr, "[hle] nn::os::Event: unaligned or null object %p\n", object);
        return NULL;
    }
    pthread_mutex_lock(&s_event_registry_mutex);
    struct nso_event_entry *e = find_event_locked(object);
    if (!e) {
        if (find_retired_locked(object)) {
            pthread_mutex_unlock(&s_event_registry_mutex);
            static int retired_refused;
            int refused = __atomic_add_fetch(&retired_refused, 1, __ATOMIC_RELAXED);
            if (refused <= 5 || (refused & 1023) == 0) {
                fprintf(stderr, "[hle] nn::os::Event: event=%p was finalized; use refused (count=%d)\n",
                        object, refused);
            }
            return NULL;
        }
        /* Auto-register statically initialized or dynamically allocated event */
        uint8_t *b = (uint8_t *)object;
        bool signaled = b[0x10] != 0;
        uint8_t clear_mode = b[0x12];
        e = (struct nso_event_entry *)calloc(1, sizeof(*e));
        if (!e) {
            pthread_mutex_unlock(&s_event_registry_mutex);
            fprintf(stderr, "[hle] nn::os::Event: out of memory allocating event entry\n");
            return NULL;
        }
        pthread_mutex_init(&e->mutex, NULL);
        pthread_cond_init(&e->cond, NULL);
        e->object = object;
        e->signaled = signaled;
        e->clear_mode = clear_mode;
        e->initialized = true;
        size_t b_idx = event_hash(object);
        e->next = s_event_buckets[b_idx];
        s_event_buckets[b_idx] = e;
    }
    e->users++;
    pthread_mutex_unlock(&s_event_registry_mutex);
    return e;
}

static void release_event(struct nso_event_entry *e) {
    if (!e) return;
    pthread_mutex_lock(&s_event_registry_mutex);
    if (e->users > 0) e->users--;
    if (e->users == 0) pthread_cond_broadcast(&s_event_release_cond);
    pthread_mutex_unlock(&s_event_registry_mutex);
}

static void event_waiter_leave(struct nso_event_entry *e) {
    if (e->waiters > 0) e->waiters--;
    if (e->dying && e->waiters == 0) pthread_cond_signal(&e->cond);
}

void nso_host_os_initialize_event(void *event, bool initially_signaled, int32_t clear_mode) {
    if (!event) {
        fprintf(stderr, "[hle] nn::os::InitializeEvent: null event pointer\n");
        return;
    }
    if ((uintptr_t)event & 7) {
        fprintf(stderr, "[hle] nn::os::InitializeEvent: unaligned event pointer %p\n", event);
        return;
    }

    bool multiwait_referenced = ffrs_multiwait_event_referenced &&
                                ffrs_multiwait_event_referenced(event);
    pthread_mutex_lock(&s_event_registry_mutex);
    struct nso_event_entry *e = find_event_locked(event);
    if (!e) {
        struct nso_event_entry *stale = find_retired_locked(event);
        if (stale && !stale->users && !multiwait_referenced) {
            size_t sb = event_hash(event);
            struct nso_event_entry **sslot = &s_retired_buckets[sb];
            while (*sslot && *sslot != stale) sslot = &(*sslot)->next;
            if (*sslot) {
                *sslot = stale->next;
                s_retired_count--;
            }
            stale->next = NULL;
            pthread_cond_destroy(&stale->cond);
            pthread_mutex_destroy(&stale->mutex);
            free(stale);
        }
        e = (struct nso_event_entry *)calloc(1, sizeof(*e));
        if (!e) {
            pthread_mutex_unlock(&s_event_registry_mutex);
            fprintf(stderr, "[hle] nn::os::InitializeEvent: out of memory for event %p\n", event);
            return;
        }
        pthread_mutex_init(&e->mutex, NULL);
        pthread_cond_init(&e->cond, NULL);
        e->object = event;
        size_t b_idx = event_hash(event);
        e->next = s_event_buckets[b_idx];
        s_event_buckets[b_idx] = e;
    } else {
        pthread_mutex_lock(&e->mutex);
        pthread_cond_broadcast(&e->cond);
        pthread_mutex_unlock(&e->mutex);
    }

    pthread_mutex_lock(&e->mutex);
    e->signaled = initially_signaled != 0;
    e->clear_mode = (uint8_t)clear_mode;
    e->initialized = true;
    e->waiters = 0;
    pthread_mutex_unlock(&e->mutex);

    /* Mirror native Horizon/SDK EventType layout into guest memory */
    uint8_t *bytes = (uint8_t *)event;
    *(uint64_t *)(bytes + 0x00) = (uintptr_t)event;
    *(uint64_t *)(bytes + 0x08) = (uintptr_t)event;
    bytes[0x10] = initially_signaled ? 1 : 0;
    bytes[0x11] = initially_signaled ? 1 : 0;
    bytes[0x12] = (uint8_t)clear_mode;
    bytes[0x13] = 1; /* initialized state */
    uint64_t zero_word = 0;
    memcpy(bytes + 0x14, &zero_word, sizeof zero_word);
    *(uint32_t *)(bytes + 0x1c) = 0;
    *(uint32_t *)(bytes + 0x20) = 0;

    pthread_mutex_unlock(&s_event_registry_mutex);

    fprintf(stderr, "[hle] nn::os::InitializeEvent: event=%p initially_signaled=%d clear_mode=%d (%s)\n",
            event, initially_signaled ? 1 : 0, clear_mode,
            clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO ? "AutoClear" : "ManualClear");
}

void nso_host_os_finalize_event(void *event) {
    if (!event) {
        fprintf(stderr, "[hle] nn::os::FinalizeEvent: null event pointer\n");
        return;
    }
    bool multiwait_waiting = ffrs_multiwait_event_waiting && ffrs_multiwait_event_waiting(event);
    bool multiwait_referenced = ffrs_multiwait_event_referenced && ffrs_multiwait_event_referenced(event);
    if (multiwait_waiting) {
        fprintf(stderr, "[multiwait] refusing Event finalization during active wait: event=%p "
                        "(race recorded; the event is retired, the waiting holder is released, "
                        "the process continues)\n", event);
    }
    pthread_mutex_lock(&s_event_registry_mutex);
    size_t b_idx = event_hash(event);
    struct nso_event_entry **slot = &s_event_buckets[b_idx];
    while (*slot && (*slot)->object != event) {
        slot = &(*slot)->next;
    }
    struct nso_event_entry *e = *slot;
    if (!e) {
        bool retired = find_retired_locked(event) != NULL;
        if (!retired) ((uint8_t *)event)[0x13] = 0;
        pthread_mutex_unlock(&s_event_registry_mutex);
        fprintf(stderr, "[hle] nn::os::FinalizeEvent: event=%p (no entry%s)\n",
                event, retired ? ", already finalized" : "");
        return;
    }
    *slot = e->next;
    e->dying = true;
    ((uint8_t *)event)[0x13] = 0;
    pthread_mutex_unlock(&s_event_registry_mutex);

    pthread_mutex_lock(&e->mutex);
    e->initialized = false;
    pthread_cond_broadcast(&e->cond);
    while (e->waiters) pthread_cond_wait(&e->cond, &e->mutex);
    pthread_mutex_unlock(&e->mutex);

    pthread_mutex_lock(&s_event_registry_mutex);
    while (e->users) pthread_cond_wait(&s_event_release_cond, &s_event_registry_mutex);
    retire_event_locked(e);
    pthread_mutex_unlock(&s_event_registry_mutex);

    if (multiwait_waiting) {
        pthread_mutex_lock(&e->mutex);
        e->signaled = true;
        pthread_mutex_unlock(&e->mutex);
        if (ffrs_multiwait_notify_event) ffrs_multiwait_notify_event(event);
    }
    trim_retired_events();

    fprintf(stderr, "[hle] nn::os::FinalizeEvent: event=%p retired (multiwait_waiting=%d multiwait_referenced=%d)\n",
            event, multiwait_waiting ? 1 : 0, multiwait_referenced ? 1 : 0);
}

void nso_host_os_signal_event(void *event) {
    struct nso_event_entry *e = borrow_event(event);
    if (!e) {
        struct nso_event_entry *r = NULL;
        pthread_mutex_lock(&s_event_registry_mutex);
        r = find_retired_locked(event);
        if (r) {
            pthread_mutex_lock(&r->mutex);
            r->signaled = true;
            pthread_mutex_unlock(&r->mutex);
        }
        pthread_mutex_unlock(&s_event_registry_mutex);
        if (r) {
            if (ffrs_multiwait_notify_event) ffrs_multiwait_notify_event(event);
            else if (ffrs_multiwait_notify) ffrs_multiwait_notify();
        }
        return;
    }

    pthread_mutex_lock(&e->mutex);
    if (!e->signaled) {
        e->signaled = true;
        ((uint8_t *)event)[0x10] = 1;
        if (e->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
            pthread_cond_signal(&e->cond);
        } else {
            pthread_cond_broadcast(&e->cond);
        }
    }
    pthread_mutex_unlock(&e->mutex);
    release_event(e);
    if(ffrs_multiwait_notify_event)ffrs_multiwait_notify_event(event);
    else if(ffrs_multiwait_notify)ffrs_multiwait_notify();

    static int signal_log_count = 0;
    if (++signal_log_count <= 10 || (signal_log_count & 1023) == 0) {
        fprintf(stderr, "[hle] nn::os::SignalEvent: event=%p (count=%d)\n", event, signal_log_count);
    }
}

void nso_host_os_clear_event(void *event) {
    struct nso_event_entry *e = borrow_event(event);
    if (!e) return;

    pthread_mutex_lock(&e->mutex);
    e->signaled = false;
    ((uint8_t *)event)[0x10] = 0;
    pthread_mutex_unlock(&e->mutex);
    release_event(e);

    static int clear_log_count = 0;
    if (++clear_log_count <= 10 || (clear_log_count & 1023) == 0) {
        fprintf(stderr, "[hle] nn::os::ClearEvent: event=%p (count=%d)\n", event, clear_log_count);
    }
}

void nso_host_os_wait_event(void *event) {
    struct nso_event_entry *e = borrow_event(event);
    if (!e) return;

    pthread_mutex_lock(&e->mutex);
    while (!e->signaled && e->initialized) {
        e->waiters++;
        pthread_cond_wait(&e->cond, &e->mutex);
        event_waiter_leave(e);
    }
    if (e->signaled && e->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
        e->signaled = false;
        ((uint8_t *)event)[0x10] = 0;
    }
    pthread_mutex_unlock(&e->mutex);
    release_event(e);

    static int wait_log_count = 0;
    if (++wait_log_count <= 10 || (wait_log_count & 1023) == 0) {
        fprintf(stderr, "[hle] nn::os::WaitEvent: event=%p satisfied (count=%d)\n", event, wait_log_count);
    }
}

bool nso_host_os_try_wait_event(void *event) {
    struct nso_event_entry *e = borrow_event(event);
    if (!e) return false;

    pthread_mutex_lock(&e->mutex);
    bool signaled = e->signaled;
    if (signaled && e->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
        e->signaled = false;
        ((uint8_t *)event)[0x10] = 0;
    }
    pthread_mutex_unlock(&e->mutex);
    release_event(e);

    return signaled;
}

bool nso_host_os_timed_wait_event(void *event, int64_t timeout_ns) {
    if (timeout_ns <= 0) {
        return nso_host_os_try_wait_event(event);
    }
    struct nso_event_entry *e = borrow_event(event);
    if (!e) return false;

    static int s_timed_wait_count = 0;
    if (++s_timed_wait_count <= 20 || (s_timed_wait_count & 1023) == 0) {
        fprintf(stderr, "[hle] TimedWaitEvent: count=%d event=%p timeout_ns=%" PRId64 "\n",
                s_timed_wait_count, event, timeout_ns);
    }

    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    // Guard against overflow when adding huge timeouts (e.g. TimeSpan::MaxValue)
    int64_t sec_to_add = timeout_ns / 1000000000LL;
    if (sec_to_add > 100000000LL) {
        sec_to_add = 100000000LL; // Cap at ~3 years to prevent kernel timespec overflow
    }
    deadline.tv_sec += sec_to_add;
    deadline.tv_nsec += timeout_ns % 1000000000LL;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&e->mutex);
    bool satisfied = false;
    while (!e->signaled && e->initialized) {
        e->waiters++;
        int rc = pthread_cond_timedwait(&e->cond, &e->mutex, &deadline);
        event_waiter_leave(e);
        if (rc != 0) {
            if (rc != ETIMEDOUT) {
                fprintf(stderr, "[hle] TimedWaitEvent: pthread_cond_timedwait error rc=%d\n", rc);
            }
            break;
        }
    }
    if (e->signaled) {
        satisfied = true;
        if (e->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
            e->signaled = false;
            ((uint8_t *)event)[0x10] = 0;
        }
    }
    pthread_mutex_unlock(&e->mutex);
    release_event(e);

    return satisfied;
}

bool nso_host_os_is_event_signaled(void *event) {
    if (!event) return false;
    pthread_mutex_lock(&s_event_registry_mutex);
    struct nso_event_entry *e = find_event_locked(event);
    bool s = false;
    if (e) {
        pthread_mutex_lock(&e->mutex);
        s = e->signaled;
        pthread_mutex_unlock(&e->mutex);
    } else {
        struct nso_event_entry *r = find_retired_locked(event);
        if (r) {
            pthread_mutex_lock(&r->mutex);
            s = r->signaled;
            pthread_mutex_unlock(&r->mutex);
        } else {
            s = ((uint8_t *)event)[0x10] != 0;
        }
    }
    pthread_mutex_unlock(&s_event_registry_mutex);
    return s;
}

bool nso_host_os_consume_if_auto(void *event) {
    if (!event) return false;
    pthread_mutex_lock(&s_event_registry_mutex);
    struct nso_event_entry *e = find_event_locked(event);
    bool s = false;
    if (e) {
        pthread_mutex_lock(&e->mutex);
        s = e->signaled;
        if (s && e->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
            e->signaled = false;
            ((uint8_t *)event)[0x10] = 0;
        }
        pthread_mutex_unlock(&e->mutex);
    } else {
        struct nso_event_entry *r = find_retired_locked(event);
        if (r) {
            pthread_mutex_lock(&r->mutex);
            s = r->signaled;
            if (s && r->clear_mode == NN_OS_EVENT_CLEAR_MODE_AUTO) {
                r->signaled = false;
            }
            pthread_mutex_unlock(&r->mutex);
        } else {
            s = ((uint8_t *)event)[0x10] != 0;
            if (s && ((uint8_t *)event)[0x12] == NN_OS_EVENT_CLEAR_MODE_AUTO) {
                ((uint8_t *)event)[0x10] = 0;
            }
        }
    }
    pthread_mutex_unlock(&s_event_registry_mutex);
    return s;
}

/* ========================================================================= */
/* nn::vi display bridge HLE Implementation                                  */
/* ========================================================================= */

/* The guest builds one display object and keeps the handles this bridge
 * hands out: the display handle at +0x18, the native window at +0x20, the
 * layer handle at +0x28 and the vsync event at +0x30 of its own 0x60 byte
 * object. The guest never dereferences the handles, it only hands them back
 * to the other four nn::vi calls, so they are opaque host tokens. The magic
 * values below turn a wrong or stale handle into a detected error instead of
 * a silently accepted pointer. */
#define NN_VI_DISPLAY_MAGIC 0x56494453u /* "VIDS" */
#define NN_VI_LAYER_MAGIC   0x56494C53u /* "VILS" */

struct nso_vi_display {
    uint32_t magic;
    uint32_t reserved;
    void *window;               /* the platform window bound when the display opened */
    uint64_t window_generation; /* the window holder generation at that moment */
    int32_t width;              /* 0: this layer cannot measure the platform window */
    int32_t height;
    void *vsync_event;          /* the guest's nn::os::SystemEventType object */
};

struct nso_vi_layer {
    uint32_t magic;
    uint32_t reserved;
    struct nso_vi_display *display;
};

static pthread_mutex_t s_vi_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool s_vi_initialized = false;
static void *s_vi_vsync_event = NULL;

/* The handles this bridge issued.
 *
 * A handle is validated by comparing it against this table, not by reading a
 * field of it: the guest passes the handle back, and a guest that hands over
 * something else must not make the host dereference an address it never
 * wrote. The magic values in the structs stay as a second line of defence,
 * but they are only read for a handle this bridge issued. */
#define NN_VI_MAX_HANDLES 16
static nso_vi_display *s_vi_displays[NN_VI_MAX_HANDLES];
static nso_vi_layer *s_vi_layers[NN_VI_MAX_HANDLES];

static bool vi_display_is_valid(const nso_vi_display *display) {
    bool valid = false;
    if (!display) return false;
    pthread_mutex_lock(&s_vi_mutex);
    for (size_t i = 0; i < NN_VI_MAX_HANDLES; i++) {
        if (s_vi_displays[i] == display) { valid = true; break; }
    }
    pthread_mutex_unlock(&s_vi_mutex);
    return valid && display->magic == NN_VI_DISPLAY_MAGIC;
}

static bool vi_layer_is_valid(const nso_vi_layer *layer) {
    bool valid = false;
    if (!layer) return false;
    pthread_mutex_lock(&s_vi_mutex);
    for (size_t i = 0; i < NN_VI_MAX_HANDLES; i++) {
        if (s_vi_layers[i] == layer) { valid = true; break; }
    }
    pthread_mutex_unlock(&s_vi_mutex);
    return valid && layer->magic == NN_VI_LAYER_MAGIC;
}

/* Registers an issued handle. Returns 0 when the table is full, which is
 * reported to the guest instead of handing out a handle that cannot be
 * validated later. */
static bool vi_register_display(nso_vi_display *display) {
    bool registered = false;
    pthread_mutex_lock(&s_vi_mutex);
    for (size_t i = 0; i < NN_VI_MAX_HANDLES; i++) {
        if (!s_vi_displays[i]) { s_vi_displays[i] = display; registered = true; break; }
    }
    pthread_mutex_unlock(&s_vi_mutex);
    return registered;
}

static bool vi_register_layer(nso_vi_layer *layer) {
    bool registered = false;
    pthread_mutex_lock(&s_vi_mutex);
    for (size_t i = 0; i < NN_VI_MAX_HANDLES; i++) {
        if (!s_vi_layers[i]) { s_vi_layers[i] = layer; registered = true; break; }
    }
    pthread_mutex_unlock(&s_vi_mutex);
    return registered;
}

void nso_host_vi_initialize(void) {
    pthread_mutex_lock(&s_vi_mutex);
    bool first = !s_vi_initialized;
    s_vi_initialized = true;
    pthread_mutex_unlock(&s_vi_mutex);
    if (first) {
        /* Bookkeeping only. There is no display device behind this call on
         * Android: the window belongs to the Activity and reaches the guest
         * through nn::vi::GetNativeWindow. Nothing is claimed here that does
         * not exist. */
        fprintf(stderr, "[hle] nn::vi::Initialize: display bridge initialised (bookkeeping only, no display device is opened here)\n");
    } else {
        fprintf(stderr, "[hle] nn::vi::Initialize: display bridge was already initialised\n");
    }
}

void nso_host_vi_open_default_display(nso_vi_display **out_display) {
    if (!out_display) {
        fprintf(stderr, "[hle] nn::vi::OpenDefaultDisplay: null out_display, nothing written\n");
        return;
    }
    struct nso_vi_display *display = (struct nso_vi_display *)calloc(1, sizeof(*display));
    if (!display) {
        *out_display = NULL;
        fprintf(stderr, "[hle] nn::vi::OpenDefaultDisplay: out of memory -> *out_display=NULL, no display created\n");
        return;
    }
    void *window = nso_host_native_window_get();
    uint64_t generation = nso_host_native_window_generation();
    display->magic = NN_VI_DISPLAY_MAGIC;
    display->window = window;
    display->window_generation = generation;
    /* The HLE layer has no portable way to measure the platform window: the
     * size belongs to the Android layer that owns the ANativeWindow
     * (src/android/native/game_window_jni.cpp). A 0 here therefore means "not
     * measured in this layer", not "a display without pixels". */
    display->width = 0;
    display->height = 0;
    display->vsync_event = NULL;
    if (!vi_register_display(display)) {
        free(display);
        *out_display = NULL;
        fprintf(stderr, "[hle] nn::vi::OpenDefaultDisplay: no room for another display handle -> "
                        "*out_display=NULL, no display created\n");
        return;
    }
    *out_display = display;

    fprintf(stderr, "[hle] nn::vi::OpenDefaultDisplay: display=%p bound to window=%p generation=%" PRIu64
                    " size=%dx%d (0x0 means the size is not measurable in this layer)\n",
            (void *)display, window, generation, display->width, display->height);
}

static pthread_t s_vsync_thread;
static volatile bool s_vsync_thread_started = false;

#if defined(__APPLE__)
__attribute__((weak)) int guest_process_get_target_fps(void) { return 0; }
#else
extern int guest_process_get_target_fps(void) __attribute__((weak));
#endif

static void *vsync_worker_thread(void *arg) {
    (void)arg;
    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    uint64_t next_ns = (uint64_t)now_ts.tv_sec * 1000000000ull + (uint64_t)now_ts.tv_nsec;
    while (1) {
        int target_fps = guest_process_get_target_fps ? guest_process_get_target_fps() : 0;
        if (target_fps <= 0) {
            const char *env_fps = getenv("FFRS_TARGET_FPS");
            if (env_fps && atoi(env_fps) > 0) target_fps = atoi(env_fps);
        }
        uint64_t interval_ns = 16666667; // default 60 Hz ticker (~16.67ms)
        if (target_fps == 40) {
            // Use the 120 Hz grid (3x40, 4x30) rather than 25 ms so a single 26 ms
            // frame does not drop straight to 50 ms (20 Hz); xbg_frame_pace holds 40 FPS.
            interval_ns = 8333333;
        } else if (target_fps > 60) {
            interval_ns = 1000000000ull / (uint64_t)target_fps;
        }

        next_ns += interval_ns;
        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        uint64_t now_ns = (uint64_t)now_ts.tv_sec * 1000000000ull + (uint64_t)now_ts.tv_nsec;
        if (now_ns < next_ns) {
            uint64_t wait_ns = next_ns - now_ns;
            struct timespec ts;
            ts.tv_sec = (time_t)(wait_ns / 1000000000ull);
            ts.tv_nsec = (long)(wait_ns % 1000000000ull);
            nanosleep(&ts, NULL);
        } else if (now_ns - next_ns > interval_ns) {
            next_ns = now_ns;
        }
        nso_host_vi_signal_vsync_event();
    }
    return NULL;
}

void nso_host_vi_get_display_vsync_event(void *event, nso_vi_display *display) {
    if (!event) {
        fprintf(stderr, "[hle] nn::vi::GetDisplayVsyncEvent: null event object, nothing written\n");
        return;
    }
    if (!vi_display_is_valid(display)) {
        fprintf(stderr, "[hle] nn::vi::GetDisplayVsyncEvent: display=%p is not a handle this bridge issued"
                        " -> no event created, the guest's event object is left untouched and unsignalled\n",
                (void *)display);
        return;
    }
    /* A real nn::os event, built with the already bound nn::os event family
     * so that nn::os::WaitEvent and nn::os::SignalEvent operate on the same
     * object. */
    nso_host_os_initialize_event(event, false, NN_OS_EVENT_CLEAR_MODE_MANUAL);
    /* The guest's field is an nn::os::SystemEventType, so the object is also
     * registered with the nn::os system event family that owns that type:
     * nn::os::WaitSystemEvent then waits on a known event instead of an
     * implicitly created one. That family owns the state and never rewrites
     * the guest object. */
    nso_system_event_entry *system_event = borrow_system_event(event);
    if (system_event) {
        pthread_mutex_lock(&s_system_event_mutex);
        system_event->signaled = false;
        system_event->initialized = true;
        pthread_mutex_unlock(&s_system_event_mutex);
    }
    pthread_mutex_lock(&s_vi_mutex);
    display->vsync_event = event;
    s_vi_vsync_event = event;
    if (!s_vsync_thread_started) {
        s_vsync_thread_started = true;
        pthread_create(&s_vsync_thread, NULL, vsync_worker_thread, NULL);
    }
    pthread_mutex_unlock(&s_vi_mutex);

    fprintf(stderr, "[hle] nn::vi::GetDisplayVsyncEvent: display=%p event=%p created, 60Hz ticker started\n",
            (void *)display, event);
}

void nso_host_vi_create_layer(nso_vi_layer **out_layer, nso_vi_display *display) {
    if (!out_layer) {
        fprintf(stderr, "[hle] nn::vi::CreateLayer: null out_layer, nothing written\n");
        return;
    }
    if (!vi_display_is_valid(display)) {
        *out_layer = NULL;
        fprintf(stderr, "[hle] nn::vi::CreateLayer: display=%p is not a handle this bridge issued"
                        " -> *out_layer=NULL, no layer created\n",
                (void *)display);
        return;
    }
    struct nso_vi_layer *layer = (struct nso_vi_layer *)calloc(1, sizeof(*layer));
    if (!layer) {
        *out_layer = NULL;
        fprintf(stderr, "[hle] nn::vi::CreateLayer: out of memory -> *out_layer=NULL, no layer created\n");
        return;
    }
    layer->magic = NN_VI_LAYER_MAGIC;
    layer->display = display;
    if (!vi_register_layer(layer)) {
        free(layer);
        *out_layer = NULL;
        fprintf(stderr, "[hle] nn::vi::CreateLayer: no room for another layer handle -> "
                        "*out_layer=NULL, no layer created\n");
        return;
    }
    *out_layer = layer;

    fprintf(stderr, "[hle] nn::vi::CreateLayer: layer=%p bound to display=%p window=%p\n",
            (void *)layer, (void *)display, display->window);
}

void nso_host_vi_get_native_window(void **out_window, nso_vi_layer *layer) {
    if (!out_window) {
        fprintf(stderr, "[hle] nn::vi::GetNativeWindow: null out_window, nothing written\n");
        return;
    }
    if (!vi_layer_is_valid(layer)) {
        *out_window = NULL;
        fprintf(stderr, "[hle] nn::vi::GetNativeWindow: layer=%p is not a handle this bridge issued"
                        " -> *out_window=NULL, no window written\n",
                (void *)layer);
        return;
    }
    nso_vi_display *display = layer->display;
    /* The guest dereferences this pointer, so a NULL answer is a fault, not a
     * reply. The Activity publishes the window from surfaceCreated, and the
     * SurfaceView's surface is torn down and published again when the window
     * is re-laid out, so the guest can ask in the gap. Wait for the live
     * window instead of handing out a null one; the wait is bounded and
     * reported, never silent. */
    void *window = nso_host_native_window_wait_stable(200, 60000);
    if (!window) {
        *out_window = NULL;
        fprintf(stderr, "[hle] nn::vi::GetNativeWindow: layer=%p display=%p -> *out_window=NULL"
                        " (no platform window stayed published for 200 ms within 60 s;"
                        " the guest will fault on it)\n",
                (void *)layer, (void *)display);
        return;
    }
    if (display && display->window != window) {
        /* The window the display was opened against is not the window the
         * platform publishes now: the Activity replaced its Surface. The live
         * window is handed out, because the stale one may already have been
         * released, and the mismatch is reported instead of being hidden. */
        fprintf(stderr, "[hle] nn::vi::GetNativeWindow: layer=%p display=%p was bound to window=%p"
                        " generation=%" PRIu64 ", the platform publishes window=%p now"
                        " -> the live window is handed out\n",
                (void *)layer, (void *)display, display->window, display->window_generation, window);
    }
    *out_window = window;

    fprintf(stderr, "[hle] nn::vi::GetNativeWindow: layer=%p display=%p -> *out_window=%p"
                    " (the platform window a Vulkan surface is created from)\n",
            (void *)layer, (void *)display, window);
}

static uint64_t s_vi_frame_number = 1;

uint32_t nso_host_vi_get_latest_frame_number(uint64_t *out_frame_number, const void *layer) {
    pthread_mutex_lock(&s_vi_mutex);
    uint64_t current = s_vi_frame_number;
    pthread_mutex_unlock(&s_vi_mutex);
    if (out_frame_number) {
        *out_frame_number = current;
    }
    static int logged = 0;
    if (logged++ < 10 || (current & 63) == 0) {
        fprintf(stderr, "[hle] nn::vi::GetLatestFrameNumber: layer=%p -> frame_number=%" PRIu64 " rc=0\n",
                layer, current);
    }
    return 0; // ResultSuccess
}

int nso_host_vi_list_frame_history(void *out_frame_infos, int count, const void *layer) {
    static int once = 0;
    if (!once++ || count > 0) {
        fprintf(stderr, "[hle] nn::vi::ListFrameHistory: out=%p count=%d layer=%p -> returning 0\n",
                out_frame_infos, count, layer);
    }
    return 0;
}

void nso_host_vi_signal_vsync_event(void) {
    pthread_mutex_lock(&s_vi_mutex);
    s_vi_frame_number++;
    void *event = s_vi_vsync_event;
    uint64_t frame = s_vi_frame_number;
    pthread_mutex_unlock(&s_vi_mutex);
    if (!event) {
        return;
    }
    /* Signal the SystemEvent that Viewport Thread waits on */
    nso_host_os_signal_system_event(event);

    static int vsync_log_count = 0;
    if (vsync_log_count++ < 10 || (vsync_log_count & 511) == 0) {
        fprintf(stderr, "[hle] nn::vi: vsync event=%p signalled (tick=%d frame=%" PRIu64 ")\n",
                event, vsync_log_count, frame);
    }
}

/* ========================================================================= */
/* posix_memalign / memalign HLE Implementation                              */
/* ========================================================================= */

extern int guest_process_interposed_aligned_alloc(size_t,size_t,void **) __attribute__((weak));
static int try_game_aligned_alloc(size_t alignment,size_t bytes,void **out) {
    int r=guest_process_interposed_aligned_alloc?guest_process_interposed_aligned_alloc(alignment,bytes,out):0;
    if(r<0){fprintf(stderr,"[allocator-interpose] invalid guest allocator ownership\n");abort();}
    return r;
}
int nso_host_posix_memalign(void **memptr, size_t alignment, size_t size) {
    if (!memptr) {
        fprintf(stderr, "[hle] posix_memalign: null memptr pointer\n");
        return EINVAL;
    }
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0) {
        fprintf(stderr, "[hle] posix_memalign: invalid alignment %zu (must be power of two >= %zu)\n",
                alignment, sizeof(void *));
        return EINVAL;
    }
    void *ptr = NULL;
    int saved_errno=errno;
    if(try_game_aligned_alloc(alignment,size,&ptr)) {
        errno=saved_errno;
        if(!ptr && size)return ENOMEM;
        heap_owner_record(ptr,size,HEAP_OWNER_GUEST_PAGE);
        *memptr=ptr;return 0;
    }
    size_t alloc_size = (size == 0) ? sizeof(void *) : size;
    int rc = posix_memalign(&ptr, alignment, alloc_size);
    if (rc != 0) {
        fprintf(stderr, "[hle] posix_memalign: allocation failed alignment=%zu size=%zu rc=%d\n",
                alignment, size, rc);
        return rc;
    }
    memset(ptr, 0, alloc_size);
    heap_owner_record(ptr,alloc_size,HEAP_OWNER_HOST_SCUdo);
    *memptr = ptr;
    fprintf(stderr, "[hle] posix_memalign: memptr=%p alignment=%zu (0x%zx) size=%zu (0x%zx) -> *memptr=%p rc=0\n",
            (void *)memptr, alignment, alignment, size, size, ptr);
    return 0;
}

void *nso_host_memalign(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        fprintf(stderr, "[hle] memalign: invalid alignment %zu\n", alignment);
        return NULL;
    }
    void *ptr = NULL;
    if(try_game_aligned_alloc(alignment,size,&ptr)) {
        heap_owner_record(ptr,size,HEAP_OWNER_GUEST_PAGE);
        return ptr;
    }
    size_t alloc_align = alignment < sizeof(void *) ? sizeof(void *) : alignment;
    size_t alloc_size = (size == 0) ? sizeof(void *) : size;
    int rc = posix_memalign(&ptr, alloc_align, alloc_size);
    if (rc != 0) {
        fprintf(stderr, "[hle] memalign: allocation failed alignment=%zu size=%zu rc=%d\n",
                alignment, size, rc);
        return NULL;
    }
    memset(ptr, 0, alloc_size);
    heap_owner_record(ptr,alloc_size,HEAP_OWNER_HOST_SCUdo);
    fprintf(stderr, "[hle] memalign: alignment=%zu (0x%zx) size=%zu (0x%zx) -> %p\n",
            alignment, alignment, size, size, ptr);
    return ptr;
}

void *nso_host_aligned_alloc(size_t alignment, size_t size) {
    return nso_host_memalign(alignment, size);
}

void *nso_host_valloc(size_t size) {
    return nso_host_memalign(4096, size);
}

#if defined(__APPLE__)
__attribute__((weak)) int guest_process_is_guest_memory(uintptr_t addr) { (void)addr; return 0; }
__attribute__((weak)) int guest_process_interposed_free(void *ptr) { (void)ptr; return 0; }
__attribute__((weak)) int guest_process_release_guest_page_block(void *ptr, size_t bytes) { (void)ptr; (void)bytes; return -1; }
#else
extern int guest_process_is_guest_memory(uintptr_t) __attribute__((weak));
extern int guest_process_interposed_free(void *) __attribute__((weak));
extern int guest_process_release_guest_page_block(void *, size_t) __attribute__((weak));
#endif

void nso_host_free(void *ptr) {
    if (!ptr) {
        return;
    }
    size_t bytes = 0;
    enum heap_owner_kind owner = heap_owner_lookup(ptr, &bytes);
    int is_guest = (owner == HEAP_OWNER_GUEST_PAGE) ||
                   (guest_process_is_guest_memory ? guest_process_is_guest_memory((uintptr_t)ptr) : 0);
    if (is_guest) {
        heap_owner_forget(ptr);
        if (guest_process_interposed_free && guest_process_interposed_free(ptr) == 1) {
            return;
        }
        if (owner == HEAP_OWNER_GUEST_PAGE && guest_process_release_guest_page_block) {
            if (guest_process_release_guest_page_block(ptr, bytes) == 0) return;
        }
        return;
    }
    if (owner == HEAP_OWNER_HOST_SCUdo) heap_owner_forget(ptr);
    free(ptr);
}

static int is_readable(const void *ptr, size_t len) {
    if (!ptr || (uintptr_t)ptr < 4096) return 0;
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    ssize_t ret = write(pfd[1], ptr, len);
    close(pfd[0]);
    close(pfd[1]);
    return ret == (ssize_t)len;
}

uint64_t nso_host_diag_abort_impl(void) {
    uint64_t cur_fp = 0, cur_lr = 0;
    uint64_t cur_x0 = 0, cur_x19 = 0, cur_x20 = 0, cur_x21 = 0, cur_x22 = 0, cur_x8 = 0;
#if defined(__aarch64__)
    __asm__ volatile("mov %0, x29" : "=r"(cur_fp));
    __asm__ volatile("mov %0, x30" : "=r"(cur_lr));
    __asm__ volatile("mov %0, x0"  : "=r"(cur_x0));
    __asm__ volatile("mov %0, x19" : "=r"(cur_x19));
    __asm__ volatile("mov %0, x20" : "=r"(cur_x20));
    __asm__ volatile("mov %0, x21" : "=r"(cur_x21));
    __asm__ volatile("mov %0, x22" : "=r"(cur_x22));
    __asm__ volatile("mov %0, x8"  : "=r"(cur_x8));
#endif
    fprintf(stderr, "[hle] nn::diag::detail::AbortImpl: lr=0x%" PRIx64 " fp=0x%" PRIx64 " x0=0x%" PRIx64 " x19=%p x20=%p x21=0x%" PRIx64 " x22=%p x8=0x%" PRIx64 "\n",
            cur_lr, cur_fp, cur_x0, (void *)cur_x19, (void *)cur_x20, cur_x21, (void *)cur_x22, cur_x8);

    /* Frame chain walk */
    uint64_t fp = cur_fp;
    for (int depth = 0; depth < 16; depth++) {
        if (!fp || (fp & 15) || fp < 0x1000) break;
        if (!is_readable((const void *)(uintptr_t)fp, 16)) break;
        const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
        uint64_t next_fp = frame[0];
        uint64_t ret_addr = frame[1];
        fprintf(stderr, "[hle]   frame[%d]: fp=0x%" PRIx64 " ret=0x%" PRIx64 "\n", depth, next_fp, ret_addr);
        if (next_fp <= fp) break;
        fp = next_fp;
    }

    /* Decode UTF-16 message string in x22 if valid readable pointer */
    char message[1024];
    message[0] = '\0';
    if (cur_x22 && !(cur_x22 & 1) && cur_x22 >= 0x1000 && is_readable((const void *)(uintptr_t)cur_x22, 2)) {
        const uint16_t *u16 = (const uint16_t *)(uintptr_t)cur_x22;
        char utf8[1024];
        size_t out = 0;
        for (size_t in = 0; in < 512 && out + 4 < sizeof(utf8); in++) {
            if (!is_readable(&u16[in], 2) || u16[in] == 0) break;
            uint32_t cp = u16[in];
            if (cp >= 0xd800 && cp <= 0xdbff && in + 1 < 512 && is_readable(&u16[in + 1], 2)) {
                uint32_t low = u16[in + 1];
                if (low >= 0xdc00 && low <= 0xdfff) {
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                    in++;
                }
            }
            if (cp < 0x80) {
                utf8[out++] = (char)cp;
            } else if (cp < 0x800) {
                utf8[out++] = (char)(0xc0 | (cp >> 6));
                utf8[out++] = (char)(0x80 | (cp & 0x3f));
            } else if (cp < 0x10000) {
                utf8[out++] = (char)(0xe0 | (cp >> 12));
                utf8[out++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                utf8[out++] = (char)(0x80 | (cp & 0x3f));
            } else {
                utf8[out++] = (char)(0xf0 | (cp >> 18));
                utf8[out++] = (char)(0x80 | ((cp >> 12) & 0x3f));
                utf8[out++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                utf8[out++] = (char)(0x80 | (cp & 0x3f));
            }
        }
        utf8[out] = '\0';
        if (out > 0) {
            fprintf(stderr, "[hle] nn::diag::detail::AbortImpl message: \"%s\"\n", utf8);
            size_t copy=out<sizeof(message)-1?out:sizeof(message)-1;
            memcpy(message,utf8,copy);message[copy]='\0';
        }
    }
    /* A fatal error is fatal.
     *
     * The guest does not expect this call to return. The v62 RG477M boot
     * shows why: after the abort handler, the guest falls through into the
     * udf #0 trap at module offset 0x11f8, because this stub used to print
     * the message and hand control back to the guest. Ending the run here,
     * with the game's own message already on stderr, is what the guest asked
     * for, and it keeps every future game-declared failure legible instead
     * of turning it into a mystery illegal instruction.
     *
     * The exit code is the one a real abort() produces, and the process end
     * is the same shape the runtime already uses for a guest fault: report,
     * flush, leave. */
    fprintf(stderr,"[guest-abort] nn::diag::detail::AbortImpl: the guest aborted%s%s\n",
            message[0]?": ":"",message);
    fflush(stderr);
    _exit(NN_DIAG_ABORT_EXIT_CODE);
    return 0;
}

int32_t nso_host_diag_get_backtrace(uintptr_t *out_backtrace, int32_t count) {
    if (!out_backtrace || count <= 0) return 0;
    int32_t depth = 0;
#if defined(__aarch64__)
    uint64_t fp = 0;
    __asm__ volatile("mov %0, x29" : "=r"(fp));
    while (depth < count && fp && !(fp & 15) && fp >= 0x1000) {
        if (!is_readable((const void *)(uintptr_t)fp, 16)) break;
        const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
        uint64_t next_fp = frame[0];
        uint64_t ret_addr = frame[1];
        if (depth > 0) {
            out_backtrace[depth - 1] = ret_addr;
        }
        depth++;
        if (next_fp <= fp) break;
        fp = next_fp;
    }
    if (depth > 0) depth--;
#endif
    fprintf(stderr, "[hle] nn::diag::GetBacktrace: out=%p count=%d -> captured=%d\n",
            (void *)out_backtrace, count, depth);
    return depth;
}

typedef struct std_mutex_entry {
    void *guest_ptr;
    pthread_mutex_t mutex;
    struct std_mutex_entry *next;
} std_mutex_entry;

static pthread_mutex_t s_std_mutex_lock = PTHREAD_MUTEX_INITIALIZER;
static std_mutex_entry *s_std_mutex_head = NULL;

static pthread_mutex_t *get_std_mutex(void *ptr) {
    if (!ptr) return NULL;
    pthread_mutex_lock(&s_std_mutex_lock);
    std_mutex_entry *e = s_std_mutex_head;
    while (e) {
        if (e->guest_ptr == ptr) {
            pthread_mutex_unlock(&s_std_mutex_lock);
            return &e->mutex;
        }
        e = e->next;
    }
    e = calloc(1, sizeof(*e));
    e->guest_ptr = ptr;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
    pthread_mutex_init(&e->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    e->next = s_std_mutex_head;
    s_std_mutex_head = e;
    pthread_mutex_unlock(&s_std_mutex_lock);
    return &e->mutex;
}

void nso_host_std_mutex_lock(void *m) {
    pthread_mutex_t *pm = get_std_mutex(m);
    if (pm) pthread_mutex_lock(pm);
}

void nso_host_std_mutex_unlock(void *m) {
    pthread_mutex_t *pm = get_std_mutex(m);
    if (pm) pthread_mutex_unlock(pm);
}

typedef struct std_cv_entry {
    void *guest_ptr;
    pthread_cond_t cond;
    struct std_cv_entry *next;
} std_cv_entry;

static pthread_mutex_t s_std_cv_lock = PTHREAD_MUTEX_INITIALIZER;
static std_cv_entry *s_std_cv_head = NULL;

static pthread_cond_t *get_std_cv(void *ptr) {
    if (!ptr) return NULL;
    pthread_mutex_lock(&s_std_cv_lock);
    std_cv_entry *e = s_std_cv_head;
    while (e) {
        if (e->guest_ptr == ptr) {
            pthread_mutex_unlock(&s_std_cv_lock);
            return &e->cond;
        }
        e = e->next;
    }
    e = calloc(1, sizeof(*e));
    e->guest_ptr = ptr;
    pthread_cond_init(&e->cond, NULL);
    e->next = s_std_cv_head;
    s_std_cv_head = e;
    pthread_mutex_unlock(&s_std_cv_lock);
    return &e->cond;
}

void nso_host_std_cv_notify_one(void *cv) {
    pthread_cond_t *pc = get_std_cv(cv);
    if (pc) pthread_cond_signal(pc);
}

void nso_host_std_cv_notify_all(void *cv) {
    pthread_cond_t *pc = get_std_cv(cv);
    if (pc) pthread_cond_broadcast(pc);
}

void nso_host_std_cv_wait(void *cv, void *unique_lock_ptr) {
    pthread_cond_t *pc = get_std_cv(cv);
    if (!pc || !unique_lock_ptr) return;
    void *m = *(void **)unique_lock_ptr;
    pthread_mutex_t *pm = get_std_mutex(m);
    if (pm) pthread_cond_wait(pc, pm);
}

uint64_t nso_host_steady_clock_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

int nso_host_pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                                    clockid_t clock_id, const struct timespec *abstime) {
    /* libc++'s timed wait passes the same guest condition_variable and mutex
     * as its imported lock/notify/untimed-wait calls. They are opaque keys:
     * waiting on the guest bytes leaves the real host mutex locked forever,
     * so the producer cannot acquire it to satisfy the predicate. */
    if (!cond || !mutex || !abstime || abstime->tv_nsec < 0 ||
        abstime->tv_nsec >= 1000000000L) return EINVAL;
    pthread_cond_t *host_cond = get_std_cv(cond);
    pthread_mutex_t *host_mutex = get_std_mutex(mutex);
    if (!host_cond || !host_mutex) return EINVAL;
    typedef int (*pfn_clockwait)(pthread_cond_t *, pthread_mutex_t *, clockid_t, const struct timespec *);
    static pfn_clockwait s_clockwait = NULL;
    static int s_clockwait_inited = 0;
    if (!s_clockwait_inited) {
        s_clockwait = (pfn_clockwait)dlsym(RTLD_DEFAULT, "pthread_cond_clockwait");
        s_clockwait_inited = 1;
    }
    if (s_clockwait) {
        return s_clockwait(host_cond, host_mutex, clock_id, abstime);
    }
    if (clock_id == CLOCK_MONOTONIC && abstime) {
        struct timespec mono_now, real_now;
        clock_gettime(CLOCK_MONOTONIC, &mono_now);
        clock_gettime(CLOCK_REALTIME, &real_now);
        int64_t diff_sec = (int64_t)abstime->tv_sec - (int64_t)mono_now.tv_sec;
        int64_t diff_nsec = (int64_t)abstime->tv_nsec - (int64_t)mono_now.tv_nsec;
        if (diff_sec < 0 || (diff_sec == 0 && diff_nsec <= 0)) {
            return ETIMEDOUT;
        }
        struct timespec real_abstime;
        real_abstime.tv_sec = real_now.tv_sec + diff_sec;
        real_abstime.tv_nsec = real_now.tv_nsec + diff_nsec;
        if (real_abstime.tv_nsec >= 1000000000L) {
            real_abstime.tv_sec += real_abstime.tv_nsec / 1000000000L;
            real_abstime.tv_nsec %= 1000000000L;
        } else if (real_abstime.tv_nsec < 0) {
            real_abstime.tv_sec -= 1;
            real_abstime.tv_nsec += 1000000000L;
        }
        return pthread_cond_timedwait(host_cond, host_mutex, &real_abstime);
    }
    if (clock_id != CLOCK_REALTIME) return EINVAL;
    return pthread_cond_timedwait(host_cond, host_mutex, abstime);
}

void nso_host_cxa_pure_virtual(void) {
    fprintf(stderr, "[hle] __cxa_pure_virtual called!\n");
    abort();
}

char *nso_host_setlocale(int category, const char *locale) {
    (void)category; (void)locale;
    static char c_locale[] = "C";
    return c_locale;
}

char *nso_host_getenv(const char *name) {
    (void)name;
    return NULL;
}

char *nso_host_nl_langinfo(int item) {
    (void)item;
    static char utf8[] = "UTF-8";
    return utf8;
}

int nso_host_gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    if (!tv) {
        return -1;
    }
    return gettimeofday(tv, NULL);
}

pid_t nso_host_getpid(void) {
    pid_t pid = getpid();
    fprintf(stderr, "[hle] getpid -> %d\n", (int)pid);
    return pid;
}

uint32_t nso_host_get_current_process_handle(void) {
    pid_t pid = getpid();
    uint32_t handle = (uint32_t)pid;
    fprintf(stderr, "[hle] nn::os::GetCurrentProcessHandle -> handle=0x%x (pid=%d)\n", handle, (int)pid);
    return handle;
}

uint32_t nso_host_nn_result_is_failure(uint32_t result) {
    uint32_t is_failure = (result != 0) ? 1 : 0;
    fprintf(stderr, "[hle] nnResultIsFailure: res=0x%x -> %u\n", result, is_failure);
    return is_failure;
}

uint32_t nso_host_nn_result_is_success(uint32_t result) {
    uint32_t is_success = (result == 0) ? 1 : 0;
    fprintf(stderr, "[hle] nnResultIsSuccess: res=0x%x -> %u\n", result, is_success);
    return is_success;
}

uint32_t nso_host_nn_result_get_module(uint32_t result) {
    uint32_t module = result & 0x1ff;
    fprintf(stderr, "[hle] nnResultGetModule: res=0x%x -> %u\n", result, module);
    return module;
}

uint32_t nso_host_nn_result_get_description(uint32_t result) {
    uint32_t description = (result >> 9) & 0x1fff;
    fprintf(stderr, "[hle] nnResultGetDescription: res=0x%x -> %u\n", result, description);
    return description;
}

uint32_t nso_host_nn_result_success(void) {
    fprintf(stderr, "[hle] nnResultSuccess -> 0\n");
    return 0;
}

/* ========================================================================= */
/* nnsslInitialize / nnsslFinalize HLE Implementation                         */
/* Nintendo SDK SSL service lifecycle stubs.                                  */
/* nnsslInitialize: no parameters, returns nn::Result (0 = success).          */
/* nnsslFinalize:   no parameters, returns nn::Result (0 = success).          */
/* We do not perform real TLS handshakes or certificate validation.           */
/*                                                                          */
/* ABI evidence (retail Nintendo SDK NSO, build_id                            */
/* 0023a1b06130cd795f7bc4613772af0af71c8cfd000000000000000000000000,      */
/* sha256 9dfd1cc6d3209d857dcafb191736265ac812401ddcc7b49dabf3bc0b114655a9): */
/*   nnsslInitialize  @ sdk module_offset 0x4335e0 (size 24)                  */
/*     stp x29,x30,[sp,#-0x10]! ; mov x29,sp ; bl <internal> ;                */
/*     and w0,w0,#0x3fffff ; ldp x29,x30,[sp],#0x10 ; ret                     */
/*   nnsslFinalize    @ sdk module_offset 0x433620 (size 24)                  */
/*     stp x29,x30,[sp,#-0x10]! ; mov x29,sp ; bl <internal> ;                */
/*     and w0,w0,#0x3fffff ; ldp x29,x30,[sp],#0x10 ; ret                     */
/* No argument is staged before the call, so both take zero parameters, and   */
/* both return a masked nn::Result in w0 (bits 0..21 = module|description;   */
/* 0 = success). The import gateway (native_boundary.S) forwards w0 to the    */
/* guest unchanged, so nnsslFinalize must return 0 rather than void.          */
/* ========================================================================= */

static bool s_ssl_initialized = false;

int32_t nso_host_ssl_initialize(void) {
    s_ssl_initialized = true;
    fprintf(stderr, "[hle] nnsslInitialize: initialized Nintendo SSL service (stub) -> returning 0\n");
    return 0;
}

int32_t nso_host_ssl_finalize(void) {
    s_ssl_initialized = false;
    fprintf(stderr, "[hle] nnsslFinalize: finalized Nintendo SSL service (stub) -> returning 0\n");
    return 0;
}

bool nso_host_ssl_is_initialized(void) {
    return s_ssl_initialized;
}

/* ========================================================================= */
/* stdio HLE: stream objects, print entry points and stream writes          */
/* ========================================================================= */
/* The guest imports stdout/stdin/stderr as STT_OBJECT data symbols, not as  */
/* callables. The loader binds such an import to the *address of the object* */
/* (R_GLOB_DAT, zero addend) and the guest then loads the object value:     */
/*   adrp x8, :got:stdout                                                  */
/*   ldr  x8, [x8, :got_lo12:stdout]   // address of the stdout object      */
/*   ldr  x0, [x8]                     // the FILE* the object holds         */
/* An unresolved data import instead receives a PROT_NONE sentinel slot, so  */
/* that second load faults with SIGSEGV. The binding must therefore be a     */
/* readable, writable host location holding a live host FILE*: never a       */
/* function entry, never a BRK sentinel, never a call target.               */
/*                                                                          */
/* The guest hands the same FILE* back to the host stdio functions below, so */
/* the guest stream and the host stream stay one object and guest output     */
/* reaches the host log.                                                     */
/* ========================================================================= */

/* These buffers live on the guest stack (the guest stack is the host thread
 * stack of the running guest), so the bounds stay small: the whole scratch
 * area of one call must stay a small fraction of the guest stack. */
#define NSO_STDIO_FORMAT_LIMIT 4096
#define NSO_STDIO_TEXT_LIMIT 16384
#define NSO_STDIO_OUTPUT_LIMIT 16384

int nso_host_vsnprintf(char *out, size_t bytes, const char *format, const void *guest_va_list) {
#if defined(__ANDROID__) && defined(__aarch64__)
    /* Both SDK and Bionic use AAPCS64: stack/gr_top/vr_top pointers and two
     * signed 32-bit offsets. A >16-byte va_list argument is passed indirectly.
     * Copy it so libc cannot advance the guest's live descriptor. */
    _Static_assert(sizeof(va_list) == 32, "verified AAPCS64 va_list size");
    if ((!out && bytes) || !format || !guest_va_list) return -1;
    va_list copy;
    memcpy(&copy, guest_va_list, sizeof(copy));
    int value = vsnprintf(out, bytes, format, copy);
    va_end(copy);
    return value;
#else
    (void)out; (void)bytes; (void)format; (void)guest_va_list;
    return -1; /* Other host va_list layouts are not admitted. */
#endif
}

struct nso_stdio_stream {
    const char *name;
    FILE *object;
    bool logged;
};
static struct nso_stdio_stream s_stdio_streams[3]={
    {"stdout",NULL,false},{"stdin",NULL,false},{"stderr",NULL,false}};

static struct nso_stdio_stream *stdio_stream_for(const char *name) {
    if(!name)return NULL;
    for(size_t i=0;i<sizeof(s_stdio_streams)/sizeof(s_stdio_streams[0]);i++)
        if(!strcmp(s_stdio_streams[i].name,name))return &s_stdio_streams[i];
    return NULL;
}
/* One host mirror per guest stream. The guest may write the object slot, so
 * the mirror keeps the guest write away from the host libc's own variable. */
static FILE *stdio_stream_object(struct nso_stdio_stream *stream) {
    if(!stream->object) {
        if(!strcmp(stream->name,"stdout"))stream->object=stdout;
        else if(!strcmp(stream->name,"stdin"))stream->object=stdin;
        else stream->object=stderr;
    }
    return stream->object;
}
uint64_t nso_host_stdio_object(const char *name) {
    struct nso_stdio_stream *stream=stdio_stream_for(name);
    if(!stream)return 0;
    FILE *object=stdio_stream_object(stream);
    if(!stream->logged) {
        stream->logged=true;
        fprintf(stderr,"[hle] stdio-object: %s -> host FILE*=%p (object address=%p, writable mirror)\n",
            stream->name,(void *)object,(void *)&stream->object);
    }
    return (uint64_t)(uintptr_t)&stream->object;
}

/* The guest owns the format string, its content and its termination. Copy it
 * into a bounded host buffer before the host libc parses it, so an unbounded
 * or unterminated guest string is never walked by the host. */
static const char *stdio_format_copy(const char *guest,char *buffer,size_t limit) {
    if(!guest)return NULL;
    for(size_t i=0;i<limit;i++) {
        char c=guest[i];
        buffer[i]=c;
        if(!c)return buffer;
    }
    buffer[limit-1]='\0';
    return NULL;
}
/* Same bound for a plain guest text argument (puts/fputs). */
static const char *stdio_text_copy(const char *guest,char *buffer,size_t limit) {
    if(!guest)return NULL;
    size_t i=0;
    for(;i+1<limit;i++) {
        char c=guest[i];
        buffer[i]=c;
        if(!c)return buffer;
    }
    buffer[i]='\0';
    if(guest[i])fprintf(stderr,"[hle] stdio: guest text truncated at %zu bytes\n",limit-1);
    return buffer;
}

int nso_host_vprintf(const char *fmt,va_list ap) {
    char format[NSO_STDIO_FORMAT_LIMIT];
    const char *parsed=stdio_format_copy(fmt,format,sizeof(format));
    if(!parsed) {
        fprintf(stderr,"[hle] printf: unusable guest format string %p\n",(const void *)fmt);
        return -1;
    }
    int result=vprintf(parsed,ap);
    fprintf(stderr,"[hle] printf: -> %d\n",result);
    return result;
}
int nso_host_vfprintf(FILE *stream,const char *fmt,va_list ap) {
    char format[NSO_STDIO_FORMAT_LIMIT];
    const char *parsed=stdio_format_copy(fmt,format,sizeof(format));
    if(!parsed) {
        fprintf(stderr,"[hle] fprintf: unusable guest format string %p\n",(const void *)fmt);
        return -1;
    }
    int result=vfprintf(stream,parsed,ap);
    fprintf(stderr,"[hle] fprintf: stream=%p -> %d\n",(void *)stream,result);
    return result;
}
/* sprintf has no guest-supplied bound, so the formatted result is produced in
 * a bounded host buffer and copied out. The guest sees the full length, and a
 * truncated copy is reported instead of overrunning guest memory. */
int nso_host_vsprintf(char *buf,const char *fmt,va_list ap) {
    char format[NSO_STDIO_FORMAT_LIMIT];
    const char *parsed=stdio_format_copy(fmt,format,sizeof(format));
    if(!parsed) {
        fprintf(stderr,"[hle] sprintf: unusable guest format string %p\n",(const void *)fmt);
        return -1;
    }
    char scratch[NSO_STDIO_OUTPUT_LIMIT];
    int result=vsnprintf(scratch,sizeof(scratch),parsed,ap);
    if(result<0) {
        fprintf(stderr,"[hle] sprintf: formatting failed\n");
        return result;
    }
    size_t length=(size_t)result;
    size_t copy=length<sizeof(scratch)?length:sizeof(scratch)-1;
    if(copy<length)fprintf(stderr,"[hle] sprintf: guest buffer truncated at %zu of %zu bytes\n",copy,length);
    if(buf)memcpy(buf,scratch,copy+1);
    fprintf(stderr,"[hle] sprintf: -> %d bytes\n",result);
    return result;
}
int nso_host_fflush(FILE *stream) {
    int result=fflush(stream);
    fprintf(stderr,"[hle] fflush: stream=%p -> %d\n",(void *)stream,result);
    return result;
}
size_t nso_host_fwrite(const void *ptr,size_t size,size_t count,FILE *stream) {
    size_t result=fwrite(ptr,size,count,stream);
    fprintf(stderr,"[hle] fwrite: size=%zu count=%zu -> %zu\n",size,count,result);
    return result;
}
int nso_host_fputs(const char *text,FILE *stream) {
    char buffer[NSO_STDIO_TEXT_LIMIT];
    const char *copy=stdio_text_copy(text,buffer,sizeof(buffer));
    if(!copy) {
        fprintf(stderr,"[hle] fputs: unusable guest text %p\n",(const void *)text);
        return -1;
    }
    int result=fputs(copy,stream);
    fprintf(stderr,"[hle] fputs: stream=%p -> %d\n",(void *)stream,result);
    return result;
}
int nso_host_fputc(int c,FILE *stream) {
    int result=fputc(c,stream);
    fprintf(stderr,"[hle] fputc: c=%d stream=%p -> %d\n",c,(void *)stream,result);
    return result;
}
int nso_host_puts(const char *text) {
    char buffer[NSO_STDIO_TEXT_LIMIT];
    const char *copy=stdio_text_copy(text,buffer,sizeof(buffer));
    if(!copy) {
        fprintf(stderr,"[hle] puts: unusable guest text %p\n",(const void *)text);
        return -1;
    }
    int result=puts(copy);
    fprintf(stderr,"[hle] puts: -> %d\n",result);
    return result;
}

void nso_host_throw_system_error(int ev, const char *what_arg) {
    fprintf(stderr, "[hle] std::__throw_system_error: ev=%d what=%s\n", ev, what_arg ? what_arg : "(null)");
    abort();
}

void nso_host_libcpp_verbose_abort(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fprintf(stderr, "[hle] libcpp_verbose_abort: ");
    vfprintf(stderr, format, args);
    fprintf(stderr, "\n");
    va_end(args);
    abort();
}

void nso_host_set_extension_resolver(nso_import_fn resolver) {extension_resolver=resolver;}
#if !defined(__ANDROID__) || !defined(__aarch64__)
#include <setjmp.h>
int nso_host_setjmp(void *env) {
    return setjmp(*(jmp_buf *)env);
}
void nso_host_longjmp(void *env, int val) {
    longjmp(*(jmp_buf *)env, val);
}
int nso_host_sigsetjmp(void *env, int savemask) {
    (void)savemask;
    return setjmp(*(jmp_buf *)env);
}
void nso_host_siglongjmp(void *env, int val) {
    longjmp(*(jmp_buf *)env, val);
}
#endif

uint64_t nso_host_resolve(uint32_t index,const char *name) {
    if(name && !strcmp(name,"vsnprintf")) return (uintptr_t)&nso_host_vsnprintf;
    if(!strcmp(name,"_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE")) return (uintptr_t)&nso_host_initialize_condition_variable;
    if(!strcmp(name,"_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE")) return (uintptr_t)&nso_host_finalize_condition_variable;
    if(!strcmp(name,"_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE")) return (uintptr_t)&nso_host_wait_condition_variable;
    if(!strcmp(name,"_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE")) return (uintptr_t)&nso_host_timed_wait_condition_variable;
    if(!strcmp(name,"_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE")) return (uintptr_t)&nso_host_signal_condition_variable;
    if(!strcmp(name,"_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE")) return (uintptr_t)&nso_host_broadcast_condition_variable;
    if(!name)return 0;
#if defined(__ANDROID__) || (defined(NSO_WITH_CXX_GUARDS) && NSO_WITH_CXX_GUARDS)
    if(!strcmp(name,"__cxa_guard_acquire"))return (uint64_t)(uintptr_t)&__cxa_guard_acquire;
    if(!strcmp(name,"__cxa_guard_release"))return (uint64_t)(uintptr_t)&__cxa_guard_release;
    if(!strcmp(name,"__cxa_guard_abort"))return (uint64_t)(uintptr_t)&__cxa_guard_abort;
#endif
    if(!strcmp(name,"_ZN2nn2fs12SetAllocatorEPFPvmEPFvS1_mE") || !strcmp(name,"nnfsSetAllocator"))
        return (uint64_t)(uintptr_t)&nso_host_fs_set_allocator;
    if(!strcmp(name,"_ZN2nn2fs22QueryMountRomCacheSizeEPm") || !strcmp(name,"nnfsQueryMountRomCacheSize"))
        return (uint64_t)(uintptr_t)&nso_host_fs_query_mount_rom_cache_size;
    if(!strcmp(name,"_ZN2nn2fs8MountRomEPKcPvm") || !strcmp(name,"nnfsMountRom"))
        return (uint64_t)(uintptr_t)&nso_host_fs_mount_rom;
    if(!strcmp(name,"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE"))return (uintptr_t)&nso_host_fs_is_save_data_existing;
    if(!strcmp(name,"_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE"))
        return (uint64_t)(uintptr_t)&nso_host_fs_ensure_save_data;
    if(!strcmp(name,"_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE"))
        return (uint64_t)(uintptr_t)&nso_host_fs_mount_save_data;
    if(!strcmp(name,"_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE"))
        return (uint64_t)(uintptr_t)&nso_host_fs_mount_save_data_read_only;
    if(!strcmp(name,"_ZN2nn2fs14ExtendSaveDataERKNS_7account3UidEll"))
        return (uint64_t)(uintptr_t)&nso_host_fs_extend_save_data;
    if(!strcmp(name,"_ZN2nn2fs14CommitSaveDataEPKc") || !strcmp(name,"_ZN2nn2fs6CommitEPKc"))
        return (uint64_t)(uintptr_t)&nso_host_fs_commit_save_data;
    if(!strcmp(name,"_ZN2nn2fs10CreateFileEPKcl"))
        return (uint64_t)(uintptr_t)&nso_host_fs_create_file;
    if(!strcmp(name,"_ZN2nn2fs15GetSaveDataSizeEPlS1_RKNS_7account3UidE"))
        return (uint64_t)(uintptr_t)&nso_host_fs_get_save_data_size;
    if(!strcmp(name,"_ZN2nn2fs16GetFreeSpaceSizeEPlPKc"))
        return (uint64_t)(uintptr_t)&nso_host_fs_get_free_space_size;
    if(!strcmp(name,"_ZN2nn2fs7UnmountEPKc") || !strcmp(name,"nnfsUnmount"))
        return (uint64_t)(uintptr_t)&nso_host_fs_unmount;
    if(!strcmp(name,"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci") || !strcmp(name,"nnfsOpenFile"))
        return (uint64_t)(uintptr_t)&nso_host_fs_open_file;
    if(!strcmp(name,"_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE") || !strcmp(name,"nnfsGetFileSize"))
        return (uint64_t)(uintptr_t)&nso_host_fs_get_file_size;
    if(!strcmp(name,"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm") || !strcmp(name,"nnfsReadFile"))
        return (uint64_t)(uintptr_t)&nso_host_fs_read_file;
    if(!strcmp(name,"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm"))
        return (uint64_t)(uintptr_t)&nso_host_fs_read_file_no_out;
    if(!strcmp(name,"_ZN2nn2fs9CloseFileENS0_10FileHandleE") || !strcmp(name,"nnfsCloseFile"))
        return (uint64_t)(uintptr_t)&nso_host_fs_close_file;
    if(!strcmp(name,"_ZN2nn2fs9FlushFileENS0_10FileHandleE") || !strcmp(name,"nnfsFlushFile"))
        return (uint64_t)(uintptr_t)&nso_host_fs_flush_file;
    if(!strcmp(name,"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl") || !strcmp(name,"nnfsSetFileSize"))
        return (uint64_t)(uintptr_t)&nso_host_fs_set_file_size;
    if(!strcmp(name,"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE") || !strcmp(name,"nnfsWriteFile"))
        return (uint64_t)(uintptr_t)&nso_host_fs_write_file;
    if(!strcmp(name,"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc") || !strcmp(name,"nnfsGetEntryType"))
        return (uint64_t)(uintptr_t)&nso_host_fs_get_entry_type;
    if(!strcmp(name,"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci") || !strcmp(name,"nnfsOpenDirectory"))
        return (uint64_t)(uintptr_t)&nso_host_fs_open_directory;
    if(!strcmp(name,"_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE") || !strcmp(name,"nnfsGetDirectoryEntryCount"))
        return (uint64_t)(uintptr_t)&nso_host_fs_get_directory_entry_count;
    if(!strcmp(name,"_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl") || !strcmp(name,"nnfsReadDirectory"))
        return (uint64_t)(uintptr_t)&nso_host_fs_read_directory;
    if(!strcmp(name,"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE") || !strcmp(name,"nnfsCloseDirectory"))
        return (uint64_t)(uintptr_t)&nso_host_fs_close_directory;
    if(!strcmp(name,"_ZN2nn2fs15CreateDirectoryEPKc") || !strcmp(name,"nnfsCreateDirectory"))
        return (uint64_t)(uintptr_t)&nso_host_fs_create_directory;
    if(!strcmp(name,"_ZN2nn2fs26DisableGlobalFileDataCacheEv"))
        return (uint64_t)(uintptr_t)&nso_host_fs_disable_global_file_data_cache;
    if(!strcmp(name,"_ZN2nn2fs25EnableGlobalFileDataCacheEPvm"))
        return (uint64_t)(uintptr_t)&nso_host_fs_enable_global_file_data_cache;
    if(!strcmp(name,"_ZN2nn3aoc17CountAddOnContentEv") || !strcmp(name,"nnaocCountAddOnContent"))
        return (uint64_t)(uintptr_t)&nso_host_aoc_count_add_on_content;
    if(!strcmp(name,"_ZN2nn3aoc16ListAddOnContentEPiii") || !strcmp(name,"nnaocListAddOnContent"))
        return (uint64_t)(uintptr_t)&nso_host_aoc_list_add_on_content;
    if(!strcmp(name,"_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE"))
        return (uint64_t)(uintptr_t)&nso_host_aoc_get_add_on_content_list_changed_event;
    if(!strcmp(name,"_ZN2nn2os15WaitSystemEventEPNS0_15SystemEventTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_os_wait_system_event;
    if(!strcmp(name,"_ZN2nn2os18TryWaitSystemEventEPNS0_15SystemEventTypeE"))
        return (uintptr_t)&nso_host_os_try_wait_system_event;
    if(!strcmp(name,"_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_os_signal_system_event;
    if(!strcmp(name,"_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_os_destroy_system_event;
    if(!strcmp(name,"_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi") || !strcmp(name,"nnfsQueryMountAddOnContentCacheSize"))
        return (uint64_t)(uintptr_t)&nso_host_fs_query_mount_add_on_content_cache_size;
    if(!strcmp(name,"_ZN2nn2fs17MountAddOnContentEPKciPvm") || !strcmp(name,"nnfsMountAddOnContent"))
        return (uint64_t)(uintptr_t)&nso_host_fs_mount_add_on_content;
    if(!strcmp(name,"_ZN2nn4nifm10InitializeEv") || !strcmp(name,"nnnifmInitialize"))
        return (uint64_t)(uintptr_t)&nso_host_nifm_initialize;
    if(!strcmp(name,"_ZN2nn3ldn8GetStateEv"))
        return (uint64_t)(uintptr_t)&nso_host_ldn_get_state;
    if(!strcmp(name,"_ZN2nn6socket10InitializeEPvmmi") || !strcmp(name,"nnsocketInitialize"))
        return (uint64_t)(uintptr_t)&nso_host_socket_initialize;
    if(!strcmp(name,"_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE"))
        return (uint64_t)(uintptr_t)&nso_host_socket_event_fd;
    if(!strcmp(name,"_ZN2nn6socket12EventFdWriteEim"))
        return (uint64_t)(uintptr_t)&nso_host_socket_event_fd_write;
    if(!strcmp(name,"_ZN2nn6socket11EventFdReadEiPm"))
        return (uint64_t)(uintptr_t)&nso_host_socket_event_fd_read;
    if(!strcmp(name,"_ZN2nn6socket5CloseEi"))
        return (uint64_t)(uintptr_t)&nso_host_socket_close;
    if(!strcmp(name,"_ZN2nn6socket12GetLastErrorEv") || !strcmp(name,"nnsocketGetLastErrno"))
        return (uint64_t)(uintptr_t)&nso_host_socket_get_last_error;
    if(!strcmp(name,"nnsocketSetLastErrno"))
        return (uint64_t)(uintptr_t)&nso_host_socket_set_last_error;
    if(!strcmp(name,"_ZN2nn6socket4PollEPNS0_6PollFdEmi"))
        return (uint64_t)(uintptr_t)&nso_host_socket_poll;
    if(!strcmp(name,"nnsocketPoll"))
        return (uint64_t)(uintptr_t)&nso_host_socket_poll_c;
    if(!strcmp(name,"_ZN2nn7account10InitializeEv") || !strcmp(name,"nnaccountInitialize"))
        return (uint64_t)(uintptr_t)&nso_host_account_initialize;
    if(!strcmp(name,"_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE"))
        return (uint64_t)(uintptr_t)&nso_host_account_try_open_preselected_user;
    if(!strcmp(name,"_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE"))
        return (uint64_t)(uintptr_t)&nso_host_account_get_user_id;
    if(!strcmp(name,"_ZN2nn7account9CloseUserERKNS0_10UserHandleE"))
        return (uint64_t)(uintptr_t)&nso_host_account_close_user;
    if(!strcmp(name,"_ZN2nn7account13PushOpenUsersEv"))
        return (uint64_t)(uintptr_t)&nso_host_account_push_open_users;
    if(!strcmp(name,"_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi"))
        return (uint64_t)(uintptr_t)&nso_host_account_pop_open_users;
    if(!strcmp(name,"_ZN2nn2oe10InitializeEv") || !strcmp(name,"nnoeInitialize"))
        return (uint64_t)(uintptr_t)&nso_host_oe_initialize;
    if(!strcmp(name,"_ZN2nn2oe18GetDesiredLanguageEv") || !strcmp(name,"nnoeGetDesiredLanguage"))
        return (uint64_t)(uintptr_t)&nso_host_oe_get_desired_language;
    if(!strcmp(name,"_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_cpu_boost_mode;
    if(!strcmp(name,"_ZN2nn3hid18InitializeKeyboardEv"))
        return (uint64_t)(uintptr_t)&nso_host_hid_initialize_keyboard;
    if(!strcmp(name,"_ZN2nn3hid15InitializeMouseEv"))
        return (uint64_t)(uintptr_t)&nso_host_hid_initialize_mouse;
    /* nn::vi display bridge: the five imports of the guest's display object
     * constructor. The mangled names carry no return type, so the void
     * return comes from the call sites (0x51eac4 to 0x51eaf0), where every
     * call is followed by an x0 overwrite or an x1 load. */
    if(!strcmp(name,"_ZN2nn2vi10InitializeEv"))
        return (uint64_t)(uintptr_t)&nso_host_vi_initialize;
    if(!strcmp(name,"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_open_default_display;
    if(!strcmp(name,"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_get_display_vsync_event;
    if(!strcmp(name,"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_create_layer;
    if(!strcmp(name,"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_get_native_window;
    if(!strcmp(name,"_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_get_latest_frame_number;
    if(!strcmp(name,"_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE"))
        return (uint64_t)(uintptr_t)&nso_host_vi_list_frame_history;
    if(!strcmp(name,"_ZN2nn2oe20GetCurrentFocusStateEv"))
        return (uint64_t)(uintptr_t)&nso_host_oe_get_current_focus_state;
    if(!strcmp(name,"_ZN2nn2oe31EnterExitRequestHandlingSectionEv"))return (uintptr_t)&nso_host_oe_enter_exit_section;
    if(!strcmp(name,"_ZN2nn2oe31LeaveExitRequestHandlingSectionEv"))return (uintptr_t)&nso_host_oe_leave_exit_section;
    if(!strcmp(name,"_ZN2nn2oe25TryPopNotificationMessageEPj"))
        return (uint64_t)(uintptr_t)&nso_host_oe_try_pop_notification_message;
    if(!strcmp(name,"_ZN2nn2oe44SetPerformanceModeChangedNotificationEnabledEb"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_performance_mode_changed_notification_enabled;
    if(!strcmp(name,"_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_operation_mode_changed_notification_enabled;
    if(!strcmp(name,"_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_focus_handling_mode;
    if(!strcmp(name,"_ZN2nn2oe28SetResumeNotificationEnabledEb"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_resume_notification_enabled;
    if(!strcmp(name,"_ZN2nn2oe16GetOperationModeEv"))
        return (uint64_t)(uintptr_t)&nso_host_oe_get_operation_mode;
    if(!strcmp(name,"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_"))
        return (uint64_t)(uintptr_t)&nso_host_nv_set_graphics_allocator;
    if(!strcmp(name,"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_"))
        return (uint64_t)(uintptr_t)&nso_host_nv_set_graphics_devtools_allocator;
    if(!strcmp(name,"_ZN2nv18InitializeGraphicsEPvm"))
        return (uint64_t)(uintptr_t)&nso_host_nv_initialize_graphics;
    if(!strcmp(name,"nvnBootstrapLoader"))
        return (uint64_t)(uintptr_t)&nso_host_nvn_bootstrap_loader;
    if(!strcmp(name,"_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi"))
        return (uint64_t)(uintptr_t)&nso_host_oe_set_performance_configuration;
    if(!strcmp(name,"_ZN2nn2oe18GetPerformanceModeEv"))
        return (uint64_t)(uintptr_t)&nso_host_oe_get_performance_mode;
    if(!strcmp(name,"_ZN2nn4util11ReferSymbolEPKv") || !strcmp(name,"nnutilReferSymbol"))
        return (uint64_t)(uintptr_t)&refer_symbol;
    if(!strcmp(name,"_ZN2nn4util12GenerateUuidEv"))
        return (uint64_t)(uintptr_t)&nso_host_generate_uuid;
    if(!strcmp(name,"_ZN2nn4time10InitializeEv"))
        return (uint64_t)(uintptr_t)&nso_host_time_initialize;
    if(!strcmp(name,"_ZN2nn4time13IsInitializedEv"))
        return (uint64_t)(uintptr_t)&nso_host_time_is_initialized;
    if(!strcmp(name,"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE"))
        return (uint64_t)(uintptr_t)&nso_host_time_get_current_time;
    if(!strcmp(name,"_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE"))
        return (uint64_t)(uintptr_t)&nso_host_time_get_device_location_name;
    if(!strcmp(name,"_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE"))
        return (uint64_t)(uintptr_t)&nso_host_time_load_timezone_rule;
    if(!strcmp(name,"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE"))
        return (uint64_t)(uintptr_t)&nso_host_time_to_calendar_time;
    if(!strcmp(name,"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE"))
        return (uint64_t)(uintptr_t)&nso_host_time_to_calendar_time_in_utc;
    if(!strcmp(name,"_ZN2nn4time12GetDayOfWeekEiii"))
        return (uint64_t)(uintptr_t)&nso_host_time_get_day_of_week;
    if(!strcmp(name,"_ZN2nn2os22GetSystemTickFrequencyEv") || !strcmp(name,"nnosGetSystemTickFrequency"))
        return (uint64_t)(uintptr_t)&nso_host_os_get_system_tick_frequency;
    if(!strcmp(name,"_ZN2nn2os17ConvertToTimeSpanENS0_4TickE"))
        return (uintptr_t)&nso_host_os_convert_to_timespan;
    if(!strcmp(name,"_ZN2nn2os13GetSystemTickEv") || !strcmp(name,"nnosGetSystemTick"))
        return (uint64_t)(uintptr_t)&nso_host_os_get_system_tick;
    if(!strcmp(name,"_ZN2nn2os21AllocateAddressRegionEPmm"))
        return (uint64_t)(uintptr_t)&nso_host_allocate_address_region;
    if(!strcmp(name,"_ZN2nn2os17FreeAddressRegionEm"))
        return (uint64_t)(uintptr_t)&nso_host_free_address_region;
    if(!strcmp(name,"_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi") || !strcmp(name,"nnosInitializeMutex"))
        return (uint64_t)(uintptr_t)&nso_host_initialize_mutex;
    if(!strcmp(name,"_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE") || !strcmp(name,"nnosFinalizeMutex"))
        return (uint64_t)(uintptr_t)&nso_host_finalize_mutex;
    if(!strcmp(name,"_ZN2nn2os9LockMutexEPNS0_9MutexTypeE") || !strcmp(name,"nnosLockMutex"))
        return (uint64_t)(uintptr_t)&nso_host_lock_mutex;
    if(!strcmp(name,"_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE") || !strcmp(name,"nnosTryLockMutex"))
        return (uint64_t)(uintptr_t)&nso_host_try_lock_mutex;
    if(!strcmp(name,"_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE") || !strcmp(name,"nnosUnlockMutex"))
        return (uint64_t)(uintptr_t)&nso_host_unlock_mutex;
    if(!strcmp(name,"_ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_is_mutex_locked_by_current_thread;
    if(!strcmp(name,"_ZN2nn2os26InitializeReaderWriterLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosInitializeReaderWriterLock"))
        return (uint64_t)(uintptr_t)&nso_host_initialize_rwlock;
    if(!strcmp(name,"_ZN2nn2os24FinalizeReaderWriterLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosFinalizeReaderWriterLock"))
        return (uint64_t)(uintptr_t)&nso_host_finalize_rwlock;
    if(!strcmp(name,"_ZN2nn2os15AcquireReadLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosAcquireReadLock"))
        return (uint64_t)(uintptr_t)&nso_host_acquire_read_lock;
    if(!strcmp(name,"_ZN2nn2os18TryAcquireReadLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosTryAcquireReadLock"))
        return (uint64_t)(uintptr_t)&nso_host_try_acquire_read_lock;
    if(!strcmp(name,"_ZN2nn2os15ReleaseReadLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosReleaseReadLock"))
        return (uint64_t)(uintptr_t)&nso_host_release_read_lock;
    if(!strcmp(name,"_ZN2nn2os16AcquireWriteLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosAcquireWriteLock"))
        return (uint64_t)(uintptr_t)&nso_host_acquire_write_lock;
    if(!strcmp(name,"_ZN2nn2os19TryAcquireWriteLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosTryAcquireWriteLock"))
        return (uint64_t)(uintptr_t)&nso_host_try_acquire_write_lock;
    if(!strcmp(name,"_ZN2nn2os16ReleaseWriteLockEPNS0_20ReaderWriterLockTypeE") || !strcmp(name,"nnosReleaseWriteLock"))
        return (uint64_t)(uintptr_t)&nso_host_release_write_lock;
    if(!strcmp(name,"_ZN2nn2os30IsWriteLockHeldByCurrentThreadEPKNS0_20ReaderWriterLockTypeE") ||
       !strcmp(name,"_ZN2nn2os35IsWriteLockHeldByCurrentThreadEPKNS0_20ReaderWriterLockTypeE") ||
       !strcmp(name,"_ZN2nn2os29IsReaderWriterLockOwnerThreadEPKNS0_20ReaderWriterLockTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_is_write_lock_held_by_current_thread;
    if(!strcmp(name,"_ZN2nn2os14IsReadLockHeldEPKNS0_20ReaderWriterLockTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_is_read_lock_held;
    if(!strcmp(name,"_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE") || !strcmp(name,"nnosInitializeEvent"))
        return (uint64_t)(uintptr_t)&nso_host_os_initialize_event;
    if(!strcmp(name,"_ZN2nn2os13FinalizeEventEPNS0_9EventTypeE") || !strcmp(name,"nnosFinalizeEvent"))
        return (uint64_t)(uintptr_t)&nso_host_os_finalize_event;
    if(!strcmp(name,"_ZN2nn2os11SignalEventEPNS0_9EventTypeE") || !strcmp(name,"nnosSignalEvent"))
        return (uint64_t)(uintptr_t)&nso_host_os_signal_event;
    if(!strcmp(name,"_ZN2nn2os10ClearEventEPNS0_9EventTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_os_clear_event;
    if(!strcmp(name,"_ZN2nn2os9WaitEventEPNS0_9EventTypeE") || !strcmp(name,"nnosWaitEvent"))
        return (uint64_t)(uintptr_t)&nso_host_os_wait_event;
    if(!strcmp(name,"_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_os_try_wait_event;
    if(!strcmp(name,"_ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE"))
        return (uint64_t)(uintptr_t)&nso_host_os_timed_wait_event;
    if(!strcmp(name,"_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi") || !strcmp(name,"nnosCreateThread"))
        return (uint64_t)(uintptr_t)&nso_host_create_thread;
    if(!strcmp(name,"_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mii"))
        return (uint64_t)(uintptr_t)&nso_host_create_thread_7;
    if(!strcmp(name,"_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE") || !strcmp(name,"nnosStartThread"))
        return (uint64_t)(uintptr_t)&nso_host_start_thread;
    if(!strcmp(name,"_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE") || !strcmp(name,"nnosWaitThread"))
        return (uint64_t)(uintptr_t)&nso_host_wait_thread;
    if(!strcmp(name,"_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE") || !strcmp(name,"nnosDestroyThread"))
        return (uint64_t)(uintptr_t)&nso_host_destroy_thread;
    if(!strcmp(name,"_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc"))
        return (uint64_t)(uintptr_t)&nso_host_set_thread_name;
    if(!strcmp(name,"_ZN2nn2os20SetThreadNamePointerEPNS0_10ThreadTypeEPKc") || !strcmp(name,"nnosSetThreadNamePointer"))
        return (uint64_t)(uintptr_t)&nso_host_set_thread_name_pointer;
    if(!strcmp(name,"_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_name_pointer;
    if(!strcmp(name,"_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE") || !strcmp(name,"nnosGetThreadPriority"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_priority;
    if(!strcmp(name,"_ZN2nn2os24GetThreadCurrentPriorityEPKNS0_10ThreadTypeE"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_current_priority;
    if(!strcmp(name,"_ZN2nn2os20ChangeThreadPriorityEPNS0_10ThreadTypeEi"))
        return (uint64_t)(uintptr_t)&nso_host_change_thread_priority;
    if(!strcmp(name,"_ZN2nn2os11GetThreadIdEPKNS0_10ThreadTypeE") || !strcmp(name,"nnosGetThreadId"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_id;
    if(!strcmp(name,"_ZN2nn2os16GetCurrentThreadEv") || !strcmp(name,"nnosGetCurrentThread"))
        return (uint64_t)(uintptr_t)&nso_host_get_current_thread;
    if(!strcmp(name,"_ZN2nn2os11SleepThreadENS_8TimeSpanE") || !strcmp(name,"nnosSleepThread"))
        return (uint64_t)(uintptr_t)&nso_host_sleep_thread;
    if(!strcmp(name,"_ZN2nn2os11YieldThreadEv"))
        return (uint64_t)(uintptr_t)&nso_host_yield_thread;
    if(!strcmp(name,"_ZN2nn2os17SetThreadCoreMaskEPNS0_10ThreadTypeEim") || !strcmp(name,"nnosSetThreadCoreMask"))
        return (uint64_t)(uintptr_t)&nso_host_set_thread_core_mask;
    if(!strcmp(name,"_ZN2nn2os17GetThreadCoreMaskEPiPmPKNS0_10ThreadTypeE") || !strcmp(name,"nnosGetThreadCoreMask"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_core_mask;
    if(!strcmp(name,"_ZN2nn2os26GetThreadAvailableCoreMaskEv"))
        return (uint64_t)(uintptr_t)&nso_host_get_thread_available_core_mask;
    if(!strcmp(name,"_ZN5movie17GetThreadPriorityEv"))
        return (uint64_t)(uintptr_t)&nso_host_movie_get_thread_priority;
    if(!strcmp(name,"_ZN5movie17SetThreadPriorityEi"))
        return (uint64_t)(uintptr_t)&nso_host_movie_set_thread_priority;
    if(!strcmp(name,"_ZN5movie12SetAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_"))
        return (uint64_t)(uintptr_t)&nso_host_movie_set_allocator;
    if(!strcmp(name,"atexit"))return (uint64_t)(uintptr_t)&nso_host_atexit;
    if(!strcmp(name,"__cxa_atexit"))return (uint64_t)(uintptr_t)&nso_host_cxa_atexit;
    if(!strcmp(name,"__cxa_thread_atexit"))return (uint64_t)(uintptr_t)&nso_host_cxa_thread_atexit;
    if(!strcmp(name,"__cxa_thread_atexit_impl"))return (uint64_t)(uintptr_t)&nso_host_cxa_thread_atexit_impl;
    if(!strcmp(name,"__cxa_finalize"))return (uint64_t)(uintptr_t)&nso_host_cxa_finalize;
    if(!strcmp(name,"_ZTHN13LowLevelTasks5FTask10ActiveTaskE") ||
       !strcmp(name,"_ZTHN13LowLevelTasks7Private20FOversubscriptionTls26bIsOversubscriptionAllowedE") ||
       !strcmp(name,"_ZTHN30FOverridableSerializationLogic20OverriddenPropertiesE") ||
       !strcmp(name,"_ZTHN30FOverridableSerializationLogic28bUseOverridableSerializationE") ||
       !strcmp(name,"_ZTHN17FPropertyTagScope18CurrentPropertyTagE"))
        return (uint64_t)(uintptr_t)&nso_host_tls_init_noop;
    if(!strcmp(name,"exit"))return (uint64_t)(uintptr_t)&nso_host_exit;
    if(!strcmp(name,"_Exit") || !strcmp(name,"_exit"))return (uint64_t)(uintptr_t)&nso_host_immediate_exit;
    if(!strcmp(name,"posix_memalign"))return (uint64_t)(uintptr_t)&nso_host_posix_memalign;
    if(!strcmp(name,"memalign"))return (uint64_t)(uintptr_t)&nso_host_memalign;
    if(!strcmp(name,"aligned_alloc"))return (uint64_t)(uintptr_t)&nso_host_aligned_alloc;
    if(!strcmp(name,"valloc"))return (uint64_t)(uintptr_t)&nso_host_valloc;
    if(!strcmp(name,"free"))return (uint64_t)(uintptr_t)&nso_host_free;
    if(!strcmp(name,"_ZN2nn4diag6detail9AbortImplEv") || !strcmp(name,"nndetailDiagAbortImpl"))
        return (uint64_t)(uintptr_t)&nso_host_diag_abort_impl;
    if(!strcmp(name,"_ZN2nn4diag12GetBacktraceEPmi"))
        return (uint64_t)(uintptr_t)&nso_host_diag_get_backtrace;
    if(!strcmp(name,"_ZNSt3__15mutex4lockEv"))
        return (uint64_t)(uintptr_t)&nso_host_std_mutex_lock;
    if(!strcmp(name,"_ZNSt3__15mutex6unlockEv"))
        return (uint64_t)(uintptr_t)&nso_host_std_mutex_unlock;
    if(!strcmp(name,"_ZNSt3__118condition_variable10notify_oneEv"))
        return (uint64_t)(uintptr_t)&nso_host_std_cv_notify_one;
    if(!strcmp(name,"_ZNSt3__118condition_variable10notify_allEv"))
        return (uint64_t)(uintptr_t)&nso_host_std_cv_notify_all;
    if(!strcmp(name,"_ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE"))
        return (uint64_t)(uintptr_t)&nso_host_std_cv_wait;
    if(!strcmp(name,"_ZNSt3__16chrono12steady_clock3nowEv"))
        return (uint64_t)(uintptr_t)&nso_host_steady_clock_now;
    if(!strcmp(name,"pthread_cond_clockwait"))
        return (uint64_t)(uintptr_t)&nso_host_pthread_cond_clockwait;
    if(!strcmp(name,"_ZNSt3__120__throw_system_errorEiPKc"))
        return (uint64_t)(uintptr_t)&nso_host_throw_system_error;
    if(!strcmp(name,"_ZNSt3__122__libcpp_verbose_abortEPKcz"))
        return (uint64_t)(uintptr_t)&nso_host_libcpp_verbose_abort;
    if(!strcmp(name,"setlocale"))
        return (uint64_t)(uintptr_t)&nso_host_setlocale;
    if(!strcmp(name,"getenv"))
        return (uint64_t)(uintptr_t)&nso_host_getenv;
    if(!strcmp(name,"nl_langinfo"))
        return (uint64_t)(uintptr_t)&nso_host_nl_langinfo;
    if(!strcmp(name,"gettimeofday"))
        return (uint64_t)(uintptr_t)&nso_host_gettimeofday;
    if(!strcmp(name,"getpid"))
        return (uint64_t)(uintptr_t)&nso_host_getpid;
    if(!strcmp(name,"_ZN2nn2os23GetCurrentProcessHandleEv") || !strcmp(name,"nnosGetCurrentProcessHandle"))
        return (uint64_t)(uintptr_t)&nso_host_get_current_process_handle;
    if(!strcmp(name,"nnResultIsFailure"))
        return (uint64_t)(uintptr_t)&nso_host_nn_result_is_failure;
    if(!strcmp(name,"nnResultIsSuccess"))
        return (uint64_t)(uintptr_t)&nso_host_nn_result_is_success;
    if(!strcmp(name,"nnResultGetModule"))
        return (uint64_t)(uintptr_t)&nso_host_nn_result_get_module;
    if(!strcmp(name,"nnResultGetDescription"))
        return (uint64_t)(uintptr_t)&nso_host_nn_result_get_description;
    if(!strcmp(name,"nnResultSuccess"))
        return (uint64_t)(uintptr_t)&nso_host_nn_result_success;
    if(!strcmp(name,"nnsslInitialize"))
        return (uint64_t)(uintptr_t)&nso_host_ssl_initialize;
    if(!strcmp(name,"nnsslFinalize"))
        return (uint64_t)(uintptr_t)&nso_host_ssl_finalize;
    /* Data imports: the resolved value is the address of the host object the
     * guest dereferences, never a callable entry. */
    if(!strcmp(name,"stdout") || !strcmp(name,"stdin") || !strcmp(name,"stderr"))
        return nso_host_stdio_object(name);
    /* Print family: the variadic gateway rebuilds an AAPCS64 va_list from the
     * guest registers and passes it as an explicit argument. */
    if(!strcmp(name,"printf"))
        return (uint64_t)(uintptr_t)&nso_host_vprintf;
    if(!strcmp(name,"fprintf"))
        return (uint64_t)(uintptr_t)&nso_host_vfprintf;
    if(!strcmp(name,"sprintf"))
        return (uint64_t)(uintptr_t)&nso_host_vsprintf;
    if(!strcmp(name,"fflush"))
        return (uint64_t)(uintptr_t)&nso_host_fflush;
    if(!strcmp(name,"fwrite"))
        return (uint64_t)(uintptr_t)&nso_host_fwrite;
    if(!strcmp(name,"fputs"))
        return (uint64_t)(uintptr_t)&nso_host_fputs;
    if(!strcmp(name,"fputc"))
        return (uint64_t)(uintptr_t)&nso_host_fputc;
    if(!strcmp(name,"puts"))
        return (uint64_t)(uintptr_t)&nso_host_puts;


    if(!strcmp(name,"__cxa_pure_virtual"))
        return (uint64_t)(uintptr_t)&nso_host_cxa_pure_virtual;
    if(!strcmp(name,"setjmp") || !strcmp(name,"_setjmp"))
        return (uint64_t)(uintptr_t)&nso_host_setjmp;
    if(!strcmp(name,"longjmp") || !strcmp(name,"_longjmp"))
        return (uint64_t)(uintptr_t)&nso_host_longjmp;
    if(!strcmp(name,"sigsetjmp") || !strcmp(name,"__sigsetjmp"))
        return (uint64_t)(uintptr_t)&nso_host_sigsetjmp;
    if(!strcmp(name,"siglongjmp"))
        return (uint64_t)(uintptr_t)&nso_host_siglongjmp;
    return extension_resolver?extension_resolver(index,name):0;
}
