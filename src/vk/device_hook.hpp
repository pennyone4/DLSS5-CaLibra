#pragma once

#include <vulkan/vulkan.h>

#include <filesystem>
#include <optional>
#include <vector>
#include <string>

namespace calibra::vk {
// What the detour learned about one device it saw being created.
struct DeviceRecord {
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  struct QueueFamily { uint32_t index; uint32_t count; VkDeviceQueueCreateFlags flags; };
  std::vector<QueueFamily> queue_families;
  bool memory_win32 = false;     // VK_KHR_external_memory_win32 is on the device, whoever enabled it
  bool semaphore_win32 = false;  // VK_KHR_external_semaphore_win32
  bool timeline = false;         // timeline semaphores
  bool adjusted = false;         // CaLibra added something to this device
  // Why NR cannot order on the GPU, when it cannot: the complete reason ("the game's device was created without
  // VK_KHR_external_semaphore_win32 because ..."). Empty for a device with all three.
  std::string not_adjusted;
  VkInstance instance = VK_NULL_HANDLE;
  bool ngx_ready = false;
  bool ext_buffer_device_address = false;  // native NR must resolve the EXT query and use its allocation rules on this device
  std::string ngx_missing;
  bool storage_extended_supported = false;
  bool storage_extended_enabled = false;
  // The first queue family the game created a queue in that supports graphics, the family of ReShade's effect queue (its primary graphics
  // queue, vulkan_hooks_device.cpp:138-152, 762-767); UINT32_MAX when there is none or the loader could not tell.
  uint32_t graphics_family = UINT32_MAX;
};

class DeviceHook {
 public:
  // create_device(vulkan) (ReShade 6.8 raises it in every vkCreateInstance, before any device exists), and AddonInit of a ReShade older than 6.8 when
  // vulkan-1.dll is loaded. Returns the reason on failure, nullopt once installed (also when it already was).
  static std::optional<std::string> Install();
  [[nodiscard]] static bool Installed();
  static void Configure(bool adjust, bool adjust_ngx, bool native_nr_chosen, bool native_nr_latched, bool reshade_adds_memory_win32,
                        std::filesystem::path pending_marker);
  // A copy of what the detour recorded for `device`; nullopt for a device it never saw.
  [[nodiscard]] static std::optional<DeviceRecord> Find(VkDevice device);
  static bool NotePresent(VkDevice device);
  // destroy_device: the record goes. A device still counting toward the marker takes its share away, and the marker goes with the last one;
  // another live, unproven adjusted device keeps it. Takes no ReShade call.
  static void NoteDestroyed(VkDevice device);
  static void NoteProcessExit();
  // What a marker left by the last start asks for (two tiers).
  enum class MarkerVerdict {
    NONE,        // no marker (or not the process's first call)
    NGX_OFF,
    ADJUST_OFF,
  };
  // AddonInit (the first call of the process only; later ones say NONE): a marker left by the last start means an adjusted device never presented
  // and never went. When one was left, it is deleted and later devices get the matching "CaLibra turned ... off" reason.
  [[nodiscard]] static MarkerVerdict CheckMarker(const std::filesystem::path& pending_marker);
#if defined(_WIN64)
  // 64-bit only: Install also detours the loader's vkEnumeratePhysicalDevices, vkEnumeratePhysicalDeviceGroups (the
  // instance native NR's VULKAN_Init_Ext2 needs) and vkDestroyDevice. Empty once all three are in; else why not (native NR is then unavailable).
  [[nodiscard]] static std::string NativeHooksError();
  static void SetDestroyCallback(void (*callback)(VkDevice device));
  // create_device(vulkan), in each vkCreateInstance, with the app's API version as ReShade codes it (major << 12 | minor << 8). ReShade appends
  // VK_KHR_push_descriptor to a device of an instance below 1.4; the latest instance's version decides (0, none seen yet, reads below 1.4).
  static void NoteInstanceApiVersion(uint32_t api_version);
#endif
};

}  // namespace calibra::vk
