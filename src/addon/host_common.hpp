#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "addon/launchpad_link.hpp"
#include "addon/motion_link_host.hpp"
#include "addon/removal_latch.hpp"
#include "addon/reshade_api.hpp"
#include "addon/reshade_vk_host.hpp"
#include "addon/session_memory.hpp"
#include "addon/calibra_catch.hpp"
#include "nr/log.hpp"
#include "ui/calibra_theme.hpp"
#include "ui/calibra_widgets.hpp"
#include "ui/home_console.hpp"
#include "ui/look_presets.hpp"
#include "ui/overlay.hpp"
#include "ui/settings.hpp"
#include "ui/standalone_lifecycle.hpp"
#include "ui/vertical_layout.hpp"
#include "vk/device_hook.hpp"

namespace calibra::addon::host {
namespace api = reshade::api;

// The name ReShade shows in its Add-ons list (the NAME export of both add-ons).
inline constexpr char ADDON_NAME[] = "CaLibra";
// The description ReShade shows beside it (the DESCRIPTION export of both add-ons).
inline constexpr char ADDON_DESCRIPTION[] =
    "CaLibra: NVIDIA DLSS Neural Rendering (DLSS-NR) add-on for ReShade with precision tone/detail shaping, multi-API compatibility, and real-time controls.";
// The title of the add-on's overlay tab.
inline constexpr char OVERLAY_TITLE[] = "CaLibra";

// Why the vkCreateDevice hook is not installed: logged once from create_device(vulkan), or a startup warning; the argument is the reason.
inline constexpr char VK_DEVICE_HOOK_FAILED_LINE[] = "Vulkan: the vkCreateDevice hook could not be installed: {}";
// The startup warning when the Vulkan device pending marker of the last start is still there.
inline constexpr std::string_view VK_ADJUSTMENT_OFF_WARNING =
    "Vulkan device adjustment turned off (AdjustVulkanDevices = 0): the last start with it did not reach its first frame";

// The technique a preset enables to place NR among its effects (fx/CaLibra.fx).
inline constexpr char MARKER_TECHNIQUE[] = "CaLibra";
// ReShade's handle of no technique.
inline constexpr api::effect_technique NO_TECHNIQUE{};
// ReShade.ini's Enabled changed under the add-on; the argument is the ini's spelling of the new value.
inline constexpr char ENABLED_FROM_INI_LINE[] = "Enabled set to {} in ReShade.ini";
inline constexpr uint32_t ENABLED_INI_ON = 1u;
inline constexpr uint32_t ENABLED_INI_OFF = 0u;
// The e2e runner sets StartEnabled=1 to skip the normal warmup.
inline constexpr char START_ENABLED_KEY[] = "StartEnabled";
inline constexpr char START_DISABLED_LINE[] = "NR starts disabled: Enabled was 1 in ReShade.ini and StartEnabled is off";

// Receives create_device(vulkan)'s instance API version (as ReShade codes it), or nothing: nullptr.
using InstanceApiVersionSink = void (*)(uint32_t api_version);

// Pins ReShade's module, once per add-on module, whenever CaLibra is pinned (the NGX hooks, the vkCreateDevice detour, the Streamline hooks).
// Best effort: false, logged, when it could not be pinned.
bool PinReshade(HMODULE reshade_module);
// ReShade's module was pinned (a second AddonInit then finds CaLibra still registered).
[[nodiscard]] bool ReshadePinned();
// The full path of `handle`'s module (nr::UndoStorageAlias applied); the game's executable for nullptr.
[[nodiscard]] std::filesystem::path ModulePath(HMODULE handle);
// The Vulkan loader is loaded in this process.
[[nodiscard]] bool VulkanLoaderLoaded();
// The API's name in the texts.
[[nodiscard]] std::string_view ApiName(api::device_api device_api);

// DllMain: outside ReShade the add-on refuses to load.
[[nodiscard]] inline bool RefusesLoad(DWORD reason) {
  return reason == DLL_PROCESS_ATTACH && reshade::internal::get_reshade_module_handle() == nullptr;
}
// DllMain: the process is ending (DLL_PROCESS_DETACH with a non-null reserved), not a FreeLibrary. What runs then takes no lock and allocates
// nothing: ExitProcess may have ended a thread that held one.
[[nodiscard]] inline bool ProcessEnding(DWORD reason, LPVOID reserved) { return reason == DLL_PROCESS_DETACH && reserved != nullptr; }
// The Vulkan device pending marker: next to the removal-latch marker, per game executable, with its own extension.
[[nodiscard]] std::filesystem::path VkDevicePendingMarkerPath(const std::filesystem::path& state_directory, const std::filesystem::path& game_exe_path);

// The pending marker's verdict that the last start with an adjusted Vulkan device never reached its first frame: the adjustment goes
// (AdjustVulkanDevices = 0, with its startup latch), saved now. Returns the startup warning that says so.
template <class State>
std::string_view TurnDeviceAdjustmentOff(State& state) {
  state.settings.startup_latches |= ui::Settings::LATCH_VK_DEVICE;
  state.settings.adjust_vulkan_devices = false;
  ui::SaveSettings(state.settings, &state.config);
  return VK_ADJUSTMENT_OFF_WARNING;
}

// Installs the vkCreateDevice hook. On failure the reason is kept in `vk_hook_error` (an unseen device's Details line says why), under its
// leaf lock, never the add-on's, and returned.
template <class State>
std::optional<std::string> InstallDeviceHook(State& state) {
  std::optional<std::string> error = vk::DeviceHook::Install();
  if (error) {
    const std::scoped_lock error_lock(state.vk_hook_error_mutex);
    state.vk_hook_error = *error;
  }
  return error;
}

template <class State>
bool InstallDeviceHookWithoutVulkanEvents(State& state, bool reshade_vulkan_events, std::vector<std::string>* warnings) {
  if (reshade_vulkan_events || !VulkanLoaderLoaded()) return false;
  if (const std::optional<std::string> error = InstallDeviceHook(state)) {
    warnings->push_back(std::format(VK_DEVICE_HOOK_FAILED_LINE, *error));
    return false;
  }
  return true;
}

template <auto& STATE, InstanceApiVersionSink NOTE_INSTANCE_API_VERSION>
bool OnCreateDevice(api::device_api device_api, uint32_t& api_version) {
  if (device_api == api::device_api::vulkan) {
    try {
      if constexpr (NOTE_INSTANCE_API_VERSION != nullptr) {
        NOTE_INSTANCE_API_VERSION(api_version);
      }
      if (const std::optional<std::string> error = InstallDeviceHook(*STATE)) {
        static std::atomic<bool> logged = false;
        if (!logged.exchange(true)) {
          nr::Logf(nr::LogLevel::WARN, VK_DEVICE_HOOK_FAILED_LINE, *error);
        }
      } else {
        PinReshade(reshade::internal::get_reshade_module_handle());  // the detour pinned CaLibra, so ReShade stays loaded next to it
      }
    }
    CALIBRA_CATCH("create_device", false)
    return false;
  }
  if (device_api != api::device_api::d3d9) return false;
  try {
    const std::unique_lock lock(STATE->mutex);
    return STATE->front->CreateDevice(device_api, api_version, STATE->settings.use_d3d9ex);
  }
  CALIBRA_CATCH("create_device", false)
}

inline std::optional<bool> ReadConfigBool(const ui::ConfigStore& config, std::string_view key) {
  const auto value = config.Get(key);
  return value ? ui::ParseBoolSetting(*value) : std::nullopt;
}

template <class State>
void InitSessionMemory(State& state, const std::filesystem::path& state_directory,
                       const std::filesystem::path& game_exe_path) {
  state.session_pending_marker = LatchMarkerPath(state_directory, game_exe_path).replace_extension(SESSION_PENDING_EXTENSION);
  const auto init = state.session_memory.Init(state.settings, ReadConfigBool(state.config, START_ENABLED_KEY),
                                               LatchMarkerExists(state.session_pending_marker));
  state.settings.enabled = init.live_enabled;
  if (init.write_disabled_to_ini) state.config.Set(ui::ENABLED_KEY, "0");
  if (init.delete_stale_marker) DeleteLatchMarker(state.session_pending_marker);
  state.poller.Seen(init.poller_seen_enabled);
  state.ui_memory = {.dock_collapsed = ReadConfigBool(state.config, UI_DOCK_COLLAPSED_KEY).value_or(false),
                     .pinned = ReadConfigBool(state.config, UI_PINNED_KEY).value_or(false)};
  ApplyStartupUiMemory(&state.overlay, state.ui_memory);
  if (init.recovered_from_crash) {
    nr::Log(nr::LogLevel::WARN, "NR starts disabled: the previous automatic start did not confirm");
  } else if (state.session_memory.Phase() == SessionPhase::WarmupAutoEnable) {
    nr::Log(nr::LogLevel::INFO, "NR will start automatically after the primary swap chain warms up");
  } else if (init.write_disabled_to_ini) {
    nr::Log(nr::LogLevel::INFO, START_DISABLED_LINE);
  }
}

template <class State>
void SyncUiSessionMemoryLocked(State& state, bool defaults_restored = false) {
  const auto delta = ComputeUiMemoryUpdate(state.overlay, defaults_restored, &state.ui_memory);
  ui::WriteUiSessionMemoryDelta(delta, state.ui_memory, UI_DOCK_COLLAPSED_KEY, UI_PINNED_KEY, &state.config);
}

template <class State>
void SaveSessionSettingsLocked(State& state) {
  const auto disk = state.session_memory.SettingsForDisk(state.settings);
  const uint32_t forced_mask = std::exchange(state.overlay.force_save_pass_mask, 0u);
  ui::SaveSettingsWithForcedPasses(disk, &state.config, forced_mask);
  state.poller.Seen(disk.enabled);
}

template <class State>
void ObserveSessionSettingsLocked(State& state) {
  const bool notice_before = state.session_memory.CrashNoticeActive();
  state.session_skip_nr_sample |= state.session_memory.OnUserSettingsChanged(state.settings).reset_nr_sample;
  state.overlay_cache.view_dirty |= notice_before != state.session_memory.CrashNoticeActive();
}

template <class State>
void RestoreSessionDefaultsLocked(State& state) {
  if (!std::exchange(state.overlay.defaults_restored, false)) return;
  state.overlay.dock_collapsed = false;
  state.overlay.top_island_pinned = false;
  state.session_skip_nr_sample |= state.session_memory.OnDefaultsRestored(state.settings).reset_nr_sample;
  state.overlay_cache.view_dirty = true;
  SyncUiSessionMemoryLocked(state, true);
}

template <class State>
bool SetSessionPendingMarkerArmed(State& state) {
  const bool armed = WriteSessionPendingMarker(state.session_pending_marker, "automatic NR start awaiting confirmation");
  state.session_pending_marker_armed.store(armed, std::memory_order_release);
  return armed;
}

template <class State>
void ClearSessionPendingMarkerLocked(State& state) {
  if (!state.session_pending_marker_armed.load(std::memory_order_relaxed)) return;
  if (DeleteFileW(state.session_pending_marker.c_str()) != FALSE || GetLastError() == ERROR_FILE_NOT_FOUND) {
    state.session_pending_marker_armed.store(false, std::memory_order_release);
  }
}

// Called under the existing Present lock and only while the session state machine needs a frame.
// Returns true when the caller must publish the automatic enable to the live pipeline.
template <class State>
[[nodiscard]] bool TickSessionMemoryLocked(State& state, api::device* device, api::swapchain* swapchain,
                                           std::chrono::steady_clock::time_point now, bool nr_applied) {
  const auto back_buffer = swapchain->get_current_back_buffer();
  const auto desc = back_buffer.handle != 0u ? device->get_resource_desc(back_buffer) : api::resource_desc{};
  const bool skip_sample = std::exchange(state.session_skip_nr_sample, false);
  const auto tick = state.session_memory.OnPrimaryPresent(state.settings, now, desc.texture.width, desc.texture.height,
                                                           nr_applied && !skip_sample);
  if (tick.persist_confirmed) SaveSessionSettingsLocked(state);
  if (tick.delete_startup_marker) ClearSessionPendingMarkerLocked(state);
  if (!tick.arm_auto_enable) return false;
  if (tick.write_startup_marker && !SetSessionPendingMarkerArmed(state)) {
    // A failed marker must leave startup safely disabled on this run and the next.
    state.session_memory.OnExternalEnabledOverride(false, state.settings);
    state.config.Set(ui::ENABLED_KEY, "0");
    state.poller.Seen(false);
    return false;
  }
  state.settings.enabled = true;
  state.overlay_cache.view_dirty = true;
  return true;
}

template <class State>
void AddSessionCrashNoticeLocked(const State& state, ui::OverlayView& view) {
  if (state.session_memory.CrashNoticeActive()) {
    view.safety_locks.push_back({SESSION_CRASH_LOCK_FEATURE, std::string(SESSION_CRASH_LOCK_REASON), nullptr, false, false});
  }
}

template <class State>
void PollEnabled(State& state, std::chrono::steady_clock::time_point now) {
  const std::optional<bool> enabled_in_config = state.poller.Poll(now, [&state]() -> std::optional<bool> {
    return ReadConfigBool(state.config, ui::ENABLED_KEY);
  });
  if (enabled_in_config) {
    state.settings.enabled = *enabled_in_config;
    state.session_skip_nr_sample |= state.session_memory.OnExternalEnabledOverride(*enabled_in_config, state.settings).reset_nr_sample;
    state.overlay_cache.view_dirty = true;
    nr::Logf(nr::LogLevel::INFO, ENABLED_FROM_INI_LINE, (*enabled_in_config ? ENABLED_INI_ON : ENABLED_INI_OFF));
    state.front->SettingsChanged(state.settings);
  }
}

// A Vulkan device's present until DeviceHook::NotePresent has finished counting. Before the selector, like the 9Ex marker: the second present
// event of an adjusted device deletes the pending marker.
template <class Entry>
void CountVulkanPresent(Entry& entry, api::device* device) {
  if (!entry.vk_presents_counted) {
    entry.vk_presents_counted = vk::DeviceHook::NotePresent(VulkanHandleOf<VkDevice>(device->get_native()));
  }
}

// The presenting queue, and the effect runtime of the presenting swap chain (null while it has none).
template <class Entry>
void BindPresentRuntime(Entry& entry, const std::vector<api::effect_runtime*>& runtimes, api::command_queue* queue, api::swapchain* swapchain) {
  entry.queue = queue;
  entry.runtime = nullptr;
  for (api::effect_runtime* const runtime : runtimes) {
    if (runtime->get_native() == swapchain->get_native()) {
      entry.runtime = runtime;
      break;
    }
  }
}

template <class Entry>
void BindPresentQueues(Entry& entry, api::command_queue* queue, api::swapchain* swapchain, bool effect_queue) {
  if (effect_queue) {
    entry.present_queue = queue;
    entry.queue = (entry.runtime != nullptr ? entry.runtime->get_command_queue() : nullptr);
  }
  entry.back_buffer = swapchain->get_current_back_buffer();
}

template <class Entry>
std::optional<MotionLinkStep> LinkMotion(Entry& entry, ui::MotionVectorSource motion_vectors, bool d3d9, std::chrono::steady_clock::time_point now) {
  entry.marker = NO_TECHNIQUE;
  if (entry.runtime == nullptr || !entry.runtime->get_effects_state()) return std::nullopt;
  // find_technique finds nothing while effects are still loading: NR then runs before effects.
  const api::effect_technique technique = entry.runtime->find_technique(nullptr, MARKER_TECHNIQUE);
  if (technique != NO_TECHNIQUE && entry.runtime->get_technique_state(technique)) {
    entry.marker = technique;
  }
  const bool launchpad_here = (!d3d9 || LAUNCHPAD_ON_D3D9);
  const bool lumenite_here = (!d3d9 || LUMENITE_ON_D3D9);
  if (!launchpad_here && !lumenite_here) return std::nullopt;
  if (entry.link_runtime != entry.runtime) {
    entry.motion_links.Reset();
    entry.link_runtime = entry.runtime;
    entry.link_preset_path.clear();
  }
  return UpdateMotionLinks(&entry.motion_links, entry.runtime, technique, (entry.marker != NO_TECHNIQUE), motion_vectors, launchpad_here,
                           lumenite_here, now);
}

// Setup's Launchpad and Lumenite readiness and CaLibra.fx's compiled source from one present's link step, into a device record (the 64-bit
// entry, a HelperDevice).
template <class Target>
void NoteMotionLinkStep(const MotionLinkStep& step, Target* target) {
  target->launchpad_ready = step.launchpad_ready;
  target->lumenite_ready = step.lumenite_ready;
  target->calibra_mv_lumenite = step.calibra_mv_lumenite;
  target->calibra_mv_source = step.compiled;
}

// Lightweight D3D12 fence guard for ReShade 6.8's 4-slot ImGui vertex/index upload ring.
// Uses pure COM vtable calls (no d3d12.lib link dependency) and stays zero-overhead when overlay is inactive.
class D3d12OverlayFenceRegistry {
 public:
  ~D3d12OverlayFenceRegistry() {
    const std::scoped_lock lock(mutex_);
    for (auto& [dev, entry] : entries_) {
      (void)dev;
      if (entry.event != nullptr) {
        CloseHandle(entry.event);
        entry.event = nullptr;
      }
      entry.fence.Reset();
    }
    entries_.clear();
  }

