#include "sources/person_mask.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <utility>

#include "color/shader_constants.hpp"
#include "nr/log.hpp"
#include "person_capture_copy_cs.h"
#include "person_keep_apply_cs.h"
#include "person_amount_cs.h"
#include "person_back_cs.h"
#include "person_keep_reduce_cs.h"
#include "person_keep_restore_cs.h"
#include "person_keep_sum_cs.h"
#include "person_paint_cs.h"
#include "person_show_cs.h"
#include "person_solve_cs.h"
#include "person_table_apply_cs.h"
#include "person_table_mask_cs.h"
#include "person_table_near_cs.h"
#include "person_table_pack_cs.h"
#include "person_table_reduce_cs.h"
#include "person_adapt_pick_cs.h"
#include "person_adapt_enclose_cs.h"
#include "person_tiles_cs.h"
#include "person_steady_cs.h"
#include "person_many_rows_cs.h"
#include "person_many_ground_cs.h"
#include "person_many_grid_cs.h"
#include "person_many_project_cs.h"
#include "person_many_hook_cs.h"
#include "person_many_jump_cs.h"
#include "person_many_count_cs.h"
#include "person_many_decide_cs.h"
#include "person_many_paint_cs.h"
#include "person_many_merge_cs.h"
#include "person_many_near_cs.h"
#include "person_many_apply_cs.h"
#include "person_near_project_cs.h"
#include "person_near_count_cs.h"
#include "person_near_decide_cs.h"
#include "person_near_paint_cs.h"
#include "person_span_noise_cs.h"
#include "person_span_det_cs.h"
#include "person_span_stage_cs.h"
#include "person_span_fill_cs.h"
#include "person_span_link_cs.h"
#include "person_skip_cs.h"
#include "person_core_bins_cs.h"
#include "person_sample_cs.h"
#include "person_fit_build_cs.h"
#include "person_fit_solve_cs.h"
#include "person_noise_cs.h"
#include "person_carry_cs.h"
#include "person_score_cs.h"
#include "person_blur_cs.h"
#include "person_choose_cs.h"
#include "person_join_cs.h"
#include "person_region_cs.h"
#include "person_finish_cs.h"
#include "person_track_state_cs.h"
#include "person_stand_solve_cs.h"
#include "person_stand_paint_cs.h"

namespace calibra::sources {
namespace {
constexpr uint32_t ROOT_CONSTANTS = 32u;
constexpr uint32_t SRV_COUNT = 7u;
constexpr uint32_t UAV_COUNT = 5u;
constexpr uint32_t TABLE_SIZE = SRV_COUNT + UAV_COUNT;
constexpr uint32_t TABLES_PER_SLOT = 32u;
constexpr uint32_t DESCRIPTORS_PER_SLOT = TABLES_PER_SLOT * TABLE_SIZE;
constexpr uint32_t MANY_TABLES_PER_SLOT = 25u;

constexpr uint32_t TABLE_TILES = 0u * TABLE_SIZE;
constexpr uint32_t TABLE_SOLVE = 1u * TABLE_SIZE;
constexpr uint32_t TABLE_PAINT = 2u * TABLE_SIZE;
constexpr uint32_t TABLE_STEADY = 3u * TABLE_SIZE;
constexpr uint32_t TABLE_KEEP_RESTORE = 4u * TABLE_SIZE;
constexpr uint32_t TABLE_KEEP_REDUCE = 5u * TABLE_SIZE;
constexpr uint32_t TABLE_KEEP_SUM = 6u * TABLE_SIZE;
constexpr uint32_t TABLE_KEEP_APPLY = 7u * TABLE_SIZE;
constexpr uint32_t TABLE_SHOW = 8u * TABLE_SIZE;
constexpr uint32_t TABLE_KEEP_NEAR = 9u * TABLE_SIZE;
constexpr uint32_t TABLE_LOOKUP = 11u * TABLE_SIZE;
constexpr uint32_t TABLE_CAPTURE_COPY = 12u * TABLE_SIZE;
constexpr uint32_t TABLE_BACK = 13u * TABLE_SIZE;
constexpr uint32_t TABLE_SKIP = 14u * TABLE_SIZE;
constexpr uint32_t TABLE_FETCH = 15u * TABLE_SIZE;
constexpr uint32_t TABLE_SAMPLE = 16u * TABLE_SIZE;
constexpr uint32_t TABLE_CARRY = 17u * TABLE_SIZE;
constexpr uint32_t TABLE_SCORE = 18u * TABLE_SIZE;
constexpr uint32_t TABLE_BLUR = 19u * TABLE_SIZE;
constexpr uint32_t TABLE_CHOOSE = 20u * TABLE_SIZE;
constexpr uint32_t TABLE_JOIN = 21u * TABLE_SIZE;
constexpr uint32_t TABLE_REGION = 22u * TABLE_SIZE;
constexpr uint32_t TABLE_FINISH = 23u * TABLE_SIZE;
constexpr uint32_t TABLE_TRACK_STATE = 24u * TABLE_SIZE;
constexpr uint32_t TABLE_STAND_SOLVE = 25u * TABLE_SIZE;
constexpr uint32_t TABLE_STAND_PAINT = 26u * TABLE_SIZE;
constexpr uint32_t TABLE_FIT_BUILD = 27u * TABLE_SIZE;
constexpr uint32_t TABLE_FIT_SOLVE = 28u * TABLE_SIZE;
constexpr uint32_t TABLE_NOISE = 29u * TABLE_SIZE;
constexpr uint32_t TABLE_ADAPT_PICK = 30u * TABLE_SIZE;
constexpr uint32_t TABLE_ADAPT_ENCLOSE = 31u * TABLE_SIZE;

DXGI_FORMAT ResolveMotionFormat(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:
      return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
      return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default:
      return DXGI_FORMAT_UNKNOWN;
  }
}

constexpr D3D12_RESOURCE_STATES COMPUTE_READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES UAV_STATE = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  if (before == after || resource == nullptr) return;
  D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
  };
  barrier.Transition = {
      .pResource = resource,
      .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      .StateBefore = before,
      .StateAfter = after,
  };
  list->ResourceBarrier(1u, &barrier);
}

void UavBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) {
  if (resource == nullptr) return;
  D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
      .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
  };
  barrier.UAV = {.pResource = resource};
  list->ResourceBarrier(1u, &barrier);
}

uint32_t DivCeil(uint32_t n, uint32_t d) noexcept {
  return (n + d - 1u) / d;
}

HRESULT CreateFastTexHeap(ID3D12Device* device, uint64_t bytes, bool allow_not_zeroed,
                          Microsoft::WRL::ComPtr<ID3D12Heap>& out) {
  D3D12_HEAP_DESC hd = {
      .SizeInBytes = bytes,
      .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT},
      .Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT,
      .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
  };
  if (allow_not_zeroed) {
    hd.Flags |= D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
    HRESULT hr = device->CreateHeap(&hd, IID_PPV_ARGS(&out));
    if (SUCCEEDED(hr)) return hr;
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
  }
  return device->CreateHeap(&hd, IID_PPV_ARGS(&out));
}

}  // namespace

DepthFormatInfo ResolveDepthFormat(DXGI_FORMAT resource_format) noexcept {
  switch (resource_format) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
      return {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, true, "R32G8X24_TYPELESS"};
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, true, "D32_FLOAT_S8X24_UINT"};
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
      return {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, true, "R32_FLOAT_X8X24_TYPELESS"};
    case DXGI_FORMAT_R24G8_TYPELESS:
      return {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT, true, "R24G8_TYPELESS"};
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
      return {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT, true, "D24_UNORM_S8_UINT"};
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
      return {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT, true, "R24_UNORM_X8_TYPELESS"};
    case DXGI_FORMAT_R32_TYPELESS:
      return {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN, false, "R32_TYPELESS"};
    case DXGI_FORMAT_D32_FLOAT:
      return {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN, false, "D32_FLOAT"};
    case DXGI_FORMAT_R32_FLOAT:
      return {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN, false, "R32_FLOAT"};
    case DXGI_FORMAT_R16_TYPELESS:
      return {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_UNKNOWN, false, "R16_TYPELESS"};
    case DXGI_FORMAT_D16_UNORM:
      return {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_UNKNOWN, false, "D16_UNORM"};
    case DXGI_FORMAT_R16_UNORM:
      return {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_UNKNOWN, false, "R16_UNORM"};
    case DXGI_FORMAT_R16_FLOAT:
      return {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN, false, "R16_FLOAT"};
    default:
      return {};
  }
}

PersonDepthState ObservePersonDepth(ID3D12Resource* depth, nr::Rect region) noexcept {
  if (depth == nullptr) return PersonDepthState::UNAVAILABLE;
  const auto desc = depth->GetDesc();
  const auto format = ResolveDepthFormat(desc.Format);
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1u ||
      (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u ||
      format.depth_srv == DXGI_FORMAT_UNKNOWN) return PersonDepthState::UNAVAILABLE;
  if (region.width == 0u || region.height == 0u) {
    region = {0u, 0u, static_cast<uint32_t>(desc.Width), desc.Height};
  }
  if (region.width < 16u || region.height < 16u ||
      uint64_t{region.x} + region.width > desc.Width || uint64_t{region.y} + region.height > desc.Height) {
    return PersonDepthState::UNAVAILABLE;
  }
  return format.has_stencil ? PersonDepthState::HAS_STENCIL : PersonDepthState::NO_STENCIL;
}

PersonMask::PersonMask(ID3D12Device* device, nr::Timeline& timeline)
    : device_(device), timeline_(timeline) {}

PersonMask::~PersonMask() {
  if (many_worker_.joinable()) many_worker_.join();
  if (build_worker_.joinable()) {
    build_worker_.join();
  }
  RetireSurfaces();
}

PersonBuildStatus PersonMask::BuildStatus(bool core_only) const noexcept {
  if (core_only && IsReady()) return PersonBuildStatus::READY;
  switch (build_state_.load(std::memory_order_acquire)) {
    case BuildState::UNSTARTED: return PersonBuildStatus::IDLE;
    case BuildState::BUILDING: return PersonBuildStatus::BUILDING;
    case BuildState::READY: return PersonBuildStatus::READY;
    case BuildState::FAILED:
      return build_attempts_ >= MAX_BUILD_ATTEMPTS ? PersonBuildStatus::FAILED : PersonBuildStatus::BUILDING;
  }
  return PersonBuildStatus::IDLE;
}

void PersonMask::ResetFailedBuild() noexcept {
  build_attempts_ = 0u;
  if (build_state_.load(std::memory_order_acquire) == BuildState::FAILED) {
    build_state_.store(BuildState::UNSTARTED, std::memory_order_release);
  }
}

