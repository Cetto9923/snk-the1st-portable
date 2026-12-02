// Starts the owned guest inside the process that owns the game window.
//
// The window is a process-local platform handle: an ANativeWindow that the
// Activity published cannot be handed to a guest running in another process.
// The guest therefore runs here, on its own thread inside the app process,
// through the same boot code the standalone CLI uses (src/runtime/nso/
// nso_boot.c). Nothing in this file fabricates a frame: it starts the guest
// and reports what the guest actually did.

#include <android/log.h>
#include "../../graphics/nvn_device/nvn_engine.h"
#include "../../graphics/nvn_device/nvn_memory_pool.h"
#include <jni.h>

#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <unistd.h>
#include <malloc.h>
#include <sys/system_properties.h>

#ifndef M_BIONIC_SET_HEAP_TAGGING_LEVEL
#define M_BIONIC_SET_HEAP_TAGGING_LEVEL -204
#endif
#ifndef M_HEAP_TAGGING_LEVEL_NONE
#define M_HEAP_TAGGING_LEVEL_NONE 0
#endif

#include <atomic>
#include <string>
#include <vector>

#include <new>

extern "C" {
#include "nso_boot.h"
#include "nso_loader.h"
#include "nso_host.h"
#include "guest_process.h"
#include "sdk_component.h"
#include "movie_decoder.h"
#include "audio_bridge.h"
}

namespace {

constexpr const char* kLogTag = "FFRS-GuestBoot";

/* One guest run. The thread owns the request and deletes it when it ends. */
struct GuestBootRequest {
    std::string image;
    std::string romfs;
    std::string log_path;
    unsigned long long quota = 0;
    unsigned long long stack = 0;
    unsigned long long resources = 0;
    std::vector<std::string> args;
};

pthread_mutex_t g_boot_lock = PTHREAD_MUTEX_INITIALIZER;
bool g_boot_started = false;
/* 0: not started, 1: thread active, 2: completed, 3: failed. */
std::atomic<int> g_guest_thread_state{0};
std::atomic<int> g_render_height{0};

struct GuestThreadCompletion {
    int result = -1;
    ~GuestThreadCompletion() { g_guest_thread_state.store(result == 0 ? 2 : 3, std::memory_order_release); }
};

class BootReservation {
public:
    ~BootReservation() {
        if (!committed_) {
            pthread_mutex_lock(&g_boot_lock);
            g_boot_started = false;
            pthread_mutex_unlock(&g_boot_lock);
        }
    }
    void commit() { committed_ = true; }
private:
    bool committed_ = false;
};

int CurrentThreadId() { return static_cast<int>(syscall(__NR_gettid)); }

/* Redirects this process's stdout and stderr into the requested file so the
 * guest boot transcript is kept verbatim instead of flooding the log
 * buffer. The original descriptors are restored when the guest ends. */
void RedirectOutput(const std::string& path) {
    if (path.empty()) return;
    fflush(stdout);
    fflush(stderr);
    std::string prev = path + ".prev";
    rename(path.c_str(), prev.c_str());
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
            "guest_boot log open failed path=%s; the transcript stays on stdout", path.c_str());
        return;
    }
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
}

