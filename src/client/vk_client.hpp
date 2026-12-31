#pragma once

#include <Windows.h>

#include <vulkan/vulkan.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "addon/frame_trigger.hpp"
#include "bridge/bridge_sequence.hpp"
#include "bridge/share_failure.hpp"
#include "client/nr_link.hpp"
#include "ipc/protocol.hpp"
#include "nr/types.hpp"
#include "vk/frame.hpp"
#include "vk/game_host.hpp"
#include "vk/interop.hpp"
#include "vk/loader.hpp"

namespace calibra::client {
class VkClient {
 public:
  // The cap on the game thread's waits.
  static constexpr uint32_t WAIT_CAP_MS = 2000u;

  // `device`: the game's Vulkan device (vk::Device::Open), with its record in `device.record`; `allow_fences` false forces SHARED_CPU (the smoke uses it
  // to test it on a device that could do both).
  VkClient(vk::Device device, LUID luid, bool allow_fences);
  VkClient(const VkClient&) = delete;
  VkClient& operator=(const VkClient&) = delete;
  // Frees nothing: FreeVulkan first (destroy_device) or ReleaseAll (the helper is gone), which are the callers that know a host.
  ~VkClient() = default;

  [[nodiscard]] ipc::Transport Kind() const { return fenced_ ? ipc::Transport::FENCED : ipc::Transport::SHARED_CPU; }
  [[nodiscard]] LUID Luid() const { return luid_; }
  [[nodiscard]] const vk::Device& VulkanDevice() const { return interop_.Functions(); }
  ipc::Target Describe(vk::GameHost& host, const vk::ImageInfo& back_buffer, bool enabled, bool running);
  bool Apply(const ipc::Reply& reply, NrLink& link, vk::GameHost& host);
  // The FRAME Describe described was put on the wire (the caller read NrLink's FrameSent after the present): a colour handle that reply, or a late one
  // stashed from an earlier FRAME, brings is imported with the size and format of that FRAME's target.
  void NoteFrameSent();
  void NoteSecondQueue() { second_queue_ = true; }
  bool Run(vk::GameHost& host, const vk::ImageInfo& back_buffer, vk::Usage entry_state, const vk::ImageInfo& motion, addon::TriggerPoint point,
           NrLink& link, vk::GameHost* present_host = nullptr);
  [[nodiscard]] bool LastRunSent() const { return run_sent_; }  // the last Run put a RUN on the wire
  // At the end of the effects: CALIBRA_MASK into the shared mask, for the next Run.
  MaskCopy CopyMask(vk::GameHost& host, const vk::ImageInfo& mask, NrLink& link);
  void ReleaseMask(vk::GameHost& host);
  // The helper is gone (or this transport is): every shared surface and imported fence goes behind a fence of the queue. True when it held any.
  bool ReleaseAll(vk::GameHost& host);
  // destroy_device: every Vulkan object, through ReShade's API for the images and the functions its layer does not intercept for the rest. `host`
  // needs only the device.
  void FreeVulkan(vk::GameHost& host);
  // What this side imported (the helper's transport counts the same textures as its own VRAM, so the overlay never adds it).
  [[nodiscard]] uint64_t ImportedBytes() const { return color_.bytes + mask_.bytes + motion_.bytes; }
  // On calibra.addon64, after ReleaseAll, once the device's NR left the helper: frees what the queue has passed. True when nothing is retired and no
  // capped wait is in flight any more; everything is freed then, and the client may go (it holds no Vulkan object).
  bool FreeRetired(vk::GameHost& host);
  // The Details line. `route_reason` (calibra.addon64 only): why a 64-bit Vulkan device's NR runs in the helper; the line then names that route.
  [[nodiscard]] std::string Line(std::string_view route_reason = {}) const;
  [[nodiscard]] std::string_view Latch() const { return latch_; }  // non-empty once the client stopped for the session
  // Retry now after the helper stopped (when the front's 2-strike rule allows it): a latch its stop caused (its fences read UINT64_MAX) goes with it.
  void ClearLatch() { latch_.clear(); }
  [[nodiscard]] uint64_t BusySkips() const { return busy_skips_; }

 private:
  // A helper-made texture, imported here.
  struct Shared {
    vk::SharedImage vulkan;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t bytes = 0u;
  };
  // A share that failed: not retried for this size and format until NR is re-enabled. The cause is the failing Vulkan step and its result.
  using ShareFailure = bridge::ShareFailureOf<std::string>;
  // What the last SHARE_MASK and SHARE_MOTION asked for: a reply that lands late is imported in Apply, and a failure there is recorded for this size and
  // format (the ones CopyMask and Run look up), not the back buffer's.
  struct ShareAsk {
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };

