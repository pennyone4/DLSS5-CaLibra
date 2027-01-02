#include "color/layer_scale.hpp"

#include <format>
#include <type_traits>

#include "color/shader_constants.hpp"
#include "layer_compose_cs.h"
#include "layer_down_cs.h"
#include "layer_mask_cs.h"
#include "layer_moments_cs.h"
#include "layer_solve_cs.h"
#include "layer_steady_cs.h"
#include "motion_cs.h"
#include "nr/log.hpp"

namespace calibra::color {
namespace {
constexpr uint32_t ROOT_CONSTANTS = 16u;     // LayerScaleConstants (8) and MotionConstants (16)
constexpr uint32_t SHADER_RESOURCES = 7u;    // t0-t6 (layer_steady_cs uses t0..t6)
constexpr uint32_t UNORDERED_ACCESSES = 4u;  // u0-u3 (layer_moments_cs uses u0..u3)
constexpr uint32_t TABLE_SIZE = SHADER_RESOURCES + UNORDERED_ACCESSES;

// Separate tables per pass and per later layer (0..MAX_LATER_LAYERS-1) within each recording slot
// so later passes and alternating A/B directions never overwrite descriptors referenced earlier on the same command list.
constexpr uint32_t MOTION_TABLE = 0u * TABLE_SIZE;
constexpr uint32_t MOMENTS_TABLE = 1u * TABLE_SIZE;
constexpr uint32_t SOLVE_TABLE = 2u * TABLE_SIZE;
constexpr uint32_t MASK_TABLE = 3u * TABLE_SIZE;
constexpr uint32_t DOWN_TABLES_BASE = 4u * TABLE_SIZE;
constexpr uint32_t STEADY_TABLES_BASE = (4u + LayerScale::MAX_LATER_LAYERS) * TABLE_SIZE;
constexpr uint32_t COMPOSE_TABLES_BASE = (4u + 2u * LayerScale::MAX_LATER_LAYERS) * TABLE_SIZE;
constexpr uint32_t DESCRIPTORS_PER_SLOT = (4u + 3u * LayerScale::MAX_LATER_LAYERS) * TABLE_SIZE;

struct LayerScaleConstants {
  uint32_t w = 0u;
  uint32_t h = 0u;
  float p0 = 0.f;
  float p1 = 0.f;
  float p2 = 0.f;
  float p3 = 0.f;
  uint32_t flags = 0u;
  uint32_t q1 = 0u;
};
static_assert(std::is_standard_layout_v<LayerScaleConstants> && std::is_trivially_copyable_v<LayerScaleConstants>);
static_assert(sizeof(LayerScaleConstants) == 8u * shader::WORD_BYTES);

}  // namespace

bool LayerScale::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  const D3D12_DESCRIPTOR_RANGE ranges[] = {
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
       .NumDescriptors = SHADER_RESOURCES,
       .BaseShaderRegister = 0u,
       .RegisterSpace = 0u,
       .OffsetInDescriptorsFromTableStart = 0u},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = UNORDERED_ACCESSES,
       .BaseShaderRegister = 0u,
       .RegisterSpace = 0u,
       .OffsetInDescriptorsFromTableStart = SHADER_RESOURCES},
  };
  D3D12_ROOT_PARAMETER parameters[2] = {};
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[0].Constants = {.ShaderRegister = 0u, .RegisterSpace = 0u, .Num32BitValues = ROOT_CONSTANTS};
  parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[1].DescriptorTable = {.NumDescriptorRanges = 2u, .pDescriptorRanges = ranges};
  parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  D3D12_STATIC_SAMPLER_DESC linear_clamp = {};
  linear_clamp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  linear_clamp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  linear_clamp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  linear_clamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  linear_clamp.MipLODBias = 0.f;
  linear_clamp.MaxAnisotropy = 0u;
  linear_clamp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
  linear_clamp.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
  linear_clamp.MinLOD = 0.f;
  linear_clamp.MaxLOD = D3D12_FLOAT32_MAX;
  linear_clamp.ShaderRegister = 0u;
  linear_clamp.RegisterSpace = 0u;
  linear_clamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  const D3D12_ROOT_SIGNATURE_DESC signature = {.NumParameters = 2u,
                                               .pParameters = parameters,
                                               .NumStaticSamplers = 1u,
                                               .pStaticSamplers = &linear_clamp,
                                               .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE};
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  Microsoft::WRL::ComPtr<ID3DBlob> messages;
  if (const HRESULT result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &messages);
      FAILED(result)) {
    if (error) *error = "could not serialize the layer-scale root signature";
    nr::Logf(nr::LogLevel::ERR, "LayerScale D3D12SerializeRootSignature failed: {:#010x}{}",
             static_cast<uint32_t>(result),
             (messages ? std::string(": ") + static_cast<const char*>(messages->GetBufferPointer()) : std::string()));
    return false;
  }
  if (const HRESULT result =
          device->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature_));
      FAILED(result)) {
    if (error) *error = "could not create the layer-scale root signature";
    nr::Logf(nr::LogLevel::ERR, "LayerScale CreateRootSignature failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }

  const auto build_compute = [&](const void* bytecode, size_t length, Microsoft::WRL::ComPtr<ID3D12PipelineState>* pipeline,
                                 const char* name) {
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
        .pRootSignature = root_signature_.Get(),
        .CS = {.pShaderBytecode = bytecode, .BytecodeLength = length},
    };
    const HRESULT result = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(pipeline->GetAddressOf()));
    if (FAILED(result)) {
      if (error) *error = std::format("could not create the layer-scale {} pipeline", name);
      nr::Logf(nr::LogLevel::ERR, "LayerScale CreateComputePipelineState ({}) failed: {:#010x}", name,
               static_cast<uint32_t>(result));
    }
    return SUCCEEDED(result);
  };
  if (!build_compute(g_layer_down_cs, sizeof(g_layer_down_cs), &down_pipeline_, "downscale")
      || !build_compute(g_motion_cs, sizeof(g_motion_cs), &motion_pipeline_, "motion")
      || !build_compute(g_layer_moments_cs, sizeof(g_layer_moments_cs), &moments_pipeline_, "moments")
      || !build_compute(g_layer_solve_cs, sizeof(g_layer_solve_cs), &solve_pipeline_, "solve")
      || !build_compute(g_layer_steady_cs, sizeof(g_layer_steady_cs), &steady_pipeline_, "steady")
      || !build_compute(g_layer_compose_cs, sizeof(g_layer_compose_cs), &compose_pipeline_, "compose")) {
    return false;
  }

  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = RING_SLOTS * DESCRIPTORS_PER_SLOT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
      .NodeMask = 0u,
  };
  if (const HRESULT result = device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&shader_heap_)); FAILED(result)) {
    if (error) *error = "could not create the layer-scale descriptor heap";
    nr::Logf(nr::LogLevel::ERR, "LayerScale CreateDescriptorHeap failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  shader_heap_->SetName(L"CaLibra layer scale descriptors");
  descriptor_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return true;
}

bool LayerScale::SlotInRange(uint32_t slot, const char* pass) const {
  if (slot < RING_SLOTS && shader_heap_) return true;
  nr::Logf(nr::LogLevel::ERR, "LayerScale::{}: descriptor slot {} out of range ({})", pass, slot, RING_SLOTS);
  return false;
}

bool LayerScale::LayerInRange(uint32_t layer_index, const char* pass) const {
  if (layer_index < MAX_LATER_LAYERS) return true;
  nr::Logf(nr::LogLevel::ERR, "LayerScale::{}: layer index {} out of range ({})", pass, layer_index, MAX_LATER_LAYERS);
  return false;
}

bool LayerScale::RecordDownscale(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerDownscalePass& pass) {
  if (!SlotInRange(slot, "RecordDownscale") || !LayerInRange(pass.layer_index, "RecordDownscale")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + DOWN_TABLES_BASE + pass.layer_index * TABLE_SIZE;
  WriteTable(base, {{pass.source}, {pass.prev_input}}, {{pass.target}, {pass.prev_change, DXGI_FORMAT_R16_FLOAT}});
  const LayerScaleConstants constants = {.w = pass.target_size.width, .h = pass.target_size.height};
  DispatchCompute(list, down_pipeline_.Get(), shader::Bytes(constants), base, pass.target_size.width, pass.target_size.height);
  return true;
}

bool LayerScale::RecordMask(ID3D12GraphicsCommandList* list, uint32_t slot, ID3D12Resource* source,
                            ID3D12Resource* target, nr::Size size) {
  if (!SlotInRange(slot, "RecordMask")) return false;
  if (!mask_pipeline_) {
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
        .pRootSignature = root_signature_.Get(),
        .CS = {.pShaderBytecode = g_layer_mask_cs, .BytecodeLength = sizeof(g_layer_mask_cs)},
    };
    const HRESULT result = device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&mask_pipeline_));
    if (FAILED(result)) {
      nr::Logf(nr::LogLevel::ERR, "LayerScale CreateComputePipelineState (mask) failed: {:#010x}",
               static_cast<uint32_t>(result));
      return false;
    }
  }
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + MASK_TABLE;
  WriteTable(base, {{source}}, {{target}});
  const std::array constants{size.width, size.height};
  DispatchCompute(list, mask_pipeline_.Get(), shader::Bytes(constants), base, size.width, size.height);
  return true;
}

