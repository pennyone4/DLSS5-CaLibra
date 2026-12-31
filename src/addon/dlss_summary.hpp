#pragma once

#include <string>
#include <string_view>

#include "ngx_hooks/dlss_capture.hpp"
#include "ngx_hooks/feature_registry.hpp"
#include "ngx_hooks/ngx_api.hpp"
#include "nr/ngx.hpp"
#include "nr/types.hpp"

namespace calibra::addon {
// The first game DLSS evaluate a process shows CaLibra, written once at INFO so a remote tester's ReShade.log says what the game or mod
// does. Plain data: FormatDlssSummary is pure.
struct DlssSummary {
  std::string_view api;     // "Direct3D 11", "Direct3D 12", "Vulkan"
  std::string_view device;  // which device or context (the add-on's words)
  NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_Reserved_Unknown;
  ngx_hooks::CreateSnapshot snapshot;
  nr::Size render;             // this evaluate's render subrect
  std::string color_format;    // "DXGI_FORMAT 10", "VkFormat 97", "none"
  nr::Size output;
  std::string output_format;
  bool motion_vectors = false;
  nr::Size motion;
  std::string motion_format;
  float mv_scale_x = 1.f;
  float mv_scale_y = 1.f;
  bool exposure_texture = false;
  float pre_exposure = 1.f;
  float exposure_scale = 1.f;
  std::string dlss_file;     // the loaded nvngx_dlss.dll's path (UTF-8); empty when none is loaded under that name
  std::string dlss_version;  // its file version, "1.0.11.0"; empty when unknown
};

// The one INFO line: "First DLSS evaluate: Direct3D 11, DLSS-SR (Quality), the game's device; render 1280x720 (DXGI_FORMAT 10) -> output 1920x1080 ...".
[[nodiscard]] std::string FormatDlssSummary(const DlssSummary& summary);

[[nodiscard]] DlssSummary SummarizeEvaluate(ngx_hooks::NgxApi api, const ngx_hooks::DlssFrame& frame, std::string_view device);

}  // namespace calibra::addon
