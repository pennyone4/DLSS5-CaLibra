#pragma once

#include <span>
#include <string>
#include <vector>

namespace calibra::vk {
// The pure part of CaLibra's vkCreateDevice adjustment, shared by the hook-timing probe and production detour. No Vulkan call and no
// Vulkan header here, so it compiles and tests in both halves.
struct DeviceAdjustmentInput {
  std::span<const char* const> enabled;    // the app's ppEnabledExtensionNames
  std::span<const std::string> offered;    // vkEnumerateDeviceExtensionProperties(physical, nullptr, ...)
  bool vulkan12_features = false;          // VkPhysicalDeviceVulkan12Features in the pNext chain
  bool timeline_features = false;          // VkPhysicalDeviceTimelineSemaphoreFeatures in the pNext chain
  bool adjust = true;                      // AdjustVulkanDevices, and not turned off by the pending marker
  bool reshade_adds_memory_win32 = false;  // ReShade >= 6.8 appends VK_KHR_external_memory_win32 to every device itself
  // 64-bit only (the 32-bit half passes false): NGX's four device extensions and bufferDeviceAddress, with `adjust`, for native NR.
  bool add_ngx = false;
  bool reshade_adds_push_descriptor = false;
  bool buffer_device_address_features = false;   // VkPhysicalDeviceBufferDeviceAddressFeatures (or the EXT one) in the pNext chain
  bool buffer_device_address_supported = false;
};

struct DeviceAdjustment {
  std::vector<const char*> added;        // static names to append; each offered and absent from `enabled`
  std::vector<const char*> ngx_added;
  bool chain_timeline_features = false;  // prepend VkPhysicalDeviceTimelineSemaphoreFeatures{timelineSemaphore = TRUE}
  bool memory_win32 = false;             // what the device will have, whoever enabled it
  bool semaphore_win32 = false;
  bool timeline = false;
  bool presents = false;
  // Prepend VkPhysicalDeviceBufferDeviceAddressFeatures{bufferDeviceAddress = TRUE}, in front of the timeline struct when both are.
  bool chain_buffer_device_address = false;
  bool chain_ext_buffer_device_address = false;
};

[[nodiscard]] DeviceAdjustment BuildDeviceAdjustment(const DeviceAdjustmentInput& input);

}  // namespace calibra::vk
