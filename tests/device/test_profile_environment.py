#!/usr/bin/env python3
"""Exercise the actual JNI profile environment body, not Android rendering."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ProfileEnvironment(unittest.TestCase):
    def test_renderer_scope_sampling_preserves_explicit_opt_in(self):
        source = (ROOT / 'src/android/native/guest_boot_jni.cpp').read_text()
        start = source.index('    setenv("DM_GFX_COMPLETION_WAIT"')
        end = source.index('    RedirectOutput(request->log_path);', start)
        fixture = r'''
#include <cassert>
#include <cstdlib>
#include <cstring>
static void apply_boot_defaults() {
''' + source[start:end] + r'''
}
int main() {
    unsetenv("DM_GFX_PERF_SAMPLE");
    apply_boot_defaults();
    const char *value = getenv("DM_GFX_PERF_SAMPLE");
    assert(value && strcmp(value, "0") == 0);
    setenv("DM_GFX_PERF_SAMPLE", "32", 1);
    apply_boot_defaults();
    assert(strcmp(getenv("DM_GFX_PERF_SAMPLE"), "32") == 0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'sampling.cpp').write_text(fixture)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            str(path / 'sampling.cpp'), '-o', str(path / 'sampling')], check=True)
            subprocess.run([str(path / 'sampling')], check=True)

    def test_honor_1080p_presentation_preserves_guest_resolution(self):
        source = ROOT / 'src/android/app/java/org/snk/the1st/DeviceProfile.java'
        fixture = '''
package org.snk.the1st;
final class HonorPresentationContract {
    public static void main(String[] args) {
        DeviceProfile honor = DeviceProfile.select("SM8635", "ROD2-W69", 768, 1920, "");
        if (!honor.fixedPresentation || honor.renderTierWidth() != 1920
                || honor.renderTierHeight() != 1080 || honor.targetFps != 60
                || honor.nativeRenderHeight() != 720)
            throw new AssertionError("Honor presentation or second-tier 3D render height");
        DeviceProfile generic = DeviceProfile.select("SM8635", "Tablet", 768, 1920, "");
        if (generic.fixedPresentation || generic.renderTierHeight() != 900)
            throw new AssertionError("Generic tablet profile");
        DeviceProfile override = DeviceProfile.select("SM8635", "ROD2-W69", 768, 1920, "handheld_mid");
        if (override.fixedPresentation || override.nativeRenderHeight() != 540)
            throw new AssertionError("Explicit profile override");
    }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            test = Path(directory) / 'HonorPresentationContract.java'
            test.write_text(fixture)
            subprocess.run(['javac', '-d', directory, str(source), str(test)], check=True)
            subprocess.run(['java', '-cp', directory, 'org.snk.the1st.HonorPresentationContract'], check=True)

    def test_profile_graphics_switch_and_native_render_heights(self):
        source = (ROOT / 'src/android/native/guest_boot_jni.cpp').read_text()
        bodies = []
        for signature, alias in [
            ('Java_org_snk_the1st_GameWindowNative_setProfileGraphicsTuning(JNIEnv*, jclass, jboolean rg477m) {',
             'static void graphics(bool rg477m) {'),
            ('Java_org_snk_the1st_GameWindowNative_setProfileRenderHeight(JNIEnv*, jclass, jint height) {',
             'static void render(int height) {'),
        ]:
            begin = source.index(signature) + len(signature)
            end = source.index('\n}', begin)
            bodies.append(alias + source[begin:end] + '\n}')
        program = '#include <cstdlib>\n#include <cstring>\n#include <cassert>\n'
        program += '\n'.join(bodies) + r'''
int main(){
    graphics(true);assert(!strcmp(getenv("FFRS_PROFILE_RG477M"),"1"));
    render(450);assert(!strcmp(getenv("FFRS_PROFILE_RENDER_HEIGHT"),"450"));
    graphics(false);assert(!strcmp(getenv("FFRS_PROFILE_RG477M"),"0"));
    for(int height:{0,450,540,720,900,1080,777}){
        render(height);
        const char *expected=height==450?"450":height==540?"540":
                             height==720?"720":height==900?"900":"0";
        assert(!strcmp(getenv("FFRS_PROFILE_RENDER_HEIGHT"),expected));
    }
}
'''
        program = '#include <initializer_list>\n' + program
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'profile.cpp').write_text(program)
            subprocess.run(['c++', '-std=c++17', '-fsanitize=address,undefined',
                            str(path / 'profile.cpp'), '-o', str(path / 'profile')], check=True)
            subprocess.run([str(path / 'profile')], check=True)
        activity = (ROOT / 'src/android/app/java/org/snk/the1st/GameActivity.java').read_text()
        call = 'GameWindowNative.setProfileGraphicsTuning(selectedDeviceProfile.id.equals("rg477m"));'
        self.assertIn(call, activity)
        self.assertLess(activity.index(call), activity.index('Thread guest = new Thread(new GuestBootTask('))

    def test_profile_switch_and_external_override(self):
        source = (ROOT / 'src/android/native/guest_boot_jni.cpp').read_text()
        signature = 'Java_org_snk_the1st_GameWindowNative_setProfileTargetFps(JNIEnv*, jclass, jint fps, jboolean tablet) {'
        start = source.index(signature) + len(signature)
        end = source.index('\n}\n', start)
        body = source[start:end]
        fixture = '''#include <cstdlib>\n#include <cstring>\n#include <cstdio>\nstatic void guest_process_set_target_fps(int fps) { (void)fps; }\n'''
        fixture += 'static void apply(int fps, bool tablet) {' + body + '\n}\n'
        fixture += r'''
static bool eq(const char *name, const char *wanted) {
    const char *value = getenv(name);
    return wanted ? value && strcmp(value, wanted) == 0 : value == nullptr;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    if (!strcmp(argv[1], "default")) {
        apply(30, false);
        if (!eq("FFRS_TARGET_FPS", "30") || !eq("FFRS_PROFILE_TABLET", "0") ||
            !eq("FFRS_PROFILE_OPERATION_MODE", "1")) return 3;
        apply(60, true);
        if (!eq("FFRS_TARGET_FPS", "60") || !eq("FFRS_PROFILE_TABLET", "1") ||
            !eq("FFRS_PROFILE_OPERATION_MODE", "1")) return 4;
        apply(30, false);
        if (!eq("FFRS_TARGET_FPS", "30") || !eq("FFRS_PROFILE_TABLET", "0") ||
            !eq("FFRS_PROFILE_OPERATION_MODE", "1")) return 5;
    } else if (!strcmp(argv[1], "external")) {
        apply(60, true);
        if (!eq("FFRS_TARGET_FPS", "40")) return 6;
        apply(30, false);
        if (!eq("FFRS_TARGET_FPS", "40") || !eq("FFRS_PROFILE_TABLET", "0")) return 7;
    } else return 8;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.cpp').write_text(fixture)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            env = os.environ.copy()
            for key in ('FFRS_TARGET_FPS', 'FFRS_PROFILE_TABLET', 'FFRS_PROFILE_OPERATION_MODE'):
                env.pop(key, None)
            subprocess.run([str(path / 'test'), 'default'], env=env, check=True)
            env['FFRS_TARGET_FPS'] = '40'
            subprocess.run([str(path / 'test'), 'external'], env=env, check=True)


    def test_surface_transform_matches_unrotated_blit_for_all_profiles(self):
        source = (ROOT / 'src/graphics/nvn_device/nvn_backend_vulkan.c').read_text()
        start = source.index('    swapchain_info.preTransform =')
        end = source.index('    fprintf(stderr, "[nvn] surface transform', start)
        body = source[start:end]
        fixture = r"""#include <stdlib.h>
