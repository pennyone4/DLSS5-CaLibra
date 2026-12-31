#pragma once

// Pure C++20 standalone console lifecycle, hotkey arbitration, and paired cursor-guard state machine.
// Free of ReShade/ImGui dependencies so calibra_unit_tests covers all transitions offline.

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <utility>

#include "ui/overlay.hpp"

namespace calibra::ui {
inline constexpr bool STANDALONE_HOME_ENABLED = true;

enum class StandaloneAction : uint8_t {
  None = 0u,
  ToggledStandalone = 1u,
  ClosedStandalone = 2u,
  SwitchFromReshade = 3u,
};

struct OverlayViewCachePolicy {
  static constexpr auto kRefreshInterval = std::chrono::milliseconds(100);
  static constexpr auto kReshadeKeyRefreshInterval = std::chrono::milliseconds(500);
};

struct OverlayViewRefreshInput {
  bool has_cached_view = false;
  bool force_refresh = false;
  bool device_changed = false;
  bool settings_generation_changed = false;
  bool pinned_only = false;
  std::chrono::steady_clock::time_point now{};
  std::chrono::steady_clock::time_point last_built{};
};

[[nodiscard]] inline bool ShouldRebuildOverlayView(const OverlayViewRefreshInput& in) noexcept {
  return !in.pinned_only && (!in.has_cached_view || in.force_refresh || in.device_changed ||
      in.settings_generation_changed || in.now - in.last_built >= OverlayViewCachePolicy::kRefreshInterval);
}

[[nodiscard]] inline bool ShouldRefreshReshadeKey(bool has_cached, bool force,
                                                 std::chrono::steady_clock::time_point now,
                                                 std::chrono::steady_clock::time_point last_checked) noexcept {
  return !has_cached || force || now - last_checked >= OverlayViewCachePolicy::kReshadeKeyRefreshInterval;
}

[[nodiscard]] inline Settings MergeSettingsAfterDraw(const Settings& current, const Settings& before,
                                                     Settings after) noexcept {
  if (!before.dlss_placement_blocked && current.dlss_placement_blocked) after.dlss_placement_blocked = true;
  if (before.vulkan_native_nr && !current.vulkan_native_nr) after.vulkan_native_nr = false;
  if (after.enabled == before.enabled) after.enabled = current.enabled;
  const uint32_t new_latches = current.startup_latches & ~before.startup_latches;
  after.startup_latches |= new_latches;
  if (new_latches & Settings::LATCH_D3D9EX) after.use_d3d9ex = current.use_d3d9ex;
  if (new_latches & Settings::LATCH_VK_DEVICE) after.adjust_vulkan_devices = current.adjust_vulkan_devices;
  if (new_latches & Settings::LATCH_VK_NGX) after.adjust_vulkan_devices_for_ngx = current.adjust_vulkan_devices_for_ngx;
  return after;
}

inline void MergeOverlayStateAfterDraw(OverlayState* target, const OverlayState& after,
                                       uint64_t open_gen_before, uint64_t open_gen_now) {
  const bool open_event = open_gen_before != open_gen_now;
  const bool reshade_open = target->reshade_overlay_open;
  const bool reshade_toggled = target->reshade_toggled_this_frame;
  const bool standalone_open = target->standalone_open;
  const bool pinned = target->top_island_pinned;
  const bool guard = target->cursor_guard_active;
  const auto toast = target->startup_toast;
  const auto settle = target->static_overlay_settle_frames;
  const uint32_t force_save_pass_mask = target->force_save_pass_mask | after.force_save_pass_mask;
  const uint64_t widget_reset_epoch = std::max(target->widget_reset_epoch, after.widget_reset_epoch);
  *target = after;
  target->force_save_pass_mask = force_save_pass_mask;
  target->widget_reset_epoch = widget_reset_epoch;
  if (open_event) {
    ResetTransientOverlayState(target);
    target->force_save_pass_mask = force_save_pass_mask;
    target->reshade_overlay_open = reshade_open;
    target->reshade_toggled_this_frame = reshade_toggled;
    target->standalone_open = standalone_open;
    target->top_island_pinned = pinned;
    target->cursor_guard_active = guard;
    target->startup_toast = toast;
    target->static_overlay_settle_frames = settle;
  }
}

struct OverlayCommitPlan {
  bool panel_side_only = false;
  bool effective_settings_changed = false;
  bool write_panel_side_ini = false;
  uint32_t resolved_panel_side = PANEL_SIDE_RIGHT;
};

[[nodiscard]] inline OverlayCommitPlan ResolveOverlayCommitPlan(bool settings_changed, bool defaults_restored,
                                                                const Settings& before,
                                                                const Settings& work) noexcept {
  const bool side_only = settings_changed && !defaults_restored && IsPanelSideOnlyChange(before, work);
  const uint32_t side = (work.panel_side == PANEL_SIDE_LEFT) ? PANEL_SIDE_LEFT : PANEL_SIDE_RIGHT;
  return {
      .panel_side_only = side_only,
      .effective_settings_changed = settings_changed && !side_only,
      .write_panel_side_ini = side_only,
      .resolved_panel_side = side,
  };
}

// Tracks ReShade 6.8's 4-slot D3D12 ImGui vertex/index upload ring (_frame_count % 4)
// vs D3D12 immediate_command_list's NUM_COMMAND_FRAMES = 8 in-flight budget.
class OverlayFenceTracker {
 public:
  static constexpr uint32_t kRingSlots = 4u;

