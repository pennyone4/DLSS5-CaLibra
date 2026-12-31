#include "color/color_pipeline.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <format>

#include "color/shader_constants.hpp"
#include "decode_cs.h"
#include "decode_ps.h"
#include "decode_texture_cs.h"
#include "decode_texture_ps.h"
#include "decode_vs.h"
#include "encode_cs.h"
#include "encode_shape_cs.h"
#include "faces_cs.h"
#include "look_adapt_blend_cs.h"
#include "look_adapt_classic_apply_cs.h"
#include "look_adapt_classic_decide_cs.h"
#include "look_adapt_classic_grid_cs.h"
#include "look_adapt_grid_cs.h"
#include "look_calm_apply_cs.h"
#include "look_calm_reduce_classic_cs.h"
#include "look_calm_reduce_cs.h"
#include "look_flow_classic_cs.h"
#include "look_flow_cs.h"
#include "look_protect_cs.h"
#include "look_pyramid_cs.h"
#include "look_shape_cs.h"
#include "look_shape_fast_cs.h"
#include "look_shape_hold_cs.h"
#include "look_shape_hold_full_cs.h"
#include "look_sunlit_cs.h"
#include "look_shape_noshadow_cs.h"
#include "look_shape_protect_cs.h"
#include "meter_cs.h"
#include "motion_cs.h"
#include "nr/log.hpp"
#include "resolve_cs.h"

namespace calibra::color {
namespace {
constexpr uint32_t ROOT_CONSTANTS = 32u;     // the root signature's; each pass sets only what its shader reads
constexpr uint32_t SHADER_RESOURCES = 5u;    // t0-t4
constexpr uint32_t UNORDERED_ACCESSES = 2u;  // u0, u1
constexpr uint32_t TABLE_SIZE = SHADER_RESOURCES + UNORDERED_ACCESSES;
// One table per pass kind in each slot, so the passes of one recording never overwrite each other's descriptors.
constexpr uint32_t ENCODE_TABLE = 0u * TABLE_SIZE;
constexpr uint32_t CHANGE_TABLE = 1u * TABLE_SIZE;
constexpr uint32_t DECODE_TABLE = 2u * TABLE_SIZE;
constexpr uint32_t MOTION_TABLE = 3u * TABLE_SIZE;
constexpr uint32_t METER_TABLE = 4u * TABLE_SIZE;
constexpr uint32_t PYRAMID_TABLE = 5u * TABLE_SIZE;
constexpr uint32_t PROTECT_FLOW_TABLE = 6u * TABLE_SIZE;  // keeps retired static stabilizer slot indices stable
// slot 7u reserved (formerly DETAIL_TABLE)
constexpr uint32_t SHAPE_TABLE = 8u * TABLE_SIZE;
constexpr uint32_t RESOLVE_TABLE = 9u * TABLE_SIZE;
constexpr uint32_t RESOLVE_SWAPPED_TABLE = 10u * TABLE_SIZE;
// Keep faces: pass 1's pyramid and combine, a later pass's (A -> B, or swapped B -> A), and Show the face mask.
constexpr uint32_t FACES_LEVEL_FIRST_TABLE = 11u * TABLE_SIZE;
constexpr uint32_t FACES_LEVEL_TABLE = 12u * TABLE_SIZE;
constexpr uint32_t FACES_LEVEL_SWAPPED_TABLE = 13u * TABLE_SIZE;
constexpr uint32_t FACES_COMBINE_FIRST_TABLE = 14u * TABLE_SIZE;
constexpr uint32_t FACES_COMBINE_TABLE = 15u * TABLE_SIZE;
constexpr uint32_t FACES_COMBINE_SWAPPED_TABLE = 16u * TABLE_SIZE;
constexpr uint32_t FACES_SHOW_TABLE = 17u * TABLE_SIZE;
// The despike of pass 1's difference, and of a later pass's (A -> B, or swapped B -> A).
constexpr uint32_t FACES_DESPIKE_FIRST_TABLE = 18u * TABLE_SIZE;
constexpr uint32_t FACES_DESPIKE_TABLE = 19u * TABLE_SIZE;
constexpr uint32_t FACES_DESPIKE_SWAPPED_TABLE = 20u * TABLE_SIZE;
constexpr uint32_t FLOW_TABLE = 21u * TABLE_SIZE;
constexpr uint32_t CALM_REDUCE_TABLE = 22u * TABLE_SIZE;
constexpr uint32_t CALM_APPLY_TABLE = 23u * TABLE_SIZE;
constexpr uint32_t DESCRIPTORS_PER_SLOT = 24u * TABLE_SIZE;
constexpr uint32_t ProtectTable(bool flow) { return flow ? PROTECT_FLOW_TABLE : FLOW_TABLE; }
static_assert(ProtectTable(true) == 6u * TABLE_SIZE && ProtectTable(true) != FLOW_TABLE);
static_assert(ProtectTable(false) == 21u * TABLE_SIZE && ProtectTable(false) != PROTECT_FLOW_TABLE);
constexpr uint32_t ADAPT_CLASSIC_GRID_TABLE = FACES_LEVEL_FIRST_TABLE;
constexpr uint32_t ADAPT_CLASSIC_DECIDE_TABLE = FACES_DESPIKE_FIRST_TABLE;
constexpr uint32_t ADAPT_CLASSIC_APPLY_TABLE = FACES_COMBINE_FIRST_TABLE;
static_assert(ADAPT_CLASSIC_GRID_TABLE != ADAPT_CLASSIC_DECIDE_TABLE &&
              ADAPT_CLASSIC_GRID_TABLE != ADAPT_CLASSIC_APPLY_TABLE &&
              ADAPT_CLASSIC_DECIDE_TABLE != ADAPT_CLASSIC_APPLY_TABLE);

// faces_cs.hlsl's constants. A level dispatch's `first` matters at level 1 only.
shader::FacesConstants FacesConstants(nr::Size size, uint32_t levels, uint32_t mode, uint32_t level, uint32_t flags,
                                        const look::FacesParameters& parameters) {
  return {
      .width = size.width, .height = size.height, .levels = levels,
      .mode = mode, .level = level, .flags = flags,
      .low_level = parameters.low_level, .mask_level = parameters.mask_level, .edge_level = parameters.edge_level,
      .dead_zone = parameters.dead_zone, .full_weight = parameters.full_weight, .coverage_gain = parameters.coverage_gain,
      .density = parameters.density, .speck_radius = parameters.speck_radius, .fill_level = parameters.fill_level,
      .fill_tolerance = parameters.fill_tolerance,
  };
}

// shaders/encode_cs.hlsl's constants; `change_mode` selects its change-field pass, `second_output` its u1 write.
shader::EncodeConstants EncodeConstants(const EncodePass& pass, uint32_t change_mode, bool second_output) {
  const bool whole = (pass.region.width == 0u || pass.region.height == 0u);
  const bool unpadded = pass.canvas.Empty();
  return {
      .encoding = static_cast<uint32_t>(pass.encoding), .width = pass.width, .height = pass.height,
      .input_scale = pass.input_scale, .second_output = (second_output ? 1u : 0u), .has_exposure = (pass.exposure != nullptr ? 1u : 0u),
      .exposure_factor = pass.exposure_factor, .source_x = (whole ? 0u : pass.region.x), .source_y = (whole ? 0u : pass.region.y),
      .source_width = (whole ? pass.width : pass.region.width), .source_height = (whole ? pass.height : pass.region.height), .canvas_width = (unpadded ? pass.width : pass.canvas.width),
      .canvas_height = (unpadded ? pass.height : pass.canvas.height), .change_mode = change_mode, .options = pass.options,
      .reserved0 = 0u,
  };
}

// The stabiliser's motion SRV: a null view still needs a real format.
DXGI_FORMAT MotionViewOf(const StabilizeMotion& motion) {
  return (motion.vectors.resource != nullptr ? motion.view_format : DXGI_FORMAT_R16G16_FLOAT);
}

void UavBarriers(ID3D12GraphicsCommandList* list, std::initializer_list<ID3D12Resource*> resources) {
  std::array<D3D12_RESOURCE_BARRIER, 2> barriers = {};
  uint32_t count = 0u;
  for (ID3D12Resource* const resource : resources) {
    barriers[count] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE};
    barriers[count].UAV = {.pResource = resource};
    ++count;
  }
  list->ResourceBarrier(count, barriers.data());
}

}  // namespace