void* GuestThreadMain(void* opaque) {
    // Bionic retains the tagged-address ABI for pointers allocated before this call.
    mallopt(M_BIONIC_SET_HEAP_TAGGING_LEVEL, M_HEAP_TAGGING_LEVEL_NONE);
    GuestThreadCompletion completion;
    GuestBootRequest* request = static_cast<GuestBootRequest*>(opaque);
    int app_pid = getpid();
    int guest_tid = CurrentThreadId();

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
        "guest_boot start app_pid=%d guest_tid=%d image=%s romfs=%s quota=%llu stack=%llu "
        "resources=%llu log=%s",
        app_pid, guest_tid, request->image.c_str(), request->romfs.c_str(),
        request->quota, request->stack, request->resources, request->log_path.c_str());

    /* The romfs root is explicit here. The runtime would otherwise fall back
     * to its candidate list, which is a host-side convenience. */
    if (!request->romfs.empty()) {
        setenv("NN_FS_ROM_PATH", request->romfs.c_str(), 1);
    }
    setenv("DM_GFX_COMPLETION_WAIT", "1", 1);
    setenv("DM_GFX_WB_SKIP", "1", 1);
    setenv("DM_GFX_NOLOAD", "1", 1);
    setenv("DM_GFX_PIPE_MEMO", "1", 1);
    setenv("DM_GFX_CLEAR_OVERWRITE", "1", 1);
    // Keep renderer scope timing opt-in through the existing environment or marker.
    setenv("DM_GFX_PERF_SAMPLE", "0", 0);
    setenv("DM_GFX_WARP32", "1", 1);
    setenv("DM_GFX_QUAD_DERIVATIVES", "1", 1);
    setenv("DM_GFX_NAN_MINMAX", "1", 1);
    setenv("DM_GFX_NATIVE_BC", "1", 1);
    setenv("DM_GFX_VCACHE", "1", 0);
    setenv("DM_GFX_TEX_DIRTY", "1", 0);
    RedirectOutput(request->log_path);
    {
        std::string path = request->log_path;
        size_t slash = path.find_last_of('/');
        if (slash == std::string::npos) return nullptr;
        path.resize(slash);
        setenv("FFRS_APP_FILES_DIR", path.c_str(), 1);
        // Silence comes from a marker the tester places, never from the package
        // id: the same source must behave the same under every application id.
        const std::string silent_marker = path + "/gfx-silent-output";
        FILE *silent_file = fopen(silent_marker.c_str(), "rb");
        const bool silent_output = silent_file && fgetc(silent_file) == '1';
        if (silent_file) fclose(silent_file);
        setenv("SNK_SILENT_OUTPUT", silent_output ? "1" : "0", 1);
        if (silent_output) fprintf(stderr, "[snk-bench] audio output muted by gfx-silent-output\n");

        const std::string dump_shaders_marker = path + "/gfx-dump-shaders";
        FILE *dump_shaders_file = fopen(dump_shaders_marker.c_str(), "rb");
        const bool dump_shaders = dump_shaders_file && fgetc(dump_shaders_file) == '1';
        if (dump_shaders_file) fclose(dump_shaders_file);
        setenv("SNK_DUMP_SHADERS", dump_shaders ? "1" : "0", 1);
        // All device tiers use the requested docked game mode. Internal
        // render resolution is selected independently by the device profile.
        setenv("FFRS_OPERATION_MODE", "1", 1);
        fprintf(stderr, "[port] operation_mode=1 source=all-device-docked\n");
        const std::string pointer_marker = path + "/hle-original-pointer-tests";
        FILE *pointer_file = fopen(pointer_marker.c_str(), "rb");
        // A reserved arena can cross a 4 GiB boundary on any device, so bit 32
        // cannot distinguish valid pointers from invalid ones.
        bool original_pointer_tests = true;
        if (pointer_file) original_pointer_tests = fgetc(pointer_file) == '1';
        if (pointer_file) fclose(pointer_file);
        setenv("SNK_ORIGINAL_POINTER_TESTS", original_pointer_tests ? "1" : "0", 1);
        fprintf(stderr, "[port] original_allocator_pointer_tests=%d\n", original_pointer_tests);
        /* Heap accounting trace: same marker style, off unless the file holds
         * '1'. The runtime reads SNK_HLE_HEAP_TRACE once and then stays silent. */
        const std::string heap_trace_marker = path + "/hle-heap-trace";
        FILE *heap_trace_file = fopen(heap_trace_marker.c_str(), "rb");
        const bool heap_trace = heap_trace_file && fgetc(heap_trace_file) == '1';
        if (heap_trace_file) fclose(heap_trace_file);
        if (heap_trace) setenv("SNK_HLE_HEAP_TRACE", "1", 1);
        fprintf(stderr, "[port] heap_trace=%d marker=%s\n",
                heap_trace ? 1 : 0, heap_trace_marker.c_str());
        const std::string marker = path + "/gfx-codex-movie-dump";
        FILE *enabled = fopen(marker.c_str(), "rb");
        const bool dump_movie = enabled && fgetc(enabled) == '1';
        if (enabled) fclose(enabled);
        if (dump_movie) {
            std::string dump = path + "/codex-movie-" + std::to_string(getpid());
            if (!mkdir(dump.c_str(), 0700)) {
                fprintf(stderr, "[movie] bounded diagnostic directory=%s result=%d\n", dump.c_str(),
                        ffrs_movie_decoder_set_diagnostics(dump.c_str()));
            } else fprintf(stderr, "[movie] diagnostic mkdir failed; decoding remains unchanged\n");
        }
        const std::string audio_marker = path + "/gfx-codex-audio-dump";
        ffrs_audio_set_platform_directory(path.c_str());
        enabled = fopen(audio_marker.c_str(), "rb");
        const bool dump_audio = enabled && fgetc(enabled) == '1';
        if (enabled) fclose(enabled);
        if (dump_audio) {
            const std::string dump = path + "/codex-audio-" + std::to_string(getpid());
            if (!mkdir(dump.c_str(), 0700))
                fprintf(stderr, "[audio] bounded diagnostic directory=%s result=%d\n", dump.c_str(),
                        ffrs_audio_set_diagnostics(dump.c_str()));
        }
        /* sdk.nso: prefer the one shipped next to main.nso in the game folder (so a phone-side install only needs to
         * copy one folder), otherwise the app files directory as before. */
        std::string sdk = path + "/sdk.nso";
        {
            const std::string img = request->image;
            const size_t islash = img.find_last_of('/');
            if (islash != std::string::npos) {
                const std::string beside = img.substr(0, islash) + "/sdk.nso";
                if (access(beside.c_str(), R_OK) == 0) sdk = beside;
            }
        }
        fprintf(stderr, "[sdk-component] using %s\n", sdk.c_str());
        if (ffrs_sdk_component_load(sdk.c_str())) {
            /* The DSP component only backs the host-side decoder path. A
             * missing or unverified SDK must not stop the guest from
             * starting, so the failure is recorded and the boot continues. */
            fprintf(stderr, "[sdk-component] unavailable; continuing without the host DSP component\n");
            setenv("SNK_NATIVE_AUDIO", "0", 1);
        } else {
            /* Native nn::audio only with a verified SDK image: otherwise the
             * media table would leave those imports unresolved and the guest
             * would trap on the first audio call. */
            setenv("SNK_NATIVE_AUDIO", "1", 1);
        }
    }

    nso_boot_options options;
    options.path = request->image.c_str();
    options.quota = static_cast<size_t>(request->quota);
    options.stack = static_cast<size_t>(request->stack);
    options.resources = static_cast<size_t>(request->resources);

    std::vector<const char*> argv;
    argv.reserve(request->args.size());
    for (const std::string& value : request->args) argv.push_back(value.c_str());
    options.guest_argc = argv.size();
    options.guest_argv = argv.empty() ? nullptr : argv.data();

    int rc = nso_boot_run(&options);
    completion.result = rc;

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
        "guest_boot finished rc=%d app_pid=%d guest_tid=%d", rc, app_pid, guest_tid);
    delete request;
    return nullptr;
}

