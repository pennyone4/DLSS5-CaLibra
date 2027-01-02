#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

#include "color/color_pipeline.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"

namespace calibra::sources {
struct PersonDepthCloneParams {
  ID3D12Resource* rr_depth = nullptr;     // R32_FLOAT Ray Reconstruction depth, already shader-readable (never transitioned)
  nr::Rect depth_region{};                // must have origin (0, 0) and match render_size
  nr::Size render_size{};                 // render resolution (must match rr_depth dimensions)
  ID3D12Resource* stencil_source = nullptr;  // proven R32G8X24_TYPELESS game depth-stencil texture
  D3D12_RESOURCE_STATES stencil_state = D3D12_RESOURCE_STATE_COMMON;  // proven state of plane 1 on this list
  bool use_hw_depth = false;              // DLSS.Use.HW.Depth == 1 at CreateFeature
  bool depth_inverted = true;             // DLSS CreateFlags DepthInverted (used when use_hw_depth is true)
  float near_cm = 10.f;                   // linear depth to reversed-Z scale (near_cm / z)
  nr::Mark mark{};                        // timeline mark covering this recording
  // Optional scoped barrier suppressor callback: called with (list, true) before own barriers and (list, false) after.
  void (*suppress_barriers)(ID3D12GraphicsCommandList* list, bool enter) noexcept = nullptr;
};

class PersonDepthClone {
 public:
  static constexpr uint32_t RING_SLOTS = color::ColorPipeline::RING_SLOTS;

  PersonDepthClone(ID3D12Device* device, nr::Timeline& timeline);
  ~PersonDepthClone();
  PersonDepthClone(const PersonDepthClone&) = delete;
  PersonDepthClone& operator=(const PersonDepthClone&) = delete;

  // Checks whether `rr_depth` satisfies all input preconditions (R32_FLOAT, origin 0, size == render_size).
  [[nodiscard]] static bool SupportsDepth(ID3D12Resource* rr_depth, nr::Rect depth_region,
                                          nr::Size render_size) noexcept;

  // Records conversion + plane copies on `list`. Returns the private R32G8X24_TYPELESS texture
  // resting in NON_PIXEL_SHADER_RESOURCE, or nullptr if preconditions/resources fail (nothing recorded on null).
  ID3D12Resource* Record(ID3D12GraphicsCommandList* list, const PersonDepthCloneParams& params);

  // Retires private textures behind their last timeline mark (zero held bytes afterwards).
  void Retire();

  [[nodiscard]] uint64_t HeldBytes() const noexcept { return held_bytes_; }
  [[nodiscard]] nr::Size CurrentSize() const noexcept { return size_; }

 private:
  static constexpr uint32_t DESCRIPTORS_PER_SLOT = 2u;  // 1 SRV (t0) + 1 UAV (u0)

  bool EnsurePipeline();
  bool EnsureSurfaces(nr::Size size);
  [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(uint32_t index) const noexcept;
  [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(uint32_t index) const noexcept;

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  nr::Timeline& timeline_;

  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
  uint32_t descriptor_size_ = 0u;
  bool pipeline_failed_ = false;

  Microsoft::WRL::ComPtr<ID3D12Resource> reversed_tex_;  // R32_FLOAT, rests in UNORDERED_ACCESS
  Microsoft::WRL::ComPtr<ID3D12Resource> clone_tex_;     // R32G8X24_TYPELESS, rests in NON_PIXEL_SHADER_RESOURCE
  nr::Size size_{};
  uint64_t held_bytes_ = 0u;
  nr::Mark last_use_{};
  std::array<nr::Mark, RING_SLOTS> slot_marks_{};
  uint32_t next_slot_ = 0u;
  bool alloc_fail_logged_ = false;
};

}  // namespace calibra::sources
