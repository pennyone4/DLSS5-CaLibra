#include "sources/person_pick.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "color/shader_constants.hpp"
#include "nr/log.hpp"
#include "person_adapt_enclose_cs.h"
#include "person_adapt_pick_cs.h"
#include "person_pick_view_cs.h"
#include "sources/person_mask.hpp"

namespace calibra::sources {
namespace {
constexpr uint32_t ROOT_CONSTANTS = 32u;
constexpr uint64_t OUT_BUFFER_BYTES = 16u;  // 4 x uint32_t: hover_id, hover_count, total_pixels, click_id
constexpr D3D12_RESOURCE_STATES COMPUTE_READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  if (before == after || resource == nullptr) return;
  D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
  b.Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                  .StateBefore = before, .StateAfter = after};
  list->ResourceBarrier(1u, &b);
}

void UavBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) {
  if (resource == nullptr) return;
  D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
  b.UAV = {.pResource = resource};
  list->ResourceBarrier(1u, &b);
}

uint32_t DivCeil(uint32_t n, uint32_t d) noexcept {
  return (n + d - 1u) / d;
}

uint32_t NormToPixel(float u, uint32_t size) noexcept {
  if (size <= 1u || !std::isfinite(u)) return 0u;
  const float clamped = std::clamp(u, 0.f, 1.f);
  const long px = static_cast<long>(std::floor(clamped * static_cast<float>(size)));
  return static_cast<uint32_t>(std::clamp(px, 0l, static_cast<long>(size - 1u)));
}

}  // namespace

const PersonTable* ProcessPersonTable() noexcept {
  static const PersonTable* const table = [] {
    wchar_t path[32768];
    const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (size == 0u || size >= std::size(path)) return static_cast<const PersonTable*>(nullptr);
    return FindPersonTableWithDirCheck({path, size}, [](const std::wstring& dir) {
      const DWORD attrs = GetFileAttributesW(dir.c_str());
      return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    });
  }();
  return table;
}

PersonPick::PersonPick(ID3D12Device* device, nr::Timeline& timeline)
    : device_(device), timeline_(timeline) {}

PersonPick::~PersonPick() {
  Retire();
}

