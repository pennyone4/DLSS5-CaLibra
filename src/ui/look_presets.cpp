#include "ui/look_presets.hpp"

#include <Windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

#include "nr/log.hpp"
#include "sources/person_table.hpp"

namespace calibra::ui {
namespace {
constexpr std::string_view UTF8_BOM = "\xEF\xBB\xBF";
constexpr std::string_view UTF8_FULLWIDTH_SPACE = "\xE3\x80\x80";
constexpr std::string_view PRESET_VERSION_LINE = "Version=1";

bool IsAsciiWhitespace(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string_view TrimAscii(std::string_view s) noexcept {
  while (!s.empty() && IsAsciiWhitespace(s.front())) s.remove_prefix(1u);
  while (!s.empty() && IsAsciiWhitespace(s.back())) s.remove_suffix(1u);
  return s;
}

std::string_view TrimPresetName(std::string_view s) noexcept {
  for (;;) {
    if (!s.empty() && IsAsciiWhitespace(s.front())) {
      s.remove_prefix(1u);
    } else if (s.starts_with(UTF8_FULLWIDTH_SPACE)) {
      s.remove_prefix(UTF8_FULLWIDTH_SPACE.size());
    } else {
      break;
    }
  }
  for (;;) {
    if (!s.empty() && IsAsciiWhitespace(s.back())) {
      s.remove_suffix(1u);
    } else if (s.ends_with(UTF8_FULLWIDTH_SPACE)) {
      s.remove_suffix(UTF8_FULLWIDTH_SPACE.size());
    } else {
      break;
    }
  }
  return s;
}

bool IsValidUserId(std::string_view id) noexcept {
  if (id.empty() || id.size() + USER_LOOK_PRESET_KEY_PREFIX.size() > MAX_LOOK_PRESET_KEY_CHARS) return false;
  for (const char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    if (!ok) return false;
  }
  return true;
}

std::optional<std::wstring> Utf8ToWide(std::string_view utf8) {
  if (utf8.empty()) return std::wstring{};
  const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  if (needed <= 0) return std::nullopt;
  std::wstring out(static_cast<size_t>(needed), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                          out.data(), needed) != needed) {
    return std::nullopt;
  }
  return out;
}

std::optional<std::string> WideToUtf8(std::wstring_view wide) {
  if (wide.empty()) return std::string{};
  const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return std::nullopt;
  std::string out(static_cast<size_t>(needed), '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
                          out.data(), needed, nullptr, nullptr) != needed) {
    return std::nullopt;
  }
  return out;
}

std::wstring FoldCaseInvariant(std::wstring_view text) {
  if (text.empty()) return {};
  const int len = LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, text.data(), static_cast<int>(text.size()),
                               nullptr, 0);
  if (len <= 0) return std::wstring(text);
  std::wstring folded(static_cast<size_t>(len), L'\0');
  if (LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, text.data(), static_cast<int>(text.size()),
                   folded.data(), len) != len) {
    return std::wstring(text);
  }
  return folded;
}

std::string FoldCaseUtf8(std::string_view utf8) {
  const auto wide = Utf8ToWide(utf8);
  if (!wide) return std::string(utf8);
  const auto back = WideToUtf8(FoldCaseInvariant(*wide));
  return back.value_or(std::string(utf8));
}

uint64_t Fnv1a64(std::string_view bytes) noexcept {
  uint64_t hash = 14695981039346656037ull;
  for (const char byte : bytes) {
    hash ^= static_cast<uint8_t>(byte);
    hash *= 1099511628211ull;
  }
  return hash;
}

std::string SyntheticIdForFilename(std::string_view name, const std::unordered_set<std::string>& used_ids) {
  const std::string folded = FoldCaseUtf8(name);
  const uint64_t h = Fnv1a64(folded);
  std::string candidate = std::format("f-{:016x}", h);
  uint32_t suffix = 2u;
  while (used_ids.contains(candidate)) {
    candidate = std::format("f-{:016x}-{}", h, suffix++);
  }
  return candidate;
}

std::string GenerateRandomId(std::span<const UserLookPreset> existing) {
  std::unordered_set<std::string> used;
  used.reserve(existing.size());
  for (const auto& entry : existing) used.insert(entry.id);

  static std::atomic<uint64_t> fallback_counter{1u};
  for (uint32_t attempt = 0u; attempt < 64u; ++attempt) {
    std::array<uint8_t, 8> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
      const uint64_t mix = Fnv1a64(std::format("{}-{}-{}", GetCurrentProcessId(), GetTickCount64(),
                                               fallback_counter.fetch_add(1u, std::memory_order_relaxed)));
      for (size_t i = 0u; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>((mix >> (i * 8u)) & 0xFFu);
    }
    std::string id;
    id.reserve(16u);
    for (const uint8_t b : bytes) {
      id += std::format("{:02x}", b);
    }
    if (!used.contains(id)) return id;
  }
  return std::format("r-{:016x}", fallback_counter.fetch_add(1u, std::memory_order_relaxed));
}

