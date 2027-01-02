#include "sources/person_depth_clone.hpp"

#include <cmath>
#include <utility>

#include "color/shader_constants.hpp"
#include "nr/log.hpp"
#include "person_rr_depth_cs.h"

namespace calibra::sources {
namespace {
constexpr uint32_t DivCeil(uint32_t n, uint32_t d) noexcept {
  return (n + d - 1u) / d;
}

class ScopedBarrierGuard {
 public:
  ScopedBarrierGuard(ID3D12GraphicsCommandList* list,
                     void (*fn)(ID3D12GraphicsCommandList*, bool) noexcept) noexcept
      : list_(list), fn_(fn) {
    if (fn_ != nullptr && list_ != nullptr) {
      fn_(list_, true);
    }
  }
  ~ScopedBarrierGuard() noexcept {
    if (fn_ != nullptr && list_ != nullptr) {
      fn_(list_, false);
    }
  }
  ScopedBarrierGuard(const ScopedBarrierGuard&) = delete;
  ScopedBarrierGuard& operator=(const ScopedBarrierGuard&) = delete;

 private:
  ID3D12GraphicsCommandList* list_;
  void (*fn_)(ID3D12GraphicsCommandList*, bool) noexcept;
};

}  // namespace

PersonDepthClone::PersonDepthClone(ID3D12Device* device, nr::Timeline& timeline)
    : device_(device), timeline_(timeline) {}

PersonDepthClone::~PersonDepthClone() {
  Retire();
}

bool PersonDepthClone::SupportsDepth(ID3D12Resource* rr_depth, nr::Rect depth_region,
                                     nr::Size render_size) noexcept {
  if (rr_depth == nullptr) return false;
  if (depth_region.x != 0u || depth_region.y != 0u) return false;
  const uint32_t w = (depth_region.width != 0u ? depth_region.width : render_size.width);
  const uint32_t h = (depth_region.height != 0u ? depth_region.height : render_size.height);
  if (w < 16u || h < 16u || w > 4096u || h > 4096u) return false;
  if (!render_size.Empty() && (render_size.width != w || render_size.height != h)) return false;

  const D3D12_RESOURCE_DESC desc = rr_depth->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
      desc.Format != DXGI_FORMAT_R32_FLOAT ||
      desc.SampleDesc.Count != 1u ||
      (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u) {
    return false;
  }
  return desc.Width == w && desc.Height == h;
}

bool PersonDepthClone::EnsurePipeline() {
  if (pso_ && root_signature_ && heap_) return true;
  if (pipeline_failed_ || !device_) return false;

  const D3D12_DESCRIPTOR_RANGE ranges[2] = {
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
       .NumDescriptors = 1u,
       .BaseShaderRegister = 0u,
       .RegisterSpace = 0u,
       .OffsetInDescriptorsFromTableStart = 0u},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = 1u,
       .BaseShaderRegister = 0u,
       .RegisterSpace = 0u,
       .OffsetInDescriptorsFromTableStart = 1u},
  };
  D3D12_ROOT_PARAMETER params[2]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants = {.ShaderRegister = 0u, .RegisterSpace = 0u, .Num32BitValues = color::shader::PERSON_ADAPT_WORDS};
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable = {.NumDescriptorRanges = 2u, .pDescriptorRanges = ranges};
  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  const D3D12_ROOT_SIGNATURE_DESC rs_desc{
      .NumParameters = 2u,
      .pParameters = params,
      .NumStaticSamplers = 0u,
      .pStaticSamplers = nullptr,
      .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE,
  };
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  Microsoft::WRL::ComPtr<ID3DBlob> err;
  if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
      FAILED(device_->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&root_signature_)))) {
    pipeline_failed_ = true;
    nr::Log(nr::LogLevel::WARN, "PersonDepthClone: failed to create root signature");
    return false;
  }

  const D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{
      .pRootSignature = root_signature_.Get(),
      .CS = {.pShaderBytecode = g_person_rr_depth_cs, .BytecodeLength = sizeof(g_person_rr_depth_cs)},
  };
  if (FAILED(device_->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso_)))) {
    root_signature_.Reset();
    pipeline_failed_ = true;
    nr::Log(nr::LogLevel::WARN, "PersonDepthClone: failed to create compute PSO");
    return false;
  }

  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = RING_SLOTS * DESCRIPTORS_PER_SLOT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
      .NodeMask = 0u,
  };
  if (FAILED(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_)))) {
    pso_.Reset();
    root_signature_.Reset();
    pipeline_failed_ = true;
    nr::Log(nr::LogLevel::WARN, "PersonDepthClone: failed to create descriptor heap");
    return false;
  }
  heap_->SetName(L"CaLibra RR depth clone descriptors");
  descriptor_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return true;
}

