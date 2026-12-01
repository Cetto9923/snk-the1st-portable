#include "game_window_jni.h"

#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <pthread.h>
#include <cerrno>
#include <cstring>
#include <ctime>

#include <jni.h>

#include "native_window.h"
#include "nso_host.h"
#include "hid_bridge.h"
#include "audio_bridge.h"
#include "snk_hle.h"
#include "../../graphics/nvn_device/nvn_engine.h"

extern "C" JNIEXPORT jlong JNICALL
Java_org_snk_the1st_GameWindowNative_presentedFrames(JNIEnv*, jclass) {
    return static_cast<jlong>(nvn_engine_presented_frames());
}

namespace {
JavaVM *g_java_vm = nullptr;
pthread_mutex_t g_swkbd_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_swkbd_condition = PTHREAD_COND_INITIALIZER;
bool g_swkbd_pending = false;
bool g_swkbd_accepted = false;
uint64_t g_swkbd_request_id = 0;
char g_swkbd_result[512] = "";

void FinishSoftwareKeyboard(uint64_t request_id, bool accepted, const char *text) {
    pthread_mutex_lock(&g_swkbd_mutex);
    if (g_swkbd_pending && g_swkbd_request_id == request_id) {
        g_swkbd_accepted = accepted;
        if (accepted && text) {
            strncpy(g_swkbd_result, text, sizeof(g_swkbd_result) - 1);
            g_swkbd_result[sizeof(g_swkbd_result) - 1] = '\0';
        } else {
            g_swkbd_result[0] = '\0';
        }
        g_swkbd_pending = false;
        pthread_cond_broadcast(&g_swkbd_condition);
    }
    pthread_mutex_unlock(&g_swkbd_mutex);
}

int RequestSoftwareKeyboard(const char *initial_text, const char *guide_text,
                            char *result_text, size_t result_capacity) {
    JavaVM *vm = g_java_vm;
    if (!vm || !result_text || result_capacity == 0) return -1;
    result_text[0] = '\0';
    JNIEnv *env = nullptr;
    bool attached = false;
    const jint status = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return -1;
        attached = true;
    } else if (status != JNI_OK) {
        return -1;
    }
    pthread_mutex_lock(&g_swkbd_mutex);
    if (g_swkbd_pending) {
        pthread_mutex_unlock(&g_swkbd_mutex);
        if (attached) vm->DetachCurrentThread();
        return -1;
    }
    const uint64_t request_id = ++g_swkbd_request_id;
    g_swkbd_pending = true;
    g_swkbd_accepted = false;
    g_swkbd_result[0] = '\0';
    pthread_mutex_unlock(&g_swkbd_mutex);
    jclass type = env->FindClass("org/snk/the1st/GameActivity");
    jmethodID request = type == nullptr ? nullptr :
            env->GetStaticMethodID(type, "requestSoftKeyboard",
                    "(JLjava/lang/String;Ljava/lang/String;)V");
    bool posted = false;
    if (request != nullptr) {
        jstring initial = initial_text && *initial_text
                ? env->NewStringUTF(initial_text) : nullptr;
        jstring guide = guide_text && *guide_text
                ? env->NewStringUTF(guide_text) : nullptr;
        env->CallStaticVoidMethod(type, request, static_cast<jlong>(request_id), initial, guide);
        if (env->ExceptionCheck()) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        } else {
            posted = true;
        }
        if (initial) env->DeleteLocalRef(initial);
        if (guide) env->DeleteLocalRef(guide);
    } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    if (type) env->DeleteLocalRef(type);
    int wait_status = 0;
    if (posted) {
        pthread_mutex_lock(&g_swkbd_mutex);
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 120;
        while (g_swkbd_pending && g_swkbd_request_id == request_id
                && wait_status == 0) {
            wait_status = pthread_cond_timedwait(
                    &g_swkbd_condition, &g_swkbd_mutex, &deadline);
        }
        if (wait_status != 0 && g_swkbd_pending && g_swkbd_request_id == request_id) {
            g_swkbd_pending = false;
            g_swkbd_accepted = false;
            g_swkbd_result[0] = '\0';
        }
        const bool accepted = g_swkbd_accepted && !g_swkbd_pending
                && g_swkbd_request_id == request_id;
        if (accepted) {
            strncpy(result_text, g_swkbd_result, result_capacity - 1);
            result_text[result_capacity - 1] = '\0';
            snk_swkbd_set_custom_text(result_text);
        }
        pthread_mutex_unlock(&g_swkbd_mutex);
        if (!accepted) wait_status = -1;
    } else {
        FinishSoftwareKeyboard(request_id, false, nullptr);
        wait_status = -1;
    }
    if (attached) vm->DetachCurrentThread();
    return wait_status == 0 ? 0 : -1;
}
}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setReverseLandscape(JNIEnv*, jclass, jboolean reverse) {
    nso_host_native_window_set_reverse_landscape(reverse == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setSwkbdText(JNIEnv* env, jclass, jstring text) {
    if (!text) {
        snk_swkbd_set_custom_text(nullptr);
        return;
    }
    const char *chars = env->GetStringUTFChars(text, nullptr);
    if (chars) {
        snk_swkbd_set_custom_text(chars);
        env->ReleaseStringUTFChars(text, chars);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_completeSwkbd(
        JNIEnv* env, jclass, jlong request_id, jboolean accepted, jstring text) {
    const char *chars = text == nullptr ? nullptr : env->GetStringUTFChars(text, nullptr);
    FinishSoftwareKeyboard(static_cast<uint64_t>(request_id),
            accepted == JNI_TRUE, chars);
    if (chars) env->ReleaseStringUTFChars(text, chars);
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_snk_the1st_GameWindowNative_getSwkbdText(JNIEnv* env, jclass) {
    const char *chars = snk_swkbd_get_custom_text();
    return env->NewStringUTF(chars ? chars : "");
}

namespace {

constexpr const char* kLogTag = "FFRS-GameWindow";

/* Every holder access is serialized: the SurfaceHolder callback runs on the UI
 * thread while a runtime thread may read the published window. */
pthread_mutex_t g_window_lock = PTHREAD_MUTEX_INITIALIZER;

ffrs_game_window_state Measure(void* window) {
    ffrs_game_window_state state;
    state.present = window != nullptr;
    state.pointer = reinterpret_cast<uint64_t>(window);
    state.width = 0;
    state.height = 0;
    state.format = 0;
    state.generation = nso_host_native_window_generation();
    if (!window) return state;
    ANativeWindow* native_window = static_cast<ANativeWindow*>(window);
    state.width = ANativeWindow_getWidth(native_window);
    state.height = ANativeWindow_getHeight(native_window);
    state.format = ANativeWindow_getFormat(native_window);
    return state;
}

void LogState(const char* event, const ffrs_game_window_state& state, uint64_t released) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
        "window_state event=%s present=%d pointer=0x%llx width=%d height=%d format=%d "
        "generation=%llu released=0x%llx",
        event, state.present, static_cast<unsigned long long>(state.pointer), state.width,
        state.height, state.format, static_cast<unsigned long long>(state.generation),
        static_cast<unsigned long long>(released));
}

jlongArray ToJava(JNIEnv* env, const ffrs_game_window_state& state) {
    jlong values[6];
    values[0] = state.present;
    values[1] = static_cast<jlong>(state.pointer);
    values[2] = state.width;
    values[3] = state.height;
    values[4] = state.format;
    values[5] = static_cast<jlong>(state.generation);
    jlongArray array = env->NewLongArray(6);
    if (!array) return nullptr;
    env->SetLongArrayRegion(array, 0, 6, values);
    return array;
}

/* Drops the published window and releases the platform reference it holds. */
void ReleasePublishedWindow() {
    pthread_mutex_lock(&g_window_lock);
    void* window = nso_host_native_window_get();
    nso_host_native_window_clear();
    pthread_mutex_unlock(&g_window_lock);
    if (window) ANativeWindow_release(static_cast<ANativeWindow*>(window));
}

}  // namespace

extern "C" __attribute__((weak)) void xbg_game_set_focus(int focused);

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setFocusState(JNIEnv*, jclass, jint state) {
    nso_host_oe_set_host_focus(static_cast<uint32_t>(state));
    if (xbg_game_set_focus) xbg_game_set_focus(state == 1 ? 1 : 0);
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *) {
    g_java_vm = vm;
    snk_swkbd_set_request_handler(RequestSoftwareKeyboard);
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_org_snk_the1st_GameWindowNative_hostExitReady(JNIEnv*, jclass, jboolean request) {
    return nso_host_oe_host_exit_ready(request)?JNI_TRUE:JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_audioDevicesChanged(JNIEnv*, jclass) {
    ffrs_audio_devices_changed();
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setPadState(JNIEnv*, jclass, jboolean connected,
        jlong buttons, jint lx, jint ly, jint rx, jint ry) {
    ffrs_hid_publish(connected, static_cast<uint64_t>(buttons), lx, ly, rx, ry);
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_org_snk_the1st_GameWindowNative_setSurface(JNIEnv* env, jclass, jobject surface) {
    if (surface == nullptr) {
        // A missing Surface is not a window. Clear rather than publish a
        // placeholder the runtime could mistake for a real surface.
        ReleasePublishedWindow();
        ffrs_game_window_state state = Measure(nullptr);
        LogState("set_surface_null", state, 0);
        return ToJava(env, state);
    }
    // The supported way to reach the platform window of a Java Surface.
    // It takes a reference on the window that this layer owns and releases.
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (window == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
            "ANativeWindow_fromSurface returned NULL for the given Surface");
        ReleasePublishedWindow();
        ffrs_game_window_state state = Measure(nullptr);
        LogState("set_surface_failed", state, 0);
        return ToJava(env, state);
    }
    pthread_mutex_lock(&g_window_lock);
    void* previous = nso_host_native_window_get();
    nso_host_native_window_set(window);
    ffrs_game_window_state state = Measure(window);
    pthread_mutex_unlock(&g_window_lock);
    // The new reference is published; the replaced one is no longer needed.
    uint64_t released = 0;
    if (previous) {
        released = reinterpret_cast<uint64_t>(previous);
        ANativeWindow_release(static_cast<ANativeWindow*>(previous));
    }
    LogState("set_surface", state, released);
    return ToJava(env, state);
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_clearSurface(JNIEnv*, jclass) {
    uint64_t released = 0;
    pthread_mutex_lock(&g_window_lock);
    void* window = nso_host_native_window_get();
    if (window) released = reinterpret_cast<uint64_t>(window);
    nso_host_native_window_clear();
    ffrs_game_window_state state = Measure(nullptr);
    pthread_mutex_unlock(&g_window_lock);
    if (window) ANativeWindow_release(static_cast<ANativeWindow*>(window));
    LogState("clear_surface", state, released);
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_org_snk_the1st_GameWindowNative_describeWindow(JNIEnv* env, jclass) {
    pthread_mutex_lock(&g_window_lock);
    ffrs_game_window_state state = Measure(nso_host_native_window_get());
    pthread_mutex_unlock(&g_window_lock);
    return ToJava(env, state);
}