  void BeforeOverlayDraw(api::effect_runtime* runtime, bool overlay_active) {
    if (!overlay_active || runtime == nullptr) return;
    api::device* const device = runtime->get_device();
    if (device == nullptr || device->get_api() != api::device_api::d3d12) return;

    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE ev = nullptr;
    uint64_t wait_target = 0u;
    {
      const std::scoped_lock lock(mutex_);
      Entry& entry = entries_[device];
      if (entry.fence == nullptr) {
        ID3D12Device* const d3d_dev = reinterpret_cast<ID3D12Device*>(device->get_native());
        if (d3d_dev == nullptr || FAILED(d3d_dev->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&entry.fence)))) {
          entry.fence.Reset();
          return;
        }
      }
      if (entry.event == nullptr) {
        entry.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (entry.event == nullptr) return;
      }
      wait_target = entry.tracker.ComputeWaitTarget(true);
      entry.signaled_needed = true;
      fence = entry.fence;
      ev = entry.event;
    }

    if (wait_target > 0u && fence != nullptr && ev != nullptr && fence->GetCompletedValue() < wait_target) {
      if (SUCCEEDED(fence->SetEventOnCompletion(wait_target, ev))) {
        WaitForSingleObject(ev, 100u);
      }
    }
  }

  void AfterReshadePresent(api::effect_runtime* runtime) {
    if (runtime == nullptr) return;
    api::device* const device = runtime->get_device();
    if (device == nullptr || device->get_api() != api::device_api::d3d12) return;

    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t sig = 0u;
    bool need_signal = false;
    {
      const std::scoped_lock lock(mutex_);
      const auto it = entries_.find(device);
      if (it == entries_.end()) return;
      need_signal = std::exchange(it->second.signaled_needed, false);
      if (need_signal && it->second.fence != nullptr) {
        fence = it->second.fence;
        sig = it->second.next_seq++;
      }
    }

    if (need_signal && fence != nullptr) {
      if (api::command_queue* const queue = runtime->get_command_queue(); queue != nullptr) {
        queue->flush_immediate_command_list();
        if (ID3D12CommandQueue* const native_q = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
            native_q != nullptr) {
          if (SUCCEEDED(native_q->Signal(fence.Get(), sig))) {
            const std::scoped_lock lock(mutex_);
            if (const auto it = entries_.find(device); it != entries_.end()) {
              it->second.tracker.RecordSignal(sig);
            }
          }
        }
      }
    }

    const std::scoped_lock lock(mutex_);
    if (const auto it = entries_.find(device); it != entries_.end()) {
      it->second.tracker.AdvancePresentSlot();
    }
  }

  void OnRuntimeReset(api::effect_runtime* runtime) {
    if (runtime == nullptr) return;
    api::device* const device = runtime->get_device();
    if (device == nullptr) return;
    const std::scoped_lock lock(mutex_);
    if (const auto it = entries_.find(device); it != entries_.end()) {
      it->second.tracker.OnRuntimeReset();
    }
  }

  void OnDeviceDestroyed(api::device* device) {
    if (device == nullptr) return;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE ev = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      const auto it = entries_.find(device);
      if (it == entries_.end()) return;
      fence = std::move(it->second.fence);
      ev = it->second.event;
      entries_.erase(it);
    }
    if (ev != nullptr) {
      CloseHandle(ev);
    }
  }

 private:
  struct Entry {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    ui::OverlayFenceTracker tracker;
    uint64_t next_seq = 1u;
    bool signaled_needed = false;
  };

  std::mutex mutex_;
  std::unordered_map<api::device*, Entry> entries_;
};

