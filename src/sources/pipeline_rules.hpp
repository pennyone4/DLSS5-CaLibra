#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "color/color_pipeline.hpp"
#include "color/encoding.hpp"
#include "nr/types.hpp"
#include "sources/auto_exposure.hpp"
#include "sources/look_plan.hpp"

namespace calibra::sources {
inline constexpr uint32_t METER_STATE_TEXELS = 2u;
inline constexpr uint32_t METER_STATE_STORAGE_TEXELS = 4u;
inline constexpr uint32_t METER_TEXEL_COMPONENTS = 4u;
inline constexpr size_t METER_STATE_STORAGE_BYTES = size_t{METER_STATE_STORAGE_TEXELS} * METER_TEXEL_COMPONENTS * sizeof(float);
inline constexpr size_t METER_SAMPLE_FLOATS = size_t{METER_STATE_TEXELS} * METER_TEXEL_COMPONENTS;
// A new meter texture has no readable history. Pass this in the existing frame_seconds word on its first dispatch.
inline constexpr float METER_FIRST_FRAME_SECONDS = -1.f;  // matches meter_cs.hlsl
// Texel 0's components the check reads: the meter's E, and the scene's anchor.
inline constexpr size_t METERED_STOPS_COMPONENT = 1u;
inline constexpr size_t ANCHOR_STOPS_COMPONENT = 2u;
inline constexpr size_t METER_STATE_FLAGS_COMPONENT = 3u;
// Texel 1's: the game's exposure texel, its factor, what the encode would multiply by, and the meter's target.
inline constexpr size_t GAME_TEXEL_COMPONENT = METER_TEXEL_COMPONENTS + 0u;
inline constexpr size_t GAME_FACTOR_COMPONENT = METER_TEXEL_COMPONENTS + 1u;
inline constexpr size_t GAME_EXPOSURE_COMPONENT = METER_TEXEL_COMPONENTS + 2u;
inline constexpr size_t TARGET_STOPS_COMPONENT = METER_TEXEL_COMPONENTS + 3u;
// AutoExposureBlend's ends: 0 the game's exposure, 1 the meter's.
inline constexpr float AUTO_BLEND_GAME = 0.f;
inline constexpr float AUTO_BLEND_METER = 1.f;

[[nodiscard]] inline bool MeterSampleFlaggedCut(const std::array<float, METER_SAMPLE_FLOATS>& texels) noexcept {
  const float flag = texels[METER_STATE_FLAGS_COMPONENT];
  return std::isfinite(flag) && flag > 1.5f;
}

class GameExposurePresenceTracker {
 public:
  // After a texture or non-unit factor, a later explicit unit factor still carries game exposure.
  // Games that only ever pass a default unit factor can meter from their first frame.
  [[nodiscard]] bool Observe(bool has_texture, bool has_factor_param, float game_factor) noexcept {
    const bool valid_factor = std::isfinite(game_factor) && game_factor > 0.f;
    const bool dynamic_present = has_texture || (valid_factor && game_factor != 1.f);
    if (dynamic_present) {
      seen_dynamic_ = true;
      return true;
    }
    return seen_dynamic_ && has_factor_param && valid_factor;
  }

  [[nodiscard]] bool SeenDynamic() const noexcept { return seen_dynamic_; }
  void Reset() noexcept { seen_dynamic_ = false; }

 private:
  bool seen_dynamic_ = false;
};

class ExposureModeResetTracker {
 public:
  // Arm a reset on exposure regime changes after the first frame so NR starts with fresh history.
  [[nodiscard]] bool Observe(ExposureUse current, float game_weight = 0.f) noexcept {
    const bool changed = last_.has_value() && *last_ != current;
    if (changed) ForgetBlend();
    if (current == ExposureUse::BLEND && game_weight_ != game_weight) {
      // The changed frame is frame zero. Count it and seven more outputs before requesting reset.
      if (game_weight_) remaining_ = STABLE_FRAMES + 1;
      game_weight_ = game_weight;
    }
    last_ = current;
    return changed;
  }

  [[nodiscard]] bool NrResetHint(bool pipeline_reset) const noexcept {
    return pipeline_reset || remaining_ == 1;
  }

  // Call only on NR output. A full reset also settles any pending blend change.
  [[nodiscard]] bool OnNrOutput(bool pipeline_reset) noexcept {
    if (!remaining_) return false;
    if (pipeline_reset) {
      remaining_ = 0;
      return false;
    }
    return --remaining_ == 0;
  }

  [[nodiscard]] float Blend() const noexcept { return AUTO_BLEND_METER - *game_weight_; }
  void ForgetBlend() noexcept {
    game_weight_.reset();
    remaining_ = 0;
  }
  [[nodiscard]] std::optional<ExposureUse> Last() const noexcept { return last_; }
  void Reset() noexcept { *this = {}; }