#define VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR 1u
struct Capabilities { unsigned supportedTransforms; unsigned currentTransform; };
struct Swapchain { unsigned preTransform; };
static unsigned select_transform(unsigned current, unsigned supported) {
    struct Capabilities capabilities = {supported, current};
    struct Swapchain swapchain_info = {0};
""" + body + r"""
    return swapchain_info.preTransform;
}
int main(void) {
    unsetenv("FFRS_PROFILE_TABLET");
    if (select_transform(2, 0x1ff) != 1) return 1;
    setenv("FFRS_PROFILE_TABLET", "0", 1);
    if (select_transform(4, 0x1ff) != 1) return 2;
    setenv("FFRS_PROFILE_TABLET", "1", 1);
    if (select_transform(8, 0x1ff) != 1) return 3;
    if (select_transform(4, 4) != 4) return 4;
    if (select_transform(1, 1) != 1) return 5;
    if (select_transform(8, 8) != 8) return 6;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.c').write_text(fixture)
            subprocess.run(['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L',
                            '-Wall', '-Wextra', '-Werror', str(path / 'test.c'),
                            '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)


    def test_surface_resize_rebuilds_before_acquiring_an_image(self):
        source = (ROOT / 'src/graphics/nvn_device/nvn_backend_vulkan.c').read_text()
        begin = source.index('    if (st->swapchain != VK_NULL_HANDLE &&',
                             source.index('static int nvn_vulkan_present_image('))
        end = source.index('    VkSemaphore acquire_sem', begin)
        body = source[begin:end]
        fixture = r"""#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stddef.h>
#define VK_NULL_HANDLE 0
#define NVN_PRESENT_SKIPPED 1
struct State { int present_path_ready; int swapchain; void *surface; uint64_t window_generation; };
struct LiveCreate { struct State *device; int created; };
static uint64_t generation = 1;
static int destroyed, created;
static int create_ok = 1;
static uint64_t nso_host_native_window_generation(void) { return generation; }
static void usleep(int delay) { (void)delay; }
static void nvn_vulkan_destroy_window_surface(struct State *st, void *surface, int swapchain) {
    (void)surface; (void)swapchain;
    destroyed++; st->present_path_ready = 0; st->swapchain = 0;
}
static int nvn_vulkan_create_window_surface(struct State *st, void *window,
                                          uint32_t *w, uint32_t *h, void **surface, void **swapchain) {
    (void)window; (void)w; (void)h; (void)surface; (void)swapchain;
    created++;
    if (!create_ok) return 0;
    st->present_path_ready = 1; st->swapchain = 1; st->window_generation = generation;
    return 1;
}
static void nvn_vulkan_create_live_callback(void *window, void *opaque) {
    struct LiveCreate *request = (struct LiveCreate *)opaque;
    uint32_t width = 0, height = 0;
    void *surface = NULL, *swapchain = NULL;
    request->created = nvn_vulkan_create_window_surface(request->device, window,
                                                        &width, &height, &surface, &swapchain);
}
static bool nso_host_native_window_use(void (*fn)(void *, void *), void *context) {
    fn((void *)1, context);
    return true;
}
static int nvn_vulkan_create_current_window_surface(struct State *st) {
    struct LiveCreate request = {st, 0};
    return nso_host_native_window_use(nvn_vulkan_create_live_callback, &request) && request.created;
}
static int prepare(struct State *st) {
    struct State *device = st;
""" + body + r"""
    return 0;
}
int main(void) {
    struct State state = {1, 1, NULL, 1};
    assert(prepare(&state) == 0 && destroyed == 0 && created == 0);
    generation = 2;
    assert(prepare(&state) == 0 && destroyed == 1 && created == 1);
    assert(state.window_generation == 2);
    assert(prepare(&state) == 0 && destroyed == 1 && created == 1);
    generation = 3; create_ok = 0;
    assert(prepare(&state) == NVN_PRESENT_SKIPPED && destroyed == 2 && created == 2);
    create_ok = 1;
    assert(prepare(&state) == 0 && destroyed == 2 && created == 3);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.c').write_text(fixture)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(path / 'test.c'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)
        activity = (ROOT / 'src/android/app/java/org/snk/the1st/GameActivity.java').read_text()
        changed = activity[activity.index('    @Override public void surfaceChanged('):]
        changed = changed[:changed.index('    @Override public void surfaceDestroyed(')]
        self.assertIn('GameWindowNative.setSurface(holder.getSurface())', changed)

    def test_inline_gate_is_tablet_and_observed_gpu_only(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        gate_start = source.index('bool honor_gt_pro_driver(')
        gate_end = source.index('\n}', gate_start) + len('\n}')
        gate = source[gate_start:gate_end]
        anchor = source.index('vkGetPhysicalDeviceProperties(cfg.physical,&properties)')
        start = source.index('#ifdef XBG_HAVE_SPIRV_OPT\n', anchor) + len('#ifdef XBG_HAVE_SPIRV_OPT\n')
        end = source.index('\n#endif', start)
        body = source[start:end].replace(
            'honor_gt_pro_driver(readback_model, properties)',
            'honor_gt_pro_driver(model, properties)')
        fixture = r"""#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
struct Properties { unsigned vendorID; unsigned deviceID; unsigned driverVersion;
                    const char *deviceName; } properties;
using VkPhysicalDeviceProperties = Properties;
struct Config { const char *shader_directory; } cfg;
static bool honor_inline_enabled = false;
static void xbg_logf(const char *, ...) {}
""" + gate + r"""
static bool decide(const char *profile, const char *model, unsigned vendor,
                   unsigned device_id, unsigned driver, const char *device,
                   const char *directory) {
    setenv("FFRS_PROFILE_TABLET", profile, 1);
    properties = {vendor, device_id, driver, device};
    cfg.shader_directory = directory;
""" + body + r"""
    return honor_inline_enabled;
}
int main(int argc, char **argv) {
    if (argc != 2) return 1;
    const std::string shaders = std::string(argv[1]) + "/shaders";
    const char *honor = "ROD2-W69";
    if (decide("0", honor, 0x5143, 0x43030b00, 0x802fa02e,
               "Adreno (TM) 735", shaders.c_str())) return 2;
    if (decide("1", honor, 0x13b5, 0x43030b00, 0x802fa02e,
               "Adreno (TM) 735", shaders.c_str())) return 3;
    if (decide("1", "ROD2-W690", 0x5143, 0x43030b00, 0x802fa02e,
               "Adreno (TM) 735", shaders.c_str())) return 4;
    if (decide("1", honor, 0x5143, 0x43030b01, 0x802fa02e,
               "Adreno (TM) 735", shaders.c_str())) return 5;
    if (decide("1", honor, 0x5143, 0x43030b00, 0x802fa02f,
               "Adreno (TM) 735", shaders.c_str())) return 6;
    if (decide("1", honor, 0x5143, 0x43030b00, 0x802fa02e,
               "Adreno (TM) 7350", shaders.c_str())) return 7;
    if (!decide("1", honor, 0x5143, 0x43030b00, 0x802fa02e,
                "Adreno (TM) 735", shaders.c_str())) return 8;
    FILE *marker = fopen((std::string(argv[1]) + "/gfx-honor-inline").c_str(), "wb");
    if (!marker) return 9;
    fputs("0", marker); fclose(marker);
    if (decide("1", honor, 0x5143, 0x43030b00, 0x802fa02e,
               "Adreno (TM) 735", shaders.c_str())) return 10;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'test.cpp').write_text(fixture)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test'), str(path)], check=True)

        depth_anchor = source.index('// Adreno 735: reusing the open depth/stencil pass flickers')
        depth_end = source.index('xbg_logf("NVN depth-aspect sample reuse=', depth_anchor)
        depth_gate = source[depth_anchor:depth_end]
        self.assertIn('honor_gt_pro_driver(readback_model, properties)', depth_gate)
        self.assertNotIn('!strcmp(properties.deviceName,"Adreno (TM) 735")', depth_gate)


if __name__ == '__main__':
    unittest.main()