[[nodiscard]] inline D3d12OverlayFenceRegistry& OverlayFences() {
  static D3d12OverlayFenceRegistry registry;
  return registry;
}

// Aligns ReShade's [STYLE] Font & LatinFont to a vector system font before the first frame's build_font_atlas()
// so Simplified Chinese mode never falls back to 13px ProggyClean bitmap glyphs; never overwrites user overrides.
inline void EnsureReshadeVectorFonts(api::effect_runtime* runtime) {
  if (runtime == nullptr) return;
  static constexpr std::array<const char*, 3> kFontCandidates{
      "C:\\Windows\\Fonts\\msyh.ttc",
      "C:\\Windows\\Fonts\\msyh.ttf",
      "C:\\Windows\\Fonts\\simsun.ttc",
  };
  std::string chosen_utf8;
  for (const char* candidate : kFontCandidates) {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(candidate), ec) && !ec) {
      chosen_utf8 = candidate;
      break;
    }
  }
  if (chosen_utf8.empty()) return;

  const auto is_unset_or_empty = [runtime](const char* key) -> bool {
    size_t sz = 0u;
    if (!reshade::get_config_value(runtime, "STYLE", key, nullptr, &sz) || sz <= 1u) {
      return true;
    }
    std::string buf(sz, '\0');
    if (!reshade::get_config_value(runtime, "STYLE", key, buf.data(), &sz) || sz <= 1u) {
      return true;
    }
    return buf[0] == '\0';
  };

  if (is_unset_or_empty("Font")) {
    reshade::set_config_value(runtime, "STYLE", "Font", chosen_utf8.c_str());
  }
  if (is_unset_or_empty("LatinFont")) {
    reshade::set_config_value(runtime, "STYLE", "LatinFont", chosen_utf8.c_str());
  }
}

