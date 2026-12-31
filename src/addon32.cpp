#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <wrl/client.h>

#include "addon/helper_front.hpp"
#include "addon/host_common.hpp"
#include "addon/launchpad_link.hpp"
#include "addon/live_facts.hpp"
#include "addon/motion_link_host.hpp"
#include "addon/log_bridge.hpp"
#include "addon/nr_claim.hpp"
#include "addon/removal_latch.hpp"
#include "addon/reshade_api.hpp"
#include "addon/reshade_config_store.hpp"
#include "addon/reshade_version.hpp"
#include "addon/reshade_vk_host.hpp"
#include "addon/swapchain_selector.hpp"
#include "addon/swapchain_usage.hpp"
#include "addon/calibra_catch.hpp"
#include "build_id.hpp"
#include "nr/log.hpp"
#include "ui/home_console.hpp"
#include "ui/look_presets.hpp"
#include "ui/overlay.hpp"
#include "ui/settings.hpp"
#include "ui/settings_schema.hpp"
#include "ui/status_text.hpp"
#include "vk/device_hook.hpp"

// The name ReShade shows in its Add-ons list. The log lines keep their "[CaLibra]" prefix (addon/log_bridge.cpp).
extern "C" __declspec(dllexport) const char* NAME = calibra::addon::host::ADDON_NAME;
extern "C" __declspec(dllexport) const char* DESCRIPTION = calibra::addon::host::ADDON_DESCRIPTION;