std::string ToStdString(JNIEnv* env, jstring value) {
    if (value == nullptr) return std::string();
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return std::string();
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}

}  // namespace

static jlong StartGuest(JNIEnv* env,
                                                            jstring image, jstring romfs,
                                                            jstring log_path, jlong quota,
                                                            jlong stack, jlong resources,
                                                            jobjectArray guest_args, jstring save_root) {
    // Bionic retains the tagged-address ABI for pointers allocated before this call.
    mallopt(M_BIONIC_SET_HEAP_TAGGING_LEVEL, M_HEAP_TAGGING_LEVEL_NONE);
    pthread_mutex_lock(&g_boot_lock);
    if (g_boot_started) {
        pthread_mutex_unlock(&g_boot_lock);
        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
            "guest_boot refused: a guest run is already active in this process");
        return -1;
    }
    g_boot_started = true;
    pthread_mutex_unlock(&g_boot_lock);
    BootReservation reservation;

    GuestBootRequest* request = new (std::nothrow) GuestBootRequest();
    if (request == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "guest_boot request allocation failed");
        return -1;
    }
    request->image = ToStdString(env, image);
    request->romfs = ToStdString(env, romfs);
    request->log_path = ToStdString(env, log_path);
    {
        std::string save = ToStdString(env, save_root);
        if (save.empty()) {
            save = request->log_path;
            size_t slash = save.find_last_of('/');
            if (slash == std::string::npos) { delete request; return -1; }
            save.resize(slash);
            save += "/codex-local-save";
        }
        if (nso_host_fs_set_save_root(save.c_str())) return -1;
    }
    {
        /* The shader bundles live beside the guest's log: the engine reads
         * the bundle of a shader by the name of that shader, and the name is
         * the hash of the control section of the guest's own shader. */
        std::string shaders = request->log_path;
        size_t slash = shaders.find_last_of('/');
        if (slash != std::string::npos) shaders.resize(slash);
        shaders += "/shaders";
        {
            /* A phone-side install ships the shader bundles inside the game folder (next to main.nso). The engine keeps
             * deriving its marker / override files from the parent of the shader directory, so that directory stays in
             * the app files folder; the shipped bundles are only a fallback (FFRS_SHADER_ALT) when a bundle is not there. */
            const std::string img = request->image;
            const size_t islash = img.find_last_of('/');
            if (islash != std::string::npos) {
                const std::string beside = img.substr(0, islash) + "/shaders";
                struct stat sb;
                if (stat(beside.c_str(), &sb) == 0 && S_ISDIR(sb.st_mode)) {
                    setenv("FFRS_SHADER_ALT", beside.c_str(), 1);
                    fprintf(stderr, "[shaders] fallback directory %s\n", beside.c_str());
                }
            }
        }
        // Managed installer enables this only when the trusted data contract names the archive.
        unsetenv("FFRS_SHADER_ARCHIVE");
        std::string marker = shaders.substr(0, shaders.size() - strlen("/shaders")) + "/gfx-shader-archive";
        FILE *enabled = fopen(marker.c_str(), "rb");
        bool use_archive = enabled && fgetc(enabled) == '1';
        if (enabled) fclose(enabled);
        if (use_archive) {
            size_t slash = request->image.find_last_of('/');
            if (slash != std::string::npos) {
                std::string archive = request->image.substr(0, slash) + "/shaders.hnla";
                setenv("FFRS_SHADER_ARCHIVE", archive.c_str(), 1);
            }
        }
        nvn_engine_set_shader_directory(shaders.c_str());
    }
    {
        /* The flags of a run are a file beside the guest's log. They are a
         * diagnostic and not a mode of operation: they say which part of the
         * graphics path this run is meant to exercise. */
        std::string flags = request->log_path;
        size_t slash = flags.find_last_of('/');
        if (slash != std::string::npos) flags.resize(slash);
        flags += "/ffrs.flags";
        FILE* file = fopen(flags.c_str(), "r");
        if (file != nullptr) {
            char line[256];
            while (fgets(line, sizeof(line), file) != nullptr) {
                std::string text(line);
                while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
                if (text == "noengine") {
                    nvn_engine_set_enabled(0);
                    __android_log_print(ANDROID_LOG_INFO, kLogTag, "flags: the engine is switched off");
                } else if (text == "syntheticaddr") {
                    nvn_memory_pool_set_synthetic_address(1);
                    __android_log_print(ANDROID_LOG_INFO, kLogTag, "flags: the buffer address is the old one");
                }
            }
            fclose(file);
        }
    }
    request->quota = static_cast<unsigned long long>(quota);
    request->stack = static_cast<unsigned long long>(stack);
    request->resources = static_cast<unsigned long long>(resources);
    if (guest_args != nullptr) {
        jsize count = env->GetArrayLength(guest_args);
        for (jsize i = 0; i < count; i++) {
            jstring value = static_cast<jstring>(env->GetObjectArrayElement(guest_args, i));
            request->args.push_back(ToStdString(env, value));
            env->DeleteLocalRef(value);
        }
    }

    if (request->image.empty()) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
            "guest_boot refused: no guest image path was given");
        delete request;
        return -1;
    }

    /* The guest blocks for the whole session, so it never runs on the UI
     * thread that owns the SurfaceView. */
    pthread_t thread;
    g_guest_thread_state.store(1, std::memory_order_release);
    if (pthread_create(&thread, nullptr, GuestThreadMain, request) != 0) {
        g_guest_thread_state.store(0, std::memory_order_release);
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "guest_boot thread creation failed");
        delete request;
        return -1;
    }
    reservation.commit();
    pthread_detach(thread);
    return static_cast<jlong>(thread);
}