ColorPipeline::~ColorPipeline() {
  if (compute_decode_clarity_pipeline_.worker.joinable()) {
    compute_decode_clarity_pipeline_.worker.join();
  }
  for (auto& [format, slot] : decode_clarity_pipelines_) {
    static_cast<void>(format);
    if (slot != nullptr && slot->worker.joinable()) {
      slot->worker.join();
    }
  }
}

bool ColorPipeline::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  const D3D12_DESCRIPTOR_RANGE ranges[] = {
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = SHADER_RESOURCES, .BaseShaderRegister = 0u,
       .RegisterSpace = 0u, .OffsetInDescriptorsFromTableStart = 0u},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = UNORDERED_ACCESSES, .BaseShaderRegister = 0u,
       .RegisterSpace = 0u, .OffsetInDescriptorsFromTableStart = SHADER_RESOURCES},
  };
  D3D12_ROOT_PARAMETER parameters[2] = {};
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[0].Constants = {.ShaderRegister = 0u, .RegisterSpace = 0u, .Num32BitValues = ROOT_CONSTANTS};
  parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[1].DescriptorTable = {.NumDescriptorRanges = 2u, .pDescriptorRanges = ranges};
  parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  const D3D12_ROOT_SIGNATURE_DESC signature = {.NumParameters = 2u, .pParameters = parameters, .NumStaticSamplers = 0u,
                                               .pStaticSamplers = nullptr, .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE};
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  Microsoft::WRL::ComPtr<ID3DBlob> messages;
  if (const HRESULT result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &messages);
      FAILED(result)) {
    *error = "could not serialize the colour root signature";
    nr::Logf(nr::LogLevel::ERR, "D3D12SerializeRootSignature failed: {:#010x}{}", static_cast<uint32_t>(result),
             (messages ? std::string(": ") + static_cast<const char*>(messages->GetBufferPointer()) : std::string()));
    return false;
  }
  if (const HRESULT result =
          device->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature_));
      FAILED(result)) {
    *error = "could not create the colour root signature";
    nr::Logf(nr::LogLevel::ERR, "CreateRootSignature failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC encode = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_encode_cs, .BytecodeLength = sizeof(g_encode_cs)},
  };
  if (const HRESULT result = device->CreateComputePipelineState(&encode, IID_PPV_ARGS(&encode_pipeline_));
      FAILED(result)) {
    *error = "could not create the encode pipeline";
    nr::Logf(nr::LogLevel::ERR, "CreateComputePipelineState (encode) failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC compute_decode = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_decode_cs, .BytecodeLength = sizeof(g_decode_cs)},
  };
  if (const HRESULT result = device->CreateComputePipelineState(&compute_decode, IID_PPV_ARGS(&compute_decode_pipeline_));
      FAILED(result)) {
    *error = "could not create the compute decode pipeline";
    nr::Logf(nr::LogLevel::ERR, "CreateComputePipelineState (decode) failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC motion = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_motion_cs, .BytecodeLength = sizeof(g_motion_cs)},
  };
  if (const HRESULT result = device->CreateComputePipelineState(&motion, IID_PPV_ARGS(&motion_pipeline_)); FAILED(result)) {
    *error = "could not create the motion-vector copy pipeline";
    nr::Logf(nr::LogLevel::ERR, "CreateComputePipelineState (motion) failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  // The look, meter and resolve pipelines.
  const auto build_compute = [&](const void* bytecode, size_t length, Microsoft::WRL::ComPtr<ID3D12PipelineState>* pipeline,
                                 const char* name) {
    const D3D12_COMPUTE_PIPELINE_STATE_DESC description = {
        .pRootSignature = root_signature_.Get(),
        .CS = {.pShaderBytecode = bytecode, .BytecodeLength = length},
    };
    const HRESULT result = device->CreateComputePipelineState(&description, IID_PPV_ARGS(pipeline->GetAddressOf()));
    if (FAILED(result)) {
      *error = std::format("could not create the {} pipeline", name);
      nr::Logf(nr::LogLevel::ERR, "CreateComputePipelineState ({}) failed: {:#010x}", name, static_cast<uint32_t>(result));
    }
    return SUCCEEDED(result);
  };
  if (!build_compute(g_encode_shape_cs, sizeof(g_encode_shape_cs), &encode_shape_pipeline_, "encode shape")
      || !build_compute(g_meter_cs, sizeof(g_meter_cs), &meter_pipeline_, "meter")
      || !build_compute(g_look_pyramid_cs, sizeof(g_look_pyramid_cs), &pyramid_pipeline_, "look pyramid")
      || !build_compute(g_look_protect_cs, sizeof(g_look_protect_cs), &protect_pipeline_, "look protect")
      || !build_compute(g_look_shape_cs, sizeof(g_look_shape_cs), &shape_pipeline_, "look shape")
      || !build_compute(g_look_shape_fast_cs, sizeof(g_look_shape_fast_cs), &shape_fast_pipeline_, "look shape fast")
      || !build_compute(g_look_shape_protect_cs, sizeof(g_look_shape_protect_cs), &shape_protect_pipeline_, "look shape protect")
      || !build_compute(g_look_shape_hold_cs, sizeof(g_look_shape_hold_cs), &shape_hold_pipeline_, "look shape hold")
      || !build_compute(g_resolve_cs, sizeof(g_resolve_cs), &resolve_pipeline_, "resolve")) {
    return false;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC hold_full = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_look_shape_hold_full_cs, .BytecodeLength = sizeof(g_look_shape_hold_full_cs)}};
  if (const HRESULT result = device->CreateComputePipelineState(&hold_full, IID_PPV_ARGS(&shape_hold_full_pipeline_)); FAILED(result)) {
    shape_hold_full_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Style B shadows keep the previous shadow hold: its pipeline could not be built ({:#010x})", static_cast<uint32_t>(result));
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC sunlit = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_look_sunlit_cs, .BytecodeLength = sizeof(g_look_sunlit_cs)}};
  if (const HRESULT result = device->CreateComputePipelineState(&sunlit, IID_PPV_ARGS(&sunlit_pipeline_)); FAILED(result)) {
    sunlit_pipeline_.Reset();
    shape_hold_full_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Style B shadows keep the previous shadow hold: the sunlit ground check could not be built ({:#010x})", static_cast<uint32_t>(result));
  }
  // If flow is unavailable, the recorder keeps the shaped change.
  const D3D12_COMPUTE_PIPELINE_STATE_DESC flow = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_look_flow_cs, .BytecodeLength = sizeof(g_look_flow_cs)}};
  if (const HRESULT result = device->CreateComputePipelineState(&flow, IID_PPV_ARGS(&flow_pipeline_)); FAILED(result)) {
    flow_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Dynamic stability is unavailable on this device: its pipeline could not be built ({:#010x})", static_cast<uint32_t>(result));
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC calm_reduce = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_look_calm_reduce_cs, .BytecodeLength = sizeof(g_look_calm_reduce_cs)}};
  const D3D12_COMPUTE_PIPELINE_STATE_DESC calm_apply = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_look_calm_apply_cs, .BytecodeLength = sizeof(g_look_calm_apply_cs)}};
  HRESULT calm = device->CreateComputePipelineState(&calm_reduce, IID_PPV_ARGS(&calm_reduce_pipeline_));
  if (SUCCEEDED(calm)) calm = device->CreateComputePipelineState(&calm_apply, IID_PPV_ARGS(&calm_apply_pipeline_));
  if (FAILED(calm)) {
    calm_reduce_pipeline_.Reset();
    calm_apply_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Style C block calm is unavailable on this device: its pipeline could not be built ({:#010x})", static_cast<uint32_t>(calm));
  }
  // Keep faces is optional. Without its pipeline NR still runs and FacesReady reports it unavailable.
  const D3D12_COMPUTE_PIPELINE_STATE_DESC faces = {.pRootSignature = root_signature_.Get(), .CS = {.pShaderBytecode = g_faces_cs, .BytecodeLength = sizeof(g_faces_cs)}};
  if (const HRESULT result = device->CreateComputePipelineState(&faces, IID_PPV_ARGS(&faces_pipeline_)); FAILED(result)) {
    faces_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Keep faces is unavailable on this device: its pipeline could not be built ({:#010x})", static_cast<uint32_t>(result));
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
  uav_loads_ = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
               && options.TypedUAVLoadAdditionalFormats != FALSE;
  if (!uav_loads_) {
    nr::Log(nr::LogLevel::WARN, "this GPU has no typed UAV loads: Shape result, Metered exposure, pass strengths and Keep faces are unavailable");
  }
  const D3D12_DESCRIPTOR_HEAP_DESC shader_heap = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                  .NumDescriptors = RING_SLOTS * DESCRIPTORS_PER_SLOT,
                                                  .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, .NodeMask = 0u};
  const D3D12_DESCRIPTOR_HEAP_DESC target_heap = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1u,
                                                  .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, .NodeMask = 0u};
  if (const HRESULT result = device->CreateDescriptorHeap(&shader_heap, IID_PPV_ARGS(&shader_heap_)); FAILED(result)) {
    *error = "could not create the colour shader descriptor heap";
    nr::Logf(nr::LogLevel::ERR, "CreateDescriptorHeap (shader) failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  shader_heap_->SetName(L"CaLibra colour descriptors");  // DRED names
  if (const HRESULT result = device->CreateDescriptorHeap(&target_heap, IID_PPV_ARGS(&target_heap_)); FAILED(result)) {
    *error = "could not create the colour target descriptor heap";
    nr::Logf(nr::LogLevel::ERR, "CreateDescriptorHeap (target) failed: {:#010x}", static_cast<uint32_t>(result));
    return false;
  }
  descriptor_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  // Every target format up front: no driver compile in the present path, and nothing allocated after the
  // end-to-end test's VRAM baseline except NR itself.
  const auto build_decode = [this](DXGI_FORMAT format) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
    description.pRootSignature = root_signature_.Get();
    description.VS = {.pShaderBytecode = g_decode_vs, .BytecodeLength = sizeof(g_decode_vs)};
    description.PS = {.pShaderBytecode = g_decode_ps, .BytecodeLength = sizeof(g_decode_ps)};
    description.BlendState.RenderTarget[0] = {
        .BlendEnable = FALSE, .LogicOpEnable = FALSE,
        .SrcBlend = D3D12_BLEND_ONE, .DestBlend = D3D12_BLEND_ZERO, .BlendOp = D3D12_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = D3D12_BLEND_ZERO, .BlendOpAlpha = D3D12_BLEND_OP_ADD,
        .LogicOp = D3D12_LOGIC_OP_NOOP, .RenderTargetWriteMask = static_cast<UINT8>(D3D12_COLOR_WRITE_ENABLE_ALL)};
    description.SampleMask = UINT_MAX;
    description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    description.RasterizerState.DepthClipEnable = TRUE;
    description.DepthStencilState.DepthEnable = FALSE;
    description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    description.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    description.NumRenderTargets = 1u;
    description.RTVFormats[0] = format;
    description.SampleDesc = {.Count = 1u, .Quality = 0u};
    auto& pipeline = decode_pipelines_[format];
    if (const HRESULT result = device_->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&pipeline)); FAILED(result)) {
      nr::Logf(nr::LogLevel::ERR, "could not create the decode pipeline for DXGI format {}: {:#010x}",
               static_cast<int>(format), static_cast<uint32_t>(result));
    }
  };
  for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
                                   DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R10G10B10A2_UNORM,
                                   DXGI_FORMAT_R16G16B16A16_FLOAT}) {
    build_decode(format);
  }
  return true;
}

ColorPipeline::View ColorPipeline::ExposureView(ID3D12Resource* exposure) {
  if (exposure == nullptr) return {nullptr, DXGI_FORMAT_R32_FLOAT};
  const DXGI_FORMAT native = exposure->GetDesc().Format;
  switch (native) {
    case DXGI_FORMAT_R32_TYPELESS:       return {exposure, DXGI_FORMAT_R32_FLOAT};
    case DXGI_FORMAT_R16_TYPELESS:       return {exposure, DXGI_FORMAT_R16_FLOAT};
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return {exposure, native};
    default:                             return {nullptr, DXGI_FORMAT_R32_FLOAT};  // a null view reads 0, which GameExposure replaces with 1
  }
}

void ColorPipeline::WriteTable(uint32_t base, std::initializer_list<View> shader_resources, std::initializer_list<View> unordered) {
  std::array<View, SHADER_RESOURCES> resources = {};
  std::ranges::copy(shader_resources, resources.begin());
  for (uint32_t index = 0u; index < SHADER_RESOURCES; ++index) {
    WriteShaderResource(base + index, resources[index].resource, resources[index].format);
  }
  std::array<View, UNORDERED_ACCESSES> accesses = {};
  std::ranges::copy(unordered, accesses.begin());
  for (uint32_t index = 0u; index < UNORDERED_ACCESSES; ++index) {
    WriteUnorderedAccess(base + SHADER_RESOURCES + index, accesses[index].resource, accesses[index].format);
  }
}

bool ColorPipeline::SlotInRange(uint32_t slot, const char* pass) const {
  if (slot < RING_SLOTS) return true;
  nr::Logf(nr::LogLevel::ERR, "{}: slot {} is out of range (RING_SLOTS = {})", pass, slot, RING_SLOTS);
  return false;
}

void ColorPipeline::DispatchCompute(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline,
                                    std::span<const std::byte> constants, uint32_t base, uint32_t width, uint32_t height) {
  ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(constants.size_bytes() / shader::WORD_BYTES), constants.data(), 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
  list->SetPipelineState(pipeline);
  list->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
}

bool ColorPipeline::RecordEncode(ID3D12GraphicsCommandList* list, uint32_t slot, const EncodePass& pass) {
  if (!SlotInRange(slot, "RecordEncode")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + ENCODE_TABLE;
  WriteTable(base, {{pass.source, pass.source_view_format}, {}, ExposureView(pass.exposure)},
             {{pass.model}, {pass.motion, DXGI_FORMAT_R16G16_FLOAT}});
  DispatchCompute(list, encode_pipeline_.Get(), shader::Bytes(EncodeConstants(pass, shader::ENCODE_INPUT, pass.motion != nullptr)), base,
                  (pass.canvas.Empty() ? pass.width : pass.canvas.width), (pass.canvas.Empty() ? pass.height : pass.canvas.height));
  return true;
}

bool ColorPipeline::RecordChange(ID3D12GraphicsCommandList* list, uint32_t slot, const ChangePass& pass) {
  if (!SlotInRange(slot, "RecordChange")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + CHANGE_TABLE;
  WriteTable(base, {{pass.encode.source, pass.encode.source_view_format}, {pass.nr_output}, ExposureView(pass.encode.exposure), {pass.model_input}},
             {{pass.change}, {pass.basis, DXGI_FORMAT_R16G16_FLOAT}});
  DispatchCompute(list, encode_pipeline_.Get(), shader::Bytes(EncodeConstants(pass.encode, (pass.model_input != nullptr ? shader::CHANGE_PRESERVED : shader::CHANGE_RECOMPUTED), pass.basis != nullptr)), base, pass.encode.width,
                  pass.encode.height);
  return true;
}

bool ColorPipeline::RecordChangeShaped(ID3D12GraphicsCommandList* list, uint32_t slot, const ChangeShapePass& pass) {
  if (!SlotInRange(slot, "RecordChangeShaped")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + CHANGE_TABLE;
  const ChangePass& ch = pass.change;
  WriteTable(base, {{ch.encode.source, ch.encode.source_view_format}, {ch.nr_output}, ExposureView(ch.encode.exposure), {ch.model_input}},
             {{ch.change}, {nullptr, DXGI_FORMAT_R16G16_FLOAT}});
  const look::ShapeSettings& s = pass.settings;
  const shader::EncodeShapeConstants constants = {
      .encode = EncodeConstants(ch.encode, (ch.model_input != nullptr ? shader::CHANGE_PRESERVED : shader::CHANGE_RECOMPUTED), false),
      .tone = s.tone, .detail = s.detail, .halo = s.halo,
      .brighten = s.brighten, .darken = s.darken, .color = s.color,
      .hue = s.hue, .shadows = s.shadows, .midtones = s.midtones,
      .highlights = s.highlights, .edit_strength = s.edit_strength, .max_brighten = s.max_brighten,
      .max_darken = s.max_darken, .max_color = s.max_color,
      .shape_flags = shader::CHANGE_SHAPE_FLAG_ENABLE,
  };
  DispatchCompute(list, encode_shape_pipeline_.Get(), shader::Bytes(constants), base, ch.encode.width, ch.encode.height);
  return true;
}

bool ColorPipeline::RecordMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const MotionPass& pass) {
  if (!SlotInRange(slot, "RecordMotion")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + MOTION_TABLE;
  WriteTable(base, {{}, {pass.source, pass.source_view_format}, ExposureView(nullptr)}, {{}, {pass.target, DXGI_FORMAT_R16G16_FLOAT}});
  const shader::MotionConstants constants = {
      .region_x = pass.region.x, .region_y = pass.region.y, .region_width = pass.region.width,
      .region_height = pass.region.height, .image_width = pass.image.width, .image_height = pass.image.height,
      .canvas_width = pass.canvas.width, .canvas_height = pass.canvas.height, .scale_x = pass.scale_x,
      .scale_y = pass.scale_y, .flip_y = (pass.flip_y ? 1u : 0u), .offset_x = pass.offset_x,
      .offset_y = pass.offset_y, .reserved3 = 0u, .reserved4 = 0u,
      .reserved5 = 0u,
  };
  DispatchCompute(list, motion_pipeline_.Get(), shader::Bytes(constants), base, pass.canvas.width, pass.canvas.height);
  return true;
}

ID3D12PipelineState* ColorPipeline::ComputeDecodeClarityPipeline() {
  const auto current = compute_decode_clarity_pipeline_.state.load(std::memory_order_acquire);
  if (current == AsyncPipeline::State::READY) return compute_decode_clarity_pipeline_.pipeline.Get();
  if (current != AsyncPipeline::State::UNSTARTED || device_ == nullptr || root_signature_ == nullptr) return nullptr;
  compute_decode_clarity_pipeline_.state.store(AsyncPipeline::State::BUILDING, std::memory_order_relaxed);
  try {
    compute_decode_clarity_pipeline_.worker = std::thread(
        [device = device_, root = root_signature_, slot = &compute_decode_clarity_pipeline_,
         force_fail = force_clarity_decode_fail_]() {
          const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
              .pRootSignature = root.Get(),
              .CS = {.pShaderBytecode = g_decode_texture_cs, .BytecodeLength = sizeof(g_decode_texture_cs)},
          };
          Microsoft::WRL::ComPtr<ID3D12PipelineState> built;
          const HRESULT result = (force_fail ? E_FAIL : device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&built)));
          if (FAILED(result)) {
            nr::Logf(nr::LogLevel::WARN,
                     "Clarity compute decode fell back to default: its pipeline could not be built ({:#010x})",
                     static_cast<uint32_t>(result));
            slot->state.store(AsyncPipeline::State::FAILED, std::memory_order_release);
            return;
          }
          slot->pipeline = std::move(built);
          slot->state.store(AsyncPipeline::State::READY, std::memory_order_release);
        });
  } catch (...) {
    nr::Log(nr::LogLevel::WARN, "Clarity compute decode fell back to default: background build thread could not start");
    compute_decode_clarity_pipeline_.state.store(AsyncPipeline::State::FAILED, std::memory_order_release);
  }
  return nullptr;
}

ID3D12PipelineState* ColorPipeline::DecodeClarityPipeline(DXGI_FORMAT format) {
  auto& entry = decode_clarity_pipelines_[format];
  if (entry == nullptr) {
    entry = std::make_unique<AsyncPipeline>();
  }
  const auto current = entry->state.load(std::memory_order_acquire);
  if (current == AsyncPipeline::State::READY) return entry->pipeline.Get();
  if (current != AsyncPipeline::State::UNSTARTED || device_ == nullptr || root_signature_ == nullptr) return nullptr;
  entry->state.store(AsyncPipeline::State::BUILDING, std::memory_order_relaxed);
  try {
    entry->worker = std::thread(
        [device = device_, root = root_signature_, slot = entry.get(), format,
         force_fail = force_clarity_decode_fail_]() {
          D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
          description.pRootSignature = root.Get();
          description.VS = {.pShaderBytecode = g_decode_vs, .BytecodeLength = sizeof(g_decode_vs)};
          description.PS = {.pShaderBytecode = g_decode_texture_ps, .BytecodeLength = sizeof(g_decode_texture_ps)};
          description.BlendState.RenderTarget[0] = {
              .BlendEnable = FALSE, .LogicOpEnable = FALSE,
              .SrcBlend = D3D12_BLEND_ONE, .DestBlend = D3D12_BLEND_ZERO, .BlendOp = D3D12_BLEND_OP_ADD,
              .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = D3D12_BLEND_ZERO, .BlendOpAlpha = D3D12_BLEND_OP_ADD,
              .LogicOp = D3D12_LOGIC_OP_NOOP, .RenderTargetWriteMask = static_cast<UINT8>(D3D12_COLOR_WRITE_ENABLE_ALL)};
          description.SampleMask = UINT_MAX;
          description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
          description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
          description.RasterizerState.DepthClipEnable = TRUE;
          description.DepthStencilState.DepthEnable = FALSE;
          description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
          description.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
          description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
          description.NumRenderTargets = 1u;
          description.RTVFormats[0] = format;
          description.SampleDesc = {.Count = 1u, .Quality = 0u};
          Microsoft::WRL::ComPtr<ID3D12PipelineState> built;
          const HRESULT result = (force_fail ? E_FAIL : device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&built)));
          if (FAILED(result)) {
            nr::Logf(nr::LogLevel::WARN,
                     "Clarity decode for DXGI format {} fell back to default: its pipeline could not be built ({:#010x})",
                     static_cast<int>(format), static_cast<uint32_t>(result));
            slot->state.store(AsyncPipeline::State::FAILED, std::memory_order_release);
            return;
          }
          slot->pipeline = std::move(built);
          slot->state.store(AsyncPipeline::State::READY, std::memory_order_release);
        });
  } catch (...) {
    nr::Logf(nr::LogLevel::WARN,
             "Clarity decode for DXGI format {} fell back to default: background build thread could not start",
             static_cast<int>(format));
    entry->state.store(AsyncPipeline::State::FAILED, std::memory_order_release);
  }
  return nullptr;
}

bool ColorPipeline::RecordDecode(ID3D12GraphicsCommandList* list, uint32_t slot, const DecodePass& pass) {
  if (!SlotInRange(slot, "RecordDecode")) return false;
  const auto found = decode_pipelines_.find(pass.target_view_format);
  if (found == decode_pipelines_.end() || !found->second) return false;
  ID3D12PipelineState* pipeline = found->second.Get();
  ID3D12PipelineState* const clarity_pipeline =
      (pass.clarity > 0.f ? DecodeClarityPipeline(pass.target_view_format) : nullptr);
  const bool use_clarity = (clarity_pipeline != nullptr);
  if (use_clarity) {
    pipeline = clarity_pipeline;
    auto& slot_entry = decode_clarity_pipelines_[pass.target_view_format];
    if (slot_entry && !slot_entry->active_logged) {
      slot_entry->active_logged = true;
      nr::Logf(nr::LogLevel::INFO, "Clarity: graphics decode pipeline active for DXGI format {} ({}%)",
               static_cast<int>(pass.target_view_format), static_cast<uint32_t>(std::lround(pass.clarity * 100.f)));
    }
  }

  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + DECODE_TABLE;
  WriteTable(base, {{pass.source, pass.source_view_format}, {pass.nr_output}, ExposureView(pass.exposure),
                    {pass.mask, pass.mask_view_format}},
             {});
  D3D12_RENDER_TARGET_VIEW_DESC target_view = {};
  target_view.Format = pass.target_view_format;
  target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
  // RTV descriptors are read when OMSetRenderTargets records, so one slot serves every frame.
  const D3D12_CPU_DESCRIPTOR_HANDLE target_handle = target_heap_->GetCPUDescriptorHandleForHeapStart();
  device_->CreateRenderTargetView(pass.target, &target_view, target_handle);
  const shader::DecodeConstants constants = {
      .encoding = static_cast<uint32_t>(pass.encoding), .target_srgb = (pass.target_view_srgb ? 1u : 0u), .input_scale = pass.input_scale,
      .transfer_strength = pass.transfer_strength, .color_strength = pass.color_strength, .has_exposure = (pass.exposure != nullptr ? 1u : 0u),
      .exposure_factor = pass.exposure_factor, .origin_x = 0u, .origin_y = 0u,
      .width = pass.width, .height = pass.height, .upsampling = (pass.upsampling ? static_cast<uint32_t>(*pass.upsampling) + 1u : 0u),
      .source_x = 0u, .source_y = 0u, .options = pass.options | (pass.mask != nullptr ? shader_options::MASK : 0u),
      .chroma_clamp = pass.chroma_clamp,
  };
  const D3D12_VIEWPORT viewport = {.TopLeftX = 0.f, .TopLeftY = 0.f, .Width = static_cast<float>(pass.width),
                                   .Height = static_cast<float>(pass.height), .MinDepth = 0.f, .MaxDepth = 1.f};
  const D3D12_RECT scissor = {.left = 0, .top = 0, .right = static_cast<LONG>(pass.width), .bottom = static_cast<LONG>(pass.height)};
  ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetGraphicsRootSignature(root_signature_.Get());
  if (use_clarity) {
    const shader::DecodeTextureConstants clarity_constants = {.decode = constants, .clarity = pass.clarity};
    list->SetGraphicsRoot32BitConstants(0u, static_cast<UINT>(sizeof(clarity_constants) / shader::WORD_BYTES), &clarity_constants, 0u);
  } else {
    list->SetGraphicsRoot32BitConstants(0u, static_cast<UINT>(sizeof(constants) / shader::WORD_BYTES), &constants, 0u);
  }
  list->SetGraphicsRootDescriptorTable(1u, GpuDescriptor(base));
  list->SetPipelineState(pipeline);
  list->OMSetRenderTargets(1u, &target_handle, FALSE, nullptr);
  list->RSSetViewports(1u, &viewport);
  list->RSSetScissorRects(1u, &scissor);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3u, 1u, 0u, 0u);
  return true;
}

