#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "ui/standalone_lifecycle.hpp"

namespace calibra::addon {
inline constexpr uint32_t AUTO_START_WARMUP_FRAMES = 60u;
inline constexpr auto AUTO_START_WARMUP_DURATION = std::chrono::milliseconds(1500);
inline constexpr uint32_t TRIAL_CONFIRM_FRAMES = 120u;
inline constexpr auto TRIAL_CONFIRM_DURATION = std::chrono::milliseconds(3000);
inline constexpr char UI_DOCK_COLLAPSED_KEY[] = "UiDockCollapsed";
inline constexpr char UI_PINNED_KEY[] = "UiPinned";
inline constexpr std::string_view SESSION_CRASH_LOCK_FEATURE = "自动开启保护";
inline constexpr std::string_view SESSION_CRASH_LOCK_REASON =
    "上次自动开启神经渲染后游戏异常退出，本次已安全暂停；确认画面正常后可手动重新开启。";

struct SessionGuardSnapshot {
  bool enabled = false;
  ui::PlacementSource source = ui::PlacementSource::AUTO;
  bool pre_upscale = false;
  // PresentWithFrameGen is the INI key for this same Settings field.
  ui::Settings::FgPresent fg_present{};
  bool allow_cross_queue_passes = false;
  ui::VulkanNrMode vulkan_nr = ui::VulkanNrMode::NATIVE;
  std::array<ui::PassStage, ui::MAX_PASSES - 1u> pass_stages{};

  bool operator==(const SessionGuardSnapshot&) const = default;
};

[[nodiscard]] inline SessionGuardSnapshot ExtractSessionGuard(const ui::Settings& live) {
  SessionGuardSnapshot guard{.enabled = live.enabled,
                             .source = live.source,
                             .pre_upscale = live.pre_upscale,
                             .fg_present = live.fg_present,
                             .allow_cross_queue_passes = live.allow_cross_queue_passes,
                             .vulkan_nr = live.vulkan_nr};
  for (size_t i = 0; i < guard.pass_stages.size(); ++i) guard.pass_stages[i] = live.passes[i].stage;
  return guard;
}

[[nodiscard]] inline ui::Settings ApplySessionGuardToCopy(ui::Settings copy, const SessionGuardSnapshot& confirmed) {
  copy.enabled = confirmed.enabled;
  copy.source = confirmed.source;
  copy.pre_upscale = confirmed.pre_upscale;
  copy.fg_present = confirmed.fg_present;
  copy.allow_cross_queue_passes = confirmed.allow_cross_queue_passes;
  copy.vulkan_nr = confirmed.vulkan_nr;
  for (size_t i = 0; i < confirmed.pass_stages.size(); ++i) copy.passes[i].stage = confirmed.pass_stages[i];
  return copy;
}

enum class SessionPhase : uint8_t { Idle, WarmupAutoEnable, ConfirmingAutoEnable, ConfirmingTrial };

struct StartupInitResult {
  bool live_enabled = false;
  bool poller_seen_enabled = false;
  bool write_disabled_to_ini = false;
  bool delete_stale_marker = false;
  bool recovered_from_crash = false;
};

struct SessionTickResult {
  bool arm_auto_enable = false;
  bool write_startup_marker = false;
  bool delete_startup_marker = false;
  bool persist_confirmed = false;
};

struct UserChangeResult {
  bool delete_startup_marker = false;
  bool reset_nr_sample = false;
};

class SessionMemory {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;

