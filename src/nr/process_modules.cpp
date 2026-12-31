#include "nr/process_modules.hpp"

#include <psapi.h>

#include <cstddef>
#include <string_view>

namespace calibra::nr {
namespace {
// Starting sizes for the process module list and one module's path.
constexpr size_t INITIAL_MODULE_CAPACITY = 512u;
constexpr size_t MODULE_PATH_CAPACITY = 32768u;
// The folder REFramework copies the game folder's modules to and renames them into.
constexpr std::wstring_view STORAGE_FOLDER = L"_storage_";

bool SamePathText(std::wstring_view left, std::wstring_view right) {
  return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

}  // namespace

std::wstring UndoStorageAlias(std::wstring path, std::wstring_view exe_path) {
  constexpr std::wstring_view SEPARATORS = L"\\/";
  const size_t name = path.find_last_of(SEPARATORS);
  if (name == std::wstring::npos || name == 0u) return path;
  const size_t folder = path.find_last_of(SEPARATORS, name - 1u);
  if (folder == std::wstring::npos) return path;
  const std::wstring_view view(path);
  if (!SamePathText(view.substr(folder + 1u, name - folder - 1u), STORAGE_FOLDER)) return path;
  const std::wstring_view game_directory = exe_path.substr(0u, exe_path.find_last_of(SEPARATORS));
  if (!SamePathText(view.substr(0u, folder), game_directory)) return path;
  std::wstring original = std::wstring(game_directory) + path.substr(name);
  const DWORD attributes = GetFileAttributesW(original.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) return path;
  return original;
}

std::vector<ProcessModule> EnumerateProcessModules() {
  const HANDLE process = GetCurrentProcess();
  std::vector<HMODULE> modules(INITIAL_MODULE_CAPACITY);
  while (true) {
    DWORD needed_bytes = 0u;
    if (K32EnumProcessModules(process, modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed_bytes) == FALSE) {
      return {};
    }
    const size_t count = needed_bytes / sizeof(HMODULE);
    const bool complete = (count <= modules.size());
    modules.resize(count);
    if (complete) break;
  }
  std::vector<ProcessModule> result;
  std::wstring path(MODULE_PATH_CAPACITY, L'\0');
  const DWORD exe_length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  const std::wstring exe_path = path.substr(0u, exe_length);
  for (const HMODULE module : modules) {
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0u) continue;
    result.push_back({.module = module, .path = UndoStorageAlias(path.substr(0u, length), exe_path)});
  }
  return result;
}

}  // namespace calibra::nr
