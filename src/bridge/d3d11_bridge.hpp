#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "addon/device_context.hpp"
#include "bridge/bridge_sequence.hpp"
#include "bridge/d3d12_side.hpp"
#include "bridge/motion_share_keep.hpp"
#include "bridge/private_device_bridge.hpp"
#include "bridge/share_failure.hpp"
#include "nr/types.hpp"
#include "sources/present_motion_ring.hpp"

namespace calibra::bridge {
// Both shader-read states: how NrPipeline keeps its mask copy, and how CALIBRA_MV is read.
inline constexpr D3D12_RESOURCE_STATES SHADER_READ =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The game API's name in the Direct3D 11 bridge's texts ("The Direct3D 11 bridge stopped: ...").
inline constexpr std::string_view D3D11_BRIDGE_LABEL = "Direct3D 11";

// A whole-resource transition barrier.
void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after);

// The FrameHost of a bridged recording. The private list, with the shared back buffer as the target.
class ListFrameHost final : public addon::FrameHost {
 public:
  ListFrameHost(ID3D12GraphicsCommandList* list, ID3D12Resource* target) : list_(list), target_(target) {}
  void FlushPending() override {}  // No-op: the private list holds only this recording
  ID3D12GraphicsCommandList* NativeList() override { return list_; }
  void TargetBarrier(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) override {
    Transition(list_, target_, before, after);
  }

 private:
  ID3D12GraphicsCommandList* list_;
  ID3D12Resource* target_;
};

// What one bridged recording gets on the private device.
struct BridgeTargets {
  ID3D12Resource* color = nullptr;   // the back buffer's shared copy: COMMON on entry, and COMMON again on return
  ID3D12Resource* mask = nullptr;    // A fresh CALIBRA_MASK copy, COPY_SOURCE; null when none arrived since the last run
  ID3D12Resource* motion = nullptr;  // this frame's CALIBRA_MV, SHADER_READ; null without one
  bool motion_is_dlss = false;
  // DLSS's vectors' scale with `motion_is_dlss` (Direct3D 11's ring keeps the raw vectors); 1 for Vulkan's scaled copies and Launchpad's.
  float motion_scale_x = 1.f;
  float motion_scale_y = 1.f;
  nr::Rect motion_region;  // `motion`'s subrect (a ring slot's region, at (0, 0)); empty: the whole texture
};

// Records NR on `list` and says whether it wrote targets.color: the copy back to D3D11 follows only then.
using Recorder = std::function<bool(ID3D12GraphicsCommandList* list, const BridgeTargets& targets)>;

struct BridgeFrame {
  ID3D12Resource* color = nullptr;  // the shared copy, DeviceContext::BeginFrame's target; null while unavailable
  // The back buffer's, also while `color` is null (NR off): the Session decides to load from them.
  nr::Size size;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  std::string_view problem;  // why the back buffer cannot reach NR; views the bridge's own text until the next call
};

// CopyMask's result.
struct MaskCopy {
  std::optional<nr::Size> size;  // copied: the next recording gets it
  bool unsupported = false;      // NR cannot read this format; any other failure is a share that failed
  bool relay_failed = false;     // that share was the D3D10 relay's own keyed one, not the private device's
};

