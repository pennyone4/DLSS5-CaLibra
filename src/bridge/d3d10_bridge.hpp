#pragma once

#include <d3d10_1.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "bridge/d3d11_bridge.hpp"
#include "bridge/keyed_relay.hpp"
#include "bridge/motion_share_keep.hpp"
#include "bridge/private_device_bridge.hpp"
#include "bridge/share_failure.hpp"
#include "nr/types.hpp"

namespace calibra::bridge {
class D3D10Bridge final : public PrivateDeviceBridge {
 public:
  static std::unique_ptr<D3D10Bridge> Create(ID3D10Device* device, Microsoft::WRL::ComPtr<ID3D11Device>* relay_created,
                                             Microsoft::WRL::ComPtr<ID3D12Device>* created, std::string* error);
  ~D3D10Bridge();
  D3D10Bridge(const D3D10Bridge&) = delete;
  D3D10Bridge& operator=(const D3D10Bridge&) = delete;

  [[nodiscard]] ID3D12Device* Device() const override { return bridge_->Device(); }  // native: NGX and every CaLibra object use it
  [[nodiscard]] ID3D12CommandQueue* Queue() const override { return bridge_->Queue(); }
  [[nodiscard]] bool Independent() const override { return bridge_->Independent(); }  // D3D12Side::Independent: whether Retry now can replace it
  BridgeFrame BeginFrame(ID3D10Resource* back_buffer, bool enabled, bool running, std::chrono::steady_clock::time_point now);
  bool Run(ID3D10Resource* back_buffer, ID3D10Resource* motion, const Recorder& record);
  // At the end of the effects: CALIBRA_MASK through a keyed mask into the D3D11 bridge's shared mask.
  MaskCopy CopyMask(ID3D10Resource* mask);
  void ReleaseMask();
  // Stops the bridge for the session and releases every queued fence wait (D3D11Bridge::Stop).
  void Stop(std::string reason) override;
  [[nodiscard]] uint64_t SharedBytes() const override;
  [[nodiscard]] std::string StatusLine() const;
  [[nodiscard]] bool Stopped() const override { return bridge_->Stopped() || relay_->Stopped(); }
  [[nodiscard]] std::string_view Latch() const override { return bridge_->Latch(); }  // the card's reason (the relay's reaches it through its handler)
  [[nodiscard]] uint64_t BusySkips() const override { return bridge_->BusySkips(); }  // the D3D11 bridge's, which StatusLine prints
  [[nodiscard]] std::string_view Label() const override { return bridge_->Label(); }  // the relay's D3D11 bridge is made with its label

 private:
  D3D10Bridge() = default;

  using Keyed = KeyedRelay::Keyed;
  // Why a keyed texture could not be made or opened.
  struct RelayShareCause {
    HRESULT result = S_OK;
    bool bridge = false;
  };
  // A keyed texture that could not be made or opened: retried only for another size or format, or after a re-enable.
  using ShareFailure = ShareFailureOf<RelayShareCause>;

  struct BridgeProblem {
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::string text;
  };

  // Submits the relay's queued work, which is also what destroys what it released: the relay has no Present to do it. The D3D11
  // bridge's own releases are destroyed by the same flush.
  void FlushRelay();

  // Declared first, so released last (after the D3D11 bridge, which is on it): the relay and, last of all, its proxy.
  std::unique_ptr<KeyedRelay> relay_;
  Microsoft::WRL::ComPtr<ID3D10Device> game_;  // the game's device, native
  std::unique_ptr<D3D11Bridge> bridge_;        // on the relay's native device
  Keyed color_;
  Keyed mask_;
  Keyed motion_;
  MotionShareKeep motion_keep_;  // the run of recordings without CALIBRA_MV while motion_ is held
  std::optional<ShareFailure> color_failure_;
  std::optional<ShareFailure> mask_failure_;
  std::optional<ShareFailure> motion_failure_;
  std::optional<BridgeProblem> bridge_problem_;  // the D3D11 bridge's last verdict on the keyed colour
  bool shared_ready_ = false;                    // this frame's BeginFrame returned the D3D11 bridge's shared copy
  std::string problem_;                          // the back buffer's problem, logged once per change
};

}  // namespace calibra::bridge