bool IsWindowsReservedName(std::string_view trimmed) noexcept {
  const size_t dot = trimmed.find('.');
  const std::string_view base = (dot == std::string_view::npos) ? trimmed : trimmed.substr(0u, dot);
  if (base.size() < 3u || base.size() > 4u) return false;
  char upper[4]{};
  for (size_t i = 0u; i < base.size(); ++i) {
    const unsigned char ch = static_cast<unsigned char>(base[i]);
    if (ch >= 0x80u) return false;
    upper[i] = (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - ('a' - 'A')) : static_cast<char>(ch);
  }
  const std::string_view u(upper, base.size());
  if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL") return true;
  if (u.size() == 4u && (u.starts_with("COM") || u.starts_with("LPT")) && u[3] >= '1' && u[3] <= '9') return true;
  return false;
}

bool IsIllegalFilenameChar(uint32_t cp) noexcept {
  if (cp < 0x20u || cp == 0x7Fu) return true;
  switch (cp) {
    case '\\':
    case '/':
    case ':':
    case '*':
    case '?':
    case '"':
    case '<':
    case '>':
    case '|': return true;
    default:  return false;
  }
}

// Strict RFC 3629 UTF-8 decoder for one code point.
bool DecodeUtf8CodePoint(std::string_view text, size_t* pos, uint32_t* out_cp) noexcept {
  const size_t i = *pos;
  if (i >= text.size()) return false;
  const uint8_t b0 = static_cast<uint8_t>(text[i]);
  if (b0 < 0x80u) {
    *out_cp = b0;
    *pos = i + 1u;
    return true;
  }
  if ((b0 & 0xE0u) == 0xC0u) {
    if (i + 1u >= text.size()) return false;
    const uint8_t b1 = static_cast<uint8_t>(text[i + 1u]);
    if ((b1 & 0xC0u) != 0x80u) return false;
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6u) | static_cast<uint32_t>(b1 & 0x3Fu);
    if (cp < 0x80u) return false;
    *out_cp = cp;
    *pos = i + 2u;
    return true;
  }
  if ((b0 & 0xF0u) == 0xE0u) {
    if (i + 2u >= text.size()) return false;
    const uint8_t b1 = static_cast<uint8_t>(text[i + 1u]);
    const uint8_t b2 = static_cast<uint8_t>(text[i + 2u]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12u) |
                        (static_cast<uint32_t>(b1 & 0x3Fu) << 6u) |
                        static_cast<uint32_t>(b2 & 0x3Fu);
    if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
    *out_cp = cp;
    *pos = i + 3u;
    return true;
  }
  if ((b0 & 0xF8u) == 0xF0u) {
    if (i + 3u >= text.size()) return false;
    const uint8_t b1 = static_cast<uint8_t>(text[i + 1u]);
    const uint8_t b2 = static_cast<uint8_t>(text[i + 2u]);
    const uint8_t b3 = static_cast<uint8_t>(text[i + 3u]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
    const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18u) |
                        (static_cast<uint32_t>(b1 & 0x3Fu) << 12u) |
                        (static_cast<uint32_t>(b2 & 0x3Fu) << 6u) |
                        static_cast<uint32_t>(b3 & 0x3Fu);
    if (cp < 0x10000u || cp > 0x10FFFFu) return false;
    *out_cp = cp;
    *pos = i + 4u;
    return true;
  }
  return false;
}

std::string FormatDescriptorValue(const SettingDescriptor& descriptor, const Settings& settings) {
  switch (descriptor.kind) {
    case SettingKind::TEXT:   return std::string(descriptor.get_text(settings));
    case SettingKind::BOOL:   return descriptor.get(settings) != 0.0 ? "1" : "0";
    case SettingKind::FLOAT:  return std::format("{}", static_cast<float>(descriptor.get(settings)));
    case SettingKind::UINT:
    case SettingKind::CHOICE:
    case SettingKind::KEY:    return std::format("{}", static_cast<uint32_t>(descriptor.get(settings)));
  }
  return {};
}

bool HasIniExtension(const std::filesystem::path& path) {
  const std::wstring ext = FoldCaseInvariant(path.extension().wstring());
  return ext == L".INI";
}

bool ReadBoundedFile(const std::filesystem::path& file_path, std::string* out_bytes, uint64_t* out_size = nullptr) {
  const HANDLE handle = CreateFileW(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;

  LARGE_INTEGER file_size{};
  if (GetFileSizeEx(handle, &file_size) == FALSE || file_size.QuadPart < 0) {
    CloseHandle(handle);
    return false;
  }
  const uint64_t size = static_cast<uint64_t>(file_size.QuadPart);
  if (out_size != nullptr) *out_size = size;
  if (size > MAX_USER_LOOK_PRESET_FILE_BYTES) {
    CloseHandle(handle);
    return false;
  }
  std::string buffer(static_cast<size_t>(size), '\0');
  size_t total_read = 0u;
  while (total_read < buffer.size()) {
    DWORD chunk = 0u;
    const DWORD want = static_cast<DWORD>(buffer.size() - total_read);
    if (ReadFile(handle, buffer.data() + total_read, want, &chunk, nullptr) == FALSE) {
      CloseHandle(handle);
      return false;
    }
    if (chunk == 0u) break;
    total_read += chunk;
  }
  CloseHandle(handle);
  if (total_read != buffer.size()) return false;
  *out_bytes = std::move(buffer);
  return true;
}

std::string_view StripUtf8Bom(std::string_view text) noexcept {
  if (text.starts_with(UTF8_BOM)) text.remove_prefix(UTF8_BOM.size());
  return text;
}

std::string_view FirstLine(std::string_view text) noexcept {
  const size_t nl = text.find('\n');
  std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0u, nl);
  if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
  return line;
}