// Which DLSS stage a hand-off runs.
enum class DlssStage : uint8_t {
  AFTER_DLSS,        // DLSS's output region crosses, NR writes it, and it comes back into the output
  BEFORE_UPSCALING,
};
// One DLSS evaluate's game resources for a hand-off (the NGX block's, valid for this call), on the game's Direct3D 11 device.
struct DlssHandoffInput {
  DlssStage stage = DlssStage::AFTER_DLSS;
  ID3D11Resource* image = nullptr;     // After DLSS: DLSS's Output; Before upscaling: its Color
  nr::Rect region;                     // the region NR runs on, inside `image` (ResolveRegion11)
  ID3D11Resource* motion = nullptr;    // DLSS's motion vectors, or null
  nr::Rect motion_region;              // inside `motion` (ResolveRegion11)
  ID3D11Resource* exposure = nullptr;  // the 1x1 exposure texture, or null
  // Split chain: the chain runs both DLSS stages (a Before + After split), so the other stage's shares stay. Otherwise a hand-off frees them, as the
  // single share of before was re-made for whichever stage ran: one stage allocates exactly what it did.
  bool keep_other_stage = false;
};
// What the recorder gets on the private device. Every texture is COMMON on entry and must be COMMON again on return (the mask: COPY_SOURCE, as
// BridgeTargets::mask).
struct DlssHandoffTargets {
  ID3D12Resource* image = nullptr;
  nr::Rect region;                     // NR's region inside `image`
  ID3D12Resource* motion = nullptr;    // the motion region's copy at (0, 0); null without one, or when it cannot be shared
  nr::Rect motion_region;
  ID3D12Resource* exposure = nullptr;  // the exposure texture's copy; null without one
  ID3D12Resource* mask = nullptr;      // A fresh CALIBRA_MASK copy (CopyMask), or null
  ID3D12Resource* swap = nullptr;
};
using DlssRecorder = std::function<bool(ID3D12GraphicsCommandList* list, const DlssHandoffTargets& targets)>;
enum class DlssSkip : uint8_t {
  NONE,
  STOPPED,             // the bridge latched (the watchdog, a removal, a refused step)
  BUSY,                // the allocator ring: this evaluate goes without NR
  NO_INPUT,            // the region is empty or outside its texture this evaluate
  UNSUPPORTED_FORMAT,
  SHARE_FAILED,
};
struct DlssHandoff {
  bool wrote = false;
  bool executed = false;
  ID3D11Resource* color = nullptr;
  DlssSkip skipped = DlssSkip::NONE;
  std::string problem;              // UNSUPPORTED_FORMAT: why, for Setup and the log
};
// A 2D texture's description; nullopt for anything else (was d3d11_bridge.cpp's TextureDesc).
[[nodiscard]] std::optional<D3D11_TEXTURE2D_DESC> TextureDesc11(ID3D11Resource* resource);
// `region` inside `texture`, or its whole size when `region` is empty; empty when it is not a 2D texture or the region lies outside it.
[[nodiscard]] nr::Rect ResolveRegion11(ID3D11Resource* texture, nr::Rect region);

class D3D11Bridge final : public PrivateDeviceBridge {
 public:
  static std::unique_ptr<D3D11Bridge> Create(ID3D11Device* device, Microsoft::WRL::ComPtr<ID3D12Device>* created,
                                             std::string* error, std::string_view label = D3D11_BRIDGE_LABEL);
  // Waits up to 2 s for the private queue, then releases everything, the created device last. Under ReShade, destroy
  // it only outside the add-on's lock. It never signals a fence: Stop does, before DeviceContext::Teardown.
  ~D3D11Bridge();
  D3D11Bridge(const D3D11Bridge&) = delete;
  D3D11Bridge& operator=(const D3D11Bridge&) = delete;

