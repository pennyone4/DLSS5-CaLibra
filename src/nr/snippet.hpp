#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "nr/ngx.hpp"
#include "nr/session_status.hpp"

namespace calibra::nr {
inline constexpr uint64_t APPLICATION_ID = 0x876232cULL;

// Set while CaLibra's NR runtime is loaded, so other NR hosts can see it.
inline constexpr wchar_t CALIBRA_NR_RUNTIME_MARKER[] = L"CALIBRA_NR_RUNTIME_LOADED";

// True for a runtime module CaLibra mapped: the loaded Snippet's, or one a device loss abandoned
// (Abandon keeps it mapped). Thread-safe; the NGX hooks call it from game threads.
[[nodiscard]] bool IsCalibraRuntimeModule(HMODULE module);

[[nodiscard]] std::vector<std::filesystem::path> MappedRuntimeCopies(const std::filesystem::path& snippet_path,
                                                                    bool (*is_own)(HMODULE) = &IsCalibraRuntimeModule);

// How many times Snippet::Load has run in this process, whatever it returned. A cached MappedRuntimeDecision is stale once this moves.
[[nodiscard]] uint64_t SnippetLoadCount();

enum class MappedRuntimeRule : uint8_t {
  NONE,       // no foreign copy is mapped
  LOAD_OWN,
  SAME_FILE,
};

struct MappedRuntimeDecision {
  MappedRuntimeRule rule = MappedRuntimeRule::NONE;
  std::filesystem::path same_file;            // the first copy that is the snippet's file; empty unless SAME_FILE
  std::vector<std::filesystem::path> others;  // the copies that are other files
};

// Pure. A copy is the same file when std::filesystem::equivalent says so, or fails to say anything: a path that cannot be
// compared is refused like the same file, because loading it could hand back a module that is already initialised.
[[nodiscard]] MappedRuntimeDecision DecideMappedRuntime(const std::filesystem::path& snippet_path,
                                                        const std::vector<std::filesystem::path>& copies);

struct SnippetConfig {
  std::filesystem::path snippet_path;           // the user's nvngx_dlssnr.dll
  std::filesystem::path application_data_path;  // NGX core app data, used only if CaLibra initialises the core
  std::filesystem::path core_path_override;     // optional explicit _nvngx.dll
  bool allow_core_force_load = true;            // games without DLSS have no NGX core loaded
  bool enable_snippet_log = true;               // route a verified snippet layout's log callback into nr::Log
  bool initialize_core_for_device = false;
};

// The game's Vulkan device and the loader's exports (the game's own chain, ReShade's layer included).
struct VulkanBinding {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;
  PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
};

enum class SnippetState : uint8_t {
  UNLOADED,
  LOADED,
  BOUND,
};

// Which API a BOUND Snippet serves: one API and one device per Snippet.
enum class SnippetApi : uint8_t {
  NONE,
  D3D12,
  VULKAN,
};

// Pure: classifies a Win32 LoadLibraryW failure code into a permanent file problem or NONE (retryable).
[[nodiscard]] RuntimeLoadProblem ClassifyLoadLibraryError(uint32_t os_error) noexcept;

class Snippet {
 public:
  Snippet() = default;
  ~Snippet();
  Snippet(const Snippet&) = delete;
  Snippet& operator=(const Snippet&) = delete;

  // LoadLibrary + export resolution + identity spoof (+ snippet log hook).
  [[nodiscard]] NVSDK_NGX_Result Load(const SnippetConfig& config);
  // Adopts a loaded NGX core or force-loads and initialises one, then calls
  // the snippet's NVSDK_NGX_D3D12_Init_Ext for `device`.
  [[nodiscard]] NVSDK_NGX_Result Bind(ID3D12Device* device);
  [[nodiscard]] NVSDK_NGX_Result BindVulkan(const VulkanBinding& binding);
  // The vkDestroyDevice detour, before the device goes: shut down the core's initialisation on a device CaLibra initialised it on (the core's
  // two-argument Shutdown1), and forget the device (a new VkDevice at the same address is a new device). Nothing for any other device.
  static void ForgetVulkanDevice(VkDevice device);
  // NR's context on `device` is torn down, NR unloaded, the device still held: shut down the core's initialisation on it if CaLibra initialised it
  // (the core's two-argument Shutdown1), so nothing of the core's outlives the device. Nothing for a device CaLibra did not initialise it on.
  static void ShutdownD3D12Core(ID3D12Device* device);
  // Snippet Shutdown1, identity restore, FreeLibrary. A core that CaLibra
  // initialised stays loaded and initialised for the device's lifetime.
  void Unload();
  void Abandon();