bool WriteTempFileDefault(const std::filesystem::path& temp_path, std::string_view bytes) {
  const HANDLE handle = CreateFileW(temp_path.c_str(), GENERIC_WRITE, 0u, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  size_t written_total = 0u;
  while (written_total < bytes.size()) {
    DWORD chunk = 0u;
    const DWORD to_write = static_cast<DWORD>(bytes.size() - written_total);
    if (WriteFile(handle, bytes.data() + written_total, to_write, &chunk, nullptr) == FALSE || chunk == 0u) {
      CloseHandle(handle);
      return false;
    }
    written_total += chunk;
  }
  const bool flushed = FlushFileBuffers(handle) != FALSE;
  CloseHandle(handle);
  return flushed;
}

bool IsDirectChildOfDir(const std::filesystem::path& dir, const std::filesystem::path& file_path) {
  std::error_code ec;
  if (std::filesystem::is_symlink(file_path, ec) || ec) return false;
  if (!std::filesystem::is_regular_file(file_path, ec) || ec) return false;
  const std::filesystem::path norm_dir = std::filesystem::weakly_canonical(dir, ec);
  if (ec) return false;
  const std::filesystem::path norm_parent = std::filesystem::weakly_canonical(file_path.parent_path(), ec);
  if (ec) return false;
  return FoldCaseInvariant(norm_dir.wstring()) == FoldCaseInvariant(norm_parent.wstring());
}

bool IsValidPresetFileOnDisk(const std::filesystem::path& presets_dir, const std::filesystem::path& file_path) {
  if (!HasIniExtension(file_path)) return false;
  if (!IsDirectChildOfDir(presets_dir, file_path)) return false;
  std::string bytes;
  if (!ReadBoundedFile(file_path, &bytes)) return false;
  return FirstLine(StripUtf8Bom(bytes)) == USER_LOOK_PRESET_HEADER;
}

std::optional<std::filesystem::path> PresetFilePathForName(const std::filesystem::path& presets_dir,
                                                           std::string_view trimmed_name) {
  const auto wide_name = Utf8ToWide(trimmed_name);
  if (!wide_name) return std::nullopt;
  return presets_dir / (*wide_name + L".ini");
}

std::string BuildUserPresetFileContent(std::string_view id, const Settings& settings) {
  std::string out;
  out.reserve(1024u);
  out += USER_LOOK_PRESET_HEADER;
  out += "\nId=";
  out += id;
  out += '\n';
  out += PRESET_VERSION_LINE;
  out += '\n';
  out += ExportLookPreset(settings);
  return out;
}

std::optional<std::string> ExtractFileId(std::string_view text) {
  text = StripUtf8Bom(text);
  while (!text.empty()) {
    const size_t nl = text.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0u, nl);
    text = (nl == std::string_view::npos) ? std::string_view{} : text.substr(nl + 1u);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) continue;
    const std::string_view k = TrimAscii(line.substr(0u, eq));
    if (k == "Id") {
      const std::string_view v = TrimAscii(line.substr(eq + 1u));
      if (IsValidUserId(v)) return std::string(v);
      return std::nullopt;
    }
  }
  return std::nullopt;
}

struct BuiltinParsedCacheEntry {
  std::string_view code;
  ParsedLookPreset parsed;
};

const std::array<BuiltinParsedCacheEntry, BUILTIN_LOOK_PRESETS.size()>& BuiltinCache() {
  static const auto cache = [] {
    std::array<BuiltinParsedCacheEntry, BUILTIN_LOOK_PRESETS.size()> entries{};
    for (size_t i = 0u; i < BUILTIN_LOOK_PRESETS.size(); ++i) {
      entries[i].code = BUILTIN_LOOK_PRESETS[i].code;
      entries[i].parsed = ParseLookPreset(BUILTIN_LOOK_PRESETS[i].text, nullptr);
    }
    return entries;
  }();
  return cache;
}

bool IsPerPassPresetKeySuffix(std::string_view suffix) noexcept {
  return suffix == "FollowPass1" || suffix == "Preset" || suffix == "Style" || suffix == "Intensity" ||
         suffix == "LocalStructure" || suffix == "LocalTone" || suffix == "SkinStructure" ||
         suffix == "AutoMask" || suffix == "TransferStrength" || suffix == "ColorStrength";
}

}  // namespace