  StartupInitResult Init(const ui::Settings& loaded, std::optional<bool> start_enabled_override,
                         bool stale_pending_marker) {
    *this = SessionMemory{};
    StartupInitResult result{.live_enabled = loaded.enabled,
                             .poller_seen_enabled = loaded.enabled,
                             .delete_stale_marker = stale_pending_marker};
    confirmed_ = ExtractSessionGuard(loaded);
    if (loaded.enabled) {
      if (start_enabled_override == false || (!start_enabled_override && stale_pending_marker)) {
        confirmed_.enabled = false;
        result.live_enabled = false;
        result.poller_seen_enabled = false;
        result.write_disabled_to_ini = true;
        result.recovered_from_crash = !start_enabled_override;
      } else if (!start_enabled_override) {
        SetPhase(SessionPhase::WarmupAutoEnable);
        result.live_enabled = false;
      }
    }
    crash_notice_active_ = result.recovered_from_crash;
    last_observed_ = confirmed_;
    last_observed_.enabled = result.live_enabled;
    return result;
  }

  [[nodiscard]] SessionPhase Phase() const noexcept { return phase_; }
  [[nodiscard]] bool NeedsFrameTick() const noexcept { return needs_frame_tick_; }
  [[nodiscard]] bool CrashNoticeActive() const noexcept { return crash_notice_active_; }

  SessionTickResult OnPrimaryPresent(const ui::Settings& live, TimePoint now, uint32_t swapchain_w,
                                     uint32_t swapchain_h, bool nr_applied_this_frame) {
    const bool clear_marker = std::exchange(marker_cleanup_pending_, false);
    auto result = Tick(live, now, swapchain_w, swapchain_h, nr_applied_this_frame);
    result.delete_startup_marker |= clear_marker;
    needs_frame_tick_ = phase_ != SessionPhase::Idle;
    return result;
  }

  // Only settings edits reach this path. Keep the immediate mutation separate from marker cleanup.
  UserChangeResult OnUserSettingsChanged(const ui::Settings& live, bool live_enabled_changed) {
    const auto guard = ExtractSessionGuard(live);
    const auto previous = std::exchange(last_observed_, guard);
    if (guard.enabled && live_enabled_changed) crash_notice_active_ = false;
    if (guard == previous) return {};

    if (phase_ == SessionPhase::WarmupAutoEnable && !live_enabled_changed) return {};
    if (!guard.enabled && live_enabled_changed) confirmed_.enabled = false;
    return BeginTrial(guard);
  }

  UserChangeResult OnUserSettingsChanged(const ui::Settings& live) {
    return OnUserSettingsChanged(live, live.enabled != last_observed_.enabled);
  }

  UserChangeResult OnExternalEnabledOverride(bool enabled, const ui::Settings& live) {
    confirmed_.enabled = enabled;
    last_observed_ = ExtractSessionGuard(live);
    if (enabled) crash_notice_active_ = false;
    return BeginTrial(last_observed_);
  }

  UserChangeResult OnDeviceLoss() {
    SetPhase(SessionPhase::Idle);
    ResetWindow();
    return {};
  }

  UserChangeResult OnDefaultsRestored(const ui::Settings& live) {
    crash_notice_active_ = false;
    last_observed_ = ExtractSessionGuard(live);
    if (!live.enabled) confirmed_ = last_observed_;
    return BeginTrial(last_observed_);
  }

  [[nodiscard]] ui::Settings SettingsForDisk(const ui::Settings& live) const {
    return ApplySessionGuardToCopy(live, confirmed_);
  }

 private:
  void SetPhase(SessionPhase phase) {
    phase_ = phase;
    needs_frame_tick_ = phase_ != SessionPhase::Idle || marker_cleanup_pending_;
  }

  void ResetWindow() {
    frames_ = 0u;
    started_at_.reset();
  }

  UserChangeResult BeginTrial(const SessionGuardSnapshot& guard) {
    const bool cancel_auto_enable = phase_ == SessionPhase::ConfirmingAutoEnable;
    marker_cleanup_pending_ |= cancel_auto_enable;
    SetPhase(guard == confirmed_ ? SessionPhase::Idle : SessionPhase::ConfirmingTrial);
    ResetWindow();
    return {.delete_startup_marker = cancel_auto_enable,
            .reset_nr_sample = phase_ == SessionPhase::ConfirmingTrial};
  }