bool PersonMask::EnsureReady(nr::Size init_depth, nr::Size init_canvas, bool table) {
  if (IsReady() && (table || legacy_ready_.load(std::memory_order_acquire))) return true;
  const BuildState state = build_state_.load(std::memory_order_acquire);
  if (state == BuildState::BUILDING || device_ == nullptr) return false;
  // Read readiness again after acquiring the completion published by the worker.
  if (state == BuildState::READY && (table || legacy_ready_.load(std::memory_order_acquire))) return true;
  if (state == BuildState::FAILED &&
      (build_attempts_ >= MAX_BUILD_ATTEMPTS ||
       std::chrono::steady_clock::now() - build_failed_at_ < build_cooldown_)) return false;
  if (build_worker_.joinable()) build_worker_.join();
  const bool build_core = !IsReady();
  if (state == BuildState::READY) build_attempts_ = 0u;
  const bool inject_failure = fail_builds_for_test_ != 0u;
  if (inject_failure) --fail_builds_for_test_;
  ++build_attempts_;
  build_state_.store(BuildState::BUILDING, std::memory_order_release);
  const auto fail = [this](std::string_view name, HRESULT hr) {
    nr::Logf(nr::LogLevel::WARN, "PersonMask: {} failed (HRESULT 0x{:08X})", name, static_cast<uint32_t>(hr));
    build_failed_at_ = std::chrono::steady_clock::now();
    build_state_.store(BuildState::FAILED, std::memory_order_release);
  };
  try {
    build_worker_ = std::thread([this, device = device_, init_depth, init_canvas, table, build_core, inject_failure, fail]() {
      if (inject_failure) {
        fail("keep_reduce (test)", E_FAIL);
        return;
      }
      Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
      Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
      if (build_core) {
        const D3D12_DESCRIPTOR_RANGE ranges[] = {
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = SRV_COUNT, .BaseShaderRegister = 0u,
             .RegisterSpace = 0u, .OffsetInDescriptorsFromTableStart = 0u},
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = UAV_COUNT, .BaseShaderRegister = 0u,
             .RegisterSpace = 0u, .OffsetInDescriptorsFromTableStart = SRV_COUNT},
        };
        D3D12_ROOT_PARAMETER params[2] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {.ShaderRegister = 0u, .RegisterSpace = 0u, .Num32BitValues = ROOT_CONSTANTS};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {.NumDescriptorRanges = 2u, .pDescriptorRanges = ranges};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        const D3D12_STATIC_SAMPLER_DESC linear_clamp = {
            .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            .MipLODBias = 0.f,
            .MaxAnisotropy = 1u,
            .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER,
            .BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
            .MinLOD = 0.f,
            .MaxLOD = D3D12_FLOAT32_MAX,
            .ShaderRegister = 0u,
            .RegisterSpace = 0u,
            .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL,
        };
        const D3D12_ROOT_SIGNATURE_DESC sig_desc = {
            .NumParameters = 2u, .pParameters = params, .NumStaticSamplers = 1u,
            .pStaticSamplers = &linear_clamp, .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE,
        };
        Microsoft::WRL::ComPtr<ID3DBlob> blob;
        Microsoft::WRL::ComPtr<ID3DBlob> err;
        if (const HRESULT hr = D3D12SerializeRootSignature(&sig_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err); FAILED(hr)) {
          fail("serialize root signature", hr);
          return;
        }
        if (const HRESULT hr = device->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                           IID_PPV_ARGS(&root)); FAILED(hr)) {
          fail("create root signature", hr);
          return;
        }
        const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
            .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            .NumDescriptors = RING_SLOTS * DESCRIPTORS_PER_SLOT,
            .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
            .NodeMask = 0u,
        };
        if (const HRESULT hr = device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)); FAILED(hr)) {
          fail("create descriptor heap", hr);
          return;
        }
        heap->SetName(L"CaLibra person descriptors");
      } else {
        root = root_signature_;
      }

      Microsoft::WRL::ComPtr<ID3D12CommandSignature> dispatch_sig;
      if (!table) {
        const D3D12_INDIRECT_ARGUMENT_DESC ind_arg = {.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
        const D3D12_COMMAND_SIGNATURE_DESC desc = {
            .ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS),
            .NumArgumentDescs = 1u,
            .pArgumentDescs = &ind_arg,
        };
        if (const HRESULT hr = device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&dispatch_sig)); FAILED(hr)) {
          fail("create indirect dispatch command signature", hr);
          return;
        }
      }

      using Pso = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
      struct PsoSpec {
        std::string_view name;
        D3D12_SHADER_BYTECODE shader;
        Pso* output;
      };
      // std::addressof, never &: ComPtr's & releases the pipeline it points at, and an upgrade build runs while the render thread
      // still dispatches the core ones.
      const PsoSpec core[] = {
          {"keep_reduce", {g_person_keep_reduce_cs, sizeof(g_person_keep_reduce_cs)}, std::addressof(keep_reduce_pso_)},
          {"keep_sum", {g_person_keep_sum_cs, sizeof(g_person_keep_sum_cs)}, std::addressof(keep_sum_pso_)},
          {"amount", {g_person_amount_cs, sizeof(g_person_amount_cs)}, std::addressof(amount_pso_)},
          {"back", {g_person_back_cs, sizeof(g_person_back_cs)}, std::addressof(background_pso_)},
          {"keep_apply", {g_person_keep_apply_cs, sizeof(g_person_keep_apply_cs)}, std::addressof(keep_apply_pso_)},
          {"keep_restore", {g_person_keep_restore_cs, sizeof(g_person_keep_restore_cs)}, std::addressof(keep_restore_pso_)},
          {"show", {g_person_show_cs, sizeof(g_person_show_cs)}, std::addressof(show_pso_)},
          {"table_mask", {g_person_table_mask_cs, sizeof(g_person_table_mask_cs)}, std::addressof(table_mask_pso_)},
          {"table_pack", {g_person_table_pack_cs, sizeof(g_person_table_pack_cs)}, std::addressof(table_pack_pso_)},
          {"table_reduce", {g_person_table_reduce_cs, sizeof(g_person_table_reduce_cs)}, std::addressof(table_reduce_pso_)},
          {"table_near", {g_person_table_near_cs, sizeof(g_person_table_near_cs)}, std::addressof(table_near_pso_)},
          {"table_apply", {g_person_table_apply_cs, sizeof(g_person_table_apply_cs)}, std::addressof(table_apply_pso_)},
          {"adapt_pick", {g_person_adapt_pick_cs, sizeof(g_person_adapt_pick_cs)}, std::addressof(adapt_pick_pso_)},
          {"adapt_enclose", {g_person_adapt_enclose_cs, sizeof(g_person_adapt_enclose_cs)}, std::addressof(adapt_enclose_pso_)},
          {"capture_copy", {g_person_capture_copy_cs, sizeof(g_person_capture_copy_cs)}, std::addressof(capture_copy_pso_)},
      };
      const PsoSpec legacy[] = {
          {"tiles", {g_person_tiles_cs, sizeof(g_person_tiles_cs)}, std::addressof(tiles_pso_)},
          {"solve", {g_person_solve_cs, sizeof(g_person_solve_cs)}, std::addressof(solve_pso_)},
          {"paint", {g_person_paint_cs, sizeof(g_person_paint_cs)}, std::addressof(paint_pso_)},
          {"steady", {g_person_steady_cs, sizeof(g_person_steady_cs)}, std::addressof(steady_pso_)},
          {"skip", {g_person_skip_cs, sizeof(g_person_skip_cs)}, std::addressof(skip_pso_)},
          {"core_bins", {g_person_core_bins_cs, sizeof(g_person_core_bins_cs)}, std::addressof(fetch_pso_)},
          {"sample", {g_person_sample_cs, sizeof(g_person_sample_cs)}, std::addressof(sample_pso_)},
          {"fit_build", {g_person_fit_build_cs, sizeof(g_person_fit_build_cs)}, std::addressof(fit_build_pso_)},
          {"fit_solve", {g_person_fit_solve_cs, sizeof(g_person_fit_solve_cs)}, std::addressof(fit_solve_pso_)},
          {"noise", {g_person_noise_cs, sizeof(g_person_noise_cs)}, std::addressof(noise_pso_)},
          {"carry", {g_person_carry_cs, sizeof(g_person_carry_cs)}, std::addressof(carry_pso_)},
          {"score", {g_person_score_cs, sizeof(g_person_score_cs)}, std::addressof(score_pso_)},
          {"blur", {g_person_blur_cs, sizeof(g_person_blur_cs)}, std::addressof(blur_pso_)},
          {"choose", {g_person_choose_cs, sizeof(g_person_choose_cs)}, std::addressof(choose_pso_)},
          {"join", {g_person_join_cs, sizeof(g_person_join_cs)}, std::addressof(join_pso_)},
          {"region", {g_person_region_cs, sizeof(g_person_region_cs)}, std::addressof(region_pso_)},
          {"finish", {g_person_finish_cs, sizeof(g_person_finish_cs)}, std::addressof(finish_pso_)},
          {"track_state", {g_person_track_state_cs, sizeof(g_person_track_state_cs)}, std::addressof(track_state_pso_)},
          {"stand_solve", {g_person_stand_solve_cs, sizeof(g_person_stand_solve_cs)}, std::addressof(stand_solve_pso_)},
          {"stand_paint", {g_person_stand_paint_cs, sizeof(g_person_stand_paint_cs)}, std::addressof(stand_paint_pso_)},
      };

      Pso core_psos[std::size(core)];
      Pso legacy_psos[std::size(legacy)];
      const auto make_psos = [&](std::span<const PsoSpec> specs, std::span<Pso> output) {
        for (size_t i = 0; i < specs.size(); ++i) {
          const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {.pRootSignature = root.Get(), .CS = specs[i].shader};
          if (const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&output[i])); FAILED(hr)) {
            fail(specs[i].name, hr);
            return false;
          }
        }
        return true;
      };
      if ((build_core && !make_psos(core, core_psos)) || (!table && !make_psos(legacy, legacy_psos))) return;

      if (build_core) {
        for (size_t i = 0; i < std::size(core); ++i) *core[i].output = std::move(core_psos[i]);
      }
      if (!table) {
        for (size_t i = 0; i < std::size(legacy); ++i) *legacy[i].output = std::move(legacy_psos[i]);
      }

      // Publish only after the requested pipeline group is complete. An upgrade only touches legacy PSOs.
      if (build_core) {
        root_signature_ = std::move(root);
        shader_heap_ = std::move(heap);
        descriptor_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        // Pre-initialize all table slots so the render thread only writes active views.
        for (uint32_t slot = 0u; slot < RING_SLOTS; ++slot) {
          for (uint32_t tbl = 0u; tbl < TABLES_PER_SLOT; ++tbl) {
            const uint32_t base = slot * DESCRIPTORS_PER_SLOT + tbl * TABLE_SIZE;
            for (uint32_t i = 0u; i < SRV_COUNT; ++i) {
              WriteShaderResource(base + i, View{nullptr, DXGI_FORMAT_R32_FLOAT, 0u});
            }
            for (uint32_t i = 0u; i < UAV_COUNT; ++i) {
              WriteUnorderedAccess(base + SRV_COUNT + i, nullptr, DXGI_FORMAT_R32_FLOAT);
            }
          }
        }
        if (!init_depth.Empty() && !table) {
          static_cast<void>(EnsureDepthSurfaces(init_depth));
          static_cast<void>(EnsureTrackSurfaces(init_depth));
        }
        if (!init_canvas.Empty()) {
          static_cast<void>(EnsureCanvasSurfaces(init_canvas, table));
          if (table && !init_depth.Empty()) static_cast<void>(EnsureTableMaskSurfaces(init_depth, init_canvas));
          static_cast<void>(EnsureKeepSurfaces(init_canvas));
        }
        core_ready_.store(true, std::memory_order_release);
      }
      if (!table) {
        dispatch_sig_ = std::move(dispatch_sig);
        legacy_ready_.store(true, std::memory_order_release);
      }
      build_state_.store(BuildState::READY, std::memory_order_release);
    });
  } catch (...) {
    fail("start background pipeline build thread", E_FAIL);
  }
  return false;
}

bool PersonMask::WaitReadyForTest(nr::Size init_depth, nr::Size init_canvas, bool table) {
  static_cast<void>(EnsureReady(init_depth, init_canvas, table));
  if (build_worker_.joinable()) build_worker_.join();
  return IsReady() && (table || legacy_ready_.load(std::memory_order_acquire));
}

PersonMask::Texture PersonMask::CreateTexture(nr::Size size, DXGI_FORMAT format, const wchar_t* name) {
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Alignment = 0u,
      .Width = size.width,
      .Height = size.height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  Texture out;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, COMPUTE_READ, nullptr,
                                              IID_PPV_ARGS(&out)))) {
    return nullptr;
  }
  if (name != nullptr) out->SetName(name);
  return out;
}

PersonMask::Texture PersonMask::CreateBuffer(uint64_t bytes, D3D12_RESOURCE_STATES init_state, const wchar_t* name) {
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Alignment = 0u,
      .Width = bytes,
      .Height = 1u,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_UNKNOWN,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  Texture out;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, init_state, nullptr,
                                              IID_PPV_ARGS(&out)))) {
    return nullptr;
  }
  if (name != nullptr) out->SetName(name);
  return out;
}

void PersonMask::RetireDepthSurfaces() {
  if (!tiles_ && !tile_bits_ && !state_tex_ && !pixel_closed_ && !depth_heap_) return;
  auto hold = [heap = std::move(depth_heap_), a = std::move(tiles_), b = std::move(tile_bits_),
               d = std::move(state_tex_), e = std::move(pixel_closed_)]() {};
  if (!timeline_.IsComplete(last_use_)) {
    timeline_.ReleaseAfter(last_use_, std::move(hold));
  }
  depth_size_ = {};
  tile_grid_ = {};
  depth_bytes_ = 0u;
  reset_pending_ = true;
}

void PersonMask::RetireTrackSurfaces() {
  if (!track_lq_[0] && !track_prior_ && !track_heap_ && !track_zero_heap_) return;
  // Capture heaps FIRST so C++ reverse-order destruction releases all placed textures BEFORE the heaps.
  auto hold = [heap = std::move(track_heap_), zheap = std::move(track_zero_heap_),
               l0 = std::move(track_lq_[0]), l1 = std::move(track_lq_[1]),
               p0 = std::move(track_p_[0]), p1 = std::move(track_p_[1]),
               h0 = std::move(track_hi_bits_[0]), h1 = std::move(track_hi_bits_[1]),
               pr = std::move(track_prior_), cf = std::move(track_coeff_),
               sp = std::move(track_sample_pos_), sv = std::move(track_sample_vel_),
               pt = std::move(track_partial_), sk = std::move(track_skip_cnt_), fd = std::move(track_field_ec_),
               fl = std::move(track_flags_), sy = std::move(track_summary_), su = std::move(track_support_),
               to = std::move(track_total_), dc = std::move(track_decision_), cb = std::move(track_core_bins_),
               jn = std::move(track_joined_), ly = std::move(track_layer_), zr = std::move(track_zone_ref_),
               rs = std::move(track_region_st_), sb = std::move(track_stand_buf_),
               lb = std::move(track_lev_bins_), ss = std::move(track_stand_st_),
               ind = std::move(track_indirect_)]() {};
  if (!timeline_.IsComplete(last_use_)) {
    timeline_.ReleaseAfter(last_use_, std::move(hold));
  }
  track_size_ = {};
  track_groups_ = 0u;
  track_fit_groups_ = 0u;
  track_bytes_ = 0u;
  track_prev_index_ = 0u;
  track_init_pending_ = true;
  track_reset_pending_ = true;
}

void PersonMask::RetireBackground() {
  if (!background_) return;
  auto hold = [mask = std::move(background_)]() {};
  if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
}

void PersonMask::RetireCanvasSurfaces() {
  RetireBackground();
  if (!steady_hist_[0] && !steady_hist_[1] && !mask_r8_ && !control_mask_ && !canvas_heap_) return;
  auto hold = [heap = std::move(canvas_heap_), h0 = std::move(steady_hist_[0]), h1 = std::move(steady_hist_[1]),
               a = std::move(mask_r8_), b = std::move(control_mask_)]() {};
  if (!timeline_.IsComplete(last_use_)) {
    timeline_.ReleaseAfter(last_use_, std::move(hold));
  }
  canvas_size_ = {};
  canvas_bytes_ = 0u;
  steady_index_ = 0u;
  steady_reset_pending_ = true;
}

void PersonMask::RetireKeepSurfaces() {
  RetireTableKeepSurfaces();
  if (!keep_reduce_ && !keep_mean_ && !keep_save_ && !keep_heap_) return;
  auto hold = [heap = std::move(keep_heap_), a = std::move(keep_reduce_), b = std::move(keep_mean_),
               c = std::move(keep_save_)]() {};
  if (!timeline_.IsComplete(last_use_)) {
    timeline_.ReleaseAfter(last_use_, std::move(hold));
  }
  keep_size_ = {};
  keep_reduce_size_ = {};
  keep_bytes_ = 0u;
}

void PersonMask::RetireTableMaskSurfaces() {
  if (!table_mask_ && !adapt_depth_) return;
  auto hold = [a = std::move(table_mask_), b = std::move(hero_mask_), c = std::move(hero_depth_),
               d = std::move(adapt_depth_)]() {};
  if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
  table_depth_size_ = {};
  table_canvas_size_ = {};
  adapt_depth_size_ = {};
  table_mask_bytes_ = 0u;
  adapt_depth_bytes_ = 0u;
}

void PersonMask::RetireTableKeepSurfaces() {
  if (!table_reduce_) return;
  auto hold = [a = std::move(table_reduce_), b = std::move(hero_reduce_), c = std::move(table_near_)]() {};
  if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
  table_keep_bytes_ = 0u;
}

void PersonMask::RetireCaptureSurfaces() {
  if (!capture_depth_ && !capture_stencil_) return;
  auto hold = [a = std::move(capture_depth_), b = std::move(capture_stencil_)]() {};
  if (!timeline_.IsComplete(last_use_)) {
    timeline_.ReleaseAfter(last_use_, std::move(hold));
  }
  capture_size_ = {};
  capture_bytes_ = 0u;
}

void PersonMask::RetireMaskSurfaces() {
  active_table_ = nullptr;
  active_adapt_ = false;
  RetireMany();
  RetireDepthSurfaces();
  RetireTrackSurfaces();
  RetireCanvasSurfaces();
  RetireKeepSurfaces();
  RetireTableMaskSurfaces();
}

void PersonMask::RetireSurfaces() {
  if (!IsReady()) return;
  RetireMaskSurfaces();
  RetireCaptureSurfaces();
}