bool IsLookPresetKey(std::string_view key) noexcept {
  if (key == "PassCount" || key == "Preset" || key == "Style" || key == "Intensity" ||
      key == "LocalStructure" || key == "LocalTone" || key == "SkinStructure" || key == "AutoMask" ||
      key == "StyleCAdapt" || key == "StyleCFresh" || key == "ShadowHold" || key == "Clarity" ||
      key == "ShapeResult" || key == "EditStrength" || key == "Midtones" || key == "Highlights" ||
      key == "Shadows" || key == "Brighten" || key == "Darken" || key == "ResultColor" ||
      key == "HueShift" || key == "LargeScaleTone" || key == "FineDetail" || key == "DetailRadius" ||
      key == "HaloSuppression" || key == "Stabilize" || key == "MaxBrighten" || key == "MaxDarken" ||
      key == "MaxColorChange" || key == "PersonMask" || key == "PersonAmount" ||
      key == "PersonBackAmount" || key == "PersonDetail" || key == "PersonLight" ||
      key == "PersonKeepLight" || key == "PersonKeepColor" || key == "PersonBright") {
    return true;
  }
  if (key.starts_with("Pass") && key.size() >= 6u) {
    size_t pos = 4u;
    if (key[pos] >= '2' && key[pos] <= '9') {
      ++pos;
    } else if (key.size() >= 7u && key[pos] == '1' && key[pos + 1u] == '0') {
      pos += 2u;
    } else {
      return false;
    }
    return IsPerPassPresetKeySuffix(key.substr(pos));
  }
  return false;
}

bool IsLookPresetDescriptor(const SettingDescriptor& descriptor) noexcept {
  return IsLookPresetKey(descriptor.key);
}

const BuiltinLookPreset* FindBuiltinLookPreset(std::string_view code) noexcept {
  for (const auto& entry : BUILTIN_LOOK_PRESETS) {
    if (entry.code == code) return &entry;
  }
  return nullptr;
}

std::string MakeUserLookPresetKey(std::string_view id) {
  if (!IsValidUserId(id)) return {};
  return std::string(USER_LOOK_PRESET_KEY_PREFIX) + std::string(id);
}

std::optional<std::string_view> ParseUserLookPresetId(std::string_view look_preset_key) noexcept {
  if (!look_preset_key.starts_with(USER_LOOK_PRESET_KEY_PREFIX)) return std::nullopt;
  const std::string_view id = look_preset_key.substr(USER_LOOK_PRESET_KEY_PREFIX.size());
  if (!IsValidUserId(id)) return std::nullopt;
  return id;
}

ParsedLookPreset ParseLookPreset(std::string_view text, std::vector<std::string>* warnings) {
  ParsedLookPreset result{};
  result.baseline = DefaultSettings();
  const auto schema = SettingsSchema();

  text = StripUtf8Bom(text);
  while (!text.empty()) {
    const size_t nl = text.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0u, nl);
    text = (nl == std::string_view::npos) ? std::string_view{} : text.substr(nl + 1u);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
    const std::string_view trimmed = TrimAscii(line);
    if (trimmed.empty() || trimmed.front() == '[' || trimmed.front() == ';' || trimmed.front() == '#') continue;

    const size_t eq = line.find('=');
    if (eq == std::string_view::npos || eq == 0u) continue;
    const std::string_view key = TrimAscii(line.substr(0u, eq));
    const std::string_view value = line.substr(eq + 1u);
    if (!IsLookPresetKey(key)) continue;

    const SettingDescriptor* descriptor = FindSetting(key);
    if (descriptor == nullptr) continue;
    const size_t schema_idx = static_cast<size_t>(descriptor - schema.data());
    result.present_keys.Set(schema_idx);

    const std::errc err = ApplySettingText(result.baseline, *descriptor, value);
    if (err == std::errc::invalid_argument) {
      ResetSetting(&result.baseline, *descriptor, DefaultSettings());
      if (warnings != nullptr) {
        warnings->push_back(std::format("{}: ignored unreadable preset value '{}'", key, value));
      }
    } else if (err == std::errc::result_out_of_range) {
      ResetSetting(&result.baseline, *descriptor, DefaultSettings());
      if (warnings != nullptr) {
        warnings->push_back(std::format("{}: preset value '{}' is out of range; using default {}",
                                        key, value, FormatSettingValue(*descriptor, DefaultSettings())));
      }
    }
  }
  result.baseline = Sanitized(result.baseline);
  return result;
}

const ParsedLookPreset* GetBuiltinLookPreset(std::string_view code) {
  for (const auto& entry : BuiltinCache()) {
    if (entry.code == code) return &entry.parsed;
  }
  return nullptr;
}

uint32_t ApplyLookPreset(Settings* target, const ParsedLookPreset& preset) {
  if (target == nullptr) return 0u;
  const auto schema = SettingsSchema();

  // First apply PassCount if present so later-pass reset uses the preset's pass count.
  if (const SettingDescriptor* pass_count_desc = FindSetting("PassCount"); pass_count_desc != nullptr) {
    const size_t idx = static_cast<size_t>(pass_count_desc - schema.data());
    if (preset.present_keys.Has(idx)) {
      pass_count_desc->set(*target, pass_count_desc->get(preset.baseline));
    }
  }
  const uint32_t active_passes = std::clamp(target->pass_count, 1u, MAX_PASSES);

  for (size_t i = 0u; i < schema.size(); ++i) {
    const SettingDescriptor& desc = schema[i];
    if (!IsLookPresetDescriptor(desc) || desc.key == "PassCount") continue;
    if (desc.pass == 0u) {
      if (!preset.present_keys.Has(i)) continue;
      desc.set(*target, desc.get(preset.baseline));
    } else if (desc.pass > active_passes) {
      ResetSetting(target, desc, DefaultSettings());
    } else {
      // Layer within PassCount: copy from baseline (defaults for any omitted per-pass key, clearing stale values).
      desc.set(*target, desc.get(preset.baseline));
    }
  }

  *target = Sanitized(*target);

  uint32_t forced_pass_mask = 0u;
  for (uint32_t p = 2u; p <= MAX_PASSES; ++p) {
    if (p > target->pass_count || target->passes[p - 2u].follow_pass1) {
      forced_pass_mask |= (1u << (p - 2u));
    }
  }
  return forced_pass_mask;
}

