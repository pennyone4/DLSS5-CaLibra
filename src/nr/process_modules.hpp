#pragma once

#include <Windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace calibra::nr {
// One module of this process: its handle and full path.
struct ProcessModule {
  HMODULE module = nullptr;
  std::wstring path;
};

// REFramework renames every module loaded from the game's own folder to <game>\_storage_\<file>, where it keeps a copy, so GetModuleFileNameW names
// that copy and not the file that is mapped. Returns the file beside `exe_path` for such a name while that file exists; any other path unchanged.
[[nodiscard]] std::wstring UndoStorageAlias(std::wstring path, std::wstring_view exe_path);

// Every module mapped in this process, with its full path (UndoStorageAlias applied); empty when the list cannot be read.
[[nodiscard]] std::vector<ProcessModule> EnumerateProcessModules();

}  // namespace calibra::nr
