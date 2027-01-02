#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "text/before_fg_messages.hpp"
#include "ui/calibra_theme.hpp"
#include "ui/controls_coalescer.hpp"
#include "ui/look_presets.hpp"
#include "ui/settings.hpp"
#include "ui/status_text.hpp"
#include "sources/motion_source.hpp"
#include "sources/person_table.hpp"

namespace calibra::ui {
// What the panel shows besides the settings.
struct OverlayView {
  OverlayView() = default;
  OverlayView(const OverlayView&) = delete;
  OverlayView& operator=(const OverlayView&) = delete;

  // Setup's option reasons may refer to these strings.
  std::string after_dlss_problem, before_upscaling_problem;
  std::string status_line;
  std::array<nr::RecordedModel, MAX_PASSES> pass_models{};
  std::string details_backend, details_note;
  bool hudless_on_card = false;  // the working card shows hudless_line too: NR changed what frame generation reads
  std::string hudless_line;
  void AddBeforeFgNote(const text::BeforeFgMessage& note) {
    if (details_note.empty() && note.Severity() == text::BeforeFgSeverity::UNAVAILABLE) details_note = note.Text();
  }
  color::ColorSpace output_space = color::ColorSpace::UNKNOWN;
  nr::Size output_size;
  nr::Size first_stage_input, first_stage_canvas;
  bool lumenite_motion = false;
  struct Activity { uint64_t real = 0, reshade = 0, passes = 0; };
  std::optional<Activity> activity;
  bool legacy_runtime = false;
  uint64_t intermediate_bytes = 0u;
  std::optional<uint64_t> runtime_bytes;  // the NR runtime's own allocation, when its stats report it
  float effective_diffuse_white_nits = 0.f;
  std::optional<color::Encoding> encoding;
  uint32_t last_key_pressed = 0u;         // effect_runtime::last_key_pressed, for hotkey capture
  uint32_t reshade_overlay_vk = 0u;
  // The lines the Details header shows after the status line, also promoted into the status card while it is
  // working (its fixed height has spare lines then). Each is the engine's or the bridge's own text.
  struct SafetyLock {
    std::string_view feature;
    std::string reason;
    bool Settings::* setting = nullptr;  // For persistent latches, the existing setting to restore at next startup.
    bool restore_value = true;
    bool retry_now = false;
  };
  std::vector<SafetyLock> safety_locks;
  void AddStartupLocks(const Settings& settings, bool vulkan, bool d3d9);
  struct StageRun {
    uint32_t first = 0, count = 0;
    nr::Size resolution;
    sources::MotionSource motion = sources::MotionSource::NONE;
    uint32_t planned = 0;
    std::string skip;

  };
  std::array<StageRun, 4> stage_runs{};  // Pre-DLSS, After DLSS, Before FG, On Present. Only passes actually evaluated.
  [[nodiscard]] const char* RecordedStageName(uint32_t pass) const {
    for (size_t i = 0; i < stage_runs.size(); ++i) {
      const auto& group = stage_runs[i];
      if (pass >= group.first && pass - group.first < group.count) return NR_STAGE_NAMES[i];
    }
    return nullptr;
  }
  [[nodiscard]] const char* SharedPresentName(const Settings& settings) const {
    if (stage_runs[2].count) return NR_STAGE_NAMES[2];
    if (stage_runs[3].count) return NR_STAGE_NAMES[3];
    return StageLabel(SourcePick::PRESENT, settings.fg_present == Settings::FgPresent::BEFORE && before_fg_unavailable.empty());
  }
  std::string before_fg_unavailable;
  std::string frame_generation_line;     // FormatFrameGenerationLine; empty before a context exists and in 32-bit games
  bool frame_generation_active = false;  // the working card shows frame_generation_line only when this is set
  bool dlss_latched = false;
  std::string ui_correction_note;  // why UI correction does nothing on this placement
  std::string keep_faces_unavailable;  // Keep faces: non-empty greys its rows, and says why (ui::KeepFacesUnavailable)
  StatusCard card;  // replaces the message line at the top
  std::string mask_note;       // "NR mask: CALIBRA_MASK (1920x1080)", or why not
  std::string frame_generation_warning;  // shown under Pass count when it applies; empty otherwise
  // Why no DLSS placement can run this session (bridged, hooks, ReShade version, the
  // latch); empty when they can. Greys Game state after NR (the NR stage and Motion vectors toggles read it through Setup).
  std::string dlss_unavailable;
  // A Vulkan device, where Auto stays at Present and Before upscaling and After DLSS are explicit choices
  // (SourcePickOf's `explicit_dlss`); their tips name the one-time cost.
  bool dlss_explicit = false;
  bool cross_queue_passes_available = false;
  std::string d3d9ex_readout;
  std::string d3d9ex_unavailable;
  std::string vulkan_nr_unavailable;
  std::string vulkan_native_unavailable;
  std::string vulkan_d3d12_unavailable;
  std::optional<VulkanNrMode> vulkan_nr_running;
  std::string vulkan_nr_note;
  // On a 64-bit Vulkan device's helper view, why After DLSS and Before upscaling are greyed (the helper front's Setup
  // greys only them with it); empty elsewhere.
  std::string vulkan_stages_off;
  // Setup (every option's state, the three highlights, the Why) and the working card's rows, from FinishSetup. `setup`'s views point
  // into this view's own strings (and static text).
  SetupView setup;
  LiveCard live;
  // Native 64-bit Direct3D 12 device whose active, non-stopped DeviceContext populated `stage_runs[0..1]`
  // for this snapshot; null for non-D3D12, bridged, helper, 32-bit, unknown, inactive, stopped, or pre-first-frame views.
  const void* style_c_native_d3d12_device = nullptr;
  bool person_has_table = true;
  bool ray_reconstruction_active = false;
  sources::PersonDepthState person_depth_state = sources::PersonDepthState::UNKNOWN;
  sources::PersonBuildStatus person_build_status = sources::PersonBuildStatus::IDLE;
  sources::PersonPickFeedback person_pick{};
  std::filesystem::path presets_dir;
  std::wstring game_exe_path;
};

struct StyleCNativeD3D12HostFacts {
  bool is_64bit = (sizeof(void*) == 8u);
  bool overlay_api_is_d3d12 = false;
  bool device_registered = false;
  bool helper_view = false;
  bool bridged = false;
  bool vulkan_native_view = false;
  bool has_d3d12_context = false;
  bool settings_enabled = false;
  nr::SessionState session_state = nr::SessionState::OFF;
  bool session_suspended = false;
  bool abandoned = false;
  bool device_lost = false;
  bool held = false;
  bool setup_stopped = false;
  const void* device = nullptr;
};

[[nodiscard]] constexpr const void* ResolveStyleCNativeD3D12Device(
    const StyleCNativeD3D12HostFacts& facts) noexcept {
  if (!facts.is_64bit || !facts.overlay_api_is_d3d12 || !facts.device_registered ||
      facts.helper_view || facts.bridged || facts.vulkan_native_view ||
      !facts.has_d3d12_context || !facts.settings_enabled ||
      facts.session_state != nr::SessionState::ACTIVE || facts.session_suspended ||
      facts.abandoned || facts.device_lost || facts.held || facts.setup_stopped ||
      facts.device == nullptr) {
    return nullptr;
  }
  return facts.device;
}

struct StartupToastState {
  bool started = false;
  bool dismissed = false;
  float elapsed_sec = 0.f;
};

struct LookPresetUiState {
  std::vector<UserLookPreset> user_presets;
  bool user_presets_loaded = false;
  uint64_t user_presets_revision = 0u;
  std::string last_builtin_code;
  // Cached parsed baseline (recomputed only when look_preset key or user_presets_revision changes; zero per-frame parsing/disk I/O).
  bool cache_valid = false;
  std::string cached_key;
  uint64_t cached_revision = 0u;
  bool cached_has_active = false;
  ParsedLookPreset cached_active{};
  bool editing_name = false;
  bool focus_name_next_frame = false;
  std::string rename_target_id;  // non-empty = renaming existing preset; empty = saving new / overwrite
  std::array<char, 256> name_buf{};
  std::string name_error;
  // Confirmation modal payloads (PresetOverwrite / PresetDelete).
  std::string pending_overwrite_name;
  std::string pending_delete_id;
  std::string pending_delete_name;
  bool mine_popup_open = false;
  bool mine_popup_just_opened = false;
  bool mine_popup_owner_seen = false;
  r24::Vec2f mine_anchor_min{};
  r24::Vec2f mine_anchor_max{};
};

// Panel state kept across frames.
struct OverlayState {
  DragState drag;
  bool language_changed = false;
  OverlayView::Activity activity_start{}, activity_delta{};
  std::chrono::steady_clock::time_point activity_since{};
  double activity_seconds = 0.0;
  Settings::FgPresent activity_mode = Settings::FgPresent::OFF;
  bool capturing_key = false;
  std::optional<std::string_view> capturing_key_target;
  // Set on the frame a new hotkey is captured. That key press is still "pressed" in the same
  // frame's input snapshot, so the hotkey handler must skip it once instead of toggling Enable.
  bool key_captured_this_frame = false;
  // 1.1.0: when DrawOverlay last showed the capture; a capture not shown for a moment (the overlay closed, another tab) ends (ExpireKeyCapture).
  std::chrono::steady_clock::time_point capture_seen;
  bool defaults_view = false;   // session only; the add-on keeps it when the overlay closes
  bool standalone_open = false;
  bool dock_collapsed = false;
  bool top_island_pinned = false;
  r24::PinnedFpsTracker pinned_fps;
  std::chrono::steady_clock::time_point fps_last_tick{};
  uint32_t static_overlay_settle_frames = 0u;
  uint64_t last_static_overlay_sig = 0u;
  bool reshade_overlay_open = false;
  bool switch_to_standalone = false;
  bool reshade_toggled_this_frame = false;
  StartupToastState startup_toast;
  std::chrono::steady_clock::time_point toast_last_tick{};
  bool startup_toast_was_visible = false;
  bool cursor_guard_active = false;
  bool saved_mouse_draw_cursor = false;
  bool popup_or_modal_open = false;
  bool alert_dismissed = false;
  uint64_t dismissed_alert_sig = 0u;
  bool alert_expanded = false;
  uint32_t active_tab = 0u;
  uint32_t active_pass = 1u;
  bool split_compare = false;
  float split_ratio = 0.5f;
  bool split_dragging = false;
  bool continuous_drag_active = false;
  bool pending_ini_save = false;
  uint32_t drag_focus_row_id = 0u;
  uint32_t drag_focus_card_id = 0u;
  uint32_t force_save_pass_mask = 0u;
  uint64_t widget_reset_epoch = 0u;
  float vertical_desired_height = 0.f;
  uint32_t vertical_measured_tab = 0xFFFFFFFFu;
  uint32_t vertical_measured_pass = 0u;
  bool vertical_scrolled = false;
  r24::TooltipDwellTracker tooltip_dwell;
  r24::ConservedNavState home_nav;
  std::chrono::steady_clock::time_point nav_last_tick{};
  float island_bg_t = 1.f;
  bool island_was_hot = false;
  bool page_text_input_active = false;
  std::array<char, 1024> snippet_buf{};
  std::string snippet_synced;
  bool modal_was_open = false;
  std::string_view enable_warning_key;  // requested checkbox confirmation; ImGui owns the open modal
  bool confirm_present_stage = false;  // The diagram changes both Source and FG placement when the warning is accepted.
  bool confirm_restore = false;  // the first click of Restore all defaults
  bool defaults_restored = false;
  bool retry_now = false;        // the add-on calls DeviceContext::RetryNow after DrawOverlay and clears it
  // An APPLY_ON_RELEASE slider being held: the value it shows. The setting keeps the applied one until release.
  std::optional<int> pending_release;
  std::string_view pending_key;  // the held row's key (schema keys are static)
  // The Setup highlights' settle, for the device they belong to (a change of device starts it afresh).
  SetupSettle setup_settle;
  const void* setup_device = nullptr;
  sources::PersonPickUiState person_pick{};
  LookPresetUiState look_preset_ui{};
};

// True while an interactive (non-pinned) panel is open and the user is typing in a text field (preset name or runtime path).
[[nodiscard]] inline bool IsOverlayTyping(const OverlayState& state) noexcept {
  const bool panel_open =
      (state.standalone_open && !state.top_island_pinned) || state.reshade_overlay_open;
  return panel_open && (state.page_text_input_active || state.look_preset_ui.editing_name);
}

// Resolves Setup from `facts` (the shown device's), settles its highlights in `state` and, for a working card, builds the card's rows. Sets
// `view->setup` and `view->live`; `view->card` must be set already. `device`: the shown device's identity. `facts`' views must outlive the draw.
void FinishSetup(OverlayView* view, OverlayState* state, const void* device, const SetupFacts& facts, std::chrono::steady_clock::time_point now);

bool DrawStagePicker(const OverlayView& view, Settings* settings, OverlayState* state);

// Draws the CaLibra panel inside the window ReShade opened for it, editing `settings`
// in place. Returns true when a setting changed; the caller then sanitises, saves and applies.
bool DrawOverlay(const OverlayView& view, Settings* settings, OverlayState* state);

// 1.1.0: a hotkey capture the overlay has not shown for a moment (Esc closed ReShade's overlay, or another tab is open) ends, keeping the old hotkey, so
// the hotkey (which a capture holds off) works again. Called at each present.
inline void ExpireKeyCapture(OverlayState* state, std::chrono::steady_clock::time_point now) {
  if (state->capturing_key && now - state->capture_seen > std::chrono::milliseconds(250)) {
    state->capturing_key = false;
    state->capturing_key_target.reset();
  }
}

inline constexpr float SPLIT_RATIO_MIN = 0.05f;
inline constexpr float SPLIT_RATIO_MAX = 0.95f;

[[nodiscard]] inline std::optional<float> ActiveSplitRatio(const OverlayState& state) {
  if (!state.split_compare) return std::nullopt;
  return std::clamp(state.split_ratio, SPLIT_RATIO_MIN, SPLIT_RATIO_MAX);
}

inline void ResetTransientOverlayState(OverlayState* state) {
  if (state == nullptr) return;
  ++state->widget_reset_epoch;
  state->drag = {};
  state->split_dragging = false;
  state->continuous_drag_active = false;
  state->drag_focus_row_id = 0u;
  state->drag_focus_card_id = 0u;
  state->vertical_scrolled = false;
  state->tooltip_dwell.Reset();
  state->home_nav.SnapTo(state->active_tab);
  state->nav_last_tick = {};
  state->pinned_fps.Reset();
  state->fps_last_tick = {};
  state->page_text_input_active = false;
  state->modal_was_open = false;
  state->capturing_key = false;
  state->capturing_key_target.reset();
  state->key_captured_this_frame = false;
  state->enable_warning_key = {};
  state->confirm_present_stage = false;
  state->confirm_restore = false;
  state->defaults_restored = false;
  state->pending_release.reset();
  state->pending_key = {};
  state->retry_now = false;
  state->popup_or_modal_open = false;
  state->alert_expanded = false;
  state->switch_to_standalone = false;
  sources::CancelPersonPick(&state->person_pick);
  state->look_preset_ui.editing_name = false;
  state->look_preset_ui.focus_name_next_frame = false;
  state->look_preset_ui.rename_target_id.clear();
  state->look_preset_ui.name_error.clear();
  state->look_preset_ui.pending_overwrite_name.clear();
  state->look_preset_ui.pending_delete_id.clear();
  state->look_preset_ui.pending_delete_name.clear();
  state->look_preset_ui.mine_popup_open = false;
  state->look_preset_ui.mine_popup_just_opened = false;
  state->look_preset_ui.mine_popup_owner_seen = false;
}

struct DragCommitAction {
  bool publish_only = false;
  bool save_and_apply = false;
};

// Pure state machine for drag-deferred ReShade.ini persistence: live-publishes in memory during continuous drags,
// then commits a single full SaveAndApply on drag release or panel close.
[[nodiscard]] inline DragCommitAction EvaluateDragCommit(bool settings_changed, bool continuous_drag_active,
                                                         bool panel_open, bool* pending_ini_save) noexcept {
  if (pending_ini_save == nullptr) return {};
  if (!panel_open) {
    if (*pending_ini_save || settings_changed) {
      *pending_ini_save = false;
      return {.publish_only = false, .save_and_apply = true};
    }
    return {};
  }
  if (settings_changed) {
    if (continuous_drag_active) {
      *pending_ini_save = true;
      return {.publish_only = true, .save_and_apply = false};
    }
    *pending_ini_save = false;
    return {.publish_only = false, .save_and_apply = true};
  }
  if (*pending_ini_save && !continuous_drag_active) {
    *pending_ini_save = false;
    return {.publish_only = false, .save_and_apply = true};
  }
  return {};
}

}  // namespace calibra::ui
