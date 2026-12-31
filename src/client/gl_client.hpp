#pragma once

#include <Windows.h>

#include <dxgiformat.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "addon/frame_trigger.hpp"
#include "bridge/bridge_sequence.hpp"
#include "bridge/share_failure.hpp"
#include "client/nr_link.hpp"
#include "gl/format.hpp"
#include "gl/functions.hpp"
#include "gl/game_host.hpp"
#include "gl/interop.hpp"
#include "ipc/protocol.hpp"
#include "nr/types.hpp"

namespace calibra::client {
class GlClient {
 public:
  // The cap on the game thread's waits.
  static constexpr uint32_t WAIT_CAP_MS = 2000u;

  // `functions`: gl::Functions::Load's (the runtime's context current); `allow_fences` false forces SHARED_CPU (the smoke uses it to test it on a context that
  // could do both).
  GlClient(gl::Functions functions, LUID luid, bool allow_fences);
  GlClient(const GlClient&) = delete;
  GlClient& operator=(const GlClient&) = delete;
  // Frees nothing, and makes no GL call: ForgetGl (destroy_device) or ReleaseAll (the helper is gone) first. Closes a fence handle it still holds.
  ~GlClient();

  [[nodiscard]] ipc::Transport Kind() const { return fenced_ ? ipc::Transport::FENCED : ipc::Transport::SHARED_CPU; }
  [[nodiscard]] LUID Luid() const { return luid_; }
  [[nodiscard]] const gl::Functions& Gl() const { return interop_.Gl(); }
  ipc::Target Describe(gl::GameHost& host, const gl::ImageInfo& back_buffer, bool at_present, bool enabled, bool running);
  bool Apply(const ipc::Reply& reply, NrLink& link, gl::GameHost& host);
  // The FRAME Describe described was put on the wire (the caller read NrLink's FrameSent after the present): a colour handle that reply, or a late one stashed
  // from an earlier FRAME, brings is imported with the size and format of that FRAME's target.
  void NoteFrameSent();
  // One RUN: `frame` (FB0 at PRESENT, the event's rtv resource at the technique and after the effects) and `motion` (this frame's CALIBRA_MV: an empty info for
  // none) out, NR, back. True when NR's result reached `frame`.
  bool Run(gl::GameHost& host, const gl::ImageInfo& frame, const gl::ImageInfo& motion, addon::TriggerPoint point, NrLink& link);
  [[nodiscard]] bool LastRunSent() const { return run_sent_; }  // the last Run put a RUN on the wire
  // At the end of the effects: CALIBRA_MASK into the shared mask, for the next Run.
  MaskCopy CopyMask(gl::GameHost& host, const gl::ImageInfo& mask, NrLink& link);
  void ReleaseMask(gl::GameHost& host);
  // The helper is gone (or this transport is): every shared surface and imported fence goes (deleted now, or at the next valid frame). True when it held any.
  bool ReleaseAll(gl::GameHost& host);
  // destroy_device: every GL name forgotten WITHOUT a GL call (they die with the share group).
  void ForgetGl();
  // What this side imported (the helper's transport counts the same textures as its own VRAM, so the overlay never adds it).
  [[nodiscard]] uint64_t ImportedBytes() const { return color_.bytes + mask_.bytes + motion_.bytes; }
  [[nodiscard]] std::string Line() const;
  [[nodiscard]] std::string_view Latch() const { return latch_; }  // non-empty once the client stopped for the session
  // Retry now after the helper stopped (when the front's 2-strike rule allows it): a latch its stop caused (its fences read UINT64_MAX) goes with it.
  void ClearLatch() { latch_.clear(); }
  [[nodiscard]] uint64_t BusySkips() const { return busy_skips_; }

 private:
  // A helper-made texture, imported here.
  struct Shared {
    gl::SharedTexture gl;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t bytes = 0u;
    // What host.Copy takes for the shared texture.
    [[nodiscard]] gl::ImageInfo Image() const { return {.handle = gl.Handle(), .size = size, .format = format, .samples = 1u}; }
  };
  // A share that failed: not retried for this size and format until NR is re-enabled. The cause is the failing GL call and its error.
  using ShareFailure = bridge::ShareFailureOf<std::string>;
  // What the last SHARE_MASK and SHARE_MOTION asked for: a reply that lands late is imported in Apply, and a failure there is recorded for this size and
  // format (the ones CopyMask and Run look up), not the back buffer's.
  struct ShareAsk {
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };

  // Imports `handle` (which the caller closes; `allocation_bytes` is the helper's GetResourceAllocationInfo size) into `shared`, retiring what it held. False,
  // with `failure` set, when the host is not valid or the import failed.
  bool Import(gl::GameHost& host, HANDLE handle, uint64_t allocation_bytes, nr::Size size, DXGI_FORMAT format, uint32_t bytes_per_pixel, Shared* shared,
              std::string* failure);
  void Retire(gl::GameHost& host, Shared* shared);
  void ReleaseShared(gl::GameHost& host);  // colour, mask and motion
  void CloseHeldFences();
  // Stops the client for the session ("The OpenGL bridge stopped: ..."): no new wait is ever queued again, the helper's side latches and CPU-signals both
  // fences up to the waited values, and the shared surfaces go.
  void Stop(std::string_view reason, NrLink& link, gl::GameHost& host);
  // Count a capped wait timeout in consecutive; bridge::MAX_CONSECUTIVE_TIMEOUTS stops the client. Callers own the reset point.
  void NoteTimeout(uint32_t* consecutive, std::string_view what, NrLink& link, gl::GameHost& host);
  bool RunFenced(gl::GameHost& host, const gl::ImageInfo& frame, const gl::ImageInfo& motion, ipc::Run run, NrLink& link);
  bool RunCpuOrdered(gl::GameHost& host, const gl::ImageInfo& frame, const gl::ImageInfo& motion, ipc::Run run, NrLink& link);
  // The CALIBRA_MV to copy in this frame: shares the motion texture for `motion` when it needs one (retired when a recording comes without one). The source to
  // copy, or an empty info (no motion, or a share that failed). A share whose reply is late sets `in_flight_`: the frame must not go on.
  gl::ImageInfo PrepareMotion(gl::GameHost& host, const gl::ImageInfo& motion, NrLink& link);

  gl::Interop interop_;
  LUID luid_ = {};
  bool fenced_ = false;
  std::string cpu_reason_;  // why SHARED_CPU, when it is
  // FENCED: the helper's two fences, imported. to12 is signalled here (odd values) and waited on by the helper's queue; to11 is signalled by the helper's queue
  // and waited on here. The NT handles are held (not closed) from the reply that brought them until a valid frame imported them.
  GLuint to12_gl_ = 0u;
  GLuint to11_gl_ = 0u;
  HANDLE held_to12_ = nullptr;
  HANDLE held_to11_ = nullptr;
  Shared color_;
  Shared mask_;
  Shared motion_;
  bool mask_fresh_ = false;  // CopyMask wrote mask_ since the last RUN
  bridge::BridgeWatchdog watchdog_;
  uint64_t last_value_ = 0u;           // the newest fence value handed out
  uint64_t waited11_ = 0u;             // the highest to11 value a GL wait was queued for
  uint64_t pending_out_ = 0u;
  uint64_t helper_to11_ = 0u;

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
  uint32_t cpu_timeouts_ = 0u;  // consecutive 2 s timeouts of SHARED_CPU's copy-in wait
  uint64_t busy_skips_ = 0u;
};

}  // namespace calibra::client
