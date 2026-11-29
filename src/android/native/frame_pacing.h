#ifndef SNK_ANDROID_FRAME_PACING_H
#define SNK_ANDROID_FRAME_PACING_H

#include <android/native_window.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif
int ffrs_frame_pacing_requested(void);
int ffrs_frame_pacing_active(void);
int ffrs_frame_pacing_device_extensions(VkPhysicalDevice physical, uint32_t count,
                                        VkExtensionProperties *available);
int ffrs_frame_pacing_start(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                            uint32_t family, VkSwapchainKHR swapchain, ANativeWindow *window);
VkResult ffrs_frame_pacing_present(VkQueue queue, const VkPresentInfoKHR *present);
void ffrs_frame_pacing_stop(VkDevice device, VkSwapchainKHR swapchain);
void ffrs_frame_pacing_destroy_device(VkDevice device);
#ifdef __cplusplus
}
#endif
#endif