[[nodiscard]] inline std::optional<std::string> ReadReshadeConfigRaw(api::effect_runtime* rt,
                                                                     const char* section, const char* key) {
  size_t size = 0u;
  if (!reshade::get_config_value(rt, section, key, nullptr, &size) || size == 0u) return std::nullopt;
  std::string result(size, '\0');
  if (!reshade::get_config_value(rt, section, key, result.data(), &size)) return std::nullopt;
  result.resize(size);
  return result;
}

[[nodiscard]] inline uint32_t ReadReshadePlainOverlayVk(api::effect_runtime* runtime) {
  auto raw = ReadReshadeConfigRaw(runtime, "INPUT", "KeyOverlay");
  if (!raw && runtime != nullptr) raw = ReadReshadeConfigRaw(nullptr, "INPUT", "KeyOverlay");
  return ui::ParseReshadePlainOverlayVk(raw ? std::string_view(*raw) : std::string_view{});
}

inline void EnsureReshadeStandaloneDefaults(api::effect_runtime* runtime) {
  if (runtime == nullptr) return;
  const auto global_tutorial = ReadReshadeConfigRaw(nullptr, "OVERLAY", "TutorialProgress");
  const auto local_tutorial = ReadReshadeConfigRaw(runtime, "OVERLAY", "TutorialProgress");
  if (ui::ShouldSuppressReshadeTutorial(global_tutorial ? std::string_view(*global_tutorial) : std::string_view{}) ||
      ui::ShouldSuppressReshadeTutorial(local_tutorial ? std::string_view(*local_tutorial) : std::string_view{})) {
    reshade::set_config_value(nullptr, "OVERLAY", "TutorialProgress", "4");
    reshade::set_config_value(runtime, "OVERLAY", "TutorialProgress", "4");
  }

  auto restored = ReadReshadeConfigRaw(runtime, "CaLibra", "ReshadeKeyRestored");
  if (!restored) restored = ReadReshadeConfigRaw(nullptr, "CaLibra", "ReshadeKeyRestored");
  if (restored && (*restored == "1" || *restored == std::string_view("1\0", 2u))) return;

  const auto local_key = ReadReshadeConfigRaw(runtime, "INPUT", "KeyOverlay");
  const auto global_key = ReadReshadeConfigRaw(nullptr, "INPUT", "KeyOverlay");
  static constexpr char kHomeArray[] = "36\0" "0\0" "0\0" "0";
  if (local_key && ui::ShouldRestoreLegacyShiftHomeKey(*local_key)) {
    reshade::set_config_value(runtime, "INPUT", "KeyOverlay", kHomeArray, sizeof(kHomeArray) - 1u);
  }
  if (global_key && ui::ShouldRestoreLegacyShiftHomeKey(*global_key)) {
    reshade::set_config_value(nullptr, "INPUT", "KeyOverlay", kHomeArray, sizeof(kHomeArray) - 1u);
    reshade::set_config_value(nullptr, "CaLibra", "ReshadeKeyRestored", "1");
  }
  reshade::set_config_value(runtime, "CaLibra", "ReshadeKeyRestored", "1");
}

