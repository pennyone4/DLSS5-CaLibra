#include "bridge/d3d11_bridge.hpp"

#include <dxgi1_6.h>

#include <format>
#include <utility>

#include "addon/environment.hpp"
#include "color/encoding.hpp"
#include "memory_units.hpp"
#include "nr/log.hpp"
#include "text/nr_messages.hpp"

namespace calibra::bridge {
using Microsoft::WRL::ComPtr;

constexpr ULONGLONG PENDING_WAIT_MS = 2000u;  // the destructor's wait for the game's D3D11 context, as D3D12Side::Drain's
// Bytes per texel of the motion share: DXGI_FORMAT_R16G16_FLOAT, two 16-bit channels.
constexpr uint32_t MOTION_BYTES_PER_TEXEL = 4u;

// The description behind a D3D11 resource; nullopt for anything that is not a 2D texture. Public (the DLSS hand-off reads DLSS's textures).
std::optional<D3D11_TEXTURE2D_DESC> TextureDesc11(ID3D11Resource* resource) {
  ComPtr<ID3D11Texture2D> texture;
  if (resource == nullptr || FAILED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) return std::nullopt;
  D3D11_TEXTURE2D_DESC description = {};
  texture->GetDesc(&description);
  return description;
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE};
  barrier.Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after};
  list->ResourceBarrier(1u, &barrier);
}

// Only the CPU unit target defines CALIBRA_D3D11_BRIDGE_CPU_TEST and supplies Create; add-on builds use this factory.
#if !defined(CALIBRA_D3D11_BRIDGE_CPU_TEST)
std::unique_ptr<D3D11Bridge> D3D11Bridge::Create(ID3D11Device* device, ComPtr<ID3D12Device>* created,
                                                 std::string* error, std::string_view label) {
  const auto fail = [error](std::string text) {
    *error = std::move(text);
    return std::unique_ptr<D3D11Bridge>();
  };
  std::unique_ptr<D3D11Bridge> bridge(new D3D11Bridge());
  bridge->label_ = label;
  // D3D11 fences need ID3D11Device5 and ID3D11DeviceContext4 (Windows 10 1703).
  ComPtr<ID3D11DeviceContext> immediate;
  device->GetImmediateContext(&immediate);
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&bridge->device11_))) || FAILED(immediate.As(&bridge->context11_))) {
    return fail("Direct3D 11 fences need Windows 10 1703 or newer and a current driver");
  }
  ComPtr<IDXGIDevice> dxgi_device;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC adapter_description = {};
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) || FAILED(dxgi_device->GetAdapter(&adapter))
      || FAILED(adapter->GetDesc(&adapter_description))) {
    return fail("the game's adapter could not be read");
  }
  // WARP and other vendors are refused, as on D3D12 (addon::IsNvidiaDevice); cross-adapter sharing is out of scope.
  if (adapter_description.VendorId != addon::NVIDIA_VENDOR_ID) {
    return fail(calibra::text::NVIDIA_GPU_REQUIRED_LINE);
  }
  // The private device, queue, ring, list and progress fence are D3D12Side's; `created` is the device as it made it (on the fallback,
  // D3D12CreateDevice's: under ReShade its proxy, whose last release raises destroy_device).
  bridge->side_ = D3D12Side::Create(adapter_description.AdapterLuid, created, error);
  if (bridge->side_ == nullptr) return nullptr;
  const std::pair<ComPtr<ID3D12Fence>*, ID3D11Fence**> fences[] = {{&bridge->to12_, bridge->to12_11_.GetAddressOf()},
                                                                   {&bridge->to11_, bridge->to11_11_.GetAddressOf()}};
  for (const auto& [fence, fence11] : fences) {
    HANDLE fence_handle = nullptr;
    if (FAILED(bridge->side_->CreateSharedFence(fence, &fence_handle))) return fail("the shared fence could not be created");
    const HRESULT opened = bridge->device11_->OpenSharedFence(fence_handle, IID_PPV_ARGS(fence11));
    CloseHandle(fence_handle);  // the opened fence keeps it alive
    if (FAILED(opened)) return fail("the Direct3D 11 device could not open the shared fence");
  }
  nr::Logf(nr::LogLevel::INFO, "{}: NR runs on a private Direct3D 12 device", bridge->label_);
  return bridge;
}