  [[nodiscard]] ID3D12Device* Device() const override { return side_->Device(); }  // native: NGX and every CaLibra object use it
  [[nodiscard]] ID3D12CommandQueue* Queue() const override { return side_->Queue(); }
  [[nodiscard]] bool Independent() const override { return side_->Independent(); }  // D3D12Side::Independent: whether Retry now can replace it
  BridgeFrame BeginFrame(ID3D11Resource* back_buffer, bool enabled, bool running,
                         std::chrono::steady_clock::time_point now, bool present_copy = true);
  bool Run(ID3D11Resource* back_buffer, ID3D11Resource* motion, const Recorder& record, bool dlss_motion = false);
  // At the end of the effects: CALIBRA_MASK into the shared mask, for the next Run's targets.mask.
  MaskCopy CopyMask(ID3D11Resource* mask);
  void ReleaseMask();
  DlssHandoff RunDlss(const DlssHandoffInput& input, const DlssRecorder& record, std::chrono::steady_clock::time_point now);
  // The DLSS stages' shares go (NR runs at Present, or is off), each once the private queue has passed it.
  void ReleaseDlss();
  bool CopyPresentMotion(ID3D11Resource* motion, nr::Rect region, float scale_x, float scale_y);
  // The ring goes (its copies are not wanted: NR off, not at Present, or Motion vectors not DLSS's), each slot once the private queue has passed it.
  void ReleasePresentMotion();
  void Stop(std::string reason) override;
  // The owner that must pass the latch on (D3D10Bridge into its relay) sets it once, and clears it before it is destroyed. The first Stop calls it after the
  // latch is set and the fences are signalled; the 64-bit D3D11 path sets none.
  void OnLatch(std::function<void()> handler) { on_latch_ = std::move(handler); }
  bool DiagnosticWaitForGameSignal(DWORD cap_ms);
  [[nodiscard]] uint64_t SharedBytes() const override;
  // The Details line names the stage NR runs at (`placement`, the context's).
  [[nodiscard]] std::string StatusLine(addon::Placement placement = addon::Placement::PRESENT) const;
  [[nodiscard]] bool Stopped() const override { return !latch_.empty(); }    // the D3D10 bridge's one latch
  [[nodiscard]] std::string_view Latch() const override { return latch_; }   // the card's reason; empty while it runs
  [[nodiscard]] uint64_t BusySkips() const override { return busy_skips_; }  // the D3D10 bridge's status line
  [[nodiscard]] std::string_view Label() const override { return label_; }  // Create's label
  // Split chain: a three-stage chain makes three private lists per frame (two mid-frame hand-offs and the present's): the allocator ring
  // grows once from 8 to 12 (logged), and never shrinks. The default path keeps 8.
  void GrowRingForSplit();
  [[nodiscard]] size_t RingSize() const { return side_->RingSize(); }
  // Split chain: the shares the DLSS stages and the Present ring made so far (EnsureShared's), for the tests: a Before + After split makes none
  // per evaluate once both stages hold theirs.
  [[nodiscard]] uint64_t DlssSharesMade() const { return dlss_shares_made_; }
  bool TakeReleased() { return std::exchange(released_, false); }

 private:
  D3D11Bridge() = default;

  // A texture on the private device, shared through an NT handle and opened on the D3D11 device.
  struct Shared {
    Microsoft::WRL::ComPtr<ID3D12Resource> d3d12;
    Microsoft::WRL::ComPtr<ID3D11Resource> d3d11;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t bytes = 0u;
    uint64_t last_use = 0u;  // the side's progress value after the newest submitted recording that used it
    // CreateShared's flags, so EnsureShared never hands After DLSS (a UAV) a texture Before upscaling made without one at the same size and format.
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
  };
  // A failed share, with the failing call's HRESULT. Keyed by size, format and creation flags, so one stage's incompatible flags cannot block the
  // other stage at the same size and format.
  using ShareFailure = ShareFailureOf<HRESULT>;
  // A share and the failure that stops it being made again for the same key. Retire empties `shared` only: the failure outlives the texture it was for.
  struct ShareSlot {
    Shared shared;
    std::optional<ShareFailure> failure;
  };
  // Creates `shared` in COMMON (the state D3D12 requires while the other API may touch it). False, leaving `shared`
  // untouched, on failure; `result` gets the failing call's HRESULT (S_OK on success), for the caller's diagnostic.
  bool CreateShared(nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, uint32_t bytes_per_pixel,
                    const wchar_t* name, Shared* shared, HRESULT* result);
  // Frees `shared` once the game's D3D11 context and then the private queue have passed its last use, and empties it.
  void Retire(Shared* shared);
  // Hands each retired pair whose event query has completed to the side, which frees it now or after the private queue's last use.
  // True when one was released at once.
  bool HandOverFinished();
  // The watchdog of BeginFrame, also run at every hand-off: a removed private device, or no progress for BridgeWatchdog::LIMIT while NR's work is
  // outstanding, stops the bridge (Stop signals both fences from the CPU, so the game's queue goes on).
  void CheckWatchdog(std::chrono::steady_clock::time_point now);
  // `shared` for (size, format, flags) unless it already matches; false, with `failure` set and one WARN naming `what`, when it cannot be made.
  // Not retried for that size and format until NR is re-enabled.
  bool EnsureShared(Shared* shared, std::optional<ShareFailure>* failure, nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                    uint32_t bytes_per_pixel, std::string_view what);
  // The Present ring's shared bytes (in SharedBytes, and named on the Details line).
  [[nodiscard]] uint64_t RingBytes() const;