bool PersonPick::EnsureReady() {
  if (pso_ != nullptr) return true;
  if (init_failed_ || device_ == nullptr) return false;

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

  const D3D12_ROOT_SIGNATURE_DESC sig_desc = {
      .NumParameters = 2u, .pParameters = params, .NumStaticSamplers = 0u,
      .pStaticSamplers = nullptr, .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE,
  };
  Microsoft::WRL::ComPtr<ID3DBlob> blob, err;
  if (FAILED(D3D12SerializeRootSignature(&sig_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
      FAILED(device_->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&root_signature_)))) {
    nr::Log(nr::LogLevel::WARN, "PersonPick: failed to create root signature");
    init_failed_ = true;
    return false;
  }

  auto make_pso = [&](const void* code, size_t bytes, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out) -> bool {
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {
        .pRootSignature = root_signature_.Get(),
        .CS = {.pShaderBytecode = code, .BytecodeLength = bytes},
    };
    return SUCCEEDED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out)));
  };
  if (!make_pso(g_person_adapt_pick_cs, sizeof(g_person_adapt_pick_cs), adapt_pick_pso_) ||
      !make_pso(g_person_adapt_enclose_cs, sizeof(g_person_adapt_enclose_cs), adapt_enclose_pso_) ||
      !make_pso(g_person_pick_view_cs, sizeof(g_person_pick_view_cs), pso_)) {
    nr::Log(nr::LogLevel::WARN, "PersonPick: failed to create compute pipeline");
    adapt_pick_pso_.Reset();
    adapt_enclose_pso_.Reset();
    pso_.Reset();
    root_signature_.Reset();
    init_failed_ = true;
    return false;
  }

  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = RING_SLOTS * DESCRIPTORS_PER_SLOT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
      .NodeMask = 0u,
  };
  if (FAILED(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_)))) {
    nr::Log(nr::LogLevel::WARN, "PersonPick: failed to create descriptor heap");
    adapt_pick_pso_.Reset();
    adapt_enclose_pso_.Reset();
    pso_.Reset();
    root_signature_.Reset();
    init_failed_ = true;
    return false;
  }
  heap_->SetName(L"CaLibra person pick descriptors");
  descriptor_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

  D3D12_SHADER_RESOURCE_VIEW_DESC null_srv = {};
  null_srv.Format = DXGI_FORMAT_R32_FLOAT;
  null_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  null_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  null_srv.Texture2D.MipLevels = 1u;

  D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav = {};
  null_uav.Format = DXGI_FORMAT_R32_FLOAT;
  null_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

  for (uint32_t s = 0u; s < RING_SLOTS; ++s) {
    for (uint32_t t = 0u; t < TABLES_PER_SLOT; ++t) {
      const uint32_t base = s * DESCRIPTORS_PER_SLOT + t * TABLE_STRIDE;
      for (uint32_t i = 0u; i < SRV_COUNT; ++i) {
        device_->CreateShaderResourceView(nullptr, &null_srv, CpuDescriptor(base + i));
      }
      for (uint32_t i = 0u; i < UAV_COUNT; ++i) {
        device_->CreateUnorderedAccessView(nullptr, nullptr, &null_uav, CpuDescriptor(base + SRV_COUNT + i));
      }
    }
  }

  auto make_buf = [&](D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                      D3D12_RESOURCE_STATES state, const wchar_t* name,
                      Microsoft::WRL::ComPtr<ID3D12Resource>& out) -> bool {
    const D3D12_HEAP_PROPERTIES hp = {.Type = type};
    const D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment = 0u,
        .Width = bytes,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = flags,
    };
    if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&out)))) {
      return false;
    }
    if (name != nullptr) out->SetName(name);
    return true;
  };

  if (!make_buf(D3D12_HEAP_TYPE_UPLOAD, OUT_BUFFER_BYTES, D3D12_RESOURCE_FLAG_NONE,
                D3D12_RESOURCE_STATE_GENERIC_READ, L"CaLibra person pick zero", zero_upload_) ||
      !make_buf(D3D12_HEAP_TYPE_DEFAULT, OUT_BUFFER_BYTES, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_COMMON, L"CaLibra person pick out", gpu_out_) ||
      !make_buf(D3D12_HEAP_TYPE_READBACK, READBACK_SLOTS * READBACK_STRIDE, D3D12_RESOURCE_FLAG_NONE,
                D3D12_RESOURCE_STATE_COPY_DEST, L"CaLibra person pick readback", readback_)) {
    nr::Log(nr::LogLevel::WARN, "PersonPick: failed to allocate pick buffers");
    Retire();
    init_failed_ = true;
    return false;
  }

  void* ptr = nullptr;
  if (SUCCEEDED(zero_upload_->Map(0u, nullptr, &ptr))) {
    std::memset(ptr, 0, static_cast<size_t>(OUT_BUFFER_BYTES));
    zero_upload_->Unmap(0u, nullptr);
  }
  buffer_bytes_ = OUT_BUFFER_BYTES * 2u + READBACK_SLOTS * READBACK_STRIDE;
  return true;
}

bool PersonPick::EnsureEncloseSurfaces(nr::Size depth_size) {
  if (depth_size.Empty()) return false;
  if (enclose_size_ == depth_size && picked_depth_ && enclosed_mask_) return true;
  RetireEncloseSurfaces();

  auto make_tex = [&](DXGI_FORMAT format, const wchar_t* name,
                      Microsoft::WRL::ComPtr<ID3D12Resource>& out) -> bool {
    const D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0u,
        .Width = depth_size.width,
        .Height = depth_size.height,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
    };
    if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, COMPUTE_READ,
                                                nullptr, IID_PPV_ARGS(&out)))) {
      return false;
    }
    if (name != nullptr) out->SetName(name);
    return true;
  };

  Microsoft::WRL::ComPtr<ID3D12Resource> picked;
  Microsoft::WRL::ComPtr<ID3D12Resource> enclosed;
  if (!make_tex(DXGI_FORMAT_R32_FLOAT, L"CaLibra person pick depth", picked) ||
      !make_tex(DXGI_FORMAT_R8_UNORM, L"CaLibra person pick enclosed", enclosed)) {
    return false;
  }
  picked_depth_ = std::move(picked);
  enclosed_mask_ = std::move(enclosed);
  enclose_size_ = depth_size;
  enclose_bytes_ = 5u * depth_size.Pixels();
  return true;
}