 private:
  static constexpr uint8_t STABLE_FRAMES = 8;
  uint8_t remaining_ = 0;
  std::optional<float> game_weight_;
  std::optional<ExposureUse> last_;
};

class GameExposureReturnDetector {
 public:
  static constexpr uint32_t MIN_ABSENT_FRAMES = 8u;
  static constexpr double MIN_ABSENT_SECONDS = 0.15;
  static constexpr double COOLDOWN_SECONDS = 0.25;

  // Only the first absent frame and the return edge need wall-clock time.
  [[nodiscard]] bool NeedsTimestamp(bool has_game_exposure) const noexcept {
    return has_game_exposure ? absent_since_.has_value() : seen_present_ && !absent_since_;
  }

  // Only a return after exposure was seen and then absent can arm a reset.
  [[nodiscard]] bool Observe(bool has_game_exposure, double seconds) noexcept {
    if (!has_game_exposure) {
      if (seen_present_) {
        if (absent_frames_ < MIN_ABSENT_FRAMES) ++absent_frames_;
        if (!absent_since_) absent_since_ = seconds;
      }
      return false;
    }

    const bool sustained = absent_frames_ >= MIN_ABSENT_FRAMES ||
        (absent_since_ && seconds - *absent_since_ >= MIN_ABSENT_SECONDS);
    seen_present_ = true;
    absent_frames_ = 0u;
    absent_since_.reset();
    if (!sustained || (last_triggered_ && seconds - *last_triggered_ < COOLDOWN_SECONDS)) return false;
    last_triggered_ = seconds;
    return true;
  }

  void Reset() noexcept { *this = {}; }

 private:
  bool seen_present_ = false;
  uint32_t absent_frames_ = 0u;
  std::optional<double> absent_since_;
  std::optional<double> last_triggered_;
};

class SilentCutResetGate {
 public:
  static constexpr uint32_t COOLDOWN_FRAMES = 6u;

  // A reset from any source suppresses in-flight meter cuts for the same transition.
  void OnFrame(bool pipeline_reset) noexcept {
    if (pipeline_reset) {
      cooldown_remaining_ = COOLDOWN_FRAMES;
    } else if (cooldown_remaining_ > 0u) {
      --cooldown_remaining_;
    }
  }

  [[nodiscard]] bool ObserveMeterCut(bool meter_scene_cut) noexcept {
    if (!meter_scene_cut || cooldown_remaining_ > 0u) return false;
    cooldown_remaining_ = COOLDOWN_FRAMES;
    return true;
  }

  [[nodiscard]] uint32_t CooldownRemaining() const noexcept { return cooldown_remaining_; }
  void Reset() noexcept { cooldown_remaining_ = 0u; }

