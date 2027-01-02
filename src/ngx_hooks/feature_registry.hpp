#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "ngx_hooks/ngx_api.hpp"
#include "nr/ngx.hpp"
#include "nr/types.hpp"

namespace calibra::ngx_hooks {
inline constexpr std::chrono::milliseconds DLSS_IDLE_MINIMUM{250};

// The create-time keys of a DLSS feature.
struct CreateSnapshot {
  nr::Size render;        // Width × Height: the largest render size
  nr::Size output;        // OutWidth × OutHeight: the output region's size
  int perf_quality = -1;  // PerfQualityValue; -1 when not set
  int flags = 0;          // DLSS.Feature.Create.Flags
  bool use_hw_depth = false;  // DLSS.Use.HW.Depth == 1 at CreateFeature

  [[nodiscard]] bool IsHdr() const { return (flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) != 0; }
  [[nodiscard]] bool MvLowRes() const { return (flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0; }
  [[nodiscard]] bool MvJittered() const { return (flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0; }
  [[nodiscard]] bool DepthInverted() const { return (flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0; }
  [[nodiscard]] bool AutoExposure() const { return (flags & NVSDK_NGX_DLSS_Feature_Flags_AutoExposure) != 0; }
  [[nodiscard]] bool UseHwDepth() const { return use_hw_depth; }
};

[[nodiscard]] CreateSnapshot ReadCreateSnapshot(const NVSDK_NGX_Parameter& parameters);

enum class FeatureKind : uint8_t {
  OTHER,
  UPSCALER,          // SuperSampling (1) or RayReconstruction (13): the After-DLSS input
  FRAME_GENERATION,  // FrameGeneration (11)
  NEURAL_RENDERING,  // Reserved18: another NR producer, since CaLibra never creates NR through the core
};

[[nodiscard]] FeatureKind KindOf(NVSDK_NGX_Feature feature);

struct FeatureRecord {
  NVSDK_NGX_Feature feature = NVSDK_NGX_Feature_Reserved_Unknown;
  const void* device = nullptr;  // opaque key of the device the feature was created on; null = unknown
  CreateSnapshot snapshot;
  uint64_t serial = 0u;  // creation order, for stable ties
  NgxApi api = NgxApi::D3D12;  // the API the feature was created through
  std::chrono::steady_clock::time_point last_active;
  std::chrono::steady_clock::time_point run_start;
  std::chrono::steady_clock::duration gap{};
  std::chrono::steady_clock::duration previous_gap{};
};

// The live NGX features, fed by the create and release hooks from any thread.
class FeatureRegistry {
 public:
  void OnCreate(const NVSDK_NGX_Handle* handle, NVSDK_NGX_Feature feature, const void* device, const CreateSnapshot& snapshot,
                NgxApi api = NgxApi::D3D12);
  bool TryAdopt(const NVSDK_NGX_Handle* handle, NVSDK_NGX_Feature feature, const void* device, const CreateSnapshot& snapshot, NgxApi api);
  // The unknown handles whose evaluate was looked at and not adopted, so they are not probed again every frame. A create, a
  // release or a core shutdown forgets them: the core reuses handles.
  void NoteNotAdopted(const NVSDK_NGX_Handle* handle);
  [[nodiscard]] bool NotAdopted(const NVSDK_NGX_Handle* handle) const;
  void OnRelease(const NVSDK_NGX_Handle* handle);
  void OnEvaluate(const NVSDK_NGX_Handle* handle, std::chrono::steady_clock::time_point when = std::chrono::steady_clock::now());
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> LastEvaluated(FeatureKind kind) const;
  // The game shut NGX down for `api`: drops `api`'s features of `device` and of the unknown device (null); a null `device` drops every
  // feature of `api`. Another API's features are never touched, and the sticky create counts stay (as after a release). Returns how many went.
  size_t OnCoreShutdown(NgxApi api, const void* device);
  // The device is gone: UpscalerCreated forgets it, so a device recreated at the same address does not start as "DLSS seen".
  void OnDeviceDestroyed(const void* device);
  [[nodiscard]] std::optional<FeatureRecord> Find(const NVSDK_NGX_Handle* handle) const;
  [[nodiscard]] uint32_t LiveCount(FeatureKind kind) const;
  // The game created a DLSS-SR or Ray Reconstruction feature on `device` at some point this session. Sticky: a release does not clear
  // it. Fed by every create, so the Vulkan passthrough (no watching contexts) learns it too.
  [[nodiscard]] bool UpscalerCreated(const void* device) const;
  // How many DLSS-SR or Ray Reconstruction features the game has created on `device` this session (0 for none, or once the device went). A
  // create after the game's own NGX shutdown proves it re-initialised NGX there (a DLSS setting changed), which ends CaLibra's hold on the device.
  [[nodiscard]] uint64_t UpscalerCreates(const void* device) const;
  [[nodiscard]] bool UpscalerLive(const void* device, NgxApi api) const;
  // The serial of the newest feature created so far, on any device (0 before the first create). A feature whose serial is above the value
  // read at the game's NGX shutdown was created after it.
  [[nodiscard]] uint64_t LastSerial() const;
  [[nodiscard]] const NVSDK_NGX_Handle* MainHandle(const void* device, nr::Size swapchain, NgxApi api = NgxApi::D3D12, const NVSDK_NGX_Handle* evaluating = nullptr,
                                                   std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

 private:
  mutable std::shared_mutex mutex_;
  std::unordered_map<const NVSDK_NGX_Handle*, FeatureRecord> features_;
  std::unordered_map<const void*, uint64_t> upscaler_creates_;  // devices an upscaler was ever created on, with how many
  std::unordered_set<const NVSDK_NGX_Handle*> not_adopted_;     // unknown handles already probed; reset when an identity can be reused
  uint64_t next_serial_ = 1u;
  std::optional<std::chrono::steady_clock::time_point> last_nr_evaluate_;  // the last NEURAL_RENDERING evaluate; nullopt: none yet
};

}  // namespace calibra::ngx_hooks
