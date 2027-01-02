#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>

#include "color/color_pipeline.hpp"
#include "nr/types.hpp"

namespace calibra::color {
struct LayerDownscalePass {
  ID3D12Resource* source = nullptr;
  ID3D12Resource* prev_input = nullptr;
  ID3D12Resource* target = nullptr;
  ID3D12Resource* prev_change = nullptr;  // layer a1 (R16F, UNORDERED_ACCESS)
  nr::Size target_size;
  uint32_t layer_index = 0u;              // 0-based later-layer index (pass 2 -> 0)
};

struct LayerMomentsPass {
  ID3D12Resource* layer_in = nullptr;
  ID3D12Resource* layer_out = nullptr;
  ID3D12Resource* prev_change = nullptr;  // layer a1 (R16F, NON_PIXEL_SHADER_RESOURCE)
  std::array<ID3D12Resource*, 4> moments = {};
  nr::Size coeff_size;
};

struct LayerSolvePass {
  std::array<ID3D12Resource*, 4> moments = {};
  std::array<ID3D12Resource*, 3> coeff = {};
  nr::Size coeff_size;
  float reg_a = 0.03f;
  float reg_g = 0.03f;
};

struct LayerSteadyPass {
  std::array<ID3D12Resource*, 3> current = {};
  std::array<ID3D12Resource*, 3> previous = {};
  ID3D12Resource* motion = nullptr;
  std::array<ID3D12Resource*, 3> output = {};
  nr::Size coeff_size;
  float keep = 0.f;
  float cap_luma = 0.05f;
  float cap_chroma = 0.0125f;
  bool invalidate_history = false;
  uint32_t layer_index = 0u;
};

struct LayerComposePass {
  ID3D12Resource* base = nullptr;
  std::array<ID3D12Resource*, 3> coeff = {};
  ID3D12Resource* target = nullptr;
  nr::Size canvas;
  uint32_t layer_index = 0u;
};

class LayerScale {
 public:
  static constexpr uint32_t RING_SLOTS = ColorPipeline::RING_SLOTS;
  static constexpr uint32_t MAX_LATER_LAYERS = nr::MAX_PASSES - 1u;

  LayerScale() = default;
  LayerScale(const LayerScale&) = delete;
  LayerScale& operator=(const LayerScale&) = delete;

  bool Initialize(ID3D12Device* device, std::string* error);
  bool RecordDownscale(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerDownscalePass& pass);
  bool RecordMask(ID3D12GraphicsCommandList* list, uint32_t slot, ID3D12Resource* source,
                  ID3D12Resource* target, nr::Size size);
  bool RecordMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const MotionPass& pass);
  bool RecordMoments(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerMomentsPass& pass);
  bool RecordSolve(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerSolvePass& pass);
  bool RecordSteady(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerSteadyPass& pass);
  bool RecordCompose(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerComposePass& pass);

 private:
  struct View {
    ID3D12Resource* resource = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  };

  [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(uint32_t index) const;
  [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(uint32_t index) const;
  void WriteShaderResource(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteTable(uint32_t base, std::initializer_list<View> shader_resources, std::initializer_list<View> unordered);
  [[nodiscard]] bool SlotInRange(uint32_t slot, const char* pass) const;
  [[nodiscard]] bool LayerInRange(uint32_t layer_index, const char* pass) const;
  void DispatchCompute(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline,
                       std::span<const std::byte> constants, uint32_t base, uint32_t width, uint32_t height);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> down_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> motion_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> mask_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> moments_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> solve_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> steady_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> compose_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> shader_heap_;
  uint32_t descriptor_size_ = 0u;
};

}  // namespace calibra::color