bool ColorPipeline::RecordComputeDecode(ID3D12GraphicsCommandList* list, uint32_t slot, const ComputeDecodePass& pass) {
  if (!SlotInRange(slot, "RecordComputeDecode")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + DECODE_TABLE;
  WriteTable(base, {{pass.source, pass.source_view_format}, {pass.nr_output}, ExposureView(pass.exposure),
                    {pass.mask, pass.mask_view_format}},
             {{pass.target, pass.target_uav_format}});
  const shader::DecodeConstants constants = {
      .encoding = static_cast<uint32_t>(pass.encoding), .target_srgb = 0u, .input_scale = pass.input_scale,
      .transfer_strength = pass.transfer_strength, .color_strength = pass.color_strength, .has_exposure = (pass.exposure != nullptr ? 1u : 0u),
      .exposure_factor = pass.exposure_factor, .origin_x = pass.origin_x, .origin_y = pass.origin_y,
      .width = pass.width, .height = pass.height, .upsampling = (pass.upsampling ? static_cast<uint32_t>(*pass.upsampling) + 1u : 0u),
      .source_x = pass.source_x, .source_y = pass.source_y, .options = pass.options | (pass.mask != nullptr ? shader_options::MASK : 0u),
      .chroma_clamp = pass.chroma_clamp,
  };
  if (pass.clarity > 0.f) {
    if (ID3D12PipelineState* const clarity_pipeline = ComputeDecodeClarityPipeline(); clarity_pipeline != nullptr) {
      if (!compute_decode_clarity_pipeline_.active_logged) {
        compute_decode_clarity_pipeline_.active_logged = true;
        nr::Logf(nr::LogLevel::INFO, "Clarity: compute decode pipeline active ({}%)",
                 static_cast<uint32_t>(std::lround(pass.clarity * 100.f)));
      }
      const shader::DecodeTextureConstants clarity_constants = {.decode = constants, .clarity = pass.clarity};
      DispatchCompute(list, clarity_pipeline, shader::Bytes(clarity_constants), base, pass.width, pass.height);
      return true;
    }
  }
  DispatchCompute(list, compute_decode_pipeline_.Get(), shader::Bytes(constants), base, pass.width, pass.height);
  return true;
}

bool ColorPipeline::RecordMeter(ID3D12GraphicsCommandList* list, uint32_t slot, const MeterPass& pass) {
  if (!SlotInRange(slot, "RecordMeter")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + METER_TABLE;
  // t2 is the game's exposure, as the encode binds it (a null view reads 0, which GameExposure replaces with 1).
  WriteTable(base, {{pass.source, pass.source_view_format}, {}, ExposureView(pass.probe ? pass.game_exposure : nullptr)},
             {{pass.state, DXGI_FORMAT_R32G32B32A32_FLOAT}});
  const shader::MeterConstants constants = {
      .encoding = static_cast<uint32_t>(pass.encoding), .primaries = pass.primaries, .input_scale = pass.input_scale,
      .source_x = pass.region.x, .source_y = pass.region.y, .source_width = pass.region.width,
      .source_height = pass.region.height, .snap = (pass.snap ? 1u : 0u), .smooth = (pass.smooth ? 1u : 0u),
      .brighter_rate = pass.brighter_rate, .darker_rate = pass.darker_rate, .frame_seconds = pass.frame_seconds,
      .probe = (pass.probe ? 1u : 0u), .has_game_texture = (pass.probe && pass.game_exposure != nullptr ? 1u : 0u), .game_factor = pass.game_exposure_factor,
      .game_weight = pass.probe ? pass.game_weight : 0.f, .jump_follow_stops = pass.jump_follow_stops,
  };
  DispatchCompute(list, meter_pipeline_.Get(), shader::Bytes(constants), base, 1u, 1u);  // one group of 256 threads
  return true;
}

bool ColorPipeline::RecordPyramid(ID3D12GraphicsCommandList* list, uint32_t slot, const PyramidPass& pass) {
  if (!SlotInRange(slot, "RecordPyramid")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + PYRAMID_TABLE;
  WriteTable(base, {{pass.change}, {(pass.sunlit ? pass.basis : nullptr), DXGI_FORMAT_R16G16_FLOAT}},
             {{pass.gauss}, {(pass.write_peaks ? pass.peaks : nullptr), DXGI_FORMAT_R16_FLOAT}});
  const uint32_t flags = (pass.write_peaks ? 0u : shader::PYRAMID_FLAG_NO_PEAKS);
  const bool sunlit = (pass.sunlit && pass.basis != nullptr && sunlit_pipeline_ != nullptr && pass.atlas.levels >= 6u);
  const auto dispatch_sunlit = [&](uint32_t sunlit_flags, uint32_t groups) {
    const shader::SunlitConstants constants = {
        .image_width = pass.atlas.image.width, .image_height = pass.atlas.image.height, .levels = pass.atlas.levels,
        .flags = sunlit_flags, .frame_seconds = pass.frame_seconds,
        .lift_scale = look::SunlitLiftScale(pass.sunlit_layers, pass.sunlit_classic, pass.atlas, pass.sunlit_cut || pass.sunlit_reset),
        .edge_level = look::SunlitEdgeLevel(pass.atlas),
    };
    DispatchCompute(list, sunlit_pipeline_.Get(), shader::Bytes(constants), base, groups * 8u, 1u);
  };
  for (uint32_t level = 1u; level <= pass.atlas.levels; ++level) {
    if (level > 1u) {
      if (pass.write_peaks) {
        UavBarriers(list, {pass.gauss, pass.peaks});  // level reads level - 1
      } else {
        UavBarriers(list, {pass.gauss});
      }
    }
    const nr::Size size = look::LevelSize(pass.atlas.image, level);
    const shader::PyramidConstants constants = {
        .image_width = pass.atlas.image.width, .image_height = pass.atlas.image.height, .level = level,
        .reserved0 = flags,
    };
    DispatchCompute(list, pyramid_pipeline_.Get(), shader::Bytes(constants), base, size.width, size.height);
    if (sunlit && level + 4u == pass.atlas.levels) dispatch_sunlit(CALIBRA_SUNLIT_FLAG_EDGES, CALIBRA_SUNLIT_COLUMNS);
  }
  if (sunlit) {
    UavBarriers(list, {pass.gauss});
    dispatch_sunlit((pass.sunlit_reset ? CALIBRA_SUNLIT_FLAG_RESET : 0u) | (pass.sunlit_cut ? CALIBRA_SUNLIT_FLAG_CUT : 0u), 1u);
  }
  return true;
}

bool ColorPipeline::RecordProtect(ID3D12GraphicsCommandList* list, uint32_t slot, const ProtectPass& pass) {
  if (!SlotInRange(slot, "RecordProtect")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + ProtectTable(pass.flow);
  WriteTable(base, {{pass.change}}, {{pass.protect}});
  const shader::ProtectConstants constants = {.image_width = pass.image.width, .image_height = pass.image.height};
  DispatchCompute(list, protect_pipeline_.Get(), shader::Bytes(constants), base, pass.image.width, pass.image.height);
  return true;
}

ID3D12PipelineState* ColorPipeline::ShapeNoShadowPipeline() {
  if (shape_noshadow_pipeline_ != nullptr || shape_noshadow_failed_ || device_ == nullptr || root_signature_ == nullptr) {
    return shape_noshadow_pipeline_.Get();
  }
  shape_noshadow_failed_ = true;
  const D3D12_COMPUTE_PIPELINE_STATE_DESC description = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_look_shape_noshadow_cs, .BytecodeLength = sizeof(g_look_shape_noshadow_cs)},
  };
  const HRESULT result = device_->CreateComputePipelineState(&description, IID_PPV_ARGS(&shape_noshadow_pipeline_));
  if (FAILED(result)) {
    shape_noshadow_pipeline_.Reset();
    nr::Logf(nr::LogLevel::ERR, "CreateComputePipelineState (look shape no-shadow) failed: {:#010x}", static_cast<uint32_t>(result));
    return nullptr;
  }
  shape_noshadow_failed_ = false;
  return shape_noshadow_pipeline_.Get();
}

bool ColorPipeline::RecordShape(ID3D12GraphicsCommandList* list, uint32_t slot, const ShapePass& pass) {
  if (!SlotInRange(slot, "RecordShape")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + SHAPE_TABLE;
  const look::ShapeSettings& shape = pass.settings;
  const bool protect = (pass.protect != nullptr && look::HasExcessGain(shape));
  const bool protect_fused = (protect && pass.protect_fused && pass.fast_tent && pass.history == nullptr && pass.detail == nullptr);
  const bool skip_shadow = (pass.skip_shadow_fix && protect_fused);
  const bool shadow_hold = (!skip_shadow && pass.shadow_hold && protect_fused && shape.edit_strength > 1.f);
  const bool fast_tent_variant = (!protect && pass.fast_tent && pass.history == nullptr && pass.detail == nullptr);
  ID3D12PipelineState* pipeline = shape_pipeline_.Get();
  uint32_t group_dim = 8u;
  if (protect_fused) {
    if (skip_shadow) {
      pipeline = ShapeNoShadowPipeline();
    } else if (shadow_hold && pass.shadow_full && shape_hold_full_pipeline_ != nullptr && sunlit_pipeline_ != nullptr) {
      pipeline = shape_hold_full_pipeline_.Get();
    } else {
      pipeline = (shadow_hold ? shape_hold_pipeline_.Get() : shape_protect_pipeline_.Get());
    }
    group_dim = 16u;
  } else if (fast_tent_variant) {
    pipeline = shape_fast_pipeline_.Get();
    group_dim = 16u;
  }
  if (pipeline == nullptr) return false;
  if (protect_fused) {
    WriteTable(base, {{pass.gauss}, {pass.peaks, DXGI_FORMAT_R16_FLOAT}, {nullptr}, {pass.basis, DXGI_FORMAT_R16G16_FLOAT},
                      {pass.change}},
               {{nullptr}, {pass.protect}});
  } else {
    WriteTable(base, {{pass.gauss}, {pass.peaks, DXGI_FORMAT_R16_FLOAT}, {pass.history}, {pass.basis, DXGI_FORMAT_R16G16_FLOAT},
                      {pass.detail}},
               {{pass.change}, {pass.protect}});
  }
  const uint32_t flags = (pass.sdr ? shader::SHAPE_FLAG_SDR : 0u) | (pass.history != nullptr ? shader::SHAPE_FLAG_STABILIZED : 0u)
                         | (pass.detail != nullptr ? shader::SHAPE_FLAG_DETAIL : 0u)
                         | (protect ? shader::SHAPE_FLAG_PROTECT : 0u)
                         | ((protect_fused || fast_tent_variant) ? shader::SHAPE_FLAG_FAST_TENT : 0u)
                         | (protect_fused ? shader::SHAPE_FLAG_PROTECT_FUSED : 0u)
                         | (shadow_hold ? shader::SHAPE_FLAG_SHADOW_HOLD : 0u)
                         | (shadow_hold && pass.shadow_full ? shader::SHAPE_FLAG_SHADOW_FULL : 0u);
  const shader::ShapeConstants constants = {
      .image_width = pass.atlas.image.width, .image_height = pass.atlas.image.height, .levels = pass.atlas.levels,
      .flags = flags, .low_level = pass.bands.low_level, .peak_level = pass.bands.peak_level,
      .tone = shape.tone, .detail = shape.detail, .halo = shape.halo,
      .brighten = shape.brighten, .darken = shape.darken, .color = shape.color,
      .hue = shape.hue, .shadows = shape.shadows, .midtones = shape.midtones,
      .highlights = shape.highlights, .edit_strength = shape.edit_strength, .max_brighten = shape.max_brighten,
      .max_darken = shape.max_darken, .max_color = shape.max_color,
  };
  if (group_dim == 16u) {
    ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
    list->SetDescriptorHeaps(1u, heaps);
    list->SetComputeRootSignature(root_signature_.Get());
    const auto bytes = shader::Bytes(constants);
    list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(bytes.size_bytes() / shader::WORD_BYTES), bytes.data(), 0u);
    list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
    list->SetPipelineState(pipeline);
    list->Dispatch((pass.atlas.image.width + 15u) / 16u, (pass.atlas.image.height + 15u) / 16u, 1u);
  } else {
    DispatchCompute(list, pipeline, shader::Bytes(constants), base, pass.atlas.image.width, pass.atlas.image.height);
  }
  return true;
}

shader::FlowConstants ColorPipeline::BuildFlowConstants(const FlowPass& pass) {
  const auto& motion = pass.motion;
  const bool vectors = (motion.vectors.resource != nullptr);
  const auto& rect = motion.vectors.rect;
  return {
      .image_width = pass.image.width, .image_height = pass.image.height,
      .flags = (pass.reset ? CALIBRA_FLOW_FLAG_RESET : 0u) | (vectors ? CALIBRA_FLOW_FLAG_VECTORS : 0u)
               | (pass.fresh ? CALIBRA_FLOW_FLAG_FRESH : 0u),
      .keep = pass.keep,
      .gamma = pass.fresh ? CALIBRA_FLOW_GAMMA_FRESH
                          : (pass.detail ? CALIBRA_FLOW_GAMMA_DETAIL : CALIBRA_FLOW_GAMMA_DEFAULT),
      .motion_scale_x = motion.scale_x, .motion_scale_y = motion.scale_y, .motion_x = rect.x, .motion_y = rect.y,
      .motion_width = rect.width, .motion_height = rect.height,
  };
}

ID3D12PipelineState* ColorPipeline::FlowClassicPipeline() {
  if (flow_classic_pipeline_ != nullptr || flow_classic_failed_ || device_ == nullptr || root_signature_ == nullptr) {
    return flow_classic_pipeline_.Get();
  }
  flow_classic_failed_ = true;
  const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_look_flow_classic_cs, .BytecodeLength = sizeof(g_look_flow_classic_cs)},
  };
  const HRESULT result = device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&flow_classic_pipeline_));
  if (FAILED(result)) {
    flow_classic_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Classic style C anti-flicker fell back to default: its pipeline could not be built ({:#010x})",
             static_cast<uint32_t>(result));
    return nullptr;
  }
  flow_classic_failed_ = false;
  return flow_classic_pipeline_.Get();
}