bool IsLookPresetDirty(const Settings& current, const ParsedLookPreset& preset, bool legacy_runtime) {
  const auto schema = SettingsSchema();
  const SettingDescriptor* pass_count_desc = FindSetting("PassCount");
  const bool check_pass_count =
      pass_count_desc != nullptr && preset.present_keys.Has(static_cast<size_t>(pass_count_desc - schema.data()));
  if (check_pass_count && current.pass_count != preset.baseline.pass_count) return true;

  const uint32_t active_passes = std::clamp(check_pass_count ? preset.baseline.pass_count : current.pass_count,
                                            1u, MAX_PASSES);

  for (size_t i = 0u; i < schema.size(); ++i) {
    const SettingDescriptor& desc = schema[i];
    if (!IsLookPresetDescriptor(desc) || desc.key == "PassCount") continue;

    if (desc.pass == 0u) {
      if (!preset.present_keys.Has(i)) continue;
      if (legacy_runtime && desc.key == "Preset") continue;
      if (desc.key == "PersonMask") {
        if ((current.person_mask != 0u) != (preset.baseline.person_mask != 0u)) return true;
        continue;
      }
      const double a = desc.get(current);
      const double b = desc.get(preset.baseline);
      if (desc.kind == SettingKind::FLOAT) {
        if (!std::isfinite(a) || !std::isfinite(b) || std::fabs(a - b) > static_cast<double>(LOOK_PRESET_FLOAT_EPSILON)) {
          return true;
        }
      } else if (a != b) {
        return true;
      }
      continue;
    }

    // Later pass (2..10): compare only passes within PassCount.
    if (desc.pass > active_passes) continue;
    const PassSettings& cur_p = current.passes[desc.pass - 2u];
    const PassSettings& base_p = preset.baseline.passes[desc.pass - 2u];

    if (desc.key.ends_with("FollowPass1")) {
      if (preset.present_keys.Has(i) && cur_p.follow_pass1 != base_p.follow_pass1) return true;
      continue;
    }
    if (desc.key.ends_with("Preset")) {
      if (legacy_runtime || !preset.present_keys.Has(i)) continue;
      const uint32_t eff_cur = (cur_p.preset == 0u ? current.preset : cur_p.preset);
      const uint32_t eff_base = (base_p.preset == 0u ? preset.baseline.preset : base_p.preset);
      if (eff_cur != eff_base) return true;
      continue;
    }

    // Private look settings on this layer: skip when both sides follow Pass 1.
    if (cur_p.follow_pass1 && base_p.follow_pass1) continue;
    if (!preset.present_keys.Has(i)) continue;
    const double a = desc.get(current);
    const double b = desc.get(preset.baseline);
    if (desc.kind == SettingKind::FLOAT) {
      if (!std::isfinite(a) || !std::isfinite(b) || std::fabs(a - b) > static_cast<double>(LOOK_PRESET_FLOAT_EPSILON)) {
        return true;
      }
    } else if (a != b) {
      return true;
    }
  }
  return false;
}

std::string ExportLookPreset(const Settings& settings) {
  const Settings clean = Sanitized(settings);
  const uint32_t active_passes = std::clamp(clean.pass_count, 1u, MAX_PASSES);
  std::string out;
  out.reserve(1024u);

  for (const SettingDescriptor& desc : SettingsSchema()) {
    if (!IsLookPresetDescriptor(desc)) continue;
    if (desc.pass != 0u) {
      if (desc.pass > active_passes) continue;
      const PassSettings& p = clean.passes[desc.pass - 2u];
      const bool always_write_pass_key = desc.key.ends_with("FollowPass1") || desc.key.ends_with("Preset");
      if (p.follow_pass1 && !always_write_pass_key) continue;
    }
    out += desc.key;
    out += '=';
    out += FormatDescriptorValue(desc, clean);
    out += '\n';
  }
  return out;
}

std::string MatchBuiltinLookPreset(const Settings& settings, bool legacy_runtime) {
  for (const auto& entry : BuiltinCache()) {
    if (!IsLookPresetDirty(settings, entry.parsed, legacy_runtime)) {
      return std::string(entry.code);
    }
  }
  return {};
}

const ParsedLookPreset* ResolveActiveLookPreset(std::string_view look_preset_key,
                                                std::span<const UserLookPreset> user_presets) {
  if (look_preset_key.empty()) return nullptr;
  if (const ParsedLookPreset* builtin = GetBuiltinLookPreset(look_preset_key); builtin != nullptr) {
    return builtin;
  }
  if (const auto user_id = ParseUserLookPresetId(look_preset_key); user_id.has_value()) {
    if (const UserLookPreset* user = FindUserLookPresetById(user_presets, *user_id); user != nullptr) {
      return &user->parsed;
    }
  }
  return nullptr;
}

