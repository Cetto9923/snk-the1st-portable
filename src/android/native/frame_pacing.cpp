#include "frame_pacing.h"
#include <jni.h>

#ifdef FFRS_HAVE_SWAPPY
#include <swappy/swappyVk.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

extern "C" uint64_t xbg_target_frame_interval_ns(void);

namespace {
std::mutex activity_mutex;
JavaVM *java_vm = nullptr;
jweak activity_reference = nullptr;
std::atomic<bool> initialized{false};
VkDevice pacing_device = VK_NULL_HANDLE;
VkSwapchainKHR pacing_swapchain = VK_NULL_HANDLE;
uint64_t requested_interval = 0;
uint64_t presented_frames = 0;
}

extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setFramePacingActivity(JNIEnv *env, jclass, jobject activity) {
    std::lock_guard<std::mutex> lock(activity_mutex);
    env->GetJavaVM(&java_vm);
    if (activity_reference) env->DeleteWeakGlobalRef(activity_reference);
    activity_reference = activity ? env->NewWeakGlobalRef(activity) : nullptr;
}

extern "C" int ffrs_frame_pacing_requested(void) {
    const char *directory = std::getenv("FFRS_APP_FILES_DIR");
    if (!directory || !*directory) return 0;
    FILE *file = std::fopen((std::string(directory) + "/gfx-swappy").c_str(), "rb");
    if (!file) return 0;
    const bool requested = std::fgetc(file) == '1';
    std::fclose(file);
    return requested;
}

extern "C" int ffrs_frame_pacing_active(void) {
    return initialized.load(std::memory_order_acquire) && xbg_target_frame_interval_ns() != 0;
}

extern "C" int ffrs_frame_pacing_device_extensions(VkPhysicalDevice physical, uint32_t count,
                                                   VkExtensionProperties *available) {
    uint32_t required_count = 0;
    SwappyVk_determineDeviceExtensions(physical, count, available, &required_count, nullptr);
    std::vector<char *> required(required_count);
    if (required_count)
        SwappyVk_determineDeviceExtensions(physical, count, available, &required_count, required.data());
    int display_timing = 0;
    for (const char *name : required) {
        if (!std::strcmp(name, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) display_timing = 1;
        else if (std::strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            std::fprintf(stderr, "[pacing] Unsupported Swappy device extension %s\n", name);
            return -1;
        }
    }
    return display_timing;
}

extern "C" int ffrs_frame_pacing_start(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                                       uint32_t family, VkSwapchainKHR swapchain, ANativeWindow *window) {
    if (!ffrs_frame_pacing_requested()) return 0;
    JNIEnv *env = nullptr;
    JavaVM *vm = nullptr;
    jobject activity = nullptr;
    bool attached = false;
    {
        std::lock_guard<std::mutex> lock(activity_mutex);
        vm = java_vm;
        if (!vm || !activity_reference) return 0;
        const jint status = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
        if (status == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
            attached = true;
        } else if (status != JNI_OK) {
            return 0;
        }
        activity = env->NewLocalRef(activity_reference);
    }
    uint64_t refresh_ns = 0;
    bool ready = false;
    bool enabled = false;
    if (activity) {
        SwappyVk_setQueueFamilyIndex(device, queue, family);
        const bool created = SwappyVk_initAndGetRefreshCycleDuration(env, activity, physical, device,
                                                                     swapchain, &refresh_ns);
        ready = created;
        if (created) pacing_device = device;
        if (env->ExceptionCheck()) {
            env->ExceptionDescribe();
            env->ExceptionClear();
            ready = false;
        }
        if (ready) ready = SwappyVk_isEnabled(swapchain, &enabled) && enabled;
        if (ready) {
            pacing_swapchain = swapchain;
            requested_interval = xbg_target_frame_interval_ns();
            SwappyVk_setWindow(device, swapchain, window);
            SwappyVk_setAutoSwapInterval(true);
            SwappyVk_setMaxAutoSwapIntervalNS(33333333ull);
            SwappyVk_setAutoPipelineMode(true);
            SwappyVk_setSwapIntervalNS(device, swapchain,
                                      requested_interval ? requested_interval : refresh_ns);
            presented_frames = 0;
            initialized.store(true, std::memory_order_release);
        } else if (created) {
            SwappyVk_destroySwapchain(device, swapchain);
        }
        env->DeleteLocalRef(activity);
    }
    std::fprintf(stderr, "[pacing] Swappy 2.1.3 init=%d enabled=%d refresh_ns=%llu target_ns=%llu\n",
                 int(ready), int(enabled), static_cast<unsigned long long>(refresh_ns),
                 static_cast<unsigned long long>(requested_interval));
    if (attached) vm->DetachCurrentThread();
    return ready;
}

extern "C" VkResult ffrs_frame_pacing_present(VkQueue queue, const VkPresentInfoKHR *present) {
    const uint64_t interval = xbg_target_frame_interval_ns();
    if (!initialized.load(std::memory_order_acquire) || !interval)
        return vkQueuePresentKHR(queue, present);
    if (interval != requested_interval) {
        requested_interval = interval;
        SwappyVk_setSwapIntervalNS(pacing_device, pacing_swapchain, interval);
    }
    const VkResult result = SwappyVk_queuePresent(queue, present);
    if (++presented_frames % 600 == 0)
        std::fprintf(stderr, "[pacing] Swappy frames=%llu interval_ns=%llu result=%d\n",
                     static_cast<unsigned long long>(presented_frames),
                     static_cast<unsigned long long>(SwappyVk_getSwapIntervalNS(pacing_swapchain)),
                     int(result));
    return result;
}

extern "C" void ffrs_frame_pacing_stop(VkDevice device, VkSwapchainKHR swapchain) {
    if (pacing_device != device || pacing_swapchain != swapchain || !pacing_swapchain) return;
    initialized.store(false, std::memory_order_release);
    SwappyVk_destroySwapchain(device, swapchain);
    pacing_swapchain = VK_NULL_HANDLE;
    requested_interval = 0;
}

extern "C" void ffrs_frame_pacing_destroy_device(VkDevice device) {
    if (pacing_device != device) return;
    ffrs_frame_pacing_stop(device, pacing_swapchain);
    SwappyVk_destroyDevice(device);
    pacing_device = VK_NULL_HANDLE;
}
#else
extern "C" JNIEXPORT void JNICALL
Java_org_snk_the1st_GameWindowNative_setFramePacingActivity(JNIEnv *, jclass, jobject) {}

extern "C" int ffrs_frame_pacing_active(void) { return 0; }
#endif