#endif

D3D11Bridge::~D3D11Bridge() {
  // Nothing either queue may still use is released before it finishes: first the game's D3D11 context, then the private queue,
  // each at most 2 s (as DeviceContext::Teardown).
  if (side_ != nullptr) {
    const ULONGLONG deadline = GetTickCount64() + PENDING_WAIT_MS;
    while (HandOverFinished(), !pending_.empty() && GetTickCount64() < deadline) {
      Sleep(1u);
    }
    for (Pending& pending : pending_) {
      side_->Retire(std::move(pending.d3d12), std::move(pending.d3d11), pending.last_use);
    }
    pending_.clear();
    side_->Drain();
  }
}

bool D3D11Bridge::CreateShared(nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, uint32_t bytes_per_pixel,
                               const wchar_t* name, Shared* shared, HRESULT* result) {
  Shared created = {.size = size, .format = format, .bytes = size.Pixels() * bytes_per_pixel, .flags = flags};
  HANDLE handle = nullptr;
  *result = side_->CreateShared(size, format, flags, name, &created.d3d12, &handle);
  if (FAILED(*result)) return false;
  *result = device11_->OpenSharedResource1(handle, IID_PPV_ARGS(&created.d3d11));
  CloseHandle(handle);  // the opened texture keeps the allocation
  if (FAILED(*result)) return false;
  *shared = std::move(created);
  return true;
}

void D3D11Bridge::Retire(Shared* shared) {
  if (shared->d3d12) {
    Pending pending = {.d3d12 = std::move(shared->d3d12), .d3d11 = std::move(shared->d3d11), .last_use = shared->last_use};
    const D3D11_QUERY_DESC query = {.Query = D3D11_QUERY_EVENT, .MiscFlags = 0u};
    if (SUCCEEDED(device11_->CreateQuery(&query, &pending.done))) {
      context11_->End(pending.done.Get());
      pending_.push_back(std::move(pending));
    } else if (side_->Retire(std::move(pending.d3d12), std::move(pending.d3d11), pending.last_use)) {
      // No query: the private queue's progress alone, as before 1.1.6.
      released_ = true;
    }
  }
  *shared = {};
}

bool D3D11Bridge::HandOverFinished() {
  bool released = false;
  std::erase_if(pending_, [&](Pending& pending) {
    if (context11_->GetData(pending.done.Get(), nullptr, 0u, 0u) == S_FALSE) return false;
    released = side_->Retire(std::move(pending.d3d12), std::move(pending.d3d11), pending.last_use) || released;
    return true;
  });
  return released;
}

void D3D11Bridge::CheckWatchdog(std::chrono::steady_clock::time_point now) {
  if (!latch_.empty()) return;
  // Both directions count as progress, so a frame shows two steps: the game's work up to the copy-in, then NR's.
  const uint64_t completed = to11_->GetCompletedValue();
  if (const std::optional<std::string_view> stopped = watchdog_.Check(completed, completed + to12_->GetCompletedValue(), now)) {
    std::string reason = std::format(BRIDGE_STOPPED_LINE, label_, *stopped);
    nr::Log(nr::LogLevel::ERR, reason);
    Stop(std::move(reason));
  }
}

