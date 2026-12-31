#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ui/look_preset_table.hpp"
#include "ui/settings.hpp"
#include "ui/settings_schema.hpp"

namespace calibra::ui {
inline constexpr size_t MAX_LOOK_PRESET_KEY_CHARS = 40u;
inline constexpr size_t MAX_USER_LOOK_PRESET_NAME_CODEPOINTS = 24u;
inline constexpr size_t MAX_USER_LOOK_PRESETS = 64u;
inline constexpr uint64_t MAX_USER_LOOK_PRESET_FILE_BYTES = 65536u;
inline constexpr std::string_view USER_LOOK_PRESET_KEY_PREFIX = "user:";
inline constexpr std::string_view USER_LOOK_PRESET_HEADER = "[CaLibraPreset]";
inline constexpr float LOOK_PRESET_FLOAT_EPSILON = 0.0005f;

enum class LookPresetError : uint8_t {
  Ok = 0u,
  Empty,
  TooLong,
  InvalidChars,
  Duplicate,
  IoFailed,
  TooMany,
  NotFound,
};

// Bitmask over SettingsSchema() indices recording which preset-managed keys were explicitly present in preset text.
struct LookPresetKeyMask {
  static constexpr size_t kWords = 5u;  // covers up to 320 schema descriptors
  std::array<uint64_t, kWords> bits{};

