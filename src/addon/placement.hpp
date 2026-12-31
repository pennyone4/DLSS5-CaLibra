#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "addon/placement_kind.hpp"
#include "ngx_hooks/feature_registry.hpp"
#include "nr/skip_reason.hpp"
#include "ui/settings.hpp"

namespace calibra::addon {
struct PlacementChoice {
  Placement placement = Placement::NONE;
  std::string reason;  // why NONE
};

// A DLSS stage that cannot run on this device although DLSS runs (the Direct3D 11 bridge cannot share its image); empty: it can.
struct StageProblems {
  std::string_view after_dlss;
  std::string_view before_upscaling;
};

[[nodiscard]] PlacementChoice ChoosePlacement(ui::PlacementSource source, std::string_view dlss_unavailable_reason, bool dlss_seen,
                                              bool before_upscaling = false, const StageProblems& problems = {}, bool dlss_off = false);
[[nodiscard]] bool PreSrFeatureAllowed(NVSDK_NGX_Feature feature, ngx_hooks::NgxApi api);
inline constexpr std::string_view DLSS_OFF_LINE = "DLSS is off on this device (the game released its DLSS): NR runs at Present";
[[nodiscard]] std::string DlssOnAgainLine(const PlacementChoice& resumed);
// The pause interval, defined once with the registry that also uses it (ngx_hooks/feature_registry.hpp).
using ngx_hooks::DLSS_IDLE_MINIMUM;
[[nodiscard]] bool DlssReleased(const ngx_hooks::FeatureRegistry& registry, const void* device, ngx_hooks::NgxApi api, bool dlss_seen);
class DlssOffLatch {
 public:
  void OnPresent(bool released, std::chrono::steady_clock::time_point now) {
    if (!released) {
      released_since_.reset();
      released_presents_ = 0u;
      return;
    }
    if (!released_since_) {
      released_since_ = now;
    }
    ++released_presents_;
    if (released_presents_ >= MIN_PRESENTS && now - *released_since_ >= DLSS_IDLE_MINIMUM) {
      off_ = true;
    }
  }
  // A main evaluate: DLSS runs, so the release window starts over. True when it ended a switch-off, which only happens with `may_end` (not while the core-shutdown hold is active).
  bool OnEvaluate(bool may_end) {
    released_since_.reset();
    released_presents_ = 0u;
    return (may_end && std::exchange(off_, false));
  }
  [[nodiscard]] bool Off() const { return off_; }

 private:
  static constexpr uint32_t MIN_PRESENTS = 2u;
  std::optional<std::chrono::steady_clock::time_point> released_since_;
  uint32_t released_presents_ = 0u;
  bool off_ = false;
};
[[nodiscard]] bool SetupDlssSeen(bool vulkan, bool upscaler_created, bool context_evaluated);

class CoreShutdownHold {
 public:
  // The game's NGX shutdown on the device: `creates` is the device's DLSS creates so far, `serial` the newest feature's serial on any device. A second
  // shutdown while held keeps the hold and takes the newer values.
  void Hold(uint64_t creates, uint64_t serial) {
    held_ = true;
    creates_at_hold_ = creates;
    serial_at_hold_ = serial;
  }
  // NR could not be released in time and was abandoned: held for good.
  void Abandon() {
    held_ = true;
    abandoned_ = true;
  }
  // True once, when `creates` shows a DLSS create since the hold: the hold ends there, and NR may load again through the normal path.
  [[nodiscard]] bool Resume(uint64_t creates) {
    if (!held_ || abandoned_ || creates <= creates_at_hold_) return false;
    held_ = false;
    return true;
  }
  // True once, when the game's DLSS evaluated successfully a feature of `serial` created after the hold: the hold ends there.
  [[nodiscard]] bool ResumeOnEvaluate(uint64_t serial) {
    if (!held_ || abandoned_ || serial <= serial_at_hold_) return false;
    held_ = false;
    return true;
  }
  [[nodiscard]] bool Held() const { return held_; }
  [[nodiscard]] bool Abandoned() const { return abandoned_; }

 private:
  bool held_ = false;
  bool abandoned_ = false;
  uint64_t creates_at_hold_ = 0u;
  uint64_t serial_at_hold_ = 0u;
};

// NVSDK_NGX_PerfQuality_Value as the overlay names it; "custom" for anything else.
[[nodiscard]] std::string_view QualityName(int perf_quality);
// "Placement: after DLSS (Performance, 1920x1080 -> 3840x2160)", "Placement: Present", "Placement: none (why)". With
// `vulkan`, a DLSS placement names the API first: "Placement: after DLSS (Vulkan, Performance, 960x540 -> 1920x1080)".
[[nodiscard]] std::string FormatPlacementLine(const PlacementChoice& choice,
                                              const std::optional<ngx_hooks::CreateSnapshot>& main, bool vulkan = false);

struct MessageInputs {
  std::string_view blocked;      // a conflicting host, a missing runtime, NR on another device
  std::string_view output;       // the Present path's back-buffer format or colour space
  std::string_view placement;    // why no placement runs, or DLSS idle
  nr::SkipReason skip_reason = nr::SkipReason::NONE;  // this frame's skip reason
  bool skip_from_session = false;
  std::string_view session_message;  // the Session's own message
};

// The one status sentence. When the Session itself skipped the frame, its own
// message ("NR skipped: needs 1.2 GB, 0.8 GB free") says more than the one-word reason.
[[nodiscard]] std::string ContextMessage(const MessageInputs& inputs);

}  // namespace calibra::addon