std::string_view FirstRunPresetCodeForGame(std::wstring_view game_exe_path) noexcept {
  const auto* table = sources::FindPersonTableWithDirCheck(game_exe_path, [](const std::wstring& dir) {
    const DWORD attrs = GetFileAttributesW(dir.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
  });
  return table != nullptr ? "a11" : "r11";
}

uint32_t RestoreAllDefaultsAndFirstPreset(Settings* settings, std::wstring_view game_exe_path) {
  if (settings == nullptr) return 0u;
  RestoreAllDefaults(settings);
  settings->look_preset_picked = false;
  settings->look_preset_fold = false;
  const std::string_view code = FirstRunPresetCodeForGame(game_exe_path);
  if (const ParsedLookPreset* preset = GetBuiltinLookPreset(code); preset != nullptr) {
    static_cast<void>(ApplyLookPreset(settings, *preset));
    settings->look_preset = std::string(code);
  }
  return ALL_LATER_PASSES_MASK;
}

StartupPresetResult InitializeStartupLookPreset(Settings* settings, const ConfigStore& store,
                                                std::wstring_view game_exe_path,
                                                std::span<const UserLookPreset> user_presets,
                                                bool legacy_runtime) {
  StartupPresetResult result{};
  if (settings == nullptr) return result;

  const bool is_first_run = !store.Get(ENABLED_KEY).has_value() && !store.Get("ConfigVersion").has_value();
  if (is_first_run) {
    result.first_run = true;
    const std::string_view code = FirstRunPresetCodeForGame(game_exe_path);
    if (const ParsedLookPreset* preset = GetBuiltinLookPreset(code); preset != nullptr) {
      static_cast<void>(ApplyLookPreset(settings, *preset));
      settings->look_preset = std::string(code);
      settings->enabled = false;
      result.applied_first_preset = true;
    }
    return result;
  }

  const std::optional<std::string> stored_preset = store.Get("LookPreset");
  if (!stored_preset.has_value()) {
    // Existing legacy [CaLibra] without LookPreset: recognize matching builtin without altering any image setting.
    const std::string matched = MatchBuiltinLookPreset(*settings, legacy_runtime);
    settings->look_preset = matched;
    result.recognized_legacy = !matched.empty();
    return result;
  }

  // Existing config with LookPreset: sanitize & validate that target exists; if missing/deleted, clear key only.
  settings->look_preset = SanitizeLookPresetKey(settings->look_preset);
  if (!settings->look_preset.empty() && ResolveActiveLookPreset(settings->look_preset, user_presets) == nullptr) {
    settings->look_preset.clear();
    result.cleared_missing_user = true;
  }
  if (!settings->look_preset.empty()) {
    const std::optional<std::string> stored_picked = store.Get("LookPresetPicked");
    if (!stored_picked.has_value()) {
      // Older INI with LookPreset but no LookPresetPicked: treat as picked in memory and auto-fold (no disk write here).
      settings->look_preset_picked = true;
      settings->look_preset_fold = true;
    } else if (settings->look_preset_picked) {
      settings->look_preset_fold = true;
    }
  }
  return result;
}

LookPresetError ValidateUserLookPresetName(std::string_view raw_name, std::string* trimmed_out) {
  const std::string_view trimmed = TrimPresetName(raw_name);
  if (trimmed.empty()) return LookPresetError::Empty;

  size_t pos = 0u;
  size_t codepoints = 0u;
  while (pos < trimmed.size()) {
    uint32_t cp = 0u;
    if (!DecodeUtf8CodePoint(trimmed, &pos, &cp)) return LookPresetError::InvalidChars;
    if (IsIllegalFilenameChar(cp)) return LookPresetError::InvalidChars;
    ++codepoints;
  }
  if (codepoints > MAX_USER_LOOK_PRESET_NAME_CODEPOINTS) return LookPresetError::TooLong;
  if (trimmed.back() == '.') return LookPresetError::InvalidChars;
  if (IsWindowsReservedName(trimmed)) return LookPresetError::InvalidChars;

  if (trimmed_out != nullptr) *trimmed_out = std::string(trimmed);
  return LookPresetError::Ok;
}

void ClampLookPresetUtf8CodePoints(std::string* text, size_t max_codepoints) {
  if (text == nullptr) return;
  size_t pos = 0u;
  size_t count = 0u;
  const std::string_view view(*text);
  while (pos < view.size() && count < max_codepoints) {
    size_t next = pos;
    uint32_t cp = 0u;
    if (!DecodeUtf8CodePoint(view, &next, &cp)) {
      break;
    }
    pos = next;
    ++count;
  }
  if (pos < text->size()) {
    text->resize(pos);
  }
}

std::string SanitizeLookPresetPasteText(std::string_view text) {
  std::string cleaned;
  cleaned.reserve(text.size());
  for (const char c : text) {
    if (c == '\r' || c == '\n') continue;
    cleaned.push_back(c);
  }
  std::string trimmed(TrimPresetName(cleaned));
  ClampLookPresetUtf8CodePoints(&trimmed, MAX_USER_LOOK_PRESET_NAME_CODEPOINTS);
  return trimmed;
}

std::string GenerateDefaultUserLookPresetName(std::span<const UserLookPreset> existing, std::string_view prefix) {
  for (uint32_t n = 1u; n < 10000u; ++n) {
    std::string candidate = std::format("{} {}", prefix, n);
    if (FindUserLookPresetByName(existing, candidate) == nullptr) {
      return candidate;
    }
  }
  return std::string(prefix);
}

bool UserLookPresetNamesEqualIgnoreCase(std::string_view a, std::string_view b) {
  return FoldCaseUtf8(TrimPresetName(a)) == FoldCaseUtf8(TrimPresetName(b));
}

const UserLookPreset* FindUserLookPresetByName(std::span<const UserLookPreset> presets,
                                               std::string_view name,
                                               std::string_view ignore_id) {
  const std::string target = FoldCaseUtf8(TrimPresetName(name));
  for (const auto& entry : presets) {
    if (!ignore_id.empty() && entry.id == ignore_id) continue;
    if (FoldCaseUtf8(entry.name) == target) return &entry;
  }
  return nullptr;
}

const UserLookPreset* FindUserLookPresetById(std::span<const UserLookPreset> presets, std::string_view id) {
  for (const auto& entry : presets) {
    if (entry.id == id) return &entry;
  }
  return nullptr;
}

std::vector<UserLookPreset> LoadUserLookPresets(const std::filesystem::path& presets_dir,
                                                std::vector<std::string>* warnings) {
  std::vector<UserLookPreset> loaded;
  std::error_code ec;
  if (!std::filesystem::exists(presets_dir, ec) || ec || !std::filesystem::is_directory(presets_dir, ec) || ec) {
    return loaded;
  }

  std::vector<std::filesystem::path> files;
  std::filesystem::directory_iterator it(presets_dir, ec);
  if (ec) return loaded;
  const std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code item_ec;
    if (!it->is_regular_file(item_ec) || item_ec) continue;
    if (!HasIniExtension(it->path())) continue;
    files.push_back(it->path());
  }
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
    const size_t la = a.stem().wstring().size();
    const size_t lb = b.stem().wstring().size();
    if (la != lb) return la < lb;
    return FoldCaseInvariant(a.filename().wstring()) < FoldCaseInvariant(b.filename().wstring());
  });

  std::unordered_set<std::string> used_ids;
  const auto warn = [warnings](std::string msg) {
    nr::Log(nr::LogLevel::WARN, msg);
    if (warnings != nullptr) warnings->push_back(std::move(msg));
  };

  for (const auto& file_path : files) {
    const auto utf8_file = WideToUtf8(file_path.filename().wstring()).value_or("<invalid-name>");
    if (loaded.size() >= MAX_USER_LOOK_PRESETS) {
      warn(std::format("Look preset skipped (limit {} reached): {}", MAX_USER_LOOK_PRESETS, utf8_file));
      continue;
    }
    const auto utf8_stem = WideToUtf8(file_path.stem().wstring());
    if (!utf8_stem.has_value() || TrimPresetName(*utf8_stem).empty()) {
      warn(std::format("Look preset skipped (invalid filename): {}", utf8_file));
      continue;
    }
    uint64_t size = 0u;
    std::string bytes;
    if (!ReadBoundedFile(file_path, &bytes, &size)) {
      if (size > MAX_USER_LOOK_PRESET_FILE_BYTES) {
        warn(std::format("Look preset skipped (file exceeds {} bytes: {} bytes): {}",
                         MAX_USER_LOOK_PRESET_FILE_BYTES, size, utf8_file));
      } else {
        warn(std::format("Look preset skipped (unreadable file): {}", utf8_file));
      }
      continue;
    }
    const std::string_view content = StripUtf8Bom(bytes);
    if (FirstLine(content) != USER_LOOK_PRESET_HEADER) {
      warn(std::format("Look preset skipped (missing {} header): {}", USER_LOOK_PRESET_HEADER, utf8_file));
      continue;
    }

    const std::string display_name(TrimPresetName(*utf8_stem));
    std::optional<std::string> file_id = ExtractFileId(content);
    bool synthetic = false;
    std::string final_id;
    if (file_id.has_value() && !used_ids.contains(*file_id)) {
      final_id = std::move(*file_id);
    } else {
      final_id = SyntheticIdForFilename(display_name, used_ids);
      synthetic = true;
    }
    used_ids.insert(final_id);

    std::vector<std::string> parse_warnings;
    ParsedLookPreset parsed = ParseLookPreset(content, &parse_warnings);
    for (auto& pw : parse_warnings) {
      warn(std::format("Look preset {}: {}", utf8_file, pw));
    }
    loaded.push_back(UserLookPreset{
        .id = std::move(final_id),
        .name = display_name,
        .file_path = file_path,
        .parsed = std::move(parsed),
        .synthetic_id = synthetic,
    });
  }
  std::sort(loaded.begin(), loaded.end(), [](const UserLookPreset& a, const UserLookPreset& b) {
    return FoldCaseInvariant(a.file_path.filename().wstring()) < FoldCaseInvariant(b.file_path.filename().wstring());
  });
  return loaded;
}

