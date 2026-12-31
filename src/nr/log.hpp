#pragma once

#include <cstdint>
#include <format>
#include <string_view>
#include <utility>

namespace calibra::nr {
enum class LogLevel : uint8_t {
  ERR = 0u,
  WARN = 1u,
  INFO = 2u,
  TRACE = 3u,
};

using LogSink = void (*)(LogLevel level, std::string_view message, void* user);

// Routes library diagnostics. A null sink restores the default, which writes
// to OutputDebugStringA with an "[CaLibra]" prefix.
void SetLogSink(LogSink sink, void* user, LogLevel max_level);
[[nodiscard]] bool IsLogEnabled(LogLevel level);
[[nodiscard]] bool TryLog(LogLevel level, std::string_view message);
void Log(LogLevel level, std::string_view message);

template <class... Args>
void Logf(LogLevel level, std::format_string<Args...> format, Args&&... args) {
  if (!IsLogEnabled(level)) return;
  Log(level, std::format(format, std::forward<Args>(args)...));
}

}  // namespace calibra::nr