extern "C" __attribute__((weak)) void xbg_request_memory_trim(unsigned level);
extern "C" __attribute__((weak)) void xbg_game_set_frame_rate(int fps);

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_requestMemoryTrim(JNIEnv*, jclass, jint severity) {
    if (severity > 0 && xbg_request_memory_trim)
        xbg_request_memory_trim(severity >= 2 ? 2u : 1u);
}

extern "C" JNIEXPORT jint JNICALL
Java_org_snk_the1st_GameWindowNative_nativeGuestThreadState(JNIEnv*, jclass) {
    return static_cast<jint>(g_guest_thread_state.load(std::memory_order_acquire));
}

// Preserve the existing ABI for all frozen APKs. Managed installs supply a
// stable app-owned save path independently of the replaceable data version.
extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setProfileTargetFps(JNIEnv*, jclass, jint fps, jboolean tablet) {
    // Preserve an external override; otherwise refresh the profile default on
    // every activity start, including a switch back to the handheld preset.
    static bool observed_target = false;
    static bool external_target = false;
    if (!observed_target) {
        external_target = getenv("FFRS_TARGET_FPS") != nullptr;
        observed_target = true;
    }
    if (!external_target) {
        if (fps > 0) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", static_cast<int>(fps));
            setenv("FFRS_TARGET_FPS", buf, 1);
        } else if (fps == 0) {
            setenv("FFRS_TARGET_FPS", "0", 1);
        } else {
            unsetenv("FFRS_TARGET_FPS");
        }
    }
    guest_process_set_target_fps(fps);
    setenv("FFRS_PROFILE_OPERATION_MODE", "1", 1);
    setenv("FFRS_PROFILE_TABLET", tablet ? "1" : "0", 1);
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setDisplaySettings(JNIEnv*, jclass, jint fps, jint render_height) {
    const int normalized = (render_height == 450 || render_height == 540 ||
                            render_height == 720 || render_height == 900) ? render_height : 0;
    g_render_height.store(normalized, std::memory_order_release);
    if (xbg_game_set_frame_rate) xbg_game_set_frame_rate(fps);
    guest_process_set_target_fps(fps);
    if (fps > 0) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", static_cast<int>(fps));
        setenv("FFRS_TARGET_FPS", buf, 1);
    } else if (fps == 0) {
        setenv("FFRS_TARGET_FPS", "0", 1);
    }
    const char *hstr = normalized == 450 ? "450" :
                       normalized == 540 ? "540" :
                       normalized == 720 ? "720" :
                       normalized == 900 ? "900" : "0";
    setenv("FFRS_PROFILE_RENDER_HEIGHT", hstr, 1);
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setProfileRenderHeight(JNIEnv*, jclass, jint height) {
    const char *value = height == 450 ? "450" :
                        height == 540 ? "540" :
                        height == 720 ? "720" :
                        height == 900 ? "900" : "0";
    setenv("FFRS_PROFILE_RENDER_HEIGHT", value, 1);
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setProfileGraphicsTuning(JNIEnv*, jclass, jboolean rg477m) {
    setenv("FFRS_PROFILE_RG477M", rg477m ? "1" : "0", 1);
}

extern "C" JNIEXPORT jlong JNICALL
Java_org_snk_the1st_GameWindowNative_nativeStartGuest(JNIEnv* env, jclass,
        jstring image, jstring romfs, jstring log_path, jlong quota,
        jlong stack, jlong resources, jobjectArray guest_args) {
    return StartGuest(env, image, romfs, log_path, quota, stack, resources, guest_args, nullptr);
}

extern "C" JNIEXPORT jlong JNICALL
Java_org_snk_the1st_GameWindowNative_nativeStartInstalledGuest(JNIEnv* env, jclass,
        jstring image, jstring romfs, jstring log_path, jlong quota,
        jlong stack, jlong resources, jobjectArray guest_args, jstring save_root) {
    if (save_root == nullptr || ToStdString(env, save_root).empty()) return -1;
    return StartGuest(env, image, romfs, log_path, quota, stack, resources, guest_args, save_root);
}

extern "C" JNIEXPORT jint JNICALL
Java_org_snk_the1st_GameWindowNative_setCheatMask(JNIEnv* env, jclass,
        jstring build_id, jint mask) {
    if (build_id == nullptr) return -EINVAL;
    const char *build = env->GetStringUTFChars(build_id, nullptr);
    if (build == nullptr) return -ENOMEM;
    int applied = 0;
    struct nso_result result = nso_set_live_cheats(build, static_cast<uint32_t>(mask), &applied);
    env->ReleaseStringUTFChars(build_id, build);
    if (result.status != NSO_OK) return -(result.native_error ? result.native_error : EINVAL);
    return applied ? 0 : 1;
}