ID3D12PipelineState* ColorPipeline::CalmReduceClassicPipeline() {
  if (calm_reduce_classic_pipeline_ != nullptr || calm_reduce_classic_failed_ || device_ == nullptr || root_signature_ == nullptr) {
    return calm_reduce_classic_pipeline_.Get();
  }
  calm_reduce_classic_failed_ = true;
  const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_look_calm_reduce_classic_cs, .BytecodeLength = sizeof(g_look_calm_reduce_classic_cs)},
  };
  const HRESULT result = device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&calm_reduce_classic_pipeline_));
  if (FAILED(result)) {
    calm_reduce_classic_pipeline_.Reset();
    nr::Logf(nr::LogLevel::WARN, "Classic style C block calm fell back to default: its pipeline could not be built ({:#010x})",
             static_cast<uint32_t>(result));
    return nullptr;
  }
  calm_reduce_classic_failed_ = false;
  return calm_reduce_classic_pipeline_.Get();
}

bool ColorPipeline::RecordFlow(ID3D12GraphicsCommandList* list, uint32_t slot, const FlowPass& pass) {
  if (!SlotInRange(slot, "RecordFlow") || !flow_pipeline_) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + FLOW_TABLE;
  const auto& motion = pass.motion;
  const shader::FlowConstants constants = BuildFlowConstants(pass);
  ID3D12PipelineState* pipeline = flow_pipeline_.Get();
  if (pass.classic) {
    if (ID3D12PipelineState* const classic = FlowClassicPipeline()) pipeline = classic;
  }
  WriteTable(base, {{pass.change}, {pass.previous}, {motion.vectors.resource, MotionViewOf(motion)}, {pass.previous_motion, DXGI_FORMAT_R16G16_FLOAT}},
             {{pass.current}, {pass.current_motion, DXGI_FORMAT_R16G16_FLOAT}});
  DispatchCompute(list, pipeline, shader::Bytes(constants), base, pass.image.width, pass.image.height);
  return true;
}

