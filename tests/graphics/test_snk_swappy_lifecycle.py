import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]

MOCK_API = r'''
#pragma once
#include <cstdint>
using jint = int;
using jobject = void *;
using jclass = void *;
using jweak = void *;
#define JNIEXPORT
#define JNICALL
#define JNI_OK 0
#define JNI_EDETACHED -2
#define JNI_VERSION_1_6 0x10006
struct JavaVM;
struct JNIEnv {
    int GetJavaVM(JavaVM **);
    jweak NewWeakGlobalRef(jobject);
    void DeleteWeakGlobalRef(jweak);
    jobject NewLocalRef(jweak);
    void DeleteLocalRef(jobject);
    bool ExceptionCheck();
    void ExceptionDescribe();
    void ExceptionClear();
};
struct JavaVM {
    int GetEnv(void **, int);
    int AttachCurrentThread(JNIEnv **, void *);
    int DetachCurrentThread();
};
struct ANativeWindow {};
using VkPhysicalDevice = uint64_t;
using VkDevice = uint64_t;
using VkQueue = uint64_t;
using VkSwapchainKHR = uint64_t;
using VkResult = int;
struct VkPresentInfoKHR { int untouched = 7; };
struct VkExtensionProperties { char extensionName[256]; };
#define VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME "VK_GOOGLE_display_timing"
#define VK_KHR_SWAPCHAIN_EXTENSION_NAME "VK_KHR_swapchain"
#define VK_NULL_HANDLE 0
extern "C" {
void SwappyVk_determineDeviceExtensions(VkPhysicalDevice, uint32_t, VkExtensionProperties *, uint32_t *, char **);
VkResult vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR *);
void SwappyVk_setQueueFamilyIndex(VkDevice, VkQueue, uint32_t);
bool SwappyVk_initAndGetRefreshCycleDuration(JNIEnv *, jobject, VkPhysicalDevice,
                                           VkDevice, VkSwapchainKHR, uint64_t *);
bool SwappyVk_isEnabled(VkSwapchainKHR, bool *);
void SwappyVk_setWindow(VkDevice, VkSwapchainKHR, ANativeWindow *);
void SwappyVk_setAutoSwapInterval(bool);
void SwappyVk_setMaxAutoSwapIntervalNS(uint64_t);
void SwappyVk_setAutoPipelineMode(bool);
void SwappyVk_setSwapIntervalNS(VkDevice, VkSwapchainKHR, uint64_t);
VkResult SwappyVk_queuePresent(VkQueue, const VkPresentInfoKHR *);
uint64_t SwappyVk_getSwapIntervalNS(VkSwapchainKHR);
void SwappyVk_destroySwapchain(VkDevice, VkSwapchainKHR);
void SwappyVk_destroyDevice(VkDevice);
}
'''

CONTRACT = r'''
#include "mock_api.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
static JNIEnv env;
static JavaVM vm;
static bool attached, attach_fail, collected, exception, inject_exception;
static bool init_ok = true, pacing_enabled = true;
static unsigned attaches, detaches, weak_deletes, destroys, device_destroys;
static unsigned swappy_presents, native_presents, interval_updates;
static uint64_t target = 16666666, last_interval;
extern "C" void SwappyVk_determineDeviceExtensions(VkPhysicalDevice, uint32_t,
        VkExtensionProperties *, uint32_t *count, char **names) {
    if (names) names[0] = const_cast<char *>(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    *count = 1;
}
int JNIEnv::GetJavaVM(JavaVM **out) { *out = &vm; return 0; }
jweak JNIEnv::NewWeakGlobalRef(jobject activity) { return activity; }
void JNIEnv::DeleteWeakGlobalRef(jweak) { ++weak_deletes; }
jobject JNIEnv::NewLocalRef(jweak activity) { return collected ? nullptr : activity; }
void JNIEnv::DeleteLocalRef(jobject) {}
bool JNIEnv::ExceptionCheck() { return exception; }
void JNIEnv::ExceptionDescribe() {}
void JNIEnv::ExceptionClear() { exception = false; }
int JavaVM::GetEnv(void **out, int) {
    if (!attached) return JNI_EDETACHED;
    *out = &env;
    return JNI_OK;
}
int JavaVM::AttachCurrentThread(JNIEnv **out, void *) {
    if (attach_fail) return -1;
    attached = true;
    ++attaches;
    *out = &env;
    return JNI_OK;
}
int JavaVM::DetachCurrentThread() { attached = false; ++detaches; return 0; }
extern "C" uint64_t xbg_target_frame_interval_ns() { return target; }
extern "C" VkResult vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR *info) {
    assert(info->untouched == 7);
    ++native_presents;
    return 0;
}
extern "C" void SwappyVk_setQueueFamilyIndex(VkDevice, VkQueue, uint32_t family) {
    assert(family == 2);
}
extern "C" bool SwappyVk_initAndGetRefreshCycleDuration(JNIEnv *, jobject activity,
        VkPhysicalDevice, VkDevice, VkSwapchainKHR, uint64_t *refresh) {
    assert(activity);
    *refresh = 16666666;
    exception = inject_exception;
    return init_ok;
}
extern "C" bool SwappyVk_isEnabled(VkSwapchainKHR, bool *enabled) {
    *enabled = pacing_enabled;
    return true;
}
extern "C" void SwappyVk_setWindow(VkDevice, VkSwapchainKHR, ANativeWindow *) {}
extern "C" void SwappyVk_setAutoSwapInterval(bool enabled) { assert(enabled); }
extern "C" void SwappyVk_setMaxAutoSwapIntervalNS(uint64_t ns) { assert(ns == 33333333); }
extern "C" void SwappyVk_setAutoPipelineMode(bool enabled) { assert(enabled); }
extern "C" void SwappyVk_setSwapIntervalNS(VkDevice, VkSwapchainKHR, uint64_t ns) {
    assert(ns);
    last_interval = ns;
    ++interval_updates;
}
extern "C" VkResult SwappyVk_queuePresent(VkQueue, const VkPresentInfoKHR *info) {
    assert(info->untouched == 7);
    ++swappy_presents;
    return 0;
}
extern "C" uint64_t SwappyVk_getSwapIntervalNS(VkSwapchainKHR) { return last_interval; }
extern "C" void SwappyVk_destroySwapchain(VkDevice, VkSwapchainKHR sc) {
    assert(sc);
    ++destroys;
}
extern "C" void SwappyVk_destroyDevice(VkDevice) { ++device_destroys; }
'''