  // Returns the minimum fence value that must complete on GPU before ReShade maps the current
  // slot's ImGui vertex/index upload buffer. Returns 0 when overlay is inactive (zero overhead).
  [[nodiscard]] uint64_t ComputeWaitTarget(bool overlay_active) const noexcept {
    if (!overlay_active || last_signaled_seq_ == 0u) return 0u;
    uint64_t target = slot_fence_[present_slot_];
    // Also cap in-flight overlay frames to <= 2 across runtime/resize resets where ReShade's
    // _frame_count resets to 0 and shifts modulo-4 phase.
    if (last_signaled_seq_ >= 3u) {
      const uint64_t sliding = last_signaled_seq_ - 2u;
      if (sliding > target) target = sliding;
    }
    return target;
  }

  void RecordSignal(uint64_t seq) noexcept {
    if (seq == 0u) return;
    last_signaled_seq_ = seq;
    slot_fence_[present_slot_] = seq;
  }

  void AdvancePresentSlot() noexcept {
    present_slot_ = (present_slot_ + 1u) & (kRingSlots - 1u);
  }

  void OnRuntimeReset() noexcept {
    // Conservative: force every slot to wait for the latest signaled overlay frame before reuse.
    slot_fence_.fill(last_signaled_seq_);
    present_slot_ = 0u;
  }

  [[nodiscard]] uint32_t PresentSlot() const noexcept { return present_slot_; }
  [[nodiscard]] uint64_t LastSignaledSeq() const noexcept { return last_signaled_seq_; }

