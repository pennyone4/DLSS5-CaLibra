#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace calibra::bridge {
// The latch text and log line of every private-device bridge: `{}` is the bridge's label (Label()), then the failure.
inline constexpr char BRIDGE_STOPPED_LINE[] = "The {} bridge stopped: {}";

class PrivateDeviceBridge {
 public:
  PrivateDeviceBridge(const PrivateDeviceBridge&) = delete;
  PrivateDeviceBridge& operator=(const PrivateDeviceBridge&) = delete;

  [[nodiscard]] virtual ID3D12Device* Device() const = 0;  // native: NGX and every CaLibra object use it
  [[nodiscard]] virtual ID3D12CommandQueue* Queue() const = 0;
  [[nodiscard]] virtual bool Independent() const = 0;  // D3D12Side::Independent: whether Retry now can replace it
  // Stops the bridge for the session and releases every queued cross-API wait; the first reason is kept.
  virtual void Stop(std::string reason) = 0;
  [[nodiscard]] virtual std::string_view Latch() const = 0;  // the card's reason; empty while it runs
  [[nodiscard]] virtual bool Stopped() const = 0;
  [[nodiscard]] virtual uint64_t SharedBytes() const = 0;  // the shared surfaces, which the panel counts as CaLibra's
  // The game API's name as the bridge's texts spell it ("The {} bridge stopped: ..."): Direct3D 11, Direct3D 10, Vulkan, OpenGL.
  [[nodiscard]] virtual std::string_view Label() const = 0;
  // Recordings that went without NR because the private allocator ring was busy (on Vulkan and OpenGL also a CPU-ordered recording still in
  // flight past its capped wait; on Direct3D 11 also DLSS-stage evaluates), since the bridge was made. D3D10Bridge: its D3D11 bridge's count.
  [[nodiscard]] virtual uint64_t BusySkips() const = 0;

 protected:
  PrivateDeviceBridge() = default;
  ~PrivateDeviceBridge() = default;
};

}  // namespace calibra::bridge
