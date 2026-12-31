#pragma once

#include <filesystem>
#include <string_view>

namespace calibra::addon {
// Persistent device-removal latch.
inline constexpr std::wstring_view REMOVAL_LATCH_EXTENSION = L".latch";
// Vulkan device adjustment awaiting proof of presentation or clean teardown.
inline constexpr std::wstring_view VK_DEVICE_PENDING_EXTENSION = L".vkdevice-pending";
// Native Vulkan NR startup awaiting enough successful frames or a clean stop.
inline constexpr std::wstring_view VK_NATIVE_PENDING_EXTENSION = L".vknative-pending";
// 9Ex startup awaiting proof of its first frame or clean teardown.
inline constexpr std::wstring_view D3D9EX_PENDING_EXTENSION = L".d3d9ex";
inline constexpr std::wstring_view SESSION_PENDING_EXTENSION = L".session-pending";

[[nodiscard]] std::filesystem::path CalibraStateDirectory();

// `state_directory`\latch\<exe-stem>-<8-hex FNV-1a of the full exe path>.latch: one marker per game
// executable, named only from data CaLibra itself already has (never user input).
[[nodiscard]] std::filesystem::path LatchMarkerPath(const std::filesystem::path& state_directory,
                                                    const std::filesystem::path& game_exe_path);

void WriteLatchMarker(const std::filesystem::path& marker_path, std::string_view message);
// Arms the cold-start marker through the Windows file cache. False if the marker could not be written.
[[nodiscard]] bool WriteSessionPendingMarker(const std::filesystem::path& marker_path, std::string_view message);
// True when the marker exists: read once, at AddonInit, before DlssUnavailableReason decides whether
// a DLSS placement can run this session.
[[nodiscard]] bool LatchMarkerExists(const std::filesystem::path& marker_path);
// "Clear latch": removes the marker so the next game start tries the DLSS placements again.
void DeleteLatchMarker(const std::filesystem::path& marker_path);

}  // namespace calibra::addon