shader::CalmConstants ColorPipeline::BuildCalmConstants(const CalmPass& pass) {
  const auto& motion = pass.motion;
  const bool vectors = (motion.vectors.resource != nullptr);
  const auto& rect = motion.vectors.rect;
  const uint32_t mode = (pass.classic ? 1u : pass.mode);
  const look::CalmParameters parameters = look::CalmParametersFor(pass.strength, pass.frame_seconds, mode);
  return {
      .image_width = pass.image.width, .image_height = pass.image.height,
      .flags = (pass.reset ? CALIBRA_CALM_FLAG_RESET : 0u) | (vectors ? CALIBRA_CALM_FLAG_VECTORS : 0u)
               | (parameters.strong ? CALIBRA_CALM_FLAG_STRONG : 0u),
      .keep = parameters.keep, .cap_luma = parameters.cap_luma, .cap_chroma = parameters.cap_chroma,
      .motion_scale_x = motion.scale_x, .motion_scale_y = motion.scale_y, .motion_x = rect.x, .motion_y = rect.y,
      .motion_width = rect.width, .motion_height = rect.height,
      .pixel_range = {parameters.pixel_start, parameters.pixel_end},
      .block_range = {parameters.block_start, parameters.block_end},
  };
}

bool ColorPipeline::EnsureAdapt() {
  if (adapt_grid_ && adapt_blend_) return true;
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {.pRootSignature = root_signature_.Get(), .CS = {g_look_adapt_grid_cs, sizeof(g_look_adapt_grid_cs)}};
  if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&adapt_grid_)))) return false;
  desc.CS = {g_look_adapt_blend_cs, sizeof(g_look_adapt_blend_cs)};
  return SUCCEEDED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&adapt_blend_)));
}

