#pragma once

#include <chrono>
#include <optional>

#include "ngx_hooks/feature_registry.hpp"
#include "nr/ngx.hpp"
#include "nr/types.hpp"
#include "nr/vk_handles.hpp"

namespace calibra::ngx_hooks {
// One DLSS evaluate as the After-DLSS placement needs it. Resources are the game's;
// nothing here is dereferenced or kept past the evaluate.
struct DlssFrame {
  const NVSDK_NGX_Handle* handle = nullptr;
  NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_Reserved_Unknown;
  CreateSnapshot snapshot;
  uint64_t serial = 0u;
  ID3D12Resource* color = nullptr;
  ID3D12Resource* output = nullptr;
  ID3D12Resource* motion_vectors = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* exposure_texture = nullptr;  // 1×1: the final exposure scale
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float mv_scale_x = 1.f;  // a 0 in the block means 1, as NGX's helper sets it
  float mv_scale_y = 1.f;
  float pre_exposure = 1.f;    // likewise
  float exposure_scale = 1.f;  // likewise
  bool has_pre_exposure = false;    // DLSS.Pre.Exposure was explicitly set to a finite positive value
  bool has_exposure_scale = false;  // DLSS.Exposure.Scale was explicitly set to a finite positive value
  bool reset = false;
  nr::Size render;         // DLSS.Render.Subrect.Dimensions, else the create-time render size
  nr::Rect color_region;   // the Input.Color subrect base, render-sized
  nr::Rect motion_region;  // the Input.MV subrect base; render-sized for low-resolution MVs, else output-sized
  nr::Rect depth_region;   // the Input.Depth subrect base, render-sized
  nr::Rect output_region;  // the Output subrect base, sized by the create-time output size (empty when unknown)
};

[[nodiscard]] DlssFrame CaptureDlssFrame(const NVSDK_NGX_Parameter& parameters, const NVSDK_NGX_Handle* handle,
                                         const FeatureRecord& record);

[[nodiscard]] DlssFrame CaptureD3D11DlssFrame(const NVSDK_NGX_Parameter& parameters, const NVSDK_NGX_Handle* handle, const FeatureRecord& record);

// A Vulkan evaluate's five resources, copied by value during the hooked call (the game's
// NVSDK_NGX_Resource_VK pointers are valid for that call alone). A DlssFrame captured with CaptureVkDlssFrame points at these copies.
struct VkDlssResources {
  NVSDK_NGX_Resource_VK color = {};
  NVSDK_NGX_Resource_VK output = {};
  NVSDK_NGX_Resource_VK motion_vectors = {};
  NVSDK_NGX_Resource_VK depth = {};
  NVSDK_NGX_Resource_VK exposure_texture = {};
};

[[nodiscard]] DlssFrame CaptureVkDlssFrame(const NVSDK_NGX_Parameter& parameters, const NVSDK_NGX_Handle* handle, const FeatureRecord& record,
                                           VkDlssResources* copies);
// The region of a Vulkan DLSS Output NR runs on: the output subrect at the create-time output size, else the output's own size (an
// image view: Width x Height); empty when neither is known.
[[nodiscard]] nr::Rect ResolveVkOutputRegion(const DlssFrame& frame, const VkDlssResources& copies);

struct MotionJitterOffset {
  float x = 0.f;  // normalized image coordinates, added after MV scale has converted the raw vectors
  float y = 0.f;
};

class MotionJitterTracker {
 public:
  [[nodiscard]] MotionJitterOffset Update(const DlssFrame& frame);
  void Reset() { previous_.reset(); }

 private:
  struct Sample {
    uint64_t serial = 0u;
    float x = 0.f;
    float y = 0.f;
  };
  std::optional<Sample> previous_;
};

// The game's Reset as NR's reset hint. A held reset uses the longer cooldown.
// A fresh rising edge uses the shorter cooldown so a second transition can reset promptly.
class ResetMerger {
 public:
  explicit ResetMerger(std::chrono::milliseconds window = std::chrono::milliseconds(250),
                       std::chrono::milliseconds rising_edge_window = std::chrono::milliseconds(80))
      : window_(window), rising_edge_window_(rising_edge_window) {}
  [[nodiscard]] bool Filter(bool game_reset, std::chrono::steady_clock::time_point now);

 private:
  std::chrono::milliseconds window_;
  std::chrono::milliseconds rising_edge_window_;
  bool prev_game_reset_ = false;
  std::optional<std::chrono::steady_clock::time_point> last_passed_;
};

}  // namespace calibra::ngx_hooks