bool PersonMask::EnsureTableMaskSurfaces(nr::Size depth_size, nr::Size canvas_size) {
  if (table_depth_size_ == depth_size && table_canvas_size_ == canvas_size && table_mask_) return true;
  RetireTableMaskSurfaces();
  Texture mask = CreateTexture(depth_size, DXGI_FORMAT_R8_UNORM, L"CaLibra person table mask");
  Texture hero = CreateTexture(depth_size, DXGI_FORMAT_R8_UNORM, L"CaLibra person hero mask");
  Texture hero_depth = CreateTexture(canvas_size, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person hero and depth");
  if (!mask || !hero || !hero_depth) return false;
  table_mask_ = std::move(mask);
  hero_mask_ = std::move(hero);
  hero_depth_ = std::move(hero_depth);
  table_depth_size_ = depth_size;
  table_canvas_size_ = canvas_size;
  table_mask_bytes_ = 2u * depth_size.Pixels() + 16u * canvas_size.Pixels();
  return true;
}

bool PersonMask::EnsureAdaptDepthSurface(nr::Size depth_size) {
  if (adapt_depth_size_ == depth_size && adapt_depth_) return true;
  if (adapt_depth_) {
    auto hold = [d = std::move(adapt_depth_)]() {};
    if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
    adapt_depth_size_ = {};
    adapt_depth_bytes_ = 0u;
  }
  Texture picked = CreateTexture(depth_size, DXGI_FORMAT_R32_FLOAT, L"CaLibra person adapt picked depth");
  if (!picked) return false;
  adapt_depth_ = std::move(picked);
  adapt_depth_size_ = depth_size;
  adapt_depth_bytes_ = 4u * depth_size.Pixels();
  return true;
}

bool PersonMask::EnsureTableKeepSurfaces() {
  if (table_reduce_) return true;
  Texture people = CreateTexture(keep_reduce_size_, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person people reduction");
  Texture hero = CreateTexture(keep_reduce_size_, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person hero reduction");
  Texture local_mean = CreateTexture(keep_reduce_size_, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person local mean");
  if (!people || !hero || !local_mean) return false;
  table_reduce_ = std::move(people);
  hero_reduce_ = std::move(hero);
  table_near_ = std::move(local_mean);
  table_keep_bytes_ = 40u * keep_reduce_size_.Pixels();
  return true;
}

bool PersonMask::EnsureCaptureSurfaces(nr::Size depth_size, bool need_stencil) {
  if (capture_size_ == depth_size && capture_depth_ && (!need_stencil || capture_stencil_)) return true;
  RetireCaptureSurfaces();
  if (depth_size.Empty()) return false;
  Texture d = CreateTexture(depth_size, DXGI_FORMAT_R32_FLOAT, L"CaLibra person capture depth");
  Texture s;
  if (need_stencil) {
    s = CreateTexture(depth_size, DXGI_FORMAT_R8_UINT, L"CaLibra person capture stencil");
  }
  if (!d || (need_stencil && !s)) return false;
  capture_depth_ = std::move(d);
  capture_stencil_ = std::move(s);
  capture_size_ = depth_size;
  capture_bytes_ = depth_size.Pixels() * (4u + (need_stencil ? 1u : 0u));
  return true;
}

bool PersonMask::EnsureDepthSurfaces(nr::Size depth_size) {
  if (depth_size_ == depth_size && tiles_ && tile_bits_ && state_tex_ && pixel_closed_) {
    return true;
  }
  RetireDepthSurfaces();
  const uint32_t T = PersonTileSize(depth_size);
  const nr::Size grid = {depth_size.width / T, depth_size.height / T};
  if (grid.width < 4u || grid.height < 4u) return false;
  struct TexSpec { nr::Size size; DXGI_FORMAT format; const wchar_t* name; Texture* dst; };
  std::array<TexSpec, 4> specs = {{
      {grid, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person tiles", &tiles_},
      {{5u, CALIBRA_PERSON_MAX_TH}, DXGI_FORMAT_R32_UINT, L"CaLibra person tile bits", &tile_bits_},
      {{4u, 1u}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person state", &state_tex_},
      {depth_size, DXGI_FORMAT_R8_UNORM, L"CaLibra person closed", &pixel_closed_},
  }};
  std::array<D3D12_RESOURCE_DESC, 4> descs{};
  std::array<uint64_t, 4> offsets{};
  uint64_t total_bytes = 0u;
  for (size_t i = 0u; i < specs.size(); ++i) {
    descs[i] = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = specs[i].size.width,
                .Height = specs[i].size.height, .DepthOrArraySize = 1u, .MipLevels = 1u,
                .Format = specs[i].format, .SampleDesc = {1u, 0u}, .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    const auto info = device_->GetResourceAllocationInfo(0u, 1u, &descs[i]);
    const uint64_t align = std::max<uint64_t>(info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    total_bytes = (total_bytes + align - 1u) & ~(align - 1u);
    offsets[i] = total_bytes;
    total_bytes += info.SizeInBytes;
  }
  Microsoft::WRL::ComPtr<ID3D12Heap> heap;
  std::array<Texture, 4> created{};
  bool ok = SUCCEEDED(CreateFastTexHeap(device_.Get(), total_bytes, true, heap));
  if (ok) {
    heap->SetName(L"CaLibra person depth heap");
    for (size_t i = 0u; i < specs.size(); ++i) {
      if (FAILED(device_->CreatePlacedResource(heap.Get(), offsets[i], &descs[i], COMPUTE_READ, nullptr,
                                               IID_PPV_ARGS(&created[i])))) { ok = false; break; }
      created[i]->SetName(specs[i].name);
    }
  }
  if (!ok) {
    if (!alloc_fail_logged_) {
      nr::Logf(nr::LogLevel::WARN, "PersonMask: failed to allocate depth surfaces {}x{}", depth_size.width, depth_size.height);
      alloc_fail_logged_ = true;
    }
    return false;
  }
  depth_heap_ = std::move(heap);
  for (size_t i = 0u; i < specs.size(); ++i) *specs[i].dst = std::move(created[i]);
  depth_size_ = depth_size;
  tile_grid_ = grid;
  depth_bytes_ = total_bytes;
  reset_pending_ = true;
  return true;
}

bool PersonMask::EnsureTrackSurfaces(nr::Size depth_size) {
  if (track_size_ == depth_size && track_lq_[0] && track_p_[0] && track_prior_ && track_indirect_) {
    return true;
  }
  RetireTrackSurfaces();
  const uint32_t T = PersonTileSize(depth_size);
  const nr::Size grid = {depth_size.width / T, depth_size.height / T};
  if (grid.width < 4u || grid.height < 4u) return false;
  const nr::Size sum_grid = {DivCeil(depth_size.width, T), DivCeil(depth_size.height, T)};
  const uint32_t sample_count = ((depth_size.width + 7u) / 16u) * ((depth_size.height + 7u) / 16u);
  const uint32_t groups = std::max(DivCeil(sample_count, 64u), 1u);
  const uint32_t fit_groups = std::max(DivCeil(sample_count, 256u), 1u);

  const nr::Size hi_size = {DivCeil(depth_size.width, 16u), depth_size.height};
  struct TexSpec {
    nr::Size size;
    DXGI_FORMAT format;
    const wchar_t* name;
    Texture* dst;
  };
  std::array<TexSpec, 23> specs = {{
      {depth_size, DXGI_FORMAT_R32_FLOAT, L"CaLibra person lq 0", &track_lq_[0]},
      {depth_size, DXGI_FORMAT_R32_FLOAT, L"CaLibra person lq 1", &track_lq_[1]},
      {depth_size, DXGI_FORMAT_R16_FLOAT, L"CaLibra person p 0", &track_p_[0]},
      {depth_size, DXGI_FORMAT_R16_FLOAT, L"CaLibra person p 1", &track_p_[1]},
      {hi_size, DXGI_FORMAT_R16_UINT, L"CaLibra person hi bits 0", &track_hi_bits_[0]},
      {hi_size, DXGI_FORMAT_R16_UINT, L"CaLibra person hi bits 1", &track_hi_bits_[1]},
      {{9u, 1u}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person prior", &track_prior_},
      {{17u, 1u}, DXGI_FORMAT_R32_FLOAT, L"CaLibra person coeff", &track_coeff_},
      {{64u, groups}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person sample pos", &track_sample_pos_},
      {{64u, groups}, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person sample vel", &track_sample_vel_},
      {{51u, fit_groups}, DXGI_FORMAT_R32_FLOAT, L"CaLibra person partial", &track_partial_},
      {depth_size, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person field ec", &track_field_ec_},
      {depth_size, DXGI_FORMAT_R8G8_UINT, L"CaLibra person flags", &track_flags_},
      {sum_grid, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person summary", &track_summary_},
      {depth_size, DXGI_FORMAT_R8_UINT, L"CaLibra person support", &track_support_},
      {grid, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person total", &track_total_},
      {{8u, 1u}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person decision", &track_decision_},
      {depth_size, DXGI_FORMAT_R8_UNORM, L"CaLibra person joined", &track_joined_},
      {grid, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person layer", &track_layer_},
      {grid, DXGI_FORMAT_R32_FLOAT, L"CaLibra person zone ref", &track_zone_ref_},
      {{8u, 1u}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person region state", &track_region_st_},
      {depth_size, DXGI_FORMAT_R16_FLOAT, L"CaLibra person stand buf", &track_stand_buf_},
      {{3u, 1u}, DXGI_FORMAT_R32G32B32A32_FLOAT, L"CaLibra person stand state", &track_stand_st_},
  }};
  // Atomic counter/histogram textures MUST start zero-initialized on frame 0.
  std::array<TexSpec, 3> zspecs = {{
      {{1u, 1u}, DXGI_FORMAT_R32_UINT, L"CaLibra person skip cnt", &track_skip_cnt_},
      {{450u, 1u}, DXGI_FORMAT_R32_UINT, L"CaLibra person core bins", &track_core_bins_},
      {{1153u, 1u}, DXGI_FORMAT_R32_UINT, L"CaLibra person level bins", &track_lev_bins_},
  }};

  std::array<D3D12_RESOURCE_DESC, 23> descs{};
  std::array<uint64_t, 23> offsets{};
  uint64_t total_heap_bytes = 0u;
  for (size_t i = 0u; i < specs.size(); ++i) {
    descs[i] = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0u,
        .Width = specs[i].size.width,
        .Height = specs[i].size.height,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = specs[i].format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
    };
    const D3D12_RESOURCE_ALLOCATION_INFO info = device_->GetResourceAllocationInfo(0u, 1u, &descs[i]);
    const uint64_t align = std::max<uint64_t>(info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    total_heap_bytes = (total_heap_bytes + align - 1u) & ~(align - 1u);
    offsets[i] = total_heap_bytes;
    total_heap_bytes += info.SizeInBytes;
  }

  std::array<D3D12_RESOURCE_DESC, 3> zdescs{};
  std::array<uint64_t, 3> zoffsets{};
  uint64_t zero_heap_bytes = 0u;
  for (size_t i = 0u; i < zspecs.size(); ++i) {
    zdescs[i] = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0u,
        .Width = zspecs[i].size.width,
        .Height = zspecs[i].size.height,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = zspecs[i].format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
    };
    const D3D12_RESOURCE_ALLOCATION_INFO info = device_->GetResourceAllocationInfo(0u, 1u, &zdescs[i]);
    const uint64_t align = std::max<uint64_t>(info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    zero_heap_bytes = (zero_heap_bytes + align - 1u) & ~(align - 1u);
    zoffsets[i] = zero_heap_bytes;
    zero_heap_bytes += info.SizeInBytes;
  }

  Microsoft::WRL::ComPtr<ID3D12Heap> heap;
  Microsoft::WRL::ComPtr<ID3D12Heap> zheap;
  std::array<Texture, 23> created{};
  std::array<Texture, 3> zcreated{};
  bool ok = SUCCEEDED(CreateFastTexHeap(device_.Get(), total_heap_bytes, true, heap)) &&
            SUCCEEDED(CreateFastTexHeap(device_.Get(), zero_heap_bytes, false, zheap));
  if (ok) {
    heap->SetName(L"CaLibra person track heap");
    zheap->SetName(L"CaLibra person track zero heap");
    for (size_t i = 0u; i < specs.size(); ++i) {
      if (FAILED(device_->CreatePlacedResource(heap.Get(), offsets[i], &descs[i], COMPUTE_READ, nullptr,
                                               IID_PPV_ARGS(&created[i])))) {
        ok = false;
        break;
      }
      created[i]->SetName(specs[i].name);
    }
    for (size_t i = 0u; ok && i < zspecs.size(); ++i) {
      if (FAILED(device_->CreatePlacedResource(zheap.Get(), zoffsets[i], &zdescs[i], COMPUTE_READ, nullptr,
                                               IID_PPV_ARGS(&zcreated[i])))) {
        ok = false;
        break;
      }
      zcreated[i]->SetName(zspecs[i].name);
    }
  }
  Texture indirect = CreateBuffer(64u, D3D12_RESOURCE_STATE_COMMON, L"CaLibra person indirect args");
  if (!ok || !indirect) {
    if (!alloc_fail_logged_) {
      nr::Logf(nr::LogLevel::WARN, "PersonMask: failed to allocate tracking surfaces {}x{}", depth_size.width, depth_size.height);
      alloc_fail_logged_ = true;
    }
    return false;
  }
  track_heap_ = std::move(heap);
  track_zero_heap_ = std::move(zheap);
  for (size_t i = 0u; i < specs.size(); ++i) *specs[i].dst = std::move(created[i]);
  for (size_t i = 0u; i < zspecs.size(); ++i) *zspecs[i].dst = std::move(zcreated[i]);
  track_indirect_ = std::move(indirect);
  track_size_ = depth_size;
  track_groups_ = groups;
  track_fit_groups_ = fit_groups;
  track_bytes_ = total_heap_bytes + zero_heap_bytes + 64u;
  track_prev_index_ = 0u;
  track_init_pending_ = true;
  track_reset_pending_ = true;
  return true;
}

bool PersonMask::EnsureCanvasSurfaces(nr::Size canvas_size, bool table) {
  const bool matching_history = table ? !steady_hist_[0] : steady_hist_[0] && steady_hist_[1];
  if (canvas_size_ == canvas_size && matching_history && mask_r8_ && control_mask_) {
    return true;
  }
  RetireCanvasSurfaces();
  if (canvas_size.Empty()) return false;
  struct TexSpec { nr::Size size; DXGI_FORMAT format; const wchar_t* name; Texture* dst; };
  std::array<TexSpec, 4> specs = {{
      {canvas_size, DXGI_FORMAT_R16_FLOAT, L"CaLibra person steady 0", &steady_hist_[0]},
      {canvas_size, DXGI_FORMAT_R16_FLOAT, L"CaLibra person steady 1", &steady_hist_[1]},
      {canvas_size, DXGI_FORMAT_R8_UNORM, L"CaLibra person mask r8", &mask_r8_},
      {canvas_size, DXGI_FORMAT_R16G16B16A16_FLOAT, L"CaLibra person control mask", &control_mask_},
  }};
  std::array<D3D12_RESOURCE_DESC, 4> descs{};
  std::array<uint64_t, 4> offsets{};
  uint64_t total_bytes = 0u;
  const size_t first = table ? 2u : 0u;
  for (size_t i = first; i < specs.size(); ++i) {
    descs[i] = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = specs[i].size.width,
                .Height = specs[i].size.height, .DepthOrArraySize = 1u, .MipLevels = 1u,
                .Format = specs[i].format, .SampleDesc = {1u, 0u}, .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    const auto info = device_->GetResourceAllocationInfo(0u, 1u, &descs[i]);
    const uint64_t align = std::max<uint64_t>(info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    total_bytes = (total_bytes + align - 1u) & ~(align - 1u);
    offsets[i] = total_bytes;
    total_bytes += info.SizeInBytes;
  }
  Microsoft::WRL::ComPtr<ID3D12Heap> heap;
  std::array<Texture, 4> created{};
  bool ok = SUCCEEDED(CreateFastTexHeap(device_.Get(), total_bytes, true, heap));
  if (ok) {
    heap->SetName(L"CaLibra person canvas heap");
    for (size_t i = first; i < specs.size(); ++i) {
      if (FAILED(device_->CreatePlacedResource(heap.Get(), offsets[i], &descs[i], COMPUTE_READ, nullptr,
                                               IID_PPV_ARGS(&created[i])))) { ok = false; break; }
      created[i]->SetName(specs[i].name);
    }
  }
  if (!ok) {
    if (!alloc_fail_logged_) {
      nr::Logf(nr::LogLevel::WARN, "PersonMask: failed to allocate canvas surfaces {}x{}", canvas_size.width, canvas_size.height);
      alloc_fail_logged_ = true;
    }
    return false;
  }
  canvas_heap_ = std::move(heap);
  for (size_t i = first; i < specs.size(); ++i) *specs[i].dst = std::move(created[i]);
  canvas_size_ = canvas_size;
  canvas_bytes_ = total_bytes;
  steady_index_ = 0u;
  steady_reset_pending_ = true;
  return true;
}

bool PersonMask::EnsureKeepSurfaces(nr::Size work_size) {
  if (keep_size_ == work_size && keep_reduce_ && keep_mean_ && keep_save_) return true;
  RetireKeepSurfaces();
  if (work_size.Empty()) return false;
  const nr::Size red_size = {DivCeil(work_size.width, 64u), DivCeil(work_size.height, 64u)};
  struct TexSpec { nr::Size size; DXGI_FORMAT format; const wchar_t* name; Texture* dst; };
  std::array<TexSpec, 3> specs = {{
      {red_size, DXGI_FORMAT_R32G32_FLOAT, L"CaLibra person keep reduce", &keep_reduce_},
      {{1u, 1u}, DXGI_FORMAT_R32_FLOAT, L"CaLibra person keep mean", &keep_mean_},
      {work_size, DXGI_FORMAT_R16G16B16A16_FLOAT, L"CaLibra person keep save", &keep_save_},
  }};
  std::array<D3D12_RESOURCE_DESC, 3> descs{};
  std::array<uint64_t, 3> offsets{};
  uint64_t total_bytes = 0u;
  for (size_t i = 0u; i < specs.size(); ++i) {
    descs[i] = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = specs[i].size.width,
                .Height = specs[i].size.height, .DepthOrArraySize = 1u, .MipLevels = 1u,
                .Format = specs[i].format, .SampleDesc = {1u, 0u}, .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    const auto info = device_->GetResourceAllocationInfo(0u, 1u, &descs[i]);
    const uint64_t align = std::max<uint64_t>(info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
    total_bytes = (total_bytes + align - 1u) & ~(align - 1u);
    offsets[i] = total_bytes;
    total_bytes += info.SizeInBytes;
  }
  Microsoft::WRL::ComPtr<ID3D12Heap> heap;
  std::array<Texture, 3> created{};
  bool ok = SUCCEEDED(CreateFastTexHeap(device_.Get(), total_bytes, true, heap));
  if (ok) {
    heap->SetName(L"CaLibra person keep heap");
    for (size_t i = 0u; i < specs.size(); ++i) {
      if (FAILED(device_->CreatePlacedResource(heap.Get(), offsets[i], &descs[i], COMPUTE_READ, nullptr,
                                               IID_PPV_ARGS(&created[i])))) { ok = false; break; }
      created[i]->SetName(specs[i].name);
    }
  }
  if (!ok) {
    if (!alloc_fail_logged_) {
      nr::Logf(nr::LogLevel::WARN, "PersonMask: failed to allocate keep surfaces {}x{}", work_size.width, work_size.height);
      alloc_fail_logged_ = true;
    }
    return false;
  }
  keep_heap_ = std::move(heap);
  for (size_t i = 0u; i < specs.size(); ++i) *specs[i].dst = std::move(created[i]);
  keep_size_ = work_size;
  keep_reduce_size_ = red_size;
  keep_bytes_ = total_bytes;
  return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE PersonMask::CpuDescriptor(uint32_t index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = shader_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * descriptor_size_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE PersonMask::GpuDescriptor(uint32_t index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE h = shader_heap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * descriptor_size_;
  return h;
}

void PersonMask::WriteShaderResource(uint32_t index, const View& view) {
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
  desc.Format = view.format;
  desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Texture2D.MipLevels = 1u;
  desc.Texture2D.PlaneSlice = view.plane_slice;
  device_->CreateShaderResourceView(view.resource, &desc, CpuDescriptor(index));
}

void PersonMask::WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
  desc.Format = format;
  desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  device_->CreateUnorderedAccessView(resource, nullptr, &desc, CpuDescriptor(index));
}

void PersonMask::WriteBufferUav(uint32_t index, ID3D12Resource* resource, uint32_t num_elements) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
  desc.Format = DXGI_FORMAT_R32_UINT;
  desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  desc.Buffer.FirstElement = 0u;
  desc.Buffer.NumElements = num_elements;
  device_->CreateUnorderedAccessView(resource, nullptr, &desc, CpuDescriptor(index));
}

void PersonMask::WriteTable(uint32_t base, std::initializer_list<View> srvs, std::initializer_list<View> uavs) {
  uint32_t idx = 0u;
  for (const View& v : srvs) {
    if (idx < SRV_COUNT) WriteShaderResource(base + idx++, v);
  }
  idx = 0u;
  for (const View& v : uavs) {
    if (idx < UAV_COUNT) WriteUnorderedAccess(base + SRV_COUNT + idx++, v.resource, v.format);
  }
}

void PersonMask::Dispatch(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso,
                          std::span<const std::byte> constants, uint32_t base, uint32_t groups_x, uint32_t groups_y) {
  ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(constants.size() / sizeof(uint32_t)), constants.data(), 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
  list->SetPipelineState(pso);
  list->Dispatch(groups_x, groups_y, 1u);
}

void PersonMask::DispatchIndirect(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso,
                                  std::span<const std::byte> constants, uint32_t base, uint64_t args_offset) {
  ID3D12DescriptorHeap* const heaps[] = {shader_heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(constants.size() / sizeof(uint32_t)), constants.data(), 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
  list->SetPipelineState(pso);
  list->ExecuteIndirect(dispatch_sig_.Get(), 1u, track_indirect_.Get(), args_offset, nullptr, 0u);
}

ID3D12Resource* PersonMask::RecordTableMask(ID3D12GraphicsCommandList* list, uint32_t slot,
                                            const PersonMaskParams& params, const DepthFormatInfo& fmt, nr::Rect rect) {
  const nr::Size depth_size{rect.width, rect.height};
  if (!EnsureTableMaskSurfaces(depth_size, params.canvas) || !EnsureCanvasSurfaces(params.canvas, true)) return nullptr;

  const auto& table = *params.table;
  const color::shader::PersonConstants cb = {
      .depth_x = rect.x,
      .depth_y = rect.y,
      .depth_width = rect.width,
      .depth_height = rect.height,
      .canvas_width = params.canvas.width,
      .canvas_height = params.canvas.height,
      .flags = CALIBRA_PERSON_FLAG_UNIT_PRESENCE | (params.depth_inverted ? CALIBRA_PERSON_FLAG_INVERTED : 0u),
      .jitter_x = std::isfinite(params.jitter_x) ? params.jitter_x : 0.f,
      .jitter_y = std::isfinite(params.jitter_y) ? params.jitter_y : 0.f,
      .detail = static_cast<float>(std::min(params.detail, 100u)) / 100.f,
      .light = static_cast<float>(std::min(params.light, 100u)) / 100.f,
      .extra0 = table.people_ids,
      .extra1 = table.hero_ids,
      .extra2 = std::exp2(table.far_log2),
  };
  const auto bytes = color::shader::Bytes(cb);
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT;
  const auto stamp = [&](uint32_t first, uint32_t last) {
    if (params.debug_queries == nullptr) return;
    for (uint32_t i = first; i <= last; ++i) list->EndQuery(params.debug_queries, D3D12_QUERY_TYPE_TIMESTAMP, i);
  };
  stamp(0u, 0u);
  Transition(list, table_mask_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, hero_mask_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(base + TABLE_LOOKUP,
             {{params.depth, fmt.stencil_srv, 1u}, {params.depth, fmt.depth_srv, 0u}},
             {{table_mask_.Get(), DXGI_FORMAT_R8_UNORM}, {hero_mask_.Get(), DXGI_FORMAT_R8_UNORM}});
  Dispatch(list, table_mask_pso_.Get(), bytes, base + TABLE_LOOKUP, DivCeil(rect.width, 32u), DivCeil(rect.height, 16u));
  Transition(list, table_mask_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, hero_mask_.Get(), UAV_STATE, COMPUTE_READ);
  stamp(1u, params.debug_detail ? 15u : 3u);

  Transition(list, control_mask_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, mask_r8_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, hero_depth_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(base + TABLE_STEADY,
             {{table_mask_.Get(), DXGI_FORMAT_R8_UNORM}, {}, {params.depth, fmt.depth_srv}, {}, {},
              {hero_mask_.Get(), DXGI_FORMAT_R8_UNORM}},
             {{}, {control_mask_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT}, {mask_r8_.Get(), DXGI_FORMAT_R8_UNORM},
              {hero_depth_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}});
  // Pass 16 uses extra0 to address legacy state. The table variant has unit presence.
  Dispatch(list, table_pack_pso_.Get(), bytes, base + TABLE_STEADY,
           DivCeil(params.canvas.width, 16u), DivCeil(params.canvas.height, 16u));
  Transition(list, control_mask_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, mask_r8_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, hero_depth_.Get(), UAV_STATE, COMPUTE_READ);
  stamp(params.debug_detail ? 16u : 4u, params.debug_detail ? 16u : 5u);

  active_table_ = params.table;
  active_adapt_ = false;
  logged_user_ids_ = {};
  last_use_ = params.mark;
  if (!logged_table_) {
    nr::Log(nr::LogLevel::INFO, "PersonMask: id table Wuthering Waves");
    logged_table_ = true;
  }
  return control_mask_.Get();
}

ID3D12Resource* PersonMask::RecordAdaptMask(ID3D12GraphicsCommandList* list, uint32_t slot,
                                            const PersonMaskParams& params, const DepthFormatInfo& fmt, nr::Rect rect) {
  const nr::Size depth_size{rect.width, rect.height};
  if (!EnsureTableMaskSurfaces(depth_size, params.canvas) || !EnsureAdaptDepthSurface(depth_size) ||
      !EnsureCanvasSurfaces(params.canvas, true)) {
    return nullptr;
  }

  color::shader::PersonAdaptConstants acb{};
  acb.base = {
      .depth_x = rect.x,
      .depth_y = rect.y,
      .depth_width = rect.width,
      .depth_height = rect.height,
      .canvas_width = params.canvas.width,
      .canvas_height = params.canvas.height,
      .flags = CALIBRA_PERSON_FLAG_UNIT_PRESENCE | (params.depth_inverted ? CALIBRA_PERSON_FLAG_INVERTED : 0u),
      .jitter_x = std::isfinite(params.jitter_x) ? params.jitter_x : 0.f,
      .jitter_y = std::isfinite(params.jitter_y) ? params.jitter_y : 0.f,
      .detail = static_cast<float>(std::min(params.detail, 100u)) / 100.f,
      .light = static_cast<float>(std::min(params.light, 100u)) / 100.f,
      .extra2 = ADAPT_FAR,
  };
  params.user_ids.FillBitmask(acb.id_bits);
  const auto adapt_bytes = color::shader::Bytes(acb);
  const auto base_bytes = color::shader::Bytes(acb.base);
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT;
  const auto stamp = [&](uint32_t idx) {
    if (params.debug_queries != nullptr) list->EndQuery(params.debug_queries, D3D12_QUERY_TYPE_TIMESTAMP, idx);
  };

  stamp(0u);
  // Pass 62: Full 8-bit user ID pick -> adapt_depth_ (R32F) + zero hero_mask_.
  Transition(list, adapt_depth_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, hero_mask_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(base + TABLE_ADAPT_PICK,
             {{params.depth, fmt.stencil_srv, 1u}, {params.depth, fmt.depth_srv, 0u}},
             {{adapt_depth_.Get(), DXGI_FORMAT_R32_FLOAT}, {hero_mask_.Get(), DXGI_FORMAT_R8_UNORM}});
  Dispatch(list, adapt_pick_pso_.Get(), adapt_bytes, base + TABLE_ADAPT_PICK,
           DivCeil(rect.width, 32u), DivCeil(rect.height, 16u));
  Transition(list, adapt_depth_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, hero_mask_.Get(), UAV_STATE, COMPUTE_READ);
  stamp(1u);

  // Pass 63: 8-direction enclosure hole-fill -> table_mask_ (R8_UNORM).
  Transition(list, table_mask_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(base + TABLE_ADAPT_ENCLOSE,
             {{adapt_depth_.Get(), DXGI_FORMAT_R32_FLOAT}, {params.depth, fmt.depth_srv, 0u}},
             {{table_mask_.Get(), DXGI_FORMAT_R8_UNORM}});
  Dispatch(list, adapt_enclose_pso_.Get(), adapt_bytes, base + TABLE_ADAPT_ENCLOSE,
           DivCeil(rect.width, 16u), DivCeil(rect.height, 16u));
  Transition(list, table_mask_.Get(), UAV_STATE, COMPUTE_READ);
  stamp(2u);

  // Pass 37: Shared table soften + pack -> control_mask_, mask_r8_, hero_depth_ (with hero == 0).
  Transition(list, control_mask_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, mask_r8_.Get(), COMPUTE_READ, UAV_STATE);
  Transition(list, hero_depth_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(base + TABLE_STEADY,
             {{table_mask_.Get(), DXGI_FORMAT_R8_UNORM}, {}, {params.depth, fmt.depth_srv}, {}, {},
              {hero_mask_.Get(), DXGI_FORMAT_R8_UNORM}},
             {{}, {control_mask_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT}, {mask_r8_.Get(), DXGI_FORMAT_R8_UNORM},
              {hero_depth_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}});
  Dispatch(list, table_pack_pso_.Get(), base_bytes, base + TABLE_STEADY,
           DivCeil(params.canvas.width, 16u), DivCeil(params.canvas.height, 16u));
  Transition(list, control_mask_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, mask_r8_.Get(), UAV_STATE, COMPUTE_READ);
  Transition(list, hero_depth_.Get(), UAV_STATE, COMPUTE_READ);
  stamp(3u);

  active_table_ = nullptr;
  active_adapt_ = true;
  last_use_ = params.mark;
  if (!(params.user_ids == logged_user_ids_)) {
    nr::Logf(nr::LogLevel::INFO, "PersonMask: user ids {}", FormatPersonIds(params.user_ids));
    logged_user_ids_ = params.user_ids;
  }
  return control_mask_.Get();
}

bool PersonMask::PrepareMany() {
  const auto state = many_build_.load(std::memory_order_acquire);
  if (state == BuildState::READY) return true;
  if (!IsReady() || state != BuildState::UNSTARTED) return false;
  many_build_.store(BuildState::BUILDING);
  try {
    many_worker_ = std::thread([this] {
      const D3D12_SHADER_BYTECODE shaders[] = {
          {g_person_many_rows_cs, sizeof(g_person_many_rows_cs)},
          {g_person_many_ground_cs, sizeof(g_person_many_ground_cs)},
          {g_person_many_grid_cs, sizeof(g_person_many_grid_cs)},
          {g_person_many_project_cs, sizeof(g_person_many_project_cs)},
          {g_person_many_hook_cs, sizeof(g_person_many_hook_cs)},
          {g_person_many_jump_cs, sizeof(g_person_many_jump_cs)},
          {g_person_many_count_cs, sizeof(g_person_many_count_cs)},
          {g_person_many_decide_cs, sizeof(g_person_many_decide_cs)},
          {g_person_many_paint_cs, sizeof(g_person_many_paint_cs)},
          {g_person_many_merge_cs, sizeof(g_person_many_merge_cs)},
          {g_person_many_near_cs, sizeof(g_person_many_near_cs)},
          {g_person_many_apply_cs, sizeof(g_person_many_apply_cs)},
          {g_person_near_project_cs, sizeof(g_person_near_project_cs)},
          {g_person_near_count_cs, sizeof(g_person_near_count_cs)},
          {g_person_near_decide_cs, sizeof(g_person_near_decide_cs)},
          {g_person_near_paint_cs, sizeof(g_person_near_paint_cs)},
      };
      bool ok = true;
      for (size_t i = 0; ok && i < std::size(shaders); ++i) {
        const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline = {.pRootSignature = root_signature_.Get(), .CS = shaders[i]};
        ok = SUCCEEDED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&many_pso_[i])));
      }
      if (!ok) nr::Log(nr::LogLevel::WARN, "PersonMask: many pipeline creation failed");
      many_build_.store(ok ? BuildState::READY : BuildState::FAILED, std::memory_order_release);
      if (!ok) {
        span_build_.store(BuildState::FAILED, std::memory_order_release);
        return;
      }
      span_build_.store(BuildState::BUILDING, std::memory_order_relaxed);
      const D3D12_SHADER_BYTECODE span_shaders[] = {
          {g_person_span_noise_cs, sizeof(g_person_span_noise_cs)},
          {g_person_span_det_cs, sizeof(g_person_span_det_cs)},
          {g_person_span_stage_cs, sizeof(g_person_span_stage_cs)},
          {g_person_span_fill_cs, sizeof(g_person_span_fill_cs)},
          {g_person_span_link_cs, sizeof(g_person_span_link_cs)},
      };
      bool span_ok = true;
      for (size_t i = 0; span_ok && i < std::size(span_shaders); ++i) {
        const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline = {.pRootSignature = root_signature_.Get(), .CS = span_shaders[i]};
        span_ok = SUCCEEDED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&span_pso_[i])));
      }
      if (!span_ok) nr::Log(nr::LogLevel::WARN, "PersonMask: span pipeline creation failed");
      span_build_.store(span_ok ? BuildState::READY : BuildState::FAILED, std::memory_order_release);
    });
  } catch (...) {
    many_build_.store(BuildState::FAILED);
    span_build_.store(BuildState::FAILED);
  }
  return false;
}

bool PersonMask::WaitManyForTest() {
  static_cast<void>(PrepareMany());
  if (many_worker_.joinable()) many_worker_.join();
  return many_build_.load() == BuildState::READY && span_build_.load() == BuildState::READY;
}

void PersonMask::RetireSpan() {
  span_active_ = false;
  span_reset_pending_ = true;
  if (!span_[0]) return;
  auto hold = [textures = std::move(span_)]() {};
  if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
  span_bytes_ = 0u;
  span_depth_ = {};
}

void PersonMask::RetireMany() {
  many_active_ = false;
  RetireSpan();
  if (!many_heap_) return;
  auto hold = [heap = std::move(many_heap_), textures = std::move(many_)]() {};
  if (!timeline_.IsComplete(last_use_)) timeline_.ReleaseAfter(last_use_, std::move(hold));
  many_bytes_ = 0;
  many_depth_ = many_canvas_ = {};
  RetireTableKeepSurfaces();
}

bool PersonMask::EnsureSpan(nr::Size depth) {
  if (span_depth_ == depth && span_[0]) return true;
  RetireSpan();
  const nr::Size half{DivCeil(depth.width, 2u), DivCeil(depth.height, 2u)};
  const nr::Size heads{DivCeil(depth.width, 32u), DivCeil(depth.height, 32u)};
  const auto rgba = DXGI_FORMAT_R32G32B32A32_FLOAT;
  const auto u = DXGI_FORMAT_R32_UINT;
  const struct { nr::Size size; DXGI_FORMAT format; uint32_t bytes; } specs[] = {
      {half, rgba, 16u}, {heads, rgba, 16u}, {{1u, 1u}, DXGI_FORMAT_R32G32_FLOAT, 8u},
      {depth, u, 4u}, {depth, u, 4u}, {depth, u, 4u}};
  for (size_t i = 0; i < std::size(specs); ++i) {
    span_[i] = CreateTexture(specs[i].size, specs[i].format, L"CaLibra span");
    if (!span_[i]) { RetireSpan(); return false; }
    span_bytes_ += specs[i].size.Pixels() * specs[i].bytes;
  }
  span_depth_ = depth;
  span_reset_pending_ = true;
  return true;
}

bool PersonMask::EnsureMany(nr::Size depth, nr::Size canvas) {
  if (many_depth_ == depth && many_canvas_ == canvas) return true;
  RetireMany();
  const D3D12_DESCRIPTOR_HEAP_DESC desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = MANY_TABLES_PER_SLOT * TABLE_SIZE * RING_SLOTS,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  if (FAILED(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&many_heap_)))) return false;
  const auto t = PersonTileSize(depth);
  const nr::Size grid{DivCeil(depth.width,t), DivCeil(depth.height,t)};
  const auto rgba = DXGI_FORMAT_R32G32B32A32_FLOAT;
  const auto u = DXGI_FORMAT_R32_UINT;
  const struct { nr::Size size; DXGI_FORMAT format; uint32_t bytes; } specs[] = {
      {grid, DXGI_FORMAT_R32_FLOAT, 4}, {{grid.height,1}, DXGI_FORMAT_R32G32_FLOAT, 8},
      {{1,1}, rgba,16}, {grid,rgba,16}, {grid,u,4}, {grid,u,4}, {{grid.width*grid.height,17},u,4},
      {grid,rgba,16}, {grid,rgba,16}, {grid,rgba,16}, {depth,DXGI_FORMAT_R32_FLOAT,4},
      {canvas,DXGI_FORMAT_R16G16B16A16_FLOAT,8}, {canvas,DXGI_FORMAT_R8_UNORM,1}, {canvas,rgba,16},
      {grid,rgba,16}, {grid,rgba,16}};
  for (size_t i=0; i<std::size(specs); ++i) {
    many_[i] = CreateTexture(specs[i].size, specs[i].format, L"CaLibra many");
    if (!many_[i]) { RetireMany(); return false; }
    many_bytes_ += specs[i].size.Pixels() * specs[i].bytes;
  }
  many_depth_ = depth;
  many_canvas_ = canvas;
  return true;
}

void PersonMask::RecordSpan(ID3D12GraphicsCommandList* list, uint32_t slot, color::shader::PersonConstants mc,
                            View depth, View motion, bool reset) {
  const auto w = mc.depth_width, h = mc.depth_height;
  if (reset || span_reset_pending_) mc.flags |= CALIBRA_PERSON_FLAG_RESET;
  auto view = [](const Texture& t) { return View{t.Get(), t->GetDesc().Format}; };
  const auto seeds = view(span_[0]), heads = view(span_[1]), meta = view(span_[2]);
  const auto hit = view(span_[3]), prev = view(span_[4]), hist = view(span_[5]);
  const auto err = view(track_field_ec_), main = view(pixel_closed_);
  const auto alpha = view(many_[10]), stats = view(many_[6]);
  const auto bytes = color::shader::Bytes(mc);
  const auto sw = DivCeil(w, 2u), sh = DivCeil(h, 2u);
  const auto gw = DivCeil(w, 32u), gh = DivCeil(h, 32u);
  auto run = [&](uint32_t step, std::initializer_list<View> inputs, std::initializer_list<View> outputs,
                 uint32_t gx, uint32_t gy) {
    const uint32_t base = (slot * MANY_TABLES_PER_SLOT + 20u + step) * TABLE_SIZE;
    WriteTable(base, inputs, outputs);
    for (auto o : outputs) if (o.resource) Transition(list, o.resource, COMPUTE_READ, UAV_STATE);
    Dispatch(list, span_pso_[step].Get(), bytes, base, gx, gy);
    for (auto o : outputs) if (o.resource) Transition(list, o.resource, UAV_STATE, COMPUTE_READ);
  };
  run(0u, {depth, err, motion, prev}, {meta}, 1u, 1u);
  run(1u, {depth, err, motion, meta}, {seeds, hit}, DivCeil(sw, 8u), DivCeil(sh, 8u));
  run(2u, {depth, err, {}, seeds}, {heads}, gw, gh);
  run(3u, {depth, err, motion, heads, meta, main}, {hit}, gw * 4u, gh * 4u);
  run(4u, {depth, err, motion, hit, prev, meta}, {hist, alpha, stats}, DivCeil(w, 8u), DivCeil(h, 8u));
  span_[4].Swap(span_[5]);
  span_reset_pending_ = false;
  span_active_ = true;
}

void PersonMask::RecordMany(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonMaskParams& params,
                            color::shader::PersonConstants cb, View depth, View motion, bool reset) {
  // Separate descriptor heap, allocated only for unlisted games with usable motion.
  shader_heap_.Swap(many_heap_);
  const auto index = [slot](uint32_t pass) {
    return (slot * MANY_TABLES_PER_SLOT + (pass >= 53u ? pass - 37u : pass - 41u)) * TABLE_SIZE;
  };
  auto view = [](const Texture& t) { return View{t.Get(), t->GetDesc().Format}; };
  auto v = [&](size_t i) { return view(many_[i]); };
  const auto low=v(0), rows=v(1), plane=v(2), grid=v(3), labels=v(4), linked=v(5), stats=v(6), tile=v(7);
  const auto old=v(8), next=v(9), alpha=v(10), ctrl=v(11), mask=v(12), hd=v(13), near_old=v(14), near_next=v(15);
  const auto flags=view(track_flags_), support=view(track_support_), main=view(pixel_closed_), prior=view(track_prior_);
  const auto w=cb.depth_width, h=cb.depth_height, t=PersonTileSize({w,h});
  const auto n=DivCeil(w,t), m=DivCeil(h,t);
  auto mc=cb;
  mc.tile_size=t; mc.tile_width=n; mc.tile_height=m;
  mc.canvas_width=cb.tile_height; mc.canvas_height=cb.extra1;
  mc.extra0=cb.tile_size; mc.extra1=cb.tile_width;
  mc.detail=cb.keep_light; mc.light=cb.keep_color;
  mc.frame_seconds=std::isfinite(params.frame_seconds)?std::clamp(params.frame_seconds,0.f,.1f):0.f;
  if (reset) mc.flags |= CALIBRA_PERSON_FLAG_RESET;
  auto run = [&](uint32_t pass, std::initializer_list<View> inputs, std::initializer_list<View> outputs,
                 uint32_t x=0, uint32_t y=0, bool bind=true) {
    if (bind) WriteTable(index(pass), inputs, outputs);
    for (auto o:outputs) if (o.resource) Transition(list,o.resource,COMPUTE_READ,UAV_STATE);
    Dispatch(list,many_pso_[pass-41].Get(),color::shader::Bytes(pass==50?cb:mc),index(pass),
             x?x:DivCeil(n,8),y?y:DivCeil(m,8));
    for (auto o:outputs) if (o.resource) Transition(list,o.resource,UAV_STATE,COMPUTE_READ);
  };
  run(41,{depth,main},{low,rows},m,1);
  run(42,{low,rows,prior},{plane},1,1);
  run(43,{depth,flags,main,plane,support},{grid,labels,linked,stats});
  run(44,{grid,old,motion,plane,prior},{tile,stats});
  for (unsigned i=0;i<12;++i) {
    run(45,{tile,labels},{linked},0,0,!i);
    run(46,{linked},{labels},0,0,!i);
  }
  run(47,{tile,grid,labels,plane,prior},{stats});
  run(48,{tile,labels,{},plane,view(track_decision_)},{next,stats});
  run(49,{depth,flags,next,plane,support,stats},{alpha},DivCeil(w,8),DivCeil(h,8));
  if (!isolate_near_) {
    run(53,{grid,near_old,motion,plane,prior,depth},{tile,labels,linked,stats});
    for (unsigned i=0;i<12;++i) {
      run(45,{tile,labels},{linked},0,0,false);
      run(46,{linked},{labels},0,0,false);
    }
    run(54,{tile,grid,labels,plane},{stats});
    run(55,{tile,labels,near_old,plane,view(track_decision_)},{near_next,stats});
    run(56,{depth,flags,near_next,plane,support,stats},{alpha},DivCeil(w,8),DivCeil(h,8));
  }
  span_active_ = false;
  if (!isolate_span_ && span_build_.load(std::memory_order_acquire) == BuildState::READY && EnsureSpan({w, h})) {
    RecordSpan(list, slot, mc, depth, motion, reset);
  } else if (span_[0]) {
    RetireSpan();
  }
  if (params.debug_queries && !params.debug_detail) list->EndQuery(params.debug_queries,D3D12_QUERY_TYPE_TIMESTAMP,4);
  run(50,{alpha,{},depth,{},view(control_mask_),view(mask_r8_),stats},{{},ctrl,mask,hd},
      DivCeil(cb.canvas_width,16),DivCeil(cb.canvas_height,16));
  shader_heap_.Swap(many_heap_);
  many_[8].Swap(many_[9]);
  if (!isolate_near_) many_[14].Swap(many_[15]);
  many_active_=true;
}

ID3D12Resource* PersonMask::RecordMask(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonMaskParams& params) {
  if (list == nullptr || slot >= RING_SLOTS || params.canvas.Empty()) return nullptr;
  if (IsReady()) {
    active_table_ = nullptr;
    active_adapt_ = false;
    many_active_ = false;
    span_active_ = false;
  }
  const D3D12_RESOURCE_DESC ddesc = params.depth ? params.depth->GetDesc() : D3D12_RESOURCE_DESC{};
  const DepthFormatInfo fmt = ResolveDepthFormat(ddesc.Format);
  const bool wants_table = params.table != nullptr && params.mode == 2u;
  const bool wants_adapt = params.table == nullptr && !params.user_ids.Empty();

  auto log_once = [&](std::string msg) {
    if (last_error_logged_ != msg) {
      nr::Log(nr::LogLevel::INFO, msg);
      last_error_logged_ = std::move(msg);
    }
  };

  if (params.depth == nullptr) {
    NoteSkipped();
    log_once("PersonMask: no depth buffer passed by DLSS, treating as no person detected");
    return nullptr;
  }
  if (ddesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || ddesc.SampleDesc.Count != 1u) {
    NoteSkipped();
    log_once(std::format("PersonMask: unsupported depth texture (dim={}, samples={}), treating as no person detected",
                         static_cast<int>(ddesc.Dimension), ddesc.SampleDesc.Count));
    return nullptr;
  }
  if ((ddesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u) {
    NoteSkipped();
    log_once(std::format("PersonMask: depth texture has DENY_SHADER_RESOURCE (format={}), treating as no person detected",
                         static_cast<int>(ddesc.Format)));
    return nullptr;
  }
  if (fmt.depth_srv == DXGI_FORMAT_UNKNOWN) {
    NoteSkipped();
    log_once(std::format("PersonMask: unsupported depth format {}, treating as no person detected",
                         static_cast<int>(ddesc.Format)));
    return nullptr;
  }
  nr::Rect rect = params.depth_region;
  if (rect.width == 0u || rect.height == 0u) {
    rect = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(ddesc.Width), .height = ddesc.Height};
  }
  if (uint64_t{rect.x} + rect.width > ddesc.Width || uint64_t{rect.y} + rect.height > ddesc.Height ||
      rect.width < 16u || rect.height < 16u) {
    NoteSkipped();
    log_once("PersonMask: depth subrect out of bounds or too small, treating as no person detected");
    return nullptr;
  }
  const nr::Size depth_size = {rect.width, rect.height};
  if ((wants_table || wants_adapt) && !fmt.has_stencil) {
    NoteSkipped();
    if (IsReady()) RetireMaskSurfaces();
    if (!no_stencil_logged_) {
      nr::Logf(nr::LogLevel::INFO, "PersonMask: depth {} has no stencil channel, person mask unavailable", fmt.name);
      no_stencil_logged_ = true;
    }
    return nullptr;
  }
  if (!EnsureReady(depth_size, params.canvas, wants_table || wants_adapt)) return nullptr;
  if (wants_table) {
    RetireMany();
    if (track_heap_ || depth_heap_) {
      RetireTrackSurfaces();
      RetireDepthSurfaces();
    }
    return RecordTableMask(list, slot, params, fmt, rect);
  }
  if (wants_adapt) {
    RetireMany();
    if (track_heap_ || depth_heap_) {
      RetireTrackSurfaces();
      RetireDepthSurfaces();
    }
    return RecordAdaptMask(list, slot, params, fmt, rect);
  }
  if (table_mask_ || adapt_depth_) {
    RetireTableMaskSurfaces();
    RetireTableKeepSurfaces();
  }
  if (!EnsureDepthSurfaces(depth_size) || !EnsureCanvasSurfaces(params.canvas)) {
    NoteSkipped();
    return nullptr;
  }

  // Validate optional motion vector texture. If absent, unreadable, or zero-scaled, fall back directly to fallback-2.
  bool has_motion = false;
  DXGI_FORMAT motion_srv = DXGI_FORMAT_UNKNOWN;
  nr::Rect mrect{};
  float mv_scale_x = 0.f;
  float mv_scale_y = 0.f;
  if (params.motion != nullptr && std::isfinite(params.motion_scale_x) && std::isfinite(params.motion_scale_y) &&
      (params.motion_scale_x != 0.f || params.motion_scale_y != 0.f)) {
    const D3D12_RESOURCE_DESC mdesc = params.motion->GetDesc();
    const DXGI_FORMAT mfmt = ResolveMotionFormat(mdesc.Format);
    if (mdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && mdesc.SampleDesc.Count == 1u &&
        (mdesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0u && mfmt != DXGI_FORMAT_UNKNOWN) {
      nr::Rect mr = params.motion_region;
      if (mr.width == 0u || mr.height == 0u) {
        mr = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(mdesc.Width), .height = mdesc.Height};
      }
      if (uint64_t{mr.x} + mr.width <= mdesc.Width && uint64_t{mr.y} + mr.height <= mdesc.Height &&
          mr.width >= 1u && mr.height >= 1u) {
        motion_srv = mfmt;
        mrect = mr;
        mv_scale_x = params.motion_scale_x * static_cast<float>(depth_size.width) / static_cast<float>(mr.width);
        mv_scale_y = params.motion_scale_y * static_cast<float>(depth_size.height) / static_cast<float>(mr.height);
        has_motion = true;
      }
    }
  }
  if (has_motion && !EnsureTrackSurfaces(depth_size)) {
    has_motion = false;
  }

  if (!logged_first_success_) {
    logged_first_success_ = true;
    nr::Logf(nr::LogLevel::INFO, "PersonMask: depth ready {} ({}x{}, {}, stencil {}, motion {})",
             fmt.name, depth_size.width, depth_size.height,
             params.depth_inverted ? "inverted" : "normal",
             fmt.has_stencil ? "yes" : "no",
             has_motion ? "yes" : "fallback");
  }

  const uint32_t T = PersonTileSize(depth_size);
  const bool do_reset = params.reset || reset_pending_;
  reset_pending_ = false;
  uint32_t flags = 0u;
  if (params.depth_inverted) flags |= CALIBRA_PERSON_FLAG_INVERTED;
  if (do_reset) flags |= CALIBRA_PERSON_FLAG_RESET;
  if (params.mode == 2u) flags |= CALIBRA_PERSON_FLAG_STENCIL_MODE;
  if (fmt.has_stencil) flags |= CALIBRA_PERSON_FLAG_HAS_STENCIL;

  const float frame_dt =
      (std::isfinite(params.frame_seconds) && params.frame_seconds > 0.f) ? params.frame_seconds : (1.f / 60.f);
  const float jx = std::isfinite(params.jitter_x) ? params.jitter_x : 0.f;
  const float jy = std::isfinite(params.jitter_y) ? params.jitter_y : 0.f;
  const color::shader::PersonConstants cb = {
      .depth_x = rect.x,
      .depth_y = rect.y,
      .depth_width = depth_size.width,
      .depth_height = depth_size.height,
      .tile_size = T,
      .tile_width = tile_grid_.width,
      .tile_height = tile_grid_.height,
      .canvas_width = params.canvas.width,
      .canvas_height = params.canvas.height,
      .flags = flags,
      .frame_seconds = frame_dt,
      .jitter_x = jx,
      .jitter_y = jy,
      .detail = static_cast<float>(std::min(params.detail, 100u)) / 100.f,
      .light = static_cast<float>(std::min(params.light, 100u)) / 100.f,
      .keep_light = 0.f,
      .keep_color = 0.f,
      .extra0 = 0u,
      .extra1 = 0u,
      .extra2 = 0.f,
  };
  const auto bytes = color::shader::Bytes(cb);
  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;

  auto stamp = [&](uint32_t idx) {
    if (params.debug_queries != nullptr && !params.debug_detail) {
      list->EndQuery(params.debug_queries, D3D12_QUERY_TYPE_TIMESTAMP, idx);
    }
  };
  auto dstamp = [&](uint32_t idx) {
    if (params.debug_queries != nullptr && params.debug_detail) {
      list->EndQuery(params.debug_queries, D3D12_QUERY_TYPE_TIMESTAMP, idx);
    }
  };
  auto batch_transition = [&](std::initializer_list<D3D12_RESOURCE_BARRIER> bs) {
    if (bs.size() > 0u) list->ResourceBarrier(static_cast<UINT>(bs.size()), bs.begin());
  };
  auto tr = [](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    b.Transition = {.pResource = r, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                    .StateBefore = before, .StateAfter = after};
    return b;
  };
  const bool many_timer = params.debug_queries && has_motion && params.mode == 2u && !params.table;
  stamp(0u);
  dstamp(0u);

  if (has_motion) {
    const uint32_t prev_idx = track_prev_index_;
    const uint32_t cur_idx = 1u - prev_idx;
    const bool track_reset = do_reset || track_reset_pending_;
    const bool track_init = track_init_pending_;
    const float prev_jx = track_reset ? jx : track_prev_jitter_x_;
    const float prev_jy = track_reset ? jy : track_prev_jitter_y_;
    uint32_t tflags = 0u;
    if (params.depth_inverted) tflags |= CALIBRA_PERSON_FLAG_INVERTED;
    if (track_reset) tflags |= CALIBRA_PERSON_FLAG_RESET;

    const color::shader::PersonConstants tcb = {
        .depth_x = rect.x,
        .depth_y = rect.y,
        .depth_width = depth_size.width,
        .depth_height = depth_size.height,
        .tile_size = T,
        .tile_width = tile_grid_.width,
        .tile_height = tile_grid_.height,
        .canvas_width = mrect.width,
        .canvas_height = mrect.height,
        .flags = tflags,
        .frame_seconds = frame_dt,
        .jitter_x = jx,
        .jitter_y = jy,
        .detail = mv_scale_x,
        .light = mv_scale_y,
        .keep_light = prev_jx,
        .keep_color = prev_jy,
        .extra0 = mrect.x,
        .extra1 = mrect.y,
        .extra2 = 0.f,
    };
    const auto tbytes = color::shader::Bytes(tcb);
    const uint32_t sum_w = DivCeil(depth_size.width, T);
    const uint32_t sum_h = DivCeil(depth_size.height, T);

    // T1: Skip (19, 1-bit prev_hi_bits) -> Parallel fetch+depth_bins (26) -> 512t init (20) -> 6x Multi-SM IRLS (17+18) -> 512t noise (21).
    batch_transition({tr(track_skip_cnt_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_SKIP,
               {{params.motion, motion_srv, 0u}, {track_hi_bits_[prev_idx].Get(), DXGI_FORMAT_R16_UINT, 0u}},
               {{track_skip_cnt_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    Dispatch(list, skip_pso_.Get(), tbytes, slot_base + TABLE_SKIP,
             DivCeil(depth_size.width, 16u), DivCeil(depth_size.height, 64u));
    dstamp(1u);

    batch_transition({tr(track_skip_cnt_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_sample_pos_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_sample_vel_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_lev_bins_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_FETCH,
               {{params.motion, motion_srv, 0u},
                {track_hi_bits_[prev_idx].Get(), DXGI_FORMAT_R16_UINT, 0u},
                {params.depth, fmt.depth_srv, 0u},
                {track_skip_cnt_.Get(), DXGI_FORMAT_R32_UINT, 0u}},
               {{track_sample_pos_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_sample_vel_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_lev_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    Dispatch(list, fetch_pso_.Get(), tbytes, slot_base + TABLE_FETCH, track_groups_, 1u);
    dstamp(2u);

    // 512t init (20) -> 6x Multi-SM 256t IRLS (17+18) -> 512t noise (21).
    batch_transition({tr(track_sample_pos_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_sample_vel_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_skip_cnt_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_coeff_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_partial_.Get(), COMPUTE_READ, UAV_STATE)});
    UavBarrier(list, track_lev_bins_.Get());
    WriteTable(slot_base + TABLE_SAMPLE,
               {{track_sample_pos_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_sample_vel_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}},
               {{track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_skip_cnt_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {track_lev_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    Dispatch(list, sample_pso_.Get(), tbytes, slot_base + TABLE_SAMPLE, 1u, 1u);

    WriteTable(slot_base + TABLE_FIT_BUILD,
               {{track_sample_pos_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_sample_vel_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}},
               {{track_partial_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}});
    WriteTable(slot_base + TABLE_FIT_SOLVE, {},
               {{track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_partial_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}});
    auto fcb = tcb;
    fcb.extra1 = track_fit_groups_;
    for (uint32_t iter = 0u; iter < 6u; ++iter) {
      fcb.extra0 = iter;
      const auto fbytes = color::shader::Bytes(fcb);
      UavBarrier(list, track_coeff_.Get());
      Dispatch(list, fit_build_pso_.Get(), fbytes, slot_base + TABLE_FIT_BUILD, track_fit_groups_, 1u);
      UavBarrier(list, track_partial_.Get());
      Dispatch(list, fit_solve_pso_.Get(), fbytes, slot_base + TABLE_FIT_SOLVE, 1u, 1u);
    }

    UavBarrier(list, track_coeff_.Get());
    WriteTable(slot_base + TABLE_NOISE,
               {{track_sample_pos_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_sample_vel_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}},
               {{track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}});
    Dispatch(list, noise_pso_.Get(), tbytes, slot_base + TABLE_NOISE, 1u, 1u);
    dstamp(3u);
    stamp(1u);

    // T2: Carry + flags_score + core_bins (22) -> Score (23) -> Blur (24) -> Fused choose+core (25)
    //     -> Join (28) -> 512t Region (29).
    batch_transition({tr(track_skip_cnt_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_lev_bins_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_partial_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_coeff_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_lq_[cur_idx].Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_field_ec_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_core_bins_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_flags_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_CARRY,
               {{params.motion, motion_srv, 0u},
                {track_lq_[prev_idx].Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_p_[prev_idx].Get(), DXGI_FORMAT_R16_FLOAT, 0u},
                {params.depth, fmt.depth_srv, 0u},
                {track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}},
               {{track_lq_[cur_idx].Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_field_ec_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_core_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {track_flags_.Get(), DXGI_FORMAT_R8G8_UINT, 0u}});
    Dispatch(list, carry_pso_.Get(), tbytes, slot_base + TABLE_CARRY,
             DivCeil(depth_size.width, 16u), DivCeil(depth_size.height, 16u));
    dstamp(4u);

    batch_transition({tr(track_lq_[cur_idx].Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_field_ec_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_flags_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_summary_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_support_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_SCORE,
               {{track_lq_[cur_idx].Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_flags_.Get(), DXGI_FORMAT_R8G8_UINT, 0u}},
               {{track_summary_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_support_.Get(), DXGI_FORMAT_R8_UINT, 0u}});
    Dispatch(list, score_pso_.Get(), tbytes, slot_base + TABLE_SCORE, sum_w, sum_h);
    dstamp(5u);

    batch_transition({tr(track_summary_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_support_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_total_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_BLUR,
               {{track_summary_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}},
               {{track_total_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}});
    Dispatch(list, blur_pso_.Get(), tbytes, slot_base + TABLE_BLUR,
             DivCeil(tile_grid_.width, 8u), DivCeil(tile_grid_.height, 8u));
    dstamp(6u);

    batch_transition({tr(track_total_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_decision_.Get(), COMPUTE_READ, UAV_STATE)});
    UavBarrier(list, track_core_bins_.Get());
    WriteTable(slot_base + TABLE_CHOOSE,
               {{track_summary_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_total_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_coeff_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}},
               {{track_decision_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_core_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    Dispatch(list, choose_pso_.Get(), tbytes, slot_base + TABLE_CHOOSE, 1u, 1u);
    dstamp(7u);

    batch_transition({tr(track_core_bins_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_decision_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_joined_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_layer_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_JOIN,
               {{track_lq_[cur_idx].Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_field_ec_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_support_.Get(), DXGI_FORMAT_R8_UINT, 0u},
                {track_decision_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_flags_.Get(), DXGI_FORMAT_R8G8_UINT, 0u}},
               {{track_joined_.Get(), DXGI_FORMAT_R8_UNORM, 0u},
                {track_layer_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}});
    Dispatch(list, join_pso_.Get(), tbytes, slot_base + TABLE_JOIN, sum_w, sum_h);
    dstamp(8u);

    batch_transition({tr(track_joined_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_layer_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_zone_ref_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_region_st_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_REGION,
               {{track_summary_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_layer_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_decision_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{track_zone_ref_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_region_st_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}});
    Dispatch(list, region_pso_.Get(), tbytes, slot_base + TABLE_REGION, 1u, 1u);
    dstamp(9u);
    stamp(2u);

    // T3: Fused decay+finish+level_bins+hi_bits (Pass 31) -> Track state + indirect args (Pass 33).
    batch_transition({tr(track_zone_ref_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_region_st_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_p_[cur_idx].Get(), COMPUTE_READ, UAV_STATE),
                      tr(pixel_closed_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_stand_buf_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_lev_bins_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_hi_bits_[cur_idx].Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_FINISH,
               {{track_lq_[cur_idx].Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_field_ec_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u},
                {track_support_.Get(), DXGI_FORMAT_R8_UINT, 0u},
                {track_joined_.Get(), DXGI_FORMAT_R8_UNORM, 0u},
                {track_flags_.Get(), DXGI_FORMAT_R8G8_UINT, 0u},
                {track_zone_ref_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {track_region_st_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{track_p_[cur_idx].Get(), DXGI_FORMAT_R16_FLOAT, 0u},
                {pixel_closed_.Get(), DXGI_FORMAT_R8_UNORM, 0u},
                {track_stand_buf_.Get(), DXGI_FORMAT_R16_FLOAT, 0u},
                {track_lev_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {track_hi_bits_[cur_idx].Get(), DXGI_FORMAT_R16_UINT, 0u}});
    Dispatch(list, finish_pso_.Get(), tbytes, slot_base + TABLE_FINISH,
             DivCeil(depth_size.width, 16u), DivCeil(depth_size.height, 16u));
    dstamp(10u);

    auto lcb = tcb;
    lcb.extra1 = track_init ? 1u : 0u;
    const auto lbytes = color::shader::Bytes(lcb);
    batch_transition({tr(track_stand_buf_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_prior_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(state_tex_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_indirect_.Get(), D3D12_RESOURCE_STATE_COMMON, UAV_STATE)});
    UavBarrier(list, track_lev_bins_.Get());
    WriteTable(slot_base + TABLE_TRACK_STATE,
               {{track_region_st_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_lev_bins_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    WriteBufferUav(slot_base + TABLE_TRACK_STATE + SRV_COUNT + 3u, track_indirect_.Get(), 15u);
    Dispatch(list, track_state_pso_.Get(), lbytes, slot_base + TABLE_TRACK_STATE, 1u, 1u);
    dstamp(11u);

    // T4: ExecuteIndirect Fallback 1 (stand) & Fallback 2 (depth) - zero GPU launches when unneeded!
    auto fb_cb = cb;
    fb_cb.extra0 = 1u;
    const auto fb_bytes = color::shader::Bytes(fb_cb);
    batch_transition({tr(track_lev_bins_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_prior_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(state_tex_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_indirect_.Get(), UAV_STATE, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
                      tr(tiles_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_zone_ref_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_TILES,
               {{params.depth, fmt.depth_srv, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_stand_buf_.Get(), DXGI_FORMAT_R16_FLOAT, 0u}},
               {{tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_zone_ref_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}});
    DispatchIndirect(list, tiles_pso_.Get(), fb_bytes, slot_base + TABLE_TILES, 0u);
    dstamp(12u);

    batch_transition({tr(tiles_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_zone_ref_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_prior_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(track_stand_st_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(tile_bits_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_STAND_SOLVE,
               {{tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_zone_ref_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}},
               {{track_stand_st_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}});
    DispatchIndirect(list, stand_solve_pso_.Get(), fb_bytes, slot_base + TABLE_STAND_SOLVE, 12u);
    dstamp(13u);

    batch_transition({tr(track_prior_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_stand_st_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(tile_bits_.Get(), UAV_STATE, COMPUTE_READ)});
    UavBarrier(list, track_hi_bits_[cur_idx].Get());
    UavBarrier(list, track_p_[cur_idx].Get());
    UavBarrier(list, pixel_closed_.Get());
    WriteTable(slot_base + TABLE_STAND_PAINT,
               {{params.depth, fmt.depth_srv, 0u},
                {tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {track_stand_st_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_stand_buf_.Get(), DXGI_FORMAT_R16_FLOAT, 0u}},
               {{track_p_[cur_idx].Get(), DXGI_FORMAT_R16_FLOAT, 0u},
                {pixel_closed_.Get(), DXGI_FORMAT_R8_UNORM, 0u},
                {track_hi_bits_[cur_idx].Get(), DXGI_FORMAT_R16_UINT, 0u}});
    DispatchIndirect(list, stand_paint_pso_.Get(), fb_bytes, slot_base + TABLE_STAND_PAINT, 24u);
    dstamp(14u);

    batch_transition({tr(track_p_[cur_idx].Get(), UAV_STATE, COMPUTE_READ),
                      tr(track_hi_bits_[cur_idx].Get(), UAV_STATE, COMPUTE_READ),
                      tr(state_tex_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(tile_bits_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_SOLVE,
               {{tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    DispatchIndirect(list, solve_pso_.Get(), fb_bytes, slot_base + TABLE_SOLVE, 36u);

    batch_transition({tr(state_tex_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(tile_bits_.Get(), UAV_STATE, COMPUTE_READ)});
    UavBarrier(list, pixel_closed_.Get());
    WriteTable(slot_base + TABLE_PAINT,
               {{params.depth, fmt.depth_srv, 0u},
                {tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {track_prior_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{pixel_closed_.Get(), DXGI_FORMAT_R8_UNORM, 0u}});
    DispatchIndirect(list, paint_pso_.Get(), fb_bytes, slot_base + TABLE_PAINT, 48u);
    batch_transition({tr(track_indirect_.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COMMON)});
    dstamp(15u);
    if (!many_timer) stamp(3u);

    track_prev_index_ = cur_idx;
    track_prev_jitter_x_ = jx;
    track_prev_jitter_y_ = jy;
    track_init_pending_ = false;
    track_reset_pending_ = false;
  } else {
    track_reset_pending_ = true;
    // Direct Fallback 2 (depth-only path when motion is unavailable).
    batch_transition({tr(tiles_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_TILES,
               {{params.depth, fmt.depth_srv, 0u}},
               {{tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}});
    Dispatch(list, tiles_pso_.Get(), bytes, slot_base + TABLE_TILES, tile_grid_.width, tile_grid_.height);
    stamp(1u);

    batch_transition({tr(tiles_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(state_tex_.Get(), COMPUTE_READ, UAV_STATE),
                      tr(tile_bits_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_SOLVE,
               {{tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u}});
    Dispatch(list, solve_pso_.Get(), bytes, slot_base + TABLE_SOLVE, 1u, 1u);
    stamp(2u);

    batch_transition({tr(state_tex_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(tile_bits_.Get(), UAV_STATE, COMPUTE_READ),
                      tr(pixel_closed_.Get(), COMPUTE_READ, UAV_STATE)});
    WriteTable(slot_base + TABLE_PAINT,
               {{params.depth, fmt.depth_srv, 0u},
                {tiles_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u},
                {tile_bits_.Get(), DXGI_FORMAT_R32_UINT, 0u},
                {state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
               {{pixel_closed_.Get(), DXGI_FORMAT_R8_UNORM, 0u}});
    Dispatch(list, paint_pso_.Get(), bytes, slot_base + TABLE_PAINT,
             DivCeil(depth_size.width, 16u), DivCeil(depth_size.height, 16u));
    if (!many_timer) stamp(3u);
  }

  // 4. Fused dejitter + bilinear + 2x 5x5 box mean + Steady Lead() averaging + presence weighting + pack.
  const bool steady_reset = do_reset || steady_reset_pending_ || !has_motion;
  const uint32_t s_prev = steady_index_;
  const uint32_t s_cur = 1u - s_prev;
  uint32_t sflags = 0u;
  if (params.depth_inverted) sflags |= CALIBRA_PERSON_FLAG_INVERTED;
  if (steady_reset) sflags |= CALIBRA_PERSON_FLAG_RESET;
  const color::shader::PersonConstants scb = {
      .depth_x = rect.x,
      .depth_y = rect.y,
      .depth_width = depth_size.width,
      .depth_height = depth_size.height,
      .tile_size = has_motion ? mrect.x : 0u,
      .tile_width = has_motion ? mrect.y : 0u,
      .tile_height = has_motion ? mrect.width : 1u,
      .canvas_width = params.canvas.width,
      .canvas_height = params.canvas.height,
      .flags = sflags,
      .frame_seconds = frame_dt,
      .jitter_x = jx,
      .jitter_y = jy,
      .detail = cb.detail,
      .light = cb.light,
      .keep_light = has_motion ? mv_scale_x : 0.f,
      .keep_color = has_motion ? mv_scale_y : 0.f,
      .extra0 = 0u,
      .extra1 = has_motion ? mrect.height : 1u,
      .extra2 = 0.f,
  };
  batch_transition({tr(pixel_closed_.Get(), UAV_STATE, COMPUTE_READ),
                    tr(steady_hist_[s_cur].Get(), COMPUTE_READ, UAV_STATE),
                    tr(control_mask_.Get(), COMPUTE_READ, UAV_STATE),
                    tr(mask_r8_.Get(), COMPUTE_READ, UAV_STATE)});
  WriteTable(slot_base + TABLE_STEADY,
             {{pixel_closed_.Get(), DXGI_FORMAT_R8_UNORM, 0u},
              {steady_hist_[s_prev].Get(), DXGI_FORMAT_R16_FLOAT, 0u},
              {params.depth, fmt.depth_srv, 0u},
              {has_motion ? params.motion : nullptr, has_motion ? motion_srv : DXGI_FORMAT_R16G16_FLOAT, 0u},
              {state_tex_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT, 0u}},
             {{steady_hist_[s_cur].Get(), DXGI_FORMAT_R16_FLOAT, 0u},
              {control_mask_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 0u},
              {mask_r8_.Get(), DXGI_FORMAT_R8_UNORM, 0u}});
  Dispatch(list, steady_pso_.Get(), color::shader::Bytes(scb), slot_base + TABLE_STEADY,
           DivCeil(params.canvas.width, 16u), DivCeil(params.canvas.height, 16u));
  batch_transition({tr(steady_hist_[s_cur].Get(), UAV_STATE, COMPUTE_READ),
                    tr(control_mask_.Get(), UAV_STATE, COMPUTE_READ),
                    tr(mask_r8_.Get(), UAV_STATE, COMPUTE_READ)});
  steady_index_ = s_cur;
  steady_reset_pending_ = false;
  dstamp(16u);
  if (many_timer) stamp(3u);
  const bool many = has_motion && params.mode == 2u && !params.table && !isolate_tracker_;
  const bool resize = many_depth_ != depth_size || many_canvas_ != params.canvas;
  if (many && PrepareMany() && EnsureMany(depth_size, params.canvas)) {
    RecordMany(list,slot,params,scb,{params.depth,fmt.depth_srv},{params.motion,motion_srv},steady_reset || resize);
  } else {
    RetireMany();
    stamp(4u);
  }
  stamp(5u);

  last_use_ = params.mark;
  return many_active_ ? many_[11].Get() : control_mask_.Get();
}

void PersonMask::RecordManyKeep(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonKeepParams& params,
                               color::shader::PersonConstants cb) {
  const auto bytes = color::shader::Bytes(cb);
  const auto canvas_x = DivCeil(params.size.width, 32u);
  const auto canvas_y = DivCeil(params.size.height, 16u);
  const View field{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT};
  const View backup{keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT};
  const View primary{mask_r8_.Get(), DXGI_FORMAT_R8_UNORM};
  const View merged{MaskR8Tex(), DXGI_FORMAT_R8_UNORM};
  const View blocks{keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT};
  const View mean{keep_mean_.Get(), DXGI_FORMAT_R32_FLOAT};
  const View hero_depth{many_[13].Get(), DXGI_FORMAT_R32G32B32A32_FLOAT};
  const View people{table_reduce_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT};
  const View hero_blocks{hero_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT};
  const View local{table_near_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT};
  const View plane{many_[2].Get(), DXGI_FORMAT_R32G32B32A32_FLOAT};

  shader_heap_.Swap(many_heap_);
  uint32_t table = (slot * MANY_TABLES_PER_SLOT + 10u) * TABLE_SIZE;
  const auto run = [&](ID3D12PipelineState* pso, std::span<const std::byte> constants,
                       std::initializer_list<View> inputs, std::initializer_list<View> outputs,
                       uint32_t x, uint32_t y) {
    WriteTable(table, inputs, outputs);
    Dispatch(list, pso, constants, table, x, y);
    table += TABLE_SIZE;
  };

  // Keep the original primary reduction and mean, then expand the backup to the merged mask.
  Transition(list, hero_blocks.resource, COMPUTE_READ, UAV_STATE);
  Transition(list, backup.resource, COMPUTE_READ, UAV_STATE);
  run(keep_reduce_pso_.Get(), bytes, {field, primary}, {hero_blocks, backup},
      keep_reduce_size_.width, keep_reduce_size_.height);
  Transition(list, hero_blocks.resource, UAV_STATE, COMPUTE_READ);
  Transition(list, mean.resource, COMPUTE_READ, UAV_STATE);
  run(keep_sum_pso_.Get(), bytes, {hero_blocks}, {mean}, 1u, 1u);
  Transition(list, mean.resource, UAV_STATE, COMPUTE_READ);

  // Step 38 also emits the table-path hero reduction. Use the merged blocks for the
  // original apply's empty-block guard, while the primary R8 mask still selects each write.
  UavBarrier(list, backup.resource);
  Transition(list, hero_blocks.resource, COMPUTE_READ, UAV_STATE);
  Transition(list, blocks.resource, COMPUTE_READ, UAV_STATE);
  Transition(list, people.resource, COMPUTE_READ, UAV_STATE);
  run(table_reduce_pso_.Get(), bytes, {field, merged, hero_depth}, {blocks, backup, people, hero_blocks},
      keep_reduce_size_.width, keep_reduce_size_.height);
  Transition(list, backup.resource, UAV_STATE, COMPUTE_READ);
  Transition(list, blocks.resource, UAV_STATE, COMPUTE_READ);
  Transition(list, people.resource, UAV_STATE, COMPUTE_READ);
  Transition(list, hero_blocks.resource, UAV_STATE, COMPUTE_READ);

  cb.tile_size = PersonTileSize(many_depth_);
  cb.depth_height = many_depth_.height;
  Transition(list, local.resource, COMPUTE_READ, UAV_STATE);
  run(many_pso_[10].Get(), color::shader::Bytes(cb), {people, {}, plane}, {{}, local}, 1u, 1u);
  Transition(list, local.resource, UAV_STATE, COMPUTE_READ);

  Transition(list, field.resource, COMPUTE_READ, UAV_STATE);
  const bool original = params.amount == 100u && params.bright == 0.f;
  run(original ? keep_apply_pso_.Get() : amount_pso_.Get(), bytes,
      {backup, primary, blocks, mean}, {field}, canvas_x, canvas_y);
  UavBarrier(list, field.resource);
  run(many_pso_[11].Get(), bytes, {backup, merged, blocks, mean, hero_depth, local}, {field}, canvas_x, canvas_y);
  Transition(list, field.resource, UAV_STATE, COMPUTE_READ);
  shader_heap_.Swap(many_heap_);
}

bool PersonMask::RecordKeep(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonKeepParams& params) {
  if (!IsReady() || list == nullptr || slot >= RING_SLOTS || params.change == nullptr || params.control_mask == nullptr ||
      params.size.Empty() || (params.keep_light == 0u && params.keep_color == 0u && params.amount == 100u && params.bright == 0.f) || !MaskR8Tex()) {
    return false;
  }
  if (!EnsureKeepSurfaces(params.size)) return false;
  const bool many = many_active_ && params.keep_light > 0u;
  const bool table = (active_table_ != nullptr || active_adapt_) && params.keep_light > 0u;
  if ((table || many) && !EnsureTableKeepSurfaces()) return false;

  const color::shader::PersonConstants cb = {
      .canvas_width = params.size.width,
      .canvas_height = params.size.height,
      .detail = 1.f - static_cast<float>(params.amount) / 100.f,
      .light = params.bright == 0.f ? 0.f : std::log2(1.f + params.bright / 100.f),
      .keep_light = static_cast<float>(std::min(params.keep_light, 100u)) / 100.f,
      .keep_color = static_cast<float>(std::min(params.keep_color, 100u)) / 100.f,
      .extra0 = keep_reduce_size_.width,
      .extra1 = keep_reduce_size_.height,
      .extra2 = table ? (active_table_ ? active_table_->height_scale : ADAPT_HEIGHT_SCALE) : 0.f,
  };
  if (many) {
    RecordManyKeep(list, slot, params, cb);
    last_use_ = params.mark;
    return true;
  }
  const auto bytes = color::shader::Bytes(cb);
  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;

  auto tr = [](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    b.Transition = {.pResource = r, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                    .StateBefore = before, .StateAfter = after};
    return b;
  };
  // 1. Reduce over 64x64 blocks and save originals for M > 0 pixels into keep_save_.
  const D3D12_RESOURCE_BARRIER b0[] = {
      tr(keep_reduce_.Get(), COMPUTE_READ, UAV_STATE),
      tr(keep_save_.Get(), COMPUTE_READ, UAV_STATE),
  };
  list->ResourceBarrier(2u, b0);
  if (table) {
    Transition(list, table_reduce_.Get(), COMPUTE_READ, UAV_STATE);
    Transition(list, hero_reduce_.Get(), COMPUTE_READ, UAV_STATE);
    WriteTable(slot_base + TABLE_KEEP_REDUCE,
               {{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT}, {MaskR8Tex(), DXGI_FORMAT_R8_UNORM},
                {hero_depth_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}},
               {{keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}, {keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT},
                {table_reduce_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}, {hero_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}});
  } else {
    WriteTable(slot_base + TABLE_KEEP_REDUCE,
               {{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT}, {MaskR8Tex(), DXGI_FORMAT_R8_UNORM}},
               {{keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}, {keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT}});
  }
  Dispatch(list, table ? table_reduce_pso_.Get() : keep_reduce_pso_.Get(), bytes, slot_base + TABLE_KEEP_REDUCE,
           keep_reduce_size_.width, keep_reduce_size_.height);

  // 2. Final mean reduction (when keep_light > 0) and transition params.change to UAV for in-place apply.
  if (params.keep_light > 0u) {
    const D3D12_RESOURCE_BARRIER b1[] = {
        tr(keep_reduce_.Get(), UAV_STATE, COMPUTE_READ),
        tr(keep_save_.Get(), UAV_STATE, COMPUTE_READ),
        tr(keep_mean_.Get(), COMPUTE_READ, UAV_STATE),
        tr(params.change, COMPUTE_READ, UAV_STATE),
    };
    list->ResourceBarrier(4u, b1);
    if (table) {
      Transition(list, table_reduce_.Get(), UAV_STATE, COMPUTE_READ);
      Transition(list, hero_reduce_.Get(), UAV_STATE, COMPUTE_READ);
      Transition(list, table_near_.Get(), COMPUTE_READ, UAV_STATE);
      WriteTable(slot_base + TABLE_KEEP_NEAR,
                 {{table_reduce_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}, {hero_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}},
                 {{keep_mean_.Get(), DXGI_FORMAT_R32_FLOAT}, {table_near_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}});
      Dispatch(list, table_near_pso_.Get(), bytes, slot_base + TABLE_KEEP_NEAR, 1u, 1u);
      Transition(list, table_near_.Get(), UAV_STATE, COMPUTE_READ);
    } else {
      WriteTable(slot_base + TABLE_KEEP_SUM,
                 {{keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}}, {{keep_mean_.Get(), DXGI_FORMAT_R32_FLOAT}});
      Dispatch(list, keep_sum_pso_.Get(), bytes, slot_base + TABLE_KEEP_SUM, 1u, 1u);
    }

    const D3D12_RESOURCE_BARRIER b2[] = {tr(keep_mean_.Get(), UAV_STATE, COMPUTE_READ)};
    list->ResourceBarrier(1u, b2);
  } else {
    const D3D12_RESOURCE_BARRIER b1[] = {
        tr(keep_reduce_.Get(), UAV_STATE, COMPUTE_READ),
        tr(keep_save_.Get(), UAV_STATE, COMPUTE_READ),
        tr(params.change, COMPUTE_READ, UAV_STATE),
    };
    list->ResourceBarrier(3u, b1);
  }

  // 3. Apply keep-light / keep-color in-place onto params.change (only M > 0 pixels touched).
  if (table) {
    WriteTable(slot_base + TABLE_KEEP_APPLY,
               {{keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT}, {MaskR8Tex(), DXGI_FORMAT_R8_UNORM},
                {keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}, {keep_mean_.Get(), DXGI_FORMAT_R32_FLOAT},
                {hero_depth_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}, {table_near_.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT}},
               {{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT}});
  } else {
    WriteTable(slot_base + TABLE_KEEP_APPLY,
               {{keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT}, {MaskR8Tex(), DXGI_FORMAT_R8_UNORM},
                {keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT}, {keep_mean_.Get(), DXGI_FORMAT_R32_FLOAT}},
               {{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT}});
  }
  const bool original = params.amount == 100u && params.bright == 0.f;
  ID3D12PipelineState* pso = original ? keep_apply_pso_.Get() : amount_pso_.Get();
  if (table) pso = table_apply_pso_.Get();
  Dispatch(list, pso, bytes, slot_base + TABLE_KEEP_APPLY,
           DivCeil(params.size.width, 32u), DivCeil(params.size.height, 16u));
  Transition(list, params.change, UAV_STATE, COMPUTE_READ);

  last_use_ = params.mark;
  return true;
}

ID3D12Resource* PersonMask::RecordBackground(ID3D12GraphicsCommandList* list, uint32_t slot, uint32_t amount,
                                             ID3D12Resource* user_mask, DXGI_FORMAT format) {
  if (amount == 100u) {
    RetireBackground();
    return nullptr;
  }
  if (!list || slot >= RING_SLOTS || !IsReady() || !MaskR8Tex()) return nullptr;
  if (!background_) background_ = CreateTexture(canvas_size_, DXGI_FORMAT_R8_UNORM, L"CaLibra person background");
  if (!background_) return nullptr;
  const color::shader::PersonConstants cb = {
      .canvas_width = canvas_size_.width, .canvas_height = canvas_size_.height,
      .light = static_cast<float>(amount) / 100.f, .extra0 = user_mask ? 1u : 0u};
  const uint32_t table = slot * DESCRIPTORS_PER_SLOT + TABLE_BACK;
  Transition(list, background_.Get(), COMPUTE_READ, UAV_STATE);
  WriteTable(table, {{MaskR8Tex(), DXGI_FORMAT_R8_UNORM, 0u},
                     {user_mask, user_mask ? format : DXGI_FORMAT_R8_UNORM, 0u}},
                    {{background_.Get(), DXGI_FORMAT_R8_UNORM, 0u}});
  Dispatch(list, background_pso_.Get(), color::shader::Bytes(cb), table,
           DivCeil(canvas_size_.width, 16u), DivCeil(canvas_size_.height, 16u));
  Transition(list, background_.Get(), UAV_STATE, COMPUTE_READ);
  return background_.Get();
}

bool PersonMask::RecordKeepRestore(ID3D12GraphicsCommandList* list, uint32_t slot,
                                   const PersonKeepRestoreParams& params) {
  if (list == nullptr || slot >= RING_SLOTS || params.change == nullptr || params.size.Empty() ||
      !IsReady() || !MaskR8Tex() || !keep_reduce_ || !keep_save_ || keep_size_ != params.size) {
    return false;
  }
  const color::shader::PersonConstants cb = {
      .canvas_width = params.size.width,
      .canvas_height = params.size.height,
  };
  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;
  Transition(list, params.change, COMPUTE_READ, UAV_STATE);
  WriteTable(slot_base + TABLE_KEEP_RESTORE,
             {{keep_save_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 0u},
              {MaskR8Tex(), DXGI_FORMAT_R8_UNORM, 0u},
              {keep_reduce_.Get(), DXGI_FORMAT_R32G32_FLOAT, 0u}},
             {{params.change, DXGI_FORMAT_R16G16B16A16_FLOAT, 0u}});
  Dispatch(list, keep_restore_pso_.Get(), color::shader::Bytes(cb), slot_base + TABLE_KEEP_RESTORE,
           DivCeil(params.size.width, 32u), DivCeil(params.size.height, 16u));
  Transition(list, params.change, UAV_STATE, COMPUTE_READ);
  last_use_ = params.mark;
  return true;
}

bool PersonMask::RecordShow(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonShowParams& params) {
  if (list == nullptr || slot >= RING_SLOTS || params.target == nullptr || params.scratch == nullptr ||
      params.control_mask == nullptr || params.region.width == 0u || params.region.height == 0u ||
      params.canvas.Empty() || !IsReady() || !MaskR8Tex()) {
    return false;
  }

  // Copy decoded region into scratch buffer so we can read it via SRV and write target UAV without typed UAV load.
  Transition(list, params.target, UAV_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(list, params.scratch, COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_DEST);
  const D3D12_TEXTURE_COPY_LOCATION dst_loc = {
      .pResource = params.scratch, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
  const D3D12_TEXTURE_COPY_LOCATION src_loc = {
      .pResource = params.target, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
  const D3D12_BOX box = {.left = params.region.x, .top = params.region.y, .front = 0u,
                         .right = params.region.x + params.region.width,
                         .bottom = params.region.y + params.region.height, .back = 1u};
  list->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, &box);
  Transition(list, params.scratch, D3D12_RESOURCE_STATE_COPY_DEST, COMPUTE_READ);
  Transition(list, params.target, D3D12_RESOURCE_STATE_COPY_SOURCE, UAV_STATE);

  const color::shader::PersonConstants cb = {
      .depth_x = params.region.x,
      .depth_y = params.region.y,
      .depth_width = params.region.width,
      .depth_height = params.region.height,
      .canvas_width = params.canvas.width,
      .canvas_height = params.canvas.height,
      .extra0 = static_cast<uint32_t>(params.encoding),
      .extra1 = params.primaries,
      .extra2 = params.input_scale,
  };
  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;
  WriteTable(slot_base + TABLE_SHOW,
             {{params.scratch, params.scratch_srv_format, 0u},
              {MaskR8Tex(), DXGI_FORMAT_R8_UNORM, 0u}},
             {{params.target, params.target_uav_format, 0u}});
  Dispatch(list, show_pso_.Get(), color::shader::Bytes(cb), slot_base + TABLE_SHOW,
           DivCeil(params.region.width, 16u), DivCeil(params.region.height, 16u));
  UavBarrier(list, params.target);

  last_use_ = params.mark;
  return true;
}

PersonCaptureCopyResult PersonMask::RecordCaptureCopy(ID3D12GraphicsCommandList* list, uint32_t slot,
                                                      ID3D12Resource* depth, nr::Rect depth_region, nr::Mark mark) {
  PersonCaptureCopyResult res{};
  // The copy is a core pipeline: the fixed table's build is enough, and asking for more would start an upgrade for nothing.
  if (list == nullptr || slot >= RING_SLOTS || depth == nullptr || !EnsureReady({}, {}, true)) return res;
  const D3D12_RESOURCE_DESC desc = depth->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1u) return res;
  if ((desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return res;
  const DepthFormatInfo fmt = ResolveDepthFormat(desc.Format);
  if (fmt.depth_srv == DXGI_FORMAT_UNKNOWN) return res;

  nr::Rect rect = depth_region;
  if (rect.width == 0u || rect.height == 0u) {
    rect = {0u, 0u, static_cast<uint32_t>(desc.Width), desc.Height};
  }
  if (rect.x + rect.width > static_cast<uint32_t>(desc.Width) || rect.y + rect.height > desc.Height) {
    return res;
  }
  const nr::Size depth_size = {rect.width, rect.height};
  if (!EnsureCaptureSurfaces(depth_size, fmt.has_stencil)) return res;

  const color::shader::PersonConstants cb = {
      .depth_x = rect.x,
      .depth_y = rect.y,
      .depth_width = depth_size.width,
      .depth_height = depth_size.height,
      .flags = fmt.has_stencil ? CALIBRA_PERSON_FLAG_HAS_STENCIL : 0u,
  };
  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;
  Transition(list, capture_depth_.Get(), COMPUTE_READ, UAV_STATE);
  if (fmt.has_stencil) {
    Transition(list, capture_stencil_.Get(), COMPUTE_READ, UAV_STATE);
    WriteTable(slot_base + TABLE_CAPTURE_COPY,
               {{depth, fmt.depth_srv, 0u}, {depth, fmt.stencil_srv, 1u}},
               {{capture_depth_.Get(), DXGI_FORMAT_R32_FLOAT, 0u},
                {capture_stencil_.Get(), DXGI_FORMAT_R8_UINT, 0u}});
  } else {
    WriteTable(slot_base + TABLE_CAPTURE_COPY,
               {{depth, fmt.depth_srv, 0u}},
               {{capture_depth_.Get(), DXGI_FORMAT_R32_FLOAT, 0u}});
  }
  Dispatch(list, capture_copy_pso_.Get(), color::shader::Bytes(cb), slot_base + TABLE_CAPTURE_COPY,
           DivCeil(depth_size.width, 16u), DivCeil(depth_size.height, 16u));
  Transition(list, capture_depth_.Get(), UAV_STATE, COMPUTE_READ);
  if (fmt.has_stencil) {
    Transition(list, capture_stencil_.Get(), UAV_STATE, COMPUTE_READ);
  }
  last_use_ = mark;
  res.depth_r32f = capture_depth_.Get();
  res.stencil_r8 = fmt.has_stencil ? capture_stencil_.Get() : nullptr;
  res.depth_size = depth_size;
  res.depth_region = rect;
  res.raw_format = desc.Format;
  res.depth_view_format = fmt.depth_srv;
  res.stencil_view_format = fmt.stencil_srv;
  res.has_stencil = fmt.has_stencil;
  return res;
}

}  // namespace calibra::sources
