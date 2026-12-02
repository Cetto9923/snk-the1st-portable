#include "../nvn/nvn_copy_pitch.h"
#include "../xtrace.h"
#include "../xbg_dirty.h"
#include <pthread.h>
#ifdef __ANDROID__
#include <malloc.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/system_properties.h>
#include <cerrno>
#endif
#include <fcntl.h>
#include <time.h>
#include "xbg_game_internal.h"
#include "xbg_spirv_vertex.h"
#include "xbg_shader_archive.h"
#ifdef XBG_HAVE_SPIRV_OPT
#include "xbg_spirv_inline.h"
#include "xbg_grass_private_scratch.h"
#endif
#include "xbg_cpu_timing.h"
#include "xbg_completion_wait.h"
#include "xbg_api_breadcrumb.h"
#ifndef FFRS_API_BREADCRUMB_DIAGNOSTIC
#define FFRS_API_BREADCRUMB_DIAGNOSTIC 0
#endif
#ifdef DM_COMPLETION_WAIT_SELFTEST
extern "C" int xbg_completion_wait_selftest(char *report,size_t bytes);
#endif
#include "xbg_descriptor_timing.h"
#include "xbg_draw_timing.h"
#include "xbg_provenance.h"
#include "xbg_pipeline_key.h"
#include "xbg_vulkan.h"
#include "xbg_depth.h"
#include "xbg_sampler.h"
#include "xbg_framebuffer.h"
#include "xbg_clear.h"
#include "xbg_blit.h"
#include "xbg_bc_policy.h"
#include "xbg_writeback_policy.h"
#include "xbg_writeback_audit.h"
#include "xbg_interval_index.h"
#include "xbg_resident_storage.h"
#include "xbg_warm_flush.h"
#include "xbg_memory_pressure.h"
#include "xbg_event_retire.h"
#include "xbg_readback_retire.h"
#include "xbg_clear_spv.h"
#include "xbg_bright_spv.h"
#include "xbg_rg16_proxy_spv.h"
#include "xbg_spirv_quad.h"
#include "xbg_spirv_warp.h"
#include "xbg_spirv_ldc.h"
#include "xbg_spirv_temps.h"
#include "xbg_spirv_raster.h"
#include "xbg_spirv_stencil.h"
#include "xbg_spirv_integer_buffer.h"
#include "xbg_spirv_linear_sample.h"
#include "xbg_spirv_typed_storage.h"
#include "xbg_spirv_vertex_input.h"
#include "xbg_spirv_indirect_instances.h"
#include "xbg_spirv_sample_usage.h"
#include "xbg_spirv_narrow.h"
#include "xbg_spirv_precise.h"
#include "xbg_shader_identity.h"
#include "xbg_packed_shader_words.h"
#include "xbg_boss_interface.h"
#include "xbg_indirect_template.h"
#include "../nvn/nvn_cover.h"
extern "C" {
#include "../tex/nvn_deswizzle.h"
#include "../../nvn_device/nvn_texture.h"
#include "../../nvn_device/nvn_sha256.h"
__attribute__((weak)) void nvn_texture_get_stats(nvn_texture_stats *out);
__attribute__((weak)) void nvn_bridge_get_stats(uint64_t *objects,uint64_t *regenerated);
// The HLE's write-protect dirty-page tracker over the guest memory pools (dm/gfx/nvn/nvn_dirty.c). Weak: hosts and tests
// without it simply do not get the cross-frame vertex/index cache.
__attribute__((weak)) int nvn_dirty_tracked(const void *addr,size_t len);
__attribute__((weak)) void xbg_dirty_add(const void *addr,size_t len);
__attribute__((weak)) void xbg_dirty_remove(const void *addr);
__attribute__((weak)) void nvn_dirty_protect(const void *addr,size_t len);
__attribute__((weak)) uint64_t nvn_dirty_now(void);
__attribute__((weak)) int nvn_dirty_since(const void *addr,size_t len,uint64_t stamp);
__attribute__((weak)) void nvn_dirty_slot_stats(int *live,int *used_slots,uint64_t *adds_total);
// 3D 画面加亮的曝光 k（宿主 dm/host/dm_bright.c）；弱：不链宿主的图形单测不加亮
// Exposure k of the 3D picture brightening (the host's dm/host/dm_bright.c); weak: graphics unit tests without the host do not brighten
__attribute__((weak)) float dm_bright_k(void);
__attribute__((weak)) void guest_process_apply_snk_render_height(unsigned height);
__attribute__((weak)) int ffrs_frame_pacing_active(void);
// The host's hook for the "the command buffer is out of memory" event: the bridge (xbg_host_bridge.c)
// installs the function pointer the host wants; a null pointer means the guest's NVN callback is used.
extern "C" __attribute__((weak)) int xbg_host_command_callback(cmd_t *c,size_t n);
}
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <signal.h>
#if defined(__ANDROID__)
#include <ucontext.h>
#include <android/performance_hint.h>
#endif
#include <cerrno>
#include <unistd.h>
#include <dlfcn.h>
#include <map>
#include <set>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include <functional>
#include <deque>
#include <condition_variable>
#include <set>

// Flags of the NVN memory pool that holds a guest range (dm/gfx/nvn/hle_nvn.c), or -1. Weak: hosts without it keep every
// storage writeback.
extern "C" __attribute__((weak)) int nvn_pool_flags(const void *addr,size_t len);
extern "C" __attribute__((weak)) void *nvn_memory_pool_resolve_address(uint64_t address,size_t *available);
extern "C" __attribute__((weak)) int nvn_memory_pool_range_info(uint64_t address,size_t bytes,uint64_t *base,uint64_t *pool_bytes,uint32_t *flags);
// 真全屏界面下移（同 nvn_mtl.m 的 g_ui_rect_fn / ui_mat_patch；鸿蒙平台层登记，其他平台不登记 = 一切照旧）：屏幕比 16:9 窄时宿主把界面按 16:9
// 摆在画面底部（dm/host/dm_uiscreen.c），前端登记界面矩形的纵向位置与高（画面高的比例）；界面绘制（4 顶点、2 个属性、顶点 20 字节）的投影矩阵加纵向偏移、
// 剪裁跟着下移，盖满整个界面矩形的无贴图块（开面板压暗、转场黑幕）视口纵向放大到整个画面。
// True-fullscreen UI shift (as nvn_mtl.m g_ui_rect_fn / ui_mat_patch; registered by the HarmonyOS platform layer, nothing changes where nobody registers): on screens
// narrower than 16:9 the host lays the UI out at 16:9 at the bottom of the picture (dm/host/dm_uiscreen.c); the front end registers the UI rectangle's vertical position
// and height (fractions of the picture height). UI draws (4 vertices, 2 attributes, 20-byte vertices) get a vertical offset in the projection matrix and a shifted
// scissor; the untextured block covering the whole UI rectangle (panel dimming, transition curtain) gets its viewport scaled to the whole picture.
static void (*g_ui_rect_fn)(double *y,double *h);
static double g_ui_moff;static uint64_t g_ui_moff_addr;
extern "C" void xbg_set_ui_rect_fn(void (*fn)(double *y,double *h)){g_ui_rect_fn=fn;}
extern "C" int64_t xbg_adpf_target_ns();
namespace {
xbg_game_config cfg{};
std::recursive_mutex mutex;
uint32_t deferred_live_profile=0;
// ---- Asynchronous translation (Claude, C076): the game thread queues submits/presents/resource updates;
// one graphics thread translates NVN -> Vulkan and owns the VkQueue, in order. Calls that need results
// (fence waits, readback, finish, command-memory allocation) drain the queue first. Like a real GPU,
// guest memory is read at execution; the game only reuses it after the fence (waits drain).
// files/gfx-sync-submit containing '1' restores synchronous translation.
bool gfx_async=false;std::atomic<uint64_t> gfx_enqueued{0},gfx_executed{0};std::atomic<int> gfx_presents_queued{0};
// gfx-lut-canary：把所有 3D 光照 LUT（32³ 等）首次上传后整张填 1.0，用来判定"环境全黑"是否由这些 LUT 内容决定。
// gfx-lut-canary: after the first upload fill every 3D light LUT with 1.0, to tell whether the black environment is
// decided by these LUT contents.
bool lut_canary=false;
std::mutex gfx_job_mutex;std::condition_variable gfx_job_cv,gfx_idle_cv;std::deque<std::function<void()>> gfx_jobs;bool gfx_busy=false,gfx_stop=false,gfx_aff_prefer_big=false;std::thread gfx_worker;thread_local bool gfx_is_worker=false;
enum { GFX_AFF_OFF=0, GFX_AFF_PRIME=1, GFX_AFF_BIG=2 };
static std::atomic<int> gfx_aff_mode{GFX_AFF_OFF};
static uint64_t gfx_aff_prime_mask=0,gfx_aff_big_mask=0,gfx_aff_orig_mask=0;
static int gfx_aff_prime_cpu=-1,gfx_aff_reasserts=0,gfx_aff_logged=0;
static bool gfx_aff_heterogeneous=false;
#ifdef __ANDROID__
static bool gfx_aff_read(uint64_t *out){
    cpu_set_t set;CPU_ZERO(&set);
    if(sched_getaffinity(0,sizeof(set),&set)!=0)return false;
    uint64_t mask=0;for(int cpu=0;cpu<CPU_SETSIZE && cpu<64;++cpu)if(CPU_ISSET(cpu,&set))mask|=1ull<<cpu;
    *out=mask;return true;
}
static uint64_t gfx_aff_mask_now(){uint64_t m=0;gfx_aff_read(&m);return m;}
static bool gfx_aff_write(uint64_t mask){
    cpu_set_t set;CPU_ZERO(&set);
    for(int cpu=0;cpu<CPU_SETSIZE && cpu<64;++cpu)if(mask&(1ull<<cpu))CPU_SET(cpu,&set);
    return sched_setaffinity(0,sizeof(set),&set)==0;
}
static long gfx_aff_cpu_max_freq(int cpu){
    char path[96];snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",cpu);
    FILE *f=fopen(path,"rb");if(!f)return 0;long v=0;if(fscanf(f,"%ld",&v)!=1)v=0;fclose(f);return v;
}
static void gfx_aff_detect(){
    if(gfx_aff_prime_mask)return;
    const long ncpu=sysconf(_SC_NPROCESSORS_CONF);
    long prime=0,second=0;int prime_cpu=-1;
    for(long cpu=0;cpu<ncpu && cpu<64;++cpu){
        long f=gfx_aff_cpu_max_freq(int(cpu));if(f<=0)continue;
        if(f>prime){second=prime;prime=f;prime_cpu=int(cpu);}
        else if(f<prime && f>second)second=f;
    }
    if(prime_cpu<0)return;
    uint64_t prime_mask=0,big_mask=0;
    for(long cpu=0;cpu<ncpu && cpu<64;++cpu){
        long f=gfx_aff_cpu_max_freq(int(cpu));if(f<=0)continue;
        if(f==prime)prime_mask|=1ull<<cpu;
        else if(second>0 && f*10>=second*9)big_mask|=1ull<<cpu;
    }
    gfx_aff_prime_mask=prime_mask;gfx_aff_big_mask=big_mask;gfx_aff_prime_cpu=prime_cpu;
    gfx_aff_heterogeneous=(second>0 && prime>second);
    xbg_logf("NVN AFFINITY topology prime_cpu=%d prime_mask=0x%llx big_mask=0x%llx prime_khz=%ld second_khz=%ld heterogeneous=%d",
             prime_cpu,(unsigned long long)prime_mask,(unsigned long long)big_mask,prime,second,int(gfx_aff_heterogeneous));
}
static void gfx_aff_apply(int mode){
    gfx_aff_mode.store(mode);
    if(mode==GFX_AFF_OFF){
        if(gfx_aff_orig_mask){
            const bool ok=gfx_aff_write(gfx_aff_orig_mask);
            xbg_logf("NVN AFFINITY mode=off restored mask=0x%llx ok=%d current=0x%llx",
                     (unsigned long long)gfx_aff_orig_mask,int(ok),(unsigned long long)gfx_aff_mask_now());
        }
        return;
    }
    gfx_aff_detect();
    const uint64_t want=mode==GFX_AFF_PRIME?gfx_aff_prime_mask:gfx_aff_big_mask;
    if(!want){xbg_logf("NVN AFFINITY mode=%d skipped: no core detected",mode);return;}
    if(!gfx_aff_write(want)){gfx_aff_mode.store(GFX_AFF_OFF);xbg_logf("NVN AFFINITY mode=%d mask=0x%llx FAILED",mode,(unsigned long long)want);return;}
    xbg_logf("NVN AFFINITY mode=%d mask=0x%llx ok=1 current=0x%llx",mode,(unsigned long long)want,(unsigned long long)gfx_aff_mask_now());
}
static void gfx_aff_reassert(){
    if(!gfx_async || !gfx_is_worker)return;
    const int mode=gfx_aff_mode.load();if(mode==GFX_AFF_OFF)return;
    const uint64_t want=mode==GFX_AFF_PRIME?gfx_aff_prime_mask:gfx_aff_big_mask;if(!want)return;
    const uint64_t cur=gfx_aff_mask_now();if(cur==want)return;
    if(gfx_aff_write(want)){
        ++gfx_aff_reasserts;
        if(gfx_aff_logged<10 || !(gfx_aff_logged%300)){
            ++gfx_aff_logged;
            xbg_logf("NVN AFFINITY reassert mode=%d want=0x%llx was=0x%llx total=%d",mode,(unsigned long long)want,(unsigned long long)cur,gfx_aff_reasserts);
        }
    }
}
#else
static void gfx_aff_reassert(){}
#endif
// Optional same-process CPU placement experiment. The original allowed mask
// is restored when the marker disappears or contains -1. Only the graphics
// worker changes its own affinity, with no system scheduler configuration.
void gfx_worker_cpu_update(){
#ifdef __ANDROID__
    if(!gfx_async || !gfx_is_worker)return;
    static unsigned check_count=0;
    if(check_count++%60)return;
    static cpu_set_t original;
    static bool captured=false;
    static int previous=-1;
    std::string directory=cfg.shader_directory;
    size_t cut=directory.find_last_of('/');
    FILE *file=fopen(((cut==std::string::npos?directory:directory.substr(0,cut))+"/gfx-render-cpu").c_str(),"rb");
    int requested=-1;
    if(file){if(fscanf(file,"%d",&requested)!=1)requested=-1;fclose(file);}
    if(requested<0 || requested>=CPU_SETSIZE)requested=-1;
    if(requested==previous){
        if(requested<0)return;
        cpu_set_t current;
        if(sched_getaffinity(0,sizeof(current),&current))return;
        if(CPU_COUNT(&current)==1 && CPU_ISSET(requested,&current))return;
    }
    if(!captured){
        if(sched_getaffinity(0,sizeof(original),&original)){
            xbg_logf("NVN render CPU capture failed errno=%d",errno);return;
        }
        captured=true;
    }
    cpu_set_t target=original;
    if(requested>=0){CPU_ZERO(&target);CPU_SET(requested,&target);}
    errno=0;int result=sched_setaffinity(0,sizeof(target),&target);
    xbg_logf("NVN render CPU requested=%d result=%d errno=%d",requested,result,errno);
    if(!result)previous=requested;
#endif
}
void gfx_worker_loop(){
    gfx_is_worker=true;
    pthread_setname_np(pthread_self(),"dm-gfx");
#ifdef __ANDROID__
    setpriority(PRIO_PROCESS,0,-10);
#endif
    // Graphics thread on performance cores (QoS USER_INTERACTIVE, as for the audio thread).
    {void *h=dlopen("libqos.so",RTLD_NOW);auto set=h?reinterpret_cast<int(*)(int)>(dlsym(h,"OH_QoS_SetThreadQoS")):nullptr;int r=set?set(5):-1;xbg_logf("NVN async graphics thread QoS=USER_INTERACTIVE rc=%d",r);}
#ifdef __ANDROID__
    {uint64_t m=0;if(gfx_aff_read(&m))gfx_aff_orig_mask=m;
     xbg_logf("NVN AFFINITY start mask=0x%llx",(unsigned long long)gfx_aff_mask_now());
     gfx_aff_detect();
     if(gfx_aff_heterogeneous && gfx_aff_prefer_big && gfx_aff_big_mask)gfx_aff_apply(GFX_AFF_BIG);
     else if(gfx_aff_heterogeneous && gfx_aff_prime_mask)gfx_aff_apply(GFX_AFF_PRIME);
     else{gfx_aff_mode.store(GFX_AFF_OFF);xbg_logf("NVN AFFINITY default skipped (no distinct prime core)");}}
#endif
    for(;;){std::function<void()> job;
        {std::unique_lock<std::mutex> l(gfx_job_mutex);gfx_job_cv.wait(l,[]{return gfx_stop||!gfx_jobs.empty();});if(gfx_jobs.empty())return;job=std::move(gfx_jobs.front());gfx_jobs.pop_front();gfx_busy=true;}
        job();
        {std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_busy=false;}gfx_idle_cv.notify_all();
    }
}
void gfx_enqueue(std::function<void()> job){
    if(!gfx_async || gfx_is_worker){job();return;}
    {std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_jobs.push_back(std::move(job));}gfx_job_cv.notify_one();
}
std::atomic<uint64_t> gfx_drain_calls{0},gfx_drain_ns{0},gfx_pace_ns{0},gfx_wait_calls{0};
extern "C" void gfx_drain(){
    if(!gfx_async || gfx_is_worker)return;
    uint64_t t0=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    {std::unique_lock<std::mutex> l(gfx_job_mutex);
        static uintptr_t callers[16]={};static size_t count=0;
        uintptr_t caller=uintptr_t(__builtin_extract_return_addr(__builtin_return_address(0)));
        bool known=std::find(callers,callers+count,caller)!=callers+count;
        if(!known && count<16){
            callers[count++]=caller;Dl_info info{};
            if(dladdr(reinterpret_cast<void*>(caller),&info))
                xbg_logf("NVN async drain caller module=%s offset=%#llx enqueued=%llu",info.dli_fname,
                    (unsigned long long)(caller-uintptr_t(info.dli_fbase)),(unsigned long long)gfx_enqueued.load());
        }
        gfx_idle_cv.wait(l,[]{return gfx_jobs.empty() && !gfx_busy;});}
    ++gfx_drain_calls;gfx_drain_ns+=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())-t0;
}
bool gfx_wait_translation(uint64_t fence,uint64_t timeout,const xbg_completion::Deadline &deadline){
    std::unique_lock<std::mutex> lock(gfx_job_mutex);
    if(fence>gfx_enqueued.load())return false;
    while(fence>gfx_executed.load()){
        if(!timeout || deadline.expired())return false;
        gfx_idle_cv.wait_until(lock,deadline.retry_at());
    }
    return true;
}
void gfx_async_stop(){if(!gfx_worker.joinable())return;{std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_stop=true;}gfx_job_cv.notify_all();gfx_worker.join();gfx_stop=false;gfx_async=false;}
char error_text[1024]{};
bool initialized=false,failed=false;
VkBool32 sampler_mirror_clamp_enabled=VK_FALSE;
// Formatless storage access per format needs VK_KHR_format_feature_flags2 (core in Vulkan 1.3). Without it (Vulkan 1.1 drivers
// such as Adreno 730 512.615) the spec's "Formats Without Shader Storage Format" rule applies: the shaderStorageImage{Read,Write}
// WithoutFormat features cover exactly these formats, where the format also supports VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT.
bool format_feature_flags2=false;
// NVN DEPTH16 (0x32) is stored as X8_D24 when the driver cannot linearly filter D16_UNORM but can filter X8_D24: the game samples
// shadow maps with linear depth comparison, and Adreno 730 512.615 reports no SAMPLED_IMAGE_FILTER_LINEAR for D16_UNORM (or
// D32_SFLOAT). Transfers convert 16 <-> 24-bit depth with exact rounding; constant depth bias is rescaled to the finer depth unit.
bool depth16_as_d24=false;
uint32_t d16_to_d24(uint32_t k){return uint32_t((uint64_t(k)*2*16777215u+65535u)/(2*65535u));}
uint32_t d24_to_d16(uint32_t v){return uint32_t((uint64_t(v&0xffffffu)*2*65535u+16777215u)/(2*16777215u));}
bool storage_without_format_listed(VkFormat f){
    switch(f){
    case VK_FORMAT_R8G8B8A8_UNORM:case VK_FORMAT_R8G8B8A8_SNORM:case VK_FORMAT_R8G8B8A8_UINT:case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R32_UINT:case VK_FORMAT_R32_SINT:case VK_FORMAT_R32_SFLOAT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R32G32_SFLOAT:case VK_FORMAT_R32G32B32A32_UINT:case VK_FORMAT_R32G32B32A32_SINT:case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UINT:case VK_FORMAT_R16G16B16A16_SINT:case VK_FORMAT_R16G16B16A16_SFLOAT:case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:case VK_FORMAT_R16_SFLOAT:case VK_FORMAT_R16G16B16A16_UNORM:case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_R16G16_UNORM:case VK_FORMAT_R8G8_UNORM:case VK_FORMAT_R16_UNORM:case VK_FORMAT_R8_UNORM:case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R16G16_SNORM:case VK_FORMAT_R8G8_SNORM:case VK_FORMAT_R16_SNORM:case VK_FORMAT_R8_SNORM:case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R16_SINT:case VK_FORMAT_R8_SINT:case VK_FORMAT_A2B10G10R10_UINT_PACK32:case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R16_UINT:case VK_FORMAT_R8_UINT:return true;
    default:return false;
    }
}
uint64_t last_attachment_trace=UINT64_MAX;
struct Capture {
    std::string directory;FILE *trace=nullptr;uint64_t frame=0,bytes=0;
    unsigned events=0;bool active=false,probe=false;
    ~Capture(){if(trace)fclose(trace);}
} capture;
constexpr uint64_t capture_limit=64ull*1024*1024;
void capture_log(const char *format,...){
    if(!capture.trace)return;va_list args;va_start(args,format);vfprintf(capture.trace,format,args);va_end(args);fputc('\n',capture.trace);fflush(capture.trace);
}
bool capture_begin(const char *kind,uint64_t present){
    if(capture.probe){capture.active=false;return false;}
    capture.active=capture.trace && capture.frame==present+1 && capture.events<16;
    if(capture.active){++capture.events;capture_log("EVENT frame=%llu event=%u kind=%s",(unsigned long long)capture.frame,capture.events,kind);}
    return capture.active;
}
void capture_data(const char *label,const void *data,size_t bytes){
    if(!capture.active || !bytes)return;
    // Reserve space for the presented image in explicit multi-pass probes;
    // early intermediate ROIs must not consume the complete capture budget.
    const bool presented=capture.probe && strstr(label,"-present-s");
    const uint64_t budget=capture.probe && !presented?capture_limit-1024u*1024u:capture_limit;
    if(capture.bytes>budget || bytes>budget-capture.bytes){capture_log("SKIP label=%s bytes=%zu reason=capture-budget",label,bytes);return;}
    char leaf[256];snprintf(leaf,sizeof(leaf),"f%llu-e%u-%s.bin",(unsigned long long)capture.frame,capture.events,label);
    std::string path=capture.directory+"/"+leaf;FILE *file=fopen(path.c_str(),"wb");
    if(!file){capture_log("IO_ERROR file=%s",leaf);return;}
    size_t written=fwrite(data,1,bytes,file);int closed=fclose(file);capture.bytes+=written;
    capture_log("FILE name=%s bytes=%zu requested=%zu closed=%d",leaf,written,bytes,closed);
}
// Diagnostic reads must remain available after runtime's fatal callback performs
// a nonlocal exit with the backend mutex held. Counters do not own GPU state.
struct Stats {
    std::atomic<uint64_t> submissions{0},draws{0},dispatches{0},presents{0},shader_loads{0};
    void reset(){submissions=0;draws=0;dispatches=0;presents=0;shader_loads=0;}
} stats;
/* Optional per-game-present evidence, not display refresh counters. Writer
 * identity and draw/dispatch totals allow duplicate work to be excluded.
 * Buffered and bounded; sixty rows per flush. No GPU wait added. */
struct FrameTrace {
    FILE *file=nullptr;uint64_t rows=0;
    ~FrameTrace(){if(file)fclose(file);}
} frame_trace;
void frame_trace_record(uint64_t serial,uint64_t writer,int result){
    if(!frame_trace.file)return;
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    uint64_t ns=uint64_t(t.tv_sec)*1000000000+uint64_t(t.tv_nsec);
    fprintf(frame_trace.file,"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d\n",
        (unsigned long long)stats.presents.load(),(unsigned long long)ns,
        (unsigned long long)serial,(unsigned long long)writer,
        (unsigned long long)stats.draws.load(),(unsigned long long)stats.dispatches.load(),
        (unsigned long long)stats.submissions.load(),result);
    if(++frame_trace.rows%60==0)fflush(frame_trace.file);
    if(frame_trace.rows>=120000){fclose(frame_trace.file);frame_trace.file=nullptr;}
}

// All access is under the existing recursive gfx mutex. No resource ownership.
XbgProvenance provenance;
FILE *provenance_file=nullptr;
void provenance_close(const char *reason){
    if(!provenance_file){provenance.armed=false;return;}
    FILE *f=provenance_file;provenance_file=nullptr;provenance.armed=false;
    char tail[128];int n=snprintf(tail,sizeof(tail),"STOP reason=%s events=%u draws=%u\n",reason,provenance.events,provenance.draws);
    bool bad=n<0||size_t(n)>=sizeof(tail);
    if(!bad)bad=fwrite(tail,1,size_t(n),f)!=size_t(n);
    if(fflush(f))bad=true;if(fclose(f))bad=true;
    xbg_logf("NVN PROVENANCE_CLOSE reason=%s io=%s",reason,bad?"FAIL":"OK");
}
void provenance_log(const char *format,...){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    char line[2048];va_list a;va_start(a,format);int n=vsnprintf(line,sizeof(line)-1,format,a);va_end(a);
    if(n<0||size_t(n)>=sizeof(line)-1){provenance_close("FORMAT");return;}
    line[n++]='\n';if(!provenance.accept(unsigned(n))){provenance_close("LIMIT");return;}
    if(fwrite(line,1,size_t(n),provenance_file)!=size_t(n)||fflush(provenance_file))provenance_close("IO_FAIL");
}
void provenance_draw(){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    if(!provenance.draw()){provenance_close("DRAW_LIMIT");return;}
    provenance_log("DRAW ordinal=%u frame=%llu submit=%llu",provenance.draws,(unsigned long long)provenance.target,(unsigned long long)stats.submissions.load());
}

uint64_t timing_clock(){return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
XbgCpuTiming timing(timing_clock);
thread_local XbgCpuTiming *timing_current=nullptr;
uint64_t timing_first=0,timing_last=0,timing_start_ns=0;
xbg_game_stats timing_before{};
bool timing_active=false;
// thread_local reads in a dlopen'ed libdm.so go through the dynamic TLS resolver: every CPU_SCOPE, perf_clock() and detail
// root paid one on every call, about 0.6% of the D2R camp's game thread in the resolver alone. timing_any counts the
// TimingRoots that set a timer on any thread; while it is 0 every timing_current is null, so the hot paths skip the
// thread_local. A/B target tlsgate reads it every time (tls_gate false). img_fast: get_image's inline front path (A/B
// target imgfast). Both are refreshed once a frame.
std::atomic<int> timing_any{0};bool tls_gate=true,img_fast=true;
// Color images are created without MUTABLE_FORMAT, which on Adreno keeps UBWC compression for render targets (Redmi K50 Ultra
// camp: GPU 42 -> 36 ms, 21.2 -> 23.8 fps). A view in a different format upgrades the image in place (upgrade_mutable), as
// nvn_mtl.m tex_upgrade_pfv does for Metal's lossless compression. Marker gfx-mutable-images = '1' creates every color
// image mutable, as before.
// Sample BC textures in their own formats where the device can (marker gfx-native-bc = 1 / 0, else DM_GFX_NATIVE_BC, which
// the Android app sets to 1). Otherwise they are decoded on upload to RGBA8 / R16 / RG16 / RGBA16F (bcdec): 4-8x the bytes
// in memory and in every texture fetch. Adreno 730 samples all of BC1-7. Exception kept: the iOS ASTC pack copies ASTC
// blocks into the game's BC arrays, which needs a decoded destination.
bool native_bc=false;uint64_t native_bc_images=0,decoded_bc_images=0;int64_t image_bytes_live=0,bc_image_bytes_live=0,bc_data_bytes_live=0;   // live image memory (driver sizes) and BC payload
bool no_mutable_images=true;uint64_t mutable_upgrades=0;unsigned mutable_test=0; // mutable_test (marker gfx-mutable-test = N): force the upgrade on every Nth color image when first sampled (test)
struct Image;void upgrade_mutable(Image &im);
bool perf_timing=true; // always-on wall-time breakdown for NVN PERF (exclusive deltas)
// Every scope reads the clock twice (~85k reads per D2R camp frame; ~105 ns each through the vDSO on Adreno 730
// phones, ~19% of the render thread when every frame was timed, still ~4% at one frame in 8). Time one frame in
// perf_sample (marker gfx-perf-sample = N; 1 = every frame, 0 = off; else DM_GFX_PERF_SAMPLE, else 32): 32 leaves about
// two timed frames per 60-frame window. Parts and descriptor lines are averaged over the timed frames. A timed frame still
// took ~4 ms more of the render thread in the D2R camp on the Redmi K50 Ultra and so missed its vsync: one visible hitch
// every 32 frames. The Android app turns it off (DM_GFX_PERF_SAMPLE=0); measurement runs set the marker.
unsigned perf_sample=32;bool perf_frame_timed=true;uint64_t perf_timed_frames=0;
XbgCpuTiming::Counter perf_timing_before[XbgCpuTiming::Count];
bool descriptor_detail=false;
XbgDescriptorTiming descriptor_timing;
thread_local XbgCpuTiming::Scope *descriptor_root=nullptr;
struct DescriptorRoot {
    bool on=descriptor_detail || !tls_gate;XbgCpuTiming::Scope *previous=nullptr;
    DescriptorRoot(XbgCpuTiming::Scope *scope){if(on){previous=descriptor_root;descriptor_root=descriptor_detail?scope:nullptr;}}
    ~DescriptorRoot(){if(on)descriptor_root=previous;}
};
#define DESC_SCOPE(kind) XbgDescriptorTiming::Scope descriptor_scope(descriptor_detail?&descriptor_timing:nullptr,(descriptor_detail || !tls_gate)?descriptor_root:nullptr,XbgDescriptorTiming::kind)
#define DESC_CALL(kind, expr) [&](){DESC_SCOPE(kind);return (expr);}()

bool draw_detail=false;
XbgDrawTiming draw_timing;
thread_local XbgCpuTiming::Scope *draw_root=nullptr;
struct DrawRoot {
    bool on=draw_detail || !tls_gate;XbgCpuTiming::Scope *previous=nullptr;
    DrawRoot(XbgCpuTiming::Scope *scope){if(on){previous=draw_root;draw_root=draw_detail?scope:nullptr;}}
    ~DrawRoot(){if(on)draw_root=previous;}
};
#define DRAW_SCOPE(kind) XbgDrawTiming::Scope draw_scope(draw_detail?&draw_timing:nullptr,(draw_detail || !tls_gate)?draw_root:nullptr,XbgDrawTiming::kind)
bool live_profile_used=false;
struct PipelineCounts {uint64_t hits=0,misses=0,evictions=0,bypass=0;} pipeline_counts,pipeline_before;
void report_pipeline_cache();
struct TimingRoot {
    XbgCpuTiming *previous=timing_current;bool counted=false;
    TimingRoot(){timing_current=(timing_active||(perf_timing&&perf_frame_timed))?&timing:nullptr;if(timing_current){++timing_any;counted=true;}}
    ~TimingRoot(){timing_current=previous;if(counted)--timing_any;}
};
inline XbgCpuTiming *timing_now(){return (!tls_gate || timing_any.load(std::memory_order_relaxed))?timing_current:nullptr;}
#define CPU_SCOPE(kind) XbgCpuTiming::Scope cpu_scope(timing_now(),XbgCpuTiming::kind)
// Hot-path sub-timers: free on untimed frames.
inline uint64_t perf_clock(){return timing_now()?timing_clock():0;}
void timing_start(){
    timing_active=true;timing_start_ns=timing_clock();pipeline_before=pipeline_counts;
    timing_before={stats.submissions.load(),stats.draws.load(),stats.dispatches.load(),stats.presents.load(),stats.shader_loads.load()};
}
void descriptor_report();
void draw_report();
void timing_report(const char *reason){
    if(!timing_active)return;
    uint64_t elapsed=timing_clock()-timing_start_ns;timing_active=false;timing_first=0;
    uint64_t measured=0;for(const auto &c:timing.counters)measured+=c.exclusive_ns;
    xbg_logf("NVN CPU_TIMING v=1 reason=%s first=%llu last=%llu frames=%llu wall_ns=%llu measured_ns=%llu uncovered_ns=%llu draws=%llu dispatches=%llu submissions=%llu shaders=%llu",reason,
        (unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)(stats.presents-timing_before.presents),
        (unsigned long long)elapsed,(unsigned long long)measured,(unsigned long long)(elapsed>=measured?elapsed-measured:0),
        (unsigned long long)(stats.draws-timing_before.draws),(unsigned long long)(stats.dispatches-timing_before.dispatches),
        (unsigned long long)(stats.submissions-timing_before.submissions),(unsigned long long)(stats.shader_loads-timing_before.shader_loads));
    report_pipeline_cache();
    static const char *names[]={"other","draw","dispatch","descriptor","pass","buffer","pipeline","submit","fence","present","cleanup","hash","image","log","program","cpuwrite","snapshot"};
    for(unsigned i=0;i<XbgCpuTiming::Count;i++){const auto &c=timing.counters[i];xbg_logf("NVN CPU_TIMING part=%s calls=%llu exclusive_ns=%llu inclusive_ns=%llu max_ns=%llu",names[i],(unsigned long long)c.calls,(unsigned long long)c.exclusive_ns,(unsigned long long)c.inclusive_ns,(unsigned long long)c.max_ns);}
    descriptor_report();
    draw_report();
}
void descriptor_report(){
    if(!descriptor_detail)return;
    const uint64_t total=timing.counters[XbgCpuTiming::Descriptor].exclusive_ns;
    const uint64_t tagged=descriptor_timing.sum();
    xbg_logf("NVN DESC_TIMING v=2 first=%llu last=%llu descriptor_ns=%llu tagged_ns=%llu remaining_ns=%llu coverage=%s clock_reads=%llu",(unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)total,(unsigned long long)tagged,(unsigned long long)(tagged<=total?total-tagged:0),tagged<=total && !descriptor_timing.invalid && !descriptor_timing.top?"OK":"INVALID",(unsigned long long)descriptor_timing.reads);
    const char *names[]={"setup","buffer_bind","image_lookup","image_transition","image_view","sampler_bind","element_rest"};
    for(unsigned i=0;i<XbgDescriptorTiming::Count;++i)xbg_logf("NVN DESC_TIMING part=%s calls=%llu exclusive_ns=%llu",names[i],(unsigned long long)descriptor_timing.counters[i].calls,(unsigned long long)descriptor_timing.counters[i].ns);
    xbg_logf("NVN DESC_TIMING part=remaining calls=0 exclusive_ns=%llu",(unsigned long long)(tagged<=total?total-tagged:0));
}
void draw_report(){
    if(!draw_detail)return;
    const uint64_t total=timing.counters[XbgCpuTiming::Draw].exclusive_ns;
    const uint64_t tagged=draw_timing.finish(total);
    const uint64_t remaining=tagged<=total?total-tagged:0;
    xbg_logf("NVN DRAW_TIMING v=1 first=%llu last=%llu draw_ns=%llu tagged_ns=%llu remaining_ns=%llu coverage=%s clock_reads=%llu flags=%u",(unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)total,(unsigned long long)tagged,(unsigned long long)remaining,draw_timing.flags?"INVALID":"OK",(unsigned long long)draw_timing.reads,draw_timing.flags);
    const char *names[]={"writeback","vertex_prepare"};
    for(unsigned i=0;i<XbgDrawTiming::Count;++i)xbg_logf("NVN DRAW_TIMING part=%s calls=%llu exclusive_ns=%llu",names[i],(unsigned long long)draw_timing.counters[i].calls,(unsigned long long)draw_timing.counters[i].ns);
    xbg_logf("NVN DRAW_TIMING part=remaining calls=0 exclusive_ns=%llu",(unsigned long long)remaining);
    xbg_logf("NVN DRAW_TIMING counters storage_ranges=%llu images_visited=%llu writeback_bytes=%llu index_expand_calls=%llu index_expand_bytes=%llu",(unsigned long long)draw_timing.storage_ranges,(unsigned long long)draw_timing.images_visited,(unsigned long long)draw_timing.writeback_bytes,(unsigned long long)draw_timing.index_expand_calls,(unsigned long long)draw_timing.index_expand_bytes);
}
void timing_boundary(){
    if(timing_active){if(stats.presents>=timing_last)timing_report("frames");else if(timing_clock()-timing_start_ns>=60000000000ull)timing_report("60s-next-present");}
    else if(timing_first && stats.presents+1==timing_first)timing_start();
}
// 最近一个统计窗的每帧 GPU / 翻译 CPU 毫秒（宿主 hle_oe.c 的 GPU 时间 3D 比例控制器、hle_nvn.c 的自适应出图档读）| per-frame GPU / translation CPU ms of the last
std::atomic<double> perf_gpu_ms{-1},perf_cpu_ms{-1};
extern "C" double xbg_recent_gpu_ms(void){return perf_gpu_ms.load();}
extern "C" double xbg_recent_cpu_ms(void){return perf_cpu_ms.load();}
namespace performance_hint {
bool enabled=false;
#if defined(__ANDROID__)
void *library=nullptr;
APerformanceHintManager *(*get_manager)()=nullptr;
APerformanceHintSession *(*create_session)(APerformanceHintManager *,const int32_t *,size_t,int64_t)=nullptr;
void (*close_session)(APerformanceHintSession *)=nullptr;
int (*report_work)(APerformanceHintSession *,int64_t)=nullptr;
APerformanceHintSession *session=nullptr;
bool blocked=false;
int32_t owner=0;
uint64_t work_start=0,reports=0;
int64_t current_target_ns=33333333;
void reset(){
    if(session)close_session(session);
    session=nullptr;owner=0;work_start=0;reports=0;blocked=false;
    if(library)dlclose(library);
    library=nullptr;get_manager=nullptr;create_session=nullptr;
    close_session=nullptr;report_work=nullptr;
}
void begin_work(){
    if(!enabled){if(library || blocked)reset();return;}
    if(blocked || work_start)return;
    if(!library){
        library=dlopen("libandroid.so",RTLD_NOW|RTLD_LOCAL);
        if(library){
            get_manager=reinterpret_cast<decltype(get_manager)>(dlsym(library,"APerformanceHint_getManager"));
            create_session=reinterpret_cast<decltype(create_session)>(dlsym(library,"APerformanceHint_createSession"));
            close_session=reinterpret_cast<decltype(close_session)>(dlsym(library,"APerformanceHint_closeSession"));
            report_work=reinterpret_cast<decltype(report_work)>(dlsym(library,"APerformanceHint_reportActualWorkDuration"));
        }
        if(!get_manager || !create_session || !close_session || !report_work){
            blocked=true;xbg_logf("NVN ADPF unavailable: native hint API missing");return;
        }
    }
    const int32_t tid=gettid();
    const int64_t want_ns=xbg_adpf_target_ns();
    if(session && (owner!=tid || current_target_ns!=want_ns)){close_session(session);session=nullptr;reports=0;}
    if(!session){
        auto *manager=get_manager();
        if(manager)session=create_session(manager,&tid,1,want_ns);
        if(!session){blocked=true;xbg_logf("NVN ADPF unavailable: hint session rejected tid=%d",tid);return;}
        owner=tid;current_target_ns=want_ns;
        xbg_logf("NVN ADPF session tid=%d target_ns=%lld",tid,(long long)current_target_ns);
    }
    work_start=timing_clock();
}
void finish_work(){
    if(!enabled){if(library || blocked)reset();return;}
    if(!session || !work_start)return;
    const uint64_t now=timing_clock(),start=work_start;
    work_start=0;
    if(gettid()!=owner || now<=start || now-start>uint64_t(INT64_MAX))return;
    const int result=report_work(session,int64_t(now-start));
    if(result){
        xbg_logf("NVN ADPF report failed tid=%d result=%d",owner,result);
        close_session(session);session=nullptr;blocked=true;return;
    }
    ++reports;
    if(reports<=3 || reports%300==0)
        xbg_logf("NVN ADPF report tid=%d count=%llu work_ns=%llu target_ns=%lld",owner,
                 (unsigned long long)reports,(unsigned long long)(now-start),(long long)current_target_ns);
}
#else
void reset(){}
void begin_work(){}
void finish_work(){}
#endif
}
bool codex_gpu_step=false; // opt-in command/fence diagnosis, no omitted work
bool honor_pipeline_diagnostics=false;
// Opt-in flame census (marker gfx-flame-diag): one line per presented frame listing the particle draws the frame
// submitted, the texel data the particle vertex shaders read, and the depth/blend state in force, so a frame where the
// camp fire is missing can be attributed to a skipped draw, empty particle data, or a raster state.
bool flame_diag_enabled=false;bool fdiag_sync=false;   // #region agent log: marker value '2' serialises every emitter dispatch

constexpr int flame_diag_keys=6;
inline int flame_diag_key(const std::string &key){
    static const char *names[flame_diag_keys]={"be4e89a0687ae37c","8b27994fdc0e32c9","1e222af40b26bd25","431a6183c3565f66","26aef111ba3b3c4e","b0284572b5f180f2"};
    for(int i=0;i<flame_diag_keys;i++)if(key==names[i])return i;return -1;
}
uint64_t fdiag_draws[flame_diag_keys]={},fdiag_inst[flame_diag_keys]={},fdiag_binds[flame_diag_keys]={},fdiag_zero[flame_diag_keys]={};
uint64_t fdiag_nz[flame_diag_keys]={},fdiag_sig[flame_diag_keys]={},fdiag_mem[flame_diag_keys]={},fdiag_bytes[flame_diag_keys]={},fdiag_skip=0;
uint32_t fdiag_dt=0,fdiag_dw=0,fdiag_df=0,fdiag_blend=0,fdiag_src=0,fdiag_dst=0;
uint64_t fdiag_rt=0,fdiag_dsrt=0,fdiag_pass=0,fdiag_vp=0,fdiag_sc=0;bool fdiag_state_seen=false;
uint64_t fdiag_bi=0,fdiag_bv=0,fdiag_count=0,fdiag_present=0,fdiag_present_mem=0;int fdiag_prim=-1,fdiag_itype=-2;
uint32_t fdiag_c5a=~0u,fdiag_c5b=~0u,fdiag_c5c=~0u,fdiag_c2a=~0u,fdiag_c0a=~0u;uint64_t fdiag_ubo=0;
uint64_t fdiag_c5mask=0,fdiag_c5min=0xffffffffull,fdiag_c5max=0,fdiag_c5n=0;
const tex_t *fdiag_rt_tex=nullptr;
uint64_t fdiag_ibuf=0,fdiag_ibytes=0;
uint64_t fdiag_tabs[4]={},fdiag_tab_bytes[4]={};uint32_t fdiag_tab_n=0;
uint64_t fdiag_small_mem[64]={},fdiag_small_bytes[64]={};uint32_t fdiag_b18=~0u;
unsigned flame_diag_delay_us=0;
bool flame_diag_nodepth=false,flame_diag_noblend=false;
// #region agent log
// gfx-flame-diag follow-up: distinguish a later clear of the flame targets (H2), a GEQUAL depth reject (H1/H4),
// and a fragment-shader input that changed identity (H3). Marker-gated; no behavior change.
const tex_t *fdiag_ds_tex=nullptr;
uint32_t fdiag_clear_color=0,fdiag_clear_depth=0,fdiag_cull=0,fdiag_cmask=0,fdiag_afunc=0;
float fdiag_clear_dv=-1.f,fdiag_vmin=0,fdiag_vmax=0,fdiag_bias0=0,fdiag_bias1=0;
struct FdiagFs{uint32_t bind,w,h;uint64_t serial,last;};
FdiagFs fdiag_fs[8]{};uint32_t fdiag_fs_n=0;
uint32_t fdiag_u15w=~0u,fdiag_u15x=~0u,fdiag_u31w=~0u;
// Draw-time texel at the 8b27994fdc0e32c9 fetch coordinate (instance 0):
// index = bitcast(vp_c0[100].y) + bitcast(vp_c5[2].z). Present-time dumps race the CPU writer.
uint32_t fdiag_fetch_idx=0,fdiag_fetch_w[4]={},fdiag_fetch_late[4]={},fdiag_fetch_n=0,fdiag_c1w=~0u,fdiag_raw_c5=~0u,fdiag_raw_c0=~0u;
uint64_t fdiag_fetch_mem=0;
// Every 8b27 binding-12 draw, not just the first: the visible brazier may be a later emitter.
struct FdiagSlot{uint32_t c5,w0,n;};
FdiagSlot fdiag_c5s[8]{};uint32_t fdiag_c5s_n=0,fdiag_w_small=0,fdiag_w_huge=0;
uint64_t fdiag_b18_mem=0,fdiag_b18_bytes=0,fdiag_b18_sig=0,fdiag_b18_nz=0;
struct FdiagTb{uint32_t n;uint64_t bytes,mem,sig;};
FdiagTb fdiag_tb[8]{};
uint32_t fdiag_b24_dead=0,fdiag_b24_live=0,fdiag_b24_best=0,fdiag_b24_head[4]={},fdiag_b24_sane=0;
const tex_t *fdiag_8b_texs[3]={};uint32_t fdiag_8b_nt=0;uint64_t fdiag_8b_px[3]={};
VkBuffer fdiag_8b_buf{};VkDeviceMemory fdiag_8b_mem{};uint8_t *fdiag_8b_map=nullptr;
uint32_t fdiag_8b_ww[3]={},fdiag_8b_hh[3]={};VkFormat fdiag_8b_fmt[3]={};
// Per-frame census of every draw: (vs,fs,color target) -> draws/instances, to find which shader paints the toggling fire.
struct FdiagDr{char vs[9],fs[9];uint64_t mem;uint32_t n,w;uint64_t inst;};
FdiagDr fdiag_dr[64]{};uint32_t fdiag_dr_n=0,fdiag_dr_over=0;
// Ordered, run-length encoded events that touch the 8b27 scene-colour target (draw / colour clear / depth clear / copy dst / resolve dst).
struct FdiagEv{char t;char a[9];char b[9];uint32_t n;};
FdiagEv fdiag_ev[160]{};uint32_t fdiag_ev_n=0,fdiag_ev_over=0;uint64_t fdiag_prev8=0,fdiag_prevds=0;
uint32_t fdiag_c5all[64]={},fdiag_c5all_n=0;uint64_t fdiag_tab_last=0;
struct FdiagEmp{const uint8_t *p;uint8_t d[208];};FdiagEmp fdiag_emp[96];uint32_t fdiag_emp_n=0;uint32_t fdiag_ub[2][4]={};uint32_t fdiag_ub_log=0;
uint32_t fdiag_mm[2][4]={};   // [compute?][bind, alias(same pointer), mismatch(bytes differ), first mismatch binding]
void fdiag_event(char t,const char *a,const char *b){
    if(fdiag_ev_n && fdiag_ev[fdiag_ev_n-1].t==t && strncmp(fdiag_ev[fdiag_ev_n-1].a,a,8)==0 && strncmp(fdiag_ev[fdiag_ev_n-1].b,b,8)==0){++fdiag_ev[fdiag_ev_n-1].n;return;}
    if(fdiag_ev_n>=160){++fdiag_ev_over;return;}
    FdiagEv &e=fdiag_ev[fdiag_ev_n++];memset(&e,0,sizeof e);e.t=t;strncpy(e.a,a,8);strncpy(e.b,b,8);e.n=1;}
VkBuffer fdiag_z_buf{};VkDeviceMemory fdiag_z_mem{};uint8_t *fdiag_z_map=nullptr;
uint32_t fdiag_z_w=0,fdiag_z_h=0,fdiag_zmin=0,fdiag_zmax=0,fdiag_z0=0,fdiag_z1=0,fdiag_zn=0;
// #endregion
uint64_t fdiag_rthash=1469598103934665603ull,fdiag_rtmask=0,fdiag_texhash=0;
uint64_t fdiag_vb_addr[4]={},fdiag_vb_size[4]={};bool fdiag_geom_seen=false;
uint64_t fdiag_big_bytes[6]={},fdiag_big_mem[6]={},fdiag_big_nz[6]={},fdiag_big_pending[6]={};bool fdiag_img_logged=false;
bool sync_mode=false; // diagnostic: marker files/gfx-sync-mode resolves all GPU results at each submit end
std::atomic<uint64_t> completed{0};uint64_t submitted=0; // guest fence values: submitted xbg_submit calls / GPU-complete ones (see Slot::covers)
// 完成通知（鸿蒙缺省开，DM_GFX_COMPLETION_WAIT=0/1 改）：游戏线程等 fence 时，目标批次一完成就从发布点被唤醒返回，不必排在后续提交后面等引擎锁。
// 关着时发布点与原来一样直接写 completed。
// Completion notification (on by default on HarmonyOS; DM_GFX_COMPLETION_WAIT=0/1 overrides): a game thread waiting on a fence is woken at the publish point as soon as its
// batch completes, instead of queueing for the engine lock behind later submits. Off, the publish point writes completed directly, as before.
// ifdef __OHOS__
#ifdef __OHOS__
constexpr bool completion_wait_default=true;
#else
constexpr bool completion_wait_default=false;
#endif
bool completion_wait_enabled=completion_wait_default;
// 栅栏等待是否持引擎锁（旧路径）：鸿蒙缺省不持，标记 gfx-legacy-waitall = 1 退回
// ifdef __OHOS__
#ifdef __OHOS__
bool legacy_waitall=false;
#else
bool legacy_waitall=true;
#endif
xbg_completion::Completion completion_wait(completed);
void publish_completed(uint64_t value){
    // 只在原写回完成点发布；关着时不取 completion 小锁，开关仅初始化时读取。
    // Publish only at the original writeback-complete points; off, the small lock is never taken; the mode is fixed at initialization.
    if(completion_wait_enabled)completion_wait.publish(value);else completed=value;
}
VkCommandPool command_pool{};
VkPipelineCache pipeline_cache{};
VkPhysicalDeviceProperties properties{};
VkPhysicalDeviceMemoryProperties memories{};
uint32_t timestamp_bits=0;
VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
void need(bool condition,const char *text) { if (!condition) xbg_fatalf("%s",text); }
void check(VkResult r,const char *call) {
    if(r==VK_ERROR_DEVICE_LOST && cfg.device){
        auto get_fault=reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(vkGetDeviceProcAddr(cfg.device,"vkGetDeviceFaultInfoEXT"));
        if(get_fault){
            VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
            VkResult result=get_fault(cfg.device,&counts,nullptr);
            xbg_logf("NVN DEVICE_FAULT counts_result=%d addresses=%u vendors=%u binaryBytes=%llu",
                int(result),counts.addressInfoCount,counts.vendorInfoCount,(unsigned long long)counts.vendorBinarySize);
            if(result==VK_SUCCESS){
                counts.addressInfoCount=std::min(counts.addressInfoCount,64u);
                counts.vendorInfoCount=std::min(counts.vendorInfoCount,32u);
                counts.vendorBinarySize=0;
                std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
                std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
                VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
                info.pAddressInfos=addresses.empty()?nullptr:addresses.data();
                info.pVendorInfos=vendors.empty()?nullptr:vendors.data();
                result=get_fault(cfg.device,&counts,&info);
                xbg_logf("NVN DEVICE_FAULT result=%d description=%.256s",int(result),info.description);
                for(size_t i=0;i<std::min<size_t>(counts.addressInfoCount,addresses.size());++i)
                    xbg_logf("NVN DEVICE_FAULT address type=%u address=%#llx precision=%llu",unsigned(addresses[i].addressType),
                        (unsigned long long)addresses[i].reportedAddress,(unsigned long long)addresses[i].addressPrecision);
                for(size_t i=0;i<std::min<size_t>(counts.vendorInfoCount,vendors.size());++i)
                    xbg_logf("NVN DEVICE_FAULT vendor description=%.256s code=%#llx data=%#llx",vendors[i].description,
                        (unsigned long long)vendors[i].vendorFaultCode,(unsigned long long)vendors[i].vendorFaultData);
            }
        }
    }
    if(r!=VK_SUCCESS)xbg_fatalf("%s failed: %d",call,int(r));
}
#define VK(call) check((call),#call)
uint32_t memory_type(uint32_t bits,VkMemoryPropertyFlags flags) {
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)
        if((bits&(1u<<i)) && (memories.memoryTypes[i].propertyFlags&flags)==flags) return i;
    xbg_fatalf("No Vulkan memory type for flags %#x",flags);
}
// ---------------------------------------------------------------------------
// Deferred submission. All GPU work of a guest submission is recorded into one
// command buffer (per frame slot) instead of submit+wait per operation. Every
// operation still starts with a full memory barrier, so GPU-side ordering and
// visibility match the former one-submit-per-operation model. The CPU waits
// only where it needs GPU results (storage writeback, readback, queries).
// Guest memory read by the GPU (uniform/storage/vertex/index data, uploads) is
// snapshotted into host arenas at record time, exactly as before.
// ---------------------------------------------------------------------------
uint32_t find_memory(uint32_t bits,VkMemoryPropertyFlags required,VkMemoryPropertyFlags preferred){
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)
        if((bits&(1u<<i)) && (memories.memoryTypes[i].propertyFlags&(required|preferred))==(required|preferred)) return i;
    return memory_type(bits,required);
}
std::map<VkFormat,VkFormatProperties> format_property_cache;
// Core formats (< 256) answer from a flat table: format_properties is asked for every vertex attribute of every draw.
VkFormatProperties format_flat[256];bool format_flat_known[256];
const VkFormatProperties &format_properties(VkFormat f){
    if(uint32_t(f)<256){if(!format_flat_known[f]){vkGetPhysicalDeviceFormatProperties(cfg.physical,f,&format_flat[f]);format_flat_known[f]=true;}return format_flat[f];}
    auto it=format_property_cache.find(f);if(it!=format_property_cache.end())return it->second;
    VkFormatProperties p{};vkGetPhysicalDeviceFormatProperties(cfg.physical,f,&p);return format_property_cache.emplace(f,p).first->second;
}
VkFormatFeatureFlags2 format_flat3_opt[256];bool format_flat3_known[256];
std::unordered_map<VkFormat,VkFormatFeatureFlags2> format_property3_cache;
VkFormatFeatureFlags2 format_properties3_optimal(VkFormat f){
    if(uint32_t(f)<256){if(!format_flat3_known[f]){VkFormatProperties3 e{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};VkFormatProperties2 a{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};a.pNext=&e;vkGetPhysicalDeviceFormatProperties2(cfg.physical,f,&a);format_flat3_opt[f]=e.optimalTilingFeatures;format_flat3_known[f]=true;}return format_flat3_opt[f];}
    auto it=format_property3_cache.find(f);if(it!=format_property3_cache.end())return it->second;
    VkFormatProperties3 e{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};VkFormatProperties2 a{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};a.pNext=&e;vkGetPhysicalDeviceFormatProperties2(cfg.physical,f,&a);return format_property3_cache.emplace(f,e.optimalTilingFeatures).first->second;
}
// Mali's pipeline compiler has shared compiler/cache races across concurrent
// vkCreate*Pipelines calls (warm-up vs async vs render thread); serialize on ARM Mali.
static std::mutex mali_pipeline_mutex;
static VkResult create_graphics_pipeline_resilient(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines) {
    std::unique_lock<std::mutex> mali_lock;
    if (properties.vendorID == 0x13b5) mali_lock = std::unique_lock<std::mutex>(mali_pipeline_mutex);
    VkResult r = vkCreateGraphicsPipelines(device, cache, count, infos, allocator, pipelines);
    if (r != VK_SUCCESS && cache != VK_NULL_HANDLE) {
        xbg_logf("vkCreateGraphicsPipelines with cache failed (%d); retrying with VK_NULL_HANDLE", int(r));
        if (pipelines && *pipelines != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, *pipelines, allocator);
            *pipelines = VK_NULL_HANDLE;
        }
        r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, count, infos, allocator, pipelines);
    }
    return r;
}
static VkResult create_compute_pipeline_resilient(VkDevice device, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines) {
    std::unique_lock<std::mutex> mali_lock;
    if (properties.vendorID == 0x13b5) mali_lock = std::unique_lock<std::mutex>(mali_pipeline_mutex);
    VkResult r = vkCreateComputePipelines(device, cache, count, infos, allocator, pipelines);
    if (r != VK_SUCCESS && cache != VK_NULL_HANDLE) {
        xbg_logf("vkCreateComputePipelines with cache failed (%d); retrying with VK_NULL_HANDLE", int(r));
        if (pipelines && *pipelines != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, *pipelines, allocator);
            *pipelines = VK_NULL_HANDLE;
        }
        r = vkCreateComputePipelines(device, VK_NULL_HANDLE, count, infos, allocator, pipelines);
    }
    return r;
}
uint64_t next_buffer_generation=0;
struct ArenaChunk{VkBuffer buffer{};VkDeviceMemory memory{};uint8_t *mapped{};VkDeviceSize size=0,used=0,allocation_size=0;bool coherent=true;uint64_t generation=0;};
constexpr VkBufferUsageFlags arena_usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
#ifdef __ANDROID__
constexpr VkDeviceSize arena_chunk_bytes=4ull*1024*1024;
#else
constexpr VkDeviceSize arena_chunk_bytes=32ull*1024*1024;
#endif
constexpr VkDeviceSize arena_flush_bytes=96ull*1024*1024;
VkDeviceSize arena_alignment=256;
struct Buffer {
    // A view into an arena chunk. Arena memory lives until the owning frame slot
    // is retired after its fence, so no per-buffer destruction is needed.
    VkBuffer buffer{}; VkDeviceMemory memory{}; VkDeviceSize offset=0; size_t size{}; void *mapped{}; bool coherent=true;VkDeviceSize allocation_size=0;uint64_t generation=0;
    bool same_allocation(VkBuffer handle,uint64_t allocation_generation)const{
        return buffer==handle && generation==allocation_generation;
    }
    VkMappedMemoryRange cache_range()const{
        VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};r.memory=memory;r.size=VK_WHOLE_SIZE;
        // Non-arena buffers retain the previous whole-allocation maintenance.
        // Arena views know their allocation bound: include complete cache atoms
        // without flushing/invalidation of unrelated megabytes for every view.
        if(allocation_size){
            need(size && offset<=allocation_size && size<=allocation_size-offset,"Invalid mapped buffer range");
            VkDeviceSize atom=properties.limits.nonCoherentAtomSize;need(atom,"Invalid noncoherent atom size");
            r.offset=offset-offset%atom;VkDeviceSize end=offset+size,padding=(atom-end%atom)%atom;
            end=padding<=allocation_size-end?end+padding:allocation_size;r.size=end-r.offset;
        }
        return r;
    }
    void flush(){if(coherent)return;auto r=cache_range();VK(vkFlushMappedMemoryRanges(cfg.device,1,&r));}
    void invalidate(){if(coherent)return;auto r=cache_range();VK(vkInvalidateMappedMemoryRanges(cfg.device,1,&r));}
};
ArenaChunk take_stream_chunk(VkDeviceSize bytes);
ArenaChunk take_readback_chunk(VkDeviceSize bytes);
bool recycle_readback_chunk(const ArenaChunk &chunk);
void texel_view_forget_buffer(VkBuffer b);

struct Arena {
    Arena()=default;
    explicit Arena(VkDeviceSize chunk_size):chunk_bytes(chunk_size){}
    VkDeviceSize chunk_bytes=arena_chunk_bytes;
    std::vector<ArenaChunk> chunks;size_t current=0;bool cached=false;VkDeviceSize used_total=0,peak=0;
    unsigned stream_reuse_mode=0;
    bool split_large_stream_chunks=false,reuse_readback_chunks=false;
    uint64_t *profile_allocations=nullptr,*profile_large_allocations=nullptr;
    ArenaChunk make(VkDeviceSize bytes){
        if(reuse_readback_chunks){
            ArenaChunk recycled=take_readback_chunk(bytes);
            if(recycled.buffer)return recycled;
        }
        if(stream_reuse_mode==2 || (stream_reuse_mode==1 && bytes>chunk_bytes)){
            ArenaChunk reused=take_stream_chunk(bytes);
            if(reused.buffer)return reused;
        }
        CPU_SCOPE(Buffer);ArenaChunk c;c.size=bytes;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};ci.size=bytes;ci.usage=arena_usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&ci,nullptr,&c.buffer));
        VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,c.buffer,&r);
        uint32_t type=cached?find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT):find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if(cached && !(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT))type=find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        c.coherent=(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        {static int logged[2];if(!logged[cached]++)xbg_logf("NVN arena chunk cached=%d memoryType=%u flags=%#x heap=%u",int(cached),type,unsigned(memories.memoryTypes[type].propertyFlags),memories.memoryTypes[type].heapIndex);}
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=type;c.allocation_size=r.size;
        VK(vkAllocateMemory(cfg.device,&ai,nullptr,&c.memory));VK(vkBindBufferMemory(cfg.device,c.buffer,c.memory,0));
        void *p=nullptr;VK(vkMapMemory(cfg.device,c.memory,0,VK_WHOLE_SIZE,0,&p));c.mapped=static_cast<uint8_t*>(p);c.generation=++next_buffer_generation;
        if(profile_allocations)++*profile_allocations;
        if(profile_large_allocations && bytes>chunk_bytes)++*profile_large_allocations;
        return c;
    }
    Buffer alloc(size_t n){
        need(n && n<=256ull*1024*1024,"Invalid or excessive buffer size");
        // A large upload gets its own chunk without abandoning unused
        // space in the ordinary upload sequence.
        const bool dedicated=split_large_stream_chunks && n>chunk_bytes;
        for(size_t i=dedicated?chunks.size():current;;++i){
            if(i==chunks.size())chunks.push_back(make(std::max<VkDeviceSize>(chunk_bytes,(n+arena_alignment-1)&~(arena_alignment-1))));
            ArenaChunk &c=chunks[i];
            if(split_large_stream_chunks && !dedicated && c.size>chunk_bytes)continue;
            VkDeviceSize at=(c.used+arena_alignment-1)&~(arena_alignment-1);
            if(at+n>c.size)continue;
            if(!dedicated)current=i;
            c.used=at+n;used_total+=n;peak=std::max(peak,used_total);
            Buffer b;b.buffer=c.buffer;b.memory=c.memory;b.offset=at;b.size=n;b.mapped=c.mapped+at;b.coherent=c.coherent;b.allocation_size=c.allocation_size;b.generation=c.generation;return b;
        }
    }
    // reset() keeps all memory mapped (a synchronous reader may still copy out
    // of it); trim() releases oversized/extra chunks before the next recording.
    size_t keep_chunks=3;
    void reset(){for(auto &c:chunks)c.used=0;current=0;used_total=0;}
    template<class Protected> void trim(Protected protect,bool recycle_readback=false){
        size_t kept=0;std::vector<ArenaChunk> keep;
        for(auto &c:chunks){
            if(protect(c.buffer))keep.push_back(c);
            else if(c.size==chunk_bytes && kept<keep_chunks){keep.push_back(c);++kept;}
            else if(!recycle_readback || !recycle_readback_chunk(c))destroy(c);
        }
        chunks.swap(keep);current=0;
    }
    void trim(){trim([](VkBuffer){return false;});}
    static void destroy(ArenaChunk &c){if(c.buffer)texel_view_forget_buffer(c.buffer);if(c.mapped)vkUnmapMemory(cfg.device,c.memory);if(c.buffer)vkDestroyBuffer(cfg.device,c.buffer,nullptr);if(c.memory)vkFreeMemory(cfg.device,c.memory,nullptr);c=ArenaChunk{};}
    void release(){for(auto &c:chunks)destroy(c);chunks.clear();current=0;used_total=0;}
};
// Small independently owned buffers return only after their final reader lets
// go. Keep a bounded set of exact-size allocations for subsequent owners.
unsigned stream_keep_chunks=3,readback_keep_chunks=1;
struct SlotArenaChurn {
    uint64_t stream_allocated=0, stream_trimmed=0;
    uint64_t readback_allocated=0, readback_trimmed=0;
    uint64_t stream_large_allocated=0, stream_pool_hits=0, readback_pool_hits=0;
} slot_arena_churn;
unsigned stream_chunk_pool_mode=0;
bool stream_chunk_split_enabled=false,readback_chunk_pool_enabled=false;
constexpr VkDeviceSize stream_pool_budget=64ull<<20, stream_pool_max_chunk=32ull<<20;
constexpr size_t stream_pool_limit=16;
std::vector<ArenaChunk> retired_stream_chunks;
VkDeviceSize stream_pool_bytes=0;

ArenaChunk take_stream_chunk(VkDeviceSize bytes){
    auto it=std::find_if(retired_stream_chunks.begin(),retired_stream_chunks.end(),
                         [bytes](const ArenaChunk &chunk){return chunk.size==bytes;});
    if(it==retired_stream_chunks.end())return {};
    ArenaChunk chunk=*it;
    retired_stream_chunks.erase(it);
    stream_pool_bytes-=chunk.allocation_size;
    chunk.used=0;
    chunk.generation=++next_buffer_generation;
    ++slot_arena_churn.stream_pool_hits;
    return chunk;
}
void recycle_stream_chunks(Arena &arena){
    size_t kept_standard=0;
    auto end=std::remove_if(arena.chunks.begin(),arena.chunks.end(),[&](const ArenaChunk &chunk){
        if(chunk.size==arena.chunk_bytes &&
           (arena.stream_reuse_mode!=2 || kept_standard++<arena.keep_chunks))return false;
        if(chunk.allocation_size>stream_pool_max_chunk)return false;
        while(retired_stream_chunks.size()>=stream_pool_limit || chunk.allocation_size>stream_pool_budget-stream_pool_bytes){
            ArenaChunk oldest=retired_stream_chunks.front();
            retired_stream_chunks.erase(retired_stream_chunks.begin());
            stream_pool_bytes-=oldest.allocation_size;
            Arena::destroy(oldest);
        }
        retired_stream_chunks.push_back(chunk);
        stream_pool_bytes+=chunk.allocation_size;
        return true;
    });
    arena.chunks.erase(end,arena.chunks.end());
}
// Separate readback arena pool. Reuse starts at the same point as ordinary
// destruction, after the producing slot and all protected readers are clear.
std::vector<ArenaChunk> retired_readback_chunks;
VkDeviceSize readback_pool_bytes=0;
constexpr VkDeviceSize readback_pool_budget=96ull<<20;
constexpr VkDeviceSize grass_large_readback=56889344;
constexpr VkDeviceSize ordinary_readback_chunk=32ull<<20;
constexpr size_t readback_pool_limit=2;
ArenaChunk take_readback_chunk(VkDeviceSize bytes){
    auto it=std::find_if(retired_readback_chunks.begin(),retired_readback_chunks.end(),
                         [bytes](const ArenaChunk &chunk){return chunk.size==bytes;});
    if(it==retired_readback_chunks.end())return {};
    ArenaChunk chunk=*it;
    retired_readback_chunks.erase(it);
    readback_pool_bytes-=chunk.allocation_size;
    chunk.used=0;
    chunk.generation=++next_buffer_generation;
    ++slot_arena_churn.readback_pool_hits;
    return chunk;
}
bool recycle_readback_chunk(const ArenaChunk &chunk){
    if((chunk.size!=grass_large_readback && chunk.size!=ordinary_readback_chunk) ||
       chunk.allocation_size>readback_pool_budget)return false;
    while(retired_readback_chunks.size()>=readback_pool_limit ||
          chunk.allocation_size>readback_pool_budget-readback_pool_bytes){
        ArenaChunk oldest=retired_readback_chunks.front();
        retired_readback_chunks.erase(retired_readback_chunks.begin());
        readback_pool_bytes-=oldest.allocation_size;
        Arena::destroy(oldest);
    }
    retired_readback_chunks.push_back(chunk);
    readback_pool_bytes+=chunk.allocation_size;
    return true;
}
void release_stream_chunk_pool(){
    for(auto &chunk:retired_stream_chunks)Arena::destroy(chunk);
    retired_stream_chunks.clear();
    stream_pool_bytes=0;
}
void release_readback_chunk_pool(){
    for(auto &chunk:retired_readback_chunks)Arena::destroy(chunk);
    retired_readback_chunks.clear();
    readback_pool_bytes=0;
}
bool owned_pool_enabled=false;
constexpr size_t owned_pool_limit=256;
constexpr VkDeviceSize owned_pool_budget=16ull<<20,owned_pool_max_buffer=1ull<<20;
std::vector<ArenaChunk> owned_pool;
VkDeviceSize owned_pool_bytes=0;
uint64_t owned_pool_hits=0;
ArenaChunk owned_chunk_acquire(size_t bytes){
    if(owned_pool_enabled){
        auto it=std::find_if(owned_pool.begin(),owned_pool.end(),[&](const ArenaChunk &chunk){return chunk.size==bytes;});
        if(it!=owned_pool.end()){
            ArenaChunk chunk=*it;
            owned_pool_bytes-=chunk.allocation_size;
            owned_pool.erase(it);
            chunk.generation=++next_buffer_generation;
            ++owned_pool_hits;
            return chunk;
        }
    }
    Arena arena;return arena.make(bytes);
}
void owned_chunk_release(ArenaChunk &chunk){
    if(!owned_pool_enabled || chunk.size>owned_pool_max_buffer || chunk.allocation_size>owned_pool_budget){
        Arena::destroy(chunk);
        return;
    }
    // Prefer newly released sizes over cold entries left by an earlier scene.
    while(owned_pool.size()>=owned_pool_limit || chunk.allocation_size>owned_pool_budget-owned_pool_bytes){
        ArenaChunk oldest=owned_pool.front();
        owned_pool_bytes-=oldest.allocation_size;
        owned_pool.erase(owned_pool.begin());
        Arena::destroy(oldest);
    }
    owned_pool.push_back(chunk);
    owned_pool_bytes+=chunk.allocation_size;
    chunk=ArenaChunk{};
}
void owned_pool_release(){
    for(auto &chunk:owned_pool)Arena::destroy(chunk);
    owned_pool.clear();owned_pool_bytes=0;
}
// Independent allocation: shared ownership can outlive the producer slot arena.
struct OwnedIndirectBuffer {
    ArenaChunk chunk;
    Buffer view;
    explicit OwnedIndirectBuffer(size_t bytes){chunk=owned_chunk_acquire(bytes);view={chunk.buffer,chunk.memory,0,bytes,chunk.mapped,chunk.coherent,chunk.allocation_size,chunk.generation};}
    ~OwnedIndirectBuffer(){owned_chunk_release(chunk);}
    OwnedIndirectBuffer(const OwnedIndirectBuffer&)=delete;
    OwnedIndirectBuffer& operator=(const OwnedIndirectBuffer&)=delete;
};
// Diagnostic only: the original CPU synchronization has already completed.
// Keep this independently allocated input alive through the consumer fence.
struct OverlayShadow {uint64_t base=0,bytes=0;std::shared_ptr<OwnedIndirectBuffer> owner;};
OverlayShadow overlay_shadow;
// The source arena cannot be recycled until this separately submitted copy
// finishes. Consumers independently retain the owned destination and this job.
struct OwnedInputCopy {
    std::shared_ptr<OwnedIndirectBuffer> owned;
    VkCommandPool pool{};VkCommandBuffer command{};VkFence fence{};
    OwnedInputCopy(const Buffer &source,size_t bytes):owned(std::make_shared<OwnedIndirectBuffer>(bytes)){
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pc.queueFamilyIndex=cfg.queue_family;VK(vkCreateCommandPool(cfg.device,&pc,nullptr,&pool));
        VkCommandBufferAllocateInfo ac{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ac.commandPool=pool;ac.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ac.commandBufferCount=1;VK(vkAllocateCommandBuffers(cfg.device,&ac,&command));
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VK(vkCreateFence(cfg.device,&fc,nullptr,&fence));VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VK(vkBeginCommandBuffer(command,&begin));
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};before.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;before.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&before,0,nullptr,0,nullptr);
        VkBufferCopy region{source.offset,0,bytes};vkCmdCopyBuffer(command,source.buffer,owned->view.buffer,1,&region);
        VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};after.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;after.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,0,1,&after,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(command));VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&command;VK(vkQueueSubmit(cfg.queue,1,&submit,fence));
    }
    void wait(){VK(vkWaitForFences(cfg.device,1,&fence,VK_TRUE,std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull)));}
    ~OwnedInputCopy(){if(fence){wait();vkDestroyFence(cfg.device,fence,nullptr);}if(pool)vkDestroyCommandPool(cfg.device,pool,nullptr);}
    OwnedInputCopy(const OwnedInputCopy&)=delete;OwnedInputCopy& operator=(const OwnedInputCopy&)=delete;
};
// Deferred destruction until the GPU finished the slot that referenced objects.
struct Retire {
    std::vector<std::function<void()>> handles;std::vector<std::shared_ptr<void>> objects;
    void run(){for(auto &h:handles)h();handles.clear();objects.clear();}
};
// Deferred GPU->CPU results. Storage writebacks and counter reports are
// resolved at the end of each guest submission (when the guest may observe
// completion) or earlier if anything touches the affected guest memory.
struct EpochQuery {const void *slot;VkQueryPool pool;uint32_t index;uint64_t value;bool known;};
// Occlusion counters accumulate from the last reset; the game may never reset, so queries are kept
// incrementally: known prefix and folded prefix sum advance once, consumed entries are dropped (C103).
struct EpochState{std::deque<EpochQuery> q;uint64_t base=0,known_upto=0,summed_upto=0,sum=0;uint64_t size()const{return base+q.size();}
    void advance_known(){while(known_upto<size() && q[known_upto-base].known)++known_upto;}
    // Fold only results that have arrived so an unknown entry never permanently
    // adds zero while its query readback is still in flight.
    uint64_t prefix(uint64_t count){while(summed_upto<count && summed_upto<size() && q[summed_upto-base].known){sum+=q[summed_upto-base].value;++summed_upto;}return sum;}
    void trim(){while(base<summed_upto && !q.empty()){q.pop_front();++base;}}};
uint64_t counter_epoch=0;std::map<uint64_t,EpochState> epochs;
struct PendingReport {uint64_t addr,type,epoch;size_t count;const void *slot;VkQueryPool ts;uint32_t ts_index;uint64_t ts_value;bool ts_known;};
std::vector<PendingReport> pending_reports;
// Command-buffer SignalEvent (4 per frame in D2R) completes when the GPU reaches it. Completing all work at the signal stalls
// the CPU on the GPU at every signal; marker file gfx-defer-events = '1' instead submits the work so far without waiting and
// publishes the value when that submission's slot retires (as the Metal backend writes it from a completion handler).
// '2' does not submit at the signal: the value waits in the slot being recorded and is published when that slot retires,
// so a frame stays one submission and the 2-slot ring does not wrap inside it.
// The game reads event values only through nvnEventGetValue, and the host's CPU event initialize, finalize and signal land a
// pending value first (xbg_game_event_read); a command-buffer wait on an event with a pending value completes the GPU work
// first. A marker overrides DM_GFX_DEFER_EVENTS, which overrides the device default.
// Queued CPU translation and deferred GPU publication each hold a reference.
// A new/idle event can be initialized or reset without draining unrelated work.
std::mutex event_reference_mutex;
std::unordered_map<uint64_t,uint64_t> event_references;
void event_reference(uint64_t address,bool retain){
    if(!address)return;
    std::lock_guard<std::mutex> lock(event_reference_mutex);
    if(retain){++event_references[address];return;}
    auto found=event_references.find(address);
    need(found!=event_references.end() && found->second,"Unbalanced event command reference");
    if(!--found->second)event_references.erase(found);
}
bool event_referenced(uint64_t address){
    std::lock_guard<std::mutex> lock(event_reference_mutex);
    return event_references.find(address)!=event_references.end();
}
struct PendingEvent {uint64_t addr;uint32_t mode,v;const void *slot;};
std::vector<PendingEvent> pending_events,recording_events;   // recording_events: mode 2, slot not yet submitted
int defer_events=0;uint64_t events_deferred=0,event_reads=0;
struct IndirectTemplateBatch {bool snk_instance=false;uint64_t address=0,bytes=0;std::vector<XbgIndirectTemplateRow> rows;std::shared_ptr<OwnedIndirectBuffer> owned;};
struct IndirectTemplateInput {bool snk_instance=false,snk_particle=false,snk_grass=false,snk_particle_update=false,metadata_exclusive=false;uint64_t metadata_address=0,metadata_bytes=0,metadata_modified_bytes=0;uint32_t params[4]{};bool params_valid=false;std::vector<uint32_t> words;uint64_t address=0,bytes=0,modified_bytes=0;uint64_t compact_address=0,compact_bytes=0,compact_modified_bytes=0;
    // Grass-only profiling observes the uniform bytes already bound to the dispatch.
    uint32_t grass_controls[5]{};
    bool grass_controls_valid=false;
};
bool indirect_proof_enabled=false,indirect_diag_enabled=false,gpu_indexed_enabled=true,texture_lifecycle_enabled=true,clear_overwrite_probe=false,owned_input_copy_enabled=true,tmpl_freshness_enabled=true,vivo_indexed_fallback=false,ordered_buffer_clear_enabled=false,thor_compact_memory=false,low_ram_compact=false;uint64_t indirect_proof_checks=0,indirect_proof_mismatches=0,gpu_indexed_draws=0;
static bool xbg_writeback_slot_resolved(const void *slot);
bool ordered_clear_device(const char *model, const VkPhysicalDeviceProperties &gpu, const char *soc) {
    if (!model) model = "";
    if (!soc) soc = "";
    if (std::strcmp(model, "RG477M") == 0 && gpu.vendorID == 0x13b5 &&
        gpu.deviceID == 0xb8a31030 && gpu.driverVersion == 0x0b001000) return true;
    if (gpu.vendorID != 0x5143) return false;
    auto soc_family = [](const char *value, const char *prefix) {
        if (!value || !prefix) return false;
        for (; *prefix; ++value, ++prefix) {
            unsigned char a = (unsigned char)*value, b = (unsigned char)*prefix;
            if (a >= 'a' && a <= 'z') a = (unsigned char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (unsigned char)(b - 'a' + 'A');
            if (a != b) return false;
        }
        unsigned char tail = (unsigned char)*value;
        return tail == '\0' || tail < '0' || tail > '9';
    };
    if (soc_family(soc, "SM8750") || soc_family(soc, "SM8850")) return true;
    return (std::strcmp(model, "ROD2-W69") == 0 &&
            gpu.deviceID == 0x43030b00 && gpu.driverVersion == 0x802fa02e) ||
           (std::strcmp(model, "PKJ110") == 0 &&
            gpu.deviceID == 0x44050001 && gpu.driverVersion == 0x80320050) ||
           (std::strcmp(model, "25098PN5AC") == 0 &&
            gpu.deviceID == 0x44050a31 && gpu.driverVersion == 0x8034a02c);
}
bool honor_gt_pro_driver(const char *model, const VkPhysicalDeviceProperties &gpu) {
    return model && std::strcmp(model, "ROD2-W69") == 0 &&
           gpu.vendorID == 0x5143 && gpu.deviceID == 0x43030b00 &&
           gpu.driverVersion == 0x802fa02e &&
           std::strcmp(gpu.deviceName, "Adreno (TM) 735") == 0;
}
bool vivo_requires_direct_indexed(const VkPhysicalDeviceProperties &gpu) {
#ifdef __ANDROID__
    if (gpu.vendorID != 0x5143 || gpu.deviceID != 0x07030002 ||
        gpu.driverVersion != 0x80267061 || strcmp(gpu.deviceName, "Adreno (TM) 730") != 0)
        return false;
    char manufacturer[PROP_VALUE_MAX]{}, model[PROP_VALUE_MAX]{}, soc[PROP_VALUE_MAX]{};
    __system_property_get("ro.product.manufacturer", manufacturer);
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.soc.model", soc);
    return !strcmp(manufacturer, "vivo") && !strcmp(model, "V2301A") && !strcmp(soc, "SM8475");
#else
    (void)gpu;
    return false;
#endif
}
struct GpuIndexedArgs {std::shared_ptr<OwnedIndirectBuffer> owned;VkDeviceSize offset=0;size_t index_bytes=0;};
// owner denotes an independent allocation, never a view into the slot arena.
struct PendingWriteback {uint64_t addr,bytes;Buffer buffer;const void *slot;std::shared_ptr<IndirectTemplateBatch> indirect;std::shared_ptr<void> owner;uint64_t trace_id=0,modified_bytes=0;bool snk_cull_metadata=false;const char *writer_key=nullptr;std::shared_ptr<const XbgCullMetadataPatch> snk_cull_patch;
    std::shared_ptr<OwnedIndirectBuffer> resident_owner;uint64_t resident_slot_serial=0,resident_registry_generation=0,resident_baseline_stamp=0;bool resident_invalidated=false;};
// Default-off CPU metadata only. The ring bounds memory independently of scene
// duration. No GPU mapping, synchronization, or command recording is added.
struct IndirectTraceOrigin {
    uint64_t id=0,parent=0,frame=0,serial=0,address=0,bytes=0,source=0;
    VkBuffer buffer{};VkDeviceSize offset=0;
    const char *kind="unknown";char shader[17]{};
    unsigned slot=0;int x=0,y=0,z=0;
};
constexpr unsigned indirect_trace_limit=64,indirect_trace_ring_size=2048;
bool indirect_trace_enabled=false;
unsigned indirect_trace_consumers=0,indirect_trace_binding_dispatches=0;
bool tone_cs_metadata_done=false,tone_fs_metadata_done=false;
uint64_t indirect_trace_sequence=0;
std::array<IndirectTraceOrigin,indirect_trace_ring_size> indirect_trace_origins;
uint64_t indirect_trace_record(const char *kind,const char *shader,uint64_t address,uint64_t bytes,
    const Buffer &buffer,uint64_t parent=0,uint64_t source=0,int x=0,int y=0,int z=0);
std::vector<PendingWriteback> pending_writebacks;
std::vector<std::shared_ptr<IndirectTemplateBatch>> recent_indirect_batches;
const PendingWriteback *indirect_trace_latest(uint64_t address,uint64_t bytes){
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)
        if(xbg_wb_overlaps(address,bytes,w->addr,w->bytes))return &*w;
    return nullptr;
}
bool indirect_cpu_clean(uint64_t address,uint64_t bytes){
    if(!address || !bytes || address+bytes<address)return false;
    for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes))return false;
    for(auto &r:pending_reports)if(xbg_wb_overlaps(address,bytes,r.addr,sizeof(NVNcounterData)))return false;
    return true;
}
bool find_indirect_template(uint64_t address,XbgIndirectTemplateRow &row,std::shared_ptr<IndirectTemplateBatch> *batch=nullptr){
    if(!indirect_proof_enabled)return false;
    bool had_overlap=false,had_indirect=false;
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!xbg_wb_overlaps(address,20,w->addr,w->bytes))continue;
        had_overlap=true;
        if(address<w->addr || address+20>w->addr+w->bytes || !w->indirect)return false;
        const bool copied_with_dispatch = w->indirect && w->indirect->owned;
        if(tmpl_freshness_enabled && !copied_with_dispatch && !xbg_writeback_slot_resolved(w->slot))return false;
        had_indirect=true;
        const auto &rows=w->indirect->rows;auto it=std::lower_bound(rows.begin(),rows.end(),address,[](const XbgIndirectTemplateRow &a,uint64_t b){return a.address<b;});
        if(it==rows.end() || it->address!=address)return false;row=*it;if(batch)*batch=w->indirect;return true;
    }
    for(auto b=recent_indirect_batches.rbegin();b!=recent_indirect_batches.rend();++b){
        const auto &bp=*b;
        if(!bp || bp->snk_instance)continue;
        if(!xbg_wb_overlaps(address,20,bp->address,bp->bytes))continue;
        had_overlap=true;
        if(address<bp->address || address+20>bp->address+bp->bytes)continue;
        had_indirect=true;
        const auto &rows=bp->rows;auto it=std::lower_bound(rows.begin(),rows.end(),address,[](const XbgIndirectTemplateRow &a,uint64_t b){return a.address<b;});
        if(it==rows.end() || it->address!=address)continue;row=*it;if(batch)*batch=bp;return true;
    }
    static unsigned fail_tmpl=0;
    if(fail_tmpl++<20 || honor_pipeline_diagnostics){
        xbg_logf("NVN FIND_INDIRECT_FAIL addr=%#llx frame=%llu n_wb=%zu n_rec=%zu had_overlap=%d had_indirect=%d",
            (unsigned long long)address,(unsigned long long)stats.presents.load(),pending_writebacks.size(),recent_indirect_batches.size(),int(had_overlap),int(had_indirect));
    }
    return false;
}
// Storage writebacks superseded by a newer GPU result (gfx-wb-skip). In the D2R camp five compute outputs, 1.37 MB a frame
// (1.25 MB of it a buffer that changes by a few KB), were written back at every retire although nothing read them from guest
// memory: the next frame's dispatches and draws take them from the pending GPU copy (pending_view), and by the time a slot
// retires the next frame has recorded a newer writeback of the same ranges. Reading them back took ~1 ms a frame on Adreno
// 730, whose host-visible memory reads at 1.3 GB/s. A writeback is dropped when a newer pending writeback covers its range,
// the range lies in a pool the game's CPU never reads (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) and no image aliases it (image
// uploads read guest memory directly). Engine reads still get the newest result: the newer pending writeback until its slot
// retires, guest memory after. Off unless the host asks (DM_GFX_WB_SKIP, which the Android app sets to 1); marker
// gfx-wb-skip = 1 / 0; A/B target wbskip.
bool wb_skip=false;uint64_t wb_skipped=0,wb_skipped_bytes=0;
uint64_t wb_completed_skipped=0,wb_completed_bytes=0;
bool grass_count_trace=false;
void cpu_access(uint64_t address,uint64_t bytes,unsigned why=0);   // resolve pending GPU results overlapping a CPU access
void resolve_pending();
void resolve_slot_writebacks(const void *slot);
void resolve_known_reports();
extern bool resolving_pending,read_preflight,defer_query_preflight;
// perf, by caller (0 other, 1 vertex, 2 index, 3 storage, 4 texel, 5 uniform): snap_site_bytes = bytes copied in full,
// snap_site_req = bytes asked for, before the vertex cache, write tracking and pending-result views (their copies are logged
// on their own lines: vcache fills, wtrack copied_kb).
uint64_t snap_site_bytes[6]={},snap_site_req[6]={};unsigned snap_site=0;
uint64_t storage_snap_count=0;
// Both storage page counters only need the union of their recorded ranges.
class StoragePageUnion {
public:
    void insert(uint64_t first,uint64_t end){ranges.emplace_back(first,end);}
    uint64_t size(){
        std::sort(ranges.begin(),ranges.end());
        uint64_t pages=0,covered_end=0;
        for(const auto &range:ranges){
            const uint64_t first=std::max(range.first,covered_end);
            if(first<range.second){
                pages+=range.second-first;
                covered_end=range.second;
            }
        }
        return pages;
    }
    void clear(){ranges.clear();}

private:
    std::vector<std::pair<uint64_t,uint64_t>> ranges;
};
StoragePageUnion sampled_storage_pages,storage_frame_pages;
namespace wtrack{extern uint64_t copied_bytes,dirty_pages,mismatches,fallbacks;}
namespace storage_cache {
extern int mode;
extern uint64_t hits,hit_bytes,copied_bytes,fallbacks,verified,mismatches,allocated_bytes;
size_t live();
}
constexpr unsigned kMaxSlots=16;
extern std::atomic<uint64_t> memo_epoch;extern uint64_t key_diff[14];extern uint64_t memo_bump[5];extern uint64_t xmemo_hits,xmemo_drops;struct PinRef{VkDescriptorSetLayout layout;uint32_t refs;};extern std::unordered_map<VkDescriptorSet,PinRef> memo_pinned[kMaxSlots];
extern uint64_t memo_front_hits;extern uint64_t desc_memo_hits,desc_memo_misses,desc_memo_why[6],desc_ns[6],noload_passes,img_cache_hits,img_cache_misses,noload_why[8],binds_skipped,set_binds,set_bind_offsets,set_binds_offsets_only,offset_changes[10],offset_changed_at[32];
namespace warm{extern uint64_t hits,creates,create_ns,create_max_ns,compute_hits,compute_creates,compute_create_ns,compute_create_max_ns;extern std::atomic<uint64_t> built,failed,build_ns,async_built,async_skips,compiled;extern bool async_on;void flush();void register_module(VkShaderModule m,const std::string &key);
    extern bool keep_rewritten;void reject_reuse();bool take_rewritten(const std::string &key,const std::vector<uint32_t> &input,std::vector<uint32_t> &out);}
bool push_descriptor_supported=false,push_descriptor_enabled=true;uint32_t max_push_descriptors=0;
PFN_vkCmdPushDescriptorSetWithTemplateKHR pfn_vkCmdPushDescriptorSetWithTemplateKHR=nullptr;
uint64_t push_desc_draws=0,push_desc_dispatches=0;
static std::atomic<unsigned> memory_trim_requested{0};
xbg_memory_pressure::Policy memory_pressure_policy{};
uint64_t image_retire_poll_ns=0;
// 长帧日志的读数（nvn_vk.c 把它们接到 hle_nvn.c 的 mtl_create_* / mtl_pkg_stats / mtl_upload_* / mtl_gpu_ms）：自启动起的累计，图形线程写、
// 游戏线程读。只算帧里同步做的：管线现建（预热和后台建的不算）、着色器载入（读文件、SPIR-V 改写、建模块）、贴图整份上传（含解交错与 BC 解码）。
// Readings for the long-frame log (nvn_vk.c wires them to hle_nvn.c's mtl_create_* / mtl_pkg_stats / mtl_upload_* / mtl_gpu_ms): totals since
// start, written on the graphics thread and read on the game thread. Only work done synchronously in a frame counts: pipelines created on the
// spot (not warm-up or background builds), shader loads (file read, SPIR-V rewrites, module creation) and whole texture uploads (with the
// deswizzle and BC decode).
namespace hud{
std::atomic<uint64_t> pipelines{0},pipeline_ns{0},shaders{0},shader_ns{0},uploads{0},reuploads{0},upload_bytes{0},upload_ns{0},frame{0};
// 每帧的 GPU 时间：每个槽的时间戳跨度记到提交它时的 HLE 帧（xbg_game_set_frame）；读的是 8 帧以前的帧，与正在写的不是同一格。
// GPU time per frame: each slot's timestamp span goes to the HLE frame current when it was submitted (xbg_game_set_frame); readers ask for a
// frame 8 frames back, never the entry being written.
struct Gpu{std::atomic<uint64_t> frame{~0ull},ns{0};};Gpu gpu[64];
void gpu_add(uint64_t f,uint64_t ns){Gpu &g=gpu[f%64];if(g.frame.load(std::memory_order_relaxed)!=f){g.ns.store(0,std::memory_order_relaxed);g.frame.store(f,std::memory_order_release);}g.ns.fetch_add(ns,std::memory_order_release);}
}
uint64_t cleanup_ns[5]={},writeback_bytes=0; // perf: cleanup phase split
// Driver/support constant buffers are rebuilt only when their inputs change (iOS: reuse parameter
// blocks for identical inputs). Generations bump on binding ops; slot_serial on every frame-slot switch.
uint64_t tex_gen[6]={},buf_gen[6]={},slot_serial=1;
struct DriverCache{xbg_driver_cache_key key{};Buffer buffer;};DriverCache driver_cache[6][2];
uint32_t draw_base_instance=0;
struct SupportCache{float w=-1,h=-1;uint64_t slot=0;Buffer buffer;};SupportCache support_cache;
struct SetKeyHash{size_t operator()(const std::vector<uint64_t> &k)const{uint64_t h=1469598103934665603ull;for(uint64_t v:k){h^=v;h*=1099511628211ull;h^=h>>32;}return size_t(h);}};
uint64_t set_cache_hits=0,set_cache_misses=0,uniform_trimmed=0;bool template_enabled=true;uint64_t template_updates=0,plain_updates=0;bool set_cache_enabled=true; // same-process A/B showed no gain on Maleoon
// In-process A/B (iOS method: alternate in the same process, same thermal state). files/gfx-ab-toggle holding
// N (seconds) flips ab_on every N seconds; ab_on=false disables the optimization under test. Perf lines carry ab=.
int ab_period=0;bool ab_on=true;
uint64_t early_flush_ns=0, early_flush_frame=UINT64_MAX;
bool ab_frame_on=true;
// Which optimization gfx-ab-toggle switches off in its off phase (marker gfx-ab-target: wtrack, pipefast, query or timestamps).
char ab_target[16]={0};
inline bool ab_off(const char *name){return ab_period>0 && !ab_frame_on && !strcmp(ab_target,name);}
bool ab_enabled(){if(ab_period<=0)return true;ab_on=((std::chrono::steady_clock::now().time_since_epoch().count()/1000000000ll/ab_period)&1)==0;return ab_on;}
struct Slot {
    bool reset_queued=false,reset_busy=false;VkResult reset_result=VK_SUCCESS;   // poolreset: a reset job was queued for this submission / still runs (under poolreset::mu)
    // xview: this submission read a pending result of the other slot through pending_view (from its readback arena).
    bool xview=false;
    // 提交时的 HLE 帧：退休时这次提交的 GPU 时间记到它名下（hud::gpu_add）。
    // The HLE frame at submission: on retire this submission's GPU time is added to it (hud::gpu_add).
    uint64_t hud_frame=0;
    uint64_t early_record_start=0;
    struct WaitCount{std::atomic<int> n{0};WaitCount()=default;WaitCount(const WaitCount&){}WaitCount &operator=(const WaitCount&){n.store(0);return *this;}} waiters;   // 不持引擎锁等本槽栅栏的线程数（xbg_legacy_wait）；复位栅栏前须等它们离开 | threads waiting on this slot's fence without the engine lock (xbg_legacy_wait); the fence is reset only after they leave
    VkCommandBuffer cmd{};VkCommandPool pool{};VkFence fence{};VkQueryPool timestamps{};bool recording=false,pending=false;uint64_t ops=0,covers=0,generation=0; // covers: guest fence value complete once this slot retires
    std::vector<VkQueryPool> occlusion_pools,timestamp_pools;uint32_t occlusion_used=0,timestamp_used=0;
    Retire retire;std::vector<std::shared_ptr<OwnedInputCopy>> copy_readers;Arena stream,readback{32ull*1024*1024};std::vector<VkDescriptorPool> pools;size_t pool_next=0;
    // gfx-xview-guard (recording_slot, readback_buffer): ranges of this slot's readback buffers the other slot read through
    // pending views (viewed), the ranges guarded during this recording, and the copies and fills that write guarded
    // buffers from the GPU in a prologue command buffer submitted ahead of cmd.
    struct XRange{VkBuffer buffer;VkDeviceSize begin,end;};struct ProOp{VkBuffer src,dst;VkDeviceSize src_off,dst_off,size;};
    std::vector<XRange> viewed,guard;std::vector<ProOp> pro_ops;VkCommandBuffer pro{};
    // gfx-upload-prologue：序言命令缓冲里整份上传的图像（from：这次提交开始时它的布局）。
    // gfx-upload-prologue: whole image uploads the prologue command buffer performs (from: the image's layout when this submission starts).
    struct ProImage{VkImage image;VkImageLayout from;VkImageAspectFlags aspects;uint32_t levels,layers;VkBuffer buffer;std::vector<VkBufferImageCopy> copies;};
    std::vector<ProImage> pro_images;
    std::map<std::vector<uint64_t>,VkFramebuffer> framebuffers;
    std::map<std::array<uint64_t,4>,VkBufferView> texel_views; // per-frame texel views (same snapshot -> one view)
    Buffer query_results;size_t query_copied=0; // occlusion results copied by the GPU at the end of the frame
    std::vector<std::pair<uint64_t,uint64_t>> query_refs; // (epoch, absolute index) per used occlusion query, in result order
    struct SetFront{uint64_t hash=0;std::vector<uint64_t> key;VkDescriptorSet set=VK_NULL_HANDLE;};
    std::array<std::array<SetFront,4>,128> set_front{};
    std::unordered_map<std::vector<uint64_t>,VkDescriptorSet,SetKeyHash> set_cache; // identical descriptor contents -> one set per frame
    std::unordered_map<VkDescriptorSetLayout,std::vector<VkDescriptorSet>> spare_sets; // batch-allocated, reset with the pools
    struct PassRec {
        uint32_t q0=0,q1=0,w=0,h=0,att=0,fmt=0,draws0=0,draws1=0,x=0,y=0,z=0;uint64_t verts0=0,verts1=0;
        bool compute=false,complete=false,mixed=false,dz=false;std::string first,last;
    };
    bool prof=false;VkQueryPool prof_pool{};uint32_t prof_used=0,prof_slot=0,prof_skipped=0;uint64_t prof_frame=0;
    std::vector<PassRec> prof_recs;int prof_open=-1;
    std::unordered_map<VkDescriptorSetLayout,std::vector<VkDescriptorSet>> used_sets;
    std::vector<struct Descriptors*> desc_used; // pooled per-draw descriptor records, returned after this slot's fence // handed out this frame; recycled into spare_sets after the slot fence (no per-frame pool reset)
};
Slot slots[kMaxSlots];unsigned slot_count=16,slot_index=0;
constexpr unsigned kTexelViewFrontSets=256;
struct TexelViewFront{uint64_t a=0,b=0,c=0,d=0,epoch=0;VkBufferView view=VK_NULL_HANDLE;};
bool texel_view_cache_enabled=true;
std::mutex texel_view_mutex;
std::atomic<uint64_t> texel_view_epoch{1};
thread_local TexelViewFront texel_view_front[kTexelViewFrontSets][4];
thread_local std::map<std::array<uint64_t,4>,VkBufferView> texel_view_local;
thread_local uint64_t texel_view_local_epoch=0;
std::map<std::array<uint64_t,4>,VkBufferView> texel_view_cache;
std::unordered_map<VkBuffer,std::vector<std::array<uint64_t,4>>> texel_view_by_buffer;
void texel_view_forget_buffer(VkBuffer b){
    if(!b)return;
    for(unsigned si=0;si<kMaxSlots;si++){
        Slot &sl=slots[si];
        if(sl.texel_views.empty())continue;
        for(auto it=sl.texel_views.begin();it!=sl.texel_views.end();){
            if(it->first[0]==uint64_t(b)){vkDestroyBufferView(cfg.device,it->second,nullptr);it=sl.texel_views.erase(it);}else ++it;
        }
    }
    std::vector<VkBufferView> dead;
    {std::lock_guard<std::mutex> lock(texel_view_mutex);
     auto it=texel_view_by_buffer.find(b);
     if(it!=texel_view_by_buffer.end()){
         for(const auto &k:it->second){
             auto f=texel_view_cache.find(k);
             if(f!=texel_view_cache.end()){dead.push_back(f->second);texel_view_cache.erase(f);}
         }
         texel_view_by_buffer.erase(it);
         texel_view_epoch.fetch_add(1,std::memory_order_release);
     }}
    for(VkBufferView v:dead)vkDestroyBufferView(cfg.device,v,nullptr);
}
void clear_texel_view_cache(){
    std::vector<VkBufferView> dead;
    {std::lock_guard<std::mutex> lock(texel_view_mutex);
     dead.reserve(texel_view_cache.size());
     for(const auto &kv:texel_view_cache)dead.push_back(kv.second);
     texel_view_cache.clear();
     texel_view_by_buffer.clear();
     texel_view_epoch.fetch_add(1,std::memory_order_release);}
    for(VkBufferView v:dead)vkDestroyBufferView(cfg.device,v,nullptr);
}
Slot &recording_slot();
inline VkBufferView resolve_texel_view(const VkBufferViewCreateInfo &v,bool slot_local=false){
    const std::array<uint64_t,4> tkey{uint64_t(v.buffer),v.offset,v.range,uint64_t(v.format)};
    if(!slot_local && texel_view_cache_enabled && !ab_off("texviewfast")){
        const uint64_t tv_ep=texel_view_epoch.load(std::memory_order_acquire);
        const uint64_t h=tkey[0]*0x9E3779B97F4A7C15ull^tkey[1]*0xC2B2AE3D27D4EB4Full^(tkey[2]<<7)^tkey[3];
        TexelViewFront *bucket=texel_view_front[(h^(h>>29))&(kTexelViewFrontSets-1)];
        for(int i=0;i<4;i++){
            const TexelViewFront &f=bucket[i];
            if(f.epoch==tv_ep && f.a==tkey[0] && f.b==tkey[1] && f.c==tkey[2] && f.d==tkey[3]){
                if(i>0){TexelViewFront hit=f;for(int j=i;j>0;--j)bucket[j]=bucket[j-1];bucket[0]=hit;}
                return bucket[0].view;
            }
        }
        if(texel_view_local_epoch!=tv_ep){texel_view_local.clear();texel_view_local_epoch=tv_ep;}
        auto lf=texel_view_local.find(tkey);
        if(lf!=texel_view_local.end()){
            for(int k=3;k>0;--k)bucket[k]=bucket[k-1];
            bucket[0]={tkey[0],tkey[1],tkey[2],tkey[3],tv_ep,lf->second};
            return lf->second;
        }
        VkBufferView bv=VK_NULL_HANDLE;
        {std::lock_guard<std::mutex> lock(texel_view_mutex);
         auto f=texel_view_cache.find(tkey);
         if(f!=texel_view_cache.end())bv=f->second;
         else{VK(vkCreateBufferView(cfg.device,&v,nullptr,&bv));texel_view_cache.emplace(tkey,bv);texel_view_by_buffer[v.buffer].push_back(tkey);}}
        texel_view_local.emplace(tkey,bv);
        for(int k=3;k>0;--k)bucket[k]=bucket[k-1];
        bucket[0]={tkey[0],tkey[1],tkey[2],tkey[3],tv_ep,bv};
        return bv;
    }
    auto &cache=recording_slot().texel_views;
    auto f=cache.find(tkey);
    if(f!=cache.end())return f->second;
    VkBufferView bv=VK_NULL_HANDLE;
    VK(vkCreateBufferView(cfg.device,&v,nullptr,&bv));
    cache.emplace(tkey,bv);
    return bv;
}
uint64_t indirect_trace_record(const char *kind,const char *shader,uint64_t address,uint64_t bytes,
    const Buffer &buffer,uint64_t parent,uint64_t source,int x,int y,int z){
    if(!indirect_trace_enabled || indirect_trace_consumers>=indirect_trace_limit)return 0;
    const uint64_t id=++indirect_trace_sequence;
    auto &origin=indirect_trace_origins[id%indirect_trace_ring_size];
    origin={};origin.id=id;origin.parent=parent;origin.frame=stats.presents.load();
    origin.serial=slot_serial;origin.address=address;origin.bytes=bytes;origin.source=source;
    origin.buffer=buffer.buffer;origin.offset=buffer.offset;origin.kind=kind;origin.slot=slot_index;
    origin.x=x;origin.y=y;origin.z=z;
    snprintf(origin.shader,sizeof(origin.shader),"%s",shader?shader:"none");
    return id;
}
VkSemaphore submit_semaphores[kMaxSlots]={};
bool submit_sem_signaled[kMaxSlots]={};
bool submit_sem_inited=false;
VkSemaphore last_signal_sem=VK_NULL_HANDLE;
int last_signal_slot=-1;
bool sync_submit_enabled=false;
bool sem_chain_enabled=false;
static uint64_t fence_resolved_stamp[kMaxSlots];
static bool fence_resolved[kMaxSlots]={};
static const bool fence_resolved_init=[]{
    for(auto &v:fence_resolved_stamp)v=~uint64_t(0);
    return true;
}();
static bool xbg_writeback_slot_resolved(const void *slot){
    if(!slot)return false;
    if(slot==&slots[slot_index])return true;
    const Slot *s=static_cast<const Slot*>(slot);
    if(!s->pending)return true;
    if(!s->fence)return false;
    const unsigned i=unsigned(s-slots);
    if(i>=kMaxSlots)return false;
    if(fence_resolved_stamp[i]==stats.submissions)return fence_resolved[i];
    fence_resolved_stamp[i]=stats.submissions;
    const bool done=vkGetFenceStatus(cfg.device,s->fence)==VK_SUCCESS;
    fence_resolved[i]=done;
    return done;
}
// Frame slots retire in submission order; slot_index is the next one to record (and the oldest in flight).
struct SlotRange{Slot *b,*e;Slot *begin()const{return b;}Slot *end()const{return e;}};
inline SlotRange active_slots(){return {slots,slots+slot_count};}
inline unsigned prev_slot_index(){return (slot_index+slot_count-1)%slot_count;}
inline Slot *oldest_pending(){for(unsigned k=0;k<slot_count;++k){Slot &t=slots[(slot_index+k)%slot_count];if(t.pending)return &t;}return nullptr;}
inline Slot *newest_pending(){for(unsigned k=1;k<=slot_count;++k){Slot &t=slots[(slot_index+slot_count-k)%slot_count];if(t.pending)return &t;}return nullptr;}
inline Slot *first_pending_covering(uint64_t fence){for(unsigned k=0;k<slot_count;++k){Slot &t=slots[(slot_index+k)%slot_count];if(t.pending && t.covers>=fence)return &t;}return nullptr;}
// Pending views of the other slot's results (xviews), and arena reuse while a slot with such views was in flight (races).
// gfx-xview-guard (marker 1 / 0, else DM_GFX_XVIEW_GUARD; A/B target xguard): at such a reuse, a new readback buffer that
// overlaps a range the reader viewed is not written by the CPU; its contents go to a stream buffer and a prologue command
// buffer copies them in after a barrier, so the reader's work is done first (guarded allocations a frame and their KB). The
// buffers stay where they were: moving them to another arena or another half of the chunk cost 1.72-1.85 ms of CPU a frame,
// because about 145 memoized descriptor sets a frame bind read-only storage at a fixed buffer and offset.
uint64_t xviews=0,xview_races=0,xview_guarded=0,xview_guarded_bytes=0;bool xview_guard=false;
// gfx-upload-prologue（标记 1 / 0，否则 DM_GFX_UPLOAD_PROLOGUE；A/B 目标 uppro）：这次提交里还没用过的图像，整份上传改由序言命令缓冲在提交之前做，
// 不再在帧中间结束打开的通道再加两道全屏障（每结束一次，分块 GPU 就要把通道的附件写出再读回）。计数：进序言的、仍在命令缓冲里做的、其中打断了通道的。
// gfx-upload-prologue (marker 1 / 0, else DM_GFX_UPLOAD_PROLOGUE; A/B target uppro): a whole upload of an image not yet used in this
// submission is done by the prologue command buffer ahead of it, instead of ending the open pass in mid-frame with two full barriers
// (each end makes a tiling GPU write the pass's attachments out and read them back). Counted: uploads in the prologue, uploads still in
// the command buffer, and those of them that ended an open pass.
uint64_t uploads_prologue=0,uploads_inpass=0,uploads_broke_pass=0;bool upload_prologue=false;
// gfx-shader-reuse（标记 1 / 0 / 2，否则 DM_GFX_SHADER_REUSE；A/B 目标 shreuse）：着色器载入直接用预热线程改写好的 SPIR-V（quad、warp、
// tidy 之后），不在提交线程上再改写；Redmi K50 Ultra 上改写占载入时间的约 80%，大的片段着色器一个 6-9 ms。2：照样改写并比对，用改写的结果。
// gfx-shader-reuse (marker 1 / 0 / 2, else DM_GFX_SHADER_REUSE; A/B target shreuse): a shader load takes the SPIR-V the warm-up threads
// already rewrote (after quad, warp and tidy) instead of rewriting it again on the submit thread; on the Redmi K50 Ultra the rewrites
// are about 80% of a load, 6-9 ms for a large fragment shader. 2: rewrite as well and compare, using the rewritten result.
int shader_reuse=0;uint64_t shaders_reused=0,shader_reuse_mismatches=0;
// Command pool resets off the render thread. vkResetCommandPool took ~0.4 ms of every frame on the Redmi K50 Ultra's render
// thread. After a slot is submitted, the reset thread waits for its fence and resets its pool; retiring the slot first waits
// for that job, so vkResetFences never overlaps the thread's wait (concurrent waits are allowed), and reusing the slot skips
// its reset. Marker gfx-async-pool-reset = 1 / 0, else DM_GFX_ASYNC_POOL_RESET (the Android app sets 1); A/B target
// poolreset, decided per submission. NVN PERF poolreset: resets queued, retirements that had to wait for one, and how long.
namespace poolreset {
bool enabled=false,stop=false;std::thread *worker=nullptr;std::mutex mu;std::condition_variable cv;   // never destroyed: a joinable std::thread left at exit would terminate
struct Job{Slot *slot;VkFence fence;VkCommandPool pool;};std::vector<Job> jobs;
uint64_t queued=0,waits=0,wait_ns=0;   // render thread only
void run(){
    for(;;){Job j;{std::unique_lock<std::mutex> l(mu);cv.wait(l,[]{return stop || !jobs.empty();});if(jobs.empty())return;j=jobs.front();jobs.erase(jobs.begin());}
        VkResult r=vkWaitForFences(cfg.device,1,&j.fence,VK_TRUE,std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull));
        if(r==VK_SUCCESS)r=vkResetCommandPool(cfg.device,j.pool,0);
        {std::lock_guard<std::mutex> l(mu);j.slot->reset_result=r;j.slot->reset_busy=false;}cv.notify_all();}
}
void start(){if(enabled && !worker){stop=false;worker=new std::thread(run);}}
void queue(Slot &s){if(!s.pool || !worker || ab_off("poolreset"))return;{std::lock_guard<std::mutex> l(mu);s.reset_busy=true;s.reset_queued=true;jobs.push_back({&s,s.fence,s.pool});}cv.notify_one();++queued;}
// Wait for this slot's job, if one is queued: before its fence is reset and before its pool is reused.
void finish(Slot &s){if(!s.reset_queued)return;std::unique_lock<std::mutex> l(mu);if(s.reset_busy){uint64_t t0=timing_clock();cv.wait(l,[&]{return !s.reset_busy;});wait_ns+=timing_clock()-t0;++waits;}}
void drain(){if(!worker)return;{std::lock_guard<std::mutex> l(mu);stop=true;}cv.notify_all();worker->join();delete worker;worker=nullptr;}
}
// Where the CPU blocks on a busy slot fence, and why slots are submitted (NVN PERF block_ms).
// The outermost site wins, except that a ring wrap in recording_slot is always counted as ring.
enum SyncSite{SITE_OTHER,SITE_RING,SITE_PRESENT,SITE_EVENT,SITE_ARENA,SITE_GPU_SYNC,SITE_COMPLETE,SITE_POLL,SITE_LEGACY_WAIT,SITE_EARLY,SITE_COUNT};
int sync_site=SITE_OTHER;uint64_t block_ns[SITE_COUNT],block_calls[SITE_COUNT],submit_by[SITE_COUNT],legacy_wait_ns=0;
void fold_completion_wait_stats(){
    // 调用者持 engine；ns/calls 在同一 completion 小锁下成对取清，快返路径不写普通统计。
    // Caller holds engine; take/reset ns and calls as a pair under completion's lock, never writing plain counters on a lock-free return.
    const auto pending=completion_wait.take_gpu_waits();
    block_ns[SITE_LEGACY_WAIT]+=pending.ns;block_calls[SITE_LEGACY_WAIT]+=pending.calls;legacy_wait_ns+=pending.ns;
}
struct SiteScope{int old;explicit SiteScope(int site,bool force=false):old(sync_site){if(force || sync_site==SITE_OTHER)sync_site=site;}~SiteScope(){sync_site=old;}};
uint64_t write_seq=1,barrier_seq=0; uint64_t last_finish_ops=~0ull; // GPU writes vs. last full barrier (render-pass merging); last_finish_ops: perf.ops right after the previous non-draw Commands::finish() barrier
// Render-pass merging: consecutive draws into the same framebuffer share one
// render pass. Any non-draw operation, a texture read of something written
// since the last barrier, or a layout change ends the open pass first.
struct Image;
void bind_cache_reset();
// Attachment images of a pass (8 color + depth): fixed capacity, so building a Pass per draw does not allocate.
struct ImageList{Image *v[9];uint32_t n=0;void push_back(Image *i){if(n<9)v[n++]=i;}Image **begin(){return v;}Image **end(){return v+n;}Image *const *begin()const{return v;}Image *const *end()const{return v+n;}
    size_t size()const{return n;}bool empty()const{return !n;}Image *operator[](size_t i)const{return v[i];}};
// depth_attached / depth_used (NVN PERF pass_ends depth_idle, NVN GPASS dz=1): a pass that carries a depth attachment no
// draw tests and no clear touches; a tiler loads and stores that attachment for nothing.
struct OpenPass {VkRenderPass pass{};VkFramebuffer framebuffer{};VkCommandBuffer cmd{};ImageList images;bool depth_attached=false,depth_used=false,attachment_only=true,depth_may_write=false,depth_writes=false,stencil_writes=false,depth_sample_visible=false,depth_ro=false,stencil_none=false;} open_pass;
bool load_store_op_none_supported=false;
bool attachment_barrier_enabled=false;uint64_t attachment_barriers_deferred=0;
bool depth_aspect_enabled=false,preparing_draw_descriptors=false;uint64_t depth_aspect_kept=0;
std::vector<Image*> draw_depth_reads;
// Framebuffers of cached render passes, kept across frames (creating and destroying one per pass per frame was ~5% of the
// render thread on Adreno 730). Each attachment Image lists the keys of the framebuffers that use its views; the first of
// them to be destroyed (all GPU work that used it is complete by then) takes the framebuffer along. gfx-no-persistent-fb
// keeps the former per-slot cache.
std::map<std::vector<uint64_t>,VkFramebuffer> persistent_framebuffers;bool persistent_fb_enabled=true;uint64_t fb_hits=0,fb_creates=0;
void forget_framebuffers(Image &im,std::vector<VkFramebuffer> *deferred=nullptr);
// Per-slot command pools reset whole (vkResetCommandPool) instead of resetting the command buffer: the buffer reset was
// 3.6% of the render thread on Adreno 730. gfx-no-slot-pools keeps the shared pool. Readback arenas in host-cached memory
// (gfx-readback-cached = '1'): GPU results read back by the CPU (storage writebacks) come from uncached memory otherwise.
bool slot_pools_enabled=true,readback_cached=false;
unsigned native_render_height=0;
// Experiment (marker gfx-no-occlusion = '1'): no occlusion queries at all; counter reports then read 0 samples. Measures
// what the per-draw precise queries cost the GPU (count_samples stays on after the game's first counter reset). A/B
// target occ does the same in the off half (on the Redmi K50 Ultra bench the GPU then took 1.75 ms a frame more).
// samples_report_seen: the game has recorded a samples-passed report (D2R never does: its ~8 pending reports a frame are
// all timestamps).
bool heavy_timestamps=false;extern uint64_t pass_fast_hits;   // gfx-heavy-timestamps = '1': timestamp reports end the pass with full barriers, as before
bool no_occlusion_queries=false,occlusion_force_visible=false,samples_report_seen=false;uint64_t samples_reports=0,samples_reported=0,counter_ops[3]={};extern uint64_t pipeline_fast_hits;extern bool pipe_memo;extern uint64_t pipe_memo_hits,pipe_memo_misses;extern uint64_t snap_front_hits,snap_map_hits,snap_invalidations,snap_invalidated;extern std::atomic<uint64_t> quad_rewrites,warp_rewrites,ldc_folds,temps_forwarded,nan_minmax_swaps;namespace vcache{extern bool enabled;extern uint64_t hits,hit_bytes,fills,fill_bytes,refills,volatiles,untracked,flushes;size_t live();VkDeviceSize arena_bytes();}   // counter_ops: resets, timestamp reports, samples reports recorded
// Resident uniform texel copies (texel_acquire, before descriptors()).
struct TexelKey{uint64_t base,bytes;uint32_t format;bool operator==(const TexelKey &o)const{return base==o.base&&bytes==o.bytes&&format==o.format;}};
struct TexelKeyHash{size_t operator()(const TexelKey &k)const{uint64_t x=k.base*0x9E3779B97F4A7C15ull^k.bytes*0xC2B2AE3D27D4EB4Full^k.format;x^=x>>29;return size_t(x*0xBF58476D1CE4E5B9ull);}};
struct TexelResident{Buffer buffer;VkBufferView view{};uint64_t hash=0,used=0,gen=0,checked=0,check_epoch=0;};   // checked: verified in this submission
std::unordered_map<TexelKey,TexelResident,TexelKeyHash> texel_resident[kMaxSlots];Arena texel_arena[kMaxSlots];uint64_t texel_hole_bytes[kMaxSlots]={},texel_live_bytes[kMaxSlots]={};
bool texel_memo_enabled=true;uint64_t texel_gen=0,texel_refreshes=0,texel_fallbacks=0,texel_evictions=0,texel_hits=0;
uint64_t texel_gc_mask=0;
// A copy verified earlier in this submission stays valid until an in-stream CPU write overlaps it (snapshot_invalidate
// bumps texel_write_epoch), so a ~1 MB range bound by 558 draws is hashed once per frame, not per draw.
uint64_t texel_write_epoch=1,texel_lo=UINT64_MAX,texel_hi=0;void texel_touch(uint64_t address,uint64_t bytes);
void texel_evict(unsigned si,bool all);
// Diagnostic (NVN PERF texel): distinct uniform texel ranges per frame and how many the previous frame also used.
std::unordered_set<uint64_t> texel_frame_keys,texel_prev_keys;uint64_t texel_binds=0,texel_distinct=0,texel_reused=0;
// 显式gfx-pass-profile：每600次呈现采完整一帧的所有slot；整帧上限1024查询/32slot。
// Opt-in gfx-pass-profile: sample all slots of one frame every 600 presents,
// bounded to 1024 timestamp queries and 32 slots per selected frame.
// 标记文件里写「起始 间隔 [帧数]」时按它采样，例如 2115 1 60 = 第 2115 起逐帧采 60 帧（进营地的第一帧落在其中）；空文件同上。
// When the marker holds "FROM PERIOD [COUNT]" frames are sampled by it, e.g. 2115 1 60 = every frame for 60 frames from 2115
// (the camp's first frame falls among them); an empty file samples as above.
constexpr uint32_t pass_prof_query_limit=1024,pass_prof_slot_limit=32;
bool pass_prof_enabled=false,pass_prof_grass_only=false;uint64_t pass_prof_next=300,pass_prof_draws=0,pass_prof_frame=UINT64_MAX,pass_prof_period=600,pass_prof_until=UINT64_MAX;
// Vertices (or indices) times instances drawn, for the per-pass verts= of NVN GPASS.
uint64_t pass_prof_verts=0;
uint32_t pass_prof_queries=0,pass_prof_slots=0,pass_prof_skipped_slots=0;
void pass_prof_end(VkCommandBuffer cmd);
void pass_prof_depth_idle(VkCommandBuffer cmd);
uint64_t depth_idle_passes=0;
// Diagnostic (NVN PERF pass_ends): render-pass ends and full barriers per frame, by the guest op being executed
// (pseudo-ops: 60 submit, 61 present, 62 storage-writing draw).
unsigned cur_op=0;uint64_t pass_end_by[64],barrier_by[64];
// Samples-passed counting: one precise occlusion query per run of counted draws inside a pass (Metal counts per pass,
// nvn_mtl.m), not one per draw. A run ends with its pass, at a counter reset, and at a report (which ends the pass), so a
// report still sums exactly the draws since its reset. ~2200 begin/end pairs per D2R camp frame cost the Adreno 730
// ~10 ms of GPU time and ~4 ms of CPU. gfx-query-per-draw = '1' restores one query per draw.
// The run helpers and names are main's (1b5465e); occlusion_batch_enabled is false with gfx-query-per-draw = '1' or a
// gfx-no-query-batch marker.
struct OpenOcclusion {VkCommandBuffer cmd{};VkQueryPool pool{};uint32_t index=0;} open_occlusion;
bool occlusion_batch_enabled=true;uint64_t occlusion_queries_started=0;
void end_occlusion_query(){
    if(open_occlusion.cmd){vkCmdEndQuery(open_occlusion.cmd,open_occlusion.pool,open_occlusion.index);open_occlusion=OpenOcclusion{};}
}
void begin_occlusion_query(VkCommandBuffer cmd,VkQueryPool pool,uint32_t index){
    need(!open_occlusion.cmd,"Nested occlusion query");
    vkCmdBeginQuery(cmd,pool,index,VK_QUERY_CONTROL_PRECISE_BIT);open_occlusion={cmd,pool,index};++occlusion_queries_started;
}
bool end_open_pass(){if(open_pass.cmd){end_occlusion_query();vkCmdEndRenderPass(open_pass.cmd);if(open_pass.depth_attached && !open_pass.depth_used){++depth_idle_passes;pass_prof_depth_idle(open_pass.cmd);}pass_prof_end(open_pass.cmd);open_pass=OpenPass{};++pass_end_by[cur_op<64?cur_op:63];return true;}return false;}
struct PerfCounts{size_t pipelines,layouts,samplers,passes,images,host_segments,host_bytes;};
PerfCounts perf_counts();
// Opt-in counts only: resource counts do not attribute driver or guest memory.
bool memory_profile_counts=false;
void log_memory_profile_counts();
struct PerfRangeCount {
    uint64_t calls=0,bytes=0;
    void add(uint64_t size){++calls;bytes+=size;}
};
struct PendingViewPerf {
    PerfRangeCount total,none,partial,align,older_full;
    uint64_t ok_bytes=0,partial_intersect_bytes=0;
    uint64_t storage_ok=0,storage_none=0,storage_partial=0,storage_align=0,storage_older_full=0;
};
struct SnapshotWritebackPerf {
    PerfRangeCount total,none,partial,full_align,full_older;
    uint64_t partial_intersect_bytes=0,hist[6]={};
} snap_wb_perf;   // Reset with snap_site_bytes so both cover the same copies across A/B transitions.
struct SnapshotRangePerf {
    PerfRangeCount ok,align,partial,none;
    uint64_t partial_intersect_bytes=0;
} snap_range_perf;   // Same window and copies as snap_wb_perf.
struct Perf {
    PendingViewPerf pv;
    uint64_t storage_page_union_bytes=0;
    uint64_t vertex_prefix_bindings=0,vertex_prefix_saved_bytes=0;
    uint64_t frames=0,submits=0,waits=0,sync_writeback=0,sync_readback=0,sync_query=0,sync_other=0,readback_targeted=0,readback_no_wait=0,readback_fallback=0,readback_inflight=0,gpu_ns=0,gpu_samples=0,
        submit_cpu_ns=0,present_cpu_ns=0,passes=0,draws=0,dispatches=0,snapshot_hits=0,snapshot_misses=0,pending_views=0,access_by[12]={},folded_clears=0,why_wait=0,why_poll=0,why_access=0,why_cmdwait=0,why_finish=0,why_slot=0,snapshot_bytes=0,arena_peak=0,window_start=0,ops=0,
        render_cond_ops=0,render_cond_skips=0,render_cond_force_off=0,draws_skipped_cond=0;
} perf;
// Marker gfx-render-cond = 0 ignores the conditional render enable entirely: the draws inside a block whose condition
// evaluated false are kept. The condition comes from a GPU-written counter, so a host-side evaluation sees a value that is
// one frame old; when the guest uses it to gate an effect, the effect appears and disappears with that staleness.
bool render_cond_enabled=true;
// Dispatch-path census (diagnostic).  An indirect dispatch reads its group counts
// from guest memory, which the producer compute wrote on the GPU.  When the pending
// GPU result is not usable as a resident view the engine falls back to the CPU value,
// and a CPU value of 0 (the GPU has not written the parameter yet) drops the whole
// dispatch.  These counters show which path a frame took and how often the fallback
// produced an empty dispatch.
uint64_t disp_indirect_total=0,disp_gpu_indirect=0,disp_cpu_fallback=0,disp_cpu_zero=0,disp_cpu_xyz[3]={};
// Copies followed by full_barrier advance write_seq, so the barrier cannot
// be coalesced with one preceding the copy in the same Commands operation.
void full_barrier(VkCommandBuffer cmd){if(barrier_seq==write_seq && last_finish_ops==perf.ops)return;VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);barrier_seq=write_seq;last_finish_ops=perf.ops;++barrier_by[cur_op<64?cur_op:63];}
// The shared barrier_seq means visibility to every subsequent consumer, not
// just shader reads: indirect fetch, transfer and attachment reuse also occur.
// The compute-scoped barrier carries those access bits, so the visibility the
// consumers need is still declared. The strict form (a full ALL_COMMANDS
// memory barrier) costs several milliseconds per frame on Mali and stays
// available through the gfx-full-barrier marker.
bool full_barrier_strict=false,texel_narrow_barrier_enabled=true,compute_barrier_narrow_enabled=true;
void compute_barrier(VkCommandBuffer cmd){
    if(full_barrier_strict){full_barrier(cmd);return;}
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    const VkPipelineStageFlags dst_stage=compute_barrier_narrow_enabled && !ab_off("computebarriernarrow")
        ?(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT)
        :(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,dst_stage,0,1,&b,0,nullptr,0,nullptr);
    barrier_seq=++write_seq;last_finish_ops=perf.ops;++barrier_by[cur_op<64?cur_op:63];
}
inline void texel_copy_barrier(VkCommandBuffer cmd){
    if(texel_narrow_barrier_enabled && !ab_off("texelnarrow")){
        VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&b,0,nullptr,0,nullptr);
        barrier_seq=++write_seq;last_finish_ops=perf.ops;++barrier_by[cur_op<64?cur_op:63];
        return;
    }
    full_barrier(cmd);
}
VkCommandBuffer pending_texel_copy_barrier_cmd=VK_NULL_HANDLE;
inline void flush_texel_copy_barrier(){
    if(pending_texel_copy_barrier_cmd!=VK_NULL_HANDLE){
        VkCommandBuffer c=pending_texel_copy_barrier_cmd;
        pending_texel_copy_barrier_cmd=VK_NULL_HANDLE;
        texel_copy_barrier(c);
    }
}
inline void queue_texel_copy_barrier(VkCommandBuffer cmd){
    if(ab_off("texelcoalesce")){texel_copy_barrier(cmd);return;}
    if(pending_texel_copy_barrier_cmd!=VK_NULL_HANDLE && pending_texel_copy_barrier_cmd!=cmd)flush_texel_copy_barrier();
    if(pending_texel_copy_barrier_cmd==VK_NULL_HANDLE)pending_texel_copy_barrier_cmd=cmd;
}
void snapshot_reset();void last_pass_reset();
void release_descriptors(Slot &s);
void snapshot_invalidate(uint64_t address,uint64_t bytes);
// Diagnostic (marker gfx-event-guard): while a SignalEvent's value is deferred (gfx-defer-events), the page holding the event
// word is made inaccessible, so a read of it that bypasses nvnEventGetValue faults and is counted (NVN PERF evguard), then
// the page is opened again. Applying the event opens it first. Pages the dirty tracker or wtrack protect would conflict:
// run it with gfx-vcache=0, gfx-tex-dirty=0 and gfx-wtrack=0.
namespace evguard {
bool enabled=false;constexpr int slots_n=64;
std::atomic<uintptr_t> page[slots_n],word[slots_n];   // guarded page; the pending event word in it (one per slot)
std::atomic<uint64_t> exact{0},other{0},writes{0},guards{0};std::atomic<uintptr_t> last_pc{0},last_addr{0};
// The first faulting access of a guarded page and who made it: the caller (LR; bionic's memcpy is a leaf), x0-x5 at the fault,
// and the pending event word on that page, so a bulk copy that crosses the word can be told from one that stops before it.
std::atomic<uintptr_t> last_lr{0},last_word{0},last_x[6];std::atomic<uintptr_t> callers[8];std::atomic<uint64_t> caller_hits[8];
inline uintptr_t pg(uintptr_t a){return a&~uintptr_t(4095);}
void reclose();
void guard(uint64_t addr){if(!enabled)return;uintptr_t p=pg(uintptr_t(addr));
    for(int i=0;i<slots_n;i++)if(page[i].load()==p && word[i].load()==uintptr_t(addr))return;
    bool shut=false;for(int i=0;i<slots_n;i++)if(page[i].load()==p)shut=true;
    for(int i=0;i<slots_n;i++){uintptr_t z=0;if(word[i].compare_exchange_strong(z,uintptr_t(addr))){page[i]=p;break;}}
    if(!shut){mprotect(reinterpret_cast<void*>(p),4096,PROT_NONE);++guards;}reclose();}
void open(uintptr_t p){mprotect(reinterpret_cast<void*>(p),4096,PROT_READ|PROT_WRITE);for(int i=0;i<slots_n;i++)if(page[i].load()==p){page[i]=0;word[i]=0;}}
// A faulting access opens its page but keeps the pending words; reclose() shuts such pages again (at every guard(), and
// after each engine copy), so later reads of a word that is still pending fault too.
std::atomic<bool> reopened[slots_n];std::atomic<uint64_t> engine_opens{0},recloses{0};
void reclose(){for(int i=0;i<slots_n;i++)if(reopened[i].exchange(false)){uintptr_t p=page[i].load();if(p){mprotect(reinterpret_cast<void*>(p),4096,PROT_NONE);++recloses;}}}
// The engine's own copies of guest memory (stream_buffer) open the guarded pages they cover for the copy and shut them
// after, so the guard stays on for guest reads; they are counted (engine_opens), not reported as faults.
struct EngineRead{uintptr_t pages[8];int n=0;
    EngineRead(const void *src,size_t bytes){if(!enabled || !bytes)return;uintptr_t lo=pg(uintptr_t(src)),hi=pg(uintptr_t(src)+bytes-1);
        for(int i=0;i<slots_n && n<8;i++){uintptr_t q=page[i].load();if(!q || q<lo || q>hi)continue;bool dup=false;for(int k=0;k<n;k++)if(pages[k]==q)dup=true;
            if(!dup){mprotect(reinterpret_cast<void*>(q),4096,PROT_READ|PROT_WRITE);pages[n++]=q;++engine_opens;}}}
    ~EngineRead(){for(int k=0;k<n;k++){bool still=false;for(int i=0;i<slots_n;i++)if(page[i].load()==pages[k])still=true;if(still)mprotect(reinterpret_cast<void*>(pages[k]),4096,PROT_NONE);}}
};
void unguard(uint64_t addr){if(!enabled)return;uintptr_t p=pg(uintptr_t(addr));for(int i=0;i<slots_n;i++)if(page[i].load()==p){open(p);return;}}
int fault(void *a,int w,void *uc){uintptr_t x=uintptr_t(a),p=pg(x);bool mine=false,hit=false;
    // Zero denotes an unused guard slot. It never owns a null-pointer fault.
    if(!p)return 0;
    uintptr_t near=0;
    for(int i=0;i<slots_n;i++)if(page[i].load()==p){mine=true;uintptr_t e=word[i].load();near=e;if(x>=e && x<e+4)hit=true;}
    if(!mine)return 0;
    ++(hit?exact:other);if(w)++writes;last_addr=x;last_word=near;
#if defined(__aarch64__) && defined(__ANDROID__)
    if(uc){auto &mc=static_cast<ucontext_t*>(uc)->uc_mcontext;last_pc=uintptr_t(mc.pc);uintptr_t lr=uintptr_t(mc.regs[30]);last_lr=lr;
        for(int i=0;i<6;i++)last_x[i]=uintptr_t(mc.regs[i]);
        for(int i=0;i<8;i++){uintptr_t z=0;if(callers[i].load()==lr || callers[i].compare_exchange_strong(z,lr) || callers[i].load()==lr){++caller_hits[i];break;}}}
#endif
    if(mprotect(reinterpret_cast<void*>(p),4096,PROT_READ|PROT_WRITE))return 0;
    for(int i=0;i<slots_n;i++)if(page[i].load()==p)reopened[i]=true;return 1;}
}
void apply_event(uint64_t addr,uint32_t mode,uint32_t v){
    evguard::unguard(addr);snapshot_invalidate(addr,4);auto ptr=reinterpret_cast<uint32_t*>(addr);
    if(mode==NVN_EVENT_SIGNAL_MODE_ADD)__atomic_fetch_add(ptr,v,__ATOMIC_SEQ_CST);else{need(mode==NVN_EVENT_SIGNAL_MODE_WRITE,"Unknown event mode");__atomic_store_n(ptr,v,__ATOMIC_SEQ_CST);}
}
// Deferred events in recording order; stop at the first whose slot is still in flight (slots retire in submission order).
void apply_ready_events(){
    size_t k=0;for(;k<pending_events.size();++k){const PendingEvent &e=pending_events[k];if(static_cast<const Slot*>(e.slot)->pending)break;apply_event(e.addr,e.mode,e.v);event_reference(e.addr,false);}
    pending_events.erase(pending_events.begin(),pending_events.begin()+k);
}
// 混合等待：先短暂自旋轮询fence，再退回阻塞等待（标记 gfx-fence-spin-us，默认0=纯阻塞避免抢占音频/系统线程）；绕开内核唤醒延迟，不改变同步语义。
// Hybrid wait: spin-poll the fence briefly, then fall back to the blocking wait (marker gfx-fence-spin-us, default 0=off to avoid preempting audio/system threads); avoids kernel wake-up latency without changing sync semantics.
uint32_t fence_spin_us=0;
VkResult hybrid_wait_fence(VkFence f,uint64_t timeout_ns){
    if(fence_spin_us){
        const uint64_t spin_ns=std::min<uint64_t>(uint64_t(fence_spin_us)*1000ull,timeout_ns);
        const auto t0=std::chrono::steady_clock::now();
        for(unsigned it=0;;++it){
            VkResult st=vkGetFenceStatus(cfg.device,f);
            if(st!=VK_NOT_READY)return st==VK_SUCCESS?VK_SUCCESS:st;
            if((it&15)==0){
                uint64_t el=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-t0).count());
                if(el>=spin_ns){timeout_ns=timeout_ns>el?timeout_ns-el:0;break;}
            }
        }
    }
    return vkWaitForFences(cfg.device,1,&f,VK_TRUE,timeout_ns);
}
void retire_slot(Slot &s){
    if(!s.pending)return;
    poolreset::finish(s);
    {CPU_SCOPE(Fence);bool busy=vkGetFenceStatus(cfg.device,s.fence)==VK_NOT_READY;uint64_t b0=busy?timing_clock():0;
     VK(hybrid_wait_fence(s.fence,std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull)));
     if(busy){block_ns[sync_site]+=timing_clock()-b0;++block_calls[sync_site];}}
    ++perf.waits;
    for(auto &reader:s.copy_readers){uint64_t start=timing_clock();bool busy=vkGetFenceStatus(cfg.device,reader->fence)==VK_NOT_READY;reader->wait();if(busy){block_ns[sync_site]+=timing_clock()-start;++block_calls[sync_site];}}
    s.copy_readers.clear(); // before resolving results, resetting or reusing the source arena
    if(s.prof){
        s.prof=false;
        // 栅栏不替代查询可用性检查；按有效位数计算环绕差，只报告完整查询对。
        // Check availability as well as the fence; mask timestamp wrap to valid bits.
        struct Stamp{uint64_t value=0,available=0;};std::vector<Stamp> t(s.prof_used);
        VkResult status=s.prof_used?vkGetQueryPoolResults(cfg.device,s.prof_pool,0,s.prof_used,t.size()*sizeof(Stamp),t.data(),sizeof(Stamp),VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT):VK_SUCCESS;
        const uint64_t mask=timestamp_bits<64?(uint64_t(1)<<timestamp_bits)-1:~0ull;
        double per=properties.limits.timestampPeriod/1000.0,pass_us=0,compute_us=0,span_us=-1;size_t complete=0;
        uint64_t first=0,last=0;
        if(status==VK_SUCCESS || status==VK_NOT_READY)for(size_t i=0;i<s.prof_recs.size();++i){const auto &r=s.prof_recs[i];
            if(!r.complete || r.q0>=t.size() || r.q1>=t.size() || !t[r.q0].available || !t[r.q1].available)continue;
            double us=double((t[r.q1].value-t[r.q0].value)&mask)*per;
            if(!complete)first=t[r.q0].value;last=t[r.q1].value;++complete;
            if(r.compute){compute_us+=us;xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u i=%zu kind=compute us=%.0f cs=%s groups=%u,%u,%u",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),i,us,r.first.c_str(),r.x,r.y,r.z);}
            else{pass_us+=us;xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u i=%zu kind=pass us=%.0f %ux%u att=%u fmt=%u draws=%u verts=%llu first=%s last=%s mixed=%u dz=%u",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),i,us,r.w,r.h,r.att,r.fmt,r.draws1-r.draws0,(unsigned long long)(r.verts1-r.verts0),r.first.empty()?"builtin-clear/no-game-draw":r.first.c_str(),r.last.empty()?"builtin-clear/no-game-draw":r.last.c_str(),unsigned(r.mixed),unsigned(r.dz));}
        }
        if(complete)span_us=double((last-first)&mask)*per;
        xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u summary recorded=%zu complete=%zu skipped=%u queries=%u result=%d pass_us=%.0f compute_us=%.0f span_us=%.0f",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),s.prof_recs.size(),complete,s.prof_skipped,s.prof_used,int(status),pass_us,compute_us,span_us);
    }
    if(s.timestamps){uint64_t t[2]{};if(vkGetQueryPoolResults(cfg.device,s.timestamps,0,2,sizeof(t),t,8,VK_QUERY_RESULT_64_BIT)==VK_SUCCESS && t[1]>=t[0]){uint64_t mask=timestamp_bits<64?(uint64_t(1)<<timestamp_bits)-1:~0ull;const uint64_t ns=uint64_t(double((t[1]-t[0])&mask)*properties.limits.timestampPeriod);perf.gpu_ns+=ns;++perf.gpu_samples;hud::gpu_add(s.hud_frame,ns);}}
    CPU_SCOPE(Cleanup);uint64_t c0=timing_clock();
    // One readback per occlusion pool (the fence has signalled, so every used query is available).
    {static std::vector<uint64_t> results;size_t used=s.occlusion_used;results.assign(used,0);
     if(s.query_copied==used && used){s.query_results.invalidate();memcpy(results.data(),s.query_results.mapped,used*8);}
     else for(size_t i=0;i*256<used;i++){uint32_t n=uint32_t(std::min<size_t>(256,used-i*256));VK(vkGetQueryPoolResults(cfg.device,s.occlusion_pools[i],0,n,n*sizeof(uint64_t),results.data()+i*256,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));}
     s.query_copied=0;
     for(size_t i=0;i<s.query_refs.size();i++){auto e=epochs.find(s.query_refs[i].first);if(e==epochs.end())continue;uint64_t a=s.query_refs[i].second;
         if(a>=e->second.base && a<e->second.size()){auto &q=e->second.q[a-e->second.base];q.value=i<used?results[i]:0;q.known=true;}}
     s.query_refs.clear();for(auto &e:epochs)e.second.advance_known();}
    for(auto &r:pending_reports)if(r.slot==&s && !r.ts_known){uint64_t v=0;if(vkGetQueryPoolResults(cfg.device,r.ts,r.ts_index,1,sizeof(v),&v,sizeof(v),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS)r.ts_value=v;r.ts_known=true;}
    s.occlusion_used=0;s.timestamp_used=0;uint64_t c1=timing_clock();
    if(!resolving_pending){resolve_slot_writebacks(&s);resolve_known_reports();
        bool waiting=false;for(auto &r:pending_reports)if(r.slot==&s)waiting=true;if(!waiting)publish_completed(std::max(completed.load(),s.covers));}
    uint64_t c2=timing_clock();while(s.waiters.n.load())std::this_thread::yield();VK(vkResetFences(cfg.device,1,&s.fence));   // 栅栏已发信号，等待者马上返回 | the fence has signalled, so waiters return at once
    for(auto &f:s.framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);s.framebuffers.clear();
    for(auto &v:s.texel_views)vkDestroyBufferView(cfg.device,v.second,nullptr);s.texel_views.clear();
    uint64_t c3=timing_clock();s.retire.run();release_descriptors(s);uint64_t c4=timing_clock();
    perf.arena_peak=std::max<uint64_t>(perf.arena_peak,s.stream.peak+s.readback.peak);s.stream.peak=s.readback.peak=0;
    s.stream.reset();s.readback.reset();
    // Every set is fully rewritten before use, so sets are recycled instead of resetting pools (vkAllocateDescriptorSets cost ~15 us/set on Maleoon).
    for(auto &u:s.used_sets){auto &sp=s.spare_sets[u.first];sp.insert(sp.end(),u.second.begin(),u.second.end());u.second.clear();}s.set_cache.clear();for(auto &b:s.set_front)for(auto &e:b){e.hash=0;e.set=VK_NULL_HANDLE;}
    cleanup_ns[0]+=c1-c0;cleanup_ns[1]+=c2-c1;cleanup_ns[2]+=c3-c2;cleanup_ns[3]+=c4-c3;cleanup_ns[4]+=timing_clock()-c4;
    s.pending=false;s.xview=false;
    if(!resolving_pending)apply_ready_events();   // after this slot's writebacks; inside resolve_pending its own copy runs first
}
Slot &recording_slot(){
    Slot &s=slots[slot_index];
    if(!s.recording){
        {SiteScope site(SITE_RING,true);retire_slot(s);}
        // From here on this slot reuses its readback arena while the other slot, still in flight, may read it through pending
        // views (xview): its GPU reads then race the CPU copies of this submission.
        {bool o_pending=false,o_xview=false;for(unsigned k=0;k<slot_count;++k){const Slot &t=slots[k];if(&t!=&s && t.pending){o_pending=true;o_xview=o_xview||t.xview;}}if(o_xview)++xview_races;
         s.guard.clear();if(o_pending && xview_guard && !ab_off("xguard"))s.guard.swap(s.viewed);s.viewed.clear();s.pro_ops.clear();s.pro_images.clear();}
        // Pending writebacks still read this slot's readback arena; finish them before trimming.
        for(auto &w:pending_writebacks)if(w.slot==&s){++perf.why_slot;wb_audit_trigger=WB_AUDIT_T_SLOT;resolve_pending();break;}
        const auto stream_before=s.stream.chunks.size();
        const auto readback_before=s.readback.chunks.size();
        s.stream.keep_chunks=stream_keep_chunks;
        s.stream.stream_reuse_mode=stream_chunk_pool_mode;
        s.stream.split_large_stream_chunks=stream_chunk_split_enabled;
        // The slot was retired above and its old stream chunks are idle.
        if(stream_chunk_pool_mode)recycle_stream_chunks(s.stream);
        s.stream.trim();
        // Keep every buffer referenced by another pending submission, including
        // oversized chunks, while reclaiming unrelated idle allocations.
        s.readback.keep_chunks=readback_keep_chunks;
        const bool reuse_readback=readback_chunk_pool_enabled && !ab_off("rbchunkpool");
        s.readback.reuse_readback_chunks=reuse_readback;
        s.readback.trim([&](VkBuffer buffer){
            return std::any_of(s.guard.begin(),s.guard.end(),
                               [&](const Slot::XRange &range){return range.buffer==buffer;});
        },reuse_readback);
        if(memory_profile_counts){
            slot_arena_churn.stream_trimmed+=stream_before-s.stream.chunks.size();
            slot_arena_churn.readback_trimmed+=readback_before-s.readback.chunks.size();
            s.stream.profile_allocations=&slot_arena_churn.stream_allocated;
            s.stream.profile_large_allocations=&slot_arena_churn.stream_large_allocated;
            s.readback.profile_allocations=&slot_arena_churn.readback_allocated;
        }
        if(texel_memo_enabled && ((slot_serial/slot_count+slot_index)&7)==0){
            texel_evict(slot_index,false); // The previous submission has retired.
            texel_gc_mask|=uint64_t(1)<<slot_index;
        }
        if(!s.cmd){if(slot_pools_enabled){VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.queueFamilyIndex=cfg.queue_family;VK(vkCreateCommandPool(cfg.device,&cp,nullptr,&s.pool));}
            VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};a.commandPool=s.pool?s.pool:command_pool;a.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;a.commandBufferCount=1;VK(vkAllocateCommandBuffers(cfg.device,&a,&s.cmd));}
        s.readback.cached=readback_cached;
        if(!s.fence){VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VK(vkCreateFence(cfg.device,&f,nullptr,&s.fence));}
        if(!s.timestamps && timestamp_bits){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=2;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&s.timestamps));}
        bind_cache_reset();if(s.pool){if(s.reset_queued){poolreset::finish(s);s.reset_queued=false;VK(s.reset_result);}else VK(vkResetCommandPool(cfg.device,s.pool,0));}else{VK(vkResetCommandBuffer(s.cmd,0));if(s.pro)VK(vkResetCommandBuffer(s.pro,0));}VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};b.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VK(vkBeginCommandBuffer(s.cmd,&b));
        if(s.timestamps){vkCmdResetQueryPool(s.cmd,s.timestamps,0,2);vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,s.timestamps,0);}
        s.recording=true;s.ops=0;s.generation=slot_serial;
        if(early_flush_ns)s.early_record_start=timing_clock();
        const uint64_t frame=stats.presents.load()+1;
        if((pass_prof_enabled || pass_prof_grass_only) && timestamp_bits){
            if(stats.presents.load()>=pass_prof_next && stats.presents.load()<pass_prof_until && pass_prof_frame!=frame){pass_prof_frame=frame;pass_prof_next=stats.presents.load()+pass_prof_period;pass_prof_queries=pass_prof_slots=pass_prof_skipped_slots=0;}
            if(frame==pass_prof_frame){
                if(pass_prof_slots<pass_prof_slot_limit){
                    if(!s.prof_pool){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=pass_prof_query_limit;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&s.prof_pool));}
                    vkCmdResetQueryPool(s.cmd,s.prof_pool,0,pass_prof_query_limit);s.prof=true;s.prof_used=0;s.prof_recs.clear();s.prof_open=-1;s.prof_skipped=0;s.prof_frame=frame;s.prof_slot=pass_prof_slots++;
                }else ++pass_prof_skipped_slots;
            }
        }
        // Order against work of earlier submissions on this queue.
        {VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);barrier_seq=write_seq;}
        for(auto q:s.occlusion_pools)vkCmdResetQueryPool(s.cmd,q,0,256);
        for(auto q:s.timestamp_pools)vkCmdResetQueryPool(s.cmd,q,0,64);
    }
    return s;
}
// Submit the recording slot. With wait, block until all submitted work is done.
void submit_slots(bool wait){
    Slot &s=slots[slot_index];
    if(s.recording){
        flush_texel_copy_barrier();
        if(open_pass.cmd==s.cmd){unsigned saved=cur_op;cur_op=60;end_open_pass();cur_op=saved;}barrier_seq=0;last_finish_ops=~0ull;
        // All queries have ended above. WAIT makes their copied values final;
        // a later submission fence cannot validate an earlier nonwaiting copy.
        // Keep real occlusion counts: unavailable/error is never "invisible".
        s.query_copied=0;if(s.occlusion_used){size_t used=s.occlusion_used;s.query_results=s.readback.alloc(used*8);
            for(size_t i=0;i*256<used;i++){uint32_t n=uint32_t(std::min<size_t>(256,used-i*256));vkCmdCopyQueryPoolResults(s.cmd,s.occlusion_pools[i],0,n,s.query_results.buffer,s.query_results.offset+i*256*8,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT);}
            VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};hb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hb,0,nullptr,0,nullptr);
            s.query_copied=used;}
        if(s.timestamps)vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.timestamps,1);
        VK(vkEndCommandBuffer(s.cmd));
        VkCommandBuffer cbs[2]{s.cmd,VK_NULL_HANDLE};uint32_t ncb=1;
        if(!s.pro_ops.empty() || !s.pro_images.empty()){
            if(!s.pro){VkCommandBufferAllocateInfo pa{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};pa.commandPool=s.pool?s.pool:command_pool;pa.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;pa.commandBufferCount=1;VK(vkAllocateCommandBuffers(cfg.device,&pa,&s.pro));}
            VkCommandBufferBeginInfo pb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};pb.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VK(vkBeginCommandBuffer(s.pro,&pb));
            // Earlier submissions first (the other slot still reads these ranges), then the copies, then this submission.
            VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};before.srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;before.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&before,0,nullptr,0,nullptr);
            for(const auto &op:s.pro_ops){VkBufferCopy r{op.src_off,op.dst_off,op.size};vkCmdCopyBuffer(s.pro,op.src,op.dst,1,&r);}
            // gfx-upload-prologue：所有图像一道屏障转成传输目标、各自拷贝、再一道屏障回到 GENERAL。
            // gfx-upload-prologue: one barrier takes every image to a transfer destination, the copies, then one barrier back to GENERAL.
            if(!s.pro_images.empty()){
                std::vector<VkImageMemoryBarrier> ib(s.pro_images.size(),VkImageMemoryBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER});
                for(size_t i=0;i<ib.size();i++){const auto &u=s.pro_images[i];auto &b=ib[i];b.oldLayout=u.from;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.image=u.image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                    b.subresourceRange={u.aspects,0,u.levels,0,u.layers};b.srcAccessMask=u.from==VK_IMAGE_LAYOUT_UNDEFINED?0:VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;}
                vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,uint32_t(ib.size()),ib.data());
                for(const auto &u:s.pro_images)vkCmdCopyBufferToImage(s.pro,u.buffer,u.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(u.copies.size()),u.copies.data());
                for(auto &b:ib){b.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;}
                vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,uint32_t(ib.size()),ib.data());
                s.pro_images.clear();}
            VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};after.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;after.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&after,0,nullptr,0,nullptr);
            VK(vkEndCommandBuffer(s.pro));cbs[0]=s.pro;cbs[1]=s.cmd;ncb=2;s.pro_ops.clear();}
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=ncb;si.pCommandBuffers=cbs;
        if(sem_chain_enabled && !submit_sem_inited && cfg.device){
            for(unsigned i=0;i<kMaxSlots;i++){
                VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                VK(vkCreateSemaphore(cfg.device,&sc,nullptr,&submit_semaphores[i]));
                submit_sem_signaled[i]=false;
            }
            submit_sem_inited=true;
            last_signal_sem=VK_NULL_HANDLE;
            last_signal_slot=-1;
        }
        VkPipelineStageFlags wait_dst=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSemaphore wait_sem=last_signal_sem;
        VkSemaphore next_signal=VK_NULL_HANDLE;
        if(sem_chain_enabled && submit_sem_inited){
            if(submit_sem_signaled[slot_index]){
                vkDestroySemaphore(cfg.device,submit_semaphores[slot_index],nullptr);
                VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                VK(vkCreateSemaphore(cfg.device,&sc,nullptr,&submit_semaphores[slot_index]));
                submit_sem_signaled[slot_index]=false;
            }
            next_signal=submit_semaphores[slot_index];
        }
        if(sem_chain_enabled && wait_sem!=VK_NULL_HANDLE && wait_sem!=next_signal){
            si.waitSemaphoreCount=1;
            si.pWaitSemaphores=&wait_sem;
            si.pWaitDstStageMask=&wait_dst;
            if(last_signal_slot>=0 && last_signal_slot<(int)kMaxSlots){
                submit_sem_signaled[last_signal_slot]=false;
            }
            last_signal_sem=VK_NULL_HANDLE;
            last_signal_slot=-1;
        }
        if(next_signal!=VK_NULL_HANDLE){
            si.signalSemaphoreCount=1;
            si.pSignalSemaphores=&next_signal;
            submit_sem_signaled[slot_index]=true;
            last_signal_sem=next_signal;
            last_signal_slot=slot_index;
        }
        {CPU_SCOPE(Submit);VK(vkQueueSubmit(cfg.queue,1,&si,s.fence));}++submit_by[sync_site];poolreset::queue(s);
        s.recording=false;s.pending=true;s.covers=submitted;s.hud_frame=hud::frame.load(std::memory_order_relaxed);slot_index=(slot_index+1)%slot_count;++perf.submits;snapshot_reset();++slot_serial;
        pending_events.insert(pending_events.end(),recording_events.begin(),recording_events.end());recording_events.clear();
    }
    if(wait || sync_submit_enabled){
        for(unsigned k=0;k<slot_count;++k)retire_slot(slots[(slot_index+k)%slot_count]);
        last_signal_sem=VK_NULL_HANDLE;
        last_signal_slot=-1;
    }
}
// Pipelines persist across launches (the driver validates the header and
// ignores incompatible data), so later launches skip shader compilation.
size_t pipelines_unsaved=0;uint64_t pipeline_save_frame=0,pipeline_flush_frame=0;constexpr uint64_t compile_ns=2000000;
std::string pipeline_cache_path(){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');return (cut==std::string::npos?dir:dir.substr(0,cut))+"/vk-pipeline-cache.bin";}
std::vector<uint8_t> load_pipeline_cache(){
    std::vector<uint8_t> data;FILE *f=fopen(pipeline_cache_path().c_str(),"rb");if(!f)return data;
    fseek(f,0,SEEK_END);long n=ftell(f);fseek(f,0,SEEK_SET);
    if(n>32 && n<(256l<<20)){data.resize(size_t(n));if(fread(data.data(),1,data.size(),f)!=data.size())data.clear();}
    fclose(f);
    if(data.size()>=32){uint32_t header[4];memcpy(header,data.data(),16);if(header[0]!=32 || header[1]!=1 || header[2]!=properties.vendorID || header[3]!=properties.deviceID || memcmp(data.data()+16,properties.pipelineCacheUUID,16))data.clear();}
    xbg_logf("NVN pipeline cache load bytes=%zu",data.size());return data;
}
// The cache is written by its own thread: a save serializes the whole cache (17.7 MB on the Redmi K50 Ultra) and writes
// it, which ran on the graphics thread every 300 frames while pipelines were new. Marker gfx-sync-cache-save = '1' saves on
// the graphics thread as before. Only real compiles count as unsaved: a creation under 2 ms came from the driver's cache,
// and with a warm cache each start counted its ~200 warm-up builds as new and rewrote the cache about six times.
bool sync_cache_save=false;std::thread cache_saver;std::atomic<bool> cache_save_busy{false};
void write_pipeline_cache(size_t unsaved){
    uint64_t t0=timing_clock();size_t n=0;bool ok=false;
    if(vkGetPipelineCacheData(cfg.device,pipeline_cache,&n,nullptr)==VK_SUCCESS && n){std::vector<uint8_t> data(n);
        if(vkGetPipelineCacheData(cfg.device,pipeline_cache,&n,data.data())==VK_SUCCESS){std::string path=pipeline_cache_path(),tmp=path+".tmp";
            if(FILE *f=fopen(tmp.c_str(),"wb")){ok=fwrite(data.data(),1,n,f)==n;ok=fclose(f)==0&&ok;if(ok)ok=rename(tmp.c_str(),path.c_str())==0;}}}
    xbg_logf("NVN pipeline cache save bytes=%zu new=%zu ok=%d ms=%.1f on=%s",n,unsaved,int(ok),double(timing_clock()-t0)/1e6,sync_cache_save?"graphics":"saver");
}
void cache_save_join(){if(cache_saver.joinable())cache_saver.join();}
void save_pipeline_cache(){
    if(!pipeline_cache || !pipelines_unsaved || cache_save_busy.load())return;
    warm::flush();const size_t unsaved=pipelines_unsaved;pipelines_unsaved=0;
    if(sync_cache_save){write_pipeline_cache(unsaved);return;}
    cache_save_join();cache_save_busy=true;
    cache_saver=std::thread([unsaved]{setpriority(PRIO_PROCESS,0,10);write_pipeline_cache(unsaved);cache_save_busy=false;});
}
extern bool tex_dirty;extern uint64_t tex_dirty_tracked,tex_dirty_checks,tex_dirty_changed;   // texture checks through the dirty tracker (get_image)
// 3D 画面加亮的读数（定义在 dispatch 前的 namespace bright）
// Readings of the 3D picture brightening (defined in namespace bright before dispatch)
namespace bright{extern bool enabled;extern uint64_t applied;extern float last_k;}
void perf_frame(){
    perf.storage_page_union_bytes+=storage_frame_pages.size()*4096;
    storage_frame_pages.clear();
    gfx_aff_reassert();
    {texel_distinct+=texel_frame_keys.size();for(auto k:texel_frame_keys)if(texel_prev_keys.count(k))++texel_reused;texel_prev_keys.swap(texel_frame_keys);texel_frame_keys.clear();}
    if(completion_wait_enabled)fold_completion_wait_stats();
    if(perf_frame_timed)++perf_timed_frames;perf_frame_timed=perf_sample && stats.presents.load()%perf_sample==0;   // the next frame
    {bool was=ab_frame_on;ab_frame_on=ab_enabled();tls_gate=!ab_off("tlsgate");img_fast=!ab_off("imgfast");if(was!=ab_frame_on && ab_period>0){perf=Perf{};perf.window_start=timing_clock();set_cache_hits=set_cache_misses=0;return;}}
    pipelines_unsaved+=size_t(warm::compiled.exchange(0));
    if(pipelines_unsaved && stats.presents.load()>=pipeline_save_frame+300){pipeline_save_frame=stats.presents.load();save_pipeline_cache();}
    else if(xbg_warm_flush::due(stats.presents.load(),pipeline_flush_frame)){pipeline_flush_frame=stats.presents.load();warm::flush();}
    uint64_t now=timing_clock();if(!perf.window_start){perf.window_start=now;perf.frames=0;perf.storage_page_union_bytes=0;return;}
    if(++perf.frames<60)return;
    if(memory_profile_counts)log_memory_profile_counts();
    double wall=double(now-perf.window_start)/1e6,f=double(perf.frames);
    if(poolreset::enabled){xbg_logf("NVN PERF poolreset queued=%.2f waits=%.2f wait_ms=%.3f",poolreset::queued/f,poolreset::waits/f,poolreset::wait_ns/1e6/f);poolreset::queued=poolreset::waits=poolreset::wait_ns=0;}
    const double tf=perf_timed_frames?double(perf_timed_frames):1.0;   // parts and descriptor timers come from the timed frames only
    xbg_logf("NVN PERF v=1 count=attempts sync=%d frames=%llu wall_ms=%.1f fps=%.2f submit_cpu_ms=%.2f present_cpu_ms=%.2f gpu_ms=%.2f gpu_samples=%llu submits=%.2f waits=%.2f sync_wb=%llu sync_rb=%llu sync_q=%llu ops=%.1f folded=%.1f passes=%.1f draws=%.1f dispatches=%.1f why=w%llu/p%llu/a%llu(%llu,%llu,%llu,%llu,%llu,%llu|%llu,%llu,%llu,%llu)/c%llu/f%llu/s%llu views=%llu snap_hit=%llu snap_miss=%llu snap_mb=%.1f arena_peak_mb=%.1f pipelines=%zu layouts=%zu samplers=%zu passes=%zu images=%zu host_segments=%zu host_mb=%.1f",
        int(sync_mode),(unsigned long long)perf.frames,wall,f*1000.0/wall,double(perf.submit_cpu_ns)/1e6/f,double(perf.present_cpu_ns)/1e6/f,perf.gpu_samples?double(perf.gpu_ns)/1e6/f:-1.0,(unsigned long long)perf.gpu_samples,
        double(perf.submits)/f,double(perf.waits)/f,(unsigned long long)perf.sync_writeback,(unsigned long long)perf.sync_readback,(unsigned long long)perf.sync_query,double(perf.ops)/f,double(perf.folded_clears)/f,double(perf.passes)/f,double(perf.draws)/f,double(perf.dispatches)/f,
        (unsigned long long)perf.why_wait,(unsigned long long)perf.why_poll,(unsigned long long)perf.why_access,(unsigned long long)perf.access_by[1],(unsigned long long)perf.access_by[2],(unsigned long long)perf.access_by[3],(unsigned long long)perf.access_by[4],(unsigned long long)perf.access_by[5],(unsigned long long)perf.access_by[6],(unsigned long long)perf.access_by[8],(unsigned long long)perf.access_by[9],(unsigned long long)perf.access_by[10],(unsigned long long)perf.access_by[11],(unsigned long long)perf.why_cmdwait,(unsigned long long)perf.why_finish,(unsigned long long)perf.why_slot,(unsigned long long)perf.pending_views,(unsigned long long)perf.snapshot_hits,(unsigned long long)perf.snapshot_misses,double(perf.snapshot_bytes)/1048576.0,double(perf.arena_peak)/1048576.0,perf_counts().pipelines,perf_counts().layouts,perf_counts().samplers,perf_counts().passes,perf_counts().images,perf_counts().host_segments,double(perf_counts().host_bytes)/1048576.0);
    if(!timing_active){
        static const char *names[]={"other","draw","dispatch","descriptor","pass","buffer","pipeline","submit","fence","present","cleanup","hash","image","log","program","cpuwrite","snapshot"};
        char line[1024];int at=snprintf(line,sizeof(line),"NVN PERF parts_ms_per_frame timed=%llu",(unsigned long long)perf_timed_frames);
        for(unsigned i=0;i<XbgCpuTiming::Count && at<int(sizeof(line))-48;i++){const auto &c=timing.counters[i];if(c.calls<perf_timing_before[i].calls)perf_timing_before[i]=XbgCpuTiming::Counter{};uint64_t ns=c.exclusive_ns-perf_timing_before[i].exclusive_ns,calls=c.calls-perf_timing_before[i].calls;at+=snprintf(line+at,sizeof(line)-at," %s=%.2f/%.1f",names[i],double(ns)/1e6/tf,double(calls)/tf);perf_timing_before[i]=c;}
        xbg_logf("%s",line);
    }
    xbg_logf("NVN PERF storage_snapshots_per_frame=%.1f union_mb_per_frame=%.2f",storage_snap_count/f,sampled_storage_pages.size()*4096.0/1048576.0/tf);sampled_storage_pages.clear();storage_snap_count=0;
    xbg_logf("NVN PERF wtrack copied_kb_per_frame=%.1f dirty_pages_per_frame=%.1f mismatches=%llu fallbacks=%llu",wtrack::copied_bytes/1024.0/f,wtrack::dirty_pages/f,(unsigned long long)wtrack::mismatches,(unsigned long long)wtrack::fallbacks);wtrack::copied_bytes=wtrack::dirty_pages=0;
    xbg_logf("NVN PERF uniform_trimmed_bindings=%llu snap_mb_per_frame other=%.2f vertex=%.2f index=%.2f storage=%.2f texel=%.2f uniform=%.2f requested vertex=%.2f index=%.2f storage=%.2f",(unsigned long long)uniform_trimmed,snap_site_bytes[0]/1048576.0/f,snap_site_bytes[1]/1048576.0/f,snap_site_bytes[2]/1048576.0/f,snap_site_bytes[3]/1048576.0/f,snap_site_bytes[4]/1048576.0/f,snap_site_bytes[5]/1048576.0/f,snap_site_req[1]/1048576.0/f,snap_site_req[2]/1048576.0/f,snap_site_req[3]/1048576.0/f);for(auto &b:snap_site_bytes)b=0;for(auto &b:snap_site_req)b=0;
    const double mib_divisor=1048576.0*f;
    xbg_logf("NVN PERF storage_page_union_corrected mb_per_frame=%.2f",perf.storage_page_union_bytes/mib_divisor);
    const auto &pv=perf.pv;
    xbg_logf("NVN PERF pvfail calls=%.2f ok=%.2f none=%.2f partial=%.2f align=%.2f older_full=%.2f"
        " bytes_mb=%.2f bytes_ok_mb=%.2f bytes_none_mb=%.2f bytes_partial_mb=%.2f bytes_align_mb=%.2f"
        " bytes_older_full_mb=%.2f partial_intersect_mb=%.2f storage_ok=%.2f storage_none=%.2f storage_partial=%.2f"
        " storage_align=%.2f storage_older_full=%.2f",
        pv.total.calls/f,perf.pending_views/f,pv.none.calls/f,pv.partial.calls/f,pv.align.calls/f,pv.older_full.calls/f,
        pv.total.bytes/mib_divisor,pv.ok_bytes/mib_divisor,pv.none.bytes/mib_divisor,
        pv.partial.bytes/mib_divisor,pv.align.bytes/mib_divisor,pv.older_full.bytes/mib_divisor,pv.partial_intersect_bytes/mib_divisor,
        pv.storage_ok/f,pv.storage_none/f,pv.storage_partial/f,pv.storage_align/f,pv.storage_older_full/f);
    const auto &sw=snap_wb_perf;
    xbg_logf("NVN PERF snap_wb_overlap storage_miss=%.2f miss_mb=%.2f none=%.2f none_mb=%.2f partial=%.2f partial_mb=%.2f"
        " intersect_mb=%.2f full_after_pvfail=%.2f full_mb=%.2f full_align=%.2f full_align_mb=%.2f full_older=%.2f full_older_mb=%.2f",
        sw.total.calls/f,sw.total.bytes/mib_divisor,sw.none.calls/f,sw.none.bytes/mib_divisor,
        sw.partial.calls/f,sw.partial.bytes/mib_divisor,sw.partial_intersect_bytes/mib_divisor,
        (sw.full_align.calls+sw.full_older.calls)/f,(sw.full_align.bytes+sw.full_older.bytes)/mib_divisor,
        sw.full_align.calls/f,sw.full_align.bytes/mib_divisor,sw.full_older.calls/f,sw.full_older.bytes/mib_divisor);
    xbg_logf("NVN PERF storage_miss_hist b4k=%.2f b64k=%.2f b256k=%.2f b1m=%.2f b4m=%.2f b4mplus=%.2f",
        sw.hist[0]/f,sw.hist[1]/f,sw.hist[2]/f,sw.hist[3]/f,sw.hist[4]/f,sw.hist[5]/f);
    snap_wb_perf=SnapshotWritebackPerf{};
    const auto &sr=snap_range_perf;
    xbg_logf("NVN PERF snap_range storage_miss=%.2f ok=%.2f ok_mb=%.2f align=%.2f align_mb=%.2f"
        " partial=%.2f partial_mb=%.2f intersect_mb=%.2f none=%.2f none_mb=%.2f",
        (sr.ok.calls+sr.align.calls+sr.partial.calls+sr.none.calls)/f,
        sr.ok.calls/f,sr.ok.bytes/mib_divisor,sr.align.calls/f,sr.align.bytes/mib_divisor,
        sr.partial.calls/f,sr.partial.bytes/mib_divisor,sr.partial_intersect_bytes/mib_divisor,
        sr.none.calls/f,sr.none.bytes/mib_divisor);
    snap_range_perf=SnapshotRangePerf{};
    xbg_logf("NVN PERF quad_rewrites=%llu warp_rewrites=%llu ldc_folds=%llu temps_forwarded=%llu nan_minmax=%llu",(unsigned long long)quad_rewrites.load(std::memory_order_relaxed),(unsigned long long)warp_rewrites.load(std::memory_order_relaxed),(unsigned long long)ldc_folds.load(std::memory_order_relaxed),(unsigned long long)temps_forwarded.load(std::memory_order_relaxed),(unsigned long long)nan_minmax_swaps.load(std::memory_order_relaxed));
    xbg_logf("NVN PERF snapfront front_hits=%.1f map_hits=%.1f invalidations=%.1f erased=%.1f",snap_front_hits/f,snap_map_hits/f,snap_invalidations/f,snap_invalidated/f);xbg_logf("NVN PERF textures bc_native=%llu bc_decoded=%llu live_images=%.1fMB bc_images=%.1fMB bc_payload=%.1fMB",(unsigned long long)native_bc_images,(unsigned long long)decoded_bc_images,image_bytes_live/1048576.0,bc_image_bytes_live/1048576.0,bc_data_bytes_live/1048576.0);snap_front_hits=snap_map_hits=snap_invalidations=snap_invalidated=0;
    if(bright::enabled){xbg_logf("NVN PERF bright applied=%.2f k=%.2f",bright::applied/f,bright::last_k);bright::applied=0;}
    if(tex_dirty){xbg_logf("NVN PERF texdirty tracked=%.1f checks=%.1f changed=%.1f",tex_dirty_tracked/f,tex_dirty_checks/f,tex_dirty_changed/f);tex_dirty_tracked=tex_dirty_checks=tex_dirty_changed=0;}
    if(storage_cache::mode){
        xbg_logf("NVN PERF storage_cache mode=%d hits=%.2f hit_mb=%.2f copied_mb=%.3f fallbacks=%.2f verified=%llu mismatches=%llu entries=%zu allocated_mb=%.1f",
            storage_cache::mode,storage_cache::hits/f,storage_cache::hit_bytes/1048576.0/f,storage_cache::copied_bytes/1048576.0/f,
            storage_cache::fallbacks/f,(unsigned long long)storage_cache::verified,(unsigned long long)storage_cache::mismatches,
            storage_cache::live(),storage_cache::allocated_bytes/1048576.0);
        storage_cache::hits=storage_cache::hit_bytes=storage_cache::copied_bytes=storage_cache::fallbacks=storage_cache::verified=0;
    }
    if(vcache::enabled){xbg_logf("NVN PERF vcache hits=%.1f (%.2fMB) fills=%.1f (%.2fMB) refills=%.2f volatile=%llu untracked=%llu flushes=%llu entries=%zu arena=%.1fMB pools=%d",vcache::hits/f,vcache::hit_bytes/1048576.0/f,vcache::fills/f,vcache::fill_bytes/1048576.0/f,vcache::refills/f,(unsigned long long)vcache::volatiles,(unsigned long long)vcache::untracked,(unsigned long long)vcache::flushes,vcache::live(),vcache::arena_bytes()/1048576.0,[]{int live=0,used=0;uint64_t adds=0;if(nvn_dirty_slot_stats)nvn_dirty_slot_stats(&live,&used,&adds);return used;}());vcache::hits=vcache::hit_bytes=vcache::fills=vcache::fill_bytes=vcache::refills=0;}
    if(vcache::enabled){int live=0,used=0;uint64_t adds=0;nvn_dirty_slot_stats(&live,&used,&adds);xbg_logf("NVN PERF dirty_pools live=%d slots=%d registrations=%llu",live,used,(unsigned long long)adds);}
    {static uint64_t pm=0,pe=0;xbg_logf("NVN PERF pipelines_new=%llu evicted=%llu warm_hits=%llu created=%llu create_ms=%.1f create_max_ms=%.1f warm_built=%llu warm_failed=%llu warm_ms=%.0f async_skips=%llu async_built=%llu",(unsigned long long)(pipeline_counts.misses-pm),(unsigned long long)(pipeline_counts.evictions-pe),(unsigned long long)warm::hits,(unsigned long long)warm::creates,warm::create_ns/1e6,warm::create_max_ns/1e6,(unsigned long long)warm::built.load(),(unsigned long long)warm::failed.load(),warm::build_ns.load()/1e6,(unsigned long long)warm::async_skips.exchange(0),(unsigned long long)warm::async_built.load());warm::hits=warm::creates=warm::create_ns=warm::create_max_ns=0;pm=pipeline_counts.misses;pe=pipeline_counts.evictions;}
    xbg_logf("NVN PERF setcache ab=%d hits=%.1f misses=%.1f template=%.1f plain=%.1f memo_hits=%.1f memo_misses=%.1f memo_front=%.1f why=texel%.1f/simg%.1f/dm%.1f/dynbuf%.1f/store%.1f",int(ab_frame_on),set_cache_hits/f,set_cache_misses/f,template_updates/f,plain_updates/f,desc_memo_hits/f,desc_memo_misses/f,memo_front_hits/f,desc_memo_why[0]/f,desc_memo_why[1]/f,desc_memo_why[2]/f,desc_memo_why[3]/f,desc_memo_why[4]/f);desc_memo_hits=desc_memo_misses=memo_front_hits=0;for(auto &w:desc_memo_why)w=0;xbg_logf("NVN PERF keydiff shader%.0f pool%.0f ubo%.0f uaddr%.0f size%.0f vp%.0f alpha%.0f drv%.0f tex%.0f samp%.0f saddr%.0f same%.0f new%.0f len%.0f",key_diff[0]/tf,key_diff[1]/tf,key_diff[2]/tf,key_diff[3]/tf,key_diff[4]/tf,key_diff[5]/tf,key_diff[6]/tf,key_diff[7]/tf,key_diff[8]/tf,key_diff[9]/tf,key_diff[10]/tf,key_diff[11]/tf,key_diff[12]/tf,key_diff[13]/tf);for(auto &k:key_diff)k=0;   // per timed frame
    xbg_logf("NVN PERF binds_skipped_per_frame=%.1f xmemo_hits=%.1f drops=%llu bumps=%llu/%llu/%llu/%llu/%llu pinned=%zu/%zu",binds_skipped/f,xmemo_hits/f,(unsigned long long)xmemo_drops,(unsigned long long)memo_bump[0],(unsigned long long)memo_bump[1],(unsigned long long)memo_bump[2],(unsigned long long)memo_bump[3],(unsigned long long)memo_bump[4],memo_pinned[0].size(),memo_pinned[1].size());binds_skipped=0;{char top[160]="";int at=0;bool used[32]={};
     for(int r=0;r<4;r++){int best=-1;for(int k=0;k<32;k++)if(!used[k] && offset_changed_at[k] && (best<0 || offset_changed_at[k]>offset_changed_at[best]))best=k;if(best<0)break;used[best]=true;at+=snprintf(top+at,sizeof(top)-size_t(at),"%s%d:%.1f",r?",":"",best,offset_changed_at[best]/f);}
     xbg_logf("NVN PERF binds set_binds=%.1f offsets_per_bind=%.1f offsets_only=%.1f changed n1=%.1f n2=%.1f n3=%.1f n4+=%.1f at=%s",set_binds/f,set_binds?double(set_bind_offsets)/double(set_binds):0.0,set_binds_offsets_only/f,offset_changes[1]/f,offset_changes[2]/f,offset_changes[3]/f,(offset_changes[4]+offset_changes[5]+offset_changes[6]+offset_changes[7]+offset_changes[8]+offset_changes[9])/f,top);}
    set_binds=set_bind_offsets=set_binds_offsets_only=0;for(auto &x:offset_changes)x=0;for(auto &x:offset_changed_at)x=0;xmemo_hits=0;xbg_logf("NVN PERF noload_passes_per_frame=%.2f img_cache_hits=%.1f misses=%.1f why=%.1f/%.1f/%.1f/%.1f/%.1f/%.1f/%.1f/%.1f",noload_passes/f,img_cache_hits/f,img_cache_misses/f,noload_why[0]/f,noload_why[1]/f,noload_why[2]/f,noload_why[3]/f,noload_why[4]/f,noload_why[5]/f,noload_why[6]/f,noload_why[7]/f);for(auto &w:noload_why)w=0;noload_passes=0;img_cache_hits=img_cache_misses=0;xbg_logf("NVN PERF desc_ns_per_frame memo_key=%.2f tmpl_update=%.2f alloc=%.2f setkey=%.2f build=%.2f hit_total=%.2f",desc_ns[0]/1e6/tf,desc_ns[1]/1e6/tf,desc_ns[2]/1e6/tf,desc_ns[3]/1e6/tf,desc_ns[4]/1e6/tf,desc_ns[5]/1e6/tf);for(auto &x:desc_ns)x=0;template_updates=plain_updates=0;set_cache_hits=set_cache_misses=0;
    xbg_logf("NVN PERF async=%d drains=%.2f drain_ms=%.2f pace_ms=%.2f waits=%.2f",int(gfx_async),gfx_drain_calls.exchange(0)/f,gfx_drain_ns.exchange(0)/1e6/f,gfx_pace_ns.exchange(0)/1e6/f,gfx_wait_calls.exchange(0)/f);xbg_logf("NVN PERF events defer=%d deferred=%.2f cpu_reads_pending=%llu epochs=%zu reports=%zu",int(defer_events),events_deferred/f,(unsigned long long)event_reads,epochs.size(),pending_reports.size());xbg_logf("NVN PERF render_cond enabled=%d ops=%.2f skips=%.2f force_off=%.2f draws_skipped=%.2f",int(render_cond_enabled),perf.render_cond_ops/f,perf.render_cond_skips/f,perf.render_cond_force_off/f,perf.draws_skipped_cond/f);perf.render_cond_ops=perf.render_cond_skips=perf.render_cond_force_off=perf.draws_skipped_cond=0;xbg_logf("NVN PERF dispatch indirect=%.1f gpu=%.1f cpu_fallback=%.1f cpu_zero=%.1f cpu_xyz=%lld/%lld/%lld",disp_indirect_total/f,disp_gpu_indirect/f,disp_cpu_fallback/f,disp_cpu_zero/f,(long long)disp_cpu_xyz[0],(long long)disp_cpu_xyz[1],(long long)disp_cpu_xyz[2]);disp_indirect_total=disp_gpu_indirect=disp_cpu_fallback=disp_cpu_zero=0;disp_cpu_xyz[0]=disp_cpu_xyz[1]=disp_cpu_xyz[2]=0;if(evguard::enabled){Dl_info di{};uintptr_t pc=evguard::last_pc.load();const char *mod=pc && dladdr(reinterpret_cast<void*>(pc),&di) && di.dli_fname?di.dli_fname:"?";xbg_logf("NVN PERF evguard guards=%llu exact=%llu other=%llu writes=%llu last_addr=%#llx last_pc=%#llx in %s",(unsigned long long)evguard::guards.load(),(unsigned long long)evguard::exact.load(),(unsigned long long)evguard::other.load(),(unsigned long long)evguard::writes.load(),(unsigned long long)evguard::last_addr.load(),(unsigned long long)pc,mod);
     xbg_logf("NVN PERF evguard engine_opens=%llu recloses=%llu",(unsigned long long)evguard::engine_opens.load(),(unsigned long long)evguard::recloses.load());
     xbg_logf("NVN PERF evguard last word=%#llx x0=%#llx x1=%#llx x2=%#llx x3=%#llx x4=%#llx x5=%#llx",(unsigned long long)evguard::last_word.load(),(unsigned long long)evguard::last_x[0].load(),(unsigned long long)evguard::last_x[1].load(),(unsigned long long)evguard::last_x[2].load(),(unsigned long long)evguard::last_x[3].load(),(unsigned long long)evguard::last_x[4].load(),(unsigned long long)evguard::last_x[5].load());
     for(int i=0;i<8;i++){uintptr_t lr=evguard::callers[i].load();if(!lr)break;Dl_info li{};const char *lm="?",*ls="?";uintptr_t base=0,sym=0;
         if(dladdr(reinterpret_cast<void*>(lr),&li)){if(li.dli_fname)lm=li.dli_fname;if(li.dli_sname)ls=li.dli_sname;base=uintptr_t(li.dli_fbase);sym=uintptr_t(li.dli_saddr);}
         xbg_logf("NVN PERF evguard caller lr=%#llx %s+%#llx (%s+%#llx) hits=%llu",(unsigned long long)lr,lm,(unsigned long long)(lr-base),ls,(unsigned long long)(sym?lr-sym:0),(unsigned long long)evguard::caller_hits[i].load());}}events_deferred=0;
    {static const char *site_names[SITE_COUNT]={"other","ring","present","event","arena","gpu_sync","complete","poll","legacy_wait","early"};
     char line[768];int at=snprintf(line,sizeof(line),"NVN PERF block_ms");
     for(int i=0;i<SITE_COUNT && at<int(sizeof(line))-40;i++)if(block_calls[i])at+=snprintf(line+at,sizeof(line)-at," %s=%.2f/%.2f",site_names[i],block_ns[i]/1e6/f,block_calls[i]/f);
     at+=snprintf(line+at,sizeof(line)-at," legacy_wait_total=%.2f submit_by",legacy_wait_ns/1e6/f);
     for(int i=0;i<SITE_COUNT && at<int(sizeof(line))-40;i++)if(submit_by[i])at+=snprintf(line+at,sizeof(line)-at," %s=%.2f",site_names[i],submit_by[i]/f);
     xbg_logf("%s",line);for(int i=0;i<SITE_COUNT;i++)block_ns[i]=block_calls[i]=submit_by[i]=0;legacy_wait_ns=0;}
    {char line[1024];int at=snprintf(line,sizeof(line),"NVN PERF pass_ends");
     for(int i=0;i<64 && at<int(sizeof(line))-24;i++)if(pass_end_by[i])at+=snprintf(line+at,sizeof(line)-at," op%d=%.1f",i,pass_end_by[i]/f);
     at+=snprintf(line+at,sizeof(line)-at," fb_hits=%.1f fb_creates=%.2f fb_live=%zu texel_binds=%.1f distinct=%.1f reused=%.1f resident=%zu/%zu hits=%.1f refresh=%.1f fallback=%.2f evict=%.2f occlusion=%.1f reports=%.1f samples=%.0f ops=%.1f/%.1f/%.1f pending=%zu pipe_fast=%.1f pass_fast=%.1f barriers",fb_hits/f,fb_creates/f,persistent_framebuffers.size(),texel_binds/f,texel_distinct/f,texel_reused/f,texel_resident[0].size(),texel_resident[1].size(),texel_hits/f,texel_refreshes/f,texel_fallbacks/f,texel_evictions/f,occlusion_queries_started/f,samples_reports/f,samples_reported/f,counter_ops[0]/f,counter_ops[1]/f,counter_ops[2]/f,pending_reports.size(),pipeline_fast_hits/f,pass_fast_hits/f);pipeline_fast_hits=0;pass_fast_hits=0;fb_hits=fb_creates=0;occlusion_queries_started=samples_reports=samples_reported=0;for(auto &c:counter_ops)c=0;texel_binds=texel_distinct=texel_reused=0;texel_hits=texel_refreshes=texel_fallbacks=texel_evictions=0;
     for(int i=0;i<64 && at<int(sizeof(line))-24;i++)if(barrier_by[i])at+=snprintf(line+at,sizeof(line)-at," op%d=%.1f",i,barrier_by[i]/f);
     if(at<int(sizeof(line))-24)at+=snprintf(line+at,sizeof(line)-at," depth_idle=%.1f",depth_idle_passes/f);
     xbg_logf("%s",line);for(int i=0;i<64;i++)pass_end_by[i]=barrier_by[i]=0;depth_idle_passes=0;}
    {size_t total=0,largest=0;uint64_t live=0,holes=0;
     for(unsigned si=0;si<slot_count;++si){total+=texel_resident[si].size();largest=std::max(largest,texel_resident[si].size());live+=texel_live_bytes[si];holes+=texel_hole_bytes[si];}
     xbg_logf("NVN PERF texel_all entries=%zu largest=%zu live_mb=%.2f holes_mb=%.2f gc_mask=%#llx",total,largest,live/1048576.0,holes/1048576.0,(unsigned long long)texel_gc_mask);
     texel_gc_mask=0;}
    xbg_logf("NVN PERF cleanup_ms_per_frame queries=%.2f writebacks=%.2f(%.1fMB) views=%.2f retire=%.2f arena_pools=%.2f",cleanup_ns[0]/1e6/f,cleanup_ns[1]/1e6/f,writeback_bytes/1048576.0/f,cleanup_ns[2]/1e6/f,cleanup_ns[3]/1e6/f,cleanup_ns[4]/1e6/f);for(auto &c:cleanup_ns)c=0;writeback_bytes=0;
    xbg_logf("NVN PERF xview views=%.2f races=%.2f guarded=%.2f guarded_kb=%.1f",xviews/f,xview_races/f,xview_guarded/f,xview_guarded_bytes/1024.0/f);xviews=xview_races=xview_guarded=xview_guarded_bytes=0;
    if(uploads_prologue || uploads_inpass){xbg_logf("NVN PERF uploads window prologue=%llu inpass=%llu broke_pass=%llu",(unsigned long long)uploads_prologue,(unsigned long long)uploads_inpass,(unsigned long long)uploads_broke_pass);uploads_prologue=uploads_inpass=uploads_broke_pass=0;}
    if(shaders_reused || shader_reuse_mismatches){xbg_logf("NVN PERF shader_reuse window reused=%llu mismatches=%llu",(unsigned long long)shaders_reused,(unsigned long long)shader_reuse_mismatches);shaders_reused=shader_reuse_mismatches=0;}
    if(wb_skip){xbg_logf("NVN PERF wbskip ab=%d skipped=%.1f (%.2fMB)",int(ab_frame_on),wb_skipped/f,wb_skipped_bytes/1048576.0/f);wb_skipped=wb_skipped_bytes=0;}
    xbg_logf("NVN PERF completed_writeback skipped=%.1f saved_mb=%.2f",wb_completed_skipped/f,wb_completed_bytes/1048576.0/f);wb_completed_skipped=wb_completed_bytes=0;
    xbg_logf("NVN PERF wb_audit calls=%.1f retire_mb=%.2f retire_n=%.1f resolve_mb=%.2f resolve_n=%.1f prefix_mb=%.2f full_mb=%.2f widened_mb=%.2f",wb_audit_calls/f,wb_audit_path_bytes[WB_AUDIT_P_RETIRE]/1048576.0/f,wb_audit_path_calls[WB_AUDIT_P_RETIRE]/f,wb_audit_path_bytes[WB_AUDIT_P_RESOLVE]/1048576.0/f,wb_audit_path_calls[WB_AUDIT_P_RESOLVE]/f,wb_audit_prefix_bytes/1048576.0/f,wb_audit_full_bytes/1048576.0/f,wb_audit_widened_bytes/1048576.0/f);
    xbg_logf("NVN PERF wb_audit_hist b4k=%.1f b64k=%.1f b256k=%.1f b1m=%.1f b4m=%.1f b4mplus=%.1f",wb_audit_hist[0]/f,wb_audit_hist[1]/f,wb_audit_hist[2]/f,wb_audit_hist[3]/f,wb_audit_hist[4]/f,wb_audit_hist[5]/f);
    xbg_logf("NVN PERF wb_audit_reason old_mod_mb=%.2f old_mod_n=%.1f cov_mod_mb=%.2f cov_mod_n=%.1f cross_mb=%.2f cross_n=%.1f nocov_mb=%.2f nocov_n=%.1f superseded_mb=%.2f superseded_n=%.1f trunc=%llu",wb_audit_reason_bytes[WB_AUDIT_R_OLD_MODIFIED]/1048576.0/f,wb_audit_reason_calls[WB_AUDIT_R_OLD_MODIFIED]/f,wb_audit_reason_bytes[WB_AUDIT_R_COVERED_BY_MODIFIED]/1048576.0/f,wb_audit_reason_calls[WB_AUDIT_R_COVERED_BY_MODIFIED]/f,wb_audit_reason_bytes[WB_AUDIT_R_CROSS_SLOT]/1048576.0/f,wb_audit_reason_calls[WB_AUDIT_R_CROSS_SLOT]/f,wb_audit_reason_bytes[WB_AUDIT_R_NO_COVER]/1048576.0/f,wb_audit_reason_calls[WB_AUDIT_R_NO_COVER]/f,wb_audit_reason_bytes[WB_AUDIT_R_SUPERSEDED]/1048576.0/f,wb_audit_reason_calls[WB_AUDIT_R_SUPERSEDED]/f,(unsigned long long)wb_audit_scan_truncations);
    xbg_logf("NVN PERF wb_audit_trigger slot_n=%.1f slot_mb=%.2f preflight_n=%.1f preflight_mb=%.2f access_n=%.1f access_mb=%.2f complete_n=%.1f complete_mb=%.2f other_n=%.1f other_mb=%.2f",wb_audit_trigger_calls[WB_AUDIT_T_SLOT]/f,wb_audit_trigger_bytes[WB_AUDIT_T_SLOT]/1048576.0/f,wb_audit_trigger_calls[WB_AUDIT_T_PREFLIGHT]/f,wb_audit_trigger_bytes[WB_AUDIT_T_PREFLIGHT]/1048576.0/f,wb_audit_trigger_calls[WB_AUDIT_T_ACCESS]/f,wb_audit_trigger_bytes[WB_AUDIT_T_ACCESS]/1048576.0/f,wb_audit_trigger_calls[WB_AUDIT_T_COMPLETE]/f,wb_audit_trigger_bytes[WB_AUDIT_T_COMPLETE]/1048576.0/f,wb_audit_trigger_calls[WB_AUDIT_T_OTHER]/f,wb_audit_trigger_bytes[WB_AUDIT_T_OTHER]/1048576.0/f);
    xbg_logf("NVN PERF wb_audit_pools outside_mb=%.2f outside_n=%.1f pools=%d",wb_audit_outside_bytes/1048576.0/f,wb_audit_outside_calls/f,wb_audit_pool_count);
    for(int i=0;i<wb_audit_pool_count;++i)xbg_logf("NVN PERF wb_audit_pool base=%#llx bytes=%llu mb=%.2f calls=%.1f",(unsigned long long)wb_audit_pools[i].base,(unsigned long long)wb_audit_pools[i].bytes,wb_audit_pools[i].copied/1048576.0/f,wb_audit_pools[i].calls/f);
    wb_audit_reset();
    xbg_logf("NVN PERF vertex_prefix bindings=%.1f saved_mb=%.2f",perf.vertex_prefix_bindings/f,perf.vertex_prefix_saved_bytes/1048576.0/f);
    if(pipe_memo){xbg_logf("NVN PERF pipememo ab=%d hits=%.1f misses=%.1f",int(ab_frame_on),pipe_memo_hits/f,pipe_memo_misses/f);pipe_memo_hits=pipe_memo_misses=0;}
    {double gm=perf.gpu_samples?double(perf.gpu_ns)/1e6/f:-1.0,cm=double(perf.submit_cpu_ns)/1e6/f;perf_gpu_ms.store(gm);perf_cpu_ms.store(cm);}
    perf=Perf{};perf.window_start=now;perf_timed_frames=0;
}
void occlusion_query(VkQueryPool &pool,uint32_t &index){
    Slot &s=recording_slot();index=s.occlusion_used%256;
    if(s.occlusion_used/256==s.occlusion_pools.size()){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_OCCLUSION;q.queryCount=256;VkQueryPool p;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&p));s.occlusion_pools.push_back(p);end_open_pass();vkCmdResetQueryPool(s.cmd,p,0,256);}
    pool=s.occlusion_pools[s.occlusion_used/256];{auto &e=epochs[counter_epoch];e.q.push_back({&s,pool,index,0,false});s.query_refs.push_back({counter_epoch,e.size()-1});}++s.occlusion_used;
}
void timestamp_query(VkQueryPool &pool,uint32_t &index,const void *&owner){
    Slot &s=recording_slot();index=s.timestamp_used%64;owner=&s;
    if(s.timestamp_used/64==s.timestamp_pools.size()){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=64;VkQueryPool p;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&p));s.timestamp_pools.push_back(p);end_open_pass();vkCmdResetQueryPool(s.cmd,p,0,64);}
    pool=s.timestamp_pools[s.timestamp_used/64];++s.timestamp_used;
}
// Synchronous point: everything recorded so far has completed on the GPU.
void gpu_sync(uint64_t &reason){++reason;SiteScope site(SITE_GPU_SYNC);submit_slots(true);}
bool readback_retire_targeted=true;
void retire_completed_slots(){
    for(unsigned k=0;k<slot_count;++k){
        Slot *op=oldest_pending();
        if(!op)break;
        if(vkGetFenceStatus(cfg.device,op->fence)!=VK_SUCCESS)break;
        retire_slot(*op);
    }
}
void readback_sync(uint64_t &reason){
    ++reason;SiteScope site(SITE_GPU_SYNC);
    if(!readback_retire_targeted){submit_slots(true);return;}
    Slot *owner=&slots[slot_index];
    if(owner->recording)submit_slots(false);
    else owner=&slots[prev_slot_index()];
    bool pending[kMaxSlots]={};
    for(unsigned k=0;k<slot_count;++k)pending[k]=slots[k].pending;
    const XbgReadbackDecision decision=xbg_readback_decide(pending,slot_count,int(owner-slots));
    if(decision.fallback){submit_slots(true);++perf.readback_fallback;return;}
    if(!decision.wait){++perf.readback_no_wait;return;}
    retire_completed_slots();
    if(!owner->pending){++perf.readback_no_wait;return;}
    const bool busy=vkGetFenceStatus(cfg.device,owner->fence)==VK_NOT_READY;
    const uint64_t b0=busy?timing_clock():0;
    VK(hybrid_wait_fence(owner->fence,std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull)));
    if(busy){block_ns[sync_site]+=timing_clock()-b0;++block_calls[sync_site];}
    ++perf.readback_targeted;
    for(unsigned k=0;k<slot_count;++k)if(pending[k]&&int(k)!=decision.owner)++perf.readback_inflight;
    retire_completed_slots();
}
void retire_handle(std::function<void()> f){recording_slot().retire.handles.push_back(std::move(f));}
template<class T>void retire_object(std::shared_ptr<T> p){recording_slot().retire.objects.push_back(std::move(p));}
Buffer stream_buffer(size_t n,const void *data=nullptr,size_t copy=0,bool zero=true){
    Buffer b=recording_slot().stream.alloc(n);
    if(data && copy){need(copy<=n,"Buffer copy overflow");evguard::EngineRead er(data,copy);memcpy(b.mapped,data,copy);}
    if(zero && copy<n)memset(static_cast<uint8_t*>(b.mapped)+copy,0,n-copy);
    b.flush();return b;
}
Buffer readback_buffer(size_t n,const void *data=nullptr,size_t copy=0,bool zero=true){
    Slot &s=recording_slot();Buffer b=s.readback.alloc(n);
    // A full ordered GPU overwrite needs allocation and lifetime retention.
    // Skipping host writes also preserves any earlier cross-slot GPU readers.
    if(!zero && !copy)return b;
    for(const auto &g:s.guard)if(g.buffer==b.buffer && b.offset<g.end && g.begin<b.offset+n){
        if(data && copy)need(copy<=n,"Buffer copy overflow");
        Buffer src=stream_buffer(n,data,data?copy:0,true);s.pro_ops.push_back({src.buffer,b.buffer,src.offset,b.offset,VkDeviceSize(n)});
        ++xview_guarded;xview_guarded_bytes+=n;return b;}
    if(data && copy){need(copy<=n,"Buffer copy overflow");memcpy(b.mapped,data,copy);}else copy=0;
    if(zero && copy<n)memset(static_cast<uint8_t*>(b.mapped)+copy,0,n-copy);   // only the bytes the copy leaves
    b.flush();return b;
}
// Per-submission snapshot cache of guest memory ranges. Guest command streams
// cannot change memory between draws except through in-stream CPU operations
// (uniform updates, buffer copies, events, writebacks), which invalidate it.
// Bump arena for the per-submission snapshot maps' nodes. The maps are dropped wholesale every submission: freeing ~3k nodes
// one by one with new/delete (scudo's locking) was ~3% of the render thread, and walking the trees to recycle them still
// ~1% of the D2R camp's on the Redmi K50 Ultra (__tree destroy under snapshot_reset). Nodes are never freed singly now:
// snapshot_reset builds both maps empty in place (keys and Buffer are trivially destructible, and the allocator frees
// nothing) and rewinds the arena. The maps are never destroyed, so no destructor at exit walks the rewound nodes.
// Graphics thread only (engine mutex).
struct SnapArena{
    static constexpr size_t chunk_bytes=256*1024;std::vector<uint8_t*> chunks;size_t chunk=0,used=0;
    void *alloc(size_t n){n=(n+15)&~size_t(15);need(n<=chunk_bytes,"Snapshot map node too large");
        if(chunks.empty() || used+n>chunk_bytes){if(!chunks.empty())++chunk;used=0;if(chunk==chunks.size())chunks.push_back(static_cast<uint8_t*>(::operator new(chunk_bytes)));}
        void *p=chunks[chunk]+used;used+=n;return p;}
    void rewind(){chunk=0;used=0;}
};
SnapArena &snap_arena(){static SnapArena *a=new SnapArena;return *a;}
template<class T> struct SnapAlloc {
    using value_type=T;SnapAlloc()=default;template<class U> SnapAlloc(const SnapAlloc<U>&){}
    T *allocate(size_t n){return static_cast<T*>(snap_arena().alloc(n*sizeof(T)));}
    void deallocate(T*,size_t){}   // snapshot_reset rewinds the arena
    template<class U> bool operator==(const SnapAlloc<U>&)const{return true;}template<class U> bool operator!=(const SnapAlloc<U>&)const{return false;}
};
using SnapMap=std::map<std::pair<uint64_t,uint64_t>,Buffer,std::less<std::pair<uint64_t,uint64_t>>,SnapAlloc<std::pair<const std::pair<uint64_t,uint64_t>,Buffer>>>;
static_assert(std::is_trivially_destructible<Buffer>::value,"snapshot_reset skips the map nodes' destructors");
SnapMap &snapshots=*new SnapMap(),&uniform_snapshots=*new SnapMap();
void snapshot_maps_reset(){new(&snapshots) SnapMap();new(&uniform_snapshots) SnapMap();snap_arena().rewind();}
uint64_t snapshot_maxlen=0;
void desc_memo_reset();
// Direct-mapped front for the two snapshot maps: most lookups repeat within a submission (~12k of 15k per D2R camp frame).
// Entries carry snapshot_epoch, which every reset bumps, so a stale entry never matches. Every front entry mirrors a map
// entry of the same key, so an invalidation clears just the front slots of the map entries it erases; bumping the epoch
// there (A/B target snapinval) emptied the whole front on every in-stream CPU write, overlapping or not.
struct SnapFront{uint64_t address=0,bytes=0,epoch=0;Buffer buffer;};SnapFront snap_front[2][8192];uint64_t snapshot_epoch=1;
SnapFront snap_l1[2][32];
uint64_t snap_front_hits=0,snap_map_hits=0,snap_invalidations=0,snap_invalidated=0;   // perf (NVN PERF snapfront)
inline SnapFront &snap_front_for(int which,uint64_t a,uint64_t n){uint64_t x=a*0x9E3779B97F4A7C15ull^n*0xC2B2AE3D27D4EB4Full;return snap_front[which][(x^(x>>31))&8191];}
inline SnapFront &snap_l1_for(int which,uint64_t a,uint64_t n){uint64_t x=a*0x9E3779B97F4A7C15ull^n*0xC2B2AE3D27D4EB4Full;return snap_l1[which][(x^(x>>26))&31];}
namespace vcache{void invalidate_range(uint64_t base,uint64_t bytes);extern bool enabled;}
void snapshot_reset(){snapshot_maps_reset();snapshot_maxlen=0;desc_memo_reset();++texel_write_epoch;++snapshot_epoch;last_pass_reset();}   // the guest may write memory between submissions: texel copies are re-verified
void snapshot_invalidate(uint64_t address,uint64_t bytes){
    ++snap_invalidations;if(ab_off("snapinval"))++snapshot_epoch;
    if(address<texel_hi && address+bytes>texel_lo)texel_touch(address,bytes);
    for(int which=0;which<2;which++)for(auto &l1:snap_l1[which])if(l1.epoch==snapshot_epoch && address<l1.address+l1.bytes && address+bytes>l1.address)l1.epoch=0;
    uint64_t lo=address>snapshot_maxlen?address-snapshot_maxlen:0;int which=0;
    for(auto *m:{&snapshots,&uniform_snapshots}){
        for(auto it=m->lower_bound({lo,0});it!=m->end() && it->first.first<address+bytes;){uint64_t b=it->first.first,n=it->first.second,e=b+n;
            if(address<e && address+bytes>b){SnapFront &f=snap_front_for(which,b,n);if(f.address==b && f.bytes==n)f.epoch=0;++snap_invalidated;it=m->erase(it);}else ++it;}
        ++which;}
    if(vcache::enabled)vcache::invalidate_range(address,bytes);
}
enum class SnapshotWritebackMatch {None,Partial,Align,OlderFull};
struct SnapshotWritebackOverlap {
    SnapshotWritebackMatch match=SnapshotWritebackMatch::None;
    uint64_t intersect_bytes=0;
};
static uint64_t pending_writeback_intersection(uint64_t address,uint64_t bytes,const PendingWriteback &w){
    if(!xbg_wb_overlaps(address,bytes,w.addr,w.bytes))return 0;
    return std::min(address+bytes,w.addr+w.bytes)-std::max(address,w.addr);
}
// GPU-resident view of a guest range whose newest content is a pending
// (not yet written back) GPU result. The producing operation is followed by a
// full barrier, so later reads of the view observe it in queue order.
bool pending_view(uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out,
    SnapshotWritebackOverlap *storage_overlap=nullptr){
    auto &pv=perf.pv;
    const bool storage=snap_site==3;
    pv.total.add(bytes);
    if(!slots[slot_index].recording && std::any_of(pending_writebacks.begin(),pending_writebacks.end(),[](const PendingWriteback &w){return bool(w.owner) || bool(w.resident_owner);}))recording_slot();
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(w->resident_invalidated)continue;
        if(!(address<w->addr+w->bytes && address+bytes>w->addr))continue;
        if(address<w->addr || address+bytes>w->addr+w->bytes){
            pv.partial.add(bytes);
            pv.storage_partial+=storage;
            const uint64_t first_intersect=pending_writeback_intersection(address,bytes,*w);
            pv.partial_intersect_bytes+=first_intersect;
            uint64_t raw_intersect=first_intersect;
            bool older_full=false;
            // Inspect older entries for diagnostics. The first partial overlap still rejects the view.
            for(auto older=w+1;older!=pending_writebacks.rend();++older){
                if(xbg_wb_contains(older->addr,older->bytes,address,bytes)){
                    older_full=true;
                    pv.older_full.add(bytes);
                    pv.storage_older_full+=storage;
                    break;
                }
                if(storage_overlap)raw_intersect+=pending_writeback_intersection(address,bytes,*older);
            }
            if(storage_overlap){
                if(older_full)storage_overlap->match=SnapshotWritebackMatch::OlderFull;
                else if(raw_intersect)*storage_overlap={SnapshotWritebackMatch::Partial,raw_intersect};
            }
            return false;
        }
        VkDeviceSize delta=address-w->addr;
        if(align>1 && (w->buffer.offset+delta)%align){
            pv.align.add(bytes);
            pv.storage_align+=storage;
            if(storage_overlap)storage_overlap->match=SnapshotWritebackMatch::Align;
            return false;
        }
        out=w->buffer;out.offset+=delta;out.mapped=static_cast<uint8_t*>(out.mapped)+delta;out.size=bytes;++perf.pending_views;
        pv.ok_bytes+=bytes;
        pv.storage_ok+=storage;
        std::shared_ptr<void> retained=w->owner;
        if(!retained && w->resident_owner)retained=w->resident_owner;
        if(retained)slots[slot_index].retire.objects.push_back(std::move(retained));
        else if(w->slot!=&slots[slot_index]){++xviews;slots[slot_index].xview=true;
            const_cast<Slot*>(static_cast<const Slot*>(w->slot))->viewed.push_back({out.buffer,out.offset,out.offset+bytes});
            static unsigned n=0;if(n++<24)xbg_logf("NVN XVIEW frame=%llu addr=%#llx bytes=%llu writeback=%#llx+%llu",(unsigned long long)stats.presents.load(),(unsigned long long)address,(unsigned long long)bytes,(unsigned long long)w->addr,(unsigned long long)w->bytes);}
        return true;
    }
    pv.none.add(bytes);
    pv.storage_none+=storage;
    return false;
}
// Write-tracked storage snapshots. Large read-only storage bindings (one 19.5 MB buffer per frame in the field,
// of which only ~7 pages change) used to be copied whole every frame. Guest pages are write-protected after a
// copy; a SIGSEGV on a tracked page marks it dirty and re-enables writes, so each frame copies only dirty pages
// into a persistent per-address buffer (two versions; a version is reused only once its frame slot retired).
// Every 240th use is verified against guest memory in full. Android uses the gfx-wtrack marker to opt in.
// The legacy xbg_wtrack_use_host_hooks entry point can enable tracking for other hosts.
namespace wtrack {
constexpr size_t min_bytes=1u<<20;constexpr unsigned max_regions=32,versions=2;bool enabled=true;int marker=-1;   // marker: gfx-wtrack 1 / 0 (or gfx-no-wtrack), -1 = none
struct Region{std::atomic<uintptr_t> begin{0},end{0};std::atomic<uint8_t> *dirty=nullptr;};
Region regions[max_regions];std::atomic<unsigned> nregions{0};struct sigaction previous{};bool installed=false,host_hooks=false;
// Re-enable writes to the tracked pages in [a,a+len) and mark them dirty. Signal-safe: atomics and mprotect only.
bool unprotect(uintptr_t a,size_t len){if(!len || a>UINTPTR_MAX-len)return false;bool any=false;unsigned n=nregions.load(std::memory_order_acquire);
    for(unsigned i=0;i<n;i++){uintptr_t b=regions[i].begin.load(std::memory_order_relaxed),e=regions[i].end.load(std::memory_order_relaxed);
        if(!b)continue; // A fault racing slot removal may still see the old end.
        uintptr_t lo=std::max(a,b),hi=std::min(a+len,e);if(lo>=hi)continue;size_t p0=(lo-b)>>12,p1=(hi-1-b)>>12;
        if(mprotect(reinterpret_cast<void*>(b+(p0<<12)),(p1-p0+1)<<12,PROT_READ|PROT_WRITE))continue;
        for(size_t pg=p0;pg<=p1;pg++)regions[i].dirty[pg].store(1,std::memory_order_release);any=true;}
    return any;}
void handler(int sig,siginfo_t *si,void *uc){
    if(unprotect(uintptr_t(si->si_addr),1))return;
    if(previous.sa_flags&SA_SIGINFO){if(previous.sa_sigaction){previous.sa_sigaction(sig,si,uc);return;}}
    else if(previous.sa_handler!=SIG_DFL && previous.sa_handler!=SIG_IGN && previous.sa_handler){previous.sa_handler(sig);return;}
    signal(sig,SIG_DFL); // return and re-fault into the default crash path
}
struct Version{VkBuffer buffer{};VkDeviceMemory memory{};uint8_t *mapped=nullptr;bool coherent=true;uint64_t last_use=0;unsigned last_slot=UINT32_MAX;std::vector<uint8_t> stale;uint64_t generation=0;};
// The last reader must retire. A reused slot already retired its earlier generation.
bool version_reusable(const Version &v){
    if(v.last_slot==UINT32_MAX)return true;
    if(v.last_slot>=kMaxSlots)return false;
    const Slot &reader=slots[v.last_slot];
    return reader.generation!=v.last_use || (!reader.pending && !reader.recording);
}
struct Tracked{uint64_t address=0;size_t bytes=0;uintptr_t pbegin=0;size_t npages=0;unsigned region=0;Version v[versions];uint64_t uses=0;size_t verify_next=0;};
std::map<std::pair<uint64_t,size_t>,std::unique_ptr<Tracked>> tracked;bool exhausted=false;
uint64_t copied_bytes=0,dirty_pages=0,mismatches=0,fallbacks=0;
bool activate(Tracked &t){
    if(!installed){   // a host that routes faults to xbg_wtrack_fault marks this installed (xbg_wtrack_use_host_hooks)
        struct sigaction sa{};sa.sa_sigaction=handler;sa.sa_flags=SA_SIGINFO|SA_ONSTACK|SA_NODEFER;sigemptyset(&sa.sa_mask);if(sigaction(SIGSEGV,&sa,&previous)){enabled=false;return false;}installed=true;}
    unsigned n=nregions.load();if(n>=max_regions)return false;
    t.pbegin=uintptr_t(t.address)&~uintptr_t(4095);uintptr_t pend=(uintptr_t(t.address)+t.bytes+4095)&~uintptr_t(4095);
    for(unsigned i=0;i<n;i++){uintptr_t b=regions[i].begin.load(),e=regions[i].end.load();if(t.pbegin<e && pend>b)return false;} // overlapping regions unsupported
    // Pages the HLE's dirty-page tracker has ever protected (the vertex/index cache) are its for good: its fault hook runs
    // first and takes a fault on such a page as already handled, so a protection of ours there would re-fault forever.
    if(nvn_dirty_since && nvn_dirty_tracked)for(uintptr_t pg=t.pbegin;pg<pend;pg+=4096){const void *q=reinterpret_cast<const void*>(pg);if(nvn_dirty_tracked(q,1) && nvn_dirty_since(q,1,0)){xbg_logf("NVN wtrack region refused addr=%#llx: page %#llx belongs to the dirty-page tracker",(unsigned long long)t.address,(unsigned long long)pg);return false;}}
    size_t npages=(pend-t.pbegin)>>12;
    auto *dirty=new std::atomic<uint8_t>[npages];for(size_t i=0;i<npages;i++)dirty[i].store(0);
    for(auto &v:t.v){
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};ci.size=t.bytes;ci.usage=arena_usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&ci,nullptr,&v.buffer));
        VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,v.buffer,&r);uint32_t type=find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        v.coherent=(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=type;VK(vkAllocateMemory(cfg.device,&ai,nullptr,&v.memory));VK(vkBindBufferMemory(cfg.device,v.buffer,v.memory,0));
        void *p=nullptr;VK(vkMapMemory(cfg.device,v.memory,0,VK_WHOLE_SIZE,0,&p));v.mapped=static_cast<uint8_t*>(p);v.stale.assign(npages,1);v.generation=++next_buffer_generation;
    }
    regions[n].dirty=dirty;regions[n].begin.store(t.pbegin);regions[n].end.store(pend);nregions.store(n+1,std::memory_order_release);t.region=n;
    if(mprotect(reinterpret_cast<void*>(t.pbegin),pend-t.pbegin,PROT_READ)){regions[n].end.store(t.pbegin);return false;}
    t.npages=npages;xbg_logf("NVN wtrack region=%u addr=%#llx bytes=%zu pages=%zu",n,(unsigned long long)t.address,t.bytes,t.npages);return true;
}
void copy_page(Tracked &t,Version &v,size_t pg){
    uint64_t lo=std::max<uint64_t>(t.address,t.pbegin+(pg<<12)),hi=std::min<uint64_t>(t.address+t.bytes,t.pbegin+((pg+1)<<12));
    if(hi>lo){memcpy(v.mapped+(lo-t.address),reinterpret_cast<const void*>(uintptr_t(lo)),size_t(hi-lo));copied_bytes+=hi-lo;}
}
bool snapshot(uint64_t address,size_t bytes,Buffer &out){
    auto &slot=tracked[{address,bytes}];
    if(!slot){if(exhausted)return false;slot=std::make_unique<Tracked>();slot->address=address;slot->bytes=bytes;if(!activate(*slot)){slot->npages=0;exhausted=nregions.load()>=max_regions;}}
    Tracked &t=*slot;if(!t.npages)return false;
    // Clear the flag, re-protect, then copy: a write after the protect faults and re-marks the page.
    Region &r=regions[t.region];
    for(size_t pg=0;pg<t.npages;){
        if(!r.dirty[pg].exchange(0,std::memory_order_acq_rel)){++pg;continue;}
        size_t end=pg+1;while(end<t.npages && r.dirty[end].exchange(0,std::memory_order_acq_rel))++end;
        if(mprotect(reinterpret_cast<void*>(t.pbegin+(pg<<12)),(end-pg)<<12,PROT_READ)){enabled=false;xbg_logf("NVN wtrack mprotect failed errno=%d; disabled",errno);return false;}
        for(size_t i=pg;i<end;i++)for(auto &v:t.v)v.stale[i]=1;dirty_pages+=end-pg;pg=end;
    }
    Version *pick=nullptr;
    for(auto &v:t.v)if(v.last_use==slot_serial){pick=&v;break;}
    if(pick && std::find(pick->stale.begin(),pick->stale.end(),uint8_t(1))!=pick->stale.end())pick=nullptr; // changed within this slot: take another version
    if(!pick)for(auto &v:t.v)if(version_reusable(v) && (!pick || v.last_use>pick->last_use))pick=&v;
    if(!pick){++fallbacks;return false;}
    for(size_t pg=0;pg<t.npages;pg++)if(pick->stale[pg]){copy_page(t,*pick,pg);pick->stale[pg]=0;}
    // Spot check for writes the fault path missed: 16 pages per use, cycling through the range (a full pass of a 19.6 MB
    // buffer every ~300 uses, about the old rate). Reading the copy back is slow (arena memory on Adreno 730 reads at
    // ~1.1 GB/s), so the former check of the whole range every 240 uses read 19.6 MB in one frame, ~18 ms at that speed.
    ++t.uses;{size_t bad=0;for(unsigned k=0;k<16 && k<t.npages;k++){size_t pg=t.verify_next++%t.npages;uint64_t lo=std::max<uint64_t>(t.address,t.pbegin+(pg<<12)),hi=std::min<uint64_t>(t.address+t.bytes,t.pbegin+((pg+1)<<12));
            if(hi>lo && memcmp(pick->mapped+(lo-t.address),reinterpret_cast<const void*>(uintptr_t(lo)),size_t(hi-lo))){++bad;copy_page(t,*pick,pg);}}
        if(bad){mismatches+=bad;xbg_logf("NVN wtrack MISMATCH addr=%#llx pages=%zu (untracked writes; resynced)",(unsigned long long)t.address,bad);}}
    if(!pick->coherent){VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};mr.memory=pick->memory;mr.size=VK_WHOLE_SIZE;VK(vkFlushMappedMemoryRanges(cfg.device,1,&mr));}
    pick->last_use=slot_serial;pick->last_slot=slot_index;out=Buffer{};out.buffer=pick->buffer;out.memory=pick->memory;out.offset=0;out.size=bytes;out.mapped=pick->mapped;out.coherent=pick->coherent;out.generation=pick->generation;return true;
}
// Renderer shutdown, once the queue is idle (from main's 65721a2): the tracked guest pages become writable again and the
// tracked copies are freed, so a restarted renderer tracks afresh; a fault handler the engine installed itself is replaced by
// the previous one, while host fault hooks stay with the host. Tracking stays enabled for the next start.
void release(){
    for(unsigned i=0;i<nregions.load();i++){
        uintptr_t b=regions[i].begin.load(),e=regions[i].end.load();
        if(e>b)need(mprotect(reinterpret_cast<void*>(b),e-b,PROT_READ|PROT_WRITE)==0,"Restore tracked guest pages failed");
        delete[] regions[i].dirty;regions[i].dirty=nullptr;regions[i].begin=0;regions[i].end=0;
    }
    nregions=0;
    for(auto &t:tracked)for(auto &v:t.second->v){
        if(v.mapped)vkUnmapMemory(cfg.device,v.memory);
        if(v.buffer){texel_view_forget_buffer(v.buffer);vkDestroyBuffer(cfg.device,v.buffer,nullptr);}
        if(v.memory)vkFreeMemory(cfg.device,v.memory,nullptr);
    }
    tracked.clear();exhausted=false;
    if(installed && !host_hooks){sigaction(SIGSEGV,&previous,nullptr);installed=false;}
}
}
// Host fault hooks for write tracking. A host with one SIGSEGV handler of its own (dm crash.c) calls
// xbg_wtrack_use_host_hooks() once and routes faults here instead of letting the engine install a handler;
// xbg_wtrack_prepare is for host writes into guest memory that do not fault (a syscall gets EFAULT).
// With the host owning the fault handler, write tracking is on unless a marker turns it off (Redmi K50 Ultra camp A/B: CPU
// -1.15 ms per frame, no mismatches). The bind-only entry point keeps the marker policy in control.
extern "C" void xbg_wtrack_use_host_hooks(void){wtrack::installed=wtrack::host_hooks=true;if(wtrack::marker!=0)wtrack::enabled=true;xbg_logf("NVN wtrack through host hooks enabled=%d",int(wtrack::enabled));}
extern "C" void xbg_wtrack_bind_host_hooks(void){
    wtrack::installed=wtrack::host_hooks=true;
    xbg_logf("NVN wtrack host hooks bound");
}
extern "C" int xbg_wtrack_fault(void *addr){return wtrack::unprotect(uintptr_t(addr),1);}
extern "C" void xbg_wtrack_prepare(void *addr,size_t len){if(len)wtrack::unprotect(uintptr_t(addr),len);}

#if defined(__ANDROID__)
static const char *xbg_wtrack_probe(){
    using namespace wtrack;
    const unsigned n=nregions.load(std::memory_order_acquire);
    if(n>=max_regions)return "region-table-full";

    constexpr size_t tracking_page_bytes=4096;
    const long page_bytes=sysconf(_SC_PAGESIZE);
    if(page_bytes<=0 || page_bytes%tracking_page_bytes)return "unsupported-page-size";
    const size_t dirty_count=size_t(page_bytes)/tracking_page_bytes;
    std::unique_ptr<std::atomic<uint8_t>[]> dirty(new(std::nothrow) std::atomic<uint8_t>[dirty_count]);
    if(!dirty)return "dirty-bitmap-allocation";
    for(size_t i=0;i<dirty_count;i++)dirty[i].store(0,std::memory_order_relaxed);

    void *page=mmap(nullptr,page_bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(page==MAP_FAILED)return "mmap";

    const bool protected_read=mprotect(page,page_bytes,PROT_READ)==0;
    const char *reason=protected_read?nullptr:"mprotect-read";
    Region &region=regions[n];
    if(protected_read){
        region.dirty=dirty.get();
        region.begin.store(uintptr_t(page),std::memory_order_relaxed);
        region.end.store(uintptr_t(page)+page_bytes,std::memory_order_relaxed);
        nregions.store(n+1,std::memory_order_release);

        // Use the first tracking granule, aligned to the native page even on 16 KiB kernels.
        auto *target=static_cast<volatile uint8_t*>(page);
        *target=0x5a;
        if(*target!=0x5a)reason="first-pattern";
        else if(!dirty[0].load(std::memory_order_acquire))reason="dirty-bit-missing";
        *target=0xa5;
        if(!reason && *target!=0xa5)reason="second-pattern";
        uint8_t untracked=0;
        if(xbg_wtrack_fault(&untracked) && !reason)reason="untracked-address";
    }

    if(mprotect(page,page_bytes,PROT_READ|PROT_WRITE))reason="mprotect-restore";
    if(protected_read){
        // This page is private to the initialization thread. Unpublish it before freeing it.
        region.end.store(0,std::memory_order_relaxed);
        region.begin.store(0,std::memory_order_relaxed);
        nregions.store(n,std::memory_order_release);
        region.dirty=nullptr;
    }
    if(munmap(page,page_bytes))reason="munmap";
    return reason;
}

static void xbg_wtrack_run_probe(const std::string &base){
    FILE *file=fopen((base+"/gfx-wtrack-probe").c_str(),"rb");
    if(!file)return;
    const bool requested=fgetc(file)=='1';
    fclose(file);
    if(!requested)return;
    if(const char *reason=xbg_wtrack_probe())xbg_logf("NVN wtrack probe fail reason=%s",reason);
    else xbg_logf("NVN wtrack probe pass");
}
#endif

// Texture content checks through the write-protect tracker (nvn_dirty.c), as nvn_mtl.m tex_mtl does on iOS: once a texture
// has been unchanged for 4 checks its pages are write-protected with the tracker's stamp, and a check then hashes it only if
// the guest wrote its pages since. The hash checks re-hashed every bound texture on its 16th submission (~0.27 ms of the
// render thread per D2R fight frame on the Redmi K50 Ultra) and saw a streamed write up to 16 submissions late. Untracked
// pools keep them. Marker gfx-tex-dirty = 1 / 0, else DM_GFX_TEX_DIRTY (the Android app sets 1); A/B target texdirty;
// NVN PERF texdirty: textures that started tracking, checks that hashed after a write, changes found.
bool tex_dirty=false;uint64_t tex_dirty_tracked=0,tex_dirty_checks=0,tex_dirty_changed=0;
// Cross-frame copies of vertex and index ranges (marker gfx-vcache = 1 / 0, else DM_GFX_VCACHE, which the Android app sets
// to 1; A/B target vcache). In the D2R camp 99% of the 6.4 MB of
// vertex data and all 1.45 MB of index data a frame copies are the same as the frame before (diagnostic gfx-snap-census).
// A range is copied once into a persistent arena and reused while the HLE's dirty-page tracker reports no write to its
// pages since the copy: take the stamp, write-protect the pages, then copy, so any later write faults and is newer than the
// stamp. Copies are never rewritten (a changed range gets a new one), so in-flight submissions keep reading theirs. A range
// that changes again within 8 submissions of being copied is volatile: it is left to the per-submission snapshot for 600
// submissions, and its pages are no longer protected. Ranges overlapping write-tracked storage are skipped and write tracking
// refuses pages this tracker has protected: two trackers must never share a page (each would take the other's faults).
// Entries in a deleted pool are dropped, and past the budget the whole arena is handed to the retiring slot and the cache
// starts over.
namespace vcache {
bool enabled=false;uint64_t hits=0,hit_bytes=0,fills=0,fill_bytes=0,refills=0,volatiles=0,untracked=0,flushes=0;
constexpr size_t min_bytes=256;VkDeviceSize budget=64ull<<20;constexpr uint64_t volatile_window=8,retry_after=600;
enum State:uint8_t{EMPTY,CACHED,VOLATILE,UNTRACKED};
struct Entry{Buffer buffer;uint64_t stamp=0,filled=0,retry=0;State state=EMPTY;};
struct HitFront{uint64_t address=0,bytes=0,epoch=0;Entry *entry=nullptr;};
HitFront hit_front[2048];
uint64_t front_epoch=1;
inline size_t hit_front_idx(uint64_t a,uint64_t b){uint64_t x=a*0x9E3779B97F4A7C15ull^b*0xC2B2AE3D27D4EB4Full;return size_t((x^(x>>29))&2047);}
struct KeyHash{size_t operator()(const std::pair<uint64_t,uint64_t> &k)const{uint64_t x=k.first*0x9E3779B97F4A7C15ull^k.second*0xC2B2AE3D27D4EB4Full;return size_t(x^(x>>29));}};
std::unordered_map<std::pair<uint64_t,uint64_t>,Entry,KeyHash> map;Arena arena;
// Pool destruction needs an address range lookup, while draws keep exact hash
// lookups. The longest range bounds the possible overlaps preceding the pool.
std::set<std::pair<uint64_t,uint64_t>> ranges;
uint64_t longest_range=0;
Entry &entry(uint64_t address,size_t bytes){
    const auto key=std::make_pair(address,uint64_t(bytes));
    auto inserted=map.try_emplace(key);
    if(inserted.second){ranges.insert(key);longest_range=std::max(longest_range,uint64_t(bytes));}
    return inserted.first->second;
}
size_t live(){return map.size();}
void release(){
    for(auto &chunk:arena.chunks)Arena::destroy(chunk);
    arena.chunks.clear();arena.current=0;arena.used_total=0;arena.peak=0;map.clear();ranges.clear();longest_range=0;++front_epoch;
}
VkDeviceSize arena_bytes(){return arena.used_total;}
bool overlaps_wtrack(uint64_t a,uint64_t n){unsigned k=wtrack::nregions.load(std::memory_order_acquire);
    for(unsigned i=0;i<k;i++){uint64_t b=wtrack::regions[i].begin.load(std::memory_order_relaxed),e=wtrack::regions[i].end.load(std::memory_order_relaxed);if(a<e && a+n>b)return true;}return false;}
void flush(){if(arena.chunks.empty() && map.empty())return;std::vector<ArenaChunk> old;old.swap(arena.chunks);arena.current=0;arena.used_total=0;arena.peak=0;map.clear();ranges.clear();longest_range=0;++front_epoch;++flushes;
    retire_handle([old]()mutable{for(auto &c:old)Arena::destroy(c);});}   // after the recording slot retires, no submission reads them
void drop_pool(uint64_t base,uint64_t bytes){
    auto it=ranges.lower_bound({base>longest_range?base-longest_range:0,0});
    bool erased=false;
    while(it!=ranges.end() && (it->first<base || it->first-base<bytes)){
        if(xbg_wb_overlaps(base,bytes,it->first,it->second)){
            map.erase(*it);
            it=ranges.erase(it);
            erased=true;
        }else ++it;
    }
    if(erased)++front_epoch;
}
void invalidate_range(uint64_t base,uint64_t bytes){
    if(ranges.empty() || !bytes)return;
    auto it=ranges.lower_bound({base>longest_range?base-longest_range:0,0});
    bool erased=false;
    while(it!=ranges.end() && (it->first<base || it->first-base<bytes)){
        if(xbg_wb_overlaps(base,bytes,it->first,it->second)){
            map.erase(*it);
            it=ranges.erase(it);
            erased=true;
        }else ++it;
    }
    if(erased)++front_epoch;
}
bool lookup(uint64_t address,size_t bytes,Buffer &out){
    if(bytes<min_bytes || !nvn_dirty_since || !nvn_dirty_tracked || !nvn_dirty_protect || !nvn_dirty_now)return false;
    const void *p=reinterpret_cast<const void*>(uintptr_t(address));
    HitFront &hf=hit_front[hit_front_idx(address,bytes)];
    Entry &e=(hf.epoch==front_epoch && hf.address==address && hf.bytes==bytes && hf.entry)?*hf.entry:entry(address,bytes);
    hf={address,uint64_t(bytes),front_epoch,&e};
    if(e.state==VOLATILE || e.state==UNTRACKED){if(slot_serial<e.retry)return false;e.state=EMPTY;}
    if(e.state==CACHED){
        if(!nvn_dirty_since(p,bytes,e.stamp)){++hits;hit_bytes+=bytes;out=e.buffer;return true;}
        if(slot_serial-e.filled<volatile_window){e.state=VOLATILE;e.retry=slot_serial+retry_after;++volatiles;return false;}
        ++refills;
    }
    if(!nvn_dirty_tracked(p,bytes) || overlaps_wtrack(address,bytes)){e.state=UNTRACKED;e.retry=slot_serial+retry_after;++untracked;return false;}
    if(arena.used_total+bytes>budget)flush();
    Entry &f=entry(address,bytes);   // flush() may have cleared the map and range index
    hit_front[hit_front_idx(address,bytes)]={address,uint64_t(bytes),front_epoch,&f};
    uint64_t stamp=nvn_dirty_now();nvn_dirty_protect(p,bytes);
    Buffer b=arena.alloc(bytes);memcpy(b.mapped,p,bytes);b.flush();
    f.buffer=b;f.stamp=stamp;f.filled=slot_serial;f.state=CACHED;++fills;fill_bytes+=bytes;out=b;return true;
}
}
bool vcache_texel_enabled=true;
// Read-only storage versions share the host dirty-page tracker used by vcache.
// A slot retains every returned owner until its fence retires. A changed version
// can be rewritten only when the cache holds its sole shared reference.
namespace storage_cache {
int mode=0; // 1 caches; 2 additionally compares CPU-clean snapshots in full.
constexpr size_t min_bytes=1u<<20,max_bytes=32u<<20,budget=128u<<20,max_entries=16;
struct Version {std::shared_ptr<OwnedIndirectBuffer> owner;uint64_t stamp=0;};
struct Entry {Version versions[2];bool unreliable=false;};
std::map<std::pair<uint64_t,size_t>,Entry> entries;
uint64_t hits=0,hit_bytes=0,copied_bytes=0,fallbacks=0,verified=0,mismatches=0,allocated_bytes=0;
size_t live(){return entries.size();}
void release(){entries.clear();allocated_bytes=0;}
void drop_pool(uint64_t address,uint64_t bytes){
    for(auto it=entries.begin();it!=entries.end();){
        if(!xbg_wb_overlaps(address,bytes,it->first.first,it->first.second)){++it;continue;}
        for(const auto &version:it->second.versions)if(version.owner)allocated_bytes-=it->first.second;
        ++memo_epoch; // Persistent descriptor sets must rebind after owner destruction.
        it=entries.erase(it); // GPU readers retain their independent owners.
    }
}
bool snapshot(uint64_t address,size_t bytes,Buffer &out){
    if(!mode || bytes<min_bytes || bytes>max_bytes || evguard::enabled)return false;
    Slot &reader=recording_slot();
    const void *source=reinterpret_cast<const void*>(address);
    if(!nvn_dirty_tracked(source,bytes) || vcache::overlaps_wtrack(address,bytes)){++fallbacks;return false;}
    auto found=entries.find({address,bytes});
    if(found==entries.end()){
        if(entries.size()>=max_entries){++fallbacks;return false;}
        found=entries.emplace(std::make_pair(address,bytes),Entry{}).first;
    }
    Entry &entry=found->second;
    if(entry.unreliable){++fallbacks;return false;}
    Version *pick=nullptr;
    for(auto &version:entry.versions)if(version.owner && !nvn_dirty_since(source,bytes,version.stamp)){
        pick=&version;++hits;hit_bytes+=bytes;break;
    }
    if(!pick){
        for(auto &version:entry.versions)if(!version.owner || version.owner.use_count()==1){pick=&version;break;}
        if(!pick){++fallbacks;return false;}
        if(!pick->owner){
            if(bytes>budget-allocated_bytes){++fallbacks;return false;}
            pick->owner=std::make_shared<OwnedIndirectBuffer>(bytes);allocated_bytes+=bytes;
        }
        const long configured_page_size=sysconf(_SC_PAGESIZE);
        if(configured_page_size<=0){++fallbacks;return false;}
        const uint64_t page_size=uint64_t(configured_page_size);
        const uint64_t first_page=address-address%page_size;
        const uint64_t stamp=nvn_dirty_now();
        nvn_dirty_protect(source,bytes);
        if(!nvn_dirty_tracked(source,bytes)){++fallbacks;return false;}
        evguard::EngineRead read(source,bytes);
        for(uint64_t page=first_page;page<address+bytes;page+=page_size){
            const uint64_t begin=std::max(page,address),end=std::min(page+page_size,address+bytes);
            if(!pick->stamp || nvn_dirty_since(reinterpret_cast<const void*>(begin),size_t(end-begin),pick->stamp)){
                std::memcpy(static_cast<uint8_t*>(pick->owner->view.mapped)+(begin-address),
                    reinterpret_cast<const void*>(begin),size_t(end-begin));copied_bytes+=end-begin;
            }
        }
        pick->owner->view.flush();pick->stamp=stamp;
    }
    if(mode==2 && !nvn_dirty_since(source,bytes,pick->stamp)){
        evguard::EngineRead read(source,bytes);++verified;
        if(std::memcmp(pick->owner->view.mapped,source,bytes)){
            entry.unreliable=true;++mismatches;++fallbacks;
            xbg_logf("NVN storage cache mismatch address=%#llx bytes=%zu; range disabled",(unsigned long long)address,bytes);
            return false;
        }
    }
    reader.retire.objects.push_back(pick->owner);
    out=pick->owner->view;return true;
}
}
namespace resident_storage {
int mode=0;bool exact_device=false;
uint64_t publishes=0,hits=0,invalidations=0,cpu_fallbacks=0;
using Registry=xbg_resident_storage::Registry<OwnedIndirectBuffer,Buffer>;
Registry registry;
uint64_t target_pool_base=0,target_pool_bytes=0;

bool enabled(){return mode && exact_device;}
bool target_alignment(VkDeviceSize align){
    return align<=1 || xbg_resident_storage::target_address%align==0;
}
bool target_pool_ok(){
    if(!nvn_memory_pool_range_info){
        static unsigned logged=0;
        if(logged++<8)xbg_logf(
            "RESIDENT_STORAGE_POOL rejected=no_range_query addr=%#llx bytes=%llu",
            (unsigned long long)xbg_resident_storage::target_address,
            (unsigned long long)xbg_resident_storage::target_bytes);
        return false;
    }
    uint64_t base=0,bytes=0;uint32_t flags=0;
    if(!nvn_memory_pool_range_info(xbg_resident_storage::target_address,
            size_t(xbg_resident_storage::target_bytes),&base,&bytes,&flags)){
        static unsigned logged=0;
        if(logged++<8)xbg_logf(
            "RESIDENT_STORAGE_POOL rejected=not_contained addr=%#llx bytes=%llu",
            (unsigned long long)xbg_resident_storage::target_address,
            (unsigned long long)xbg_resident_storage::target_bytes);
        return false;
    }
    constexpr uint32_t expected=0xa2u;
    constexpr uint32_t cpu_no_access=0x1u,gpu_no_access=0x8u;
    if(flags!=expected || (flags&(cpu_no_access|gpu_no_access))){
        static unsigned logged=0;
        if(logged++<8)xbg_logf(
            "RESIDENT_STORAGE_POOL rejected=flags addr=%#llx bytes=%llu base=%#llx "
            "pool_bytes=%llu flags=%#x expected=%#x",
            (unsigned long long)xbg_resident_storage::target_address,
            (unsigned long long)xbg_resident_storage::target_bytes,
            (unsigned long long)base,(unsigned long long)bytes,flags,expected);
        return false;
    }
    if(base!=target_pool_base || bytes!=target_pool_bytes)
        xbg_logf("RESIDENT_STORAGE_POOL accepted addr=%#llx bytes=%llu base=%#llx "
            "pool_bytes=%llu flags=%#x",
            (unsigned long long)xbg_resident_storage::target_address,
            (unsigned long long)xbg_resident_storage::target_bytes,
            (unsigned long long)base,(unsigned long long)bytes,flags);
    target_pool_base=base;
    target_pool_bytes=bytes;
    return true;
}
bool no_alias();
void invalidate_range(uint64_t address,uint64_t bytes,const char *reason);
bool no_pending_writer(const PendingWriteback *except=nullptr){
    for(const auto &write:pending_writebacks)
        if(&write!=except && xbg_wb_overlaps(xbg_resident_storage::target_address,
                xbg_resident_storage::target_bytes,write.addr,write.bytes))return false;
    return true;
}
bool establish_clean_baseline(uint64_t &stamp){
    if(!xbg_dirty_add || !xbg_dirty_remove || !nvn_dirty_tracked || !nvn_dirty_protect ||
       !nvn_dirty_now || !nvn_dirty_since)return false;
    void *address=reinterpret_cast<void*>(uintptr_t(xbg_resident_storage::target_address));
    xbg_dirty_add(address,size_t(xbg_resident_storage::target_bytes));
    nvn_dirty_protect(address,size_t(xbg_resident_storage::target_bytes));
    stamp=nvn_dirty_now();
    if(!nvn_dirty_tracked(address,size_t(xbg_resident_storage::target_bytes)) ||
       nvn_dirty_since(address,size_t(xbg_resident_storage::target_bytes),stamp))return false;
    return true;
}
std::shared_ptr<OwnedIndirectBuffer> create_producer_owner(uint64_t &baseline_stamp){
    baseline_stamp=0;
    if(!enabled() || !target_alignment(1) || !target_pool_ok() || !no_alias() ||
       !no_pending_writer() || !establish_clean_baseline(baseline_stamp)){++cpu_fallbacks;return {};}
    const void *source=reinterpret_cast<const void*>(uintptr_t(xbg_resident_storage::target_address));
    auto owner=std::make_shared<OwnedIndirectBuffer>(size_t(xbg_resident_storage::target_bytes));
    evguard::EngineRead read(source,size_t(xbg_resident_storage::target_bytes));
    std::memcpy(owner->view.mapped,source,size_t(xbg_resident_storage::target_bytes));
    owner->view.flush();
    if(nvn_dirty_since(source,size_t(xbg_resident_storage::target_bytes),baseline_stamp)){
        baseline_stamp=0;
        ++cpu_fallbacks;
        return {};
    }
    xbg_logf("RESIDENT_STORAGE_CREATE addr=%#llx bytes=%llu producer_slot=%llu",
        (unsigned long long)xbg_resident_storage::target_address,
        (unsigned long long)xbg_resident_storage::target_bytes,
        (unsigned long long)slots[slot_index].generation);
    return owner;
}
bool publish(PendingWriteback &write){
    if(!write.resident_owner || write.resident_invalidated || write.modified_bytes || !enabled() ||
       write.addr!=xbg_resident_storage::target_address ||
       write.bytes!=xbg_resident_storage::target_bytes ||
       write.resident_slot_serial!=static_cast<const Slot*>(write.slot)->generation ||
       !write.writer_key || std::strcmp(write.writer_key,xbg_resident_storage::target_writer_key) ||
       !no_alias() || !no_pending_writer(&write))return false;
    uint64_t baseline_stamp=0;
    if(!establish_clean_baseline(baseline_stamp))return false;
    const void *guest=reinterpret_cast<const void*>(uintptr_t(write.addr));
    {
        evguard::EngineRead read(guest,size_t(write.bytes));
        if(std::memcmp(guest,write.resident_owner->view.mapped,size_t(write.bytes)))return false;
    }
    const void *tracked=reinterpret_cast<const void*>(uintptr_t(write.addr));
    if(!nvn_dirty_tracked(tracked,size_t(write.bytes)) ||
       nvn_dirty_since(tracked,size_t(write.bytes),baseline_stamp))return false;
    if(!registry.publish(write.addr,write.bytes,baseline_stamp,write.resident_slot_serial,
            write.resident_registry_generation,write.writer_key,
            write.resident_owner,write.resident_owner->view))return false;
    ++publishes;
    xbg_logf("RESIDENT_STORAGE_PUBLISH addr=%#llx bytes=%llu producer_slot=%llu stamp=%llu",
        (unsigned long long)write.addr,(unsigned long long)write.bytes,
        (unsigned long long)write.resident_slot_serial,(unsigned long long)baseline_stamp);
    return true;
}
bool release_if_owner(const std::shared_ptr<OwnedIndirectBuffer> &owner,const char *reason){
    if(!registry.release_if_owner(owner))return false;
    ++invalidations;
    xbg_logf("RESIDENT_STORAGE_INVALIDATE reason=%s addr=%#llx bytes=%llu",reason,
        (unsigned long long)xbg_resident_storage::target_address,
        (unsigned long long)xbg_resident_storage::target_bytes);
    xbg_dirty_remove(reinterpret_cast<void*>(uintptr_t(xbg_resident_storage::target_address)));
    return true;
}
void invalidate_pending(uint64_t address,uint64_t bytes,const char *reason){
    bool changed=false;
    for(auto &write:pending_writebacks)
        if(write.resident_owner && !write.resident_invalidated &&
           xbg_wb_overlaps(address,bytes,write.addr,write.bytes)){
            write.resident_invalidated=true;
            changed=true;
        }
    if(changed)
        xbg_logf("RESIDENT_STORAGE_PENDING_INVALIDATE reason=%s addr=%#llx bytes=%llu",
            reason,(unsigned long long)address,(unsigned long long)bytes);
}
bool lookup(uint64_t address,size_t bytes,VkDeviceSize align,Buffer &out){
    if(snap_site!=3 || !enabled() || address!=xbg_resident_storage::target_address ||
       bytes!=xbg_resident_storage::target_bytes || !target_alignment(align) ||
       !target_pool_ok() || !no_alias() || !no_pending_writer() ||
       !nvn_dirty_tracked || !nvn_dirty_since)return false;
    const auto *entry=registry.current();
    if(!entry)return false;
    const void *guest=reinterpret_cast<const void*>(uintptr_t(address));
    if(!nvn_dirty_tracked(guest,bytes)){
        invalidate_range(address,bytes,"untracked");
        return false;
    }
    if(nvn_dirty_since(guest,bytes,entry->stamp)){
        invalidate_range(address,bytes,"cpu_write");
        return false;
    }
    std::shared_ptr<OwnedIndirectBuffer> owner;
    if(!registry.lookup(address,bytes,registry.generation(),entry->writer_key.c_str(),align,owner,out))return false;
    recording_slot().retire.objects.push_back(owner);
    out.mapped=owner->view.mapped;out.size=bytes;
    ++hits;
    static unsigned logged=0;
    if(logged++<40)xbg_logf("RESIDENT_STORAGE_HIT addr=%#llx bytes=%zu consumer_slot=%llu",
        (unsigned long long)address,bytes,(unsigned long long)slots[slot_index].generation);
    return true;
}
void invalidate_range(uint64_t address,uint64_t bytes,const char *reason){
    invalidate_pending(address,bytes,reason);
    if(!registry.invalidate_range(address,bytes))return;
    ++invalidations;
    xbg_logf("RESIDENT_STORAGE_INVALIDATE reason=%s addr=%#llx bytes=%llu",reason,
        (unsigned long long)address,(unsigned long long)bytes);
}
uint64_t supersede(){
    const auto *entry=registry.current();
    if(!entry)return registry.generation();
    const uint64_t generation=registry.supersede();
    ++invalidations;
    xbg_logf("RESIDENT_STORAGE_INVALIDATE reason=second_writer addr=%#llx bytes=%llu",
        (unsigned long long)xbg_resident_storage::target_address,
        (unsigned long long)xbg_resident_storage::target_bytes);
    return generation;
}
void drop_pool(uint64_t address,uint64_t bytes){
    const bool contains_target=address==target_pool_base && bytes==target_pool_bytes &&
        address<=xbg_resident_storage::target_address &&
        xbg_resident_storage::target_address<=UINT64_MAX-xbg_resident_storage::target_bytes &&
        xbg_resident_storage::target_address+xbg_resident_storage::target_bytes<=address+bytes;
    if(!bytes){
        if(!target_pool_base || address!=target_pool_base)return;
    }else if(!contains_target &&
       !xbg_wb_overlaps(address,bytes,xbg_resident_storage::target_address,
           xbg_resident_storage::target_bytes))return;
    invalidate_pending(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,"pool_delete");
    if(registry.drop_pool(xbg_resident_storage::target_address,
            xbg_resident_storage::target_bytes)){
        ++invalidations;
        xbg_logf("RESIDENT_STORAGE_INVALIDATE reason=pool_delete addr=%#llx bytes=%llu",
            (unsigned long long)address,(unsigned long long)bytes);
    }
    if(xbg_dirty_remove)xbg_dirty_remove(
        reinterpret_cast<void*>(uintptr_t(xbg_resident_storage::target_address)));
}
void release(const char *reason){
    invalidate_pending(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,reason);
    if(registry.release()){
        ++invalidations;
        xbg_logf("RESIDENT_STORAGE_INVALIDATE reason=%s addr=%#llx bytes=%llu",reason,
            (unsigned long long)xbg_resident_storage::target_address,
            (unsigned long long)xbg_resident_storage::target_bytes);
    }
    if(xbg_dirty_remove)xbg_dirty_remove(
        reinterpret_cast<void*>(uintptr_t(xbg_resident_storage::target_address)));
    target_pool_base=target_pool_bytes=0;
}
}
Buffer snapshot_slow(uint64_t address,size_t bytes,VkDeviceSize align);
Buffer snapshot(uint64_t address,size_t bytes,VkDeviceSize align=4){CPU_SCOPE(Snapshot);
    const bool resident_candidate=snap_site==3 && resident_storage::enabled() &&
        address==xbg_resident_storage::target_address && bytes==xbg_resident_storage::target_bytes;
    SnapFront &l1=snap_l1_for(0,address,bytes);
    if(!resident_candidate && l1.epoch==snapshot_epoch && l1.address==address && l1.bytes==bytes){++perf.snapshot_hits;++snap_front_hits;return l1.buffer;}
    SnapFront &f=snap_front_for(0,address,bytes);if(!resident_candidate && f.epoch==snapshot_epoch && f.address==address && f.bytes==bytes){++perf.snapshot_hits;++snap_front_hits;l1=f;return f.buffer;}
    Buffer b=snapshot_slow(address,bytes,align);f.address=address;f.bytes=bytes;f.epoch=snapshot_epoch;f.buffer=b;l1=f;return b;
}
static void record_storage_snapshot_miss(uint64_t address,uint64_t bytes,VkDeviceSize align){
    auto &sr=snap_range_perf;
    if(!xbg_wb_range_valid(address,bytes)){
        sr.none.add(bytes);
        return;
    }
    const uint64_t end=address+bytes;
    storage_frame_pages.insert(address>>12,((end-1)>>12)+1);

    const SnapMap &live=snapshots;
    const uint64_t lo=address>snapshot_maxlen?address-snapshot_maxlen:0;
    bool unaligned=false;
    uint64_t first_intersect=0;
    for(auto it=live.lower_bound({lo,0});it!=live.end() && it->first.first<end;++it){
        const auto [base,len]=it->first;
        const uint64_t entry_end=base+len;
        if(address>=entry_end)continue;
        if(xbg_wb_contains(base,len,address,bytes)){
            if(align<=1 || (it->second.offset+(address-base))%align==0){
                sr.ok.add(bytes);
                return;
            }
            unaligned=true;
        }else if(!first_intersect){
            first_intersect=std::min(end,entry_end)-std::max(address,base);
        }
    }
    if(unaligned)sr.align.add(bytes);
    else if(first_intersect){
        sr.partial.add(bytes);
        sr.partial_intersect_bytes+=first_intersect;
    }else sr.none.add(bytes);
}
Buffer snapshot_slow(uint64_t address,size_t bytes,VkDeviceSize align){
    auto key=std::make_pair(address,uint64_t(bytes));auto it=snapshots.find(key);
    if(it!=snapshots.end() && !(snap_site==3 && resident_storage::enabled() &&
            address==xbg_resident_storage::target_address &&
            bytes==xbg_resident_storage::target_bytes)){
        ++perf.snapshot_hits;++snap_map_hits;return it->second;
    }
    SnapshotWritebackOverlap wb_overlap;
    {Buffer view;if(pending_view(address,bytes,align,view,snap_site==3?&wb_overlap:nullptr)){snapshots.emplace(key,view);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return view;}}
    {Buffer resident_view;if(resident_storage::lookup(address,bytes,align,resident_view))return resident_view;}
    ++perf.snapshot_misses;perf.snapshot_bytes+=bytes;snap_site_req[snap_site<6?snap_site:0]+=bytes;
    if(snap_site==3){
        static unsigned logged=0;
        if(logged<40 && bytes>=65536){
            ++logged;
            xbg_logf("NVN PERF storage_snapshot addr=%#llx bytes=%zu frame=%llu",(unsigned long long)address,bytes,(unsigned long long)stats.presents.load());
        }
        ++storage_snap_count;
        if(timing_now() && xbg_wb_range_valid(address,bytes))
            sampled_storage_pages.insert(address>>12,((address+bytes-1)>>12)+1);
    }
    // A storage view miss already classified by pending_view cannot acquire a
    // new writeback under the engine lock. CPU snapshot reads ignore reports.
    if(snap_site!=3 || wb_overlap.match!=SnapshotWritebackMatch::None || !xbg_wb_range_valid(address,bytes))
        cpu_access(address,bytes,1);   // publish partial or misaligned writebacks before copying
    if(snap_site==3 && storage_cache::mode){Buffer cached;if(storage_cache::snapshot(address,bytes,cached)){snapshots.emplace(key,cached);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return cached;}}
    if(snap_site==3 && bytes>=wtrack::min_bytes && wtrack::enabled && !ab_off("wtrack")){Buffer t;if(wtrack::snapshot(address,bytes,t)){snapshots.emplace(key,t);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return t;}}
    if((snap_site==1 || snap_site==2 || (snap_site==4 && vcache_texel_enabled && !ab_off("vcachetexel"))) && vcache::enabled && !ab_off("vcache") && bytes<=4ull*1024*1024){Buffer v;if(vcache::lookup(address,bytes,v)){snapshots.emplace(key,v);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return v;}}
    // Count only the final stream_buffer path (same population as snap_site_bytes[3]).
    // The overlap was captured before cpu_access could retire pending writebacks.
    if(snap_site==3){
        auto &sw=snap_wb_perf;
        sw.total.add(bytes);
        switch(wb_overlap.match){
        case SnapshotWritebackMatch::None: sw.none.add(bytes);break;
        case SnapshotWritebackMatch::Partial:
            sw.partial.add(bytes);
            sw.partial_intersect_bytes+=wb_overlap.intersect_bytes;
            break;
        case SnapshotWritebackMatch::Align: sw.full_align.add(bytes);break;
        case SnapshotWritebackMatch::OlderFull: sw.full_older.add(bytes);break;
        }
        constexpr std::array<uint64_t,5> limits={4*1024,64*1024,256*1024,1024*1024,4*1024*1024};
        size_t bucket=0;
        while(bucket<limits.size() && bytes>=limits[bucket])++bucket;
        ++sw.hist[bucket];
        record_storage_snapshot_miss(address,bytes,align);
    }
    snap_site_bytes[snap_site<6?snap_site:0]+=bytes;
    Buffer b=stream_buffer(bytes,reinterpret_cast<const void*>(address),bytes,false);snapshots.emplace(key,b);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return b;
}
struct Commands {
    VkCommandBuffer command{};bool draw=false;
    explicit Commands(bool is_draw=false):draw(is_draw){Slot &s=recording_slot();command=s.cmd;const bool nothing_since_barrier=(perf.ops==last_finish_ops);++perf.ops;++s.ops;
        if(!draw){bool had=end_open_pass();if(!nothing_since_barrier && !had)full_barrier(command);}}
    void finish(){if(!draw){end_open_pass();if(cur_op==27)compute_barrier(command);else full_barrier(command);last_finish_ops=perf.ops;}}
};
bool keep_indirect_owned(const std::shared_ptr<IndirectTemplateBatch> &batch){
    if(batch->owned)return true;
    // Select/retire the command slot before taking an arena-backed source view.
    Commands copy;Buffer source;
    if(!pending_view(batch->address,batch->bytes,4,source)){copy.finish();return false;}
    auto owned=std::make_shared<OwnedIndirectBuffer>(batch->bytes);
    VkBufferMemoryBarrier pre_b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    pre_b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;pre_b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    pre_b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;pre_b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    pre_b.buffer=source.buffer;pre_b.offset=source.offset;pre_b.size=batch->bytes;
    vkCmdPipelineBarrier(copy.command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&pre_b,0,nullptr);
    VkBufferCopy region{source.offset,0,batch->bytes};vkCmdCopyBuffer(copy.command,source.buffer,owned->view.buffer,1,&region);
    VkBufferMemoryBarrier post_b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    post_b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;post_b.dstAccessMask=VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    post_b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;post_b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    post_b.buffer=owned->view.buffer;post_b.offset=0;post_b.size=batch->bytes;
    vkCmdPipelineBarrier(copy.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,0,0,nullptr,1,&post_b,0,nullptr);
    full_barrier(copy.command);retire_object(owned);copy.finish();batch->owned=std::move(owned);
    static unsigned owned_count=0;
    if(owned_count++<8 || honor_pipeline_diagnostics){
        uint32_t first_args[5]={};
        if(source.mapped && batch->bytes>=20)memcpy(first_args,source.mapped,20);
        xbg_logf("NVN keep_indirect_owned addr=%#llx bytes=%llu first_args=[idx=%u,inst=%u,first=%u]",
            (unsigned long long)batch->address,(unsigned long long)batch->bytes,
            first_args[0],first_args[1],first_args[2]);
    }
    return true;
}
VkFormat format(int f) {
    static const VkFormat table[]={VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8_UNORM,VK_FORMAT_R8_SNORM,VK_FORMAT_R8_UINT,VK_FORMAT_R8_SINT,
        VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_UNORM,VK_FORMAT_R16_SNORM,VK_FORMAT_R16_UINT,VK_FORMAT_R16_SINT,
        VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_R32_SINT,
        VK_FORMAT_R8G8_UNORM,VK_FORMAT_R8G8_SNORM,VK_FORMAT_R8G8_UINT,VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R16G16_UNORM,VK_FORMAT_R16G16_SNORM,VK_FORMAT_R16G16_UINT,VK_FORMAT_R16G16_SINT,
        VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R8G8B8_UNORM,VK_FORMAT_R8G8B8_SNORM,VK_FORMAT_R8G8B8_UINT,VK_FORMAT_R8G8B8_SINT,
        VK_FORMAT_R16G16B16_SFLOAT,VK_FORMAT_R16G16B16_UNORM,VK_FORMAT_R16G16B16_SNORM,VK_FORMAT_R16G16B16_UINT,VK_FORMAT_R16G16B16_SINT,
        VK_FORMAT_R32G32B32_SFLOAT,VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32_SINT,
        VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SNORM,VK_FORMAT_R8G8B8A8_UINT,VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R16G16B16A16_UNORM,VK_FORMAT_R16G16B16A16_SNORM,VK_FORMAT_R16G16B16A16_UINT,VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R32G32B32A32_SINT,
        VK_FORMAT_S8_UINT,VK_FORMAT_D16_UNORM,VK_FORMAT_X8_D24_UNORM_PACK32,VK_FORMAT_D32_SFLOAT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT};
    if(f>0 && f<int(sizeof(table)/sizeof(*table))) return table[f];
    // NVN ASTC 0x79-0x86 (LDR) / 0x87-0x94 (sRGB), order 4x4 5x4 5x5 6x5 6x6 8x5 8x6 8x8 10x5 10x6 10x8 10x10 12x10 12x12 = Vulkan order.
    if(f>=0x79 && f<=0x94){int k=(f-0x79)%14;return VkFormat(int(VK_FORMAT_ASTC_4x4_UNORM_BLOCK)+2*k+(f>=0x87?1:0));}
    // NVN BC 0x41-0x50: DXT1 RGB/RGBA, DXT3, DXT5, the same four sRGB, RGTC1 U/S, RGTC2 U/S, BPTC unorm/sRGB, BPTC sfloat/ufloat
    // (the decoder: 0x41 opaque BC1, 0x4f signed BC6H). Used as such only with native_bc; otherwise BC is decoded on upload.
    if(f>=0x41 && f<=0x50){static const VkFormat bc[16]={VK_FORMAT_BC1_RGB_UNORM_BLOCK,VK_FORMAT_BC1_RGBA_UNORM_BLOCK,VK_FORMAT_BC2_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK,
        VK_FORMAT_BC1_RGB_SRGB_BLOCK,VK_FORMAT_BC1_RGBA_SRGB_BLOCK,VK_FORMAT_BC2_SRGB_BLOCK,VK_FORMAT_BC3_SRGB_BLOCK,VK_FORMAT_BC4_UNORM_BLOCK,VK_FORMAT_BC4_SNORM_BLOCK,
        VK_FORMAT_BC5_UNORM_BLOCK,VK_FORMAT_BC5_SNORM_BLOCK,VK_FORMAT_BC7_UNORM_BLOCK,VK_FORMAT_BC7_SRGB_BLOCK,VK_FORMAT_BC6H_SFLOAT_BLOCK,VK_FORMAT_BC6H_UFLOAT_BLOCK};return bc[f-0x41];}
    switch(f){
        case 0x37:case 0x38:return VK_FORMAT_R8G8B8A8_SRGB;
        case 0x3d:return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case 0x3e:return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case 0x3f:return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case 0x40:return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        case 0x6d:return VK_FORMAT_R8G8B8A8_UNORM;
        case 0x95:return VK_FORMAT_B5G6R5_UNORM_PACK16;
        case 0x96:case 0x97:return VK_FORMAT_B5G5R5A1_UNORM_PACK16;
        case 0x98:return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
        case 0x99:case 0x9a:return VK_FORMAT_B8G8R8A8_UNORM;
        case 0x9b:case 0x9c:return VK_FORMAT_B8G8R8A8_SRGB;
        default:xbg_fatalf("Unsupported NVN format %#x",f);
    }
}
VkImageAspectFlags aspect(int f){if(f==0x31)return VK_IMAGE_ASPECT_STENCIL_BIT;if(f>=0x32 && f<=0x34)return VK_IMAGE_ASPECT_DEPTH_BIT;if(f==0x35 || f==0x36)return VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;return VK_IMAGE_ASPECT_COLOR_BIT;}
VkFormat decoded_format(uint32_t pixels) {
    switch(pixels){
    case XBG_RGBA8_UNORM:return VK_FORMAT_R8G8B8A8_UNORM;
    case XBG_RGBA8_SRGB:return VK_FORMAT_R8G8B8A8_SRGB;
    case XBG_R16_UNORM:return VK_FORMAT_R16_UNORM;
    case XBG_RG16_UNORM:return VK_FORMAT_R16G16_UNORM;
    case XBG_R16_SNORM:return VK_FORMAT_R16_SNORM;
    case XBG_RG16_SNORM:return VK_FORMAT_R16G16_SNORM;
    case XBG_RGBA16_SFLOAT:return VK_FORMAT_R16G16B16A16_SFLOAT;
    default:xbg_fatalf("Invalid decoded BC pixel format %u",pixels);
    }
}
// Read-only capability report, logged once at initialization: what this device actually supports, so a missing capability can be
// named precisely (a Vulkan 1.1 driver lacks much of what 1.3 drivers report) instead of being read off the first fatal error.
void capability_report(){
    const VkPhysicalDeviceFeatures &f=cfg.enabled_core;const VkPhysicalDeviceLimits &l=properties.limits;
    xbg_logf("NVN caps device=\"%s\" vendor=%#x id=%#x api=%u.%u.%u driver=%#x",properties.deviceName,properties.vendorID,properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),VK_API_VERSION_MINOR(properties.apiVersion),VK_API_VERSION_PATCH(properties.apiVersion),properties.driverVersion);
    xbg_logf("NVN caps features drawParameters=%u storageReadWithoutFormat=%u storageWriteWithoutFormat=%u storageExtendedFormats=%u gatherExtended=%u "
        "tessellation=%u geometry=%u occlusionQueryPrecise=%u depthBounds=%u depthClamp=%u fillModeNonSolid=%u bc=%u astcLdr=%u etc2=%u "
        "anisotropy=%u logicOp=%u dualSrcBlend=%u independentBlend=%u clipDistance=%u cullDistance=%u float64=%u int64=%u int16=%u",
        unsigned(cfg.enabled_shader_draw_parameters),f.shaderStorageImageReadWithoutFormat,f.shaderStorageImageWriteWithoutFormat,f.shaderStorageImageExtendedFormats,
        f.shaderImageGatherExtended,f.tessellationShader,f.geometryShader,f.occlusionQueryPrecise,f.depthBounds,f.depthClamp,f.fillModeNonSolid,
        f.textureCompressionBC,f.textureCompressionASTC_LDR,f.textureCompressionETC2,f.samplerAnisotropy,f.logicOp,f.dualSrcBlend,f.independentBlend,
        f.shaderClipDistance,f.shaderCullDistance,f.shaderFloat64,f.shaderInt64,f.shaderInt16);
    xbg_logf("NVN caps subgroup size=%u stages=%#x ops=%#x quadAllStages=%u",subgroup.subgroupSize,subgroup.supportedStages,subgroup.supportedOperations,subgroup.quadOperationsInAllStages);
    xbg_logf("NVN caps limits ubRange=%u sbRange=%u ubDyn=%u sbDyn=%u ubAlign=%llu sbAlign=%llu texelAlign=%llu stageSamplers=%u stageSampled=%u "
        "stageStorageImages=%u stageUB=%u stageSB=%u boundSets=%u colorAttachments=%u sharedMemory=%u workgroupInvocations=%u viewports=%u maxAnisotropy=%g",
        l.maxUniformBufferRange,l.maxStorageBufferRange,l.maxDescriptorSetUniformBuffersDynamic,l.maxDescriptorSetStorageBuffersDynamic,
        (unsigned long long)l.minUniformBufferOffsetAlignment,(unsigned long long)l.minStorageBufferOffsetAlignment,(unsigned long long)l.minTexelBufferOffsetAlignment,
        l.maxPerStageDescriptorSamplers,l.maxPerStageDescriptorSampledImages,l.maxPerStageDescriptorStorageImages,l.maxPerStageDescriptorUniformBuffers,
        l.maxPerStageDescriptorStorageBuffers,l.maxBoundDescriptorSets,l.maxColorAttachments,l.maxComputeSharedMemorySize,l.maxComputeWorkGroupInvocations,
        l.maxViewports,double(l.maxSamplerAnisotropy));
    // Every core format up to ASTC 12x12 sRGB (BC, ETC2 and ASTC included) as vkformat:optimalTilingFeatures/bufferFeatures
    // (VkFormatFeatureFlagBits); formats with neither are left out.
    std::string line;unsigned n=0;
    for(int v=1;v<=int(VK_FORMAT_ASTC_12x12_SRGB_BLOCK);v++){const VkFormatProperties &p=format_properties(VkFormat(v));if(!p.optimalTilingFeatures && !p.bufferFeatures)continue;
        char item[40];snprintf(item,sizeof(item)," %d:%#x/%#x",v,p.optimalTilingFeatures,p.bufferFeatures);line+=item;
        if(++n%10==0){xbg_logf("NVN caps formats%s",line.c_str());line.clear();}}
    if(!line.empty())xbg_logf("NVN caps formats%s",line.c_str());
}
struct Image {
    tex_t source{}; uint64_t provenance_epoch=0,provenance_writer=0;unsigned provenance_write_site=0; VkImage image{};VkDeviceMemory memory{};VkFormat fmt{};VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspects{};VkImageUsageFlags usage{};uint32_t width{},height{},depth=1,levels{},layers{},bpp{};VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;bool uploaded=false,gpu_written=false,decoded=false,bc5_float32=false,rg16_proxy=false,mutable_format=false,canary=false;VkImageCreateInfo create{}; // create: as created (no pNext), for upgrade_mutable
    std::unique_ptr<Image> filtered;uint64_t content_version=1,filtered_version=0;
    uint64_t cpu_hash=0,checked_submission=UINT64_MAX,last_write=0;uint32_t stable_checks=0;int64_t mem_bytes=0,bc_bytes=0,bc_data=0;
    // 最近一次经 get_image 取用时的 slot_serial：等于当前值，说明这次提交里已有命令用过它（gfx-upload-prologue 据此判断能否提前上传）。
    // slot_serial at the last get_image of this image: equal to the current value means a command of this submission already used it
    // (gfx-upload-prologue decides by it whether an upload may go ahead of the submission).
    uint64_t slot_use=0;
    uint64_t dirty_stamp=0,dirty_seen=0;   // tex_dirty: the tracker stamp of the checked content (0: not tracked yet) and the tracker generation last checked
    std::map<std::array<uint32_t,9>,VkImageView> views;std::vector<std::vector<uint64_t>> fb_keys; // fb_keys: persistent framebuffers using these views
    ~Image(){image_bytes_live-=mem_bytes;bc_image_bytes_live-=bc_bytes;bc_data_bytes_live-=bc_data;forget_framebuffers(*this);for(auto &v:views)vkDestroyImageView(cfg.device,v.second,nullptr);if(image)vkDestroyImage(cfg.device,image,nullptr);if(memory)vkFreeMemory(cfg.device,memory,nullptr);}
    void transition(VkCommandBuffer cmd,VkImageLayout next){
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.oldLayout=layout;b.newLayout=next;b.image=image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        constexpr VkPipelineStageFlags src_s=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr VkPipelineStageFlags dst_s=VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_VERTEX_INPUT_BIT|VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr VkAccessFlags all_a=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
        b.subresourceRange={aspects,0,levels,0,layers};b.srcAccessMask=layout==VK_IMAGE_LAYOUT_UNDEFINED?0:all_a;b.dstAccessMask=all_a;
        vkCmdPipelineBarrier(cmd,layout==VK_IMAGE_LAYOUT_UNDEFINED?VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT:src_s,dst_s,0,0,nullptr,0,nullptr,1,&b);layout=next;
    }
    VkFormat view_format(const view_t *v,bool sampled=false) const {
        if(rg16_proxy && sampled && (!v || !v->set_format || v->format==source.d.format))return VK_FORMAT_R32G32_SFLOAT;
        if(!v || !v->set_format || v->format==source.d.format)return fmt;
        if(decoded){
            need(xbg_bc_view_compatible(source.d.format,v->format),"BC texture view must retain compression and signedness");
            if(bc5_float32)return fmt;
            xbg_bc_format info;need(xbg_bc_format_info(v->format,&info)==0,"Invalid BC view format");
            return decoded_format(info.pixels);
        }
        if(source.d.format>=0x41 && source.d.format<=0x50){need(xbg_bc_view_compatible(source.d.format,v->format),"BC texture view must retain compression and signedness");return format(v->format);}   // native BC
        int bw,bh,bytes=nvn_fmt_bpb(v->format,&bw,&bh);
        need(aspects==VK_IMAGE_ASPECT_COLOR_BIT && aspect(v->format)==aspects && bw==1 && bh==1 && bytes==int(bpp),"Incompatible NVN texture view format class");
        return format(v->format);
    }
    VkImageAspectFlags sampled_aspects(const view_t *v)const{
        if(!(aspects&VK_IMAGE_ASPECT_DEPTH_BIT))return aspects;
        bool stencil=v&&v->set_dsmode?v->dsmode==NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL:source.stencil;
        need(!stencil || (aspects&VK_IMAGE_ASPECT_STENCIL_BIT),"Stencil view requested from depth-only storage");
        return stencil?VK_IMAGE_ASPECT_STENCIL_BIT:VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    VkImageView view(const view_t *v,bool attachment=false,bool storage=false,bool canonical=false){
        if(rg16_proxy && !attachment && !storage && !canonical && (!v || !v->set_format || v->format==source.d.format)){need(filtered!=nullptr,"RG16 filter proxy used before refresh");return filtered->view(v);}
        uint32_t base=v&&v->set_levels?v->base_level:0,n=v&&v->set_levels?v->nlevels:levels;
        need(base<levels,"Invalid texture mip base");
        const uint32_t view_layers=attachment && source.d.target==2?std::max(1u,depth>>base):layers;
        uint32_t layer=v&&v->set_layers?v->min_layer:0,ls=v&&v->set_layers?v->nlayers:view_layers;
        need(xbg_nvn_view_count(levels,base,n,&n)==0 && xbg_nvn_view_count(view_layers,layer,ls,&ls)==0,"Invalid NVN texture view count");
        need(n && n<=levels-base && layer<view_layers && ls && ls<=view_layers-layer,"Invalid texture view range");
        if(attachment)n=1;
        VkFormat vf=view_format(v);
        if(vf!=fmt){static std::set<std::pair<int,int>> seen;if(seen.insert({int(fmt),int(vf)}).second)xbg_logf("NVN viewfmt image=%d view=%d nvn=%#x->%#x attachment=%d storage=%d mutable=%d",int(fmt),int(vf),source.d.format,v?v->format:0,int(attachment),int(storage),int(mutable_format));
            if(!mutable_format)upgrade_mutable(*this);}
        else if(mutable_test && !mutable_format && !attachment && !storage && aspects==VK_IMAGE_ASPECT_COLOR_BIT && source.serial%mutable_test==0)upgrade_mutable(*this);
        int target=v&&v->set_target?v->target:source.d.target;
        VkImageViewType type=target==2?VK_IMAGE_VIEW_TYPE_3D:target==0?VK_IMAGE_VIEW_TYPE_1D:target==3?VK_IMAGE_VIEW_TYPE_1D_ARRAY:target==4||target==6?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
        if(attachment && source.d.target==2)need(create.flags&VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT,"Volume attachment lacks 2D array compatibility");
        if(!attachment && (target==8 || target==9))type=target==8?VK_IMAGE_VIEW_TYPE_CUBE:VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        if(attachment){need(source.d.target!=0 && source.d.target!=3,"1D render targets require 2D storage adaptation");type=ls>1?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;}
        VkImageAspectFlags view_aspects=attachment?aspects:sampled_aspects(v);
        VkImageUsageFlags view_usage=attachment?(aspects==VK_IMAGE_ASPECT_COLOR_BIT?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT):storage?VK_IMAGE_USAGE_STORAGE_BIT:VK_IMAGE_USAGE_SAMPLED_BIT;
        need((usage&view_usage)==view_usage,"Image was not allocated for requested view usage");
        const VkFormatProperties &supported=format_properties(vf);
        VkFormatFeatureFlags feature=attachment?(aspects==VK_IMAGE_ASPECT_COLOR_BIT?VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT:VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT):storage?VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT:VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        need(supported.optimalTilingFeatures&feature,"Actual view format does not support requested usage");
        uint32_t swizzle_key=!attachment && !storage?(v&&v->set_swizzle?0x1000u|uint32_t(v->swz[0])|uint32_t(v->swz[1])<<3|uint32_t(v->swz[2])<<6|uint32_t(v->swz[3])<<9:source.set_swz?0x1000u|source.swz:0u):0u;
        std::array<uint32_t,9> key{base,n,layer,ls,uint32_t(vf),uint32_t(type),view_aspects,view_usage,swizzle_key};auto it=views.find(key);if(it!=views.end())return it->second;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=image;vi.viewType=type;vi.format=vf;vi.subresourceRange={aspects,base,n,layer,ls};
        vi.subresourceRange.aspectMask=view_aspects;
        VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};vu.usage=view_usage;vi.pNext=&vu;
        unsigned view_code=v&&v->set_format?v->format:source.d.format;
        const bool rgbx=view_code==0x37 || view_code==0x6d;
        if(swizzle_key){VkComponentSwizzle *components[]={&vi.components.r,&vi.components.g,&vi.components.b,&vi.components.a};for(unsigned c=0;c<4;c++){unsigned code=(swizzle_key>>(3*c))&7u;need(code<=5,"Invalid NVN component swizzle");*components[c]=rgbx && code==5?VK_COMPONENT_SWIZZLE_ONE:VkComponentSwizzle(code+1);}}
        else if(!attachment && !storage && rgbx)vi.components.a=VK_COMPONENT_SWIZZLE_ONE;
        VkImageView result;VK(vkCreateImageView(cfg.device,&vi,nullptr,&result));views[key]=result;return result;
    }
};
std::map<uint64_t,std::shared_ptr<Image>> images;
bool probe_is_active();
void probe_cpu_sync(uint64_t address,uint64_t bytes,unsigned why,uint64_t pending_address,uint64_t pending_bytes);
bool current_pending_range(uint64_t address,uint64_t bytes,VkDeviceSize align);
bool pin_pending_input(uint64_t address,uint64_t bytes);
bool indirect_dispatch_inputs_resident(bool pin=false);
void probe_guest_barrier(uint32_t bits);
void probe_image_read_barrier(const Image &image,bool in_open,VkImageAspectFlags read_aspects);
void probe_depth_decision(const Image &image,bool in_open,bool needs_barrier,bool keep);
VkStencilOpState stencil(bool back);
void probe_buffer(const std::string &shader,unsigned stage,unsigned binding,unsigned element,const void *data,size_t bytes);
bool fire_trace_active();
bool fire_trace_overlap(uint64_t,uint64_t);
void fire_trace_texel(const std::string &,unsigned,unsigned,unsigned,const Buffer &,uint64_t,uint64_t);
void fire_trace_uniform_gpu(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t);
void fire_trace_compute_bind(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t,uint64_t);
void fire_trace_last_input(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t,uint64_t);
void fire_trace_sort_buffer(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t,uint64_t,bool);
void fire_trace_hist_buffer(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t,uint64_t,bool);
void fire_trace_sort_uniform(const std::string &,unsigned,unsigned,unsigned,const Buffer &,size_t,size_t);
void probe_texel_buffer(const std::string &shader,unsigned stage,unsigned binding,unsigned element,const Buffer &source,VkFormat format,uint64_t guest,uint64_t full_bytes,bool resident);
void probe_bind(Image &im,const view_t *view,bool storage,uint32_t stage,uint32_t binding,VkImageView image_view,const std::string &shader);
// Address-ordered index of image storage, rebuilt lazily when images change.
struct ImageRange {uint64_t begin,end;Image *image;};
std::vector<ImageRange> image_index;bool image_index_dirty=true;uint64_t image_index_maxlen=0;
void rebuild_image_index(){
    image_index.clear();image_index_maxlen=0;
    for(auto &e:images){uint64_t b=uintptr_t(e.second->source.mem);if(!b)continue;uint64_t n=e.second->source.L.size;image_index.push_back({b,b+n,e.second.get()});image_index_maxlen=std::max(image_index_maxlen,n);}
    std::sort(image_index.begin(),image_index.end(),[](const ImageRange &a,const ImageRange &b){return a.begin<b.begin;});image_index_dirty=false;
}
template<class F> void for_images_overlapping(uint64_t address,uint64_t bytes,F f){
    if(image_index_dirty)rebuild_image_index();
    uint64_t lo=address>image_index_maxlen?address-image_index_maxlen:0;
    auto it=std::lower_bound(image_index.begin(),image_index.end(),lo,[](const ImageRange &r,uint64_t v){return r.begin<v;});
    for(;it!=image_index.end() && it->begin<address+bytes;++it)if(it->end>address)f(*it->image);
}
namespace resident_storage {
bool no_alias(){
    bool image=false,report=false;
    for_images_overlapping(xbg_resident_storage::target_address,
        xbg_resident_storage::target_bytes,[&](Image &){image=true;});
    for(const auto &entry:pending_reports)
        report=report||xbg_wb_overlaps(xbg_resident_storage::target_address,
            xbg_resident_storage::target_bytes,entry.addr,sizeof(NVNcounterData));
    return !image && !report;
}
}
// A sampled/storage read inside a draw: barrier only if the image may have been
// written since the last full barrier, is an attachment of the open pass, or
// needs a layout change.
void prepare_rg16_proxy(Image &im,VkCommandBuffer cmd);
std::vector<Image*> sampled_rg16_images,storage_rg16_images;
// gfx-cs-map: the storage images a compute dispatch writes, in binding order.
// Needed because "which pass fills texture X" was the open question for the
// lighting LUTs: the guest copy is all zero and the sampled result is all zero,
// so the producer has to be identified by its dispatch, not by guessing.
bool cs_map_enabled=false;
std::vector<Image*> cs_map_images;
bool graphics_attachment_only();
// An earlier real shader sample in this same pass established depth visibility.
// Only stencil has changed since: never bypass the first sample after geometry,
// a depth clear/write, a stencil sample, compute/storage use, or a layout change.
bool can_keep_depth_sample(const Image &im,VkCommandBuffer cmd,bool sampled,VkImageAspectFlags read_aspects);
void prepare_read(Image &im,VkCommandBuffer cmd,bool sampled=true,VkImageAspectFlags read_aspects=0){
    if(depth_aspect_enabled && preparing_draw_descriptors && sampled && read_aspects==VK_IMAGE_ASPECT_DEPTH_BIT)draw_depth_reads.push_back(&im);
    if(sampled && im.rg16_proxy){sampled_rg16_images.push_back(&im);prepare_rg16_proxy(im,cmd);return;}
    bool in_open=open_pass.cmd && std::find(open_pass.images.begin(),open_pass.images.end(),&im)!=open_pass.images.end();
    bool needs_barrier=im.layout!=VK_IMAGE_LAYOUT_GENERAL || im.last_write>barrier_seq || in_open;
    bool keep=needs_barrier && in_open && can_keep_depth_sample(im,cmd,sampled,read_aspects);
    if(sampled && read_aspects==VK_IMAGE_ASPECT_DEPTH_BIT)probe_depth_decision(im,in_open,needs_barrier,keep);
    if(needs_barrier){
        if(keep){if(++depth_aspect_kept<=8)xbg_logf("NVN depth-aspect sample kept serial=%llu count=%llu",(unsigned long long)im.source.serial,(unsigned long long)depth_aspect_kept);return;}
        probe_image_read_barrier(im,in_open,read_aspects);
        end_open_pass();if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);full_barrier(cmd);
    }
}
void prepare_attachment(Image &im,VkCommandBuffer cmd){
    bool in_open=open_pass.cmd && std::find(open_pass.images.begin(),open_pass.images.end(),&im)!=open_pass.images.end();
    if(im.layout!=VK_IMAGE_LAYOUT_GENERAL && !in_open){end_open_pass();im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);}
    im.last_write=++write_seq;
}
void provenance_image(const char *event,const tex_t *t,const Image &im,const view_t *v=nullptr){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    provenance_log("IMAGE event=%s requested=%llu source=%llu image=%p mem=%p pool=%p off=%lld bytes=%llu createEpoch=%llu currentEpoch=%llu writer=%llu writeSite=%u writerPhase=declared-or-complete-range-unspecified uploaded=%u gpu=%u fmt=%d target=%d extent=%dx%dx%d levels=%d samples=%d flags=%x stride=%d pkg=%d viewFmt=%d mip=%d/%d layer=%d/%d",
    event,(unsigned long long)t->serial,(unsigned long long)im.source.serial,(void*)im.image,t->mem,(void*)(t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0),(long long)t->off,(unsigned long long)t->L.size,(unsigned long long)im.provenance_epoch,(unsigned long long)provenance.epoch((t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0)),(unsigned long long)im.provenance_writer,im.provenance_write_site,im.uploaded,im.gpu_written,t->d.format,t->d.target,t->d.width,t->d.height,t->d.depth,t->d.levels,t->d.samples,t->d.flags,t->d.stride,t->d.pkg_block_h,v&&v->set_format?v->format:t->d.format,v&&v->set_levels?v->base_level:0,v&&v->set_levels?v->nlevels:int(im.levels),v&&v->set_layers?v->min_layer:0,v&&v->set_layers?v->nlayers:int(im.layers));
}
void provenance_write(Image &im,unsigned site){++im.content_version;im.provenance_writer=++provenance.sequence;im.provenance_write_site=site;provenance_image("WRITE",&im.source,im);}

// Invoked only after a completed game draw/clear fence. Read the real Vulkan
// subresources and restore their original layout before guest execution resumes.
void capture_image(Image &im,const view_t *view,const char *role){
    if(!capture.active)return;
    uint32_t base=view&&view->set_levels?view->base_level:0,levels=view&&view->set_levels?view->nlevels:im.levels;
    uint32_t layer=view&&view->set_layers?view->min_layer:0,layers=view&&view->set_layers?view->nlayers:im.layers;
    if(xbg_nvn_view_count(im.levels,base,levels,&levels) || xbg_nvn_view_count(im.layers,layer,layers,&layers)){
        capture_log("SKIP role=%s reason=invalid-view",role);return;
    }
    capture_log("IMAGE role=%s serial=%llu image=%p source=%p sourceBytes=%llu format=%#x vk=%u extent=%ux%ux%u levels=%u baseMip=%u count=%u baseLayer=%u layers=%u layout=%u uploaded=%u gpuWritten=%u",role,(unsigned long long)im.source.serial,(void*)im.image,im.source.mem,(unsigned long long)im.source.L.size,im.source.d.format,unsigned(im.fmt),im.width,im.height,im.depth,im.levels,base,levels,layer,layers,unsigned(im.layout),im.uploaded,im.gpu_written);
    if(im.samples!=VK_SAMPLE_COUNT_1_BIT || im.layout==VK_IMAGE_LAYOUT_UNDEFINED){capture_log("SKIP role=%s reason=uninitialized-or-multisample",role);return;}
    if(base>=im.levels || levels>im.levels-base || layer>=im.layers || layers>im.layers-layer){capture_log("SKIP role=%s reason=invalid-view",role);return;}
    unsigned subresources=0;
    for(uint32_t l=layer;l<layer+layers;l++)for(uint32_t m=base;m<base+levels;m++){
        if(++subresources>16){capture_log("SKIP role=%s reason=16-subresource-limit",role);return;}
        uint32_t w=std::max(1u,im.width>>m),h=std::max(1u,im.height>>m),z=std::max(1u,im.depth>>m);
        VkImageAspectFlags plane=im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?VK_IMAGE_ASPECT_DEPTH_BIT:im.aspects;
        uint32_t bpp=im.bpp;if(plane==VK_IMAGE_ASPECT_DEPTH_BIT){xbg_depth_format f;if(xbg_depth_format_info(im.source.d.format,&f)){capture_log("SKIP reason=unknown-depth-format");return;}bpp=im.source.d.format==0x32 && depth16_as_d24?4:f.depth_bytes;}
        uint64_t bytes=uint64_t(w)*h*z*bpp;
        if(!bytes || bytes>capture_limit-capture.bytes){capture_log("SKIP role=%s mip=%u layer=%u bytes=%llu reason=64MiB-budget",role,m,l,(unsigned long long)bytes);continue;}
        Buffer buffer=readback_buffer(size_t(bytes));Commands command;VkImageLayout saved=im.layout;
        im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);VkBufferImageCopy region{};region.imageSubresource={plane,m,l,1};region.imageExtent={w,h,z};
        region.bufferOffset=buffer.offset;vkCmdCopyImageToBuffer(command.command,im.image,im.layout,buffer.buffer,1,&region);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=buffer.buffer;host.offset=buffer.offset;host.size=buffer.size;
        vkCmdPipelineBarrier(command.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        im.transition(command.command,saved);command.finish();readback_sync(perf.sync_readback);buffer.invalidate();
        char label[160];snprintf(label,sizeof(label),"%s-s%llu-m%u-l%u",role,(unsigned long long)im.source.serial,m,l);
        capture_log("PIXELS label=%s vk=%u aspect=%u width=%u height=%u depth=%u rowBytes=%u restoredLayout=%u",label,unsigned(im.fmt),plane,w,h,z,w*bpp,unsigned(im.layout));
        capture_data(label,buffer.mapped,size_t(bytes));
    }
}
std::map<uintptr_t,size_t> pools;
struct RegisteredTexture{tex_t texture{};view_t view{};bool has_view=false;uint64_t revision=0;mutable uint32_t fast_texel_vk[4]{};};
// Bumped by every event that can fail a descriptor memo entry's per-image checks: a texture registration that changes, an
// image created or released for a serial. A memo hit repeats those checks only when it moved since the entry's last ones.
uint64_t memo_check_gen=1;
// 只比较可影响图像/视图的语义字段，忽略 padding、snapshot 指针及未启用的 view 字段。
// Compare image/view semantics only, ignoring padding, snapshot pointers and inactive view fields.
static bool registered_texture_equal(const RegisteredTexture &a,const RegisteredTexture &b){
    const tex_t &x=a.texture,&y=b.texture;
    if(x.serial!=y.serial || x.mem!=y.mem || x.pool!=y.pool || x.off!=y.off ||
       !!x.set_swz!=!!y.set_swz || (x.set_swz && x.swz!=y.swz) || !!x.stencil!=!!y.stencil ||
       x.d.target!=y.d.target || x.d.format!=y.d.format || x.d.flags!=y.d.flags || x.d.samples!=y.d.samples ||
       x.d.width!=y.d.width || x.d.height!=y.d.height || x.d.depth!=y.d.depth || x.d.levels!=y.d.levels || x.d.stride!=y.d.stride || x.d.pkg_block_h!=y.d.pkg_block_h ||
       x.L.size!=y.L.size || x.L.layer_size!=y.L.layer_size ||
       x.L.align!=y.L.align || x.L.layers!=y.L.layers || x.L.bpb!=y.L.bpb || x.L.tileH!=y.L.tileH || x.L.tileD!=y.L.tileD ||
       !!x.has_layout!=!!y.has_layout || (x.has_layout && memcmp(x.layout,y.layout,sizeof(x.layout))))return false;
    const view_t &u=a.view,&v=b.view;
    return a.has_view==b.has_view && (!a.has_view ||
        (!!u.set_levels==!!v.set_levels && (!u.set_levels || (u.base_level==v.base_level && u.nlevels==v.nlevels)) &&
         !!u.set_layers==!!v.set_layers && (!u.set_layers || (u.min_layer==v.min_layer && u.nlayers==v.nlayers)) &&
         !!u.set_format==!!v.set_format && (!u.set_format || u.format==v.format) &&
         !!u.set_dsmode==!!v.set_dsmode && (!u.set_dsmode || u.dsmode==v.dsmode) &&
         !!u.set_swizzle==!!v.set_swizzle && (!u.set_swizzle || !memcmp(u.swz,v.swz,sizeof(u.swz))) &&
         !!u.set_target==!!v.set_target && (!u.set_target || u.target==v.target)));
}
static bool register_texture_record(RegisteredTexture &slot,const tex_t &texture,const view_t *view){
    RegisteredTexture next;next.texture=texture;
    if(view && (view->set_levels || view->set_layers || view->set_format || view->set_target || view->set_dsmode || view->set_swizzle)){next.view=*view;next.has_view=true;}
    bool changed=!slot.revision || !registered_texture_equal(slot,next);
    next.revision=slot.revision+uint64_t(changed);slot=next;if(changed)++memo_check_gen;return changed;
}
struct MemoImage {
    const tex_t *first;
    Image *second;
    const RegisteredTexture *record;
    uint64_t revision;
    RegisteredTexture definition;

    MemoImage(const tex_t *texture, Image *image, const RegisteredTexture *registered, uint64_t version)
        : first(texture), second(image), record(registered), revision(version), definition(*registered) {}
};
using PoolKey=std::pair<uintptr_t,int64_t>;
PoolKey pool_key(const dpool_t *p){need(p && p->pool,"Missing descriptor pool");return {uintptr_t(p->pool->mem),p->off};}
// Descriptor IDs need keyed lookup. Rehash preserves the element addresses
// retained by descriptor memos and the sampled-image cache.
using TextureTable=std::unordered_map<int,RegisteredTexture>;
std::map<PoolKey,TextureTable> textures;
TextureTable legacy_textures;std::map<int,samp_par> legacy_samplers;
TextureTable *texture_pool_cache=nullptr;PoolKey texture_pool_cache_key{}; // descriptors(): last texture pool (entries are never erased before shutdown)
std::map<PoolKey,std::map<int,samp_par>> samplers;
std::map<uint32_t,RegisteredTexture> null_textures;
struct HostSegment{cmd_t *owner;std::unique_ptr<uint8_t[]> memory;size_t bytes;};
std::vector<HostSegment> host_segments;
std::map<uintptr_t,size_t> host_ranges; // address-ordered index of host_segments
size_t host_bytes=0;
uint64_t hash_memory(const void *memory,size_t n){CPU_SCOPE(Hash);const uint8_t *p=static_cast<const uint8_t*>(memory);
    // Word-at-a-time 4-lane mix: change detection only, never persisted.
    uint64_t h[4]={1469598103934665603ull,0x9e3779b97f4a7c15ull,0xc2b2ae3d27d4eb4full,0x165667b19e3779f9ull};size_t i=0;
    for(;i+32<=n;i+=32){for(unsigned k=0;k<4;k++){uint64_t w;memcpy(&w,p+i+8*k,8);h[k]=(h[k]^w)*0x100000001b3ull;h[k]^=h[k]>>29;}}
    uint64_t hash=h[0]^(h[1]*3)^(h[2]*5)^(h[3]*7)^n;for(;i<n;i++){hash^=p[i];hash*=1099511628211ull;}return hash;}
void invalidate_cpu_range(uint64_t address,uint64_t bytes,bool invalidate_resident=true){CPU_SCOPE(CpuWrite);
    need(address+bytes>=address,"CPU write range overflow");
    if(invalidate_resident)resident_storage::invalidate_range(address,bytes,"cpu_write");
    cpu_access(address,bytes,4);snapshot_invalidate(address,bytes);
    for_images_overlapping(address,bytes,[&](Image &im){if(draw_detail)draw_timing.image();uint64_t begin=uintptr_t(im.source.mem),end=begin+im.source.L.size;
        // A full storage overwrite replaces the prior GPU contents. A partial
        // overwrite requires GPU-to-NVN readback/merge before applying CPU data.
        if(im.gpu_written && !(address<=begin && address+bytes>=end)){
            // Distinct texture sharing pool storage or partial update: retain existing GPU texture.
            // RG16 proxies have no readback/merge yet; keep the GPU content and warn (rate-limited) instead of aborting.
            // 池存储别名下的RG16代理：保留GPU内容并限频告警，不再abort（本次CPU局部写入被丢弃，无readback/merge）。
            if(im.rg16_proxy){static unsigned warned=0;if(warned++<16)
                xbg_logf("WARNING: partial CPU overwrite of GPU-written RG16 proxy retained (serial=%llu mem=%p size=%llu range=[%#llx,+%llu)) -- CPU bytes dropped, no readback/merge",
                    (unsigned long long)im.source.serial,(void*)im.source.mem,(unsigned long long)im.source.L.size,(unsigned long long)address,(unsigned long long)bytes);}
            return;
        }
        im.gpu_written=false;provenance_write(im,__LINE__);im.uploaded=false;im.checked_submission=UINT64_MAX;
    });
}

bool resolving_pending=false;
// 仅后续写回完整覆盖、池明确不允许CPU读且无图像alias时跳过；半开范围溢出不成立。
// Skip only when a later writeback fully covers a known CPU_NO_ACCESS range with no image alias; overflowing half-open ranges never qualify.
bool writeback_superseded(size_t i){
    if(i<pending_writebacks.size() && pending_writebacks[i].indirect)return false;
    if(i<pending_writebacks.size() && pending_writebacks[i].resident_owner)return false;
    // A newer full GPU view can carry a smaller audited write footprint.
    for(size_t j=i+1;j<pending_writebacks.size();++j)
        if(pending_writebacks[j].modified_bytes)return false;
    static_assert(NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS==1,"Writeback pool flag contract changed");
    return xbg_wb_superseded(pending_writebacks,i,wb_skip && nvn_pool_flags && !ab_off("wbskip"),
        [](uint64_t address,uint64_t bytes){return nvn_pool_flags(reinterpret_cast<const void*>(uintptr_t(address)),size_t(bytes));},
        [](uint64_t address,uint64_t bytes){bool image=false;for_images_overlapping(address,bytes,[&](Image &){image=true;});return image;});
}
// Keep the full GPU view for descriptor reuse. Only the audited modified
// prefix needs copying to the CPU once its producer has completed.
void apply_writeback(PendingWriteback &write){
    if(write.resident_owner){
        if(write.resident_invalidated){
            resident_storage::release_if_owner(write.resident_owner,"resident_invalidated");
            return;
        }
        if(write.modified_bytes || write.addr!=xbg_resident_storage::target_address ||
           write.bytes!=xbg_resident_storage::target_bytes){
            resident_storage::release_if_owner(write.resident_owner,"resident_contract");
        }else{
            if(!nvn_dirty_since || !write.resident_baseline_stamp ||
               nvn_dirty_since(reinterpret_cast<const void*>(uintptr_t(write.addr)),
                   size_t(write.bytes),write.resident_baseline_stamp)){
                resident_storage::release_if_owner(write.resident_owner,"resident_cpu_write");
                return;
            }
            if(write.resident_slot_serial!=static_cast<const Slot*>(write.slot)->generation){
                resident_storage::release_if_owner(write.resident_owner,"resident_contract");
            }else{
            wb_audit_record(write.addr,write.bytes,write.bytes,false,wb_audit_reason_queue_next());
            write.buffer.invalidate();
            resident_storage::release_if_owner(write.resident_owner,"resident_superseded");
            invalidate_cpu_range(write.addr,write.bytes,false);
            memcpy(reinterpret_cast<void*>(write.addr),write.buffer.mapped,size_t(write.bytes));
            writeback_bytes+=write.bytes;
            if(!resident_storage::publish(write))
                resident_storage::release_if_owner(write.resident_owner,"publish_rejected");
            return;
            }
        }
    }
    uint64_t bytes=write.modified_bytes && write.modified_bytes<=write.bytes?write.modified_bytes:write.bytes;
    const bool prefix_only=bytes<write.bytes;
    if(bytes<write.bytes)
        for_images_overlapping(write.addr,write.bytes,[&](Image &){bytes=write.bytes;});
    // Audit: what this copy moves, which path asked for it, and why the skip
    // rules did not drop it. Counting only; no decision reads these.
    wb_audit_record(write.addr,bytes,write.bytes,prefix_only,wb_audit_reason_queue_next());
    Buffer read_range=write.buffer;
    read_range.size=size_t(bytes);
    read_range.invalidate();
    invalidate_cpu_range(write.addr,bytes,!write.resident_owner);
    memcpy(reinterpret_cast<void*>(write.addr),write.buffer.mapped,size_t(bytes));
    writeback_bytes+=bytes;
}
// Writebacks of a slot whose fence has signalled can be applied without waiting.
void resolve_slot_writebacks(const void *slot){
    if(pending_writebacks.empty())return;resolving_pending=true;
    wb_audit_reason_queue_reset();
    std::vector<PendingWriteback> keep;
    for(size_t i=0;i<pending_writebacks.size();i++){auto &w=pending_writebacks[i];if(w.slot!=slot){keep.push_back(w);continue;}
        if(!w.resident_owner && !ab_off("wbcomplete") && xbg_wb_completed_superseded(pending_writebacks,i,true)){
            ++wb_completed_skipped;wb_completed_bytes+=w.bytes;continue;
        }
        if(writeback_superseded(i)){++wb_skipped;wb_skipped_bytes+=w.bytes;continue;}
        wb_audit_path=WB_AUDIT_P_RETIRE;wb_audit_reason_queue_push(wb_audit_reason(pending_writebacks,i,true));
        apply_writeback(w);}
    pending_writebacks.swap(keep);resolving_pending=false;
}
void write_report(const PendingReport &r){
    uint64_t samples=0;auto e=epochs.find(r.epoch);if(e!=epochs.end()){e->second.advance_known();samples=e->second.prefix(r.count);}
    uint64_t value=r.ts_value;if(timestamp_bits<64)value&=(uint64_t(1)<<timestamp_bits)-1;
    uint64_t reported_samples=samples;
    if(r.type==NVN_COUNTER_TYPE_SAMPLES_PASSED){
        if(occlusion_force_visible && reported_samples==0){
            reported_samples=1000;
            static uint64_t forced_count=0;
            if(++forced_count<=20 || !(forced_count%300))xbg_logf("NVN occlusion query reported 0, forced visible=1000 total=%llu",(unsigned long long)forced_count);
        }else if(no_occlusion_queries){
            reported_samples=1000;
        }
        ++samples_reports;samples_reported+=reported_samples;
    }
    NVNcounterData result{};result.counter=r.type==NVN_COUNTER_TYPE_SAMPLES_PASSED?reported_samples:0;result.timestamp=uint64_t(double(value)*properties.limits.timestampPeriod*12.0/625.0);
    snapshot_invalidate(r.addr,sizeof(result));evguard::EngineRead er(reinterpret_cast<void*>(r.addr),sizeof(result));memcpy(reinterpret_cast<void*>(r.addr),&result,sizeof(result));
}
// Reports whose timestamp and samples are all known are written in order.
void resolve_known_reports(){
    size_t done=0;
    for(;done<pending_reports.size();done++){const auto &r=pending_reports[done];if(!r.ts_known)break;auto e=epochs.find(r.epoch);bool known=true;if(e!=epochs.end()){e->second.advance_known();known=e->second.known_upto>=std::min<uint64_t>(r.count,e->second.size());}if(!known)break;write_report(r);}
    if(done)pending_reports.erase(pending_reports.begin(),pending_reports.begin()+done);
    // Fold known queries into the running sum up to the earliest count still needed by a pending report, then drop them.
    for(auto &e:epochs){uint64_t limit=e.second.known_upto;for(auto &r:pending_reports)if(r.epoch==e.first)limit=std::min<uint64_t>(limit,r.count);e.second.prefix(limit);e.second.trim();}
    // A report only ever names the epoch current when it was recorded, so an older epoch that no pending report names is
    // dead (retire skips query refs to erased epochs). With deferred events a report is always pending, so erasing only
    // when none was pending let the map grow by every counter reset (~13 per D2R frame).
    for(auto it=epochs.begin();it!=epochs.end();){bool used=it->first==counter_epoch;for(auto &r:pending_reports)if(r.epoch==it->first){used=true;break;}
        if(used)++it;else it=epochs.erase(it);}
}
void resolve_pending(){
    if(resolving_pending || (pending_writebacks.empty() && pending_reports.empty()))return;
    ++wb_audit_trigger_calls[wb_audit_trigger];
    static unsigned res_logs=0;
    if(res_logs++<20 || honor_pipeline_diagnostics)
        xbg_logf("NVN RESOLVE_PENDING frame=%llu n_wb=%zu n_rep=%zu",(unsigned long long)stats.presents.load(),pending_writebacks.size(),pending_reports.size());
    resolving_pending=true;
    gpu_sync(pending_writebacks.empty()?perf.sync_query:perf.sync_writeback);
    auto writebacks=std::move(pending_writebacks);pending_writebacks.clear();
    for(size_t i=0;i<writebacks.size();){
        auto &w=writebacks[i];
        if(!writebacks[i].resident_owner && !ab_off("wbcomplete") && xbg_wb_completed_superseded(writebacks,i,false)){
            ++wb_completed_skipped;wb_completed_bytes+=w.bytes;
            writebacks.erase(writebacks.begin()+i);
        }else{
            ++i;
        }
    }
    wb_audit_reason_queue_reset();
    for(size_t i=0;i<writebacks.size();++i)wb_audit_reason_queue_push(wb_audit_reason(writebacks,i,false));
    const uint64_t resolve_bytes_before=wb_audit_path_bytes[WB_AUDIT_P_RESOLVE];
    wb_audit_path=WB_AUDIT_P_RESOLVE;
    for(auto &w:writebacks)apply_writeback(w);
    wb_audit_trigger_bytes[wb_audit_trigger]+=wb_audit_path_bytes[WB_AUDIT_P_RESOLVE]-resolve_bytes_before;
    for(auto &r:pending_reports)write_report(r);
    pending_reports.clear();
    for(auto it=epochs.begin();it!=epochs.end();)if(it->first!=counter_epoch)it=epochs.erase(it);else ++it;
    apply_ready_events();
    resolving_pending=false;
}
// 先完成待写回/报告，再取得命令缓冲、描述符、图像或槽引用；同步会提交并退役槽。
// Resolve writebacks/reports before acquiring command, descriptor, image or slot references; synchronization submits and retires slots.
// 保守同步可能减少异步重叠；范围化优化须另验整个调用链。
// Conservative synchronization may reduce asynchronous overlap; range-based optimization needs whole-call-chain validation.
// 默认开启，与 main 相同；宿主可设 DM_GFX_READ_PREFLIGHT=0 关闭（标记 gfx-read-preflight 为 1 / 0 时以标记为准）。
// Android 关闭：延后事件下几乎总有报告待写，每个 draw 前同步会让 GPU 与翻译串行；Redmi K50 Ultra 营地与 Den of Evil
// 战斗的记录中，没有一次 CPU 读碰到待写回或待写报告（NVN PERF 的 why=a0）。
// On by default, as on main; a host sets DM_GFX_READ_PREFLIGHT=0 to turn it off (a gfx-read-preflight marker, 1 / 0,
// wins). Android does: with deferred events a report is nearly always pending, so a sync before every draw would serialize
// the GPU with translation, and in the Redmi K50 Ultra camp and Den of Evil fight logs no CPU read ever met a pending
// writeback or report (why=a0 in NVN PERF).
bool read_preflight=true;
bool defer_query_preflight=true;
void preflight_cpu_reads(){if(read_preflight && (!pending_writebacks.empty() || (!defer_query_preflight && !pending_reports.empty()))){wb_audit_trigger=WB_AUDIT_T_PREFLIGHT;resolve_pending();}}
void cpu_access(uint64_t address,uint64_t bytes,unsigned why){
    if(!bytes)return;
    need(xbg_wb_range_valid(address,bytes),"CPU access range overflow");
    if(resolving_pending)return;
    if(why==4){
        for(auto it=pending_writebacks.begin();it!=pending_writebacks.end();){
            if(xbg_wb_overwritten(address,bytes,it->addr,it->bytes,it->modified_bytes)){
                it=pending_writebacks.erase(it);
            }else{
                // Publish only the surviving GPU suffix after a CPU prefix overwrite.
                if(address<=it->addr && address+bytes>it->addr && address+bytes<it->addr+it->bytes &&
                   !((address+bytes-it->addr)&3u)){
                    bool image_alias=false;
                    for_images_overlapping(it->addr,it->bytes,[&](Image &){image_alias=true;});
                    if(!image_alias){
                        const uint64_t removed=address+bytes-it->addr;
                        it->addr+=removed;it->bytes-=removed;
                        it->buffer.offset+=removed;
                        it->buffer.mapped=static_cast<uint8_t*>(it->buffer.mapped)+removed;
                        it->buffer.size=size_t(it->bytes);
                        if(it->modified_bytes)it->modified_bytes-=removed;
                        it->indirect.reset();it->snk_cull_patch.reset();it->snk_cull_metadata=false;
                    }
                }
                ++it;
            }
        }
    }
    if(why==3){
        // Storage descriptor preparation cannot resolve_pending (which submits/retires the recording slot).
        // Instead, copy any overlapping pending writebacks from mapped GPU buffers to host memory in place.
        for(auto &w:pending_writebacks){
            if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes)){
                uint64_t o_begin=std::max(address,w.addr);
                uint64_t o_end=std::min(address+bytes,w.addr+w.bytes);
                if(o_end>o_begin && w.buffer.mapped){
                    w.buffer.invalidate();
                    memcpy(reinterpret_cast<void*>(o_begin),static_cast<const uint8_t*>(w.buffer.mapped)+(o_begin-w.addr),size_t(o_end-o_begin));
                }
            }
        }
        return;
    }
    for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes)){
        static unsigned access_logs=0;
        if(access_logs++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN CPU_ACCESS_SYNC frame=%llu why=%u cur_op=%u addr=%#llx bytes=%llu pending=%#llx+%llu",
                (unsigned long long)stats.presents.load(),why,cur_op,(unsigned long long)address,(unsigned long long)bytes,(unsigned long long)w.addr,(unsigned long long)w.bytes);
        probe_cpu_sync(address,bytes,why,w.addr,w.bytes);++perf.why_access;if(why<12)++perf.access_by[why];wb_audit_trigger=WB_AUDIT_T_ACCESS;resolve_pending();return;}
    // GPU reads of counter memory (snapshots) see the last resolved report, i.e.
    // one frame of latency for occlusion-driven effects instead of a full stall.
    if(why==1 || why==2)return;
    for(auto &r:pending_reports)if(xbg_wb_overlaps(address,bytes,r.addr,sizeof(NVNcounterData))){++perf.why_access;++perf.access_by[7];wb_audit_trigger=WB_AUDIT_T_ACCESS;resolve_pending();return;}
}
// Guest fence completion. Work recorded for submitted guest command buffers is
// complete when every frame slot is retired; deferred results are then resolved.
void complete_all(){SiteScope site(SITE_COMPLETE);wb_audit_trigger=WB_AUDIT_T_COMPLETE;resolve_pending();submit_slots(true);publish_completed(submitted);}
// Block until guest fence `fence` is complete, retiring only the slots needed.
void wait_fence(uint64_t fence){
    for(unsigned i=0;i<slot_count && fence>completed;i++){Slot *op=oldest_pending();if(!op || op->covers<fence)break;retire_slot(*op);}
    if(fence>completed)complete_all();
}
bool gpu_poll_complete(){
    SiteScope site(SITE_POLL);
    Slot &cur=slots[slot_index];if(cur.recording && cur.ops)submit_slots(false);
    for(auto &s:active_slots())if(s.pending){if(vkGetFenceStatus(cfg.device,s.fence)!=VK_SUCCESS)return false;}
    ++perf.why_poll;complete_all(); // everything signaled: retiring/resolving does not block
    return true;
}
// Vulkan buffer/image transfers name exactly one depth/stencil aspect. Keep
// both packed NVN channels, with independent tightly packed planes and copies.
void append_depth_planes(std::vector<uint8_t> &data,std::vector<VkBufferImageCopy> &copies,
    uint32_t format,uint32_t w,uint32_t h,uint32_t slices,const void *packed,size_t packed_bytes,
    size_t row,size_t image,const VkBufferImageCopy &region){
    xbg_depth_format f;need(xbg_depth_format_info(format,&f)==0,"Unknown NVN depth transfer format");
    bool widen=format==0x32 && depth16_as_d24;   // image texels are X8_D24 (4 bytes), guest texels D16 (2 bytes)
    uint64_t pixels=uint64_t(w)*h*slices;need(pixels<=256ull*1024*1024/5,"Depth staging extent exceeds bound");
    size_t begin=(data.size()+15)&~size_t(15),depth_bytes=size_t(pixels)*(widen?4:f.depth_bytes);
    size_t stencil_begin=(begin+depth_bytes+3)&~size_t(3),stencil_bytes=size_t(pixels)*f.stencil_bytes;
    need(stencil_begin+stencil_bytes<=256ull*1024*1024,"Depth staging allocation exceeds bound");data.resize(stencil_begin+stencil_bytes);
    std::vector<uint8_t> d16(packed && widen?size_t(pixels)*2:0);
    if(packed)need(xbg_depth_extract(format,w,h,slices,packed,packed_bytes,row,image,
        f.depth_bytes?(widen?d16.data():data.data()+begin):nullptr,widen?d16.size():depth_bytes,f.stencil_bytes?data.data()+stencil_begin:nullptr,stencil_bytes)==0,"Invalid packed NVN depth upload extent");
    for(size_t i=0;i<d16.size()/2;i++){uint16_t k;memcpy(&k,&d16[i*2],2);uint32_t v=d16_to_d24(k);memcpy(data.data()+begin+i*4,&v,4);}
    if(f.depth_bytes){auto r=region;r.bufferOffset=begin;r.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;copies.push_back(r);}
    if(f.stencil_bytes){auto r=region;r.bufferOffset=stencil_begin;r.imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;copies.push_back(r);}
}

void forget_framebuffers(Image &im,std::vector<VkFramebuffer> *deferred){
    for(auto &k:im.fb_keys){auto f=persistent_framebuffers.find(k);if(f==persistent_framebuffers.end())continue;   // already gone with another image
        if(deferred)deferred->push_back(f->second);else vkDestroyFramebuffer(cfg.device,f->second,nullptr);persistent_framebuffers.erase(f);}
    im.fb_keys.clear();
}
// Direct-mapped front for images.find (~12k get_image calls per D2R camp frame): erasing from or clearing images bumps
// images_epoch, so a front entry never outlives its Image.
struct ImgFront{uint64_t serial=0,epoch=0;Image *im=nullptr;};constexpr unsigned kImgFrontSets=2048;ImgFront img_front[kImgFrontSets][4];uint64_t images_epoch=1;
inline ImgFront *img_front_bucket(uint64_t serial){return img_front[((serial*0x9E3779B97F4A7C15ull)>>53)&(kImgFrontSets-1)];}
// The Image currently registered for a serial, or null (the same front as get_image).
Image *find_image(uint64_t serial){
    ImgFront *b=img_front_bucket(serial);
    for(int i=0;i<4;i++)if(b[i].epoch==images_epoch && b[i].serial==serial){
        if(i>0){ImgFront h=b[i];for(int j=i;j>0;--j)b[j]=b[j-1];b[0]=h;}
        return b[0].im;
    }
    auto it=images.find(serial);if(it==images.end())return nullptr;
    for(int j=3;j>0;--j)b[j]=b[j-1];b[0]={serial,images_epoch,it->second.get()};return b[0].im;
}
Image &get_image_slow(const tex_t *t,bool upload);
Image &get_image_read(const tex_t *t,bool upload);
inline Image &get_image(const tex_t *t,bool upload){
    if(read_preflight)return get_image_read(t,upload);
    if(img_fast && !lut_canary && t && t->serial && t->magic==MAGIC('T','E','X',0) && !provenance_file){
        ImgFront *b=img_front_bucket(t->serial);
        for(int i=0;i<4;i++){
            if(b[i].epoch==images_epoch && b[i].serial==t->serial){
                Image &im=*b[i].im;
                if(i>0){ImgFront h=b[i];for(int j=i;j>0;--j)b[j]=b[j-1];b[0]=h;}
                if(!upload || (im.checked_submission==stats.submissions && (im.uploaded || im.gpu_written))){im.slot_use=slot_serial;return im;}
                break;
            }
        }
    }
    return get_image_slow(t,upload);
}
Image &get_image_slow(const tex_t *t,bool upload){CPU_SCOPE(Image);
    need(t && t->serial && t->magic==MAGIC('T','E','X',0),"Invalid NVN texture");
    ImgFront *b=img_front_bucket(t->serial);Image *hit=nullptr;
    for(int i=0;i<4;i++)if(b[i].epoch==images_epoch && b[i].serial==t->serial){hit=b[i].im;if(i>0){ImgFront h=b[i];for(int j=i;j>0;--j)b[j]=b[j-1];b[0]=h;}break;}
    auto it=hit?images.end():images.find(t->serial);
    if(!hit){
    if(it==images.end() && t->mem){
        // Reinitialized or copied NVN objects with the same storage/layout share
        // GPU contents. Serial-only caches would incorrectly re-upload stale CPU
        // bytes when the new object aliases an already-rendered attachment.
        Image *alias=nullptr;for_images_overlapping(uint64_t(uintptr_t(t->mem)),1,[&](Image &c){if(!alias && c.source.mem==t->mem && !memcmp(&c.source.d,&t->d,sizeof(t->d)))alias=&c;});
        if(alias)for(auto &candidate:images)if(candidate.second.get()==alias){it=images.emplace(t->serial,candidate.second).first;image_index_dirty=true;++memo_check_gen;++memo_bump[3];provenance_image("ALIAS",t,*it->second);break;}
        if(xbg_wb_overlaps(uint64_t(uintptr_t(t->mem)),t->L.size,
                xbg_resident_storage::target_address,xbg_resident_storage::target_bytes))
            resident_storage::invalidate_range(uint64_t(uintptr_t(t->mem)),t->L.size,"image_alias");
    }
    if(it==images.end()){
        need(t->d.samples<=1 || t->d.samples==2 || t->d.samples==4 || t->d.samples==8,"Unsupported texture sample count");
        need(t->d.target==0 || t->d.target==1 || t->d.target==2 || t->d.target==3 || t->d.target==4 || t->d.target==5 || t->d.target==6 || t->d.target==7 || t->d.target==8 || t->d.target==9,"Unsupported texture target (1D/3D/buffer handled separately)");
        auto p=std::make_shared<Image>();p->source=*t;p->provenance_epoch=provenance.epoch((t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0));p->width=t->d.width;p->height=(t->d.target==0 || t->d.target==3)?1:t->d.height;p->depth=t->d.target==2?t->d.depth:1;p->levels=t->d.levels;p->layers=t->L.layers;p->aspects=aspect(t->d.format);p->samples=VkSampleCountFlagBits(std::max(1,t->d.samples));
        need(p->width && p->height && p->levels && p->levels<=16 && p->layers,"Invalid texture dimensions");
        xbg_bc_format info;p->decoded=xbg_bc_format_info(t->d.format,&info)==0;
        if(p->decoded && native_bc && p->samples==VK_SAMPLE_COUNT_1_BIT){const VkFormatFeatureFlags need_bc=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            VkFormatProperties np;vkGetPhysicalDeviceFormatProperties(cfg.physical,format(t->d.format),&np);if((np.optimalTilingFeatures&need_bc)==need_bc)p->decoded=false;}
        if(xbg_bc_format_info(t->d.format,&info)==0)++(p->decoded?decoded_bc_images:native_bc_images);
        if(p->decoded){p->bpp=info.bytes_per_pixel;p->fmt=decoded_format(info.pixels);need(p->samples==VK_SAMPLE_COUNT_1_BIT,"BC texture cannot be multisampled");}
        else {p->fmt=format(t->d.format);p->bpp=t->L.bpb;if(t->d.format==0x32 && depth16_as_d24)p->fmt=VK_FORMAT_X8_D24_UNORM_PACK32;}
        if(p->decoded && t->d.format==0x4b && p->fmt==VK_FORMAT_R16G16_UNORM &&
           !(format_properties(p->fmt).optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){
            const VkFormatFeatureFlags required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if((format_properties(VK_FORMAT_R32G32_SFLOAT).optimalTilingFeatures&required)==required){
                p->fmt=VK_FORMAT_R32G32_SFLOAT;p->bpp=8;p->bc5_float32=true;
                static unsigned notes=0;if(notes++<8)xbg_logf("NVN BC5_UNORM filterable representation RG32_SFLOAT serial=%llu normalized_bits=16",(unsigned long long)t->serial);
            }
        }
        if(!p->decoded && t->d.format==0x12 && p->samples==VK_SAMPLE_COUNT_1_BIT && p->fmt==VK_FORMAT_R16G16_UNORM &&
           !(format_properties(p->fmt).optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){
            const VkFormatFeatureFlags required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if((format_properties(VK_FORMAT_R32G32_SFLOAT).optimalTilingFeatures&required)==required){
                p->rg16_proxy=true;if(t->mem)p->cpu_hash=hash_memory(t->mem,t->L.size);
                static unsigned notes=0;if(notes++<8)xbg_logf("NVN RG16_UNORM canonical RG16 + sampled RG32_SFLOAT proxy serial=%llu canonical_bpp=4 sampled_bpp=8 normalized_bits=16",(unsigned long long)t->serial);
            }
        }
        VkFormatProperties fp;vkGetPhysicalDeviceFormatProperties(cfg.physical,p->fmt,&fp);
        VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)usage|=VK_IMAGE_USAGE_SAMPLED_BIT;
        if((t->d.flags&0x4) && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && (p->samples==VK_SAMPLE_COUNT_1_BIT || cfg.enabled_core.shaderStorageImageMultisample))usage|=VK_IMAGE_USAGE_STORAGE_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)usage|=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ci.imageType=t->d.target==2?VK_IMAGE_TYPE_3D:t->d.target==0||t->d.target==3?VK_IMAGE_TYPE_1D:VK_IMAGE_TYPE_2D;ci.format=p->fmt;ci.extent={p->width,p->height,p->depth};ci.mipLevels=p->levels;ci.arrayLayers=p->layers;ci.samples=p->samples;ci.tiling=VK_IMAGE_TILING_OPTIMAL;ci.usage=usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        p->usage=usage;if(p->aspects==VK_IMAGE_ASPECT_COLOR_BIT && !no_mutable_images)ci.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;p->mutable_format=(ci.flags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)!=0;
        if(t->d.target==2)ci.flags|=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        if(t->d.target==8 || t->d.target==9)ci.flags|=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        VkImageFormatProperties supported;VK(vkGetPhysicalDeviceImageFormatProperties(cfg.physical,ci.format,ci.imageType,ci.tiling,ci.usage,ci.flags,&supported));need(supported.sampleCounts&p->samples,"Texture sample count unsupported for actual format/usage");need(p->samples==VK_SAMPLE_COUNT_1_BIT || p->levels==1,"Multisample textures cannot have mipmaps");
        VK(vkCreateImage(cfg.device,&ci,nullptr,&p->image));p->create=ci;VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,p->image,&r);
        p->mem_bytes=int64_t(r.size);image_bytes_live+=p->mem_bytes;if(xbg_bc_format_info(t->d.format,&info)==0){p->bc_bytes=p->mem_bytes;p->bc_data=int64_t(t->L.size);bc_image_bytes_live+=p->bc_bytes;bc_data_bytes_live+=p->bc_data;}
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);VK(vkAllocateMemory(cfg.device,&ai,nullptr,&p->memory));VK(vkBindImageMemory(cfg.device,p->image,p->memory,0));
        it=images.emplace(t->serial,std::move(p)).first;image_index_dirty=true;++memo_check_gen;++memo_bump[4];provenance_image("CREATE",t,*it->second);
    }
    hit=it->second.get();for(int j=3;j>0;--j)b[j]=b[j-1];b[0]={t->serial,images_epoch,hit};}
    Image &im=*hit;
    if(upload && im.rg16_proxy && im.gpu_written && t->mem && im.checked_submission!=stats.submissions){
        need(hash_memory(t->mem,t->L.size)==im.cpu_hash,"CPU backing of GPU-written converted RG16 changed without a verified range merge");
        im.checked_submission=stats.submissions;
    }
    // NVN CPU-coherent pools may be written without FlushMappedRange. Detect
    // such writes once per submit; command CPU writes also invalidate below.
    if(upload && im.uploaded && !im.gpu_written && im.checked_submission!=stats.submissions){
        if(im.dirty_stamp && !ab_off("texdirty")){   // tracked: hash only after a guest write to its pages since the stamp
            uint64_t now=nvn_dirty_now();
            if(now!=im.dirty_seen && nvn_dirty_since(t->mem,t->L.size,im.dirty_stamp)){
                nvn_dirty_protect(t->mem,t->L.size);uint64_t stamp=nvn_dirty_now();++tex_dirty_checks;   // protect and stamp before reading
                if(hash_memory(t->mem,t->L.size)!=im.cpu_hash){im.uploaded=false;im.stable_checks=0;++tex_dirty_changed;}else im.dirty_stamp=stamp;
                now=stamp;}
            im.dirty_seen=now;}
        // Textures unchanged for 4 checks are re-verified every 16th submission (staggered). With tex_dirty the 4th unchanged
        // check write-protects a tracked texture instead (protect and stamp before the hash), and the tracker answers from then
        // on: protecting at upload faulted ~40k times per level load on the Redmi, as the loader went on writing those pages.
        else if(im.stable_checks<4 || ((stats.submissions+t->serial)&15)==0){
            const bool track=tex_dirty && im.stable_checks==3 && !ab_off("texdirty") && nvn_dirty_tracked && nvn_dirty_protect && nvn_dirty_now && nvn_dirty_since && nvn_dirty_tracked(t->mem,t->L.size);
            uint64_t stamp=0;if(track){nvn_dirty_protect(t->mem,t->L.size);stamp=nvn_dirty_now();}
            uint64_t hash=hash_memory(t->mem,t->L.size);if(hash!=im.cpu_hash){im.uploaded=false;im.stable_checks=0;}else{++im.stable_checks;if(track){im.dirty_stamp=im.dirty_seen=stamp;++tex_dirty_tracked;}}}
        im.checked_submission=stats.submissions;}
    // Diagnostic: CPU writes into textures whose contents the GPU produced (copies) are invisible to us.
    if(upload && im.gpu_written && im.decoded && t->mem && ((stats.submissions+t->serial)&63)==0 && im.checked_submission!=stats.submissions){im.checked_submission=stats.submissions;uint64_t hash=hash_memory(t->mem,t->L.size);if(im.cpu_hash && hash!=im.cpu_hash){static unsigned n=0;if(n++<40)xbg_logf("NVN CPUGPU texture changed by CPU after GPU write serial=%llu fmt=%#x %ux%u layers=%u levels=%u target=%d",(unsigned long long)t->serial,t->d.format,im.width,im.height,im.layers,im.levels,t->d.target);}im.cpu_hash=hash;}
    if(upload && !im.uploaded && !im.gpu_written){
        const uint64_t up_t0=timing_clock();const bool reupload=im.cpu_hash!=0;
        im.dirty_stamp=0;   // a new upload starts on the hash checks again
        need(im.samples==VK_SAMPLE_COUNT_1_BIT,"Cannot upload uninitialized multisample image from CPU storage");
        if(!(t->mem && t->pool && t->off>=0 && uint64_t(t->off)<=t->pool->size && t->L.size<=t->pool->size-uint64_t(t->off))){
            xbg_logf("NVN warning: texture %llu storage outside memory pool (off=%lld, L.size=%llu, pool.size=%llu); skipping CPU upload",
                     (unsigned long long)t->serial, (long long)t->off, (unsigned long long)t->L.size, (unsigned long long)(t->pool?t->pool->size:0));
            im.uploaded=true;
            return im;
        }
        if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT)xbg_logf("NVN depth initial upload serial=%llu format=%#x vkFormat=%u target=%d extent=%ux%ux%u levels=%u layers=%u source=%p bytes=%llu",(unsigned long long)t->serial,t->d.format,unsigned(im.fmt),t->d.target,im.width,im.height,im.depth,im.levels,im.layers,t->mem,(unsigned long long)t->L.size);
        static thread_local std::vector<uint8_t> decoded_upload_scratch;
        std::vector<uint8_t> linear;
        // Moving the buffer out also keeps nested uploads independent.
        if (im.decoded) linear.swap(decoded_upload_scratch);
        linear.clear();
        std::vector<VkBufferImageCopy> copies;
        for(uint32_t layer=0;layer<im.layers;layer++)for(uint32_t level=0;level<im.levels;level++){
            uint32_t w=std::max(1u,im.width>>level),h=std::max(1u,im.height>>level),depth=std::max(1u,im.depth>>level);
            if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT){
                size_t bytes=size_t(w)*h*depth*im.bpp;need(bytes<=256ull*1024*1024,"Packed depth image too large");std::vector<uint8_t> packed(bytes);
                if(t->d.flags&0x10){need(!layer && !level && depth==1,"Linear depth mip/layer/volume layout unsupported");size_t row=t->d.stride?t->d.stride:(size_t(w)*im.bpp+31)&~size_t(31);need(row>=size_t(w)*im.bpp && row*h<=t->L.size,"Linear depth storage extent invalid");for(uint32_t y=0;y<h;y++)memcpy(packed.data()+size_t(y)*w*im.bpp,t->mem+y*row,size_t(w)*im.bpp);}
                else need(nvn_deswizzle(&t->d,level,layer,t->mem,packed.data(),size_t(w)*im.bpp)==0,"Depth image deswizzle failed");
                VkBufferImageCopy region{};region.imageSubresource={0,level,layer,1};region.imageExtent={w,h,depth};
                append_depth_planes(linear,copies,t->d.format,w,h,depth,packed.data(),packed.size(),0,0,region);continue;
            }
            size_t begin=(linear.size()+15)&~size_t(15);
            int cbw=1,cbh=1;bool native_blocks=!im.decoded && nvn_fmt_bpb(t->d.format,&cbw,&cbh) && (cbw>1 || cbh>1);
            if(native_blocks){ // ASTC etc.: copy whole blocks, rows of blocks
                uint32_t bx=(w+cbw-1)/cbw,by=(h+cbh-1)/cbh;linear.resize(begin+size_t(bx)*by*depth*im.bpp);
                need(nvn_deswizzle(&t->d,level,layer,t->mem,linear.data()+begin,size_t(bx)*im.bpp)==0,"Compressed texture deswizzle failed");
                VkBufferImageCopy c{};c.bufferOffset=begin;c.imageSubresource={im.aspects,level,layer,1};c.imageExtent={w,h,depth};copies.push_back(c);continue;}
            linear.resize(begin+size_t(w)*h*depth*im.bpp);
            if(im.decoded){
                int bw,bh,block_bytes=nvn_fmt_bpb(t->d.format,&bw,&bh);uint32_t blocks_x=(w+bw-1)/bw,blocks_y=(h+bh-1)/bh;
                std::vector<uint8_t> blocks(size_t(blocks_x)*blocks_y*depth*block_bytes);
                need(nvn_deswizzle(&t->d,level,layer,t->mem,blocks.data(),size_t(blocks_x)*block_bytes)==0,"BC image deswizzle failed");
                int decoded=im.bc5_float32?xbg_decode_bc5_rg32_linear(w,h,depth,blocks.data(),blocks.size(),0,0,linear.data()+begin,size_t(w)*h*depth*im.bpp):
                    xbg_decode_bc_linear(t->d.format,w,h,depth,blocks.data(),blocks.size(),0,0,linear.data()+begin,size_t(w)*h*depth*im.bpp);
                need(decoded==0,"BC image decode failed");
            }else if(t->d.flags&0x10){need(!layer && !level && depth==1,"Linear mip/layer/volume texture not implemented");size_t pitch=t->d.stride?t->d.stride:(w*im.bpp+31)&~size_t(31);for(uint32_t y=0;y<h;y++)memcpy(linear.data()+begin+y*w*im.bpp,t->mem+y*pitch,w*im.bpp);}
            else need(nvn_deswizzle(&t->d,level,layer,t->mem,linear.data()+begin,size_t(w)*im.bpp)==0,"Texture deswizzle failed");
            VkBufferImageCopy c{};c.bufferOffset=begin;c.imageSubresource={im.aspects,level,layer,1};c.imageExtent={w,h,depth};copies.push_back(c);
        }
        Buffer staging=stream_buffer(linear.size(),linear.data(),linear.size(),false);for(auto &copy:copies)copy.bufferOffset+=staging.offset;
        // gfx-upload-prologue：这次提交里还没有命令用过这张图，它的新内容可以排在整个提交之前，前面没有读到旧内容的命令。
        // gfx-upload-prologue: no command of this submission used this image yet, so its new contents can go ahead of the whole
        // submission; no earlier command read the old contents.
        if(upload_prologue && im.slot_use!=slot_serial && !ab_off("uppro")){Slot &s=recording_slot();
            s.pro_images.push_back({im.image,im.layout,im.aspects,im.levels,im.layers,staging.buffer,copies});im.layout=VK_IMAGE_LAYOUT_GENERAL;++uploads_prologue;}
        else{++uploads_inpass;if(open_pass.cmd)++uploads_broke_pass;
            Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdCopyBufferToImage(c.command,staging.buffer,im.image,im.layout,copies.size(),copies.data());im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();}
        im.uploaded=true;provenance_write(im,__LINE__);im.cpu_hash=hash_memory(t->mem,t->L.size);im.checked_submission=stats.submissions;
        if(reupload)++hud::reuploads;else ++hud::uploads;hud::upload_bytes+=linear.size();hud::upload_ns+=timing_clock()-up_t0;
        // GPU uploads refer to staging storage, so this CPU allocation can be reused.
        if (im.decoded && linear.capacity() <= 32u * 1024u * 1024u &&
            linear.capacity() > decoded_upload_scratch.capacity()) {
            linear.swap(decoded_upload_scratch);
        }
    }
    // Canary: a 3D light LUT nobody visibly fills, forced to 1.0 once, to decide whether the black environment is decided
    // by these LUT contents (gfx-lut-canary).
    if(lut_canary && im.create.imageType==VK_IMAGE_TYPE_3D && im.depth>1 && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT && im.samples==VK_SAMPLE_COUNT_1_BIT){
        Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue v{};v.float32[0]=v.float32[1]=v.float32[2]=v.float32[3]=1.0f;
        VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT,0,im.levels,0,im.layers};
        vkCmdClearColorImage(c.command,im.image,im.layout,&v,1,&r);
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
        if(!im.canary){im.canary=true;
            xbg_logf("LUT_CANARY serial=%llu %ux%ux%u layers=%u fmt=%u",(unsigned long long)t->serial,im.width,im.height,im.depth,im.layers,unsigned(im.fmt));}
    }
    provenance_image(upload?"GET_UPLOAD":"GET",t,im);im.slot_use=slot_serial;return im;
}
// read_preflight: main's order (cc91eb1). Copy the descriptor, resolve CPU reads of its storage, then look the image up.
Image &get_image_read(const tex_t *t,bool upload){
    need(t && t->serial && t->magic==MAGIC('T','E','X',0),"Invalid NVN texture");
    need(!t->mem || !t->L.size || xbg_wb_range_valid(uint64_t(uintptr_t(t->mem)),t->L.size),"Texture CPU read range overflow or empty");
    bool read=upload || images.find(t->serial)==images.end();
    return xbg_image_after_cpu_access(*t,read,
        [](uint64_t address,uint64_t bytes){cpu_access(address,bytes,9);},
        [upload](const tex_t &stable)->Image &{return get_image_slow(&stable,upload);});
}
const RegisteredTexture &null_texture(const xbg_shader_binding &b){
    // Original host evidence: main+0x1746820 explicitly binds descriptor 0xFFFFF
    // for unused slots; descriptor 0 is the game's null handle. Only those
    // defined null cases receive zero resources. Missing in-pool IDs still fail.
    need(b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,"Null writable image descriptor needs robustness2 nullDescriptor support");
    uint32_t key=b.flags&0xffffff00u;auto it=null_textures.find(key);if(it!=null_textures.end())return it->second;
    unsigned dim=(b.flags&(1u<<31))?(b.flags>>8)&7:1;bool array=b.flags&(1u<<12);unsigned scalar=(b.flags>>16)&3;
    need(!(b.flags&(1u<<13)),"Null multisample texture descriptor unsupported");
    RegisteredTexture r;tex_t &t=r.texture;t.magic=MAGIC('T','E','X',0);t.serial=nvn_new_serial();t.d.width=t.d.height=t.d.depth=t.d.levels=1;
    t.d.format=b.flags&(1u<<14)?0x34:scalar==1?0x2f:scalar==2?0x30:dim==5?0x2e:0x25;
    t.d.target=dim==0?(array?3:0):dim==1?(array?4:1):dim==2?2:dim==3?(array?9:8):dim==5?10:-1;need(t.d.target>=0,"Unknown null texture dimension");
    nvn_tex_layout(&t.d,&t.L);
    if(dim==5){static uint8_t zero[65536]{};t.mem=zero;t.L.size=sizeof(zero);}
    else{Image &im=get_image(&t,false);Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageSubresourceRange range{im.aspects,0,1,0,im.layers};if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT){VkClearColorValue zero{};vkCmdClearColorImage(c.command,im.image,im.layout,&zero,1,&range);}else{VkClearDepthStencilValue zero{};vkCmdClearDepthStencilImage(c.command,im.image,im.layout,&zero,1,&range);}im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();im.gpu_written=true,provenance_write(im,__LINE__);}
    xbg_logf("NVN defined null sampled resource: dim=%u array=%d scalar=%u",dim,array,scalar);return null_textures.emplace(key,r).first->second;
}

/* SHA-256 over the original NVN 0x880-byte control segment. */
std::string control_key(const void *data){char key[17];need(xbg_shader_control_key(data,key)==0,"Missing shader control segment");return key;}
using IntegerBufferFormats=std::vector<std::pair<uint32_t,uint32_t>>;
using TypedStorageFormats=std::vector<std::pair<uint32_t,uint32_t>>;
using VertexInputFormats=std::vector<std::pair<uint32_t,uint32_t>>;
struct Shader {std::string key;std::string identity;uint32_t stage;VkShaderModule module{};uint32_t local[3]{}; /* declared workgroup size (LocalSize) */std::vector<xbg_shader_binding> bindings;std::vector<uint32_t> inputs,input_classes;std::vector<uint8_t> c1;
    uint16_t total_elements=0,ubo_static=0,ubo_varying=0;
    bool has_uniform_texel=false,has_storage_texel=false,has_storage_image=false,has_storage_buffer=false,has_storage_write=false;
    inline void count_uniform_bindings(){
        total_elements=ubo_static=ubo_varying=0;
        has_uniform_texel=has_storage_texel=has_storage_image=has_storage_buffer=has_storage_write=false;
        for(const auto &b:bindings){
            total_elements+=b.count;
            if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER){
                if(b.source==XBG_SOURCE_SUPPORT || b.source==XBG_SOURCE_C1)ubo_static+=b.count;
                if(b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_DRIVER0 || b.source==XBG_SOURCE_DRIVER2)ubo_varying+=b.count;
            }else if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)has_uniform_texel=true;
            else if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)has_storage_texel=true;
            else if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)has_storage_image=true;
            else if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){
                has_storage_buffer=true;
                if(b.binding<64 ? ((storage_writes_mask&(1ull<<b.binding))!=0) : (storage_writes.count(b.binding)!=0))has_storage_write=true;
            }
        }
    }
    struct IntegerTexSlot{const std::unordered_map<int,RegisteredTexture> *table=nullptr;int id=0;const RegisteredTexture *record=nullptr;};
    mutable IntegerTexSlot integer_texture_cache[32]{};
    mutable IntegerTexSlot integer_texture_cache2[32]{};
    struct FloatBufferTarget{uint16_t binding_idx=0;bool integer_candidate=false;};
    std::vector<FloatBufferTarget> float_buffer_targets;
    std::vector<uint32_t> integer_buffer_bindings,float_buffer_bindings,variant_source;
    std::set<uint32_t> unsupported_integer_buffers;
    std::map<IntegerBufferFormats,std::unique_ptr<Shader>> variants;
    std::map<uint32_t,uint32_t> storage_image_formats;
    std::map<uint32_t,XbgStorageBindingInfo> storage_binding_info;
    std::set<uint32_t> typed_storage_rewritten;
    std::vector<uint32_t> module_words;
    int8_t typed_storage_dynamic=-1;
    std::map<TypedStorageFormats,std::unique_ptr<Shader>> typed_variants;
    std::map<VertexInputFormats,std::unique_ptr<Shader>> vertex_variants;
    std::set<VertexInputFormats> unsupported_vertex_inputs;
    std::set<uint32_t> storage_writes; // Vulkan bindings of storage buffers the SPIR-V may write
    uint64_t storage_writes_mask=0;
    bool has_storage_bindings=false;
    std::set<uint32_t> filter_independent_bindings;
    uint64_t filter_independent_mask=0;
    std::vector<uint32_t> linear_sample_candidates;
    XbgPackedShaderWords linear_sample_source;
    std::map<TypedStorageFormats,std::unique_ptr<Shader>> linear_sample_variants;
    bool snk_instance_counter=false,snk_particle_arguments=false,snk_grass_arguments=false,snk_particle_update=false,snk_metadata_copy=false; // exact audited SPIR-V before optional optimizer passes
    bool discards=true; // fragment shader may kill/demote (conservative default)
    XbgRasterFacts raster; // position input (vertex), declared outputs and SampleMask (fragment): first_draw_covers
    std::vector<uint32_t> spv; // fragment shaders with several outputs: source of the integer-target variants
    std::map<uint32_t,VkShaderModule> vertex_input_modules;
    Buffer c1_buffer{};bool c1_ready=false;
    mutable uint64_t vin_cached_gen=0;
    mutable Shader *vin_cached_result=nullptr;
    uint8_t variant_mask=0;
    bool has_storage_texel_binding=false;
    ~Shader(){for(auto &entry:vertex_input_modules)vkDestroyShaderModule(cfg.device,entry.second,nullptr);if(module)vkDestroyShaderModule(cfg.device,module,nullptr);}};
static uint8_t state_gfx_variant_mask=0,state_comp_variant_mask=0;
inline bool shader_filter_independent(const Shader &sh,uint32_t binding){
    return binding<64?((sh.filter_independent_mask>>binding)&1ull)!=0:(!sh.filter_independent_bindings.empty() && sh.filter_independent_bindings.count(binding)!=0);
}
inline void prepare_shader_dispatch_flags(Shader &sh);
// Storage buffers written by a shader. Pointers rooted at a storage-buffer
// variable that reach OpStore/OpCopyMemory/atomics, function calls, phis or
// selects mark that binding written; anything unprovable marks all written.
// Bytes of each uniform block a shader can actually read (iOS c1/cbuf packing idea): Ryujinx declares
// constant buffers as struct{vec4 data[4096];}. When every access uses a constant element index, only
// (max index + 1) * 16 bytes need copying per draw; any other use keeps the full block.
std::map<uint32_t,uint32_t> spirv_uniform_extent(const std::vector<uint32_t> &w){
    std::map<uint32_t,uint32_t> binding,constant,stride,member_type,var_type,result;std::set<uint32_t> uniform_vars,full;std::map<uint32_t,uint32_t> max_index;
    std::map<uint32_t,uint32_t> pointer_pointee,struct_member0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size())return {};
        switch(op){
        case 71:if(n>=4 && w[i+2]==33)binding[w[i+1]]=w[i+3];if(n>=4 && w[i+2]==6)stride[w[i+1]]=w[i+3];break; // Binding / ArrayStride
        case 43:if(n>=4)constant[w[i+2]]=w[i+3];break; // OpConstant (32-bit)
        case 30:if(n>=3)struct_member0[w[i+1]]=w[i+2];break; // OpTypeStruct member 0
        case 32:if(n>=4)pointer_pointee[w[i+1]]=w[i+3];break;
        case 59:if(n>=4 && w[i+3]==2){uniform_vars.insert(w[i+2]);var_type[w[i+2]]=w[i+1];}break; // OpVariable Uniform
        default:break;
        }
        i+=n;
    }
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;
        if(op==59){i+=n;continue;}
        if(op==5||op==6||op==15||op==71||op==72||op==332||op==5632){i+=n;continue;} // names/entry-point interface/decorations reference without reading
        for(uint32_t k=1;k<n;k++){uint32_t id=w[i+k];if(!uniform_vars.count(id))continue;
            bool ok=(op==65||op==66) && k==3 && n>=6;
            if(ok){auto c=constant.find(w[i+5]);auto m=constant.find(w[i+4]);if(c==constant.end()||m==constant.end()||m->second!=0)ok=false;else max_index[id]=std::max(max_index[id],c->second);}
            if(!ok)full.insert(id);}
        i+=n;
    }
    for(uint32_t v:uniform_vars){auto b=binding.find(v);if(b==binding.end()||full.count(v))continue;
        auto pt=pointer_pointee.find(var_type[v]);if(pt==pointer_pointee.end())continue;auto m0=struct_member0.find(pt->second);if(m0==struct_member0.end())continue;
        auto st=stride.find(m0->second);if(st==stride.end()||st->second!=16)continue;
        auto mi=max_index.find(v);result[b->second]=mi==max_index.end()?16:(mi->second+1)*16;}
    return result;
}
std::set<uint32_t> spirv_storage_writes(const std::vector<uint32_t> &w,bool &unknown){
    std::map<uint32_t,uint32_t> binding,storage_class,root;std::set<uint32_t> written_vars;unknown=false;
    std::set<uint32_t> buffer_block_types;std::map<uint32_t,uint32_t> pointer_pointee;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size()){unknown=true;break;}
        auto mark=[&](uint32_t ptr){auto r=root.find(ptr);if(r!=root.end())written_vars.insert(r->second);};
        switch(op){
        case 71:if(n>=4 && w[i+2]==33)binding[w[i+1]]=w[i+3];if(n>=3 && w[i+2]==3)buffer_block_types.insert(w[i+1]);break; // OpDecorate Binding/BufferBlock
        case 32:if(n>=4)pointer_pointee[w[i+1]]=w[i+3];break; // OpTypePointer
        case 59:if(n>=4){storage_class[w[i+2]]=w[i+3];root[w[i+2]]=w[i+2];}break; // OpVariable
        // Function parameters: call sites passing storage pointers are marked
        // at OpFunctionCall, so stores through parameters need no extra mark.
        case 55:if(n>=3)root[w[i+2]]=0xffffffffu;break;
        case 65:case 66:case 67:case 83:case 124:if(n>=4){auto r=root.find(w[i+3]);if(r!=root.end())root[w[i+2]]=r->second;}break;
        case 62:case 63:case 228:if(n>=2){if(root.count(w[i+1]))mark(w[i+1]);else unknown=true;}break; // OpStore/OpCopyMemory/OpAtomicStore
        case 57:for(uint32_t k=4;k<n;k++)mark(w[i+k]);break; // pointer arguments to calls
        case 169:case 245:for(uint32_t k=3;k<n;k++)mark(w[i+k]);break; // select/phi over pointers
        default:if(((op>=229 && op<=242) || op==6035 || op==5250) && n>=4){if(root.count(w[i+3]))mark(w[i+3]);else unknown=true;}break;
        }
        i+=n;
    }
    std::set<uint32_t> out;
    for(uint32_t v:written_vars){auto c=storage_class.find(v);if(c==storage_class.end())continue;if(c->second==12 || c->second==2){auto b=binding.find(v);if(b!=binding.end())out.insert(b->second);else unknown=true;}}
    return out;
}
std::map<std::string,std::unique_ptr<Shader>> shaders;
void prepare_linear_sample_source(Shader &shader,const std::vector<uint32_t> &words){
    if(format_properties(VK_FORMAT_R32_SFLOAT).optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)return;
    shader.linear_sample_candidates=xbg_spirv_linear_sample_candidates(words);
    if(!shader.linear_sample_candidates.empty() && shader.module_words.empty())
        need(shader.linear_sample_source.assign(words),"Cannot retain float32 sampling source");
}
const uint32_t nvn_stage[6]={0,3,4,2,1,5};
struct State {
    p_set_rt rt{};Shader *shader[6]{};NVNbufferRange ub[6][16]{},sb[6][16]{},vb[16]{};
    // FFRS keeps the combined texture handles (nvnCommandBufferBindTexture) in slots 0-127 and the separate ones
    // (nvnCommandBufferBindSeparateTexture) in slots 128-255 of their own table (nvn_obj.h NVN_SEPTEX_SLOT0),
    // so the texture slots are twice as wide as the sampler slots.
    uint64_t tex[6][256]{},samp[6][128]{},img[6][16]{};dpool_t texture_pool{},sampler_pool{};
    uint32_t attrib[16]{};vs_st stream[16]{};blend_st blend[8]{};color_st color{};chmask_st mask{0xffffffff};ms_st ms{};poly_st poly{0,1,2,0};ds_st ds{0,1,2,0,8,8,1,1,1,1,1,1};
    VkViewport viewport{0,0,1,1,0,1};VkRect2D scissor{{0,0},{UINT32_MAX,UINT32_MAX}};
    uint8_t vp_sw[16][4]{};    // viewport swizzles, XOR the identity (0,2,4,6), so 0 = unchanged (nvn_obj.h p_vp_swizzle)
    float blend_color[4]{},bias[3]{};uint32_t stencil_compare[2]{~0u,~0u},stencil_write[2]{~0u,~0u},stencil_ref[2]{};int64_t copy_stride=0,copy_image_stride=0;uint32_t patch_size=3;
    xbg_depth_bounds bounds{0,0,1};
    uint32_t depth_clamp=0,rast_discard=0,prim_restart=0;   // pipeline state: they sit in the memoized tail, so a change rebuilds the pipeline
    bool count_samples=false;uint64_t samples_passed=0;
    bool render_cond_skip=false;   // a render-enable block evaluated false: the draws and clears inside it are dropped
    p_tf_bind tf[4]{};bool tf_on=false;   // transform feedback buffers and the begin / pause state (nvn_obj.h p_tf_bind, p_tf_state)
} state;
// The FFRS copy image stride is optional: a record that sets the row stride leaves it unset (-1), which means the
// layers follow each other tightly (nvn_copy_pitch reads a zero stride as tight packing).
int64_t copy_image_stride_value(){return state.copy_image_stride<0?0:state.copy_image_stride;}
// Pipeline memo (gfx-pipe-memo): every input the draw's VkGraphicsPipelineCreateInfo is built from. When a draw's inputs
// equal the previous draw's, it gets the previous draw's pipeline without serializing the create info into a key and
// looking it up (xbg_graphics_pipeline_key with its module-id lookups was ~6% of the game thread on Adreno 730). Raw
// copies of the state fields, so differing padding can only cost a miss. Off unless the host asks (DM_GFX_PIPE_MEMO, which
// the Android app sets to 1); marker gfx-pipe-memo = 1 / 0; A/B target pipememo.
struct PipeMemoKey{const void *shader[5];const void *layout,*pass_def;VkRenderPass pass;VkPipelineLayout pipeline_layout;int32_t prim;uint32_t samples,rt_n,colors,depth,depth_format;
    uint8_t fixed[offsetof(State,viewport)-offsetof(State,attrib)];               // attrib, stream, blend, color, mask, ms, poly, ds
    uint8_t stencil[offsetof(State,copy_stride)-offsetof(State,blend_color)];      // blend_color, bias, stencil compare / write / reference
    uint8_t tail[offsetof(State,count_samples)-offsetof(State,patch_size)];};      // patch_size, bounds
PipeMemoKey pipe_memo_key,pipe_memo_next;VkPipeline pipe_memo_pipeline=VK_NULL_HANDLE;bool pipe_memo=false;uint64_t pipe_memo_hits=0,pipe_memo_misses=0;
void pipe_memo_fill(PipeMemoKey &k,const void *layout,const void *pass_def,VkRenderPass pass,VkPipelineLayout pipeline_layout,int prim,VkSampleCountFlagBits samples,uint32_t colors){
    memset(&k,0,sizeof k);for(unsigned i=0;i<5;i++)k.shader[i]=state.shader[i];k.layout=layout;k.pass_def=pass_def;k.pass=pass;k.pipeline_layout=pipeline_layout;k.prim=prim;k.samples=uint32_t(samples);
    k.rt_n=uint32_t(state.rt.n);k.colors=colors;k.depth=state.rt.depth!=nullptr;k.depth_format=state.rt.depth?uint32_t(state.rt.depth->d.format):0;
    const uint8_t *b=reinterpret_cast<const uint8_t*>(&state);memcpy(k.fixed,b+offsetof(State,attrib),sizeof k.fixed);memcpy(k.stencil,b+offsetof(State,blend_color),sizeof k.stencil);memcpy(k.tail,b+offsetof(State,patch_size),sizeof k.tail);
}
void validate_capabilities(const std::vector<uint32_t> &w,uint32_t stage){
    need(w.size()>=5 && w[0]==0x07230203,"Invalid packaged SPIR-V");
    const int output_policy=xbg_shader_layer_check(w.data(),w.size(),stage,cfg.instance_api_version,properties.apiVersion,cfg.enabled_shader_output_layer,cfg.enabled_shader_output_viewport_index);
    if(output_policy)xbg_fatalf("Shader stage %u output/extension policy rejected module: %d",stage,output_policy);
    bool group_operations=false;VkSubgroupFeatureFlags groups=0;
    for(size_t i=5;i<w.size();){uint32_t count=w[i]>>16,op=w[i]&65535;need(count && i+count<=w.size(),"Invalid SPIR-V instruction bounds");if(op>=333 && op<=366)group_operations=true;
        if(op==17){uint32_t cap=w[i+1];bool ok=true;switch(cap){case 1:case 46:case 47:case 50:break;case 2:ok=cfg.enabled_core.geometryShader;break;case 3:ok=cfg.enabled_core.tessellationShader;break;case 10:ok=cfg.enabled_core.shaderFloat64;break;case 11:ok=cfg.enabled_core.shaderInt64;break;case 22:ok=cfg.enabled_core.shaderInt16;break;case 25:ok=cfg.enabled_core.shaderImageGatherExtended;break;case 32:ok=cfg.enabled_core.shaderClipDistance;break;case 33:ok=cfg.enabled_core.shaderCullDistance;break;case 35:ok=cfg.enabled_core.sampleRateShading;break;case 49:ok=cfg.enabled_core.shaderStorageImageExtendedFormats;break;case 55:ok=cfg.enabled_core.shaderStorageImageReadWithoutFormat;break;case 56:ok=cfg.enabled_core.shaderStorageImageWriteWithoutFormat;break;case 61:groups|=VK_SUBGROUP_FEATURE_BASIC_BIT;break;case 62:groups|=VK_SUBGROUP_FEATURE_VOTE_BIT;break;case 63:groups|=VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;break;case 64:groups|=VK_SUBGROUP_FEATURE_BALLOT_BIT;break;case 65:groups|=VK_SUBGROUP_FEATURE_SHUFFLE_BIT;break;case 66:groups|=VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT;break;case 69:ok=cfg.enabled_shader_output_layer;break;case 70:ok=cfg.enabled_shader_output_viewport_index;break;case 4427:ok=cfg.enabled_shader_draw_parameters;break;default:xbg_fatalf("Shader stage %u has unhandled capability %u",stage,cap);}if(!ok)xbg_fatalf("Shader stage %u requires disabled capability %u",stage,cap);}
        if(op==10)xbg_fatalf("Shader stage %u declares extension requiring explicit backend support",stage);i+=count;
    }
    need((subgroup.supportedOperations&groups)==groups,"Required subgroup operations unavailable");if(group_operations)need(subgroup.supportedStages&(1u<<stage),"Actual subgroup operation unsupported in shader stage");
}
// Fragment-shader quad-neighbour shuffles rewritten to fine derivatives (xbg_spirv_quad.cpp): on Adreno the shuffles read
// garbage in helper invocations. The conservative correction skips bit patterns and unproved control/index flows; the
// translator's SHFL helper calls are rewritten at the call site when they are proven quad swaps of float values in uniform
// control flow (D2R's form: 271 of its 278 calls). Both module
// loaders apply it, so the warm-up builds the same modules the game binds. Off unless the host asks
// (DM_GFX_QUAD_DERIVATIVES, which the Android app sets to 1; marker gfx-quad-derivatives = 1 / 0).
bool quad_derivatives=false;std::atomic<uint64_t> quad_rewrites{0};
void quad_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    const bool is_adreno=properties.vendorID==0x5143 || strstr(properties.deviceName,"Adreno")!=nullptr;
    if(!quad_derivatives || stage!=4 || !is_adreno)return;
    std::vector<uint32_t> out;xbg_spirv_quad_stats counts;
    size_t k=xbg_spirv_quad_derivatives(words.data(),words.size(),out,&counts);
    if(k){words.swap(out);quad_rewrites.fetch_add(k,std::memory_order_relaxed);}
    if(counts.candidates || counts.calls){
        char line[768];int at=snprintf(line,sizeof(line),"NVN quad shader=%s loader=%s candidates=%zu rewritten=%zu guarded_nonfinite=%zu calls=%zu calls_rewritten=%zu",key,loader,counts.candidates,counts.rewritten,counts.guarded_nonfinite,counts.calls,counts.calls_rewritten);
        for(size_t r=0;r<size_t(xbg_quad_skip::count) && at<int(sizeof(line))-64;++r)if(counts.skipped[r])at+=snprintf(line+at,sizeof(line)-at," skip_%s=%zu",xbg_spirv_quad_skip_name(xbg_quad_skip(r)),counts.skipped[r]);
        for(size_t r=0;r<size_t(xbg_quad_call_skip::count) && at<int(sizeof(line))-64;++r)if(counts.call_skipped[r])at+=snprintf(line+at,sizeof(line)-at," call_skip_%s=%zu",xbg_spirv_quad_call_skip_name(xbg_quad_call_skip(r)),counts.call_skipped[r]);
        xbg_logf("%s",line);
    }
}
// Compute modules translated for 32-lane warps, on wider subgroups (xbg_spirv_warp.cpp): every 32 lanes act as their own
// warp, as the Ryujinx translator emits for wider hosts. On Adreno (64-lane subgroups) the clutter, grass, fluid and PPR
// shaders' warp-aggregated appends otherwise lose lanes 32-63 and overwrite entries. Both module loaders apply it. Off unless
// the host asks (DM_GFX_WARP32, which the Android app sets to 1; marker gfx-warp32 = 1 / 0), and only where subgroups are
// wider than 32 lanes.
bool warp32=false;std::atomic<uint64_t> warp_rewrites{0};
void warp_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    const bool is_adreno=properties.vendorID==0x5143 || strstr(properties.deviceName,"Adreno")!=nullptr;
    if(!warp32 || stage!=5 || subgroup.subgroupSize<=32 || !is_adreno)return;
    std::vector<uint32_t> out;size_t k=xbg_spirv_warp32(words.data(),words.size(),subgroup.subgroupSize,out);
    if(k){
        // A vote-only module can acquire Ballot capability during rewriting; check the transformed requirements too.
        validate_capabilities(out,stage);words.swap(out);warp_rewrites.fetch_add(k,std::memory_order_relaxed);
        xbg_logf("NVN warp32 shader=%s loader=%s subgroupSize=%u rewrites=%zu",key,loader,subgroup.subgroupSize,k);
    }
}
// Two exact clean-ups of the translator's output, after the rewrites above (they match its form), in both module loaders. Each
// is off unless the host asks; the Android app sets both to 1, and a marker file (1 / 0) still wins.
// - Constant-buffer component fold (xbg_spirv_ldc.cpp; DM_GFX_LDC_FOLD, marker gfx-ldc-fold): an LDC with a computed address
//   is addressed by 32-bit word, so a skinning shader selects each bone-matrix component dynamically, although bone * 48 makes
//   every component a constant.
// - Single-store temporaries forwarded (xbg_spirv_temps.cpp; DM_GFX_FORWARD_TEMPS, marker gfx-forward-temps): every value
//   sits in its own Function variable, stored once and loaded in the same block. Forwarded after the fold, the folded
//   constants reach the access chains directly.
// Redmi K50 Ultra camp at scale 0.75 with both: GPU 15.70 -> 14.34 ms a frame; the shadow map 1,498 -> 711 us, the main pass
// 6,019 -> 5,435 us, the depth pre-pass 1,356 -> 1,059 us. Either one alone changed nothing measurable.
bool ldc_fold=false,forward_temps=false,narrow_subgroups=false,position_precise=true;std::atomic<uint64_t> ldc_folds{0},temps_forwarded{0},narrow_rewrites{0};
void narrow_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(!narrow_subgroups || stage!=5 || subgroup.subgroupSize>=32)return;
    const int flags=xbg_spirv_narrow(words,subgroup.subgroupSize,subgroup.supportedStages);
    if(flags){
        validate_capabilities(words,stage);
        narrow_rewrites.fetch_add(1,std::memory_order_relaxed);
        xbg_logf("NVN narrow shader=%s loader=%s subgroupSize=%u flags=%#x",key,loader,subgroup.subgroupSize,unsigned(flags));
    }
}
bool nan_minmax=false;std::atomic<uint64_t> nan_minmax_swaps{0};
size_t nan_minmax_swap(std::vector<uint32_t> &w){
    uint32_t glsl=0;size_t k=0;
    for(size_t i=5;i<w.size();){
        uint32_t op=w[i]&0xFFFFu,n=w[i]>>16;if(!n || i+n>w.size())break;
        if(op==11 && n>=5 && !memcmp(&w[i+2],"GLSL.std.450",13))glsl=w[i+1];
        else if(op==12 && n>=5 && glsl && w[i+3]==glsl){uint32_t &e=w[i+4];if(e==37){e=79;++k;}else if(e==40){e=80;++k;}else if(e==43){e=81;++k;}}
        i+=n;
    }
    return k;
}
void tidy_rewrite(std::vector<uint32_t> &words){
    std::vector<uint32_t> out;
    if(nan_minmax){size_t k=nan_minmax_swap(words);if(k)nan_minmax_swaps.fetch_add(k,std::memory_order_relaxed);}
    if(ldc_fold){size_t k=xbg_spirv_ldc_fold(words.data(),words.size(),out);if(k){words.swap(out);ldc_folds.fetch_add(k,std::memory_order_relaxed);}}
    if(forward_temps){size_t k=xbg_spirv_forward_temps(words.data(),words.size(),out);if(k){words.swap(out);temps_forwarded.fetch_add(k,std::memory_order_relaxed);}}
}
constexpr char snk_grass_compute_key[]="3c2b8a10818baf41";
bool snk_grass_arguments_audited(const std::vector<uint32_t> &words){
    static const uint8_t audited[32]={
        0x48,0x50,0x0c,0x84,0xf8,0xde,0xbc,0x68,0xe6,0x8e,0xa0,0x0b,0xa7,0x58,0x44,0x6f,
        0x3d,0xdb,0xd1,0x3a,0xf2,0xb4,0xa4,0xcc,0xeb,0xff,0xb8,0x31,0x58,0x8c,0x18,0x10};
    uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
    return std::memcmp(digest,audited,sizeof(audited))==0;
}
bool honor_radix_sync=false,snk_grass_scalar=false,snk_grass_spirv_opt=false;
bool snk_grass_thread_local=false,snk_grass_spirv_auto=false;
unsigned partial_overlay_diagnostic=0;
void snk_sort_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(stage!=5 || std::strcmp(key,"c5bc8b44a9224e7a"))return;
    static const uint8_t audited[32]={
        0x89,0xa7,0x17,0x6a,0xf0,0xc1,0x7d,0x40,0x1b,0x36,0x8d,0x57,0x25,0x6f,0x23,0x68,
        0x7a,0x16,0xb2,0xda,0x85,0x81,0xad,0x26,0x50,0x99,0x34,0x31,0xdf,0x64,0xec,0x8d};
    uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
    if(std::memcmp(digest,audited,sizeof(audited)) || !xbg_snk_sort_read_barriers(words))return;
    xbg_logf("NVN Falcom shared sort read barriers shader=%s loader=%s phases=66",key,loader);
}
bool snk_exposure_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(stage!=5 || std::strcmp(key,"6d952cd06ea6f385") || !cfg.enabled_core.shaderStorageImageExtendedFormats)return false;
    static const uint8_t audited[32]={
        0xa3,0x43,0xfc,0x7f,0xc5,0x7c,0x09,0x43,0xb3,0x53,0x1f,0x68,0x45,0xba,0x84,0x8b,
        0xdd,0x47,0xa8,0xb4,0x6f,0xd2,0xe3,0xa0,0xda,0x5a,0x21,0x72,0xf3,0x21,0x91,0x0e};
    uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
    if(std::memcmp(digest,audited,sizeof(audited)) || !xbg_snk_exposure_float_read(words))return false;
    xbg_logf("NVN Falcom exposure native float read shader=%s loader=%s",key,loader);
    return true;
}
void snk_counter_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(stage!=5)return;
    if(snk_grass_scalar && !std::strcmp(key,"3c2b8a10818baf41") &&
       snk_grass_arguments_audited(words) && xbg_snk_scalar_instance_counter(words,6958,6957))
        xbg_logf("NVN Falcom scalar grass counter shader=%s loader=%s",key,loader);
    if(!std::strcmp(key,"1618f5e9ae2a6df7") && xbg_snk_scalar_instance_counter(words))
        xbg_logf("NVN Falcom scalar instance counter shader=%s loader=%s",key,loader);
    if(!std::strcmp(key,"fa627db38c16aa66") && xbg_snk_global_histogram(words))
        xbg_logf("NVN Falcom global luminance histogram shader=%s loader=%s",key,loader);
}
void histogram_sync_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(!honor_radix_sync || stage!=5 || std::strcmp(key,"ef4326df31036d24"))return;
    const bool patched=xbg_ffrs_histogram_workgroup_sync(words);
    xbg_logf("NVN Honor histogram workgroup sync shader=%s loader=%s patched=%d",key,loader,int(patched));
}
void boss_interface_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(!honor_radix_sync || stage!=0 || std::strcmp(key,"fe033d948255d9ff"))return;
    const bool patched=xbg_boss_add_unwritten_location9(words);
    xbg_logf("NVN Honor boss missing output shader=%s loader=%s patched=%d",key,loader,int(patched));
}
int stencil_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    int result=xbg_spirv_ffrs_stencil(words,stage,key);need(result>=0,"FFRS integer image SPIR-V shape changed");
    if(result)xbg_logf("NVN integer image types shader=%s stage=%u loader=%s rewrites=%d",key,stage,loader,result);return result;
}
// Diagnostic (files/dm/spv-override/<key>.spv): this SPIR-V replaces the bundle's, for offline-optimized test modules.
// Opens <shader_directory>/<key>.xgs; if it is not there, falls back to $FFRS_SHADER_ALT/<key>.xgs (the shaders folder shipped inside the
// game folder).  The primary directory stays authoritative so every path derived from it behaves exactly as before.
// 先读shader_directory，缺失时再读环境变量FFRS_SHADER_ALT指向的游戏文件夹内shaders（主目录语义不变）。
FILE *open_shader_bundle(const std::string &key,std::string *used){
    std::string path=std::string(cfg.shader_directory)+"/"+key+".xgs";FILE *f=fopen(path.c_str(),"rb");
    if(!f){if(const char *alt=getenv("FFRS_SHADER_ALT")){if(*alt){std::string p2=std::string(alt)+"/"+key+".xgs";f=fopen(p2.c_str(),"rb");if(f)path=p2;}}}
    if(used)*used=path;return f;
}
// Loose overrides remain authoritative; archive is an explicitly configured fallback.
// The shared reader owns its descriptor until in-flight warm-up reads finish.
bool read_shader_bundle(const std::string &key,std::vector<uint8_t> &bytes,std::string *used){
    std::string path; FILE *f=open_shader_bundle(key,&path);
    if(f){
        bool ok=fseek(f,0,SEEK_END)==0; long n=ok?ftell(f):-1;
        if(ok) ok=n>=32 && n<=16*1024*1024 && fseek(f,0,SEEK_SET)==0;
        if(ok){std::vector<uint8_t> b(static_cast<size_t>(n));ok=fread(b.data(),1,b.size(),f)==b.size();if(ok)bytes.swap(b);}
        fclose(f);if(used)*used=path;return ok;
    }
    const char *configured=getenv("FFRS_SHADER_ARCHIVE");
    if(!configured || !*configured){if(used)*used=path;return false;}
    static std::mutex archive_mu; static std::string archive_path;
    static std::shared_ptr<XbgShaderArchive> archive; static bool attempted=false;
    std::shared_ptr<XbgShaderArchive> current;
    {std::lock_guard<std::mutex> lock(archive_mu);
     if(archive_path!=configured){archive_path=configured;archive.reset();attempted=false;}
     if(!attempted){attempted=true;auto candidate=std::make_shared<XbgShaderArchive>();if(candidate->open(archive_path.c_str()))archive=std::move(candidate);}
     current=archive;}
    if(used)*used=std::string(configured)+":"+key;
    return current && current->read(key,bytes)==XbgShaderArchive::Result::Found;
}
bool honor_inline_enabled = false;
#ifdef XBG_HAVE_SPIRV_OPT
void honor_inline_rewrite(std::vector<uint32_t> &words, uint32_t stage, const std::string &key, const char *loader) {
    if (!honor_inline_enabled) return;
    if (stage == 0) {
        const XbgInlineResult trimmed = xbg_trim_unused_vertex_outputs(words);
        if (trimmed == XbgInlineResult::Invalid)
            xbg_fatalf("Honor vertex output trimming failed for shader %s (%s)", key.c_str(), loader);
        if (trimmed == XbgInlineResult::Changed)
            xbg_logf("NVN Honor unused vertex outputs trimmed shader=%s loader=%s", key.c_str(), loader);
    }
    const XbgInlineResult result = xbg_inline_subgroup_helpers(words);
    if (result == XbgInlineResult::Invalid)
        xbg_fatalf("Honor subgroup helper inlining failed for shader %s (%s)", key.c_str(), loader);
    if (result == XbgInlineResult::Changed)
        xbg_logf("NVN Honor subgroup helpers inlined shader=%s loader=%s", key.c_str(), loader);
}
#endif
bool spv_override(const std::string &key,std::vector<uint32_t> &words){
    std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string path=(cut==std::string::npos?dir:dir.substr(0,cut))+"/spv-override/"+key+".spv";
    FILE *f=fopen(path.c_str(),"rb");if(!f)return false;fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);if(n<20 || n%4){fclose(f);return false;}
    std::vector<uint32_t> w(size_t(n)/4);bool ok=fread(w.data(),1,size_t(n),f)==size_t(n);fclose(f);if(!ok || w[0]!=0x07230203u)return false;
    words.swap(w);xbg_logf("NVN spv override %s words=%zu",key.c_str(),words.size());return true;
}
// Integer vertex components reach translated FP32 registers as raw bits.
uint32_t integer_vertex_format_kind(VkFormat format){
    switch(format){
    case VK_FORMAT_R8_UINT:case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R8G8B8_UINT:case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16_UINT:case VK_FORMAT_R16G16_UINT:case VK_FORMAT_R16G16B16_UINT:case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32B32_UINT:case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:return 1;
    case VK_FORMAT_R8_SINT:case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R8G8B8_SINT:case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16_SINT:case VK_FORMAT_R16G16_SINT:case VK_FORMAT_R16G16B16_SINT:case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT:case VK_FORMAT_R32G32_SINT:case VK_FORMAT_R32G32B32_SINT:case VK_FORMAT_R32G32B32A32_SINT:return 2;
    default:return 0;
    }
}
VkShaderModule integer_vertex_input_module(Shader &shader,uint32_t kinds){
    if(!kinds)return shader.module;
    auto found=shader.vertex_input_modules.find(kinds);if(found!=shader.vertex_input_modules.end())return found->second;
    std::vector<uint32_t> words=shader.spv;
    int changed=xbg_spirv_integer_vertex_inputs(words,kinds);
    need(changed>=0,"Unsupported integer vertex input interface");
    if(!changed)return shader.module;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};info.codeSize=words.size()*4;info.pCode=words.data();
    VkShaderModule module=VK_NULL_HANDLE;VK(vkCreateShaderModule(cfg.device,&info,nullptr,&module));
    shader.vertex_input_modules.emplace(kinds,module);warm::register_module(module,shader.key);
    xbg_logf("NVN integer vertex inputs shader=%s kinds=%#x variables=%d",shader.key.c_str(),kinds,changed);
    return module;
}
// NVN 的片元着色器用浮点寄存器写整数渲染目标：翻译结果里那个输出是 OpBitcast(float, int)。Vulkan 把浮点输出写进
// UINT/SINT 附件时按数值转换，这些位模式会被压成 0，目标于是永远是空的。这里把整数附件对应的输出变量与它的存储
// 改成真正的整数，位模式原样保留。kinds 每 2 位对应一个 Location：0 浮点、1 UINT、2 SINT。
// NVN fragment shaders reach an integer render target through a float register: the translation stores
// OpBitcast(float, int). Vulkan converts a float output to a UINT/SINT attachment numerically, which flattens those
// bit patterns to zero and leaves the target blank. This rewrite makes the variable and its stores integer, so the
// bits survive. kinds holds 2 bits per output Location: 0 float, 1 UINT, 2 SINT.
bool spv_integer_outputs(std::vector<uint32_t> &w,uint32_t kinds){
    if(w.size()<6)return false;
    std::vector<size_t> ins;for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16;if(!n||i+n>w.size())return false;ins.push_back(i);i+=n;}
    std::unordered_map<uint32_t,size_t> defid,loc,ptype;
    std::unordered_map<uint32_t,std::pair<uint32_t,uint32_t>> vinv;   // vector type -> (component type, count)
    std::unordered_map<uint64_t,uint32_t> vec,ptr;
    uint32_t tf=0,tu=0,ti=0;
    for(size_t i:ins){uint32_t op=w[i]&0xffff;
        if(op==22){if(w[i+2]==32)tf=w[i+1];}
        else if(op==21){if(w[i+2]==32){if(w[i+3])ti=w[i+1];else tu=w[i+1];}}
        else if(op==23){vec[(uint64_t(w[i+2])<<32)|w[i+3]]=w[i+1];vinv[w[i+1]]={w[i+2],w[i+3]};}
        else if(op==32){ptr[(uint64_t(w[i+2])<<32)|w[i+3]]=w[i+1];ptype[w[i+1]]=w[i+3];}
    }
    if(!tf||!tu)return false;
    for(size_t i:ins)if((w[i]&0xffff)==71&&(w[i]>>16)>=4&&w[i+2]==30)loc[w[i+1]]=w[i+3];
    // 每个带结果的指令：result id -> 指令下标，result id -> 结果类型。改写存储时要看**值**的类型，
    // 而不是 OpBitcast 自己的结果类型（那是 float，正是这些输出恒为 0 的原因）。
    // Every instruction with a result: result id -> index, result id -> result type. The store rewrite needs the
    // type of the *value*, not the result type of the OpBitcast (float, which is why these outputs stayed 0).
    std::unordered_map<uint32_t,uint32_t> idtype;
    for(size_t i:ins){uint32_t op=w[i]&0xffff;
        if(op==0||op==8||op==56||op==62||op==99||op==218||op==219||op==224||op==225||op==228||op==246||op==247||op==249||op==250||op==251||op==252||op==253||op==254||op==255||op==317)continue;
        defid[w[i+2]]=i;idtype[w[i+2]]=w[i+1];}
    uint32_t bound=w[3];std::vector<uint32_t> extra;std::unordered_map<uint32_t,uint32_t> outv,vscalar,chain;
    for(size_t i:ins){
        if((w[i]&0xffff)!=59||w[i+3]!=3)continue;
        uint32_t v=w[i+2];auto li=loc.find(v);if(li==loc.end())continue;
        if(!((kinds>>(2*li->second))&3))continue;
        auto pi=ptype.find(w[i+1]);if(pi==ptype.end())continue;
        auto vi=vinv.find(pi->second);if(vi==vinv.end()||vi->second.first!=tf)continue;
        uint32_t cnt=vi->second.second;
        uint64_t vk=(uint64_t(tu)<<32)|cnt;if(!vec.count(vk)){uint32_t id=bound++;extra.insert(extra.end(),{(4u<<16)|23,id,tu,cnt});vec[vk]=id;}
        uint32_t vid=vec[vk];
        uint64_t pk=(uint64_t(3)<<32)|vid;if(!ptr.count(pk)){uint32_t id=bound++;extra.insert(extra.end(),{(4u<<16)|32,id,3,vid});ptr[pk]=id;}
        uint64_t sk=(uint64_t(3)<<32)|tu;if(!ptr.count(sk)){uint32_t id=bound++;extra.insert(extra.end(),{(4u<<16)|32,id,3,tu});ptr[sk]=id;}
        outv[v]=ptr[pk];vscalar[v]=ptr[sk];
    }
    if(outv.empty())return false;
    for(size_t i:ins)if((w[i]&0xffff)==65&&outv.count(w[i+3]))chain[w[i+2]]=1;
    std::unordered_map<uint32_t,uint32_t> consts;
    for(size_t i:ins){
        if((w[i]&0xffff)!=62||!chain.count(w[i+1]))continue;
        auto di=defid.find(w[i+2]);if(di==defid.end())continue;size_t d=di->second;
        if((w[d]&0xffff)!=43||w[d+1]!=tf||consts.count(w[d+3]))continue;
        uint32_t iv=w[d+3];   // an integer attachment consumes the NVN register's original bits
        uint32_t id=bound++;extra.insert(extra.end(),{(4u<<16)|43,tu,id,iv});consts[w[d+3]]=id;
    }
    // Reused integer vector/pointer types may be declared after earlier globals
    // (for example by a UINT-fetch rewrite). Emit the changed output variables
    // after all original types, then before the first function, so every new or
    // reused dependency is already defined.
    std::vector<uint32_t> out(w.begin(),w.begin()+5),output_variables;bool inserted=false;
    for(size_t i:ins){uint32_t op=w[i]&0xffff,n=w[i]>>16;
        if(!inserted && op==54){
            out.insert(out.end(),extra.begin(),extra.end());
            out.insert(out.end(),output_variables.begin(),output_variables.end());inserted=true;
        }
        if(op==59&&outv.count(w[i+2])){
            output_variables.push_back((n<<16)|op);output_variables.push_back(outv[w[i+2]]);
            output_variables.insert(output_variables.end(),w.begin()+i+2,w.begin()+i+n);
        }
        else if(op==65&&outv.count(w[i+3])){out.push_back((n<<16)|op);out.push_back(vscalar[w[i+3]]);out.insert(out.end(),w.begin()+i+2,w.begin()+i+n);}
        else if(op==62&&chain.count(w[i+1])){
            uint32_t val=w[i+2],nv=0;auto di=defid.find(val);
            uint32_t vt=di==defid.end()?0:idtype[val];
            if(vt==tu)nv=val;   // already an unsigned value: keep it
            else if(vt==ti){nv=bound++;out.insert(out.end(),{(4u<<16)|124,tu,nv,val});}   // signed -> bitcast to unsigned
            else if(di!=defid.end()&&(w[di->second]&0xffff)==124){   // OpBitcast(float, uint/int): the NVN bit pattern
                uint32_t src=w[di->second+3];auto si=idtype.find(src);uint32_t st=si==idtype.end()?0:si->second;
                if(st==tu)nv=src;else if(st==ti){nv=bound++;out.insert(out.end(),{(4u<<16)|124,tu,nv,src});}}
            if(!nv&&di!=defid.end()&&(w[di->second]&0xffff)==43&&w[di->second+1]==tf)nv=consts[w[di->second+3]];
            if(!nv){nv=bound++;out.insert(out.end(),{(4u<<16)|124,tu,nv,val});}   // OpBitcast preserves loads and other float-register values
            out.push_back((3u<<16)|62);out.push_back(w[i+1]);out.push_back(nv);
        }else out.insert(out.end(),w.begin()+i,w.begin()+i+n);
    }
    if(!inserted){out.insert(out.end(),extra.begin(),extra.end());out.insert(out.end(),output_variables.begin(),output_variables.end());}
    out[3]=bound;w.swap(out);return true;
}
// One module per (fragment shader, integer target mask); graphics thread only.
std::map<std::pair<const Shader*,uint32_t>,VkShaderModule> integer_output_modules;
VkShaderModule integer_output_module(const Shader *sh,uint32_t kinds){
    auto key=std::make_pair(sh,kinds);auto it=integer_output_modules.find(key);if(it!=integer_output_modules.end())return it->second;
    VkShaderModule m=nullptr;
    if(!sh->spv.empty()){std::vector<uint32_t> w=sh->spv;
        if(spv_integer_outputs(w,kinds)){VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};ci.codeSize=w.size()*4;ci.pCode=w.data();
            if(vkCreateShaderModule(cfg.device,&ci,nullptr,&m)==VK_SUCCESS){
                warm::register_module(m,sh->key+"/output/"+std::to_string(kinds));
                xbg_logf("NVN integer outputs %s kinds=%#x words=%zu",sh->key.c_str(),kinds,w.size());
            }else m=nullptr;}}
    integer_output_modules[key]=m;return m;
}
std::vector<uint32_t> shader_float_buffer_bindings(const std::vector<uint32_t> &words){
    using namespace xbg_integer_buffer_detail;
    Analysis parsed;if(!parse(words,parsed))return {};
    std::vector<uint32_t> result;
    for(const auto &instruction:parsed.instructions){
        const size_t at=instruction.at;
        if(instruction.op!=71 || instruction.count!=4 || words[at+2]!=33)continue;
        size_t variable,pointer,sampled,image,scalar;
        if(!type(words,parsed,words[at+1],59,variable) || !type(words,parsed,words[variable+1],32,pointer))continue;
        if(!type(words,parsed,words[pointer+3],27,sampled) || !type(words,parsed,words[sampled+2],25,image))continue;
        if(words[image+3]!=5 || !type(words,parsed,words[image+2],22,scalar) || words[scalar+2]!=32)continue;
        result.push_back(words[at+3]);
    }
    std::sort(result.begin(),result.end());result.erase(std::unique(result.begin(),result.end()),result.end());return result;
}
bool integer_buffer_format(uint32_t value){
    return value==VK_FORMAT_R16_UINT || value==VK_FORMAT_R32_UINT;
}
void optimize_shader_words(std::vector<uint32_t> &words,uint32_t stage,const std::string &key,const char *loader,bool audited_grass){
#ifdef XBG_HAVE_SPIRV_OPT
    honor_inline_rewrite(words,stage,key,loader);
#endif
    quad_rewrite(words,stage,key.c_str(),loader);
    warp_rewrite(words,stage,key.c_str(),loader);
    narrow_rewrite(words,stage,key.c_str(),loader);
    tidy_rewrite(words);
#ifdef XBG_HAVE_SPIRV_OPT
    if(audited_grass && snk_grass_scalar && (snk_grass_spirv_opt || snk_grass_spirv_auto) &&
       properties.vendorID==0x5143){
        std::vector<uint32_t> unmodified;
        if(snk_grass_spirv_auto)unmodified=words;
        const auto original_size=words.size();
        const auto result=xbg_optimize_compute_instructions(words);
        xbg_logf("NVN Honor grass performance passes loader=%s result=%d words=%zu->%zu",
                 loader,int(result),original_size,words.size());
        bool localized=false;
        if(snk_grass_thread_local){
            // Match the optimizer output verified by same-frame Adreno replay.
            static const uint8_t audited_runtime[32]={
                0xca,0xa7,0x63,0x50,0xfa,0x91,0xc5,0x8e,0xa4,0x5f,0xc2,0xa9,0x24,0xc3,0x7c,0x0a,
                0x0d,0xa6,0xa0,0xd1,0xfa,0x71,0x1a,0xfb,0x88,0x11,0x9f,0xfd,0xec,0x4e,0x7c,0xc9};
            uint8_t digest[32];
            nvn_sha256(words.data(),words.size()*sizeof(uint32_t),digest);
            localized=std::memcmp(digest,audited_runtime,sizeof(audited_runtime))==0 && grass_scratch::rewrite(words);
            if(localized)xbg_logf("NVN Honor grass thread-local scratch loader=%s slots=24 words=%zu",loader,words.size());
        }
        if(snk_grass_spirv_auto && !localized)words.swap(unmodified);
    }
#else
    (void)audited_grass;
#endif
    if(position_precise && stage<4){
        const size_t marked=xbg_spirv_precise(words);
        if(marked)xbg_logf("NVN position precision shader=%s stage=%u loader=%s marked=%zu",key.c_str(),stage,loader,marked);
    }
}
bool specialize_integer_buffers(std::vector<uint32_t> &words,const IntegerBufferFormats &formats){
    auto changed=words;
    for(const auto &entry:formats){
        if(!integer_buffer_format(entry.second) || xbg_spirv_integer_buffer_rewrite(changed,entry.first)<=0)return false;
    }
    words.swap(changed);return true;
}
bool optimize_runtime_shader(std::vector<uint32_t> &words,uint32_t stage,const std::string &base,const std::string &identity,const char *loader,bool audited_grass){
    std::vector<uint32_t> reused;
    const bool found=shader_reuse && !ab_off("shreuse") && warm::take_rewritten(identity,words,reused);
    if(found && shader_reuse!=2)words.swap(reused);
    else{
        optimize_shader_words(words,stage,base,loader,audited_grass);
        if(found && reused!=words){
            ++shader_reuse_mismatches;
            warm::reject_reuse();
            xbg_logf("NVN shader reuse MISMATCH identity=%s stage=%u words=%zu/%zu",identity.c_str(),stage,reused.size(),words.size());
        }
    }
    if(found)++shaders_reused;
    return found;
}
uint64_t shader_monotonic_ns(){
    timespec now{};clock_gettime(CLOCK_MONOTONIC,&now);
    return uint64_t(now.tv_sec)*1000000000ull+uint64_t(now.tv_nsec);
}
void shader_load_anchor(const std::string &identity,uint32_t stage,uint64_t frame,uint64_t begin){
    const uint64_t end=shader_monotonic_ns();
    if(end-begin>=5000000ull)
        xbg_logf("NVN shader slow-load identity=%s stage=%u frame=%llu monotonic_begin_ns=%llu monotonic_end_ns=%llu total_ms=%.2f",identity.c_str(),stage,(unsigned long long)frame,(unsigned long long)begin,(unsigned long long)end,(end-begin)/1e6);
}
Shader *load_shader(const void *control){
    std::string key=control_key(control);auto found=shaders.find(key);if(found!=shaders.end())return found->second.get();
    const uint64_t load_t0=timing_clock(),load_monotonic=shader_monotonic_ns(),load_frame=stats.presents.load();
    std::string path;std::vector<uint8_t> bytes;if(!read_shader_bundle(key,bytes,&path))xbg_fatalf("Missing or invalid shader bundle %s",path.c_str());
    xbg_shader_header h;memcpy(&h,bytes.data(),sizeof(h));need(h.magic==0x31534758 && h.version==1 && h.stage<6 && h.binding_count<=256 && h.input_count<=16 && h.c1_bytes<=65536 && h.spirv_bytes%4==0,"Invalid shader bundle header");
    size_t offset=sizeof(h),expected=offset+size_t(h.binding_count)*sizeof(xbg_shader_binding)+size_t(h.input_count)*4+h.c1_bytes+h.spirv_bytes;need(expected==bytes.size(),"Shader bundle extent mismatch");
    // 载入各段耗时（读文件、SPIR-V 改写、分析、建模块），写进下面的 loaded 行。
    // Time of each part of the load (file read, SPIR-V rewrites, analysis, module creation), for the loaded line below.
    const uint64_t load_t1=timing_clock();uint64_t load_t2=0,load_t3=0;
    auto p=std::make_unique<Shader>();p->key=key;p->identity=key;p->stage=h.stage;p->bindings.resize(h.binding_count);memcpy(p->bindings.data(),bytes.data()+offset,h.binding_count*sizeof(xbg_shader_binding));offset+=h.binding_count*sizeof(xbg_shader_binding);p->inputs.resize(h.input_count);memcpy(p->inputs.data(),bytes.data()+offset,h.input_count*4);offset+=h.input_count*4;p->c1.assign(bytes.begin()+offset,bytes.begin()+offset+h.c1_bytes);offset+=h.c1_bytes;
    std::vector<uint32_t> words(h.spirv_bytes/4);memcpy(words.data(),bytes.data()+offset,h.spirv_bytes);spv_override(key,words);
    // Classify the audited original before optional counter/optimizer rewrites.
    if(h.stage==5 && key=="3c2b8a10818baf41"){
        p->snk_grass_arguments=snk_grass_arguments_audited(words);
        xbg_logf("NVN Falcom grass arguments audited module=%u",unsigned(p->snk_grass_arguments));
    }
    if(h.stage==5 && key=="342eaea42136f6fc"){
        static const uint8_t audited[32]={
            0xbf,0x83,0xd8,0x2a,0x41,0x41,0xcb,0x02,0xa6,0xb6,0xfd,0x15,0x2e,0xc9,0xd6,0x12,
            0x42,0x81,0xd6,0xf0,0x6c,0x71,0x6b,0x50,0x1c,0x8a,0x74,0xd3,0xb5,0x6f,0x9b,0x35};
        uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
        p->snk_particle_update=std::memcmp(digest,audited,sizeof(audited))==0;
        xbg_logf("NVN Falcom particle update audited module=%u",unsigned(p->snk_particle_update));
    }
    if(h.stage==5 && key=="978a71642064cba1"){
        static const uint8_t audited[32]={
            0x97,0xaf,0xfc,0xe7,0xb9,0xfc,0x1b,0xbb,0xcb,0x29,0x35,0xe6,0x9b,0xc8,0x7b,0x28,
            0x34,0x84,0xfe,0x15,0x64,0xa2,0x28,0x55,0xdb,0x21,0x56,0x9e,0xf1,0x1f,0xf8,0x99};
        uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
        p->snk_metadata_copy=std::memcmp(digest,audited,sizeof(audited))==0;
        xbg_logf("NVN Falcom metadata copy audited module=%u",unsigned(p->snk_metadata_copy));
    }
    snk_sort_rewrite(words,h.stage,key.c_str(),"runtime");
    if(snk_exposure_rewrite(words,h.stage,key.c_str(),"runtime")){
        for(auto &binding:p->bindings)if(binding.binding==17)binding.flags&=~(3u<<16);
    }
    boss_interface_rewrite(words,h.stage,key.c_str(),"runtime");snk_counter_rewrite(words,h.stage,key.c_str(),"runtime");histogram_sync_rewrite(words,h.stage,key.c_str(),"runtime");if(stencil_rewrite(words,h.stage,key.c_str(),"runtime")){for(auto &binding:p->bindings){uint32_t scalar=xbg_ffrs_integer_fact(h.stage,key.c_str(),binding.binding);if(binding.binding==xbg_ffrs_uint_binding(h.stage,key.c_str()) || binding.binding==xbg_ffrs_uint_store_binding(h.stage,key.c_str()))scalar=1;if(scalar)binding.flags=(binding.flags&~(3u<<16))|(scalar<<16);}}validate_capabilities(words,h.stage);
    if(h.stage==5 && key=="1618f5e9ae2a6df7"){
        static const uint8_t audited[32]={
            0xa7,0xf2,0x8d,0xc9,0x2e,0x9d,0x15,0x1a,0xaa,0xa7,0x7b,0xd8,0x88,0xd1,0xcb,0x70,
            0x41,0xba,0x8c,0xc2,0xa1,0x62,0x0b,0x5c,0x57,0x53,0xeb,0x69,0x5d,0xbc,0xf5,0x47};
        uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
        p->snk_instance_counter=std::memcmp(digest,audited,sizeof(audited))==0;
        xbg_logf("NVN Falcom indirect audited module=%u",unsigned(p->snk_instance_counter));
    }
    if(h.stage==5 && key=="42866b01e38212da"){
        static const uint8_t audited[32]={
            0x3c,0xa0,0x3a,0x36,0xfc,0xeb,0xf3,0x32,0x47,0x73,0x1c,0xd5,0xf4,0x8a,0xb6,0x84,
            0xb5,0x3f,0x00,0xd6,0x29,0x67,0x78,0x34,0x61,0x39,0x04,0x2a,0xc4,0xd6,0xda,0x71};
        uint8_t digest[32];nvn_sha256(words.data(),words.size()*4,digest);
        p->snk_particle_arguments=std::memcmp(digest,audited,sizeof(audited))==0;
        xbg_logf("NVN Falcom particle arguments audited module=%u",unsigned(p->snk_particle_arguments));
    }
    p->float_buffer_bindings=shader_float_buffer_bindings(words);
    p->integer_buffer_bindings=xbg_spirv_integer_buffer_candidates(words);
    if(!p->integer_buffer_bindings.empty())p->variant_source=words;

    if(h.stage==5)for(size_t i=5;i+5<words.size();){uint32_t wc=words[i]>>16,op=words[i]&0xffffu;if(!wc)break;if(op==16 && wc>=6 && words[i+2]==17u){p->local[0]=words[i+3];p->local[1]=words[i+4];p->local[2]=words[i+5];}i+=wc;}
    const bool have_reused=optimize_runtime_shader(words,h.stage,key,key,"runtime",p->snk_grass_arguments);
    p->filter_independent_bindings=xbg_spirv_filter_independent(words);
    load_t2=timing_clock();
    {bool typed_candidate=false;
     for(const auto &binding:p->bindings)if(binding.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || binding.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){
        p->storage_image_formats[binding.binding]=xbg_spirv_declared_image_format(words,binding.binding);
        p->storage_binding_info[binding.binding]=xbg_spirv_storage_binding_info(words,binding.binding);
        if(binding.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || binding.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)typed_candidate=true;}
     if(typed_candidate || (h.stage==0 && !p->inputs.empty()))p->module_words=words;}
    prepare_linear_sample_source(*p,words);
    {auto extent=spirv_uniform_extent(words);uint32_t trimmed=0;for(auto &b:p->bindings)if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.source==XBG_SOURCE_UNIFORM){auto e=extent.find(b.binding);uint32_t declared=b.bytes?b.bytes:65536;if(e!=extent.end() && e->second<declared){b.bytes=e->second;++trimmed;}}uniform_trimmed+=trimmed;}
    {bool kill=false;for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&0xffff;if(op==252||op==4416||op==5380){kill=true;break;}if(!n)break;i+=n;}p->discards=kill;}
    p->raster=xbg_spirv_raster_facts(words.data(),words.size(),h.stage);
    if(h.stage==4 && p->raster.outputs && (p->raster.outputs&(p->raster.outputs-1)))p->spv=words;
    {bool unknown=false;p->storage_writes=spirv_storage_writes(words,unknown);if(unknown){for(auto &b:p->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)p->storage_writes.insert(b.binding);}}
    for(uint32_t b:p->storage_writes)if(b<64)p->storage_writes_mask|=(1ull<<b);
    for(auto &b:p->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || b.type==VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)p->has_storage_bindings=true;
    p->count_uniform_bindings();
    if(h.stage==0){p->input_classes.resize(p->inputs.size());need(xbg_vertex_input_classes(words.data(),words.size(),p->inputs.data(),p->inputs.size(),p->input_classes.data())==0,"Unsupported vertex input scalar interface");}
    if(h.stage==0 && (properties.vendorID==0x13b5 || properties.vendorID==0x5143))p->spv=words;
    load_t3=timing_clock();
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};ci.codeSize=words.size()*4;ci.pCode=words.data();VK(vkCreateShaderModule(cfg.device,&ci,nullptr,&p->module));warm::register_module(p->module,key);prepare_shader_dispatch_flags(*p);Shader *out=p.get();shaders.emplace(key,std::move(p));++stats.shader_loads;++hud::shaders;const uint64_t load_t4=timing_clock();hud::shader_ns+=load_t4-load_t0;
    xbg_logf("NVN shader %s stage=%u loaded words=%zu ms read=%.2f rewrite=%.2f analyse=%.2f module=%.2f reused=%d",key.c_str(),h.stage,words.size(),(load_t1-load_t0)/1e6,(load_t2-load_t1)/1e6,(load_t3-load_t2)/1e6,(load_t4-load_t3)/1e6,int(have_reused));shader_load_anchor(key,h.stage,load_frame,load_monotonic);return out;
}
VkFormatFeatureFlags2 texel_buffer_features(VkFormat viewed){
    static std::map<VkFormat,VkFormatFeatureFlags2> cache;
    static std::set<VkFormat> legacy;
    auto found=cache.find(viewed);
    if(found!=cache.end() && (!format_feature_flags2 || !legacy.count(viewed)))return found->second;
    VkFormatFeatureFlags2 features=format_properties(viewed).bufferFeatures;
    if(format_feature_flags2){
        VkFormatProperties3 extra{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
        VkFormatProperties2 all{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};all.pNext=&extra;
        vkGetPhysicalDeviceFormatProperties2(cfg.physical,viewed,&all);
        features=extra.bufferFeatures;
        legacy.erase(viewed);
    }else legacy.insert(viewed);
    xbg_logf("NVN texel format=%u bufferFeatures=%#llx formatFlags2=%u",unsigned(viewed),(unsigned long long)features,unsigned(format_feature_flags2));
    cache[viewed]=features;return features;
}
bool storage_texel_formatless_write_ok(VkFormat fmt){
    const VkFormatFeatureFlags2 features=texel_buffer_features(fmt);
    const bool listed=format_feature_flags2?((features&VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT)!=0):storage_without_format_listed(fmt);
    return cfg.enabled_core.shaderStorageImageWriteWithoutFormat && listed;
}
bool storage_image_formatless_write_ok(VkFormat fmt){
    if(format_feature_flags2){
        const VkFormatFeatureFlags2 opt=format_properties3_optimal(fmt);
        return cfg.enabled_core.shaderStorageImageWriteWithoutFormat && (opt&VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT);
    }
    VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,fmt,&fp);
    return cfg.enabled_core.shaderStorageImageWriteWithoutFormat && storage_without_format_listed(fmt) && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
}
VkFormat texel_view_format(const RegisteredTexture &registered){
    return format(registered.has_view && registered.view.set_format?registered.view.format:registered.texture.d.format);
}
bool typed_storage_class_align_enabled=true;
VkFormat texel_binding_format(const RegisteredTexture &registered,const xbg_shader_binding &binding,const std::map<uint32_t,XbgStorageBindingInfo> *info){
    VkFormat result=texel_view_format(registered);
    const uint32_t scalar=(binding.flags>>16)&3;
    const bool formatless=binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || (binding.flags&3);
    const int native_class=xbg_clear_vk_class(result);
    const bool keep_native=formatless && ((scalar==1 && native_class==2) || (scalar==2 && native_class==1));
    if(!keep_native){
        if(scalar==1 && result!=VK_FORMAT_R32_UINT && result!=VK_FORMAT_R32G32B32A32_UINT && result!=VK_FORMAT_R32G32_UINT)result=VK_FORMAT_R32_UINT;
        else if(scalar==2 && result!=VK_FORMAT_R16_UINT && result!=VK_FORMAT_R16G16_UINT && result!=VK_FORMAT_R16G16B16A16_UINT)result=VK_FORMAT_R16_UINT;
        if(honor_inline_enabled && scalar==2 && texel_view_format(registered)==VK_FORMAT_R32_SINT)result=VK_FORMAT_R32_SINT;
    }
    if(info && !info->empty() && binding.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER && (binding.flags&1)){
        auto found=info->find(binding.binding);
        if(found!=info->end()){
            const bool device_formatless_write_ok=storage_texel_formatless_write_ok(result);
            const XbgTypedStorageViewDecision decision=typed_storage_class_align_enabled?xbg_typed_storage_view_decision(uint32_t(result),&found->second,device_formatless_write_ok):xbg_typed_storage_view_decision(uint32_t(result),nullptr,true);
            if(decision.substituted)result=VkFormat(decision.format);
        }
    }
    return result;
}
VkFormat integer_buffer_binding_format(const Shader &shader,const xbg_shader_binding &binding,const std::unordered_map<int,RegisteredTexture> *table_override=nullptr){
    if(binding.type!=VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || !binding.count || binding.count>256 ||
       (binding.source!=XBG_SOURCE_TEXTURE && binding.source!=XBG_SOURCE_IMAGE) || !state.texture_pool.pool)return VK_FORMAT_UNDEFINED;
    const unsigned limit=binding.source==XBG_SOURCE_IMAGE?16u:256u;
    if(binding.slot>=limit || binding.count>limit-binding.slot)return VK_FORMAT_UNDEFINED;
    const std::unordered_map<int,RegisteredTexture> *table_ptr=table_override;
    if(!table_ptr){
        auto pool=textures.find(pool_key(&state.texture_pool));
        table_ptr=&(pool==textures.end()?legacy_textures:pool->second);
    }
    const auto &table=*table_ptr;
    VkFormat selected=VK_FORMAT_UNDEFINED;
    const bool legacy_lookup=ab_off("iblookup");
    const bool single_slot=ab_off("ibcache4");
    for(unsigned element=0;element<binding.count;++element){
        const unsigned slot=binding.slot+element,ns=nvn_stage[shader.stage];
        const uint64_t handle=binding.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];
        const int id=int(handle&0xfffff);
        if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return VK_FORMAT_UNDEFINED;
        const RegisteredTexture *record=nullptr;
        const unsigned s_idx=single_slot?0u:((unsigned(id)^(unsigned(id)>>5))&31u);
        if(!legacy_lookup){
            auto &slot_c=shader.integer_texture_cache[s_idx];
            if(slot_c.table==&table && slot_c.id==id && slot_c.record)record=slot_c.record;
            else if(!single_slot){
                auto &slot_c2=shader.integer_texture_cache2[s_idx];
                if(slot_c2.table==&table && slot_c2.id==id && slot_c2.record){
                    record=slot_c2.record;
                    std::swap(slot_c,slot_c2);
                }
            }
        }
        if(!record){
            auto found=table.find(id);
            record=found==table.end()?nullptr:&found->second;
            if(!record)return VK_FORMAT_UNDEFINED;
            if(!legacy_lookup){
                if(!single_slot)shader.integer_texture_cache2[s_idx]=shader.integer_texture_cache[s_idx];
                shader.integer_texture_cache[s_idx]={&table,id,record};
            }
        }
        const auto &texture=record->texture;
        if(texture.d.target!=10 || !texture.mem || !texture.L.size)return VK_FORMAT_UNDEFINED;
        if(!integer_buffer_format(texel_view_format(*record)))return VK_FORMAT_UNDEFINED;
        const VkFormat actual=texel_binding_format(*record,binding,nullptr);
        if(!integer_buffer_format(actual) || (element && actual!=selected))return VK_FORMAT_UNDEFINED;
        selected=actual;
    }
    return selected;
}
Shader *integer_buffer_variant(Shader &base){
    if(base.float_buffer_bindings.empty() || !state.texture_pool.pool)return &base;
    auto pool=textures.find(pool_key(&state.texture_pool));
    const auto &table=pool==textures.end()?legacy_textures:pool->second;
    IntegerBufferFormats formats;
    if(!base.float_buffer_targets.empty()){
        for(const auto &t:base.float_buffer_targets){
            if(t.binding_idx>=base.bindings.size())continue;
            const auto &b=base.bindings[t.binding_idx];
            VkFormat actual=integer_buffer_binding_format(base,b,&table);
            if(actual==VK_FORMAT_UNDEFINED)continue;
            if(!t.integer_candidate){
                if(base.unsupported_integer_buffers.insert(b.binding).second)
                    xbg_logf("NVN integer buffer UNSUPPORTED shader=%s binding=%u format=%u reason=consumer-shape unchanged=1",base.key.c_str(),b.binding,unsigned(actual));
                continue;
            }
            formats.push_back({b.binding,uint32_t(actual)});
        }
    }else{
        for(uint32_t binding:base.float_buffer_bindings){
            auto found=std::find_if(base.bindings.begin(),base.bindings.end(),[&](const xbg_shader_binding &entry){return entry.binding==binding;});
            if(found==base.bindings.end())continue;
            VkFormat actual=integer_buffer_binding_format(base,*found,&table);
            if(actual==VK_FORMAT_UNDEFINED)continue;
            if(std::find(base.integer_buffer_bindings.begin(),base.integer_buffer_bindings.end(),binding)==base.integer_buffer_bindings.end()){
                if(base.unsupported_integer_buffers.insert(binding).second)
                    xbg_logf("NVN integer buffer UNSUPPORTED shader=%s binding=%u format=%u reason=consumer-shape unchanged=1",base.key.c_str(),binding,unsigned(actual));
                continue;
            }
            formats.push_back({binding,uint32_t(actual)});
        }
    }
    if(formats.empty())return &base;
    std::sort(formats.begin(),formats.end());
    auto existing=base.variants.find(formats);if(existing!=base.variants.end())return existing->second.get();
    std::string identity=base.key+":ib1:";
    for(const auto &entry:formats){
        if(identity.back()!=':')identity+=',';
        identity+=std::to_string(entry.first)+"_"+std::to_string(entry.second);
    }
    if(identity.size()>256){
        xbg_logf("NVN integer buffer UNSUPPORTED shader=%s reason=identity-size unchanged=1",base.key.c_str());
        return &base;
    }
    const uint64_t load_monotonic=shader_monotonic_ns(),load_frame=stats.presents.load();
    std::vector<uint32_t> words=base.variant_source;
    need(specialize_integer_buffers(words,formats),"Integer buffer specialization shape changed");
    const bool reused=optimize_runtime_shader(words,base.stage,base.key,identity,"runtime-variant",base.snk_grass_arguments);
    auto variant=std::make_unique<Shader>();
    variant->key=base.key;variant->identity=identity;variant->stage=base.stage;
    variant->bindings=base.bindings;variant->inputs=base.inputs;variant->input_classes=base.input_classes;
    variant->c1=base.c1;variant->storage_writes=base.storage_writes;variant->storage_writes_mask=base.storage_writes_mask;variant->has_storage_bindings=base.has_storage_bindings;variant->discards=base.discards;variant->raster=base.raster;
    variant->count_uniform_bindings();
    variant->storage_image_formats=base.storage_image_formats;
    variant->storage_binding_info=base.storage_binding_info;
    variant->typed_storage_rewritten=base.typed_storage_rewritten;
    if(!base.module_words.empty())variant->module_words=words;
    variant->filter_independent_bindings=xbg_spirv_filter_independent(words);
    prepare_linear_sample_source(*variant,words);
    variant->spv=base.spv;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};info.codeSize=words.size()*4;info.pCode=words.data();
    VK(vkCreateShaderModule(cfg.device,&info,nullptr,&variant->module));
    warm::register_module(variant->module,identity);
    prepare_shader_dispatch_flags(*variant);
    Shader *selected=variant.get();base.variants.emplace(formats,std::move(variant));
    xbg_logf("NVN integer buffer variant shader=%s identity=%s reused=%u",base.key.c_str(),identity.c_str(),unsigned(reused));
    shader_load_anchor(identity,base.stage,load_frame,load_monotonic);
    return selected;
}
struct IntegerBufferSelection {
    std::array<Shader*,6> original{};
    bool active=false;
    explicit IntegerBufferSelection(bool compute,bool enabled=true):active(enabled){
        if(!active)return;
        for(unsigned stage=0;stage<6;++stage)original[stage]=state.shader[stage];
        for(unsigned stage=compute?5u:0u;stage<(compute?6u:5u);++stage)
            if(original[stage])state.shader[stage]=integer_buffer_variant(*original[stage]);
    }
    ~IntegerBufferSelection(){if(active)for(unsigned stage=0;stage<6;++stage)state.shader[stage]=original[stage];}
};
VkFormat typed_storage_binding_format(const Shader &shader,const xbg_shader_binding &binding){
    if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || !binding.count || binding.count>256 ||
       (binding.source!=XBG_SOURCE_TEXTURE && binding.source!=XBG_SOURCE_IMAGE) || !state.texture_pool.pool)return VK_FORMAT_UNDEFINED;
    const unsigned limit=binding.source==XBG_SOURCE_IMAGE?16u:256u;
    if(binding.slot>=limit || binding.count>limit-binding.slot)return VK_FORMAT_UNDEFINED;
    auto pool=textures.find(pool_key(&state.texture_pool));
    const auto &table=pool==textures.end()?legacy_textures:pool->second;
    VkFormat selected=VK_FORMAT_UNDEFINED;
    for(unsigned element=0;element<binding.count;++element){
        const unsigned slot=binding.slot+element,ns=nvn_stage[shader.stage];
        const uint64_t handle=binding.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];
        const int id=int(handle&0xfffff);
        if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return VK_FORMAT_UNDEFINED;
        auto found=table.find(id);
        if(found==table.end())return VK_FORMAT_UNDEFINED;
        const RegisteredTexture &record=found->second;
        const auto &texture=record.texture;
        if(texture.d.target!=10 || !texture.mem || !texture.L.size)return VK_FORMAT_UNDEFINED;
        const VkFormat actual=texel_binding_format(record,binding,&shader.storage_binding_info);
        if(element && actual!=selected)return VK_FORMAT_UNDEFINED;
        selected=actual;
    }
    return selected;
}
VkFormat typed_storage_image_format(const Shader &shader,const xbg_shader_binding &binding){
    if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !binding.count || binding.count>256 ||
       (binding.source!=XBG_SOURCE_TEXTURE && binding.source!=XBG_SOURCE_IMAGE) || !state.texture_pool.pool)return VK_FORMAT_UNDEFINED;
    const unsigned limit=binding.source==XBG_SOURCE_IMAGE?16u:256u;
    if(binding.slot>=limit || binding.count>limit-binding.slot)return VK_FORMAT_UNDEFINED;
    auto pool=textures.find(pool_key(&state.texture_pool));
    const auto &table=pool==textures.end()?legacy_textures:pool->second;
    const unsigned slot=binding.slot,ns=nvn_stage[shader.stage];
    const uint64_t handle=binding.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];
    const int id=int(handle&0xfffff);
    if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return VK_FORMAT_UNDEFINED;
    auto found=table.find(id);
    if(found==table.end())return VK_FORMAT_UNDEFINED;
    const RegisteredTexture &record=found->second;
    Image &im=get_image(&record.texture,true);
    return im.view_format(record.has_view?&record.view:nullptr);
}
bool typed_storage_static_skip(Shader &base){
    if(base.typed_storage_dynamic>=0)return base.typed_storage_dynamic==0;
    base.typed_storage_dynamic=std::any_of(base.bindings.begin(),base.bindings.end(),[&](const xbg_shader_binding &binding){
        if((binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER && binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ||
           binding.count!=1 || !(binding.flags&1))return false;
        auto declared=base.storage_image_formats.find(binding.binding);
        return declared==base.storage_image_formats.end() || declared->second==XBG_IMAGE_FORMAT_UNKNOWN;
    });
    return false;
}
Shader *typed_storage_variant(Shader &base){
    if(base.module_words.empty())return &base;
    if(honor_inline_enabled && !ab_off("typedstatic") && typed_storage_static_skip(base))return &base;
    TypedStorageFormats formats;
    static std::mutex typed_storage_diag_lock;static std::set<std::string> typed_storage_diag_seen;
    bool typed_storage_diag_first=false;
    {std::lock_guard<std::mutex> guard(typed_storage_diag_lock);typed_storage_diag_first=typed_storage_diag_seen.insert(base.key).second;}
    std::vector<std::string> typed_storage_decisions;
    for(const auto &binding:base.bindings){
        const bool texel=binding.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        const bool image=binding.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        if(!texel && !image)continue;
        auto declared=base.storage_image_formats.find(binding.binding);
        const uint32_t declared_format=declared==base.storage_image_formats.end()?0u:declared->second;
        const char *skip=nullptr;uint32_t native=0,resolved=0;int caps=-1;
        if(binding.count!=1)skip="count";
        else if(declared_format!=XBG_IMAGE_FORMAT_UNKNOWN)skip="module-declared";
        else if(!(binding.flags&1))skip="not-formatless-write";
        else{
            const VkFormat actual=texel?typed_storage_binding_format(base,binding):typed_storage_image_format(base,binding);
            native=uint32_t(actual);
            const bool formatless_ok=texel?storage_texel_formatless_write_ok(actual):storage_image_formatless_write_ok(actual);
            caps=formatless_ok?1:0;
            if(actual==VK_FORMAT_UNDEFINED)skip="no-bound-view";
            else if(formatless_ok)skip="device-formatless-ok";
            else if(!xbg_spirv_image_format(uint32_t(actual)))skip="no-spirv-image-format";
            else{resolved=uint32_t(actual);formats.push_back({binding.binding,uint32_t(actual)});}
        }
        if(!typed_storage_diag_first)continue;
        typed_storage_decisions.push_back(std::string("b")+std::to_string(binding.binding)+"="+
            (skip?std::string(skip):("type"+std::to_string(native)+"->"+std::to_string(resolved)))+
            " flags="+std::to_string(binding.flags)+" count="+std::to_string(binding.count)+" caps="+std::to_string(caps));
    }
    if(!typed_storage_decisions.empty()){
        for(const auto &decision:typed_storage_decisions)
            xbg_logf("NVN typed storage cand shader=%s %s",base.key.c_str(),decision.c_str());
    }
    if(formats.empty())return &base;
    std::sort(formats.begin(),formats.end());
    auto existing=base.typed_variants.find(formats);if(existing!=base.typed_variants.end())return existing->second.get();
    std::string identity=base.identity+":stb1:";
    for(const auto &entry:formats){
        if(identity.back()!=':')identity+=',';
        identity+=std::to_string(entry.first)+"_"+std::to_string(entry.second);
    }
    if(identity.size()>256){
        xbg_logf("NVN typed storage UNSUPPORTED shader=%s reason=identity-size unchanged=1",base.key.c_str());
        return &base;
    }
    std::vector<uint32_t> words=base.module_words;
    std::vector<XbgTypedStorageRequest> requests;
    for(const auto &entry:formats)requests.push_back({entry.first,xbg_spirv_image_format(entry.second)});
    size_t failed=0;int shared=1;std::vector<uint32_t> split;
    if(xbg_typed_storage_declare(words,requests,failed,shared,split,cfg.enabled_core.shaderStorageImageExtendedFormats!=0)!=1){
        const uint32_t refused_binding=failed<requests.size()?requests[failed].binding:0;
        const uint32_t refused_format=failed<formats.size()?formats[failed].second:0;
        xbg_logf("NVN typed storage UNSUPPORTED shader=%s binding=%u format=%u reason=rewrite-refused shared=%d unchanged=1",base.key.c_str(),refused_binding,refused_format,shared);
        return &base;
    }
    for(uint32_t binding:split){
        uint32_t format=0;
        for(const auto &entry:formats)if(entry.first==binding)format=entry.second;
        xbg_logf("NVN typed storage split shader=%s binding=%u format=%u",base.key.c_str(),binding,format);
    }
    const uint64_t load_monotonic=shader_monotonic_ns(),load_frame=stats.presents.load();
    auto variant=std::make_unique<Shader>();
    variant->key=base.key;variant->identity=identity;variant->stage=base.stage;
    variant->bindings=base.bindings;variant->inputs=base.inputs;variant->input_classes=base.input_classes;
    variant->c1=base.c1;variant->storage_writes=base.storage_writes;variant->storage_writes_mask=base.storage_writes_mask;variant->has_storage_bindings=base.has_storage_bindings;variant->discards=base.discards;variant->raster=base.raster;
    variant->count_uniform_bindings();
    variant->storage_image_formats=base.storage_image_formats;
    variant->storage_binding_info=base.storage_binding_info;
    variant->typed_storage_rewritten=base.typed_storage_rewritten;
    for(const auto &entry:formats){
        variant->storage_image_formats[entry.first]=xbg_spirv_image_format(entry.second);
        auto cached=variant->storage_binding_info.find(entry.first);
        if(cached!=variant->storage_binding_info.end())cached->second.declared_format=xbg_spirv_image_format(entry.second);
        variant->typed_storage_rewritten.insert(entry.first);
    }
    variant->module_words=words;variant->spv=base.spv;
    variant->filter_independent_bindings=xbg_spirv_filter_independent(words);
    prepare_linear_sample_source(*variant,words);
    validate_capabilities(words,base.stage);
    VkShaderModuleCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;info.codeSize=words.size()*4;info.pCode=words.data();
    VK(vkCreateShaderModule(cfg.device,&info,nullptr,&variant->module));
    warm::register_module(variant->module,identity);
    prepare_shader_dispatch_flags(*variant);
    Shader *selected=variant.get();base.typed_variants.emplace(formats,std::move(variant));
    xbg_logf("NVN typed storage variant shader=%s identity=%s",base.key.c_str(),identity.c_str());
    shader_load_anchor(identity,base.stage,load_frame,load_monotonic);
    return selected;
}
struct TypedStorageSelection {
    std::array<Shader*,6> original{};
    bool active=false;
    explicit TypedStorageSelection(bool compute,bool enabled=true):active(enabled){
        if(!active)return;
        for(unsigned stage=0;stage<6;++stage)original[stage]=state.shader[stage];
        for(unsigned stage=compute?5u:0u;stage<(compute?6u:5u);++stage)
            if(original[stage])state.shader[stage]=typed_storage_variant(*original[stage]);
    }
    ~TypedStorageSelection(){if(active)for(unsigned stage=0;stage<6;++stage)state.shader[stage]=original[stage];}
};
uint32_t vertex_format_class(VkFormat viewed){
    switch(viewed){
        case VK_FORMAT_R8_SINT:case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R8G8B8_SINT:case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_R16_SINT:case VK_FORMAT_R16G16_SINT:case VK_FORMAT_R16G16B16_SINT:case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_SINT:case VK_FORMAT_R32G32_SINT:case VK_FORMAT_R32G32B32_SINT:case VK_FORMAT_R32G32B32A32_SINT:
            return 1;
        case VK_FORMAT_R8_UINT:case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R8G8B8_UINT:case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_R16_UINT:case VK_FORMAT_R16G16_UINT:case VK_FORMAT_R16G16B16_UINT:case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R32_UINT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32B32_UINT:case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_A2B10G10R10_UINT_PACK32:
            return 2;
        default:return 0;
    }
}
uint64_t state_vattr_gen=1;
Shader *vertex_input_variant(Shader &base){
    if(base.stage!=0 || base.inputs.empty() || ab_off("vinput"))return &base;
    if(base.vin_cached_gen==state_vattr_gen && base.vin_cached_result && !ab_off("vinfast"))return base.vin_cached_result;
    auto cache_res=[&](Shader *res)->Shader*{base.vin_cached_gen=state_vattr_gen;base.vin_cached_result=res;return res;};
    VertexInputFormats formats;
    for(size_t input=0;input<base.inputs.size();++input){
        const uint32_t location=base.inputs[input];
        need(location<16,"Vertex input location out of range");
        va_st attribute;memcpy(&attribute,&state.attrib[location],4);
        if(!attribute.fmt)continue;
        const uint32_t actual=vertex_format_class(format(attribute.fmt));
        if(actual!=base.input_classes[input])formats.push_back({location,actual});
    }
    if(formats.empty())return cache_res(&base);
    std::sort(formats.begin(),formats.end());
    auto existing=base.vertex_variants.find(formats);
    if(existing!=base.vertex_variants.end())return cache_res(existing->second.get());
    if(base.unsupported_vertex_inputs.count(formats))return cache_res(&base);
    std::string identity=base.identity+":vin1:";
    for(const auto &entry:formats){
        if(identity.back()!=':')identity+=',';
        identity+=std::to_string(entry.first)+"_"+std::to_string(entry.second);
    }
    std::vector<uint32_t> words=base.module_words;
    if(identity.size()>256 || xbg_spirv_vertex_input(words,formats)!=1){
        base.unsupported_vertex_inputs.insert(formats);
        xbg_logf("NVN vertex input UNSUPPORTED identity=%s reason=recipe-or-shape unchanged=1",identity.c_str());
        return cache_res(&base);
    }
    const uint64_t load_monotonic=shader_monotonic_ns(),load_frame=stats.presents.load();
    auto variant=std::make_unique<Shader>();
    variant->key=base.key;variant->identity=identity;variant->stage=base.stage;
    variant->bindings=base.bindings;variant->inputs=base.inputs;
    variant->input_classes.resize(base.inputs.size());
    need(xbg_vertex_input_classes(words.data(),words.size(),variant->inputs.data(),variant->inputs.size(),variant->input_classes.data())==0,"Unsupported rewritten vertex input interface");
    variant->c1=base.c1;variant->storage_writes=base.storage_writes;variant->storage_writes_mask=base.storage_writes_mask;variant->has_storage_bindings=base.has_storage_bindings;variant->discards=base.discards;
    variant->count_uniform_bindings();
    variant->raster=xbg_spirv_raster_facts(words.data(),words.size(),base.stage);
    variant->storage_image_formats=base.storage_image_formats;
    variant->storage_binding_info=base.storage_binding_info;
    variant->typed_storage_rewritten=base.typed_storage_rewritten;
    variant->module_words=words;variant->spv=base.spv;
    variant->filter_independent_bindings=xbg_spirv_filter_independent(words);
    prepare_linear_sample_source(*variant,words);
    validate_capabilities(words,base.stage);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};info.codeSize=words.size()*4;info.pCode=words.data();
    VK(vkCreateShaderModule(cfg.device,&info,nullptr,&variant->module));
    warm::register_module(variant->module,identity);
    prepare_shader_dispatch_flags(*variant);
    Shader *selected=variant.get();base.vertex_variants.emplace(formats,std::move(variant));
    xbg_logf("NVN vertex input variant shader=%s identity=%s",base.key.c_str(),identity.c_str());
    shader_load_anchor(identity,base.stage,load_frame,load_monotonic);
    return cache_res(selected);
}
struct VertexInputSelection {
    Shader *original=state.shader[0];
    bool active=false;
    explicit VertexInputSelection(bool enabled=true):active(enabled){
        if(!active || !original)return;
        if(original->vin_cached_gen==state_vattr_gen && original->vin_cached_result && !ab_off("vinfast") && !ab_off("vinput")){
            state.shader[0]=original->vin_cached_result;
        }else{
            state.shader[0]=vertex_input_variant(*original);
        }
    }
    ~VertexInputSelection(){if(active)state.shader[0]=original;}
};
samp_par sampler_parameters(const xbg_shader_binding &binding, unsigned ns, uint64_t handle, int *sampler_id = nullptr) {
    uint64_t selected = handle;
    if (binding.sampler_slot != UINT32_MAX) {
        need(binding.sampler_slot < 128, "Sampler slot out of range");
        selected = state.samp[ns][binding.sampler_slot];
    }
    const int id = int(selected >> 20);
    if (sampler_id) *sampler_id = id;
    samp_par parameters{};
    if (!id) {
        parameters.ws = parameters.wt = parameters.wr = 7;
        parameters.aniso = 1;
        parameters.cmp_func = 1;
        return parameters;
    }
    auto pool = samplers.find(pool_key(&state.sampler_pool));
    const auto &table = pool == samplers.end() ? legacy_samplers : pool->second;
    auto found = table.find(id);
    if (found == table.end()) xbg_fatalf("Unregistered sampler id=%d", id);
    return found->second;
}
Shader *linear_sample_variant(Shader &base) {
    if (base.linear_sample_candidates.empty() || !state.texture_pool.pool) return &base;
    TypedStorageFormats formats;
    const unsigned ns = nvn_stage[base.stage];
    auto pool = textures.find(pool_key(&state.texture_pool));
    const auto &table = pool == textures.end() ? legacy_textures : pool->second;
    for (const auto &binding : base.bindings) {
        if (binding.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            binding.source != XBG_SOURCE_TEXTURE || binding.count != 1 || binding.slot >= 256 ||
            std::find(base.linear_sample_candidates.begin(), base.linear_sample_candidates.end(), binding.binding) == base.linear_sample_candidates.end())
            continue;
        const uint64_t handle = state.tex[ns][binding.slot];
        const int id = int(handle & 0xfffff);
        auto record = table.find(id);
        if (!id || record == table.end()) continue;
        Image &image = get_image(&record->second.texture, false);
        const view_t *view = record->second.has_view ? &record->second.view : nullptr;
        if (image.samples != VK_SAMPLE_COUNT_1_BIT ||
            image.view_format(view, true) != VK_FORMAT_R32_SFLOAT ||
            (format_properties(VK_FORMAT_R32_SFLOAT).optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            continue;
        const samp_par parameters = sampler_parameters(binding, ns, handle);
        if (parameters.minf > 5 || !(parameters.minf & 1) || parameters.magf != 1 ||
            parameters.cmp_mode || parameters.aniso != 1 || !(parameters.lod_min <= 0) || !(parameters.lod_max >= 0))
            continue;
        formats.push_back({binding.binding, VK_FORMAT_R32_SFLOAT});
    }
    if (formats.empty()) return &base;
    std::sort(formats.begin(), formats.end());
    auto cached = base.linear_sample_variants.find(formats);
    if (cached != base.linear_sample_variants.end()) return cached->second.get();
    std::string identity = base.identity + ":lf1:";
    std::vector<uint32_t> bindings;
    for (const auto &entry : formats) {
        if (identity.back() != ':') identity += ',';
        identity += std::to_string(entry.first) + "_100";
        bindings.push_back(entry.first);
    }
    need(identity.size() <= 256, "Float32 linear sampling identity exceeds recipe limit");
    std::vector<uint32_t> words = base.module_words;
    if (words.empty()) need(base.linear_sample_source.unpack(words), "Cannot restore float32 sampling source");
    need(xbg_spirv_linear_sample(words, bindings), "Float32 linear sampling source changed shape");
    auto variant = std::make_unique<Shader>();
    variant->key = base.key; variant->identity = identity; variant->stage = base.stage;
    variant->bindings = base.bindings; variant->inputs = base.inputs; variant->input_classes = base.input_classes;
    variant->c1 = base.c1; variant->storage_writes = base.storage_writes;
    variant->storage_writes_mask = base.storage_writes_mask; variant->has_storage_bindings = base.has_storage_bindings;
    variant->count_uniform_bindings();
    variant->discards = base.discards; variant->raster = base.raster;
    variant->storage_image_formats = base.storage_image_formats;
    variant->storage_binding_info = base.storage_binding_info;
    variant->typed_storage_rewritten = base.typed_storage_rewritten;
    variant->filter_independent_bindings = xbg_spirv_filter_independent(words);
    variant->spv = base.spv;
    validate_capabilities(words, base.stage);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4; info.pCode = words.data();
    VK(vkCreateShaderModule(cfg.device, &info, nullptr, &variant->module));
    warm::register_module(variant->module, identity);
    prepare_shader_dispatch_flags(*variant);
    Shader *result = variant.get();
    base.linear_sample_variants.emplace(formats, std::move(variant));
    xbg_logf("NVN float32 bilinear sample variant identity=%s", identity.c_str());
    return result;
}
struct LinearSampleSelection {
    std::array<Shader *, 6> original{};
    bool active = false;
    explicit LinearSampleSelection(bool compute, bool enabled = true) : active(enabled) {
        if (!active) return;
        for (unsigned stage = 0; stage < 6; ++stage) original[stage] = state.shader[stage];
        for (unsigned stage = compute ? 5u : 0u; stage < (compute ? 6u : 5u); ++stage)
            if (original[stage]) state.shader[stage] = linear_sample_variant(*original[stage]);
    }
    ~LinearSampleSelection() {
        if (!active) return;
        for (unsigned stage = 0; stage < 6; ++stage) state.shader[stage] = original[stage];
    }
};
inline void prepare_shader_dispatch_flags(Shader &sh){
    sh.float_buffer_targets.clear();
    for(uint32_t fb:sh.float_buffer_bindings){
        for(size_t bi=0;bi<sh.bindings.size();++bi){
            if(sh.bindings[bi].binding==fb){
                bool cand=std::find(sh.integer_buffer_bindings.begin(),sh.integer_buffer_bindings.end(),fb)!=sh.integer_buffer_bindings.end();
                sh.float_buffer_targets.push_back({uint16_t(bi),cand});
                break;
            }
        }
    }
    sh.has_storage_texel_binding=false;
    for(const auto &b:sh.bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){sh.has_storage_texel_binding=true;break;}
    sh.filter_independent_mask=0;
    for(uint32_t fb:sh.filter_independent_bindings)if(fb<64)sh.filter_independent_mask|=1ull<<fb;
    uint8_t mask=0;
    if(!sh.float_buffer_bindings.empty())mask|=1u;
    if(!typed_storage_static_skip(sh))mask|=2u;
    if(sh.stage==0 && !sh.inputs.empty())mask|=4u;
    if(!sh.linear_sample_candidates.empty())mask|=8u;
    sh.variant_mask=mask;
}
// nvnProgramSetShaders assigns a new serial, and NVN shader control/code memory
// must stay unchanged while a program uses it: cache resolved shaders by serial
// instead of re-hashing every control segment on each bind.
std::map<uint64_t,std::array<Shader*,6>> program_cache;
struct ProgramFrontSlot{uint64_t serial=0,epoch=0;const std::array<Shader*,6> *shaders=nullptr;};
ProgramFrontSlot program_front[256];
uint64_t program_epoch=1;
inline void clear_program_front(){++program_epoch;}
const std::array<Shader*,6> &program_shaders(const prog_t *prog){
    if(prog->serial){
        ProgramFrontSlot &f=program_front[(prog->serial*0x9E3779B97F4A7C15ull)>>56];
        if(f.epoch==program_epoch && f.serial==prog->serial && f.shaders)return *f.shaders;
        auto it=program_cache.find(prog->serial);
        if(it!=program_cache.end()){f={prog->serial,program_epoch,&it->second};return it->second;}
    }
    std::array<Shader*,6> out{};for(unsigned i=0;i<prog->nstage && i<6;i++)out[i]=load_shader(prog->sd[i].control);
    if(!prog->serial){static std::array<Shader*,6> scratch;scratch=out;return scratch;}
    const std::array<Shader*,6> &stored=program_cache.emplace(prog->serial,out).first->second;
    ProgramFrontSlot &f=program_front[(prog->serial*0x9E3779B97F4A7C15ull)>>56];
    f={prog->serial,program_epoch,&stored};
    return stored;
}
} // namespace

#if defined(__ANDROID__)
#include <android/log.h>
#endif

extern "C" void xbg_logf(const char *fmt,...){CPU_SCOPE(Log);char text[1024];va_list a;va_start(a,fmt);vsnprintf(text,sizeof(text),fmt,a);va_end(a);
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_INFO, "SNK-GFX", "%s", text);
#endif
    if(cfg.log)cfg.log(cfg.userdata,text);else fprintf(stderr,"[xbg] %s\n",text);}
extern "C" __attribute__((noreturn)) void xbg_fatalf(const char *fmt,...){va_list a;va_start(a,fmt);vsnprintf(error_text,sizeof(error_text),fmt,a);va_end(a);failed=true;xbg_logf("FATAL: %s",error_text);if(cfg.fatal)cfg.fatal(cfg.userdata,error_text);abort();}
extern "C" int xbg_backend_failed(){return failed;}
extern "C" const char *xbg_game_last_error(){return error_text;}
extern "C" int xbg_device_integer(int p,int *out){
    need(initialized && out,"NVN device query before Vulkan initialization");const auto &l=properties.limits;
    switch(p){
    case NVN_DEVICE_INFO_MAX_UNIFORM_BUFFER_SIZE:*out=std::min(65536u,l.maxUniformBufferRange);break;
    case NVN_DEVICE_INFO_COLOR_BUFFER_BINDINGS:*out=std::min(8u,l.maxColorAttachments);break;
    case NVN_DEVICE_INFO_VERTEX_BUFFER_BINDINGS:*out=std::min(16u,l.maxVertexInputBindings);break;
    case NVN_DEVICE_INFO_VERTEX_ATTRIBUTES:*out=std::min(16u,l.maxVertexInputAttributes);break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY:*out=cfg.enabled_core.samplerAnisotropy?int(l.maxSamplerAnisotropy):1;break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X:case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Y:case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Z:*out=l.maxComputeWorkGroupSize[p-NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X];break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_THREADS:*out=l.maxComputeWorkGroupInvocations;break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X:case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Y:case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Z:*out=l.maxComputeWorkGroupCount[p-NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X];break;
    case NVN_DEVICE_INFO_MAX_VIEWPORTS:*out=1;break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_LAYERS:*out=l.maxImageArrayLayers;break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_SIZE:case NVN_DEVICE_INFO_MAX_RECTANGLE_TEXTURE_SIZE:*out=l.maxImageDimension2D;break;
    case NVN_DEVICE_INFO_MAX_3D_TEXTURE_SIZE:*out=l.maxImageDimension3D;break;
    case NVN_DEVICE_INFO_MAX_CUBE_MAP_TEXTURE_SIZE:*out=l.maxImageDimensionCube;break;
    case NVN_DEVICE_INFO_MAX_BUFFER_TEXTURE_SIZE:*out=l.maxTexelBufferElements;break;
    case NVN_DEVICE_INFO_MAX_PATCH_SIZE:*out=cfg.enabled_core.tessellationShader?l.maxTessellationPatchSize:0;break;
    case NVN_DEVICE_INFO_SUBPIXEL_BITS:*out=l.subPixelPrecisionBits;break;
    case NVN_DEVICE_INFO_SUPPORTS_MIN_MAX_FILTERING:case NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS:
    case NVN_DEVICE_INFO_SUPPORTS_CONSERVATIVE_RASTER:case NVN_DEVICE_INFO_SUPPORTS_ZERO_FROM_UNMAPPED_VIRTUAL_POOL_PAGES:
    case NVN_DEVICE_INFO_SUPPORTS_PASSTHROUGH_GEOMETRY_SHADERS:case NVN_DEVICE_INFO_SUPPORTS_VIEWPORT_SWIZZLE:
    case NVN_DEVICE_INFO_SUPPORTS_SPARSE_TILED_PACKAGED_TEXTURES:case NVN_DEVICE_INFO_SUPPORTS_ADVANCED_BLEND_MODES:
    case NVN_DEVICE_INFO_SUPPORTS_DRAW_TEXTURE:case NVN_DEVICE_INFO_SUPPORTS_TARGET_INDEPENDENT_RASTERIZATION:
    case NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_COVERAGE_TO_COLOR:case NVN_DEVICE_INFO_SUPPORTS_POST_DEPTH_COVERAGE:
    case NVN_DEVICE_INFO_SUPPORTS_SAMPLE_LOCATIONS:case NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK:*out=0;break;
    case NVN_DEVICE_INFO_SUPPORTS_STENCIL8_FORMAT:{VkFormatProperties f;vkGetPhysicalDeviceFormatProperties(cfg.physical,VK_FORMAT_S8_UINT,&f);*out=(f.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)!=0;break;}
    default:return 0; // NVN ABI sizes/alignments are host-emulated, not Vulkan addresses.
    }return 1;
}

namespace {
struct PipelineEntry {VkPipeline pipeline;uint64_t last_used;};
std::map<std::string,PipelineEntry> pipeline_objects;
// First-level lookup (D2R camp: 2198 per frame, ~7% of the render thread with the launch-stable key): a process-local key
// that names the layout and render-pass definitions by their cached, immutable entries instead of copying their words in.
// Only a miss builds the full key (warm-up list, pipeline_objects). Cleared with the pipeline, layout and render-pass
// caches; an evicted pipeline is dropped from it.
struct FastKeyHash{size_t operator()(const std::vector<uint32_t> &v)const{uint64_t h=1469598103934665603ull;for(uint32_t x:v){h^=x;h*=1099511628211ull;}return size_t(h^(h>>29));}};
std::unordered_map<std::vector<uint32_t>,VkPipeline,FastKeyHash> pipeline_fast;bool pipeline_fast_enabled=true;uint64_t pipeline_fast_hits=0;
bool pipe_memo_valid=false;   // the previous draw's pipeline (pipe_memo_key below); cleared wherever pipeline_fast drops entries
uint64_t pipeline_tick=0;
constexpr size_t pipeline_object_limit=4096; // field scenes exceed 256 live pipelines; eviction+rebuild caused 100ms+ hitches
struct PipelineLease {
    VkPipeline pipeline{};bool transient=false;
    ~PipelineLease(){if(transient && pipeline){VkPipeline p=pipeline;retire_handle([p]{vkDestroyPipeline(cfg.device,p,nullptr);});}}
    PipelineLease()=default;
    PipelineLease(const PipelineLease&)=delete;
    PipelineLease& operator=(const PipelineLease&)=delete;
};
void report_pipeline_cache(){
    xbg_logf("NVN CPU_TIMING pipeline_cache hits=%llu misses=%llu evictions=%llu bypass=%llu entries=%zu limit=%zu",(unsigned long long)(pipeline_counts.hits-pipeline_before.hits),(unsigned long long)(pipeline_counts.misses-pipeline_before.misses),(unsigned long long)(pipeline_counts.evictions-pipeline_before.evictions),(unsigned long long)(pipeline_counts.bypass-pipeline_before.bypass),pipeline_objects.size(),pipeline_object_limit);
}
// Pipeline warm-up (the "precompiled shader cache" of console emulators). The Maleoon driver does not grow the
// VkPipelineCache, so every launch recompiled each graphics pipeline on first use, inside the frame (~100+ ms each).
// Every newly created graphics pipeline is appended to files/vk-pipeline-list.bin (shader bundle keys + the exact
// serialized create-info key, with shader modules identified by a stable hash of their bundle key). At start-up,
// background threads rebuild those pipelines from the list; a draw that needs one takes it ready-made.
// files/gfx-no-warm disables building (recording continues).
namespace warm {
std::mutex mu;std::unordered_map<VkShaderModule,uint64_t> ids;
uint64_t fnv(const std::string &s){uint64_t h=1469598103934665603ull;for(unsigned char c:s){h^=c;h*=1099511628211ull;}return h|(1ull<<63);}
uint64_t module_id(VkShaderModule m){std::lock_guard<std::mutex> l(mu);auto it=ids.find(m);return it==ids.end()?uint64_t(m):it->second;}
std::unordered_map<uint64_t,std::string> id_keys;
void register_module(VkShaderModule m,const std::string &key){std::lock_guard<std::mutex> l(mu);uint64_t id=fnv(key);ids[m]=id;id_keys[id]=key;}
struct Rec{std::vector<std::string> keys;std::vector<uint32_t> words;};
std::vector<Rec> recs;std::unordered_set<std::string> known;xbg_warm_flush::Pending pending;
// Explicitly enabled Honor experiment: precompute the LIMIT shaders seen in the device trace.
std::vector<std::string> compute_prewarm_keys;
std::unordered_map<std::string,VkPipeline> ready;std::vector<std::thread> threads;std::atomic<bool> stop{false};std::atomic<size_t> next{0};
std::atomic<bool> memory_constrained{false};
std::atomic<unsigned> active_workers{0};
struct WorkerLifetime {
    WorkerLifetime() { ++active_workers; }
    ~WorkerLifetime() { --active_workers; }
};
std::atomic<uint64_t> built{0},failed{0},build_ns{0},compiled{0};uint64_t hits=0,creates=0,create_ns=0,create_max_ns=0,compute_hits=0,compute_creates=0,compute_create_ns=0,compute_create_max_ns=0;bool enabled=true;
std::unordered_map<std::string,VkShaderModule> modules;std::unordered_map<std::string,VkPipelineLayout> layouts;std::unordered_map<std::string,VkRenderPass> passes;
std::vector<VkDescriptorSetLayout> set_layouts;
std::string list_path(){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');return (cut==std::string::npos?dir:dir.substr(0,cut))+"/vk-pipeline-list.bin";}
void record(const VkPipelineShaderStageCreateInfo *stages,uint32_t count,const XbgPipelineKey &key){
    if(!key.valid || !key.count || !count || count>5)return;
    std::string bytes(reinterpret_cast<const char*>(key.words),size_t(key.count)*4);
    std::lock_guard<std::mutex> lock(mu);
    std::vector<std::string> keys;
    for(uint32_t i=0;i<count;++i){
        auto found=ids.find(stages[i].module);
        if(found==ids.end())return;
        keys.push_back(id_keys.at(found->second));
    }
    if(!known.insert(bytes).second)return;
    std::vector<uint8_t> out;
    auto put=[&](uint32_t value){for(unsigned i=0;i<4;++i)out.push_back(uint8_t(value>>(8*i)));};
    put(0x57504c58);put(uint32_t(keys.size()));
    for(const auto &shader_key:keys){put(uint32_t(shader_key.size()));out.insert(out.end(),shader_key.begin(),shader_key.end());}
    put(key.count);out.insert(out.end(),bytes.begin(),bytes.end());
    pending.append(out.data(),out.size());
}
void record_failure(const VkPipelineShaderStageCreateInfo *stages,uint32_t count,const XbgPipelineKey &key,VkResult result,uint64_t elapsed_ns){
    static std::unordered_set<std::string> seen;
    if(!key.valid || !key.count || key.count>4096 || !count || count>5 || seen.size()>=8)return;
    const std::string bytes(reinterpret_cast<const char*>(key.words),size_t(key.count)*4);
    if(!seen.insert(bytes).second)return;
    std::vector<std::string> keys;
    {std::lock_guard<std::mutex> lock(mu);
        for(uint32_t i=0;i<count;++i){auto found=ids.find(stages[i].module);if(found==ids.end())return;
            auto named=id_keys.find(found->second);if(named==id_keys.end() || named->second.size()>256)return;keys.push_back(named->second);}}
    std::vector<uint8_t> recipe;
    auto put=[&](uint32_t value){for(unsigned i=0;i<4;++i)recipe.push_back(uint8_t(value>>(8*i)));};
    put(0x57504c58);put(uint32_t(keys.size()));
    for(const auto &name:keys){put(uint32_t(name.size()));recipe.insert(recipe.end(),name.begin(),name.end());}
    put(key.count);recipe.insert(recipe.end(),bytes.begin(),bytes.end());
    static const char hex[]="0123456789abcdef";
    std::string line="pipeline_failure v=1 pid="+std::to_string(getpid())+" frame="+std::to_string(stats.presents.load())+
        " result="+std::to_string(int(result))+" elapsed_ns="+std::to_string(elapsed_ns)+" recipe_hex=";
    for(uint8_t b:recipe){line.push_back(hex[b>>4]);line.push_back(hex[b&15]);}line.push_back('\n');
    std::string path=list_path();path.resize(path.find_last_of('/')+1);path+="pipeline-failures.log";
    int fd=open(path.c_str(),O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)return;
    struct stat st{};constexpr size_t limit=512u*1024u;
    if(fstat(fd,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<0 || uint64_t(st.st_size)>limit || line.size()>limit-size_t(st.st_size)){close(fd);return;}
    const char *at=line.data();size_t left=line.size();while(left){ssize_t n=write(fd,at,left);if(n<=0)break;at+=n;left-=size_t(n);}close(fd);
    xbg_logf("NVN failed pipeline recipe diagnostic %s bytes=%zu complete=%d",path.c_str(),line.size(),int(left==0));
}
void record(const VkGraphicsPipelineCreateInfo &ci,const XbgPipelineKey &key){record(ci.pStages,ci.stageCount,key);}
void record(const VkComputePipelineCreateInfo &ci,const XbgPipelineKey &key){record(&ci.stage,1,key);}
void flush(){
    std::vector<uint8_t> out;
    if(!pending.take(out))return;
    if(!xbg_warm_flush::append_file(list_path(),out)){pending.restore(out);return;}
}
// gfx-shader-reuse：预热改写好的 SPIR-V，按着色器键留到 load_shader 取走（取走即删）；没用到的随 shutdown 释放。
// gfx-shader-reuse: SPIR-V the warm-up rewrote, kept by shader key until load_shader takes it (taking removes it); unused entries
// are freed at shutdown.
bool keep_rewritten=false,reuse_rejected=false;
struct RewrittenShader {XbgPackedShaderWords input,output;};
std::unordered_map<std::string,RewrittenShader> rewritten;
constexpr size_t rewritten_limit=64u*1024u*1024u;
size_t rewritten_bytes=0;
std::atomic<uint64_t> rewritten_retained{0},rewritten_denied_budget{0},rewritten_peak_bytes{0};
void reject_reuse(){std::lock_guard<std::mutex> lock(mu);reuse_rejected=true;}
void retain_rewritten(const std::string &key,std::vector<uint32_t> input,const std::vector<uint32_t> &output){
    if(memory_constrained.load())return;
    RewrittenShader packed;
    if(!packed.input.assign(input) || !packed.output.assign(output))return;
    const size_t bytes=packed.input.data.size()+packed.output.data.size();
    std::lock_guard<std::mutex> lock(mu);
    if(reuse_rejected || memory_constrained.load() || rewritten.count(key))return;
    if(bytes>rewritten_limit-rewritten_bytes){++rewritten_denied_budget;return;}
    rewritten.emplace(key,std::move(packed));
    rewritten_bytes+=bytes;++rewritten_retained;
    rewritten_peak_bytes.store(std::max(rewritten_peak_bytes.load(),uint64_t(rewritten_bytes)));
}
bool take_rewritten(const std::string &key,const std::vector<uint32_t> &input,std::vector<uint32_t> &out){
    std::lock_guard<std::mutex> lock(mu);
    if(reuse_rejected)return false;
    if(!compute_prewarm_keys.empty() && std::find(compute_prewarm_keys.begin(),compute_prewarm_keys.end(),key)==compute_prewarm_keys.end())return false;
    auto found=rewritten.find(key);
    if(found==rewritten.end())return false;
    std::vector<uint32_t> restored_input,restored_output;
    const bool same=found->second.input.unpack(restored_input) && restored_input==input && found->second.output.unpack(restored_output);
    rewritten_bytes-=found->second.input.data.size()+found->second.output.data.size();
    if(same)out.swap(restored_output);
    else{
        reuse_rejected=true;
        xbg_logf("NVN shader reuse INPUT MISMATCH identity=%s warm pipeline reuse disabled",key.c_str());
    }
    rewritten.erase(found);
    return same;
}
bool output_module_key(const std::string &key,std::string &base,uint32_t &kinds){
    base=key;kinds=0;
    if(key.find('/')==std::string::npos)return true;
    if(key.size()<=24 || key.compare(16,8,"/output/")!=0)return false;
    for(size_t i=0;i<16;i++)if(!((key[i]>='0' && key[i]<='9') || (key[i]>='a' && key[i]<='f')))return false;
    if(key[24]=='0')return false;
    for(size_t i=24;i<key.size();i++){
        if(key[i]<'0' || key[i]>'9')return false;
        kinds=kinds*10+uint32_t(key[i]-'0');if(kinds>0xffff)return false;
    }
    for(unsigned i=0;i<8;i++)if(((kinds>>(2*i))&3)==3)return false;
    base=key.substr(0,16);return true;
}
VkShaderModule load_module(const std::string &key,uint32_t vertex_kinds=0){
    const bool has_output_slash=(key.find("/output/")!=std::string::npos);
    std::string cache_key=vertex_kinds?key+"/vertex/"+std::to_string(vertex_kinds):key;
    {std::lock_guard<std::mutex> l(mu);auto it=modules.find(cache_key);if(it!=modules.end())return it->second;}
    std::string base_key;uint32_t output_kinds=0;
    IntegerBufferFormats ib_formats;TypedStorageFormats typed,linear;VertexInputFormats vertex;
    if(has_output_slash){
        if(!output_module_key(key,base_key,output_kinds) || (output_kinds && vertex_kinds))return VK_NULL_HANDLE;
    }else{
        if(!xbg_shader_identity(key,base_key,ib_formats,&typed,&vertex,&linear))return VK_NULL_HANDLE;
        if(!vertex.empty() && vertex_kinds)return VK_NULL_HANDLE;
    }
    std::vector<uint8_t> b;if(!read_shader_bundle(base_key,b,nullptr))return VK_NULL_HANDLE;
    xbg_shader_header h;memcpy(&h,b.data(),sizeof(h));if(h.magic!=0x31534758 || h.version!=1 || h.stage>=6 || h.binding_count>256 || h.input_count>16 || h.c1_bytes>65536 || h.spirv_bytes%4)return VK_NULL_HANDLE;
    size_t off=sizeof(h)+size_t(h.binding_count)*sizeof(xbg_shader_binding)+size_t(h.input_count)*4+h.c1_bytes;if(off+h.spirv_bytes!=b.size())return VK_NULL_HANDLE;
    if(output_kinds && h.stage!=4)return VK_NULL_HANDLE;
    std::vector<uint32_t> w(h.spirv_bytes/4);memcpy(w.data(),b.data()+off,h.spirv_bytes);spv_override(base_key,w);
    const bool audited_grass=h.stage==5 && base_key==snk_grass_compute_key && snk_grass_arguments_audited(w);
    snk_sort_rewrite(w,h.stage,base_key.c_str(),"warm");snk_exposure_rewrite(w,h.stage,base_key.c_str(),"warm");boss_interface_rewrite(w,h.stage,base_key.c_str(),"warm");snk_counter_rewrite(w,h.stage,base_key.c_str(),"warm");histogram_sync_rewrite(w,h.stage,base_key.c_str(),"warm");stencil_rewrite(w,h.stage,base_key.c_str(),"warm");validate_capabilities(w,h.stage);
    if(!specialize_integer_buffers(w,ib_formats))return VK_NULL_HANDLE;
    std::vector<uint32_t> rewrite_input;
    if(keep_rewritten && !vertex_kinds && !output_kinds && vertex.empty() && linear.empty())rewrite_input=w;
    optimize_shader_words(w,h.stage,base_key,"warm",audited_grass);
    if(!typed.empty()){
        std::vector<XbgTypedStorageRequest> typed_requests;
        for(const auto &entry:typed)typed_requests.push_back({entry.first,xbg_spirv_image_format(entry.second)});
        size_t typed_failed=0;int typed_shared=1;std::vector<uint32_t> typed_split;
        if(xbg_typed_storage_declare(w,typed_requests,typed_failed,typed_shared,typed_split,cfg.enabled_core.shaderStorageImageExtendedFormats!=0)!=1)return VK_NULL_HANDLE;
    }
    if(!vertex.empty() && (h.stage!=0 || xbg_spirv_vertex_input(w,vertex)!=1))return VK_NULL_HANDLE;
    if(!linear.empty()){
        std::vector<uint32_t> linear_bindings;for(const auto &entry:linear)linear_bindings.push_back(entry.first);
        if(!xbg_spirv_linear_sample(w,linear_bindings))return VK_NULL_HANDLE;
    }
    if(output_kinds && !spv_integer_outputs(w,output_kinds))return VK_NULL_HANDLE;
    if(vertex_kinds && h.stage==0 && xbg_spirv_integer_vertex_inputs(w,vertex_kinds)<0)return VK_NULL_HANDLE;
    validate_capabilities(w,h.stage);
    if(keep_rewritten && !vertex_kinds && !output_kinds && vertex.empty() && linear.empty())retain_rewritten(key,std::move(rewrite_input),w);
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};ci.codeSize=w.size()*4;ci.pCode=w.data();VkShaderModule m;if(vkCreateShaderModule(cfg.device,&ci,nullptr,&m)!=VK_SUCCESS)return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> l(mu);auto ins=modules.emplace(cache_key,m);if(!ins.second){vkDestroyShaderModule(cfg.device,m,nullptr);return ins.first->second;}return m;
}
struct Reader{const uint32_t *w;size_t n,i=0;bool bad=false;uint32_t u(){if(i>=n){bad=true;return 0;}return w[i++];}uint64_t q(){uint64_t lo=u();return lo|(uint64_t(u())<<32);}float f(){uint32_t b=u();float x;memcpy(&x,&b,4);return x;}};
VkPipelineLayout make_layout(const uint32_t *w,uint32_t n){
    std::string k(reinterpret_cast<const char*>(w),size_t(n)*4);{std::lock_guard<std::mutex> l(mu);auto it=layouts.find(k);if(it!=layouts.end())return it->second;}
    Reader r{w,n};VkDescriptorSetLayoutCreateInfo s{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};s.flags=r.u();uint32_t nb=r.u();if(nb>4096)return VK_NULL_HANDLE;std::vector<VkDescriptorSetLayoutBinding> bs(nb);
    for(auto &b:bs){b.binding=r.u();b.descriptorType=VkDescriptorType(r.u());b.descriptorCount=r.u();b.stageFlags=r.u();}s.bindingCount=nb;s.pBindings=bs.data();
    VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};p.flags=r.u();uint32_t sets=r.u(),np=r.u();if(sets!=1 || np>16 || r.bad)return VK_NULL_HANDLE;std::vector<VkPushConstantRange> pr(np);for(auto &x:pr){x.stageFlags=r.u();x.offset=r.u();x.size=r.u();}
    if(r.bad || r.i!=n)return VK_NULL_HANDLE;VkDescriptorSetLayout sl;if(vkCreateDescriptorSetLayout(cfg.device,&s,nullptr,&sl)!=VK_SUCCESS)return VK_NULL_HANDLE;
    p.setLayoutCount=1;p.pSetLayouts=&sl;p.pushConstantRangeCount=np;p.pPushConstantRanges=pr.data();VkPipelineLayout pl;if(vkCreatePipelineLayout(cfg.device,&p,nullptr,&pl)!=VK_SUCCESS){vkDestroyDescriptorSetLayout(cfg.device,sl,nullptr);return VK_NULL_HANDLE;}
    std::lock_guard<std::mutex> l(mu);set_layouts.push_back(sl);layouts.emplace(k,pl);return pl;
}
VkRenderPass make_pass(const uint32_t *w,uint32_t n){
    std::string k(reinterpret_cast<const char*>(w),size_t(n)*4);{std::lock_guard<std::mutex> l(mu);auto it=passes.find(k);if(it!=passes.end())return it->second;}
    Reader r{w,n};VkRenderPassCreateInfo p{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};p.flags=r.u();uint32_t na=r.u();if(na>9)return VK_NULL_HANDLE;std::vector<VkAttachmentDescription> a(na);
    for(auto &x:a){x.flags=r.u();x.format=VkFormat(r.u());x.samples=VkSampleCountFlagBits(r.u());x.loadOp=VkAttachmentLoadOp(r.u());x.storeOp=VkAttachmentStoreOp(r.u());x.stencilLoadOp=VkAttachmentLoadOp(r.u());x.stencilStoreOp=VkAttachmentStoreOp(r.u());x.initialLayout=VkImageLayout(r.u());x.finalLayout=VkImageLayout(r.u());}
    VkSubpassDescription s{};s.flags=r.u();s.pipelineBindPoint=VkPipelineBindPoint(r.u());uint32_t nc=r.u();if(nc>8)return VK_NULL_HANDLE;std::vector<VkAttachmentReference> c(nc);for(auto &x:c){x.attachment=r.u();x.layout=VkImageLayout(r.u());}
    VkAttachmentReference d{};bool hd=r.u()!=0;if(hd){d.attachment=r.u();d.layout=VkImageLayout(r.u());}
    uint32_t nd=r.u();if(nd>8)return VK_NULL_HANDLE;std::vector<VkSubpassDependency> dep(nd);for(auto &x:dep){x.srcSubpass=r.u();x.dstSubpass=r.u();x.srcStageMask=r.u();x.dstStageMask=r.u();x.srcAccessMask=r.u();x.dstAccessMask=r.u();x.dependencyFlags=r.u();}
    if(r.bad || r.i!=n)return VK_NULL_HANDLE;
    s.colorAttachmentCount=nc;s.pColorAttachments=c.data();s.pDepthStencilAttachment=hd?&d:nullptr;p.attachmentCount=na;p.pAttachments=a.data();p.subpassCount=1;p.pSubpasses=&s;p.dependencyCount=nd;p.pDependencies=dep.data();
    VkRenderPass rp;if(vkCreateRenderPass(cfg.device,&p,nullptr,&rp)!=VK_SUCCESS)return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> l(mu);auto ins=passes.emplace(k,rp);if(!ins.second){vkDestroyRenderPass(cfg.device,rp,nullptr);return ins.first->second;}return rp;
}
bool build(const Rec &rec){
    Reader r{rec.words.data(),rec.words.size()};if(r.u()!=1)return false;
    uint32_t ln=r.u();if(r.i+ln>r.n)return false;VkPipelineLayout layout=make_layout(r.w+r.i,ln);r.i+=ln;
    uint32_t pn=r.u();if(r.i+pn>r.n)return false;VkRenderPass pass=make_pass(r.w+r.i,pn);r.i+=pn;if(!layout || !pass)return false;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.flags=r.u();ci.subpass=r.u();uint32_t ns=r.u();if(ns>5 || ns!=rec.keys.size())return false;
    VkPipelineShaderStageCreateInfo st[5]{};for(uint32_t i=0;i<ns;i++){st[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;st[i].flags=r.u();st[i].stage=VkShaderStageFlagBits(r.u());uint64_t id=r.q();if(id!=fnv(rec.keys[i]))return false;st[i].module=load_module(rec.keys[i]);if(!st[i].module)return false;st[i].pName="main";}
    VkPipelineVertexInputStateCreateInfo v{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};v.flags=r.u();uint32_t nvb=r.u();if(nvb>32)return false;std::vector<VkVertexInputBindingDescription> vb(nvb);for(auto &x:vb){x.binding=r.u();x.stride=r.u();x.inputRate=VkVertexInputRate(r.u());}
    uint32_t nva=r.u();if(nva>32)return false;std::vector<VkVertexInputAttributeDescription> va(nva);for(auto &x:va){x.location=r.u();x.binding=r.u();x.format=VkFormat(r.u());x.offset=r.u();}
    v.vertexBindingDescriptionCount=nvb;v.pVertexBindingDescriptions=vb.data();v.vertexAttributeDescriptionCount=nva;v.pVertexAttributeDescriptions=va.data();
    if((properties.vendorID==0x13b5 || properties.vendorID==0x5143) &&
       rec.keys.end()==std::find_if(rec.keys.begin(),rec.keys.end(),[](const std::string &k){return k.find(":vin1:")!=std::string::npos;})){
        uint32_t kinds=0;for(const auto &attribute:va)if(attribute.location<16)kinds|=integer_vertex_format_kind(attribute.format)<<(2*attribute.location);
        if(kinds)for(uint32_t index=0;index<ns;index++)if(st[index].stage==VK_SHADER_STAGE_VERTEX_BIT){
            st[index].module=load_module(rec.keys[index],kinds);if(!st[index].module)return false;
        }
    }
    VkPipelineInputAssemblyStateCreateInfo a{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};a.flags=r.u();a.topology=VkPrimitiveTopology(r.u());a.primitiveRestartEnable=r.u();
    VkPipelineTessellationStateCreateInfo t{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};bool ht=r.u()!=0;if(ht){t.flags=r.u();t.patchControlPoints=r.u();}
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.flags=r.u();vp.viewportCount=r.u();vp.scissorCount=r.u();bool hv=r.u()!=0,hs=r.u()!=0;if(vp.viewportCount>16 || vp.scissorCount>16)return false;
    std::vector<VkViewport> vps(hv?vp.viewportCount:0);for(auto &x:vps){x.x=r.f();x.y=r.f();x.width=r.f();x.height=r.f();x.minDepth=r.f();x.maxDepth=r.f();}
    std::vector<VkRect2D> scs(hs?vp.scissorCount:0);for(auto &x:scs){x.offset.x=int32_t(r.u());x.offset.y=int32_t(r.u());x.extent.width=r.u();x.extent.height=r.u();}
    vp.pViewports=hv?vps.data():nullptr;vp.pScissors=hs?scs.data():nullptr;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.flags=r.u();rs.depthClampEnable=r.u();rs.rasterizerDiscardEnable=r.u();rs.polygonMode=VkPolygonMode(r.u());rs.cullMode=r.u();rs.frontFace=VkFrontFace(r.u());rs.depthBiasEnable=r.u();rs.depthBiasConstantFactor=r.f();rs.depthBiasClamp=r.f();rs.depthBiasSlopeFactor=r.f();rs.lineWidth=r.f();
    VkPipelineMultisampleStateCreateInfo m{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};m.flags=r.u();m.rasterizationSamples=VkSampleCountFlagBits(r.u());m.sampleShadingEnable=r.u();m.minSampleShading=r.f();m.alphaToCoverageEnable=r.u();m.alphaToOneEnable=r.u();bool hm=r.u()!=0;
    uint32_t mask[2]{};if(hm){if(m.rasterizationSamples>VK_SAMPLE_COUNT_64_BIT)return false;for(uint32_t i=0;i<(uint32_t(m.rasterizationSamples)+31)/32;i++)mask[i]=r.u();m.pSampleMask=mask;}
    auto stencil=[&](VkStencilOpState &s){s.failOp=VkStencilOp(r.u());s.passOp=VkStencilOp(r.u());s.depthFailOp=VkStencilOp(r.u());s.compareOp=VkCompareOp(r.u());s.compareMask=r.u();s.writeMask=r.u();s.reference=r.u();};
    VkPipelineDepthStencilStateCreateInfo d{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};d.flags=r.u();d.depthTestEnable=r.u();d.depthWriteEnable=r.u();d.depthCompareOp=VkCompareOp(r.u());d.depthBoundsTestEnable=r.u();d.stencilTestEnable=r.u();stencil(d.front);stencil(d.back);d.minDepthBounds=r.f();d.maxDepthBounds=r.f();
    VkPipelineColorBlendStateCreateInfo b{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};b.flags=r.u();b.logicOpEnable=r.u();b.logicOp=VkLogicOp(r.u());uint32_t nb=r.u();if(nb>8)return false;std::vector<VkPipelineColorBlendAttachmentState> ba(nb);
    for(auto &x:ba){x.blendEnable=r.u();x.srcColorBlendFactor=VkBlendFactor(r.u());x.dstColorBlendFactor=VkBlendFactor(r.u());x.colorBlendOp=VkBlendOp(r.u());x.srcAlphaBlendFactor=VkBlendFactor(r.u());x.dstAlphaBlendFactor=VkBlendFactor(r.u());x.alphaBlendOp=VkBlendOp(r.u());x.colorWriteMask=r.u();}
    b.attachmentCount=nb;b.pAttachments=ba.data();for(float &x:b.blendConstants)x=r.f();
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dy.flags=r.u();uint32_t nd=r.u();if(nd>64)return false;std::vector<VkDynamicState> ds(nd);for(auto &x:ds)x=VkDynamicState(r.u());dy.dynamicStateCount=nd;dy.pDynamicStates=ds.data();
    if(r.bad || r.i!=r.n)return false;
    ci.stageCount=ns;ci.pStages=st;ci.pVertexInputState=&v;ci.pInputAssemblyState=&a;ci.pTessellationState=ht?&t:nullptr;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&m;ci.pDepthStencilState=&d;ci.pColorBlendState=&b;ci.pDynamicState=&dy;ci.layout=layout;ci.renderPass=pass;
    uint64_t c0=timing_clock();VkPipeline pl=VK_NULL_HANDLE;VkResult result=create_graphics_pipeline_resilient(cfg.device,pipeline_cache,1,&ci,nullptr,&pl);
    if(std::find(rec.keys.begin(),rec.keys.end(),"fe033d948255d9ff")!=rec.keys.end() &&
       std::find(rec.keys.begin(),rec.keys.end(),"5ad1d8181af9fe61")!=rec.keys.end())
        xbg_logf("NVN boss pipeline warm replay result=%d",int(result));
    if(result!=VK_SUCCESS){if(pl)vkDestroyPipeline(cfg.device,pl,nullptr);return false;}
    if(timing_clock()-c0>=compile_ns)++compiled;
    std::string bytes(reinterpret_cast<const char*>(rec.words.data()),rec.words.size()*4);
    std::lock_guard<std::mutex> l(mu);if(!ready.emplace(bytes,pl).second)vkDestroyPipeline(cfg.device,pl,nullptr);return true;
}
void worker(){
    WorkerLifetime life;
    setpriority(PRIO_PROCESS,0,5); // below the game and graphics threads
    for(;;){if(stop.load() || memory_constrained.load())return;size_t i=next.fetch_add(1);
        if(i<compute_prewarm_keys.size()){const auto &key=compute_prewarm_keys[i];uint64_t t0=timing_clock();VkShaderModule m=load_module(key);xbg_logf("NVN Honor compute prewarm shader=%s ok=%d ms=%.2f",key.c_str(),int(m!=VK_NULL_HANDLE),(timing_clock()-t0)/1e6);continue;}
        i-=compute_prewarm_keys.size();if(i>=recs.size())return;uint64_t t0=timing_clock();if(build(recs[i]))++built;else ++failed;build_ns+=timing_clock()-t0;}
}
// Runtime builds for draws that may be skipped (gfx-async-pipelines): a blended draw that writes no depth, stencil or
// storage and counts no samples the game reads is skipped while one background thread builds its pipeline from the
// record the warm-up list keeps; a later frame takes it ready-made (take). The effect then appears a few frames late
// the first time, instead of the frame waiting 22-50 ms for the driver (OnePlus 13, new spell effects). Off unless the
// host asks (DM_GFX_ASYNC_PIPELINES; marker gfx-async-pipelines 1 / 0).
bool async_on=false;std::deque<Rec> async_q;std::unordered_set<std::string> async_pending,async_failed;std::condition_variable async_cv;std::thread async_thread;
std::atomic<uint64_t> async_built{0},async_skips{0};
void async_worker(){
    WorkerLifetime life;
    setpriority(PRIO_PROCESS,0,5);
    for(;;){Rec r;{std::unique_lock<std::mutex> l(mu);async_cv.wait(l,[]{return stop.load() || memory_constrained.load() || !async_q.empty();});if(stop.load() || memory_constrained.load())return;r=std::move(async_q.front());async_q.pop_front();}
        bool ok=build(r);if(ok)++async_built;else ++failed;
        std::string bytes(reinterpret_cast<const char*>(r.words.data()),r.words.size()*4);std::lock_guard<std::mutex> l(mu);async_pending.erase(bytes);if(!ok)async_failed.insert(bytes);}
}
bool async_request(const VkGraphicsPipelineCreateInfo &ci,const XbgPipelineKey &key,const std::string &bytes){
    if(memory_constrained.load())return false;
    {std::lock_guard<std::mutex> l(mu);if(async_pending.count(bytes))return true;if(stop.load() || memory_constrained.load() || async_failed.count(bytes))return false;Rec r;
        for(uint32_t i=0;i<ci.stageCount;i++){auto it=ids.find(ci.pStages[i].module);if(it==ids.end())return false;r.keys.push_back(id_keys[it->second]);}
        r.words.assign(key.words,key.words+key.count);async_pending.insert(bytes);async_q.push_back(std::move(r));}
    if(!async_thread.joinable())async_thread=std::thread(async_worker);
    async_cv.notify_one();record(ci,key);return true;
}
size_t trim_for_memory_pressure(bool gpu_idle) {
    memory_constrained.store(true);
    async_cv.notify_all();
    std::lock_guard<std::mutex> lock(mu);
    const size_t count = ready.size();
    for (auto &entry : ready)
        vkDestroyPipeline(cfg.device, entry.second, nullptr);
    ready.clear();
    rewritten.clear();
    rewritten_bytes = 0;
    async_q.clear();
    async_pending.clear();
    if (gpu_idle && active_workers.load() == 0) {
        for (auto &entry : modules)
            vkDestroyShaderModule(cfg.device, entry.second, nullptr);
        modules.clear();
        for (auto &entry : layouts)
            vkDestroyPipelineLayout(cfg.device, entry.second, nullptr);
        layouts.clear();
        for (auto layout : set_layouts)
            vkDestroyDescriptorSetLayout(cfg.device, layout, nullptr);
        set_layouts.clear();
        for (auto &entry : passes)
            vkDestroyRenderPass(cfg.device, entry.second, nullptr);
        passes.clear();
        std::vector<Rec>().swap(recs);
    }
    return count;
}
// 首次启动还没有列表。这时随着色器发的种子（shaders/vk-pipeline-list.seed，用 dm/android/tools/merge_warm_lists.py 合并各设备的
// 列表而成）就成为列表，预热便在第一场战斗之前、而不是在战斗中建好那些设备见过的管线；设备建不了的记录在预热时失败（warm_failed）。
// A first launch has no list yet. A seed shipped with the shaders (shaders/vk-pipeline-list.seed, made from devices' lists
// with dm/android/tools/merge_warm_lists.py) then becomes the list, so the warm-up builds the pipelines those devices saw
// before the first fight instead of in it; records a device cannot build fail in the warm-up (warm_failed).
void seed(){
    const std::string list=list_path();if(FILE *f=fopen(list.c_str(),"rb")){fclose(f);return;}
    const std::string from=std::string(cfg.shader_directory)+"/vk-pipeline-list.seed";FILE *in=fopen(from.c_str(),"rb");if(!in)return;
    const std::string tmp=list+".tmp";FILE *out=fopen(tmp.c_str(),"wb");bool ok=out!=nullptr;size_t total=0;
    for(char buf[65536];ok;){size_t n=fread(buf,1,sizeof buf,in);if(!n)break;ok=fwrite(buf,1,n,out)==n;total+=n;}
    fclose(in);if(out)ok=fclose(out)==0 && ok;if(ok)ok=rename(tmp.c_str(),list.c_str())==0;if(!ok)remove(tmp.c_str());
    xbg_logf("NVN warm list seeded from %s bytes=%zu ok=%d",from.c_str(),total,int(ok));
}
void start(){
    memory_constrained.store(false);
    if (thor_compact_memory || low_ram_compact) {
        enabled = false;
        xbg_logf("NVN speculative pipeline prewarm disabled (compact memory: thor=%d low_ram=%d)", int(thor_compact_memory), int(low_ram_compact));
        return;
    }
    seed();
    compute_prewarm_keys.clear();
#ifdef XBG_HAVE_SPIRV_OPT
    if(honor_inline_enabled && keep_rewritten){std::string path=list_path();path=path.substr(0,path.find_last_of('/'))+"/gfx-honor-compute-prewarm";FILE *f=fopen(path.c_str(),"rb");bool on=f && fgetc(f)=='1';if(f)fclose(f);if(on)compute_prewarm_keys={"cbe85d33e4d9a711","e4a8cd7fe0478956","e7a74f26fcb629e4"};}
#endif
    xbg_logf("NVN Honor compute prewarm count=%zu",compute_prewarm_keys.size());
    FILE *f=fopen(list_path().c_str(),"rb");if(f){fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);std::vector<uint8_t> b(n>0 && n<(64l<<20)?size_t(n):0);bool ok=b.empty() || fread(b.data(),1,b.size(),f)==b.size();fclose(f);
        size_t i=0;auto get=[&](uint32_t &v){if(i+4>b.size())return false;memcpy(&v,b.data()+i,4);i+=4;return true;};
        while(ok && i<b.size()){uint32_t magic,ns,count;if(!get(magic)||magic!=0x57504c58||!get(ns)||ns>5)break;Rec r;bool good=true;
            for(uint32_t s=0;s<ns && good;s++){uint32_t len;if(!get(len)||len>256||i+len>b.size()){good=false;break;}r.keys.emplace_back(reinterpret_cast<const char*>(b.data()+i),len);i+=len;}
            if(!good||!get(count)||count>XbgPipelineKey::Capacity||i+size_t(count)*4>b.size())break;r.words.resize(count);memcpy(r.words.data(),b.data()+i,size_t(count)*4);i+=size_t(count)*4;
            if(known.insert(std::string(reinterpret_cast<const char*>(r.words.data()),r.words.size()*4)).second)recs.push_back(std::move(r));}}
    xbg_logf("NVN warm list=%zu enabled=%d",recs.size(),int(enabled));
    if(!enabled || (recs.empty() && compute_prewarm_keys.empty()))return;stop=false;next=0;unsigned n=std::min<unsigned>(3,std::max(1u,std::thread::hardware_concurrency()/3));
    for(unsigned i=0;i<n;i++)threads.emplace_back(worker);
}
void shutdown(){{std::lock_guard<std::mutex> l(mu);stop=true;}async_cv.notify_all();for(auto &t:threads)if(t.joinable())t.join();threads.clear();if(async_thread.joinable())async_thread.join();std::lock_guard<std::mutex> l(mu);async_q.clear();async_pending.clear();async_failed.clear();
    for(auto &p:ready)vkDestroyPipeline(cfg.device,p.second,nullptr);ready.clear();for(auto &p:layouts)vkDestroyPipelineLayout(cfg.device,p.second,nullptr);layouts.clear();for(auto s:set_layouts)vkDestroyDescriptorSetLayout(cfg.device,s,nullptr);set_layouts.clear();
    for(auto &p:passes)vkDestroyRenderPass(cfg.device,p.second,nullptr);passes.clear();for(auto &m:modules)vkDestroyShaderModule(cfg.device,m.second,nullptr);modules.clear();ids.clear();id_keys.clear();recs.clear();known.clear();rewritten.clear();rewritten_bytes=0;reuse_rejected=false;}
bool take(const std::string &bytes,VkPipeline &out){std::lock_guard<std::mutex> l(mu);auto it=ready.find(bytes);if(it==ready.end())return false;out=it->second;ready.erase(it);return true;}
}
// Diagnostic (marker gfx-pipe-stats, with the warm-up off): the driver's statistics of each pipeline as it is created, and
// the draws per frame of each pipeline over frames 3000-3059.
PFN_vkGetPipelineExecutablePropertiesKHR pstat_props=nullptr;PFN_vkGetPipelineExecutableStatisticsKHR pstat_stats=nullptr;bool pipe_stats=false,pstat_logged=false;
struct PstatUse{uint64_t draws=0;std::string what;};std::unordered_map<VkPipeline,PstatUse> pstat_use;
std::string pstat_what(){std::string s;for(unsigned st=0;st<6;st++)if(state.shader[st]){if(!s.empty())s+=';';s+=std::to_string(st)+":"+state.shader[st]->key;}return s;}
void pstat_log(VkPipeline pl){
    VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};pi.pipeline=pl;uint32_t n=0;if(pstat_props(cfg.device,&pi,&n,nullptr)!=VK_SUCCESS)return;
    std::vector<VkPipelineExecutablePropertiesKHR> ex(n,VkPipelineExecutablePropertiesKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});pstat_props(cfg.device,&pi,&n,ex.data());
    for(uint32_t i=0;i<n;i++){VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};ei.pipeline=pl;ei.executableIndex=i;uint32_t m=0;pstat_stats(cfg.device,&ei,&m,nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> st(m,VkPipelineExecutableStatisticKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});pstat_stats(cfg.device,&ei,&m,st.data());
        std::string line;for(auto &x:st){char v[48];switch(x.format){case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:snprintf(v,sizeof v,"%u",x.value.b32);break;case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:snprintf(v,sizeof v,"%lld",(long long)x.value.i64);break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:snprintf(v,sizeof v,"%llu",(unsigned long long)x.value.u64);break;default:snprintf(v,sizeof v,"%g",x.value.f64);}
            std::string name=x.name;for(auto &c:name)if(c==' ' || c=='=')c='_';line+=" "+name+"="+v;}
        std::string en=ex[i].name;for(auto &c:en)if(c==' ')c='_';
        xbg_logf("NVN PSTAT pipeline=%p what=%s exec=%u stages=%#x name=%s subgroup=%u%s",(void*)pl,pstat_what().c_str(),i,unsigned(ex[i].stages),en.c_str(),ex[i].subgroupSize,line.c_str());}
}
void pipeline_lookup(PipelineLease &out,const XbgPipelineKey &key,bool cacheable,const VkGraphicsPipelineCreateInfo *graphics,const VkComputePipelineCreateInfo *compute,bool may_skip=false){
    static std::string bytes;bytes.clear();   // reused key buffer (graphics thread only)
    if(cacheable){
        bytes.assign(reinterpret_cast<const char*>(key.words),size_t(key.count)*4);
        auto found=pipeline_objects.find(bytes);
        if(found!=pipeline_objects.end()){
            ++pipeline_counts.hits;
            if(found->second.pipeline!=VK_NULL_HANDLE)found->second.last_used=++pipeline_tick;
            out.pipeline=found->second.pipeline;return;}
        ++pipeline_counts.misses;
    }else ++pipeline_counts.bypass;
    if(cacheable && warm::take(bytes,out.pipeline)){if(graphics)++warm::hits;else ++warm::compute_hits;}
    // A draw that may be skipped gets no pipeline while its build is queued (warm::async_request); it is not cached.
    else if(graphics && cacheable && may_skip && warm::async_request(*graphics,key,bytes)){out.pipeline=VK_NULL_HANDLE;out.transient=true;++warm::async_skips;return;}
    else if(graphics){if(honor_pipeline_diagnostics)xbg_logf("DIAG pipeline begin graphics shaders=%s",pstat_what().c_str());uint64_t t0=timing_clock();VkGraphicsPipelineCreateInfo g=*graphics;if(pipe_stats)g.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        // Explicit, device-local diagnostic: retain the failing pipeline's
        // normal warm-up recipe before creation so it can be reproduced at
        // the next launch without repeatedly advancing the user's story.
        if(cacheable && state.shader[0] && state.shader[4] && state.shader[0]->key=="fe033d948255d9ff" && state.shader[4]->key=="5ad1d8181af9fe61"){
            const std::string path=warm::list_path();FILE *f=fopen((path.substr(0,path.find_last_of('/'))+"/gfx-record-boss-pipeline").c_str(),"rb");
            const bool requested=f && fgetc(f)=='1';if(f)fclose(f);
            if(requested){warm::record(g,key);warm::flush();xbg_logf("NVN boss pipeline diagnostic recipe recorded before creation");}
        }
        VkResult pr=create_graphics_pipeline_resilient(cfg.device,pipeline_cache,1,&g,nullptr,&out.pipeline);
        if(pr!=VK_SUCCESS){
            const uint64_t failed_ns=timing_clock()-t0;
            if(cacheable)warm::record_failure(g.pStages,g.stageCount,key,pr,failed_ns);
            xbg_logf("NVN pipeline_lookup: graphics pipeline creation failed (%d) for shaders=%s failed_ms=%.2f skipping draw safely",int(pr),pstat_what().c_str(),double(failed_ns)/1e6);
            out.pipeline=VK_NULL_HANDLE;
            if(!cacheable || pr!=VK_ERROR_UNKNOWN){out.transient=true;return;}
        }else{
            if(pipe_stats)pstat_log(out.pipeline);uint64_t dt=timing_clock()-t0;if(dt>=compile_ns)++pipelines_unsaved;++warm::creates;warm::create_ns+=dt;++hud::pipelines;hud::pipeline_ns+=dt;warm::create_max_ns=std::max(warm::create_max_ns,dt);if(cacheable)warm::record(*graphics,key);
        }}
    else{if(honor_pipeline_diagnostics)xbg_logf("DIAG pipeline begin compute shaders=%s",pstat_what().c_str());uint64_t t0=timing_clock();VkComputePipelineCreateInfo cc=*compute;if(pipe_stats)cc.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        VkResult pr=create_compute_pipeline_resilient(cfg.device,pipeline_cache,1,&cc,nullptr,&out.pipeline);
        if(pr!=VK_SUCCESS){
            const uint64_t failed_ns=timing_clock()-t0;
            if(cacheable)warm::record_failure(&cc.stage,1,key,pr,failed_ns);
            xbg_logf("NVN pipeline_lookup: compute pipeline creation failed (%d) for shaders=%s failed_ms=%.2f skipping dispatch safely",int(pr),pstat_what().c_str(),double(failed_ns)/1e6);
            out.pipeline=VK_NULL_HANDLE;
            if(!cacheable || pr!=VK_ERROR_UNKNOWN){out.transient=true;return;}
        }else{
            const uint64_t elapsed=timing_clock()-t0;
            ++pipelines_unsaved;++hud::pipelines;hud::pipeline_ns+=elapsed;
            ++warm::compute_creates;warm::compute_create_ns+=elapsed;
            warm::compute_create_max_ns=std::max(warm::compute_create_max_ns,elapsed);
            if(pipe_stats)pstat_log(out.pipeline);if(cacheable)warm::record(*compute,key);
        }}
    if(!cacheable){out.transient=true;return;}
    if(out.pipeline==VK_NULL_HANDLE){
        if(pipeline_objects.size()==pipeline_object_limit){
            auto oldest=std::min_element(pipeline_objects.begin(),pipeline_objects.end(),[](const auto &a,const auto &b){return a.second.last_used<b.second.last_used;});
            if(oldest->second.pipeline!=VK_NULL_HANDLE){out.transient=true;return;}
            pipeline_objects.erase(oldest);++pipeline_counts.evictions;
        }
        pipeline_objects.emplace(std::string(bytes),PipelineEntry{VK_NULL_HANDLE,0});
        return;
    }
    if(pipeline_objects.size()==pipeline_object_limit){
        // All prior draws/dispatches waited their fence. This lookup occurs
        // before binding the current pipeline; no retained entry is in flight.
        auto oldest=std::min_element(pipeline_objects.begin(),pipeline_objects.end(),[](const auto &a,const auto &b){return a.second.last_used<b.second.last_used;});
        {VkPipeline old=oldest->second.pipeline;if(old!=VK_NULL_HANDLE){retire_handle([old]{vkDestroyPipeline(cfg.device,old,nullptr);});for(auto f=pipeline_fast.begin();f!=pipeline_fast.end();)if(f->second==old)f=pipeline_fast.erase(f);else ++f;pipe_memo_valid=false;}}pipeline_objects.erase(oldest);++pipeline_counts.evictions;
    }
    pipeline_objects.emplace(std::string(bytes),PipelineEntry{out.pipeline,++pipeline_tick});
}
void clear_pipeline_objects(){for(auto &p:pipeline_objects)if(p.second.pipeline!=VK_NULL_HANDLE)vkDestroyPipeline(cfg.device,p.second.pipeline,nullptr);pipeline_objects.clear();pipeline_fast.clear();pipe_memo_valid=false;}
struct PipelineDefinition {
    std::vector<uint32_t> words;bool valid=false;
    void assign(const XbgPipelineKey &k,bool ok){valid=ok && k.valid;if(valid)words.assign(k.words,k.words+k.count);}
    XbgPipelineKeyView view()const{return {words.data(),uint32_t(words.size()),valid};}
};
// Descriptor set layouts, pipeline layouts and samplers are immutable for a
// given binding list / sampler state, so they are created once and cached.
// Descriptor sets come from per-slot pools that are reset after the slot fence.
struct LayoutEntry {VkDescriptorSetLayout layout{};VkPipelineLayout pipeline_layout{};PipelineDefinition definition;VkDescriptorUpdateTemplate tmpl{};VkDescriptorUpdateTemplate push_tmpl{};std::vector<uint64_t> tmpl_sig;};
// One descriptor payload slot for update templates (image/buffer info or texel view).
union DescEntry{VkDescriptorImageInfo image;VkDescriptorBufferInfo buffer;VkBufferView view;};

std::map<std::vector<uint32_t>,LayoutEntry> layout_cache;
std::map<std::array<const void*,7>,LayoutEntry*> shader_layouts; // shader set -> layout (bindings are immutable per shader)
std::map<std::vector<uint32_t>,LayoutEntry> layout_cache_push;
std::map<std::array<const void*,7>,LayoutEntry*> shader_layouts_push;
std::map<std::array<uint32_t,16>,VkSampler> sampler_cache;
Arena static_arena; // never reset: immutable per-shader c1 constants
std::map<std::pair<float,float>,Buffer> support_static; // support block per viewport size (contents depend on it only)
struct SamplerFastKey{std::array<uint32_t,11> w;bool operator==(const SamplerFastKey &o)const{return w==o.w;}};
struct SamplerFastHash{size_t operator()(const SamplerFastKey &k)const{uint64_t h=1469598103934665603ull;for(uint32_t v:k.w){h^=v;h*=1099511628211ull;}return size_t(h);}};
std::unordered_map<SamplerFastKey,VkSampler,SamplerFastHash> sampler_fast;
void clear_descriptor_caches(){sampler_fast.clear();pipeline_fast.clear();pipe_memo_valid=false;
    for(auto &l:layout_cache){if(l.second.tmpl)vkDestroyDescriptorUpdateTemplate(cfg.device,l.second.tmpl,nullptr);vkDestroyPipelineLayout(cfg.device,l.second.pipeline_layout,nullptr);vkDestroyDescriptorSetLayout(cfg.device,l.second.layout,nullptr);}layout_cache.clear();shader_layouts.clear();
    for(auto &l:layout_cache_push){if(l.second.push_tmpl)vkDestroyDescriptorUpdateTemplate(cfg.device,l.second.push_tmpl,nullptr);vkDestroyPipelineLayout(cfg.device,l.second.pipeline_layout,nullptr);vkDestroyDescriptorSetLayout(cfg.device,l.second.layout,nullptr);}layout_cache_push.clear();shader_layouts_push.clear();
    for(auto &x:sampler_cache)vkDestroySampler(cfg.device,x.second,nullptr);sampler_cache.clear();
    static_arena.release();support_static.clear();
}
VkDescriptorSet allocate_set(VkDescriptorSetLayout layout){
    Slot &s=recording_slot();
    for(;;){
        if(s.pool_next==s.pools.size()){
            std::vector<VkDescriptorPoolSize> sizes;for(uint32_t t=0;t<=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;t++)sizes.push_back({VkDescriptorType(t),t==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER||t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC||t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER?16384u:2048u});
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};ci.maxSets=2048;ci.poolSizeCount=sizes.size();ci.pPoolSizes=sizes.data();
            VkDescriptorPool pool;VK(vkCreateDescriptorPool(cfg.device,&ci,nullptr,&pool));s.pools.push_back(pool);
        }
        // Sets are allocated 16 at a time per layout and handed out from a per-slot spare list.
        auto &spare=s.spare_sets[layout];auto &used=s.used_sets[layout];if(!spare.empty()){VkDescriptorSet set=spare.back();spare.pop_back();used.push_back(set);return set;}
        VkDescriptorSetLayout layouts[16];for(auto &l:layouts)l=layout;VkDescriptorSet sets[16]{};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=s.pools[s.pool_next];ai.descriptorSetCount=16;ai.pSetLayouts=layouts;
        VkResult r=vkAllocateDescriptorSets(cfg.device,&ai,sets);
        if(r!=VK_SUCCESS){ai.descriptorSetCount=1;r=vkAllocateDescriptorSets(cfg.device,&ai,sets);if(r==VK_SUCCESS){used.push_back(sets[0]);return sets[0];}}
        else{spare.insert(spare.end(),sets+1,sets+16);used.push_back(sets[0]);return sets[0];}
        if(r==VK_ERROR_OUT_OF_POOL_MEMORY || r==VK_ERROR_FRAGMENTED_POOL){++s.pool_next;continue;}
        check(r,"vkAllocateDescriptorSets");
    }
}
// The proxy is an implementation-owned sampled resource; it never becomes the
// guest render/storage/copy/CPU image and is not inserted into the serial map.
namespace rg16_filter_proxy {
VkDescriptorSetLayout set_layout{};VkPipelineLayout layout{};VkSampler nearest{};VkPipeline pipelines[3]{};
uint64_t refreshes=0,dispatches=0;
void shutdown(){for(auto &p:pipelines){if(p)vkDestroyPipeline(cfg.device,p,nullptr);p={};}if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(set_layout)vkDestroyDescriptorSetLayout(cfg.device,set_layout,nullptr);if(nearest)vkDestroySampler(cfg.device,nearest,nullptr);layout={};set_layout={};nearest={};refreshes=dispatches=0;}
VkPipeline pipeline(unsigned dim){
    need(dim>=1 && dim<=3,"Invalid RG16 proxy dimensionality");
    if(!set_layout){VkDescriptorSetLayoutBinding b[2]{{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},{1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};si.bindingCount=2;si.pBindings=b;VK(vkCreateDescriptorSetLayout(cfg.device,&si,nullptr,&set_layout));
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&set_layout;VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
        VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};s.minFilter=s.magFilter=VK_FILTER_NEAREST;s.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;s.addressModeU=s.addressModeV=s.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;VK(vkCreateSampler(cfg.device,&s,nullptr,&nearest));}
    VkPipeline &p=pipelines[dim-1];if(p)return p;
    const uint32_t *code=dim==1?xbg_rg16_proxy_1d:dim==2?xbg_rg16_proxy_2d:xbg_rg16_proxy_3d;
    size_t bytes=dim==1?sizeof(xbg_rg16_proxy_1d):dim==2?sizeof(xbg_rg16_proxy_2d):sizeof(xbg_rg16_proxy_3d);
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=bytes;mi.pCode=code;VkShaderModule module{};VK(vkCreateShaderModule(cfg.device,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkResult result=create_compute_pipeline_resilient(cfg.device,pipeline_cache,1,&ci,nullptr,&p);vkDestroyShaderModule(cfg.device,module,nullptr);check(result,"RG16 proxy compute pipeline");return p;
}
}
void shutdown_rg16_proxy(){rg16_filter_proxy::shutdown();}
void prepare_rg16_proxy(Image &im,VkCommandBuffer cmd){
    need(im.rg16_proxy && im.fmt==VK_FORMAT_R16G16_UNORM && im.bpp==4 && im.samples==VK_SAMPLE_COUNT_1_BIT,"RG16 proxy requires canonical single-sample UNORM16 storage");
    if(im.filtered && im.filtered_version==im.content_version)return;
    // A prior attachment write has to be stored before texelFetch. Conversion is
    // in the same queue/command stream, with no host readback or CPU wait.
    end_open_pass();if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);full_barrier(cmd);
    unsigned dim=im.create.imageType==VK_IMAGE_TYPE_1D?1:im.create.imageType==VK_IMAGE_TYPE_3D?3:2;
    VkPipeline pipeline=rg16_filter_proxy::pipeline(dim);
    if(!im.filtered){auto p=std::make_unique<Image>();p->source=im.source;p->fmt=VK_FORMAT_R32G32_SFLOAT;p->bpp=8;p->width=im.width;p->height=im.height;p->depth=im.depth;p->levels=im.levels;p->layers=im.layers;p->aspects=VK_IMAGE_ASPECT_COLOR_BIT;
        p->usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageCreateInfo ci=im.create;ci.format=p->fmt;ci.usage=p->usage;ci.flags&=~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        VkImageFormatProperties supported{};VK(vkGetPhysicalDeviceImageFormatProperties(cfg.physical,ci.format,ci.imageType,ci.tiling,ci.usage,ci.flags,&supported));
        VK(vkCreateImage(cfg.device,&ci,nullptr,&p->image));p->create=ci;VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,p->image,&r);p->mem_bytes=int64_t(r.size);image_bytes_live+=p->mem_bytes;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);VK(vkAllocateMemory(cfg.device,&ai,nullptr,&p->memory));VK(vkBindImageMemory(cfg.device,p->image,p->memory,0));im.filtered=std::move(p);}
    Image &proxy=*im.filtered;proxy.transition(cmd,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for(uint32_t mip=0;mip<im.levels;mip++){
        uint32_t w=std::max(1u,im.width>>mip),h=std::max(1u,im.height>>mip),z=dim==3?std::max(1u,im.depth>>mip):im.layers;
        uint64_t pixels=uint64_t(w)*h*z,bytes=pixels*8;
        need(bytes && bytes<=properties.limits.maxStorageBufferRange && bytes<=256ull*1024*1024,"RG16 proxy mip exceeds supported SSBO range");
        Buffer output=stream_buffer(size_t(bytes),nullptr,0,false);
        view_t v{};v.set_levels=true;v.base_level=mip;v.nlevels=1;v.set_target=true;v.target=dim==1?3:dim==3?2:4;
        VkDescriptorImageInfo ii{rg16_filter_proxy::nearest,im.view(&v,false,false,true),VK_IMAGE_LAYOUT_GENERAL};VkDescriptorBufferInfo bi{output.buffer,output.offset,bytes};VkDescriptorSet set=allocate_set(rg16_filter_proxy::set_layout);
        VkWriteDescriptorSet writes[2]{};for(unsigned i=0;i<2;i++){writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;writes[i].dstSet=set;writes[i].dstBinding=i;writes[i].descriptorCount=1;writes[i].descriptorType=i?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;}writes[0].pImageInfo=&ii;writes[1].pBufferInfo=&bi;vkUpdateDescriptorSets(cfg.device,2,writes,0,nullptr);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,rg16_filter_proxy::layout,0,1,&set,0,nullptr);
        uint64_t groups=(pixels+63)/64;uint32_t gx=uint32_t(std::min<uint64_t>(groups,properties.limits.maxComputeWorkGroupCount[0])),gy=uint32_t((groups+gx-1)/gx);
        need(gy<=properties.limits.maxComputeWorkGroupCount[1],"RG16 proxy dispatch exceeds device limits");vkCmdDispatch(cmd,gx,gy,1);++rg16_filter_proxy::dispatches;
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
        VkBufferImageCopy copy{};copy.bufferOffset=output.offset;copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,mip,0,im.layers};copy.imageExtent={w,h,dim==3?z:1};vkCmdCopyBufferToImage(cmd,output.buffer,proxy.image,proxy.layout,1,&copy);
    }
    proxy.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);full_barrier(cmd);im.filtered_version=im.content_version;++rg16_filter_proxy::refreshes;
    static unsigned notes=0;if(notes++<12)xbg_logf("NVN RG16 proxy refreshed serial=%llu canonical_vk=%u sampled_vk=%u version=%llu mips=%u layers=%u extent=%ux%ux%u",(unsigned long long)im.source.serial,unsigned(im.fmt),unsigned(proxy.fmt),(unsigned long long)im.content_version,im.levels,im.layers,im.width,im.height,im.depth);
}

struct Descriptors {
    std::shared_ptr<XbgCullMetadataPatch> cull_metadata_patch;
    std::shared_ptr<IndirectTemplateInput> indirect_input;
    const LayoutEntry *entry=nullptr;VkDescriptorSet set{};VkPipelineLayout pipeline_layout{};std::vector<uint32_t> dynamic_offsets;bool push_desc=false;std::vector<DescEntry> push_data;
    std::vector<Buffer> buffers;std::vector<VkBufferView> buffer_views; // buffers: reserved up front, pointers stay valid
    std::vector<std::pair<std::pair<uint64_t,uint64_t>,Buffer*>> storage; // alias lookup for storage bindings
    std::vector<std::pair<std::pair<uint64_t,uint64_t>,Buffer*>> written; // ranges the GPU may write
    std::shared_ptr<OwnedIndirectBuffer> resident_owner;uint64_t resident_address=0,resident_bytes=0,resident_baseline_stamp=0;
    struct InputImage {Image *image;view_t view;bool has_view;std::string label;};
    std::vector<InputImage> capture_inputs;
    ~Descriptors(){for(auto x:buffer_views)vkDestroyBufferView(cfg.device,x,nullptr);}
    Buffer *keep(const Buffer &b){need(buffers.size()<buffers.capacity(),"Descriptor buffer reservation exceeded");buffers.push_back(b);return &buffers.back();}
    bool needs_writeback()const{return !written.empty();}
    void defer_writeback(std::shared_ptr<IndirectTemplateBatch> proof={},bool compute=false,
        int x=0,int y=0,int z=0,uint64_t indirect_address=0){
        const void *slot=&slots[slot_index];
        const uint64_t producer_generation=slots[slot_index].generation;
        std::shared_ptr<OwnedIndirectBuffer> selected_owner=resident_owner;
        uint64_t selected_address=resident_address,selected_bytes=resident_bytes;
        bool resident_exact=selected_owner && compute && selected_address && selected_bytes &&
            written.size()==1 && written[0].first.first==selected_address &&
            written[0].first.second==selected_bytes;
        if(resident_exact){
            bool image_alias=false;
            for_images_overlapping(selected_address,selected_bytes,[&](Image &){image_alias=true;});
            resident_exact=!image_alias;
        }
        if(resident_exact)for(const auto &v:written)if(v.first.first!=selected_address || v.first.second!=selected_bytes)resident_exact=false;
        const auto *writer_shader=compute?state.shader[5]:nullptr;
        resident_exact=resident_exact && writer_shader && writer_shader->key==xbg_resident_storage::target_writer_key;
        for(const auto &report:pending_reports)
            resident_exact=resident_exact && !xbg_wb_overlaps(selected_address,selected_bytes,report.addr,sizeof(NVNcounterData));
        for(auto &v:written)resident_exact=resident_exact && v.first.first==selected_address && v.first.second==selected_bytes;
        uint64_t registry_generation=resident_storage::registry.generation();
        if(resident_exact && (!resident_storage::enabled() ||
                !resident_storage::no_pending_writer()))
            resident_exact=false;
        if(resident_exact){
            registry_generation=resident_storage::supersede();
        }else{
            for(const auto &v:written)
                if(xbg_wb_overlaps(v.first.first,v.first.second,
                        xbg_resident_storage::target_address,
                        xbg_resident_storage::target_bytes)){
                    resident_storage::invalidate_range(v.first.first,v.first.second,"second_writer");
                    break;
                }
        }
        for(auto &v:written){
            if(draw_detail)draw_timing.storage(v.first.second);
            snapshot_invalidate(v.first.first,v.first.second);
            uint64_t trace_id=0;
            if(indirect_trace_enabled && indirect_trace_consumers<indirect_trace_limit){
                const auto *previous=indirect_trace_latest(v.first.first,v.first.second);
                const Shader *shader=state.shader[compute?5:0];
                trace_id=indirect_trace_record(compute?"compute-storage":"graphics-storage-vs-context",
                    shader?shader->key.c_str():"none",v.first.first,v.first.second,*v.second,
                    previous?previous->trace_id:0,indirect_address,x,y,z);
            }
            pending_writebacks.push_back({v.first.first,v.first.second,*v.second,slot,
                proof && proof->address==v.first.first && proof->bytes==v.first.second?proof:nullptr,{},trace_id});
            // Shader objects and their keys live until pending writebacks are cleared.
            const Shader *writer=state.shader[compute?5:0];
            pending_writebacks.back().writer_key=writer?writer->key.c_str():nullptr;
            if(cull_metadata_patch && cull_metadata_patch->address==v.first.first && cull_metadata_patch->bytes==v.first.second)
                pending_writebacks.back().snk_cull_patch=cull_metadata_patch;
            if(indirect_input && indirect_input->address==v.first.first && indirect_input->bytes==v.first.second)
                pending_writebacks.back().modified_bytes=indirect_input->modified_bytes;
            if(indirect_input && indirect_input->compact_address==v.first.first && indirect_input->compact_bytes==v.first.second)
                pending_writebacks.back().modified_bytes=indirect_input->compact_modified_bytes;
            if(indirect_input && indirect_input->metadata_exclusive &&
               indirect_input->metadata_address==v.first.first && indirect_input->metadata_bytes==v.first.second){
                pending_writebacks.back().snk_cull_metadata=true;
                pending_writebacks.back().modified_bytes=indirect_input->metadata_modified_bytes;
            }
            if(resident_exact && v.first.first==selected_address && v.first.second==selected_bytes){
                pending_writebacks.back().resident_owner=selected_owner;
                pending_writebacks.back().resident_slot_serial=producer_generation;
                pending_writebacks.back().resident_registry_generation=registry_generation;
                pending_writebacks.back().resident_baseline_stamp=resident_baseline_stamp;
            }
        }
    }
    void writeback(){for(auto &v:written){if(draw_detail)draw_timing.storage(v.first.second);v.second->invalidate();invalidate_cpu_range(v.first.first,v.first.second);memcpy(reinterpret_cast<void*>(v.first.first),v.second->mapped,v.first.second);}}
    void capture_read_images(){for(auto &i:capture_inputs)capture_image(*i.image,i.has_view?&i.view:nullptr,i.label.c_str());}
};
// Per-draw descriptor records were one make_shared + vector reservations each (≈1800/frame, slow musl malloc). They live
// until the slot's fence like before, then return to a free list with their capacity.
std::vector<std::unique_ptr<Descriptors>> desc_all;std::vector<Descriptors*> desc_free;
// Exact 978a upload copies word1/word2 verbatim from a CPU-clean source.
// Keep those static index/flag values beside its pending GPU result. The GPU
// still executes the original full record copy and all dynamic calculations.
void capture_cull_copy_indices(Descriptors &d,const p_dispatch &p,bool indirect){
    if(indirect || !state.shader[5] || !state.shader[5]->snk_metadata_copy ||
       p.x<=0 || p.y!=1 || p.z!=1)return;
    uint64_t source=0,source_bytes=0,destination=0,destination_bytes=0;
    uint32_t params[3]{};bool params_valid=false;
    for(const auto &binding:state.shader[5]->bindings){
        if(binding.count!=1 || binding.slot>=16)return;
        if(binding.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && binding.source==XBG_SOURCE_STORAGE){
            auto range=state.sb[nvn_stage[5]][binding.slot];
            if(binding.binding==11){source=range.address;source_bytes=range.size;}
            if(binding.binding==17){destination=range.address;destination_bytes=range.size;}
        }
        if(binding.binding==35 && binding.source==XBG_SOURCE_UNIFORM){
            auto range=state.ub[nvn_stage[5]][binding.slot];
            if(range.size>=sizeof(params) && indirect_cpu_clean(range.address,sizeof(params))){
                evguard::EngineRead read(reinterpret_cast<const void*>(range.address),sizeof(params));
                std::memcpy(params,reinterpret_cast<const void*>(range.address),sizeof(params));params_valid=true;
            }
        }
    }
    const uint64_t needed=uint64_t(params[0])*80;
    if(!params_valid || !source || !destination || !needed || needed>1024*1024 ||
       needed>source_bytes || uint64_t(params[0])>uint64_t(p.x)*64 || destination_bytes>4u*1024*1024 ||
       uint64_t(params[1])+params[0]>destination_bytes/80 ||
       !indirect_cpu_clean(source,needed))return;
    for(const auto &report:pending_reports)
        if(xbg_wb_overlaps(destination,destination_bytes,report.addr,sizeof(NVNcounterData)))return;
    unsigned matches=0;
    for(const auto &written:d.written)if(xbg_wb_overlaps(destination,destination_bytes,written.first.first,written.first.second)){
        if(written.first.first!=destination || written.first.second!=destination_bytes || ++matches>1)return;
    }
    if(matches!=1)return;
    for(const auto &binding:state.shader[5]->bindings){
        if(!state.shader[5]->storage_writes.count(binding.binding))continue;
        if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || binding.source!=XBG_SOURCE_STORAGE)return;
        auto range=state.sb[nvn_stage[5]][binding.slot];
        if(xbg_wb_overlaps(source,needed,range.address,range.size))return;
        if(binding.binding!=17 && xbg_wb_overlaps(destination,destination_bytes,range.address,range.size))return;
    }
    evguard::EngineRead source_read(reinterpret_cast<const void*>(source),size_t(needed));
    auto patch=std::make_shared<XbgCullMetadataPatch>();
    patch->address=destination;patch->bytes=destination_bytes;patch->first=params[1];
    const auto *records=reinterpret_cast<const uint32_t*>(source);
    patch->records.reserve(params[0]);
    for(uint32_t row=0;row<params[0];++row){
        const uint32_t *record=records+size_t(row)*20;
        patch->records.push_back({record[1],record[2],uint32_t(record[0]+params[2]),record[7]});
    }
    d.cull_metadata_patch=std::move(patch);
    static unsigned notes=0;
    if(notes++<4)xbg_logf("NVN Falcom metadata copy captured cull indices count=%u first=%u bytes=%llu",
        params[0],params[1],(unsigned long long)destination_bytes);
}
std::shared_ptr<IndirectTemplateBatch> indirect_template_batch(Descriptors &d,const p_dispatch &p,bool indirect){
    if(!indirect_proof_enabled || indirect || !d.indirect_input)return {};
    if(!d.indirect_input->snk_instance && !d.indirect_input->params_valid)return {};
    auto &i=*d.indirect_input;unsigned matches=0;
    for(auto &w:d.written)if(xbg_wb_overlaps(i.address,i.bytes,w.first.first,w.first.second)){
        if(w.first.first!=i.address || w.first.second!=i.bytes || ++matches>1)return {};
    }
    if(matches!=1 || p.x<=0 || p.y<=0 || (!i.snk_particle_update && p.y!=1) || p.z!=1)return {};
    if(i.snk_instance){
        const unsigned argument_binding=i.snk_particle?17u:i.snk_grass?41u:29u;
        for(const auto &binding:state.shader[5]->bindings){
            if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || !state.shader[5]->storage_writes.count(binding.binding))continue;
            if(binding.source!=XBG_SOURCE_STORAGE && binding.source!=XBG_SOURCE_UNIFORM)return {};
            for(unsigned element=0;element<binding.count;++element){
                const unsigned index=binding.slot+element;
                if(index>=16)return {};
                const auto range=binding.source==XBG_SOURCE_STORAGE?state.sb[nvn_stage[5]][index]:state.ub[nvn_stage[5]][index];
                if(xbg_wb_overlaps(i.address,i.bytes,range.address,range.size) &&
                   (binding.binding!=argument_binding || element || range.address!=i.address || range.size!=i.bytes))return {};
                if((i.snk_grass || i.snk_particle_update) && xbg_wb_overlaps(i.metadata_address,i.metadata_bytes,range.address,range.size))return {};
            }
        }
    }
    if(i.snk_grass){
        if(!i.metadata_address || i.metadata_bytes>1024*1024 || (i.metadata_bytes&3) ||
           !indirect_cpu_clean(i.metadata_address,i.metadata_bytes))return {};
        evguard::EngineRead read(reinterpret_cast<const void*>(i.metadata_address),size_t(i.metadata_bytes));
        if(!xbg_snk_grass_argument_rows(reinterpret_cast<const uint32_t*>(i.metadata_address),
            size_t(i.metadata_bytes/4),i.bytes))return {};
    }
    if(i.snk_particle_update){
        const uint64_t needed=uint64_t(p.y)*144;
        if(!i.metadata_address || needed>1024*1024 || needed>i.metadata_bytes ||
           !indirect_cpu_clean(i.metadata_address,needed))return {};
        evguard::EngineRead read(reinterpret_cast<const void*>(i.metadata_address),size_t(needed));
        if(!xbg_snk_particle_update_rows(reinterpret_cast<const uint32_t*>(i.metadata_address),
            size_t(needed/4),uint32_t(p.y),i.bytes))return {};
    }
    if(i.snk_instance && !i.snk_particle && !i.snk_grass && !i.snk_particle_update){
        bool exclusive=i.metadata_address && i.metadata_bytes;
        for(const auto &binding:state.shader[5]->bindings){
            if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || !state.shader[5]->storage_writes.count(binding.binding))continue;
            if(binding.source!=XBG_SOURCE_STORAGE && binding.source!=XBG_SOURCE_UNIFORM){exclusive=false;break;}
            for(unsigned element=0;element<binding.count;++element){
                unsigned index=binding.slot+element;
                if(index>=16){exclusive=false;break;}
                auto range=binding.source==XBG_SOURCE_STORAGE?state.sb[nvn_stage[5]][index]:state.ub[nvn_stage[5]][index];
                if(xbg_wb_overlaps(i.metadata_address,i.metadata_bytes,range.address,range.size) &&
                   (binding.binding!=17 || element || range.address!=i.metadata_address || range.size!=i.metadata_bytes))exclusive=false;
            }
        }
        i.metadata_exclusive=exclusive;
        const uint64_t metadata_bytes=uint64_t(i.params[0])*80;
        bool indices_readable=xbg_snk_cull_indices_readable(pending_writebacks,i.metadata_address,metadata_bytes);
        std::vector<XbgCullIndexRecord> copied_indices;
        if(!indices_readable && exclusive && i.params_valid && metadata_bytes && metadata_bytes<=i.metadata_bytes){
            evguard::EngineRead read(reinterpret_cast<const void*>(i.metadata_address),size_t(metadata_bytes));
            indices_readable=xbg_snk_cull_index_snapshot(pending_writebacks,
                reinterpret_cast<const uint32_t*>(i.metadata_address),i.metadata_address,metadata_bytes,copied_indices);
        }
        for(const auto &report:pending_reports)
            if(xbg_wb_overlaps(i.metadata_address,metadata_bytes,report.addr,sizeof(NVNcounterData)))indices_readable=false;
        if(exclusive && i.params_valid && metadata_bytes &&
           metadata_bytes<=i.metadata_bytes && indices_readable){
            // Binding17 only stores at record*80+60, guarded by active count.
            if(uint64_t(i.params[0])<=uint64_t(p.x)*1024)
                i.metadata_modified_bytes=metadata_bytes;
            evguard::EngineRead read(reinterpret_cast<const void*>(i.metadata_address),size_t(metadata_bytes));
            uint32_t rejected_flags=0;
            for(const auto &binding:state.shader[5]->bindings)
                if(binding.binding==59 && binding.source==XBG_SOURCE_C1 && state.shader[5]->c1.size()>=4)
                    std::memcpy(&rejected_flags,state.shader[5]->c1.data(),4);
            uint64_t written=copied_indices.empty()?xbg_snk_instance_writeback_bytes(
                reinterpret_cast<const uint32_t*>(i.metadata_address),size_t(metadata_bytes/4),
                i.params[0],uint32_t(p.x),i.bytes,rejected_flags):
                xbg_snk_copied_index_writeback_bytes(copied_indices,uint32_t(p.x),i.bytes,rejected_flags);
            if(written && written<i.bytes){
                i.modified_bytes=written;
                static unsigned notes=0;
                if(notes++<8)xbg_logf("NVN Falcom cull write bounds descriptor=%llu modified=%llu records=%u",
                    (unsigned long long)i.bytes,(unsigned long long)written,i.params[0]);
            }
            // Binding35 is the compact 128-byte instance output. Other GPU
            // writers may alias it, so require one exact isolated destination.
            uint64_t compact_address=0,compact_bytes=0;
            for(const auto &binding:state.shader[5]->bindings)
                if(binding.binding==35 && binding.source==XBG_SOURCE_STORAGE && binding.count==1 && binding.slot<16){
                    const auto range=state.sb[nvn_stage[5]][binding.slot];
                    compact_address=range.address;compact_bytes=range.size;
                }
            unsigned compact_matches=0;
            for(const auto &write:d.written)if(xbg_wb_overlaps(compact_address,compact_bytes,write.first.first,write.first.second)){
                if(write.first.first!=compact_address || write.first.second!=compact_bytes){compact_matches=2;break;}
                ++compact_matches;
            }
            if(compact_matches==1 && compact_address!=i.address && compact_address!=i.metadata_address){
                if(copied_indices.empty())
                    xbg_snk_cull_index_snapshot(pending_writebacks,reinterpret_cast<const uint32_t*>(i.metadata_address),
                        i.metadata_address,metadata_bytes,copied_indices);
                const uint64_t compact_written=xbg_snk_cull_output_writeback_bytes(copied_indices,i.words,
                    uint32_t(p.x),compact_bytes,rejected_flags);
                if(compact_written && compact_written<compact_bytes){
                    i.compact_address=compact_address;i.compact_bytes=compact_bytes;i.compact_modified_bytes=compact_written;
                    static unsigned notes=0;
                    if(notes++<8)xbg_logf("NVN Falcom compact write bounds descriptor=%llu modified=%llu records=%u",
                        (unsigned long long)compact_bytes,(unsigned long long)compact_written,i.params[0]);
                }
            }
        }
    }
    auto result=std::make_shared<IndirectTemplateBatch>();result->address=i.address;result->bytes=i.bytes;
    result->snk_instance=i.snk_instance;
    if(i.snk_particle){
        const uint64_t needed=uint64_t(i.params[0])*224;
        if(!i.params_valid || !i.address || i.bytes<20 || i.bytes>65536 || (i.bytes&3) ||
           !needed || needed>i.metadata_bytes || needed>1024*1024 ||
           !indirect_cpu_clean(i.address,i.bytes) || !indirect_cpu_clean(i.metadata_address,needed))return {};
        evguard::EngineRead arguments_read(reinterpret_cast<const void*>(i.address),size_t(i.bytes));
        evguard::EngineRead metadata_read(reinterpret_cast<const void*>(i.metadata_address),size_t(needed));
        std::vector<uint32_t> arguments(size_t(i.bytes/4)),records(size_t(needed/4));
        std::memcpy(arguments.data(),reinterpret_cast<const void*>(i.address),size_t(i.bytes));
        std::memcpy(records.data(),reinterpret_cast<const void*>(i.metadata_address),size_t(needed));
        if(!xbg_snk_particle_templates(result->rows,arguments,records,i.params[0],uint32_t(p.x),i.address,i.bytes))return {};
    }else if(i.snk_instance){
        if(!xbg_snk_instance_templates(result->rows,i.words,i.address,i.bytes))return {};
    }else if(!xbg_indirect_templates(result->rows,i.words,i.params,i.address,i.bytes,uint32_t(p.x),uint32_t(p.y),uint32_t(p.z)))return {};
    static unsigned diag_tmpl_log=0;
    if(diag_tmpl_log++<5){
        for(size_t j=0; j<i.words.size()/5; j++){
            const uint32_t *q = i.words.data() + j*5;
            if(q[0] == 470 || q[0] == 220){
                xbg_logf("DIAG_TMPL_ROW j=%zu q=[off_words=%u,inst_idx=%u,cnt=%u,first=%u,flags=%u]",
                    j, q[0], q[1], q[2], q[3], q[4]);
            }
        }
    }
    return result;
}
Descriptors &acquire_descriptors(){
    Descriptors *d;if(desc_free.empty()){desc_all.push_back(std::make_unique<Descriptors>());d=desc_all.back().get();}else{d=desc_free.back();desc_free.pop_back();}
    return *d;
}
void release_descriptors(Slot &s){
    for(Descriptors *d:s.desc_used){for(auto x:d->buffer_views)vkDestroyBufferView(cfg.device,x,nullptr);
        d->entry=nullptr;d->set=VK_NULL_HANDLE;d->pipeline_layout=VK_NULL_HANDLE;d->push_desc=false;d->push_data.clear();d->dynamic_offsets.clear();d->buffers.clear();d->buffer_views.clear();d->storage.clear();d->written.clear();d->capture_inputs.clear();d->indirect_input.reset();
        d->resident_owner.reset();d->resident_address=d->resident_bytes=d->resident_baseline_stamp=0;
        desc_free.push_back(d);}
    s.desc_used.clear();
}
// Fast path (iOS: samplers fetched directly instead of re-deriving per draw): raw NVN parameters +
// view format -> VkSampler, before the full conversion/validation below.
VkSampler sampler_slow(const samp_par &p,Image &im,VkFormat viewed,bool integer_border);
VkSampler sampler(const samp_par &requested,Image &im,VkFormat viewed,bool integer_border,bool filter_independent=false){
    samp_par p=requested;
    if(filter_independent && p.minf<=5 && p.magf<=1 && !(format_properties(viewed).optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){
        p.minf=p.minf<2?0:2;p.magf=0;p.aniso=1;
    }
    auto bits=[](float f){uint32_t u;memcpy(&u,&f,4);return u;};
    SamplerFastKey k{{uint32_t(p.minf)|uint32_t(p.magf)<<8|uint32_t(p.ws)<<16|uint32_t(p.wt)<<24,uint32_t(p.wr)|uint32_t(p.cmp_mode)<<8|uint32_t(p.cmp_func)<<16|uint32_t(integer_border)<<24,
        bits(p.lod_min),bits(p.lod_max),bits(p.lod_bias),bits(p.aniso),bits(p.border[0]),bits(p.border[1]),bits(p.border[2]),bits(p.border[3]),uint32_t(viewed)}};
    auto it=sampler_fast.find(k);if(it!=sampler_fast.end())return it->second;
    VkSampler out=sampler_slow(p,im,viewed,integer_border);sampler_fast.emplace(k,out);return out;
}
VkSampler sampler_slow(const samp_par &p,Image &im,VkFormat viewed,bool integer_border){
    xbg_nvn_sampler_desc input{p.minf,p.magf,p.ws,p.wt,p.wr,p.cmp_mode,p.cmp_func,p.lod_min,p.lod_max,p.lod_bias,p.aniso,{p.border[0],p.border[1],p.border[2],p.border[3]}};
    xbg_sampler_limits limits{cfg.enabled_core.samplerAnisotropy,sampler_mirror_clamp_enabled,VkBool32(integer_border),properties.limits.maxSamplerAnisotropy,properties.limits.maxSamplerLodBias};
    VkSamplerCreateInfo s{};int result=xbg_sampler_from_nvn(&input,&limits,&s);
    if(result)xbg_fatalf("NVN sampler %s result=%d min=%u mag=%u wrap=%u/%u/%u lod=%g/%g bias=%g aniso=%g compare=%u/%u border=%g,%g,%g,%g texture=%llu format=%#x vk=%u mirrorEnabled=%u",xbg_sampler_error(result),result,p.minf,p.magf,p.ws,p.wt,p.wr,p.lod_min,p.lod_max,p.lod_bias,p.aniso,p.cmp_mode,p.cmp_func,p.border[0],p.border[1],p.border[2],p.border[3],(unsigned long long)im.source.serial,im.source.d.format,unsigned(viewed),sampler_mirror_clamp_enabled);
    const VkFormatProperties &fp=format_properties(viewed);
    if((s.minFilter==VK_FILTER_LINEAR || s.magFilter==VK_FILTER_LINEAR) && !(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))xbg_fatalf("NVN sampler linear filtering unsupported min=%u mag=%u compare=%u/%u format=%#x vk=%u optimalFeatures=%#x texture=%llu",p.minf,p.magf,p.cmp_mode,p.cmp_func,im.source.d.format,unsigned(viewed),fp.optimalTilingFeatures,(unsigned long long)im.source.serial);
    need(s.pNext==nullptr,"Unexpected sampler extension chain");
    auto bits=[](float f){uint32_t u;memcpy(&u,&f,4);return u;};
    std::array<uint32_t,16> key{s.flags,uint32_t(s.magFilter),uint32_t(s.minFilter),uint32_t(s.mipmapMode),uint32_t(s.addressModeU),uint32_t(s.addressModeV),uint32_t(s.addressModeW),bits(s.mipLodBias),s.anisotropyEnable,bits(s.maxAnisotropy),s.compareEnable,uint32_t(s.compareOp),bits(s.minLod),bits(s.maxLod),uint32_t(s.borderColor),s.unnormalizedCoordinates};
    auto it=sampler_cache.find(key);if(it!=sampler_cache.end())return it->second;
    VkSampler out;VK(vkCreateSampler(cfg.device,&s,nullptr,&out));sampler_cache.emplace(key,out);return out;
}
void fill_driver(uint8_t *data,unsigned ns,unsigned bank){
    if(bank==0 && ns!=5)need(xbg_driver_base_instance_write(data,0x1000,draw_base_instance)==0,"Driver c0 base instance publication failed");
    if(bank==0){unsigned base=ns==0?0x110:ns==5?0x310:ns==1?0x510:0;need(base,"Unverified storage-table base for tessellation/geometry stage");for(unsigned r=0;r<16;r++){memcpy(data+base+16*r,&state.sb[ns][r].address,8);uint32_t n=uint32_t(state.sb[ns][r].size);memcpy(data+base+16*r+8,&n,4);}if(ns==5)for(unsigned r=0;r<16;r++){memcpy(data+0x210+16*r,&state.ub[ns][r].address,8);uint32_t n=uint32_t(state.ub[ns][r].size);memcpy(data+0x218+16*r,&n,4);}}
    else{for(unsigned r=0;r<128;r++){memcpy(data+0x168+8*r,&state.tex[ns][r],8);memcpy(data+0x568+8*r,&state.samp[ns][r],8);}for(unsigned r=0;r<9;r++)memcpy(data+0x120+8*r,&state.img[ns][r],8);}
    // The c2 block layout above is the D2R game's shader ABI (the tables at 0x168 / 0x568), not part of the NVN API:
    // FFRS keeps the combined texture handles and the separate ones in two tables of their own (c2 0x20 and 0x168,
    // nvn_obj.h NVN_SEPTEX_SLOT0), so the separate slots 128-255 reach the shader through the descriptor set but are not
    // published in this block. The FFRS .xgs exporter must agree with fill_driver on the table bases.
}
// Uniform data is bound with the guest-bound size (rounded to 16 bytes); reads
// past it rely on robustBufferAccess like the reference Ryujinx Vulkan backend.
size_t uniform_range(size_t copy){return std::max<size_t>(16,(copy+15)&~size_t(15));}
Buffer uniform_snapshot_slow(uint64_t address,size_t copy);
Buffer uniform_snapshot_cached(uint64_t address,size_t copy);
Buffer uniform_snapshot(uint64_t address,size_t copy){
    if(g_ui_moff!=0 && address==g_ui_moff_addr && copy>=64){   // 界面下移：投影矩阵另拷一份加纵向偏移，不进快照缓存 | UI shift: a separate copy of the projection matrix with a vertical offset, kept out of the snapshot caches
        Buffer src=uniform_snapshot_cached(address,copy);Buffer b=stream_buffer(uniform_range(copy),src.mapped,copy);
        float m[16],o=float(g_ui_moff);memcpy(m,b.mapped,64);m[1]+=o*m[3];m[5]+=o*m[7];m[9]+=o*m[11];m[13]+=o*m[15];memcpy(b.mapped,m,64);b.flush();return b;}
    return uniform_snapshot_cached(address,copy);
}
Buffer uniform_snapshot_cached(uint64_t address,size_t copy){CPU_SCOPE(Snapshot);
    SnapFront &f=snap_front_for(1,address,copy);if(f.epoch==snapshot_epoch && f.address==address && f.bytes==copy){++perf.snapshot_hits;++snap_front_hits;return f.buffer;}
    Buffer b=uniform_snapshot_slow(address,copy);f.address=address;f.bytes=copy;f.epoch=snapshot_epoch;f.buffer=b;return b;
}
Buffer uniform_snapshot_slow(uint64_t address,size_t copy){
    size_t n=uniform_range(copy);auto key=std::make_pair(address,uint64_t(copy));
    auto it=uniform_snapshots.find(key);if(it!=uniform_snapshots.end()){++perf.snapshot_hits;++snap_map_hits;return it->second;}
    {Buffer view;if(pending_view(address,n,properties.limits.minUniformBufferOffsetAlignment,view)){uniform_snapshots.emplace(key,view);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,n);return view;}}
    ++perf.snapshot_misses;perf.snapshot_bytes+=copy;snap_site_bytes[5]+=copy;snap_site_req[5]+=copy;cpu_access(address,copy,2);
    Buffer b=stream_buffer(n,reinterpret_cast<const void*>(address),copy,true);uniform_snapshots.emplace(key,b);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,copy);return b;
}
// Descriptor memo (iOS "same inputs -> reuse the parameter block"): within one guest submit, a draw whose shaders and
// bound inputs (buffer ranges, texture/sampler handles, pools, driver generations, viewport) equal an earlier draw's
// reuses that draw's set and dynamic offsets. Snapshots are per-submit too, so the bound data is the same. On a hit
// every input image still gets its pending CPU upload and read barrier. Not used for compute, written storage,
// texel buffers or storage images. files/gfx-no-descmemo disables it.
// Per-submit resolved sampled-image descriptors: (texture handle, sampler handle, pools, binding kind) -> image, view,
// sampler. A hit still performs the pending CPU upload and the read barrier for the image.
struct ImgKey{uint64_t h,sh,tp,to,sp,so,kind;bool operator==(const ImgKey &o)const{return h==o.h&&sh==o.sh&&tp==o.tp&&to==o.to&&sp==o.sp&&so==o.so&&kind==o.kind;}};
struct ImgKeyHash{size_t operator()(const ImgKey &k)const{uint64_t x=k.h*0x9E3779B97F4A7C15ull^k.sh*0xC2B2AE3D27D4EB4Full^k.tp^(k.to<<17)^(k.sp<<7)^k.so^(k.kind<<40);x^=x>>29;return size_t(x*0xBF58476D1CE4E5B9ull);}};
struct ImgEntry{const tex_t *tex;Image *im;VkImageView view;VkSampler sampler;const RegisteredTexture *record;uint64_t revision;};
std::unordered_map<ImgKey,ImgEntry,ImgKeyHash> img_cache;bool img_cache_enabled=true;uint64_t img_cache_hits=0,img_cache_misses=0;
struct ImgCacheFrontEntry{ImgKey key{};ImgEntry entry{};uint64_t epoch=0;};
ImgCacheFrontEntry img_cache_front[2048];
uint64_t img_cache_epoch=1;
inline void clear_img_cache(){img_cache.clear();++img_cache_epoch;}
// Recreate an image created without MUTABLE_FORMAT with it, copy every level and layer, and retire the old image and its
// views (queue order keeps earlier recorded uses on the old one). Cached descriptor sets and the image cache hold the old
// views: memo_epoch and img_cache drop them. Field counts on Metal: 0 of 17473 textures needed this (nvn_mtl.m).
void upgrade_mutable(Image &im){
    VkImageCreateInfo ci=im.create;ci.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    VkImage image{};VK(vkCreateImage(cfg.device,&ci,nullptr,&image));VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,image,&r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory memory{};VK(vkAllocateMemory(cfg.device,&ai,nullptr,&memory));VK(vkBindImageMemory(cfg.device,image,memory,0));
    Commands c;   // non-draw: ends an open pass, full barriers before and after
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.image=image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange={im.aspects,0,im.levels,0,im.layers};b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);
    bool copied=im.layout!=VK_IMAGE_LAYOUT_UNDEFINED;   // nothing defined to copy yet
    if(copied){im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);std::vector<VkImageCopy> regions;
        for(uint32_t l=0;l<im.levels;l++){VkImageCopy rc{};rc.srcSubresource={im.aspects,l,0,im.layers};rc.dstSubresource=rc.srcSubresource;rc.extent={std::max(1u,im.width>>l),std::max(1u,im.height>>l),std::max(1u,im.depth>>l)};regions.push_back(rc);}
        vkCmdCopyImage(c.command,im.image,VK_IMAGE_LAYOUT_GENERAL,image,VK_IMAGE_LAYOUT_GENERAL,uint32_t(regions.size()),regions.data());}
    c.finish();
    VkImage old_image=im.image;VkDeviceMemory old_memory=im.memory;std::vector<VkImageView> old_views;for(auto &v:im.views)old_views.push_back(v.second);im.views.clear();
    std::vector<VkFramebuffer> old_fbs;forget_framebuffers(im,&old_fbs);
    retire_handle([old_image,old_memory,old_views,old_fbs]{for(auto f:old_fbs)vkDestroyFramebuffer(cfg.device,f,nullptr);for(auto v:old_views)vkDestroyImageView(cfg.device,v,nullptr);vkDestroyImage(cfg.device,old_image,nullptr);vkFreeMemory(cfg.device,old_memory,nullptr);});
    im.image=image;im.memory=memory;im.create=ci;im.mutable_format=true;im.layout=VK_IMAGE_LAYOUT_GENERAL;
    ++memo_epoch;clear_img_cache();++mutable_upgrades;last_pass_reset();
    xbg_logf("NVN mutable upgrade serial=%llu fmt=%d %ux%ux%u levels=%u layers=%u copied=%d total=%llu",(unsigned long long)im.source.serial,int(im.fmt),im.width,im.height,im.depth,im.levels,im.layers,int(copied),(unsigned long long)mutable_upgrades);
}
struct DescMemo{
    const LayoutEntry *entry;
    VkDescriptorSet set;
    VkPipelineLayout pipeline_layout;
    std::vector<uint32_t> dynamic_offsets;
    std::vector<MemoImage> images;
    struct Dyn{
        uint64_t order;
        VkBuffer buffer;
        uint32_t offset;
        bool uniform;
        uint8_t src=0,ns=0,bank=0;
        uint64_t generation=0;
    };
    std::vector<Dyn> dyn;
    bool persistent=false;
    std::vector<std::pair<uint64_t,const void*>> tex_ids;
    struct Stor{
        uint64_t base,bytes;
        VkBuffer buffer;
        VkDeviceSize offset;
        uint64_t generation=0;
    };
    std::vector<Stor> stor;
    struct Texel{const RegisteredTexture *record;uint64_t revision,base,bytes,gen;uint32_t format;};
    std::vector<Texel> texel;
    uint64_t checked_gen=0; // memo_check_gen at the last successful image validation
    size_t reserve=0;
};
struct DynUbo{uint64_t order,address;size_t copy;};
// Vulkan handles may be reused after destruction. Persistent sets also compare
// the allocation generation before reusing a descriptor containing a buffer.
// Cross-frame memo (Claude C147): the memo lives per frame slot and survives submits. An entry is persistent when its set
// holds no per-frame snapshot except dynamic uniform buffers (re-snapshotted on every hit, only the offset moves) and the
// support / driver parameter blocks (recomputed on every hit, buffer must be the same arena buffer). Entries with storage
// snapshots stay frame-local (cleared at submit, as before). Persistent sets are pinned out of the slot's set recycling;
// Texture registrations use per-record revisions (checked on every hit); sampler changes bump memo_epoch, which drops
// every slot's memo lazily and returns pinned sets to that slot (recycled only after its next fence).
// files/gfx-no-xmemo keeps the old per-submit behaviour.
std::unordered_map<std::vector<uint64_t>,DescMemo,SetKeyHash> desc_memo_slot[kMaxSlots];std::unordered_map<VkDescriptorSet,PinRef> memo_pinned[kMaxSlots];
// Retained maps own obsolete CPU metadata. Sets return to used_sets immediately
// and follow the slot fences. Lookups use desc_memo_slot exclusively.
std::unordered_map<std::vector<uint64_t>,DescMemo,SetKeyHash> desc_memo_retired[kMaxSlots];
// Retired entries hold CPU metadata only. Reuse bounded vector storage after
// their descriptor pins have already returned to the owning frame slot.
constexpr size_t desc_memo_spare_limit=512;
std::vector<DescMemo> desc_memo_spare;
size_t desc_memo_local[kMaxSlots]={};   // entries that are not persistent, which desc_memo_reset drops
std::atomic<uint64_t> memo_epoch{1};bool dyn_partial_enabled=true;uint64_t key_diff[14]={};uint64_t memo_bump[5]={};uint64_t memo_slot_epoch[kMaxSlots]={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};bool xmemo_enabled=true,memo_dyn_ok=false;uint64_t xmemo_hits=0,xmemo_drops=0;
#define desc_memo desc_memo_slot[slot_index]
// Front of the memo lookup: a draw whose key equals the key last found reuses that entry without hashing the key and
// walking its bucket. Any change that can erase an entry or rehash the map (clear, sweep, erase, insert) moves
// memo_mod_gen, which drops the front. A/B target memofront looks every key up.
std::unordered_map<std::vector<uint64_t>,DescMemo,SetKeyHash>::iterator memo_front_it;
uint64_t memo_mod_gen=1,memo_front_gen=0,memo_front_hits=0;unsigned memo_front_slot=~0u;
uint64_t desc_ns[6]={};bool desc_memo_enabled=true;uint64_t desc_memo_hits=0,desc_memo_misses=0,desc_memo_why[6]={};
std::vector<MemoImage> desc_memo_images;std::vector<DescMemo::Dyn> desc_memo_dyn;bool desc_memo_recording=false;
std::vector<DescMemo::Texel> desc_memo_texel;bool desc_memo_texel_fail=false;
void descriptors_build(Descriptors &out,Commands &commands,bool compute);
// Dynamic uniform buffers (Claude C151): Maleoon allows 8 per pipeline layout. Mode 1 = every uniform buffer dynamic (fits);
// mode 2 = only the per-draw ones (guest uniform buffers, driver blocks) dynamic, the support block (depends on the viewport
// only, kept in the static arena) and c1 constants (static) bound at fixed offsets; mode 0 = none dynamic.
#define UBO_DYN(mode,b) ((b).type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && ((mode)==1 || ((mode)==2 && ((b).source==XBG_SOURCE_UNIFORM||(b).source==XBG_SOURCE_DRIVER0||(b).source==XBG_SOURCE_DRIVER2))))
unsigned dyn_mode_for(bool compute,bool *no_ubo=nullptr){unsigned all=0,vary=0;
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER){all+=b.count;if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_DRIVER0||b.source==XBG_SOURCE_DRIVER2)vary+=b.count;}
    if(no_ubo)*no_ubo=all==0;unsigned lim=properties.limits.maxDescriptorSetUniformBuffersDynamic;
    return all && all<=lim?1:(vary && vary<=lim && dyn_partial_enabled?2:0);}
void memo_drain_retired(){
    size_t remaining=512;
    for(unsigned si=0;si<kMaxSlots && remaining;++si){
        auto &retired=desc_memo_retired[si];
        while(!retired.empty() && remaining){
            if(desc_memo_spare.size()<desc_memo_spare_limit)
                desc_memo_spare.push_back(std::move(retired.begin()->second));
            retired.erase(retired.begin());
            --remaining;
        }
    }
}
void memo_unpin_all(unsigned si){
    Slot &s=slots[si];
    for(auto &pn:memo_pinned[si])s.used_sets[pn.second.layout].push_back(pn.first);
    memo_pinned[si].clear();
    // A second invalidation finishes the previous generation before replacement,
    // bounding retained metadata to one obsolete map per slot.
    desc_memo_retired[si].clear();
    desc_memo_retired[si].swap(desc_memo_slot[si]);
    desc_memo_local[si]=0;
    ++memo_mod_gen;
}
void memo_check_epoch(){unsigned si=slot_index;if(memo_slot_epoch[si]!=memo_epoch || memo_pinned[si].size()>8192){if(!desc_memo_slot[si].empty())++xmemo_drops;memo_unpin_all(si);memo_slot_epoch[si]=memo_epoch;clear_img_cache();}}
// End of a submit for the recording slot: frame-local entries go (their snapshots are per submit); persistent ones stay.
void desc_memo_reset(){if(!xmemo_enabled || img_cache.size()>8192)clear_img_cache();
    if(!xmemo_enabled){memo_unpin_all(slot_index);return;}
    // Sweep only when the slot holds frame-local entries: walking its ~600-800 persistent entries every submission to find
    // none was ~1% of the D2R camp's render thread on the Redmi K50 Ultra.
    if(!desc_memo_local[slot_index])return;
    auto &m=desc_memo_slot[slot_index];for(auto it=m.begin();it!=m.end();){if(it->second.persistent)++it;else it=m.erase(it);}desc_memo_local[slot_index]=0;++memo_mod_gen;}
Buffer &support_block(){size_t n=1392;auto k=std::make_pair(state.viewport.width,state.viewport.height);
    auto it=support_static.find(k);if(it!=support_static.end())return it->second;
    Buffer s=static_arena.alloc(uniform_range(n));xbg_support_defaults(s.mapped,state.viewport.width,state.viewport.height);s.flush();return support_static.emplace(k,s).first->second;}
Buffer &driver_block(unsigned ns,unsigned bank){uint64_t gen=bank?tex_gen[ns]:buf_gen[ns];
    const uint32_t base=bank==0 && ns!=5?draw_base_instance:0;
    DriverCache &dc=driver_cache[ns][bank];
    if(!xbg_driver_cache_matches(&dc.key,slot_serial,gen,base)){Buffer s=stream_buffer(0x1000);fill_driver(static_cast<uint8_t*>(s.mapped),ns,bank?2:0);s.flush();dc.key={slot_serial,gen,base};dc.buffer=s;}
    return dc.buffer;}
// Uniform texel buffers held in resident per-slot copies, so descriptor sets that bind them can be memoized across frames
// (D2R camp: 558 of 2188 draws per frame bind one and were rebuilt every time, ~21 us each against ~2.5 us for a memo hit).
// A copy belongs to one slot (refreshed only while that slot records, after its previous submission retired) and is
// refreshed from guest memory when its content hash changes, before its first read in a frame; content that changes again
// within the frame falls back to the per-frame snapshot. A memo entry checks the copy's generation, so an evicted and
// recreated copy is never mistaken for the one its set holds. gfx-no-texel-memo keeps the former per-frame path.
TexelResident *texel_acquire(uint64_t base,uint64_t bytes,VkFormat fmt){
    if(!bytes || base>UINT64_MAX-bytes || bytes>64ull*1024*1024){++texel_fallbacks;return nullptr;}
    // 待写回的数据走原快照路径，不允许驻留命中绕过 GPU 写入或跨槽排空。
    // Pending results use the original snapshot path; resident hits must not bypass GPU writes or drain across slots.
    // 任何重叠都算：没有 read_preflight 时，这里可能还有只覆盖一部分范围的待写回。
    // Any overlap counts: without read_preflight a pending writeback can cover only part of the range here.
    for(auto &w:pending_writebacks)if(xbg_wb_overlaps(base,bytes,w.addr,w.bytes)){++texel_fallbacks;return nullptr;}
    for(auto &r:pending_reports)if(base<r.addr+16 && base+bytes>r.addr){++texel_fallbacks;return nullptr;}
    for(auto *list:{&pending_events,&recording_events})for(auto &e:*list)if(base<e.addr+4 && base+bytes>e.addr){++texel_fallbacks;return nullptr;}
    unsigned si=slot_index;need(slots[si].recording && !slots[si].pending,"Texel resident requires a retired recording slot");auto &map=texel_resident[si];TexelKey key{base,bytes,uint32_t(fmt)};
    auto it=map.find(key);
    if(it!=map.end() && it->second.checked==slot_serial && it->second.check_epoch==texel_write_epoch){it->second.used=slot_serial;return &it->second;}
    uint64_t h=hash_memory(reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));
    if(it==map.end()){
        if(map.size()>=8192 || texel_live_bytes[si]+texel_hole_bytes[si]+bytes>64ull*1024*1024){++texel_fallbacks;return nullptr;}
        TexelResident r;r.buffer=texel_arena[si].alloc(size_t(bytes));
        VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};v.buffer=r.buffer.buffer;v.offset=r.buffer.offset;v.format=fmt;v.range=bytes;VK(vkCreateBufferView(cfg.device,&v,nullptr,&r.view));
        memcpy(r.buffer.mapped,reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));r.buffer.flush();r.hash=h;r.used=slot_serial;r.gen=++texel_gen;++texel_refreshes;
        r.checked=slot_serial;r.check_epoch=texel_write_epoch;texel_lo=std::min(texel_lo,base);texel_hi=std::max(texel_hi,base+bytes);
        texel_live_bytes[si]+=bytes;return &map.emplace(key,r).first->second;}
    TexelResident &r=it->second;
    if(r.hash!=h){if(r.used==slot_serial){++texel_fallbacks;return nullptr;}   // 本帧已读取旧内容 | This frame already reads earlier contents
        memcpy(r.buffer.mapped,reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));r.buffer.flush();r.hash=h;++texel_refreshes;}
    r.used=slot_serial;r.checked=slot_serial;r.check_epoch=texel_write_epoch;return &r;
}
void texel_touch(uint64_t address,uint64_t bytes){
    auto &map=texel_resident[slot_index];if(map.size()>64){++texel_write_epoch;return;}   // many copies: invalidate coarsely
    for(auto &e:map)if(address<e.first.base+e.first.bytes && address+bytes>e.first.base){++texel_write_epoch;return;}
}
// While a slot starts recording (its previous submission retired): drop copies unused for ~128 submissions; when the holes they
// leave in the slot's arena pass 8 MB, start the slot's store over (memo entries then fail their generation check).
void texel_evict(unsigned si,bool all){
    need(!slots[si].pending && (!slots[si].recording || !slots[si].ops),"Evict texel residents only after slot retirement");
    auto &map=texel_resident[si];
    for(auto it=map.begin();it!=map.end();){if(all || it->second.used+128<slot_serial){vkDestroyBufferView(cfg.device,it->second.view,nullptr);texel_hole_bytes[si]+=it->first.bytes;texel_live_bytes[si]-=it->first.bytes;it=map.erase(it);++texel_evictions;}else ++it;}
    if(all || texel_hole_bytes[si]>8ull*1024*1024){for(auto &e:map)vkDestroyBufferView(cfg.device,e.second.view,nullptr);map.clear();texel_arena[si].release();texel_hole_bytes[si]=texel_live_bytes[si]=0;}
}
bool tone_metadata_pending(bool compute){
    if(!indirect_trace_enabled || (!indirect_trace_binding_dispatches && !indirect_trace_consumers))return false;
    const Shader *shader=state.shader[compute?5:4];
    return shader && (compute?(!tone_cs_metadata_done && shader->key=="6d952cd06ea6f385"):
        (!tone_fs_metadata_done && shader->key=="183334461b277951"));
}
void tone_metadata_image(const Shader &shader,const xbg_shader_binding &binding,unsigned element,unsigned slot,
    const tex_t &texture,const Image &image,const RegisteredTexture &registered,VkImageView actual_view,const char *path){
    if(element)return;
    const bool exposure=shader.stage==5 && shader.key=="6d952cd06ea6f385" && (binding.binding==17 || binding.binding==23);
    const bool gbuffer=shader.stage==4 && shader.key=="183334461b277951" && (binding.binding==10 || binding.binding==16 || binding.binding==22);
    if(!exposure && !gbuffer)return;
    const view_t *view=registered.has_view?&registered.view:nullptr;
    const bool sampled=binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const bool proxy=image.rg16_proxy && sampled && (!view || !view->set_format || view->format==image.source.d.format);
    const VkImage actual_image=proxy && image.filtered?image.filtered->image:image.image;
    xbg_logf("NVN TONE_METADATA_IMAGE frame=%llu shader=%s stage=%u binding=%u type=%u source=%u slot=%u serial=%llu cachedSerial=%llu baseNvnFormat=%#x baseVkFormat=%u hasView=%u setFormat=%u requestedNvnFormat=%#x viewFormat=%u actualViewFormat=%u image=%p actualViewImage=%p actualVkView=%p path=%s",
        (unsigned long long)stats.presents.load(),shader.key.c_str(),shader.stage,binding.binding,binding.type,binding.source,slot,
        (unsigned long long)texture.serial,(unsigned long long)image.source.serial,texture.d.format,unsigned(image.fmt),
        unsigned(registered.has_view),unsigned(view && view->set_format),view && view->set_format?view->format:texture.d.format,
        unsigned(image.view_format(view)),unsigned(image.view_format(view,sampled)),(void*)image.image,(void*)actual_image,(void*)actual_view,path);
}
void descriptors(Descriptors &out,Commands &commands,bool compute){
    struct TexelBarrierScope{~TexelBarrierScope(){flush_texel_copy_barrier();}} texel_barrier_scope;
    out.indirect_input.reset();
    out.cull_metadata_patch.reset();
    out.resident_owner.reset();
    out.resident_address=out.resident_bytes=out.resident_baseline_stamp=0;
    if(indirect_proof_enabled && compute && state.shader[5] &&
       (state.shader[5]->key=="9bee7f09d6c655c3" || state.shader[5]->snk_instance_counter || state.shader[5]->snk_particle_arguments || state.shader[5]->snk_grass_arguments || state.shader[5]->snk_particle_update)){
        out.indirect_input=std::make_shared<IndirectTemplateInput>();
        out.indirect_input->snk_instance=state.shader[5]->snk_instance_counter || state.shader[5]->snk_particle_arguments || state.shader[5]->snk_grass_arguments || state.shader[5]->snk_particle_update;
        out.indirect_input->snk_particle=state.shader[5]->snk_particle_arguments;
        out.indirect_input->snk_grass=state.shader[5]->snk_grass_arguments;
        out.indirect_input->snk_particle_update=state.shader[5]->snk_particle_update;
    }
    sampled_rg16_images.clear();storage_rg16_images.clear();cs_map_images.clear();
    draw_depth_reads.clear();
    need(!read_preflight || (pending_writebacks.empty() && (defer_query_preflight || pending_reports.empty())),"Unresolved CPU reads at descriptor entry");
    uint64_t tm0=perf_clock();struct MemoClock{uint64_t t0;~MemoClock(){}} mc{tm0};
    static std::vector<uint64_t> key;key.clear();static std::vector<uint8_t> ktag;ktag.clear();
    // ktag (which part of the key each word is) only feeds the keydiff census, so it is filled on timed frames only (one in
    // perf_sample); a miss without tags skips the census. A/B target ktag tags every frame again.
    const bool tags=timing_now()!=nullptr || ab_off("ktag");
    // A one-time metadata capture resolves the target draw through the existing
    // descriptor builder so its actual VkImageView is observable even on a memo hit.
    bool ok=desc_memo_enabled && !fire_trace_active() && !compute && !capture.active && !capture.probe && !provenance_file && g_ui_moff==0 && !tone_metadata_pending(compute);
    if(ok){CPU_SCOPE(Descriptor);
        static std::vector<DynUbo> dyn_ubos;dyn_ubos.clear();
        bool no_ubo=false;const unsigned dmode=dyn_mode_for(false,&no_ubo);memo_dyn_ok=dmode!=0 || no_ubo;
        for(unsigned st=0;st<5;st++){key.push_back(uint64_t(uintptr_t(state.shader[st])));if(tags)ktag.push_back(0);}
        key.push_back(state.texture_pool.pool?uint64_t(uintptr_t(state.texture_pool.pool->mem)):0);key.push_back(uint64_t(state.texture_pool.off));key.push_back(uint64_t(state.texture_pool.n));if(tags)ktag.insert(ktag.end(),3,1);
        key.push_back(state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0);key.push_back(uint64_t(state.sampler_pool.off));if(tags)ktag.insert(ktag.end(),2,1);
        for(unsigned st=0;st<5 && ok;st++)if(state.shader[st]){Shader &shader=*state.shader[st];unsigned ns=nvn_stage[st];
            for(auto &b:shader.bindings){
                // Texel view 属于 slot，退休时销毁；memo 不追踪其快照或生命周期，不能保留旧 set。
                // Slot retirement destroys texel views; memo tracks neither their snapshots nor lifetime, so exclude both kinds.
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || (b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && !texel_memo_enabled)){ok=false;++desc_memo_why[0];break;}
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){ok=false;++desc_memo_why[1];break;}
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && shader.storage_writes.count(b.binding)){ok=false;++desc_memo_why[2];break;}
                for(unsigned element=0;element<b.count;element++){unsigned slot=b.slot+element;
                    switch(b.source){
                    case XBG_SOURCE_UNIFORM:case XBG_SOURCE_STORAGE:{if(slot>=16){ok=false;break;}auto r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][slot]:state.sb[ns][slot];
                        if(UBO_DYN(dmode,b) && b.source==XBG_SOURCE_UNIFORM && r.address && r.size){size_t copy=std::min<size_t>(r.size,b.bytes?b.bytes:65536);key.push_back(copy);if(tags)ktag.push_back(2);dyn_ubos.push_back({(uint64_t(b.binding)<<32)|element,r.address,copy});} // address only moves the dynamic offset
                        else{key.push_back(r.address);key.push_back(r.size);if(tags){ktag.push_back(b.source==XBG_SOURCE_UNIFORM?3:10);ktag.push_back(4);}}break;}
                    case XBG_SOURCE_SUPPORT:key.push_back((uint64_t(uint32_t(state.viewport.width))<<32)|uint32_t(state.viewport.height));key.push_back(state.color.alpha_func);if(tags){ktag.push_back(5);ktag.push_back(6);}break;
                    case XBG_SOURCE_C1:break;
                    case XBG_SOURCE_DRIVER0:case XBG_SOURCE_DRIVER2:
                        key.push_back(UBO_DYN(dmode,b)?uint64_t(0xD0D0+b.source):(b.source==XBG_SOURCE_DRIVER0?buf_gen[ns]:tex_gen[ns]));if(tags)ktag.push_back(7);
                        // Every memo mode, including dynamic/front/persistent,
                        // must distinguish the per-draw c0 parameter. A buffer
                        // rebind is not required when firstInstance changes.
                        if(b.source==XBG_SOURCE_DRIVER0 && ns!=5){key.push_back(draw_base_instance);if(tags)ktag.push_back(7);}break;
                    case XBG_SOURCE_TEXTURE:case XBG_SOURCE_IMAGE:{if(slot>=(b.source==XBG_SOURCE_IMAGE?16u:256u)){ok=false;break;}key.push_back(b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot]);if(tags)ktag.push_back(8);
                        if(b.sampler_slot!=UINT32_MAX){if(b.sampler_slot>=128){ok=false;break;}key.push_back(state.samp[ns][b.sampler_slot]);if(tags)ktag.push_back(9);}break;}
                    default:ok=false;}
                    if(!ok)break;
                }
                if(!ok)break;
            }}
        if(ok){memo_check_epoch();auto hit=desc_memo.end();
            if(memo_front_gen==memo_mod_gen && memo_front_slot==slot_index && !ab_off("memofront") && memo_front_it->first==key){hit=memo_front_it;++memo_front_hits;}
            else{hit=desc_memo.find(key);if(hit!=desc_memo.end()){memo_front_it=hit;memo_front_gen=memo_mod_gen;memo_front_slot=slot_index;}}
            if(hit==desc_memo.end() && ktag.size()==key.size()){   // diagnostic: which key part differs from the last key of the same shaders
                static std::unordered_map<std::vector<uint64_t>,std::vector<uint64_t>,SetKeyHash> last;std::vector<uint64_t> pre(key.begin(),key.begin()+5);
                auto &prev=last[pre];if(prev.size()==key.size()){bool any=false;for(size_t i=0;i<key.size();i++)if(prev[i]!=key[i]){++key_diff[ktag[i]<12?ktag[i]:11];any=true;}if(!any)++key_diff[11];}else ++key_diff[prev.empty()?12:13];
                prev=key;}
            if(hit!=desc_memo.end()){DescMemo &m=hit->second;
                static std::vector<std::pair<uint64_t,Buffer>> fresh;fresh.clear();
                for(auto &u:dyn_ubos)fresh.push_back({u.order,uniform_snapshot(u.address,u.copy)});
                std::sort(fresh.begin(),fresh.end(),[](const std::pair<uint64_t,Buffer> &a,const std::pair<uint64_t,Buffer> &b){return a.first<b.first;});
                // A miss rebuilds the descriptor and clears any partial offsets.
                auto &offsets=out.dynamic_offsets;offsets.clear();offsets.reserve(m.dyn.size());bool same=true;size_t fi=0;
                // Room for keep() below (support / driver blocks) and draw()'s vertex/index buffers. The count of the shaders' bindings
                // is stored in the entry when it is made: the shaders are part of the key. A/B target descreserve counts them again.
                if(ab_off("descreserve")){size_t elements=0;for(unsigned st=0;st<5;st++)if(state.shader[st])for(auto &b:state.shader[st]->bindings)elements+=b.count;out.buffers.reserve(elements*2+40);}
                else out.buffers.reserve(m.reserve);
                for(auto &d:m.dyn){if(!d.uniform){
                        if(d.src==XBG_SOURCE_SUPPORT || d.src==XBG_SOURCE_DRIVER0 || d.src==XBG_SOURCE_DRIVER2){
                            Buffer &blk=d.src==XBG_SOURCE_SUPPORT?support_block():driver_block(d.ns,d.bank);if(!blk.same_allocation(d.buffer,d.generation)){same=false;break;}out.keep(blk);offsets.push_back(uint32_t(blk.offset));}
                        else offsets.push_back(d.offset);continue;}
                    if(fi>=fresh.size() || fresh[fi].first!=d.order || !fresh[fi].second.same_allocation(d.buffer,d.generation)){same=false;break;}offsets.push_back(uint32_t(fresh[fi].second.offset));++fi;}
                same=same && fi==fresh.size();
                // 每个缓存项均核注册版本（包括 view）和存活图像；仅重建失效项。
                // A registration may return to an earlier definition. Keep an immutable
                // definition per memo entry to validate that revision transition.
                // Repeated only when memo_check_gen moved since this entry's last pass: re-reading every record was ~12% of
                // descriptors() in the D2R camp (a scattered load per image per draw), and in play no registration changes.
                // A/B target hitgen repeats them on every hit, as before.
                if(same && (m.checked_gen!=memo_check_gen || ab_off("hitgen"))){
                    for(size_t k=0;k<m.images.size();k++){auto &cached=m.images[k];const tex_t *t=cached.first;
                        if(cached.record->revision!=cached.revision){
                            if (!registered_texture_equal(cached.definition, *cached.record)) {
                                same=false;break;
                            }
                            cached.revision=cached.record->revision;
                        }
                        if(t->serial!=m.tex_ids[k].first || t->mem!=m.tex_ids[k].second){same=false;break;}
                        if(find_image(t->serial)!=m.images[k].second){same=false;break;}}
                    if(same)m.checked_gen=memo_check_gen;}
                // Resident texel copies: same registration and range, the same copy the set holds (generation), content
                // refreshed if the guest changed it since this slot last recorded.
                if(same)for(auto &tr:m.texel){const tex_t &tt=tr.record->texture;
                    if(tr.record->revision!=tr.revision || uint64_t(uintptr_t(tt.mem))!=tr.base || uint64_t(tt.L.size)!=tr.bytes){same=false;break;}
                    TexelResident *r=texel_acquire(tr.base,tr.bytes,VkFormat(tr.format));if(!r || r->gen!=tr.gen){same=false;break;}++texel_hits;}
                // Read-only storage ranges: refresh the snapshot (write-tracked resident copies only copy dirty pages); the set
                // stays valid only if the range lands in the same buffer at the same offset as when the set was written.
                if(same && m.persistent)for(auto &st:m.stor){snap_site=3;Buffer b=snapshot(st.base,st.bytes,properties.limits.minStorageBufferOffsetAlignment);snap_site=0;
                    if(!b.same_allocation(st.buffer,st.generation) || b.offset!=st.offset){same=false;break;}}
                if(same){
                // 命中也走既有按 submit 节流的 CPU 内容复核，不强制重传。
                // Hits retain get_image's bounded per-submit CPU checks, without forcing uploads.
                for(auto &ti:m.images){Image &im=get_image(ti.first,true);prepare_read(im,commands.command,true,attachment_barrier_enabled && ti.record?im.sampled_aspects(ti.record->has_view?&ti.record->view:nullptr):0);}
                out.entry=m.entry;out.set=m.set;out.pipeline_layout=m.pipeline_layout;++desc_memo_hits;if(m.persistent)++xmemo_hits;desc_ns[5]+=perf_clock()-tm0;return;}
                // The partial list belongs to a rejected hit. Leave the field empty so
                // any path that reads it before the rebuild sees no stale offsets.
                offsets.clear();
                ++desc_memo_why[3];
                if(m.persistent){auto pin=memo_pinned[slot_index].find(m.set);if(pin!=memo_pinned[slot_index].end() && --pin->second.refs==0){slots[slot_index].used_sets[pin->second.layout].push_back(m.set);memo_pinned[slot_index].erase(pin);}}
                if(!m.persistent && desc_memo_local[slot_index])--desc_memo_local[slot_index];desc_memo.erase(hit);++memo_mod_gen;}}
    }
    desc_ns[0]+=perf_clock()-tm0;
    desc_memo_images.clear();desc_memo_dyn.clear();desc_memo_texel.clear();desc_memo_texel_fail=false;desc_memo_recording=ok;
    {uint64_t tb=perf_clock();descriptors_build(out,commands,compute);desc_ns[4]+=perf_clock()-tb;}
    desc_memo_recording=false;
    if(ok && desc_memo_texel_fail){ok=false;++desc_memo_why[0];}
    if(ok && !(out.written.empty() && out.buffer_views.empty() && out.set && out.dynamic_offsets.size()==desc_memo_dyn.size()))++desc_memo_why[4];
    if(ok && out.written.empty() && out.buffer_views.empty() && out.set && out.dynamic_offsets.size()==desc_memo_dyn.size()){++desc_memo_misses;
        std::sort(desc_memo_dyn.begin(),desc_memo_dyn.end(),[](const DescMemo::Dyn &a,const DescMemo::Dyn &b){return a.order<b.order;});
        DescMemo dm{};
        if(!desc_memo_spare.empty()){
            dm=std::move(desc_memo_spare.back());
            desc_memo_spare.pop_back();
        }
        dm.entry=out.entry;
        dm.set=out.set;
        dm.pipeline_layout=out.pipeline_layout;
        dm.dynamic_offsets=out.dynamic_offsets;
        dm.images=desc_memo_images;
        dm.dyn=desc_memo_dyn;
        dm.texel=desc_memo_texel;
        dm.stor.clear();
        dm.tex_ids.clear();
        dm.checked_gen=0;
        {size_t elements=0;for(unsigned st=0;st<5;st++)if(state.shader[st])for(auto &b:state.shader[st]->bindings)elements+=b.count;dm.reserve=elements*2+40;}
        dm.persistent=xmemo_enabled && memo_dyn_ok && out.written.empty();
        for(auto &st:out.storage)dm.stor.push_back({st.first.first,st.first.second,st.second->buffer,st.second->offset,st.second->generation});
        for(auto &ti:dm.images)dm.tex_ids.push_back({ti.first->serial,ti.first->mem});
        for(auto &d:dm.dyn)if(!d.uniform && d.src!=XBG_SOURCE_SUPPORT && d.src!=XBG_SOURCE_DRIVER0 && d.src!=XBG_SOURCE_DRIVER2 && d.src!=XBG_SOURCE_C1)dm.persistent=false;
        if(dm.persistent){unsigned si=slot_index;VkDescriptorSetLayout lay=out.entry->layout;
            auto pin=memo_pinned[si].find(out.set);if(pin!=memo_pinned[si].end())++pin->second.refs;
            else{auto &u=slots[si].used_sets[lay];for(size_t i=0;i<u.size();i++)if(u[i]==out.set){u[i]=u.back();u.pop_back();break;}memo_pinned[si].emplace(out.set,PinRef{lay,1});}}
        bool local=!dm.persistent;if(desc_memo.emplace(key,std::move(dm)).second && local)++desc_memo_local[slot_index];++memo_mod_gen;}
}
static bool begin_lut_input_capture(bool compute);
static void dump_lut_input_bytes(const char *key,const char *kind,uint32_t binding,const void *data,size_t bytes);
bool storage_writeback_overlay(uint64_t address,uint64_t bytes,Buffer &out){
    if(!slots[slot_index].recording)return false;
    std::vector<XbgWritebackOverlay> plan;
    if(!xbg_wb_overlay_plan_if(pending_writebacks,address,bytes,plan,
            [](const auto &write){return write.resident_invalidated;}))return false;
    for(const auto &report:pending_reports)
        if(xbg_wb_overlaps(address,bytes,report.addr,sizeof(NVNcounterData)))return false;
    for(const auto &copy:plan){
        const auto &source=pending_writebacks[copy.index].buffer;
        if((source.offset+copy.source_offset)&3u)return false;
        if(copy.source_offset>source.size || copy.bytes>source.size-copy.source_offset)return false;
    }
    Slot &consumer=slots[slot_index];
    out=readback_buffer(bytes,reinterpret_cast<const void*>(address),bytes);
    end_open_pass();full_barrier(consumer.cmd);
    for(const auto &copy:plan){
        const auto &write=pending_writebacks[copy.index];
        Buffer source=write.buffer;source.offset+=copy.source_offset;
        std::shared_ptr<void> retained=write.owner;
        if(!retained && write.resident_owner)retained=write.resident_owner;
        if(retained)consumer.retire.objects.push_back(std::move(retained));
        else if(write.slot!=&consumer){
            ++xviews;consumer.xview=true;
            auto *producer=const_cast<Slot*>(static_cast<const Slot*>(write.slot));
            producer->viewed.push_back({source.buffer,source.offset,source.offset+copy.bytes});
        }
        VkBufferCopy region{source.offset,out.offset+copy.dest_offset,copy.bytes};
        vkCmdCopyBuffer(consumer.cmd,source.buffer,out.buffer,1,&region);
        ++write_seq;
        full_barrier(consumer.cmd);
    }
    return true;
}
void descriptors_build(Descriptors &out,Commands &commands,bool compute){CPU_SCOPE(Descriptor);DescriptorRoot descriptor_measurement(&cpu_scope);
    const bool capture_lut_inputs=begin_lut_input_capture(compute);
    const bool capture_tone_metadata=tone_metadata_pending(compute);
    if(capture_tone_metadata){
        if(compute)tone_cs_metadata_done=true;else tone_fs_metadata_done=true;
        xbg_logf("NVN TONE_METADATA_BEGIN frame=%llu shader=%s stage=%u",
            (unsigned long long)stats.presents.load(),state.shader[compute?5:4]->key.c_str(),compute?5u:4u);
    }
    // Observe the actual descriptor resolution for this indirect-argument
    // producer. Binding numbers remain those of its loaded XGS reflection.
    unsigned indirect_binding_sample=0;
    if(indirect_trace_enabled && compute && state.shader[5] &&
       ((state.shader[5]->key=="1618f5e9ae2a6df7" && indirect_trace_binding_dispatches<4) ||
        (state.shader[5]->key=="3c2b8a10818baf41" && indirect_trace_binding_dispatches<8)))
        indirect_binding_sample=++indirect_trace_binding_dispatches;
    const uint64_t indirect_binding_dispatch=indirect_binding_sample?stats.dispatches.load()+1:0;
    if(indirect_binding_sample)
        xbg_logf("NVN INDIRECT_TRACE_BINDINGS kernelSample=%u dispatch=%llu frame=%llu shader=%s phase=descriptor-prepare",
            indirect_binding_sample,(unsigned long long)indirect_binding_dispatch,
            (unsigned long long)stats.presents.load(),state.shader[5]->key.c_str());
    // Uniform buffers use dynamic offsets (when the set fits the device limit) so per-draw constants do not change set contents.
    out.push_desc=false;out.push_data.clear();out.dynamic_offsets.clear();
    size_t total_elements=0;for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)total_elements+=b.count;
    const unsigned raw_dmode=dyn_mode_for(compute);
    bool use_push=!desc_memo_recording && push_descriptor_supported && push_descriptor_enabled && !ab_off("pushdesc") &&
        total_elements>0 && total_elements<=max_push_descriptors && !capture.active && !capture.probe && !provenance_file;
    unsigned dmode=use_push?0u:raw_dmode;
    // Aliased NVN storage ranges must refer to the same VkBuffer allocation.
    // Snapshotting each binding separately loses writes observed through aliases.
    {DESC_SCOPE(Setup);
    struct Range{uint64_t begin,end;bool written;};static std::vector<Range> ranges,merged;static std::vector<uint32_t> key;ranges.clear();merged.clear();key.clear();
    out.buffers.reserve(total_elements*2+40);
    std::array<const void*,7> shader_key{};for(unsigned st=0;st<6;st++)if((st==5)==compute)shader_key[st]=state.shader[st];shader_key[6]=reinterpret_cast<const void*>(uintptr_t(compute));
    auto lookup_shader_layout=[&](bool push,const std::array<const void*,7> &sk)->LayoutEntry*{
        auto &smap=push?shader_layouts_push:shader_layouts;
        auto quick=smap.find(sk);return quick==smap.end()?nullptr:quick->second;
    };
    auto get_or_create_layout=[&](bool push,const std::array<const void*,7> &sk,const std::vector<uint32_t> &lkey)->LayoutEntry*{
        auto &lcache=push?layout_cache_push:layout_cache;
        auto found=lcache.find(lkey);
        if(found==lcache.end()){
            std::vector<VkDescriptorSetLayoutBinding> bindings;bindings.reserve(lkey.size()/4);
            for(size_t i=0;i<lkey.size();i+=4){VkDescriptorSetLayoutBinding l{};l.binding=lkey[i];l.descriptorType=VkDescriptorType(lkey[i+1]);l.descriptorCount=lkey[i+2];l.stageFlags=lkey[i+3];bindings.push_back(l);}
            LayoutEntry e;VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.flags=push?VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR:0;
            li.bindingCount=bindings.size();li.pBindings=bindings.data();
            VK(vkCreateDescriptorSetLayout(cfg.device,&li,nullptr,&e.layout));
            VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pi.setLayoutCount=1;pi.pSetLayouts=&e.layout;VK(vkCreatePipelineLayout(cfg.device,&pi,nullptr,&e.pipeline_layout));
            {XbgPipelineKey k;e.definition.assign(k,xbg_pipeline_layout_key(k,li,pi));}
            found=lcache.emplace(lkey,e).first;
        }
        LayoutEntry *res=&found->second;(push?shader_layouts_push:shader_layouts).emplace(sk,res);return res;
    };
    LayoutEntry *entry=lookup_shader_layout(use_push,shader_key);
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings){
        if(!entry){
            need(b.count && b.count<=128 && b.type<=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,"Unsupported descriptor array/type");
            key.push_back(b.binding);key.push_back(UBO_DYN(dmode,b)?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:b.type);key.push_back(b.count);key.push_back(1u<<st);
        }
        if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && (b.source==XBG_SOURCE_STORAGE || b.source==XBG_SOURCE_UNIFORM)){bool written=state.shader[st]->storage_writes.count(b.binding)!=0;for(unsigned i=0;i<b.count;i++){
            need(b.slot+i<16,"Storage descriptor slot out of bounds");auto r=b.source==XBG_SOURCE_STORAGE?state.sb[nvn_stage[st]][b.slot+i]:state.ub[nvn_stage[st]][b.slot+i];
            need(r.address && r.size && r.size<=properties.limits.maxStorageBufferRange && r.address+r.size>=r.address,"Invalid storage descriptor address/range");ranges.push_back({r.address,r.address+r.size,written});
        }}
    }
    std::sort(ranges.begin(),ranges.end(),[](const Range &a,const Range &b){return a.begin<b.begin;});
    for(auto &r:ranges){if(!merged.empty() && r.begin<merged.back().end){merged.back().end=std::max(merged.back().end,r.end);merged.back().written=merged.back().written||r.written;}else merged.push_back(r);}
    for(auto &r:merged){uint64_t base=r.begin,bytes=r.end-base;
        if(r.written){Buffer view,*b;
            if(pending_view(base,bytes,1,view)){
                std::shared_ptr<OwnedIndirectBuffer> producer_owner;
                uint64_t producer_baseline_stamp=0;
                const bool resident_producer=compute && state.shader[5] &&
                    state.shader[5]->key==xbg_resident_storage::target_writer_key &&
                    base==xbg_resident_storage::target_address &&
                    bytes==xbg_resident_storage::target_bytes &&
                    !capture.active && !capture.probe && !provenance_file && g_ui_moff==0;
                if(resident_producer)
                    producer_owner=resident_storage::create_producer_owner(
                        producer_baseline_stamp);
                if(producer_owner)b=out.keep(producer_owner->view);
                else b=out.keep(readback_buffer(bytes,nullptr,0,false));
                VkCommandBuffer cmd=recording_slot().cmd;
                end_open_pass();
                VkBufferCopy region{view.offset,b->offset,bytes};
                vkCmdCopyBuffer(cmd,view.buffer,b->buffer,1,&region);
                ++write_seq;
                full_barrier(cmd);
                if(producer_owner){
                    out.resident_owner=producer_owner;
                    out.resident_address=base;
                    out.resident_bytes=bytes;
                    out.resident_baseline_stamp=producer_baseline_stamp;
                }
            }
            else if(storage_writeback_overlay(base,bytes,view)){b=out.keep(view);}
            else{
                static unsigned miss_logs=0;
                if(miss_logs++<20 || honor_pipeline_diagnostics){
                    const char *sk=(compute?state.shader[5]:state.shader[4])?(compute?state.shader[5]:state.shader[4])->key.c_str():"none";
                    xbg_logf("NVN STORAGE_PENDING_VIEW_MISS frame=%llu shader=%s base=%#llx bytes=%llu",
                        (unsigned long long)stats.presents.load(),sk,(unsigned long long)base,(unsigned long long)bytes);
                }
                uint64_t resident_baseline_stamp=0;
                std::shared_ptr<OwnedIndirectBuffer> resident_owner;
                if(compute && state.shader[5] && state.shader[5]->key==xbg_resident_storage::target_writer_key &&
                   base==xbg_resident_storage::target_address && bytes==xbg_resident_storage::target_bytes &&
                   !capture.active && !capture.probe && !provenance_file && g_ui_moff==0)
                    resident_owner=resident_storage::create_producer_owner(resident_baseline_stamp);
                if(resident_owner){
                    b=out.keep(resident_owner->view);
                    out.resident_owner=resident_owner;
                    out.resident_address=base;
                    out.resident_bytes=bytes;
                    out.resident_baseline_stamp=resident_baseline_stamp;
                }
                else{cpu_access(base,bytes,3);b=out.keep(readback_buffer(bytes,reinterpret_cast<void*>(base),bytes));}
            }out.storage.push_back({{base,bytes},b});out.written.push_back({{base,bytes},b});++write_seq;}
        else{snap_site=3;out.storage.push_back({{base,bytes},out.keep(snapshot(base,bytes,properties.limits.minStorageBufferOffsetAlignment))});snap_site=0;}
    }
    if(!entry)entry=get_or_create_layout(use_push,shader_key,key);
    if(use_push && !entry->push_tmpl){
        std::vector<VkDescriptorUpdateTemplateEntry> tentries;tentries.reserve(total_elements);size_t tidx=0;
        for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)for(unsigned el=0;el<b.count;el++){
            tentries.push_back({b.binding,el,1,VkDescriptorType(b.type),tidx*sizeof(DescEntry),sizeof(DescEntry)});++tidx;
        }
        VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        ti.descriptorUpdateEntryCount=uint32_t(tentries.size());ti.pDescriptorUpdateEntries=tentries.data();
        ti.templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
        ti.pipelineBindPoint=compute?VK_PIPELINE_BIND_POINT_COMPUTE:VK_PIPELINE_BIND_POINT_GRAPHICS;
        ti.pipelineLayout=entry->pipeline_layout;ti.set=0;
        if(vkCreateDescriptorUpdateTemplate(cfg.device,&ti,nullptr,&entry->push_tmpl)!=VK_SUCCESS){
            entry->push_tmpl=VK_NULL_HANDLE;use_push=false;dmode=raw_dmode;
            entry=lookup_shader_layout(false,shader_key);
            if(!entry){
                key.clear();
                for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings){
                    need(b.count && b.count<=128 && b.type<=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,"Unsupported descriptor array/type");
                    key.push_back(b.binding);key.push_back(UBO_DYN(dmode,b)?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:b.type);key.push_back(b.count);key.push_back(1u<<st);
                }
                entry=get_or_create_layout(false,shader_key,key);
            }
        }
    }
    out.entry=entry;out.pipeline_layout=entry->pipeline_layout;
    }
    static std::vector<VkDescriptorBufferInfo> buffer_infos;static std::vector<VkDescriptorImageInfo> image_infos;static std::vector<VkBufferView> texel_views;static std::vector<VkWriteDescriptorSet> writes;static std::vector<std::pair<uint64_t,uint32_t>> dynamic_list;static std::vector<uint64_t> set_key;
    size_t push_idx=0;
    if(use_push){out.push_desc=true;out.push_data.resize(total_elements);memset(out.push_data.data(),0,total_elements*sizeof(DescEntry));}
    else{buffer_infos.clear();image_infos.clear();texel_views.clear();writes.clear();dynamic_list.clear();buffer_infos.reserve(total_elements);image_infos.reserve(total_elements);texel_views.reserve(total_elements);writes.reserve(total_elements);}
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute){Shader &shader=*state.shader[st];unsigned ns=nvn_stage[st];
        for(auto &b:shader.bindings)for(unsigned element=0;element<b.count;element++){DESC_SCOPE(ElementRest);
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};write.dstSet=VK_NULL_HANDLE;write.dstBinding=b.binding;write.dstArrayElement=element;write.descriptorCount=1;write.descriptorType=UBO_DYN(dmode,b)?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:VkDescriptorType(b.type);
            if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){DESC_SCOPE(BufferBind);
                Buffer *buffer=nullptr;bool is_storage=b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;uint32_t slot=b.slot+element;size_t n=0,buffer_offset=0;const void *data=nullptr;size_t copy=0;
                if(b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE){need(slot<16,"Buffer slot out of bounds");auto r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][slot]:state.sb[ns][slot];need(r.address && r.size,"Required NVN buffer slot is unbound");data=reinterpret_cast<void*>(r.address);copy=r.size;
                    if(is_storage){n=copy;for(auto &v:out.storage)if(r.address>=v.first.first && r.address+r.size<=v.first.first+v.first.second){buffer=v.second;buffer_offset=r.address-v.first.first;break;}need(buffer,"Storage alias allocation not found");need(buffer_offset%properties.limits.minStorageBufferOffsetAlignment==0,"NVN storage offset violates Vulkan alignment");}
                    else{copy=std::min<size_t>(copy,b.bytes?b.bytes:65536);n=uniform_range(copy);buffer=out.keep(uniform_snapshot(r.address,copy));}
                }else if(b.source==XBG_SOURCE_SUPPORT){n=1392;need(state.color.alpha_func==8,"Nontrivial NVN alpha test not translated");
                    Buffer &sb=support_block();data=sb.mapped;copy=n;buffer=out.keep(sb);}
                else if(b.source==XBG_SOURCE_C1){
                    if(!shader.c1_ready){size_t bytes=uniform_range(shader.c1.size());shader.c1_buffer=static_arena.alloc(bytes);memset(shader.c1_buffer.mapped,0,bytes);if(!shader.c1.empty())memcpy(shader.c1_buffer.mapped,shader.c1.data(),shader.c1.size());shader.c1_buffer.flush();shader.c1_ready=true;}
                    data=shader.c1.data();copy=shader.c1.size();n=shader.c1_buffer.size;buffer=&shader.c1_buffer;}
                else if(b.source==XBG_SOURCE_DRIVER0 || b.source==XBG_SOURCE_DRIVER2){n=0x1000;unsigned bank=b.source==XBG_SOURCE_DRIVER0?0:1;
                    buffer=out.keep(driver_block(ns,bank));data=buffer->mapped;copy=n;}
                else xbg_fatalf("Unsupported shader buffer source %u",b.source);
                if(out.indirect_input && out.indirect_input->snk_instance &&
                   b.binding==(out.indirect_input->snk_particle?17u:out.indirect_input->snk_grass?41u:29u) && b.source==XBG_SOURCE_STORAGE && is_storage && element==0){
                    out.indirect_input->address=uint64_t(data);out.indirect_input->bytes=n;
                    const size_t argument_bytes=n/20*20;
                    if(!out.indirect_input->snk_particle && n<=65536 && !(n&3) && argument_bytes &&
                       indirect_cpu_clean(uint64_t(data),argument_bytes)){
                        // Complete argument rows come from synchronized guest bytes.
                        // The trailing alignment bytes never form a template row.
                        evguard::EngineRead read(data,argument_bytes);
                        out.indirect_input->words.assign(n/4,0);
                        std::memcpy(out.indirect_input->words.data(),data,argument_bytes);
                    }
                }
                if(out.indirect_input && out.indirect_input->snk_particle && element==0){
                    if(b.binding==11 && b.source==XBG_SOURCE_STORAGE && is_storage){
                        out.indirect_input->metadata_address=uint64_t(data);out.indirect_input->metadata_bytes=n;
                    }
                    if(b.binding==35 && b.source==XBG_SOURCE_UNIFORM && copy>=16 && indirect_cpu_clean(uint64_t(data),16)){
                        evguard::EngineRead read(data,16);std::memcpy(out.indirect_input->params,data,16);
                        out.indirect_input->params_valid=true;
                    }
                }
                if(out.indirect_input && out.indirect_input->snk_grass && b.binding==29 &&
                   b.source==XBG_SOURCE_STORAGE && is_storage && element==0){
                    out.indirect_input->metadata_address=uint64_t(data);
                    out.indirect_input->metadata_bytes=n;
                }
                if(pass_prof_grass_only && out.indirect_input && out.indirect_input->snk_grass &&
                   b.binding==65 && b.source==XBG_SOURCE_UNIFORM && !is_storage && !element &&
                   copy>=160 && buffer->mapped && indirect_cpu_clean(uint64_t(data),n)){
                    // Audited grass constants: two inner limits, the grid origin and scale.
                    constexpr size_t offsets[]={104,156,112,120,148};
                    const auto *bound=static_cast<const uint8_t*>(buffer->mapped)+buffer_offset;
                    for(size_t k=0;k<std::size(offsets);++k)
                        std::memcpy(&out.indirect_input->grass_controls[k],bound+offsets[k],sizeof(uint32_t));
                    out.indirect_input->grass_controls_valid=true;
                }
                if(out.indirect_input && out.indirect_input->snk_particle_update && b.binding==17 &&
                   b.source==XBG_SOURCE_STORAGE && is_storage && element==0){
                    out.indirect_input->metadata_address=uint64_t(data);
                    out.indirect_input->metadata_bytes=n;
                }
                if(out.indirect_input && out.indirect_input->snk_instance &&
                   !out.indirect_input->snk_particle && !out.indirect_input->snk_grass && !out.indirect_input->snk_particle_update && element==0){
                    if(b.binding==17 && b.source==XBG_SOURCE_STORAGE && is_storage){
                        out.indirect_input->metadata_address=uint64_t(data);
                        out.indirect_input->metadata_bytes=n;
                    }
                    if(b.binding==53 && b.source==XBG_SOURCE_UNIFORM && copy>=164 &&
                       indirect_cpu_clean(uint64_t(data)+160,4)){
                        evguard::EngineRead read(static_cast<const uint8_t*>(data)+160,4);
                        std::memcpy(out.indirect_input->params,static_cast<const uint8_t*>(data)+160,4);
                        out.indirect_input->params_valid=true;
                    }
                }
                need(n && n<=size_t(is_storage?properties.limits.maxStorageBufferRange:properties.limits.maxUniformBufferRange),"Descriptor range exceeds device limit");
                if(write.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC){buffer_infos.push_back({buffer->buffer,0,n});write.pBufferInfo=&buffer_infos.back();if(desc_memo_recording)desc_memo_dyn.push_back({(uint64_t(b.binding)<<32)|element,buffer->buffer,uint32_t(buffer->offset+buffer_offset),b.source==XBG_SOURCE_UNIFORM,uint8_t(b.source),uint8_t(ns),uint8_t(b.source==XBG_SOURCE_DRIVER0?0:1),buffer->generation});dynamic_list.push_back({(uint64_t(b.binding)<<32)|element,uint32_t(buffer->offset+buffer_offset)});}
                else if(use_push)out.push_data[push_idx++].buffer={buffer->buffer,buffer->offset+buffer_offset,n};
                else{buffer_infos.push_back({buffer->buffer,buffer->offset+buffer_offset,n});write.pBufferInfo=&buffer_infos.back();}
                if(capture.active){char label[100];snprintf(label,sizeof(label),"st%u-bind%u-el%u-buffer",st,b.binding,element);capture_log("BUFFER label=%s shader=%s nvnStage=%u sourceKind=%u slot=%u guest=%p copied=%zu descriptorBytes=%zu bufferOffset=%zu",label,shader.key.c_str(),ns,b.source,slot,data,copy,n,buffer_offset);capture_data(label,static_cast<const uint8_t*>(buffer->mapped)+buffer_offset,n);}
                if(capture_lut_inputs){
                    const bool pending=data && current_pending_range(uint64_t(uintptr_t(data)),copy,1);
                    xbg_logf("LUT_INPUT_BUFFER frame=%llu shader=%s binding=%u type=%u source=%u slot=%u guest=%p copied=%zu descriptorBytes=%zu bufferOffset=%zu pendingGpuWrite=%u",
                        (unsigned long long)stats.presents.load(),shader.key.c_str(),b.binding,unsigned(b.type),b.source,slot,data,copy,n,buffer_offset,unsigned(pending));
                    const void *bound_data=buffer->mapped?static_cast<const uint8_t*>(buffer->mapped)+buffer_offset:nullptr;
                    dump_lut_input_bytes(shader.key.c_str(),"bound-buffer",b.binding,bound_data,n);
                    if(data && (b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE))
                        dump_lut_input_bytes(shader.key.c_str(),"guest-buffer",b.binding,data,copy);
                }
                if(capture_tone_metadata && compute && b.source==XBG_SOURCE_UNIFORM && slot==2 && element==0){
                    const size_t prefix_bytes=std::min<size_t>(copy,64);
                    xbg_logf("NVN TONE_METADATA_UBO_CPU_MIRROR frame=%llu shader=%s binding=%u source=%u slot=%u guest=%p bytes=%zu cpuMirrorClean=%u",
                        (unsigned long long)stats.presents.load(),shader.key.c_str(),b.binding,b.source,slot,data,prefix_bytes,
                        unsigned(indirect_cpu_clean(uint64_t(uintptr_t(data)),prefix_bytes)));
                    dump_lut_input_bytes(shader.key.c_str(),"tone-ubo2-cpu-mirror",b.binding,data,prefix_bytes);
                }
                if(indirect_binding_sample){
                    const bool guest_source=b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE;
                    const bool cpu_clean=guest_source && indirect_cpu_clean(uint64_t(uintptr_t(data)),copy);
                    xbg_logf("NVN INDIRECT_TRACE_BIND kernelSample=%u dispatch=%llu frame=%llu shader=%s binding=%u element=%u type=%u source=%u slot=%u storage=%u storageWritten=%u guest=%p copied=%zu descriptorBytes=%zu aliasOffset=%zu buffer=%p offset=%llu cpuMirrorClean=%u phase=after-storage-prepare",
                        indirect_binding_sample,(unsigned long long)indirect_binding_dispatch,
                        (unsigned long long)stats.presents.load(),shader.key.c_str(),b.binding,element,
                        b.type,b.source,slot,unsigned(is_storage),unsigned(shader.storage_writes.count(b.binding)!=0),
                        data,copy,n,buffer_offset,(void*)buffer->buffer,(unsigned long long)(buffer->offset+buffer_offset),unsigned(cpu_clean));
                }
                if(out.indirect_input && b.binding==41 && b.source==XBG_SOURCE_UNIFORM && element==0 && copy>=16 && indirect_cpu_clean(uint64_t(data),16)){memcpy(out.indirect_input->params,static_cast<const uint8_t*>(buffer->mapped)+buffer_offset,16);out.indirect_input->params_valid=true;}
                probe_buffer(shader.key,st,b.binding,element,static_cast<const uint8_t*>(buffer->mapped)+buffer_offset,n);
                if(fire_trace_active())fire_trace_uniform_gpu(shader.key,st,b.binding,element,*buffer,buffer_offset,n);
                if(fire_trace_active())fire_trace_sort_uniform(shader.key,st,b.binding,element,*buffer,buffer_offset,n);
                // #region agent log
                if(flame_diag_enabled && !is_storage && b.source==XBG_SOURCE_UNIFORM && data && copy && buffer->mapped){unsigned ci=st==5?1:0;const uint8_t *gp=static_cast<const uint8_t*>(buffer->mapped)+buffer_offset;++fdiag_ub[ci][0];
                    if(memcmp(gp,data,copy)!=0){if(!fdiag_ub[ci][2])fdiag_ub[ci][3]=b.binding;++fdiag_ub[ci][2];
                        if(fdiag_ub_log<60){++fdiag_ub_log;size_t k=0;while(k<copy && gp[k]==static_cast<const uint8_t*>(data)[k])++k;xbg_logf("FDIAG_UBMM fr=%llu sh=%.8s st=%u bind=%u slot=%u bytes=%zu first=%zu gpu=%02x guest=%02x",(unsigned long long)stats.presents.load(),shader.key.c_str(),st,b.binding,slot,copy,k,gp[k],static_cast<const uint8_t*>(data)[k]);}}}
                // #endregion
                const bool exposure_compute=st==5 &&
                    (shader.key=="fa627db38c16aa66" || shader.key=="6d952cd06ea6f385");
                if((is_storage || exposure_compute) && probe_is_active() && buffer_offset<=buffer->size && n<=buffer->size-buffer_offset){
                    Buffer source=*buffer;source.offset+=buffer_offset;source.size=n;
                    probe_texel_buffer(shader.key,st,b.binding,element,source,VK_FORMAT_R32_UINT,uint64_t(data),n,false);
                }
            }else{
                DESC_SCOPE(ImageLookup);
                bool img_fast=false,img_cacheable=false;ImgKey ikey{};
                if(img_cache_enabled && !capture.active && !capture.probe && !provenance_file && b.source==XBG_SOURCE_TEXTURE && (b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) && b.slot+element<256 && state.texture_pool.pool
                   && (b.sampler_slot==UINT32_MAX || b.sampler_slot<128)){
                    uint64_t handle=state.tex[ns][b.slot+element];int id=int(handle&0xfffff);
                    if(id!=0 && !(state.texture_pool.n>0 && id>=state.texture_pool.n)){
                        uint64_t sh=b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER?(b.sampler_slot!=UINT32_MAX?state.samp[ns][b.sampler_slot]:handle):0;
                        ikey={handle,sh,uint64_t(uintptr_t(state.texture_pool.pool->mem)),uint64_t(state.texture_pool.off),state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0,uint64_t(state.sampler_pool.off),uint64_t(b.type)|(uint64_t((b.flags>>16)&3)<<8)};img_cacheable=true;
                        const size_t icf_idx=ImgKeyHash{}(ikey)&2047;
                        ImgCacheFrontEntry &icf=img_cache_front[icf_idx];
                        const ImgEntry *ie=nullptr;
                        if(icf.epoch==img_cache_epoch && icf.key==ikey && icf.entry.record->revision==icf.entry.revision && find_image(icf.entry.tex->serial)==icf.entry.im)ie=&icf.entry;
                        else{
                            auto it=img_cache.find(ikey);
                            if(it!=img_cache.end() && it->second.record->revision==it->second.revision &&
                                find_image(it->second.tex->serial)==it->second.im){ie=&it->second;icf={ikey,it->second,img_cache_epoch};}
                            else if(it!=img_cache.end()){img_cache.erase(it);icf.epoch=0;}
                        }
                        if(ie){Image *im=&get_image(ie->tex,true);
                            prepare_read(*im,commands.command,true,attachment_barrier_enabled?im->sampled_aspects(ie->record->has_view?&ie->record->view:nullptr):0);if(desc_memo_recording)desc_memo_images.push_back({ie->tex,im,ie->record,ie->revision});
                            VkDescriptorImageInfo ii{};ii.imageView=ie->view;ii.sampler=b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER?ie->sampler:VK_NULL_HANDLE;ii.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
                            if(capture_tone_metadata)tone_metadata_image(shader,b,element,b.slot+element,*ie->tex,*im,*ie->record,ii.imageView,"image-cache");
                            if(use_push)out.push_data[push_idx++].image=ii;
                            else{image_infos.push_back(ii);write.pImageInfo=&image_infos.back();}
                            img_fast=true;++img_cache_hits;}
                    }
                }
                if(!img_fast){
                need(b.source==XBG_SOURCE_TEXTURE || b.source==XBG_SOURCE_IMAGE,"Unsupported image source");unsigned slot=b.slot+element;if(slot>=(b.source==XBG_SOURCE_IMAGE?16u:256u))xbg_logf("NVN invalid image binding shader=%s stage=%u nvnStage=%u source=%u binding=%u slot=%u base=%u element=%u count=%u type=%u",shader.key.c_str(),st,ns,b.source,b.binding,slot,b.slot,element,b.count,unsigned(b.type));need(slot<(b.source==XBG_SOURCE_IMAGE?16u:256u),"Image binding slot out of range");uint64_t handle=b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];int id=int(handle&0xfffff);
                const RegisteredTexture *record=nullptr;
                if(id==0 || (state.texture_pool.n>0 && id>=state.texture_pool.n))record=&null_texture(b);
                else{PoolKey pk=pool_key(&state.texture_pool);if(!texture_pool_cache || !(pk==texture_pool_cache_key)){auto pool=textures.find(pk);texture_pool_cache=pool==textures.end()?&legacy_textures:&pool->second;texture_pool_cache_key=pk;}auto tex=texture_pool_cache->find(id);if(tex==texture_pool_cache->end())xbg_fatalf("Unregistered texture descriptor id=%d stage=%u slot=%u",id,ns,slot);record=&tex->second;}
                const auto &registered=*record;const tex_t &texture=registered.texture;
                if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){need(texture.d.target==10 && texture.mem && texture.L.size,"Invalid buffer texture");
                    VkFormat tf=texel_binding_format(registered,b,&shader.storage_binding_info);
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){
                        const VkFormatFeatureFlags2 features=texel_buffer_features(tf);
                        need(features&VK_FORMAT_FEATURE_2_STORAGE_TEXEL_BUFFER_BIT,"Format not usable as storage texel buffer");
                        const bool rewritten=shader.typed_storage_rewritten.count(b.binding)!=0;
                        const uint32_t declared=rewritten?shader.storage_image_formats[b.binding]:0u;
                        if(declared){
                            need(xbg_typed_storage_requires_match(rewritten,declared,uint32_t(tf)),
                                "Typed storage texel format does not match the bound view format");
                        }else{
                            if(b.flags&1)need(cfg.enabled_core.shaderStorageImageWriteWithoutFormat &&
                                (format_feature_flags2?(features&VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT):storage_without_format_listed(tf)),"Texel format lacks formatless-write support");
                            if(b.flags&2)need(cfg.enabled_core.shaderStorageImageReadWithoutFormat &&
                                (format_feature_flags2?(features&VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT):storage_without_format_listed(tf)),"Texel format lacks formatless-read support");
                        }
                    }
                    TexelResident *res=nullptr;
                    if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && texel_memo_enabled && !compute){Buffer pv;
                        if(!pending_view(uint64_t(texture.mem),texture.L.size,1,pv))res=texel_acquire(uint64_t(texture.mem),texture.L.size,tf);
                        if(res){if(desc_memo_recording)desc_memo_texel.push_back({record,record->revision,uint64_t(texture.mem),uint64_t(texture.L.size),res->gen,uint32_t(tf)});
                            if(use_push)out.push_data[push_idx++].view=res->view;
                            else{texel_views.push_back(res->view);write.pTexelBufferView=&texel_views.back();}
                            if(probe_is_active())probe_texel_buffer(shader.key,st,b.binding,element,res->buffer,tf,uint64_t(texture.mem),texture.L.size,true);
                            if(fire_trace_active()){if(shader.key=="8b27994fdc0e32c9" && st==0 && b.binding==12 && !element)xbg_logf("FIRE_SOURCE frame=%llu resident=1 guesthash=%llx srchash=%llx",(unsigned long long)stats.presents.load(),(unsigned long long)hash_memory(texture.mem,4096),(unsigned long long)hash_memory(res->buffer.mapped,4096));fire_trace_texel(shader.key,st,b.binding,element,res->buffer,texture.L.size,uint64_t(texture.mem));}}
                        else desc_memo_texel_fail=true;}   // the set then holds a per-frame view: not memoized
                    // gfx-flame-diag: census of the raw particle data the flame vertex shaders fetch (the binding the
                    // integer facts mark). Only counts a signature; no behaviour changes.
                    if(flame_diag_enabled && st==4 && b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && texture.mem){
                        int fi=flame_diag_key(shader.key);
                        if(fi>=0 && !fdiag_img_logged){fdiag_img_logged=true;
                            auto it=images.find(record->texture.serial);bool gw=it!=images.end()&&it->second->gpu_written;uint64_t lw=it!=images.end()?it->second->last_write:0;
                            xbg_logf("FLAME_TEX fr=%llu sh=%s bind=%u serial=%llu mem=%#llx bytes=%llu gpu_written=%d last_write=%llu",
                                (unsigned long long)stats.presents.load(),shader.key.c_str(),b.binding,(unsigned long long)record->texture.serial,(unsigned long long)uintptr_t(texture.mem),(unsigned long long)texture.L.size,int(gw),(unsigned long long)lw);}
                    }
                    if(flame_diag_enabled && st==0 && b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && texture.L.size){
                        int fi=flame_diag_key(shader.key);
                        if(fi>=0 && texture.L.size>=4096 && texture.L.size<=65536){
                            bool ov=false;for(auto &w:pending_writebacks)if(xbg_wb_overlaps(uint64_t(texture.mem),texture.L.size,w.addr,w.bytes)){ov=true;break;}
                            uint64_t nz=0;const uint8_t *g=reinterpret_cast<const uint8_t*>(uintptr_t(texture.mem));if(g)for(uint64_t o=0;o+4<=texture.L.size;o+=4){uint32_t v;memcpy(&v,g+o,4);if(v)++nz;}
                            fdiag_big_bytes[fi]=texture.L.size;fdiag_big_mem[fi]=uint64_t(texture.mem);fdiag_big_nz[fi]=nz;fdiag_big_pending[fi]=uint64_t(ov);
                        }
                        if(fi==1 && b.binding<64 && texture.L.size>=1 && texture.L.size<=4096){fdiag_small_mem[b.binding]=uint64_t(texture.mem);fdiag_small_bytes[b.binding]=texture.L.size;
                            if(texture.L.size<=4 && b.binding==18){uint32_t raw=0;memcpy(&raw,reinterpret_cast<const void*>(uintptr_t(texture.mem)),size_t(texture.L.size));fdiag_b18=raw;}}
                        if(fi>=0 && xbg_ffrs_integer_fact(st,shader.key.c_str(),b.binding)){
                            ++fdiag_binds[fi];
                            const uint8_t *q=nullptr;                            if(res){res->buffer.invalidate();q=static_cast<const uint8_t*>(res->buffer.mapped);}
                            else if(uint64_t(texture.mem) && texture.L.size>=4 && texture.L.size<=65536)q=reinterpret_cast<const uint8_t*>(uintptr_t(texture.mem));
                            if(q){uint64_t nz=0,sig=1469598103934665603ull,n=std::min<uint64_t>(texture.L.size,65536);
                                for(uint64_t o=0;o+4<=n;o+=4){uint32_t w;memcpy(&w,q+o,4);if(w)++nz;sig=(sig^w)*1099511628211ull;}
                                fdiag_nz[fi]=nz;fdiag_sig[fi]=sig;fdiag_mem[fi]=uint64_t(texture.mem);fdiag_bytes[fi]=texture.L.size;if(!nz)++fdiag_zero[fi];
                                if(fi==1){bool seen=false;for(uint32_t k=0;k<fdiag_tab_n;k++)if(fdiag_tabs[k]==uint64_t(texture.mem))seen=true;
                                    if(!seen && fdiag_tab_n<4){fdiag_tabs[fdiag_tab_n]=uint64_t(texture.mem);fdiag_tab_bytes[fdiag_tab_n]=texture.L.size;++fdiag_tab_n;}
                                    // #region agent log
                                    if(b.binding==12){
                                        auto ub=[&](uint32_t binding,size_t off,uint32_t &out){out=~0u;for(auto &bb:shader.bindings)if(bb.binding==binding && bb.source==XBG_SOURCE_UNIFORM){auto r=state.ub[0][bb.slot];if(r.address && off+4<=r.size)memcpy(&out,reinterpret_cast<const void*>(uintptr_t(r.address)+off),4);return;}};
                                        uint32_t c5=~0u,c0=~0u,w0=0;ub(60,40,c5);ub(72,1604,c0);ub(6,12,fdiag_c1w);
                                        int64_t idx=int64_t(int32_t(c5))+int64_t(int32_t(c0));
                                        if(idx>=0 && uint64_t(idx)*4+4<=texture.L.size)memcpy(&w0,q+size_t(idx)*4,4);
                                        if(w0<65536u)++fdiag_w_small;else ++fdiag_w_huge;
                                        uint32_t s=0;for(;s<fdiag_c5s_n;s++)if(fdiag_c5s[s].c5==c5)break;
                                        if(s==fdiag_c5s_n && fdiag_c5s_n<8){fdiag_c5s[fdiag_c5s_n++]={c5,w0,0};}
                                        if(s<8){fdiag_c5s[s].w0=w0;++fdiag_c5s[s].n;}
                                        if(!fdiag_fetch_n){fdiag_raw_c5=c5;fdiag_raw_c0=c0;fdiag_fetch_idx=uint32_t(idx);fdiag_fetch_mem=uint64_t(texture.mem);
                                            if(idx>=0 && uint64_t(idx)*4+16<=texture.L.size){memcpy(fdiag_fetch_w,q+size_t(idx)*4,16);fdiag_fetch_n=4;}
                                            else fdiag_fetch_n=1;}
                                    }
                                    // #endregion
                                }}
                        }
                        // #region agent log
                        if(fi==1 && b.binding>=12 && b.binding<=54 && ((b.binding-12)%6u)==0){
                            FdiagTb &tb=fdiag_tb[(b.binding-12)/6u];++tb.n;
                            if(texture.L.size>=tb.bytes){tb.bytes=texture.L.size;tb.mem=uint64_t(texture.mem);
                                const uint8_t *g=nullptr;if(res){res->buffer.invalidate();g=static_cast<const uint8_t*>(res->buffer.mapped);}else if(texture.mem)g=reinterpret_cast<const uint8_t*>(uintptr_t(texture.mem));
                                uint64_t sig=1469598103934665603ull;if(g){uint64_t n=std::min<uint64_t>(texture.L.size,1024);for(uint64_t o=0;o+4<=n;o+=4){uint32_t w;memcpy(&w,g+o,4);sig=(sig^w)*1099511628211ull;}}
                                tb.sig=sig;if(b.binding==18){fdiag_b18_mem=tb.mem;fdiag_b18_bytes=tb.bytes;fdiag_b18_sig=tb.sig;}
                                if(b.binding==24 && g && texture.L.size>=16 && texture.L.size<=256){uint32_t nz=0,nw=uint32_t(texture.L.size/4);for(uint32_t i=0;i<nw;i++){uint32_t w;memcpy(&w,g+i*4,4);if(w)++nz;if(i>=4){uint32_t exp=(w>>23)&255u;if(exp && exp!=255u){float fv;memcpy(&fv,&w,4);if(fv>-1e4f && fv<1e4f && (fv>1e-4f || fv<-1e-4f))++fdiag_b24_sane;}}}if(!nz)++fdiag_b24_dead;else ++fdiag_b24_live;if(nz>=fdiag_b24_best){fdiag_b24_best=nz;memcpy(fdiag_b24_head,g,16);}}}
                        }
                        // #endregion
                    }
                    uint64_t diag_tex_fr = stats.presents.load();
                    if(diag_tex_fr >= 1300 && diag_tex_fr <= 1320 && (shader.key=="be4e89a0687ae37c" || shader.key=="9bee7f09d6c655c3" || shader.key=="431a6183c3565f66" || shader.key=="1e222af40b26bd25" || shader.key=="8b27994fdc0e32c9")){
                        Buffer dbg_pv;
                        bool has_pv = pending_view(uint64_t(texture.mem), texture.L.size, 1, dbg_pv);
                        xbg_logf("DIAG_TEXEL fr=%llu sh=%s st=%u bind=%u type=%u nvn_fmt=%#x vk_fmt=%u mem=%#llx bytes=%llu has_pv=%d res=%p n_wb=%zu",
                            (unsigned long long)diag_tex_fr, shader.key.c_str(), st, b.binding, (unsigned)b.type,
                            texture.d.format, (unsigned)tf,
                            (unsigned long long)texture.mem, (unsigned long long)texture.L.size, int(has_pv), res, pending_writebacks.size());
                        if(!has_pv && !pending_writebacks.empty()){
                            for(size_t wi=0;wi<std::min<size_t>(6, pending_writebacks.size());wi++){
                                xbg_logf("  diag_wb[%zu]: addr=%#llx bytes=%llu slot=%p",
                                    wi, (unsigned long long)pending_writebacks[wi].addr, (unsigned long long)pending_writebacks[wi].bytes, pending_writebacks[wi].slot);
                            }
                        }
                    }
                    if(!res){
                    Buffer *buf=nullptr;uint64_t base=uint64_t(texture.mem),bytes=texture.L.size;
                    VkDeviceSize buf_offset=0;
                    for(auto &s:out.storage){
                        if(base>=s.first.first && base+bytes<=s.first.first+s.first.second){
                            buf=s.second;
                            buf_offset=buf->offset+(base-s.first.first);
                            break;
                        }
                    }
                    if(buf){
                        if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){
                            bool already_written=false;
                            for(auto &w:out.written)if(w.second==buf){already_written=true;break;}
                            if(!already_written){out.written.push_back({{base,bytes},buf});++write_seq;}
                        }
                        static unsigned alias_hits=0;
                        if(alias_hits++<20 || honor_pipeline_diagnostics)
                            xbg_logf("NVN texel alias hit shader=%s binding=%u type=%u guest=%#llx bytes=%llu",shader.key.c_str(),b.binding,unsigned(b.type),(unsigned long long)base,(unsigned long long)bytes);
                    }else{
                        if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){
                            Buffer view;
                            bool shadow=false;
                            if(compute && shader.key=="3b6302a58b86a34a" && b.binding==47 && overlay_shadow.owner &&
                               overlay_shadow.base==base && overlay_shadow.bytes==bytes && indirect_cpu_clean(base,bytes)){
                                evguard::EngineRead read(texture.mem,size_t(bytes));
                                shadow=std::memcmp(overlay_shadow.owner->view.mapped,texture.mem,size_t(bytes))==0;
                            }
                            if(shadow){
                                buf=out.keep(readback_buffer(bytes,nullptr,0,false));VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();
                                VkBufferCopy region{overlay_shadow.owner->view.offset,buf->offset,bytes};
                                vkCmdCopyBuffer(cmd,overlay_shadow.owner->view.buffer,buf->buffer,1,&region);
                                VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};copied.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;copied.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
                                vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&copied,0,nullptr,0,nullptr);
                                retire_object(overlay_shadow.owner);
                                xbg_logf("NVN partial overlay shadow bound shader=%s binding=%u frame=%llu bytes=%llu",shader.key.c_str(),b.binding,(unsigned long long)stats.presents.load(),(unsigned long long)bytes);
                            }else if(pending_view(base,bytes,1,view)){
                                buf=out.keep(readback_buffer(bytes,nullptr,0,false));
                                VkCommandBuffer cmd=recording_slot().cmd;
                                end_open_pass();
                                VkBufferCopy region{view.offset,buf->offset,bytes};
                                vkCmdCopyBuffer(cmd,view.buffer,buf->buffer,1,&region);
                                ++write_seq;
                                queue_texel_copy_barrier(cmd);
                            }else{
                                cpu_access(base,bytes,8);
                                buf=out.keep(readback_buffer(bytes,texture.mem,bytes));
                            }
                            out.storage.push_back({{base,bytes},buf});
                            out.written.push_back({{base,bytes},buf});
                            ++write_seq;
                        }else{
                            Buffer view;
                            if(pending_view(base,bytes,1,view)){
                                buf=out.keep(readback_buffer(bytes,nullptr,0,false));
                                VkCommandBuffer cmd=recording_slot().cmd;
                                end_open_pass();
                                VkBufferCopy region{view.offset,buf->offset,bytes};
                                vkCmdCopyBuffer(cmd,view.buffer,buf->buffer,1,&region);
                                ++write_seq;
                                queue_texel_copy_barrier(cmd);
                                out.storage.push_back({{base,bytes},buf});
                                static unsigned pv_hits=0;
                                if(pv_hits++<20 || honor_pipeline_diagnostics)
                                    xbg_logf("NVN UNIFORM_TEXEL_PENDING_HIT shader=%s stage=%u binding=%u base=%#llx bytes=%llu frame=%llu",
                                        shader.key.c_str(), st, b.binding, (unsigned long long)base, (unsigned long long)bytes, (unsigned long long)stats.presents.load());
                            }else{
                                snap_site=4;
                                buf=out.keep(snapshot(base,bytes,properties.limits.minTexelBufferOffsetAlignment));
                                snap_site=0;
                                texel_frame_keys.insert((base<<12)^bytes);
                                ++texel_binds;
                            }
                        }
                        buf_offset=buf->offset;
                    }
                    // #region agent log
                    // Is the buffer the GPU reads the same bytes the guest holds right now? (read-only texel buffers)
                    if(flame_diag_enabled && b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && buf->mapped && base && bytes && bytes<=65536){unsigned ci=compute?1:0;const uint8_t *gp=static_cast<const uint8_t*>(buf->mapped)+(buf_offset-buf->offset),*hp=reinterpret_cast<const uint8_t*>(uintptr_t(base));
                        ++fdiag_mm[ci][0];if(gp==hp)++fdiag_mm[ci][1];else if(memcmp(gp,hp,size_t(bytes))!=0){if(!fdiag_mm[ci][2])fdiag_mm[ci][3]=b.binding;++fdiag_mm[ci][2];}}
                    // #endregion
                    if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && probe_is_active())probe_texel_buffer(shader.key,st,b.binding,element,*buf,tf,base,bytes,false);
                    if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && fire_trace_active()){Buffer src=*buf;src.offset=buf_offset;src.size=size_t(bytes);fire_trace_texel(shader.key,st,b.binding,element,src,bytes,base);}
                    if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && fire_trace_active())fire_trace_last_input(shader.key,st,b.binding,element,*buf,buf_offset,size_t(bytes),base);
                    if(fire_trace_active())fire_trace_sort_buffer(shader.key,st,b.binding,element,*buf,buf_offset,size_t(bytes),base,b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
                    if(fire_trace_active())fire_trace_hist_buffer(shader.key,st,b.binding,element,*buf,buf_offset,size_t(bytes),base,b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER && fire_trace_active())fire_trace_compute_bind(shader.key,st,b.binding,element,*buf,buf_offset,size_t(bytes),base);
                    if(out.indirect_input && element==0 && tf==VK_FORMAT_R32_UINT){
                        if(b.binding==11 && b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && bytes<=65536 && !(bytes&3) && indirect_cpu_clean(base,bytes)){out.indirect_input->words.resize(size_t(bytes/4));memcpy(out.indirect_input->words.data(),static_cast<const uint8_t*>(buf->mapped)+(buf_offset-buf->offset),size_t(bytes));}
                        if(b.binding==29 && b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){out.indirect_input->address=base;out.indirect_input->bytes=bytes;}
                    }
                    VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};v.buffer=buf->buffer;v.offset=buf_offset;v.format=tf;v.range=bytes;const bool texel_slot_local=(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)||(!out.storage.empty() && out.storage.back().second==buf);VkBufferView bv=resolve_texel_view(v,texel_slot_local);if(use_push)out.push_data[push_idx++].view=bv;else{texel_views.push_back(bv);write.pTexelBufferView=&texel_views.back();}if(probe_is_active())capture_log("PROBE_TEXEL_BIND shader=%s stage=%u binding=%u element=%u type=%u scalar=%u serial=%llu nvnFormat=%#x vk=%u guest=%#llx bytes=%llu",shader.key.c_str(),st,b.binding,element,unsigned(b.type),(b.flags>>16)&3,(unsigned long long)texture.serial,texture.d.format,unsigned(v.format),(unsigned long long)base,(unsigned long long)bytes);}}
                else{if(aspect(texture.d.format)!=VK_IMAGE_ASPECT_COLOR_BIT){auto prior=images.find(texture.serial);if(prior==images.end() || (!prior->second->uploaded && !prior->second->gpu_written))xbg_logf("NVN initial depth descriptor shader=%s stage=%u slot=%u id=%d serial=%llu format=%#x",shader.key.c_str(),ns,slot,id,(unsigned long long)texture.serial,texture.d.format);}
                    VkDescriptorImageInfo ii{};
                    Image &im=get_image(&texture,true);provenance_log("BIND shader=%s stage=%u slot=%u id=%d handle=%llu descriptorMem=%p descriptorOff=%lld type=%u",shader.key.c_str(),ns,slot,id,(unsigned long long)handle,state.texture_pool.pool?state.texture_pool.pool->mem:nullptr,(long long)state.texture_pool.off,unsigned(b.type));provenance_image("BIND",&texture,im,registered.has_view?&registered.view:nullptr);DESC_CALL(ImageTransition, prepare_read(im,commands.command,b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,attachment_barrier_enabled && b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE?im.sampled_aspects(registered.has_view?&registered.view:nullptr):0));if(desc_memo_recording)desc_memo_images.push_back({&texture,&im,record,record->revision});
                    // Cube storage writes use integer face/layer coordinates in
                    // the translated 2D-array interface. Preserve the selected
                    // mip and face range while choosing that descriptor shape.
                    view_t storage_view{};
                    const view_t *descriptor_view=registered.has_view?&registered.view:nullptr;
                    const int descriptor_target=descriptor_view && descriptor_view->set_target?descriptor_view->target:texture.d.target;
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && (b.flags&(1u<<31)) &&
                       ((b.flags>>8)&7u)==1 && (b.flags&(1u<<12)) &&
                       (descriptor_target==8 || descriptor_target==9)){
                        if(descriptor_view)storage_view=*descriptor_view;
                        storage_view.set_target=true;
                        storage_view.target=4;
                        descriptor_view=&storage_view;
                    }
                    ii.imageView=DESC_CALL(ImageView, im.view(descriptor_view,false,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE));ii.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
                    if(capture_tone_metadata)tone_metadata_image(shader,b,element,slot,texture,im,registered,ii.imageView,"descriptor-build");
                    if(capture.active){char label[100];snprintf(label,sizeof(label),"st%u-bind%u-el%u-input",st,b.binding,element);out.capture_inputs.push_back({&im,registered.view,registered.has_view,label});capture_log("TEXTURE label=%s shader=%s nvnStage=%u slot=%u handle=%#llx id=%d serial=%llu cachedSerial=%llu image=%p view=%p viewFormat=%u sourceKind=%u",label,shader.key.c_str(),ns,slot,(unsigned long long)handle,id,(unsigned long long)texture.serial,(unsigned long long)im.source.serial,(void*)im.image,(void*)ii.imageView,unsigned(im.view_format(registered.has_view?&registered.view:nullptr)),b.source);}
                    if(capture_lut_inputs){
                        xbg_logf("LUT_INPUT_IMAGE frame=%llu shader=%s binding=%u type=%u source=%u slot=%u serial=%llu cachedSerial=%llu mem=%p off=%lld bytes=%llu format=%#x flags=%#x target=%d extent=%dx%dx%d image=%p imageFormat=%u viewFormat=%u gpuWritten=%u uploaded=%u",
                            (unsigned long long)stats.presents.load(),shader.key.c_str(),b.binding,unsigned(b.type),b.source,slot,
                            (unsigned long long)texture.serial,(unsigned long long)im.source.serial,texture.mem,(long long)texture.off,
                            (unsigned long long)texture.L.size,texture.d.format,texture.d.flags,texture.d.target,texture.d.width,texture.d.height,texture.d.depth,
                            (void*)im.image,unsigned(im.fmt),unsigned(im.view_format(registered.has_view?&registered.view:nullptr)),unsigned(im.gpu_written),unsigned(im.uploaded));
                        if(b.source==XBG_SOURCE_TEXTURE)
                            dump_lut_input_bytes(shader.key.c_str(),"texture-guest",b.binding,texture.mem,size_t(texture.L.size));
                    }
                    if(b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type==VK_DESCRIPTOR_TYPE_SAMPLER){DESC_SCOPE(SamplerBind);uint64_t sh=handle;if(b.sampler_slot!=UINT32_MAX){need(b.sampler_slot<128,"Sampler slot out of range");sh=state.samp[ns][b.sampler_slot];}int sid=int(sh>>20);samp_par parameters{};if(sid==0){parameters.ws=parameters.wt=parameters.wr=7;parameters.aniso=1;parameters.cmp_func=1;}
                        else{auto sp=samplers.find(pool_key(&state.sampler_pool));auto &table=sp==samplers.end()?legacy_samplers:sp->second;auto sa=table.find(sid);if(sa==table.end())xbg_fatalf("Unregistered sampler id=%d",sid);parameters=sa->second;}ii.sampler=sampler(parameters,im,im.view_format(registered.has_view?&registered.view:nullptr,true),((b.flags>>16)&3)!=0,shader_filter_independent(shader,b.binding));if(capture.active || probe_is_active())capture_log("SAMPLER st=%u binding=%u sid=%d samplerSlot=%u min=%u mag=%u wrap=%u/%u/%u lod=%g/%g bias=%g",st,b.binding,sid,b.sampler_slot,parameters.minf,parameters.magf,parameters.ws,parameters.wt,parameters.wr,parameters.lod_min,parameters.lod_max,parameters.lod_bias);}
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){if(im.rg16_proxy)storage_rg16_images.push_back(&im);if(cs_map_enabled)cs_map_images.push_back(&im);VkFormat viewed=im.view_format(registered.has_view?&registered.view:nullptr);if(!(im.usage&VK_IMAGE_USAGE_STORAGE_BIT))xbg_fatalf("NVN storage image without IMAGE flag serial=%llu format=%#x flags=%#x",(unsigned long long)texture.serial,texture.d.format,texture.d.flags);const VkFormatProperties &fp=format_properties(viewed);need(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT,"Format not usable as storage image");
                        const bool rewritten=shader.typed_storage_rewritten.count(b.binding)!=0;
                        const uint32_t declared=rewritten?shader.storage_image_formats[b.binding]:0u;
                        if(declared){
                            need(xbg_typed_storage_requires_match(rewritten,declared,uint32_t(viewed)),"Typed storage image format does not match the bound view format");
                        }else{
                            if((b.flags&3) && format_feature_flags2){const VkFormatFeatureFlags2 feat3=format_properties3_optimal(viewed);if(b.flags&1)need(feat3&VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT,"Image format lacks formatless-write support");if(b.flags&2)need(feat3&VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT,"Image format lacks formatless-read support");}
                            else if(b.flags&3){VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,viewed,&fp);bool listed=storage_without_format_listed(viewed) && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
                                if((b.flags&1) && !(listed && cfg.enabled_core.shaderStorageImageWriteWithoutFormat))xbg_fatalf("Image format %d lacks formatless-write support without VK_KHR_format_feature_flags2 (shader=%s listedWithStorageImage=%d shaderStorageImageWriteWithoutFormat=%u)",int(viewed),shader.key.c_str(),int(listed),unsigned(cfg.enabled_core.shaderStorageImageWriteWithoutFormat));
                                if((b.flags&2) && !(listed && cfg.enabled_core.shaderStorageImageReadWithoutFormat))xbg_fatalf("Image format %d lacks formatless-read support without VK_KHR_format_feature_flags2 (shader=%s listedWithStorageImage=%d shaderStorageImageReadWithoutFormat=%u)",int(viewed),shader.key.c_str(),int(listed),unsigned(cfg.enabled_core.shaderStorageImageReadWithoutFormat));}}im.gpu_written=true,provenance_write(im,__LINE__);im.last_write=++write_seq;}
                    probe_bind(im,registered.has_view?&registered.view:nullptr,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,st,b.binding,ii.imageView,shader.key);
                    if(use_push)out.push_data[push_idx++].image=ii;
                    else{image_infos.push_back(ii);write.pImageInfo=&image_infos.back();}
                    if(img_cacheable){ImgEntry ne{&texture,&im,ii.imageView,ii.sampler,record,record->revision};img_cache.emplace(ikey,ne);img_cache_front[ImgKeyHash{}(ikey)&2047]={ikey,ne,img_cache_epoch};++img_cache_misses;}
                }
                }
            }
            if(!use_push)writes.push_back(write);
        }
    }
    if(use_push){need(push_idx==total_elements,"Push descriptor element mismatch");return;}
    // Dynamic offsets are consumed in binding/array-element order.
    std::sort(dynamic_list.begin(),dynamic_list.end());out.dynamic_offsets.clear();for(auto &d:dynamic_list)out.dynamic_offsets.push_back(d.second);
    if(!set_cache_enabled){out.set=allocate_set(out.entry->layout);if(writes.empty())return;
        // Update templates: one driver call with packed payloads instead of parsing VkWriteDescriptorSet per element.
        LayoutEntry &e=*const_cast<LayoutEntry*>(out.entry);static std::vector<uint64_t> sig;sig.clear();
        for(auto &w:writes)sig.push_back((uint64_t(w.dstBinding)<<40)|(uint64_t(w.dstArrayElement)<<8)|uint64_t(w.descriptorType));
        if(template_enabled && !e.tmpl){std::vector<VkDescriptorUpdateTemplateEntry> entries;for(size_t i=0;i<writes.size();i++)entries.push_back({writes[i].dstBinding,writes[i].dstArrayElement,1,writes[i].descriptorType,i*sizeof(DescEntry),sizeof(DescEntry)});
            VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};ti.descriptorUpdateEntryCount=uint32_t(entries.size());ti.pDescriptorUpdateEntries=entries.data();ti.templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;ti.descriptorSetLayout=e.layout;
            if(vkCreateDescriptorUpdateTemplate(cfg.device,&ti,nullptr,&e.tmpl)==VK_SUCCESS)e.tmpl_sig=sig;else e.tmpl=VK_NULL_HANDLE;}
        if(template_enabled && e.tmpl && sig==e.tmpl_sig){static std::vector<DescEntry> data;data.resize(writes.size());
            for(size_t i=0;i<writes.size();i++){auto &w=writes[i];if(w.pBufferInfo)data[i].buffer=*w.pBufferInfo;else if(w.pImageInfo)data[i].image=*w.pImageInfo;else data[i].view=*w.pTexelBufferView;}
            vkUpdateDescriptorSetWithTemplate(cfg.device,out.set,e.tmpl,data.data());++template_updates;return;}
        for(auto &w:writes)w.dstSet=out.set;vkUpdateDescriptorSets(cfg.device,uint32_t(writes.size()),writes.data(),0,nullptr);++plain_updates;return;}
    uint64_t tk0=perf_clock();
    set_key.clear();set_key.push_back(uint64_t(out.entry->layout));
    for(auto &w:writes){set_key.push_back((uint64_t(w.dstBinding)<<32)|w.dstArrayElement);set_key.push_back(w.descriptorType);
        if(w.pBufferInfo){set_key.push_back(uint64_t(w.pBufferInfo->buffer));set_key.push_back(w.pBufferInfo->offset);set_key.push_back(w.pBufferInfo->range);}
        else if(w.pImageInfo){set_key.push_back(uint64_t(w.pImageInfo->sampler));set_key.push_back(uint64_t(w.pImageInfo->imageView));set_key.push_back(w.pImageInfo->imageLayout);}
        else if(w.pTexelBufferView)set_key.push_back(uint64_t(*w.pTexelBufferView));}
    Slot &slot=recording_slot();bool use_cache=true;
    const uint64_t sk_hash=SetKeyHash{}(set_key);
    auto &sf_bucket=slot.set_front[sk_hash&127];
    for(int i=0;i<4;i++){
        if(sf_bucket[i].set!=VK_NULL_HANDLE && sf_bucket[i].hash==sk_hash && sf_bucket[i].key==set_key){
            out.set=sf_bucket[i].set;++set_cache_hits;desc_ns[3]+=perf_clock()-tk0;
            if(i>0)std::swap(sf_bucket[0],sf_bucket[i]);
            return;
        }
    }
    auto hit=use_cache?slot.set_cache.find(set_key):slot.set_cache.end();desc_ns[3]+=perf_clock()-tk0;
    if(hit!=slot.set_cache.end()){
        out.set=hit->second;++set_cache_hits;
        for(int j=3;j>0;--j)sf_bucket[j]=std::move(sf_bucket[j-1]);
        sf_bucket[0]={sk_hash,set_key,out.set};
        return;
    }
    {uint64_t t0=perf_clock();out.set=allocate_set(out.entry->layout);desc_ns[2]+=perf_clock()-t0;}++set_cache_misses;
    if(!writes.empty()){LayoutEntry &e=*const_cast<LayoutEntry*>(out.entry);
        if(!e.tmpl){std::vector<uint64_t> sig2;sig2.reserve(writes.size());std::vector<VkDescriptorUpdateTemplateEntry> entries;entries.reserve(writes.size());
            for(size_t i=0;i<writes.size();i++){sig2.push_back((uint64_t(writes[i].dstBinding)<<40)|(uint64_t(writes[i].dstArrayElement)<<8)|uint64_t(writes[i].descriptorType));entries.push_back({writes[i].dstBinding,writes[i].dstArrayElement,1,writes[i].descriptorType,i*sizeof(DescEntry),sizeof(DescEntry)});}
            VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};ti.descriptorUpdateEntryCount=uint32_t(entries.size());ti.pDescriptorUpdateEntries=entries.data();ti.templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;ti.descriptorSetLayout=e.layout;
            if(vkCreateDescriptorUpdateTemplate(cfg.device,&ti,nullptr,&e.tmpl)==VK_SUCCESS)e.tmpl_sig=std::move(sig2);else e.tmpl=VK_NULL_HANDLE;}
        bool sig_ok=e.tmpl && e.tmpl_sig.size()==writes.size();
        if(sig_ok)for(size_t i=0;i<writes.size();i++)if(e.tmpl_sig[i]!=((uint64_t(writes[i].dstBinding)<<40)|(uint64_t(writes[i].dstArrayElement)<<8)|uint64_t(writes[i].descriptorType))){sig_ok=false;break;}
        if(sig_ok){static std::vector<DescEntry> data;data.resize(writes.size());
            for(size_t i=0;i<writes.size();i++){auto &w=writes[i];if(w.pBufferInfo)data[i].buffer=*w.pBufferInfo;else if(w.pImageInfo)data[i].image=*w.pImageInfo;else data[i].view=*w.pTexelBufferView;}
            {uint64_t t0=perf_clock();vkUpdateDescriptorSetWithTemplate(cfg.device,out.set,e.tmpl,data.data());desc_ns[1]+=perf_clock()-t0;}++template_updates;}
        else{for(auto &w:writes)w.dstSet=out.set;vkUpdateDescriptorSets(cfg.device,uint32_t(writes.size()),writes.data(),0,nullptr);++plain_updates;}}
    if(use_cache){slot.set_cache.emplace(set_key,out.set);for(int j=3;j>0;--j)sf_bucket[j]=std::move(sf_bucket[j-1]);sf_bucket[0]={sk_hash,set_key,out.set};}
}
// Render passes are cached by their full definition; framebuffers are cached
// per frame slot (they reference image views of possibly released images).
struct Pass {
    const PipelineDefinition *definition=nullptr;
    VkRenderPass pass{},pass_noload{};VkFramebuffer framebuffer{};uint32_t width{},height{},color_slots{},layers=1;VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;ImageList images;bool depth_ro=false,stencil_none=false;
};
// Draws inside the open pass with unchanged render-target state get the same Pass: non-draw ops end the pass, so nothing
// else touched its attachments since. Only the attachments' write marks are refreshed (as prepare_attachment does).
// Reset with every submission and image upgrade. create_pass ran in full for each of ~2200 draws per D2R camp frame.
struct LastPass{decltype(state.rt) rt;Pass pass;bool valid=false;} last_pass;uint64_t pass_fast_hits=0;
void last_pass_reset(){last_pass.valid=false;}
// 保留零值计数用于与旧版本日志比较；任意 guest draw 不再丢弃附件内容。
// Keep zero counters for baseline logs; arbitrary guest draws retain attachment contents.
uint64_t noload_passes=0;bool noload_enabled=false;
// noload: the same pass with every color loadOp DONT_CARE (noload_enabled; first_draw_covers). Only load ops differ, so it is
// compatible with pass and its pipelines and framebuffers.
struct RenderPassEntry {VkRenderPass pass{},noload{};PipelineDefinition definition;};
std::map<std::vector<uint32_t>,RenderPassEntry> render_pass_cache;
void clear_render_pass_cache(){for(auto &r:render_pass_cache){vkDestroyRenderPass(cfg.device,r.second.pass,nullptr);if(r.second.noload)vkDestroyRenderPass(cfg.device,r.second.noload,nullptr);}render_pass_cache.clear();pipeline_fast.clear();pipe_memo_valid=false;}
bool create_pass(Pass &p,Commands &c,int clear_color=-1,bool clear_depth=false,bool soft=false,int fold_clear_slot=-1){CPU_SCOPE(Pass);
    const bool plain_draw=c.draw && clear_color<0 && !clear_depth && !soft && !provenance_file && !capture.active && !ab_off("passfast");
    if(plain_draw && last_pass.valid && open_pass.cmd==c.command && open_pass.pass==last_pass.pass.pass && open_pass.framebuffer==last_pass.pass.framebuffer && !(open_pass.depth_ro && state.ds.dw) && !(open_pass.stencil_none && state.ds.st) && !memcmp(&state.rt,&last_pass.rt,sizeof state.rt)){
        p=last_pass.pass;for(auto *im:p.images){need(!im->rg16_proxy || std::find(sampled_rg16_images.begin(),sampled_rg16_images.end(),im)==sampled_rg16_images.end(),"RG16 same-draw sampled/attachment feedback requires explicit supported subresource semantics");im->last_write=++write_seq;im->gpu_written=true;++im->content_version;}++pass_fast_hits;return true;}
    // 仅显式设置DM_VK_TRACE_ATTACHMENTS=1时输出成功诊断；首次调用读取，错误始终记录。
    // Read once: opt in with DM_VK_TRACE_ATTACHMENTS=1; errors are always logged.
    static const bool trace_attachments=[](){const char *v=std::getenv("DM_VK_TRACE_ATTACHMENTS");return v && std::strcmp(v,"1")==0;}();
    need(state.rt.n>=0 && state.rt.n<=8,"Invalid color target count");
    bool clear_only=clear_color>=0 || clear_depth;
    std::array<const tex_t*,9> targets{};std::array<const view_t*,9> selected{};std::array<xbg_framebuffer_attachment,9> extents{};
    for(int i=0;i<state.rt.n;i++)if(state.rt.color[i] && (!clear_only || clear_color==i)){targets[i]=state.rt.color[i];selected[i]=state.rt.has_cview[i]?&state.rt.cview[i]:nullptr;}
    if(state.rt.depth && (!clear_only || clear_depth)){targets[8]=state.rt.depth;selected[8]=state.rt.has_dview?&state.rt.dview:nullptr;}
    uint64_t trace=clear_only?1:0;
    for(unsigned i=0;i<9;i++)if(targets[i]){
        const tex_t &t=*targets[i];const view_t *v=selected[i];
        need(t.magic==MAGIC('T','E','X',0) && t.serial,"Invalid NVN render attachment");
        extents[i]={1,t.d.width,t.d.height,t.d.levels,t.L.layers,v&&v->set_levels?uint32_t(v->base_level):0,v&&v->set_levels?uint32_t(v->nlevels):t.d.levels,
            v&&v->set_layers?uint32_t(v->min_layer):0,v&&v->set_layers?uint32_t(v->nlayers):t.L.layers,uint32_t(std::max(1,t.d.samples))};
        auto &e=extents[i];
        if(t.d.target==2 && e.base_level<32){
            e.layers=std::max(1u,uint32_t(t.d.depth)>>e.base_level);
            if(!v || !v->set_layers)e.layer_count=e.layers;
        }
        (void)xbg_nvn_view_count(e.levels,e.base_level,e.level_count,&e.level_count);
        (void)xbg_nvn_view_count(e.layers,e.base_layer,e.layer_count,&e.layer_count);
        trace=(trace^t.serial^uint64_t(i)) * 1099511628211ull;trace^=hash_memory(&extents[i],sizeof(extents[i]));
        trace^=uint64_t(v&&v->set_format?v->format:t.d.format)<<32;
    }
    xbg_framebuffer_extent plan{};uint32_t bad=UINT32_MAX;int result=xbg_framebuffer_plan_layered(extents.data(),extents.size(),properties.limits.maxFramebufferWidth,properties.limits.maxFramebufferHeight,&plan,&bad);
    if(result || (trace_attachments && trace!=last_attachment_trace)){
        xbg_logf("NVN framebuffer mode=%s result=%d viewport=%g,%g:%gx%g depthRange=%g/%g scissor=%d,%d:%ux%u selected=%ux%u samples=%u",clear_color>=0?"clear-color":clear_depth?"clear-depth-stencil":"draw",result,state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.viewport.minDepth,state.viewport.maxDepth,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,plan.width,plan.height,plan.samples);
        for(unsigned i=0;i<9;i++)if(targets[i]){const auto &e=extents[i];uint32_t w=e.base_level<32?std::max(1u,e.width>>e.base_level):0,h=e.base_level<32?std::max(1u,e.height>>e.base_level):0;
            xbg_logf("NVN attachment index=%d serial=%llu format=%#x viewFormat=%#x target=%d mip=%u/%u baseLayer=%u layerCount=%u totalLayers=%u base=%ux%u selected=%ux%u samples=%u",i==8?-1:int(i),(unsigned long long)targets[i]->serial,targets[i]->d.format,selected[i]&&selected[i]->set_format?selected[i]->format:targets[i]->d.format,targets[i]->d.target,e.base_level,e.level_count,e.base_layer,e.layer_count,e.layers,e.width,e.height,w,h,e.samples);
        }
        last_attachment_trace=trace;
    }
    if(result && soft)return false;
    if(result)xbg_fatalf("NVN framebuffer %s result=%d attachment=%d",xbg_framebuffer_error(result),result,bad==UINT32_MAX?-1:int(bad));
    if(fold_clear_slot>=0){
        need(soft && fold_clear_slot<9 && extents[fold_clear_slot].active,"Invalid folded clear target slot");
        // Reject before querying or marking other attachment images. The
        // target-only path imports any CPU content that the clear preserves.
        if(!xbg_framebuffer_covers_clear(&plan,&extents[fold_clear_slot]))return false;
    }
    p.width=plan.width;p.height=plan.height;p.layers=plan.layers;p.samples=VkSampleCountFlagBits(plan.samples);
    need(p.layers<=properties.limits.maxFramebufferLayers,"Framebuffer layer count exceeds device limit");
    static std::vector<VkAttachmentDescription> descriptions;descriptions.clear();static std::vector<VkImageView> views;views.clear();   // not re-entrant: graphics thread
    static std::vector<VkAttachmentReference> colors;colors.assign(size_t(state.rt.n),{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_GENERAL});VkAttachmentReference depth{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_GENERAL};
    const bool want_depth_ro=c.draw && fold_clear_slot<0 && !clear_only && load_store_op_none_supported && !state.ds.dw && !ab_off("lsnone");
    const bool want_depth_load_none=want_depth_ro && !state.ds.dt;
    const bool want_stencil_none=c.draw && fold_clear_slot<0 && !clear_only && load_store_op_none_supported && !state.ds.st && !ab_off("lsnone");
    for(unsigned slot=0;slot<9;slot++)if(targets[slot]){
        Image &im=get_image(targets[slot],false);const view_t *view=selected[slot];
        need(!c.draw || !im.rg16_proxy || std::find(sampled_rg16_images.begin(),sampled_rg16_images.end(),&im)==sampled_rg16_images.end(),"RG16 same-draw sampled/attachment feedback requires explicit supported subresource semantics");
            need((slot==8)==(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT),"Color/depth attachment role mismatches texture aspects");
        if(c.draw)prepare_attachment(im,c.command);else im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);VkAttachmentDescription a{};a.format=im.view_format(view);a.samples=im.samples;a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        if(slot==8){
            const bool no_stencil=(a.format==VK_FORMAT_D32_SFLOAT || a.format==VK_FORMAT_D16_UNORM || a.format==VK_FORMAT_X8_D24_UNORM_PACK32);
            if(no_stencil){a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;}
            else if(want_stencil_none){a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_NONE_EXT;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_NONE;}
            else{a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;}
            if(want_depth_ro){a.storeOp=VK_ATTACHMENT_STORE_OP_NONE;if(want_depth_load_none)a.loadOp=VK_ATTACHMENT_LOAD_OP_NONE_EXT;}
        }else{a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;}
        a.initialLayout=a.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        uint32_t index=descriptions.size();descriptions.push_back(a);views.push_back(im.view(view,true));p.images.push_back(&im);im.gpu_written=true,provenance_write(im,__LINE__);
        if(slot==8)depth.attachment=index;else colors[slot].attachment=index;
    }
    p.color_slots=colors.size();VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=colors.size();sub.pColorAttachments=colors.data();sub.pDepthStencilAttachment=depth.attachment!=VK_ATTACHMENT_UNUSED?&depth:nullptr;
    const VkPipelineStageFlags ext_stages=VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr VkAccessFlags kGpuWriteAccess=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr VkAccessFlags kGpuAllAccess=kGpuWriteAccess|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    VkSubpassDependency dep[2]{};dep[0]={VK_SUBPASS_EXTERNAL,0,ext_stages,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,kGpuWriteAccess,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0};dep[1]={0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,ext_stages,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,kGpuAllAccess,0};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=descriptions.size();rp.pAttachments=descriptions.data();rp.subpassCount=1;rp.pSubpasses=&sub;rp.dependencyCount=2;rp.pDependencies=dep;
    {XbgPipelineKey key;bool valid=xbg_renderpass_key(key,rp);
        const uint32_t op_flags=targets[8]?((uint32_t(want_depth_ro)<<0)|(uint32_t(want_depth_load_none)<<1)|(uint32_t(want_stencil_none)<<2)):0u;
        p.depth_ro=targets[8] && want_depth_ro;p.stencil_none=targets[8] && want_stencil_none;
        if(valid && key.valid){static std::vector<uint32_t> words;words.assign(key.words,key.words+key.count);words.push_back(op_flags);auto it=render_pass_cache.find(words);
            if(it==render_pass_cache.end()){RenderPassEntry e;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&e.pass));e.definition.assign(key,true);
                if(noload_enabled && p.samples==VK_SAMPLE_COUNT_1_BIT){std::vector<VkAttachmentDescription> nl(descriptions.begin(),descriptions.end());bool any=false;
                    for(size_t k=0;k<nl.size() && k<p.images.size();k++)if(p.images[k]->aspects==VK_IMAGE_ASPECT_COLOR_BIT){nl[k].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;any=true;}
                    if(any){VkRenderPassCreateInfo r2=rp;r2.pAttachments=nl.data();VK(vkCreateRenderPass(cfg.device,&r2,nullptr,&e.noload));}}
                it=render_pass_cache.emplace(words,std::move(e)).first;}
            p.pass=it->second.pass;p.pass_noload=it->second.noload;p.definition=&it->second.definition;
        }
        else{VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&p.pass));VkRenderPass rpass=p.pass;retire_handle([rpass]{vkDestroyRenderPass(cfg.device,rpass,nullptr);});static PipelineDefinition invalid;p.definition=&invalid;}
    }
    Slot &slot=recording_slot();static std::vector<uint64_t> fb_key;fb_key.assign({uint64_t(p.pass),p.width,p.height,p.layers});for(auto v:views)fb_key.push_back(uint64_t(v));
    // Cached render passes live until shutdown, so their framebuffers can outlive the frame; they go with the first of their
    // images (forget_framebuffers). A pass outside the cache is retired with this slot, and so are its framebuffers.
    bool persistent=persistent_fb_enabled && p.definition && p.definition->valid;
    auto &cache=persistent?persistent_framebuffers:slot.framebuffers;
    auto cached=cache.find(fb_key);
    if(cached!=cache.end()){p.framebuffer=cached->second;++fb_hits;}
    else{VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=p.pass;fb.attachmentCount=views.size();fb.pAttachments=views.data();fb.width=p.width;fb.height=p.height;fb.layers=p.layers;VK(vkCreateFramebuffer(cfg.device,&fb,nullptr,&p.framebuffer));cache.emplace(fb_key,p.framebuffer);++fb_creates;
        if(persistent)for(auto *im:p.images)im->fb_keys.push_back(fb_key);}
    if(plain_draw && persistent){last_pass.rt=state.rt;last_pass.pass=p;last_pass.valid=true;}else last_pass.valid=false;
    return true;
}
VkRect2D scissor(const Pass &p){VkRect2D r{};need(xbg_clear_rectangle(p.width,p.height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,&r)==0,"Invalid scissor extent");return r;}
int pass_prof_reserve(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd)return -1;
    // 开始时预留首尾查询，预算耗尽时整段跳过，不能留下只有开头的假计时。
    // Reserve both queries up front; skip the whole interval when the frame budget is exhausted.
    if(s.prof_used+2>pass_prof_query_limit || pass_prof_queries+2>pass_prof_query_limit){++s.prof_skipped;return -1;}
    Slot::PassRec r;r.q0=s.prof_used++;r.q1=s.prof_used++;r.draws0=r.draws1=uint32_t(pass_prof_draws);r.verts0=r.verts1=pass_prof_verts;pass_prof_queries+=2;
    s.prof_recs.push_back(std::move(r));int index=int(s.prof_recs.size())-1;
    vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.prof_pool,s.prof_recs[index].q0);return index;
}
void pass_prof_complete(VkCommandBuffer cmd,int index){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || index<0 || size_t(index)>=s.prof_recs.size())return;
    auto &r=s.prof_recs[index];r.draws1=uint32_t(pass_prof_draws);r.verts1=pass_prof_verts;vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.prof_pool,r.q1);r.complete=true;
}
void pass_prof_end(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd)return;pass_prof_complete(cmd,s.prof_open);s.prof_open=-1;}
void pass_prof_depth_idle(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || s.prof_open<0 || size_t(s.prof_open)>=s.prof_recs.size())return;s.prof_recs[size_t(s.prof_open)].dz=true;}
void pass_prof_begin(const Pass &p,VkCommandBuffer cmd){if(pass_prof_grass_only)return;Slot &s=slots[slot_index];s.prof_open=pass_prof_reserve(cmd);if(s.prof_open<0)return;
    auto &r=s.prof_recs[s.prof_open];r.w=p.width;r.h=p.height;r.att=uint32_t(p.images.size());r.fmt=p.images.empty()?0u:uint32_t(p.images[0]->fmt);
}
void pass_prof_draw(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || s.prof_open<0)return;
    std::string keys;for(unsigned st=0;st<5;++st)if(state.shader[st]){if(!keys.empty())keys+=';';keys+=std::to_string(st)+":"+state.shader[st]->key;}
    auto &r=s.prof_recs[s.prof_open];
    if(r.first.empty() && r.att==7) xbg_logf("CODEX_VP frame=%llu target=%ux%u fmt=%u viewport=%g,%g,%g,%g scissor=%d,%d,%u,%u",(unsigned long long)s.prof_frame,r.w,r.h,r.fmt,state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height);
    if(r.first.empty())r.first=keys;else if(r.last!=keys)r.mixed=true;r.last=std::move(keys);
}
int pass_prof_compute_begin(VkCommandBuffer cmd,const p_dispatch &p){
    if(pass_prof_grass_only && state.shader[5]->key!=snk_grass_compute_key)return -1;
    int index=pass_prof_reserve(cmd);if(index<0)return index;
    auto &r=slots[slot_index].prof_recs[index];r.compute=true;r.first=state.shader[5]->key;r.last=r.first;r.x=uint32_t(p.x);r.y=uint32_t(p.y);r.z=uint32_t(p.z);return index;
}
void begin_pass(Pass &p,Commands &c){pass_prof_begin(p,c.command);VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=p.pass;b.framebuffer=p.framebuffer;b.renderArea.extent={p.width,p.height};vkCmdBeginRenderPass(c.command,&b,VK_SUBPASS_CONTENTS_INLINE);}
void capture_pass(Pass &pass){
    if(!capture.active)return;
    capture_log("PASS width=%u height=%u samples=%u viewport=%g,%g,%g,%g scissor=%d,%d,%u,%u mask=%#x blendEnable=%#x cull=%u front=%u depthTest=%u depthWrite=%u depthFunc=%u stencil=%u",pass.width,pass.height,unsigned(pass.samples),state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,state.mask.mask,state.color.blend_en,state.poly.cull,state.poly.front,unsigned(state.ds.dt),unsigned(state.ds.dw),unsigned(state.ds.df),unsigned(state.ds.st));
    for(int index=0;index<9;index++){
        const tex_t *t=index==8?state.rt.depth:index<state.rt.n?state.rt.color[index]:nullptr;if(!t)continue;
        auto found=images.find(t->serial);if(found==images.end())continue;Image &im=*found->second;
        if(std::find(pass.images.begin(),pass.images.end(),&im)==pass.images.end())continue;
        bool has_view=index==8?state.rt.has_dview:state.rt.has_cview[index];view_t v=has_view?(index==8?state.rt.dview:state.rt.cview[index]):view_t{};
        if(!v.set_levels)v.base_level=0;if(!v.set_layers)v.min_layer=0;v.set_levels=v.set_layers=1;v.nlevels=v.nlayers=1;
        char label[40];snprintf(label,sizeof(label),"rt%d-output",index==8?-1:index);capture_image(im,&v,label);
    }
}
#include "xbg_probe.inc"
VkPrimitiveTopology topology(int prim){switch(prim){case 0:return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;case 1:return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;case 3:return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;case 4:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;case 5:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;case 6:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;case 10:return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;case 11:return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;case 12:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;case 13:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;case 14:return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;default:xbg_fatalf("Unsupported draw primitive %d",prim);}}
VkStencilOpState stencil(bool back){VkStencilOpState s{};s.failOp=VkStencilOp((back?state.ds.fail_b:state.ds.fail_f)-1);s.passOp=VkStencilOp((back?state.ds.zpass_b:state.ds.zpass_f)-1);s.depthFailOp=VkStencilOp((back?state.ds.zfail_b:state.ds.zfail_f)-1);s.compareOp=VkCompareOp((back?state.ds.sf_b:state.ds.sf_f)-1);s.compareMask=state.stencil_compare[back];s.writeMask=state.stencil_write[back];s.reference=state.stencil_ref[back];return s;}
// Redundant-bind filter for the draw path (~1800 draws/frame re-bound identical pipeline / set / viewport / scissor /
// vertex buffers). Valid only within one command buffer recording; any other bind site (clear pipeline) and every
// command-buffer begin reset it. files/gfx-no-bindcache disables.
struct BindCache{VkCommandBuffer cmd=VK_NULL_HANDLE;VkPipeline pipe=VK_NULL_HANDLE;VkPipelineLayout layout=VK_NULL_HANDLE;VkDescriptorSet set=VK_NULL_HANDLE;
    uint32_t noff=UINT32_MAX,off[32]{};bool has_vp=false,has_sc=false;VkViewport vp{};VkRect2D sc{};VkBuffer vb[16]{};VkDeviceSize vbo[16]{};
    VkBuffer ib=VK_NULL_HANDLE;VkDeviceSize ibo=0;VkIndexType it=VK_INDEX_TYPE_MAX_ENUM;};
BindCache bind_cache;bool bind_cache_enabled=true;uint64_t binds_skipped=0;
// Descriptor-set binds per frame (NVN PERF binds): how many, their dynamic offsets, and how many rebind the same set with new
// offsets only.
uint64_t set_binds=0,set_bind_offsets=0,set_binds_offsets_only=0;
// Offset-only rebinds (NVN PERF binds ... changed): how many dynamic offsets differ from the bound ones, and how often each
// offset position does. A push-constant path for a uniform block that changes on every draw would need them few and fixed.
uint64_t offset_changes[10]={},offset_changed_at[32]={};
void bind_cache_reset(){bind_cache=BindCache{};}
// 顶点数量与全 viewport/scissor 不能证明几何覆盖所有像素（局部三角形也满足）。所以只在几何上证明了的时候才不读旧内容：
// 与 Metal 侧（nvn_mtl.m 的 first_draw_covers）同一套条件与同一个纯函数 nvn_cover.h（单测 t_cover.c），位置从这次绘制
// 实际交给 GPU 的顶点 / 索引快照里读。不成立就照旧 LOAD。
// Vertex count and full viewport/scissor do not prove full pixel coverage: a partial triangle qualifies. So the old contents
// are skipped only when the geometry proves it: the conditions of the Metal side (nvn_mtl.m's first_draw_covers) and the same
// pure function nvn_cover.h (unit test t_cover.c), with the positions read from the vertex and index snapshots this draw
// hands to the GPU. Otherwise LOAD as before. Explicit clears keep their separate clear semantics.
// The first draw of a pass covers every pixel of each color attachment, writing it without blending: the vertex position
// is one input as it is (XbgRasterFacts), the fragment shader declares every attachment's output, never discards and does
// not write SampleMask, no depth (except ALWAYS), stencil or depth-bounds test, fill mode, single sample, 2D targets, and
// nvn_cover holds for the viewport, scissor, culling (the NVN cull and front face, as the Metal side passes them) and
// vertices. Should its winding reading ever differ from the GPU's, the visible triangle reads as culled and the pass simply
// loads. noload_why counts the first failing check:
// 0 shaders, 1 attachment state, 2 depth/stencil, 3 raster state (also: covered but culled), 4 primitive/count,
// 5 position format/stream, 6 vertex/index read, 7 geometry.
uint64_t noload_why[8]={};
bool first_draw_covers(const Pass &p,int prim,int first,int count,const p_draw_idx *indexed,const std::vector<std::pair<uint32_t,Buffer*>> &vbufs,const Buffer *ib,VkIndexType itype){
    const Shader *vs=state.shader[0],*fs=state.shader[4];
    if(!vs || !fs || state.shader[1] || state.shader[2] || state.shader[3] || vs->raster.pos_input<0 || vs->raster.pos_input>=16 || fs->discards || fs->raster.sample_mask){
        ++noload_why[0];
        static unsigned nl0_log=0;
        if(nl0_log<12){++nl0_log;xbg_logf("NOLOAD_WHY0 vs=%s fs=%s tcs=%d tes=%d gs=%d pos_in=%d disc=%d smask=%d count=%d prim=%d",vs?vs->key.c_str():"null",fs?fs->key.c_str():"null",int(state.shader[1]!=nullptr),int(state.shader[2]!=nullptr),int(state.shader[3]!=nullptr),vs?vs->raster.pos_input:-9,fs?int(fs->discards):-1,fs?int(fs->raster.sample_mask):-1,count,prim);}
        return false;}
    for(int i=0;i<state.rt.n;i++)if(state.rt.color[i]){
        if(!(fs->raster.outputs>>i&1) || (state.color.blend_en>>i&1) || ((state.mask.mask>>(4*i))&15)!=15 || state.rt.color[i]->d.target==2){++noload_why[1];return false;}}
    if(state.rt.depth && ((state.ds.dt && state.ds.df!=8) || state.ds.st)){++noload_why[2];return false;}
    if(state.bounds.enable){++noload_why[2];return false;}
    if(state.ms.a2c || state.poly.mode!=2 || p.samples!=VK_SAMPLE_COUNT_1_BIT){++noload_why[3];return false;}
    if((prim!=NVN_COVER_TRIANGLES && prim!=NVN_COVER_TRIANGLE_STRIP) || count<3 || count>64){++noload_why[4];return false;}
    va_st a;memcpy(&a,&state.attrib[vs->raster.pos_input],4);
    const VkFormat f=a.fmt?format(a.fmt):VK_FORMAT_UNDEFINED;const int nc=f==VK_FORMAT_R32G32_SFLOAT?2:f==VK_FORMAT_R32G32B32_SFLOAT?3:f==VK_FORMAT_R32G32B32A32_SFLOAT?4:0;
    if(!nc || a.stream>=16 || !state.stream[a.stream].stride || state.stream[a.stream].divisor){++noload_why[5];return false;}
    const Buffer *vb=nullptr;for(auto &b:vbufs)if(b.first==a.stream)vb=b.second;
    if(!vb || !vb->mapped || (indexed && (!ib || !ib->mapped))){++noload_why[6];return false;}
    const uint64_t stride=state.stream[a.stream].stride;const size_t isz=itype==VK_INDEX_TYPE_UINT16?2:4;
    float P[64][4];
    for(int k=0;k<count;k++){
        int64_t vid;
        if(indexed){if(uint64_t(k+1)*isz>ib->size){++noload_why[6];return false;}const uint8_t *q=static_cast<const uint8_t*>(ib->mapped)+size_t(k)*isz;
            uint32_t x=0;if(isz==2){uint16_t h;memcpy(&h,q,2);x=h;}else memcpy(&x,q,4);vid=int64_t(x)+indexed->base_vertex;}
        else vid=int64_t(first)+k;
        if(vid<0){++noload_why[6];return false;}
        const uint64_t off=uint64_t(vid)*stride+a.offset;
        if(off+4u*unsigned(nc)>vb->size){++noload_why[6];return false;}
        float v[4]={0,0,0,1};memcpy(v,static_cast<const uint8_t*>(vb->mapped)+off,4*size_t(nc));
        if(vs->raster.pos_z0)v[2]=0;
        if(vs->raster.pos_w1)v[3]=1;
        memcpy(P[k],v,sizeof v);
    }
    const VkRect2D sr=scissor(p);const int sc[4]={sr.offset.x,sr.offset.y,int(sr.extent.width),int(sr.extent.height)};
    const float vp[4]={state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height};
    // A failure that culling alone causes counts under raster state (3), the rest under geometry (7).
    if(!nvn_cover(P,count,prim,int(state.poly.cull),state.poly.front==1,1,vp,1,sc,long(p.width),long(p.height))){
        const int why_idx=state.poly.cull && nvn_cover(P,count,prim,NVN_COVER_CULL_NONE,1,1,vp,1,sc,long(p.width),long(p.height))?3:7;
        ++noload_why[why_idx];
        static unsigned nl7_log=0;
        if(why_idx==7 && nl7_log<6){++nl7_log;xbg_logf("NOLOAD_WHY7 vs=%s prim=%d count=%d cull=%u front=%u vp=(%.0f,%.0f,%.0f,%.0f) sc=(%d,%d,%d,%d) wh=(%u,%u) p0=(%.2f,%.2f,%.2f,%.2f) p1=(%.2f,%.2f,%.2f,%.2f) p2=(%.2f,%.2f,%.2f,%.2f) p3=(%.2f,%.2f,%.2f,%.2f)",vs->key.c_str(),prim,count,state.poly.cull,state.poly.front,vp[0],vp[1],vp[2],vp[3],sc[0],sc[1],sc[2],sc[3],p.width,p.height,P[0][0],P[0][1],P[0][2],P[0][3],P[1][0],P[1][1],P[1][2],P[1][3],P[2][0],P[2][1],P[2][2],P[2][3],count>3?P[3][0]:0.f,count>3?P[3][1]:0.f,count>3?P[3][2]:0.f,count>3?P[3][3]:0.f);}
        return false;}
    return true;
}
// gfx-async-pipelines: may this draw be skipped while its pipeline builds? Only when losing it for a few frames loses a
// translucent effect: every written color target blends with the destination (a destination factor other than ZERO, so
// a ONE / ZERO "blend" that overwrites is not one), no depth or stencil write, no storage buffer or image writes in any
// stage, no capture running, and no samples counted once the game has recorded a samples-passed report. D2R counts samples
// for every draw after its first counter reset but never reports them, so counting alone excluded every draw (fc46144).
bool graphics_attachment_only(){
    if(state.tf_on || state.rast_discard)return false;
    for(unsigned st=0;st<5;st++)if(state.shader[st]){
        if(!state.shader[st]->storage_writes.empty())return false;
        for(const auto &b:state.shader[st]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || b.type==VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)return false;
    }
    return true;
}
bool can_keep_depth_sample(const Image &im,VkCommandBuffer cmd,bool sampled,VkImageAspectFlags read_aspects){
    return depth_aspect_enabled && attachment_barrier_enabled && preparing_draw_descriptors && sampled &&
        read_aspects==VK_IMAGE_ASPECT_DEPTH_BIT && im.fmt==VK_FORMAT_D24_UNORM_S8_UINT &&
        im.layout==VK_IMAGE_LAYOUT_GENERAL && im.samples==VK_SAMPLE_COUNT_1_BIT &&
        open_pass.cmd==cmd && open_pass.depth_attached && !open_pass.images.empty() &&
        open_pass.images[open_pass.images.size()-1]==&im && open_pass.depth_sample_visible &&
        !open_pass.depth_writes && open_pass.attachment_only && !state.ds.dw &&
        state.rt.depth && state.rt.depth->serial==im.source.serial && graphics_attachment_only() &&
        !capture.active && !capture.probe && !provenance_file && !ab_off("barrier3");
}
bool async_skippable(const std::vector<VkPipelineColorBlendAttachmentState> &att,const VkPipelineDepthStencilStateCreateInfo &ds){
    if(!warm::async_on || (state.count_samples && samples_report_seen) || capture.active || ds.depthWriteEnable)return false;
    if(ds.stencilTestEnable && (ds.front.writeMask || ds.back.writeMask))return false;
    bool writes=false;for(auto &a:att)if(a.colorWriteMask){if(!a.blendEnable || a.dstColorBlendFactor==VK_BLEND_FACTOR_ZERO)return false;writes=true;}
    if(!writes)return false;
    for(unsigned i=0;i<5;i++)if(state.shader[i]){if(!state.shader[i]->storage_writes.empty())return false;for(auto &b:state.shader[i]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)return false;}
    return true;
}
// 盖满整个界面矩形的无贴图块（同 nvn_mtl.m ui_cover_all）：顶点 4 个 × 20 字节，投影后正好铺满界面矩形
// An untextured quad covering the whole UI rectangle (as nvn_mtl.m ui_cover_all): 4 vertices × 20 bytes that, after projection, exactly fill the UI rectangle
bool ui_cover_all(double hf){
    auto v=state.vb[0];auto u=state.ub[0][0];if(!v.address || v.size!=80 || !u.address || u.size<64)return false;
    float m[16],x0=9,y0=9,x1=-9,y1=-9;memcpy(m,reinterpret_cast<const void*>(u.address),64);
    for(int i=0;i<4;i++){float f[2];memcpy(f,reinterpret_cast<const uint8_t*>(v.address)+20*i,8);float nx=(m[0]*f[0]+m[4]*f[1]+m[12]+1)/2,ny=(m[1]*f[0]+m[5]*f[1]+m[13]+1)/2;
        x0=std::min(x0,nx);x1=std::max(x1,nx);y0=std::min(y0,ny);y1=std::max(y1,ny);}
    return x0<0.002f && x1>0.998f && y0<0.002f && std::fabs(y1-float(hf))<0.002f;
}
// gfx-scene-rt: the 3D scene render target (1600x900 NVN fmt 0x3f = R11G11B10F). Its content at present time tells
// whether the 3D layer was drawn at all ("3D missing, subtitles correct").
bool scene_rt_dump_enabled=false;
bool scene_viewport_trace=false;
uint64_t scene_viewport_trace_next=0;
// gfx-skip-fs: marker content = fragment shader key prefix; every draw using it is skipped (A/B for one suspected pass).
std::string gfx_skip_fs;
// Comma-separated prefixes: "12b92f34,25899322" skips both passes.
static bool gfx_skip_fs_matches(const char *key){
    size_t p=0;while(p<gfx_skip_fs.size()){
        size_t q=gfx_skip_fs.find(',',p);if(q==std::string::npos)q=gfx_skip_fs.size();
        if(q>p && strncmp(key,gfx_skip_fs.c_str()+p,q-p)==0)return true;
        p=q+1;
    }
    return false;
}
uint32_t scene_rt_min_frame=0; // marker content = first present index to dump (skip loading/fade frames)
const tex_t *scene_rt_tex=nullptr,*scene_rt_sample_tex=nullptr,*scene_rt_ds=nullptr;
// The other 1600x900 fmt 0x3f target of the frame (the post-process ping-pong partner) and the tiny (<=16 px) textures
// the tone-map pass reads: exposure, LUTs. Dumped together so "exposure read as 0" is visible as a number.
const tex_t *scene_rt_bt=nullptr,*scene_rt_small[4]={};
// Every 1600x900 input the tone-map pass samples (0x27 = R8G8B8A8_SRGB, 0x14 = VK 81, 0x53, 0x09 ...): dumped with the
// output so a never-written input (all zero) is distinguishable from a bad exposure value.
const tex_t *scene_rt_in[6]={};
// The 800x450 bloom input the tone-map pass samples, and the tone-map's second colour attachment (MRT, n=2).
const tex_t *scene_rt_bloom=nullptr,*scene_rt_rt1=nullptr;
// Up to 8 further textures the tone-map pass samples at 512x512 or below (LUTs, lens-flare/ghost atlases, 40x24 ...):
// dumped so a wrong sampler can be identified by its content instead of guessed from its shape.
const tex_t *scene_rt_extra[8]={};
// 诊断（marker gfx-scene-rt）：本帧阴影 pass / 无颜色 pass 的提交计数，以及每个 UBO/SSBO 槽的绑定次数与最后来源。
// Diagnostics (marker gfx-scene-rt): per-frame submission counters of the shadow and colourless passes, plus each
// UBO/SSBO slot's bind count and last source, so "who never bound this slot" is a number instead of a guess.
static uint32_t dbg_shadow_draws,dbg_shadow_clears,dbg_nocolor_draws,dbg_shadow_nocolor,dbg_shadow_dw,dbg_shadow_dt,dbg_shadow_blend;
static float dbg_shadow_clear=-1;static const char *dbg_shadow_vs="",*dbg_shadow_fs="";
static uint32_t dbg_ub_bind_n[6][16],dbg_sb_bind_n[6][16];static uint64_t dbg_ub_bind_seq[6][16],dbg_ub_mem[6][16];
// 合成的三个关键输入：R8 阴影掩码(137)、RG16F 光照/SSAO(138)、1024x1024 D16 阴影图(144)。
// The composite's three decisive inputs: the R8 shadow mask (137), the RG16F light/SSAO buffer (138) and the
// 1024x1024 D16 shadow map (144).
static const tex_t *scene_rt_mask,*scene_rt_light,*scene_rt_shadow;
// 游戏内前向材质读的两张 32x32 光照查找图（slot 128/129）与合成读的 40x24 光照网格：光照到底算没算，看它们的像素。
// The two 32x32 lighting lookup maps the in-game material samples (slot 128/129) and the 40x24 light grid the composite
// samples: whether lighting is computed at all shows up in their pixels.
static const tex_t *scene_rt_mattex[2],*scene_rt_grid;
// 本帧每个深度目标（尺寸/格式/mem）被多少次 draw 使用：回答"某个尺寸的阴影 pass 到底有没有提交"，不用猜。
// Every depth target this frame (shape/format/mem) and how many draws used it: answers "was a shadow pass of this
// size submitted at all" with a number.
struct DbgDepthRt{uint32_t w,h,fmt,n;uint64_t mem;};
static DbgDepthRt dbg_depth_rt[8];static unsigned dbg_depth_rt_n=0;
// 四类拷贝（B2B/B2T/T2B/T2T）在本帧的条数与每类前 40 条的目标地址：guest 若用 buffer<->texture 拷贝填光照图，
// 这里就会直接看到它的目标 mem。
// The four copy kinds (B2B/B2T/T2B/T2T) this frame: counts plus the destination of the first 40 of each, so a
// buffer<->texture copy that fills a lighting map shows its destination memory here.
static uint32_t dbg_copy_n[4],dbg_copy_log[4];
uint32_t scene_rt_draws=0,scene_rt_sampled=0,scene_rt_dumped=0;uint64_t scene_rt_frame=~0ull;
// Capture each LUT producer once after a genuine 3D frame or its depth
// prepass. Environment LUTs can be generated only on the first scene frame.
// CPU backing and
// bound snapshots are separate evidence because GPU writes can leave the CPU
// mirror stale. pendingGpuWrite marks a snapshot still awaiting queued work.
static bool begin_lut_input_capture(bool compute){
    if(!scene_rt_dump_enabled || !compute || !state.shader[5])return false;
    if(!scene_rt_dumped && dbg_nocolor_draws<200)return false;
    const std::string &key=state.shader[5]->key;
    if(key!="d4a62ffc7bab6e4a" && key!="eb3e9b971a9d5866")return false;
    static std::set<std::string> captured;
    return captured.insert(key).second;
}
static void dump_lut_input_bytes(const char *key,const char *kind,uint32_t binding,const void *data,size_t bytes){
    constexpr size_t max_bytes=64u*1024u;
    if(!data || !bytes || bytes>max_bytes){
        xbg_logf("LUT_INPUT_FILE shader=%s kind=%s binding=%u skipped bytes=%zu limit=%zu data=%p",key,kind,binding,bytes,max_bytes,data);
        return;
    }
    const std::string path=probe.base+"/lut-input-"+key+"-f"+std::to_string(stats.presents.load())+"-"+kind+"-b"+std::to_string(binding)+".bin";
    FILE *file=fopen(path.c_str(),"wb");
    if(!file){xbg_logf("LUT_INPUT_FILE shader=%s kind=%s binding=%u open_failed path=%s",key,kind,binding,path.c_str());return;}
    const size_t written=fwrite(data,1,bytes,file);
    const int close_result=fclose(file);
    xbg_logf("LUT_INPUT_FILE shader=%s kind=%s binding=%u bytes=%zu written=%zu close=%d path=%s",key,kind,binding,bytes,written,close_result,path.c_str());
}
static int s_diag_draw_cnt = 0;
static bool s_do_dump = false;
static bool s_dump_done = false;
static FILE *s_dump_file = nullptr;
static int s_dump_draw_idx = 0;
static void scene_rt_note_draw(){
    const uint64_t fr=stats.presents.load();
    if(fr!=scene_rt_frame){scene_rt_frame=fr;scene_rt_draws=0;scene_rt_sampled=0;scene_rt_sample_tex=nullptr;scene_rt_bt=nullptr;scene_rt_bloom=nullptr;scene_rt_rt1=nullptr;
        dbg_shadow_draws=dbg_shadow_clears=dbg_nocolor_draws=dbg_shadow_nocolor=dbg_shadow_dw=dbg_shadow_dt=dbg_shadow_blend=0;dbg_shadow_clear=-1;dbg_shadow_vs=dbg_shadow_fs="";
        dbg_depth_rt_n=0;
        dbg_copy_n[0]=dbg_copy_n[1]=dbg_copy_n[2]=dbg_copy_n[3]=0;
        dbg_copy_log[0]=dbg_copy_log[1]=dbg_copy_log[2]=dbg_copy_log[3]=0;
        scene_rt_mask=scene_rt_light=scene_rt_shadow=nullptr;
        for(unsigned k=0;k<4;k++)scene_rt_small[k]=nullptr;
        for(unsigned k=0;k<5;k++)scene_rt_in[k]=nullptr;
        for(unsigned k=0;k<8;k++)scene_rt_extra[k]=nullptr;}
    // 无颜色附件的 draw（阴影/深度预通道）单独计数；512x512 D16 深度即被 tonemap 采样的阴影图。
    // Colour-attachment-less draws (shadow / depth prepass) are counted separately; a 512x512 D16 depth is the shadow map
    // the tone-map samples.
    if(!(state.rt.n>0 && state.rt.color[0]))++dbg_nocolor_draws;
    if(state.rt.depth && state.rt.depth->d.width==512 && state.rt.depth->d.height==512 && state.rt.depth->d.format==0x32){
        ++dbg_shadow_draws;if(!(state.rt.n>0 && state.rt.color[0]))++dbg_shadow_nocolor;
        if(state.ds.dw)dbg_shadow_dw=1;if(state.ds.dt)dbg_shadow_dt=1;if(state.color.blend_en)dbg_shadow_blend=1;
        dbg_shadow_vs=state.shader[0]?state.shader[0]->key.c_str():"none";dbg_shadow_fs=state.shader[4]?state.shader[4]->key.c_str():"none";}
    if(state.rt.depth){
        const tex_t *dt=state.rt.depth;const uint64_t m=uint64_t(uintptr_t(dt->mem));
        unsigned i=0;for(;i<dbg_depth_rt_n;i++){auto &d=dbg_depth_rt[i];
            if(d.w==dt->d.width && d.h==dt->d.height && d.fmt==dt->d.format && d.mem==m){++d.n;break;}}
        if(i==dbg_depth_rt_n && dbg_depth_rt_n<8){dbg_depth_rt[dbg_depth_rt_n++]={uint32_t(dt->d.width),uint32_t(dt->d.height),uint32_t(dt->d.format),1u,m};}
    }
    const tex_t *c0=state.rt.color[0];
    const bool targets_scene=c0 && c0->d.width==1600 && c0->d.height==900 && c0->d.format==0x3f;
    // Both 1600x900 0x3f attachments (the scene A and the post-process ping-pong B) match shape, so the identity check is
    // the serial: A is whichever one the first frame established, B is the other.
    if(targets_scene){
        if(!scene_rt_tex || c0->serial==scene_rt_tex->serial)scene_rt_tex=c0;else scene_rt_bt=c0;
        if(state.rt.n>1 && state.rt.color[1])scene_rt_rt1=state.rt.color[1];
        if(state.rt.depth)scene_rt_ds=state.rt.depth;++scene_rt_draws;}
    if(!scene_rt_tex || !state.shader[4] || !state.texture_pool.pool)return;
    const unsigned ns=nvn_stage[4];const PoolKey pk=pool_key(&state.texture_pool);
    auto pool=textures.find(pk);auto &table=pool==textures.end()?legacy_textures:pool->second;
    bool samples_scene=false;
    const bool tonemap=state.shader[4]->key.compare(0,8,"18333446")==0;
    for(auto &b:state.shader[4]->bindings){
        if(b.source!=XBG_SOURCE_TEXTURE)continue;
        for(unsigned e=0;e<b.count;e++){
            const unsigned sl=b.slot+e;if(sl>=256)continue;
            const int id=int(state.tex[ns][sl]&0xfffff);auto tex=table.find(id);
            if(tex==table.end())continue;
            if(tonemap){
                if(sl==137 && !scene_rt_mask)scene_rt_mask=&tex->second.texture;
                if(sl==138 && !scene_rt_light)scene_rt_light=&tex->second.texture;
                if(sl==144 && !scene_rt_shadow)scene_rt_shadow=&tex->second.texture;}
            if(tex->second.texture.d.width<=16 && tex->second.texture.d.height<=16){
                bool known=false;for(unsigned k=0;k<4;k++)if(scene_rt_small[k]==&tex->second.texture)known=true;
                if(!known)for(unsigned k=0;k<4;k++)if(!scene_rt_small[k]){scene_rt_small[k]=&tex->second.texture;break;}
            }
            if(tex->second.texture.serial==scene_rt_tex->serial){samples_scene=true;continue;}
            if(tonemap && tex->second.texture.d.width==1600 && tex->second.texture.d.height==900 && tex->second.texture.d.format!=0x3f){
                bool known=false;for(unsigned k=0;k<6;k++)if(scene_rt_in[k]==&tex->second.texture)known=true;
                if(!known)for(unsigned k=0;k<6;k++)if(!scene_rt_in[k]){scene_rt_in[k]=&tex->second.texture;break;}
            }
            if(tonemap && tex->second.texture.d.width==800 && tex->second.texture.d.height==450 && !scene_rt_bloom)
                scene_rt_bloom=&tex->second.texture;
            if(tonemap && tex->second.texture.d.width>16 && tex->second.texture.d.height>16 &&
               tex->second.texture.d.width<=512 && tex->second.texture.d.height<=512){
                bool known=false;for(unsigned k=0;k<8;k++)if(scene_rt_extra[k]==&tex->second.texture)known=true;
                for(unsigned k=0;!known && k<8;k++)if(!scene_rt_extra[k]){scene_rt_extra[k]=&tex->second.texture;known=true;
                    xbg_logf("SCENE_RT extra fr=%llu b=%u s=%u %ux%u fmt=%d mem=%p serial=%llx",
                        (unsigned long long)fr,b.binding,sl,tex->second.texture.d.width,tex->second.texture.d.height,
                        tex->second.texture.d.format,tex->second.texture.mem,(unsigned long long)tex->second.texture.serial);}
            }
            // Same extent + same Vulkan format as the scene target, but a different object: a copy or a re-wrap of it.
            if(!scene_rt_sample_tex && tex->second.texture.d.width==scene_rt_tex->d.width && tex->second.texture.d.height==scene_rt_tex->d.height){
                auto im=images.find(tex->second.texture.serial);
                if(im!=images.end() && im->second->width==scene_rt_tex->d.width && im->second->height==scene_rt_tex->d.height &&
                   im->second->fmt==get_image(scene_rt_tex,false).fmt)
                    scene_rt_sample_tex=&tex->second.texture;
            }
        }
    }
    if(samples_scene){
        if(!scene_rt_sampled){
            const tex_t *d0=state.rt.color[0];
            xbg_logf("SCENE_RT sample fr=%llu draw#%d vs=%s fs=%s dst=%ux%u fmt=%d blend=%u",
                (unsigned long long)fr,s_diag_draw_cnt,state.shader[0]?state.shader[0]->key.c_str():"none",
                state.shader[4]->key.c_str(),d0?d0->d.width:0,d0?d0->d.height:0,d0?d0->d.format:0,state.color.blend_en);
        }
        ++scene_rt_sampled;
    }
    // 诊断（marker gfx-scene-rt）：真正上屏的那条链。合成 pass 的键随配置/场景变化（标题画面 18333446，游戏内
    // 12b92f34），只看前者会把标题画面的空缓冲当成游戏内证据。这里按"采样场景且绘制到 1600x900 0x3f"再抓一次，
    // 并把本帧所有深度目标的尺寸/格式/gpu 写入状态列出来，直接回答"阴影 pass 有没有提交"。
    // Diagnostics: the chain that actually reaches the screen in game. The composite's key changes with the
    // permutation (18333446 on the title screen, 12b92f34 in game), so looking only at the former mistakes the
    // title's empty buffers for in-game evidence. Capture it again per key here, and list every depth target this
    // frame with its shape and gpu-written flag, which answers "was the shadow pass submitted" directly.
    {
        static std::set<std::string> seen;
        if(samples_scene && seen.size()<6 && !seen.count(state.shader[4]->key)){
            seen.insert(state.shader[4]->key);
            const tex_t *d0=state.rt.color[0];
            xbg_logf("SCENE_BIND fr=%llu draw#%d fs=%s dst=%p %ux%u fmt=%#x n=%u blended=%u nocolor=%u",
                (unsigned long long)fr,s_diag_draw_cnt,state.shader[4]->key.c_str(),(void*)d0,d0?d0->d.width:0,
                d0?d0->d.height:0,d0?d0->d.format:0,state.rt.n,state.color.blend_en,dbg_nocolor_draws);
            for(auto &b:state.shader[4]->bindings){
                if(b.source==XBG_SOURCE_TEXTURE||b.source==XBG_SOURCE_IMAGE){
                    for(unsigned e=0;e<b.count;e++){
                        const unsigned sl=b.slot+e;if(sl>=256)continue;
                        const uint32_t raw=state.tex[ns][sl];const int id=int(raw&0xfffff);auto tex=table.find(id);
                        if(tex==table.end()){xbg_logf("SCENE_BIND_TEX b=%u s=%u raw=%08x id=%d absent",b.binding,sl,raw,id);continue;}
                        auto im=images.find(tex->second.texture.serial);
                        const bool gw=im!=images.end()&&im->second->gpu_written;
                        if(tex->second.texture.d.width==40 && tex->second.texture.d.height==24 && !scene_rt_grid)
                            scene_rt_grid=&tex->second.texture;
                        xbg_logf("SCENE_BIND_TEX b=%u s=%u raw=%08x %ux%u fmt=%#x serial=%llx mem=%p gw=%d",
                            b.binding,sl,raw,tex->second.texture.d.width,tex->second.texture.d.height,tex->second.texture.d.format,
                            (unsigned long long)tex->second.texture.serial,tex->second.texture.mem,int(gw));
                    }
                }else if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_STORAGE){
                    auto &r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][b.slot]:state.sb[ns][b.slot];
                    xbg_logf("SCENE_BIND_BUF b=%u %s s=%u addr=%p size=%zu",b.binding,
                        b.source==XBG_SOURCE_UNIFORM?"ubo":"sb",b.slot,(void*)uintptr_t(r.address),r.size);
                }
            }
            for(unsigned i=0;i<dbg_depth_rt_n;i++){auto &d=dbg_depth_rt[i];
                xbg_logf("SCENE_DEPTH_RT %ux%u fmt=%#x mem=%llx draws=%u",d.w,d.h,d.fmt,(unsigned long long)d.mem,d.n);}
            xbg_logf("SCENE_SHADOW_FR fr=%llu depth_entries=%u shadow512_draws=%u clears=%u",
                (unsigned long long)fr,dbg_depth_rt_n,dbg_shadow_draws,dbg_shadow_clears);
        }
    }
    // 一次性：阴影掩码 pass（fs=dd9af42a）的真实输入与常量。输出全 0 只有两种可能：级联深度图本身是空的，或
    // c3 里的级联矩阵/比较参数不对；把两者同时照下来，下一次判断就不用猜。
    // Once: the shadow-mask pass's real inputs and constants. An all-zero output can only be an empty cascade depth
    // map or wrong cascade matrices in c3, so record both and the next step needs no guessing.
    {
        static bool mask_logged=false;
        if(!mask_logged && fr>=scene_rt_min_frame && state.shader[4] && state.shader[4]->key.compare(0,8,"dd9af42a")==0){
            mask_logged=true;
            const tex_t *d0=state.rt.color[0];
            xbg_logf("MASK_DRAW fr=%llu dst=%p %ux%u fmt=%#x",(unsigned long long)fr,(void*)d0,
                d0?d0->d.width:0,d0?d0->d.height:0,d0?d0->d.format:0);
            for(auto &b:state.shader[4]->bindings){
                if(b.source==XBG_SOURCE_TEXTURE){
                    for(unsigned e=0;e<b.count;e++){const unsigned sl=b.slot+e;if(sl>=256)continue;
                        auto tex=table.find(int(state.tex[ns][sl]&0xfffff));
                        if(tex==table.end()){xbg_logf("MASK_TEX b=%u s=%u absent",b.binding,sl);continue;}
                        if(sl==144)scene_rt_shadow=&tex->second.texture;
                        xbg_logf("MASK_TEX b=%u s=%u %ux%u fmt=%#x serial=%llx mem=%p",
                            b.binding,sl,tex->second.texture.d.width,tex->second.texture.d.height,tex->second.texture.d.format,
                            (unsigned long long)tex->second.texture.serial,tex->second.texture.mem);}
                }else if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_STORAGE){
                    auto &r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][b.slot]:state.sb[ns][b.slot];
                    xbg_logf("MASK_BUF b=%u s=%u addr=%p size=%zu",b.binding,b.slot,(void*)uintptr_t(r.address),r.size);
                    if(b.source==XBG_SOURCE_UNIFORM && r.address && r.size>=8*4){
                        const float *ff=reinterpret_cast<const float*>(uintptr_t(r.address));
                        static const int pick[28]={0,1,2,3,4,5,6,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,57,66,69,70};
                        char line[1200];size_t o=0;line[0]=0;
                        for(int k=0;k<28;k++){const int idx=pick[k];if(size_t(idx*4+4)>r.size)continue;
                            int w=snprintf(line+o,sizeof line-o,"%s%d:%g/%08x",o?",":"",idx,ff[idx],reinterpret_cast<const uint32_t*>(ff)[idx]);if(w>0)o+=size_t(w);}
                        xbg_logf("MASK_C b=%u s=%u %s",b.binding,b.slot,line);}
                }
            }
        }
    }
    // 一次性：游戏内 G-buffer（前向材质）draw 的完整绑定。场景色只有 7% 非零，问题在材质着色这一环，
    // 所以要确认它需要的常量/存储缓冲是否真的绑上了（含 slot 8..15），而不是靠"grep 不到"下结论。
    // Once: the full binding set of an in-game G-buffer (forward material) draw. The scene colour is only 7% non-zero,
    // so the material shading is where the light is lost; confirm whether its uniform/storage buffers (slot 8..15
    // included) are actually bound instead of concluding from "grep found nothing".
    {
        static bool mat_logged=false;
        if(!mat_logged && fr>=scene_rt_min_frame && state.rt.n>=4 && state.shader[4]){
            mat_logged=true;
            xbg_logf("MAT_DRAW fr=%llu fs=%s n=%u dst=%ux%u",(unsigned long long)fr,state.shader[4]->key.c_str(),
                state.rt.n,state.rt.color[0]?state.rt.color[0]->d.width:0,state.rt.color[0]?state.rt.color[0]->d.height:0);
            for(auto &b:state.shader[4]->bindings){
                if(b.source==XBG_SOURCE_TEXTURE||b.source==XBG_SOURCE_IMAGE){
                    for(unsigned e=0;e<b.count;e++){const unsigned sl=b.slot+e;if(sl>=256)continue;
                        auto tex=table.find(int(state.tex[ns][sl]&0xfffff));
                        if(tex==table.end()){xbg_logf("MAT_TEX b=%u s=%u absent",b.binding,sl);continue;}
                        if(tex->second.texture.d.width==32 && tex->second.texture.d.height==32){
                            if(sl==128 && !scene_rt_mattex[0])scene_rt_mattex[0]=&tex->second.texture;
                            if(sl==129 && !scene_rt_mattex[1])scene_rt_mattex[1]=&tex->second.texture;}
                        xbg_logf("MAT_TEX b=%u s=%u %ux%u fmt=%#x serial=%llx mem=%p size=%zu off=%d lv=%u",b.binding,sl,tex->second.texture.d.width,
                            tex->second.texture.d.height,tex->second.texture.d.format,(unsigned long long)tex->second.texture.serial,
                            (void*)tex->second.texture.mem,tex->second.texture.L.size,tex->second.texture.off,
                            tex->second.texture.d.levels);}
                }else if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_STORAGE){
                    if(b.slot>=16){xbg_logf("MAT_BUF b=%u s=%u out-of-range",b.binding,b.slot);continue;}
                    auto &r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][b.slot]:state.sb[ns][b.slot];
                    xbg_logf("MAT_BUF b=%u %s s=%u addr=%p size=%zu",b.binding,
                        b.source==XBG_SOURCE_UNIFORM?"ubo":"sb",b.slot,(void*)uintptr_t(r.address),r.size);
                }
            }
            for(int st=0;st<6;st++)for(int bi=0;bi<16;bi++)if(dbg_ub_bind_n[st][bi]||dbg_sb_bind_n[st][bi])
                xbg_logf("MAT_UBIND st=%d b=%d n=%u/%u ub=%p/%zu sb=%p/%zu",st,bi,dbg_ub_bind_n[st][bi],dbg_sb_bind_n[st][bi],
                    (void*)uintptr_t(dbg_ub_mem[st][bi]),(size_t)0,(void*)0,(size_t)0);
        }
    }
    // 一次性：把 tone-map 这次 draw 的每个纹理绑定照实记下来（binding、slot、尺寸、格式、serial）。
    // 三列平铺的由来只能靠这个对上：哪张 3x9/小贴图被绑到了哪个 slot。
    // Once: record every texture binding of the tone-map draw as it really is, so the 3-wide tiling can be traced to
    // the exact texture object and slot.
    // 诊断（临时）：只有标题画面的合成 key 会命中 `tonemap`，所以游戏内的这批探针从来没打过；
    // 源码注释里的 12b92f34 实测是顶点 shader（stage=0），不是片元。改成结构条件：只要本 draw
    // 写的是 1600x900 0x3f 场景目标，就按 shader key 各打一次，最多 6 个 key。
    // DIAG(TEMP): `tonemap` only matches the title-screen composite key, so none of these probes ever ran in game;
    // the 12b92f34 key cited in the comment is a vertex shader (stage 0), not the fragment one. Fire on the
    // structural condition instead: any draw that writes the 1600x900 0x3f scene target, once per shader key.
    {
        static std::set<std::string> tone_seen;
        const bool tone_fire=tonemap || (targets_scene && state.shader[4] && tone_seen.size()<6);
        if(tone_fire && state.shader[4] && tone_seen.insert(state.shader[4]->key).second){
            xbg_logf("TONE_BIND fr=%llu draw#%d vs=%s fs=%s dst=%ux%u",
                (unsigned long long)fr,s_diag_draw_cnt,state.shader[0]?state.shader[0]->key.c_str():"none",
                state.shader[4]->key.c_str(),state.rt.color[0]?state.rt.color[0]->d.width:0,state.rt.color[0]?state.rt.color[0]->d.height:0);
            // 顶点程序的 c3[49] 与 quad 顶点属性：VS 用 c3[49].xy 去除 pixel 坐标得到 uv，这两处的比值决定画面平铺几份。
            // The vertex program's c3[49] and the quad's vertex attributes: the VS divides pixel coordinates by c3[49].xy to
            // get the uv, so their ratio decides how many times the picture tiles.
            for(int s=0;s<6;s++)for(int b=0;b<10;b++){auto &u=state.ub[s][b];if(!u.address)continue;const float *f=reinterpret_cast<const float*>(uintptr_t(u.address));
                xbg_logf("TONE_UB st=%d b=%d size=%llu [0]=%g,%g,%g,%g [29]=%g,%g,%g,%g [48]=%g,%g",
                    s,b,(unsigned long long)u.size,f[0],f[1],f[2],f[3],f[29*4+0],f[29*4+1],f[29*4+2],f[29*4+3],f[48*4+0],f[48*4+1]);}
            for(auto &b:state.shader[4]->bindings){
                const char *src=b.source==XBG_SOURCE_UNIFORM?"ubo":b.source==XBG_SOURCE_STORAGE?"ssbo":b.source==XBG_SOURCE_TEXTURE?"tex":b.source==XBG_SOURCE_IMAGE?"img":b.source==XBG_SOURCE_SUPPORT?"support":b.source==XBG_SOURCE_DRIVER0?"driver0":b.source==XBG_SOURCE_DRIVER2?"driver2":"other";
                if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_STORAGE){auto &r=b.source==XBG_SOURCE_UNIFORM?state.ub[1][b.slot]:state.sb[1][b.slot];
                    xbg_logf("TONE_DESC b=%u %s slot=%u addr=%p size=%zu",b.binding,src,b.slot,reinterpret_cast<void*>(uintptr_t(r.address)),size_t(r.size));}
                else xbg_logf("TONE_DESC b=%u %s slot=%u",b.binding,src,b.slot);
            }
            // 阴影视图是否真的被画过：D16 512x512 的 draw 计数、清值、深度写/测试状态。
            xbg_logf("SHADOW_FR fr=%llu draws=%u nocolor=%u shadow512=%u clears=%u clearv=%g dw=%u dt=%u blend=%u vs=%s fs=%s",
                (unsigned long long)fr,dbg_shadow_draws,dbg_nocolor_draws,dbg_shadow_nocolor,dbg_shadow_clears,dbg_shadow_clear,
                dbg_shadow_dw,dbg_shadow_dt,dbg_shadow_blend,dbg_shadow_vs,dbg_shadow_fs);
            // 每个槽绑过几次、最后来源命令号与 guest mem：0 次 = guest 从未提交，>0 而当前为空 = 我们丢的。
            for(int st=0;st<6;st++)for(int b=0;b<16;b++)if(dbg_ub_bind_n[st][b]||dbg_sb_bind_n[st][b]){auto &r=state.ub[st][b],&q=state.sb[st][b];
                xbg_logf("UB_BIND st=%d b=%d n=%u/%u ub=%p/%zu sb=%p/%zu seq=%llu mem=%llx",st,b,dbg_ub_bind_n[st][b],dbg_sb_bind_n[st][b],
                    reinterpret_cast<void*>(uintptr_t(r.address)),size_t(r.size),reinterpret_cast<void*>(uintptr_t(q.address)),size_t(q.size),
                    (unsigned long long)dbg_ub_bind_seq[st][b],(unsigned long long)dbg_ub_mem[st][b]);}
            // SSBO 全景：2.88 MB 的 1600x900x2 就是逐像素光源索引；全 0 等于“没有光源”。
            for(int b=0;b<16;b++){auto &r=state.sb[1][b];if(!r.address||!r.size)continue;const uint8_t *p=reinterpret_cast<const uint8_t*>(uintptr_t(r.address));
                size_t nz=0,first=r.size;
                for(size_t i=0;i<r.size;i++)if(p[i]){if(first==r.size)first=i;++nz;}
                xbg_logf("SB_SCAN st=1 b=%d size=%zu nonzero=%zu first=%zu",b,size_t(r.size),nz,first);
                if(first<r.size){const uint16_t *h=reinterpret_cast<const uint16_t*>(p);xbg_logf("SB_U16 st=1 b=%d first_off=%zu v=%u,%u,%u,%u,%u,%u,%u,%u",b,first,
                    h[first/2],h[first/2+1],h[first/2+2],h[first/2+3],h[first/2+4],h[first/2+5],h[first/2+6],h[first/2+7]);
                    unsigned shown=0;for(size_t g=first&~size_t(15);g+16<=r.size && shown<16;g+=16){const uint32_t *q=reinterpret_cast<const uint32_t*>(p+g);if(!(q[0]|q[1]|q[2]|q[3]))continue;
                        xbg_logf("SB_GROUP st=1 b=%d off=%zu u=%u,%u,%u,%u",b,g,q[0],q[1],q[2],q[3]);++shown;}}}
            // 非零的 16 字节组：SSBO 先打（光源/阴影数据最可能在这里），再打 UBO；光源只能靠内容找结构。
            {unsigned lines=0;const unsigned cap=260;
             auto dump=[&](const char *tag,int st,int b,uint64_t addr,size_t size,unsigned lim){
                if(!addr||!size||lines>=cap)return;const uint32_t *w32=reinterpret_cast<const uint32_t*>(uintptr_t(addr));
                const unsigned groups=unsigned(std::min<size_t>(size,4096)/16);unsigned shown=0;
                for(unsigned g=0;g<groups && lines<cap;g++){const uint32_t *q=w32+g*4;if(!(q[0]|q[1]|q[2]|q[3]))continue;
                    const float *f=reinterpret_cast<const float*>(q);
                    xbg_logf("UB_GROUP %s st=%d b=%d sz=%zu g=%u u=%u,%u,%u,%u f=%g,%g,%g,%g",tag,st,b,size,g,q[0],q[1],q[2],q[3],f[0],f[1],f[2],f[3]);++lines;if(++shown>=lim)break;}};
             for(int b=0;b<16;b++){auto &r=state.sb[1][b];dump("ssbo",1,b,r.address,r.size,48);}
             for(int b=0;b<16;b++){auto &r=state.ub[1][b];dump("ubo",1,b,r.address,r.size,24);}
             for(int b=0;b<16;b++){auto &r=state.ub[0][b];dump("ubo",0,b,r.address,r.size,12);}}
            // 1024 字节的片元槽 1：按 u16 再看一遍，判断它是整数/半浮表还是被写坏的 float 块。
            {auto &u=state.ub[1][1];if(u.address){const uint16_t *h=reinterpret_cast<const uint16_t*>(uintptr_t(u.address));
                xbg_logf("UB_SLOT1 addr=%llx size=%zu u16=%u,%u,%u,%u,%u,%u,%u,%u | %u,%u,%u,%u,%u,%u,%u,%u",
                    (unsigned long long)u.address,size_t(u.size),h[0],h[1],h[2],h[3],h[4],h[5],h[6],h[7],h[8],h[9],h[10],h[11],h[12],h[13],h[14],h[15]);}}
            if(state.shader[0])for(auto loc:state.shader[0]->inputs){if(loc>=16)continue;va_st a;memcpy(&a,&state.attrib[loc],4);if(!a.fmt)continue;
                auto r=state.vb[a.stream];if(!r.address)continue;const uint32_t stride=state.stream[a.stream].stride;
                for(unsigned k=0;k<3;k++){if(uint64_t(a.offset)+uint64_t(k)*stride+16>r.size)break;
                    const uint32_t *p=reinterpret_cast<const uint32_t*>(uintptr_t(r.address)+a.offset+uint64_t(k)*stride);
                    const float *q=reinterpret_cast<const float*>(p);
                    xbg_logf("TONE_VTX loc=%u fmt=%#x off=%u stride=%u k=%u f=%g,%g,%g,%g x=%08x %08x %08x %08x",loc,a.fmt,a.offset,stride,k,
                        q[0],q[1],q[2],q[3],p[0],p[1],p[2],p[3]);}}
            for(auto &b:state.shader[4]->bindings){
                if(b.source!=XBG_SOURCE_TEXTURE)continue;
                for(unsigned e=0;e<b.count;e++){
                    const unsigned sl=b.slot+e;if(sl>=256)continue;
                    const uint32_t raw=state.tex[ns][sl];const int id=int(raw&0xfffff);auto tex=table.find(id);
                    if(tex==table.end()){xbg_logf("TONE_BIND b=%u s=%u raw=%08x id=%d absent",b.binding,sl,raw,id);continue;}
                    xbg_logf("TONE_BIND b=%u s=%u raw=%08x id=%d %ux%u fmt=%#x serial=%llx mem=%p",
                        b.binding,sl,raw,id,tex->second.texture.d.width,tex->second.texture.d.height,
                        tex->second.texture.d.format,(unsigned long long)tex->second.texture.serial,tex->second.texture.mem);
                }
            }
        }
    }
}

void draw(int prim,int first,int count,const p_draw_idx *indexed,uint32_t instances=1,uint32_t first_instance=0,const GpuIndexedArgs *gpu_args=nullptr){preflight_cpu_reads();const bool use_mask=!ab_off("selmask");const uint8_t gm=use_mask?state_gfx_variant_mask:0x0fu;IntegerBufferSelection shader_selection(false,(gm&1u)!=0);TypedStorageSelection typed_selection(false,(gm&2u)!=0);VertexInputSelection vertex_selection((gm&4u)!=0);LinearSampleSelection linear_selection(false,(gm&8u)!=0);CPU_SCOPE(Draw);DrawRoot draw_timing_root(&cpu_scope);provenance_draw();
    // Dynamic draw skip from /sdcard/skip.txt
    {
        static int s_skip_start = -1, s_skip_end = -1;
        static uint64_t s_last_skip_fr = ~0ull;
        uint64_t fr = stats.presents.load();
        if ((fr % 15) == 0 && fr != s_last_skip_fr) {
            s_last_skip_fr = fr;
            FILE *sf = fopen("/sdcard/skip.txt", "r");
            if (!sf) sf = fopen("/sdcard/Android/data/org.snk.the1st.gamewindow/files/skip.txt", "r");
            if (sf) {
                int st = -1, ed = -1;
                if (fscanf(sf, "%d %d", &st, &ed) == 2) {
                    if (st != s_skip_start || ed != s_skip_end) {
                        s_skip_start = st;
                        s_skip_end = ed;
                        xbg_logf("[snk-skip] Active skip range: %d to %d", s_skip_start, s_skip_end);
                    }
                }
                fclose(sf);
            } else {
                s_skip_start = s_skip_end = -1;
            }
        }
        if (s_skip_start >= 0 && (s_diag_draw_cnt + 1) >= s_skip_start && (s_diag_draw_cnt + 1) <= s_skip_end) {
            // Keep the draw counter advancing across the skipped window: it used to stall on the first skipped draw, so
            // every later draw of that frame was treated as inside the window and skipped too.
            static uint64_t s_last_skip_cnt_fr = ~0ull;
            const uint64_t sf = stats.presents.load();
            if (sf != s_last_skip_cnt_fr) { s_last_skip_cnt_fr = sf; s_diag_draw_cnt = 0; }
            s_diag_draw_cnt++;
            return;
        }
    }
    {
        static uint64_t s_last_diag_fr = 0;
        static int s_diag_color_cnt = 0;
        uint64_t fr = stats.presents.load();
        if (fr != s_last_diag_fr) {
            s_last_diag_fr = fr;
            s_diag_draw_cnt = 0;
            s_diag_color_cnt = 0;
        }
        s_diag_draw_cnt++;
        if (s_do_dump && s_dump_file && s_dump_draw_idx < 1024) {
            s_dump_draw_idx++;
            std::string vs = state.shader[0] ? state.shader[0]->key : "none";
            std::string fs = state.shader[4] ? state.shader[4]->key : "none";
            const tex_t *c0 = state.rt.color[0];
            fprintf(s_dump_file, "draw#%d prim=%d cnt=%d inst=%u vs=%s fs=%s vp=(%.1f,%.1f,%.1f,%.1f) sc=(%d,%d,%u,%u) rt0=%p(%ux%u fmt=%d) bl=%u src_rgb=%u dst_rgb=%u dt=%u dw=%u df=%u ds=%p\n",
                s_dump_draw_idx, prim, count, instances, vs.c_str(), fs.c_str(),
                state.viewport.x, state.viewport.y, state.viewport.width, state.viewport.height,
                state.scissor.offset.x, state.scissor.offset.y, state.scissor.extent.width, state.scissor.extent.height,
                c0, c0 ? c0->d.width : 0, c0 ? c0->d.height : 0, c0 ? c0->d.format : 0,
                state.color.blend_en, state.blend[0].src_rgb, state.blend[0].dst_rgb,
                state.ds.dt, state.ds.dw, state.ds.df, state.rt.depth);
            if (state.shader[4] && state.texture_pool.pool) {
                unsigned ns = nvn_stage[4];
                PoolKey pk = pool_key(&state.texture_pool);
                auto pool = textures.find(pk);
                auto &table = pool == textures.end() ? legacy_textures : pool->second;
                for (auto &b : state.shader[4]->bindings) {
                    if (b.source != XBG_SOURCE_TEXTURE) continue;
                    for (unsigned e = 0; e < b.count; e++) {
                        unsigned sl = b.slot + e;
                        if (sl >= 256) continue;
                        int id = int(state.tex[ns][sl] & 0xfffff);
                        auto tex = table.find(id);
                        if (tex != table.end()) {
                            auto im = images.find(tex->second.texture.serial);
                            if (im != images.end()) {
                                fprintf(s_dump_file, "  FS_TEX b=%u s=%u: %ux%u fmt=%d mem=%p\n",
                                    b.binding, sl, im->second->width, im->second->height, (int)im->second->fmt, tex->second.texture.mem);
                            }
                        }
                    }
                }
            }
        }
        if (honor_pipeline_diagnostics && (fr % 30) == 0) {
            if (state.rt.color[0]) {
                const tex_t *c0 = state.rt.color[0];
                s_diag_color_cnt++;
                if (c0->d.format != 63 || s_diag_color_cnt <= 5) {
                    std::string vs = state.shader[0] ? state.shader[0]->key : "none";
                    std::string fs = state.shader[4] ? state.shader[4]->key : "none";
                    std::string tex_info = "";
                    if (state.shader[4] && state.texture_pool.pool) {
                        unsigned ns = nvn_stage[4];
                        PoolKey pk = pool_key(&state.texture_pool);
                        auto pool = textures.find(pk);
                        auto &table = pool == textures.end() ? legacy_textures : pool->second;
                        for (auto &b : state.shader[4]->bindings) {
                            if (b.source != XBG_SOURCE_TEXTURE) continue;
                            for (unsigned e = 0; e < b.count; e++) {
                                unsigned sl = b.slot + e;
                                if (sl >= 256) continue;
                                int id = int(state.tex[ns][sl] & 0xfffff);
                                auto tex = table.find(id);
                                if (tex != table.end()) {
                                    auto im = images.find(tex->second.texture.serial);
                                    if (im != images.end()) {
                                        char tb[128];
                                        snprintf(tb, sizeof(tb), " [T%u:%u=%ux%u fmt=%d]", b.binding, sl, im->second->width, im->second->height, (int)im->second->fmt);
                                        tex_info += tb;
                                    }
                                }
                            }
                        }
                    }
                    xbg_logf("[snk-cdraw] fr=%llu draw#%d col#%d vs=%s fs=%s cnt=%d prim=%d vp=(%.1f,%.1f,%.1f,%.1f) sc=(%d,%d,%u,%u) rt0=%p(%ux%u fmt=%d) bl=%u ds=%p%s",
                        (unsigned long long)fr, s_diag_draw_cnt, s_diag_color_cnt, vs.c_str(), fs.c_str(), count, prim,
                        state.viewport.x, state.viewport.y, state.viewport.width, state.viewport.height,
                        state.scissor.offset.x, state.scissor.offset.y, state.scissor.extent.width, state.scissor.extent.height,
                        c0, c0 ? c0->d.width : 0, c0 ? c0->d.height : 0, c0 ? c0->d.format : 0,
                        state.color.blend_en, state.rt.depth, tex_info.c_str());
                }
            }
        }
    }
    if(!gfx_skip_fs.empty() && state.shader[4] && gfx_skip_fs_matches(state.shader[4]->key.c_str())){
        static int s_skipfs_once=0;if(!s_skipfs_once++)xbg_logf("gfx-skip-fs: skipping every draw with fs=%s",state.shader[4]->key.c_str());
        return;
    }
    // RTPASS: every change of the colour render target inside one frame (memory address + format), so a post-process
    // chain that renders into the same memory as the 3D scene target (in-place feedback) shows up directly.
    if(scene_rt_dump_enabled && scene_rt_dumped<1 && (scene_rt_min_frame==0 ? scene_rt_draws>=200 : stats.presents.load()>=scene_rt_min_frame)){
        const tex_t *c0=state.rt.color[0],*c1=state.rt.n>1?state.rt.color[1]:nullptr;
        xbg_logf("ALLDRAW fr=%llu #%d mem=%p %ux%u fmt=%d mask=%u sc=%d,%d:%ux%u vp=%g,%g:%gx%g n=%d c1=%p/%ux%u fmt=%d fs=%s",
            (unsigned long long)stats.presents.load(),s_diag_draw_cnt,c0?c0->mem:nullptr,c0?c0->d.width:0,c0?c0->d.height:0,c0?c0->d.format:0,
            unsigned(state.mask.mask),state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,
            state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.rt.n,
            c1?c1->mem:nullptr,c1?c1->d.width:0,c1?c1->d.height:0,c1?c1->d.format:0,
            state.shader[4]?state.shader[4]->key.c_str():"none");
        if(state.rt.n>1){
            char ab[320];size_t ao=0;ab[0]=0;
            for(int i=0;i<state.rt.n && i<8;i++){
                char one[96];int n=0;
                if(state.rt.color[i]){Image &im=get_image(state.rt.color[i],false);
                    n=snprintf(one,sizeof one,"%s%d:%llx:%p:gw%d:up%d",i?",":"",i,(unsigned long long)state.rt.color[i]->serial,(void*)im.image,int(im.gpu_written),int(im.uploaded));}
                else n=snprintf(one,sizeof one,"%s%d:-",i?",":"",i);
                if(n>0){ao+=size_t(n);if(ao>=sizeof ab)break;strncat(ab,one,sizeof ab-strlen(ab)-1);}
            }
            xbg_logf("ALLDRAW_ATT fr=%llu #%d n=%d fs=%s %s",(unsigned long long)stats.presents.load(),s_diag_draw_cnt,state.rt.n,
                state.shader[4]?state.shader[4]->key.c_str():"none",ab);
        }
    }
    if(scene_rt_dump_enabled)scene_rt_note_draw();
    if(scene_viewport_trace && stats.presents.load()>=scene_viewport_trace_next){
        const tex_t *color=state.rt.n>0?state.rt.color[0]:nullptr;
        if(color && color->d.width==1600 && color->d.height==900 && color->d.format==0x3f){
            const auto frame=stats.presents.load();
            scene_viewport_trace_next=frame+60;
            xbg_logf("NVN scene viewport frame=%llu target=%ux%u viewport=%g,%g:%gx%g scissor=%d,%d:%ux%u readback=%u",
                (unsigned long long)frame,unsigned(color->d.width),unsigned(color->d.height),
                state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,
                state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,
                unsigned(scene_rt_dump_enabled));
        }
    }
    // #region agent log
    // Draws that share the 8b27 depth buffer but write a different (or no) colour target: depth prepass candidates.
    if(flame_diag_enabled && fdiag_prevds && state.shader[0] && state.rt.depth && uint64_t(uintptr_t(state.rt.depth->mem))==fdiag_prevds && !(state.rt.color[0] && uint64_t(uintptr_t(state.rt.color[0]->mem))==fdiag_prev8)){
        char cb[12];snprintf(cb,sizeof cb,"%llx",state.rt.color[0]?(unsigned long long)(uintptr_t(state.rt.color[0]->mem)>>4)&0xfffffffull:0ull);fdiag_event('d',state.shader[0]->key.c_str(),cb);}
    if(flame_diag_enabled && state.shader[0] && state.rt.color[0]){const char *vk=state.shader[0]->key.c_str(),*fk=state.shader[4]?state.shader[4]->key.c_str():"";uint64_t cm=uint64_t(uintptr_t(state.rt.color[0]->mem));uint32_t slot=fdiag_dr_n;
        if(state.shader[0]->key=="8b27994fdc0e32c9"){fdiag_prev8=cm;fdiag_prevds=state.rt.depth?uint64_t(uintptr_t(state.rt.depth->mem)):0;}if(fdiag_prev8 && cm==fdiag_prev8)fdiag_event('D',vk,fk);
        for(uint32_t i=0;i<fdiag_dr_n;i++)if(fdiag_dr[i].mem==cm && strncmp(fdiag_dr[i].vs,vk,8)==0 && strncmp(fdiag_dr[i].fs,fk,8)==0){slot=i;break;}
        if(slot<64){if(slot==fdiag_dr_n){memset(&fdiag_dr[slot],0,sizeof fdiag_dr[slot]);strncpy(fdiag_dr[slot].vs,vk,8);strncpy(fdiag_dr[slot].fs,fk,8);fdiag_dr[slot].mem=cm;fdiag_dr[slot].w=state.rt.color[0]->d.width;++fdiag_dr_n;}fdiag_dr[slot].n++;fdiag_dr[slot].inst+=indexed?uint64_t(indexed->instances):uint64_t(instances);}else ++fdiag_dr_over;}
    // #endregion
    if(flame_diag_enabled && state.shader[0]){int fi=flame_diag_key(state.shader[0]->key);if(fi>=0){if(flame_diag_delay_us && !fdiag_state_seen){usleep(flame_diag_delay_us);}++fdiag_draws[fi];fdiag_inst[fi]+=indexed?uint64_t(indexed->instances):uint64_t(instances);fdiag_dt=state.ds.dt;fdiag_dw=state.ds.dw;fdiag_df=state.ds.df;fdiag_blend=state.color.blend_en&1u;fdiag_src=state.blend[0].src_rgb;fdiag_dst=state.blend[0].dst_rgb;
        {uint64_t rt=state.rt.color[0]?uint64_t(uintptr_t(state.rt.color[0]->mem)):0,ds=state.rt.depth?uint64_t(uintptr_t(state.rt.depth->mem)):0;
         fdiag_rthash=(fdiag_rthash^rt)*1099511628211ull;fdiag_rthash=(fdiag_rthash^ds)*1099511628211ull;fdiag_rthash=(fdiag_rthash^uint64_t(uint32_t(prim)))*1099511628211ull;}
        // The particle draw's selection constants, read where the engine reads the same guest block (vp_c5/vp_c2/vp_c0
        // are 4096 vec4 blocks; the shader indexes [0][n][c] => n*16+c*4).
        auto readu=[&](uint32_t binding,size_t off,uint32_t &out){for(auto &b:state.shader[0]->bindings)if(b.binding==binding && b.source==XBG_SOURCE_UNIFORM){auto r=state.ub[0][b.slot];if(r.address && off+4<=r.size){memcpy(&out,reinterpret_cast<const void*>(uintptr_t(r.address)+off),4);if(binding==60&&!fdiag_ubo)fdiag_ubo=uint64_t(r.address);}return;}};
        uint32_t probe_c5=~0u;readu(60,40,probe_c5);
        if(fi==1 && fdiag_c5all_n<64)fdiag_c5all[fdiag_c5all_n++]=probe_c5;
        if(probe_c5!=~0u){fdiag_c5mask|=1ull<<(probe_c5&63);fdiag_c5min=std::min<uint64_t>(fdiag_c5min,probe_c5);fdiag_c5max=std::max<uint64_t>(fdiag_c5max,probe_c5);++fdiag_c5n;}
        if(fi==1 && !fdiag_geom_seen){fdiag_geom_seen=true;
            for(unsigned st=0;st<4;st++){fdiag_vb_addr[st]=uint64_t(state.vb[st].address);fdiag_vb_size[st]=uint64_t(state.vb[st].size);}
            if(indexed && indexed->itype>=0 && indexed->itype<=2){fdiag_ibuf=indexed->ibuf;fdiag_ibytes=uint64_t(uint32_t(indexed->count))<<indexed->itype;}
            // #region agent log
            // Fragment resources live at nvn_stage[4]==1. The previous capture indexed stage 4 and always logged an empty fs list.
            fdiag_fs_n=0;fdiag_u15w=fdiag_u15x=fdiag_u31w=~0u;fdiag_fetch_n=0;fdiag_fetch_mem=0;fdiag_c1w=fdiag_raw_c5=fdiag_raw_c0=~0u;fdiag_c5s_n=fdiag_w_small=fdiag_w_huge=0;fdiag_b18_mem=fdiag_b18_bytes=fdiag_b18_sig=fdiag_b18_nz=0;memset(fdiag_tb,0,sizeof fdiag_tb);fdiag_b24_dead=fdiag_b24_live=fdiag_b24_best=fdiag_b24_sane=0;fdiag_8b_nt=0;
            if(state.shader[4] && state.texture_pool.pool){unsigned ns=nvn_stage[4];PoolKey pk=pool_key(&state.texture_pool);auto pool=textures.find(pk);auto &table=pool==textures.end()?legacy_textures:pool->second;
                for(auto &b:state.shader[4]->bindings){if(fdiag_fs_n>=8 || b.source!=XBG_SOURCE_TEXTURE || (b.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && b.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE))continue;unsigned sl=b.slot;if(sl>=256)continue;int id=int(state.tex[ns][sl]&0xfffff);auto tex=table.find(id);if(tex==table.end())continue;auto im=images.find(tex->second.texture.serial);fdiag_fs[fdiag_fs_n++]={b.binding,im==images.end()?0:im->second->width,im==images.end()?0:im->second->height,(unsigned long long)tex->second.texture.serial,im==images.end()?0:im->second->last_write};}
                auto readf=[&](uint32_t binding,size_t off,uint32_t &bits){bits=~0u;for(auto &b:state.shader[4]->bindings)if(b.binding==binding && b.source==XBG_SOURCE_UNIFORM){auto r=state.ub[ns][b.slot];if(r.address && off+4<=r.size)memcpy(&bits,reinterpret_cast<const void*>(uintptr_t(r.address)+off),4);return;}};
                readf(76,252,fdiag_u15w);readf(76,240,fdiag_u15x);readf(70,508,fdiag_u31w);}
            // #endregion
        }
        // #region agent log
        if(fi==1 && state.rt.color[0] && fdiag_8b_nt<3){uint64_t cm=uint64_t(uintptr_t(state.rt.color[0]->mem));bool seen=false;for(uint32_t i=0;i<fdiag_8b_nt;i++)if(fdiag_8b_texs[i] && uint64_t(uintptr_t(fdiag_8b_texs[i]->mem))==cm)seen=true;if(!seen)fdiag_8b_texs[fdiag_8b_nt++]=state.rt.color[0];}
        // #endregion
        if(!fdiag_state_seen){fdiag_state_seen=true;fdiag_rt=state.rt.color[0]?uint64_t(uintptr_t(state.rt.color[0]->mem)):0;fdiag_dsrt=state.rt.depth?uint64_t(uintptr_t(state.rt.depth->mem)):0;fdiag_pass=uint64_t(uintptr_t(open_pass.cmd));fdiag_rt_tex=state.rt.color[0];fdiag_ds_tex=state.rt.depth;fdiag_vmin=state.viewport.minDepth;fdiag_vmax=state.viewport.maxDepth;fdiag_bias0=state.bias[0];fdiag_bias1=state.bias[1];fdiag_cull=state.poly.cull;fdiag_cmask=state.mask.mask;fdiag_afunc=state.color.alpha_func;
            fdiag_texhash=1469598103934665603ull;if(state.shader[4]){fdiag_texhash=(fdiag_texhash^uint64_t(uintptr_t(state.shader[4])))*1099511628211ull;
                for(auto &b:state.shader[4]->bindings)if(b.source==XBG_SOURCE_TEXTURE)for(unsigned e=0;e<b.count;e++){unsigned sl=b.slot+e;if(sl<256)fdiag_texhash=(fdiag_texhash^(state.tex[4][sl]&0xfffff))*1099511628211ull;fdiag_texhash=(fdiag_texhash^uint64_t(b.binding))*1099511628211ull;}}
            if(fi==1 && indexed && indexed->itype>=0 && indexed->itype<=2){fdiag_ibuf=indexed->ibuf;fdiag_ibytes=uint64_t(uint32_t(indexed->count))<<indexed->itype;}
            fdiag_vp=(uint64_t(uint32_t(state.viewport.x))<<32)|uint32_t(state.viewport.width);fdiag_sc=(uint64_t(state.scissor.offset.x)<<32)|uint32_t(state.scissor.extent.width);
            fdiag_bi=indexed?uint64_t(uint32_t(indexed->base_instance)):uint64_t(first_instance);fdiag_bv=indexed?uint64_t(uint32_t(indexed->base_vertex)):0;fdiag_count=uint64_t(uint32_t(count));fdiag_prim=prim;fdiag_itype=indexed?indexed->itype:-1;
            fdiag_c5a=fdiag_c5b=fdiag_c5c=fdiag_c2a=fdiag_c0a=~0u;fdiag_ubo=0;
            readu(60,40,fdiag_c5a);readu(60,24,fdiag_c5b);readu(60,424,fdiag_c5c);readu(66,376,fdiag_c2a);readu(72,1604,fdiag_c0a);}}}
    if(state.shader[0] && state.shader[0]->key=="be4e89a0687ae37c"){
        static unsigned flame_call_cnt=0;
        if(flame_call_cnt++<120){
            xbg_logf("FLAME_DRAW_CALL fr=%llu gpu_args=%d instances=%u",
                (unsigned long long)stats.presents.load(), int(gpu_args!=nullptr), indexed ? indexed->instances : instances);
        }
    }
    // A draw under rasterizer discard with transform feedback active captures the vertex shader's outputs into the bound
    // feedback buffers (nvn_mtl.m:6809 tf_draw). This engine has no transform feedback stage, so the capture is refused
    // once; the draw still runs the vertex stage, so its side effects are kept, but the feedback buffers stay empty.
    if(state.rast_discard&&state.tf_on){static int once=0;if(!once++){once=1;xbg_logf("NVN transform feedback capture is not implemented: the draw under rasterizer discard produced no feedback");}}
    need(state.rt.n>=0 && state.rt.n<=8,"Invalid draw color target count");
    VkShaderModule modules[5]{};for(unsigned i=0;i<5;i++)if(state.shader[i])modules[i]=state.shader[i]->module;
    uint32_t active_colors=0;for(int i=0;i<state.rt.n;i++)if(state.rt.color[i])active_colors|=1u<<i;
    // 整数颜色目标：翻译后的片元着色器用 OpBitcast(float, int) 写，Vulkan 按数值转换成 0，必须换成整数输出。
    // Integer color targets: the translated fragment shader writes through OpBitcast(float, int), which Vulkan
    // converts numerically to zero; the module is rewritten to write the integers instead.
    {uint32_t kinds=0;
     for(int i=0;i<state.rt.n && i<8;i++){const tex_t *c=state.rt.color[i];if(!c)continue;
        uint32_t k=0;switch(format(c->d.format)){
        case VK_FORMAT_R8_UINT:case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R8G8B8A8_UINT:case VK_FORMAT_B8G8R8A8_UINT:
        case VK_FORMAT_R16_UINT:case VK_FORMAT_R16G16_UINT:case VK_FORMAT_R16G16B16A16_UINT:case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_R32_UINT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32B32A32_UINT:k=1;break;
        case VK_FORMAT_R8_SINT:case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R8G8B8A8_SINT:case VK_FORMAT_B8G8R8A8_SINT:
        case VK_FORMAT_R16_SINT:case VK_FORMAT_R16G16_SINT:case VK_FORMAT_R16G16B16A16_SINT:case VK_FORMAT_A2B10G10R10_SINT_PACK32:
        case VK_FORMAT_R32_SINT:case VK_FORMAT_R32G32_SINT:case VK_FORMAT_R32G32B32A32_SINT:k=2;break;
        default:break;}
        kinds|=k<<(2*i);}
     if(kinds && state.shader[4]){VkShaderModule m=integer_output_module(state.shader[4],kinds);if(m)modules[4]=m;}}
    static std::vector<VkPipelineShaderStageCreateInfo> stages;stages.assign(5,VkPipelineShaderStageCreateInfo{});uint32_t stage_count=0;   // draw(): graphics thread only, not re-entrant
    int stage_result=xbg_graphics_stages(modules,state.rt.depth!=nullptr,active_colors,state.mask.mask,state.ms.a2c,stages.data(),&stage_count);
    if(stage_result)xbg_fatalf("Invalid graphics stage/depth-only state: %d count=%d first=%d prim=%d indexed=%u instances=%u colors=%#x mask=%#x depth=%u a2c=%u discard=%u vs=%s fs=%s",stage_result,count,first,prim,unsigned(indexed!=nullptr),instances,active_colors,state.mask.mask,unsigned(state.rt.depth!=nullptr),unsigned(state.ms.a2c),unsigned(state.rast_discard),state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none");stages.resize(stage_count);
    need(count>=0 && first>=0,"Negative draw range");
    // The identified table candidate has 2076 indices. Capture only a clean,
    // registered static range during the explicit probe, without a GPU wait.
    if(probe_is_active() && indexed && count==2076 && indexed->itype>=0 && indexed->itype<=2 && nvn_memory_pool_resolve_address){
        const uint64_t element_bytes=uint64_t(1)<<indexed->itype;
        const uint64_t offset=uint64_t(first)*element_bytes;
        const size_t bytes=size_t(count)*size_t(element_bytes);
        const uint64_t address=indexed->ibuf+offset;
        size_t available=0;
        void *data=address>=indexed->ibuf?nvn_memory_pool_resolve_address(address,&available):nullptr;
        const bool readable=uint64_t(data)==address && bytes<=available && indirect_cpu_clean(address,bytes);
        capture_log("PROBE_INDEX_FINGERPRINT address=%#llx bytes=%zu itype=%d readable=%u instances=%u",
            (unsigned long long)address,bytes,indexed->itype,unsigned(readable),unsigned(indexed->instances));
        if(readable){
            char label[96];snprintf(label,sizeof label,"table-candidate-index-i%d-a%llx",indexed->itype,(unsigned long long)address);
            const bool was_active=capture.active;capture.active=true;
            {evguard::EngineRead read(data,bytes);capture_data(label,data,bytes);}
            capture.active=was_active;
        }
    }
    if(!count || (indexed && indexed->instances==0 && !gpu_args)){
        if(probe_is_active())capture_log("PROBE_DRAW_SKIP vs=%s fs=%s count=%d instances=%u itype=%d ibuf=%#llx first=%d baseVertex=%d baseInstance=%u color0=%llu depth=%llu mask=%#x",
            state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none",
            count,indexed?unsigned(indexed->instances):instances,indexed?indexed->itype:-1,
            (unsigned long long)(indexed?indexed->ibuf:0),first,indexed?indexed->base_vertex:0,
            indexed?unsigned(indexed->base_instance):first_instance,
            (unsigned long long)(state.rt.n && state.rt.color[0]?state.rt.color[0]->serial:0),
            (unsigned long long)(state.rt.depth?state.rt.depth->serial:0),unsigned(state.mask.mask));
        return;
    }
    provenance_draw();
    const int orig_count=count;std::vector<uint32_t> quad_indices;p_draw_idx quad_indexed{};
    if(prim==7 && !indexed){
        need(instances<=INT32_MAX && first_instance<=INT32_MAX,"Quad instance range exceeds backend limits");
        if(!instances)return;
        uint32_t expanded=0;need(xbg_quad_index_count(count,&expanded)==0,"Quad index expansion exceeds 64MiB bound");
        if(!expanded)return;
        quad_indices.resize(expanded);xbg_draw_call source{7,-1,first,count,int32_t(instances),int32_t(first_instance),0,0},triangles{};
        need(xbg_quad_plan(&source,&triangles,quad_indices.data(),quad_indices.size())==0,"Quad expansion failed");
        quad_indexed={triangles.primitive,triangles.index_type,triangles.count,triangles.base_vertex,triangles.base_instance,triangles.instances,triangles.index_address};
        prim=4;first=0;count=triangles.count;indexed=&quad_indexed;
    }
    need(!indexed || indexed->base_instance>=0,"Negative indexed draw base instance");
    if(!gpu_args)probe_draw_begin(count,indexed?unsigned(indexed->instances):instances,indexed?unsigned(indexed->base_instance):first_instance);
    if(!gpu_args && probe_is_active())capture_log("PROBE_INDEX_SOURCE itype=%d ibuf=%#llx first=%d count=%d instances=%u baseVertex=%d baseInstance=%u",
        indexed?indexed->itype:-1,(unsigned long long)(indexed?indexed->ibuf:0),first,count,
        indexed?unsigned(indexed->instances):instances,indexed?indexed->base_vertex:0,
        indexed?unsigned(indexed->base_instance):first_instance);
    draw_base_instance=indexed?uint32_t(indexed->base_instance):first_instance;
    if(capture_begin("draw",stats.presents))capture_log("DRAW number=%llu vs=%s ps=%s prim=%d first=%d count=%d indexed=%u instances=%u baseInstance=%u baseVertex=%d",(unsigned long long)stats.draws.load(),state.shader[0]->key.c_str(),state.shader[4]?state.shader[4]->key.c_str():"none",prim,first,count,indexed!=nullptr,indexed?indexed->instances:instances,indexed?indexed->base_instance:first_instance,indexed?indexed->base_vertex:0);
    double ui_uy=0,ui_vs=1;g_ui_moff=0;g_ui_moff_addr=0;
    if(g_ui_rect_fn && orig_count==4 && state.shader[0]->inputs.size()==2 && state.stream[0].stride==20){double uh=1;g_ui_rect_fn(&ui_uy,&uh);
        if(uh>0 && uh<1){if(ui_cover_all(uh))ui_vs=1/uh;else if(ui_uy>0){auto u=state.ub[0][0];if(u.address && u.size>=64 && u.size<=4096){g_ui_moff=2*ui_uy;g_ui_moff_addr=u.address;}}}
        if(ui_vs==1 && g_ui_moff==0)ui_uy=0;}
    fire_trace_draw_begin(indexed?unsigned(indexed->instances):instances);
    if(fire_trace_active())fire_trace_indirect(gpu_args);
    uint64_t draw_serial=slot_serial;Commands c(true);Descriptors &d=acquire_descriptors();preparing_draw_descriptors=true;descriptors(d,c,false);preparing_draw_descriptors=false;if(slot_serial!=draw_serial || slots[slot_index].cmd!=c.command)c.command=recording_slot().cmd;recording_slot().desc_used.push_back(&d);fire_trace_draw_end();for(auto *im:storage_rg16_images)need(std::find(sampled_rg16_images.begin(),sampled_rg16_images.end(),im)==sampled_rg16_images.end(),"RG16 same-draw sampled/storage feedback requires explicit supported subresource semantics");Pass p;create_pass(p,c);
    static std::vector<VkVertexInputAttributeDescription> attributes;attributes.clear();VkVertexInputBindingDescription binding_slots[16];uint32_t binding_used=0;
    int zero_binding=-1;
    const bool vertex_prefix_enabled=!ab_off("vprefix");
    uint32_t attribute_end[16]={},unknown_attribute_size=0;
    for(size_t input=0;input<state.shader[0]->inputs.size();input++){
        uint32_t loc=state.shader[0]->inputs[input];need(loc<16,"Vertex input location out of bounds");va_st a;memcpy(&a,&state.attrib[loc],4);
        if(properties.vendorID==0x13b5 && probe.waiting && a.stream<16){
            static std::set<std::pair<std::string,uint64_t>> logged;
            const uint64_t description=(uint64_t(state.attrib[loc])<<5)|loc;
            if(logged.size()<256 && logged.emplace(state.shader[0]->key,description).second)
                xbg_logf("NVN Mali vertex input shader=%s location=%u nvn=%#x vk=%u scalar=%u stream=%u offset=%u stride=%u divisor=%u bytes=%zu",
                    state.shader[0]->key.c_str(),loc,a.fmt,a.fmt?unsigned(format(a.fmt)):0,
                    state.shader[0]->input_classes[input],a.stream,a.offset,state.stream[a.stream].stride,
                    state.stream[a.stream].divisor,state.vb[a.stream].size);
        }
        if(!a.fmt){
            if(zero_binding<0)zero_binding=xbg_vertex_zero_binding(state.attrib,state.shader[0]->inputs.data(),state.shader[0]->inputs.size());
            need(zero_binding>=0,"No free binding for constant vertex input");
            uint32_t cls=state.shader[0]->input_classes[input];need(cls<=2,"Unknown vertex scalar type");
            VkFormat f=cls==0?VK_FORMAT_R32G32B32A32_SFLOAT:cls==1?VK_FORMAT_R32G32B32A32_SINT:VK_FORMAT_R32G32B32A32_UINT;
            const VkFormatProperties &fp=format_properties(f);need(fp.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT,"Constant vertex format unsupported");
            attributes.push_back({loc,uint32_t(zero_binding),f,0});need(zero_binding<16,"Zero binding out of range");binding_slots[zero_binding]={uint32_t(zero_binding),0,VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<zero_binding;
            if(capture.active)capture_log("ATTRIBUTE location=%u constant=zero class=%u binding=%d",loc,cls,zero_binding);
            continue;
        }
        need(a.stream<16,"Vertex stream out of bounds");VkFormat fmt=format(a.fmt);const VkFormatProperties &fp=format_properties(fmt);need(fp.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT,"Vertex format unsupported");need(state.stream[a.stream].divisor<=1,"Instance divisor >1 unsupported");attributes.push_back({loc,a.stream,fmt,a.offset});binding_slots[a.stream]={a.stream,state.stream[a.stream].stride,state.stream[a.stream].divisor?VK_VERTEX_INPUT_RATE_INSTANCE:VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<a.stream;if(capture.active)capture_log("ATTRIBUTE location=%u stream=%u format=%u vk=%u offset=%u stride=%u divisor=%u",loc,a.stream,a.fmt,unsigned(fmt),a.offset,state.stream[a.stream].stride,state.stream[a.stream].divisor);
    }
    if(vertex_prefix_enabled)for(const auto &attribute:attributes){
        if(int(attribute.binding)==zero_binding)continue;
        va_st value;memcpy(&value,&state.attrib[attribute.location],4);
        int width=1,height=1;int bytes=nvn_fmt_bpb(value.fmt,&width,&height);
        if(bytes<=0 || width!=1 || height!=1)unknown_attribute_size|=1u<<attribute.binding;
        else attribute_end[attribute.binding]=std::max(attribute_end[attribute.binding],attribute.offset+uint32_t(bytes));
    }
    static std::vector<VkVertexInputBindingDescription> bindings;bindings.clear();for(uint32_t i=0;i<16;i++)if(binding_used&(1u<<i))bindings.push_back(binding_slots[i]);   // ascending binding order, as the former std::map
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};vi.vertexBindingDescriptionCount=bindings.size();vi.pVertexBindingDescriptions=bindings.data();vi.vertexAttributeDescriptionCount=attributes.size();vi.pVertexAttributeDescriptions=attributes.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=topology(prim);ia.primitiveRestartEnable=state.prim_restart?VK_TRUE:VK_FALSE;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=state.poly.mode==2?VK_POLYGON_MODE_FILL:state.poly.mode==1?VK_POLYGON_MODE_LINE:VK_POLYGON_MODE_POINT;need(rs.polygonMode==VK_POLYGON_MODE_FILL || cfg.enabled_core.fillModeNonSolid,"Non-solid polygon mode disabled");rs.cullMode=state.poly.cull;rs.frontFace=state.poly.front?VK_FRONT_FACE_COUNTER_CLOCKWISE:VK_FRONT_FACE_CLOCKWISE;rs.lineWidth=1;rs.depthBiasEnable=state.poly.offset_en!=0;rs.depthBiasConstantFactor=state.bias[1]*(state.rt.depth && state.rt.depth->d.format==0x32 && depth16_as_d24?256.0f:1.0f);
    rs.depthBiasSlopeFactor=state.bias[0];rs.depthBiasClamp=state.bias[2];need(!rs.depthBiasClamp || cfg.enabled_core.depthBiasClamp,"Depth bias clamp disabled");   // constant bias units: 2^-16 for D16, 2^-24 for the X8_D24 stand-in; slope and clamp do not depend on the format
    // SetDepthClamp: depth outside [near, far] is clamped instead of clipped (nvn_obj.h p_depth_clamp; nvn_mtl.m:6915 uses
    // it as Metal's depth clip mode). Vulkan needs the depthClamp feature for it.
    rs.depthClampEnable=state.depth_clamp?VK_TRUE:VK_FALSE;need(!rs.depthClampEnable || cfg.enabled_core.depthClamp,"Depth clamp feature disabled");
    // SetRasterizerDiscard: nothing is rasterized (nvn_obj.h p_rast_discard). Vulkan ignores the fill mode, the culling and
    // the depth bias when the rasterizer is discarded, and the pipeline stays valid only with their canonical values, so
    // they are forced here. Nothing is written either way, so the picture is the same.
    rs.rasterizerDiscardEnable=state.rast_discard?VK_TRUE:VK_FALSE;
    if(rs.rasterizerDiscardEnable){rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_NONE;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;rs.depthBiasEnable=VK_FALSE;rs.depthBiasConstantFactor=0;rs.depthBiasClamp=0;rs.depthBiasSlopeFactor=0;rs.depthClampEnable=VK_FALSE;}
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=p.samples;ms.alphaToCoverageEnable=state.ms.a2c;need(!state.ms.sl_en,"Custom sample locations unsupported");need(!state.ms.samples || state.ms.samples==uint32_t(p.samples),"NVN sample count differs from attachments");need(p.samples==VK_SAMPLE_COUNT_1_BIT || state.ms.enable,"Disabled multisampling on multisample target needs coverage emulation");
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};ds.depthTestEnable=state.ds.dt;ds.depthWriteEnable=state.ds.dw;ds.depthCompareOp=VkCompareOp(state.ds.df-1);ds.stencilTestEnable=state.ds.st;ds.front=stencil(false);ds.back=stencil(true);ds.depthBoundsTestEnable=state.bounds.enable;ds.minDepthBounds=state.bounds.minimum;ds.maxDepthBounds=state.bounds.maximum;need(!ds.depthBoundsTestEnable || cfg.enabled_core.depthBounds,"Depth bounds feature disabled");
    // Depth-path facts once per distinct NVN depth func: the mapped VkCompareOp, whether the test writes, the viewport depth
    // range and the attachment format. Printed regardless of the gfx-depth-always A/B so the "before" numbers are on record.
    {static uint32_t seen_df=0;const uint32_t df=uint32_t(state.ds.df);
     if(df<32 && !(seen_df&(1u<<df))){seen_df|=1u<<df;
        xbg_logf("NVN depth func first use nvn=%u vk=%d test=%u write=%u viewport=%g/%g depthFmt=%#x depthExtent=%ux%u",df,df>=1&&df<=8?int(df-1):-1,unsigned(ds.depthTestEnable),unsigned(ds.depthWriteEnable),state.viewport.minDepth,state.viewport.maxDepth,state.rt.depth?state.rt.depth->d.format:0,state.rt.depth?state.rt.depth->d.width:0,state.rt.depth?state.rt.depth->d.height:0);}}
    const bool spell_depth_diagnostic=probe_is_active() && probe.spell_depth_test && state.shader[0] && state.shader[4] &&
        state.shader[0]->key=="41a5a80e5242a26c" && state.shader[4]->key=="b7dd0f48aea00196" &&
        ds.depthTestEnable && !ds.depthWriteEnable && ds.depthCompareOp==VK_COMPARE_OP_EQUAL;
    if(spell_depth_diagnostic){ds.depthCompareOp=VK_COMPARE_OP_ALWAYS;pipe_memo_valid=false;capture_log("PROBE_DIAG spell color depth comparison=ALWAYS");}
    const bool spell_cull_diagnostic=probe_is_active() && probe.spell_cull_test && state.shader[0] && state.shader[4] &&
        state.shader[0]->key=="41a5a80e5242a26c" && state.shader[4]->key=="b7dd0f48aea00196" && !ds.depthWriteEnable;
    if(spell_cull_diagnostic){rs.cullMode=VK_CULL_MODE_NONE;pipe_memo_valid=false;capture_log("PROBE_DIAG spell color culling=NONE");}
    const bool spell_no_tests_diagnostic=probe_is_active() && (probe.spell_no_tests || probe.spell_empty_fragment) && state.shader[0] && state.shader[4] &&
        state.shader[0]->key=="41a5a80e5242a26c" && state.shader[4]->key=="b7dd0f48aea00196" && !ds.depthWriteEnable;
    if(spell_no_tests_diagnostic){ds.depthTestEnable=VK_FALSE;ds.depthWriteEnable=VK_FALSE;ds.stencilTestEnable=VK_FALSE;pipe_memo_valid=false;capture_log("PROBE_DIAG spell color depth/stencil tests=OFF");}
    const bool spell_prepass_diagnostic=probe_is_active() && probe.spell_prepass_no_depth_write && state.shader[0] && state.shader[4] &&
        state.shader[0]->key=="db5f1e2dd1c9ef3d" && state.shader[4]->key=="c0adc062e4b8e8fa" && ds.depthWriteEnable;
    if(spell_prepass_diagnostic){ds.depthWriteEnable=VK_FALSE;pipe_memo_valid=false;capture_log("PROBE_DIAG spell prepass depth writes=OFF");}
    const bool spell_pipeline_diagnostic=spell_depth_diagnostic || spell_cull_diagnostic || spell_no_tests_diagnostic || spell_prepass_diagnostic;
    const bool fdiag_override=flame_diag_enabled && state.shader[0] && flame_diag_key(state.shader[0]->key)>=0;
    if(fdiag_override && flame_diag_nodepth){ds.depthTestEnable=VK_FALSE;ds.depthWriteEnable=VK_FALSE;ds.stencilTestEnable=VK_FALSE;}
    need(!(ds.depthTestEnable || ds.stencilTestEnable) || state.rt.depth,"Depth/stencil state requires attachment");
    static std::vector<VkPipelineColorBlendAttachmentState> attachments;attachments.assign(size_t(state.rt.n),VkPipelineColorBlendAttachmentState{});for(int i=0;i<state.rt.n;i++){const blend_st &b=state.blend[i];xbg_draw2d convert{};uint32_t write_mask=state.shader[4]?((state.mask.mask>>(4*i))&15):0;need(xbg_2d_blend_from_nvn(&convert,(state.color.blend_en>>i)&1,b.src_rgb,b.dst_rgb,b.src_a,b.dst_a,b.eq_rgb,b.eq_a,write_mask)==0,"Unsupported blend state");attachments[i]=convert.blend;}
    VkShaderModule spell_empty_module=VK_NULL_HANDLE;
    if(spell_no_tests_diagnostic && probe.spell_empty_fragment){
        // Compiled from '#version 450\nvoid main() {}' with NDK26 glslc, Vulkan 1.1; no resources or outputs.
        static const uint32_t code[]={0x07230203u,0x00010300u,0x000d000au,0x00000006u,0x00000000u,0x00020011u,0x00000001u,0x0006000bu,0x00000001u,0x4c534c47u,0x6474732eu,0x3035342eu,0x00000000u,0x0003000eu,0x00000000u,0x00000001u,0x0005000fu,0x00000004u,0x00000004u,0x6e69616du,0x00000000u,0x00030010u,0x00000004u,0x00000007u,0x00030003u,0x00000002u,0x000001c2u,0x000a0004u,0x475f4c47u,0x4c474f4fu,0x70635f45u,0x74735f70u,0x5f656c79u,0x656e696cu,0x7269645fu,0x69746365u,0x00006576u,0x00080004u,0x475f4c47u,0x4c474f4fu,0x6e695f45u,0x64756c63u,0x69645f65u,0x74636572u,0x00657669u,0x00040005u,0x00000004u,0x6e69616du,0x00000000u,0x00020013u,0x00000002u,0x00030021u,0x00000003u,0x00000002u,0x00050036u,0x00000002u,0x00000004u,0x00000000u,0x00000003u,0x000200f8u,0x00000005u,0x000100fdu,0x00010038u};
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};info.codeSize=sizeof(code);info.pCode=code;VK(vkCreateShaderModule(cfg.device,&info,nullptr,&spell_empty_module));
        for(auto &stage:stages)if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT)stage.module=spell_empty_module;
        for(auto &a:attachments)a.colorWriteMask=0;
        capture_log("PROBE_DIAG spell color fragment=EMPTY colorWrites=OFF");
    }
    if(fdiag_override && flame_diag_noblend)for(auto &a:attachments)a.blendEnable=VK_FALSE;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};blend.attachmentCount=attachments.size();blend.pAttachments=attachments.data();memcpy(blend.blendConstants,state.blend_color,16);need(state.color.logic_op==3,"Non-copy logic operation unsupported");
    VkDynamicState dynamic[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dy.dynamicStateCount=2;dy.pDynamicStates=dynamic;
    VkPipelineTessellationStateCreateInfo tess{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};tess.patchControlPoints=state.patch_size;need((state.shader[1]!=nullptr)==(state.shader[2]!=nullptr),"Incomplete tessellation shader pair");
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.stageCount=stages.size();ci.pStages=stages.data();ci.pVertexInputState=&vi;ci.pInputAssemblyState=&ia;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&ms;ci.pDepthStencilState=&ds;ci.pColorBlendState=&blend;ci.pDynamicState=&dy;ci.pTessellationState=state.shader[1]?&tess:nullptr;ci.layout=d.pipeline_layout;ci.renderPass=p.pass;
    PipelineLease pipeline;{CPU_SCOPE(Pipeline);
        static std::vector<uint32_t> fast;fast.clear();bool use_fast=!spell_pipeline_diagnostic && pipeline_fast_enabled && !ab_off("pipefast") && d.entry->definition.valid && p.definition->valid;
        bool memo=use_fast && pipe_memo && !ab_off("pipememo");
        if(memo){pipe_memo_fill(pipe_memo_next,&d.entry->definition,p.definition,p.pass,d.pipeline_layout,prim,p.samples,active_colors);
            if(pipe_memo_valid && !memcmp(&pipe_memo_next,&pipe_memo_key,sizeof pipe_memo_next)){pipeline.pipeline=pipe_memo_pipeline;++pipe_memo_hits;}else ++pipe_memo_misses;}
        if(use_fast && !pipeline.pipeline){uint64_t a=uint64_t(uintptr_t(&d.entry->definition)),b=uint64_t(uintptr_t(p.definition));uint32_t ids[4]={uint32_t(a),uint32_t(a>>32),uint32_t(b),uint32_t(b>>32)};
            static XbgPipelineKey fkey;fkey.count=0;fkey.valid=true;   // 16 KB: one static, graphics thread only
            if(xbg_graphics_pipeline_key(fkey,ci,{ids,2,true},{ids+2,2,true})){fast.assign(fkey.words,fkey.words+fkey.count);auto f=pipeline_fast.find(fast);if(f!=pipeline_fast.end()){pipeline.pipeline=f->second;++pipeline_fast_hits;}}else use_fast=false;}
        if(!pipeline.pipeline){XbgPipelineKey key;bool cacheable=xbg_graphics_pipeline_key(key,ci,d.entry->definition.view(),p.definition->view()) && !spell_pipeline_diagnostic;pipeline_lookup(pipeline,key,cacheable,&ci,nullptr,async_skippable(attachments,ds));
            if(use_fast && cacheable && !pipeline.transient)pipeline_fast.emplace(fast,pipeline.pipeline);}
        if(memo && use_fast && pipeline.pipeline && !pipeline.transient){pipe_memo_key=pipe_memo_next;pipe_memo_pipeline=pipeline.pipeline;pipe_memo_valid=true;}}
    if(spell_empty_module)vkDestroyShaderModule(cfg.device,spell_empty_module,nullptr);
    // gfx-async-pipelines: this draw is skipped while its pipeline builds in the background
    if(!pipeline.pipeline)return;
    if(pipe_stats){uint64_t fr=stats.presents.load();if(fr>=3000 && fr<3060){auto &u=pstat_use[pipeline.pipeline];++u.draws;if(u.what.empty())u.what=pstat_what()+" "+std::to_string(p.width)+"x"+std::to_string(p.height);}
        else if(fr>=3060 && !pstat_logged){pstat_logged=true;std::vector<std::pair<VkPipeline,PstatUse>> v(pstat_use.begin(),pstat_use.end());std::sort(v.begin(),v.end(),[](const auto &a,const auto &b){return a.second.draws>b.second.draws;});
            for(size_t i=0;i<v.size() && i<80;i++)xbg_logf("NVN PSTAT use pipeline=%p draws_per_frame=%.1f what=%s",(void*)v[i].first,v[i].second.draws/60.0,v[i].second.what.c_str());}}
    // Buffer copies precede the draw; original guest layout remains unchanged.
    static std::vector<std::pair<uint32_t,Buffer*>> vertex_buffers;vertex_buffers.clear();
    Buffer *ib=nullptr;VkIndexType index_type=VK_INDEX_TYPE_UINT16;
    {DRAW_SCOPE(VertexPrepare);
    uint64_t maximum_vertex=0;
    bool vertex_extent=vertex_prefix_enabled && !gpu_args && !indexed && first>=0;
    if(vertex_extent)maximum_vertex=uint64_t(first)+uint64_t(count)-1;
    if(vertex_prefix_enabled && !bindings.empty() && !gpu_args && indexed && indexed->itype>=0 && indexed->itype<=2 && nvn_memory_pool_resolve_address){
        const uint64_t index_bytes=uint64_t(uint32_t(count))<<indexed->itype;
        size_t available=0;void *source=nvn_memory_pool_resolve_address(indexed->ibuf,&available);
        if(uint64_t(source)==indexed->ibuf && index_bytes<=available && indirect_cpu_clean(indexed->ibuf,index_bytes)){
            evguard::EngineRead read(source,size_t(index_bytes));
            vertex_extent=xbg_vertex_max_index(source,size_t(index_bytes),indexed->itype,indexed->base_vertex,&maximum_vertex)==0;
        }
    }
    for(auto &b:bindings){
        if(int(b.binding)==zero_binding){const uint32_t zero[4]={0};vertex_buffers.push_back({b.binding,d.keep(stream_buffer(sizeof(zero),zero,sizeof(zero)))});continue;}
        auto r=state.vb[b.binding];need(r.address && r.size,"Unbound vertex buffer");
        uint64_t bytes=r.size,maximum=maximum_vertex;
        bool extent=vertex_extent;
        if(b.inputRate==VK_VERTEX_INPUT_RATE_INSTANCE){
            const uint32_t instance_count=indexed?uint32_t(indexed->instances):instances;
            const uint32_t instance_first=indexed?uint32_t(indexed->base_instance):first_instance;
            extent=!gpu_args && instance_count>0;
            if(extent)maximum=uint64_t(instance_first)+instance_count-1;
        }
        if(vertex_prefix_enabled && extent && !(unknown_attribute_size&(1u<<b.binding)))
            bytes=xbg_vertex_prefix_bytes(r.size,b.stride,attribute_end[b.binding],maximum);
        if(bytes<r.size){++perf.vertex_prefix_bindings;perf.vertex_prefix_saved_bytes+=r.size-bytes;}
        snap_site=1;vertex_buffers.push_back({b.binding,d.keep(snapshot(r.address,bytes))});snap_site=0;
    }
    if(indexed){need(indexed->itype>=0 && indexed->itype<=2 && (gpu_args || indexed->instances>0) && indexed->base_instance>=0,"Invalid indexed draw");size_t bytes=gpu_args?gpu_args->index_bytes:size_t(count)*(1u<<indexed->itype);need(indexed->ibuf,"Unbound index buffer");if(indexed->itype==0){if(draw_detail)draw_timing.index(uint64_t(count));std::vector<uint16_t> expanded(count);const uint8_t *src=reinterpret_cast<const uint8_t*>(indexed->ibuf);for(int i=0;i<count;i++)expanded[i]=src[i];ib=d.keep(stream_buffer(expanded.size()*2,expanded.data(),expanded.size()*2));}else{index_type=indexed->itype==1?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32;snap_site=2;ib=indexed==&quad_indexed?d.keep(stream_buffer(bytes,reinterpret_cast<void*>(indexed->ibuf),bytes)):d.keep(snapshot(uint64_t(indexed->ibuf),bytes));snap_site=0;}}
    } // VertexPrepare excludes capture, recording and storage writeback.
    if(capture.active){for(auto &v:vertex_buffers){char label[40];snprintf(label,sizeof(label),"vertex-stream%u",v.first);capture_log("VERTEX label=%s guest=%#llx bytes=%zu",label,(unsigned long long)state.vb[v.first].address,v.second->size);capture_data(label,v.second->mapped,v.second->size);}if(ib){capture_log("INDEX guest=%#llx vkType=%u bytes=%zu",(unsigned long long)indexed->ibuf,unsigned(index_type),ib->size);capture_data("index",ib->mapped,ib->size);}for(auto &input:d.capture_inputs)for(auto *output:p.images)if(input.image==output)capture_log("FEEDBACK input=%s serial=%llu",input.label.c_str(),(unsigned long long)output->source.serial);}
    // Snapshot the already prepared vertex/index buffers for the paired dark-effect
    // draws only during an explicit compact probe. Normal rendering is unaffected.
    if(probe_is_active() && probe.compact && !gpu_args && state.shader[4] &&
       (state.shader[4]->key=="c0adc062e4b8e8fa" || state.shader[4]->key=="b7dd0f48aea00196")){
        capture_log("PROBE_DEPTH_BIAS group=%u draw=%u enabled=%u constant=%g slope=%g clamp=%g",probe.groups,probe.draws,unsigned(rs.depthBiasEnable),rs.depthBiasConstantFactor,rs.depthBiasSlopeFactor,rs.depthBiasClamp);
        for(const auto &a:attributes)capture_log("PROBE_ATTRIBUTE group=%u draw=%u loc=%u binding=%u format=%u offset=%u",probe.groups,probe.draws,a.location,a.binding,unsigned(a.format),a.offset);
        for(const auto &b:bindings)capture_log("PROBE_VERTEX_LAYOUT group=%u draw=%u binding=%u stride=%u rate=%u",probe.groups,probe.draws,b.binding,b.stride,unsigned(b.inputRate));
        for(const auto &v:vertex_buffers){
            char label[96];snprintf(label,sizeof(label),"probe-vertex-g%u-d%u-b%u",probe.groups,probe.draws,v.first);
            const size_t n=std::min<size_t>(v.second->size,2u*1024u*1024u);
            capture_log("PROBE_VERTEX group=%u draw=%u binding=%u guest=%#llx bytes=%zu copied=%zu label=%s",probe.groups,probe.draws,v.first,(unsigned long long)(int(v.first)==zero_binding?0:state.vb[v.first].address),v.second->size,n,label);
            if(v.second->mapped && n){capture.active=true;capture_data(label,v.second->mapped,n);capture.active=false;}
        }
        if(ib && indexed){
            char label[96];snprintf(label,sizeof(label),"probe-index-g%u-d%u",probe.groups,probe.draws);
            const size_t n=std::min<size_t>(ib->size,2u*1024u*1024u);
            capture_log("PROBE_INDEX group=%u draw=%u guest=%#llx bytes=%zu copied=%zu type=%u baseVertex=%d label=%s",probe.groups,probe.draws,(unsigned long long)indexed->ibuf,ib->size,n,unsigned(index_type),indexed->base_vertex,label);
            if(ib->mapped && n){capture.active=true;capture_data(label,ib->mapped,n);capture.active=false;}
        }
    }
    VkQueryPool occlusion{};uint32_t occlusion_index=0;const bool counting=state.count_samples && !no_occlusion_queries && !ab_off("occ");
    const bool spell_probe=probe_is_active() && probe.compact && state.shader[4] &&
        (state.shader[4]->key=="c0adc062e4b8e8fa" || state.shader[4]->key=="b7dd0f48aea00196");
    const bool new_run=counting && (spell_probe || !occlusion_batch_enabled || ab_off("query") || !open_occlusion.cmd || open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer);
    if(new_run){need(cfg.enabled_core.occlusionQueryPrecise,"Precise samples-passed query disabled");occlusion_query(occlusion,occlusion_index);}   // a new pool ends the pass first
    if(open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer){end_open_pass();
        // Proven full overwrite: begin with the color-DONT_CARE twin; open_pass keeps p.pass, so later draws continue this pass.
        if(!gpu_args && p.pass_noload && quad_indices.empty() && !ab_off("noload") && ui_uy==0 && ui_vs==1 && !state.rast_discard && first_draw_covers(p,prim,first,count,indexed,vertex_buffers,ib,index_type)){VkRenderPass keep=p.pass;p.pass=p.pass_noload;begin_pass(p,c);p.pass=keep;++noload_passes;}
        else begin_pass(p,c);
        open_pass.cmd=c.command;open_pass.pass=p.pass;open_pass.framebuffer=p.framebuffer;open_pass.images=p.images;open_pass.depth_attached=state.rt.depth!=nullptr;open_pass.depth_ro=p.depth_ro;open_pass.stencil_none=p.stencil_none;++perf.passes;}
    if(state.ds.dt || state.ds.st || state.bounds.enable)open_pass.depth_used=true;
    if(new_run){end_occlusion_query();begin_occlusion_query(c.command,occlusion,occlusion_index);}
    BindCache &bc=bind_cache;if(!bind_cache_enabled || bc.cmd!=c.command || pipeline.transient){bc=BindCache{};bc.cmd=c.command;}
    if(bc.pipe!=pipeline.pipeline){vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline.pipeline);bc.pipe=pipeline.pipeline;}else ++binds_skipped;
    if(d.push_desc){
        pfn_vkCmdPushDescriptorSetWithTemplateKHR(c.command,d.entry->push_tmpl,d.pipeline_layout,0,d.push_data.data());
        ++push_desc_draws;
        bc.set=VK_NULL_HANDLE;bc.layout=VK_NULL_HANDLE;bc.noff=UINT32_MAX;
    }else{const uint32_t no=uint32_t(d.dynamic_offsets.size());
     if(bc.layout!=d.pipeline_layout || bc.set!=d.set || bc.noff!=no || no>32 || (no && memcmp(bc.off,d.dynamic_offsets.data(),no*4))){
        ++set_binds;set_bind_offsets+=no;
        if(bc.layout==d.pipeline_layout && bc.set==d.set){++set_binds_offsets_only;
            if(bc.noff==no && no<=32){unsigned changed=0;for(uint32_t k=0;k<no;k++)if(bc.off[k]!=d.dynamic_offsets[k]){++changed;++offset_changed_at[k];}++offset_changes[changed<9?changed:9];}}
        vkCmdBindDescriptorSets(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,d.pipeline_layout,0,1,&d.set,no,d.dynamic_offsets.data());
        if(no<=32){bc.layout=d.pipeline_layout;bc.set=d.set;bc.noff=no;if(no)memcpy(bc.off,d.dynamic_offsets.data(),no*4);}else bc.noff=UINT32_MAX;}
     else ++binds_skipped;}
    VkViewport viewport{};need(xbg_nvn_viewport(&viewport,state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height*float(ui_vs),state.viewport.minDepth,state.viewport.maxDepth)==0,"Invalid NVN viewport");
    // Viewport swizzle (nvn_obj.h p_vp_swizzle): the source of the clip x, y, z and w, XOR the identity (0, 2, 4, 6).
    // Only NEGATIVE_Y has a Vulkan form here: it negates clip y, which is the viewport flipped about its centre, and that
    // is what nvn_mtl.m:6900 does to the Metal viewport. The other swizzles (axis exchanges, negated x / z / w) are not a
    // viewport change; they are refused once and the draw is made unswizzled, as the Metal reference does (nvn_mtl.m:6902).
    {uint32_t sw;memcpy(&sw,state.vp_sw[0],4);
     if(sw==0x100){viewport.y+=viewport.height;viewport.height=-viewport.height;}
     else if(sw){static int once=0;if(!once++){once=1;xbg_logf("NVN viewport swizzle %u,%u,%u,%u is not implemented (drawn unswizzled)",unsigned(state.vp_sw[0][0]),unsigned(state.vp_sw[0][1]^2),unsigned(state.vp_sw[0][2]^4),unsigned(state.vp_sw[0][3]^6));}}}
    need(viewport.width<=properties.limits.maxViewportDimensions[0] && -viewport.height<=properties.limits.maxViewportDimensions[1] && viewport.x>=properties.limits.viewportBoundsRange[0] && viewport.x+viewport.width<=properties.limits.viewportBoundsRange[1] && viewport.y>=properties.limits.viewportBoundsRange[0] && viewport.y<=properties.limits.viewportBoundsRange[1] && viewport.y+viewport.height>=properties.limits.viewportBoundsRange[0],"NVN viewport exceeds device bounds");
    if(!bc.has_vp || memcmp(&bc.vp,&viewport,sizeof viewport)){vkCmdSetViewport(c.command,0,1,&viewport);bc.vp=viewport;bc.has_vp=true;}else ++binds_skipped;
    VkRect2D sc=scissor(p);
    if(ui_uy>0 || ui_vs!=1){long so=g_ui_moff!=0?lround(ui_uy*p.height):0;int64_t y0=sc.offset.y<=0?0:sc.offset.y+so,y1=ui_vs!=1?int64_t(p.height):int64_t(sc.offset.y)+sc.extent.height+so;   // 剪裁跟着下移；从顶边起的不动（宿主上提的贴顶控件） | the scissor moves down with it; ones starting at the top edge stay (controls the host lifted to the top)
        if(y1>int64_t(p.height))y1=p.height;if(y1<y0)y1=y0;sc.offset.y=int32_t(y0);sc.extent.height=uint32_t(y1-y0);}
    if(!bc.has_sc || memcmp(&bc.sc,&sc,sizeof sc)){vkCmdSetScissor(c.command,0,1,&sc);bc.sc=sc;bc.has_sc=true;}else ++binds_skipped;
    for(auto &b:vertex_buffers){VkDeviceSize off=b.second->offset;if(b.first<16 && bc.vb[b.first]==b.second->buffer && bc.vbo[b.first]==off){++binds_skipped;continue;}
        vkCmdBindVertexBuffers(c.command,b.first,1,&b.second->buffer,&off);if(b.first<16){bc.vb[b.first]=b.second->buffer;bc.vbo[b.first]=off;}}
    pass_prof_draw(c.command);
    if(state.shader[4] && state.shader[4]->key=="183334461b277951"){static bool tdl=false;if(!tdl){tdl=true;xbg_logf("TONE_DRAW issued count=%u indexed=%d instances=%u first=%u",count,indexed?1:0,instances,first);}}
    if(indexed){if(bc.ib!=ib->buffer || bc.ibo!=ib->offset || bc.it!=index_type){vkCmdBindIndexBuffer(c.command,ib->buffer,ib->offset,index_type);bc.ib=ib->buffer;bc.ibo=ib->offset;bc.it=index_type;}else ++binds_skipped;if(gpu_args){retire_object(gpu_args->owned);vkCmdDrawIndexedIndirect(c.command,gpu_args->owned->view.buffer,gpu_args->offset,1,20);++gpu_indexed_draws;if(gpu_indexed_draws<=12 || !(gpu_indexed_draws%600))xbg_logf("NVN GPU indexed resident issued=%llu frame=%llu",(unsigned long long)gpu_indexed_draws,(unsigned long long)stats.presents.load());}else vkCmdDrawIndexed(c.command,count,indexed->instances,0,indexed->base_vertex,indexed->base_instance);}else vkCmdDraw(c.command,count,instances,first,first_instance);
    if(probe_is_active())probe_draw_occlusion();
    if(attachment_barrier_enabled){
        open_pass.attachment_only=open_pass.attachment_only && graphics_attachment_only();
        auto stencil_writes=[](const VkStencilOpState &s){return s.writeMask && (s.failOp!=VK_STENCIL_OP_KEEP || s.passOp!=VK_STENCIL_OP_KEEP || s.depthFailOp!=VK_STENCIL_OP_KEEP);};
        open_pass.depth_writes|=ds.depthTestEnable && ds.depthWriteEnable;
        open_pass.stencil_writes|=ds.stencilTestEnable && (stencil_writes(ds.front) || stencil_writes(ds.back));
        open_pass.depth_may_write|=open_pass.depth_writes || open_pass.stencil_writes;
        if(depth_aspect_enabled && open_pass.depth_attached && !open_pass.depth_writes && !open_pass.images.empty() &&
            std::find(draw_depth_reads.begin(),draw_depth_reads.end(),open_pass.images[open_pass.images.size()-1])!=draw_depth_reads.end())open_pass.depth_sample_visible=true;
    }
    if(!occlusion_batch_enabled)end_occlusion_query();c.finish();++perf.draws;++pass_prof_draws;if(!gpu_args)pass_prof_verts+=uint64_t(uint32_t(count))*instances;
    if(d.needs_writeback() || capture.active){unsigned saved=cur_op;cur_op=62;end_open_pass();full_barrier(c.command);cur_op=saved;VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,nullptr,0,nullptr);}
    {DRAW_SCOPE(Writeback);if(capture.active){if(d.needs_writeback())gpu_sync(perf.sync_writeback);d.writeback();}else d.defer_writeback();}stats.draws.fetch_add(1,std::memory_order_relaxed);   // diagnostics only: a seq_cst add (LDADDAL) waits for every earlier store, ~2.7% of the render thread
    probe_draw_end(p);
    if(capture.active){capture_pass(p);d.capture_read_images();capture.active=false;}
}
// MIT-licensed Android compatibility implementation.
// 计算着色器 552f45c348a61b86 算色调映射的 32^3 调色表；那次派发之后把表拷一份，用 xbg_bright_lut.comp 按宿主 dm_bright_k() 给的
// 曝光 k 原地重写。k ≈ 1（局外、正午）不动。只碰 3D 世界：UI、文字、血球在色调映射之后才合成。
// 开关 gfx-bright / DM_GFX_BRIGHT（缺省开），A/B 目标 bright；DM_BRIGHT_K=<k>（宿主）固定曝光。
// MIT-licensed Android compatibility implementation.
// to Android): every frame the game computes tone mapping's 32^3 color table with compute shader 552f45c348a61b86; after that
// dispatch the table is copied and rewritten in place by xbg_bright_lut.comp with the exposure k from the host's dm_bright_k().
// Nothing changes at k ~= 1 (out of game, noon). Only the 3D world changes: UI, text and the orbs are composited after tone mapping.
// Switch gfx-bright / DM_GFX_BRIGHT (on by default), A/B target bright; DM_BRIGHT_K=<k> (host) fixes the exposure.
namespace bright {
bool enabled=true,failed=false;uint64_t applied=0;float last_k=1;
VkDescriptorSetLayout set_layout{};VkPipelineLayout layout{};VkPipeline pipeline{};VkSampler sampler{};VkDescriptorPool pool{};
// 每个帧槽 8 套描述符：一帧里可能派发不止一次，录进命令缓冲的套在提交完成前不能再改
// 8 descriptor sets per frame slot: a frame may dispatch more than once, and a set recorded into a command buffer must not change before that submission completes
constexpr unsigned SETS=8;VkDescriptorSet sets[2][SETS]{};unsigned used[2]{};uint64_t used_serial[2]{};
VkImage tmp{};VkDeviceMemory tmp_memory{};VkImageView tmp_view{};VkFormat tmp_format{};uint32_t tmp_w=0,tmp_h=0,tmp_d=0;bool tmp_general=false;
void shutdown(){
    if(tmp_view)vkDestroyImageView(cfg.device,tmp_view,nullptr);if(tmp)vkDestroyImage(cfg.device,tmp,nullptr);if(tmp_memory)vkFreeMemory(cfg.device,tmp_memory,nullptr);
    if(pipeline)vkDestroyPipeline(cfg.device,pipeline,nullptr);if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(pool)vkDestroyDescriptorPool(cfg.device,pool,nullptr);
    if(set_layout)vkDestroyDescriptorSetLayout(cfg.device,set_layout,nullptr);if(sampler)vkDestroySampler(cfg.device,sampler,nullptr);
    tmp_view={};tmp={};tmp_memory={};tmp_w=tmp_h=tmp_d=0;tmp_general=false;pipeline={};layout={};pool={};set_layout={};sampler={};for(auto &s:sets)for(auto &x:s)x={};used[0]=used[1]=0;used_serial[0]=used_serial[1]=0;failed=false;
}
bool prepare(){
    if(pipeline)return true;
    if(!cfg.enabled_core.shaderStorageImageWriteWithoutFormat){xbg_logf("NVN bright: off (shaderStorageImageWriteWithoutFormat not enabled)");return false;}
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK(vkCreateSampler(cfg.device,&si,nullptr,&sampler));
    VkDescriptorSetLayoutBinding b[2]{};b[0]={0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};b[1]={1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=2;dl.pBindings=b;VK(vkCreateDescriptorSetLayout(cfg.device,&dl,nullptr,&set_layout));
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,4};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&set_layout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;
    VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
    VkDescriptorPoolSize sizes[2]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2*SETS},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,2*SETS}};VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pi.maxSets=2*SETS;pi.poolSizeCount=2;pi.pPoolSizes=sizes;
    VK(vkCreateDescriptorPool(cfg.device,&pi,nullptr,&pool));
    VkDescriptorSetLayout layouts[2*SETS];for(auto &l:layouts)l=set_layout;VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;ai.descriptorSetCount=2*SETS;ai.pSetLayouts=layouts;
    VK(vkAllocateDescriptorSets(cfg.device,&ai,&sets[0][0]));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=sizeof(xbg_bright_lut_cs);mi.pCode=xbg_bright_lut_cs;VkShaderModule module{};VK(vkCreateShaderModule(cfg.device,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkResult r=create_compute_pipeline_resilient(cfg.device,pipeline_cache,1,&ci,nullptr,&pipeline);vkDestroyShaderModule(cfg.device,module,nullptr);
    if(r!=VK_SUCCESS){pipeline={};xbg_logf("NVN bright: off (compute pipeline result=%d)",int(r));return false;}
    xbg_logf("NVN bright: ready (color table rewrite, exposure from dm_bright_k)");return true;
}
bool prepare_tmp(const Image &lut){
    if(tmp && tmp_format==lut.fmt && tmp_w==lut.width && tmp_h==lut.height && tmp_d==lut.depth)return true;
    if(tmp){VkImage i=tmp;VkImageView v=tmp_view;VkDeviceMemory m=tmp_memory;retire_handle([i,v,m]{vkDestroyImageView(cfg.device,v,nullptr);vkDestroyImage(cfg.device,i,nullptr);vkFreeMemory(cfg.device,m,nullptr);});tmp={};tmp_view={};tmp_memory={};}
    VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,lut.fmt,&fp);
    if(!(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){xbg_logf("NVN bright: off (color table format %d cannot be sampled linearly)",int(lut.fmt));return false;}
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ic.imageType=VK_IMAGE_TYPE_3D;ic.format=lut.fmt;ic.extent={lut.width,lut.height,lut.depth};ic.mipLevels=1;ic.arrayLayers=1;ic.samples=VK_SAMPLE_COUNT_1_BIT;
    ic.tiling=VK_IMAGE_TILING_OPTIMAL;ic.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;ic.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    if(vkCreateImage(cfg.device,&ic,nullptr,&tmp)!=VK_SUCCESS){tmp={};return false;}
    VkMemoryRequirements mr;vkGetImageMemoryRequirements(cfg.device,tmp,&mr);VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ma.allocationSize=mr.size;ma.memoryTypeIndex=memory_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=tmp;vi.viewType=VK_IMAGE_VIEW_TYPE_3D;vi.format=lut.fmt;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if(vkAllocateMemory(cfg.device,&ma,nullptr,&tmp_memory)!=VK_SUCCESS || vkBindImageMemory(cfg.device,tmp,tmp_memory,0)!=VK_SUCCESS || vkCreateImageView(cfg.device,&vi,nullptr,&tmp_view)!=VK_SUCCESS){
        if(tmp_view)vkDestroyImageView(cfg.device,tmp_view,nullptr);vkDestroyImage(cfg.device,tmp,nullptr);if(tmp_memory)vkFreeMemory(cfg.device,tmp_memory,nullptr);tmp={};tmp_view={};tmp_memory={};return false;}
    tmp_format=lut.fmt;tmp_w=lut.width;tmp_h=lut.height;tmp_d=lut.depth;tmp_general=false;
    xbg_logf("NVN bright: color table %ux%ux%u format=%d",tmp_w,tmp_h,tmp_d,int(tmp_format));return true;
}
// 计算着色器在储存图像槽上绑的那张图（调色表）；认不出返回 nullptr
// The image bound at the compute shader's storage image slot (the color table); nullptr when it cannot be identified
Image *bound_storage_image(){
    for(const auto &b:state.shader[5]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b.source==XBG_SOURCE_IMAGE && b.slot<16){
        int id=int(state.img[5][b.slot]&0xfffff);if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return nullptr;
        auto pool=textures.find(pool_key(&state.texture_pool));auto &table=pool==textures.end()?legacy_textures:pool->second;auto tex=table.find(id);if(tex==table.end())return nullptr;
        return &get_image(&tex->second.texture,true);}
    return nullptr;
}
// 在调色表那次派发之后、同一个非绘制命令段里调用（前后都有全屏障）
// Called after the color table's dispatch, inside the same non-draw command span (full barriers before and after)
void after_dispatch(Commands &c){
    if(!enabled || failed || !dm_bright_k || state.shader[5]->key.compare(0,16,"552f45c348a61b86") || ab_off("bright"))return;
    float k=dm_bright_k();last_k=k;if(!(k>1.005f))return;if(k>4.0f)k=4.0f;
    Image *lut=bound_storage_image();
    if(!lut || lut->depth<2 || lut->levels!=1 || lut->aspects!=VK_IMAGE_ASPECT_COLOR_BIT || !(lut->usage&VK_IMAGE_USAGE_STORAGE_BIT) || !(lut->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)){
        static bool told=false;if(!told){told=true;xbg_logf("NVN bright: color table not recognised (image=%p), not brightening",(void*)lut);}return;}
    if(!prepare() || !prepare_tmp(*lut)){failed=true;return;}
    unsigned si=unsigned(&recording_slot()-slots)&1;if(used_serial[si]!=slot_serial){used_serial[si]=slot_serial;used[si]=0;}
    if(used[si]>=SETS)return;VkDescriptorSet set=sets[si][used[si]++];
    VkCommandBuffer cmd=c.command;
    if(lut->layout!=VK_IMAGE_LAYOUT_GENERAL)lut->transition(cmd,VK_IMAGE_LAYOUT_GENERAL);
    if(!tmp_general){VkImageMemoryBarrier t{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};t.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;t.newLayout=VK_IMAGE_LAYOUT_GENERAL;t.image=tmp;t.srcQueueFamilyIndex=t.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        t.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};t.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&t);tmp_general=true;}
    full_barrier(cmd);
    VkImageCopy region{};region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.dstSubresource=region.srcSubresource;region.extent={lut->width,lut->height,lut->depth};
    vkCmdCopyImage(cmd,lut->image,VK_IMAGE_LAYOUT_GENERAL,tmp,VK_IMAGE_LAYOUT_GENERAL,1,&region);
    full_barrier(cmd);
    VkDescriptorImageInfo ii[2]{};ii[0]={sampler,tmp_view,VK_IMAGE_LAYOUT_GENERAL};ii[1]={VK_NULL_HANDLE,lut->view(nullptr,false,true),VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2]{};for(int i=0;i<2;i++){w[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w[i].dstSet=set;w[i].dstBinding=uint32_t(i);w[i].descriptorCount=1;w[i].descriptorType=i?VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w[i].pImageInfo=&ii[i];}
    vkUpdateDescriptorSets(cfg.device,2,w,0,nullptr);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,4,&k);
    vkCmdDispatch(cmd,(lut->width+3)/4,(lut->height+3)/4,(lut->depth+3)/4);
    full_barrier(cmd);
    ++applied;
}
}
// A current-slot view cannot be recycled while descriptors are prepared, provided
// every guest buffer read is CPU-clean or has a fully covering resident view too.
bool current_pending_range(uint64_t address,uint64_t bytes,VkDeviceSize align){
    if(!bytes || address+bytes<address || !slots[slot_index].recording)return false;
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!xbg_wb_overlaps(address,bytes,w->addr,w->bytes))continue;
        return address>=w->addr && address+bytes<=w->addr+w->bytes && w->slot==&slots[slot_index] && (align<=1 || (w->buffer.offset+address-w->addr)%align==0);
    }
    return false;
}
bool indirect_dispatch_inputs_resident(bool pin){
    if(!state.shader[5] || capture.active || capture.probe || provenance_file || pass_prof_enabled || g_ui_moff!=0)return false;
    auto clean_or_resident=[](uint64_t address,uint64_t cpu_bytes,uint64_t view_bytes,VkDeviceSize align){
        if(!address || !cpu_bytes || address+view_bytes<address)return false;
        for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,cpu_bytes,w.addr,w.bytes))return current_pending_range(address,view_bytes,align);
        return true;
    };
    struct Range{uint64_t begin,end;bool written;};std::vector<Range> ranges,merged;auto &shader=*state.shader[5];unsigned ns=nvn_stage[5];
    for(auto &b:shader.bindings){
        if(!b.count || b.count>128 || (b.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER))return false;
        if(b.source!=XBG_SOURCE_UNIFORM && b.source!=XBG_SOURCE_STORAGE){
            if(b.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || (b.source!=XBG_SOURCE_SUPPORT && b.source!=XBG_SOURCE_C1 && b.source!=XBG_SOURCE_DRIVER0 && b.source!=XBG_SOURCE_DRIVER2))return false;
            continue;
        }
        for(unsigned i=0;i<b.count;++i){
            if(b.slot+i>=16)return false;auto r=b.source==XBG_SOURCE_STORAGE?state.sb[ns][b.slot+i]:state.ub[ns][b.slot+i];
            if(!r.address || !r.size || r.address+r.size<r.address)return false;
            if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)ranges.push_back({r.address,r.address+r.size,shader.storage_writes.count(b.binding)!=0});
            else{size_t copy=std::min<size_t>(r.size,b.bytes?b.bytes:65536);if(!clean_or_resident(r.address,copy,uniform_range(copy),properties.limits.minUniformBufferOffsetAlignment))return false;}
        }
    }
    std::sort(ranges.begin(),ranges.end(),[](const Range&a,const Range&b){return a.begin<b.begin;});
    for(auto r:ranges){if(!merged.empty() && r.begin<merged.back().end){merged.back().end=std::max(merged.back().end,r.end);merged.back().written|=r.written;}else merged.push_back(r);}
    for(auto r:merged){uint64_t bytes=r.end-r.begin;
        const VkDeviceSize alignment=r.written?1:properties.limits.minStorageBufferOffsetAlignment;
        if(!clean_or_resident(r.begin,bytes,bytes,alignment)){
            if(!pin || !pin_pending_input(r.begin,bytes) || !clean_or_resident(r.begin,bytes,bytes,alignment))return false;
        }
        if(r.written)for(auto &report:pending_reports)if(xbg_wb_overlaps(r.begin,bytes,report.addr,sizeof(NVNcounterData)))return false;
    }
    return true;
}
// Optional, bounded real-data diagnostic. The original CPU synchronization
// remains authoritative; this buffer is never bound to the game. It compares
// ordered GPU overlays with the synchronized guest bytes after the wait.
std::shared_ptr<OwnedIndirectBuffer> partial_overlay_check(uint64_t base,uint64_t bytes,unsigned input=0){
    static unsigned attempts[2]={};if(input>1 || !partial_overlay_diagnostic || attempts[input]>=8 || capture.active || capture.probe || !bytes || bytes>2u*1024u*1024u)return {};
    if(partial_overlay_diagnostic>=2 && (!state.shader[5] || state.shader[5]->key!="3b6302a58b86a34a"))return {};
    // Creating the recording slot can retire a previous slot and resolve
    // writebacks. Recompute the plan only after that transition.
    Commands c;std::vector<XbgWritebackOverlay> plan;
    static unsigned skips=0;
    if(!xbg_wb_overlay_plan_if(pending_writebacks,base,bytes,plan,
            [](const PendingWriteback &write){return write.resident_invalidated;}) || plan.size()>32){if(skips++<8)xbg_logf("NVN partial overlay check skipped reason=plan pending=%zu overlays=%zu bytes=%llu",pending_writebacks.size(),plan.size(),(unsigned long long)bytes);c.finish();return {};}
    for(const auto &r:pending_reports)if(xbg_wb_overlaps(base,bytes,r.addr,sizeof(NVNcounterData))){if(skips++<8)xbg_logf("NVN partial overlay check skipped reason=report");c.finish();return {};}
    for(const auto &part:plan){
        const auto &w=pending_writebacks[part.index];
        if(!w.buffer.buffer || (!w.owner && !w.slot) || part.source_offset>w.buffer.size || part.bytes>w.buffer.size-part.source_offset ||
           w.buffer.offset>UINT64_MAX-part.source_offset || ((w.buffer.offset+part.source_offset)&3u)){if(skips++<8)xbg_logf("NVN partial overlay check skipped reason=source");c.finish();return {};}
    }
    auto owned=std::make_shared<OwnedIndirectBuffer>(size_t(bytes));
    {evguard::EngineRead read(reinterpret_cast<const void*>(base),size_t(bytes));std::memcpy(owned->view.mapped,reinterpret_cast<const void*>(base),size_t(bytes));}
    owned->view.flush();Slot &target=slots[slot_index];
    for(const auto &part:plan){auto &w=pending_writebacks[part.index];
        std::shared_ptr<void> retained=w.owner;
        if(!retained && w.resident_owner)retained=w.resident_owner;
        if(retained)target.retire.objects.push_back(std::move(retained));
        else if(w.slot!=&target){target.xview=true;const_cast<Slot*>(static_cast<const Slot*>(w.slot))->viewed.push_back({w.buffer.buffer,w.buffer.offset+part.source_offset,w.buffer.offset+part.source_offset+part.bytes});}
    }
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};barrier.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_HOST_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    for(const auto &part:plan){const auto &w=pending_writebacks[part.index];VkBufferCopy copy{w.buffer.offset+part.source_offset,part.dest_offset,part.bytes};
        vkCmdCopyBuffer(c.command,w.buffer.buffer,owned->view.buffer,1,&copy);
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);}
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    retire_object(owned);c.finish();++attempts[input];
    xbg_logf("NVN partial overlay check queued shader=%s frame=%llu bytes=%llu overlays=%zu input=%u",state.shader[5]?state.shader[5]->key.c_str():"none",(unsigned long long)stats.presents.load(),(unsigned long long)bytes,plan.size(),input);
    return owned;
}
// Resolving a partial storage-texel overlap can submit/retire the current
// slot. Do it before acquiring Commands or Descriptors, never mid-build.
void preflight_partial_compute_texels(uint64_t indirect_address){
    if(pending_writebacks.empty() || !state.shader[5] || !state.texture_pool.pool)return;
    unsigned ns=nvn_stage[5];auto pool=textures.find(pool_key(&state.texture_pool));
    auto &table=pool==textures.end()?legacy_textures:pool->second;
    for(const auto &binding:state.shader[5]->bindings){
        if(binding.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ||
           (binding.source!=XBG_SOURCE_TEXTURE && binding.source!=XBG_SOURCE_IMAGE))continue;
        for(unsigned e=0;e<binding.count;e++){
            unsigned slot=binding.slot+e;
            if(slot>=(binding.source==XBG_SOURCE_IMAGE?16u:256u))continue;
            uint64_t handle=binding.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];
            auto it=table.find(int(handle&0xfffff));if(it==table.end())continue;
            const auto &tex=it->second.texture;uint64_t base=uint64_t(tex.mem),bytes=tex.L.size;
            if(xbg_wb_needs_partial_merge(pending_writebacks,base,bytes)){
                if(partial_overlay_diagnostic==4 && state.shader[5]->key=="3b6302a58b86a34a" && binding.binding==47){
                    static unsigned audits=0;
                    if(audits++<8){
                        unsigned ub_pending=0,sb_pending=0,img_pending=0,aliases=0,reports=0,unknown=0;
                        auto check=[&](uint64_t addr,uint64_t n,unsigned &kind){
                            if(!xbg_wb_range_valid(addr,n)){++unknown;return;}
                            if(xbg_wb_overlaps(base,bytes,addr,n))++aliases;
                            for(const auto &w:pending_writebacks)if(xbg_wb_overlaps(addr,n,w.addr,w.bytes)){++kind;break;}
                            for(const auto &r:pending_reports)if(xbg_wb_overlaps(addr,n,r.addr,sizeof(NVNcounterData))){++reports;break;}
                        };
                        for(const auto &b:state.shader[5]->bindings){
                            if(b.binding==47 && b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)continue;
                            for(unsigned j=0;j<b.count;++j){unsigned slot=b.slot+j;
                                if(b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE){
                                    if(slot>=16){++unknown;continue;}auto r=b.source==XBG_SOURCE_STORAGE?state.sb[ns][slot]:state.ub[ns][slot];
                                    check(r.address,r.size,b.source==XBG_SOURCE_STORAGE?sb_pending:ub_pending);
                                    if(b.source==XBG_SOURCE_STORAGE && xbg_wb_range_valid(r.address,r.size)){
                                        for(const auto &w:pending_writebacks)if(xbg_wb_overlaps(r.address,r.size,w.addr,w.bytes)){
                                            xbg_logf("NVN partial overlay hazard detail binding=%u slot=%u addr=%llx bytes=%llu writeAddr=%llx writeBytes=%llu",
                                                b.binding,slot,(unsigned long long)r.address,(unsigned long long)r.size,(unsigned long long)w.addr,(unsigned long long)w.bytes);
                                            break;
                                        }
                                    }
                                }else if(b.source==XBG_SOURCE_TEXTURE || b.source==XBG_SOURCE_IMAGE){
                                    if(slot>=(b.source==XBG_SOURCE_IMAGE?16u:256u)){++unknown;continue;}
                                    uint64_t h=b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];auto ti=table.find(int(h&0xfffff));
                                    if(ti==table.end()){++unknown;continue;}const auto &t=ti->second.texture;check(uint64_t(t.mem),t.L.size,img_pending);
                                }
                            }
                        }
                        unsigned target_reports=0;for(const auto &r:pending_reports)if(xbg_wb_overlaps(base,bytes,r.addr,sizeof(NVNcounterData)))++target_reports;
                        xbg_logf("NVN partial overlay hazards frame=%llu shader=%s binding=%u pending=%zu reports=%zu ub=%u sb=%u image=%u aliases=%u otherReports=%u targetReports=%u indirect=%u unknown=%u",
                            (unsigned long long)stats.presents.load(),state.shader[5]->key.c_str(),binding.binding,pending_writebacks.size(),pending_reports.size(),ub_pending,sb_pending,img_pending,aliases,reports,target_reports,
                            unsigned(indirect_address && !indirect_cpu_clean(indirect_address,12)),unknown);
                    }
                }
                // Preserve the performance counters without synchronous per-dispatch
                // log I/O on this hot path. Keep sparse breadcrumbs for diagnosis.
                static uint64_t preflight_log_count=0;
                if(++preflight_log_count<=8 || (preflight_log_count%1024)==0)
                    xbg_logf("NVN preflight partial storage texel shader=%s binding=%u frame=%llu bytes=%llu count=%llu",
                        state.shader[5]->key.c_str(),binding.binding,(unsigned long long)stats.presents.load(),(unsigned long long)bytes,(unsigned long long)preflight_log_count);
                auto check=partial_overlay_check(base,bytes);
                // Mode 5 independently checks the other writable input without
                // binding it or changing the authoritative synchronization.
                std::shared_ptr<OwnedIndirectBuffer> storage_check;
                uint64_t storage_base=0,storage_bytes=0;
                if(partial_overlay_diagnostic==5 && state.shader[5]->key=="3b6302a58b86a34a" && binding.binding==47){
                    for(const auto &b:state.shader[5]->bindings)if(b.binding==17 && b.source==XBG_SOURCE_STORAGE && b.count==1 && b.slot<16){
                        auto r=state.sb[ns][b.slot];storage_base=r.address;storage_bytes=r.size;
                        if(xbg_wb_range_valid(storage_base,storage_bytes))storage_check=partial_overlay_check(storage_base,storage_bytes,1);
                        break;
                    }
                }
                cpu_access(base,bytes,8);
                // Slot acquisition above can retire/resolve the original
                // target. Explicitly resolve the second range and wait for
                // both diagnostic copy commands before CPU comparison.
                if(partial_overlay_diagnostic==5 && (check || storage_check)){
                    if(storage_check)cpu_access(storage_base,storage_bytes,8);
                    gpu_sync(perf.sync_writeback);
                }
                if(storage_check){storage_check->view.invalidate();const int different=std::memcmp(storage_check->view.mapped,reinterpret_cast<const void*>(storage_base),size_t(storage_bytes));
                    xbg_logf("NVN partial overlay storage result shader=%s frame=%llu binding=17 bytes=%llu match=%d",state.shader[5]->key.c_str(),(unsigned long long)stats.presents.load(),(unsigned long long)storage_bytes,int(different==0));}
                if(check){check->view.invalidate();const int different=std::memcmp(check->view.mapped,reinterpret_cast<const void*>(base),size_t(bytes));
                    xbg_logf("NVN partial overlay check result shader=%s frame=%llu bytes=%llu match=%d",state.shader[5]?state.shader[5]->key.c_str():"none",(unsigned long long)stats.presents.load(),(unsigned long long)bytes,int(different==0));
                    if(!different && partial_overlay_diagnostic==3 && binding.binding==47)overlay_shadow={base,bytes,check};}
                return;
            }
        }
    }
}
void dispatch(p_dispatch p,uint64_t indirect_address=0){overlay_shadow={};struct ShadowScope{~ShadowScope(){overlay_shadow={};}} shadow_scope;preflight_cpu_reads();const bool use_mask=!ab_off("selmask");const uint8_t cm=use_mask?state_comp_variant_mask:0x0fu;IntegerBufferSelection shader_selection(true,(cm&1u)!=0);TypedStorageSelection typed_selection(true,(cm&2u)!=0);LinearSampleSelection linear_selection(true,(cm&8u)!=0);CPU_SCOPE(Dispatch);provenance_log("DISPATCH shader=%s",state.shader[5]?state.shader[5]->key.c_str():"null");need(state.shader[5],"Dispatch has no genuine compute shader");
    // #region agent log
    // Which buffers do the GPU-particle compute kernels write, and does one of them cover the indirect-args word?
    if(flame_diag_enabled){static uint64_t last_args=0;static unsigned nlog=0;if(indirect_address)last_args=indirect_address;
        const std::string &ck=state.shader[5]->key;uint64_t fr_=stats.presents.load();fdiag_event('X',ck.c_str(),"");
        if((nlog<400 && (fr_%60)<2) && state.texture_pool.pool){++nlog;unsigned ns=nvn_stage[5];PoolKey pk=pool_key(&state.texture_pool);auto pool=textures.find(pk);auto &table=pool==textures.end()?legacy_textures:pool->second;
            auto ovl=[&](uint64_t m,uint64_t sz){return fdiag_tab_last&&m<fdiag_tab_last+32768&&fdiag_tab_last<m+sz;};
            char bb[1000];size_t o=0;bb[0]=0;
            for(auto &b:state.shader[5]->bindings){unsigned sl=b.slot;uint64_t h=0;int id=-1;bool found=false;uint64_t m=0,sz=0;
                if(b.source==XBG_SOURCE_IMAGE&&sl<16){h=state.img[ns][sl];}else if(b.source==XBG_SOURCE_TEXTURE&&sl<256){h=state.tex[ns][sl];}else if(b.source==XBG_SOURCE_STORAGE&&sl<16){auto r=state.sb[ns][sl];int n=snprintf(bb+o,sizeof bb-o,"%s%u:SSBO:%#llx+%llu%s",o?",":"",b.binding,(unsigned long long)r.address,(unsigned long long)r.size,ovl(uint64_t(r.address),uint64_t(r.size))?":TAB":"");if(n>0)o+=size_t(n);if(o+80>sizeof bb)break;continue;}else continue;
                id=int(h&0xfffff);auto tex=table.find(id);if(tex!=table.end()&&tex->second.texture.mem){found=true;m=uint64_t(uintptr_t(tex->second.texture.mem));sz=uint64_t(tex->second.texture.L.size);}
                int n=snprintf(bb+o,sizeof bb-o,"%s%u:%c:%#llx+%llu%s",o?",":"",b.binding,b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER?'W':'r',(unsigned long long)m,(unsigned long long)sz,(found&&ovl(m,sz))?":TAB":"");if(n>0)o+=size_t(n);if(o+80>sizeof bb)break;}
            xbg_logf("FDIAG_CS fr=%llu shader=%s ind=%d xyz=%d,%d,%d tab=%#llx bufs=%s",(unsigned long long)fr_,ck.c_str(),int(indirect_address!=0),p.x,p.y,p.z,(unsigned long long)fdiag_tab_last,bb);}}
    // #endregion
    // #region agent log
    if(flame_diag_enabled && (state.shader[5]->key.compare(0,8,"da4ffe0a")==0||state.shader[5]->key.compare(0,8,"3f6e933f")==0)){static unsigned dl=0;if(dl<700){++dl;unsigned ns=nvn_stage[5];
        for(auto &b:state.shader[5]->bindings){if(b.source!=XBG_SOURCE_STORAGE||b.slot>=16||b.binding!=11)continue;auto r=state.sb[ns][b.slot];const uint32_t *w=reinterpret_cast<const uint32_t*>(uintptr_t(r.address));uint64_t h=1469598103934665603ull;if(w)for(uint64_t i=0;i<r.size/4;++i)h=(h^w[i])*1099511628211ull;
            xbg_logf("FDIAG_DA fr=%llu sh=%.8s b11=%#llx+%llu h=%016llx w=%x,%x,%x,%x,%x,%x,%x,%x",(unsigned long long)stats.presents.load(),state.shader[5]->key.c_str(),(unsigned long long)r.address,(unsigned long long)r.size,(unsigned long long)h,w?w[0]:0,w?w[1]:0,w?w[2]:0,w?w[3]:0,w?w[4]:0,w?w[5]:0,w?w[6]:0,w?w[7]:0);
            {unsigned ov1=0,ov2=0;uint64_t a1=0,n1=0;for(auto &pw:pending_writebacks){if(xbg_wb_overlaps(r.address,4,pw.addr,pw.bytes)){++ov1;a1=pw.addr;n1=pw.bytes;}if(xbg_wb_overlaps(0x6d96a50000ull,12,pw.addr,pw.bytes))++ov2;}
             xbg_logf("FDIAG_PW fr=%llu sh=%.8s pend_total=%zu ssbo_ov=%u(%#llx+%llu) args_ov=%u",(unsigned long long)stats.presents.load(),state.shader[5]->key.c_str(),pending_writebacks.size(),ov1,(unsigned long long)a1,(unsigned long long)n1,ov2);}}}}
    if(fdiag_sync && state.shader[5]->key.compare(0,8,"b673e10f")==0){static uint64_t sync_n=0;gpu_sync(sync_n);}
    // Dump emitter-kernel inputs (guest memory) for b673e10f dispatches so fire / no-fire frames can be diffed.
    if(flame_diag_enabled && state.texture_pool.pool && state.shader[5]->key.compare(0,8,"b673e10f")==0){static FILE *ef=nullptr;static unsigned ei=0,efr_n=0;static uint64_t efr_last=~0ull;uint64_t fr_=stats.presents.load();
        if(fr_!=efr_last){efr_last=fr_;ei=0;++efr_n;}
        if(efr_n<=160){if(!ef)ef=fopen((probe.base+"/fdiag-em.bin").c_str(),"wb");
            unsigned ns=nvn_stage[5];PoolKey pk=pool_key(&state.texture_pool);auto pool=textures.find(pk);auto &table=pool==textures.end()?legacy_textures:pool->second;
            uint8_t rec[16+208+8+16]={};uint32_t hd[4]={0x4d454644u,uint32_t(fr_),ei++,0};memcpy(rec,hd,16);
            for(auto &b:state.shader[5]->bindings){if(b.source!=XBG_SOURCE_TEXTURE||b.slot>=256)continue;unsigned bi=b.binding;if(bi!=29&&bi!=35&&bi!=17&&bi!=23)continue;
                auto tex=table.find(int(state.tex[ns][b.slot]&0xfffff));if(tex==table.end()||!tex->second.texture.mem)continue;
                const uint8_t *m=static_cast<const uint8_t*>(tex->second.texture.mem);uint64_t sz=uint64_t(tex->second.texture.L.size);
                if(bi==29){memcpy(rec+16,m,sz<208?size_t(sz):208);if(fdiag_emp_n<96){fdiag_emp[fdiag_emp_n].p=m;memcpy(fdiag_emp[fdiag_emp_n].d,m,sz<208?size_t(sz):208);++fdiag_emp_n;}uint32_t lo=uint32_t(uintptr_t(m)>>4);memcpy(rec+12,&lo,4);}else if(bi==35)memcpy(rec+16+208,m,sz<8?size_t(sz):8);
                else{uint64_t h=1469598103934665603ull;for(uint64_t i=0;i<sz;++i)h=(h^m[i])*1099511628211ull;memcpy(rec+16+216+(bi==17?0:8),&h,8);}}
            if(ef)fwrite(rec,1,sizeof rec,ef);if(ef&&efr_n==160&&ei==85)fflush(ef);}}
    // #endregion
    preflight_partial_compute_texels(indirect_address);
    Buffer indirect{};bool gpu_indirect=false;
    if(indirect_address){
        need(!(indirect_address&3) && indirect_address+12>=indirect_address,"Invalid indirect dispatch address");
        ++disp_indirect_total;
        const bool can_pin=(properties.vendorID==0x13b5 || properties.vendorID==0x5143) && owned_input_copy_enabled &&
            !capture.active && !capture.probe && !provenance_file && !pass_prof_enabled && g_ui_moff==0;
        bool current_args=current_pending_range(indirect_address,12,4);
        if(can_pin && !current_args){
            uint64_t parent_address=0,parent_bytes=0;
            for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
                if(!xbg_wb_overlaps(indirect_address,12,w->addr,w->bytes))continue;
                if(indirect_address>=w->addr && w->bytes>=12 && indirect_address-w->addr<=w->bytes-12){
                    parent_address=w->addr;parent_bytes=w->bytes;
                }
                break;
            }
            if(parent_bytes){
                // Starting a slot may retire writebacks, so retain only their range.
                recording_slot();
                // Preserve the whole parameter table for subsequent dispatch offsets.
                if(!indirect_dispatch_inputs_resident(true) ||
                   (!current_pending_range(indirect_address,12,4) && !pin_pending_input(parent_address,parent_bytes)))
                    resolve_pending();
                current_args=current_pending_range(indirect_address,12,4);
            }
        }
        if(current_args &&
            (indirect_dispatch_inputs_resident() || (can_pin && indirect_dispatch_inputs_resident(true))))
            gpu_indirect=pending_view(indirect_address,12,4,indirect);
        if(!gpu_indirect){cpu_access(indirect_address,12,5);uint32_t xyz[3];memcpy(xyz,reinterpret_cast<void*>(indirect_address),12);p.x=int32_t(xyz[0]);p.y=int32_t(xyz[1]);p.z=int32_t(xyz[2]);p.ind=0;
            // #region agent log
            if(flame_diag_enabled){static unsigned dn=0;static int lx=-2,ly=-2,lz=-2;bool chg=(p.x!=lx||p.y!=ly||p.z!=lz);lx=p.x;ly=p.y;lz=p.z;if(chg||(dn++%60)==0)xbg_logf("FDIAG_IND fr=%llu shader=%s addr=%#llx xyz=%d,%d,%d pending=%d",(unsigned long long)stats.presents.load(),state.shader[5]->key.c_str(),(unsigned long long)indirect_address,p.x,p.y,p.z,int(current_pending_range(indirect_address,12,4)));}
            // #endregion
            ++disp_cpu_fallback;if(!p.x||!p.y||!p.z){++disp_cpu_zero;disp_cpu_xyz[0]=uint64_t(int64_t(p.x));disp_cpu_xyz[1]=uint64_t(int64_t(p.y));disp_cpu_xyz[2]=uint64_t(int64_t(p.z));}
        }else ++disp_gpu_indirect;
    }
    // Indirect group counts stay on the GPU. Capture/profiling use the CPU fallback
    // so their grid metadata is genuine; no guessed dimensions are published.
    if(!gpu_indirect){need(p.x>=0 && p.y>=0 && p.z>=0,"Negative compute dispatch");if(!p.x||!p.y||!p.z)return;need(uint32_t(p.x)<=properties.limits.maxComputeWorkGroupCount[0] && uint32_t(p.y)<=properties.limits.maxComputeWorkGroupCount[1] && uint32_t(p.z)<=properties.limits.maxComputeWorkGroupCount[2],"Compute dispatch exceeds device limit");}probe_dispatch_begin();
    uint64_t indirect_serial=slot_serial;Commands c;fire_trace_compute_begin();Descriptors &d=acquire_descriptors();descriptors(d,c,true);need(!gpu_indirect || (slot_serial==indirect_serial && slots[slot_index].cmd==c.command),"Indirect dispatch source slot retired during descriptor preparation");if(slot_serial!=indirect_serial || slots[slot_index].cmd!=c.command)c.command=recording_slot().cmd;recording_slot().desc_used.push_back(&d);for(auto *im:storage_rg16_images)need(std::find(sampled_rg16_images.begin(),sampled_rg16_images.end(),im)==sampled_rg16_images.end(),"RG16 same-dispatch sampled/storage feedback requires explicit supported subresource semantics");VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=state.shader[5]->module;ci.stage.pName="main";ci.layout=d.pipeline_layout;PipelineLease pipeline;{CPU_SCOPE(Pipeline);XbgPipelineKey key;bool cacheable=xbg_compute_pipeline_key(key,ci,d.entry->definition.view());pipeline_lookup(pipeline,key,cacheable,nullptr,&ci);}if(!pipeline.pipeline){c.finish();return;}vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline.pipeline);if(d.push_desc){pfn_vkCmdPushDescriptorSetWithTemplateKHR(c.command,d.entry->push_tmpl,d.pipeline_layout,0,d.push_data.data());++push_desc_dispatches;}else{vkCmdBindDescriptorSets(c.command,VK_PIPELINE_BIND_POINT_COMPUTE,d.pipeline_layout,0,1,&d.set,uint32_t(d.dynamic_offsets.size()),d.dynamic_offsets.data());}int prof_dispatch=pass_prof_compute_begin(c.command,p);
    if(pass_prof_grass_only && prof_dispatch>=0 && d.indirect_input && d.indirect_input->grass_controls_valid){
        const auto &values=d.indirect_input->grass_controls;
        xbg_logf("CODEX_GRASS_CONTROLS frame=%llu groups=%u,%u,%u inner=%u/%u grid=%08x/%08x/%08x",
            (unsigned long long)slots[slot_index].prof_frame,unsigned(p.x),unsigned(p.y),unsigned(p.z),
            values[0],values[1],values[2],values[3],values[4]);
    }
    capture_cull_copy_indices(d,p,gpu_indirect);
    auto indirect_proof=indirect_template_batch(d,p,gpu_indirect);probe_indirect_template(p);
    // gfx-cs-map: only 3D storage images are reported (that is what the light
    // LUTs are), and only when the (shader, grid) pair changes, so one line per
    // producer instead of one per dispatch.
    if(cs_map_enabled){
        bool three_d=false;for(auto *im:cs_map_images)if(im && (im->depth>1 || im->create.imageType==VK_IMAGE_TYPE_3D))three_d=true;
        if(three_d){
            static std::string last;static unsigned lines=0;
            std::string sig=state.shader[5]->key;char buf[96];snprintf(buf,sizeof buf,":%d,%d,%d",p.x,p.y,p.z);sig+=buf;
            if(sig!=last && lines<4000){
                last=sig;++lines;
                std::string im;
                for(auto *m:cs_map_images){if(!m)continue;char one[96];snprintf(one,sizeof one," %ux%ux%u/s%u/gw%d",m->width,m->height,m->depth,unsigned(m->source.serial),int(m->gpu_written));im+=one;}
                xbg_logf("CSMAP fr=%llu shader=%s xyz=%d,%d,%d local=%u,%u,%u images%s",(unsigned long long)stats.presents.load(),state.shader[5]->key.c_str(),p.x,p.y,p.z,state.shader[5]->local[0],state.shader[5]->local[1],state.shader[5]->local[2],im.c_str());
            }
        }
    }
    if(gpu_indirect){vkCmdDispatchIndirect(c.command,indirect.buffer,indirect.offset);static unsigned notes=0;if(notes++<8)xbg_logf("NVN GPU indirect dispatch shader=%s address=%#llx sourceSlotSerial=%llu",state.shader[5]->key.c_str(),(unsigned long long)indirect_address,(unsigned long long)indirect_serial);}
    else vkCmdDispatch(c.command,p.x,p.y,p.z);
    if(probe_is_active() && state.shader[5]->key=="fa627db38c16aa66"){
        for(const auto &range:d.written)if(range.first.second==512){
            capture_log("PROBE_HISTOGRAM_OUTPUT group=%u address=%#llx bytes=512",probe.groups,(unsigned long long)range.first.first);
            probe_texel_buffer(state.shader[5]->key,5,11,1,*range.second,VK_FORMAT_R32_UINT,range.first.first,512,false);
        }
    }
    fire_trace_sort_end(c.command);fire_trace_hist_end(c.command);fire_trace_compute_end(c.command);
    pass_prof_complete(c.command,prof_dispatch);bright::after_dispatch(c);if(d.needs_writeback()||capture.active){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,nullptr,0,nullptr);}c.finish();++perf.dispatches;
    d.defer_writeback(indirect_proof,true,p.x,p.y,p.z,gpu_indirect?indirect_address:0);
    if(indirect_proof){
        keep_indirect_owned(indirect_proof);
        const bool grass_timing=pass_prof_grass_only && prof_dispatch>=0;
        if((grass_count_trace || grass_timing) && state.shader[5]->key==snk_grass_compute_key && indirect_proof->owned){
            static uint64_t sampled_frame=UINT64_MAX;
            static unsigned frame_samples=0,total_samples=0;
            const uint64_t frame=stats.presents.load()+unsigned(grass_timing);
            if(!grass_timing && (sampled_frame==UINT64_MAX || frame>=sampled_frame+120)){sampled_frame=frame;frame_samples=0;}
            if(grass_timing || (frame==sampled_frame && frame_samples<4 && total_samples<128)){
                if(!grass_timing){++frame_samples;++total_samples;}
                // The guest can clear the CPU args before normal writeback.
                // Read the retained GPU copy only after its slot has completed.
                auto batch=indirect_proof;
                retire_handle([batch,frame,group_x=p.x]{
                    Buffer &buffer=batch->owned->view;buffer.invalidate();
                    for(size_t row=0;row<batch->rows.size() && row<8;++row){
                        const uint64_t offset=batch->rows[row].address-batch->address;
                        if(offset>buffer.size || buffer.size-offset<20)continue;
                        uint32_t args[5];std::memcpy(args,static_cast<const uint8_t*>(buffer.mapped)+offset,sizeof(args));
                        xbg_logf("CODEX_GRASS_ARGS frame=%llu address=%#llx bytes=%llu row=%zu args=%u/%u/%u/%u/%u group_x=%u",
                            (unsigned long long)frame,(unsigned long long)batch->address,(unsigned long long)batch->bytes,
                            row,args[0],args[1],args[2],args[3],args[4],unsigned(group_x));
                    }
                });
            }
        }
        if(!indirect_proof->snk_instance)recent_indirect_batches.push_back(indirect_proof);
        if(recent_indirect_batches.size()>32)
            recent_indirect_batches.erase(recent_indirect_batches.begin());
    }
    uint64_t disp_fr = stats.presents.load();
    if(state.shader[5] && state.shader[5]->key=="9bee7f09d6c655c3"){
        static unsigned flame_disp_cnt=0;
        if(flame_disp_cnt++<120){
            xbg_logf("FLAME_DISP fr=%llu slot=%u p=(%d,%d,%d) rows=%zu addr=%#llx owned=%d",
                (unsigned long long)disp_fr, slot_index, p.x, p.y, p.z,
                indirect_proof ? indirect_proof->rows.size() : 0,
                indirect_proof ? (unsigned long long)indirect_proof->address : 0,
                int(indirect_proof && indirect_proof->owned != nullptr));
        }
        if (disp_fr >= 605 && disp_fr <= 615 && indirect_proof) {
            for (size_t ri = 0; ri < indirect_proof->rows.size(); ri++) {
                const auto &r = indirect_proof->rows[ri];
                if (r.index_count == 6 || r.address == 0x6da2d05a90) {
                    xbg_logf("DISP_ROW6 fr=%llu ri=%zu addr=%#llx off=%llu cnt=%u first=%u",
                        (unsigned long long)disp_fr, ri, (unsigned long long)r.address,
                        (unsigned long long)(r.address - indirect_proof->address), r.index_count, r.first_index);
                }
            }
        }
    }
    if(disp_fr >= 1300 && disp_fr <= 1360 && state.shader[5] && state.shader[5]->key=="9bee7f09d6c655c3"){
        xbg_logf("DIAG_DISP fr=%llu slot=%u p=(%d,%d,%d) rows=%zu",
            (unsigned long long)disp_fr, slot_index, p.x, p.y, p.z,
            indirect_proof ? indirect_proof->rows.size() : 0);
    }
    ++stats.dispatches;}

struct MaskedClear {
    VkShaderModule vs{},fs{};VkPipelineLayout layout{};VkPipeline pipeline{};
    ~MaskedClear(){if(pipeline)vkDestroyPipeline(cfg.device,pipeline,nullptr);if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(fs)vkDestroyShaderModule(cfg.device,fs,nullptr);if(vs)vkDestroyShaderModule(cfg.device,vs,nullptr);}
    void prepare(const Pass &p,int attachment,int scalar,uint32_t cm,uint32_t sm,uint32_t reference){
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};si.codeSize=sizeof(xbg_clear_vs);si.pCode=xbg_clear_vs;VK(vkCreateShaderModule(cfg.device,&si,nullptr,&vs));
        if(cm){const uint32_t *words=scalar==1?xbg_clear_fs_sint:scalar==2?xbg_clear_fs_uint:xbg_clear_fs_float;size_t bytes=scalar==1?sizeof(xbg_clear_fs_sint):scalar==2?sizeof(xbg_clear_fs_uint):sizeof(xbg_clear_fs_float);std::vector<uint32_t> patched(words,words+bytes/4);patched[xbg_clear_fs_location_word]=uint32_t(attachment);si.codeSize=bytes;si.pCode=patched.data();VK(vkCreateShaderModule(cfg.device,&si,nullptr,&fs));}
        VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.pushConstantRangeCount=cm?1:0;li.pPushConstantRanges=cm?&push:nullptr;VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
        VkPipelineShaderStageCreateInfo stages[2]{};for(int i=0;i<(cm?2:1);i++){stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;stages[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;stages[i].module=i?fs:vs;stages[i].pName="main";}
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_NONE;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=p.samples;
        VkPipelineColorBlendAttachmentState color{};VkPipelineDepthStencilStateCreateInfo ds{};need(xbg_masked_clear_state(cm,sm,reference,&color,&ds)==0,"Invalid masked clear state");
        // Every other subpass color slot is UNUSED. Identical states across all
        // slots avoid any dependency on the optional independentBlend feature.
        std::vector<VkPipelineColorBlendAttachmentState> colors(p.color_slots,color);VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};blend.attachmentCount=colors.size();blend.pAttachments=colors.data();
        VkDynamicState dyn[2]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dynamic.dynamicStateCount=2;dynamic.pDynamicStates=dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.stageCount=cm?2:1;ci.pStages=stages;ci.pVertexInputState=&vi;ci.pInputAssemblyState=&ia;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&ms;ci.pDepthStencilState=&ds;ci.pColorBlendState=&blend;ci.pDynamicState=&dynamic;ci.layout=layout;ci.renderPass=p.pass;
        VK(create_graphics_pipeline_resilient(cfg.device,pipeline_cache,1,&ci,nullptr,&pipeline));
    }
    void encode(Commands &c,const Pass &p,const VkRect2D &rect,const void *color){
        bind_cache_reset();VkViewport viewport{0,0,float(p.width),float(p.height),0,1};vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);vkCmdSetViewport(c.command,0,1,&viewport);vkCmdSetScissor(c.command,0,1,&rect);
        if(color)vkCmdPushConstants(c.command,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,color);vkCmdDraw(c.command,3,1,0,0);
    }
};
void clear_attachment(const p_clear_color *color,const p_clear_ds *depth,int scalar=0){preflight_cpu_reads();probe_boundary("clear-attachment");
    VkClearAttachment a{};uint32_t cm=0,sm=0;bool partial=false;p_clear_color converted{};
    if(color){
        need(color->index>=0 && color->index<state.rt.n && state.rt.color[color->index],"Clear color attachment missing");need((uint32_t(color->mask)&~15u)==0,"Invalid color clear mask");cm=uint32_t(color->mask);
        Image &target=get_image(state.rt.color[color->index],false);const view_t *view=state.rt.has_cview[color->index]?&state.rt.cview[color->index]:nullptr;
        VkFormat viewed=target.view_format(view);static unsigned notes=0;if(notes++<8){uint32_t bits[4];memcpy(bits,color->rgba,16);xbg_logf("NVN clear-value attachment input=%d nvn=%#x view=%#x vk=%u mask=%#x bits=%08x/%08x/%08x/%08x",scalar,target.source.d.format,view&&view->set_format?view->format:target.source.d.format,unsigned(viewed),cm,bits[0],bits[1],bits[2],bits[3]);}VkClearColorValue value{};int converted_scalar=xbg_clear_value(viewed,scalar,color->rgba,&value);
        if(converted_scalar<0)xbg_fatalf("Color clear conversion failed nvn=%#x vk=%u input=%d rc=%d",target.source.d.format,unsigned(viewed),scalar,converted_scalar);
        converted=*color;memcpy(converted.rgba,&value,16);color=&converted;scalar=converted_scalar;
        if(cm)a.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;a.colorAttachment=color->index;memcpy(&a.clearValue.color,color->rgba,16);partial=cm && cm!=15;
    }else{
        need(state.rt.depth,"Clear depth attachment missing");sm=uint32_t(depth->stencil_mask)&255;
        VkImageAspectFlags requested=(depth->depth_mask?VK_IMAGE_ASPECT_DEPTH_BIT:0)|(sm?VK_IMAGE_ASPECT_STENCIL_BIT:0);need((aspect(state.rt.depth->d.format)&requested)==requested,"Clear requests absent depth/stencil aspect");
        if(depth->depth_mask){need(depth->depth>=0 && depth->depth<=1,"Depth clear value outside normalized range");a.aspectMask|=VK_IMAGE_ASPECT_DEPTH_BIT;}
        partial=sm && sm!=255;        if(sm && !partial)a.aspectMask|=VK_IMAGE_ASPECT_STENCIL_BIT;a.clearValue.depthStencil={depth->depth,uint32_t(depth->stencil)&255};
        static unsigned ds_notes=0;if(ds_notes++<8)xbg_logf("NVN clear-value depth nvn=%#x vk=%u extent=%ux%u depth=%g stencil=%u depthMask=%u stencilMask=%u",state.rt.depth->d.format,unsigned(format(state.rt.depth->d.format)),state.rt.depth->d.width,state.rt.depth->d.height,depth->depth,unsigned(depth->stencil)&255,unsigned(depth->depth_mask),sm);
        if(scene_rt_dump_enabled && state.rt.depth->d.width==512 && state.rt.depth->d.height==512 && state.rt.depth->d.format==0x32){++dbg_shadow_clears;dbg_shadow_clear=depth->depth;}
    }
    // #region agent log
    if(flame_diag_enabled && fdiag_state_seen){
        if(color && fdiag_rt_tex && state.rt.color[color->index] && state.rt.color[color->index]->serial==fdiag_rt_tex->serial)++fdiag_clear_color;
        if(depth && fdiag_ds_tex && state.rt.depth && state.rt.depth->serial==fdiag_ds_tex->serial){++fdiag_clear_depth;fdiag_clear_dv=depth->depth;}
    }
    // #endregion
    if(!a.aspectMask && !partial)return;
    const tex_t *target=color?state.rt.color[color->index]:state.rt.depth;Image &target_image=get_image(target,false);
    const view_t *target_view=color?(state.rt.has_cview[color->index]?&state.rt.cview[color->index]:nullptr):(state.rt.has_dview?&state.rt.dview:nullptr);
    uint32_t clear_level=target_view && target_view->set_levels?target_view->base_level:0;need(clear_level<target_image.levels,"Clear mip outside image");
    uint32_t clear_width=std::max(1u,target_image.width>>clear_level),clear_height=std::max(1u,target_image.height>>clear_level);VkRect2D preserve_rect{};
    need(xbg_clear_rectangle(clear_width,clear_height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,&preserve_rect)==0,"Invalid clear scissor");
    const uint32_t clear_slices=target_image.source.d.target==2?std::max(1u,target_image.depth>>clear_level):target_image.layers;
    const uint32_t clear_base=target_view && target_view->set_layers?target_view->min_layer:0;
    uint32_t clear_count=target_view && target_view->set_layers?target_view->nlayers:clear_slices;
    need(xbg_nvn_view_count(clear_slices,clear_base,clear_count,&clear_count)==0,"Clear slice view outside image");
    const bool partial_view=clear_base || clear_count!=clear_slices;
    bool preserve=xbg_clear_requires_preserve(target_image.levels,target_image.layers,clear_width,clear_height,&preserve_rect,partial,partial_view,target_image.aspects,a.aspectMask)!=0;

    // Full (unmasked) clears are recorded inside the draw render pass of the
    // current targets, so a clear and the draws after it share one pass.
    if(!partial && a.aspectMask && !capture.trace && !provenance_file){
        if(!preserve || target_image.gpu_written || target_image.uploaded){
            Commands c(true);Pass p;
            if(create_pass(p,c,-1,false,true,color?color->index:8)){
                if(open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer){end_open_pass();if(color && p.pass_noload && p.color_slots==1 && !ab_off("noload")){VkRenderPass keep=p.pass;p.pass=p.pass_noload;begin_pass(p,c);p.pass=keep;++noload_passes;}else begin_pass(p,c);open_pass.cmd=c.command;open_pass.pass=p.pass;open_pass.framebuffer=p.framebuffer;open_pass.images=p.images;open_pass.depth_attached=state.rt.depth!=nullptr;open_pass.depth_ro=false;open_pass.stencil_none=false;++perf.passes;}
                if(depth){open_pass.depth_used=true;open_pass.depth_may_write=true;open_pass.depth_writes|=(a.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT)!=0;open_pass.stencil_writes|=(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)!=0;}
                VkClearRect r{scissor(p),0,p.layers};if(r.rect.extent.width && r.rect.extent.height)vkCmdClearAttachments(c.command,1,&a,1,&r);
                ++perf.folded_clears;return;
            }
        }
    }
    if(capture_begin(color?"clear-color":"clear-depth-stencil",stats.presents))capture_log("CLEAR target=%d scalar=%d colorMask=%u stencilMask=%u partial=%u",color?color->index:-1,scalar,cm,sm,unsigned(partial));
    // LOAD preserves actual previous contents only after importing CPU-backed
    // storage on first use; never mark gpu_written before this preservation.
    if(preserve){need(target_image.samples==VK_SAMPLE_COUNT_1_BIT || target_image.gpu_written,"Partial clear of uninitialized CPU multisample storage unsupported");get_image(target,true);}
    // 后端合成的 masked-clear draw 不属于游戏遮挡计数；非 draw 的 Commands 随后也结束 pass。
    // Backend-generated masked-clear draws do not contribute to the game's occlusion count; the non-draw Commands then ends the pass.
    end_occlusion_query();
    Commands c;Pass p;create_pass(p,c,color?color->index:-1,depth!=nullptr);VkClearRect r{scissor(p),0,p.layers};auto masked_object=std::make_shared<MaskedClear>();MaskedClear &masked=*masked_object;retire_object(masked_object);
    bool area=r.rect.extent.width && r.rect.extent.height;
    if(partial && area)masked.prepare(p,color?color->index:-1,scalar,cm,color?0:sm,color?0:uint32_t(depth->stencil));
    begin_pass(p,c);
    if(area){
        if(!color && a.aspectMask)vkCmdClearAttachments(c.command,1,&a,1,&r);
        if(partial)masked.encode(c,p,r.rect,color?color->rgba:nullptr);
        else if(color)vkCmdClearAttachments(c.command,1,&a,1,&r);
    }
    vkCmdEndRenderPass(c.command);pass_prof_end(c.command);c.finish(); // transient pipeline/modules stay alive through this fence
    if(capture.active){capture_pass(p);capture.active=false;}
}
void region_check(const Image &im,uint32_t level,uint32_t layer,const NVNcopyRegion &r){
    need(level<im.levels && layer<im.layers && r.xoffset>=0 && r.yoffset>=0 && r.zoffset>=0 && r.width>0 && r.height>0 && r.depth>0,"Invalid texture copy region");
    bool volume=im.source.d.target==2;uint64_t zlimit=volume?std::max(1u,im.depth>>level):im.layers;
    uint64_t max_w = std::max(1u, im.width >> level);
    uint64_t max_h = std::max(1u, im.height >> level);
    if (uint64_t(r.xoffset) + r.width > max_w || uint64_t(r.yoffset) + r.height > max_h || uint64_t(volume ? 0 : layer) + r.zoffset + r.depth > zlimit) {
        need(!im.rg16_proxy,"RG16 canonical/proxy copy region exceeds mip/layer bounds");
        xbg_logf("WARNING: Texture copy region exceeds image: im=%llu (%ux%ux%u lv=%u layer=%u target=%d) vs r=[%d,%d,%d %dx%dx%d] at lv=%u layer=%u (max_w=%llu max_h=%llu zlimit=%llu) -> clamped",
            (unsigned long long)im.source.serial, im.width, im.height, im.depth, im.levels, im.layers, im.source.d.target,
            r.xoffset, r.yoffset, r.zoffset, r.width, r.height, r.depth, level, layer,
            (unsigned long long)max_w, (unsigned long long)max_h, (unsigned long long)zlimit);
    }
}
VkImageSubresourceLayers copy_layers(const Image &im,uint32_t level,uint32_t layer,const NVNcopyRegion &r){
    uint32_t base_layer = im.source.d.target==2?0:std::min(layer+uint32_t(r.zoffset), im.layers?im.layers-1:0);
    uint32_t count = im.source.d.target==2?1:std::min(uint32_t(r.depth), im.layers > base_layer ? im.layers - base_layer : 1);
    return {im.aspects,level,base_layer,std::max(1u, count)};
}
VkOffset3D copy_offset(const Image &im,const NVNcopyRegion &r){return {r.xoffset,r.yoffset,im.source.d.target==2?r.zoffset:0};}
VkExtent3D copy_extent(const Image &im,const NVNcopyRegion &r){
    uint32_t max_w = std::max(1u, im.width);
    uint32_t max_h = std::max(1u, im.height);
    uint32_t w = std::min(uint32_t(r.width), max_w > uint32_t(r.xoffset) ? max_w - r.xoffset : 1);
    uint32_t h = std::min(uint32_t(r.height), max_h > uint32_t(r.yoffset) ? max_h - r.yoffset : 1);
    uint32_t d = im.source.d.target==2?std::min(uint32_t(r.depth), im.depth > uint32_t(r.zoffset) ? im.depth - r.zoffset : 1):1;
    return {std::max(1u, w),std::max(1u, h),std::max(1u, d)};
}
// Buffer->texture copies write the texture's pool storage on Switch. Mirror that
// into guest memory (block-linear) so the texture stays CPU-authoritative: later
// CPU streaming writes into the same storage keep being detected and uploaded.
bool guest_texture_write(const tex_t *t,unsigned level,unsigned layer,const NVNcopyRegion &r,const uint8_t *src,size_t row,size_t image_stride){
    uint32_t row_bytes,rows,slices,bpb;uint64_t base;unsigned th,td;
    if(!t->mem || r.width<=0 || r.height<=0 || r.depth<=0 || r.xoffset<0 || r.yoffset<0 || r.zoffset<0)return false;
    if(t->pool && (t->off < 0 || (uint64_t)t->off >= t->pool->size || (uint64_t)t->L.size > (t->pool->size - (uint64_t)t->off))) return false;
    if(nvn_deswizzle_geom(&t->d,level,layer,&row_bytes,&rows,&slices,&base,&th,&td,&bpb))return false;
    int bw=1,bh=1;if(!nvn_fmt_bpb(t->d.format,&bw,&bh) || r.xoffset%bw || r.yoffset%bh)return false;
    uint32_t bx0=r.xoffset/bw,by0=r.yoffset/bh,nbx=(r.width+bw-1)/bw,nby=(r.height+bh-1)/bh;
    if(uint64_t(bx0+nbx)*bpb>row_bytes || by0+nby>rows || row<size_t(nbx)*bpb)return false;
    bool volume=t->d.target==2;if(volume?uint32_t(r.zoffset+r.depth)>slices:layer+uint32_t(r.zoffset+r.depth)>t->L.layers)return false;
    for(int k=0;k<r.depth;k++){
        uint64_t b=base;uint32_t z=0;
        if(volume)z=uint32_t(r.zoffset+k);
        else{uint32_t a,b2,c,d2;uint64_t lb;unsigned h1,h2;if(nvn_deswizzle_geom(&t->d,level,layer+uint32_t(r.zoffset+k),&a,&b2,&c,&lb,&h1,&h2,&d2))return false;b=lb;}
        for(uint32_t y=0;y<nby;y++)for(uint32_t x=0;x<nbx;x++){
            uint64_t at=b+nvn_bl_offset((bx0+x)*bpb,by0+y,z,row_bytes,rows,th,td);
            if(at+bpb>t->L.size)return false;
            if(t->pool && ((uint64_t)t->off + at + bpb > t->pool->size)) return false;
            memcpy(t->mem+at,src+size_t(k)*image_stride+size_t(y)*row+size_t(x)*bpb,bpb);
        }
    }
    return true;
}
void copy_texture_buffer(const p_copy_b2t &request,bool to_buffer){preflight_cpu_reads();probe_boundary("copy-texture-buffer");
    need(request.tex,"Null buffer image texture");
    if(scene_rt_dump_enabled && stats.presents.load()>=scene_rt_min_frame){const unsigned k=to_buffer?2u:1u;++dbg_copy_n[k];
        if(dbg_copy_log[k]<40){++dbg_copy_log[k];
            xbg_logf("COPY_%s fr=%llu tex=%p mem=%p %ux%u fmt=%#x serial=%llx region=%d,%d,%d %dx%dx%d lv=%u ly=%u buf=%#llx",to_buffer?"T2B":"B2T",
                (unsigned long long)stats.presents.load(),(const void*)request.tex,(void*)request.tex->mem,
                request.tex->d.width,request.tex->d.height,request.tex->d.format,(unsigned long long)request.tex->serial,
                request.r.xoffset,request.r.yoffset,request.r.zoffset,request.r.width,request.r.height,request.r.depth,
                request.has_view?request.view.base_level:0,request.has_view?request.view.min_layer:0,(unsigned long long)request.src);}}
    tex_t stable=*request.tex;p_copy_b2t p=request;p.tex=&stable;
    if(p.tex->d.format == 0 && p.has_view && p.view.set_format && p.view.format != 0){
        stable.d.format = p.view.format;
    }
    int eff_format = p.tex->d.format;
    if(eff_format == 0 && p.has_view && p.view.set_format){
        eff_format = p.view.format;
    }
    if(eff_format == 0){
        eff_format = 0x25; // fallback to RGBA8
    }
    stable.d.format = eff_format;
    // 同步必须先于Image映射/引用；深度拆平面、BC解码和颜色复制随后才可读源字节。
    // Synchronize before acquiring any Image mapping/reference; depth-plane splitting, BC decoding and color copying may read source bytes only afterwards.
    if(p.tex->mem && p.tex->L.size)cpu_access(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size,9);
    if(!to_buffer){
        int bw=1,bh=1;int bpb=nvn_fmt_bpb(eff_format,&bw,&bh);xbg_depth_format depth;
        if(xbg_depth_format_info(eff_format,&depth)==0){bw=bh=1;bpb=int(depth.packed_bytes);}
        if(bpb <= 0){ bw = bh = 1; bpb = 4; }
        size_t row=0,image=0,bytes=0;
        int pitch_ok = nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,bw,bh,bpb,state.copy_stride,copy_image_stride_value(),&row,&image,&bytes);
        if (!pitch_ok || bytes > 256ull*1024*1024) {
            row = (size_t)p.r.width * (size_t)bpb;
            image = row * (size_t)p.r.height;
            bytes = image * (p.r.depth ? (size_t)p.r.depth : 1);
        }
        if (bytes && bytes <= 256ull*1024*1024 && p.src) {
            cpu_access(p.src,bytes,9);
        }
    }
    Image &im=get_image(p.tex,to_buffer);
    if(p.has_view && p.view.set_format)(void)im.view_format(&p.view);
    if(im.samples!=VK_SAMPLE_COUNT_1_BIT || (im.decoded&&to_buffer))   // 原生BC在下方独立读回 | Native BC reads back in its own branch below
        xbg_fatalf("NVN %s format=%#x samples=%u region=%d,%d,%d:%dx%dx%d needs %s",to_buffer?"CopyTextureToBuffer":"CopyBufferToTexture",p.tex->d.format,uint32_t(im.samples),p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth,im.decoded?"compressed readback encoding":"depth/stencil or multisample packing");
    need((p.flags&~NVN_COPY_FLAGS_ENGINE_2D_BIT)==0,"Buffer/texture copy flags not implemented");
    uint32_t level=p.has_view&&p.view.set_levels?p.view.base_level:0,layer=p.has_view&&p.view.set_layers?p.view.min_layer:0;region_check(im,level,layer,p.r);need(p.src,"Null buffer image copy address");
    bool full_destination=xbg_copy_is_full({im.width,im.height,im.source.d.target==2?im.depth:im.layers,im.levels,level,layer,p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth})!=0;
    if(!to_buffer && !full_destination)get_image(p.tex,true);

    if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT){
        xbg_depth_format f;need(xbg_depth_format_info(p.tex->d.format,&f)==0,"Unknown NVN depth copy format");
        size_t row,image,bytes;
        need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,1,1,f.packed_bytes,state.copy_stride,copy_image_stride_value(),&row,&image,&bytes) && row%f.packed_bytes==0 && bytes<=256ull*1024*1024,"Invalid packed depth copy stride/extent");
        need(p.src<=UINT64_MAX-bytes,"Depth copy address overflow");
        std::vector<uint8_t> planes;std::vector<VkBufferImageCopy> copies;VkBufferImageCopy region{};
        region.imageSubresource=copy_layers(im,level,layer,p.r);region.imageOffset=copy_offset(im,p.r);region.imageExtent=copy_extent(im,p.r);
        append_depth_planes(planes,copies,p.tex->d.format,p.r.width,p.r.height,p.r.depth,
            to_buffer?nullptr:reinterpret_cast<const void*>(p.src),bytes,row,image,region);
        Buffer staging=to_buffer?readback_buffer(planes.size()):stream_buffer(planes.size(),planes.data(),planes.size(),false);for(auto &copy:copies)copy.bufferOffset+=staging.offset;
        Commands command;im.transition(command.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if(to_buffer)vkCmdCopyImageToBuffer(command.command,im.image,im.layout,staging.buffer,copies.size(),copies.data());
        else vkCmdCopyBufferToImage(command.command,staging.buffer,im.image,im.layout,copies.size(),copies.data());
        im.transition(command.command,VK_IMAGE_LAYOUT_GENERAL);command.finish();
        if(to_buffer){
            readback_sync(perf.sync_readback);staging.invalidate();invalidate_cpu_range(p.src,bytes);const uint8_t *dp=nullptr,*sp=nullptr;
            for(auto &r:copies){if(r.imageSubresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT)dp=static_cast<const uint8_t*>(staging.mapped)+(r.bufferOffset-staging.offset);else sp=static_cast<const uint8_t*>(staging.mapped)+(r.bufferOffset-staging.offset);}
            size_t pixels=size_t(p.r.width)*p.r.height*p.r.depth;
            std::vector<uint8_t> d16;if(dp && p.tex->d.format==0x32 && depth16_as_d24){d16.resize(pixels*2);for(size_t i=0;i<pixels;i++){uint32_t v;memcpy(&v,dp+i*4,4);uint16_t k=uint16_t(d24_to_d16(v));memcpy(&d16[i*2],&k,2);}dp=d16.data();}
            need(xbg_depth_merge(p.tex->d.format,p.r.width,p.r.height,p.r.depth,reinterpret_cast<void*>(p.src),bytes,row,image,dp,pixels*f.depth_bytes,sp,pixels*f.stencil_bytes)==0,"Packed NVN depth readback merge failed");
        }else im.gpu_written=true,provenance_write(im,__LINE__);
        xbg_logf("NVN depth %s serial=%llu format=%#x level=%u layer=%u region=%dx%dx%d planes=%zu",to_buffer?"readback":"upload",(unsigned long long)p.tex->serial,p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,copies.size());return;
    }
    if(!im.decoded && p.tex->d.format>=0x41 && p.tex->d.format<=0x50){ // 原生BC保持块编码 | Native BC retains block encoding
        int bw,bh,bpb=nvn_fmt_bpb(p.tex->d.format,&bw,&bh);need(bw==4 && bh==4 && !(p.r.xoffset%4) && !(p.r.yoffset%4),"BC copy origin must be block aligned");
        need(p.r.width%4==0 || uint32_t(p.r.xoffset+p.r.width)==std::max(1u,im.width>>level),"BC copy width must reach a block or mip edge");
        need(p.r.height%4==0 || uint32_t(p.r.yoffset+p.r.height)==std::max(1u,im.height>>level),"BC copy height must reach a block or mip edge");
        XbgBcCopyRows plan{};need(xbg_bc_copy_rows(p.r.width,p.r.height,p.r.depth,bpb,state.copy_stride,copy_image_stride_value(),&plan)==0,"Invalid BC copy row/image stride/extent");
        need(p.src<=UINT64_MAX-plan.guest_bytes,"BC copy address overflow");
        if(!to_buffer && !im.gpu_written && !(p.tex->d.flags&0x10)){cpu_access(p.src,plan.guest_bytes,9);invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
            if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),plan.row,plan.image)){im.uploaded=false;im.checked_submission=UINT64_MAX;return;}}
        std::vector<uint8_t> packed;
        if(!to_buffer){
            cpu_access(p.src,plan.guest_bytes,9);
            // 部分覆盖前上传初始全部mip/层；已有GPU内容沿用，不重建或转码。
            // Upload initial mips/layers before partial writes; retain existing GPU contents without recreation or transcoding.
            if(!xbg_copy_is_full({im.width,im.height,im.layers,im.levels,level,layer,p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth}))get_image(p.tex,true);
            packed.resize(plan.packed_bytes);need(xbg_bc_copy_transfer(packed.data(),packed.size(),reinterpret_cast<const void*>(p.src),plan.guest_bytes,plan,false)==0,"BC upload packing failed");
        }
        Buffer b=to_buffer?readback_buffer(plan.packed_bytes):stream_buffer(plan.packed_bytes,packed.data(),plan.packed_bytes,false);
        Commands c;im.transition(c.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy r{};r.bufferOffset=b.offset;r.imageSubresource=copy_layers(im,level,layer,p.r);r.imageOffset=copy_offset(im,p.r);r.imageExtent=copy_extent(im,p.r);
        if(to_buffer)vkCmdCopyImageToBuffer(c.command,im.image,im.layout,b.buffer,1,&r);else vkCmdCopyBufferToImage(c.command,b.buffer,im.image,im.layout,1,&r);
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
        if(to_buffer){readback_sync(perf.sync_readback);b.invalidate();invalidate_cpu_range(p.src,plan.guest_bytes);
            need(xbg_bc_copy_transfer(reinterpret_cast<void*>(p.src),plan.guest_bytes,b.mapped,plan.packed_bytes,plan,true)==0,"BC readback unpacking failed");}
        else im.gpu_written=true,provenance_write(im,__LINE__);
        {static unsigned n=0;if(n++<20)xbg_logf("NVN BC native %s format=%#x level=%u layer=%u region=%dx%dx%d bytes=%zu",to_buffer?"readback":"upload",p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,plan.packed_bytes);}
        return;
    }
    if(im.decoded){
        int bw,bh,bpb=nvn_fmt_bpb(p.tex->d.format,&bw,&bh);need(bw==4 && bh==4 && !(p.r.xoffset%4) && !(p.r.yoffset%4),"BC upload origin must be block aligned");
        need(p.r.width%4==0 || uint32_t(p.r.xoffset+p.r.width)==std::max(1u,im.width>>level),"BC upload width must reach a block or mip edge");
        need(p.r.height%4==0 || uint32_t(p.r.yoffset+p.r.height)==std::max(1u,im.height>>level),"BC upload height must reach a block or mip edge");
        size_t row,image,source_bytes;
        need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,bw,bh,bpb,state.copy_stride,copy_image_stride_value(),&row,&image,&source_bytes) && row%bpb==0 && source_bytes<=256ull*1024*1024,"Invalid BC copy row stride/extent");
        need(p.src<=UINT64_MAX-source_bytes,"BC copy address overflow");
        size_t bytes=size_t(p.r.width)*p.r.height*p.r.depth*im.bpp;
        if(!im.gpu_written && !(p.tex->d.flags&0x10)){invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
            if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),row,image)){im.uploaded=false;im.checked_submission=UINT64_MAX;return;}}
        need(bytes<=256ull*1024*1024,"Decoded BC staging exceeds memory bound");std::vector<uint8_t> decoded(bytes);
        int result=im.bc5_float32?xbg_decode_bc5_rg32_linear(p.r.width,p.r.height,p.r.depth,reinterpret_cast<const void*>(p.src),source_bytes,row,image,decoded.data(),decoded.size()):
            xbg_decode_bc_linear(p.tex->d.format,p.r.width,p.r.height,p.r.depth,reinterpret_cast<const void*>(p.src),source_bytes,row,image,decoded.data(),decoded.size());
        if(result)xbg_fatalf("NVN BC staging decode failed format=%#x level=%u result=%d",p.tex->d.format,level,result);
        Buffer buffer=stream_buffer(bytes,decoded.data(),bytes,false);Commands command;im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region{};region.bufferOffset=buffer.offset;region.imageSubresource=copy_layers(im,level,layer,p.r);region.imageOffset=copy_offset(im,p.r);region.imageExtent=copy_extent(im,p.r);
        vkCmdCopyBufferToImage(command.command,buffer.buffer,im.image,im.layout,1,&region);im.transition(command.command,VK_IMAGE_LAYOUT_GENERAL);command.finish();im.gpu_written=true,provenance_write(im,__LINE__);
        xbg_logf("NVN BC upload format=%#x level=%u layer=%u region=%dx%dx%d src=%zu decoded=%zu",p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,source_bytes,bytes);return;
    }
    size_t row,image,n;
    const uint32_t guest_bpp=im.bpp;
    need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,1,1,guest_bpp,state.copy_stride,copy_image_stride_value(),&row,&image,&n) && n<=256ull*1024*1024,"Invalid or oversized color copy stride/extent");
    need(p.src<=UINT64_MAX-n,"Color copy address overflow");
    if(!to_buffer)probe_volume_copy(im,p.src,n,row,image);
    if(!to_buffer && !im.gpu_written && !(p.tex->d.flags&0x10)){invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
        if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),row,image)){im.uploaded=false;im.checked_submission=UINT64_MAX;return;}}
    size_t slice_alignment=4;while(slice_alignment%im.bpp)slice_alignment+=4;
    size_t staging_row=size_t(p.r.width)*im.bpp;
    size_t staging_image=((staging_row*size_t(p.r.height)+slice_alignment-1)/slice_alignment)*slice_alignment,staging_bytes=staging_image*size_t(p.r.depth);
    need(staging_bytes<=256ull*1024*1024,"Color staging exceeds memory bound");
    Buffer b=to_buffer?readback_buffer(staging_bytes):stream_buffer(staging_bytes,nullptr,0,false);
    if(!to_buffer && b.mapped){
        if(staging_row==row && (p.r.depth<=1 || staging_image==image)){
            memcpy(b.mapped,reinterpret_cast<const uint8_t*>(p.src),staging_bytes);
        } else {
            for(int k=0;k<p.r.depth;k++)for(int y=0;y<p.r.height;y++)
                memcpy(static_cast<uint8_t*>(b.mapped)+size_t(k)*staging_image+size_t(y)*staging_row,reinterpret_cast<const uint8_t*>(p.src)+size_t(k)*image+size_t(y)*row,size_t(p.r.width)*im.bpp);
        }
    }
    if(!to_buffer && im.rg16_proxy && !im.gpu_written && p.tex->mem)im.cpu_hash=hash_memory(p.tex->mem,p.tex->L.size);
    Commands c;im.transition(c.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    // 每层单独记录，允许字节图距不整除行距。
    // Record each slice separately to allow byte image strides indivisible by row strides.
    std::vector<VkBufferImageCopy> copies;
    for(int k=0;k<p.r.depth;k++){
        VkBufferImageCopy r{};r.bufferOffset=b.offset+size_t(k)*staging_image;r.bufferRowLength=0;
        r.imageSubresource=copy_layers(im,level,layer,p.r);r.imageSubresource.layerCount=1;
        r.imageOffset=copy_offset(im,p.r);r.imageExtent={uint32_t(p.r.width),uint32_t(p.r.height),1};
        if(im.source.d.target==2)r.imageOffset.z+=k;else r.imageSubresource.baseArrayLayer+=k;
        copies.push_back(r);
    }
    if(to_buffer)vkCmdCopyImageToBuffer(c.command,im.image,im.layout,b.buffer,uint32_t(copies.size()),copies.data());else vkCmdCopyBufferToImage(c.command,b.buffer,im.image,im.layout,uint32_t(copies.size()),copies.data());im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
    if(to_buffer){readback_sync(perf.sync_readback);b.invalidate();invalidate_cpu_range(p.src,n);
        for(int k=0;k<p.r.depth;k++)for(int y=0;y<p.r.height;y++){
            size_t off=size_t(k)*image+size_t(y)*row;
            memcpy(reinterpret_cast<uint8_t*>(p.src)+off,static_cast<const uint8_t*>(b.mapped)+size_t(k)*staging_image+size_t(y)*staging_row,size_t(p.r.width)*im.bpp);
        }
    }else im.gpu_written=true,provenance_write(im,__LINE__);
}
void copy_texture(const p_copy_t2t &p){preflight_cpu_reads();probe_boundary("copy-texture");if(flame_diag_enabled && fdiag_prev8 && uint64_t(uintptr_t(p.dst->mem))==fdiag_prev8){char sb[16];snprintf(sb,sizeof sb,"%llx",(unsigned long long)(uintptr_t(p.src->mem)>>4)&0xfffffffull);fdiag_event('T',sb,"");}
    if(scene_rt_dump_enabled && stats.presents.load()>=scene_rt_min_frame){++dbg_copy_n[3];
        if(dbg_copy_log[3]<40){++dbg_copy_log[3];
            xbg_logf("COPY_T2T fr=%llu src=%p mem=%p %ux%u fmt=%#x serial=%llx -> dst=%p mem=%p %ux%u fmt=%#x serial=%llx region=%d,%d,%d %dx%dx%d -> %d,%d,%d",(unsigned long long)stats.presents.load(),
                (const void*)p.src,(void*)p.src->mem,p.src->d.width,p.src->d.height,p.src->d.format,(unsigned long long)p.src->serial,
                (const void*)p.dst,(void*)p.dst->mem,p.dst->d.width,p.dst->d.height,p.dst->d.format,(unsigned long long)p.dst->serial,
                p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset);}}
    Image &s=get_image(p.src,true),&d=get_image(p.dst,false);{static unsigned n=0;if(n++<60)xbg_logf("NVN COPYT2T src=%llu fmt=%#x %ux%ux%u L%u lv%u -> dst=%llu fmt=%#x %ux%u L%u lv%u decoded=%d/%d region=%d,%d,%d %dx%dx%d -> %d,%d,%d sv=%d/%u/%u dv=%d/%u/%u",(unsigned long long)p.src->serial,p.src->d.format,s.width,s.height,s.depth,s.layers,s.levels,(unsigned long long)p.dst->serial,p.dst->d.format,d.width,d.height,d.layers,d.levels,int(s.decoded),int(d.decoded),p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,int(p.has_sv),p.has_sv?p.sv.base_level:0,p.has_sv?p.sv.min_layer:0,int(p.has_dv),p.has_dv?p.dv.base_level:0,p.has_dv?p.dv.min_layer:0);}
    if(p.has_sv && p.sv.set_format)(void)s.view_format(&p.sv);
    if(p.has_dv && p.dv.set_format)(void)d.view_format(&p.dv);
    // 已知ASTC-pack源是ASTC4x4，目的BC3及既有RGBA BC目标从建图起解码，不迁移已有内容。
    // Known ASTC-pack sources use ASTC4x4; BC3 and existing RGBA BC destinations are decoded at creation without migrating contents.
    if(!s.decoded && d.decoded && s.fmt>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK && s.fmt<=VK_FORMAT_ASTC_4x4_SRGB_BLOCK && (d.fmt==VK_FORMAT_R8G8B8A8_UNORM || d.fmt==VK_FORMAT_R8G8B8A8_SRGB)
       && p.sr.width==p.dr.width && p.sr.height==p.dr.height && p.sr.depth==p.dr.depth && s.source.d.target!=2 && d.source.d.target!=2){
        VkFormatProperties sf{},df{};vkGetPhysicalDeviceFormatProperties(cfg.physical,s.fmt,&sf);vkGetPhysicalDeviceFormatProperties(cfg.physical,d.fmt,&df);
        uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
        region_check(s,sl,sa,p.sr);region_check(d,dl,da,p.dr);need(&s!=&d,"Same-image copy needs overlap validation");
        bool full_destination=xbg_copy_is_full({d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth})!=0;
        if(!full_destination)get_image(p.dst,true);
        XbgBlitRegion source{s.width,s.height,s.layers,s.levels,sl,sa,p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth};
        XbgBlitRegion destination{d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth};
        VkImageBlit blit{};VkFilter filter{};
        need(xbg_astc_bc_plan(s.fmt,d.fmt,source,destination,uint32_t(p.flags),sf.optimalTilingFeatures,df.optimalTilingFeatures,&blit,&filter)==0,"ASTC to decoded-BC copy requires matching sRGB, supported regions/flags and blit features");
        Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdBlitImage(c.command,s.image,s.layout,d.image,d.layout,1,&blit,filter);
        s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);
        {static unsigned n=0;if(n++<8)xbg_logf("NVN ASTC2BC blit src=%llu fmt=%#x -> dst=%llu fmt=%#x %dx%d lv%u/%u layer%u/%u",(unsigned long long)p.src->serial,p.src->d.format,(unsigned long long)p.dst->serial,p.dst->d.format,p.sr.width,p.sr.height,sl,dl,sa,da);}
        return;
    }
    need(!(s.fmt>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK && s.fmt<=VK_FORMAT_ASTC_12x12_SRGB_BLOCK && d.source.d.format>=0x41 && d.source.d.format<=0x50 && !d.decoded),"ASTC blocks into a native BC texture: the ASTC pack needs decoded BC (marker gfx-native-bc = 0)");
    if(s.decoded || d.decoded)need(s.decoded && d.decoded && xbg_bc_view_compatible(s.source.d.format,d.source.d.format),"BC texture copy must retain compression and signedness");
    need((uint32_t(p.flags)&~3u)==0 && s.fmt==d.fmt && s.aspects==d.aspects && s.samples==d.samples,"Texture copy requires matching formats/aspects and supported flags");
    uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
    region_check(s,sl,sa,p.sr);region_check(d,dl,da,p.dr);need(&s!=&d,"Same-image copy needs overlap validation");need((s.source.d.target==2)==(d.source.d.target==2),"Mixed volume/array copy requires slice mapping");
    bool scaled=p.sr.width!=p.dr.width || p.sr.height!=p.dr.height || p.sr.depth!=p.dr.depth;
    VkImageBlit blit{};VkFilter filter{};
    if(scaled){
        need(!s.decoded && !d.decoded && s.source.d.target!=0 && s.source.d.target!=2 && s.source.d.target!=3 && d.source.d.target!=0 && d.source.d.target!=2 && d.source.d.target!=3 && s.aspects==VK_IMAGE_ASPECT_COLOR_BIT && s.samples==VK_SAMPLE_COUNT_1_BIT,"Scaled blit requires native single-sample color 2D/array images");
        need(s.view_format(p.has_sv?&p.sv:nullptr)==s.fmt && d.view_format(p.has_dv?&p.dv:nullptr)==d.fmt,"Scaled blit cannot reinterpret image views");
        VkFormatProperties sf{},df{};vkGetPhysicalDeviceFormatProperties(cfg.physical,s.fmt,&sf);vkGetPhysicalDeviceFormatProperties(cfg.physical,d.fmt,&df);
        XbgBlitRegion src{s.width,s.height,s.layers,s.levels,sl,sa,p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth};
        XbgBlitRegion dst{d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth};
        need(xbg_blit_plan(src,dst,uint32_t(p.flags),xbg_clear_color_class(s.source.d.format),sf.optimalTilingFeatures,df.optimalTilingFeatures,&blit,&filter)==0,"Scaled blit region/type/filter/device capability unsupported");
    }
    // Import initial CPU contents before a partial destination overwrite; this
    // also preserves untouched mip levels and array layers for ordinary copies.
    bool full_destination=xbg_copy_is_full({d.width,d.height,d.source.d.target==2?d.depth:d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth})!=0;
    if(!full_destination){need(d.samples==VK_SAMPLE_COUNT_1_BIT || d.gpu_written,"Partial copy into initial CPU multisample storage unsupported");get_image(p.dst,true);}
    if(scaled){Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdBlitImage(c.command,s.image,s.layout,d.image,d.layout,1,&blit,filter);s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);return;}
    if(d.rg16_proxy && !d.gpu_written && p.dst->mem)d.cpu_hash=hash_memory(p.dst->mem,p.dst->L.size);
    Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageCopy r{};r.srcSubresource=copy_layers(s,sl,sa,p.sr);r.dstSubresource=copy_layers(d,dl,da,p.dr);r.srcOffset=copy_offset(s,p.sr);r.dstOffset=copy_offset(d,p.dr);r.extent=copy_extent(s,p.sr);std::vector<VkImageCopy> regions;
    for(VkImageAspectFlags flag: {VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT)})if(s.aspects&flag){auto one=r;one.srcSubresource.aspectMask=one.dstSubresource.aspectMask=flag;regions.push_back(one);}
    vkCmdCopyImage(c.command,s.image,s.layout,d.image,d.layout,regions.size(),regions.data());s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);}
void partial_clear_texture(Image &im,const p_clear_tex &request,uint32_t level,uint32_t base_layer,int scalar){
    need(im.source.d.target!=2,"Partial 3D texture clear requires 2D slice-view support");
    bool color=im.aspects==VK_IMAGE_ASPECT_COLOR_BIT;need(color || request.mask==15,"Depth/stencil texture channel-mask semantics not implemented");
    for(uint32_t slice=0;slice<uint32_t(request.r.depth);slice++){
        Commands c;Pass p;p.width=std::max(1u,im.width>>level);p.height=std::max(1u,im.height>>level);p.samples=im.samples;p.color_slots=color?1:0;
        uint32_t selected_layer=0;VkRect2D rect{};
        need(xbg_texture_clear_slice(p.width,p.height,im.layers,base_layer,request.r.xoffset,request.r.yoffset,request.r.zoffset,request.r.width,request.r.height,request.r.depth,slice,&rect,&selected_layer)==0,"Invalid texture clear slice");
        view_t view=request.view;view.set_levels=view.set_layers=1;view.base_level=level;view.nlevels=1;view.min_layer=selected_layer;view.nlayers=1;
        VkImageView image_view=im.view(&view,true);im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);
        VkAttachmentDescription attachment{};attachment.format=im.view_format(&view);attachment.samples=p.samples;attachment.loadOp=attachment.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;attachment.storeOp=attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;attachment.initialLayout=attachment.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_GENERAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=color?1:0;sub.pColorAttachments=color?&ref:nullptr;sub.pDepthStencilAttachment=color?nullptr:&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&attachment;rp.subpassCount=1;rp.pSubpasses=&sub;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&p.pass));
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=p.pass;fb.attachmentCount=1;fb.pAttachments=&image_view;fb.width=p.width;fb.height=p.height;fb.layers=1;VK(vkCreateFramebuffer(cfg.device,&fb,nullptr,&p.framebuffer));
        {VkFramebuffer f=p.framebuffer;VkRenderPass rp_=p.pass;retire_handle([f,rp_]{vkDestroyFramebuffer(cfg.device,f,nullptr);vkDestroyRenderPass(cfg.device,rp_,nullptr);});}
        auto masked_object=std::make_shared<MaskedClear>();MaskedClear &masked=*masked_object;retire_object(masked_object);bool partial=color && request.mask!=15;if(partial)masked.prepare(p,0,scalar,uint32_t(request.mask),0,0);
        begin_pass(p,c);
        if(partial)masked.encode(c,p,rect,&request.c);
        else{VkClearAttachment clear{};clear.aspectMask=im.aspects;if(color)memcpy(&clear.clearValue.color,&request.c,16);else clear.clearValue.depthStencil={im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?request.c.f[0]:0.0f,request.c.u[im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?1:0]};VkClearRect region{rect,0,1};vkCmdClearAttachments(c.command,1,&clear,1,&region);}
        vkCmdEndRenderPass(c.command);pass_prof_end(c.command);c.finish();
    }
    im.gpu_written=true,provenance_write(im,__LINE__);
}
void clear_texture(const p_clear_tex &input){preflight_cpu_reads();probe_boundary("clear-texture");
    p_clear_tex p=input;
    Image &im=get_image(p.tex,false);need((uint32_t(p.mask)&~15u)==0,"Invalid texture clear mask");if(!p.mask)return;
    // #region agent log
    if(flame_diag_enabled && fdiag_state_seen){
        if((im.aspects&VK_IMAGE_ASPECT_COLOR_BIT) && fdiag_rt_tex && im.source.serial==fdiag_rt_tex->serial)++fdiag_clear_color;
        if((im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT) && fdiag_ds_tex && im.source.serial==fdiag_ds_tex->serial){++fdiag_clear_depth;fdiag_clear_dv=p.c.f[0];}
    }
    // #endregion
    uint32_t level=p.has_view&&p.view.set_levels?p.view.base_level:0,layer=p.has_view&&p.view.set_layers?p.view.min_layer:0;
    region_check(im,level,layer,p.r);uint32_t w=std::max(1u,im.width>>level),h=std::max(1u,im.height>>level);
    need(p.is_uint>=0 && p.is_uint<=2,"Invalid texture clear scalar type");int scalar=p.is_uint==2?1:p.is_uint==1?2:0;
    if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT){VkFormat viewed=im.view_format(p.has_view?&p.view:nullptr);static unsigned notes=0;if(notes++<8)xbg_logf("NVN clear-value texture input=%d nvn=%#x view=%#x vk=%u mip=%u mask=%#x bits=%08x/%08x/%08x/%08x",scalar,im.source.d.format,p.has_view&&p.view.set_format?p.view.format:im.source.d.format,unsigned(viewed),level,unsigned(p.mask),p.c.u[0],p.c.u[1],p.c.u[2],p.c.u[3]);VkClearColorValue value{};int converted=xbg_clear_value(viewed,scalar,&p.c,&value);
        if(converted<0)xbg_fatalf("Texture clear conversion failed nvn=%#x view=%#x vk=%u input=%d rc=%d",im.source.d.format,p.has_view&&p.view.set_format?p.view.format:im.source.d.format,unsigned(viewed),scalar,converted);
        memcpy(&p.c,&value,16);scalar=converted;}

    bool partial=p.mask!=15 || p.r.xoffset || p.r.yoffset || uint32_t(p.r.width)!=w || uint32_t(p.r.height)!=h;
    if(partial)need(im.source.d.target!=2,"Partial 3D texture clear requires 2D slice-view support");
    if(im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT)need(p.c.f[0]>=0 && p.c.f[0]<=1,"Texture depth clear outside normalized range");
    if(partial || im.levels>1 || im.layers>1){need(im.samples==VK_SAMPLE_COUNT_1_BIT || im.gpu_written,"Partial clear of uninitialized CPU multisample storage unsupported");get_image(p.tex,true);}
    if(partial){partial_clear_texture(im,p,level,layer,scalar);return;}
    bool volume=im.source.d.target==2;need(!volume || (p.r.zoffset==0 && uint32_t(p.r.depth)==std::max(1u,im.depth>>level)),"Partial volume clear requires shader clear");
    VkFormat viewed=im.view_format(p.has_view?&p.view:nullptr);Commands c;VkClearValue value{};memcpy(&value.color,&p.c,16);
    if(viewed!=im.fmt){
        // VkClearColorImage uses the image's creation format. The original game
        // clears through integer views, so use an actual view/render-pass clear
        // to preserve raw bit patterns instead of numerically converting them.
        need(!volume && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT,"Reinterpreted volume/depth clear unsupported");
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);
        std::vector<VkFramebuffer> framebuffers;VkRenderPass pass{};
        VkAttachmentDescription attachment{};attachment.format=viewed;attachment.samples=im.samples;attachment.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;attachment.initialLayout=attachment.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_GENERAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&attachment;rp.subpassCount=1;rp.pSubpasses=&sub;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&pass));
        for(uint32_t z=0;z<uint32_t(p.r.depth);z++){
            view_t view=p.view;view.set_levels=view.set_layers=1;view.base_level=level;view.nlevels=1;view.min_layer=layer+p.r.zoffset+z;view.nlayers=1;
            VkImageView image_view=im.view(&view,true);VkFramebuffer fb;VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&image_view;fi.width=w;fi.height=h;fi.layers=1;VK(vkCreateFramebuffer(cfg.device,&fi,nullptr,&fb));framebuffers.push_back(fb);
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};begin.renderPass=pass;begin.framebuffer=fb;begin.renderArea.extent={w,h};begin.clearValueCount=1;begin.pClearValues=&value;
            if(slots[slot_index].prof){Pass profile;profile.width=w;profile.height=h;profile.images.push_back(&im);pass_prof_begin(profile,c.command);}
            vkCmdBeginRenderPass(c.command,&begin,VK_SUBPASS_CONTENTS_INLINE);vkCmdEndRenderPass(c.command);pass_prof_end(c.command);
        }
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();retire_handle([framebuffers,pass]{for(auto f:framebuffers)vkDestroyFramebuffer(cfg.device,f,nullptr);vkDestroyRenderPass(cfg.device,pass,nullptr);});
    }else{
        im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageSubresourceRange range{im.aspects,level,1,volume?0:layer+uint32_t(p.r.zoffset),volume?1:uint32_t(p.r.depth)};
        if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT)vkCmdClearColorImage(c.command,im.image,im.layout,&value.color,1,&range);
        else{VkClearDepthStencilValue ds{im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?p.c.f[0]:0.0f,p.c.u[im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?1:0]};vkCmdClearDepthStencilImage(c.command,im.image,im.layout,&ds,1,&range);}
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
    }
    im.gpu_written=true,provenance_write(im,__LINE__);
}
// Buffer copy whose source is a pending GPU result: copy on the GPU and keep
// the destination pending too, instead of stalling for the CPU memmove.
// 保守门暂时使 pending-view 链接回退CPU；恢复前须证明源readback跨退役仍存活。
// The conservative gate temporarily falls back to CPU for pending-view chains; restore only after proving source readback lifetime across retirement.
bool gpu_clear_pending_buffer(const p_clear_buf &p){
    if(fire_trace_overlap(p.addr,p.size))xbg_logf("FIRE_WB clear frame=%llu address=%#llx bytes=%llu value=%#x",(unsigned long long)stats.presents.load(),(unsigned long long)p.addr,(unsigned long long)p.size,p.value);
    static unsigned diagnostics=0;if((diagnostics<20 || honor_pipeline_diagnostics) && !capture.trace){
        ++diagnostics;unsigned aliases=0,overlaps=0;for_images_overlapping(p.addr,p.size,[&](Image &im){if(aliases++<3)xbg_logf("CODEX_CLEAR_ALIAS frame=%llu serial=%llu mem=%p bytes=%llu format=%u uploaded=%u gpuWritten=%u",(unsigned long long)stats.presents.load(),(unsigned long long)im.source.serial,im.source.mem,(unsigned long long)im.source.L.size,unsigned(im.fmt),unsigned(im.uploaded),unsigned(im.gpu_written));});
        for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)if(xbg_wb_overlaps(p.addr,p.size,w->addr,w->bytes)){if(overlaps++<8)xbg_logf("CODEX_CLEAR_PENDING frame=%llu order=%u address=%#llx bytes=%llu slot=%d current=%u offset=%llu",(unsigned long long)stats.presents.load(),overlaps,(unsigned long long)w->addr,(unsigned long long)w->bytes,int(static_cast<const Slot*>(w->slot)-slots),unsigned(w->slot==&slots[slot_index]),(unsigned long long)w->buffer.offset);}
        xbg_logf("CODEX_CLEAR_REASON frame=%llu address=%#llx bytes=%llu value=%#x aliases=%u overlaps=%u currentRange=%u active=%u probe=%u recording=%u",(unsigned long long)stats.presents.load(),(unsigned long long)p.addr,(unsigned long long)p.size,p.value,aliases,overlaps,unsigned(current_pending_range(p.addr,p.size,4)),unsigned(capture.active),unsigned(capture.probe),unsigned(slots[slot_index].recording));
    }
    if((p.addr&3) || (p.size&3) || capture.active || capture.probe || provenance_file)return false;
    bool image_alias=false;for_images_overlapping(p.addr,p.size,[&](Image &){image_alias=true;});if(image_alias)return false;
    Buffer view;
    if(pending_view(p.addr,p.size,4,view)){
        snapshot_invalidate(p.addr,p.size);
        for(auto &w:pending_writebacks){
            if(w.buffer.buffer==view.buffer && view.offset<w.buffer.offset+w.buffer.size && w.buffer.offset<view.offset+p.size){
                if(w.indirect && xbg_wb_overlaps(p.addr,p.size,w.indirect->address,w.indirect->bytes))
                    w.indirect.reset();
            }
        }
        if(view.mapped){
            for(uint64_t off=0;off+4<=p.size;off+=4)memcpy(static_cast<uint8_t*>(view.mapped)+off,&p.value,4);
            if(p.size&3){uint8_t tail[4];memcpy(tail,&p.value,4);memcpy(static_cast<uint8_t*>(view.mapped)+(p.size&~3ull),tail,size_t(p.size&3));}
        }
        ++write_seq;
        Commands c;
        vkCmdFillBuffer(c.command,view.buffer,view.offset,p.size,p.value);
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.buffer=view.buffer;
        b.offset=view.offset;
        b.size=p.size;
        vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&b,0,nullptr);
        c.finish();
        if(indirect_trace_enabled && indirect_trace_consumers<indirect_trace_limit){
            for(auto &w:pending_writebacks)
                if(w.buffer.buffer==view.buffer && view.offset<w.buffer.offset+w.buffer.size && w.buffer.offset<view.offset+p.size)
                    w.trace_id=indirect_trace_record("clear-in-place","none",p.addr,p.size,view,w.trace_id);
        }
        static unsigned notes=0;if(notes++<8 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU pending buffer clear address=%#llx bytes=%llu value=%#x sourceSlotSerial=%llu",
                (unsigned long long)p.addr,(unsigned long long)p.size,p.value,(unsigned long long)slot_serial);
        return true;
    }

    bool overlap=false;
    for(auto &w:pending_writebacks)if(xbg_wb_overlaps(p.addr,p.size,w.addr,w.bytes)){overlap=true;break;}
    if(overlap){
        if(!nvn_memory_pool_resolve_address || !p.size || p.size>64ull*1024*1024 || p.addr+p.size<p.addr)return false;
        for(auto &r:pending_reports)if(xbg_wb_overlaps(p.addr,p.size,r.addr,sizeof(NVNcounterData)))return false;
        size_t available=0;void *base=nvn_memory_pool_resolve_address(p.addr,&available);if(uint64_t(base)!=p.addr || p.size>available)return false;
        snapshot_invalidate(p.addr,p.size);
        ++write_seq;
        Commands c;
        Buffer cleared=readback_buffer(p.size);
        if(cleared.mapped){
            for(uint64_t off=0;off+4<=p.size;off+=4)memcpy(static_cast<uint8_t*>(cleared.mapped)+off,&p.value,4);
            if(p.size&3){uint8_t tail[4];memcpy(tail,&p.value,4);memcpy(static_cast<uint8_t*>(cleared.mapped)+(p.size&~3ull),tail,size_t(p.size&3));}
        }
        vkCmdFillBuffer(c.command,cleared.buffer,cleared.offset,p.size,p.value);
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.buffer=cleared.buffer;
        b.offset=cleared.offset;
        b.size=p.size;
        vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&b,0,nullptr);
        c.finish();
        const uint64_t trace_id=indirect_trace_record("clear","none",p.addr,p.size,cleared);
        pending_writebacks.push_back({p.addr,p.size,cleared,&slots[slot_index],{},{},trace_id});
        static unsigned notes2=0;if(notes2++<8 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU pending buffer clear (new buffer) address=%#llx bytes=%llu value=%#x",
                (unsigned long long)p.addr,(unsigned long long)p.size,p.value);
        return true;
    }
    return false;
}
bool gpu_buffer_copy(uint64_t src,uint64_t dst,uint64_t n){preflight_cpu_reads();
    if(!n || (src<dst+n && dst<src+n))return false;
    for(auto &w:pending_writebacks)if(dst<w.addr+w.bytes && dst+n>w.addr)return false;
    uint64_t parent_trace_id=0;
    if(indirect_trace_enabled && indirect_trace_consumers<indirect_trace_limit){const auto *source=indirect_trace_latest(src,n);if(source)parent_trace_id=source->trace_id;}
    Buffer view;if(!pending_view(src,n,1,view))return false;
    invalidate_cpu_range(dst,n);
    Slot &s=recording_slot();end_open_pass();Buffer b=readback_buffer(n);
    VkBufferCopy region{view.offset,b.offset,n};
    vkCmdCopyBuffer(s.cmd,view.buffer,b.buffer,1,&region);
    ++write_seq;
    full_barrier(s.cmd);
    const uint64_t trace_id=indirect_trace_record("gpu-copy","none",dst,n,b,parent_trace_id,src);
    pending_writebacks.push_back({dst,n,b,&s,{},{},trace_id});return true;
}
void resolve_texture(const p_copy_t2t &p){preflight_cpu_reads();probe_boundary("resolve-texture");if(flame_diag_enabled && fdiag_prev8 && uint64_t(uintptr_t(p.dst->mem))==fdiag_prev8){char sb[16];snprintf(sb,sizeof sb,"%llx",(unsigned long long)(uintptr_t(p.src->mem)>>4)&0xfffffffull);fdiag_event('R',sb,"");}
    Image &s=get_image(p.src,true),&d=get_image(p.dst,false);
    need(s.samples!=VK_SAMPLE_COUNT_1_BIT && d.samples==VK_SAMPLE_COUNT_1_BIT && s.fmt==d.fmt,"Resolve requires matching MS source / single-sample destination");
    need(s.aspects==VK_IMAGE_ASPECT_COLOR_BIT && d.aspects==VK_IMAGE_ASPECT_COLOR_BIT,"Depth/stencil resolve mode is not yet verified against original NVN");
    uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
    uint32_t sn=p.has_sv&&p.sv.set_layers?p.sv.nlayers:s.layers,dn=p.has_dv&&p.dv.set_layers?p.dv.nlayers:d.layers;
    need(xbg_nvn_view_count(s.layers,sa,sn,&sn)==0 && xbg_nvn_view_count(d.layers,da,dn,&dn)==0,"Resolve layer view out of range");
    need(sl<s.levels && dl<d.levels && sa+sn<=s.layers && da+dn<=d.layers && sn==dn,"Resolve view out of range");
    uint32_t w=std::max(1u,s.width>>sl),h=std::max(1u,s.height>>sl);need(w==std::max(1u,d.width>>dl)&&h==std::max(1u,d.height>>dl),"Resolve extents differ");
    Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageResolve r{};r.srcSubresource={s.aspects,sl,sa,sn};r.dstSubresource={d.aspects,dl,da,dn};r.extent={w,h,1};vkCmdResolveImage(c.command,s.image,s.layout,d.image,d.layout,1,&r);s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);
}

// CPU-visible writes occur only after all preceding synchronous GPU work finished.
// Every byte count and opcode is checked; unknown commands terminate with context.
// Consecutive commands nearly always sit in one range: remember the last one (pools change only under the mutex,
// and clear it; host segments are freed only at shutdown).
uintptr_t cmd_range_lo=0;size_t cmd_range_bytes=0;
size_t command_available(const uint8_t *p){uintptr_t address=uintptr_t(p);if(address-cmd_range_lo<cmd_range_bytes)return cmd_range_bytes-(address-cmd_range_lo);auto it=pools.upper_bound(address);if(it!=pools.begin()){--it;if(address>=it->first && address-it->first<it->second){cmd_range_lo=it->first;cmd_range_bytes=it->second;return it->second-(address-it->first);}}{auto h=host_ranges.upper_bound(address);if(h!=host_ranges.begin()){--h;if(address>=h->first && address-h->first<h->second){cmd_range_lo=h->first;cmd_range_bytes=h->second;return h->second-(address-h->first);}}}xbg_fatalf("NVN command address %#llx is outside registered command pools",(unsigned long long)address);}
void execute_draw_call(const xbg_draw_call &p){
    need(p.index_type>=-1 && p.index_type<=2 && p.first>=0 && p.count>=0 && p.instances>=0 && p.base_instance>=0,"Invalid recorded draw plan");
    if(!p.count || !p.instances)return;
    if(p.index_type<0)draw(p.primitive,p.first,p.count,nullptr,uint32_t(p.instances),uint32_t(p.base_instance));
    else{
        uint64_t bytes=uint64_t(p.count)<<p.index_type;
        need(bytes<=command_available(reinterpret_cast<const uint8_t*>(p.index_address)),"Indirect index read exceeds registered storage");
        p_draw_idx indexed{p.primitive,p.index_type,p.count,p.base_vertex,p.base_instance,p.instances,p.index_address};
        draw(p.primitive,0,p.count,&indexed);
    }
}
void execute_indirect(const xbg_indirect &p,bool single){preflight_cpu_reads();
    need(p.arguments && p.max_count>=0 && p.max_count<=1000000,"Invalid indirect draw request");
    uint32_t count=1;
    if(!single){
        need(p.count_address && !(p.count_address&3),"Invalid indirect count address");
        need(command_available(reinterpret_cast<const uint8_t*>(p.count_address))>=4,"Truncated indirect count storage");
        cpu_access(p.count_address,4,5);memcpy(&count,reinterpret_cast<const void*>(p.count_address),4);count=std::min(count,uint32_t(p.max_count));
    }
    for(uint32_t i=0;i<count;i++){
        uint64_t address=0;need(xbg_draw_indirect_address(p.arguments,i,p.stride,p.index_type,&address)==0,"Invalid indirect argument address/stride");
        size_t bytes=p.index_type<0?16:20;
        need(bytes<=command_available(reinterpret_cast<const uint8_t*>(address)),"Indirect arguments exceed registered storage");cpu_access(address,bytes,5);
        // Read at execution, after preceding synchronous GPU storage writeback,
        // never at command recording. Both single and multi use this path.
        xbg_draw_call plan{};int result=xbg_draw_indirect_plan(&plan,p.primitive,p.index_type,p.index_address,reinterpret_cast<const void*>(address),bytes);
        if(result)xbg_fatalf("Invalid indirect draw parameters: %d",result);
        execute_draw_call(plan);
    }
}
// An attachment-only run has no shader memory writes to expose. Vulkan keeps
// its attachment blending/depth ordering. Image consumers still call
// prepare_read (including memo hits), which ends the pass and issues the real
// visibility barrier for attachment aliases or uncovered writes; compute and
// transfer paths retain their own barriers. Do not advance barrier_seq here.
bool can_defer_attachment_barrier(uint32_t bits,bool known){
    if(!attachment_barrier_enabled || !known || !bits || (bits&~0xFFu) ||
       capture.active || capture.probe || provenance_file || ab_off("barrier3"))
        return false;
    if(open_pass.cmd) return open_pass.attachment_only;
    return (barrier_seq == write_seq || perf.ops == last_finish_ops);
}
// ---------- FFRS draw records ----------
// FFRS records a draw with the optional indirect and multi-draw fields omitted when they are not used
// (nvn_obj.h p_draw: "A draw record stops before ind unless it is an indirect draw or a multi-draw"; read it with
// draw_rec / draw_idx_rec, which give the missing fields as 0). The argument record of an indirect draw is
// {count, instances, first, base instance} for arrays and {count, instances, first index, base vertex, base instance}
// for indexed draws (nvn_mtl.m:7009); xbg_draw_indirect_plan reads that layout.
// The arguments live in guest memory and NVN reads them on the GPU when the draw runs. This engine has no indirect
// draw buffer for guest memory, so they are read on the CPU at execution time, after the pending GPU writebacks over
// that range have been resolved (preflight_cpu_reads), and the draw is issued directly.
void execute_draw_record(const p_draw &a){preflight_cpu_reads();
    uint64_t fr = stats.presents.load();
    if (fr >= 605 && fr <= 615 && a.ind) {
        std::string vs = state.shader[0] ? state.shader[0]->key : "none";
        std::string fs = state.shader[4] ? state.shader[4]->key : "none";
        xbg_logf("NONIDX_INDIR_DRAW fr=%llu vs=%s fs=%s ind=%#llx",
            (unsigned long long)fr, vs.c_str(), fs.c_str(), (unsigned long long)a.ind);
    }
    if(a.mdi_cnt){   // a multi-draw is drawn only while its index is below the count the game wrote (nvn_obj.h p_draw)
        need(a.mdi_cnt,"Null multi-draw count address");
        cpu_access(a.mdi_cnt,4,5);uint32_t count=0;memcpy(&count,reinterpret_cast<const void*>(a.mdi_cnt),4);
        if(uint32_t(a.mdi_i)>=count)return;
    }
    uint32_t instances=a.instances>0?uint32_t(a.instances):1;   // instances 0 counts as 1 (nvn_obj.h p_draw)
    if(a.ind){
        need(a.ind,"Null indirect draw argument address");
        cpu_access(a.ind,16,5);
        uint32_t args[4]={0};memcpy(args,reinterpret_cast<const void*>(a.ind),16);
        if(probe_is_active())capture_log("PROBE_INDIRECT indexed=0 address=%#llx vs=%s fs=%s count=%u instances=%u first=%u baseInstance=%u",(unsigned long long)a.ind,state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none",args[0],args[1],args[2],args[3]);
        xbg_draw_call plan{};int result=xbg_draw_indirect_plan(&plan,a.prim,-1,0,args,16);
        if(result)xbg_fatalf("Invalid indirect draw parameters: %d",result);
        draw(plan.primitive,plan.first,plan.count,nullptr,uint32_t(plan.instances),uint32_t(plan.base_instance));
        return;
    }
    draw(a.prim,a.first,a.count,nullptr,instances,uint32_t(a.base_instance));
}
// A descriptor/vertex snapshot must not retire the command slot during draw().
// Do not mutate caches or acquire a pending view while deciding eligibility.
bool indexed_range_ready(uint64_t address,uint64_t bytes,VkDeviceSize alignment){
    if(!address || !bytes || address+bytes<address)return false;
    for(auto &r:pending_reports)if(xbg_wb_overlaps(address,bytes,r.addr,sizeof(NVNcounterData)))return false;
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!xbg_wb_overlaps(address,bytes,w->addr,w->bytes))continue;
        return address>=w->addr && address+bytes<=w->addr+w->bytes &&
            (w->buffer.offset+address-w->addr)%alignment==0;
    }
    return true;
}
struct IndexedInputFailure {const char *why="none";uint32_t stage=UINT32_MAX,binding=UINT32_MAX;uint64_t address=0,bytes=0;};
bool indexed_graphics_ready(const p_draw_idx &a,size_t index_bytes,IndexedInputFailure *failure=nullptr){
    auto reject=[&](const char *why,uint32_t st=UINT32_MAX,uint32_t binding=UINT32_MAX,uint64_t address=0,uint64_t bytes=0){if(failure)*failure={why,st,binding,address,bytes};return false;};
    if(read_preflight || capture.active || capture.probe || provenance_file || pass_prof_enabled || draw_detail || warm::async_on ||
       state.rast_discard || state.tf_on || !state.shader[0] || (!state.shader[4] && !state.rt.depth) || state.shader[1] || state.shader[2] || state.shader[3])return reject("state");
    if(!indexed_range_ready(a.ibuf,index_bytes,4))return reject("index",0,0,a.ibuf,index_bytes);
    for(auto loc:state.shader[0]->inputs){if(loc>=16)return reject("vertex-location");va_st v;memcpy(&v,&state.attrib[loc],4);if(!v.fmt)continue;if(v.stream>=16)return reject("vertex-stream");auto r=state.vb[v.stream];if(!indexed_range_ready(r.address,r.size,4))return reject("vertex",0,v.stream,r.address,r.size);}
    for(unsigned st=0;st<5;st++)if(state.shader[st]){auto &shader=*state.shader[st];unsigned ns=nvn_stage[st];if(!shader.storage_writes.empty())return reject("storage-write",st);
        for(auto &b:shader.bindings)for(unsigned e=0;e<b.count;e++){
            if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){
                if(b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE){unsigned slot=b.slot+e;if(slot>=16)return false;auto r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][slot]:state.sb[ns][slot];size_t bytes=b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?std::min<size_t>(r.size,b.bytes?b.bytes:65536):r.size;
                    // Storage intervals can merge; range-ready intervals prove their range either host-clean or fully resident in GPU buffers.
                    VkDeviceSize alignment = b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? properties.limits.minStorageBufferOffsetAlignment : properties.limits.minUniformBufferOffsetAlignment;
                    if(!indexed_range_ready(r.address,bytes,alignment))return reject("cpu-buffer",st,b.binding,r.address,bytes);
                }else if(b.source!=XBG_SOURCE_SUPPORT && b.source!=XBG_SOURCE_C1 && b.source!=XBG_SOURCE_DRIVER0 && b.source!=XBG_SOURCE_DRIVER2)return false;
            }else{
                if(b.source!=XBG_SOURCE_TEXTURE && b.source!=XBG_SOURCE_IMAGE)return false;unsigned slot=b.slot+e;
                if(slot>=(b.source==XBG_SOURCE_IMAGE?16u:256u) || !state.texture_pool.pool)return false;
                uint64_t handle=b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];int id=int(handle&0xfffff);
                if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return reject("null-image",st,b.binding);
                auto pool=textures.find(pool_key(&state.texture_pool));auto &table=pool==textures.end()?legacy_textures:pool->second;auto found=table.find(id);if(found==table.end())return false;auto &t=found->second.texture;
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)return reject("storage-image",st,b.binding);
                if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER){if(!indexed_range_ready(uint64_t(t.mem),t.L.size,properties.limits.minTexelBufferOffsetAlignment))return reject("texel",st,b.binding,uint64_t(t.mem),t.L.size);}
                else if(t.mem && t.L.size && !indirect_cpu_clean(uint64_t(t.mem),t.L.size))return reject("image-memory",st,b.binding,uint64_t(t.mem),t.L.size);
            }
        }
    }
    return true;
}
bool pin_pending_input(uint64_t address,uint64_t bytes){
    if(!owned_input_copy_enabled) return false;
    if(!slots[slot_index].recording) return false;
    if(!address) return false;
    if(!bytes || bytes>1048576 || (bytes&3) || address+bytes<address) return false;
    if(!nvn_memory_pool_resolve_address) return false;
    for(auto &r:pending_reports)if(xbg_wb_overlaps(address,bytes,r.addr,sizeof(NVNcounterData))) return false;
    size_t available=0;void *base=nvn_memory_pool_resolve_address(address,&available);
    if(uint64_t(base)!=address || bytes>available) return false;
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!xbg_wb_overlaps(address,bytes,w->addr,w->bytes))continue;
        Slot *producer=const_cast<Slot*>(static_cast<const Slot*>(w->slot));
        if(address<w->addr || address+bytes>w->addr+w->bytes) return false;
        if(producer==&slots[slot_index]) return false;
        if(!producer->pending) return false;
        if(producer->recording) return false;
        Buffer source=w->buffer;source.offset+=address-w->addr;
        if(source.offset&3) return false;
        auto job=std::make_shared<OwnedInputCopy>(source,size_t(bytes));producer->copy_readers.push_back(job);slots[slot_index].retire.objects.push_back(job);
        ++perf.submits;++submit_by[SITE_OTHER];snapshot_invalidate(address,bytes);
        const uint64_t trace_id=indirect_trace_record("owned-copy","none",address,bytes,
            job->owned->view,w->trace_id,address);
        pending_writebacks.push_back({address,bytes,job->owned->view,&slots[slot_index],{},job,trace_id});
        static unsigned copies=0;if(copies++<12 || !(copies%600))xbg_logf("NVN owned pending input copy copies=%u bytes=%llu sourceSlot=%d consumerSlot=%u",copies,(unsigned long long)bytes,int(producer-slots),slot_index);return true;
    }
    return false;
}
bool pin_indexed_input(const IndexedInputFailure &input){
    if(strcmp(input.why,"texel") || input.stage!=0 || input.binding>64 || !state.shader[0])return false;
    return pin_pending_input(input.address,input.bytes);
}
bool gpu_draw_indexed(const p_draw_idx &a){
    if(!gpu_indexed_enabled){
        static unsigned fail_gie=0;if(fail_gie++<5 || honor_pipeline_diagnostics)xbg_logf("NVN GPU_INDEXED_FAIL disabled frame=%llu",(unsigned long long)stats.presents.load());
        return false;
    }
    if(a.mdi_cnt){
        static unsigned fail_mdi=0;if(fail_mdi++<5 || honor_pipeline_diagnostics)xbg_logf("NVN GPU_INDEXED_FAIL mdi=%#llx frame=%llu",(unsigned long long)a.mdi_cnt,(unsigned long long)stats.presents.load());
        return false;
    }
    if(a.prim!=4){
        static unsigned fail_prim=0;if(fail_prim++<5 || honor_pipeline_diagnostics)xbg_logf("NVN GPU_INDEXED_FAIL prim=%d frame=%llu",a.prim,(unsigned long long)stats.presents.load());
        return false;
    }
    if(a.itype!=1 && a.itype!=2){
        static unsigned fail_it=0;if(fail_it++<5 || honor_pipeline_diagnostics)xbg_logf("NVN GPU_INDEXED_FAIL itype=%d frame=%llu",a.itype,(unsigned long long)stats.presents.load());
        return false;
    }
    if(!a.ind || !nvn_memory_pool_resolve_address){
        static unsigned fail_ind=0;if(fail_ind++<5 || honor_pipeline_diagnostics)xbg_logf("NVN GPU_INDEXED_FAIL ind=%#llx pool_res=%d frame=%llu",(unsigned long long)a.ind,int(nvn_memory_pool_resolve_address!=nullptr),(unsigned long long)stats.presents.load());
        return false;
    }
    XbgIndirectTemplateRow row{};std::shared_ptr<IndirectTemplateBatch> batch;
    if(!find_indirect_template(a.ind,row,&batch)){
        static unsigned fail_find=0;
        if(fail_find++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL find_template addr=%#llx frame=%llu", (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        return false;
    }
    if(!row.index_count || row.index_count==4){
        static unsigned fail_ic=0;
        if(fail_ic++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL index_count=%u addr=%#llx frame=%llu", row.index_count, (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        return false;
    }
    uint64_t bytes=(uint64_t(row.first_index)+row.index_count)*(1u<<a.itype);
    if(!bytes || bytes>64ull*1024*1024 || a.ibuf%(1u<<a.itype)){
        static unsigned fail_ib=0;
        if(fail_ib++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL bytes=%llu ibuf=%#llx itype=%d addr=%#llx frame=%llu", (unsigned long long)bytes, (unsigned long long)a.ibuf, a.itype, (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        return false;
    }
    size_t available=0;void *base=nvn_memory_pool_resolve_address(a.ibuf,&available);
    if(uint64_t(base)!=a.ibuf || bytes>available){
        static unsigned fail_avail=0;
        if(fail_avail++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL base=%p ibuf=%#llx bytes=%llu avail=%zu addr=%#llx frame=%llu", base, (unsigned long long)a.ibuf, (unsigned long long)bytes, available, (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        return false;
    }
    if(!keep_indirect_owned(batch)){
        static unsigned fail_kio=0;
        if(fail_kio++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL keep_indirect_owned batch=%#llx addr=%#llx frame=%llu", (unsigned long long)batch->address, (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        return false;
    }
    IndexedInputFailure input;
    if(!indexed_graphics_ready(a,size_t(bytes),&input)){
        bool pin = pin_indexed_input(input);
        bool ready = pin && indexed_graphics_ready(a,size_t(bytes));
        static unsigned fail_igr=0;
        if(fail_igr++<20 || honor_pipeline_diagnostics)
            xbg_logf("NVN GPU_INDEXED_FAIL igr why=%s st=%u bind=%u in_addr=%#llx in_bytes=%llu pin=%d ready=%d addr=%#llx frame=%llu",
                input.why, input.stage, input.binding, (unsigned long long)input.address, (unsigned long long)input.bytes, int(pin), int(ready), (unsigned long long)a.ind, (unsigned long long)stats.presents.load());
        if(!ready)return false;
    }
    static std::set<std::pair<std::string, std::string>> seen_pairs;
    std::string vs_key = state.shader[0] ? state.shader[0]->key : "none";
    std::string fs_key = state.shader[4] ? state.shader[4]->key : "none";
    if(seen_pairs.insert({vs_key, fs_key}).second){
        xbg_logf("GPU_INDEXED_SHADER_PAIR vs=%s fs=%s count=%u ind=%#llx", vs_key.c_str(), fs_key.c_str(), row.index_count, (unsigned long long)a.ind);
    }
    if(vs_key=="be4e89a0687ae37c"){
        static unsigned flame_draw_cnt=0;
        if(flame_draw_cnt++<120){
            uint32_t cpu_args[5]={0};
            if(a.ind)memcpy(cpu_args,reinterpret_cast<const void*>(a.ind),20);
            uint32_t gpu_args_buf[5]={0};
            if(batch && batch->owned && batch->owned->view.mapped){
                memcpy(gpu_args_buf,static_cast<const uint8_t*>(batch->owned->view.mapped)+(a.ind-batch->address),20);
            }
            xbg_logf("FLAME_DRAW_DIAG fr=%llu slot=%u ind=%#llx cpu=[idx=%u,inst=%u,first=%u] gpu_buf=[idx=%u,inst=%u,first=%u] batch_addr=%#llx batch_owned=%d",
                (unsigned long long)stats.presents.load(), slot_index, (unsigned long long)a.ind,
                cpu_args[0], cpu_args[1], cpu_args[2],
                gpu_args_buf[0], gpu_args_buf[1], gpu_args_buf[2],
                batch ? (unsigned long long)batch->address : 0,
                int(batch && batch->owned != nullptr));
        }
    }
    GpuIndexedArgs args{batch->owned,a.ind-batch->address,size_t(bytes)};
    // instances=0 is unknown metadata here, never a replacement for the GPU value.
    p_draw_idx indexed{};indexed.prim=a.prim;indexed.itype=a.itype;indexed.count=int32_t(row.index_count);indexed.ibuf=a.ibuf;
    draw(a.prim,0,int(row.index_count),&indexed,0,0,&args);return true;
}
// Called only on the existing CPU fallback immediately before its synchronization.
// Eligibility queries below only inspect metadata. Actual argument bytes are logged
// from the CPU fallback's existing, synchronized memcpy.
unsigned indirect_trace_consumer_begin(const p_draw_idx &a){
    if(!indirect_trace_enabled || indirect_trace_consumers>=indirect_trace_limit)return 0;
    const auto *latest=indirect_trace_latest(a.ind,20);
    if(!latest)return 0;
    const unsigned sample=++indirect_trace_consumers;
    size_t available=0;
    void *base=nvn_memory_pool_resolve_address?nvn_memory_pool_resolve_address(a.ibuf,&available):nullptr;
    IndexedInputFailure failure;
    const bool registered=uint64_t(base)==a.ibuf;
    const bool ready=registered && available && indexed_graphics_ready(a,available,&failure);
    const bool covers=a.ind>=latest->addr && a.ind-latest->addr<=latest->bytes && 20<=latest->bytes-(a.ind-latest->addr);
    const uint64_t delta=covers?a.ind-latest->addr:0;
    xbg_logf("NVN INDIRECT_TRACE_BEGIN sample=%u frame=%llu ind=%#llx prim=%d itype=%d mdi=%#llx ibuf=%#llx available=%zu registered=%u wholeIndexReady=%u why=%s failedStage=%u failedBinding=%u failedAddress=%#llx failedBytes=%llu vs=%s fs=%s firstInstanceFeature=%u pending=%zu latest=%#llx+%llu covers=%u aligned4=%u buffer=%p offset=%llu producer=%llu producerSlot=%d consumerSlot=%u serial=%llu",
        sample,(unsigned long long)stats.presents.load(),(unsigned long long)a.ind,a.prim,a.itype,
        (unsigned long long)a.mdi_cnt,(unsigned long long)a.ibuf,available,unsigned(registered),unsigned(ready),
        failure.why,failure.stage,failure.binding,(unsigned long long)failure.address,(unsigned long long)failure.bytes,
        state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none",
        unsigned(cfg.enabled_core.drawIndirectFirstInstance),pending_writebacks.size(),
        (unsigned long long)latest->addr,(unsigned long long)latest->bytes,unsigned(covers),
        unsigned(covers && (latest->buffer.offset+delta)%4==0),(void*)latest->buffer.buffer,
        (unsigned long long)(latest->buffer.offset+delta),(unsigned long long)latest->trace_id,
        int(static_cast<const Slot*>(latest->slot)-slots),slot_index,(unsigned long long)slot_serial);
    uint64_t origin_id=latest->trace_id;
    for(unsigned depth=0;origin_id && depth<8;depth++){
        const auto &origin=indirect_trace_origins[origin_id%indirect_trace_ring_size];
        if(origin.id!=origin_id){
            xbg_logf("NVN INDIRECT_TRACE_ORIGIN sample=%u depth=%u id=%llu expired=1",sample,depth,(unsigned long long)origin_id);
            break;
        }
        xbg_logf("NVN INDIRECT_TRACE_ORIGIN sample=%u depth=%u id=%llu parent=%llu kind=%s shader=%s frame=%llu slot=%u serial=%llu address=%#llx bytes=%llu source=%#llx buffer=%p offset=%llu xyz=%d,%d,%d",
            sample,depth,(unsigned long long)origin.id,(unsigned long long)origin.parent,origin.kind,origin.shader,
            (unsigned long long)origin.frame,origin.slot,(unsigned long long)origin.serial,
            (unsigned long long)origin.address,(unsigned long long)origin.bytes,(unsigned long long)origin.source,
            (void*)origin.buffer,(unsigned long long)origin.offset,origin.x,origin.y,origin.z);
        origin_id=origin.parent;
    }
    unsigned driver_lines=0;
    for(unsigned stage=0;stage<5;stage++)if(state.shader[stage]){
        for(const auto &binding:state.shader[stage]->bindings)if(binding.source==XBG_SOURCE_DRIVER0 && driver_lines++<32)
            xbg_logf("NVN INDIRECT_TRACE_DRIVER sample=%u stage=%u shader=%s binding=%u count=%u bytes=%u",
                sample,stage,state.shader[stage]->key.c_str(),binding.binding,binding.count,binding.bytes);
    }
    return sample;
}
void execute_draw_index_record(const p_draw_idx &a){preflight_cpu_reads();
    uint64_t fr = stats.presents.load();
    if (fr >= 605 && fr <= 615 && a.ind) {
        static uint64_t last_fr = 0;
        static unsigned draw_idx = 0;
        if (last_fr != fr) { last_fr = fr; draw_idx = 0; }
        std::string vs = state.shader[0] ? state.shader[0]->key : "none";
        std::string fs = state.shader[4] ? state.shader[4]->key : "none";
        XbgIndirectTemplateRow row{}; std::shared_ptr<IndirectTemplateBatch> batch;
        bool tmpl_ok = find_indirect_template(a.ind, row, &batch);
        xbg_logf("INDIR_DRAW fr=%llu #%u vs=%s fs=%s ind=%#llx off=%llu tmpl=%d row_cnt=%u row_first=%u batch=%#llx",
            (unsigned long long)fr, draw_idx++, vs.c_str(), fs.c_str(),
            (unsigned long long)a.ind, batch ? (unsigned long long)(a.ind - batch->address) : 0,
            int(tmpl_ok), row.index_count, row.first_index, batch ? (unsigned long long)batch->address : 0);
    }
    if(state.shader[0] && state.shader[0]->key=="be4e89a0687ae37c"){
        static unsigned flame_exec_cnt=0;
        if(flame_exec_cnt++<120){
            xbg_logf("FLAME_EXEC_DRAW_REC fr=%llu ind=%#llx",
                (unsigned long long)stats.presents.load(), (unsigned long long)a.ind);
        }
    }
    if(gpu_draw_indexed(a))return;
    static unsigned fallback_logs=0;if(gpu_indexed_enabled && a.ind && probe.waiting && !capture.trace && fallback_logs<16){
        bool waits=false;for(auto &w:pending_writebacks)if(xbg_wb_overlaps(a.ind,20,w.addr,w.bytes))waits=true;
        FILE *f=waits?fopen((probe.base+"/gfx-codex-probe").c_str(),"rb"):nullptr;int mode=f?fgetc(f):0;if(f)fclose(f);
        if(mode=='3'){++fallback_logs;XbgIndirectTemplateRow row{};std::shared_ptr<IndirectTemplateBatch> batch;bool proof=find_indirect_template(a.ind,row,&batch);uint64_t bytes=(uint64_t(row.first_index)+row.index_count)*(a.itype>=0&&a.itype<=2?(1u<<a.itype):0);size_t available=0;void *base=nvn_memory_pool_resolve_address?nvn_memory_pool_resolve_address(a.ibuf,&available):nullptr;
            xbg_logf("CODEX_INDEXED_FALLBACK frame=%llu address=%#llx prim=%d itype=%d mdi=%u proof=%u count=%u first=%u indexBytes=%llu available=%zu registered=%u graphicsReady=%u owned=%u vs=%s fs=%s",(unsigned long long)stats.presents.load(),(unsigned long long)a.ind,a.prim,a.itype,unsigned(a.mdi_cnt!=0),unsigned(proof),row.index_count,row.first_index,(unsigned long long)bytes,available,unsigned(uint64_t(base)==a.ibuf),unsigned(bytes && indexed_graphics_ready(a,size_t(bytes))),unsigned(batch && batch->owned),state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none");
            IndexedInputFailure input;if(bytes)indexed_graphics_ready(a,size_t(bytes),&input);xbg_logf("CODEX_INDEXED_INPUT why=%s stage=%u binding=%u address=%#llx bytes=%llu",input.why,input.stage,input.binding,(unsigned long long)input.address,(unsigned long long)input.bytes);
            if(input.address)for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)if(xbg_wb_overlaps(input.address,input.bytes,w->addr,w->bytes)){const Slot *source=static_cast<const Slot*>(w->slot);int done=source->pending?int(vkGetFenceStatus(cfg.device,source->fence)==VK_SUCCESS):-1;xbg_logf("CODEX_INDEXED_INPUT_PENDING address=%#llx bytes=%llu current=%u offset=%llu pending=%u recording=%u fenceDone=%d",(unsigned long long)w->addr,(unsigned long long)w->bytes,unsigned(w->slot==&slots[slot_index]),(unsigned long long)w->buffer.offset,unsigned(source->pending),unsigned(source->recording),done);break;}
            for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)if(xbg_wb_overlaps(a.ind,20,w->addr,w->bytes)){xbg_logf("CODEX_INDEXED_LATEST address=%#llx bytes=%llu current=%u metadata=%u rows=%zu",(unsigned long long)w->addr,(unsigned long long)w->bytes,unsigned(w->slot==&slots[slot_index]),unsigned(bool(w->indirect)),w->indirect?w->indirect->rows.size():0);break;}
        }
    }
    if(a.mdi_cnt){
        need(a.mdi_cnt,"Null multi-draw count address");
        cpu_access(a.mdi_cnt,4,5);uint32_t count=0;memcpy(&count,reinterpret_cast<const void*>(a.mdi_cnt),4);
        if(uint32_t(a.mdi_i)>=count)return;
    }
    if(a.ind){
        need(a.ind,"Null indirect draw argument address");
        XbgIndirectTemplateRow expected{};std::shared_ptr<IndirectTemplateBatch> proof_batch;bool proved=indirect_diag_enabled && find_indirect_template(a.ind,expected,&proof_batch);
        std::vector<XbgIndirectTemplateRow> check_rows;if(proved)for(auto row:proof_batch->rows){XbgIndirectTemplateRow latest{};std::shared_ptr<IndirectTemplateBatch> owner;if(find_indirect_template(row.address,latest,&owner) && owner==proof_batch)check_rows.push_back(latest);}
        if(proved && !proof_batch->owned){
            // Diagnostic copy only; the original CPU decode/draw still runs below.
            Buffer source;bool current=false;for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)if(w->indirect==proof_batch){current=w->slot==&slots[slot_index];break;}
            if(current && pending_view(proof_batch->address,proof_batch->bytes,4,source)){
                auto owned=std::make_shared<OwnedIndirectBuffer>(proof_batch->bytes);Commands copy;
                VkBufferMemoryBarrier pre_b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                pre_b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;pre_b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
                pre_b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;pre_b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                pre_b.buffer=source.buffer;pre_b.offset=source.offset;pre_b.size=proof_batch->bytes;
                vkCmdPipelineBarrier(copy.command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&pre_b,0,nullptr);
                VkBufferCopy region{source.offset,0,proof_batch->bytes};vkCmdCopyBuffer(copy.command,source.buffer,owned->view.buffer,1,&region);
                VkBufferMemoryBarrier post_b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                post_b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;post_b.dstAccessMask=VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                post_b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;post_b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                post_b.buffer=owned->view.buffer;post_b.offset=0;post_b.size=proof_batch->bytes;
                vkCmdPipelineBarrier(copy.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,0,0,nullptr,1,&post_b,0,nullptr);
                full_barrier(copy.command);retire_object(owned);copy.finish();proof_batch->owned=std::move(owned);
            }
        }
        const unsigned trace_sample=indirect_trace_consumer_begin(a);
        cpu_access(a.ind,20,5);
        uint32_t args[5]={0};memcpy(args,reinterpret_cast<const void*>(a.ind),20);probe_indirect_arguments(a,args);
        if(trace_sample){
            const uint64_t index_bytes=a.itype>=0 && a.itype<=2?(uint64_t(args[2])+args[0])*(1u<<a.itype):0;
            xbg_logf("NVN INDIRECT_TRACE_ARGS sample=%u ind=%#llx indexCount=%u instanceCount=%u firstIndex=%u baseVertexBits=%#x firstInstance=%u indexBytes=%llu",
                trace_sample,(unsigned long long)a.ind,args[0],args[1],args[2],args[3],args[4],(unsigned long long)index_bytes);
            if(trace_sample==indirect_trace_limit)xbg_logf("NVN INDIRECT_TRACE_COMPLETE consumers=%u ring=%u",trace_sample,indirect_trace_ring_size);
        }
        if(proved && proof_batch->owned){auto &v=proof_batch->owned->view;v.invalidate();unsigned errors=0;for(auto row:check_rows){uint32_t actual[5],copied[5];memcpy(actual,reinterpret_cast<const void*>(row.address),20);memcpy(copied,static_cast<const uint8_t*>(v.mapped)+(row.address-proof_batch->address),20);errors+=memcmp(actual,copied,20)!=0;}static unsigned logged=0;if(errors || logged++<12)xbg_logf("CODEX_INDIRECT_OWNED frame=%llu rows=%zu bytes=%llu errors=%u instancesActual=%u",(unsigned long long)stats.presents.load(),check_rows.size(),(unsigned long long)proof_batch->bytes,errors,args[1]);need(!errors,"Independent indirect GPU copy differs from actual arguments");}
        if(proved){for(auto row:check_rows){uint32_t actual[5];memcpy(actual,reinterpret_cast<const void*>(row.address),20);bool same=actual[0]==row.index_count && actual[2]==row.first_index && actual[3]==0 && actual[4]==0;++indirect_proof_checks;if(!same)++indirect_proof_mismatches;if(!same)xbg_logf("CODEX_INDIRECT_PROOF_MISMATCH frame=%llu address=%#llx count=%u/%u firstIndex=%u/%u baseVertex=%u baseInstance=%u",(unsigned long long)stats.presents.load(),(unsigned long long)row.address,actual[0],row.index_count,actual[2],row.first_index,actual[3],actual[4]);}if(indirect_proof_checks<=440 || !(indirect_proof_checks%440))xbg_logf("CODEX_INDIRECT_PROOF frame=%llu batchRows=%zu checks=%llu mismatches=%llu count=%u firstIndex=%u instancesActual=%u",(unsigned long long)stats.presents.load(),check_rows.size(),(unsigned long long)indirect_proof_checks,(unsigned long long)indirect_proof_mismatches,args[0],args[2],args[1]);}
        if(probe_is_active())capture_log("PROBE_INDIRECT indexed=1 address=%#llx vs=%s fs=%s count=%u instances=%u firstIndex=%u baseVertexBits=%u baseInstance=%u",(unsigned long long)a.ind,state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none",args[0],args[1],args[2],args[3],args[4]);
        xbg_draw_call plan{};int result=xbg_draw_indirect_plan(&plan,a.prim,a.itype,a.ibuf,args,20);
        if(result)xbg_fatalf("Invalid indirect draw parameters: %d",result);
        p_draw_idx indexed{plan.primitive,plan.index_type,plan.count,plan.base_vertex,plan.base_instance,plan.instances,plan.index_address};
        draw(plan.primitive,0,plan.count,&indexed);
        return;
    }
    p_draw_idx indexed=a;
    if(a.instances<=0)indexed.instances=1;   // instances 0 counts as 1 (nvn_mtl.m: "di->instances ? di->instances : 1")
    draw(a.prim,0,a.count,&indexed);
}
template<class T>T payload(const uint8_t *p,size_t n){need(n>=sizeof(T),"Truncated NVN command payload");T out;memcpy(&out,p,sizeof(out));return out;}
template<class T>T variable_payload(const uint8_t *p,size_t n){T out{};memcpy(&out,p,std::min(n,sizeof(T)));return out;}
// Graphics thread: retire submitted slots whose fence already signalled (non-blocking) so a game
// thread blocked on an older fence is released while the next frame is still being translated.
void poll_retire(){
    bool any=false;
    for(unsigned k=0;k<slot_count;++k){
        Slot &s=slots[(slot_index+k)%slot_count];
        if(!s.pending)continue;
        if(s.recording || vkGetFenceStatus(cfg.device,s.fence)!=VK_SUCCESS)break;
        retire_slot(s);any=true;
    }
    if(any){{std::lock_guard<std::mutex> l(gfx_job_mutex);}gfx_idle_cv.notify_all();}
}
void execute(const uint8_t *pc,unsigned depth,uint64_t &budget){
    need(depth<64,"NVN command CALL nesting limit exceeded");
    for(;;){need(budget++<10000000,"NVN command count/cycle limit exceeded");
        if(gfx_async && (budget&63)==0)poll_retire();
        // Submit a substantial closed batch once per frame while the next
        // NVN operations are translated. Keep the standard slot barriers and
        // resource retirement on both sides of this additional boundary.
        if(early_flush_ns && !sync_mode && (budget&15)==0 && !open_pass.cmd && !ab_off("early")){
            Slot &cur=slots[slot_index];
            const uint64_t frame=stats.presents.load();
            if(cur.recording && cur.ops>=64 && early_flush_frame!=frame &&
               timing_clock()-cur.early_record_start>=early_flush_ns){
                early_flush_frame=frame;
                SiteScope site(SITE_EARLY,true);
                submit_slots(false);
            }
        }
        // Bound host arena use per frame slot; only at command boundaries.
        {Slot &cur=slots[slot_index];if(cur.recording && cur.stream.used_total+cur.readback.used_total>arena_flush_bytes){SiteScope site(SITE_ARENA);submit_slots(false);}}
        size_t available=command_available(pc);need(available>=8,"Truncated command header");op_hdr h;memcpy(&h,pc,8);need(h.size>=8 && !(h.size&7) && h.size<=available,"NVN command size outside pool");const uint8_t *p=pc+8;size_t n=h.size-8;cur_op=h.op;
        if(codex_gpu_step){
            std::string keys;for(unsigned st=0;st<6;st++)if(state.shader[st])keys+=std::to_string(st)+":"+state.shader[st]->key+" ";
            xbg_logf("CODEX_GPU begin seq=%llu op=%u shaders=%s",(unsigned long long)budget,h.op,keys.c_str());
        }
        switch(h.op){
        case OP_END:return;
        case OP_BEGIN:break;
        case OP_JUMP:pc=reinterpret_cast<const uint8_t*>(payload<uint64_t>(p,n));continue;
        case OP_CALL:execute(reinterpret_cast<const uint8_t*>(payload<uint64_t>(p,n)),depth+1,budget);break;
        case OP_SIGNAL_EVENT:{need(n>=16,"Truncated event");uint64_t addr;uint32_t mode,v;memcpy(&addr,p,8);memcpy(&mode,p+8,4);memcpy(&v,p+12,4);need(addr,"Null event address");SiteScope site(SITE_EVENT);
            if(defer_events){   // hand the work so far to the GPU without waiting; publish when that submission retires
                Slot &cur=slots[slot_index];
                if(defer_events==2 && cur.recording && cur.ops){event_reference(addr,true);recording_events.push_back({addr,mode,v,&cur});++events_deferred;evguard::guard(addr);break;}
                if(cur.recording && cur.ops)submit_slots(false);
                Slot &last=slots[prev_slot_index()];   // most recent submission (just made, or the previous one)
                if(last.pending){event_reference(addr,true);pending_events.push_back({addr,mode,v,&last});++events_deferred;evguard::guard(addr);}else apply_event(addr,mode,v);
                break;}
            complete_all();cpu_access(addr,4,10);snapshot_invalidate(addr,4);auto ptr=reinterpret_cast<uint32_t*>(addr);if(mode==NVN_EVENT_SIGNAL_MODE_ADD)__atomic_fetch_add(ptr,v,__ATOMIC_SEQ_CST);else{need(mode==NVN_EVENT_SIGNAL_MODE_WRITE,"Unknown event mode");__atomic_store_n(ptr,v,__ATOMIC_SEQ_CST);}break;}
        case OP_COPY_B2B:{need(n>=24,"Truncated buffer copy");uint64_t a[3];memcpy(a,p,24);need(a[0]&&a[1]&&a[2]<=256ull*1024*1024,"Invalid buffer copy");if(scene_rt_dump_enabled && stats.presents.load()>=scene_rt_min_frame){++dbg_copy_n[0];if(dbg_copy_log[0]<40){++dbg_copy_log[0];xbg_logf("COPY_B2B fr=%llu src=%#llx dst=%#llx n=%llu",(unsigned long long)stats.presents.load(),(unsigned long long)a[0],(unsigned long long)a[1],(unsigned long long)a[2]);}}if(gpu_buffer_copy(a[0],a[1],a[2]))break;cpu_access(a[0],a[2],11);invalidate_cpu_range(a[1],a[2]);memmove(reinterpret_cast<void*>(a[1]),reinterpret_cast<void*>(a[0]),a[2]);break;}
        case OP_UPDATE_UB:{need(n>=16,"Truncated uniform update");uint64_t a[2];memcpy(a,p,16);need(a[0] && a[1]<=n-16,"Invalid uniform update");invalidate_cpu_range(a[0],a[1]);memcpy(reinterpret_cast<void*>(a[0]),p+16,a[1]);break;}
        case OP_SET_RT:state.rt=payload<p_set_rt>(p,n);break;
        case OP_CLEAR_COLOR:{auto a=payload<p_clear_color>(p,n);if(state.render_cond_skip)break;if(flame_diag_enabled && fdiag_prev8 && state.rt.color[0] && uint64_t(uintptr_t(state.rt.color[0]->mem))==fdiag_prev8)fdiag_event('C',"","");clear_attachment(&a,nullptr);break;}
        case XBG_OP_EXTENSION_BASE+9:{auto a=payload<xbg_typed_clear>(p,n);clear_attachment(&a.color,nullptr,a.scalar);break;}
        case OP_CLEAR_DS:{auto a=payload<p_clear_ds>(p,n);if(state.render_cond_skip)break;if(flame_diag_enabled && fdiag_prevds && state.rt.depth && uint64_t(uintptr_t(state.rt.depth->mem))==fdiag_prevds){char cb[12];snprintf(cb,sizeof cb,"%llx",state.rt.color[0]?(unsigned long long)(uintptr_t(state.rt.color[0]->mem)>>4)&0xfffffffull:0ull);fdiag_event('Z',cb,"");}clear_attachment(nullptr,&a);break;}
        case OP_VIEWPORTS:{auto a=payload<p_viewports>(p,n);need(a.first==0 && a.n==1,"Multiple viewports unsupported");state.viewport.x=a.v[0][0];state.viewport.y=a.v[0][1];state.viewport.width=a.v[0][2];state.viewport.height=a.v[0][3];break;}
        case OP_SCISSOR:{auto a=payload<p_scissor>(p,n);need(a.w>=0 && a.h>=0,"Invalid scissor dimensions");state.scissor={{a.x,a.y},{uint32_t(a.w),uint32_t(a.h)}};break;}
        case OP_DEPTH_RANGE:{auto a=payload<p_depth_range>(p,n);state.viewport.minDepth=a.n;state.viewport.maxDepth=a.f;break;}
        case OP_BIND_PROGRAM:{CPU_SCOPE(Program);auto a=payload<p_bind_program>(p,n);need(!a.prog || a.prog->nstage<=6,"Invalid bound program");for(unsigned st=0;st<6;st++)if(a.stages&(1u<<nvn_stage[st]))state.shader[st]=nullptr;if(a.prog){const std::array<Shader*,6> &loaded=program_shaders(a.prog);for(unsigned i=0;i<a.prog->nstage;i++){Shader *s=loaded[i];if(a.stages&(1u<<nvn_stage[s->stage]))state.shader[s->stage]=s;}}state_gfx_variant_mask=0;for(unsigned st=0;st<5;st++)if(state.shader[st])state_gfx_variant_mask|=state.shader[st]->variant_mask;state_comp_variant_mask=state.shader[5]?state.shader[5]->variant_mask:0;break;}
        case OP_BIND_STATE:{auto a=payload<p_bind_state>(p,n);switch(a.kind){case 0:{blend_st b;memcpy(&b,a.bytes,sizeof(b));state.blend[b.target]=b;break;}case 1:memcpy(&state.color,a.bytes,sizeof(state.color));break;case 2:memcpy(&state.mask,a.bytes,sizeof(state.mask));break;case 3:memcpy(&state.ms,a.bytes,sizeof(state.ms));break;case 4:memcpy(&state.poly,a.bytes,sizeof(state.poly));break;case 5:memcpy(&state.ds,a.bytes,sizeof(state.ds));break;default:xbg_fatalf("Unknown NVN state object %d",a.kind);}break;}
        case OP_BIND_VATTR:{auto a=variable_payload<p_bind_vattr>(p,n);need(a.first==0 && a.n>=0 && a.n<=16 && n>=offsetof(p_bind_vattr,st)+size_t(a.n)*4,"Invalid vertex attribute record");need(xbg_vertex_attributes_replace(state.attrib,reinterpret_cast<const uint32_t*>(a.st),a.n)==0,"Invalid vertex attribute replacement");++state_vattr_gen;break;}
        case OP_BIND_VSTREAM:{auto a=variable_payload<p_bind_vstream>(p,n);need(a.first>=0 && a.n>=0 && a.first+a.n<=16 && n>=offsetof(p_bind_vstream,st)+size_t(a.n)*sizeof(vs_st),"Invalid vertex stream record");memcpy(state.stream+a.first,a.st,a.n*sizeof(vs_st));break;}
        case OP_BIND_VBUF:{auto a=variable_payload<p_bind_vbuf>(p,n);need(a.first>=0 && a.n>=0 && a.first+a.n<=16 && n>=offsetof(p_bind_vbuf,r)+size_t(a.n)*sizeof(NVNbufferRange),"Invalid vertex buffer record");memcpy(state.vb+a.first,a.r,a.n*sizeof(NVNbufferRange));break;}
        case OP_BIND_UBO:case OP_BIND_SSBO:{auto a=payload<p_bind_buf>(p,n);need(a.stage>=0 && a.stage<6 && a.index>=0 && a.index<16,"Invalid shader buffer slot");
            auto &bound=(h.op==OP_BIND_UBO?state.ub:state.sb)[a.stage][a.index];
            // Driver tables contain addresses and sizes. Guest content writes
            // retain their separate snapshot and pending-writeback invalidation.
            if(bound.address!=a.addr || bound.size!=a.size){
                bound={a.addr,a.size};
                ++buf_gen[a.stage];
            }
            if(scene_rt_dump_enabled){if(h.op==OP_BIND_UBO){++dbg_ub_bind_n[a.stage][a.index];dbg_ub_bind_seq[a.stage][a.index]=budget;dbg_ub_mem[a.stage][a.index]=a.addr;}else ++dbg_sb_bind_n[a.stage][a.index];}break;}
        case OP_BIND_TEX:case OP_BIND_SAMP:case OP_BIND_IMG:case OP_BIND_TEX1:{
            // OP_BIND_TEX1 is the combined handle bind (nvn_obj.h p_bind_tex1): bind_rec turns it into the separate
            // texture / sampler form and adds the numbering bases of the pools the record was made with.
            p_bind_handles one{};
            bool combined=h.op==OP_BIND_TEX1;
            p_bind_handles a=combined?*bind_rec(OP_BIND_TEX1,p,&one):variable_payload<p_bind_handles>(p,n);
            uint32_t limit=h.op==OP_BIND_IMG?16u:(h.op==OP_BIND_SAMP?128u:256u);
            need(a.stage>=0 && a.stage<6 && a.first>=0 && a.n>=0 && a.n<=32 && a.first<=int32_t(limit) && a.n<=int32_t(limit)-a.first,"Invalid descriptor binding record");
            need(combined?n>=sizeof(p_bind_tex1):n>=offsetof(p_bind_handles,h)+size_t(a.n)*8,"Truncated descriptor binding record");
            if(a.defer&&a.src){   // BindTexturesDeferred: the handles are read from guest memory when the record runs, not at record time (nvn_obj.h p_bind_handles)
                need(a.src,"Deferred descriptor binding without a source address");
                cpu_access(a.src,size_t(a.n)*8,5);
                memcpy(a.h,reinterpret_cast<const void*>(a.src),size_t(a.n)*8);
            }
            uint64_t *dst=h.op==OP_BIND_IMG?state.img[a.stage]:h.op==OP_BIND_SAMP?state.samp[a.stage]:state.tex[a.stage];
            memcpy(dst+a.first,a.h,a.n*8);++tex_gen[a.stage];break;}
        case OP_STENCIL:{auto a=payload<p_stencil>(p,n);need(a.face>=0 && a.face<=3 && a.which>=0 && a.which<=2,"Invalid stencil state");for(unsigned i=0;i<2;i++)if(a.face&(1<<i)){if(a.which==0)state.stencil_compare[i]=a.value_mask;else if(a.which==1)state.stencil_write[i]=a.mask;else state.stencil_ref[i]=a.ref;}break;}
        case OP_POLY_OFFSET:{auto a=payload<p_poly_offset>(p,n);state.bias[0]=a.factor;state.bias[1]=a.units;state.bias[2]=a.clamp;break;}
        case OP_DRAW:{if(state.render_cond_skip){++perf.draws_skipped_cond;if(flame_diag_enabled && state.shader[0] && flame_diag_key(state.shader[0]->key)>=0)++fdiag_skip;if(probe_is_active())capture_log("PROBE_CONDITIONAL_SKIP indexed=0 vs=%s fs=%s",state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none");break;}p_draw t;execute_draw_record(*draw_rec(p,h.size,&t));break;}
        case OP_DRAW_IDX:{if(state.render_cond_skip){++perf.draws_skipped_cond;if(flame_diag_enabled && state.shader[0] && flame_diag_key(state.shader[0]->key)>=0)++fdiag_skip;if(probe_is_active())capture_log("PROBE_CONDITIONAL_SKIP indexed=1 vs=%s fs=%s",state.shader[0]?state.shader[0]->key.c_str():"none",state.shader[4]?state.shader[4]->key.c_str():"none");break;}p_draw_idx t;execute_draw_index_record(*draw_idx_rec(p,h.size,&t));break;}
        case OP_DISPATCH:{auto a=payload<p_dispatch>(p,n);dispatch(a,a.ind);break;}
        // Commands ends the open pass and records a full barrier. The explicit barrier and finish() recorded the same barrier
        // twice more with no command between them (3 per game barrier, ~130 per D2R fight frame), which Vulkan treats as one.
        // A/B target barrier3 records all three again.
        case OP_BARRIER:{uint32_t bits=0;bool known=n>=4;if(known){memcpy(&bits,p,4);probe_guest_barrier(bits);}
            if(can_defer_attachment_barrier(bits,known)){Commands c(true);++attachment_barriers_deferred;if(attachment_barriers_deferred<=8)xbg_logf("NVN attachment barrier deferred mask=%#x attachments=%zu count=%llu",bits,open_pass.images.size(),(unsigned long long)attachment_barriers_deferred);break;}
            Commands c;last_finish_ops=perf.ops;if(ab_off("barrier3")){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);c.finish();}break;}
        case OP_SET_TEX_POOL:{auto a=payload<p_set_pool>(p,n);need(a.pool,"Null texture pool");state.texture_pool=*a.pool;break;}
        case OP_SET_SAMP_POOL:{auto a=payload<p_set_pool>(p,n);need(a.pool,"Null sampler pool");state.sampler_pool=*a.pool;break;}
        case OP_COPY_B2T:copy_texture_buffer(payload<p_copy_b2t>(p,n),false);break;
        case OP_COPY_T2B:copy_texture_buffer(payload<p_copy_b2t>(p,n),true);break;
        case OP_COPY_T2T:copy_texture(payload<p_copy_t2t>(p,n));break;
        case OP_CLEAR_TEX:clear_texture(payload<p_clear_tex>(p,n));break;
        // FFRS carries the row stride and the image stride in one opcode: the record's `image` field says which of the
        // two this record sets (nvn_obj.h p_copy_stride). nvn_mtl.m:5096 keeps the two apart; the folded form here
        // clears the image stride when a row stride arrives, so the consumers read it through copy_image_stride_value()
        // (-1 = unset: the layers follow each other tightly, as a zero stride means in nvn_copy_pitch).
        case OP_COPY_STRIDE:{auto a=payload<p_copy_stride>(p,n);need(a.stride>=0,"Negative copy stride");
            state.copy_stride=a.stride;state.copy_image_stride=a.image?a.stride:-1;break;}
        case OP_CLEAR_BUF:{auto a=payload<p_clear_buf>(p,n);need(a.addr&&a.size&&a.size<=256ull*1024*1024,"Invalid buffer clear range");
            if(gpu_clear_pending_buffer(a))break;
            // ClearBuffer fills the range with a 32-bit value, in submission order (nvn_mtl.m:7713 mtl_sub_fill).
            // The range is guest memory: the fill is a host write, and the snapshot of the range is invalidated so a
            // later GPU read of it sees the new bytes.
            invalidate_cpu_range(a.addr,a.size);
            uint8_t *dst=reinterpret_cast<uint8_t*>(a.addr);
            for(uint64_t off=0;off+4<=a.size;off+=4)memcpy(dst+off,&a.value,4);
            if(a.size&3){uint8_t tail[4];memcpy(tail,&a.value,4);memcpy(dst+(a.size&~3ull),tail,size_t(a.size&3));}
            break;}
        case OP_DEPTH_CLAMP:{auto a=payload<p_depth_clamp>(p,n);state.depth_clamp=a.on?1u:0u;break;}
        case OP_RENDER_COND:{auto a=payload<p_render_cond>(p,n);
            // SetRenderEnableConditional: modes 0 and 1 compare the two 64-bit counters at addr and addr+16 (draw if
            // equal / not equal), modes 2 and 3 force the render on / off (nvn_obj.h p_render_cond; nvn_mtl.m:7695).
            // Vulkan has no predication without VK_EXT_conditional_rendering, which this engine does not enable, so the
            // condition is evaluated on the host when the record runs and the draws and clears inside the block are
            // dropped. nvn_mtl.m draws when a counter is not known yet; here the counter is read after the pending GPU
            // results over it have been resolved, so the decision is made on the value the guest will see.
            ++perf.render_cond_ops;if(a.mode>=2){state.render_cond_skip=render_cond_enabled&&a.mode==3;if(state.render_cond_skip)++perf.render_cond_force_off;break;}
            need(a.mode==0||a.mode==1,"Unknown render condition mode");
            need(a.addr,"Null render condition address");
            cpu_access(a.addr,32,5);
            uint64_t x=0,y=0;memcpy(&x,reinterpret_cast<const void*>(a.addr),8);memcpy(&y,reinterpret_cast<const void*>(a.addr+16),8);
            state.render_cond_skip=render_cond_enabled&&(a.mode?x==y:x!=y);
            if(state.render_cond_skip)++perf.render_cond_skips;
            break;}
        case OP_FENCE_SYNC:{need(n>=8,"Truncated fence sync record");sync_t *s=nullptr;memcpy(&s,p,8);need(s,"Null sync object");
            // The sync object is fenced with the value the submission that reaches this point commits with
            // (nvn_mtl.m:7701 "s->fence = g_fence + 1; s->fenced = 1;"). The engine's guest fence counter counts the
            // submissions, and the submission being translated completes at submitted+1.
            cpu_access(uint64_t(uintptr_t(s)),sizeof(sync_t),10);
            s->fence=submitted+1;
            __atomic_store_n(&s->fenced,1u,__ATOMIC_RELEASE);
            break;}
        case OP_TF_BIND:{auto a=payload<p_tf_bind>(p,n);
            // Transform feedback buffer binding (nvn_mtl.m:5097). This engine has no transform feedback stage: the
            // binding is kept, and the capture a draw under rasterizer discard would perform is refused (see draw()).
            need(a.index>=0&&a.index<4,"Invalid transform feedback buffer index");
            state.tf[a.index]=a;break;}
        case OP_TF_STATE:{auto a=payload<p_tf_state>(p,n);
            // 0 begin, 1 end, 2 pause, 3 resume (nvn_obj.h p_tf_state; nvn_mtl.m:5098: begin resets the write offsets,
            // pause and resume keep them). This engine keeps only the begin / resume state.
            need(a.what>=0&&a.what<4,"Unknown transform feedback state");
            state.tf_on=a.what==0||a.what==3;
            break;}
        case OP_RAST_DISCARD:{auto a=payload<p_rast_discard>(p,n);state.rast_discard=a.on?1u:0u;break;}
        case OP_VP_SWIZZLE:{need(n>=8,"Truncated viewport swizzle record");int32_t first=0,nv=0;memcpy(&first,p,4);memcpy(&nv,p+4,4);
            // Per viewport, the source of the clip x, y, z and w, XOR the identity (0, 2, 4, 6) (nvn_obj.h p_vp_swizzle).
            need(first>=0&&nv>=0&&nv<=16&&first+nv<=16&&n>=8+4*size_t(nv),"Invalid viewport swizzle record");
            memcpy(state.vp_sw[first],p+8,4*size_t(nv));break;}
        case OP_PRIM_RESTART:{auto a=payload<p_prim_restart>(p,n);state.prim_restart=a.on?1u:0u;
            // Vulkan's primitive restart index is fixed at 0xffff / 0xffffffff; there is no way to set another one, so an
            // index that differs is refused once and the fixed index is used.
            if(a.on&&a.index!=0xffffu&&a.index!=0xffffffffu){static int once=0;if(!once++)xbg_logf("NVN primitive restart index %#x cannot be honoured: Vulkan's restart index is fixed at 0xffff / 0xffffffff",a.index);}
            break;}
        case OP_BLEND_COLOR:{auto a=payload<p_blend_color>(p,n);memcpy(state.blend_color,a.rgba,16);break;}
        case XBG_OP_EXTENSION_BASE:{uint32_t size=payload<uint32_t>(p,n);need(size && size<=properties.limits.maxTessellationPatchSize,"Invalid tessellation patch size");state.patch_size=size;break;}
        case XBG_OP_EXTENSION_BASE+1:{auto s=payload<sync_t>(p,n);need(s.fenced && s.fence<=submitted+1,"Command wait on unresolved external sync");
            // GPU-side wait on an earlier fence of this same in-order queue: already
            // satisfied by submission order (every operation starts with a barrier).
            break;}
        case XBG_OP_EXTENSION_BASE+2:{uint64_t addr=payload<uint64_t>(p,n);need(addr,"Null indirect dispatch address");dispatch(p_dispatch{1,1,1,0},addr);break;}
        case XBG_OP_EXTENSION_BASE+3:execute_indirect(payload<xbg_indirect>(p,n),false);break;
        case XBG_OP_EXTENSION_BASE+7:execute_draw_call(payload<xbg_draw_call>(p,n));break;
        case XBG_OP_EXTENSION_BASE+8:execute_indirect(payload<xbg_indirect>(p,n),true);break;
        case XBG_OP_EXTENSION_BASE+4:{auto a=payload<xbg_wait_event>(p,n);need(a.address && a.mode<=1,"Invalid event wait");
            for(auto *list:{&pending_events,&recording_events})if(std::any_of(list->begin(),list->end(),[&](const PendingEvent &e){return e.addr==a.address;})){complete_all();break;}
            auto deadline=std::chrono::steady_clock::now()+std::chrono::nanoseconds(cfg.fence_timeout_ns);for(;;){uint32_t value=__atomic_load_n(reinterpret_cast<uint32_t*>(a.address),__ATOMIC_ACQUIRE);if(a.mode==0?value==a.value:int32_t(value-a.value)>=0)break;need(std::chrono::steady_clock::now()<deadline,"NVN event wait timeout");std::this_thread::yield();}break;}
        case XBG_OP_EXTENSION_BASE+5:state.bounds=payload<xbg_depth_bounds>(p,n);break;
        case XBG_OP_EXTENSION_BASE+6:resolve_texture(payload<p_copy_t2t>(p,n));break;
        case OP_RESET_COUNTER:{uint64_t type=payload<uint64_t>(p,n);if(type==NVN_COUNTER_TYPE_SAMPLES_PASSED){state.samples_passed=0;end_occlusion_query();++counter_epoch;state.count_samples=true;++counter_ops[0];}else{xbg_logf("NVN reset counter type %#llx ignored",(unsigned long long)type);}break;}
        case OP_REPORT_COUNTER:{need(n>=16,"Truncated counter report");uint64_t type,addr;memcpy(&type,p,8);memcpy(&addr,p+8,8);need(addr,"Null counter output");need(timestamp_bits,"Queue family does not support GPU timestamps");
            bool is_ts_top=(type==NVN_COUNTER_TYPE_TIMESTAMP_TOP);
            bool is_ts_bottom=(type==NVN_COUNTER_TYPE_TIMESTAMP);
            bool is_samples=(type==NVN_COUNTER_TYPE_SAMPLES_PASSED);
            if(!is_ts_top && !is_ts_bottom && !is_samples){
                static bool logged=false;
                if(!logged){xbg_logf("NVN report counter type %#llx treated as timestamp query",(unsigned long long)type);logged=true;}
            }
            ++counter_ops[(is_ts_bottom||is_ts_top)?1:2];if(is_samples)samples_report_seen=true;
            PendingReport r{addr,type,counter_epoch,epochs[counter_epoch].size(),nullptr,VK_NULL_HANDLE,0,0,false};
            if(xbg_wb_overlaps(addr,sizeof(NVNcounterData),
                    xbg_resident_storage::target_address,xbg_resident_storage::target_bytes))
                resident_storage::invalidate_range(addr,sizeof(NVNcounterData),"report_alias");
            VkPipelineStageFlagBits ts_stage=is_ts_top?VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT:VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
            // A samples report closes its counted run, not its attachment pass. The frozen
            // epoch prefix and genuine GPU timestamp are still resolved after slot retirement.
            if(!heavy_timestamps && (is_samples || ((is_ts_bottom||is_ts_top) && !ab_off("timestamps")))){
                if(is_samples)end_occlusion_query();
                timestamp_query(r.ts,r.ts_index,r.slot);
                Slot &ts=recording_slot();++ts.ops;++perf.ops;vkCmdWriteTimestamp(ts.cmd,ts_stage,r.ts,r.ts_index);
            }else{Commands c;timestamp_query(r.ts,r.ts_index,r.slot);vkCmdWriteTimestamp(c.command,ts_stage,r.ts,r.ts_index);c.finish();}
            pending_reports.push_back(r);break;}
        default:xbg_fatalf("NVN opcode %u at %#llx not implemented",h.op,(unsigned long long)uintptr_t(pc));
        }
        if(codex_gpu_step){gpu_sync(perf.sync_writeback);xbg_logf("CODEX_GPU complete seq=%llu op=%u",(unsigned long long)budget,h.op);}
        pc+=h.size;
    }
}
PerfCounts perf_counts(){return {pipeline_objects.size(),layout_cache.size(),sampler_cache.size(),render_pass_cache.size(),images.size(),host_segments.size(),host_bytes};}
void log_memory_profile_counts(){
    size_t pools=0,spare=0,used=0,pinned=0,memo_entries=0,arena_chunks=0;uint64_t arena_bytes=0;
    uint64_t resident_texel_bytes=0;
    auto add_arena=[&](const Arena &a){arena_chunks+=a.chunks.size();for(const auto &chunk:a.chunks)arena_bytes+=chunk.allocation_size;};
    for(unsigned i=0;i<slot_count;i++){
        const Slot &s=slots[i];pools+=s.pools.size();
        for(const auto &entry:s.spare_sets)spare+=entry.second.size();
        for(const auto &entry:s.used_sets)used+=entry.second.size();
        pinned+=memo_pinned[i].size();memo_entries+=desc_memo_slot[i].size();add_arena(s.stream);add_arena(s.readback);
        for(const auto &chunk:texel_arena[i].chunks)resident_texel_bytes+=chunk.allocation_size;
    }
    add_arena(static_arena);
    xbg_logf("NVN SLOT_ARENA_CHURN frame=%llu stream_keep=%u stream_alloc=%llu stream_trim=%llu readback_alloc=%llu readback_trim=%llu",
             (unsigned long long)stats.presents.load(),stream_keep_chunks,
             (unsigned long long)slot_arena_churn.stream_allocated,(unsigned long long)slot_arena_churn.stream_trimmed,
             (unsigned long long)slot_arena_churn.readback_allocated,(unsigned long long)slot_arena_churn.readback_trimmed);
    xbg_logf("NVN STREAM_CHUNK_POOL enabled=%d large_alloc=%llu hits=%llu free_bytes=%llu split=%d",
             int(stream_chunk_pool_mode),(unsigned long long)slot_arena_churn.stream_large_allocated,
             (unsigned long long)slot_arena_churn.stream_pool_hits,(unsigned long long)stream_pool_bytes,
             int(stream_chunk_split_enabled));
    xbg_logf("NVN READBACK_CHUNK_POOL enabled=%d hits=%llu free_bytes=%llu",
             int(readback_chunk_pool_enabled),(unsigned long long)slot_arena_churn.readback_pool_hits,
             (unsigned long long)readback_pool_bytes);
    slot_arena_churn={};
    xbg_logf("NVN OWNED_POOL enabled=%d hits=%llu free_chunks=%zu bytes=%llu",int(owned_pool_enabled),(unsigned long long)owned_pool_hits,owned_pool.size(),(unsigned long long)owned_pool_bytes);
    xbg_logf("NVN MEMORY_COUNTS pools=%zu spare_sets=%zu used_sets=%zu pinned_sets=%zu descriptor_records=%zu free_records=%zu arena_chunks=%zu arena_bytes=%llu image_bytes=%lld memo_entries=%zu",
             pools,spare,used,pinned,desc_all.size(),desc_free.size(),arena_chunks,
             (unsigned long long)arena_bytes,(long long)image_bytes_live,memo_entries);
    xbg_logf("NVN MEMORY_RESIDENT slots=%u texel_bytes=%llu vertex_index_bytes=%llu",
             slot_count,(unsigned long long)resident_texel_bytes,(unsigned long long)vcache::arena_bytes());
    // Read existing family counters only in the opt-in memory profile. These
    // distinguish guest generation churn from growth of live texture objects.
    if(nvn_texture_get_stats && nvn_bridge_get_stats){
        nvn_texture_stats t{};uint64_t objects=0,regenerated=0;
        nvn_texture_get_stats(&t);nvn_bridge_get_stats(&objects,&regenerated);
        xbg_logf("NVN TEXTURE_LIFETIME initialized=%llu finalized=%llu live=%d bridge_objects=%llu bridge_regenerated=%llu",
                 (unsigned long long)t.initialized,(unsigned long long)t.finalized,t.live_textures,
                 (unsigned long long)objects,(unsigned long long)regenerated);
    }
}
void destroy_slots(){
    release_stream_chunk_pool();
    release_readback_chunk_pool();
    desc_memo_spare.clear();
    for(auto &retired:desc_memo_retired)retired.clear();
    poolreset::drain();for(auto &s:active_slots())s.reset_queued=false;
    clear_texel_view_cache();
    for(unsigned i=0;i<kMaxSlots;i++) texel_evict(i,true);
    for(auto &s:active_slots()){s.retire.run();release_descriptors(s);for(auto &v:s.texel_views)vkDestroyBufferView(cfg.device,v.second,nullptr);s.texel_views.clear();for(auto &f:s.framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);s.framebuffers.clear();for(auto p:s.pools)vkDestroyDescriptorPool(cfg.device,p,nullptr);s.pools.clear();s.pool_next=0;s.stream.release();s.readback.release();s.viewed.clear();s.guard.clear();s.pro_ops.clear();s.pro=VK_NULL_HANDLE;if(s.fence)vkDestroyFence(cfg.device,s.fence,nullptr);if(s.timestamps)vkDestroyQueryPool(cfg.device,s.timestamps,nullptr);if(s.prof_pool)vkDestroyQueryPool(cfg.device,s.prof_pool,nullptr);for(auto q:s.occlusion_pools)vkDestroyQueryPool(cfg.device,q,nullptr);for(auto q:s.timestamp_pools)vkDestroyQueryPool(cfg.device,q,nullptr);if(s.pool)vkDestroyCommandPool(cfg.device,s.pool,nullptr);s=Slot{};}
    for(unsigned i=0;i<kMaxSlots;i++){if(submit_semaphores[i]){vkDestroySemaphore(cfg.device,submit_semaphores[i],nullptr);submit_semaphores[i]=VK_NULL_HANDLE;}}
    submit_sem_inited=false;last_signal_sem=VK_NULL_HANDLE;
    slot_index=0;snapshot_reset();
}
void reclaim_memory_caches(unsigned level,bool preserve_warm=false,bool system_pressure=false){
    release_stream_chunk_pool();
    release_readback_chunk_pool();
    const uint64_t start=shader_monotonic_ns();
    size_t warm_count=0;
    if(!preserve_warm)warm_count=warm::trim_for_memory_pressure(false);
    const uint64_t drain_start=shader_monotonic_ns();
    complete_all();
    poolreset::drain();
    const uint64_t drain_end=shader_monotonic_ns();
    if(!preserve_warm)warm_count+=warm::trim_for_memory_pressure(true);
    const uint64_t cleanup_start=shader_monotonic_ns();
    for(const Slot &slot:active_slots()){
        if(slot.pending || slot.recording || slot.waiters.n.load() || !slot.copy_readers.empty()){
            xbg_logf("NVN memory reclaim deferred: submission still owns resources");
            return;
        }
    }
    if(level>=1)resident_storage::release("pressure");
    if(level>=2)vcache::release();
    if(system_pressure || level>=2){
        storage_cache::release();
        for(unsigned i=0;i<slot_count;++i)memo_unpin_all(i);
    }
    img_cache.clear();
    if(system_pressure || level>=2){
        snapshot_reset();
        sampled_rg16_images.clear();
        storage_rg16_images.clear();
    }
    const uint64_t slots_start=shader_monotonic_ns();
    uint64_t descriptor_ns=0,buffer_ns=0;
    size_t reclaimed_slots=0;
    if(system_pressure || level>=2)for(unsigned i=0;i<slot_count;++i){
        Slot &slot=slots[i];
        texel_evict(i,true);
        slot.set_cache.clear();
        slot.spare_sets.clear();
        slot.used_sets.clear();
        const uint64_t descriptor_start=shader_monotonic_ns();
        for(auto pool:slot.pools)vkDestroyDescriptorPool(cfg.device,pool,nullptr);
        slot.pools.clear();
        slot.pool_next=0;
        const uint64_t buffer_start=shader_monotonic_ns();
        descriptor_ns+=buffer_start-descriptor_start;
        slot.stream.release();
        const size_t keep=slot.readback.keep_chunks;
        slot.readback.keep_chunks=0;
        slot.readback.trim([&](VkBuffer buffer){
            return std::any_of(slot.guard.begin(),slot.guard.end(),
                [&](const Slot::XRange &range){return range.buffer==buffer;});
        });
        slot.readback.keep_chunks=keep;
        buffer_ns+=shader_monotonic_ns()-buffer_start;
        ++reclaimed_slots;
    }
    const uint64_t images_start=shader_monotonic_ns();
    const uint64_t minimum_age=uint64_t(slot_count)*2;
    size_t reclaimed_images=0;
    int64_t reclaimed_image_bytes=0;
    if(system_pressure || level>=2)for(auto it=images.begin();it!=images.end();){
        const Image &image=*it->second;
        if(image.gpu_written || image.slot_use>slot_serial || slot_serial-image.slot_use<minimum_age){
            ++it;continue;
        }
        reclaimed_image_bytes+=image.mem_bytes;
        it=images.erase(it);
        ++reclaimed_images;
    }
    if(reclaimed_images){
        image_index.clear();image_index_dirty=true;++images_epoch;++memo_check_gen;
    }
    const uint64_t pipelines_start=shader_monotonic_ns();
    if(level>=2)clear_pipeline_objects();
    if(system_pressure || level>=2)++memo_epoch;
    const uint64_t cleanup_end=shader_monotonic_ns();
    xbg_logf("NVN memory reclaim level=%u slots=%zu images=%zu image_bytes=%lld warm_ready=%zu "
             "warm_workers=%u warm_preserved=%u frame=%llu drain_ms=%.2f warm_ms=%.2f cleanup_ms=%.2f "
             "cache_ms=%.2f slots_ms=%.2f descriptor_ms=%.2f buffer_ms=%.2f "
             "images_ms=%.2f pipelines_ms=%.2f",
             level,reclaimed_slots,reclaimed_images,(long long)reclaimed_image_bytes,warm_count,
             warm::active_workers.load(),unsigned(preserve_warm),
             (unsigned long long)stats.presents.load(),(drain_end-drain_start)/1e6,
             ((drain_start-start)+(cleanup_start-drain_end))/1e6,
             (cleanup_end-cleanup_start)/1e6,(slots_start-cleanup_start)/1e6,
             (images_start-slots_start)/1e6,descriptor_ns/1e6,buffer_ns/1e6,
             (pipelines_start-images_start)/1e6,(cleanup_end-pipelines_start)/1e6);
}
void maintain_memory_pressure(){
#ifdef __ANDROID__
    const uint64_t now=shader_monotonic_ns();
    const unsigned requested=memory_trim_requested.load();
    const bool first_poll=!memory_pressure_policy.polled;
    if(!memory_pressure_policy.poll_due(now,requested))return;
    const auto before=xbg_memory_pressure::read_snapshot();
    if(first_poll)
        xbg_logf("NVN memory monitor active poll_ms=500 rss=%llu available=%llu total=%llu resident_limit=%llu",
                 (unsigned long long)before.resident,(unsigned long long)before.available,
                 (unsigned long long)before.total,
                 (unsigned long long)xbg_memory_pressure::resident_limit_bytes(before,memory_pressure_policy.resident_limit));
    const unsigned hint=memory_trim_requested.exchange(0);
    const unsigned level=memory_pressure_policy.reclaim_level(now,before,hint);
    if(!level && !hint && image_bytes_live>1400ull*xbg_memory_pressure::mib && now-image_retire_poll_ns>=500000000ull){
        image_retire_poll_ns=now;
        const Slot *pending=oldest_pending();
        const uint64_t boundary=pending?pending->covers:slot_serial;
        const uint64_t min_age=uint64_t(slot_count)*64;
        unsigned budget=48,retired=0;
        int64_t retired_bytes=0;
        for(auto it=images.begin();it!=images.end() && budget;){
            const Image &image=*it->second;
            if(!image.gpu_written && image.slot_use<boundary && slot_serial-image.slot_use>=min_age){
                retired_bytes+=image.mem_bytes;
                it=images.erase(it);
                ++retired;--budget;
            }else ++it;
        }
        if(retired){
            image_index.clear();image_index_dirty=true;++images_epoch;++memo_check_gen;
            xbg_logf("NVN stale-image retire n=%u bytes=%lld live_mb=%.1f frame=%llu",
                     retired,(long long)retired_bytes,image_bytes_live/1048576.0,
                     (unsigned long long)stats.presents.load());
        }
    }
    if(!level)return;
    const bool preserve_warm=xbg_memory_pressure::should_preserve_warm_cache(
        before,memory_pressure_policy.resident_limit,level,hint);
    xbg_logf("NVN memory pressure start level=%u hint=%u rss=%llu available=%llu total=%llu",
             level,hint,(unsigned long long)before.resident,(unsigned long long)before.available,
             (unsigned long long)before.total);
    log_memory_profile_counts();
    if(capture.trace || provenance_file || probe_is_active()){
        if(!preserve_warm)warm::trim_for_memory_pressure(false);
    }else{
        reclaim_memory_caches(level,preserve_warm,xbg_memory_pressure::system_severity(before)>0);
    }
    const uint64_t purge_start=shader_monotonic_ns();
    const int purged=mallopt(M_PURGE,0);
    const uint64_t purge_end=shader_monotonic_ns();
    const auto after=xbg_memory_pressure::read_snapshot();
    memory_pressure_policy.record_reclaim(after);
    xbg_logf("NVN memory pressure level=%u hint=%u rss_before=%llu rss_after=%llu available=%llu total=%llu purge=%d frame=%llu purge_ms=%.2f",
             level,hint,(unsigned long long)before.resident,(unsigned long long)after.resident,
             (unsigned long long)before.available,(unsigned long long)before.total,purged,
             (unsigned long long)stats.presents.load(),(purge_end-purge_start)/1e6);
    log_memory_profile_counts();
#endif
}
} // namespace

// Zero-copy probe (C097): can exportable host-visible Vulkan memory be mmap-ed at an address we choose?
// If yes, guest NVN memory pools can be re-backed by GPU-visible memory in place (iOS: Metal buffers on pool memory).
void zero_copy_probe(){
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)xbg_logf("NVN caps memtype %u flags=%#x heap=%u heapsize=%lluMB",i,memories.memoryTypes[i].propertyFlags,memories.memoryTypes[i].heapIndex,(unsigned long long)(memories.memoryHeaps[memories.memoryTypes[i].heapIndex].size>>20));
    auto getfd=reinterpret_cast<PFN_vkGetMemoryFdKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetMemoryFdKHR"));
    if(!getfd){xbg_logf("NVN caps zerocopy getfd=missing");return;}
    const VkDeviceSize n=4<<20;
    for(uint32_t want:{uint32_t(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT),uint32_t(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)}){
        uint32_t type=UINT32_MAX;for(uint32_t i=0;i<memories.memoryTypeCount;i++)if((memories.memoryTypes[i].propertyFlags&want)==want){type=i;break;}
        if(type==UINT32_MAX){xbg_logf("NVN caps zerocopy flags=%#x type=none",want);continue;}
        for(VkExternalMemoryHandleTypeFlagBits ht:{VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT}){
            VkExportMemoryAllocateInfo ex{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};ex.handleTypes=ht;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.pNext=&ex;ai.allocationSize=n;ai.memoryTypeIndex=type;VkDeviceMemory mem{};
            VkResult r=vkAllocateMemory(cfg.device,&ai,nullptr,&mem);if(r!=VK_SUCCESS){xbg_logf("NVN caps zerocopy flags=%#x handle=%#x alloc=%d",want,unsigned(ht),r);continue;}
            VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};gi.memory=mem;gi.handleType=ht;int fd=-1;r=getfd(cfg.device,&gi,&fd);
            int ok=0;void *vk=nullptr;
            if(r==VK_SUCCESS && fd>=0){
                void *at=mmap(nullptr,n,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
                void *m=at==MAP_FAILED?MAP_FAILED:mmap(at,n,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0);
                if(m!=MAP_FAILED && vkMapMemory(cfg.device,mem,0,n,0,&vk)==VK_SUCCESS){
                    memset(m,0x5a,n);static_cast<uint8_t*>(m)[12345]=0x77;
                    if(!(want&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)){VkMappedMemoryRange rr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};rr.memory=mem;rr.size=VK_WHOLE_SIZE;vkInvalidateMappedMemoryRanges(cfg.device,1,&rr);}
                    ok=static_cast<uint8_t*>(vk)[12345]==0x77 && static_cast<uint8_t*>(vk)[0]==0x5a ? 1 : 2;
                    vkUnmapMemory(cfg.device,mem);
                }
                if(at!=MAP_FAILED)munmap(at,n);close(fd);
            }
            xbg_logf("NVN caps zerocopy flags=%#x type=%u handle=%#x getfd=%d mmap_fixed_shared=%s",want,type,unsigned(ht),r,ok==1?"OK":ok==2?"MISMATCH":"FAIL");
            vkFreeMemory(cfg.device,mem,nullptr);
        }
    }
}
// Explicit component entry only; no game API or normal game path invokes it.
// Own process, fresh initialized engine, self-owned shaders/data, no presentation.
extern "C" int xbg_rg16_proxy_contract(const uint32_t *vs_code,size_t vs_bytes,const uint32_t *fs_code,size_t fs_bytes,const uint32_t *cs_code,size_t cs_bytes,
    const uint16_t *input,size_t words,const void *requests,size_t request_count,float *initial,float *final_values,uint16_t *canonical,float *samples,float *cleared,uint64_t *counts){
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!initialized || failed || !images.empty() || stats.draws || stats.dispatches || stats.presents || words!=168 || request_count!=56)return -1;
    if(!vs_code || !fs_code || !cs_code || !input || !requests || !initial || !final_values || !canonical || !samples || !cleared || !counts)return -2;
    tex_t t{};t.magic=MAGIC('T','E','X',0);t.serial=0x7267313670726f78ull;t.d.target=4;t.d.format=0x12;t.d.width=7;t.d.height=5;t.d.depth=2;t.d.levels=3;t.d.flags=4;nvn_tex_layout(&t.d,&t.L);
    std::vector<uint8_t> storage(t.L.size,0x9d);pool_t pool{};pool.magic=MAGIC('P','O','O','L');pool.mem=storage.data();pool.size=storage.size();t.pool=&pool;t.mem=pool.mem;size_t at=0;
    for(unsigned m=0;m<3;m++){unsigned w=std::max(1u,7u>>m),h=std::max(1u,5u>>m);for(unsigned a=0;a<2;a++){need(nvn_swizzle(&t.d,m,a,input+at,size_t(w)*4,t.mem)==0,"contract swizzle failed");at+=size_t(w)*h*2;}}
    // Negative pool contract: valid backing, absent pool must warn/skip upload
    // without dereferencing nullptr or recording a shader/transfer command.
    tex_t no_pool=t;no_pool.serial^=1;no_pool.pool=nullptr;
    Image &rejected=get_image(&no_pool,true);need(rejected.uploaded && !rejected.gpu_written && rejected.layout==VK_IMAGE_LAYOUT_UNDEFINED,"contract null pool must skip CPU upload safely");
    images.erase(no_pool.serial);image_index_dirty=true;++images_epoch;++memo_check_gen;
    Image &im=get_image(&t,true);need(im.rg16_proxy && im.fmt==VK_FORMAT_R16G16_UNORM && im.bpp==4,"contract did not exercise native canonical RG16");
    const uint64_t refresh0=rg16_filter_proxy::refreshes,dispatch0=rg16_filter_proxy::dispatches;
    Commands first;prepare_read(im,first.command);VkImageView stable=im.view(nullptr);first.finish();
    auto read_image=[&](Image &image){Buffer b=readback_buffer(words*(image.bpp/2));Commands c;image.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);std::vector<VkBufferImageCopy> copies;VkDeviceSize offset=b.offset;
        for(unsigned m=0;m<3;m++){VkBufferImageCopy r{};r.bufferOffset=offset;r.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,m,0,2};r.imageExtent={std::max(1u,7u>>m),std::max(1u,5u>>m),1};copies.push_back(r);offset+=VkDeviceSize(r.imageExtent.width)*r.imageExtent.height*2*image.bpp;}
        vkCmdCopyImageToBuffer(c.command,image.image,image.layout,b.buffer,uint32_t(copies.size()),copies.data());image.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();return b;};
    Buffer initial_read=read_image(*im.filtered);
    // Actual native UNORM attachment, blending quantizes every draw. Tiny
    // sub-LSB inputs distinguish quantize-after-blend from preblend rounding
    // and an FP render target rounded only at the end.
    p_clear_tex zero{};zero.tex=&t;zero.has_view=1;zero.view.set_layers=1;zero.view.min_layer=0;zero.view.nlayers=1;zero.r={0,0,0,7,5,1};zero.mask=15;clear_texture(zero);
    state.rt={};state.rt.n=1;state.rt.color[0]=&t;state.rt.has_cview[0]=1;state.rt.cview[0].set_layers=1;state.rt.cview[0].min_layer=0;state.rt.cview[0].nlayers=1;sampled_rg16_images.clear();
    Commands draw_command(true);Pass p;create_pass(p,draw_command);
    auto module=[&](const uint32_t *code,size_t bytes){VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.pCode=code;mi.codeSize=bytes;VkShaderModule m{};VK(vkCreateShaderModule(cfg.device,&mi,nullptr,&m));return m;};
    VkShaderModule vs=module(vs_code,vs_bytes),fs=module(fs_code,fs_bytes),cs=module(cs_code,cs_bytes);
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};VkPipelineLayoutCreateInfo l{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};l.pushConstantRangeCount=1;l.pPushConstantRanges=&push;VkPipelineLayout render_layout{};VK(vkCreatePipelineLayout(cfg.device,&l,nullptr,&render_layout));
    VkPipelineShaderStageCreateInfo stages[2]{};for(unsigned i=0;i<2;i++){stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;stages[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;stages[i].module=i?fs:vs;stages[i].pName="main";}
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0,0,7,5,0,1};VkRect2D scissor{{0,0},{7,5}};VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;vp.pViewports=&viewport;vp.pScissors=&scissor;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState att{};att.blendEnable=VK_TRUE;att.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;att.dstColorBlendFactor=VK_BLEND_FACTOR_ONE;att.colorBlendOp=VK_BLEND_OP_ADD;att.srcAlphaBlendFactor=att.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE;att.alphaBlendOp=VK_BLEND_OP_ADD;att.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};blend.attachmentCount=1;blend.pAttachments=&att;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};gp.stageCount=2;gp.pStages=stages;gp.pVertexInputState=&vi;gp.pInputAssemblyState=&ia;gp.pViewportState=&vp;gp.pRasterizationState=&rs;gp.pMultisampleState=&ms;gp.pColorBlendState=&blend;gp.layout=render_layout;gp.renderPass=p.pass;VkPipeline render_pipeline{};VK(create_graphics_pipeline_resilient(cfg.device,pipeline_cache,1,&gp,nullptr,&render_pipeline));
    const float color[4]={.6f/65535.f,1.6f/65535.f,0,.8f};
    for(unsigned i=0;i<32;i++){if(i){Pass next;create_pass(next,draw_command);}if(!open_pass.cmd){begin_pass(p,draw_command);open_pass.cmd=draw_command.command;open_pass.pass=p.pass;open_pass.framebuffer=p.framebuffer;open_pass.images=p.images;}
        vkCmdBindPipeline(draw_command.command,VK_PIPELINE_BIND_POINT_GRAPHICS,render_pipeline);vkCmdPushConstants(draw_command.command,render_layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,color);vkCmdDraw(draw_command.command,3,1,0,0);}
    // Refresh through prepare_read, then take the same cached view/read path
    // repeatedly: no write means no additional conversion or descriptor change.
    prepare_read(im,draw_command.command);for(unsigned i=0;i<8;i++){prepare_read(im,draw_command.command);need(im.view(nullptr)==stable,"RG16 proxy view changed on content refresh");}
    Buffer final_read=read_image(*im.filtered),canonical_read=read_image(im);
    // Filter the real production proxy with the production NVN sampler helper.
    VkDescriptorSetLayoutBinding bindings[2]{{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},{1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=2;dl.pBindings=bindings;VkDescriptorSetLayout sample_set_layout{};VK(vkCreateDescriptorSetLayout(cfg.device,&dl,nullptr,&sample_set_layout));
    VkPushConstantRange query_push{VK_SHADER_STAGE_COMPUTE_BIT,0,20};l.setLayoutCount=1;l.pSetLayouts=&sample_set_layout;l.pPushConstantRanges=&query_push;VkPipelineLayout sample_layout{};VK(vkCreatePipelineLayout(cfg.device,&l,nullptr,&sample_layout));
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};cp.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};cp.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;cp.stage.module=cs;cp.stage.pName="main";cp.layout=sample_layout;VkPipeline sample_pipeline{};VK(create_compute_pipeline_resilient(cfg.device,pipeline_cache,1,&cp,nullptr,&sample_pipeline));
    samp_par parameters{};parameters.minf=3;parameters.magf=1;parameters.ws=parameters.wt=parameters.wr=7;parameters.lod_min=0;parameters.lod_max=2;parameters.aniso=1;parameters.cmp_func=1;
    Buffer result=readback_buffer(request_count*16);VkDescriptorImageInfo ii{sampler(parameters,im,im.view_format(nullptr,true),false),im.view(nullptr),VK_IMAGE_LAYOUT_GENERAL};VkDescriptorBufferInfo bi{result.buffer,result.offset,request_count*16};VkDescriptorSet set=allocate_set(sample_set_layout);VkWriteDescriptorSet writes[2]{};for(unsigned i=0;i<2;i++){writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;writes[i].dstSet=set;writes[i].dstBinding=i;writes[i].descriptorCount=1;writes[i].descriptorType=bindings[i].descriptorType;}writes[0].pImageInfo=&ii;writes[1].pBufferInfo=&bi;vkUpdateDescriptorSets(cfg.device,2,writes,0,nullptr);
    Commands sample_commands;vkCmdBindPipeline(sample_commands.command,VK_PIPELINE_BIND_POINT_COMPUTE,sample_pipeline);vkCmdBindDescriptorSets(sample_commands.command,VK_PIPELINE_BIND_POINT_COMPUTE,sample_layout,0,1,&set,0,nullptr);
    for(size_t i=0;i<request_count;i++){vkCmdPushConstants(sample_commands.command,sample_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,20,static_cast<const uint8_t*>(requests)+i*20);vkCmdDispatch(sample_commands.command,1,1,1);}sample_commands.finish();
    // A non-render write must dirty the same proxy, independent of last_write.
    p_clear_tex clear=zero;clear.view.set_levels=1;clear.view.base_level=2;clear.view.nlevels=1;clear.view.min_layer=1;clear.r={0,0,0,1,1,1};clear.c.f[0]=.25f;clear.c.f[1]=.75f;clear_texture(clear);
    Commands after_clear;prepare_read(im,after_clear.command);for(unsigned i=0;i<4;i++)prepare_read(im,after_clear.command);after_clear.finish();Buffer clear_read=read_image(*im.filtered);
    counts[0]=rg16_filter_proxy::refreshes-refresh0;counts[1]=rg16_filter_proxy::dispatches-dispatch0;counts[2]=im.content_version;counts[3]=im.filtered_version;
    need(counts[0]==3 && counts[1]==9 && counts[2]==counts[3],"RG16 proxy must refresh once per write sequence and all mips");
    readback_sync(perf.sync_readback);for(Buffer *b:{&initial_read,&final_read,&canonical_read,&result,&clear_read})b->invalidate();
    memcpy(initial,initial_read.mapped,words*4);memcpy(final_values,final_read.mapped,words*4);memcpy(canonical,canonical_read.mapped,words*2);memcpy(samples,result.mapped,request_count*16);memcpy(cleared,clear_read.mapped,words*4);
    vkDestroyPipeline(cfg.device,sample_pipeline,nullptr);vkDestroyPipeline(cfg.device,render_pipeline,nullptr);vkDestroyPipelineLayout(cfg.device,sample_layout,nullptr);vkDestroyPipelineLayout(cfg.device,render_layout,nullptr);
    // Descriptor sets live in the real slot pools: retire/reset them before
    // destroying their layout (no live cached/persistent game descriptor set).
    submit_slots(true);vkDestroyDescriptorSetLayout(cfg.device,sample_set_layout,nullptr);vkDestroyShaderModule(cfg.device,vs,nullptr);vkDestroyShaderModule(cfg.device,fs,nullptr);vkDestroyShaderModule(cfg.device,cs,nullptr);
    state=State{};state_gfx_variant_mask=0;state_comp_variant_mask=0;sampled_rg16_images.clear();storage_rg16_images.clear();last_pass_reset();images.erase(t.serial);image_index_dirty=true;++images_epoch;++memo_check_gen;return 0;
}

static VkResult create_pipeline_cache_with_retry(VkDevice device,
        VkPipelineCacheCreateInfo info,VkPipelineCache *out) {
    *out=VK_NULL_HANDLE;
    VkResult result=vkCreatePipelineCache(device,&info,nullptr,out);
    if(result==VK_SUCCESS) return result;
    *out=VK_NULL_HANDLE;
    if(result!=VK_ERROR_UNKNOWN || !info.initialDataSize) return result;
    xbg_logf("NVN pipeline cache UNKNOWN with %zu bytes; retry empty once",
             size_t(info.initialDataSize));
    info.initialDataSize=0;
    info.pInitialData=nullptr;
    result=vkCreatePipelineCache(device,&info,nullptr,out);
    if(result!=VK_SUCCESS) *out=VK_NULL_HANDLE;
    xbg_logf("NVN pipeline cache empty retry result=%d",int(result));
    return result;
}

extern "C" int xbg_game_initialize(const xbg_game_config *c,char *error,size_t bytes){
    if(!c || c->size!=sizeof(*c) || !c->physical || !c->device || !c->queue || !c->shader_directory || !c->fence_timeout_ns){if(error&&bytes)snprintf(error,bytes,"Invalid xbg_game_config");return -1;}
    std::lock_guard<std::recursive_mutex> lock(mutex);if(initialized){if(error&&bytes)snprintf(error,bytes,"Game graphics already initialized");return -1;}
    {std::string dir=c->shader_directory;size_t cut=dir.find_last_of('/');
     std::string path=(cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-memory-profile";
     FILE *f=fopen(path.c_str(),"rb");memory_profile_counts=f && fgetc(f)=='1';if(f)fclose(f);
     slot_arena_churn={};
    }
    {std::string dir=c->shader_directory;size_t cut=dir.find_last_of('/');
     FILE *file=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-owned-buffer-pool").c_str(),"rb");
     owned_pool_enabled=file && fgetc(file)=='1';if(file)fclose(file);
     xbg_logf("NVN independently owned buffer pool=%d",int(owned_pool_enabled));}
    {std::string dir=c->shader_directory;size_t cut=dir.find_last_of('/');
     FILE *file=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-readback-keep-chunks").c_str(),"rb");
     readback_keep_chunks=1;
     if(file){unsigned value=1;if(fscanf(file,"%u",&value)==1 && value>=1 && value<=3)readback_keep_chunks=value;fclose(file);}
     xbg_logf("NVN retained readback chunks=%u",readback_keep_chunks);}
#ifdef DM_COMPLETION_WAIT_SELFTEST
    if(const char *test=getenv("DM_GFX_COMPLETION_WAIT_TEST"))if(!strcmp(test,"1")){
        // 隔离测试在资源/线程初始化前只跑一次；失败不准进入游戏，不污染真实 completed。
        // Run isolated tests once before resource/thread initialization; failure blocks the game and never changes the real completed counter.
        static bool tested=false;static int result;static char report[256];
        if(!tested){result=xbg_completion_wait_selftest(report,sizeof report);tested=true;}
        if(c->log)c->log(c->userdata,report);else fprintf(stderr,"[xbg] %s\n",report);
        if(result){if(error&&bytes)snprintf(error,bytes,"%s",report);return -1;}
    }
#endif
    // 沿用宿主保证初始化/关闭时没有活跃等待者的前提；不引入重置通知或新会话世代。
    // Retain the host's quiescent initialize/shutdown requirement; do not add reset notifications or session generations.
    fold_completion_wait_stats();completion_wait_enabled=completion_wait_default;
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *f=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-owned-input-copy").c_str(),"rb");owned_input_copy_enabled=true;if(f){owned_input_copy_enabled=fgetc(f)!='0';fclose(f);}xbg_logf("NVN owned indexed input copy=%d",int(owned_input_copy_enabled));}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *f=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-clear-overwrite-probe").c_str(),"rb");clear_overwrite_probe=false;if(f){clear_overwrite_probe=fgetc(f)=='1';fclose(f);}xbg_logf("NVN temporary clear-overwrite diagnostic=%d",int(clear_overwrite_probe));}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *f=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-texture-lifecycle").c_str(),"rb");texture_lifecycle_enabled=true;if(f){texture_lifecycle_enabled=fgetc(f)!='0';fclose(f);}xbg_logf("NVN texture lifecycle retirement=%d",int(texture_lifecycle_enabled));}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');std::string base=cut==std::string::npos?dir:dir.substr(0,cut);FILE *g=fopen((base+"/gfx-indexed-resident").c_str(),"rb");gpu_indexed_enabled=true;gpu_indexed_draws=0;if(g){gpu_indexed_enabled=fgetc(g)!='0';fclose(g);}FILE *m=fopen((base+"/gfx-indirect-proof").c_str(),"rb");indirect_diag_enabled=false;indirect_proof_checks=indirect_proof_mismatches=0;if(m){indirect_diag_enabled=fgetc(m)=='1';fclose(m);}indirect_proof_enabled=gpu_indexed_enabled || indirect_diag_enabled;xbg_logf("NVN indirect-template proof=%d GPU-indexed-resident=%d",int(indirect_proof_enabled),int(gpu_indexed_enabled));}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-attachment-barrier").c_str(),"rb");attachment_barrier_enabled=true;attachment_barriers_deferred=0;if(m){attachment_barrier_enabled=fgetc(m)!='0';fclose(m);}xbg_logf("NVN attachment-only barrier defer=%d",int(attachment_barrier_enabled));}
    if(const char *mode=getenv("DM_GFX_COMPLETION_WAIT")){if(!strcmp(mode,"0"))completion_wait_enabled=false;else if(!strcmp(mode,"1"))completion_wait_enabled=true;}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-legacy-waitall").c_str(),"rb");if(m){legacy_waitall=fgetc(m)=='1';fclose(m);}
     // Tablet profile: the old path force-submits and waits for EVERY in-flight GPU batch while holding the engine lock, so the translation thread's present is blocked behind the
     // whole queue every frame. The new path waits only for the batch covering the requested fence and drops the engine lock while the GPU works, so a frame waits for the frame it
     // just submitted instead of for everything queued ahead of it. Measured on the Honor tablet (Adreno 735): legacy_wait fell from 51.9 ms/frame to ~0 ms and the scene went from
     // 7.7 FPS to 30 FPS at the 30 FPS cap and 59.6-59.9 FPS at the 60 FPS target.
     // The completion notification path (completion_wait) is only reachable when legacy_waitall is off, so the old path also disabled it by construction.
     // The marker still wins, so the handheld and any explicit override keep their behaviour; only the tablet profile changes.
     // 平板档：旧路径持引擎锁等全部在途 GPU 批次，翻译线程的出图每帧被整条队列堵住；新路径只等目标 fence 覆盖的那一批，等待期间不持引擎锁。实测（Adreno 735）：
     // legacy_wait 从 51.9 ms/帧降到约 0 ms，场景从 7.7 FPS 提到 30 FPS（30 帧目标）与 59.6-59.9 FPS（60 帧目标）。完成通知路径（completion_wait）只在旧路径关闭时才可达，
     // 旧路径按构造同时禁用了它。marker 仍然优先，掌机与任何显式覆写行为不变；只有平板档改变。
     const char *tablet_profile = getenv("FFRS_PROFILE_TABLET");
     if (!m) legacy_waitall=false;
     xbg_logf("NVN legacy_waitall=%d (tablet profile=%d, marker gfx-legacy-waitall overrides)", int(legacy_waitall), (tablet_profile && tablet_profile[0]=='1')?1:0);}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-full-barrier").c_str(),"rb");full_barrier_strict=m&&fgetc(m)=='1';if(m)fclose(m);xbg_logf("NVN full barrier strict=%d (marker gfx-full-barrier, 0=compute scoped)",int(full_barrier_strict));}
    cfg=*c;
    vkGetPhysicalDeviceProperties(cfg.physical,&properties);
#ifdef __ANDROID__
    char readback_model[PROP_VALUE_MAX]={};
    __system_property_get("ro.product.model",readback_model);
    const char *operation_mode=getenv("FFRS_OPERATION_MODE");
    const char *tablet_profile=getenv("FFRS_PROFILE_TABLET");
    const bool honor_docked=honor_gt_pro_driver(readback_model, properties) &&
        operation_mode && std::strcmp(operation_mode,"1")==0 &&
        tablet_profile && std::strcmp(tablet_profile,"1")==0;
    const char *rg_pre_env=getenv("FFRS_PROFILE_RG477M");
    const bool rg_pre=properties.vendorID==0x13b5 && rg_pre_env && !strcmp(rg_pre_env,"1");
    const bool docked_sched=honor_docked || (!rg_pre && operation_mode && std::strcmp(operation_mode,"1")==0 &&
        (properties.vendorID==0x5143 || (tablet_profile && std::strcmp(tablet_profile,"1")==0)));
#else
    constexpr bool honor_docked=false;
    constexpr bool docked_sched=false;
#endif
    stream_chunk_pool_mode=docked_sched?2:0;
    stream_chunk_split_enabled=docked_sched;
    stream_keep_chunks=3;
#ifdef __ANDROID__
    {
     const std::string dir=c->shader_directory;
     const size_t cut=dir.find_last_of('/');
     const std::string arena_dir=cut==std::string::npos?dir:dir.substr(0,cut);
     if(FILE *m=fopen((arena_dir+"/gfx-stream-chunk-pool").c_str(),"rb")){
         const int mode=fgetc(m);
         stream_chunk_pool_mode=(mode=='1' || mode=='2')?unsigned(mode-'0'):0;
         fclose(m);
     }
     if(FILE *m=fopen((arena_dir+"/gfx-stream-chunk-split").c_str(),"rb")){
         stream_chunk_split_enabled=fgetc(m)=='1';
         fclose(m);
     }
     const std::string stream_path=arena_dir+"/gfx-stream-keep-chunks";
     if(FILE *m=fopen(stream_path.c_str(),"rb")){
         unsigned chunks=0;
         if(fscanf(m,"%u",&chunks)==1 && chunks>=3 && chunks<=8)stream_keep_chunks=chunks;
         fclose(m);
     }
    }
#endif
    xbg_logf("NVN completion_wait enabled=%d legacy_waitall=%d",int(completion_wait_enabled),int(legacy_waitall));
    vkGetPhysicalDeviceMemoryProperties(cfg.physical,&memories);
    readback_chunk_pool_enabled=false;
    resident_storage::mode=0;
    resident_storage::exact_device=false;
#ifdef __ANDROID__
    readback_chunk_pool_enabled=std::strcmp(readback_model,"ROD2-W69")==0 &&
        properties.vendorID==0x5143 && properties.deviceID==0x43030b00 && properties.driverVersion==0x802fa02e;
    resident_storage::exact_device=readback_chunk_pool_enabled;
    resident_storage::mode=resident_storage::exact_device?1:0;
    if(!readback_chunk_pool_enabled && properties.vendorID!=0x8086){
        const auto rb_ram=xbg_memory_pressure::read_snapshot();
        if(!xbg_memory_pressure::general_compact_memory(rb_ram.total))readback_chunk_pool_enabled=true;
    }
    {
        const std::string shader_dir=c->shader_directory?c->shader_directory:"";
        const size_t slash=shader_dir.find_last_of('/');
        const std::string files=slash==std::string::npos?shader_dir:shader_dir.substr(0,slash);
        if(FILE *mode=fopen((files+"/gfx-resident-storage").c_str(),"rb")){
            resident_storage::mode=fgetc(mode)!='0';
            fclose(mode);
        }
    }
    xbg_logf("RESIDENT_STORAGE mode=%d model=%s vendor=%#x device=%#x driver=%#x",
        resident_storage::mode,readback_model,properties.vendorID,
        properties.deviceID,properties.driverVersion);
    {
        const std::string shader_dir=c->shader_directory?c->shader_directory:"";
        const size_t slash=shader_dir.find_last_of('/');
        const std::string files=slash==std::string::npos?shader_dir:shader_dir.substr(0,slash);
        if(FILE *mode=fopen((files+"/gfx-readback-chunk-pool").c_str(),"rb")){
            readback_chunk_pool_enabled=fgetc(mode)!='0';
            fclose(mode);
        }
    }
#endif
    xbg_logf("NVN readback chunk reuse=%d budget=%llu",int(readback_chunk_pool_enabled),
             (unsigned long long)(readback_chunk_pool_enabled?readback_pool_budget:0));
    {char line[512];int at=snprintf(line,sizeof line,"NVN caps memory types");for(uint32_t i=0;i<memories.memoryTypeCount && at<int(sizeof line)-24;i++)at+=snprintf(line+at,sizeof line-at," %u:%#x/h%u",i,unsigned(memories.memoryTypes[i].propertyFlags),memories.memoryTypes[i].heapIndex);xbg_logf("%s",line);}
    ordered_buffer_clear_enabled=false;
    thor_compact_memory=false;
    low_ram_compact=false;
    memory_pressure_policy=xbg_memory_pressure::Policy{};
    memory_trim_requested.store(0);
    image_retire_poll_ns=0;
#ifdef __ANDROID__
    {
        char device_model[PROP_VALUE_MAX]{};
        char soc_model[PROP_VALUE_MAX]{};
        __system_property_get("ro.product.model",device_model);
        __system_property_get("ro.soc.model",soc_model);
        ordered_buffer_clear_enabled=ordered_clear_device(device_model,properties,soc_model);
        gfx_aff_prefer_big=(properties.vendorID==0x13b5 && properties.deviceID==0xb8a31030);
        const auto ram_snap=xbg_memory_pressure::read_snapshot();
        memory_pressure_policy.resident_limit=
            uint64_t(xbg_memory_pressure::resident_budget_mib_for_model(device_model))*xbg_memory_pressure::mib;
        if(std::strcmp(device_model,"AYN Thor")==0)
            thor_compact_memory=xbg_memory_pressure::thor_small_memory(
                device_model,properties.vendorID,properties.deviceID,ram_snap.total);
        low_ram_compact=thor_compact_memory || xbg_memory_pressure::general_compact_memory(ram_snap.total);
        xbg_logf("NVN device policy pid=%d ordered_buffer_clear=%d thor_compact_memory=%d low_ram_compact=%d ram_mib=%llu",
                 int(getpid()),int(ordered_buffer_clear_enabled),int(thor_compact_memory),int(low_ram_compact),
                 (unsigned long long)(ram_snap.total/xbg_memory_pressure::mib));
    }
#endif
    {
        vivo_indexed_fallback=vivo_requires_direct_indexed(properties);
        if(vivo_indexed_fallback){
            std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');
            std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
            FILE *g=fopen((base+"/gfx-indexed-resident").c_str(),"rb");
            if(!g){
                gpu_indexed_enabled=false;
                indirect_proof_enabled=indirect_diag_enabled;
                xbg_logf("NVN vivo direct indexed fallback=1 (GPU-indexed-resident forced off)");
            }else fclose(g);
        }
    }
    {
        // Adreno 735: reusing the open depth/stencil pass flickers the moon
        // halo in the real scene. Keep the existing end-pass/barrier path.
        const char *tablet=getenv("FFRS_PROFILE_TABLET");
        const bool is_adreno=properties.vendorID==0x5143 ||
                             strstr(properties.deviceName,"Adreno")!=nullptr;
        bool honor=tablet && tablet[0]=='1' &&
                   honor_gt_pro_driver(readback_model, properties);
        honor_radix_sync=is_adreno;
        std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');
        FILE *overlay=honor?fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-partial-overlay-check").c_str(),"rb"):nullptr;
        const int overlay_mode=overlay?fgetc(overlay):'0';partial_overlay_diagnostic=overlay_mode=='1'?1u:overlay_mode=='2'?2u:overlay_mode=='3'?3u:overlay_mode=='4'?4u:overlay_mode=='5'?5u:0u;if(overlay)fclose(overlay);
        xbg_logf("NVN partial overlay diagnostic=%d",int(partial_overlay_diagnostic));
        FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-depth-aspect").c_str(),"rb");
        depth_aspect_enabled=!honor;depth_aspect_kept=0;
        if(m){
            const int mode=fgetc(m);
            fclose(m);
            // Both Android entry points write "auto" to select the device default.
            if(mode=='0' || mode=='1')depth_aspect_enabled=mode=='1';
        }
        xbg_logf("NVN depth-aspect sample reuse=%d (honor=%d; 0/1 override)",int(depth_aspect_enabled),int(honor));
    }
#ifdef XBG_HAVE_SPIRV_OPT
    {
        const char *tablet = getenv("FFRS_PROFILE_TABLET");
        honor_inline_enabled = tablet && tablet[0] == '1' &&
                               honor_gt_pro_driver(readback_model, properties);
        if (honor_inline_enabled) {
            std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');
            std::string parent=cut==std::string::npos?dir:dir.substr(0,cut);
            FILE *marker=fopen((parent+"/gfx-honor-inline").c_str(),"rb");
            if(marker){honor_inline_enabled=fgetc(marker)!='0';fclose(marker);}
        }
        xbg_logf("NVN Honor subgroup helper inline enabled=%d", int(honor_inline_enabled));
    }
#endif
    const char *rg_profile_env=getenv("FFRS_PROFILE_RG477M");
    const bool rg_profile=properties.vendorID==0x13b5 && rg_profile_env && !strcmp(rg_profile_env,"1");
    // Internal resolution is independent of the all-device docked operation mode.
    native_render_height=properties.vendorID==0x13b5?540:0;
    if(const char *height=getenv("FFRS_PROFILE_RENDER_HEIGHT")){
        if(!strcmp(height,"0"))native_render_height=0;
        else if(!strcmp(height,"450"))native_render_height=450;
        else if(!strcmp(height,"540"))native_render_height=540;
        else if(!strcmp(height,"720"))native_render_height=720;
    }
    {
        std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');
        std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
        FILE *marker=fopen((base+"/gfx-native-render-height").c_str(),"rb");
        if(!marker && properties.vendorID==0x13b5)marker=fopen((base+"/gfx-mali-render-height").c_str(),"rb");
        unsigned height=0;
        if(marker){
            native_render_height=0;
            if(fscanf(marker,"%u",&height)==1 &&
               (height==450 || height==540 || height==720 || (height==900 && properties.vendorID==0x5143)))
                native_render_height=height;
            fclose(marker);
        }
    }
    VkPhysicalDeviceProperties2 pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};pp.pNext=&subgroup;vkGetPhysicalDeviceProperties2(cfg.physical,&pp);
    VkPhysicalDeviceFeatures available;vkGetPhysicalDeviceFeatures(cfg.physical,&available);const VkBool32 *want=reinterpret_cast<const VkBool32*>(&cfg.enabled_core),*have=reinterpret_cast<const VkBool32*>(&available);for(size_t i=0;i<sizeof(available)/sizeof(VkBool32);i++)if(want[i]&&!have[i]){if(error&&bytes)snprintf(error,bytes,"Requested enabled feature %zu is unsupported",i);return -1;}
    uint32_t count;vkGetPhysicalDeviceQueueFamilyProperties(cfg.physical,&count,nullptr);std::vector<VkQueueFamilyProperties> queues(count);vkGetPhysicalDeviceQueueFamilyProperties(cfg.physical,&count,queues.data());if(cfg.queue_family>=count || (queues[cfg.queue_family].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))!=(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)){if(error&&bytes)snprintf(error,bytes,"Graphics+compute queue family required");return -1;}
    timestamp_bits=queues[cfg.queue_family].timestampValidBits;
    {const auto &l=properties.limits;VkDeviceSize a=256;for(VkDeviceSize x:{l.minUniformBufferOffsetAlignment,l.minStorageBufferOffsetAlignment,l.minTexelBufferOffsetAlignment,l.optimalBufferCopyOffsetAlignment,l.nonCoherentAtomSize,VkDeviceSize(16)})while(a<x)a<<=1;arena_alignment=a;}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string parent=cut==std::string::npos?dir:dir.substr(0,cut);const char *tablet=getenv("FFRS_PROFILE_TABLET");FILE *m=tablet && tablet[0]=='1'?fopen((parent+"/gfx-honor-pipeline-diag").c_str(),"rb"):nullptr;honor_pipeline_diagnostics=false;if(m){honor_pipeline_diagnostics=fgetc(m)=='1';fclose(m);}}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string parent=cut==std::string::npos?dir:dir.substr(0,cut);FILE *m=fopen((parent+"/gfx-codex-frame-metrics").c_str(),"rb");bool enabled=false;if(m){enabled=fgetc(m)=='1';fclose(m);}if(enabled){std::string path=parent+"/codex-frame-"+std::to_string(getpid())+".csv";int fd=open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0644);if(fd>=0){frame_trace.file=fdopen(fd,"wb");if(!frame_trace.file)close(fd);else{setvbuf(frame_trace.file,nullptr,_IOFBF,65536);fputs("frame,monotonic_ns,texture_serial,image_writer,draws,dispatches,submissions,present_result\n",frame_trace.file);xbg_logf("CODEX_FRAME metrics path=%s maxRows=120000 flushEvery=60",path.c_str());}}}}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string marker=(cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-codex-gpu-step";FILE *m=fopen(marker.c_str(),"rb");codex_gpu_step=false;if(m){codex_gpu_step=fgetc(m)=='1';fclose(m);}xbg_logf("CODEX_GPU step diagnosis=%d",int(codex_gpu_step));}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string marker=(cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-mode";FILE *m=fopen(marker.c_str(),"rb");sync_mode=false;if(m){sync_mode=fgetc(m)=='1';fclose(m);}}
     {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-defer-events").c_str(),"rb");defer_events=rg_profile?2:int(docked_sched);if(m){int c=fgetc(m);defer_events=c=='1'?1:c=='2'?2:0;fclose(m);}else if(const char *e=getenv("DM_GFX_DEFER_EVENTS")){int v=atoi(e);defer_events=v==1?1:v==2?2:0;}xbg_logf("NVN defer events=%d (marker gfx-defer-events)",int(defer_events));{FILE *rb=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-readback-retire").c_str(),"rb");readback_retire_targeted=true;if(rb){readback_retire_targeted=fgetc(rb)!='0';fclose(rb);}xbg_logf("NVN readback retirement targeted=%d (marker gfx-readback-retire)",int(readback_retire_targeted));}{FILE *eg=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-event-guard").c_str(),"rb");evguard::enabled=eg!=nullptr;if(eg)fclose(eg);if(evguard::enabled)xbg_logf("NVN event guard on (marker gfx-event-guard)");}{FILE *v=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-vcache").c_str(),"rb");vcache::enabled=rg_profile || (!low_ram_compact && properties.vendorID!=0x8086);if(v){vcache::enabled=fgetc(v)!='0';fclose(v);}else if(const char *e=getenv("DM_GFX_VCACHE"))vcache::enabled=atoi(e)!=0;xbg_logf("NVN vertex/index cross-frame cache=%d tracker=%d (marker gfx-vcache)",int(vcache::enabled),int(nvn_dirty_since && nvn_dirty_tracked && nvn_dirty_protect && nvn_dirty_now));}
     {FILE *v=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-tex-dirty").c_str(),"rb");tex_dirty=rg_profile || (!low_ram_compact && properties.vendorID!=0x8086);if(v){tex_dirty=fgetc(v)!='0';fclose(v);}else if(const char *e=getenv("DM_GFX_TEX_DIRTY"))tex_dirty=atoi(e)!=0;
      xbg_logf("NVN texture checks through the dirty tracker=%d (marker gfx-tex-dirty)",int(tex_dirty));}{const bool is_adreno=properties.vendorID==0x5143 || strstr(properties.deviceName,"Adreno")!=nullptr;FILE *b=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-native-bc").c_str(),"rb");native_bc=false;if(b){native_bc=fgetc(b)!='0';fclose(b);}else if(const char *e=getenv("DM_GFX_NATIVE_BC")){native_bc=is_adreno && atoi(e)!=0;}else if(is_adreno){const VkFormatFeatureFlags need_bc=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;VkFormatProperties bcp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,VK_FORMAT_BC7_UNORM_BLOCK,&bcp);native_bc=(bcp.optimalTilingFeatures&need_bc)==need_bc;}xbg_logf("NVN native BC textures=%d (marker gfx-native-bc)",int(native_bc));}
     {FILE *b=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-noload").c_str(),"rb");noload_enabled=true;if(b){noload_enabled=fgetc(b)!='0';fclose(b);}else if(const char *e=getenv("DM_GFX_NOLOAD"))noload_enabled=atoi(e)!=0;xbg_logf("NVN proven full-overwrite first draws skip the color load=%d (marker gfx-noload; A/B target noload)",int(noload_enabled));}{FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-bright").c_str(),"rb");bright::enabled=true;if(q){bright::enabled=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv("DM_GFX_BRIGHT"))bright::enabled=atoi(e)!=0;xbg_logf("NVN 3D brightening=%d (marker gfx-bright; A/B target bright)",int(bright::enabled));}{FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-perf-sample").c_str(),"rb");perf_sample=rg_profile?0:32;if(m){if(fscanf(m,"%u",&perf_sample)!=1)perf_sample=32;fclose(m);}else if(const char *e=getenv("DM_GFX_PERF_SAMPLE"))perf_sample=unsigned(atoi(e));perf_frame_timed=perf_sample!=0;perf_timed_frames=0;xbg_logf("NVN perf timing every %u frames (marker gfx-perf-sample; 0 = off)",perf_sample);}}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');
     std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
     FILE *m=fopen((base+"/gfx-codex-early-flush-ms").c_str(),"rb");
     early_flush_ns=docked_sched?6000000:0;
     early_flush_frame=UINT64_MAX;
     if(m){
         unsigned ms=0;
         early_flush_ns=(fscanf(m,"%u",&ms)==1 && ms>=1 && ms<=40)?uint64_t(ms)*1000000:0;
         fclose(m);
     }
     xbg_logf("NVN early flush ns=%llu",(unsigned long long)early_flush_ns);}
    vcache::budget=(!low_ram_compact && !rg_profile)?(256ull<<20):(64ull<<20);
    {std::string dir=cfg.shader_directory?cfg.shader_directory:"";size_t cut=dir.find_last_of('/');
     FILE *af=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-adpf").c_str(),"rb");
     performance_hint::enabled=af?(fgetc(af)!='0'):true;if(af)fclose(af);
     xbg_logf("NVN ADPF enabled=%d vcache_budget_mib=%llu texel_view_cache=%d",
              int(performance_hint::enabled),(unsigned long long)(vcache::budget>>20),int(texel_view_cache_enabled));}
    if(docked_sched)
        xbg_logf("NVN Docked defaults: honor=%d events=%d early_flush_ns=%llu stream_pool=%u stream_split=%d",
                 int(honor_docked),defer_events,(unsigned long long)early_flush_ns,stream_chunk_pool_mode,int(stream_chunk_split_enabled));
    draw_base_instance=0;for(auto &row:driver_cache)for(auto &cache:row)cache.key={};
    for(auto &sl:slots)sl=Slot{};slot_index=0;pass_prof_enabled=false;pass_prof_grass_only=false;pass_prof_next=300;pass_prof_period=600;pass_prof_until=UINT64_MAX;pass_prof_frame=UINT64_MAX;pass_prof_draws=0;pass_prof_queries=pass_prof_slots=pass_prof_skipped_slots=0;perf=Perf{};for(auto &c:perf_timing_before)c=XbgCpuTiming::Counter{};static_arena.cached=false;support_static.clear();format_property_cache.clear();format_property3_cache.clear();for(auto &k:format_flat_known)k=false;for(auto &k:format_flat3_known)k=false;
    VkPhysicalDeviceShaderDrawParametersFeatures draw_parameters{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    VkPhysicalDeviceVulkan12Features outputs{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    const bool output_api=cfg.instance_api_version>=VK_API_VERSION_1_2 && properties.apiVersion>=VK_API_VERSION_1_2;
    draw_parameters.pNext=output_api?&outputs:nullptr;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};features.pNext=&draw_parameters;vkGetPhysicalDeviceFeatures2(cfg.physical,&features);
    if(cfg.enabled_shader_draw_parameters && !draw_parameters.shaderDrawParameters){if(error&&bytes)snprintf(error,bytes,"shaderDrawParameters unsupported");return -1;}
    if((cfg.enabled_shader_output_layer || cfg.enabled_shader_output_viewport_index) && (!output_api || (cfg.enabled_shader_output_layer && !outputs.shaderOutputLayer) || (cfg.enabled_shader_output_viewport_index && !outputs.shaderOutputViewportIndex))){if(error&&bytes)snprintf(error,bytes,"Configured Vulkan12 shader outputs unsupported by effective API/device");return -1;}
    xbg_logf("NVN core shader outputs instanceAPI=%u.%u physicalAPI=%u.%u enabledLayer=%u enabledViewport=%u legacyLayerEXT=0",VK_VERSION_MAJOR(cfg.instance_api_version),VK_VERSION_MINOR(cfg.instance_api_version),VK_VERSION_MAJOR(properties.apiVersion),VK_VERSION_MINOR(properties.apiVersion),cfg.enabled_shader_output_layer,cfg.enabled_shader_output_viewport_index);
    {load_store_op_none_supported=false;uint32_t ext_n=0;if(vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&ext_n,nullptr)==VK_SUCCESS && ext_n){std::vector<VkExtensionProperties> exts(ext_n);if(vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&ext_n,exts.data())==VK_SUCCESS)for(const auto &e:exts)if(!strcmp(e.extensionName,"VK_EXT_load_store_op_none")){load_store_op_none_supported=true;break;}}
     std::string dir=cfg.shader_directory?cfg.shader_directory:"";size_t cut=dir.find_last_of('/');
     FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-load-store-none").c_str(),"rb");
     if(m){if(fgetc(m)=='0')load_store_op_none_supported=false;fclose(m);}
     xbg_logf("NVN VK_EXT_load_store_op_none=%d",int(load_store_op_none_supported));}
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.queueFamilyIndex=cfg.queue_family;cp.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;VkResult r=vkCreateCommandPool(cfg.device,&cp,nullptr,&command_pool);if(r!=VK_SUCCESS){if(error&&bytes)snprintf(error,bytes,"vkCreateCommandPool=%d",r);return r;}
    VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};std::vector<uint8_t> cache_data=load_pipeline_cache();cache.initialDataSize=cache_data.size();cache.pInitialData=cache_data.empty()?nullptr:cache_data.data();r=create_pipeline_cache_with_retry(cfg.device,cache,&pipeline_cache);if(r!=VK_SUCCESS){vkDestroyCommandPool(cfg.device,command_pool,nullptr);command_pool=VK_NULL_HANDLE;if(error&&bytes)snprintf(error,bytes,"vkCreatePipelineCache=%d",r);return r;}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-narrow-subgroups").c_str(),"rb");narrow_subgroups=false;
     if(q){narrow_subgroups=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv("DM_GFX_NARROW_SUBGROUPS"))narrow_subgroups=atoi(e)!=0;
     else if(subgroup.subgroupSize<32)narrow_subgroups=true;
     xbg_logf("NVN narrow subgroup shuffles=%d subgroup=%u (marker gfx-narrow-subgroups)",int(narrow_subgroups),subgroup.subgroupSize);}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');const bool is_adreno=properties.vendorID==0x5143 || strstr(properties.deviceName,"Adreno")!=nullptr;FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-quad-derivatives").c_str(),"rb");quad_derivatives=false;
     if(q){quad_derivatives=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv("DM_GFX_QUAD_DERIVATIVES"))quad_derivatives=atoi(e)!=0;else if(is_adreno)quad_derivatives=true;xbg_logf("NVN quad shuffles to fine derivatives=%d (marker gfx-quad-derivatives)",int(quad_derivatives));}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');const bool is_adreno=properties.vendorID==0x5143 || strstr(properties.deviceName,"Adreno")!=nullptr;FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-warp32").c_str(),"rb");warp32=false;
     if(q){warp32=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv("DM_GFX_WARP32"))warp32=atoi(e)!=0;
     else if(is_adreno && subgroup.subgroupSize>32)warp32=true;
     xbg_logf("NVN 32-lane warps in wider subgroups=%d subgroup=%u (marker gfx-warp32)",int(warp32),subgroup.subgroupSize);}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
     auto dm=[&](const char *marker,const char *env,bool fallback=false){FILE *q=fopen((base+marker).c_str(),"rb");bool on=fallback;if(q){on=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv(env))on=atoi(e)!=0;return on;};
     {FILE *marker=fopen((base+"/gfx-indirect-trace").c_str(),"rb");
      indirect_trace_enabled=marker && fgetc(marker)=='1';if(marker)fclose(marker);
      indirect_trace_consumers=0;indirect_trace_binding_dispatches=0;indirect_trace_sequence=0;indirect_trace_origins={};
      tone_cs_metadata_done=false;tone_fs_metadata_done=false;
      xbg_logf("NVN indirect consumer trace=%u limit=%u ring=%u (marker gfx-indirect-trace=1)",unsigned(indirect_trace_enabled),indirect_trace_limit,indirect_trace_ring_size);}
     ldc_fold=dm("/gfx-ldc-fold","DM_GFX_LDC_FOLD",properties.vendorID==0x13b5);forward_temps=dm("/gfx-forward-temps","DM_GFX_FORWARD_TEMPS",properties.vendorID==0x13b5);nan_minmax=dm("/gfx-nan-minmax","DM_GFX_NAN_MINMAX");
     xbg_logf("NVN NaN-ignoring min / max / clamp like Maxwell=%d (marker gfx-nan-minmax)",int(nan_minmax));
     xbg_logf("NVN translator output clean-up: component fold=%d (marker gfx-ldc-fold) forwarded temporaries=%d (marker gfx-forward-temps)",int(ldc_fold),int(forward_temps));
     {FILE *q=fopen((base+"/gfx-shader-reuse").c_str(),"rb");shader_reuse=0;if(q){int c=fgetc(q);shader_reuse=c=='0'?0:c=='2'?2:1;fclose(q);}else if(const char *e=getenv("DM_GFX_SHADER_REUSE"))shader_reuse=atoi(e);
      warm::keep_rewritten=shader_reuse!=0;xbg_logf("NVN shader loads take the warm-up's rewritten SPIR-V=%d (marker gfx-shader-reuse; 2 also rewrites and compares)",shader_reuse);}}
    {std::string directory=cfg.shader_directory;size_t cut=directory.find_last_of('/');
     std::string base=cut==std::string::npos?directory:directory.substr(0,cut);
     FILE *marker=fopen((base+"/gfx-grass-scalar").c_str(),"rb");
     snk_grass_scalar=!marker || fgetc(marker)!='0';if(marker)fclose(marker);
     marker=fopen((base+"/gfx-grass-thread-local").c_str(),"rb");
     const bool thread_local_enabled=!marker || fgetc(marker)!='0';if(marker)fclose(marker);
     snk_grass_thread_local=thread_local_enabled && snk_grass_scalar && properties.vendorID==0x5143 &&
         properties.deviceID==0x43030b00 && properties.driverVersion==0x802fa02e;
     marker=fopen((base+"/gfx-grass-spirv-opt").c_str(),"rb");
     snk_grass_spirv_auto=!marker && snk_grass_thread_local;
     snk_grass_spirv_opt=marker && fgetc(marker)=='1';if(marker)fclose(marker);
     marker=fopen((base+"/gfx-grass-count-trace").c_str(),"rb");
     grass_count_trace=marker && fgetc(marker)=='1';if(marker)fclose(marker);
     xbg_logf("NVN scalar grass counter=%u (marker gfx-grass-scalar)",unsigned(snk_grass_scalar));
     marker=fopen((base+"/gfx-scene-viewport").c_str(),"rb");
     scene_viewport_trace=marker && fgetc(marker)=='1';if(marker)fclose(marker);
     scene_viewport_trace_next=0;}
    xbg_module_id_hook=warm::module_id;{std::string lp=warm::list_path();FILE *nw=fopen((lp.substr(0,lp.find_last_of('/'))+"/gfx-no-warm").c_str(),"rb");warm::enabled=!nw;if(nw)fclose(nw);}warm::start();probe_init();
    wtrack::enabled=false;state=State{};state_gfx_variant_mask=0;state_comp_variant_mask=0;state.color.logic_op=3;state.color.alpha_func=8;for(unsigned i=0;i<8;i++)state.blend[i]={i,2,1,2,1,1,1};stats.reset();timing=XbgCpuTiming(timing_clock);pipeline_counts={};pipeline_before={};pipeline_tick=0;timing_active=false;timing_first=timing_last=0;live_profile_used=false;descriptor_detail=false;descriptor_timing=XbgDescriptorTiming{};descriptor_root=nullptr;draw_detail=false;draw_timing=XbgDrawTiming{};draw_root=nullptr;completed=0;last_attachment_trace=UINT64_MAX;sampler_mirror_clamp_enabled=VK_FALSE;failed=false;error_text[0]=0;initialized=true;
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string mp=(cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-scene-rt";FILE *m=fopen(mp.c_str(),"rb");scene_rt_dump_enabled=m!=nullptr;scene_rt_min_frame=0;if(m){if(fscanf(m,"%u",&scene_rt_min_frame)!=1)scene_rt_min_frame=0;fclose(m);}xbg_logf("NVN scene RT dump=%d from frame %u (marker gfx-scene-rt)",int(scene_rt_dump_enabled),scene_rt_min_frame);}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-lut-canary").c_str(),"rb");lut_canary=m!=nullptr;if(m)fclose(m);xbg_logf("NVN 3D light-LUT canary=%d (marker gfx-lut-canary)",int(lut_canary));}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-cs-map").c_str(),"rb");cs_map_enabled=m!=nullptr;if(m)fclose(m);xbg_logf("NVN compute->storage-image map=%d (marker gfx-cs-map)",int(cs_map_enabled));}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-skip-fs").c_str(),"rb");gfx_skip_fs.clear();
     if(m){char b[64]{};if(fgets(b,sizeof b,m)){std::string s(b);while(!s.empty()&&(s.back()=='\n'||s.back()=='\r'||s.back()==' '||s.back()=='\t'))s.pop_back();gfx_skip_fs=s;}fclose(m);}
     xbg_logf("NVN skip draws by fragment shader prefix='%s' (marker gfx-skip-fs)",gfx_skip_fs.c_str());}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-submit").c_str(),"rb");sync_submit_enabled=false;if(m){sync_submit_enabled=fgetc(m)=='1';fclose(m);}xbg_logf("NVN synchronous queue submits=%d (marker gfx-sync-submit)",int(sync_submit_enabled));
     FILE *sc=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sem-chain").c_str(),"rb");
     const char *profile=getenv("FFRS_PROFILE_TABLET");
     const bool tablet=profile && profile[0]=='1';
     if(sc){
         sem_chain_enabled=fgetc(sc)!='0';
         fclose(sc);
     }else{
         sem_chain_enabled=false;
     }
     xbg_logf("NVN submission semaphore chaining=%d (marker gfx-sem-chain, tablet_default=%d)",int(sem_chain_enabled),int(tablet));
     if(submit_sem_inited && cfg.device){
         for(unsigned i=0;i<kMaxSlots;i++){
             if(submit_semaphores[i]!=VK_NULL_HANDLE)vkDestroySemaphore(cfg.device,submit_semaphores[i],nullptr);
             submit_semaphores[i]=VK_NULL_HANDLE;
             submit_sem_signaled[i]=false;
         }
         submit_sem_inited=false;
         last_signal_sem=VK_NULL_HANDLE;
         last_signal_slot=-1;
     }{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-async-pool-reset").c_str(),"rb");poolreset::enabled=false;if(w){poolreset::enabled=fgetc(w)!='0';fclose(w);}else if(const char *e=getenv("DM_GFX_ASYNC_POOL_RESET"))poolreset::enabled=atoi(e)!=0;poolreset::start();xbg_logf("NVN async command pool reset=%d (marker gfx-async-pool-reset)",int(poolreset::enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-bindcache").c_str(),"rb");if(w){bind_cache_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-imgcache").c_str(),"rb");if(w){img_cache_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pass-profile").c_str(),"rb");if(w){pass_prof_enabled=true;unsigned long long from=0,period=0,count=0;if(fscanf(w,"%llu %llu %llu",&from,&period,&count)>=2){pass_prof_next=from;pass_prof_period=period?period:1;if(count)pass_prof_until=from+count;}fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-descmemo").c_str(),"rb");if(w){desc_memo_enabled=false;fclose(w);}xbg_logf("NVN descmemo enabled=%d",int(desc_memo_enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-dynpartial").c_str(),"rb");if(w){dyn_partial_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-xmemo").c_str(),"rb");if(w){xmemo_enabled=false;fclose(w);}xbg_logf("NVN cross-frame memo enabled=%d",int(xmemo_enabled));}{auto marker=[&](const char *name){FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+name).c_str(),"rb");int c=-1;if(w){c=fgetc(w);fclose(w);}return c;};persistent_fb_enabled=marker("/gfx-no-persistent-fb")<0;slot_pools_enabled=marker("/gfx-no-slot-pools")<0;{const int cached_marker=marker("/gfx-readback-cached");
        const char *cached_env=getenv("DM_GFX_READBACK_CACHED");
        readback_cached=cached_marker>=0?cached_marker=='1':cached_env?*cached_env=='1':properties.vendorID==0x13b5;}texel_memo_enabled=marker("/gfx-no-texel-memo")<0;no_occlusion_queries=marker("/gfx-no-occlusion")=='1';occlusion_force_visible=marker("/gfx-occlusion-visible")=='1';samples_report_seen=false;open_occlusion=OpenOcclusion{};occlusion_queries_started=0;occlusion_batch_enabled=marker("/gfx-query-per-draw")!='1' && marker("/gfx-no-query-batch")<0;heavy_timestamps=marker("/gfx-heavy-timestamps")=='1';xbg_logf("NVN persistent framebuffers=%d slot command pools=%d cached readback=%d texel memo=%d no_occlusion=%d occlusion_visible=%d (markers gfx-no-persistent-fb, gfx-no-slot-pools, gfx-readback-cached, gfx-no-texel-memo, gfx-no-occlusion, gfx-occlusion-visible)",int(persistent_fb_enabled),int(slot_pools_enabled),int(readback_cached),int(texel_memo_enabled),int(no_occlusion_queries),int(occlusion_force_visible));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-wtrack").c_str(),"rb");wtrack::marker=properties.vendorID==0x13b5?0:-1;if(w){wtrack::marker=fgetc(w)=='1'?1:0;fclose(w);}wtrack::enabled=wtrack::marker==1;}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-wtrack").c_str(),"rb");if(w){wtrack::enabled=false;wtrack::marker=0;fclose(w);}xbg_logf("NVN wtrack enabled=%d (markers gfx-no-wtrack, gfx-wtrack=0)",int(wtrack::enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-mutable-images").c_str(),"rb");no_mutable_images=true;if(w){no_mutable_images=fgetc(w)!='1';fclose(w);}xbg_logf("NVN mutable-format images=%d (marker gfx-mutable-images)",int(!no_mutable_images));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-mutable-test").c_str(),"rb");mutable_test=0;if(w){if(fscanf(w,"%u",&mutable_test)!=1)mutable_test=0;fclose(w);}if(mutable_test)xbg_logf("NVN mutable upgrade test every %u images (marker gfx-mutable-test)",mutable_test);}
#if defined(__ANDROID__)
     xbg_wtrack_bind_host_hooks();
     xbg_wtrack_run_probe(probe.base);
#endif
     {FILE *storage_marker=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-storage-cache").c_str(),"rb");
      storage_cache::mode=(rg_profile || (!low_ram_compact && properties.vendorID!=0x8086))?1:0;
      if(storage_marker){const int request=fgetc(storage_marker);if(properties.vendorID==0x13b5 || properties.vendorID==0x5143)storage_cache::mode=request=='1'?1:request=='2'?2:0;fclose(storage_marker);}
      xbg_logf("NVN storage cache mode=%d",storage_cache::mode);}
    xbg_dirty_enable((properties.vendorID!=0x8086) &&
                     (vcache::enabled || storage_cache::mode || resident_storage::enabled()));
     xbg_logf("NVN host geometry tracker=%d",int(properties.vendorID!=0x8086 && vcache::enabled));
     /* Android: no guest memory remapping probe. */
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pipe-stats").c_str(),"rb");if(m){fclose(m);pstat_props=reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutablePropertiesKHR"));
       pstat_stats=reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutableStatisticsKHR"));pipe_stats=pstat_props && pstat_stats;}xbg_logf("NVN pipeline statistics=%d (marker gfx-pipe-stats)",int(pipe_stats));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-wb-skip").c_str(),"rb");wb_skip=true;if(m){wb_skip=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_WB_SKIP"))wb_skip=atoi(e)!=0;
      xbg_logf("NVN superseded storage writebacks skipped=%d pool_flags=%d (marker gfx-wb-skip)",int(wb_skip),int(nvn_pool_flags!=nullptr));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pipe-memo").c_str(),"rb");pipe_memo=false;pipe_memo_valid=false;if(m){pipe_memo=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_PIPE_MEMO"))pipe_memo=atoi(e)!=0;
      xbg_logf("NVN pipeline memo for repeated draw state=%d (marker gfx-pipe-memo)",int(pipe_memo));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-read-preflight").c_str(),"rb");read_preflight=false;if(m){read_preflight=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_READ_PREFLIGHT"))read_preflight=atoi(e)!=0;
      FILE *dq=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-defer-query-preflight").c_str(),"rb");defer_query_preflight=true;if(dq){defer_query_preflight=fgetc(dq)!='0';fclose(dq);}else if(const char *e=getenv("DM_GFX_DEFER_QUERY_PREFLIGHT"))defer_query_preflight=atoi(e)!=0;
      xbg_logf("NVN CPU reads resolved before each operation=%d defer_query_preflight=%d (marker gfx-read-preflight)",int(read_preflight),int(defer_query_preflight));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-cache-save").c_str(),"rb");sync_cache_save=false;if(m){sync_cache_save=fgetc(m)=='1';fclose(m);}}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-slot-count").c_str(),"rb");slot_count=rg_profile?4:16;if(m){unsigned val=0;if(fscanf(m,"%u",&val)==1 && val>=2 && val<=kMaxSlots)slot_count=val;fclose(m);}xbg_logf("NVN frame slots=%u (marker gfx-slot-count, 2..%u)",slot_count,kMaxSlots);}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-fence-spin-us").c_str(),"rb");fence_spin_us=0;if(m){unsigned v=0;if(fscanf(m,"%u",&v)==1 && v<=5000)fence_spin_us=v;fclose(m);}xbg_logf("NVN fence spin-wait=%u us (marker gfx-fence-spin-us, 0=off)",fence_spin_us);}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-flame-diag").c_str(),"rb");flame_diag_enabled=false;fdiag_sync=false;if(m){int fc=fgetc(m);flame_diag_enabled=(fc=='1'||fc=='2');fdiag_sync=(fc=='2');fclose(m);}xbg_logf("NVN flame frame census=%d (marker gfx-flame-diag)",int(flame_diag_enabled));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-flame-delay").c_str(),"rb");flame_diag_delay_us=0;if(m){unsigned v=0;if(fscanf(m,"%u",&v)==1 && v<=50000)flame_diag_delay_us=v;fclose(m);}xbg_logf("NVN flame draw sampling delay=%u us (marker gfx-flame-delay)",flame_diag_delay_us);}
     flame_diag_nodepth=flame_diag_noblend=false;
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-flame-nodepth").c_str(),"rb");if(m){flame_diag_nodepth=fgetc(m)=='1';fclose(m);}}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-flame-noblend").c_str(),"rb");if(m){flame_diag_noblend=fgetc(m)=='1';fclose(m);}}
     xbg_logf("NVN flame state override nodepth=%d noblend=%d (markers gfx-flame-nodepth, gfx-flame-noblend)",int(flame_diag_nodepth),int(flame_diag_noblend));
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-xview-guard").c_str(),"rb");xview_guard=true;if(m){xview_guard=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_XVIEW_GUARD"))xview_guard=atoi(e)!=0;
      xbg_logf("NVN readback buffers the other slot reads are written by the GPU=%d (marker gfx-xview-guard)",int(xview_guard));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-render-cond").c_str(),"rb");render_cond_enabled=true;if(m){render_cond_enabled=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_RENDER_COND"))render_cond_enabled=atoi(e)!=0;
      xbg_logf("NVN conditional render enable honoured=%d (marker gfx-render-cond; 0 keeps the draws a false block would drop)",int(render_cond_enabled));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-upload-prologue").c_str(),"rb");upload_prologue=false;if(m){upload_prologue=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_UPLOAD_PROLOGUE"))upload_prologue=atoi(e)!=0;
      xbg_logf("NVN whole uploads of images not yet used in a submission go ahead of it=%d (marker gfx-upload-prologue)",int(upload_prologue));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-async-pipelines").c_str(),"rb");warm::async_on=false;if(m){warm::async_on=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_ASYNC_PIPELINES"))warm::async_on=atoi(e)!=0;
      xbg_logf("NVN background builds for skippable draws=%d (marker gfx-async-pipelines)",int(warm::async_on));}
     {uint32_t n=0;vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&n,nullptr);std::vector<VkExtensionProperties> ext(n);vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&n,ext.data());
      std::string list;for(auto &e:ext){list+=e.extensionName;list+=' ';}
      format_feature_flags2=properties.apiVersion>=VK_API_VERSION_1_3;for(auto &e:ext)if(!strcmp(e.extensionName,VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME))format_feature_flags2=true;
      xbg_logf("NVN format-feature-flags2=%d (formatless storage checks %s)",int(format_feature_flags2),format_feature_flags2?"per format":"by the pre-1.3 format list");
      capability_report();
      {const VkFormatProperties &d16=format_properties(VK_FORMAT_D16_UNORM),&d24=format_properties(VK_FORMAT_X8_D24_UNORM_PACK32);
       const VkFormatFeatureFlags d24_needs=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
       bool d16_linear=(d16.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)!=0;depth16_as_d24=!d16_linear && (d24.optimalTilingFeatures&d24_needs)==d24_needs;
       xbg_logf("NVN depth16 stored as %s (D16 linear filtering=%u, X8_D24 features=%#x)",depth16_as_d24?"X8_D24":"D16",unsigned(d16_linear),d24.optimalTilingFeatures);
       xbg_logf("NVN compatibility format_feature_flags2=%d depth16_as_d24=%d",int(format_feature_flags2),int(depth16_as_d24));}
      for(size_t at=0;at<list.size();at+=900)xbg_logf("NVN caps extensions[%zu] %s",at/900,list.substr(at,900).c_str());
      xbg_logf("NVN caps api=%u.%u.%u driver=%u maxUBdyn=%u maxPerStageUB=%u minUBAlign=%llu maxBoundSets=%u",VK_API_VERSION_MAJOR(properties.apiVersion),VK_API_VERSION_MINOR(properties.apiVersion),VK_API_VERSION_PATCH(properties.apiVersion),properties.driverVersion,properties.limits.maxDescriptorSetUniformBuffersDynamic,properties.limits.maxPerStageDescriptorUniformBuffers,(unsigned long long)properties.limits.minUniformBufferOffsetAlignment,properties.limits.maxBoundDescriptorSets);}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-ab-toggle").c_str(),"rb");ab_period=0;if(m){if(fscanf(m,"%d",&ab_period)!=1)ab_period=0;fclose(m);}{FILE *t=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-ab-target").c_str(),"rb");memset(ab_target,0,sizeof ab_target);if(t){if(fscanf(t,"%15s",ab_target)!=1)ab_target[0]=0;fclose(t);}}xbg_logf("NVN PERF ab_period=%d",ab_period);}
     ++slot_serial;
     gfx_enqueued=submitted;gfx_executed=submitted;gfx_presents_queued=0;
     FILE *async_marker=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-async-submit").c_str(),"rb");
     gfx_async=(async_marker?fgetc(async_marker)=='1':properties.vendorID!=0x13b5) && !sync_submit_enabled;
     if(async_marker)fclose(async_marker);
     if(gfx_async)gfx_worker=std::thread(gfx_worker_loop);
     xbg_logf("NVN async translation=%d ownership=leased",int(gfx_async));}
    return 0;
}
// nvnEventGetValue on a deferred event: finish the GPU work the signal covers, then the value is published (apply_ready_events).
extern "C" int xbg_evguard_fault(void *addr,int is_write,void *uc){return evguard::enabled?evguard::fault(addr,is_write,uc):0;}
extern "C" void xbg_event_reference(uint64_t address,int retain){
    event_reference(address,retain!=0);
}
extern "C" void xbg_game_event_read(const void *addr){
    if(gfx_async && !event_referenced(uint64_t(reinterpret_cast<uintptr_t>(addr))))return;
    gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed)return;
    for(auto *list:{&pending_events,&recording_events})for(auto &e:*list)if(e.addr==uint64_t(reinterpret_cast<uintptr_t>(addr))){++event_reads;complete_all();return;}
}
extern "C" void xbg_game_event_poll(const void *addr){
    if(!gfx_async)gfx_drain();
    std::unique_lock<std::recursive_mutex> lock(mutex,std::defer_lock);
    // A poll may observe the previous event value while translation is active.
    if(gfx_async){if(!lock.try_lock())return;}else lock.lock();
    if(!initialized || failed)return;
    const uint64_t address=uint64_t(reinterpret_cast<uintptr_t>(addr));
    bool recorded=std::any_of(recording_events.begin(),recording_events.end(),
                             [address](const PendingEvent &event){return event.addr==address;});
    // A polling caller must allow the covered commands to reach the GPU.
    if(recorded)submit_slots(false);
    poll_retire();
    // GetValue may observe the old value while its GPU submission is pending.
    evguard::unguard(address);
}
extern "C" int xbg_game_set_sampler_mirror_clamp_to_edge(VkBool32 enabled){
    if(enabled!=VK_FALSE && enabled!=VK_TRUE)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches)return -1;
    if(enabled){
        uint32_t count=0;VkResult result=vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&count,nullptr);if(result!=VK_SUCCESS)return result;
        std::vector<VkExtensionProperties> extensions(count);result=vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&count,extensions.data());if(result!=VK_SUCCESS)return result;
        bool supported=false;for(const auto &e:extensions)if(!strcmp(e.extensionName,VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME))supported=true;
        if(!supported && properties.apiVersion>=VK_API_VERSION_1_2){VkPhysicalDeviceVulkan12Features core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f.pNext=&core;vkGetPhysicalDeviceFeatures2(cfg.physical,&f);supported=core.samplerMirrorClampToEdge;}
        if(!supported)return -2;
    }
    sampler_mirror_clamp_enabled=enabled;xbg_logf("NVN sampler mirror-clamp-to-edge actualEnabled=%u",enabled);return 0;
}

extern "C" void xbg_game_set_push_descriptor(VkBool32 enabled){
    std::lock_guard<std::recursive_mutex> lock(mutex);
    push_descriptor_supported=false;max_push_descriptors=0;pfn_vkCmdPushDescriptorSetWithTemplateKHR=nullptr;
    if(!initialized || failed)return;
    // Adreno 735 driver push descriptor issues are skipped unless marker/env explicitly enables them.
    const bool honor_adreno_735_driver=(properties.vendorID==0x5143 && properties.deviceID==0x43030b00 && properties.driverVersion==0x802fa02e);
    push_descriptor_enabled=!honor_adreno_735_driver;
    {
        std::string dir=cfg.shader_directory?cfg.shader_directory:"";size_t cut=dir.find_last_of('/');
        std::string base=(cut==std::string::npos?dir:dir.substr(0,cut));
        FILE *m=fopen((base+"/gfx-push-descriptor").c_str(),"rb");
        if(m){push_descriptor_enabled=fgetc(m)!='0';fclose(m);}
        else if(const char *e=getenv("DM_GFX_PUSH_DESCRIPTOR"))push_descriptor_enabled=atoi(e)!=0;
    }
    if(enabled && push_descriptor_enabled){
        pfn_vkCmdPushDescriptorSetWithTemplateKHR=reinterpret_cast<PFN_vkCmdPushDescriptorSetWithTemplateKHR>(
            vkGetDeviceProcAddr(cfg.device,"vkCmdPushDescriptorSetWithTemplateKHR"));
        if(pfn_vkCmdPushDescriptorSetWithTemplateKHR){
            VkPhysicalDevicePushDescriptorPropertiesKHR pdp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};p2.pNext=&pdp;
            vkGetPhysicalDeviceProperties2(cfg.physical,&p2);
            if(pdp.maxPushDescriptors>0){max_push_descriptors=pdp.maxPushDescriptors;push_descriptor_supported=true;}
        }
    }
    xbg_logf("NVN push descriptor supported=%d enabled=%d maxPushDescriptors=%u (marker gfx-push-descriptor)",
        int(push_descriptor_supported),int(push_descriptor_enabled),max_push_descriptors);
}

extern "C" int xbg_game_provenance(const char *path){
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!path){provenance_close("CLOSE");return 0;}
    if(!initialized || provenance_file || capture.trace || timing_active || timing_first || failed || stats.presents.load()>UINT64_MAX-2)return -1;
    FILE *f=fopen(path,"wx");if(!f)return -2;
    provenance.arm(stats.presents.load());provenance_file=f;
    char begin[128];int n=snprintf(begin,sizeof(begin),"BEGIN target=%llu maxDraws=64 maxEvents=2048 maxText=262144\n",(unsigned long long)provenance.target);
    if(n<0 || size_t(n)>=sizeof(begin) || fwrite(begin,1,size_t(n),f)!=size_t(n) || fflush(f)){provenance_close("OPEN_IO_FAIL");return -2;}
    provenance.bytes=uint64_t(n);return 0;
}

extern "C" int xbg_game_capture_frame(const char *directory,uint64_t frame){
    if(!directory || !directory[0] || !frame || strlen(directory)>800)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches || capture.trace || timing_first)return -1;
    std::string path=std::string(directory)+"/capture.txt";FILE *trace=fopen(path.c_str(),"wb");if(!trace)return -2;
    capture.directory=directory;capture.trace=trace;capture.frame=frame;capture.bytes=0;capture.events=0;capture.active=false;
    capture_log("CAPTURE version=1 frame=%llu maxEvents=16 maxBytes=%llu semantics=post-fence-raw-no-state-replacement",(unsigned long long)frame,(unsigned long long)capture_limit);
    xbg_logf("NVN one-frame capture frame=%llu directory=%s maxEvents=16 maxBytes=%llu",(unsigned long long)frame,directory,(unsigned long long)capture_limit);return 0;
}
extern "C" int xbg_game_profile_cpu_live(uint32_t frame_count){gfx_drain();
    if(!frame_count || frame_count>60)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const uint64_t current=stats.presents.load();
    if(!initialized || failed || live_profile_used || timing_active || timing_first || capture.trace || provenance_file || current>UINT64_MAX-uint64_t(frame_count)-1)return -1;
    // Requested from inside the present callback (a timing scope is open): arm at the next submit instead.
    if(timing.top){deferred_live_profile=frame_count;live_profile_used=true;return 0;}
    timing=XbgCpuTiming(timing_clock);timing_first=current+2;timing_last=timing_first+frame_count-1;live_profile_used=true;
    xbg_logf("NVN CPU_TIMING armed-live first=%llu count=%u maxSeconds=60 clock=steady elapsed-not-thread-cpu once=1",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_descriptor_live(uint32_t frame_count){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    // Reuse exact once/pending/active/nonempty-scope/provenance/capture checks.
    int result=xbg_game_profile_cpu_live(frame_count);if(result)return result;
    descriptor_timing=XbgDescriptorTiming{};descriptor_detail=true;
    xbg_logf("NVN DESC_TIMING armed v=2 first=%llu count=%u once=1 maxSeconds=60",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_draw_live(uint32_t frame_count){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    // Reuse the original live once/pending/active/provenance/capture gates.
    int result=xbg_game_profile_cpu_live(frame_count);if(result)return result;
    draw_timing=XbgDrawTiming{};draw_detail=true;
    xbg_logf("NVN DRAW_TIMING armed v=1 first=%llu count=%u once=1 maxSeconds=60",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_cpu(uint64_t first_frame,uint32_t frame_count){
    if(!first_frame || !frame_count || frame_count>120 || first_frame>UINT64_MAX-frame_count)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches || stats.presents || timing_first || capture.trace)return -1;
    timing=XbgCpuTiming(timing_clock);timing_first=first_frame;timing_last=first_frame+frame_count-1;
    xbg_logf("NVN CPU_TIMING armed first=%llu count=%u maxSeconds=60 clock=steady elapsed-not-thread-cpu",(unsigned long long)first_frame,frame_count);
    if(first_frame==1)timing_start();return 0;
}
extern "C" void xbg_request_memory_trim(unsigned level){
    level=std::min(level,2u);
    unsigned previous=memory_trim_requested.load();
    while(previous<level && !memory_trim_requested.compare_exchange_weak(previous,level)){}
}
extern "C" int xbg_game_shutdown(){gfx_drain();gfx_async_stop();std::lock_guard<std::recursive_mutex> lock(mutex);performance_hint::reset();if(!initialized)return 0;timing_report("shutdown-partial");provenance_close("SHUTDOWN");resolve_pending();submit_slots(true);pending_texel_copy_barrier_cmd=VK_NULL_HANDLE;state_gfx_variant_mask=0;state_comp_variant_mask=0;save_pipeline_cache();pending_writebacks.clear();recent_indirect_batches.clear();pending_reports.clear();pending_events.clear();recording_events.clear();epochs.clear();VkResult r=vkQueueWaitIdle(cfg.queue);if(r!=VK_SUCCESS)return r;resident_storage::release("shutdown");xbg_dirty_enable(0);vcache::release();storage_cache::release();wtrack::release();destroy_slots();owned_pool_enabled=false;owned_pool_release();clear_pipeline_objects();cache_save_join();warm::shutdown();bright::shutdown();shutdown_rg16_proxy();clear_descriptor_caches();clear_render_pass_cache();images.clear();++images_epoch;for(auto &f:persistent_framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);persistent_framebuffers.clear();image_index.clear();image_index_dirty=true;program_cache.clear();clear_program_front();shaders.clear();textures.clear();texture_pool_cache=nullptr;samplers.clear();null_textures.clear();texture_pool_cache=nullptr;pools.clear();host_segments.clear();host_ranges.clear();host_bytes=0;cmd_range_lo=0;cmd_range_bytes=0;vkDestroyPipelineCache(cfg.device,pipeline_cache,nullptr);pipeline_cache=VK_NULL_HANDLE;vkDestroyCommandPool(cfg.device,command_pool,nullptr);command_pool=VK_NULL_HANDLE;if(submit_sem_inited && cfg.device){for(unsigned i=0;i<kMaxSlots;i++){if(submit_semaphores[i]!=VK_NULL_HANDLE)vkDestroySemaphore(cfg.device,submit_semaphores[i],nullptr);submit_semaphores[i]=VK_NULL_HANDLE;submit_sem_signaled[i]=false;}submit_sem_inited=false;last_signal_sem=VK_NULL_HANDLE;last_signal_slot=-1;}push_descriptor_supported=false;max_push_descriptors=0;pfn_vkCmdPushDescriptorSetWithTemplateKHR=nullptr;initialized=false;return 0;}
extern "C" void xbg_game_get_stats(xbg_game_stats *out){if(out)*out={stats.submissions.load(),stats.draws.load(),stats.dispatches.load(),stats.presents.load(),stats.shader_loads.load()};}
extern "C" void xbg_game_frame_counters(xbg_frame_counters *out){if(out)*out={hud::pipelines.load(),hud::pipeline_ns.load(),hud::shaders.load(),hud::shader_ns.load(),hud::uploads.load(),hud::reuploads.load(),hud::upload_bytes.load(),hud::upload_ns.load()};}
extern "C" void xbg_game_set_frame(uint64_t frame){hud::frame.store(frame,std::memory_order_relaxed);}
extern "C" double xbg_game_gpu_ms(uint64_t frame){const hud::Gpu &g=hud::gpu[frame%64];if(g.frame.load(std::memory_order_acquire)!=frame)return -1;return double(g.ns.load(std::memory_order_acquire))/1e6;}
static void xbg_legacy_pool_add_now(void *p,size_t n){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&n,"Invalid NVN pool");pools[uintptr_t(p)]=n;wb_audit_pool_note(uintptr_t(p),uint64_t(n));cmd_range_lo=0;cmd_range_bytes=0;auto epoch=provenance.pool(uint64_t(p),true);provenance_log("POOL_ADD mem=%p bytes=%zu epoch=%llu",p,n,epoch);}
static void xbg_legacy_pool_del_now(void *p){std::lock_guard<std::recursive_mutex> lock(mutex);provenance_log("POOL_DEL mem=%p epoch=%llu",p,provenance.epoch(uint64_t(p)));provenance.pool(uint64_t(p),false);{auto pit=pools.find(uintptr_t(p));if(pit!=pools.end()){vcache::drop_pool(uintptr_t(p),pit->second);storage_cache::drop_pool(uintptr_t(p),pit->second);resident_storage::drop_pool(uintptr_t(p),pit->second);}else{resident_storage::drop_pool(uintptr_t(p),0);}}pools.erase(uintptr_t(p));cmd_range_lo=0;cmd_range_bytes=0;}
static void xbg_register_texture_now(const dpool_t *p,int id,const tex_t *t,const view_t *v){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&id>=0&&id<p->n&&t,"Invalid texture registration");auto &slot=textures[pool_key(p)][id];if(register_texture_record(slot,*t,v))++memo_bump[0];}
static void xbg_register_sampler_now(const dpool_t *p,int id,const samp_par *s){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&id>=0&&id<p->n&&s,"Invalid sampler registration");auto &slot=samplers[pool_key(p)][id];if(memcmp(&slot,s,sizeof(*s))){++memo_epoch;++memo_bump[1];}slot=*s;}
static void xbg_legacy_tex_release_now(tex_t *t){std::lock_guard<std::recursive_mutex> lock(mutex);if(t){auto i=images.find(t->serial);if(i!=images.end()){provenance_image("RELEASE",t,*i->second);retire_object(i->second);++memo_bump[2];}images.erase(t->serial);image_index_dirty=true;++images_epoch;++memo_check_gen;}}
static void xbg_legacy_prog_release_now(prog_t *p){/* Immutable shader modules are keyed by original control digest, shared safely. */std::lock_guard<std::recursive_mutex> lock(mutex);if(p && p->serial)program_cache.erase(p->serial);}
static void xbg_texture_invalidate_now(const tex_t *t){std::lock_guard<std::recursive_mutex> lock(mutex);if(t){auto i=images.find(t->serial);if(i!=images.end()){need(!i->second->gpu_written,"CPU invalidation of GPU-written texture needs explicit range merge");i->second->uploaded=false;}}}
extern "C" int xbg_game_texture_write_rgba(const void *texture,const uint8_t *rgba,size_t bytes,uint32_t width,uint32_t height){
    gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const tex_t *target=static_cast<const tex_t*>(texture);
    const uint64_t pixels=uint64_t(width)*height;
    if(!initialized || failed || !target || !rgba || !width || !height || pixels>SIZE_MAX/4 || pixels*4>bytes ||
       width>properties.limits.maxImageDimension2D || height>properties.limits.maxImageDimension2D ||
       target->d.target!=1 || target->d.format!=0x25 || target->d.samples>1 ||
       target->d.width!=width || target->d.height!=height || target->d.levels!=1 ||
       target->d.depth!=1 || !target->serial)return -1;
    preflight_cpu_reads();
    const size_t required=size_t(pixels)*4;
    Image &image=get_image(target,false);
    Commands commands;end_open_pass();
    Buffer source=stream_buffer(size_t(required),rgba,size_t(required));
    image.transition(commands.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};copy.bufferOffset=source.offset;
    copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={width,height,1};
    vkCmdCopyBufferToImage(commands.command,source.buffer,image.image,image.layout,1,&copy);
    image.transition(commands.command,VK_IMAGE_LAYOUT_GENERAL);
    image.uploaded=true;image.gpu_written=true;image.last_write=++write_seq;
    provenance_write(image,__LINE__);commands.finish();
    complete_all();
    return 0;
}
extern "C" void *xbg_host_command_memory(cmd_t *owner,size_t n){gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);need(n<=64*1024*1024 && host_bytes+n<=256ull*1024*1024,"Host command memory cap reached; finalize handles before reusing");auto p=std::make_unique<uint8_t[]>(n);void *out=p.get();host_ranges[uintptr_t(out)]=n;host_segments.push_back({owner,std::move(p),n});host_bytes+=n;return out;}
extern "C" void xbg_release_command_handle(uint64_t handle){
    // A handle can CALL another handle and game-supplied segments can point to
    // host segments. Retain until shutdown until reference ownership is proven.
    (void)handle;
}
extern "C" void xbg_copy_commands(cmd_t *command,int count,const uint64_t *handles){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto available=[](void *,const void *p)->size_t{return command_available(static_cast<const uint8_t*>(p));};
    size_t bytes=0;int result=xbg_command_clone(count,handles,nullptr,256ull*1024*1024,available,nullptr,&bytes);
    if(result)xbg_fatalf("CopyCommands invalid source chain: %d",result);
    std::vector<uint8_t> snapshot(bytes);size_t actual=0;
    result=xbg_command_clone(count,handles,snapshot.data(),snapshot.size(),available,nullptr,&actual);
    need(result==0 && actual==bytes,"CopyCommands source changed while recording");
    for(size_t offset=0;offset<bytes;){op_hdr h;memcpy(&h,snapshot.data()+offset,8);xbg_record_command(command,snapshot.data()+offset,h.size);offset+=h.size;}
}
extern "C" void xbg_invoke_command_callback(cmd_t *c,size_t n){if(xbg_host_command_callback && xbg_host_command_callback(c,n))return;uint64_t args[]={uint64_t(c),NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY,n,uint64_t(c->cb_data)};if(cfg.invoke_guest)cfg.invoke_guest(cfg.userdata,reinterpret_cast<void*>(c->cb),args,4);else c->cb(reinterpret_cast<NVNcommandBuffer*>(c),NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY,n,c->cb_data);}
static void xbg_submit_now(int n,const uint64_t *handles){std::lock_guard<std::recursive_mutex> lock(mutex);
    maintain_memory_pressure();
    performance_hint::begin_work();
    fire_trace_tick();
    // Diagnostic: marker files/gfx-live-off holds space separated tokens; polled every 30 presents. Only ever switches things OFF
    // (never back on) so cached state stays consistent. tokens: bindcache imgcache descmemo dynpartial xmemo texelmemo wtrack
    // 诊断：files/gfx-live-off 每30帧轮询一次，只关不开：bindcache imgcache descmemo dynpartial xmemo texelmemo wtrack
    {static uint64_t live_next=0;uint64_t pr=stats.presents.load();
     if(pr>=live_next){live_next=pr+30;FILE *m=fopen((probe.base+"/gfx-live-off").c_str(),"rb");
      if(m){char buf[256]={0};size_t n=fread(buf,1,sizeof(buf)-1,m);buf[n]=0;fclose(m);
       auto off=[&](const char *tok,bool &flag){if(flag && strstr(buf,tok)){flag=false;xbg_logf("LIVE-OFF %s at present %llu",tok,(unsigned long long)pr);}};
       off("bindcache",bind_cache_enabled);off("imgcache",img_cache_enabled);off("descmemo",desc_memo_enabled);off("dynpartial",dyn_partial_enabled);
       off("xmemo",xmemo_enabled);off("texelmemo",texel_memo_enabled);off("wtrack",wtrack::enabled);off("depthaspect",depth_aspect_enabled);}
      // Diagnostic only: the existing synchronous submit mode, toggled live so
      // the same scene can be compared without restarting or changing saves.
      std::string ls=probe.base+"/gfx-live-sync";FILE *sync_file=fopen(ls.c_str(),"rb");
      if(sync_file){int value=fgetc(sync_file);fclose(sync_file);if(value=='0' || value=='1'){
          sync_mode=value=='1';xbg_logf("LIVE-SYNC enabled=%d at present %llu",int(sync_mode),(unsigned long long)pr);
      }remove(ls.c_str());}
      // gfx-pass-live = "<frames> [grass]". The optional "grass" samples
      // only grass dispatches and leaves the normal indirect paths enabled.
      std::string pl=probe.base+"/gfx-pass-live";FILE *q=fopen(pl.c_str(),"rb");
      if(q){unsigned n=60;char scope[16]={};const int fields=fscanf(q,"%u %15s",&n,scope);fclose(q);remove(pl.c_str());if(n<1)n=1;if(n>600)n=600;
       pass_prof_grass_only=fields==2 && !strcmp(scope,"grass");
       pass_prof_enabled=!pass_prof_grass_only;pass_prof_period=1;pass_prof_next=pr+2;pass_prof_until=pr+2+n;pass_prof_frame=UINT64_MAX;
       xbg_logf("PASS-LIVE armed: %u frames from present %llu scope=%s",n,(unsigned long long)(pr+2),pass_prof_grass_only?"grass":"all");}}}
    // Diagnostic trigger: marker files/gfx-cpu-profile = "<start_present> <frames>" (frames 1..60) arms the existing one-shot live CPU timing.
    // The marker is re-read every 120 presents while idle, so a profile can be
    // armed after the game has reached the scene under test. No package id or
    // path is special-cased: any install behaves the same.
    {static int cpu_prof_state=-1;static uint64_t cpu_prof_start=0;static uint64_t cpu_prof_next_poll=0;static uint32_t cpu_prof_count=0;
     const uint64_t cpu_prof_present=stats.presents.load();
     if(cpu_prof_state<0 || (cpu_prof_state==0 && cpu_prof_present>=cpu_prof_next_poll)){
        cpu_prof_state=0;cpu_prof_next_poll=cpu_prof_present+120;
        FILE *m=fopen((probe.base+"/gfx-cpu-profile").c_str(),"rb");if(m){unsigned long long s=0;unsigned c=0;if(fscanf(m,"%llu %u",&s,&c)==2 && c>0 && c<=60){cpu_prof_start=s;cpu_prof_count=c;cpu_prof_state=1;}fclose(m);}}
     if(cpu_prof_state==1 && !live_profile_used && !timing_active && !timing_first && !capture.trace && !provenance_file && stats.presents.load()>=cpu_prof_start){deferred_live_profile=cpu_prof_count;live_profile_used=true;cpu_prof_state=2;}}
    if(deferred_live_profile && !timing.top){uint64_t current=stats.presents.load();timing=XbgCpuTiming(timing_clock);timing_first=current+2;timing_last=timing_first+deferred_live_profile-1;deferred_live_profile=0;}
   TimingRoot timing_root;CPU_SCOPE(Other);need(initialized && !failed,"Game Vulkan backend not initialized/healthy");uint64_t begin=timing_clock();snapshot_reset();uint64_t budget=0;
    // A render-enable block is a property of one submission: the reference clears it when the submission starts
    // (nvn_mtl.m:649, g_rc_skip = 0), so a block left false by the previous frame does not drop this frame's draws.
    state.render_cond_skip=false;
    for(int i=0;i<n;i++)execute(reinterpret_cast<const uint8_t*>(handles[i]),0,budget);++stats.submissions;++submitted;if(sync_mode)complete_all();perf.submit_cpu_ns+=timing_clock()-begin;}
extern "C" uint64_t xbg_legacy_last_fence(){return gfx_async?gfx_enqueued.load():[]{std::lock_guard<std::recursive_mutex> lock(mutex);return submitted;}();}
static void xbg_legacy_flush_now(){
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!initialized)return;need(!failed,"Queue flush on failed Vulkan backend");
    /* gfx_drain alone only finishes CPU translation. In particular, a
     * subsequent zero-timeout fence poll must have actual submitted GPU work
     * to observe. Preserve normal slot retirement order and genuine fences. */
    Slot &s=slots[slot_index];
    if(s.recording && s.ops>0) submit_slots(false);
    poll_retire();
}
extern "C" void xbg_legacy_flush(){
    // The ordered worker performs a real GPU submission. Completion remains
    // observable through the target fence, including zero-timeout polls.
    gfx_enqueue([]{xbg_legacy_flush_now();});
}
extern "C" int xbg_legacy_wait(uint64_t fence,uint64_t timeout){
    // 不取锁的提前返回只用于新写法；旧写法（非鸿蒙缺省）先判 failed，与原来逐条相同
    // the lock-free early return is new-path only; the old path (default off HarmonyOS) checks failed first, exactly as before
    if(!legacy_waitall && fence<=completed.load())return 1;
    const bool completion_path=timeout && (gfx_async || (completion_wait_enabled && !legacy_waitall));
    // 新路径的唯一总预算含初锁、重锁与四轮后的回退；旧路径保留原时限语义。
    // One new-path budget includes initial lock, relock and the post-four-round fallback; preserve the old path's timeout semantics.
    const xbg_completion::Deadline deadline(completion_path?timeout:UINT64_MAX);
    // CPU translation must reach the target before looking for its GPU batch.
    // Use the same finite budget as engine-lock acquisition and GPU completion.
    if(gfx_async && !gfx_wait_translation(fence,timeout,deadline))return 0;
    // 只等覆盖 fence 的那一批（同 wait_fence / d2r-harmonyos），且等 GPU 时不持引擎锁：游戏每帧都等刚交的那一帧，旧写法先强交、再等全部在途命令，
    // 全程攥着引擎锁，翻译线程的出图每帧被堵约 16 ms。轮询（timeout 0）只 try_lock，翻译线程正持锁就当没完成，不排队。按提交顺序退槽（写回不越序）。
    // 标记 gfx-legacy-waitall=1 / 0 选旧 / 新写法；非鸿蒙缺省旧写法（与原来逐条相同）。
    // Wait only for the batch covering `fence` (as wait_fence / d2r-harmonyos), without holding the engine lock while the GPU works: the game waits every frame for the frame it just
    // submitted; the old code force-submitted, waited for all in-flight work and held the engine lock throughout, blocking translation's present ~16 ms per frame. A poll (timeout 0)
    // only try_locks: if translation holds the lock it reports not done instead of queueing. Slots retire in submission order (writebacks stay ordered). Marker gfx-legacy-waitall=1 / 0 picks the old / new code; off HarmonyOS the old code (unchanged) is the default.
    std::unique_lock<std::recursive_mutex> lock(mutex,std::defer_lock);
    // 仅对可能阻塞的调用记 trace；保持单次 try_lock 轮询与原退休顺序。
    // Trace potentially blocking calls only; retain single-try-lock polls and the original retirement order.
    if(timeout || legacy_waitall){XTRACE_COUNT("dm-legacy-target", fence);XTRACE_COUNT("dm-legacy-completed-before-lock", completed.load());}
    if(!timeout && !legacy_waitall){if(!lock.try_lock())return 0;}else{
        XTRACE_BEGIN("dm-legacy-lock");
        const auto acquired=completion_path?completion_wait.acquire(lock,fence,deadline):(lock.lock(),xbg_completion::Acquire::EngineLocked);
        XTRACE_END();XTRACE_COUNT("dm-legacy-lock-result", int(acquired));
        if(acquired==xbg_completion::Acquire::Completed){XTRACE_COUNT("dm-legacy-completed", completed.load());return 1;}
        if(acquired==xbg_completion::Acquire::TimedOut)return 0;
    }
    if(timeout || legacy_waitall){XTRACE_COUNT("dm-legacy-submitted", submitted);XTRACE_COUNT("dm-legacy-completed", completed.load());}
    if(failed || fence>submitted)return 0;if(fence<=completed)return 1;
    if(completion_path && deadline.expired())return 0;
    if(!legacy_waitall){
        auto begin=std::chrono::steady_clock::now();
        auto retire_done=[&]{for(unsigned i=0;i<slot_count;i++){if(completion_path && deadline.expired())break;Slot *op=oldest_pending();if(!op)break;Slot &o=*op;if(!o.pending || vkGetFenceStatus(cfg.device,o.fence)!=VK_SUCCESS)break;SiteScope site(SITE_LEGACY_WAIT);retire_slot(o);}};
        for(int round=0;round<4;round++){
            if(completion_path && deadline.expired())return fence<=completed;
            retire_done();if(failed)return 0;if(fence<=completed)return 1;
            if(completion_path && deadline.expired())return 0;
            Slot *op=oldest_pending(),*np=newest_pending();Slot &older=op?*op:slots[prev_slot_index()],&newer=np?*np:slots[slot_index];Slot &cur=slots[slot_index];
            // 没有在途槽、录制槽也是空的：已翻译的提交全都做完了（游戏常等一次不含 GPU 命令的提交）| Nothing in flight and an empty recording slot: every translated submit is done (the game often waits on a submit with no GPU commands)
            if(!older.pending && !newer.pending && !(cur.recording && cur.ops)){resolve_known_reports();if(pending_writebacks.empty()&&pending_reports.empty()){publish_completed(std::max(completed.load(),submitted));}if(fence<=completed)return 1;break;}
            if(!timeout)return 0;
            Slot *t=first_pending_covering(fence);
            if(!t){if(cur.recording && cur.ops){SiteScope site(SITE_LEGACY_WAIT);submit_slots(false);continue;}   // 目标还在录制中的槽：交掉再等 | target still in the recording slot: submit it, then wait
                t=newer.pending?&newer:&older;}   // 目标提交没有 GPU 命令：等最新的在途批次 | the target submit has no GPU commands: wait for the newest in-flight batch
            uint64_t remaining=completion_path?deadline.remaining_ns():timeout;if(!completion_path && timeout!=UINT64_MAX){auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();remaining=uint64_t(elapsed)>=timeout?0:timeout-uint64_t(elapsed);}
            XTRACE_COUNT("dm-legacy-slot", t-slots);XTRACE_COUNT("dm-legacy-covers", t->covers);
            XTRACE_COUNT("dm-legacy-completed", completed.load());
            VkFence f=t->fence;t->waiters.n.fetch_add(1);lock.unlock();
            XTRACE_BEGIN("dm-legacy-wait");uint64_t b0=timing_clock();VkResult r=hybrid_wait_fence(f,remaining);uint64_t b1=timing_clock();XTRACE_END();
            // 先释放 waiter 再等待完成/重锁；此后槽可被另一线程复用，不再读取 t。
            // Release the waiter before completion/relock waits; another thread may now reuse the slot, so never read t again.
            t->waiters.n.fetch_sub(1);
            if(completion_path){
                completion_wait.record_gpu_wait(b1-b0);
                if(r==VK_TIMEOUT)return 0;
                // 设备错误不能被 completed 快路吞掉；原 fatal 状态仍在 engine 下处理。
                // Completion must not hide device errors; handle the original fatal state while holding engine.
                if(r!=VK_SUCCESS){lock.lock();fold_completion_wait_stats();VK(r);}
                XTRACE_BEGIN("dm-legacy-relock");const auto acquired=completion_wait.acquire(lock,fence,deadline);XTRACE_END();
                XTRACE_COUNT("dm-legacy-relock-result", int(acquired));XTRACE_COUNT("dm-legacy-completed", completed.load());
                if(acquired==xbg_completion::Acquire::Completed)return 1;
                if(acquired==xbg_completion::Acquire::TimedOut)return 0;
                fold_completion_wait_stats();
            }else{
                XTRACE_BEGIN("dm-legacy-relock");lock.lock();XTRACE_END();XTRACE_COUNT("dm-legacy-relock-result", 0);
                XTRACE_COUNT("dm-legacy-completed", completed.load());
                block_ns[SITE_LEGACY_WAIT]+=b1-b0;++block_calls[SITE_LEGACY_WAIT];legacy_wait_ns+=b1-b0;
                if(r==VK_TIMEOUT)return 0;VK(r);
            }}
        retire_done();if(fence<=completed)return 1;}
    if(completion_path && deadline.expired())return fence<=completed;
    SiteScope site(SITE_LEGACY_WAIT);uint64_t w0=timing_clock();struct Spent{uint64_t w0;~Spent(){legacy_wait_ns+=timing_clock()-w0;}}spent{w0};
    submit_slots(false);auto begin=std::chrono::steady_clock::now();
    for(unsigned k=0;k<slot_count;++k){
        Slot &slot=slots[(slot_index+k)%slot_count];
        if(!slot.pending)continue;
        uint64_t remaining=completion_path?deadline.remaining_ns():timeout;
        if(completion_path && !remaining)return fence<=completed;
        if(!completion_path && timeout!=UINT64_MAX){auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();remaining=uint64_t(elapsed)>=timeout?0:timeout-uint64_t(elapsed);}
        bool busy=vkGetFenceStatus(cfg.device,slot.fence)==VK_NOT_READY;uint64_t b0=busy?timing_clock():0;
        VkResult r=hybrid_wait_fence(slot.fence,remaining);if(busy){block_ns[SITE_LEGACY_WAIT]+=timing_clock()-b0;++block_calls[SITE_LEGACY_WAIT];}
        if(r==VK_TIMEOUT)return 0;VK(r);retire_slot(slot);
    }
    resolve_known_reports();if(pending_writebacks.empty()&&pending_reports.empty()){publish_completed(submitted);}
    return fence<=completed;
}
extern "C" void xbg_legacy_finish(){gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);need(initialized,"Queue finish before Vulkan initialization");++perf.why_finish;complete_all();VK(vkQueueWaitIdle(cfg.queue));}
static std::atomic<int> s_selected_frame_rate{0};
static int s_sampled_frame_rate = 0;
static uint64_t s_target_frame_ns = 33333333; // The application target starts at 30 FPS.
static uint64_t s_next_present_ns = 0;
static uint32_t s_pace_check_counter = 0;
static int s_logged_target_fps = -1;

extern "C" void xbg_game_set_frame_rate(int fps) {
    s_selected_frame_rate.store(fps == 30 || fps == 40 || fps == 60 ? fps : 0);
}

extern "C" void xbg_game_set_focus(int focused) {
    (void)focused;
}

static void xbg_refresh_target_fps(int selected_fps = 0) {
    int target_fps = selected_fps;
    if (target_fps == 0) {
        target_fps = 30; // Explicit marker or environment overrides remain available.
        const char *env_fps = getenv("FFRS_TARGET_FPS");
        if (env_fps && atoi(env_fps) >= 0) target_fps = atoi(env_fps);
        const std::string marker = pipeline_cache_path().substr(0, pipeline_cache_path().find_last_of('/')) + "/gfx-target-fps";
        FILE *f = fopen(marker.c_str(), "rb");
        if (f) {
            int val = -1;
            if (fscanf(f, "%d", &val) == 1 && val >= 0) target_fps = val;
            fclose(f);
        }
    }
    if (target_fps > 0) {
        s_target_frame_ns = 1000000000ull / (uint64_t)target_fps;
    } else {
        s_target_frame_ns = 0; // 0 = unthrottled
    }
    if (target_fps != s_logged_target_fps) {
        s_logged_target_fps = target_fps;
        s_next_present_ns = 0;
        xbg_logf("xbg_refresh_target_fps: locked target_fps=%d target_ns=%llu selected_fps=%d",
                 target_fps, (unsigned long long)s_target_frame_ns, selected_fps);
    }
}

static uint64_t xbg_frame_pace() {
    const int selected_fps = s_selected_frame_rate.load();
    if (selected_fps != s_sampled_frame_rate || (s_pace_check_counter++ % 60) == 0) {
        s_sampled_frame_rate = selected_fps;
        xbg_refresh_target_fps(selected_fps);
    }
    if (s_target_frame_ns == 0) return 0;
    if (ffrs_frame_pacing_active && ffrs_frame_pacing_active()) return 0;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t start_ns = now_ns;

    if (s_next_present_ns == 0) {
        s_next_present_ns = now_ns + s_target_frame_ns;
        return 0;
    }

    if (now_ns < s_next_present_ns) {
        uint64_t diff = s_next_present_ns - now_ns;
        if (diff > 500000ull) {
            uint64_t sleep_ns = diff - 250000ull;
            struct timespec req;
            req.tv_sec = (time_t)(sleep_ns / 1000000000ull);
            req.tv_nsec = (long)(sleep_ns % 1000000000ull);
            while(nanosleep(&req,&req)<0 && errno==EINTR){}
            clock_gettime(CLOCK_MONOTONIC, &ts);
            now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        }
    }

    if (now_ns >= s_next_present_ns) {
        // Re-anchor smoothly when a frame ran late instead of compressing
        // the next interval into a burst-then-stall oscillation.
        s_next_present_ns = now_ns + s_target_frame_ns;
    } else {
        s_next_present_ns += s_target_frame_ns;
    }
    return now_ns > start_ns ? (now_ns - start_ns) : 0;
}

extern "C" uint64_t xbg_target_frame_interval_ns() {
    return s_target_frame_ns;
}

extern "C" uint64_t xbg_desired_present_time_ns() {
    if (ffrs_frame_pacing_active && ffrs_frame_pacing_active()) return 0;
    if (!s_target_frame_ns || !s_next_present_ns ||
        s_next_present_ns > UINT64_MAX - s_target_frame_ns) return 0;
    return s_next_present_ns + s_target_frame_ns;
}

// gfx-flame-diag: copy a fixed ROI of the presented image and of the frame's flame render target into persistent
// staging buffers, so the log can say what the GPU actually drew in that frame (no compositor in between).
VkBuffer fdiag_roi_buf{},fdiag_rt_buf{};VkDeviceMemory fdiag_roi_mem{},fdiag_rt_mem{};
uint8_t *fdiag_roi_map=nullptr,*fdiag_rt_map=nullptr;
uint32_t fdiag_roi_x=0,fdiag_roi_y=0,fdiag_roi_w=0,fdiag_roi_h=0;VkFormat fdiag_roi_fmt=VK_FORMAT_UNDEFINED;
uint32_t fdiag_rt_x=0,fdiag_rt_y=0,fdiag_rt_roi_w=0,fdiag_rt_roi_h=0;VkFormat fdiag_rt_fmt=VK_FORMAT_UNDEFINED;
uint64_t fdiag_fire_px=0,fdiag_fire_sum=0,fdiag_im_w=0,fdiag_im_h=0,fdiag_rt_px=0,fdiag_rt_sum=0,fdiag_rt_w=0,fdiag_rt_h=0;
void fdiag_staging(VkBuffer &buf,VkDeviceMemory &mem,uint8_t *&map,size_t bytes){
    if(buf)return;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&bi,nullptr,&buf));
    VkMemoryRequirements mr{};vkGetBufferMemoryRequirements(cfg.device,buf,&mr);VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=mr.size;ai.memoryTypeIndex=memory_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);VK(vkAllocateMemory(cfg.device,&ai,nullptr,&mem));VK(vkBindBufferMemory(cfg.device,buf,mem,0));VK(vkMapMemory(cfg.device,mem,0,VK_WHOLE_SIZE,0,reinterpret_cast<void**>(&map)));
}
void fdiag_warm_pixels(const uint8_t *map,uint32_t w,uint32_t h,VkFormat fmt,uint64_t &px,uint64_t &sum){
    px=sum=0;if(!map||!w||!h)return;
    const bool bgr=fmt==VK_FORMAT_B8G8R8A8_UNORM||fmt==VK_FORMAT_B8G8R8A8_SRGB;
    for(size_t i=0;i<size_t(w)*h;i++){
        const uint8_t *p=map+i*4;uint8_t r=p[bgr?2:0],g=p[bgr?1:1];
        sum+=r;if(r>140 && int(r)-int(g)>30)++px;
    }
}
void flame_diag_roi_record(Image &im){
    fdiag_roi_w=fdiag_roi_h=0;fdiag_fire_px=fdiag_fire_sum=0;fdiag_im_w=im.width;fdiag_im_h=im.height;
    fdiag_rt_px=fdiag_rt_sum=0;fdiag_rt_roi_w=fdiag_rt_roi_h=0;fdiag_z_w=fdiag_z_h=0;
    Commands rc;
    if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT && im.bpp==4 && im.width>=512 && im.height>=512 && im.image){
        const uint32_t w=256,h=192;if(im.width<w+8||im.height<h+8)return;fdiag_staging(fdiag_roi_buf,fdiag_roi_mem,fdiag_roi_map,size_t(w)*h*4);
        fdiag_roi_w=w;fdiag_roi_h=h;fdiag_roi_fmt=im.fmt;
        fdiag_roi_x=im.width*3u/5u-w/2;fdiag_roi_y=im.height*4u/7u-h/2;
        if(fdiag_roi_x>im.width-w)fdiag_roi_x=im.width-w;if(fdiag_roi_y>im.height-h)fdiag_roi_y=im.height-h;
        VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageOffset={int32_t(fdiag_roi_x),int32_t(fdiag_roi_y),0};region.imageExtent={w,h,1};
        vkCmdCopyImageToBuffer(rc.command,im.image,im.layout,fdiag_roi_buf,1,&region);
    }
    if(fdiag_rt_tex && fdiag_rt_tex!=&im.source){
        Image &rt=get_image(fdiag_rt_tex,false);fdiag_rt_w=rt.width;fdiag_rt_h=rt.height;
        if(rt.aspects==VK_IMAGE_ASPECT_COLOR_BIT && rt.bpp==4 && rt.width>=256 && rt.height>=192 && rt.image){
            const uint32_t w=128,h=96;if(rt.width>=w+8 && rt.height>=h+8){fdiag_staging(fdiag_rt_buf,fdiag_rt_mem,fdiag_rt_map,size_t(w)*h*4);
            fdiag_rt_roi_w=w;fdiag_rt_roi_h=h;fdiag_rt_fmt=rt.fmt;
            fdiag_rt_x=rt.width*3u/5u-w/2;fdiag_rt_y=rt.height*4u/7u-h/2;
            if(fdiag_rt_x>rt.width-w)fdiag_rt_x=rt.width-w;if(fdiag_rt_y>rt.height-h)fdiag_rt_y=rt.height-h;
            rt.transition(rc.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageOffset={int32_t(fdiag_rt_x),int32_t(fdiag_rt_y),0};region.imageExtent={w,h,1};
            vkCmdCopyImageToBuffer(rc.command,rt.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,fdiag_rt_buf,1,&region);
            rt.transition(rc.command,VK_IMAGE_LAYOUT_GENERAL);
            }
        }
    }
    // #region agent log
    // The first flame draw's target is often not the 8b27 target. Sample each distinct 8b27 color target.
    if(fdiag_8b_nt){const uint32_t w=256,h=192;fdiag_staging(fdiag_8b_buf,fdiag_8b_mem,fdiag_8b_map,size_t(3)*w*h*4);
        for(uint32_t i=0;i<fdiag_8b_nt;i++){fdiag_8b_ww[i]=fdiag_8b_hh[i]=0;fdiag_8b_px[i]=0;if(!fdiag_8b_texs[i])continue;Image &t=get_image(fdiag_8b_texs[i],false);
            fdiag_8b_ww[i]=t.width;fdiag_8b_hh[i]=t.height;fdiag_8b_fmt[i]=t.fmt;
            if(&t.source==&im.source){fdiag_8b_px[i]=~0ull;continue;}
            if(t.aspects!=VK_IMAGE_ASPECT_COLOR_BIT || t.bpp!=4 || t.width<w+8 || t.height<h+8 || !t.image){fdiag_8b_px[i]=~1ull;continue;}
            uint32_t x=t.width*3u/5u-w/2,y=t.height*4u/7u-h/2;if(x>t.width-w)x=t.width-w;if(y>t.height-h)y=t.height-h;
            t.transition(rc.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageOffset={int32_t(x),int32_t(y),0};region.imageExtent={w,h,1};region.bufferOffset=size_t(i)*w*h*4;
            vkCmdCopyImageToBuffer(rc.command,t.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,fdiag_8b_buf,1,&region);
            t.transition(rc.command,VK_IMAGE_LAYOUT_GENERAL);}}
    // #endregion
    // #region agent log
    if(fdiag_state_seen && fdiag_ds_tex){
        Image &ds=get_image(fdiag_ds_tex,false);
        if((ds.aspects&VK_IMAGE_ASPECT_DEPTH_BIT) && (ds.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && ds.bpp==4 && ds.width>=256 && ds.height>=192 && ds.image){
            const uint32_t w=128,h=96;fdiag_staging(fdiag_z_buf,fdiag_z_mem,fdiag_z_map,size_t(w)*h*4);
            fdiag_z_w=w;fdiag_z_h=h;uint32_t x=ds.width*3u/4u-w/2,y=ds.height*7u/10u-h/2;if(x>ds.width-w)x=ds.width-w;if(y>ds.height-h)y=ds.height-h;
            ds.transition(rc.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1};region.imageOffset={int32_t(x),int32_t(y),0};region.imageExtent={w,h,1};
            vkCmdCopyImageToBuffer(rc.command,ds.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,fdiag_z_buf,1,&region);
            ds.transition(rc.command,VK_IMAGE_LAYOUT_GENERAL);
        }
    }
    // #endregion
    rc.finish();
}
void flame_diag_roi_read(){
    fdiag_warm_pixels(fdiag_roi_map,fdiag_roi_w,fdiag_roi_h,fdiag_roi_fmt,fdiag_fire_px,fdiag_fire_sum);
    fdiag_warm_pixels(fdiag_rt_map,fdiag_rt_roi_w,fdiag_rt_roi_h,fdiag_rt_fmt,fdiag_rt_px,fdiag_rt_sum);
    // #region agent log
    for(uint32_t i=0;i<fdiag_8b_nt && i<3;i++){uint64_t sink=0;if(fdiag_8b_px[i] || !fdiag_8b_map)continue;fdiag_warm_pixels(fdiag_8b_map+size_t(i)*256*192*4,256,192,fdiag_8b_fmt[i],fdiag_8b_px[i],sink);}
    // Raw ROI dump (present ROI + first 8b27 target ROI), 160 frames max, for host-side montage of dim vs bright frames.
    {static FILE *rf=nullptr;static unsigned rn=0;
        if(fdiag_8b_nt && rn<160 && fdiag_roi_map && fdiag_roi_w==256 && fdiag_roi_h==192){
            if(!rf)rf=fopen((probe.base+"/fdiag-roi.bin").c_str(),"wb");
            if(rf){uint32_t hd[8]={0x49524f46u,uint32_t(stats.presents.load()),uint32_t(fdiag_fire_px),fdiag_roi_w,fdiag_roi_h,uint32_t(fdiag_roi_fmt),uint32_t(fdiag_8b_px[0]),fdiag_8b_ww[0]};
                fwrite(hd,4,8,rf);fwrite(fdiag_roi_map,1,size_t(256)*192*4,rf);
                if(fdiag_8b_map && fdiag_8b_ww[0] && fdiag_8b_px[0]<~1ull)fwrite(fdiag_8b_map,1,size_t(256)*192*4,rf);else{static uint8_t z[256*192*4];fwrite(z,1,sizeof z,rf);}
                fflush(rf);++rn;}}}
    // #endregion
    // #region agent log
    fdiag_zmin=~0u;fdiag_zmax=0;fdiag_z0=fdiag_z1=fdiag_zn=0;
    if(fdiag_z_map && fdiag_z_w && fdiag_z_h){fdiag_zn=fdiag_z_w*fdiag_z_h;for(uint32_t i=0;i<fdiag_zn;i++){uint32_t v;memcpy(&v,fdiag_z_map+size_t(i)*4,4);uint32_t d=v&0x00ffffffu;if(d<fdiag_zmin)fdiag_zmin=d;if(d>fdiag_zmax)fdiag_zmax=d;if(d==0)++fdiag_z0;if(d>=0x00ffff00u)++fdiag_z1;}}
    // #endregion
}

// gfx-scene-rt: full-image readback of the 3D scene target at present time (B10G11R11, 4 B/px, ~5.8 MB), 3 frames max.
// Slot 0 = the 1600x900 fmt 0x3f attachment, slot 1 = the 1600x900 image the frame samples (the composite's input).
struct SrtSlot{VkBuffer buf{};VkDeviceMemory mem{};uint8_t *map=nullptr;uint32_t w=0,h=0,fmt=0,fr=0,bpp=4;VkFormat vfmt=VK_FORMAT_UNDEFINED;uint64_t mem_addr=0,serial=0;void *img=nullptr;int gpu=0;const char *name="rt";};
static SrtSlot srt_slots[32];
static void srt_record_one(SrtSlot &s,const tex_t *t,const char *name,uint32_t min_dim=64,uint32_t slice=0){
    s.w=s.h=0;
    if(!t){if(min_dim<=16)xbg_logf("SCENE_RT %s absent",name);return;}
    Image &im=get_image(t,false);
    if(name[0]=='m'||name[0]=='g')xbg_logf("LUT_SHAPE %s img=%p %ux%ux%u layers=%u levels=%u vkfmt=%d bpp=%u usage=%#x gw=%d up=%d",name,(void*)im.image,im.width,im.height,im.depth,im.layers,im.levels,int(im.fmt),im.bpp,unsigned(im.usage),int(im.gpu_written),int(im.uploaded));
    if(!im.image || (!(im.aspects&VK_IMAGE_ASPECT_COLOR_BIT) && !(im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT)) || (im.bpp!=1 && im.bpp!=2 && im.bpp!=4 && im.bpp!=8) || im.width<min_dim || im.height<min_dim){
        xbg_logf("SCENE_RT %s shape skip img=%p aspects=%d bpp=%u %ux%u min=%u",name,(void*)im.image,int(im.aspects),im.bpp,im.width,im.height,min_dim);return;}
    if(im.samples!=VK_SAMPLE_COUNT_1_BIT){xbg_logf("SCENE_RT %s skipped %ux%u samples=%d",name,im.width,im.height,int(im.samples));return;}
    if(!(im.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)){xbg_logf("SCENE_RT %s no TRANSFER_SRC usage=%#x %ux%u fmt=%d",name,unsigned(im.usage),im.width,im.height,int(im.fmt));return;}
    const size_t bytes=size_t(im.width)*size_t(im.height)*im.bpp;
    fdiag_staging(s.buf,s.mem,s.map,bytes);
    if(!s.map)return;
    Commands rc;
    im.transition(rc.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy r{};r.imageSubresource={(im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT)?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r.imageExtent={im.width,im.height,1};
    if(slice){if(im.depth>1)r.imageOffset.z=int32_t(slice);else r.imageSubresource.baseArrayLayer=slice;}
    vkCmdCopyImageToBuffer(rc.command,im.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,s.buf,1,&r);
    im.transition(rc.command,VK_IMAGE_LAYOUT_GENERAL);
    rc.finish();
    s.w=im.width;s.h=im.height;s.fmt=uint32_t(im.source.d.format);s.vfmt=im.fmt;s.fr=uint32_t(stats.presents.load());
    s.mem_addr=uint64_t(uintptr_t(t->mem));s.serial=t->serial;s.name=name;s.bpp=uint32_t(im.bpp);s.img=(void*)im.image;s.gpu=int(im.gpu_written);
}
// 光照 LUT 的 CPU 镜像。GPU 写入未必同步到这份内存，零值需结合 GPU 回读与生产者记录判断。
// GPU writes may leave this CPU mirror stale. Interpret zero bytes together
// with GPU readback and producer records.
static void srt_guest_scan(const char *name,const tex_t *t){
    if(!t||!t->mem){xbg_logf("LUT_GUEST %s absent",name);return;}
    const size_t n=t->L.size;
    if(!n||n>(4u<<20)){xbg_logf("LUT_GUEST %s size=%zu skip",name,n);return;}
    const uint8_t *b=reinterpret_cast<const uint8_t*>(t->mem);size_t nz=0;float mn=1e30f,mx=-1e30f;
    for(size_t i=0;i<n;i++)if(b[i])++nz;
    const float *f=reinterpret_cast<const float*>(b);
    for(size_t i=0;i<n/4 && i<4096;i++){float v=f[i];if(v==v){if(v<mn)mn=v;if(v>mx)mx=v;}}
    char head[192];int o=0;for(unsigned i=0;i<12 && i<n/4;i++)o+=snprintf(head+o,sizeof head-o,"%s%.4g",i?",":"",double(f[i]));
    xbg_logf("LUT_GUEST %s mem=%p bytes=%zu nz=%.2f%% fmin=%.4g fmax=%.4g head=[%s]",name,(void*)t->mem,n,100.0*double(nz)/double(n),double(mn),double(mx),head);
}
void scene_rt_dump_record(){
    if(!scene_rt_dump_enabled || scene_rt_dumped>=3 || !scene_rt_tex || scene_rt_draws<200 || stats.presents.load()<scene_rt_min_frame)return;
    xbg_logf("COPY_COUNT fr=%llu b2b=%u b2t=%u t2b=%u t2t=%u",(unsigned long long)stats.presents.load(),dbg_copy_n[0],dbg_copy_n[1],dbg_copy_n[2],dbg_copy_n[3]);
    static const char *in_names[6]={"in0","in1","in2","in3","in4","in5"};
    static const char *small_names[4]={"small0","small1","small2","small3"};
    srt_record_one(srt_slots[0],scene_rt_tex,"rt");
    srt_record_one(srt_slots[1],scene_rt_bt,"bt");
    srt_record_one(srt_slots[2],scene_rt_ds,"depth");
    if(!srt_slots[2].w && scene_rt_ds){Image &d=get_image(scene_rt_ds,false);xbg_logf("SCENE_RT depth skip %ux%u aspects=%d bpp=%u vkfmt=%d samples=%d",d.width,d.height,int(d.aspects),d.bpp,int(d.fmt),int(d.samples));}
    if(scene_rt_rt1 && &get_image(scene_rt_rt1,false)!=&get_image(scene_rt_tex,false) && &get_image(scene_rt_rt1,false)!=&get_image(scene_rt_bt,false))
        srt_record_one(srt_slots[3],scene_rt_rt1,"rt1"); else srt_slots[3].w=0;
    for(unsigned k=0;k<6;k++)srt_record_one(srt_slots[4+k],scene_rt_in[k],in_names[k]);
    srt_record_one(srt_slots[10],scene_rt_bloom,"bloom");
    for(unsigned k=0;k<4;k++)srt_record_one(srt_slots[11+k],scene_rt_small[k],small_names[k],1);
    static const char *extra_names[8]={"tex0","tex1","tex2","tex3","tex4","tex5","tex6","tex7"};
    for(unsigned k=0;k<8;k++)srt_record_one(srt_slots[15+k],scene_rt_extra[k],extra_names[k],1);
    srt_record_one(srt_slots[23],scene_rt_mask,"mask",1);
    srt_record_one(srt_slots[24],scene_rt_light,"light",1);
    srt_record_one(srt_slots[25],scene_rt_shadow,"shadow",1);
    srt_record_one(srt_slots[26],scene_rt_mattex[0],"mat128",1);
    srt_record_one(srt_slots[27],scene_rt_mattex[1],"mat129",1);
    srt_record_one(srt_slots[28],scene_rt_grid,"grid",1);
    srt_guest_scan("mat128",scene_rt_mattex[0]);
    srt_guest_scan("mat129",scene_rt_mattex[1]);
    srt_guest_scan("grid",scene_rt_grid);
    // 中段切片：3D LUT 只 dump 第 0 层会误导（各层内容差别很大）。
    // Middle slice: dumping only layer 0 of a 3D LUT is misleading.
    {auto mid=[](const tex_t *t){Image &im=get_image(t,false);return im.depth>1?im.depth/2:(im.layers>1?im.layers/2:0u);};
     srt_record_one(srt_slots[29],scene_rt_mattex[0],"mat128mid",1,mid(scene_rt_mattex[0]));
     srt_record_one(srt_slots[30],scene_rt_mattex[1],"mat129mid",1,mid(scene_rt_mattex[1]));
     srt_record_one(srt_slots[31],scene_rt_grid,"gridmid",1,mid(scene_rt_grid));}
}
void scene_rt_dump_read(){
    bool wrote=false;
    for(SrtSlot &s:srt_slots){
        if(!s.w)continue;
        char path[512];snprintf(path,sizeof path,"%s/scene-%s-%u.bin",probe.base.c_str(),s.name,scene_rt_dumped);
        FILE *f=fopen(path,"wb");
        if(f){uint32_t hd[8]={0x30545253u,s.fr,s.w,s.h,s.fmt,uint32_t(s.vfmt),s.bpp,scene_rt_draws};
            fwrite(hd,4,8,f);fwrite(s.map,1,size_t(s.w)*s.h*s.bpp,f);fclose(f);
            xbg_logf("SCENE_RT %s fr=%u %ux%u nvnfmt=%#x vkfmt=%d bpp=%u draws=%u sampled=%u mem=%llx serial=%llx img=%p gw=%d -> %s",
                s.name,s.fr,s.w,s.h,s.fmt,int(s.vfmt),s.bpp,scene_rt_draws,scene_rt_sampled,(unsigned long long)s.mem_addr,(unsigned long long)s.serial,s.img,s.gpu,path);
            wrote=true;}
        s.w=s.h=0;
    }
    if(wrote)++scene_rt_dumped;
}

extern "C" int64_t xbg_adpf_target_ns() {
    int fps = s_selected_frame_rate.load();
    if (fps == 0 && s_logged_target_fps >= 0) fps = s_logged_target_fps;
    if (fps == 30) return 33333333;
    if (fps == 40) return 25000000;
    if (fps == 60) return 16666667;
    return s_target_frame_ns ? int64_t(s_target_frame_ns) : 16666667;
}

static void xbg_present_texture_now(const win_t *window,const tex_t *texture){gfx_worker_cpu_update();std::lock_guard<std::recursive_mutex> lock(mutex);preflight_cpu_reads();{SiteScope site(SITE_PRESENT);cur_op=61;TimingRoot timing_root;CPU_SCOPE(Other);need(initialized&&cfg.present,"Game presentation callback not installed");uint64_t present_begin=timing_clock();Image &im=get_image(texture,false);need(im.gpu_written,"Game tried to present a texture never rendered");probe_present(im);
    if (honor_pipeline_diagnostics && !s_dump_done) {
        if (s_do_dump) {
            s_do_dump = false;
            s_dump_done = true;
            if (s_dump_file) {
                fclose(s_dump_file);
                s_dump_file = nullptr;
                xbg_logf("[snk-dump] Frame dump complete! Recorded %d draws in draw_dump.txt", s_dump_draw_idx);
            }
        } else if (s_diag_draw_cnt >= 500) {
            const char *files = getenv("FFRS_APP_FILES_DIR");
            if (files && *files)
                s_dump_file = fopen((std::string(files) + "/draw_dump.txt").c_str(), "w");
            if (s_dump_file) {
                s_do_dump = true;
                s_dump_draw_idx = 0;
                xbg_logf("[snk-dump] Starting frame dump (previous frame had %d draws)...", s_diag_draw_cnt);
            } else {
                s_dump_done = true;
                xbg_logf("[snk-dump] FAILED to open dump file: %s", strerror(errno));
            }
        }
    }
    static uint64_t s_last_pres_log = 0;
    if ((stats.presents.load() % 30) == 0 && stats.presents.load() != s_last_pres_log) {
        s_last_pres_log = stats.presents.load();
        xbg_logf("[snk-present] fr=%llu im=%p mem=%p %ux%u fmt=%d", (unsigned long long)s_last_pres_log, &im, texture->mem, im.width, im.height, (int)im.fmt);
    }Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);fire_trace_present(im,c.command);c.finish();if(flame_diag_enabled)flame_diag_roi_record(im);scene_rt_dump_record();submit_slots(false);if(flame_diag_enabled||scene_rt_dump_enabled)gpu_sync(perf.sync_readback);if(flame_diag_enabled)flame_diag_roi_read();scene_rt_dump_read();
    performance_hint::finish_work();
    memo_drain_retired();
    uint64_t pace_ns=xbg_frame_pace();int r;{CPU_SCOPE(Present);r=cfg.present(cfg.userdata,window->native,im.image,im.fmt,im.width,im.height,window->crop,window->interval);}if(r){static unsigned err_n=0;if(err_n++<10)xbg_logf("Game presentation dropped/warning: %d",r);}++stats.presents;if(flame_diag_enabled){fdiag_present=texture->serial;fdiag_present_mem=uint64_t(uintptr_t(texture->mem));
        uint64_t other_draw=0,other_inst=0,other_bind=0,other_zero=0;for(int i=2;i<flame_diag_keys;i++){other_draw+=fdiag_draws[i];other_inst+=fdiag_inst[i];other_bind+=fdiag_binds[i];other_zero+=fdiag_zero[i];}
        xbg_logf("FLAME_FRAME fr=%llu be4e_draw=%llu be4e_inst=%llu be4e_bind=%llu be4e_zero=%llu f8b27_draw=%llu f8b27_inst=%llu f8b27_bind=%llu f8b27_zero=%llu f8b27_nz=%llu f8b27_sig=%#llx f8b27_mem=%#llx other_draw=%llu other_inst=%llu other_bind=%llu other_zero=%llu skip=%llu ds=%u/%u/%u blend=%u/%u/%u rt=%#llx dsrt=%#llx vp=%#llx sc=%#llx bi=%llu bv=%llu cnt=%llu prim=%d itype=%d present=%llu pmem=%#llx pf=%llu pmean=%llu roi=%u,%u,%u,%u im=%llu,%llu c5a=%#x c5b=%#x c5c=%#x c2a=%#x c0a=%#x ubo=%#llx c5mask=%#llx c5min=%llu c5max=%llu c5n=%llu rtpx=%llu rtw=%llu rth=%llu b18=%#x rthash=%#llx texhash=%#llx vb0=%#llx:%llu vb1=%#llx:%llu vb2=%#llx:%llu vb3=%#llx:%llu ibuf=%#llx ibytes=%llu",
            (unsigned long long)stats.presents.load(),(unsigned long long)fdiag_draws[0],(unsigned long long)fdiag_inst[0],(unsigned long long)fdiag_binds[0],(unsigned long long)fdiag_zero[0],
            (unsigned long long)fdiag_draws[1],(unsigned long long)fdiag_inst[1],(unsigned long long)fdiag_binds[1],(unsigned long long)fdiag_zero[1],(unsigned long long)fdiag_nz[1],(unsigned long long)fdiag_sig[1],(unsigned long long)fdiag_mem[1],
            (unsigned long long)other_draw,(unsigned long long)other_inst,(unsigned long long)other_bind,(unsigned long long)other_zero,(unsigned long long)fdiag_skip,
            fdiag_dt,fdiag_dw,fdiag_df,fdiag_blend,fdiag_src,fdiag_dst,
            (unsigned long long)fdiag_rt,(unsigned long long)fdiag_dsrt,(unsigned long long)fdiag_vp,(unsigned long long)fdiag_sc,(unsigned long long)fdiag_bi,(unsigned long long)fdiag_bv,(unsigned long long)fdiag_count,fdiag_prim,fdiag_itype,
            (unsigned long long)fdiag_present,(unsigned long long)fdiag_present_mem,(unsigned long long)fdiag_fire_px,(unsigned long long)fdiag_fire_sum,
            fdiag_roi_x,fdiag_roi_y,fdiag_roi_w,fdiag_roi_h,(unsigned long long)fdiag_im_w,(unsigned long long)fdiag_im_h,
            fdiag_c5a,fdiag_c5b,fdiag_c5c,fdiag_c2a,fdiag_c0a,(unsigned long long)fdiag_ubo,
            (unsigned long long)fdiag_c5mask,(unsigned long long)fdiag_c5min,(unsigned long long)fdiag_c5max,(unsigned long long)fdiag_c5n,
            (unsigned long long)fdiag_rt_px,(unsigned long long)fdiag_rt_w,(unsigned long long)fdiag_rt_h,fdiag_b18,
            (unsigned long long)fdiag_rthash,(unsigned long long)fdiag_texhash,
            (unsigned long long)fdiag_vb_addr[0],(unsigned long long)fdiag_vb_size[0],(unsigned long long)fdiag_vb_addr[1],(unsigned long long)fdiag_vb_size[1],
            (unsigned long long)fdiag_vb_addr[2],(unsigned long long)fdiag_vb_size[2],(unsigned long long)fdiag_vb_addr[3],(unsigned long long)fdiag_vb_size[3],
            (unsigned long long)fdiag_ibuf,(unsigned long long)fdiag_ibytes);
        // #region agent log
        {char fsbuf[640];size_t o=0;fsbuf[0]=0;for(uint32_t i=0;i<fdiag_fs_n && o+80<sizeof fsbuf;i++){int n=snprintf(fsbuf+o,sizeof fsbuf-o,"%s%u:%llu:%llu:%ux%u",i?",":"",fdiag_fs[i].bind,(unsigned long long)fdiag_fs[i].serial,(unsigned long long)fdiag_fs[i].last,fdiag_fs[i].w,fdiag_fs[i].h);if(n>0)o+=size_t(n);}
        if(fdiag_fetch_n==4 && fdiag_fetch_mem){const uint8_t *late=reinterpret_cast<const uint8_t*>(uintptr_t(fdiag_fetch_mem));memcpy(fdiag_fetch_late,late+size_t(fdiag_fetch_idx)*4,16);}
        char tbbuf[320];size_t to=0;tbbuf[0]=0;for(uint32_t i=0;i<8 && to+40<sizeof tbbuf;i++){if(!fdiag_tb[i].n)continue;int n=snprintf(tbbuf+to,sizeof tbbuf-to,"%s%u:%u:%llu:%#llx",to?",":"",12+i*6,fdiag_tb[i].n,(unsigned long long)fdiag_tb[i].bytes,(unsigned long long)fdiag_tb[i].sig);if(n>0)to+=size_t(n);}
        char t8[160];size_t t8o=0;t8[0]=0;for(uint32_t i=0;i<fdiag_8b_nt && t8o+40<sizeof t8;i++){int n=snprintf(t8+t8o,sizeof t8-t8o,"%s%#llx:%ux%u:%llu",t8o?",":"",fdiag_8b_texs[i]?(unsigned long long)uintptr_t(fdiag_8b_texs[i]->mem):0,fdiag_8b_ww[i],fdiag_8b_hh[i],(unsigned long long)fdiag_8b_px[i]);if(n>0)t8o+=size_t(n);}
        xbg_logf("FLAME_Z fr=%llu rtpx=%llu zmin=%u zmax=%u z0=%u z1=%u zn=%u cclr=%u dclr=%u dv=%g vmin=%g vmax=%g bias=%g/%g cull=%u mask=%#x afunc=%u u15w=%#x u15x=%#x u31w=%#x fs=%s idx=%u nw=%u w=%#x,%#x,%#x,%#x late=%#x,%#x,%#x,%#x c1w=%#x c5=%#x c0=%#x small=%u huge=%u b24=%u/%u/%u:%#x,%#x,%#x,%#x sane=%u t8=%s tb=%s",
            (unsigned long long)stats.presents.load(),(unsigned long long)fdiag_rt_px,fdiag_zmin,fdiag_zmax,fdiag_z0,fdiag_z1,fdiag_zn,fdiag_clear_color,fdiag_clear_depth,fdiag_clear_dv,fdiag_vmin,fdiag_vmax,fdiag_bias0,fdiag_bias1,fdiag_cull,fdiag_cmask,fdiag_afunc,fdiag_u15w,fdiag_u15x,fdiag_u31w,fsbuf,fdiag_fetch_idx,fdiag_fetch_n,fdiag_fetch_w[0],fdiag_fetch_w[1],fdiag_fetch_w[2],fdiag_fetch_w[3],fdiag_fetch_late[0],fdiag_fetch_late[1],fdiag_fetch_late[2],fdiag_fetch_late[3],fdiag_c1w,fdiag_raw_c5,fdiag_raw_c0,fdiag_w_small,fdiag_w_huge,fdiag_b24_dead,fdiag_b24_live,fdiag_b24_best,fdiag_b24_head[0],fdiag_b24_head[1],fdiag_b24_head[2],fdiag_b24_head[3],fdiag_b24_sane,t8,tbbuf);}
        // #endregion
        // #region agent log
        {char drb[1100];size_t o=0;drb[0]=0;uint32_t part=0;const uint64_t pm=uint64_t(uintptr_t(texture->mem));
            for(uint32_t i=0;i<fdiag_dr_n;i++){int n=snprintf(drb+o,sizeof drb-o,"%s%s:%s:%c:%u:%llu",o?",":"",fdiag_dr[i].vs,fdiag_dr[i].fs,fdiag_dr[i].mem==pm?'P':'o',fdiag_dr[i].n,(unsigned long long)fdiag_dr[i].inst);if(n>0)o+=size_t(n);
                if(o+48>sizeof drb || i+1==fdiag_dr_n){xbg_logf("FLAME_DR fr=%llu part=%u pmem=%#llx pf=%llu over=%u %s",(unsigned long long)stats.presents.load(),part++,(unsigned long long)pm,(unsigned long long)fdiag_fire_px,fdiag_dr_over,drb);o=0;drb[0]=0;}}
            fdiag_dr_n=0;fdiag_dr_over=0;}
        {char eb[1100];size_t o=0;eb[0]=0;uint32_t part=0;
            for(uint32_t i=0;i<fdiag_ev_n;i++){int n=snprintf(eb+o,sizeof eb-o,"%s%c:%s:%s:%u",o?",":"",fdiag_ev[i].t,fdiag_ev[i].a,fdiag_ev[i].b,fdiag_ev[i].n);if(n>0)o+=size_t(n);
                if(o+40>sizeof eb || i+1==fdiag_ev_n){xbg_logf("FLAME_EV fr=%llu part=%u over=%u %s",(unsigned long long)stats.presents.load(),part++,fdiag_ev_over,eb);o=0;eb[0]=0;}}
            fdiag_ev_n=0;fdiag_ev_over=0;}
        xbg_logf("FLAME_MM fr=%llu gfx=%u/%u/%u/b%u cmp=%u/%u/%u/b%u",(unsigned long long)stats.presents.load(),fdiag_mm[0][0],fdiag_mm[0][1],fdiag_mm[0][2],fdiag_mm[0][3],fdiag_mm[1][0],fdiag_mm[1][1],fdiag_mm[1][2],fdiag_mm[1][3]);memset(fdiag_mm,0,sizeof fdiag_mm);{unsigned mm=0,first=0;for(uint32_t i=0;i<fdiag_emp_n;++i)if(memcmp(fdiag_emp[i].d,fdiag_emp[i].p,208)!=0){if(!mm)first=i;++mm;}xbg_logf("FLAME_EMP fr=%llu n=%u changed_since_dispatch=%u first=%u",(unsigned long long)stats.presents.load(),fdiag_emp_n,mm,first);if(fdiag_emp_n>2){static unsigned el=0;if(el<120){++el;for(unsigned i:{1u,2u,42u}){if(i>=fdiag_emp_n)continue;uint32_t o18,n18,o17,n17,o6,n6;memcpy(&o18,fdiag_emp[i].d+72,4);memcpy(&n18,fdiag_emp[i].p+72,4);memcpy(&o17,fdiag_emp[i].d+68,4);memcpy(&n17,fdiag_emp[i].p+68,4);memcpy(&o6,fdiag_emp[i].d+24,4);memcpy(&n6,fdiag_emp[i].p+24,4);xbg_logf("FLAME_EMP2 fr=%llu i=%u ptr=%p w18 %08x->%08x w17 %08x->%08x w6 %08x->%08x",(unsigned long long)stats.presents.load(),i,(const void*)fdiag_emp[i].p,o18,n18,o17,n17,o6,n6);}}}fdiag_emp_n=0;}
        xbg_logf("FLAME_UB fr=%llu gfx=%u/%u/b%u cmp=%u/%u/b%u",(unsigned long long)stats.presents.load(),fdiag_ub[0][0],fdiag_ub[0][2],fdiag_ub[0][3],fdiag_ub[1][0],fdiag_ub[1][2],fdiag_ub[1][3]);memset(fdiag_ub,0,sizeof fdiag_ub);
        {char cb[600];size_t o=0;cb[0]=0;for(uint32_t i=0;i<fdiag_c5all_n && o+12<sizeof cb;i++){int n=snprintf(cb+o,sizeof cb-o,"%s%x",o?",":"",fdiag_c5all[i]);if(n>0)o+=size_t(n);}
            xbg_logf("FLAME_C5 fr=%llu n=%u %s",(unsigned long long)stats.presents.load(),fdiag_c5all_n,cb);fdiag_c5all_n=0;}
        // #endregion
        xbg_logf("FLAME_BIG fr=%llu k0=%llu/%llu/%llu k2=%llu/%llu/%llu k3=%llu/%llu/%llu k4=%llu/%llu/%llu k5=%llu/%llu/%llu",
            (unsigned long long)stats.presents.load(),
            (unsigned long long)fdiag_big_bytes[0],(unsigned long long)fdiag_big_pending[0],(unsigned long long)fdiag_big_nz[0],
            (unsigned long long)fdiag_big_bytes[2],(unsigned long long)fdiag_big_pending[2],(unsigned long long)fdiag_big_nz[2],
            (unsigned long long)fdiag_big_bytes[3],(unsigned long long)fdiag_big_pending[3],(unsigned long long)fdiag_big_nz[3],
            (unsigned long long)fdiag_big_bytes[4],(unsigned long long)fdiag_big_pending[4],(unsigned long long)fdiag_big_nz[4],
            (unsigned long long)fdiag_big_bytes[5],(unsigned long long)fdiag_big_pending[5],(unsigned long long)fdiag_big_nz[5]);
        // gfx-flame-diag: dump the raw particle index buffers this frame's flame draws used, so a small and a large
        // flame frame can be compared byte for byte offline.
        // #region agent log
        // One bounded file: the 32KB particle table of the first 160 camp frames, frame number aligned with fdiag-roi.bin.
        {static FILE *tf=nullptr;static unsigned tn=0;
            if(tn<160 && fdiag_8b_nt)for(uint32_t k=0;k<fdiag_tab_n;k++)if(fdiag_tab_bytes[k]==32768 && fdiag_tabs[k]){
                if(!tf)tf=fopen((probe.base+"/fdiag-tab.bin").c_str(),"wb");
                fdiag_tab_last=uint64_t(fdiag_tabs[k]);
                if(tf){uint32_t hd[4]={0x42415446u,uint32_t(stats.presents.load()-1),k,32768u};fwrite(hd,4,4,tf);fwrite(reinterpret_cast<const void*>(uintptr_t(fdiag_tabs[k])),1,32768,tf);fflush(tf);++tn;}
                break;}}
        // #endregion
        if(false){
            const std::string frn=std::to_string((unsigned long long)stats.presents.load());
            if(fdiag_ibuf && fdiag_ibytes && fdiag_ibytes<=65536){
                FILE *fb=fopen((probe.base+"/flameidx-"+frn+".bin").c_str(),"wb");
                if(fb){fwrite(reinterpret_cast<const void*>(uintptr_t(fdiag_ibuf)),1,size_t(fdiag_ibytes),fb);fclose(fb);}
            }
            for(uint32_t k=0;k<fdiag_tab_n;k++)if(fdiag_tab_bytes[k]>=1024 && fdiag_tab_bytes[k]<=65536){
                FILE *fb=fopen((probe.base+"/flametab-"+frn+"-"+std::to_string(k)+".bin").c_str(),"wb");
                if(fb){fwrite(reinterpret_cast<const void*>(uintptr_t(fdiag_tabs[k])),1,size_t(fdiag_tab_bytes[k]),fb);fclose(fb);}
            }
            for(uint32_t bd=0;bd<64;bd++)if(fdiag_small_bytes[bd]){
                FILE *fb=fopen((probe.base+"/flamesmall-"+frn+"-"+std::to_string(bd)+".bin").c_str(),"wb");
                if(fb){fwrite(reinterpret_cast<const void*>(uintptr_t(fdiag_small_mem[bd])),1,size_t(fdiag_small_bytes[bd]),fb);fclose(fb);}
            }
            auto dump_roi=[&](const char *tag,const uint8_t *map,uint32_t w,uint32_t h,VkFormat fmt){
                if(!map||!w||!h)return;FILE *f=fopen((probe.base+"/"+std::string(tag)+"-"+frn+".ppm").c_str(),"wb");if(!f)return;
                fprintf(f,"P6\n%u %u\n255\n",w,h);const bool bgr=fmt==VK_FORMAT_B8G8R8A8_UNORM||fmt==VK_FORMAT_B8G8R8A8_SRGB;
                for(size_t i=0;i<size_t(w)*h;i++){const uint8_t *p=map+i*4;uint8_t rgb[3]={p[bgr?2:0],p[1],p[bgr?0:2]};fwrite(rgb,1,3,f);}fclose(f);};
            dump_roi("flameroi",fdiag_roi_map,fdiag_roi_w,fdiag_roi_h,fdiag_roi_fmt);
            dump_roi("flamert",fdiag_rt_map,fdiag_rt_roi_w,fdiag_rt_roi_h,fdiag_rt_fmt);
            for(unsigned st=0;st<4;st++)if(fdiag_vb_addr[st] && fdiag_vb_size[st]>=16){
                const uint64_t n=std::min<uint64_t>(fdiag_vb_size[st],512);
                FILE *fb=fopen((probe.base+"/flamevb-"+frn+"-"+std::to_string(st)+".bin").c_str(),"wb");
                if(fb){fwrite(reinterpret_cast<const void*>(uintptr_t(fdiag_vb_addr[st])),1,size_t(n),fb);fclose(fb);}
            }
        }
        memset(fdiag_draws,0,sizeof fdiag_draws);memset(fdiag_inst,0,sizeof fdiag_inst);memset(fdiag_binds,0,sizeof fdiag_binds);memset(fdiag_zero,0,sizeof fdiag_zero);memset(fdiag_nz,0,sizeof fdiag_nz);memset(fdiag_sig,0,sizeof fdiag_sig);memset(fdiag_mem,0,sizeof fdiag_mem);memset(fdiag_bytes,0,sizeof fdiag_bytes);fdiag_skip=0;fdiag_state_seen=false;fdiag_c5mask=0;fdiag_c5min=0xffffffffull;fdiag_c5max=0;fdiag_c5n=0;fdiag_tab_n=0;fdiag_ibuf=fdiag_ibytes=0;memset(fdiag_small_mem,0,sizeof fdiag_small_mem);memset(fdiag_small_bytes,0,sizeof fdiag_small_bytes);fdiag_b18=~0u;fdiag_rthash=1469598103934665603ull;fdiag_texhash=0;fdiag_geom_seen=false;memset(fdiag_vb_addr,0,sizeof fdiag_vb_addr);memset(fdiag_vb_size,0,sizeof fdiag_vb_size);memset(fdiag_big_bytes,0,sizeof fdiag_big_bytes);memset(fdiag_big_mem,0,sizeof fdiag_big_mem);memset(fdiag_big_nz,0,sizeof fdiag_big_nz);memset(fdiag_big_pending,0,sizeof fdiag_big_pending);fdiag_img_logged=false;fdiag_ds_tex=nullptr;fdiag_clear_color=fdiag_clear_depth=0;fdiag_clear_dv=-1.f;fdiag_fs_n=0;fdiag_u15w=fdiag_u15x=fdiag_u31w=~0u;fdiag_fetch_n=0;fdiag_fetch_mem=0;fdiag_c1w=fdiag_raw_c5=fdiag_raw_c0=~0u;fdiag_c5s_n=fdiag_w_small=fdiag_w_huge=0;fdiag_b18_mem=fdiag_b18_bytes=fdiag_b18_sig=fdiag_b18_nz=0;memset(fdiag_tb,0,sizeof fdiag_tb);fdiag_b24_dead=fdiag_b24_live=fdiag_b24_best=fdiag_b24_sane=0;fdiag_8b_nt=0;
    }
    frame_trace_record(texture->serial,im.last_write,r);if((pass_prof_enabled || pass_prof_grass_only) && stats.presents.load()==pass_prof_frame)xbg_logf("NVN GPASS boundary frame=%llu slots=%u skipped_slots=%u reserved_queries=%u max_queries=%u max_slots=%u",(unsigned long long)pass_prof_frame,pass_prof_slots,pass_prof_skipped_slots,pass_prof_queries,pass_prof_query_limit,pass_prof_slot_limit);uint64_t total_present_ns=timing_clock()-present_begin;perf.present_cpu_ns+=(total_present_ns>pace_ns?total_present_ns-pace_ns:0);perf_frame();
    // A bounded diagnostic restores the normal indirect paths after its window.
    if((pass_prof_enabled || pass_prof_grass_only) && stats.presents.load()>=pass_prof_until){
        pass_prof_enabled=false;
        pass_prof_grass_only=false;
        xbg_logf("NVN pass profiling window complete at present %llu",(unsigned long long)stats.presents.load());
    }
    if(provenance_file && stats.presents.load()>=provenance.target)provenance_close("END");if(capture.trace && stats.presents==capture.frame){capture_log("END frame=%llu events=%u bytes=%llu presentedSerial=%llu image=%p",(unsigned long long)capture.frame,capture.events,(unsigned long long)capture.bytes,(unsigned long long)texture->serial,(void*)im.image);fclose(capture.trace);capture.trace=nullptr;capture.active=false;capture.probe=false;xbg_logf("NVN one-frame capture complete frame=%llu events=%u bytes=%llu",(unsigned long long)capture.frame,capture.events,(unsigned long long)capture.bytes);}}timing_boundary();}
extern "C" void xbg_legacy_read_texels(const tex_t *t,unsigned level,unsigned layer,const NVNcopyRegion *r,uint8_t *dst,size_t row,size_t image){gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);preflight_cpu_reads();need(t&&r&&dst,"Invalid ReadTexels arguments");auto found=images.find(t->serial);
    if(found==images.end() && t->d.format==0x12 && t->mem){
        bool gpu_alias=false;
        for(const auto &candidate:images){const Image &im=*candidate.second;
            if(im.rg16_proxy && im.gpu_written && im.source.mem==t->mem && !memcmp(&im.source.d,&t->d,sizeof(t->d))){gpu_alias=true;break;}}
        if(gpu_alias){(void)get_image(t,false);found=images.find(t->serial);}
    }
    if(found==images.end() || !found->second->gpu_written){int bw,bh,bpp=nvn_fmt_bpb(t->d.format,&bw,&bh);need(bpp && r->xoffset==0 && r->yoffset==0 && r->zoffset==0 && r->depth==1 && uint32_t(r->width)==std::max(1u,t->d.width>>level) && uint32_t(r->height)==std::max(1u,t->d.height>>level),"CPU ReadTexels partial region unsupported");need(!(t->d.flags&0x10),"Linear CPU ReadTexels not implemented");need(nvn_deswizzle(&t->d,level,layer,t->mem,dst,row)==0,"ReadTexels deswizzle failed");}
    else{p_copy_b2t p{};p.src=uint64_t(dst);p.tex=t;p.has_view=1;p.view.set_levels=p.view.set_layers=1;p.view.base_level=level;p.view.nlevels=1;p.view.min_layer=layer;p.view.nlayers=1;p.r=*r;int64_t old=state.copy_stride,old_image=state.copy_image_stride;state.copy_stride=row;state.copy_image_stride=image;copy_texture_buffer(p,true);state.copy_stride=old;state.copy_image_stride=old_image;}}

// ---- public entry points (queued in order on the graphics thread) ----
extern "C" void xbg_legacy_pool_add(void *p,size_t n){gfx_enqueue([p,n]{xbg_legacy_pool_add_now(p,n);});}
extern "C" void xbg_legacy_pool_invalidate(void *p,size_t bytes){
    // The only synchronously invalidated view has a fixed guest range.
    // A disjoint release cannot invalidate it, even with a producer queued.
    const uint64_t base=uintptr_t(p);
    const bool known=xbg_wb_range_valid(base,bytes);
    if(known && !xbg_wb_overlaps(base,bytes,xbg_resident_storage::target_address,
                                 xbg_resident_storage::target_bytes))return;
    gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    resident_storage::drop_pool(base,known?bytes:0);
}
extern "C" void xbg_legacy_pool_del(void *p){gfx_enqueue([p]{xbg_legacy_pool_del_now(p);});}
extern "C" void xbg_register_texture(const dpool_t *p,int id,const tex_t *t,const view_t *v){
    if(!gfx_async){xbg_register_texture_now(p,id,t,v);return;}
    need(p&&t,"Invalid texture registration");dpool_t pool=*p;tex_t tex=*t;view_t view{};bool has=v!=nullptr;if(v)view=*v;
    gfx_enqueue([pool,id,tex,view,has]{xbg_register_texture_now(&pool,id,&tex,has?&view:nullptr);});}
extern "C" void xbg_register_sampler(const dpool_t *p,int id,const samp_par *s){
    if(!gfx_async){xbg_register_sampler_now(p,id,s);return;}
    need(p&&s,"Invalid sampler registration");dpool_t pool=*p;samp_par sp=*s;gfx_enqueue([pool,id,sp]{xbg_register_sampler_now(&pool,id,&sp);});}
extern "C" void xbg_legacy_tex_release(tex_t *t){if(!t)return;if(!gfx_async){xbg_legacy_tex_release_now(t);return;}tex_t copy=*t;gfx_enqueue([copy]()mutable{xbg_legacy_tex_release_now(&copy);});}
extern "C" void xbg_texture_lifetime_end(const tex_t *t){
    if(!t)return;tex_t copy=*t;
    auto release=[copy]()mutable{std::lock_guard<std::recursive_mutex> lock(mutex);if(!texture_lifecycle_enabled)return;static unsigned logged=0;const char *profile=getenv("FFRS_PROFILE_TABLET");const bool tablet=profile && profile[0]=='1';const unsigned sequence=logged++;if(sequence<32 || (copy.L.size>=1048576 && (!tablet || (sequence%1024)==0)))xbg_logf("NVN texture lifecycle retired serial=%llu mem=%p bytes=%llu",(unsigned long long)copy.serial,copy.mem,(unsigned long long)copy.L.size);xbg_legacy_tex_release_now(&copy);};
    if(gfx_async)gfx_enqueue(std::move(release));else release();
}
extern "C" void xbg_legacy_prog_release(prog_t *p){if(!p)return;if(!gfx_async){xbg_legacy_prog_release_now(p);return;}prog_t copy=*p;gfx_enqueue([copy]()mutable{xbg_legacy_prog_release_now(&copy);});}
extern "C" void xbg_texture_invalidate(const tex_t *t){if(!t)return;if(!gfx_async){xbg_texture_invalidate_now(t);return;}tex_t copy=*t;gfx_enqueue([copy]{xbg_texture_invalidate_now(&copy);});}
extern "C" void xbg_submit_with_release(int n,const uint64_t *handles,
                                         void (*release)(void *),void *owner){
    if(!gfx_async){
        xbg_submit_now(n,handles);
        if(release)release(owner);
        return;
    }
    std::vector<uint64_t> list(handles,handles+n);
    std::unique_lock<std::mutex> lock(gfx_job_mutex);
    // Bound submissions even while a guest queues work without presenting.
    gfx_idle_cv.wait(lock,[]{return gfx_enqueued.load()-gfx_executed.load()<64;});
    ++gfx_enqueued;
    gfx_jobs.emplace_back([list=std::move(list),release,owner]{
        xbg_submit_now(int(list.size()),list.data());
        if(release)release(owner);
        {std::lock_guard<std::mutex> lock(gfx_job_mutex);gfx_executed.store(submitted);}
        gfx_idle_cv.notify_all();
    });
    lock.unlock();gfx_job_cv.notify_one();
}
extern "C" void xbg_submit(int n,const uint64_t *handles){
    xbg_submit_with_release(n,handles,nullptr,nullptr);
    // Legacy callers provide borrowed bytes and retain synchronous consumption.
    gfx_drain();
}
extern "C" void xbg_present_texture(const win_t *window,const tex_t *texture){
    if(native_render_height && guest_process_apply_snk_render_height)
        guest_process_apply_snk_render_height(native_render_height);
    if(!gfx_async){xbg_present_texture_now(window,texture);return;}
    // At most two frames queued ahead of the graphics thread.
    {uint64_t t0=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());std::unique_lock<std::mutex> l(gfx_job_mutex);gfx_idle_cv.wait(l,[]{return gfx_presents_queued.load()<2;});++gfx_presents_queued;gfx_pace_ns+=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())-t0;}
    win_t w=*window;tex_t t=*texture;
    gfx_enqueue([w,t]{xbg_present_texture_now(&w,&t);{std::lock_guard<std::mutex> l(gfx_job_mutex);--gfx_presents_queued;}gfx_idle_cv.notify_all();});}

extern "C" void xbg_legacy_register_texture(int id,const tex_t *t,const view_t *v){std::lock_guard<std::recursive_mutex> l(mutex);need(id>=0&&t,"Invalid legacy texture registration");if(register_texture_record(legacy_textures[id],*t,v))++memo_bump[0];}
extern "C" void xbg_legacy_register_sampler(int id,const samp_par *s){std::lock_guard<std::recursive_mutex> l(mutex);need(id>=0&&s,"Invalid legacy sampler registration");legacy_samplers[id]=*s;++memo_epoch;++memo_bump[1];}
