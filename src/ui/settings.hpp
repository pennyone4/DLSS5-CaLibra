#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/budget.hpp"
#include "nr/log.hpp"
#include "nr/types.hpp"

namespace calibra::ui {
using nr::MAX_PASSES;

inline constexpr char CONFIG_SECTION[] = "CaLibra";
inline constexpr char ENABLED_KEY[] = "Enabled";  // the one key the add-on polls every present
inline constexpr float SKIN_SAME_AS_STRUCTURE = -1.f;

// The version written into the settings file; 5 migrates pre-5 VramCheck to Off. LoadSettings migrates older files.
inline constexpr uint32_t CONFIG_VERSION = 5u;

// Every combo is stored as its index, in the order below.
enum class PlacementSource : uint32_t {
  AUTO = 0u,     // after DLSS once the game has used DLSS, else Present
  DLSS = 1u,     // after DLSS only
  PRESENT = 2u,  // the presented frame only
};

// The Resolution combo, in stored-index order.
enum class ResolutionMode : uint32_t {
  FULL = 0u,
  QUALITY = 1u,      // 67 %
  BALANCED = 2u,     // 58 %
  PERFORMANCE = 3u,  // 50 %
  MATCH_GAME = 4u,   // DLSS's create-time render size
  CUSTOM = 5u,       // ResolutionScale
};

enum class MotionVectorSource : uint32_t {
  AUTO = 0u,
  DLSS = 1u,
  LAUNCHPAD = 2u,
  NONE = 3u,
  LUMENITE = 4u,
};

// The Source toggle the overlay draws, in pipeline order. `SourcePickOf`/`SetSourcePick`
// translate to and from the persisted (PlacementSource, PreUpscale) pair; there are no new ini keys.
enum class SourcePick : uint32_t {
  BEFORE_UPSCALING,
  AFTER_DLSS,
  PRESENT,
};

inline constexpr std::array<const char*, 4> NR_STAGE_NAMES{"Pre-DLSS", "After DLSS", "Before Framegen", "On Present"};

inline constexpr const char* StageLabel(SourcePick stage, bool before_framegen = false) {
  return NR_STAGE_NAMES[stage == SourcePick::PRESENT ? (before_framegen ? 2u : 3u) : static_cast<size_t>(stage)];
}

// The Motion vectors toggle, in pipeline order. `MotionPickOf`/`SetMotionPick` translate
// to and from the persisted MotionVectorSource.
enum class MotionPick : uint32_t {
  OFF,
  DLSS,
  LAUNCHPAD,
  LUMENITE,
};

// The stored index is NVSDK_NGX_PerfQuality_Value + 1; GAME keeps the game's own mode.
enum class DlssQualityOverride : uint32_t {
  GAME = 0u,
  PERFORMANCE = 1u,
  BALANCED = 2u,
  QUALITY = 3u,
  ULTRA_PERFORMANCE = 4u,
  ULTRA_QUALITY = 5u,
  DLAA = 6u,
};

// GAME keeps the game's preset; J..M are DLSS render presets 10..13.
enum class DlssPresetOverride : uint32_t {
  GAME = 0u,
  J = 1u,
  K = 2u,
  L = 3u,
  M = 4u,
};

// The DLSS-SR modes with a preset key, in `DLSSPreset<Mode>` order; indexes `Settings::dlss_presets`.
enum class DlssPresetMode : uint32_t {
  DLAA = 0u,
  ULTRA_QUALITY = 1u,
  QUALITY = 2u,
  BALANCED = 3u,
  PERFORMANCE = 4u,
  ULTRA_PERFORMANCE = 5u,
  COUNT = 6u,
};

enum class AutoExposureOverride : uint32_t {
  GAME = 0u,
  OFF = 1u,
  ON = 2u,
};

enum class DepthDirection : uint32_t {
  GAME = 0u,
  NORMAL = 1u,
  INVERTED = 2u,
};

// What CaLibra replays after recording on a game list.
enum class StateRestore : uint32_t {
  FULL = 0u,
  MINIMAL = 1u,  // the descriptor heaps and root signature only
};

enum class NgxHooksMode : uint32_t {
  AUTO = 0u,
  OFF = 1u,  // safe mode, from the next game start: only the Present path exists
};

enum class ForeignNrMode : uint32_t {
  YIELD = 0u,    // stand down while another NR producer runs
  OBSERVE = 1u,  // keep running, and log it
};

enum class VulkanNrMode : uint32_t {
  NATIVE = 0u,
  DIRECT3D_12 = 1u,
  HELPER = 2u,
};

// Auto binds an effect's CALIBRA_MASK, when one runs.
enum class MaskMode : uint32_t {
  AUTO = 0u,
  OFF = 1u,
};

// Forwards DLSSNR.UICorrection on the Present path only, when On.
enum class UiCorrection : uint32_t {
  AUTO = 0u,
  OFF = 1u,
  ON = 2u,
};

// Smooth adapts at AdaptBrighterStops/AdaptDarkerStops; Off applies the target every frame.
enum class ExposureAdapt : uint32_t {
  OFF = 0u,
  SMOOTH = 1u,
};

// Pedestal removal remains unavailable in the panel pending in-game validation.
enum class PedestalRemoval : uint32_t {
  OFF = 0u,
  AUTO = 1u,
  ALWAYS = 2u,
};

enum class Language : uint32_t { ENGLISH = 0u, SIMPLIFIED_CHINESE = 1u };

// Split chain: pass n >= 2's "Runs at", in stored-index order. SAME runs it where the pass before it runs.
enum class PassStage : uint32_t {
  SAME = 0u,
  BEFORE_UPSCALING = 1u,
  AFTER_DLSS = 2u,
  PRESENT = 3u,
};

// Pass n >= 2's own settings, used only while it does not follow pass 1. `stage` and `preset` apply either way.
struct PassSettings {
  bool follow_pass1 = true;
  float intensity = 1.f;
  uint32_t style = 0u;
  float local_tone = 1.f;
  float local_structure = 1.f;
  float skin_structure = 1.f;
  bool auto_mask = true;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  PassStage stage = PassStage::SAME;
  uint32_t preset = 0u;  // 0 = inherit Setup; 1 = Legacy; 2 = Small FP8
  friend bool operator==(const PassSettings&, const PassSettings&) = default;
};

inline constexpr uint32_t PANEL_SIDE_LEFT = 0u;
inline constexpr uint32_t PANEL_SIDE_RIGHT = 1u;
inline constexpr uint32_t ALL_LATER_PASSES_MASK = (1u << (MAX_PASSES - 1u)) - 1u;

// Every setting persisted in ReShade.ini [CaLibra], with their defaults.
// ui/settings_schema.cpp describes each field once; load, save, sanitising and the overlay read it.
struct Settings {
  Language language = Language::ENGLISH;
  bool enabled = false;
  uint32_t enable_key = 0u;    // Win32 virtual-key code; 0 = no hotkey
  uint32_t panel_key = 0x77u;  // Win32 virtual-key code (default VK_F8 = 0x77); 1..255
  uint32_t ui_palette = 0u;    // 0..4 (Slate, Moss, Clay, Teal, Plum)
  uint32_t top_island_pos = 1u;  // 0 = Left, 1 = Center (default), 2 = Right
  uint32_t panel_side = PANEL_SIDE_RIGHT;  // 0 = Left, 1 = Right (default)
  float intensity = 1.f;       // slider 0-1; typed values up to 10 pass through
  uint32_t style = 0u;       // 0-2 = Model A/B/C
  float local_structure = 1.f;
  float local_tone = 1.f;
  bool auto_mask = true;
  float skin_structure = 1.f;  // SKIN_SAME_AS_STRUCTURE or 0-1
  // Keep faces: pass 1 runs a second time with the Character mask on and Skin structure at `face_protection`; on characters only the part
  // of NR's change broader than `lighting_scale` (% of the image height) is kept from the user's own run.
  bool keep_faces = false;
  float face_protection = 0.f;
  float lighting_scale = 2.5f;
  bool show_face_mask = false;  // Advanced: tints what Keep faces protects, for tuning
  look::FacesTuning face_tuning;  // the mask's Advanced rows (FaceMaskThreshold ... FaceEdgeFalloff)
  uint32_t pass_count = 1u;
  color::Encoding encoding = color::Encoding::AUTO;
  float diffuse_white_nits = 0.f;  // 0 = automatic for the encoding, else 48-500
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  float global_tone = 1.f;    // forwarded; no effect in NR 310.8
  uint32_t preset = 2u;
  uint32_t mask_blend_mode = 1u;
  uint32_t performance = 3u;  // forwarded; no effect in NR 310.8
  float grace_seconds = 5.f;
  uint32_t budget_margin_mb = 0u;  // 0 = automatic: 512 MiB
  nr::VramCheck vram_check = nr::VramCheck::OFF;
  bool auto_resume = true;
  bool show_nv_indicator = false;
  nr::LogLevel log_level = nr::LogLevel::INFO;
  std::string snippet_path;  // UTF-8; empty = next to the add-on, then the game folder
  PlacementSource source = PlacementSource::AUTO;
  MotionVectorSource motion_vectors = MotionVectorSource::AUTO;
  DlssQualityOverride dlss_quality_mode = DlssQualityOverride::GAME;
  std::array<DlssPresetOverride, static_cast<size_t>(DlssPresetMode::COUNT)> dlss_presets = {};
  AutoExposureOverride dlss_auto_exposure = AutoExposureOverride::GAME;
  enum class FgPresent : uint8_t { OFF, AFTER, BEFORE };
  FgPresent fg_present = sizeof(void*) == 8 ? FgPresent::BEFORE : FgPresent::OFF;
  enum class FgMotion : uint8_t { SELECT, OFF, DLSS };
  FgMotion before_fg_motion = FgMotion::SELECT;
  bool allow_cross_queue_passes = false;
  bool hide_hudless = true;
  float motion_scale_x = 1.f;  // multiplies DLSSNR.MVecScaleX; negative flips the axis
  float motion_scale_y = 1.f;
  DepthDirection depth_direction = DepthDirection::GAME;
  bool chained_history = true;  // off resets passes 2+ every frame (a diagnostic)
  bool style_c_fresh = true;
  StateRestore state_restore = StateRestore::FULL;
  NgxHooksMode ngx_hooks = NgxHooksMode::AUTO;
  ForeignNrMode foreign_nr = ForeignNrMode::YIELD;
  VulkanNrMode vulkan_nr = VulkanNrMode::NATIVE;
  ResolutionMode resolution_mode = ResolutionMode::FULL;
  float resolution_scale = 100.f;                         // Custom: % of the output, 25-100
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;
  // Split chain: a later stage group's size (its first pass is not pass 1), keyed by stage; pass 1's group uses Resolution above. Before
  // upscaling is always the first stage, so it has none.
  ResolutionMode resolution_mode_after_dlss = ResolutionMode::FULL;
  float resolution_scale_after_dlss = 100.f;
  ResolutionMode resolution_mode_present = ResolutionMode::FULL;
  float resolution_scale_present = 100.f;
  // Split chain: Keep faces also protects a later stage group (its first pass runs twice). Pass 1's group is protected whenever
  // Keep faces is on.
  bool keep_faces_after_dlss = false;
  bool keep_faces_present = false;
  bool pre_upscale = false;  // Before upscaling (pre-SR), off by default
  std::array<PassSettings, MAX_PASSES - 1u> passes = {};  // passes 2..10
  look::LookSettings look;                                // Shape result and its rows
  MaskMode mask = MaskMode::AUTO;
  UiCorrection ui_correction = UiCorrection::AUTO;
  color::InputExposure input_exposure = color::InputExposure::AUTO;  // Auto (the game's when it agrees with the meter)
  color::AutoExposureMode auto_exposure_mode = color::AutoExposureMode::BLEND;  // how Auto uses a valid game exposure
  float auto_exposure_blend = 0.8f;
  ExposureAdapt exposure_adapt = ExposureAdapt::SMOOTH;
  float adapt_brighter_stops = 2.f;
  float adapt_darker_stops = 0.7f;
  float linear_unit_nits = 0.f;  // 0 = automatic
  color::Primaries source_primaries = color::Primaries::AUTO;
  color::NeuralTransfer neural_transfer = color::NeuralTransfer::BOUNDED_RATIO;
  float chroma_clamp = 0.f;
  bool near_black_guard = false;
  PedestalRemoval pedestal_removal = PedestalRemoval::OFF;
  bool dlss_placement_blocked = false;       // hidden: the device-removal latch
  uint32_t config_version = CONFIG_VERSION;  // hidden: the version the loaded file declared
  bool auto_retry = true;                    // retry a failed session on the backoff
  // These settings can also be turned off manually. Remember which ones CaLibra disabled after a failed start.
  static constexpr uint32_t LATCH_D3D9EX = 1u, LATCH_VK_DEVICE = 2u, LATCH_VK_NGX = 4u;
  uint32_t startup_latches = 0u;
  bool use_d3d9ex = false;                   // ask ReShade for a Direct3D 9Ex device (Direct3D 9 games, 32- and 64-bit)
  bool adjust_vulkan_devices = true;         // hidden; 0 keeps the vkCreateDevice hook recording devices but adding nothing
  bool adjust_vulkan_devices_for_ngx = true;  // hidden; 0 keeps NGX's extensions and bufferDeviceAddress off the game's device (64-bit)
  bool vulkan_native_nr = true;
  uint32_t diagnostic_remove_device = 0u;    // hidden, diagnostic only (DiagnosticRemoveDevice); 0 = off
  uint32_t excess_protect = 1u;              // hidden (ExcessProtect): >100% look excess protection; 0 = off, 1 = on
  uint32_t frame_capture = 0u;
  uint32_t later_layer_tier = 0u;
  uint32_t later_layer_tier_key = 0u;        // hidden (LaterLayerTierKey): Win32 virtual-key code; 0 = no hotkey
  uint32_t shadow_hold = 1u;
  uint32_t shadow_hold_key = 0u;             // hidden (ShadowHoldKey): Win32 virtual-key code; 0 = no hotkey
  uint32_t style_c_adapt = 1u;
  uint32_t style_c_adapt_key = 0u;
  uint32_t style_c_calm = 1u;
  uint32_t style_c_calm_key = 0u;            // hidden (StyleCCalmKey): Win32 virtual-key code; 0 = no hotkey
  uint32_t clarity = 0u;
  uint32_t clarity_key = 0u;
  uint32_t person_mask = 0u;  // 0 = off, 1 = depth (legacy), 2 = stencil with depth fallback
  uint32_t person_detail = 0u;
  uint32_t person_light = 100u;
  uint32_t person_keep_light = 100u;
  uint32_t person_keep_color = 100u;
  uint32_t person_show = 0u;
  uint32_t person_amount = 100u;
  uint32_t person_back_amount = 100u;
  float person_bright = 0.f;
  uint32_t person_capture_key = 0u;          // hidden (PersonCaptureKey): Win32 virtual-key code; 0 = no hotkey
  std::string person_ids;                    // hidden (PersonIds): comma-separated decimal stencil IDs, max 16
  uint32_t person_table = 1u;                // hidden (PersonTable): 1 = recognize fixed table, 0 = ignore for testing
  std::string look_preset;                   // hidden (LookPreset): empty, builtin code (e.g. "a11"), or "user:<id>" (<= 40 chars)
  bool look_preset_fold = false;             // hidden (LookPresetFold): 0 = expanded, 1 = folded
  bool look_preset_picked = false;