bool PersonDepthClone::EnsureSurfaces(nr::Size size) {
  if (size.Empty() || !device_) return false;
  if (size_ == size && reversed_tex_ && clone_tex_) return true;

  Retire();
  if (!EnsurePipeline()) return false;

  const D3D12_HEAP_PROPERTIES heap_props{.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC rev_desc{
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Alignment = 0u,
      .Width = size.width,
      .Height = size.height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_R32_FLOAT,
      .SampleDesc = {1u, 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  Microsoft::WRL::ComPtr<ID3D12Resource> rev;
  if (FAILED(device_->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &rev_desc,
                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                              IID_PPV_ARGS(&rev)))) {
    if (!alloc_fail_logged_) {
      alloc_fail_logged_ = true;
      nr::Logf(nr::LogLevel::WARN, "PersonDepthClone: failed to allocate {}x{} R32_FLOAT depth surface",
               size.width, size.height);
    }
    return false;
  }
  rev->SetName(L"CaLibra RR reversed depth");

  const D3D12_RESOURCE_DESC clone_desc{
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Alignment = 0u,
      .Width = size.width,
      .Height = size.height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_R32G8X24_TYPELESS,
      .SampleDesc = {1u, 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
  };
  D3D12_CLEAR_VALUE clear_value{};
  clear_value.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  clear_value.DepthStencil = {.Depth = 0.f, .Stencil = 0u};
  Microsoft::WRL::ComPtr<ID3D12Resource> clone;
  if (FAILED(device_->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &clone_desc,
                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &clear_value,
                                              IID_PPV_ARGS(&clone)))) {
    if (!alloc_fail_logged_) {
      alloc_fail_logged_ = true;
      nr::Logf(nr::LogLevel::WARN, "PersonDepthClone: failed to allocate {}x{} R32G8X24_TYPELESS clone surface",
               size.width, size.height);
    }
    return false;
  }
  clone->SetName(L"CaLibra RR cloned depth-stencil");

  const D3D12_RESOURCE_ALLOCATION_INFO rev_info = device_->GetResourceAllocationInfo(0u, 1u, &rev_desc);
  const D3D12_RESOURCE_ALLOCATION_INFO clone_info = device_->GetResourceAllocationInfo(0u, 1u, &clone_desc);
  const uint64_t rev_bytes =
      (rev_info.SizeInBytes != UINT64_MAX && rev_info.SizeInBytes > 0u) ? rev_info.SizeInBytes : size.Pixels() * 4u;
  const uint64_t clone_bytes =
      (clone_info.SizeInBytes != UINT64_MAX && clone_info.SizeInBytes > 0u) ? clone_info.SizeInBytes : size.Pixels() * 8u;

  reversed_tex_ = std::move(rev);
  clone_tex_ = std::move(clone);
  size_ = size;
  held_bytes_ = rev_bytes + clone_bytes;
  alloc_fail_logged_ = false;
  return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE PersonDepthClone::CpuDescriptor(uint32_t index) const noexcept {
  D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * descriptor_size_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE PersonDepthClone::GpuDescriptor(uint32_t index) const noexcept {
  D3D12_GPU_DESCRIPTOR_HANDLE h = heap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * descriptor_size_;
  return h;
}

ID3D12Resource* PersonDepthClone::Record(ID3D12GraphicsCommandList* list, const PersonDepthCloneParams& params) {
  if (list == nullptr || params.stencil_source == nullptr) return nullptr;
  if (!SupportsDepth(params.rr_depth, params.depth_region, params.render_size)) return nullptr;
  if (!params.use_hw_depth && (!std::isfinite(params.near_cm) || params.near_cm <= 0.f)) return nullptr;

  const uint32_t w = (params.depth_region.width != 0u ? params.depth_region.width : params.render_size.width);
  const uint32_t h = (params.depth_region.height != 0u ? params.depth_region.height : params.render_size.height);
  const D3D12_RESOURCE_DESC stencil_desc = params.stencil_source->GetDesc();
  if (stencil_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
      stencil_desc.Format != DXGI_FORMAT_R32G8X24_TYPELESS ||
      stencil_desc.Width != w || stencil_desc.Height != h ||
      stencil_desc.SampleDesc.Count != 1u) {
    return nullptr;
  }

  const uint32_t slot = next_slot_;
  if (!timeline_.IsComplete(slot_marks_[slot])) return nullptr;
  if (!EnsureSurfaces({w, h})) return nullptr;

  // Bind descriptors for this slot (t0 = rr_depth R32_FLOAT, u0 = reversed_tex_ R32_FLOAT).
  const uint32_t base = slot * DESCRIPTORS_PER_SLOT;
  const D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{
      .Format = DXGI_FORMAT_R32_FLOAT,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MostDetailedMip = 0u, .MipLevels = 1u, .PlaneSlice = 0u, .ResourceMinLODClamp = 0.f},
  };
  device_->CreateShaderResourceView(params.rr_depth, &srv_desc, CpuDescriptor(base));

  const D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc{
      .Format = DXGI_FORMAT_R32_FLOAT,
      .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
      .Texture2D = {.MipSlice = 0u, .PlaneSlice = 0u},
  };
  device_->CreateUnorderedAccessView(reversed_tex_.Get(), nullptr, &uav_desc, CpuDescriptor(base + 1u));

  // Suppress native barrier hooks for our own barriers on `list` so we never pollute observer evidence.
  const ScopedBarrierGuard ignore_own_barriers(list, params.suppress_barriers);

  // 1. Convert RR depth (no barrier on rr_depth) into reversed_tex_ (already in UNORDERED_ACCESS).
  ID3D12DescriptorHeap* const heaps[] = {heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetPipelineState(pso_.Get());

  color::shader::PersonAdaptConstants cb{};
  cb.base.depth_width = w;
  cb.base.depth_height = h;
  cb.base.flags = params.depth_inverted ? CALIBRA_PERSON_FLAG_INVERTED : 0u;
  cb.base.extra0 = params.use_hw_depth ? 1u : 0u;
  cb.base.extra2 = params.near_cm;
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(color::shader::PERSON_ADAPT_WORDS), &cb, 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(base));
  list->Dispatch(DivCeil(w, 16u), DivCeil(h, 16u), 1u);

  // 2. Transition reversed_tex_ -> COPY_SOURCE, clone_tex_ (ALL) -> COPY_DEST,
  //    and game stencil plane (subresource 1 only) -> COPY_SOURCE when not already COPY_SOURCE.
  const bool need_game_barrier = (params.stencil_state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
  D3D12_RESOURCE_BARRIER pre[3]{};
  UINT pre_count = 0u;
  pre[pre_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  pre[pre_count].Transition = {reversed_tex_.Get(), 0u, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_COPY_SOURCE};
  ++pre_count;
  pre[pre_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  pre[pre_count].Transition = {clone_tex_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
  ++pre_count;
  if (need_game_barrier) {
    pre[pre_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[pre_count].Transition = {params.stencil_source, 1u, params.stencil_state, D3D12_RESOURCE_STATE_COPY_SOURCE};
    ++pre_count;
  }
  list->ResourceBarrier(pre_count, pre);

  // 3. Copy depth plane (sub 0) from reversed_tex_ and stencil plane (sub 1) from game texture.
  const D3D12_TEXTURE_COPY_LOCATION rev_src{
      .pResource = reversed_tex_.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 0u,
  };
  const D3D12_TEXTURE_COPY_LOCATION clone_d_dst{
      .pResource = clone_tex_.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 0u,
  };
  const D3D12_TEXTURE_COPY_LOCATION game_s_src{
      .pResource = params.stencil_source,
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 1u,
  };
  const D3D12_TEXTURE_COPY_LOCATION clone_s_dst{
      .pResource = clone_tex_.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 1u,
  };
  list->CopyTextureRegion(&clone_d_dst, 0u, 0u, 0u, &rev_src, nullptr);
  list->CopyTextureRegion(&clone_s_dst, 0u, 0u, 0u, &game_s_src, nullptr);

  // 4. Restore game stencil plane to its exact prior state, and return private surfaces to resting states.
  D3D12_RESOURCE_BARRIER post[3]{};
  UINT post_count = 0u;
  if (need_game_barrier) {
    post[post_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[post_count].Transition = {params.stencil_source, 1u, D3D12_RESOURCE_STATE_COPY_SOURCE, params.stencil_state};
    ++post_count;
  }
  post[post_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  post[post_count].Transition = {reversed_tex_.Get(), 0u, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  ++post_count;
  post[post_count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  post[post_count].Transition = {clone_tex_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                 D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
  ++post_count;
  list->ResourceBarrier(post_count, post);

  slot_marks_[slot] = params.mark;
  last_use_ = params.mark;
  next_slot_ = (slot + 1u) % RING_SLOTS;
  return clone_tex_.Get();
}

void PersonDepthClone::Retire() {
  if (reversed_tex_ || clone_tex_) {
    if (timeline_.IsComplete(last_use_)) {
      reversed_tex_.Reset();
      clone_tex_.Reset();
    } else {
      auto rev = std::move(reversed_tex_);
      auto clone = std::move(clone_tex_);
      timeline_.ReleaseAfter(last_use_, [rev = std::move(rev), clone = std::move(clone)]() mutable {
        rev.Reset();
        clone.Reset();
      });
    }
  }
  size_ = {};
  held_bytes_ = 0u;
}

}  // namespace calibra::sources
