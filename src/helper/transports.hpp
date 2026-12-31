#pragma once

#include <Windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "addon/device_context.hpp"
#include "bridge/d3d12_side.hpp"
#include "ipc/protocol.hpp"

namespace calibra::helper {
class Transport {
 public:
  virtual ~Transport() = default;

  virtual addon::TargetInfo Describe(const ipc::Target& target, bool enabled, bool running, ipc::Handles* handles) = 0;
  virtual void Run(const ipc::Run& run, addon::DeviceContext& context, ipc::Reply* reply, uint64_t* complete_at) = 0;
  // CALIBRA_MASK went away (no enabled effect writes it), so the shared mask is retired (every transport).
  virtual void ReleaseMask() {}
  // SHARE_MASK and SHARE_MOTION (every transport): FENCED makes the shared texture and hands its NT handle back, BLOCK makes a
  // block (a file mapping opened as a heap) and hands its mapping, size and row pitch back, KMT opens the add-on's shared texture.
  virtual void Share(ipc::RequestKind kind, const ipc::Share& share, ipc::Reply* reply);
  // The two shared fences' completed values right now, for every reply (Reply::to12_completed and to11_completed). FENCED reads them
  // (UINT64_MAX once its device was removed); every other transport has no fences and answers 0 and 0.
  virtual void FenceValues(uint64_t* to12, uint64_t* to11) const {
    *to12 = 0u;
    *to11 = 0u;
  }
  // The add-on's watchdog tripped, or its device is going: latches this transport with `reason`. FENCED also signals both
  // shared fences from the CPU, up to the highest value a wait on them was queued for.
  virtual void Stop(uint64_t waited11, std::string_view reason) = 0;
  // DETACH: retires every surface and drops what was opened from the add-on. The next ATTACH makes a new transport.
  virtual void Detach() = 0;
  [[nodiscard]] virtual uint64_t SurfaceBytes() const = 0;
  [[nodiscard]] virtual std::string Line() const = 0;  // "frames cross through shared memory", ...
};

// The transport `kind` names, on `side`; nullptr with `error` set for NONE, or when its objects could not be made.
[[nodiscard]] std::unique_ptr<Transport> MakeTransport(ipc::Transport kind, bridge::D3D12Side& side, std::string* error);

}  // namespace calibra::helper