struct OverlayRuntimeCache {
  // Only the two drawing callbacks use this reservation. The mutex guards acquisition
  // and release, and is never held while ReShade or ImGui draws.
  std::mutex draw_mutex;
  std::condition_variable draw_ready;
  bool drawing = false;
  ui::OverlayState overlay_scratch;

  // The add-on state mutex protects the snapshot and all invalidation metadata.
  std::shared_ptr<const ui::OverlayView> view;
  const void* view_device = nullptr;
  api::effect_runtime* view_runtime = nullptr;
  uint64_t view_settings_gen = 0u;
  std::chrono::steady_clock::time_point view_built_at{};
  bool view_dirty = true;
  uint64_t open_overlay_gen = 0u;
  uint64_t lifetime_gen = 0u;
  uint32_t reshade_overlay_vk = VK_HOME;
  api::effect_runtime* reshade_vk_runtime = nullptr;
  bool reshade_vk_valid = false;
  std::chrono::steady_clock::time_point reshade_vk_checked_at{};
  bool panel_probably_open = false;

  void ForgetDevice(const void* device) {
    ++lifetime_gen;
    if (view_device != device) return;
    view.reset();
    view_device = nullptr;
    view_runtime = nullptr;
    view_dirty = true;
  }
};

class OverlayDrawReservation {
 public:
  explicit OverlayDrawReservation(OverlayRuntimeCache& cache) : cache_(cache) {
    std::unique_lock lock(cache_.draw_mutex);
    cache_.draw_ready.wait(lock, [&] { return !cache_.drawing; });
    cache_.drawing = true;
  }
  ~OverlayDrawReservation() {
    {
      const std::lock_guard lock(cache_.draw_mutex);
      cache_.drawing = false;
    }
    cache_.draw_ready.notify_one();
  }
  OverlayDrawReservation(const OverlayDrawReservation&) = delete;
  OverlayDrawReservation& operator=(const OverlayDrawReservation&) = delete;

 private:
  OverlayRuntimeCache& cache_;
};

template <typename State>
bool IsOverlayRuntime(const State& state, api::device* device, api::effect_runtime* runtime) {
  const auto found = state.devices.find(device);
  return found != state.devices.end() && found->second.runtime == runtime;
}

// Called with the state lock owned, and returns with it owned. An invalidation
// racing the config read must survive so the next callback can sample again.
template <typename Lock>
void RefreshReshadeOverlayKey(OverlayRuntimeCache& cache, Lock& lock, api::effect_runtime* runtime,
                              std::chrono::steady_clock::time_point now, bool force) {
  if (!ui::ShouldRefreshReshadeKey(cache.reshade_vk_valid && cache.reshade_vk_runtime == runtime, force,
                                  now, cache.reshade_vk_checked_at)) return;
  const auto open_gen = cache.open_overlay_gen;
  const auto lifetime_gen = cache.lifetime_gen;
  lock.unlock();
  const uint32_t vk = ReadReshadePlainOverlayVk(runtime);
  lock.lock();
  if (lifetime_gen != cache.lifetime_gen) return;
  cache.view_dirty |= cache.reshade_overlay_vk != vk || cache.reshade_vk_runtime != runtime;
  cache.reshade_overlay_vk = vk;
  cache.reshade_vk_runtime = runtime;
  cache.reshade_vk_checked_at = now;
  cache.reshade_vk_valid = open_gen == cache.open_overlay_gen;
}

template <auto BUILD_VIEW, typename State>
std::shared_ptr<const ui::OverlayView> GetOverlayViewLocked(State& state, api::device* device,
                                                          api::effect_runtime* runtime,
                                                          std::chrono::steady_clock::time_point now) {
  auto& cache = state.overlay_cache;
  const uint32_t last_key = runtime->last_key_pressed();
  if (ui::ShouldRebuildOverlayView({
          .has_cached_view = static_cast<bool>(cache.view),
          .force_refresh = cache.view_dirty || state.overlay.capturing_key ||
              (cache.view && cache.view->last_key_pressed != last_key),
          .device_changed = cache.view_device != device || cache.view_runtime != runtime,
          .settings_generation_changed = cache.view_settings_gen != state.settings_generation,
          .now = now,
          .last_built = cache.view_built_at,
      })) {
    auto fresh = std::make_shared<ui::OverlayView>();
    BUILD_VIEW(state, runtime, now, cache.reshade_overlay_vk, last_key, fresh.get());
    cache.view = std::move(fresh);
    cache.view_device = device;
    cache.view_runtime = runtime;
    cache.view_settings_gen = state.settings_generation;
    cache.view_built_at = now;
    cache.view_dirty = false;
  }
  return cache.view;
}