void PersonPick::RetireEncloseSurfaces() {
  if (picked_depth_ || enclosed_mask_) {
    auto hold = [p = std::move(picked_depth_), e = std::move(enclosed_mask_)]() {};
    if (!timeline_.IsComplete(last_use_)) {
      timeline_.ReleaseAfter(last_use_, std::move(hold));
    }
  }
  enclose_size_ = {};
  enclose_bytes_ = 0u;
}

D3D12_CPU_DESCRIPTOR_HANDLE PersonPick::CpuDescriptor(uint32_t index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * descriptor_size_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE PersonPick::GpuDescriptor(uint32_t index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE h = heap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * descriptor_size_;
  return h;
}

void PersonPick::PollReadbacks() {
  if (!readback_) return;
  for (uint32_t step = 0u; step < READBACK_SLOTS; ++step) {
    const uint32_t idx = (next_readback_ + step) % READBACK_SLOTS;
    ReadbackSlot& slot = readback_slots_[idx];
    if (!slot.pending) continue;
    if (!timeline_.IsComplete(slot.mark)) continue;
    const D3D12_RANGE read_range = {.Begin = idx * READBACK_STRIDE, .End = idx * READBACK_STRIDE + OUT_BUFFER_BYTES};
    void* ptr = nullptr;
    if (SUCCEEDED(readback_->Map(0u, &read_range, &ptr))) {
      uint32_t words[4] = {};
      std::memcpy(words, static_cast<const std::byte*>(ptr) + idx * READBACK_STRIDE, sizeof(words));
      const D3D12_RANGE empty_range = {0u, 0u};
      readback_->Unmap(0u, &empty_range);
      feedback_.hover_id = static_cast<uint8_t>(words[0] & 255u);
      feedback_.hover_ratio = (words[2] > 0u)
          ? std::clamp(static_cast<float>(words[1]) / static_cast<float>(words[2]), 0.f, 1.f)
          : 0.f;
      feedback_.resolved_hover_seq = slot.hover_valid ? slot.hover_seq : 0u;
      if (slot.hover_valid) {
        const uint8_t hid = feedback_.hover_id;
        const uint64_t bit = uint64_t{1} << (hid & 63u);
        uint64_t& word = logged_hover_bits_[hid >> 6u];
        if ((word & bit) == 0u && logged_hover_count_ < 16u) {
          word |= bit;
          ++logged_hover_count_;
          if (hid == 0u) {
            nr::Log(nr::LogLevel::INFO, "Person pick: hover id 0, nothing to pick here");
          } else {
            nr::Logf(nr::LogLevel::INFO, "Person pick: hover id {} covers {:.1f}%",
                     static_cast<unsigned>(hid), feedback_.hover_ratio * 100.f);
          }
        }
      }
      if (slot.click_seq != 0u && slot.click_seq > feedback_.resolved_click_seq) {
        feedback_.resolved_click_seq = slot.click_seq;
        feedback_.resolved_click_id = static_cast<uint8_t>(words[3] & 255u);
        const uint8_t cid = feedback_.resolved_click_id;
        if (cid != 0u && slot.hover_valid && cid == feedback_.hover_id) {
          nr::Logf(nr::LogLevel::INFO, "Person pick: click id {} covers {:.1f}%",
                   static_cast<unsigned>(cid), feedback_.hover_ratio * 100.f);
        } else {
          nr::Logf(nr::LogLevel::INFO, "Person pick: click id {}", static_cast<unsigned>(cid));
        }
      }
    }
    slot.pending = false;
    slot.hover_valid = false;
    slot.hover_seq = 0u;
    slot.click_seq = 0u;
  }
}

bool PersonPick::Record(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonPickRecordParams& params) {
  PollReadbacks();
  if (list == nullptr || slot >= RING_SLOTS || params.target == nullptr || params.source_copy == nullptr ||
      params.region.width == 0u || params.region.height == 0u || !params.request.active) {
    return false;
  }
  if (!EnsureReady()) return false;

  DepthFormatInfo fmt{};
  nr::Rect depth_rect{};
  bool depth_ok = false;
  if (params.depth != nullptr) {
    const D3D12_RESOURCE_DESC ddesc = params.depth->GetDesc();
    if (ddesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && ddesc.SampleDesc.Count == 1u &&
        (ddesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0u) {
      fmt = ResolveDepthFormat(ddesc.Format);
      if (fmt.depth_srv != DXGI_FORMAT_UNKNOWN) {
        depth_rect = params.depth_region;
        if (depth_rect.width == 0u || depth_rect.height == 0u) {
          depth_rect = {0u, 0u, static_cast<uint32_t>(ddesc.Width), ddesc.Height};
        }
        depth_ok = (uint64_t{depth_rect.x} + depth_rect.width <= ddesc.Width &&
                    uint64_t{depth_rect.y} + depth_rect.height <= ddesc.Height &&
                    depth_rect.width >= 1u && depth_rect.height >= 1u);
      }
    }
  }
  const bool has_stencil = depth_ok && fmt.has_stencil;
  const DepthLogState depth_log =
      (params.depth == nullptr)
          ? DepthLogState{.kind = DepthLogKind::NONE}
          : (!depth_ok ? DepthLogState{.kind = DepthLogKind::UNSUPPORTED}
                       : DepthLogState{.kind = DepthLogKind::VALID,
                                       .format = fmt.name,
                                       .width = depth_rect.width,
                                       .height = depth_rect.height,
                                       .has_stencil = has_stencil});
  if (depth_log != last_depth_log_) {
    last_depth_log_ = depth_log;
    if (depth_log.kind == DepthLogKind::NONE) {
      nr::Log(nr::LogLevel::INFO, "Person pick: depth none, ids no");
    } else if (depth_log.kind == DepthLogKind::UNSUPPORTED) {
      nr::Log(nr::LogLevel::INFO, "Person pick: depth unsupported, ids no");
    } else {
      nr::Logf(nr::LogLevel::INFO, "Person pick: depth {} {}x{}, ids {}",
               depth_log.format, depth_log.width, depth_log.height,
               depth_log.has_stencil ? "yes" : "no");
    }
  }
  bool run_enclose = has_stencil && !params.request.selected.Empty();
  if (run_enclose && !EnsureEncloseSurfaces({depth_rect.width, depth_rect.height})) {
    run_enclose = false;
  }

  const uint32_t rb_idx = next_readback_;
  const bool rb_free = !readback_slots_[rb_idx].pending;
  const bool want_click = params.request.click_seq != 0u && params.request.click_seq != last_recorded_click_seq_;
  const bool record_click = want_click && rb_free;

  const uint32_t slot_base = slot * DESCRIPTORS_PER_SLOT;
  auto write_srv = [&](uint32_t index, ID3D12Resource* res, DXGI_FORMAT format, uint32_t plane) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1u;
    d.Texture2D.PlaneSlice = plane;
    device_->CreateShaderResourceView(res, &d, CpuDescriptor(index));
  };
  auto write_tex_uav = [&](uint32_t index, ID3D12Resource* res, DXGI_FORMAT format) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(res, nullptr, &d, CpuDescriptor(index));
  };

  ID3D12DescriptorHeap* const heaps[] = {heap_.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(root_signature_.Get());

  if (run_enclose) {
    color::shader::PersonAdaptConstants enclose_cb{};
    enclose_cb.base = {
        .depth_x = depth_rect.x,
        .depth_y = depth_rect.y,
        .depth_width = depth_rect.width,
        .depth_height = depth_rect.height,
        .flags = params.depth_inverted ? CALIBRA_PERSON_FLAG_INVERTED : 0u,
        .extra2 = ADAPT_FAR,
    };
    params.request.selected.FillBitmask(enclose_cb.id_bits);
    const auto enclose_bytes = color::shader::Bytes(enclose_cb);
    list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(enclose_bytes.size() / sizeof(uint32_t)),
                                       enclose_bytes.data(), 0u);

    const uint32_t pick62_base = slot_base;
    write_srv(pick62_base + 0u, params.depth, fmt.stencil_srv, 1u);
    write_srv(pick62_base + 1u, params.depth, fmt.depth_srv, 0u);
    write_tex_uav(pick62_base + SRV_COUNT + 0u, picked_depth_.Get(), DXGI_FORMAT_R32_FLOAT);
    write_tex_uav(pick62_base + SRV_COUNT + 1u, nullptr, DXGI_FORMAT_R8_UNORM);

    Transition(list, picked_depth_.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootDescriptorTable(1u, GpuDescriptor(pick62_base));
    list->SetPipelineState(adapt_pick_pso_.Get());
    list->Dispatch(DivCeil(depth_rect.width, 32u), DivCeil(depth_rect.height, 16u), 1u);
    ++enclose_dispatch_count_;

    const uint32_t enc63_base = slot_base + TABLE_STRIDE;
    write_srv(enc63_base + 0u, picked_depth_.Get(), DXGI_FORMAT_R32_FLOAT, 0u);
    write_srv(enc63_base + 1u, params.depth, fmt.depth_srv, 0u);
    write_tex_uav(enc63_base + SRV_COUNT + 0u, enclosed_mask_.Get(), DXGI_FORMAT_R8_UNORM);

    Transition(list, picked_depth_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    Transition(list, enclosed_mask_.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootDescriptorTable(1u, GpuDescriptor(enc63_base));
    list->SetPipelineState(adapt_enclose_pso_.Get());
    list->Dispatch(DivCeil(depth_rect.width, 16u), DivCeil(depth_rect.height, 16u), 1u);
    ++enclose_dispatch_count_;
    Transition(list, enclosed_mask_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }

  uint32_t flags = 0u;
  if (params.depth_inverted) flags |= CALIBRA_PERSON_FLAG_INVERTED;
  if (has_stencil) flags |= CALIBRA_PERSON_FLAG_HAS_STENCIL;
  if (params.request.hover_valid && has_stencil) flags |= CALIBRA_PERSON_PICK_FLAG_HOVER;
  if (record_click && has_stencil) flags |= CALIBRA_PERSON_PICK_FLAG_CLICK;
  if (run_enclose) flags |= CALIBRA_PERSON_PICK_FLAG_HAS_SELECTED;

  color::shader::PersonAdaptConstants acb{};
  acb.base = {
      .depth_x = depth_ok ? depth_rect.x : 0u,
      .depth_y = depth_ok ? depth_rect.y : 0u,
      .depth_width = depth_ok ? depth_rect.width : 1u,
      .depth_height = depth_ok ? depth_rect.height : 1u,
      .tile_size = params.region.x,
      .tile_width = params.region.y,
      .canvas_width = params.region.width,
      .canvas_height = params.region.height,
      .flags = flags,
      .extra0 = static_cast<uint32_t>(params.encoding),
      .extra1 = params.primaries,
      .extra2 = params.input_scale,
  };
  params.request.selected.FillBitmask(acb.id_bits);
  if (has_stencil) {
    acb.pick_extra[0] = NormToPixel(params.request.hover_u, depth_rect.width);
    acb.pick_extra[1] = NormToPixel(params.request.hover_v, depth_rect.height);
    acb.pick_extra[2] = NormToPixel(params.request.click_u, depth_rect.width);
    acb.pick_extra[3] = NormToPixel(params.request.click_v, depth_rect.height);
  }

  // Write descriptor table for Pass 64: t0=source_copy, t1=depth, t2=stencil, t3=enclosed_mask, u0=target, u1=gpu_out_.
  const uint32_t view64_base = slot_base + 2u * TABLE_STRIDE;
  write_srv(view64_base + 0u, params.source_copy, params.source_srv_format, 0u);
  write_srv(view64_base + 1u, depth_ok ? params.depth : nullptr, depth_ok ? fmt.depth_srv : DXGI_FORMAT_R32_FLOAT, 0u);
  write_srv(view64_base + 2u, has_stencil ? params.depth : nullptr,
            has_stencil ? fmt.stencil_srv : DXGI_FORMAT_R32G32_UINT, has_stencil ? 1u : 0u);
  write_srv(view64_base + 3u, run_enclose ? enclosed_mask_.Get() : nullptr, DXGI_FORMAT_R8_UNORM, 0u);
  write_tex_uav(view64_base + SRV_COUNT + 0u, params.target, params.target_uav_format);

  D3D12_UNORDERED_ACCESS_VIEW_DESC buf_uav = {};
  buf_uav.Format = DXGI_FORMAT_R32_UINT;
  buf_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  buf_uav.Buffer.FirstElement = 0u;
  buf_uav.Buffer.NumElements = 4u;
  device_->CreateUnorderedAccessView(gpu_out_.Get(), nullptr, &buf_uav, CpuDescriptor(view64_base + SRV_COUNT + 1u));

  // Clear 16-byte GPU output buffer via upload copy, dispatch Pass 64, and copy back into readback ring if free.
  list->CopyBufferRegion(gpu_out_.Get(), 0u, zero_upload_.Get(), 0u, OUT_BUFFER_BYTES);
  Transition(list, gpu_out_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

  const auto bytes = color::shader::Bytes(acb);
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(bytes.size() / sizeof(uint32_t)), bytes.data(), 0u);
  list->SetComputeRootDescriptorTable(1u, GpuDescriptor(view64_base));
  list->SetPipelineState(pso_.Get());
  list->Dispatch(DivCeil(params.region.width, 16u), DivCeil(params.region.height, 16u), 1u);
  ++dispatch_count_;

  UavBarrier(list, params.target);
  if (rb_free) {
    Transition(list, gpu_out_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback_.Get(), rb_idx * READBACK_STRIDE, gpu_out_.Get(), 0u, OUT_BUFFER_BYTES);
    Transition(list, gpu_out_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    readback_slots_[rb_idx] = {
        .mark = params.mark,
        .hover_seq = params.request.hover_valid ? params.request.hover_seq : 0u,
        .click_seq = record_click ? params.request.click_seq : 0u,
        .hover_valid = params.request.hover_valid,
        .pending = true,
    };
    next_readback_ = (rb_idx + 1u) % READBACK_SLOTS;
    if (record_click) last_recorded_click_seq_ = params.request.click_seq;
  } else {
    Transition(list, gpu_out_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  }
  last_use_ = params.mark;
  return true;
}

void PersonPick::Retire() {
  RetireEncloseSurfaces();
  if (root_signature_ || adapt_pick_pso_ || adapt_enclose_pso_ || pso_ || heap_ || zero_upload_ || gpu_out_ || readback_) {
    auto hold = [rs = std::move(root_signature_), ap = std::move(adapt_pick_pso_), ae = std::move(adapt_enclose_pso_),
                 pso = std::move(pso_), heap = std::move(heap_),
                 z = std::move(zero_upload_), g = std::move(gpu_out_), r = std::move(readback_)]() {};
    if (!timeline_.IsComplete(last_use_)) {
      timeline_.ReleaseAfter(last_use_, std::move(hold));
    }
  }
  readback_slots_ = {};
  next_readback_ = 0u;
  last_recorded_click_seq_ = 0u;
  feedback_ = {};
  buffer_bytes_ = 0u;
  enclose_bytes_ = 0u;
  dispatch_count_ = 0u;
  enclose_dispatch_count_ = 0u;
  last_depth_log_ = {};
  logged_hover_bits_ = {};
  logged_hover_count_ = 0u;
  init_failed_ = false;
}

}  // namespace calibra::sources
