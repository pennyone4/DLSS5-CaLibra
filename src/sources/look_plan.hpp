#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>

#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/types.hpp"
#include "sources/person_table.hpp"

namespace calibra::sources {
inline constexpr size_t LATER_PASSES = nr::MAX_PASSES - 1u;

// Pass n ≥ 2's own Transfer and Colour strength between passes; (1, 1) resolves nothing.
struct PassStrengths {
  float transfer = 1.f;
  float color = 1.f;
  friend bool operator==(const PassStrengths&, const PassStrengths&) = default;
};

// Colour preparation, exposure and final composition settings.
struct ColorFixes {
  color::Primaries primaries = color::Primaries::AUTO;
  float linear_unit_nits = 0.f;  // 0 = automatic
  color::InputExposure input_exposure = color::InputExposure::GAME;
  // Auto with a valid game exposure. The default here is Switch (the settings' default is Blend); `auto_blend` is 0 the game's, 1 the meter's.
  color::AutoExposureMode auto_mode = color::AutoExposureMode::SWITCH;
  float auto_blend = 0.5f;
  bool smooth_adapt = true;      // ExposureAdapt = Smooth
  float adapt_brighter = 2.f;    // stops per second
  float adapt_darker = 0.7f;
  color::NeuralTransfer transfer = color::NeuralTransfer::BOUNDED_RATIO;
  float chroma_clamp = 0.f;      // stops; 0 = off
  bool near_black_guard = false;
  std::optional<float> split_ratio;  // session-only split-screen wipe ratio [0, 1]; nullopt = disabled
  friend bool operator==(const ColorFixes&, const ColorFixes&) = default;
};

struct KeepFacesConfig {
  bool enabled = false;
  float protection = 0.f;
  float lighting_scale = 2.5f;
  bool show_mask = false;  // tints the recovered face mask into the result, for tuning
  look::FacesTuning tuning;  // the mask's Advanced rows
  friend bool operator==(const KeepFacesConfig&, const KeepFacesConfig&) = default;
};

// What the next recordings apply beyond their target; the device context sets it before each one.
struct LookConfig {
  look::LookSettings look;
  ColorFixes fixes;
  std::array<std::optional<nr::Controls>, LATER_PASSES> later_controls = {};  // pass n at [n - 2]; nullopt follows pass 1
  std::array<PassStrengths, LATER_PASSES> later_strengths = {};              // pass n's own; (1, 1) resolves nothing
  bool mask = false;                   // Mask = Auto: bind the mask copy once the add-on has copied into it
  bool present_ui_correction = false;  // UICorrection = On: forwarded on the Present path only (no effect without a Backbuffer)
  float frame_seconds = 1.f / 60.f;    // Δt since this placement's last recording: the stabiliser and the governor
  KeepFacesConfig keep_faces;
  bool excess_protect = true;          // ExcessProtect = 1: >100% excess protection (L4/L6/L7/L8/L9)
  uint32_t frame_capture = 0u;          // FrameCapture = 1..32: diagnostic real-input capture frames per pass-1 reset; 0 = off
  std::filesystem::path frame_capture_dir;  // cached CalibraStateDirectory() when frame_capture > 0; empty when 0
  uint32_t later_layer_tier = 0u;
  bool shadow_hold = false;
  bool shadow_full = false;
  uint32_t shadow_layers = 0u;
  bool skip_shadow_fix = false;
  bool style_c_adapt = false;
  uint32_t style_c_calm = 0u;          // StyleCCalm: block calm after a fresh frame's flow, 1 = on, 2 = strong; D3D12 only
  uint32_t clarity = 0u;
  uint32_t person_mask = 0u;
  uint32_t person_detail = 0u;         // PersonDetail: 0..100
  uint32_t person_light = 100u;        // PersonLight: 0..100
  uint32_t person_keep_light = 100u;   // PersonKeepLight: 0..100
  uint32_t person_keep_color = 100u;   // PersonKeepColor: 0..100
  uint32_t person_show = 0u;           // PersonShow: 0 = off, 1 = magenta tint preview
  uint32_t person_amount = 100u;
  uint32_t person_back_amount = 100u;
  float person_bright = 0.f;
  uint64_t person_capture_nonce = 0u;  // Incremented on PersonCaptureKey press; triggers 12-frame capture once
  PersonIdList person_ids{};
  bool person_table = true;
  PersonPickRequest person_pick{};
  friend bool operator==(const LookConfig&, const LookConfig&) = default;
};

[[nodiscard]] constexpr uint32_t ToggleShadowHold(uint32_t current) noexcept {
  return (current == 0u ? 1u : 0u);
}

[[nodiscard]] constexpr bool ShouldToggleShadowHold(uint32_t hold_key, uint32_t enable_key, uint32_t tier_key,
                                                    bool pressed, bool capturing_key, bool is_primary_runtime) noexcept {
  return is_primary_runtime && !capturing_key && hold_key != 0u && hold_key != enable_key && hold_key != tier_key && pressed;
}

[[nodiscard]] constexpr uint32_t ToggleStyleCCalm(uint32_t current) noexcept {
  return (current == 1u ? 2u : (current == 2u ? 0u : 1u));
}

[[nodiscard]] constexpr bool ShouldToggleStyleCCalm(uint32_t calm_key, uint32_t enable_key, uint32_t tier_key, uint32_t hold_key,
                                                    bool pressed, bool capturing_key, bool is_primary_runtime) noexcept {
  return is_primary_runtime && !capturing_key && calm_key != 0u && calm_key != enable_key && calm_key != tier_key
         && calm_key != hold_key && pressed;
}

[[nodiscard]] constexpr uint32_t NextClarity(uint32_t current) noexcept {
  return (current == 0u ? 50u : (current == 50u ? 100u : 0u));
}

[[nodiscard]] constexpr bool ShouldCycleClarity(uint32_t clarity_key, uint32_t enable_key, uint32_t tier_key,
                                                uint32_t hold_key, uint32_t calm_key, uint32_t adapt_key,
                                                bool pressed, bool capturing_key, bool is_primary_runtime) noexcept {
  return is_primary_runtime && !capturing_key && clarity_key != 0u && clarity_key != enable_key && clarity_key != tier_key
         && clarity_key != hold_key && clarity_key != calm_key && clarity_key != adapt_key && pressed;
}

// Manual recording yields to all earlier hotkeys.
[[nodiscard]] constexpr bool ShouldTriggerPersonKey(uint32_t target_key, uint32_t enable_key, uint32_t tier_key,
                                                    uint32_t hold_key, uint32_t calm_key, uint32_t adapt_key,
                                                    uint32_t clarity_key, bool pressed, bool capturing_key,
                                                    bool is_primary_runtime) noexcept {
  return is_primary_runtime && !capturing_key && target_key != 0u && target_key != enable_key && target_key != tier_key
         && target_key != hold_key && target_key != calm_key && target_key != adapt_key && target_key != clarity_key && pressed;
}

[[nodiscard]] uint64_t FaceSurfaceBytes(nr::Size canvas);
// Keep faces: the twin's controls, pass 1's with the Character mask on and Skin structure at `protection`.
[[nodiscard]] nr::Controls FaceTwinControls(const nr::Controls& pass1, float protection);

// Returns whether to invalidate flow. Group bypasses leave the last enabled settings intact.
[[nodiscard]] bool UpdateFlowSettings(const LookConfig& config, look::LookSettings& last_enabled);

// The look stage's surfaces one recording needs, apart from the main set so that the look never restarts NR's history.
// Shared by Direct3D 12's NrPipeline and Vulkan's VkNrPipeline, which allocate them alike.
struct LookPlan {
  nr::Size image;           // the work image size; empty when shaping is inactive
  bool shape = false;       // the basis and both atlases
  bool flow = false;        // the shaped change and motion histories
  bool protect = false;
  friend bool operator==(const LookPlan&, const LookPlan&) = default;
};

// True when two plans share every surface except Q (crossing 100% only adds/removes Q, never resets history).
[[nodiscard]] constexpr bool LookPlanCoreEqual(const LookPlan& a, const LookPlan& b) noexcept {
  return a.image == b.image && a.shape == b.shape && a.flow == b.flow;
}

[[nodiscard]] constexpr uint64_t ProtectSurfaceBytes(nr::Size image) noexcept {
  return image.Pixels() * 8u;
}

// Optional shaping surfaces; the required change field belongs to the main processing set.
[[nodiscard]] LookPlan PlanLook(const LookConfig& config, nr::Size image, bool look_loads);

// True when Motion stabilization can bypass basis/pyramid/protect/shape and feed NR's change field directly to flow.
[[nodiscard]] constexpr bool BypassLookShapeForFlow(const LookConfig& config, const LookPlan& plan, bool look_ready) noexcept {
  return look_ready && plan.flow && config.look.shape == look::ShapeSettings{};
}

// True when non-default look shaping is purely point-wise and can be fused into the D3D12 change pass.
[[nodiscard]] constexpr bool PointwiseLookShape(const LookConfig& config, const LookPlan& plan, bool look_ready) noexcept {
  return look_ready && plan.shape && !plan.protect
         && config.look.shape.tone == config.look.shape.detail && config.look.shape.halo == 0.f
         && config.look.shape != look::ShapeSettings{};
}

}  // namespace calibra::sources