void ColorPipeline::RecordAdapt(ID3D12GraphicsCommandList* list, uint32_t slot, nr::Size size, ID3D12Resource* input,
                                ID3D12Resource* memory, ID3D12Resource* fresh, ID3D12Resource* target, float share, bool grid) {
  if (!SlotInRange(slot, "RecordAdapt")) return;
  // Mutually exclusive with Keep faces. Grid and blend can both run in a single recording.
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + (grid ? FACES_LEVEL_FIRST_TABLE : FACES_COMBINE_FIRST_TABLE);
  WriteTable(base, {{input}, {memory}, {fresh}}, {{target, grid ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT}});
  struct Constants { uint32_t width, height; float fraction; };
  const Constants constants{size.width, size.height, share};
  DispatchCompute(list, grid ? adapt_grid_.Get() : adapt_blend_.Get(), shader::Bytes(constants), base,
                  grid ? 24u * 8u : size.width, grid ? 15u * 8u : size.height);
}

bool ColorPipeline::EnsureAdaptClassic() {
  if (adapt_classic_grid_ && adapt_classic_decide_ && adapt_classic_apply_) return true;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> grid, decide, apply;
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {.pRootSignature = root_signature_.Get(),
                                            .CS = {g_look_adapt_classic_grid_cs, sizeof(g_look_adapt_classic_grid_cs)}};
  if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&grid)))) return false;
  desc.CS = {g_look_adapt_classic_decide_cs, sizeof(g_look_adapt_classic_decide_cs)};
  if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&decide)))) return false;
  desc.CS = {g_look_adapt_classic_apply_cs, sizeof(g_look_adapt_classic_apply_cs)};
  if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&apply)))) return false;
  adapt_classic_grid_ = std::move(grid);
  adapt_classic_decide_ = std::move(decide);
  adapt_classic_apply_ = std::move(apply);
  return true;
}