bool LayerScale::RecordMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const MotionPass& pass) {
  if (!SlotInRange(slot, "RecordMotion")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + MOTION_TABLE;
  WriteTable(base, {{}, {pass.source, pass.source_view_format}}, {{}, {pass.target, DXGI_FORMAT_R16G16_FLOAT}});
  const shader::MotionConstants constants = {
      .region_x = pass.region.x,
      .region_y = pass.region.y,
      .region_width = pass.region.width,
      .region_height = pass.region.height,
      .image_width = pass.image.width,
      .image_height = pass.image.height,
      .canvas_width = pass.canvas.width,
      .canvas_height = pass.canvas.height,
      .scale_x = pass.scale_x,
      .scale_y = pass.scale_y,
      .flip_y = (pass.flip_y ? 1u : 0u),
      .offset_x = pass.offset_x,
      .offset_y = pass.offset_y,
  };
  DispatchCompute(list, motion_pipeline_.Get(), shader::Bytes(constants), base, pass.canvas.width, pass.canvas.height);
  return true;
}

bool LayerScale::RecordMoments(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerMomentsPass& pass) {
  if (!SlotInRange(slot, "RecordMoments")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + MOMENTS_TABLE;
  WriteTable(base, {{pass.layer_in}, {pass.layer_out}, {pass.prev_change, DXGI_FORMAT_R16_FLOAT}},
             {{pass.moments[0], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[1], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[2], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[3], DXGI_FORMAT_R32G32B32A32_FLOAT}});
  const LayerScaleConstants constants = {.w = pass.coeff_size.width, .h = pass.coeff_size.height};
  DispatchCompute(list, moments_pipeline_.Get(), shader::Bytes(constants), base, pass.coeff_size.width, pass.coeff_size.height);
  return true;
}

bool LayerScale::RecordSolve(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerSolvePass& pass) {
  if (!SlotInRange(slot, "RecordSolve")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + SOLVE_TABLE;
  WriteTable(base,
             {{pass.moments[0], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[1], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[2], DXGI_FORMAT_R32G32B32A32_FLOAT},
              {pass.moments[3], DXGI_FORMAT_R32G32B32A32_FLOAT}},
             {{pass.coeff[0]}, {pass.coeff[1]}, {pass.coeff[2]}});
  const LayerScaleConstants constants = {
      .w = pass.coeff_size.width,
      .h = pass.coeff_size.height,
      .p0 = pass.reg_a,
      .p1 = pass.reg_g,
  };
  DispatchCompute(list, solve_pipeline_.Get(), shader::Bytes(constants), base, pass.coeff_size.width, pass.coeff_size.height);
  return true;
}

bool LayerScale::RecordSteady(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerSteadyPass& pass) {
  if (!SlotInRange(slot, "RecordSteady") || !LayerInRange(pass.layer_index, "RecordSteady")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + STEADY_TABLES_BASE + pass.layer_index * TABLE_SIZE;
  WriteTable(base,
             {{pass.current[0]},
              {pass.current[1]},
              {pass.current[2]},
              {pass.previous[0]},
              {pass.previous[1]},
              {pass.previous[2]},
              {pass.motion, DXGI_FORMAT_R16G16_FLOAT}},
             {{pass.output[0]}, {pass.output[1]}, {pass.output[2]}});
  const LayerScaleConstants constants = {
      .w = pass.coeff_size.width,
      .h = pass.coeff_size.height,
      .p0 = pass.keep,
      .p1 = pass.cap_luma,
      .p2 = pass.cap_chroma,
      .flags = (pass.invalidate_history ? 1u : 0u),
  };
  DispatchCompute(list, steady_pipeline_.Get(), shader::Bytes(constants), base, pass.coeff_size.width, pass.coeff_size.height);
  return true;
}

bool LayerScale::RecordCompose(ID3D12GraphicsCommandList* list, uint32_t slot, const LayerComposePass& pass) {
  if (!SlotInRange(slot, "RecordCompose") || !LayerInRange(pass.layer_index, "RecordCompose")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + COMPOSE_TABLES_BASE + pass.layer_index * TABLE_SIZE;
  WriteTable(base, {{pass.base}, {pass.coeff[0]}, {pass.coeff[1]}, {pass.coeff[2]}}, {{pass.target}});
  const LayerScaleConstants constants = {.w = pass.canvas.width, .h = pass.canvas.height};
  DispatchCompute(list, compose_pipeline_.Get(), shader::Bytes(constants), base, pass.canvas.width, pass.canvas.height);
  return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE LayerScale::CpuDescriptor(uint32_t index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE handle = shader_heap_->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<SIZE_T>(index) * descriptor_size_;
  return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE LayerScale::GpuDescriptor(uint32_t index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE handle = shader_heap_->GetGPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<UINT64>(index) * descriptor_size_;
  return handle;
}

void LayerScale::WriteShaderResource(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.Format = format;
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1u;
  device_->CreateShaderResourceView(resource, &view, CpuDescriptor(index));
}

void LayerScale::WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
  view.Format = format;
  view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  device_->CreateUnorderedAccessView(resource, nullptr, &view, CpuDescriptor(index));
}

void LayerScale::WriteTable(uint32_t base, std::initializer_list<View> shader_resources,
                            std::initializer_list<View> unordered) {
  uint32_t offset = 0u;
  for (const View& view : shader_resources) {
    WriteShaderResource(base + offset++, view.resource, view.format);
  }
  while (offset < SHADER_RESOURCES) {
    WriteShaderResource(base + offset++, nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
  }
  uint32_t uav = 0u;
  for (const View& view : unordered) {
    WriteUnorderedAccess(base + SHADER_RESOURCES + uav++, view.resource, view.format);
  }
  while (uav < UNORDERED_ACCESSES) {
    WriteUnorderedAccess(base + SHADER_RESOURCES + uav++, nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT);
  }
}

void LayerScale::DispatchCompute(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline,
                                 std::span<const std::byte> constants, uint32_t base, uint32_t width, uint32_t height) {
  ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(constants.size_bytes() / shader::WORD_BYTES),
                                     constants.data(), 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
  list->SetPipelineState(pipeline);
  list->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
}

}  // namespace calibra::color