struct OverlayDrawSnapshot {
  ui::Settings settings_before;
  ui::Settings settings_work;
  uint64_t open_gen;
  uint64_t settings_gen;
  bool was_pinned;
  bool was_capturing;
  bool key_was_captured;
  std::chrono::steady_clock::time_point capture_seen;

  explicit OverlayDrawSnapshot(auto& state)
      : settings_before(state.settings), settings_work(settings_before),
        open_gen(state.overlay_cache.open_overlay_gen), settings_gen(state.settings_generation),
        was_pinned(state.overlay.top_island_pinned), was_capturing(state.overlay.capturing_key),
        key_was_captured(state.overlay.key_captured_this_frame), capture_seen(state.overlay.capture_seen) {
    state.overlay_cache.overlay_scratch = state.overlay;
  }

  void Merge(auto& state) {
    auto& cache = state.overlay_cache;
    auto& overlay = state.overlay;
    auto& work = cache.overlay_scratch;
    // Present may expire an unseen capture or consume its one-frame key guard.
    if (was_capturing && !overlay.capturing_key && work.capture_seen == capture_seen) {
      work.capturing_key = false;
      work.capturing_key_target.reset();
    }
    if (key_was_captured && !overlay.key_captured_this_frame && work.capture_seen == capture_seen) {
      work.key_captured_this_frame = false;
    }
    ui::MergeOverlayStateAfterDraw(&overlay, work, open_gen, cache.open_overlay_gen);
  }
};

template <auto COMMIT_OVERLAY, typename State>
void CommitOverlayDrawLocked(State& state, api::effect_runtime* runtime, const ui::OverlayView& view,
                             OverlayDrawSnapshot& draw, bool settings_changed) {
  const bool defaults_restored = state.overlay_cache.overlay_scratch.defaults_restored;
  draw.Merge(state);
  auto& cache = state.overlay_cache;
  const bool remaining_changed = ui::ConsumeLookPresetMetadataOnlyChange(
      settings_changed, defaults_restored, draw.settings_before, &draw.settings_work, &state.settings, &state.config);
  ui::ApplyOverlayDrawCommit(
      &state.settings, &state.overlay, draw.settings_before, std::move(draw.settings_work),
      defaults_restored, remaining_changed, draw.was_pinned, draw.settings_gen,
      &state.settings_generation, &cache.view_settings_gen, &cache.view_dirty, &state.config,
      [&](ui::VulkanNrMode route_before_commit, bool effective_settings_changed) {
        COMMIT_OVERLAY(state, runtime, view, route_before_commit, effective_settings_changed);
      });
}

template <auto& STATE>
void OnInitEffectRuntime(api::effect_runtime* runtime) {
  try {
    EnsureReshadeVectorFonts(runtime);
    EnsureReshadeStandaloneDefaults(runtime);
    OverlayFences().OnRuntimeReset(runtime);
    const std::unique_lock lock(STATE->mutex);
    STATE->runtimes.push_back(runtime);
  }
  CALIBRA_CATCH("init_effect_runtime", )
}

template <auto& STATE>
void OnEffectsReloaded(api::effect_runtime* runtime) {
  try {
    const std::unique_lock lock(STATE->mutex);
    const auto found = STATE->devices.find(runtime->get_device());
    if (found != STATE->devices.end() && found->second.runtime == runtime) {
      found->second.motion_links.ResetEarly();
      found->second.marker = {};
      STATE->overlay_cache.view_dirty = true;
    }
  }
  CALIBRA_CATCH("reloaded_effects", )
}

template <auto& STATE>
void OnDestroyEffectRuntime(api::effect_runtime* runtime) {
  try {
    OverlayFences().OnRuntimeReset(runtime);
    const std::unique_lock lock(STATE->mutex);
    std::erase(STATE->runtimes, runtime);
    auto& cache = STATE->overlay_cache;
    cache.ForgetDevice(runtime->get_device());
    if (cache.reshade_vk_runtime == runtime) {
      cache.reshade_vk_runtime = nullptr;
      cache.reshade_vk_valid = false;
    }
    for ([[maybe_unused]] auto& [device, entry] : STATE->devices) {
      if (entry.runtime == runtime) {
        entry.runtime = nullptr;
      }
      // ReShade reinitialises a runtime in place (a resize), under the same pointer: its link starts afresh.
      if (entry.link_runtime == runtime) {
        entry.motion_links.Reset();
        entry.link_runtime = nullptr;
        entry.link_preset_path.clear();
      }
    }
  }
  CALIBRA_CATCH("destroy_effect_runtime", )
}

// A new preset is linked afresh once. ReShade raises this after every reload too (the link's own
// included), with the same path, which must not reset anything.
template <auto& STATE>
void OnSetCurrentPresetPath(api::effect_runtime* runtime, const char* path) {
  try {
    const std::unique_lock lock(STATE->mutex);
    for ([[maybe_unused]] auto& [device, entry] : STATE->devices) {
      if (entry.link_runtime == runtime && path != nullptr && entry.link_preset_path != path) {
        entry.link_preset_path = path;
        entry.motion_links.ResetLinks();
      }
    }
  }
  CALIBRA_CATCH("set_current_preset_path", )
}