namespace {
struct AdaptClassicConstants {
  uint32_t width;
  uint32_t height;
  uint32_t flags;
  float share;
};
constexpr uint32_t ADAPT_CLASSIC_FLAG_TURN = 1u;
constexpr uint32_t ADAPT_CLASSIC_FLAG_CLEAR_LATCH = 2u;
AdaptClassicConstants BuildAdaptClassicConstants(const AdaptClassicPass& pass) {
  return {
      .width = pass.size.width,
      .height = pass.size.height,
      .flags = (pass.turn ? ADAPT_CLASSIC_FLAG_TURN : 0u) | (pass.clear_latch ? ADAPT_CLASSIC_FLAG_CLEAR_LATCH : 0u),
      .share = pass.share,
  };
}
}  // namespace

bool ColorPipeline::RecordAdaptClassicGrid(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass) {
  if (!SlotInRange(slot, "RecordAdaptClassicGrid") || !adapt_classic_grid_) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + ADAPT_CLASSIC_GRID_TABLE;
  WriteTable(base, {{pass.input}, {pass.edit}}, {{pass.current_grid, DXGI_FORMAT_R32G32_FLOAT}});
  const AdaptClassicConstants constants = BuildAdaptClassicConstants(pass);
  DispatchCompute(list, adapt_classic_grid_.Get(), shader::Bytes(constants), base, 24u * 8u, 15u * 8u);
  return true;
}

bool ColorPipeline::RecordAdaptClassicDecide(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass) {
  if (!SlotInRange(slot, "RecordAdaptClassicDecide") || !adapt_classic_decide_) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + ADAPT_CLASSIC_DECIDE_TABLE;
  WriteTable(base, {{pass.current_grid, DXGI_FORMAT_R32G32_FLOAT}, {pass.previous_grid, DXGI_FORMAT_R32G32_FLOAT}},
             {{pass.corr_grid, DXGI_FORMAT_R32G32_FLOAT}, {pass.state, DXGI_FORMAT_R32_FLOAT}});
  const AdaptClassicConstants constants = BuildAdaptClassicConstants(pass);
  DispatchCompute(list, adapt_classic_decide_.Get(), shader::Bytes(constants), base, 1u, 1u);
  return true;
}