namespace {
namespace addon = calibra::addon;
namespace client = calibra::client;
namespace nr = calibra::nr;
namespace ui = calibra::ui;
namespace vk = calibra::vk;
namespace api = reshade::api;

constexpr std::string_view CALIBRA_VERSION = CALIBRA_VERSION_TEXT;  // project(VERSION) in CMakeLists.txt
constexpr char ADDON_FILE[] = "calibra.addon32";
// No instance API version is kept: its only reader is NGX's device additions, which the 32-bit half never makes (DeviceHook's add_ngx).
constexpr addon::host::InstanceApiVersionSink NOTE_INSTANCE_API_VERSION = nullptr;

struct DeviceEntry32 {
  addon::SwapchainSelector selector;
  // The frame in flight on the primary swap chain, set in the present event.
  api::command_queue* queue = nullptr;
  api::effect_runtime* runtime = nullptr;
  api::resource back_buffer = {0u};
  api::effect_technique marker = {0u};
  // The automatic CALIBRA_USE_LAUNCHPAD link and CALIBRA_USE_LUMENITE's, with Setup's "ready" for each, for
  // `link_runtime`.
  addon::MotionLinks motion_links;
  api::effect_runtime* link_runtime = nullptr;
  std::string link_preset_path;
  addon::HelperDevice helper;  // the clients and everything else about NR in the helper
  // On Vulkan and OpenGL `queue` is the effect runtime's, and this is the present event's.
  api::command_queue* present_queue = nullptr;
  bool vk_presents_counted = false;  // DeviceHook::NotePresent has finished counting (the pending marker's second present)
};

struct AddonState32 {
  std::shared_mutex mutex;
  addon::ReshadeConfigStore config;
  ui::Settings settings;
  ui::EnabledPoller poller;
  addon::SessionMemory session_memory;
  addon::UiSessionMemory ui_memory;
  std::filesystem::path session_pending_marker;
  std::filesystem::path game_exe_path;
  std::filesystem::path presets_directory;
  std::atomic<bool> session_pending_marker_armed{false};
  bool session_skip_nr_sample = false;
  ui::OverlayState overlay;
  addon::host::OverlayRuntimeCache overlay_cache;
  uint64_t settings_generation = 0u;
  std::unordered_map<api::device*, DeviceEntry32> devices;
  std::vector<api::effect_runtime*> runtimes;
  addon::NrClaim claim;  // at most one device runs NR
  // Made in AddonInit. One helper per process, made at the first present that needs it, for the device that owns the claim; its
  // Quit ends it at AddonUninit.
  std::optional<addon::HelperFront> front;
  // Why the vkCreateDevice hook is not installed (a Vulkan device then runs CPU-ordered); empty when it is or was not tried. Written by AddonInit
  // and by create_device(vulkan), which takes no other lock of this add-on, so it has a lock of its own: a leaf, never held across a call.
  std::mutex vk_hook_error_mutex;
  std::string vk_hook_error;
};

// Created in AddonInit and never freed (as addon.cpp's).
AddonState32* g_state = nullptr;

void PublishSettings(AddonState32& state) {
  ++state.settings_generation;
  state.front->SettingsChanged(state.settings);
}

// After the overlay or the hotkey changed a setting.
void SaveAndApply(AddonState32* state) {
  state->settings = ui::Sanitized(state->settings);
  addon::host::ObserveSessionSettingsLocked(*state);
  addon::host::SaveSessionSettingsLocked(*state);
  addon::InstallLogBridge(state->settings.log_level);
  PublishSettings(*state);
}

// The device entry whose primary swap chain presents through `runtime`, when `cmd_list` is that frame's immediate list.
DeviceEntry32* FindFrameEntry(AddonState32* state, api::effect_runtime* runtime, api::command_list* cmd_list) {
  const auto found = state->devices.find(runtime->get_device());
  if (found == state->devices.end()) return nullptr;
  [[maybe_unused]] auto& [device, entry] = *found;
  if (!entry.helper.HasClient() || entry.runtime != runtime || entry.queue == nullptr) return nullptr;
  if (cmd_list != entry.queue->get_immediate_command_list()) return nullptr;
  return &entry;
}

// A Direct3D 9 Reset raises destroy_command_queue, not destroy_device (see HelperFront::DestroyQueue).
void OnDestroyCommandQueue(api::command_queue* queue) {
  try {
    api::device* const device = queue->get_device();
    if (device->get_api() != api::device_api::d3d9) return;
    const std::unique_lock lock(g_state->mutex);
    const auto found = g_state->devices.find(device);
    if (found == g_state->devices.end()) return;
    g_state->front->DestroyQueue(found->second.helper, device);
  }
  CALIBRA_CATCH("destroy_command_queue", )
}

// The device is going away. Everything this add-on made on it is released and the helper detached (a Direct3D 9
// device already did both at destroy_command_queue).
void OnDestroyDevice(api::device* device) {
  try {
    // A Direct3D 10 device's client goes after the lock. It releases the relay ReShade returned (its proxy), whose
    // destroy_device comes back into this handler on this thread.
    std::unique_ptr<client::D3D10Client> d3d10;
    {
      const std::unique_lock lock(g_state->mutex);
      g_state->overlay_cache.ForgetDevice(device);
      const auto found = g_state->devices.find(device);
      d3d10 = g_state->front->DestroyDevice((found != g_state->devices.end() ? &found->second.helper : nullptr), device);
      if (device->get_api() == api::device_api::vulkan) {
        // The pending marker's other end: every Vulkan device, also one that never presented. The hook's own lock, never this one's.
        vk::DeviceHook::NoteDestroyed(addon::VulkanHandleOf<VkDevice>(device->get_native()));
      }
      if (found != g_state->devices.end()) {
        g_state->devices.erase(found);
      }
      g_state->claim.Forget(device);
    }
    addon::host::OverlayFences().OnDeviceDestroyed(device);
  }
  CALIBRA_CATCH("destroy_device", )
}

void OnPresent(api::command_queue* queue, api::swapchain* swapchain, const api::rect* /*source_rect*/,
               const api::rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/, const api::rect* /*dirty_rects*/) {
  try {
    api::device* const device = swapchain->get_device();
    const api::device_api device_api = device->get_api();
    if (device_api != api::device_api::d3d9 && device_api != api::device_api::d3d10 && device_api != api::device_api::d3d11
        && device_api != api::device_api::d3d12 && device_api != api::device_api::vulkan && device_api != api::device_api::opengl) {
      return;  // the overlay says so
    }
    const bool d3d9 = (device_api == api::device_api::d3d9);
    const bool vulkan = (device_api == api::device_api::vulkan);
    const bool opengl = (device_api == api::device_api::opengl);  // the same queues as Vulkan, on a GL context
    const bool d3d12 = (device_api == api::device_api::d3d12);    // the present event's queue is the runtime's
    const auto now = std::chrono::steady_clock::now();
    // What D3D11CreateDevice returned for a new Direct3D 10 client's relay (ReShade's proxy in a game). Its last release
    // raises destroy_device, whose handler takes the add-on's lock. Declared before the lock, it is released after it.
    Microsoft::WRL::ComPtr<ID3D11Device> relay_after_unlock;
    const std::unique_lock lock(g_state->mutex);
    AddonState32& state = *g_state;

    addon::host::PollEnabled(state, now);
    const ui::Settings& settings = state.settings;

    DeviceEntry32& entry = state.devices[device];
    if (d3d9) {
      state.front->NotePresent(entry.helper, device, settings);
    }
    if (vulkan) {
      addon::host::CountVulkanPresent(entry, device);
    }
    if (!entry.selector.OnPresent(swapchain, now)) return;
    if (state.session_memory.NeedsFrameTick()) {
      if (entry.helper.strikes.Stopped()) state.session_memory.OnDeviceLoss();
      if (addon::host::TickSessionMemoryLocked(state, device, swapchain, now, state.front->NrApplied(device))) {
        PublishSettings(state);
      }
    }
    // This bookkeeping runs before the client exists, so a device waiting for its first enable still has `entry.runtime`,
    // which the Enable hotkey and the overlay need.
    addon::host::BindPresentRuntime(entry, state.runtimes, queue, swapchain);
    addon::host::BindPresentQueues(entry, queue, swapchain, vulkan || opengl);
    entry.helper.launchpad_ready = false;  // Setup's Launchpad option, set below while the effects are loaded
    entry.helper.lumenite_ready = false;   // and its Lumenite option
    if (const std::optional<addon::MotionLinkStep> step = addon::host::LinkMotion(entry, settings.motion_vectors, d3d9, now)) {
      addon::host::NoteMotionLinkStep(*step, &entry.helper);
    }
    const addon::RenderedMarker early_marker = addon::TakeEarlyMarker(entry.motion_links, entry.runtime, entry.marker);
    if (entry.helper.rejected) return;

    // NrClaim, as in 64-bit games: one device per process runs NR.
    const bool nr_allowed = state.claim.Update(device, settings.enabled, false, state.front->NrLoaded(device));
    std::string vk_hook_error;  // an unseen Vulkan device's reason, read under its leaf lock
    if (vulkan && !entry.helper.HasClient()) {
      const std::scoped_lock error_lock(state.vk_hook_error_mutex);
      vk_hook_error = state.vk_hook_error;
    }
    state.front->Present(entry.helper, {
                                           .device = device,
                                           .swapchain = swapchain,
                                           .runtime = entry.runtime,
                                           .queue = ((vulkan || opengl || d3d12) ? entry.queue : nullptr),
                                           .present_queue = ((vulkan || opengl) ? entry.present_queue : nullptr),
                                           .vk_hook_error = vk_hook_error,
                                           .back_buffer = entry.back_buffer,
                                           .marker = entry.marker,
                                           .early_marker = early_marker,
                                           .settings = &settings,
                                           .overlay = &state.overlay,
                                           .nr_allowed = nr_allowed,
                                           .claimed_elsewhere = (settings.enabled && !nr_allowed && state.claim.Owner() != device),
                                           .now = now,
                                       },
                         &relay_after_unlock);
  }
  CALIBRA_CATCH("present", )
}

void OnRenderTechnique(api::effect_runtime* runtime, api::effect_technique technique, api::command_list* cmd_list,
                       api::resource_view rtv, api::resource_view /*rtv_srgb*/) {
  try {
    const std::unique_lock lock(g_state->mutex);
    DeviceEntry32* const entry = FindFrameEntry(g_state, runtime, cmd_list);
    if (entry == nullptr) return;
    if (addon::ObserveEarlyTechnique(entry->motion_links, entry->marker, runtime, technique, rtv)) return;
    g_state->front->Technique(entry->helper, runtime, technique.handle == entry->marker.handle, rtv.handle, g_state->settings);
  }
  CALIBRA_CATCH("render_technique", )
}

void OnFinishEffects(api::effect_runtime* runtime, api::command_list* cmd_list, api::resource_view /*rtv*/,
                     api::resource_view /*rtv_srgb*/) {
  try {
    const std::unique_lock lock(g_state->mutex);
    DeviceEntry32* const entry = FindFrameEntry(g_state, runtime, cmd_list);
    if (entry == nullptr) return;
    g_state->front->FinishEffects(entry->helper, runtime, g_state->settings);
  }
  CALIBRA_CATCH("finish_effects", )
}

void OnReshadePresent(api::effect_runtime* runtime) {
  try {
    if (runtime == nullptr) return;
    bool is_primary_runtime = false;
    struct FenceSignalGuard {
      api::effect_runtime* rt;
      bool* active;
      ~FenceSignalGuard() {
        if (*active) addon::host::OverlayFences().AfterReshadePresent(rt);
      }
    } fence_guard{runtime, &is_primary_runtime};

    const std::unique_lock lock(g_state->mutex);
    AddonState32& state = *g_state;
    const auto found = state.devices.find(runtime->get_device());
    is_primary_runtime = (found != state.devices.end() && found->second.runtime == runtime);
    if (is_primary_runtime) {
      found->second.helper.trigger.EndFrame();
      found->second.motion_links.early.BeginObserving();
    }
    ui::ExpireKeyCapture(&state.overlay, std::chrono::steady_clock::now());
    if (state.overlay.key_captured_this_frame) {
      // The press that bound the hotkey is still in this frame's input: do not let it toggle Enable.
      state.overlay.key_captured_this_frame = false;
      return;
    }
    if (ui::IsOverlayTyping(state.overlay)) return;
    const uint32_t key = state.settings.enable_key;
    if (key == 0u || state.overlay.capturing_key || !runtime->is_key_pressed(key)) return;
    if (!is_primary_runtime) return;  // toggle once per frame: the primary swap chain's runtime only
    state.settings.enabled = !state.settings.enabled;
    nr::Logf(nr::LogLevel::INFO, "Hotkey: NR {}", (state.settings.enabled ? "enabled" : "disabled"));
    SaveAndApply(&state);
  }
  CALIBRA_CATCH("reshade_present", )
}

void BuildOverlayViewLocked(AddonState32& state, api::effect_runtime* runtime,
                            std::chrono::steady_clock::time_point now, uint32_t reshade_overlay_vk,
                            uint32_t last_key_pressed, ui::OverlayView* out_view) {
  ui::OverlayView& view = *out_view;
  addon::host::AddSessionCrashNoticeLocked(state, view);
  view.status_line = "OFF";
  view.last_key_pressed = last_key_pressed;
  view.reshade_overlay_vk = reshade_overlay_vk;
  view.presets_dir = state.presets_directory;
  view.game_exe_path = state.game_exe_path.wstring();
  view.dlss_unavailable = std::string(ui::BRIDGED_DLSS_REASON);  // no DLSS placement without a Direct3D 12 game
  const api::device_api overlay_api = runtime->get_device()->get_api();
  const auto found = state.devices.find(runtime->get_device());
  addon::HelperDevice* const helper_device = (found != state.devices.end() ? &found->second.helper : nullptr);
  if (overlay_api != api::device_api::d3d9) {
    view.d3d9ex_unavailable = "Only for 32-bit Direct3D 9 games";
  }
  // NR on a 32-bit Vulkan game always runs in CaLibra's helper process (NGX's native Vulkan NR is 64-bit only).
  view.vulkan_nr_unavailable = (overlay_api == api::device_api::vulkan ? "A 32-bit game: NR always runs in CaLibra's helper process" : "Only for Vulkan games");
  const bool supported = (overlay_api == api::device_api::d3d9 || overlay_api == api::device_api::d3d10 || overlay_api == api::device_api::d3d11
                          || overlay_api == api::device_api::d3d12 || overlay_api == api::device_api::vulkan || overlay_api == api::device_api::opengl);
  if (supported) {
    state.front->Overlay(runtime->get_device(), helper_device, overlay_api, state.settings, &view, &state.overlay, now);  // finishes Setup too
  } else {
    view.card = ui::BuildStatusCard({.device_problem = "CaLibra supports 32-bit Direct3D 9, 10, 11 and 12, Vulkan and OpenGL games only"});
    view.keep_faces_unavailable = std::string(ui::KeepFacesUnavailable({.nr_runs = false}));
    ui::SetupFacts facts;
    addon::FillPreference(&facts, state.settings, false);
    facts.dlss_unavailable = view.dlss_unavailable;
    ui::FinishSetup(&view, &state.overlay, runtime->get_device(), facts, now);
  }
  view.before_fg_unavailable = "Before FG needs a game-facing 64-bit Streamline integration";
  view.AddStartupLocks(state.settings, overlay_api == api::device_api::vulkan, overlay_api == api::device_api::d3d9);
}

void CommitOverlayChangesLocked(AddonState32& state, api::effect_runtime* runtime, const ui::OverlayView&,
                                ui::VulkanNrMode, bool settings_changed) {
  ui::ExecuteOverlayCommitBranch(
      &state.overlay, settings_changed,
      [] {},
      [&] { addon::host::RestoreSessionDefaultsLocked(state); },
      [&] {
        state.settings = ui::Sanitized(state.settings);
        addon::host::ObserveSessionSettingsLocked(state);
        PublishSettings(state);
      },
      [&] { SaveAndApply(&state); },
      [&] { addon::host::SaveSessionSettingsLocked(state); });
  // Retry now, decided by the card's button: a stopped helper starts afresh; otherwise the next FRAME carries it.
  if (std::exchange(state.overlay.retry_now, false)) {
    const auto found = state.devices.find(runtime->get_device());
    state.front->RetryNow(found != state.devices.end() ? &found->second.helper : nullptr);
  }
}

void FlushPendingOverlaySaveLocked() {
  g_state->overlay.pending_ini_save = false;
  SaveAndApply(g_state);
}

void OnDrawOverlay(api::effect_runtime* runtime) {
  try {
    addon::host::DrawEmbeddedOverlay<g_state, &BuildOverlayViewLocked, &CommitOverlayChangesLocked>(runtime);
  }
  CALIBRA_CATCH("draw_overlay", )
}

}  // namespace