  // Imports `handle` (which the caller closes) into `shared`, retiring what it held. False, with `failure` set, when the import failed.
  bool Import(vk::GameHost& host, HANDLE handle, nr::Size size, DXGI_FORMAT format, uint32_t bytes_per_pixel, Shared* shared, std::string* failure);
  void Retire(vk::GameHost& host, Shared* shared);
  void ReleaseShared(vk::GameHost& host);  // colour, mask and motion
  // Stops the client for the session ("The Vulkan bridge stopped: ..."): no new wait is ever queued again, the helper's side latches and CPU-signals both
  // fences up to the waited values, and the shared surfaces go.
  void Stop(std::string_view reason, NrLink& link, vk::GameHost& host);
  // Count a capped wait timeout in consecutive; bridge::MAX_CONSECUTIVE_TIMEOUTS stops the client. Callers own the reset point.
  void NoteTimeout(uint32_t* consecutive, std::string_view what, NrLink& link, vk::GameHost& host);
  // This frame's present-queue wait, once: true when the frame may go on (no second queue, or the wait is done).
  bool SyncPresentQueue(vk::GameHost* present_host, vk::GameHost& host, NrLink& link);
  bool RunFenced(vk::GameHost& host, const vk::ImageInfo& back_buffer, vk::Usage entry_state, const vk::ImageInfo& motion, ipc::Run run,
                 NrLink& link, vk::GameHost* present_host);
  bool RunCpuOrdered(vk::GameHost& host, const vk::ImageInfo& back_buffer, vk::Usage entry_state, const vk::ImageInfo& motion, ipc::Run run,
                     NrLink& link, vk::GameHost* present_host);
  // The CALIBRA_MV to copy in this frame: shares the motion texture for `motion` when it needs one (retired when a recording comes without one). The
  // source to copy, or an empty info (no motion, or a share that failed). A share whose reply is late sets `in_flight_`: the frame must not go on.
  vk::ImageInfo PrepareMotion(vk::GameHost& host, const vk::ImageInfo& motion, NrLink& link);

  vk::Interop interop_;
  LUID luid_ = {};
  bool fenced_ = false;
  std::string cpu_reason_;  // why SHARED_CPU, when it is
  // FENCED: the helper's two fences, imported. to12 is signalled here (odd values) and waited on by the helper's queue; to11 is signalled by the helper's
  // queue and waited on here.
  VkSemaphore to12_vk_ = VK_NULL_HANDLE;
  VkSemaphore to11_vk_ = VK_NULL_HANDLE;
  Shared color_;
  Shared mask_;
  Shared motion_;
  bool mask_fresh_ = false;  // CopyMask wrote mask_ since the last RUN
  bridge::BridgeWatchdog watchdog_;
  uint64_t last_value_ = 0u;   // the newest fence value handed out
  uint64_t waited11_ = 0u;     // the highest to11 value a Vulkan wait was queued for
  uint64_t pending_out_ = 0u;  // a RUN whose reply never came: its `out`, until to11 reaches it (or the helper is gone)

  ShareAsk frame_ask_;
  bool frame_asks_colour_ = false;
  ShareAsk color_ask_;
  ShareAsk mask_ask_;
  nr::Size motion_ask_size_;
  std::optional<ShareFailure> color_failure_;
  std::optional<ShareFailure> mask_failure_;
  std::optional<ShareFailure> motion_failure_;
  std::string problem_;  // the back buffer's problem, logged once per change
  std::string latch_;
  bool in_flight_ = false;  // a request has no reply yet: no share is touched until a FRAME reply
  bool run_sent_ = false;
  bool floor_probed_ = false;  // SHARED_CPU: a frame below NR's floor already sent its one RUN
  bool second_queue_ = false;
  bool present_synced_ = false;           // this frame's present-queue wait is done; Describe clears it
  uint32_t present_queue_timeouts_ = 0u;  // consecutive 2 s timeouts of the present-queue wait
  uint32_t cpu_timeouts_ = 0u;            // consecutive 2 s timeouts of SHARED_CPU's copy-in wait
  uint64_t busy_skips_ = 0u;
};

}  // namespace calibra::client