  [[nodiscard]] NVSDK_NGX_Parameter* AllocateParameters() const;
  void DestroyParameters(NVSDK_NGX_Parameter* parameters) const;
  [[nodiscard]] NVSDK_NGX_Result CreateFeature(
      ID3D12GraphicsCommandList* list, NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle, std::string* network = nullptr) const;
  [[nodiscard]] NVSDK_NGX_Result EvaluateFeature(
      ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters) const;
  // The Vulkan binding's create and evaluate on a command buffer. A distinct name rather than an overload: `nullptr` must stay
  // unambiguous for the Direct3D 12 forwarders above. Both refuse (FAIL_NotInitialized) unless bound to Vulkan.
  [[nodiscard]] NVSDK_NGX_Result CreateFeatureVulkan(
      VkCommandBuffer buffer, NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle, std::string* network = nullptr) const;
  [[nodiscard]] NVSDK_NGX_Result EvaluateFeatureVulkan(
      VkCommandBuffer buffer, const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters) const;
  // Shared by both bindings: the export it calls is the bound API's own.
  [[nodiscard]] NVSDK_NGX_Result ReleaseFeature(NVSDK_NGX_Handle* handle) const;
  // Bytes reported by the snippet's DLSSNRGetStatsCallback; nullopt when unavailable.
  [[nodiscard]] std::optional<uint64_t> QueryAllocatedBytes() const;

  [[nodiscard]] SnippetState State() const { return state_; }
  [[nodiscard]] SnippetApi Api() const { return api_; }
  [[nodiscard]] HMODULE Module() const { return module_; }
  [[nodiscard]] ID3D12Device* Device() const { return device_; }
  [[nodiscard]] VkDevice VulkanDevice() const { return vk_device_; }
  [[nodiscard]] const std::filesystem::path& CorePath() const { return core_path_; }
  [[nodiscard]] bool CoreInitializedByCalibra() const { return core_initialized_by_calibra_; }
  [[nodiscard]] bool LegacyRuntime() const { return legacy_runtime_; }
  [[nodiscard]] RuntimeLoadProblem LastLoadProblem() const { return last_load_problem_; }
  [[nodiscard]] uint32_t LastLoadOsError() const { return last_load_os_error_; }

 private:
  bool AttachCore(ID3D12Device* device);
  bool AttachVulkanCore(const VulkanBinding& binding);
  void ReleaseCore();
  void PrepareStats();
  void RestorePatches();

  SnippetConfig config_;
  SnippetState state_ = SnippetState::UNLOADED;
  SnippetApi api_ = SnippetApi::NONE;
  bool abandoned_ = false;  // Abandon() ran: this instance refuses to Load() again
  bool legacy_runtime_ = false;
  RuntimeLoadProblem last_load_problem_ = RuntimeLoadProblem::NONE;  // Kept across Unload() so failed BindVulkan preserves the cause.
  uint32_t last_load_os_error_ = 0u;
  HMODULE module_ = nullptr;
  ID3D12Device* device_ = nullptr;
  VkDevice vk_device_ = VK_NULL_HANDLE;

  // Snippet exports.
  void* init_ext_ = nullptr;
  void* create_feature_ = nullptr;
  void* evaluate_feature_ = nullptr;
  void* release_feature_ = nullptr;
  void* shutdown_ = nullptr;
  void* populate_parameters_ = nullptr;
  // The Vulkan exports (null when the snippet has none; only BindVulkan requires them). BindVulkan makes release_feature_,
  // shutdown_ and populate_parameters_ above the Vulkan ones.
  void* vk_init_ext2_ = nullptr;
  void* vk_create_feature_ = nullptr;
  void* vk_evaluate_feature_ = nullptr;
  void* vk_release_feature_ = nullptr;
  void* vk_shutdown_ = nullptr;
  void* vk_populate_parameters_ = nullptr;

  // NGX core (parameter provider).
  HMODULE core_module_ = nullptr;
  std::filesystem::path core_path_;
  bool core_initialized_by_calibra_ = false;
  void* allocate_parameters_ = nullptr;
  void* destroy_parameters_ = nullptr;

  // Stats.
  NVSDK_NGX_Parameter* stats_parameters_ = nullptr;
  void* stats_callback_ = nullptr;
};

}  // namespace calibra::nr
