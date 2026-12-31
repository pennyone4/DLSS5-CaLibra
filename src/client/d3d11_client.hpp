#pragma once

#include <Windows.h>

#include <d3d11_4.h>
#include <dxgiformat.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "addon/frame_trigger.hpp"
#include "bridge/bridge_sequence.hpp"
#include "bridge/share_failure.hpp"
#include "client/nr_link.hpp"
#include "ipc/protocol.hpp"
#include "nr/types.hpp"

namespace calibra::client {
class D3D11Client {
 public:
  static std::unique_ptr<D3D11Client> Create(ID3D11Device* device, bool allow_fences, std::string* error,
                                             std::string_view label = "Direct3D 11");
  ~D3D11Client();
  D3D11Client(const D3D11Client&) = delete;
  D3D11Client& operator=(const D3D11Client&) = delete;

  [[nodiscard]] ipc::Transport Kind() const { return fenced_ ? ipc::Transport::FENCED : ipc::Transport::KMT; }
  [[nodiscard]] LUID Luid() const { return luid_; }
  ipc::Target Describe(ID3D11Resource* back_buffer, bool enabled, bool running);
  // The same from a description (nullopt: not a 2D texture). D3D10Client has no D3D11 texture to describe while NR is off, but the
  // helper's Session still loads from the back buffer's size and format.
  ipc::Target Describe(const std::optional<D3D11_TEXTURE2D_DESC>& description, bool enabled, bool running);
  bool Apply(const ipc::Reply& reply, NrLink& link);
  // One RUN: the back buffer (and `motion`, this frame's CALIBRA_MV, FENCED only) out, NR, back. True when NR's
  // result reached `back_buffer`.
  bool Run(ID3D11Resource* back_buffer, ID3D11Resource* motion, addon::TriggerPoint point, NrLink& link);
  [[nodiscard]] bool LastRunSent() const { return run_sent_; }  // the last Run put a RUN on the wire
  // At the end of the effects: CALIBRA_MASK into the shared mask, for the next Run (FENCED only).
  MaskCopy CopyMask(ID3D11Resource* mask, NrLink& link);
  void ReleaseMask();
  // destroy_device, the helper gone. True when it released something (a shared texture, a fence or the query): the D3D11 context frees those at
  // its next Flush, which D3D10Client makes only then.
  bool ReleaseAll();
  void Stop(std::string_view reason, NrLink& link);
  // VRAM this side made. FENCED: none (the helper's transport counts the shared textures both sides map).
  [[nodiscard]] uint64_t SharedBytes() const { return kmt_bytes_; }
  [[nodiscard]] std::string Line() const;
  [[nodiscard]] std::string_view Latch() const { return latch_; }  // non-empty once the transport stopped for the session
  // Retry now after the helper stopped (when the front's 2-strike rule allows it): a latch its stop caused (its fences read UINT64_MAX) goes with it.
  void ClearLatch() { latch_.clear(); }
  [[nodiscard]] uint64_t BusySkips() const { return busy_skips_; }

 private:
  D3D11Client() = default;

  // A helper-made texture, opened here.
  struct Shared {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t bytes = 0u;
  };
  // A share that failed: not retried for this size and format until NR is re-enabled.
  using ShareFailure = bridge::ShareFailureOf<HRESULT>;

  // OpenSharedResource1 on `handle` (which the caller closes); false with `result` on failure.
  bool Open(HANDLE handle, Shared* shared, HRESULT* result);
  void ReleaseShared();  // color, mask and motion (the D3D11 side frees them at its next Flush)

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;  // immediate
  Microsoft::WRL::ComPtr<ID3D11Device5> device5_;        // FENCED only
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context4_;
  bool fenced_ = false;
  LUID luid_ = {};

  // FENCED: the helper's two fences, opened on this device. to12 is signalled here (odd values) and waited on by the helper's
  // queue; to11 is signalled by the helper's queue and waited on here.
  Microsoft::WRL::ComPtr<ID3D11Fence> to12_11_;
  Microsoft::WRL::ComPtr<ID3D11Fence> to11_11_;
  Shared color_;
  Shared mask_;
  Shared motion_;
  bool mask_fresh_ = false;  // CopyMask wrote mask_ since the last RUN
  bridge::BridgeWatchdog watchdog_;
  uint64_t last_value_ = 0u;   // the newest fence value handed out
  uint64_t waited11_ = 0u;     // the highest to11 value a D3D11 wait was queued for
  uint64_t pending_out_ = 0u;  // a RUN whose reply never came: its `out`, until to11 reaches it (or the helper is gone)

  // KMT: this side's shared texture, opened by the helper through its global handle.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> kmt_texture_;
  HANDLE kmt_handle_ = nullptr;
  uint32_t kmt_generation_ = 0u;
  nr::Size kmt_size_;
  DXGI_FORMAT kmt_format_ = DXGI_FORMAT_UNKNOWN;
  uint64_t kmt_bytes_ = 0u;
  Microsoft::WRL::ComPtr<ID3D11Query> query_;

  nr::Size described_size_;  // the last Describe's back buffer, for the failures Apply records
  DXGI_FORMAT described_format_ = DXGI_FORMAT_UNKNOWN;
  // What the last SHARE_MASK and SHARE_MOTION asked for: a reply that lands late is opened in Apply, and a failure there is recorded
  // for this size and format (the ones CopyMask and Run look up), not the back buffer's.
  struct ShareAsk {
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  ShareAsk mask_ask_;
  nr::Size motion_ask_size_;
  std::optional<ShareFailure> color_failure_;
  std::optional<ShareFailure> mask_failure_;
  std::optional<ShareFailure> motion_failure_;
  std::string problem_;  // the back buffer's problem, logged once per change
  std::string latch_;
  std::string label_ = "Direct3D 11";  // Create's label
  bool in_flight_ = false;             // a request has no reply yet: no share is touched until a FRAME reply
  bool gpu_pending_ = false;
  bool run_sent_ = false;
  bool floor_probed_ = false;  // KMT: a frame below NR's floor already sent its one RUN
  uint64_t busy_skips_ = 0u;
};

}  // namespace calibra::client