template <auto& STATE>
bool OnOpenOverlay(api::effect_runtime*, bool open, api::input_source source) {
  try {
    const std::unique_lock lock(STATE->mutex);
    const bool is_non_gamepad = (source != api::input_source::gamepad);
    const bool was_pinned = STATE->overlay.top_island_pinned;
    if (ui::HandleOpenOverlayEvent(&STATE->overlay, open, is_non_gamepad)) return true;
    if (was_pinned && !STATE->overlay.standalone_open) STATE->overlay.dock_collapsed = STATE->ui_memory.dock_collapsed;
    SyncUiSessionMemoryLocked(*STATE);
    auto& cache = STATE->overlay_cache;
    ++cache.open_overlay_gen;
    cache.view_dirty = true;
    cache.reshade_vk_valid = false;
    cache.panel_probably_open = open;
    return false;
  }
  CALIBRA_CATCH("open_overlay", false)
}

template <auto& STATE, auto BUILD_VIEW, auto COMMIT_OVERLAY, auto FLUSH_PENDING_SAVE>
void OnReshadeOverlay(api::effect_runtime* runtime) {
  try {
    if (runtime == nullptr) return;
    bool overlay_active = false;
    {
      auto& state = *STATE;
      auto& cache = state.overlay_cache;
      // Closed and settled gameplay uses only the existing state lock.
      std::optional<OverlayDrawReservation> draw_slot;
      auto* const device = runtime->get_device();
      std::unique_lock lock(state.mutex);
      if (!IsOverlayRuntime(state, device, runtime)) return;
      const auto lifetime_gen = cache.lifetime_gen;
      const auto is_current = [&] {
        return lifetime_gen == cache.lifetime_gen && IsOverlayRuntime(state, device, runtime);
      };

      const auto pressed = [runtime](uint32_t key) { return key != 0u && runtime->is_key_pressed(key); };
      const bool refresh_key = cache.panel_probably_open &&
          ui::ShouldRefreshReshadeKey(cache.reshade_vk_valid && cache.reshade_vk_runtime == runtime, false,
                                     std::chrono::steady_clock::now(), cache.reshade_vk_checked_at);
      if (refresh_key || pressed(state.settings.panel_key) || state.overlay.standalone_open ||
          state.overlay.split_compare || !state.overlay.startup_toast.dismissed || state.overlay.cursor_guard_active) {
        lock.unlock();
        draw_slot.emplace(cache);
        lock.lock();
        if (!is_current()) return;
      }

      uint32_t panel_key = state.settings.panel_key;
      const bool panel_key_edge = draw_slot && pressed(panel_key);
      if (draw_slot && (cache.panel_probably_open || panel_key_edge)) {
        RefreshReshadeOverlayKey(cache, lock, runtime, std::chrono::steady_clock::now(), panel_key_edge);
        if (!is_current()) return;
        panel_key = state.settings.panel_key;
      }
      // ReShade processes its key before this callback. Reserve a shared binding
      // even when its active edit suppresses that shortcut for the frame.
      const bool panel_key_pressed = panel_key_edge && cache.reshade_vk_valid &&
                                     pressed(panel_key) && panel_key != cache.reshade_overlay_vk;
      const auto modifier_down = [runtime](uint32_t key, uint32_t left, uint32_t right) {
        return runtime->is_key_down(key) || runtime->is_key_down(left) || runtime->is_key_down(right);
      };
      const bool any_modifier_down = panel_key_pressed &&
          (modifier_down(VK_CONTROL, VK_LCONTROL, VK_RCONTROL) ||
           modifier_down(VK_SHIFT, VK_LSHIFT, VK_RSHIFT) ||
           modifier_down(VK_MENU, VK_LMENU, VK_RMENU));
      const bool calibra_input_busy = state.overlay.reshade_overlay_open &&
          std::exchange(state.overlay.popup_or_modal_open, false);
      bool reshade_input_busy = false;
      if (state.overlay.reshade_overlay_open && panel_key_pressed) {
        lock.unlock();
        const ImGuiIO& io = ImGui::GetIO();
        reshade_input_busy = calibra_input_busy || ImGui::IsAnyItemActive() || io.WantTextInput ||
            ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) ||
            ui::r24::IsVrOverlaySurface(io.DisplaySize.x, io.DisplaySize.y);
        lock.lock();
        if (!is_current()) return;
      }
      const auto hotkey_action = ui::StepStandaloneHotkeys(
          &state.overlay, panel_key_pressed, any_modifier_down, runtime->is_key_pressed(VK_ESCAPE),
          ui::STANDALONE_HOME_ENABLED, reshade_input_busy);
      if (hotkey_action == ui::StandaloneAction::SwitchFromReshade) {
        // ReShade synchronously calls OnOpenOverlay.
        lock.unlock();
        const bool closed = runtime->open_overlay(false, api::input_source::keyboard);
        lock.lock();
        if (!is_current()) return;
        if (closed) ui::ActivateStandaloneFromReshade(&state.overlay);
        else state.overlay.reshade_overlay_open = true;  // Another add-on can veto the close.
      }
      cache.view_dirty |= hotkey_action != ui::StandaloneAction::None;

      const bool draw_standalone = ui::STANDALONE_HOME_ENABLED && state.overlay.standalone_open;
      const bool any_panel_open = draw_standalone || state.overlay.reshade_overlay_open;
      cache.panel_probably_open = any_panel_open;
      float toast_alpha = 0.f;
      if (!state.overlay.startup_toast.dismissed) {
        const auto now = std::chrono::steady_clock::now();
        const auto last = std::exchange(state.overlay.toast_last_tick, now);
        const float dt = last == std::chrono::steady_clock::time_point{} ? 0.f :
                         std::chrono::duration<float>(now - last).count();
        toast_alpha = ui::StepStartupToast(&state.overlay.startup_toast, dt, any_panel_open);
      }

      const bool draw_passive_split = !draw_standalone && state.overlay.split_compare;
      const bool draw_toast = toast_alpha > 0.f;
      static const ui::OverlayView kEmptyView;
      std::shared_ptr<const ui::OverlayView> view_snap;
      if (draw_standalone && !state.overlay.top_island_pinned) {
        view_snap = GetOverlayViewLocked<BUILD_VIEW>(state, device, runtime, std::chrono::steady_clock::now());
      }
      const auto* view = view_snap ? view_snap.get() : &kEmptyView;
      std::optional<OverlayDrawSnapshot> draw;
      if (draw_standalone || draw_passive_split || draw_toast) draw.emplace(state);
      if (!draw_standalone && !draw_passive_split) {
        state.overlay.split_dragging = false;
        if (draw) cache.overlay_scratch.split_dragging = false;
      }
      const bool need_cursor = draw || state.overlay.cursor_guard_active;
      bool* cursor = nullptr;
      bool settings_changed = false;
      auto& work = cache.overlay_scratch;
      if (need_cursor) {
        lock.unlock();
        cursor = &ImGui::GetIO().MouseDrawCursor;
      }
      uint64_t visual_sig = 0u;
      if (draw_standalone) {
        settings_changed = ui::DrawHomeConsole(*view, &draw->settings_work, &work);
      } else if (draw_passive_split) {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float ui_scale = ui::vertical::ComputeVerticalUiScale(display.x, display.y);
        const ui::r24::Palette& palette = ui::r24::PaletteFor(draw->settings_work.ui_palette);
        const ui::r24::StyleScope style_scope(ui::vertical::SHELL_ROUNDING, ui_scale, &palette,
                                              ui::r24::VisualStyle::NeumoDark);
        ui::r24::OpticalTooltipQueue tooltips;
        const bool interactive = work.reshade_overlay_open;
        ui::r24::DrawSplitScreenOverlay(&work, palette, interactive, &tooltips);
        tooltips.Flush(palette, &work.tooltip_dwell, work.split_dragging,
                       std::clamp(ImGui::GetIO().DeltaTime, 0.f, 0.1f));

        visual_sig = ui::FNV1A_OFFSET_64;
        const uint64_t q_ratio = static_cast<uint64_t>(
            std::llround(std::clamp(work.split_ratio, 0.f, 1.f) * 65535.f));
        visual_sig = ui::MixFnv64(visual_sig, q_ratio);
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(draw->settings_work.ui_palette));
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(std::llround(display.x)));
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(std::llround(display.y)));
        visual_sig = ui::MixFnv64(visual_sig, work.reshade_overlay_open ? 1ull : 0ull);
      }
      if (draw_toast) {
        ui::DrawStartupToast(draw->settings_work, toast_alpha);
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        if (visual_sig == 0u) visual_sig = ui::FNV1A_OFFSET_64;
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(std::lround(toast_alpha * 255.f)));
        visual_sig = ui::MixFnv64(visual_sig, panel_key);
        visual_sig = ui::MixFnv64(visual_sig, draw->settings_work.ui_palette);
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(std::llround(display.x)));
        visual_sig = ui::MixFnv64(visual_sig, static_cast<uint64_t>(std::llround(display.y)));
      }

      if (need_cursor) {
        lock.lock();
        if (!is_current()) return;
      }
      if (draw_standalone) CommitOverlayDrawLocked<COMMIT_OVERLAY>(state, runtime, *view, *draw, settings_changed);
      else if (draw) draw->Merge(state);
      if (draw_standalone || hotkey_action != ui::StandaloneAction::None) SyncUiSessionMemoryLocked(state);

      overlay_active = ui::StepPostOverlayDrawLifecycle(
          &state.overlay, draw_toast, static_cast<bool>(draw) && draw->open_gen == cache.open_overlay_gen,
          visual_sig, [&] { FLUSH_PENDING_SAVE(); });

      const bool wants_guard = ui::WantsStandaloneInputGuard(state.overlay);
      if (cursor != nullptr && (wants_guard || state.overlay.cursor_guard_active)) {
        ui::SyncCursorGuard(&state.overlay, wants_guard, cursor, state.overlay.reshade_overlay_open);
      }
      lock.unlock();
      if (wants_guard) runtime->block_input_next_frame();
    }
    OverlayFences().BeforeOverlayDraw(runtime, overlay_active);
  }
  CALIBRA_CATCH("reshade_overlay", )
}