// ReShade calls this after loading the add-on, outside the loader lock. A second call comes when ReShade reloads the add-on
// on a module that stayed loaded, after AddonUninit unregistered it: everything registers again.
extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon_module, HMODULE reshade_module) {
  // Fails when ReShade lacks this API version or ImGui table.
  if (!reshade::register_addon(addon_module, reshade_module)) return false;
  delete std::exchange(g_state, nullptr);
  g_state = new AddonState32();
  std::vector<std::string> warnings;
  g_state->settings = ui::LoadSettings(g_state->config, &warnings);
  addon::InstallLogBridge(g_state->settings.log_level);

  const std::filesystem::path game_exe_path = addon::host::ModulePath(nullptr);
  const std::filesystem::path state_directory = addon::CalibraStateDirectory();
  g_state->game_exe_path = game_exe_path;
  g_state->presets_directory = state_directory / L"presets";
  auto user_look_presets = ui::LoadUserLookPresets(g_state->presets_directory);
  static_cast<void>(ui::InitializeStartupLookPreset(
      &g_state->settings, g_state->config, game_exe_path.wstring(), user_look_presets));
  g_state->overlay.look_preset_ui.user_presets = std::move(user_look_presets);
  g_state->overlay.look_preset_ui.user_presets_loaded = true;
  ++g_state->overlay.look_preset_ui.user_presets_revision;
  g_state->front.emplace(ADDON_FILE, addon::host::ModulePath(addon_module).parent_path(), game_exe_path.parent_path(), state_directory, game_exe_path);

  // The pending marker sits next to the latch marker, per game exe, with its own extension. If it survived the
  // last start, that start asked for 9Ex and never got a 9Ex device to present or to destroy: turn the toggle off, once, and say so.
  if (std::optional<std::string> warning = g_state->front->CheckExMarker(&g_state->settings, &g_state->config)) {
    warnings.push_back(std::move(*warning));
  }

  const std::optional<addon::ModuleVersion> reshade_version = addon::ReadModuleVersion(reshade_module);
  const std::filesystem::path vk_marker = addon::host::VkDevicePendingMarkerPath(state_directory, game_exe_path);
  if (vk::DeviceHook::CheckMarker(vk_marker) != vk::DeviceHook::MarkerVerdict::NONE) {  // the 32-bit half never adds NGX's: one tier
    const std::string_view warning = addon::host::TurnDeviceAdjustmentOff(*g_state);
    warnings.emplace_back(warning);
  }
  addon::host::InitSessionMemory(*g_state, state_directory, game_exe_path);
  PublishSettings(*g_state);
  const bool reshade_vulkan_events = (reshade_version && *reshade_version >= addon::MIN_RESHADE_VULKAN_EVENTS);
  vk::DeviceHook::Configure(g_state->settings.adjust_vulkan_devices, false, false, false, reshade_vulkan_events, vk_marker);  // NGX's additions are 64-bit only
  if (addon::host::InstallDeviceHookWithoutVulkanEvents(*g_state, reshade_vulkan_events, &warnings)) {
    addon::host::PinReshade(reshade_module);  // the detour pinned CaLibra: ReShade stays loaded next to it
  }

  reshade::register_event<reshade::addon_event::destroy_command_queue>(OnDestroyCommandQueue);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::init_effect_runtime>(addon::host::OnInitEffectRuntime<g_state>);
  reshade::register_event<reshade::addon_event::reshade_reloaded_effects>(addon::host::OnEffectsReloaded<g_state>);
  reshade::register_event<reshade::addon_event::destroy_effect_runtime>(addon::host::OnDestroyEffectRuntime<g_state>);
  reshade::register_event<reshade::addon_event::reshade_set_current_preset_path>(addon::host::OnSetCurrentPresetPath<g_state>);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::reshade_render_technique>(OnRenderTechnique);
  reshade::register_event<reshade::addon_event::reshade_finish_effects>(OnFinishEffects);
  reshade::register_event<reshade::addon_event::reshade_open_overlay>(addon::host::OnOpenOverlay<g_state>);
  reshade::register_event<reshade::addon_event::reshade_overlay>(addon::host::OnReshadeOverlay<g_state, &BuildOverlayViewLocked, &CommitOverlayChangesLocked,
                                    &FlushPendingOverlaySaveLocked>);
  reshade::register_event<reshade::addon_event::reshade_present>(OnReshadePresent);
  addon::RegisterCreateDeviceEvent(&addon::host::OnCreateDevice<g_state, NOTE_INSTANCE_API_VERSION>);
  addon::RegisterCreateSwapchainEvent(reshade_vulkan_events);  // copy access on a Vulkan swap chain's images (typed API v20 event)
  reshade::register_overlay(addon::host::OVERLAY_TITLE, OnDrawOverlay);

  nr::Logf(nr::LogLevel::INFO, "CaLibra {} (32-bit) registered (ReShade API {}, Dear ImGui {}, ReShade {})", CALIBRA_VERSION,
           RESHADE_API_VERSION, IMGUI_VERSION_NUM,
           (reshade_version ? addon::FormatModuleVersion(*reshade_version) : std::string("of unknown version")));
  nr::Logf(nr::LogLevel::INFO, "NR runs in calibra-helper64.exe next to this add-on (build {})", CALIBRA_BUILD_ID);
  for (const std::string& warning : warnings) {
    nr::Log(nr::LogLevel::WARN, warning);
  }
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon_module, HMODULE reshade_module) {
  if (g_state == nullptr) return;
  g_state->front->Quit();
  addon::RemoveLogBridge();
  reshade::unregister_addon(addon_module, reshade_module);
}

BOOL APIENTRY DllMain(HMODULE /*module*/, DWORD reason, LPVOID reserved) {
  if (addon::host::RefusesLoad(reason)) return FALSE;
  // The process is ending (not a FreeLibrary): a clean exit clears the Vulkan pending marker. No lock, no allocation.
  if (addon::host::ProcessEnding(reason, reserved)) {
    vk::DeviceHook::NoteProcessExit();
    if (g_state != nullptr && g_state->session_pending_marker_armed.load(std::memory_order_acquire)) {
      DeleteFileW(g_state->session_pending_marker.c_str());
    }
  }
  return TRUE;
}