 private:
  uint32_t present_slot_ = 0u;
  uint64_t last_signaled_seq_ = 0u;
  std::array<uint64_t, kRingSlots> slot_fence_{};
};

// Returns true when ReShade's [OVERLAY] TutorialProgress is unset or < 4 so standalone/first-time
// launches suppress ReShade's onboarding banner and 4-step tutorial.
[[nodiscard]] inline bool ShouldSuppressReshadeTutorial(std::string_view raw_value) noexcept {
  while (!raw_value.empty() &&
         (raw_value.front() == ' ' || raw_value.front() == '\t' || raw_value.front() == '\r' ||
          raw_value.front() == '\n' || raw_value.front() == '\0')) {
    raw_value.remove_prefix(1u);
  }
  while (!raw_value.empty() &&
         (raw_value.back() == ' ' || raw_value.back() == '\t' || raw_value.back() == '\r' ||
          raw_value.back() == '\n' || raw_value.back() == '\0')) {
    raw_value.remove_suffix(1u);
  }
  if (raw_value.empty()) return true;
  int progress = 0;
  const auto [ptr, ec] = std::from_chars(raw_value.data(), raw_value.data() + raw_value.size(), progress);
  if (ec != std::errc{} || ptr != raw_value.data() + raw_value.size()) {
    return true;
  }
  return progress < 4;
}

// The public config API returns four NUL-separated elements and a trailing NUL.
[[nodiscard]] inline std::optional<std::array<int, 4>> ParseReshadeOverlayTuple(std::string_view raw) noexcept {
  if (!raw.empty() && raw.back() == '\0') raw.remove_suffix(1u);
  const char separator = raw.find('\0') != std::string_view::npos ? '\0' : ',';
  std::array<int, 4> values{};
  for (size_t i = 0; i < values.size(); ++i) {
    const size_t split = raw.find(separator);
    if ((split == std::string_view::npos) != (i + 1 == values.size())) return std::nullopt;
    auto token = raw.substr(0, split);
    if (token.empty()) return std::nullopt;
    const auto [ptr, error] = std::from_chars(token.data(), token.data() + token.size(), values[i]);
    if (error != std::errc{} || ptr != token.data() + token.size()) return std::nullopt;
    if (split != std::string_view::npos) raw.remove_prefix(split + 1);
  }
  return values;
}

[[nodiscard]] inline bool ShouldRestoreLegacyShiftHomeKey(std::string_view raw_nul_separated) noexcept {
  return ParseReshadeOverlayTuple(raw_nul_separated) == std::array{36, 0, 1, 0};
}

[[nodiscard]] inline uint32_t ParseReshadePlainOverlayVk(std::string_view raw_nul_separated) noexcept {
  if (raw_nul_separated.empty() || raw_nul_separated == std::string_view("\0", 1u)) return 0x24u;
  const auto values = ParseReshadeOverlayTuple(raw_nul_separated);
  if (!values) return 0u;
  const auto [vk, ctrl, shift, alt] = *values;
  return vk >= 1 && vk <= 255 && ctrl == 0 && shift == 0 && alt == 0 ? static_cast<uint32_t>(vk) : 0u;
}

inline constexpr float STARTUP_TOAST_FADE_IN_SEC = 0.25f;
inline constexpr float STARTUP_TOAST_HOLD_SEC = 5.25f;
inline constexpr float STARTUP_TOAST_FADE_OUT_SEC = 0.50f;

inline void DismissStartupToast(StartupToastState* toast) noexcept {
  if (toast != nullptr) toast->dismissed = true;
}

[[nodiscard]] inline float StepStartupToast(StartupToastState* toast, float dt_sec, bool any_panel_open) noexcept {
  if (toast == nullptr || toast->dismissed) return 0.f;
  if (any_panel_open) {
    DismissStartupToast(toast);
    return 0.f;
  }
  if (!std::exchange(toast->started, true)) toast->elapsed_sec = 0.f;
  else toast->elapsed_sec += std::clamp(dt_sec, 0.f, 0.1f);

  constexpr float hold_end = STARTUP_TOAST_FADE_IN_SEC + STARTUP_TOAST_HOLD_SEC;
  constexpr float total = hold_end + STARTUP_TOAST_FADE_OUT_SEC;
  if (toast->elapsed_sec >= total) {
    DismissStartupToast(toast);
    return 0.f;
  }
  if (toast->elapsed_sec < STARTUP_TOAST_FADE_IN_SEC) {
    return r24::SmoothStep01(toast->elapsed_sec / STARTUP_TOAST_FADE_IN_SEC);
  }
  return toast->elapsed_sec <= hold_end ? 1.f : r24::SmoothStep01((total - toast->elapsed_sec) / STARTUP_TOAST_FADE_OUT_SEC);
}

inline constexpr uint64_t FNV1A_OFFSET_64 = 14695981039346656037ull;

[[nodiscard]] constexpr uint64_t MixFnv64(uint64_t h, uint64_t value) noexcept {
  for (uint32_t b = 0u; b < 8u; ++b) {
    h ^= (value >> (b * 8u)) & 0xFFu;
    h *= 1099511628211ull;
  }
  return h;
}

inline void UpdateStaticOverlaySettle(OverlayState* state, uint64_t visual_sig,
                                      uint32_t settle_frames = 8u) noexcept {
  if (state == nullptr) return;
  if (visual_sig != state->last_static_overlay_sig) {
    state->last_static_overlay_sig = visual_sig;
    state->static_overlay_settle_frames = settle_frames;
  } else if (state->static_overlay_settle_frames > 0u) {
    --state->static_overlay_settle_frames;
  }
}

[[nodiscard]] inline bool NeedsD3d12OverlayFence(const OverlayState& state, bool draw_standalone,
                                                 bool /*draw_startup_toast*/ = false) noexcept {
  if (state.reshade_overlay_open || state.split_dragging || (draw_standalone && !state.top_island_pinned)) return true;
  return state.static_overlay_settle_frames > 0u;
}

// Logic A: the first PanelKey press wakes the pinned island. The next closes it and arms the D3D12 fence drain.
inline void ToggleStandaloneOrWakePinned(OverlayState* state) noexcept {
  if (state == nullptr) return;
  if (state->standalone_open && state->top_island_pinned) {
    state->top_island_pinned = false;
    state->static_overlay_settle_frames = 8u;
    return;
  }
  state->standalone_open = !state->standalone_open;
  state->top_island_pinned = false;
  if (!state->standalone_open) {
    state->static_overlay_settle_frames = 8u;
    ResetTransientOverlayState(state);
  }
}

inline void ActivateStandaloneFromReshade(OverlayState* state, bool standalone_enabled = STANDALONE_HOME_ENABLED) noexcept {
  if (state == nullptr || !standalone_enabled) return;
  state->reshade_overlay_open = false;
  state->reshade_toggled_this_frame = false;
  DismissStartupToast(&state->startup_toast);
  state->switch_to_standalone = false;
  state->standalone_open = true;
  state->dock_collapsed = false;
  state->top_island_pinned = false;
  state->static_overlay_settle_frames = 8u;
  ResetTransientOverlayState(state);
}

// ReShade owns its visibility changes. Cancel the event while recording a CaLibra key.
[[nodiscard]] inline bool HandleOpenOverlayEvent(OverlayState* state, bool open, bool /*is_non_gamepad*/,
                                                 bool /*standalone_enabled*/ = STANDALONE_HOME_ENABLED) {
  if (state == nullptr) return false;
  if (state->capturing_key) return true;

  state->reshade_overlay_open = open;
  state->reshade_toggled_this_frame = true;
  state->static_overlay_settle_frames = 8u;
  if (open) {
    state->standalone_open = false;
    state->top_island_pinned = false;
    state->cursor_guard_active = false;
    DismissStartupToast(&state->startup_toast);
  }
  ResetTransientOverlayState(state);
  return false;
}

[[nodiscard]] inline StandaloneAction StepStandaloneHotkeys(OverlayState* state, bool panel_key_pressed,
                                                            bool any_modifier_down, bool esc_pressed,
                                                            bool standalone_enabled = STANDALONE_HOME_ENABLED,
                                                            bool reshade_input_busy = false) {
  if (state == nullptr) return StandaloneAction::None;
  const bool reshade_toggled = std::exchange(state->reshade_toggled_this_frame, false);
  if (!standalone_enabled || state->capturing_key || state->key_captured_this_frame) return StandaloneAction::None;
  if (panel_key_pressed && !any_modifier_down && !reshade_toggled) {
    if (IsOverlayTyping(*state)) return StandaloneAction::None;
    if (state->reshade_overlay_open) {
      return reshade_input_busy ? StandaloneAction::None : StandaloneAction::SwitchFromReshade;
    }
    ToggleStandaloneOrWakePinned(state);
    if (state->standalone_open) {
      DismissStartupToast(&state->startup_toast);
      state->static_overlay_settle_frames = 8u;
    }
    return StandaloneAction::ToggledStandalone;
  }
  if (esc_pressed && state->standalone_open && !state->top_island_pinned && !state->reshade_overlay_open) {
    if (state->popup_or_modal_open) {
      return StandaloneAction::None;
    }
    state->standalone_open = false;
    state->top_island_pinned = false;
    state->static_overlay_settle_frames = 8u;
    ResetTransientOverlayState(state);
    return StandaloneAction::ClosedStandalone;
  }
  return StandaloneAction::None;
}

// Input blocking and forced software cursor apply strictly while standalone UI is interactive (unpinned) or user is dragging split grip.
[[nodiscard]] inline bool WantsStandaloneInputGuard(const OverlayState& state,
                                                    bool standalone_enabled = STANDALONE_HOME_ENABLED) noexcept {
  return (standalone_enabled && state.standalone_open && !state.top_island_pinned) || state.split_dragging;
}

// Paired MouseDrawCursor save/restore: never writes io.MouseDrawCursor during normal gameplay.
inline void SyncCursorGuard(OverlayState* state, bool wants_guard, bool* io_mouse_draw_cursor,
                            bool reshade_overlay_open = false) noexcept {
  if (state == nullptr || io_mouse_draw_cursor == nullptr) return;
  if (reshade_overlay_open) {
    state->cursor_guard_active = false;
    return;
  }
  if (wants_guard) {
    if (!state->cursor_guard_active) {
      state->saved_mouse_draw_cursor = *io_mouse_draw_cursor;
      state->cursor_guard_active = true;
    }
    *io_mouse_draw_cursor = true;
  } else if (state->cursor_guard_active) {
    *io_mouse_draw_cursor = state->saved_mouse_draw_cursor;
    state->cursor_guard_active = false;
  }
}

template <typename OnSettingsChangedFn, typename RestoreDefaultsFn, typename PublishOnlyFn,
          typename SaveAndApplyFn, typename SaveLanguageFn>
inline void ExecuteOverlayCommitBranch(
    OverlayState* overlay, bool settings_changed,
    OnSettingsChangedFn&& on_settings_changed,
    RestoreDefaultsFn&& restore_defaults,
    PublishOnlyFn&& publish_only,
    SaveAndApplyFn&& save_and_apply,
    SaveLanguageFn&& save_language) {
  const bool panel_open = overlay->standalone_open || overlay->reshade_overlay_open;
  const DragCommitAction commit = EvaluateDragCommit(
      settings_changed, overlay->continuous_drag_active, panel_open, &overlay->pending_ini_save);
  if (settings_changed) {
    on_settings_changed();
  }
  restore_defaults();
  if (commit.publish_only) {
    publish_only();
  } else if (commit.save_and_apply) {
    save_and_apply();
  } else if (overlay->language_changed) {
    save_language();
  }
}

template <typename ConfigStoreLike, typename CommitOverlayFn>
inline void ApplyOverlayDrawCommit(
    Settings* live_settings, OverlayState* live_overlay,
    const Settings& settings_before, Settings&& settings_work,
    bool defaults_restored, bool settings_changed,
    bool was_pinned, uint64_t draw_settings_gen,
    uint64_t* settings_generation, uint64_t* view_settings_gen, bool* view_dirty,
    ConfigStoreLike* config, CommitOverlayFn&& commit_overlay) {
  live_overlay->defaults_restored = defaults_restored;
  const uint64_t generation_before_commit = *settings_generation;
  const VulkanNrMode route_before_commit = live_settings->vulkan_nr;
  const OverlayCommitPlan commit_plan = ResolveOverlayCommitPlan(
      settings_changed, defaults_restored, settings_before, settings_work);
  if (commit_plan.write_panel_side_ini) {
    live_settings->panel_side = commit_plan.resolved_panel_side;
    config->Set("PanelSide", commit_plan.resolved_panel_side == PANEL_SIDE_LEFT ? "0" : "1");
  }
  const bool effective_settings_changed = commit_plan.effective_settings_changed;
  if (effective_settings_changed) {
    *live_settings = MergeSettingsAfterDraw(*live_settings, settings_before, std::move(settings_work));
  }
  const bool retry_requested = live_overlay->retry_now;
  commit_overlay(route_before_commit, effective_settings_changed);
  if ((effective_settings_changed && !live_overlay->continuous_drag_active) ||
      retry_requested || was_pinned != live_overlay->top_island_pinned) {
    *view_dirty = true;
  } else if (effective_settings_changed && live_overlay->continuous_drag_active &&
             draw_settings_gen == generation_before_commit && *view_settings_gen == draw_settings_gen) {
    *view_settings_gen = *settings_generation;
  }
}

template <typename FlushPendingSaveFn>
inline bool StepPostOverlayDrawLifecycle(
    OverlayState* overlay, bool draw_toast, bool draw_passive_overlay_match_gen,
    uint64_t visual_sig, FlushPendingSaveFn&& flush_pending_save) {
  const bool toast_just_hidden = std::exchange(overlay->startup_toast_was_visible, draw_toast) && !draw_toast;
  const bool standalone_active = overlay->standalone_open;
  const bool panel_open = standalone_active || overlay->reshade_overlay_open;
  const bool draw_passive_overlay = !standalone_active && (draw_toast || overlay->split_compare);
  if (draw_passive_overlay && draw_passive_overlay_match_gen) {
    UpdateStaticOverlaySettle(overlay, visual_sig == 0u ? 1u : visual_sig);
  }
  if (toast_just_hidden) overlay->static_overlay_settle_frames = 8u;
  const bool overlay_active = NeedsD3d12OverlayFence(*overlay, standalone_active, draw_toast);
  if (!panel_open && !draw_passive_overlay && overlay->static_overlay_settle_frames > 0u) {
    --overlay->static_overlay_settle_frames;
  }
  if ((!panel_open || !overlay->continuous_drag_active) && overlay->pending_ini_save) {
    flush_pending_save();
  }
  return overlay_active;
}

template <typename DeltaLike, typename UiMemoryLike, typename ConfigStoreLike>
inline void WriteUiSessionMemoryDelta(const DeltaLike& delta, const UiMemoryLike& ui_memory,
                                      std::string_view dock_key, std::string_view pinned_key,
                                      ConfigStoreLike* config) {
  if (delta.write_dock_collapsed) config->Set(dock_key, ui_memory.dock_collapsed ? "1" : "0");
  if (delta.write_pinned) config->Set(pinned_key, ui_memory.pinned ? "1" : "0");
}

}  // namespace calibra::ui
