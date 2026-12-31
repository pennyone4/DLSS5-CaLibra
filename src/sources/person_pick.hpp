#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string_view>

#include "color/color_pipeline.hpp"
#include "color/encoding.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/person_table.hpp"

namespace calibra::sources {
// Resolves the built-in fixed person table for the current process executable (cached).
[[nodiscard]] const PersonTable* ProcessPersonTable() noexcept;

struct PersonPickRecordParams {
  ID3D12Resource* target = nullptr;       // decoded target (UAV on entry and return)
  ID3D12Resource* source_copy = nullptr;  // original frame copy (COMPUTE_READ on entry and return)
  ID3D12Resource* depth = nullptr;        // game depth resource (never transitioned)
  nr::Rect depth_region;                  // depth subrect (0 = whole texture)
  bool depth_inverted = false;
  DXGI_FORMAT source_srv_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT target_uav_format = DXGI_FORMAT_UNKNOWN;
  nr::Rect region;                        // output region in target
  color::Encoding encoding = color::Encoding::SRGB;
  uint32_t primaries = 0u;
  float input_scale = 1.f;
  PersonPickRequest request{};
  nr::Mark mark;
};

class PersonPick {
 public:
  static constexpr uint32_t RING_SLOTS = color::ColorPipeline::RING_SLOTS;
  static constexpr uint32_t READBACK_SLOTS = 4u;

  PersonPick(ID3D12Device* device, nr::Timeline& timeline);
  ~PersonPick();
  PersonPick(const PersonPick&) = delete;
  PersonPick& operator=(const PersonPick&) = delete;

  // Polls any completed GPU readback slots without ever blocking.
  void PollReadbacks();

  // Records optional Pass 62/63 hole-fill (when selected is non-empty) + Pass 64 overlay onto params.target
  // (reading original params.source_copy) and queues an async readback.
  bool Record(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonPickRecordParams& params);

  [[nodiscard]] PersonPickFeedback Feedback() const noexcept { return feedback_; }
  [[nodiscard]] uint64_t HeldBytes() const noexcept { return buffer_bytes_ + enclose_bytes_; }
  [[nodiscard]] uint64_t DispatchCountForTest() const noexcept { return dispatch_count_; }
  [[nodiscard]] uint64_t EncloseDispatchCountForTest() const noexcept { return enclose_dispatch_count_; }
  [[nodiscard]] nr::Size EncloseSizeForTest() const noexcept { return enclose_size_; }

  // Releases all GPU resources behind last_use_ (zero allocations and zero dispatches after exit).
  void Retire();

 private:
  static constexpr uint32_t SRV_COUNT = 4u;
  static constexpr uint32_t UAV_COUNT = 2u;
  static constexpr uint32_t TABLE_STRIDE = SRV_COUNT + UAV_COUNT;
  static constexpr uint32_t TABLES_PER_SLOT = 3u;  // Pass 62, Pass 63, Pass 64
  static constexpr uint32_t DESCRIPTORS_PER_SLOT = TABLES_PER_SLOT * TABLE_STRIDE;
  static constexpr uint64_t READBACK_STRIDE = 64u;

  struct ReadbackSlot {
    nr::Mark mark{};
    uint64_t hover_seq = 0u;
    uint64_t click_seq = 0u;
    bool hover_valid = false;
    bool pending = false;
  };

  enum class DepthLogKind : uint8_t { UNSET, NONE, UNSUPPORTED, VALID };
  struct DepthLogState {
    DepthLogKind kind = DepthLogKind::UNSET;
    std::string_view format{};
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool has_stencil = false;
    bool operator==(const DepthLogState&) const = default;
  };

  bool EnsureReady();
  bool EnsureEncloseSurfaces(nr::Size depth_size);
  void RetireEncloseSurfaces();
  [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(uint32_t index) const;
  [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(uint32_t index) const;

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  nr::Timeline& timeline_;

  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_pick_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_enclose_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
  uint32_t descriptor_size_ = 0u;

  Microsoft::WRL::ComPtr<ID3D12Resource> zero_upload_;    // 16B UPLOAD buffer of zeros
  Microsoft::WRL::ComPtr<ID3D12Resource> gpu_out_;        // 16B DEFAULT UAV buffer (4 x uint32)
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;       // READBACK_SLOTS * 64B READBACK buffer
  Microsoft::WRL::ComPtr<ID3D12Resource> picked_depth_;   // depth_size R32_FLOAT (allocated only when selected non-empty)
  Microsoft::WRL::ComPtr<ID3D12Resource> enclosed_mask_;  // depth_size R8_UNORM (allocated only when selected non-empty)
  nr::Size enclose_size_{};

  std::array<ReadbackSlot, READBACK_SLOTS> readback_slots_{};
  uint32_t next_readback_ = 0u;
  uint64_t last_recorded_click_seq_ = 0u;
  PersonPickFeedback feedback_{};
  uint64_t buffer_bytes_ = 0u;
  uint64_t enclose_bytes_ = 0u;
  uint64_t dispatch_count_ = 0u;
  uint64_t enclose_dispatch_count_ = 0u;
  nr::Mark last_use_{};
  DepthLogState last_depth_log_{};
  std::array<uint64_t, 4> logged_hover_bits_{};
  uint32_t logged_hover_count_ = 0u;
  bool init_failed_ = false;
};

}  // namespace calibra::sources