BridgeFrame D3D11Bridge::BeginFrame(ID3D11Resource* back_buffer, bool enabled, bool running,
                                    std::chrono::steady_clock::time_point now, bool present_copy) {
  ++presents_;  // the frame being rendered from here is presents_ + 1 (the ring's slots)
  if (HandOverFinished()) {
    released_ = true;
  }
  if (side_->FreeFinished()) {
    released_ = true;
  }
  CheckWatchdog(now);
  if (!enabled) {
    for (std::optional<ShareFailure>* failure : Failures()) {
      failure->reset();
    }
  }
  if (!running || !latch_.empty()) {
    Retire(&color_.shared);
    Retire(&mask_.shared);
    Retire(&motion_.shared);
    mask_fresh_ = false;
    ReleaseDlss();
    ReleasePresentMotion();
  }
  if (!present_copy) {
    // NR runs at a DLSS stage, inside the game's frame: the Present path's copies are not needed.
    Retire(&color_.shared);
    Retire(&motion_.shared);
  }
  if (!latch_.empty()) return {.problem = latch_};
  if (back_buffer == nullptr) return {};  // housekeeping only (the D3D10 relay has no copy while NR is off)
  std::string problem;
  const std::optional<D3D11_TEXTURE2D_DESC> description = TextureDesc11(back_buffer);
  const std::optional<color::FormatInfo> format = (description ? color::DescribeFormat(description->Format) : std::nullopt);
  const nr::Size size = (description ? nr::Size{description->Width, description->Height} : nr::Size{});
  if (!description) {
    problem = "The back buffer is not a 2D texture";
  } else if (description->SampleDesc.Count != 1u) {
    // ReShade renders effects into its own resolved copy of these; rare in D3D11.
    problem = std::format("Multisampled back buffers are not supported on {}", label_);
  } else if (!format) {
    problem = std::format("Unsupported back-buffer format (DXGI_FORMAT {})", static_cast<int>(description->Format));
  } else {
    if (running && present_copy && !(color_.failure && color_.failure->Matches(size, description->Format))
        && (!color_.shared.d3d12 || color_.shared.size != size || color_.shared.format != description->Format)) {
      Retire(&color_.shared);
      HRESULT share_result = S_OK;
      if (CreateShared(size, description->Format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, format->bytes_per_pixel,
                       L"CaLibra shared back buffer", &color_.shared, &share_result)) {
        color_.failure.reset();
      } else {
        color_.failure = ShareFailure{.size = size, .format = description->Format, .cause = share_result};
      }
    }
    // Reported while NR is off too, so the Session does not load for a back buffer the bridge cannot share.
    if (color_.failure && color_.failure->Matches(size, description->Format)) {
      problem = std::format("The back buffer could not be shared with the private Direct3D 12 device (DXGI_FORMAT {}, HRESULT {:#010x})",
                            static_cast<int>(description->Format), static_cast<uint32_t>(color_.failure->cause));
    }
  }
  if (problem != problem_) {
    if (!problem.empty()) {
      nr::Log(nr::LogLevel::WARN, problem);
    }
    problem_ = std::move(problem);
  }
  const DXGI_FORMAT back_buffer_format = (description ? description->Format : DXGI_FORMAT_UNKNOWN);
  if (!problem_.empty()) return {.size = size, .format = back_buffer_format, .problem = problem_};
  return {.color = (present_copy ? color_.shared.d3d12.Get() : nullptr), .size = size, .format = back_buffer_format};
}

void D3D11Bridge::GrowRingForSplit() {
  const size_t before = side_->RingSize();
  if (before >= D3D12Side::RING_MAX) return;
  if (side_->GrowRing(D3D12Side::RING_MAX)) {
    nr::Logf(nr::LogLevel::INFO, "Direct3D 11 bridge: the private command allocators grow from {} to {} for the split chain's hand-offs", before,
             side_->RingSize());
  } else if (!std::exchange(ring_growth_failed_, true)) {
    nr::Log(nr::LogLevel::WARN, "Direct3D 11 bridge: the private command allocators could not grow for the split chain; some frames may skip NR");
  }
}