  bool CountFrame(TimePoint now, uint32_t minimum_frames, std::chrono::milliseconds minimum_duration) {
    if (!started_at_) started_at_ = now;
    if (frames_ < minimum_frames) ++frames_;
    return frames_ == minimum_frames && now - *started_at_ >= minimum_duration;
  }

  SessionTickResult Tick(const ui::Settings& live, TimePoint now, uint32_t width, uint32_t height, bool nr_applied) {
    switch (phase_) {
      case SessionPhase::Idle:
        return {};
      case SessionPhase::WarmupAutoEnable:
        if (width == 0u || height == 0u) return {};
        if (width != last_w_ || height != last_h_) {
          ResetWindow();
          last_w_ = width;
          last_h_ = height;
        }
        if (!CountFrame(now, AUTO_START_WARMUP_FRAMES, AUTO_START_WARMUP_DURATION)) return {};
        phase_ = SessionPhase::ConfirmingAutoEnable;
        last_observed_ = ExtractSessionGuard(live);
        last_observed_.enabled = true;
        ResetWindow();
        return {.arm_auto_enable = true, .write_startup_marker = true};
      case SessionPhase::ConfirmingAutoEnable:
        if (!live.enabled) {
          phase_ = SessionPhase::Idle;
          last_observed_.enabled = false;
          return {.delete_startup_marker = true};
        }
        if (!nr_applied || !CountFrame(now, TRIAL_CONFIRM_FRAMES, TRIAL_CONFIRM_DURATION)) return {};
        phase_ = SessionPhase::Idle;
        // A stage edited during warmup still needed its own proof before replacing the INI value.
        last_observed_ = ExtractSessionGuard(live);
        return {.delete_startup_marker = true,
                .persist_confirmed = std::exchange(confirmed_, last_observed_) != last_observed_};
      case SessionPhase::ConfirmingTrial: {
        const auto guard = ExtractSessionGuard(live);
        if (guard == confirmed_) {
          phase_ = SessionPhase::Idle;
          return {};
        }
        if ((guard.enabled && !nr_applied) || !CountFrame(now, TRIAL_CONFIRM_FRAMES, TRIAL_CONFIRM_DURATION)) return {};
        confirmed_ = guard;
        phase_ = SessionPhase::Idle;
        return {.persist_confirmed = true};
      }
    }
    return {};
  }

  SessionPhase phase_ = SessionPhase::Idle;
  SessionGuardSnapshot confirmed_{};
  SessionGuardSnapshot last_observed_{};
  std::optional<TimePoint> started_at_;
  uint32_t frames_ = 0u;
  uint32_t last_w_ = 0u;
  uint32_t last_h_ = 0u;
  bool crash_notice_active_ = false;
  bool marker_cleanup_pending_ = false;
  bool needs_frame_tick_ = false;
};

struct UiSessionMemory {
  bool dock_collapsed = false;
  bool pinned = false;
};

inline void ApplyStartupUiMemory(ui::OverlayState* overlay, UiSessionMemory saved) noexcept {
  overlay->standalone_open = saved.pinned;
  overlay->dock_collapsed = saved.pinned || saved.dock_collapsed;
  overlay->top_island_pinned = saved.pinned;
  if (saved.pinned) ui::DismissStartupToast(&overlay->startup_toast);
}

struct UiMemoryDelta {
  bool write_dock_collapsed = false;
  bool write_pinned = false;
};

[[nodiscard]] inline UiMemoryDelta ComputeUiMemoryUpdate(const ui::OverlayState& overlay, bool defaults_restored,
                                                         UiSessionMemory* persisted) noexcept {
  const bool pinned = !defaults_restored && overlay.standalone_open && overlay.top_island_pinned;
  const bool dock_collapsed = !defaults_restored && (pinned ? persisted->dock_collapsed : overlay.dock_collapsed);
  return {.write_dock_collapsed = std::exchange(persisted->dock_collapsed, dock_collapsed) != dock_collapsed,
          .write_pinned = std::exchange(persisted->pinned, pinned) != pinned};
}

}  // namespace calibra::addon