  // The private device, queue, allocator ring, list, `progress` fence and retire list. Declared first, so
  // released last: its created device is the one D3D12Side made (on the fallback, D3D12CreateDevice's: ReShade's proxy in a game).
  std::unique_ptr<D3D12Side> side_;
  Microsoft::WRL::ComPtr<ID3D12Fence> to12_;  // D3D11 -> D3D12: odd values, D3D11 signals, the private queue waits
  Microsoft::WRL::ComPtr<ID3D12Fence> to11_;  // D3D12 -> D3D11: even values, the private queue signals, D3D11 waits
  Microsoft::WRL::ComPtr<ID3D11Device5> device11_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context11_;  // the immediate context
  Microsoft::WRL::ComPtr<ID3D11Fence> to12_11_;             // to12_ and to11_, opened on the D3D11 device
  Microsoft::WRL::ComPtr<ID3D11Fence> to11_11_;
  ShareSlot color_;
  ShareSlot mask_;
  ShareSlot motion_;         // LaunchPad's CALIBRA_MV, shared like the mask
  MotionShareKeep motion_keep_;  // the run of recordings without CALIBRA_MV while motion_ is held
  bool mask_fresh_ = false;  // CopyMask wrote mask_ since the last recording
  ShareSlot dlss_image_;      // After DLSS's output region
  ShareSlot dlss_pre_image_;
  ShareSlot dlss_motion_;     // the motion region
  ShareSlot dlss_exposure_;   // 1x1
  ShareSlot dlss_swap_;
  static constexpr size_t RING_SLOTS = sources::PRESENT_MOTION_SLOTS;  // room for the grown ring
  size_t ring_slots_ = sources::PRESENT_MOTION_MIN_SLOTS;              // the slots in use
  struct RingSlot {
    Shared shared;        // the vectors' whole size, so a dynamic render size never remakes it inside the evaluate
    nr::Rect region;      // the copied region, at (0, 0)
    uint64_t frame = 0u;  // the present it was copied for (presents_ + 1 at the copy); 0: none
    float scale_x = 1.f;  // MV.Scale x MotionScale: the slot keeps the raw vectors
    float scale_y = 1.f;
  };
  std::array<RingSlot, RING_SLOTS> ring_;
  std::optional<ShareFailure> ring_failure_;
  // Every share's failure, the Present ring's included: BeginFrame forgets them all while NR is disabled, so re-enabling retries every share.
  [[nodiscard]] auto Failures() {
    return std::array{&color_.failure, &mask_.failure, &motion_.failure, &dlss_image_.failure, &dlss_pre_image_.failure,
                      &dlss_motion_.failure, &dlss_exposure_.failure, &dlss_swap_.failure, &ring_failure_};
  }
  // Retire's pairs until the game's D3D11 context has passed them. The context copies into and out of the shares (the Present ring,
  // the DLSS hand-off, the Present path's copies), and the private queue's progress says nothing about that work.
  struct Pending {
    Microsoft::WRL::ComPtr<ID3D12Resource> d3d12;
    Microsoft::WRL::ComPtr<ID3D11Resource> d3d11;
    Microsoft::WRL::ComPtr<ID3D11Query> done;  // an event query ended on context11_ when the pair was retired
    uint64_t last_use = 0u;
  };
  std::vector<Pending> pending_;
  uint64_t presents_ = 0u;  // BeginFrame calls: the frame being rendered is presents_ + 1
  bool released_ = false;  // an object on the D3D11 device was released since TakeReleased last said so
  BridgeWatchdog watchdog_;
  uint64_t last_value_ = 0u;  // the newest fence value handed out
  uint64_t waited12_ = 0u;    // the highest to12_ value the private queue was asked to wait for
  uint64_t waited11_ = 0u;    // the highest to11_ value a D3D11 wait was queued for
  uint64_t busy_skips_ = 0u;
  bool ring_growth_failed_ = false;  // logged once
  uint64_t dlss_shares_made_ = 0u;  // DlssSharesMade
  std::string problem_;                // the back buffer's problem, logged once per change
  std::string latch_;                  // set once: the bridge stopped for the session
  std::function<void()> on_latch_;     // called once, when the latch is first set, by the owner that must pass it on
  std::string label_{D3D11_BRIDGE_LABEL};  // Create's label
};

}  // namespace calibra::bridge