LookPresetError SaveUserLookPreset(const std::filesystem::path& presets_dir,
                                   std::span<const UserLookPreset> existing,
                                   std::string_view raw_name,
                                   const Settings& settings,
                                   bool overwrite,
                                   UserLookPreset* saved_out,
                                   const TempFileWriteFn& custom_writer) {
  std::string trimmed;
  const LookPresetError name_err = ValidateUserLookPresetName(raw_name, &trimmed);
  if (name_err != LookPresetError::Ok) return name_err;

  const UserLookPreset* dup = FindUserLookPresetByName(existing, trimmed);
  if (dup != nullptr && !overwrite) return LookPresetError::Duplicate;
  if (dup == nullptr && existing.size() >= MAX_USER_LOOK_PRESETS) return LookPresetError::TooMany;

  const auto target_path_opt = PresetFilePathForName(presets_dir, trimmed);
  if (!target_path_opt.has_value()) return LookPresetError::InvalidChars;
  const std::filesystem::path& target_path = *target_path_opt;

  std::error_code ec;
  std::filesystem::create_directories(presets_dir, ec);
  if (ec) return LookPresetError::IoFailed;

  const std::string id = (dup != nullptr) ? dup->id : GenerateRandomId(existing);
  const std::string file_bytes = BuildUserPresetFileContent(id, settings);

  static std::atomic<uint64_t> temp_seq{1u};
  const std::filesystem::path temp_path =
      presets_dir / std::format(L".calibra-preset-{}-{}.tmp", GetCurrentProcessId(),
                                temp_seq.fetch_add(1u, std::memory_order_relaxed));

  const bool wrote = custom_writer ? custom_writer(temp_path, file_bytes)
                                   : WriteTempFileDefault(temp_path, file_bytes);
  if (!wrote) {
    DeleteFileW(temp_path.c_str());
    return LookPresetError::IoFailed;
  }

  if (MoveFileExW(temp_path.c_str(), target_path.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
    DeleteFileW(temp_path.c_str());
    return LookPresetError::IoFailed;
  }

  // If overwriting an existing entry whose casing changed, ensure NTFS updates the stored casing.
  if (dup != nullptr && dup->file_path.filename() != target_path.filename() &&
      UserLookPresetNamesEqualIgnoreCase(dup->name, trimmed)) {
    MoveFileExW(dup->file_path.c_str(), target_path.c_str(), MOVEFILE_WRITE_THROUGH);
  }

  if (saved_out != nullptr) {
    saved_out->id = id;
    saved_out->name = trimmed;
    saved_out->file_path = target_path;
    saved_out->parsed = ParseLookPreset(file_bytes, nullptr);
    saved_out->synthetic_id = false;
  }
  return LookPresetError::Ok;
}

LookPresetError RenameUserLookPreset(const std::filesystem::path& presets_dir,
                                     std::span<const UserLookPreset> existing,
                                     std::string_view id,
                                     std::string_view raw_new_name,
                                     UserLookPreset* renamed_out) {
  const UserLookPreset* current = FindUserLookPresetById(existing, id);
  if (current == nullptr) return LookPresetError::NotFound;

  std::string trimmed;
  const LookPresetError name_err = ValidateUserLookPresetName(raw_new_name, &trimmed);
  if (name_err != LookPresetError::Ok) return name_err;

  if (FindUserLookPresetByName(existing, trimmed, id) != nullptr) return LookPresetError::Duplicate;
  if (!IsValidPresetFileOnDisk(presets_dir, current->file_path)) return LookPresetError::IoFailed;

  const auto new_path_opt = PresetFilePathForName(presets_dir, trimmed);
  if (!new_path_opt.has_value()) return LookPresetError::InvalidChars;
  const std::filesystem::path& new_path = *new_path_opt;

  const bool same_case_insensitive = UserLookPresetNamesEqualIgnoreCase(current->name, trimmed);
  if (!same_case_insensitive) {
    std::error_code ec;
    if (std::filesystem::exists(new_path, ec) && !ec) return LookPresetError::Duplicate;
  }

  if (current->file_path.filename() != new_path.filename()) {
    if (MoveFileExW(current->file_path.c_str(), new_path.c_str(), MOVEFILE_WRITE_THROUGH) == FALSE) {
      return LookPresetError::IoFailed;
    }
  }

  if (renamed_out != nullptr) {
    *renamed_out = *current;
    renamed_out->name = trimmed;
    renamed_out->file_path = new_path;
  }
  return LookPresetError::Ok;
}

LookPresetError DeleteUserLookPresetFile(const std::filesystem::path& presets_dir,
                                         const std::filesystem::path& file_path) {
  if (!IsValidPresetFileOnDisk(presets_dir, file_path)) return LookPresetError::IoFailed;
  if (DeleteFileW(file_path.c_str()) == FALSE) return LookPresetError::IoFailed;
  return LookPresetError::Ok;
}

LookPresetError DeleteUserLookPreset(const std::filesystem::path& presets_dir,
                                     std::span<const UserLookPreset> existing,
                                     std::string_view id) {
  const UserLookPreset* current = FindUserLookPresetById(existing, id);
  if (current == nullptr) return LookPresetError::NotFound;
  return DeleteUserLookPresetFile(presets_dir, current->file_path);
}

}  // namespace calibra::ui