bool D3D11Bridge::Run(ID3D11Resource* back_buffer, ID3D11Resource* motion, const Recorder& record, bool dlss_motion) {
  if (!latch_.empty() || !color_.shared.d3d12 || back_buffer == nullptr) return false;
  if (!side_->SlotFree()) {
    ++busy_skips_;  // this frame goes without NR rather than waiting
    return false;
  }
  // With `dlss_motion`, this frame's ring slot (copied in the game's evaluate) is DLSS's vectors for the Present path, before Launchpad's.
  RingSlot* ring_slot = nullptr;
  if (dlss_motion) {
    // This present's own copy, else the newest at most PRESENT_MOTION_MAX_AGE frames older: still DLSS's vectors, so no switch to Launchpad's.
    std::array<uint64_t, RING_SLOTS> frames = {};
    for (size_t index = 0u; index < RING_SLOTS; ++index) {
      frames[index] = (ring_[index].shared.d3d12 ? ring_[index].frame : 0u);
    }
    if (const sources::PresentMotionPick pick = sources::PickPresentMotion(frames, presents_); pick.slot) {
      ring_slot = &ring_[*pick.slot];
    }
  }
  ID3D12Resource* motion12 = nullptr;
  const std::optional<D3D11_TEXTURE2D_DESC> motion_description = (ring_slot == nullptr ? TextureDesc11(motion) : std::nullopt);
  if (ring_slot != nullptr) {
    motion12 = ring_slot->shared.d3d12.Get();  // DLSS's own vectors this frame; CALIBRA_MV does not cross
    Retire(&motion_.shared);
  } else if (motion_description && motion_description->Format == DXGI_FORMAT_R16G16_FLOAT
      && motion_description->SampleDesc.Count == 1u) {
    const nr::Size size = {motion_description->Width, motion_description->Height};
    if (!motion_.shared.d3d12 || motion_.shared.size != size) {
      Retire(&motion_.shared);
      if (!(motion_.failure && motion_.failure->Matches(size, DXGI_FORMAT_R16G16_FLOAT))) {
        HRESULT share_result = S_OK;
        if (CreateShared(size, DXGI_FORMAT_R16G16_FLOAT,
                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, MOTION_BYTES_PER_TEXEL,
                         L"CaLibra shared motion", &motion_.shared, &share_result)) {
          motion_.failure.reset();
        } else {
          // Logged once: not retried for this size.
          motion_.failure = ShareFailure{.size = size, .format = DXGI_FORMAT_R16G16_FLOAT, .cause = share_result};
          nr::Logf(nr::LogLevel::WARN, "CALIBRA_MV could not be shared with the private Direct3D 12 device (HRESULT {:#010x}); NR runs without LaunchPad's motion",
                   static_cast<uint32_t>(share_result));
        }
      }
    }
    motion12 = motion_.shared.d3d12.Get();  // null when the share failed: NR runs without motion
    motion_keep_.Arrived();
  } else if (motion_.shared.d3d12 && motion_keep_.RetireOnMiss()) {
    Retire(&motion_.shared);  // the motion stopped: the share goes
  }
  // The steps on this bridge's objects; RunBridgedFrame owns their order.
  class Steps final : public BridgeSteps {
   public:
    Steps(D3D11Bridge& bridge, ID3D11Resource* back_buffer, ID3D11Resource* motion, ID3D12Resource* motion12,
          const Recorder& record, const RingSlot* ring_slot)
        : bridge_(bridge), back_buffer_(back_buffer), motion11_(motion), motion12_(motion12), record_(record), ring_slot_(ring_slot) {}
    bool used_mask = false;
    bool executed = false;  // the list was submitted: its surfaces are in use until the side's progress passes it

    void CopyIn() override {
      bridge_.context11_->CopyResource(bridge_.color_.shared.d3d11.Get(), back_buffer_);
      if (motion12_ != nullptr && motion11_ != nullptr) {  // A ring slot was copied in the game's evaluate
        bridge_.context11_->CopyResource(bridge_.motion_.shared.d3d11.Get(), motion11_);
      }
    }
    bool SignalD3D11(uint64_t value) override {
      const HRESULT signalled = bridge_.context11_->Signal(bridge_.to12_11_.Get(), value);
      bridge_.context11_->Flush();  // the private queue's wait must not sit behind an unsubmitted D3D11 signal
      return SUCCEEDED(signalled);
    }
    bool WaitD3D12(uint64_t value) override {
      bridge_.waited12_ = value;  // for Stop, whether or not the queue took it
      return SUCCEEDED(bridge_.side_->Queue()->Wait(bridge_.to12_.Get(), value));
    }
    bool RecordAndExecute(bool* wrote) override {
      ID3D12GraphicsCommandList* const list = bridge_.side_->BeginList();
      if (list == nullptr) return false;
      const BridgeTargets targets = {
          .color = bridge_.color_.shared.d3d12.Get(),
          .mask = (bridge_.mask_fresh_ ? bridge_.mask_.shared.d3d12.Get() : nullptr),
          .motion = motion12_,
          .motion_is_dlss = (ring_slot_ != nullptr),
          .motion_scale_x = (ring_slot_ != nullptr ? ring_slot_->scale_x : 1.f),
          .motion_scale_y = (ring_slot_ != nullptr ? ring_slot_->scale_y : 1.f),
          .motion_region = (ring_slot_ != nullptr ? ring_slot_->region : nr::Rect{}),  // the slot is the vectors' whole size
      };
      if (targets.mask != nullptr) {
        Transition(list, targets.mask, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      }
      if (targets.motion != nullptr) {
        Transition(list, targets.motion, D3D12_RESOURCE_STATE_COMMON, SHADER_READ);
      }
      bool recorded = true;
      try {
        *wrote = record_(list, targets);
      } catch (...) {
        // Half a recording never executes; the queue still signals, so D3D11 never waits in vain.
        nr::Log(nr::LogLevel::ERR, "NR's recording on the private Direct3D 12 device threw; this frame goes without NR");
        recorded = false;
        *wrote = false;
      }
      if (targets.motion != nullptr) {
        Transition(list, targets.motion, SHADER_READ, D3D12_RESOURCE_STATE_COMMON);
      }
      if (targets.mask != nullptr) {
        Transition(list, targets.mask, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      }
      if (!recorded) {
        bridge_.side_->CloseList();
        return false;
      }
      if (!bridge_.side_->ExecuteList()) return false;
      executed = true;
      used_mask = (targets.mask != nullptr);
      return true;
    }
    // progress first: when the queue refuses it, to11_ is never signalled, so D3D11 never waits for this frame.
    bool SignalD3D12(uint64_t value) override {
      return bridge_.side_->SignalProgress(value) && SUCCEEDED(bridge_.side_->Queue()->Signal(bridge_.to11_.Get(), value));
    }
    bool WaitD3D11(uint64_t value) override {
      bridge_.waited11_ = value;  // for Stop, whether or not the context took it
      return SUCCEEDED(bridge_.context11_->Wait(bridge_.to11_11_.Get(), value));
    }
    void CopyOut() override { bridge_.context11_->CopyResource(back_buffer_, bridge_.color_.shared.d3d11.Get()); }

   private:
    D3D11Bridge& bridge_;
    ID3D11Resource* back_buffer_;
    ID3D11Resource* motion11_;
    ID3D12Resource* motion12_;
    const Recorder& record_;
    const RingSlot* ring_slot_;
  };
  Steps steps(*this, back_buffer, (ring_slot != nullptr ? nullptr : motion), motion12, record, ring_slot);
  const uint64_t in = ++last_value_;  // monotonic even when a step fails
  const uint64_t out = ++last_value_;
  const BridgedFrame frame = RunBridgedFrame(steps, in, out);
  if (steps.executed || frame.d3d12_signalled) {
    color_.shared.last_use = out;
    if (steps.used_mask) {
      mask_.shared.last_use = out;
      mask_fresh_ = false;
    }
    if (ring_slot != nullptr) {
      ring_slot->shared.last_use = out;  // the slot, in place of CALIBRA_MV's share
    } else if (motion12 != nullptr) {
      motion_.shared.last_use = out;
    }
  }
  if (frame.d3d12_signalled) {
    watchdog_.Submitted(out, std::chrono::steady_clock::now());  // from submission, after recording
  }
  if (!frame.failure.empty()) {
    Stop(std::format(BRIDGE_STOPPED_LINE, label_, frame.failure));
    nr::Log(nr::LogLevel::ERR, latch_);
  }
  return frame.wrote;
}

MaskCopy D3D11Bridge::CopyMask(ID3D11Resource* mask) {
  if (!latch_.empty()) return {};
  const std::optional<D3D11_TEXTURE2D_DESC> description = TextureDesc11(mask);
  const std::optional<color::MaskFormatInfo> format =
      (description ? color::DescribeMaskFormat(description->Format) : std::nullopt);
  if (!format || description->SampleDesc.Count != 1u) {
    ReleaseMask();
    return {.unsupported = true};
  }
  const nr::Size size = {description->Width, description->Height};
  if (!mask_.shared.d3d12 || mask_.shared.size != size || mask_.shared.format != format->view_format) {
    Retire(&mask_.shared);
    mask_fresh_ = false;
    if (mask_.failure && mask_.failure->Matches(size, format->view_format)) return {};
    HRESULT share_result = S_OK;
    if (!CreateShared(size, format->view_format,
                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS,
                      format->bytes_per_pixel, L"CaLibra shared mask", &mask_.shared, &share_result)) {
      // Logged once: not retried for this size and format.
      mask_.failure = ShareFailure{.size = size, .format = format->view_format, .cause = share_result};
      nr::Logf(nr::LogLevel::WARN, "CALIBRA_MASK could not be shared with the private Direct3D 12 device (DXGI_FORMAT {}, HRESULT {:#010x})",
               static_cast<int>(format->view_format), static_cast<uint32_t>(share_result));
      return {};
    }
    mask_.failure.reset();
  }
  context11_->CopyResource(mask_.shared.d3d11.Get(), mask);
  mask_fresh_ = true;
  return {.size = size};
}

void D3D11Bridge::ReleaseMask() {
  Retire(&mask_.shared);
  mask_fresh_ = false;
}

void D3D11Bridge::Stop(std::string reason) {
  const bool first = latch_.empty();
  if (first) {
    latch_ = std::move(reason);
  }
  // Each fence up to the highest value a wait on it was queued for; nothing waits beyond those. A refused signal (a
  // removed private device) needs no retry: that fence already reads UINT64_MAX, above every wait.
  if (to11_->GetCompletedValue() < waited11_) {
    to11_->Signal(waited11_);
  }
  if (to12_->GetCompletedValue() < waited12_) {
    to12_->Signal(waited12_);
  }
  if (first && on_latch_) {
    on_latch_();
  }
}

bool D3D11Bridge::DiagnosticWaitForGameSignal(DWORD cap_ms) {
  context11_->Flush();
  const ULONGLONG deadline = GetTickCount64() + cap_ms;
  while (to12_->GetCompletedValue() < waited12_) {
    if (GetTickCount64() >= deadline) return false;
    Sleep(1u);
  }
  return true;
}

uint64_t D3D11Bridge::SharedBytes() const {
  return color_.shared.bytes + mask_.shared.bytes + motion_.shared.bytes + dlss_image_.shared.bytes + dlss_pre_image_.shared.bytes
         + dlss_motion_.shared.bytes + dlss_exposure_.shared.bytes + dlss_swap_.shared.bytes + RingBytes();
}

uint64_t D3D11Bridge::RingBytes() const {
  uint64_t bytes = 0u;
  for (const RingSlot& slot : ring_) {
    bytes += slot.shared.bytes;
  }
  return bytes;
}

std::string D3D11Bridge::StatusLine(addon::Placement placement) const {
  // The Details line names the DLSS stage NR runs at.
  const std::string_view where = (placement == addon::Placement::AFTER_DLSS        ? "NR after DLSS on CaLibra's private Direct3D 12 device"
                                  : placement == addon::Placement::BEFORE_UPSCALING ? "NR before upscaling on CaLibra's private Direct3D 12 device"
                                                                                    : "NR runs on a private Direct3D 12 device");
  std::string line = std::format("{}: {} (shared {:.1f} MiB)", label_, where, static_cast<double>(SharedBytes()) / BYTES_PER_MIB);
  if (busy_skips_ > 0u) {
    line += std::format(", {} frame(s) without NR while the bridge was busy", busy_skips_);
  }
  if (const uint64_t ring = RingBytes(); ring > 0u) {
    // As Vulkan's Details line says its copies.
    line += std::format("; DLSS's motion vectors copied in the game's frame ({:.1f} MiB)", static_cast<double>(ring) / BYTES_PER_MIB);
  }
  return line;
}

}  // namespace calibra::bridge