  constexpr void Set(size_t index) noexcept {
    if (index < kWords * 64u) bits[index / 64u] |= (uint64_t{1} << (index % 64u));
  }
  [[nodiscard]] constexpr bool Has(size_t index) const noexcept {
    return index < kWords * 64u && ((bits[index / 64u] & (uint64_t{1} << (index % 64u))) != 0u);
  }
  friend constexpr bool operator==(const LookPresetKeyMask&, const LookPresetKeyMask&) = default;
};

struct ParsedLookPreset {
  Settings baseline{};
  LookPresetKeyMask present_keys{};
};

struct UserLookPreset {
  std::string id;                    // lowercase hex/slug, e.g. "a1b2c3d4e5f60718" or deterministic "f-..." fallback
  std::string name;                  // UTF-8 trimmed display name (= file stem)
  std::filesystem::path file_path;   // full path to <name>.ini inside presets_dir
  ParsedLookPreset parsed;
  bool synthetic_id = false;         // true when Id was missing/invalid/duplicate and derived from filename (not written back)
};

struct StartupPresetResult {
  bool first_run = false;
  bool applied_first_preset = false;
  bool recognized_legacy = false;
  bool cleared_missing_user = false;
};

// --- Key / metadata helpers ---
[[nodiscard]] bool IsLookPresetKey(std::string_view key) noexcept;
[[nodiscard]] bool IsLookPresetDescriptor(const SettingDescriptor& descriptor) noexcept;
[[nodiscard]] const BuiltinLookPreset* FindBuiltinLookPreset(std::string_view code) noexcept;
[[nodiscard]] std::string MakeUserLookPresetKey(std::string_view id);
[[nodiscard]] std::optional<std::string_view> ParseUserLookPresetId(std::string_view look_preset_key) noexcept;

// --- Parse / Apply / Dirty / Export / Legacy recognition ---
[[nodiscard]] ParsedLookPreset ParseLookPreset(std::string_view text, std::vector<std::string>* warnings = nullptr);
[[nodiscard]] const ParsedLookPreset* GetBuiltinLookPreset(std::string_view code);

uint32_t ApplyLookPreset(Settings* target, const ParsedLookPreset& preset);

[[nodiscard]] bool IsLookPresetDirty(const Settings& current, const ParsedLookPreset& preset, bool legacy_runtime = false);

// Exports all preset-managed keys of `settings` (always including Clarity, plus layers 2..PassCount) as INI key=value lines.
[[nodiscard]] std::string ExportLookPreset(const Settings& settings);

// Matches an existing [CaLibra] configuration (without LookPreset) against BUILTIN_LOOK_PRESETS.
// Returns matching code (e.g. "a11") or empty string. Does not mutate `settings`.
[[nodiscard]] std::string MatchBuiltinLookPreset(const Settings& settings, bool legacy_runtime = false);

// Resolves `look_preset_key` to its active ParsedLookPreset (builtin or loaded user preset), or nullptr if none/missing.
[[nodiscard]] const ParsedLookPreset* ResolveActiveLookPreset(std::string_view look_preset_key,
                                                              std::span<const UserLookPreset> user_presets);

// Returns "a11" if `game_exe_path` is recognized by sources::FindPersonTable, else "r11".
[[nodiscard]] std::string_view FirstRunPresetCodeForGame(std::wstring_view game_exe_path) noexcept;

// Runs RestoreAllDefaults(settings), then applies the first-run preset for `game_exe_path` and sets `settings->look_preset`.
// Returns ALL_LATER_PASSES_MASK for SaveSettingsWithForcedPasses.
uint32_t RestoreAllDefaultsAndFirstPreset(Settings* settings, std::wstring_view game_exe_path);

// Startup initialization to run in addon.cpp / addon32.cpp right after LoadSettings (never inside LoadSettings).
StartupPresetResult InitializeStartupLookPreset(Settings* settings, const ConfigStore& store,
                                                std::wstring_view game_exe_path,
                                                std::span<const UserLookPreset> user_presets,
                                                bool legacy_runtime = false);

[[nodiscard]] LookPresetError ValidateUserLookPresetName(std::string_view raw_name, std::string* trimmed_out = nullptr);
// Truncates UTF-8 text on a code point boundary so it has at most `max_codepoints` Unicode code points.
void ClampLookPresetUtf8CodePoints(std::string* text, size_t max_codepoints = MAX_USER_LOOK_PRESET_NAME_CODEPOINTS);
// Strips CR/LF, trims leading/trailing ASCII & fullwidth spaces, and clamps to 24 Unicode code points (for Ctrl+V paste).
[[nodiscard]] std::string SanitizeLookPresetPasteText(std::string_view text);
// Generates "<prefix> <n>" with the smallest n >= 1 that does not collide case-insensitively with `existing`.
[[nodiscard]] std::string GenerateDefaultUserLookPresetName(std::span<const UserLookPreset> existing,
                                                            std::string_view prefix);
// Case-insensitive (LOCALE_INVARIANT) name equality matching Windows NTFS filename rules.
[[nodiscard]] bool UserLookPresetNamesEqualIgnoreCase(std::string_view a, std::string_view b);
// Finds a user preset by name (case-insensitive), optionally ignoring one ID (for rename).
[[nodiscard]] const UserLookPreset* FindUserLookPresetByName(std::span<const UserLookPreset> presets,
                                                             std::string_view name,
                                                             std::string_view ignore_id = {});
[[nodiscard]] const UserLookPreset* FindUserLookPresetById(std::span<const UserLookPreset> presets, std::string_view id);

// Scans `presets_dir` for *.ini preset files (max 64, <= 64 KB each, header [CaLibraPreset], BOM tolerant).
// Skips bad/oversized files with a warning log line. Does not write back synthetic IDs.
[[nodiscard]] std::vector<UserLookPreset> LoadUserLookPresets(const std::filesystem::path& presets_dir,
                                                              std::vector<std::string>* warnings = nullptr);

// Optional test hook for atomic write failure injection (writes `bytes` to `temp_path`, returns true on success).
using TempFileWriteFn = std::function<bool(const std::filesystem::path& temp_path, std::string_view bytes)>;

// Saves a new or overwritten user preset.
[[nodiscard]] LookPresetError SaveUserLookPreset(const std::filesystem::path& presets_dir,
                                                 std::span<const UserLookPreset> existing,
                                                 std::string_view raw_name,
                                                 const Settings& settings,
                                                 bool overwrite,
                                                 UserLookPreset* saved_out = nullptr,
                                                 const TempFileWriteFn& custom_writer = {});

// Renames an existing user preset (preserving its `id` and content). Rejects case-insensitive conflict with any OTHER preset.
[[nodiscard]] LookPresetError RenameUserLookPreset(const std::filesystem::path& presets_dir,
                                                   std::span<const UserLookPreset> existing,
                                                   std::string_view id,
                                                   std::string_view raw_new_name,
                                                   UserLookPreset* renamed_out = nullptr);

// Deletes an existing user preset only if it resides directly inside `presets_dir`, ends with ".ini",
// is <= 64 KB, and begins with "[CaLibraPreset]".
[[nodiscard]] LookPresetError DeleteUserLookPreset(const std::filesystem::path& presets_dir,
                                                   std::span<const UserLookPreset> existing,
                                                   std::string_view id);

// Direct file-level guarded delete exposed for security verification (only deletes valid [CaLibraPreset] *.ini in presets_dir).
[[nodiscard]] LookPresetError DeleteUserLookPresetFile(const std::filesystem::path& presets_dir,
                                                       const std::filesystem::path& file_path);

// Persists pure UI-side look preset metadata (LookPreset / LookPresetFold / LookPresetPicked) without publishing settings,
// incrementing settings_generation, resetting NR history, or rebuilding networks/pipelines.
template <typename ConfigStoreLike>
inline bool ConsumeLookPresetMetadataOnlyChange(bool settings_changed, bool defaults_restored,
                                                const Settings& settings_before,
                                                Settings* settings_work,
                                                Settings* live_settings,
                                                ConfigStoreLike* config) {
  if (!settings_changed || defaults_restored || settings_work == nullptr || live_settings == nullptr ||
      config == nullptr) {
    return settings_changed;
  }
  if (!IsPanelUiOnlyChange(settings_before, *settings_work)) return settings_changed;

  if (settings_work->look_preset != settings_before.look_preset) {
    live_settings->look_preset = SanitizeLookPresetKey(settings_work->look_preset);
    config->Set("LookPreset", live_settings->look_preset);
    settings_work->look_preset = settings_before.look_preset;
  }
  if (settings_work->look_preset_fold != settings_before.look_preset_fold) {
    live_settings->look_preset_fold = settings_work->look_preset_fold;
    config->Set("LookPresetFold", live_settings->look_preset_fold ? "1" : "0");
    settings_work->look_preset_fold = settings_before.look_preset_fold;
  }
  if (settings_work->look_preset_picked != settings_before.look_preset_picked) {
    live_settings->look_preset_picked = settings_work->look_preset_picked;
    config->Set("LookPresetPicked", live_settings->look_preset_picked ? "1" : "0");
    settings_work->look_preset_picked = settings_before.look_preset_picked;
  }
  // If PanelSide also changed, keep settings_changed=true so ApplyOverlayDrawCommit handles panel_side_only.
  return settings_work->panel_side != settings_before.panel_side;
}

}  // namespace calibra::ui