MAIN = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    unsetenv("FFRS_APP_FILES_DIR");
    assert(!ffrs_frame_pacing_requested());
    setenv("FFRS_APP_FILES_DIR", argv[1], 1);
    std::string marker = std::string(argv[1]) + "/gfx-swappy";
    FILE *file = fopen(marker.c_str(), "wb");
    assert(file); fputs("1", file); fclose(file);
    assert(ffrs_frame_pacing_requested());
    assert(ffrs_frame_pacing_device_extensions(1, 0, nullptr) == 1);
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 4, nullptr));
    Java_org_snk_the1st_GameWindowNative_setFramePacingActivity(&env, nullptr, (void *)8);
    init_ok = false;
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 4, nullptr));
    assert(destroys == 0 && !ffrs_frame_pacing_active());
    init_ok = true; pacing_enabled = false;
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 4, nullptr));
    assert(destroys == 1 && !ffrs_frame_pacing_active());
    pacing_enabled = true;
    assert(ffrs_frame_pacing_start(1, 2, 3, 2, 4, nullptr));
    assert(ffrs_frame_pacing_active() && last_interval == target);
    VkPresentInfoKHR info;
    ffrs_frame_pacing_present(3, &info);
    assert(swappy_presents == 1 && native_presents == 0);
    target = 33333333;
    ffrs_frame_pacing_present(3, &info);
    assert(last_interval == target && swappy_presents == 2);
    target = 0;
    assert(!ffrs_frame_pacing_active());
    ffrs_frame_pacing_present(3, &info);
    assert(native_presents == 1 && swappy_presents == 2);
    target = 16666666;
    assert(ffrs_frame_pacing_active());
    ffrs_frame_pacing_present(3, &info);
    assert(last_interval == target && swappy_presents == 3);
    ffrs_frame_pacing_stop(2, 99);
    assert(ffrs_frame_pacing_active());
    ffrs_frame_pacing_stop(2, 4);
    assert(!ffrs_frame_pacing_active() && destroys == 2);
    assert(ffrs_frame_pacing_start(1, 2, 3, 2, 5, nullptr));
    ffrs_frame_pacing_destroy_device(2);
    assert(!ffrs_frame_pacing_active() && destroys == 3 && device_destroys == 1);
    Java_org_snk_the1st_GameWindowNative_setFramePacingActivity(&env, nullptr, nullptr);
    assert(weak_deletes == 1);
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 6, nullptr));
    Java_org_snk_the1st_GameWindowNative_setFramePacingActivity(&env, nullptr, (void *)9);
    collected = true;
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 6, nullptr));
    collected = false; attach_fail = true;
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 6, nullptr));
    attach_fail = false; inject_exception = true;
    assert(!ffrs_frame_pacing_start(1, 2, 3, 2, 6, nullptr));
    assert(!exception && !ffrs_frame_pacing_active());
    ffrs_frame_pacing_destroy_device(2);
    assert(attaches == detaches && device_destroys == 2);
    printf("swappy_lifecycle init/failure/weak_activity/recreate/target0/reconfigure/detach=checked\n");
}
'''


class SwappyLifecycleTests(unittest.TestCase):
    def test_actual_adapter_lifetime_and_limiter_handoff(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'mock_api.h').write_text(MOCK_API)
            for header in ['jni.h', 'android/native_window.h', 'vulkan/vulkan.h', 'swappy/swappyVk.h']:
                output = path / header
                output.parent.mkdir(parents=True, exist_ok=True)
                output.write_text('#include "mock_api.h"\n')
            source = ROOT / 'src/android/native/frame_pacing.cpp'
            (path / 'contract.cpp').write_text(CONTRACT + f'\n#include "{source}"\n' + MAIN)
            executable = path / 'contract'
            compiled = subprocess.run(['clang++', '-std=c++17', '-DFFRS_HAVE_SWAPPY=1',
                                       '-fsanitize=address,undefined', '-I', str(path),
                                       str(path / 'contract.cpp'), '-o', str(executable)],
                                      text=True, capture_output=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run([str(executable), str(path)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