  friend bool operator==(const Settings&, const Settings&) = default;
};

inline void ToggleStyleCAdapt(Settings* settings) noexcept {
  settings->style_c_adapt = settings->style_c_adapt != 0u ? 0u : 1u;
  settings->style_c_fresh = true;
}

[[nodiscard]] SourcePick SourcePickOf(const Settings& settings, bool explicit_dlss = false);
void SetSourcePick(Settings* settings, SourcePick pick, bool explicit_dlss = false);
// Off and Launchpad read their own MotionVectorSource; DLSS is the fallback, so it
// also reads a legacy MotionVectorSource::DLSS (strict, never Launchpad) as itself.
[[nodiscard]] MotionPick MotionPickOf(const Settings& settings);
// Writes the toggle's MotionVectorSource. Any click rewrites a legacy MotionVectorSource::DLSS to Auto.
void SetMotionPick(Settings* settings, MotionPick pick);

struct SessionOptions {
  bool enabled = false;
  uint32_t pass_count = 1u;
  std::array<uint32_t, MAX_PASSES> presets = {};
  uint32_t performance = 3u;
  std::chrono::milliseconds grace{5000};
  bool auto_resume = true;
  std::optional<uint64_t> margin_override_bytes;
  nr::VramCheck vram_check = nr::VramCheck::OFF;
  bool auto_retry = true;
  friend bool operator==(const SessionOptions&, const SessionOptions&) = default;
};

// The [CaLibra] section of a config file; the add-on binds it to ReShade's config API.
class ConfigStore {
 public:
  virtual ~ConfigStore() = default;
  [[nodiscard]] virtual std::optional<std::string> Get(std::string_view key) const = 0;
  virtual void Set(std::string_view key, std::string_view value) = 0;
};

[[nodiscard]] std::optional<bool> ParseBoolSetting(std::string_view text);

// Missing keys keep their defaults. An unreadable, non-finite or out-of-range value keeps its default
// and adds one line to `warnings`. An older ConfigVersion is migrated (MigrateSettings).
[[nodiscard]] Settings LoadSettings(const ConfigStore& store, std::vector<std::string>* warnings);
void SaveSettings(const Settings& settings, ConfigStore* store);
// Saves settings while also writing private per-pass keys for passes in `forced_pass_mask` (bit pass-2)
// even when `follow_pass1` is true, so explicit pass/full resets clear stale INI values without changing normal save behavior.
void SaveSettingsWithForcedPasses(const Settings& settings, ConfigStore* store, uint32_t forced_pass_mask);
// True when `before` and `after` differ solely in `panel_side` (pure UI dock-side flip; needs no NR publish or history change).
[[nodiscard]] bool IsPanelSideOnlyChange(const Settings& before, const Settings& after) noexcept;
// True when `before` and `after` differ solely in `look_preset`, `look_preset_fold`, and/or `look_preset_picked` (pure UI preset metadata; no NR publish/reset).
[[nodiscard]] bool IsLookPresetMetadataOnlyChange(const Settings& before, const Settings& after) noexcept;
// True when `before` and `after` differ solely in `panel_side`, `look_preset`, `look_preset_fold`, and/or `look_preset_picked`.
[[nodiscard]] bool IsPanelUiOnlyChange(const Settings& before, const Settings& after) noexcept;
// Validates/sanitizes `LookPreset`: lowercase ASCII letters, digits, ':' and '-', length <= 40; invalid returns empty.
[[nodiscard]] std::string SanitizeLookPresetKey(std::string_view text);
void MigrateSettings(Settings* settings);
[[nodiscard]] Settings Sanitized(Settings settings);
[[nodiscard]] nr::Controls ToControls(const Settings& settings);
[[nodiscard]] SessionOptions ToSessionOptions(const Settings& settings);

// Re-reads `Enabled` at most once per period, so a tool that writes [CaLibra] Enabled through
// ReShade's config API toggles NR (used by the end-to-end test).
class EnabledPoller {
 public:
  explicit EnabledPoller(std::chrono::milliseconds period = std::chrono::seconds(1)) : period_(period) {}
  // The config value when it differs from the last value seen, else nullopt.
  std::optional<bool> Poll(std::chrono::steady_clock::time_point now, const std::function<std::optional<bool>()>& read);
  // Records a value the add-on applied itself (loaded, UI, hotkey), so it is not reported back.
  void Seen(bool value) { last_seen_ = value; }

 private:
  std::chrono::milliseconds period_;
  std::optional<std::chrono::steady_clock::time_point> last_poll_;
  std::optional<bool> last_seen_;
};

}  // namespace calibra::ui
