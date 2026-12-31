#pragma once

#include <Windows.h>

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ngx_hooks/feature_registry.hpp"
#include "ngx_hooks/ngx_api.hpp"
#include "nr/ngx.hpp"

namespace calibra::ngx_hooks {
// One value the create hook changed on the game's parameter block, with the game's own value to
// put back (0 when the game never set it: NGX's default for every key CaLibra overrides).
struct SavedParameter {
  enum class Type : uint8_t {
    INT,
    UINT,
  };
  const char* key = nullptr;
  Type type = Type::INT;
  int64_t value = 0;
};

// Writes the saved values back, last change first, with the type each was read with.
void RestoreParameters(NVSDK_NGX_Parameter* parameters, std::span<const SavedParameter> saved);

// One hooked CreateFeature call as the observer sees it.
struct CreateCall {
  NgxApi api = NgxApi::D3D12;
  ID3D12GraphicsCommandList* list = nullptr;  // on Vulkan, the VkCommandBuffer; on Direct3D 11, the ID3D11DeviceContext
  VkDevice vk_device = VK_NULL_HANDLE;        // NVSDK_NGX_VULKAN_CreateFeature1's device; null otherwise
  NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_Reserved_Unknown;
  NVSDK_NGX_Parameter* parameters = nullptr;
  // The outermost call's return address. MinHook enters the detour by a jump, so this is the code
  // that called the export: the game, an interposer, or a runtime CaLibra loaded itself.
  const void* caller = nullptr;
  std::vector<SavedParameter> saved;  // BeforeCreate records every value it changes here
  bool override_rejected = false;     // the create failed with the overrides, so it ran again without them
  std::optional<CreateSnapshot> submitted;
};

// One hooked EvaluateFeature call before the original runs.
struct EvaluateCall {
  NgxApi api = NgxApi::D3D12;
  ID3D12GraphicsCommandList* list = nullptr;  // on Vulkan, the VkCommandBuffer; on Direct3D 11, the ID3D11DeviceContext
  const NVSDK_NGX_Handle* handle = nullptr;
  const NVSDK_NGX_Parameter* parameters = nullptr;
  ID3D12Resource* color = nullptr;
  uint8_t hudless_action = 0;
  void* hudless = nullptr;
  std::shared_ptr<const void> hudless_owner;
};

class NgxObserver {
 public:
  virtual ~NgxObserver() = default;
  // Before the original CreateFeature. May change `call->parameters`, recording each change in
  // `call->saved`; the detour restores them after the create.
  virtual void BeforeCreate(CreateCall* call) = 0;
  // After the original CreateFeature, also when it failed (`handle` is then null).
  virtual void AfterCreate(const CreateCall& call, NVSDK_NGX_Handle* handle, NVSDK_NGX_Result result) = 0;
  virtual void BeforeEvaluate(EvaluateCall* /*call*/) {}
  virtual void OnColorSwapRejected(NgxApi /*api*/, ID3D12GraphicsCommandList* /*list*/, const NVSDK_NGX_Handle* /*handle*/) {}
  // After the original EvaluateFeature or EvaluateFeature_C, once per outermost call.
  virtual void AfterEvaluate(NgxApi api, ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                             const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Result result) = 0;
  // Before the original ReleaseFeature.
  virtual void BeforeRelease(NVSDK_NGX_Handle* handle) = 0;
  virtual void BeforeCoreShutdown(NgxApi /*api*/, void* /*device*/, const void* /*caller*/) {}
};

// `_nvngx.dll` or `nvngx.dll`, in any case: the NGX core file names CaLibra hooks.
[[nodiscard]] bool IsNgxCoreFileName(std::wstring_view file_name);

struct HookedModule {
  std::wstring file_name;
  HMODULE module = nullptr;
  bool evaluate_c = false;  // the module exports D3D12 EvaluateFeature_C, and it is hooked too
  bool d3d12 = false;       // the D3D12 entry points are hooked
  bool vulkan = false;      // the Vulkan entry points are hooked
  bool vulkan_shutdown = false;  // NVSDK_NGX_VULKAN_Shutdown1 is hooked (CaLibra releases NR on a device before it)
  bool d3d12_shutdown = false;   // NVSDK_NGX_D3D12_Shutdown1 is hooked (the same, on the game's Direct3D 12 device)
  bool d3d11 = false;               // the Direct3D 11 entry points are hooked
  bool d3d11_shutdown = false;      // NVSDK_NGX_D3D11_Shutdown1 is hooked
  bool d3d11_shutdown_all = false;
};

// The hooked APIs of `module` for the log: "Direct3D 12, Direct3D 11 and Vulkan", "Direct3D 12 and Vulkan", "Direct3D 11", ...
[[nodiscard]] std::string HookedApis(const HookedModule& module);

// True on a thread inside the original NVSDK_NGX_VULKAN_EvaluateFeature(_C) of an
// outermost hooked call, so a ReShade event raised by NGX's own commands (a pipeline bind) can tell it came from DLSS. One TLS read.
[[nodiscard]] bool InsideVulkanEvaluate();

class HookInstaller {
 public:
  static constexpr size_t MAX_MODULES = 8u;

  HookInstaller() = default;
  ~HookInstaller();
  HookInstaller(const HookInstaller&) = delete;
  HookInstaller& operator=(const HookInstaller&) = delete;

  // Starts MinHook, pins CaLibra, registers the DLL-load notification and hooks every NGX core
  // loaded now. False, with `error` set, when MinHook cannot start or another installer runs.
  bool Start(NgxObserver* observer, std::string* error);
  void Poll();
  // Hooks every loaded NGX core copy that is not hooked yet; returns how many were newly hooked.
  size_t Scan();
  // Test cleanup: unhooks everything, drops the observer and the notification, stops MinHook. The
  // add-on never calls it; its hooks live as long as the process.
  void Shutdown();

  [[nodiscard]] bool Started() const;
  [[nodiscard]] std::vector<HookedModule> Modules() const;

 private:
  struct Installed {
    HookedModule module;
    std::vector<void*> exports;  // the export addresses whose calls reach CaLibra
    std::vector<void*> targets;  // what MinHook hooks for them: the export, or what another tool's patch on it leads to
    std::vector<void*> hooked;
    // By entry point, where the calls `hooked` takes go on: MinHook's trampoline, or past another copy's hook further on (null where this module's
    // hook is not the one there).
    std::vector<void*> originals;
    std::vector<std::vector<void*>> ways;
    std::vector<std::vector<void*>> other_ways;  // the same for every other function the module exports, where a tool patched one
    size_t slot = 0;             // the DETOURS/g_originals index; never reused while poisoned
  };

  // Installs one previously unknown module while mutex_ is held; rejection records it for subsequent scans.
  bool InstallSlot(HMODULE module, const std::wstring& file_name);
  size_t ScanLocked();

  mutable std::shared_mutex mutex_;
  std::vector<Installed> installed_;
  std::vector<HMODULE> rejected_;  // NGX-named modules that cannot be hooked; never retried
  std::vector<std::vector<void*>> rejected_ways_;  // the ways behind patches on the functions of those CaLibra read before it gave up
  std::atomic<bool> pending_{false};
  void* notification_cookie_ = nullptr;
  bool started_ = false;
};

}  // namespace calibra::ngx_hooks