 private:
  uint32_t cooldown_remaining_ = 0u;
};

// The size NR works at for one recording.
struct WorkLayout {
  nr::Size image;   // the output region resampled to this size; empty = the output size (Full)
  nr::Size canvas;
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;  // how NR's change returns to the output size
};

// A recording at `output` runs at: an empty image is the output itself, an empty canvas the image.
[[nodiscard]] inline WorkLayout ResolveLayout(const WorkLayout& layout, nr::Size output) {
  const nr::Size image = (layout.image.Empty() ? output : layout.image);
  return {.image = image, .canvas = (layout.canvas.Empty() ? image : layout.canvas), .upsampling = layout.upsampling};
}

// The encode's and the decodes' shader_options for `fixes`.
[[nodiscard]] inline uint32_t ShaderOptions(const ColorFixes& fixes) {
  return static_cast<uint32_t>(fixes.primaries)  // the shaders resolve AUTO per encoding
         | (fixes.near_black_guard ? color::shader_options::NEAR_BLACK_GUARD : 0u)
         | (fixes.transfer == color::NeuralTransfer::CONSISTENT ? color::shader_options::CONSISTENT : 0u);
}

// Encodes OPTION_SPLIT_WIPE and the horizontal split column (pixel x) into DecodeConstants::options.
[[nodiscard]] inline uint32_t DecodeSplitOptions(const ColorFixes& fixes, uint32_t output_width) {
  if (!fixes.split_ratio.has_value() || output_width == 0u) return 0u;
  const float clamped = std::clamp(*fixes.split_ratio, 0.f, 1.f);
  const uint32_t split_px = std::min(65535u, static_cast<uint32_t>(std::lround(clamped * static_cast<float>(output_width))));
  return color::shader_options::SPLIT_WIPE | (split_px << 16u);
}

// One of Auto's checks, from the meter state's two texels as read back.
[[nodiscard]] inline ExposureSample ExposureSampleFromTexels(const std::array<float, METER_SAMPLE_FLOATS>& texels) {
  return {.texture_value = texels[GAME_TEXEL_COMPONENT],
          .factor = texels[GAME_FACTOR_COMPONENT],
          .game = texels[GAME_EXPOSURE_COMPONENT],
          .metered_stops = texels[METERED_STOPS_COMPONENT],
          .target_stops = texels[TARGET_STOPS_COMPONENT],
          .anchor_stops = texels[ANCHOR_STOPS_COMPONENT]};
}

// InputExposure's choice for one recording, before the meter's state is made or retired.
struct ExposureDecision {
  bool use_game = false;  // the encode and the decode read the game's exposure
  bool metered = false;   // they read the meter's state
  bool probe = false;     // the meter runs beside the game's exposure for Auto's check
  bool blend = false;     // Auto's Blend: the meter writes the blend of the two into its state
  // The meter's state is read: made when missing, retired when no longer wanted.
  [[nodiscard]] bool WantsState() const { return metered || probe; }
};

// `game_exposure`: the presence tracker recognized game exposure for this frame. `can_meter`: the image is relative scene-linear and the
// device can run the meter. `latched`: Auto is metered while the recovery probe checks the game's exposure.
[[nodiscard]] inline ExposureDecision DecideExposure(const ColorFixes& fixes, bool game_exposure, bool can_meter, bool latched) {
  ExposureDecision decision;
  switch (fixes.input_exposure) {
    case color::InputExposure::AUTO:
      if (!game_exposure) {
        decision.metered = true;
      } else if (can_meter && latched) {
        decision.metered = true;
        decision.probe = true;
      } else if (can_meter && fixes.auto_mode == color::AutoExposureMode::BLEND) {
        decision.metered = true;
        decision.probe = true;
        decision.blend = true;
      } else {
        decision.use_game = true;
        decision.probe = can_meter;
      }
      break;
    case color::InputExposure::GAME:    decision.use_game = true; break;
    case color::InputExposure::METERED: decision.metered = true; break;
    case color::InputExposure::MANUAL:  break;
  }
  decision.metered = (decision.metered && can_meter);
  return decision;
}

// What the encode and the decode bind as their exposure.
enum class ExposureSource : uint8_t {
  NONE,   // nothing
  GAME,   // the game's texture and factor
  STATE,  // the meter's state, at a factor of 1
};
struct ExposureOutcome {
  ExposureSource source = ExposureSource::NONE;
  bool metered = false;
  bool probe = false;
  bool with_game = false;   // the meter is handed the game's texture and factor too
  float game_weight = 0.f;  // with `probe`: the game's share of the state's multiplier in stops
  ExposureReport report;    // the Details line's
};

// The decision's outcome once the meter's state was made, or could not be (`have_state`).
[[nodiscard]] inline ExposureOutcome PickExposure(const ExposureDecision& decision, const ColorFixes& fixes, bool game_exposure, bool have_state,
                                                  const AutoExposure& auto_exposure) {
  if (decision.blend && have_state) {
    return {.source = ExposureSource::STATE, .metered = true, .probe = true, .with_game = true,
            .game_weight = AUTO_BLEND_METER - std::clamp(fixes.auto_blend, AUTO_BLEND_GAME, AUTO_BLEND_METER),
            .report = {.use = ExposureUse::BLEND, .blend = fixes.auto_blend, .gap = auto_exposure.LastGap()}};
  }
  if (decision.metered && have_state) {
    const bool latched = (fixes.input_exposure == color::InputExposure::AUTO && game_exposure && auto_exposure.Latched());
    return {.source = ExposureSource::STATE, .metered = true, .probe = decision.probe, .with_game = (decision.probe && game_exposure),
            .game_weight = 0.f,
            .report = {.use = ExposureUse::METERED,
                       .stops_off = (latched ? std::optional<float>(auto_exposure.StopsOff()) : std::nullopt),
                       .latch = (latched ? auto_exposure.Reason() : AutoLatch::NONE)}};
  }
  if (decision.use_game || decision.blend) {  // Blend without its state: the game's
    return {.source = ExposureSource::GAME, .probe = (decision.probe && have_state), .with_game = true,
            .report = {.use = (game_exposure ? ExposureUse::GAME : ExposureUse::NONE)}};
  }
  return {};
}

// The rect of motion vectors the stabiliser reads in a texture of `texture`: the whole texture for a rect with an empty side; none when the rect reaches
// outside the texture.
[[nodiscard]] inline std::optional<nr::Rect> MotionRectOf(nr::Rect rect, nr::Size texture) {
  if (rect.width == 0u || rect.height == 0u) {
    rect = {.x = 0u, .y = 0u, .width = texture.width, .height = texture.height};
  }
  if (uint64_t{rect.x} + rect.width > texture.width || uint64_t{rect.y} + rect.height > texture.height) return std::nullopt;
  return rect;
}

}  // namespace calibra::sources