bool ColorPipeline::RecordAdaptClassicApply(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass) {
  if (!SlotInRange(slot, "RecordAdaptClassicApply") || !adapt_classic_apply_) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + ADAPT_CLASSIC_APPLY_TABLE;
  WriteTable(base, {{pass.edit}, {pass.corr_grid, DXGI_FORMAT_R32G32_FLOAT}}, {{pass.output}});
  const AdaptClassicConstants constants = BuildAdaptClassicConstants(pass);
  DispatchCompute(list, adapt_classic_apply_.Get(), shader::Bytes(constants), base, pass.size.width, pass.size.height);
  return true;
}

bool ColorPipeline::RecordCalmReduce(ID3D12GraphicsCommandList* list, uint32_t slot, const CalmPass& pass) {
  if (!SlotInRange(slot, "RecordCalmReduce") || !CalmReady()) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + CALM_REDUCE_TABLE;
  const auto& motion = pass.motion;
  ID3D12PipelineState* pipeline = calm_reduce_pipeline_.Get();
  if (pass.classic) {
    if (ID3D12PipelineState* const classic = CalmReduceClassicPipeline()) pipeline = classic;
  }
  WriteTable(base, {{pass.current}, {pass.previous}, {motion.vectors.resource, MotionViewOf(motion)}, {pass.previous_tiles}},
             {{pass.tiles}});
  // One 8x8 group per tile.
  DispatchCompute(list, pipeline, shader::Bytes(BuildCalmConstants(pass)), base, pass.image.width, pass.image.height);
  return true;
}

bool ColorPipeline::RecordCalmApply(ID3D12GraphicsCommandList* list, uint32_t slot, const CalmPass& pass) {
  if (!SlotInRange(slot, "RecordCalmApply") || !CalmReady()) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + CALM_APPLY_TABLE;
  WriteTable(base, {{pass.current}, {}, {}, {pass.tiles}}, {{pass.output}});
  DispatchCompute(list, calm_apply_pipeline_.Get(), shader::Bytes(BuildCalmConstants(pass)), base, pass.image.width, pass.image.height);
  return true;
}

bool ColorPipeline::RecordResolve(ID3D12GraphicsCommandList* list, uint32_t slot, const ResolveStrengthsPass& pass) {
  if (!SlotInRange(slot, "RecordResolve")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + (pass.swapped ? RESOLVE_SWAPPED_TABLE : RESOLVE_TABLE);
  WriteTable(base, {{pass.given}}, {{pass.returned}});
  const shader::ResolveConstants constants = {
      .width = pass.size.width, .height = pass.size.height, .transfer_strength = pass.transfer_strength,
      .color_strength = pass.color_strength,
  };
  DispatchCompute(list, resolve_pipeline_.Get(), shader::Bytes(constants), base, pass.size.width, pass.size.height);
  return true;
}

bool ColorPipeline::RecordFacesPyramid(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass) {
  if (!SlotInRange(slot, "RecordFacesPyramid")) return false;
  const bool first = (pass.mask == nullptr);
  uint32_t table = FACES_LEVEL_TABLE;
  if (first) {
    table = FACES_LEVEL_FIRST_TABLE;
  } else if (pass.swapped) {
    table = FACES_LEVEL_SWAPPED_TABLE;
  }
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + table;
  // Pass 1 with the fill writes the fill's pyramid too (u1).
  const bool fill = (first && pass.parameters.fill);
  WriteTable(base, {{pass.changed}, {pass.reference}, {pass.mask}}, {{pass.atlas}, {(fill ? pass.fill : nullptr)}});
  const uint32_t flags = (first ? shader::FACES_FLAG_FIRST : 0u) | (fill ? shader::FACES_FLAG_FILL : 0u);
  for (uint32_t level = 1u; level <= pass.layout.levels; ++level) {
    if (level > 1u) {
      // Level reads level - 1.
      if (fill) {
        UavBarriers(list, {pass.atlas, pass.fill});
      } else {
        UavBarriers(list, {pass.atlas});
      }
    }
    const nr::Size size = look::LevelSize(pass.layout.image, level);
    DispatchCompute(list, faces_pipeline_.Get(), shader::Bytes(FacesConstants(pass.layout.image, pass.layout.levels, shader::FACES_MODE_LEVEL, level, flags, pass.parameters)), base,
                    size.width, size.height);
  }
  return true;
}

bool ColorPipeline::RecordFacesCombine(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass) {
  if (!SlotInRange(slot, "RecordFacesCombine")) return false;
  const bool first = (pass.mask == nullptr);
  uint32_t table = FACES_COMBINE_TABLE;
  if (first) {
    table = FACES_COMBINE_FIRST_TABLE;
  } else if (pass.swapped) {
    table = FACES_COMBINE_SWAPPED_TABLE;
  }
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + table;
  if (first) {
    WriteTable(base, {{pass.atlas}, {}, {}, {pass.detail}, {pass.fill}}, {{pass.changed}, {pass.reference}});
  } else {
    WriteTable(base, {{pass.atlas}, {pass.mask}, {pass.reference}, {pass.detail}}, {{pass.changed}});
  }
  DispatchCompute(list, faces_pipeline_.Get(),
                  shader::Bytes(FacesConstants(pass.layout.image, pass.layout.levels, (first ? shader::FACES_MODE_FIRST : shader::FACES_MODE_LATER), 0u,
                                 ((first && pass.parameters.fill) ? shader::FACES_FLAG_FILL : 0u), pass.parameters)),
                  base,
                  pass.layout.image.width, pass.layout.image.height);
  return true;
}

bool ColorPipeline::RecordFacesDespike(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass) {
  if (!SlotInRange(slot, "RecordFacesDespike")) return false;
  uint32_t table = FACES_DESPIKE_TABLE;
  if (pass.mask == nullptr) {
    table = FACES_DESPIKE_FIRST_TABLE;
  } else if (pass.swapped) {
    table = FACES_DESPIKE_SWAPPED_TABLE;
  }
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + table;
  WriteTable(base, {{pass.changed}, {pass.reference}}, {{pass.detail}});
  DispatchCompute(list, faces_pipeline_.Get(), shader::Bytes(FacesConstants(pass.layout.image, pass.layout.levels, shader::FACES_MODE_DESPIKE, 0u, 0u, pass.parameters)), base,
                  pass.layout.image.width, pass.layout.image.height);
  return true;
}

bool ColorPipeline::RecordFacesShow(ID3D12GraphicsCommandList* list, uint32_t slot, ID3D12Resource* target, ID3D12Resource* mask, nr::Size size) {
  if (!SlotInRange(slot, "RecordFacesShow")) return false;
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT + FACES_SHOW_TABLE;
  WriteTable(base, {{}, {mask}}, {{target}});
  DispatchCompute(list, faces_pipeline_.Get(), shader::Bytes(FacesConstants(size, 1u, shader::FACES_MODE_SHOW, 0u, 0u, {})), base, size.width, size.height);
  return true;
}

bool ColorPipeline::HasDecodePipeline(DXGI_FORMAT target_view_format) const {
  const auto found = decode_pipelines_.find(target_view_format);
  return found != decode_pipelines_.end() && found->second;
}

bool ColorPipeline::SupportsTypedUavStore(DXGI_FORMAT format) const {
  if (const auto found = typed_uav_store_.find(format); found != typed_uav_store_.end()) return found->second;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {.Format = format};
  const bool supported = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
                         && (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
  typed_uav_store_.emplace(format, supported);
  return supported;
}

D3D12_CPU_DESCRIPTOR_HANDLE ColorPipeline::CpuDescriptor(uint32_t index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE handle = shader_heap_->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<SIZE_T>(index) * descriptor_size_;
  return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE ColorPipeline::GpuDescriptor(uint32_t index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE handle = shader_heap_->GetGPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<UINT64>(index) * descriptor_size_;
  return handle;
}

void ColorPipeline::WriteShaderResource(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.Format = format;
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1u;
  device_->CreateShaderResourceView(resource, &view, CpuDescriptor(index));
}

void ColorPipeline::WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
  view.Format = format;
  view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  device_->CreateUnorderedAccessView(resource, nullptr, &view, CpuDescriptor(index));
}

}  // namespace calibra::color
