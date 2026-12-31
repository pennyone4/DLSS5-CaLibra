#include "addon/removal_latch.hpp"

#include <Windows.h>

#include <cstdlib>
#include <format>
#include <system_error>

#include "addon/environment.hpp"
#include "nr/log.hpp"

namespace calibra::addon {
std::filesystem::path CalibraStateDirectory() {
  wchar_t* state_dir_override = nullptr;
  if (_wdupenv_s(&state_dir_override, nullptr, L"CALIBRA_STATE_DIR") == 0 && state_dir_override != nullptr) {
    const std::filesystem::path directory(state_dir_override);
    std::free(state_dir_override);
    return directory;
  }
  std::free(state_dir_override);
  wchar_t* local_app_data = nullptr;
  std::error_code error;
  const std::filesystem::path root = ((_wdupenv_s(&local_app_data, nullptr, L"LOCALAPPDATA") == 0 && local_app_data != nullptr)
                                          ? std::filesystem::path(local_app_data)
                                          : std::filesystem::temp_directory_path(error))
                                     / L"CaLibra";
  std::free(local_app_data);
  return root;
}

std::filesystem::path LatchMarkerPath(const std::filesystem::path& state_directory, const std::filesystem::path& game_exe_path) {
  std::wstring folded = game_exe_path.wstring();
  if (!folded.empty()) {
    const int length =
        LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, folded.data(), static_cast<int>(folded.size()), nullptr, 0);
    if (length > 0) {
      std::wstring upper(static_cast<size_t>(length), L'\0');
      LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, folded.data(), static_cast<int>(folded.size()), upper.data(), length);
      folded = std::move(upper);
    }
  }
  const std::string utf8_path = Utf8FromPath(folded);
  uint32_t hash = 2166136261u;
  for (const char byte : utf8_path) {
    hash ^= static_cast<uint8_t>(byte);
    hash *= 16777619u;
  }
  std::wstring file_name = game_exe_path.stem().wstring();
  file_name += L'-';
  for (const char digit : std::format("{:08x}", hash)) {  // ASCII hex digits: safe to widen one by one
    file_name += static_cast<wchar_t>(digit);
  }
  file_name += REMOVAL_LATCH_EXTENSION;
  return state_directory / L"latch" / file_name;
}

void WriteLatchMarker(const std::filesystem::path& marker_path, std::string_view message) {
  std::error_code error;
  std::filesystem::create_directories(marker_path.parent_path(), error);
  const HANDLE file = CreateFileW(marker_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    nr::Logf(nr::LogLevel::ERR, "could not write the device-removal latch marker {}: error {:#010x}",
             Utf8FromPath(marker_path), static_cast<uint32_t>(GetLastError()));
    return;
  }
  SYSTEMTIME time = {};
  GetLocalTime(&time);
  const std::string line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} {}\n", time.wYear, time.wMonth, time.wDay,
                                       time.wHour, time.wMinute, time.wSecond, message);
  DWORD written = 0u;
  if (WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) == FALSE) {
    nr::Logf(nr::LogLevel::ERR, "could not write the device-removal latch marker {}: error {:#010x}",
             Utf8FromPath(marker_path), static_cast<uint32_t>(GetLastError()));
  } else {
    FlushFileBuffers(file);  // reaches disk before this call returns, even if the process dies right after
  }
  CloseHandle(file);
}

bool WriteSessionPendingMarker(const std::filesystem::path& marker_path, std::string_view message) {
  std::error_code error;
  std::filesystem::create_directories(marker_path.parent_path(), error);
  const HANDLE file = CreateFileW(marker_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    nr::Logf(nr::LogLevel::ERR, "could not create the session pending marker {}: error {:#010x}",
             Utf8FromPath(marker_path), static_cast<uint32_t>(GetLastError()));
    return false;
  }
  DWORD written = 0u;
  const bool success = WriteFile(file, message.data(), static_cast<DWORD>(message.size()), &written, nullptr) != FALSE &&
                       written == message.size();
  CloseHandle(file);
  if (!success) {
    DeleteLatchMarker(marker_path);
    nr::Log(nr::LogLevel::ERR, "could not write the session pending marker");
  }
  return success;
}

bool LatchMarkerExists(const std::filesystem::path& marker_path) {
  std::error_code error;
  return std::filesystem::is_regular_file(marker_path, error);
}

void DeleteLatchMarker(const std::filesystem::path& marker_path) {
  std::error_code error;
  std::filesystem::remove(marker_path, error);
}

}  // namespace calibra::addon
