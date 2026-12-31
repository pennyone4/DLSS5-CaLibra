#pragma once

#include <Windows.h>

#include <d3d9.h>
#include <dxgiformat.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "addon/frame_trigger.hpp"
#include "client/nr_link.hpp"
#include "ipc/protocol.hpp"

namespace calibra::client {
// What a D3D9 format crosses as. An X8R8G8B8 or A2R10G10B10 image crosses through a converting StretchRect into its
// twin (both exact both ways); the others cross as they are.
struct D3D9FormatMap {
  D3DFORMAT source;
  D3DFORMAT twin;
  DXGI_FORMAT dxgi;
  uint32_t bytes_per_pixel;
};

class D3D9Client {
 public:
  static std::unique_ptr<D3D9Client> Create(IDirect3DDevice9* device, std::string* error);
  ~D3D9Client();
  D3D9Client(const D3D9Client&) = delete;
  D3D9Client& operator=(const D3D9Client&) = delete;

  [[nodiscard]] ipc::Transport Kind() const { return ex_ ? ipc::Transport::KMT : ipc::Transport::BLOCK; }  // KMT on a 9Ex device
  [[nodiscard]] LUID Luid() const { return luid_; }
  ipc::Target Describe(IDirect3DSurface9* source, bool running, bool at_present);
  // The FRAME reply's news (the reply of a FRAME sent this present): pull and map a new block; release everything when the
  // helper's NR is not running.
  void Apply(const ipc::Reply& reply, NrLink& link);
  bool Run(IDirect3DSurface9* source, IDirect3DTexture9* motion, addon::TriggerPoint point, NrLink& link);
  // The last Run put a RUN on the wire (the helper has seen its point); false when it skipped or failed before sending.
  [[nodiscard]] bool LastRunSent() const { return run_sent_; }
  MaskCopy CopyMask(IDirect3DTexture9* mask, NrLink& link);
  void ReleaseMask();
  void ReleaseAll();
  // VRAM only: the twins, the plain surface, the KMT texture, and the KMT twins of the mask and the motion
  [[nodiscard]] uint64_t SharedBytes() const { return vram_bytes_ + mask_.vram_bytes + motion_.vram_bytes; }
  [[nodiscard]] std::string Line() const;  // "Direct3D 9 (32-bit or 64-bit): NR runs in CaLibra's 64-bit helper (...)"

 private:
  D3D9Client() = default;

  // A size and format whose objects or block could not be made: not retried until NR is re-enabled.
  struct Failure {
    uint32_t width = 0u;
    uint32_t height = 0u;
    D3DFORMAT format = D3DFMT_UNKNOWN;
    std::string text;
  };
  struct Image {
    Microsoft::WRL::ComPtr<IDirect3DTexture9> texture;  // KMT
    Microsoft::WRL::ComPtr<IDirect3DSurface9> surface;  // KMT: its level 0
    Microsoft::WRL::ComPtr<IDirect3DSurface9> sysmem;   // BLOCK
    std::byte* view = nullptr;                          // BLOCK
    uint32_t pitch = 0u;                                // BLOCK: the block's row pitch
    uint32_t width = 0u;
    uint32_t height = 0u;
    D3DFORMAT source_format = D3DFMT_UNKNOWN;  // the source texture's; the twin's or the SYSTEMMEM surface's follows the table
    uint32_t bytes_per_pixel = 0u;
    uint64_t vram_bytes = 0u;  // KMT: the twin
    bool pending = false;      // BLOCK: a readback was issued; the next Run collects it once its own query has passed
    bool fresh = false;        // the helper has not been told about the newest copy yet
    bool late = false;         // its SHARE reply has not come: Apply forgets the ask
    [[nodiscard]] bool Ready() const { return surface != nullptr || view != nullptr; }
  };
  enum class Ensure { READY,
                      FAILED,
                      LATE };

  // Makes `image` for a source of this size and format when it has none, asking the helper: READY, FAILED (cached per size and format in
  // `failure`, logged once), or LATE (the reply did not come; `in_flight_` is set and nothing was made usable).
  Ensure EnsureImage(Image* image, ipc::RequestKind kind, const D3D9FormatMap& map, uint32_t width, uint32_t height,
                     std::optional<Failure>* failure, NrLink& link);
  void ReleaseImage(Image* image);
  // An event query issued now and polled with D3DGETDATA_FLUSH, capped at 2 s. True when the GPU passed it; on a cap, false and
  // `gpu_pending_` is set (the query is then still outstanding).
  bool WaitForGpu();
  void ReleaseGameObjects();

  IDirect3DDevice9* device_ = nullptr;  // not owned: valid until destroy_device (a Reset keeps it, after ReleaseAll)
  bool ex_ = false;
  LUID luid_ = {};

  // The frame the objects below were made for (all zero while there are none).
  uint32_t width_ = 0u;
  uint32_t height_ = 0u;
  D3DFORMAT source_format_ = D3DFMT_UNKNOWN;  // the back buffer's, at Describe
  D3DFORMAT twin_format_ = D3DFMT_UNKNOWN;    // what crosses: the source's format, or its twin
  uint32_t bytes_per_pixel_ = 0u;
  Microsoft::WRL::ComPtr<IDirect3DSurface9> twin_;            // BLOCK: a render-target copy in the twin format, when the source's differs
  Microsoft::WRL::ComPtr<IDirect3DSurface9> sysmem_;          // BLOCK: the SYSTEMMEM surface GetRenderTargetData fills, and UpdateSurface reads
  Microsoft::WRL::ComPtr<IDirect3DSurface9> plain_;           // BLOCK: the DEFAULT plain surface UpdateSurface fills, and StretchRect reads
  Microsoft::WRL::ComPtr<IDirect3DTexture9> shared_texture_;  // KMT: the shared render-target texture the helper opens
  Microsoft::WRL::ComPtr<IDirect3DSurface9> shared_surface_;  // KMT: its level 0
  HANDLE kmt_handle_ = nullptr;                               // a global name (a value in both processes), never closed
  uint32_t kmt_generation_ = 0u;                              // bumped whenever a new shared texture was made
  Microsoft::WRL::ComPtr<IDirect3DQuery9> query_;
  std::byte* view_ = nullptr;  // BLOCK: the helper's frame block, mapped here
  uint64_t view_bytes_ = 0u;
  uint32_t view_pitch_ = 0u;
  uint64_t vram_bytes_ = 0u;
  bool floor_probed_ = false;  // a frame below NR's floor already sent its one RUN (the status then says why)
  bool in_flight_ = false;
  bool gpu_pending_ = false;
  bool run_sent_ = false;

  std::optional<Failure> failure_;
  Image mask_;
  Image motion_;
  std::optional<Failure> mask_failure_;
  std::optional<Failure> motion_failure_;
};

}  // namespace calibra::client