template <auto& STATE, auto BUILD_VIEW, auto COMMIT_OVERLAY>
void DrawEmbeddedOverlay(api::effect_runtime* runtime) {
  if (runtime == nullptr) return;
  auto& state = *STATE;
  auto& cache = state.overlay_cache;
  auto* const device = runtime->get_device();
  uint64_t lifetime_gen;
  {
    const OverlayDrawReservation draw_slot(cache);
    std::unique_lock lock(state.mutex);
    if (!IsOverlayRuntime(state, device, runtime)) return;
    lifetime_gen = cache.lifetime_gen;
    const auto now = std::chrono::steady_clock::now();
    RefreshReshadeOverlayKey(cache, lock, runtime, now, false);
    if (lifetime_gen != cache.lifetime_gen || !IsOverlayRuntime(state, device, runtime)) return;
    const auto view = GetOverlayViewLocked<BUILD_VIEW>(state, device, runtime, now);
    OverlayDrawSnapshot draw(state);
    lock.unlock();
    const bool settings_changed = ui::DrawOverlay(*view, &draw.settings_work, &cache.overlay_scratch);
    lock.lock();
    if (lifetime_gen != cache.lifetime_gen || !IsOverlayRuntime(state, device, runtime)) return;
    CommitOverlayDrawLocked<COMMIT_OVERLAY>(state, runtime, *view, draw, settings_changed);
    SyncUiSessionMemoryLocked(state);
    if (!std::exchange(state.overlay.switch_to_standalone, false)) return;
    state.overlay.capturing_key = false;
    state.overlay.capturing_key_target.reset();
  }
  const bool closed = runtime->open_overlay(false, api::input_source::keyboard);
  const std::unique_lock lock(state.mutex);
  if (lifetime_gen != cache.lifetime_gen || !IsOverlayRuntime(state, device, runtime)) return;
  if (closed) {
    ui::ActivateStandaloneFromReshade(&state.overlay);
    SyncUiSessionMemoryLocked(state);
    ++cache.open_overlay_gen;
    cache.view_dirty = true;
    cache.panel_probably_open = true;
  } else {
    state.overlay.reshade_overlay_open = true;
  }
}

}  // namespace calibra::addon::host
