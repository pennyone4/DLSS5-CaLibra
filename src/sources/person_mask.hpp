#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "color/color_pipeline.hpp"
#include "color/encoding.hpp"
#include "color/shader_constants.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/person_table.hpp"

namespace calibra::sources {
struct DepthFormatInfo {
  DXGI_FORMAT depth_srv = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT stencil_srv = DXGI_FORMAT_UNKNOWN;
  bool has_stencil = false;
  std::string_view name = "UNKNOWN";
};

// Maps a D3D12 depth resource format to its read-only depth SRV (and optional stencil plane SRV).
[[nodiscard]] DepthFormatInfo ResolveDepthFormat(DXGI_FORMAT resource_format) noexcept;
[[nodiscard]] PersonDepthState ObservePersonDepth(ID3D12Resource* depth, nr::Rect region) noexcept;

// Computes tile side length T = max(ceil(w/144), ceil(h/90)).
[[nodiscard]] constexpr uint32_t PersonTileSize(nr::Size depth_size) noexcept {
  const uint32_t tx = (depth_size.width + 143u) / 144u;
  const uint32_t ty = (depth_size.height + 89u) / 90u;
  return (tx > ty ? (tx > 0u ? tx : 1u) : (ty > 0u ? ty : 1u));
}

struct PersonMaskParams {
  ID3D12Resource* depth = nullptr;   // game depth texture, already shader-readable (never transitioned)
  nr::Rect depth_region;             // subrect of depth (width/height = render size; 0 = whole texture)
  ID3D12Resource* motion = nullptr;  // game motion vectors, already shader-readable (never transitioned)
  nr::Rect motion_region;            // subrect of motion (0 = whole texture)
  float motion_scale_x = 1.f;        // scales texture value into motion_region pixels
  float motion_scale_y = 1.f;
  nr::Size canvas;                   // NR canvas size for ControlMask
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  bool depth_inverted = false;
  bool reset = false;
  float frame_seconds = 1.f / 60.f;
  uint32_t mode = 1u;               // 1 = depth, 2 = stencil
  const PersonTable* table = nullptr;
  PersonIdList user_ids{};
  uint32_t detail = 0u;             // 0..100
  uint32_t light = 100u;            // 0..100
  nr::Mark mark;                    // slot mark for deferred release
  ID3D12QueryHeap* debug_queries = nullptr;  // optional benchmark timestamp heap (6 slots, or 24 when debug_detail)
  bool debug_detail = false;                 // if true, stamp every individual pass into debug_queries[0..21]
};

struct PersonKeepParams {
  ID3D12Resource* change = nullptr;
  ID3D12Resource* control_mask = nullptr;
  nr::Size size;                           // work image size
  uint32_t keep_light = 100u;              // 0..100
  uint32_t keep_color = 100u;              // 0..100
  uint32_t amount = 100u;
  float bright = 0.f;
  nr::Mark mark;
};

struct PersonKeepRestoreParams {
  ID3D12Resource* change = nullptr;
  nr::Size size;                     // work image size
  nr::Mark mark;
};

struct PersonShowParams {
  ID3D12Resource* target = nullptr;        // decoded target (UAV on entry and return)
  ID3D12Resource* scratch = nullptr;       // output-sized copy buffer (COMPUTE_READ on entry and return)
  ID3D12Resource* control_mask = nullptr;
  DXGI_FORMAT scratch_srv_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT target_uav_format = DXGI_FORMAT_UNKNOWN;
  nr::Rect region;                         // output region in target
  nr::Size canvas;                         // ControlMask size
  color::Encoding encoding = color::Encoding::SRGB;
  uint32_t primaries = 0u;
  float input_scale = 1.f;
  nr::Mark mark;
};

struct PersonCaptureCopyResult {
  ID3D12Resource* depth_r32f = nullptr;     // depth_size R32_FLOAT (COMPUTE_READ)
  ID3D12Resource* stencil_r8 = nullptr;     // depth_size R8_UINT (COMPUTE_READ), nullptr if no stencil
  nr::Size depth_size;
  nr::Rect depth_region;
  DXGI_FORMAT raw_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth_view_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT stencil_view_format = DXGI_FORMAT_UNKNOWN;
  bool has_stencil = false;
};

class PersonMask {
  friend struct ManyTest;
 public:
  static constexpr uint32_t RING_SLOTS = color::ColorPipeline::RING_SLOTS;

  PersonMask(ID3D12Device* device, nr::Timeline& timeline);
  ~PersonMask();
  PersonMask(const PersonMask&) = delete;
  PersonMask& operator=(const PersonMask&) = delete;

  // Starts background pipeline + initial surface build if not yet started. Returns true once ready to record.
  bool EnsureReady(nr::Size init_depth = {}, nr::Size init_canvas = {}, bool table = false);
  // Test helper: blocks until the background build finishes, returning true if ready.
  bool WaitReadyForTest(nr::Size init_depth = {}, nr::Size init_canvas = {}, bool table = false);
  [[nodiscard]] bool IsReady() const noexcept {
    return core_ready_.load(std::memory_order_acquire);
  }
  [[nodiscard]] PersonBuildStatus BuildStatus(bool core_only = false) const noexcept;
  void ResetFailedBuild() noexcept;
  void SetFailBuildCountForTest(unsigned count) noexcept { fail_builds_for_test_ = count; }
  void SetBuildCooldownForTest(std::chrono::milliseconds cooldown) noexcept { build_cooldown_ = cooldown; }

  ID3D12Resource* RecordMask(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonMaskParams& params);

  bool RecordKeep(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonKeepParams& params);

  // The optional R8 decode mask multiplies background attenuation by the user's CALIBRA_MASK.
  ID3D12Resource* RecordBackground(ID3D12GraphicsCommandList* list, uint32_t slot, uint32_t amount,
                                   ID3D12Resource* user_mask, DXGI_FORMAT format);

  // Restores saved M > 0 original pixels back into params.change (must be called after composite reads
  // flow history, including on decode early-return paths).
  bool RecordKeepRestore(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonKeepRestoreParams& params);

  // Tints decoded target magenta proportionally to ControlMask.a (untouched where M == 0).
  bool RecordShow(ID3D12GraphicsCommandList* list, uint32_t slot, const PersonShowParams& params);

  // Copies raw game depth (PlaneSlice=0 -> R32_FLOAT) and optional stencil (PlaneSlice=1 -> R8_UINT)
  // into private textures for manual capture without ever transitioning the game depth resource.
  PersonCaptureCopyResult RecordCaptureCopy(ID3D12GraphicsCommandList* list, uint32_t slot,
                                            ID3D12Resource* depth, nr::Rect depth_region, nr::Mark mark);
  void RetireCaptureSurfaces();

  // Marks that RecordMask was skipped for a frame so temporal silhouette averaging resets on next run.
  void NoteSkipped() noexcept {
    if (!IsReady()) return;
    steady_reset_pending_ = true;
    track_reset_pending_ = true;
    span_reset_pending_ = true;
  }

  // Retires all GPU surfaces behind their last-use mark (called when disabled or on pipeline teardown).
  void RetireSurfaces();
  void ClearLoggedUserIds() noexcept { logged_user_ids_ = {}; }
  bool WaitManyForTest();
  void IsolateTrackerForTest() noexcept { isolate_tracker_ = true; }
  ID3D12Resource* ExtraForTest() const { return many_[10].Get(); }
  ID3D12Resource* PlaneForTest() const { return many_[2].Get(); }
  ID3D12Resource* FlagsForTest() const { return track_flags_.Get(); }
  ID3D12Resource* SupportForTest() const { return track_support_.Get(); }
  ID3D12Resource* DecisionForTest() const { return track_decision_.Get(); }
  ID3D12Resource* PrimaryForTest() const { return mask_r8_.Get(); }
  [[nodiscard]] uint64_t HeldBytes() const noexcept {
    if (!IsReady()) return 0u;
    return (background_ ? canvas_size_.Pixels() : 0u) + depth_bytes_ + track_bytes_ + canvas_bytes_ + keep_bytes_ +
           many_bytes_ + span_bytes_ + capture_bytes_ + table_mask_bytes_ + adapt_depth_bytes_ + table_keep_bytes_;
  }

  // Read-only test accessors (surfaces rest in COMPUTE_READ).
  [[nodiscard]] ID3D12Resource* TileBitsTexForTest() const noexcept { return tile_bits_.Get(); }
  [[nodiscard]] ID3D12Resource* PixelClosedTexForTest() const noexcept { return (active_table_ || active_adapt_) ? table_mask_.Get() : pixel_closed_.Get(); }
  [[nodiscard]] ID3D12Resource* AdaptDepthTexForTest() const noexcept { return adapt_depth_.Get(); }
  [[nodiscard]] ID3D12Resource* StateTexForTest() const noexcept { return state_tex_.Get(); }
  [[nodiscard]] ID3D12Resource* TrackPriorTexForTest() const noexcept { return track_prior_.Get(); }
  [[nodiscard]] ID3D12Resource* SteadyHistTexForTest() const noexcept { return steady_hist_[steady_index_].Get(); }
  [[nodiscard]] ID3D12Resource* ControlMaskTexForTest() const noexcept { return control_mask_.Get(); }
  [[nodiscard]] ID3D12Resource* MaskR8Tex() const noexcept { return many_active_ ? many_[12].Get() : mask_r8_.Get(); }
  [[nodiscard]] ID3D12Resource* KeepSaveTexForTest() const noexcept { return keep_save_.Get(); }
  [[nodiscard]] ID3D12Resource* HeroDepthTexForTest() const noexcept { return hero_depth_.Get(); }
  [[nodiscard]] nr::Size TileGridForTest() const noexcept { return tile_grid_; }

 private:
  enum class BuildState : uint8_t { UNSTARTED, BUILDING, READY, FAILED };

  struct View {
    ID3D12Resource* resource = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    uint32_t plane_slice = 0u;
  };

  using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;

  [[nodiscard]] Texture CreateTexture(nr::Size size, DXGI_FORMAT format, const wchar_t* name);
  [[nodiscard]] Texture CreateBuffer(uint64_t bytes, D3D12_RESOURCE_STATES init_state, const wchar_t* name);
  bool EnsureDepthSurfaces(nr::Size depth_size);
  bool EnsureTrackSurfaces(nr::Size depth_size);
  bool EnsureCanvasSurfaces(nr::Size canvas_size, bool table = false);
  bool EnsureKeepSurfaces(nr::Size work_size);
  bool EnsureTableMaskSurfaces(nr::Size depth_size, nr::Size canvas_size);
  bool EnsureAdaptDepthSurface(nr::Size depth_size);
  bool EnsureTableKeepSurfaces();
  ID3D12Resource* RecordTableMask(ID3D12GraphicsCommandList* list, uint32_t slot,
                                  const PersonMaskParams& params, const DepthFormatInfo& fmt, nr::Rect rect);
  ID3D12Resource* RecordAdaptMask(ID3D12GraphicsCommandList* list, uint32_t slot,
                                  const PersonMaskParams& params, const DepthFormatInfo& fmt, nr::Rect rect);
  bool EnsureCaptureSurfaces(nr::Size depth_size, bool need_stencil);
  void RetireDepthSurfaces();
  void RetireMaskSurfaces();
  void RetireTrackSurfaces();
  void RetireCanvasSurfaces();
  void RetireKeepSurfaces();
  bool PrepareMany();
  void RetireMany();
  void RetireSpan();
  bool EnsureMany(nr::Size depth, nr::Size canvas);
  bool EnsureSpan(nr::Size depth);
  void RecordSpan(ID3D12GraphicsCommandList*, uint32_t, color::shader::PersonConstants, View depth, View motion,
                  bool reset);
  void RecordMany(ID3D12GraphicsCommandList*, uint32_t, const PersonMaskParams&, color::shader::PersonConstants,
                  View depth, View motion, bool reset);
  void RecordManyKeep(ID3D12GraphicsCommandList*, uint32_t, const PersonKeepParams&, color::shader::PersonConstants);
  std::thread many_worker_;
  std::atomic<BuildState> many_build_{BuildState::UNSTARTED};
  std::atomic<BuildState> span_build_{BuildState::UNSTARTED};
  std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 16> many_pso_;
  std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 5> span_pso_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> many_heap_;
  std::array<Texture, 16> many_;
  std::array<Texture, 6> span_;
  nr::Size many_depth_, many_canvas_, span_depth_;
  uint64_t many_bytes_ = 0, span_bytes_ = 0;
  bool many_active_ = false, span_active_ = false, span_reset_pending_ = true;
  bool isolate_tracker_ = false, isolate_near_ = false, isolate_span_ = false;
  void RetireTableMaskSurfaces();
  void RetireTableKeepSurfaces();
  void RetireBackground();

  [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(uint32_t index) const;
  [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(uint32_t index) const;
  void WriteShaderResource(uint32_t index, const View& view);
  void WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteBufferUav(uint32_t index, ID3D12Resource* resource, uint32_t num_elements);
  void WriteTable(uint32_t base, std::initializer_list<View> srvs, std::initializer_list<View> uavs);
  void Dispatch(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso, std::span<const std::byte> constants,
                uint32_t base, uint32_t groups_x, uint32_t groups_y);
  void DispatchIndirect(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso, std::span<const std::byte> constants,
                        uint32_t base, uint64_t args_offset);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  nr::Timeline& timeline_;

  std::atomic<BuildState> build_state_{BuildState::UNSTARTED};
  std::atomic<bool> core_ready_{false};
  std::atomic<bool> legacy_ready_{false};
  static constexpr unsigned MAX_BUILD_ATTEMPTS = 3u;
  unsigned build_attempts_ = 0u;
  unsigned fail_builds_for_test_ = 0u;
  std::chrono::milliseconds build_cooldown_{2000};
  std::chrono::steady_clock::time_point build_failed_at_{};
  std::thread build_worker_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  Microsoft::WRL::ComPtr<ID3D12CommandSignature> dispatch_sig_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> shader_heap_;
  uint32_t descriptor_size_ = 0u;

  Microsoft::WRL::ComPtr<ID3D12PipelineState> tiles_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> solve_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> paint_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> keep_reduce_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> keep_sum_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> keep_apply_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> amount_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> background_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> keep_restore_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> show_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> table_mask_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> table_pack_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> table_reduce_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> table_near_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> table_apply_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_pick_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_enclose_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> capture_copy_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> steady_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> skip_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fetch_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> sample_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fit_build_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fit_solve_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> noise_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> carry_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> score_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> blur_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> choose_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> join_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> region_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> finish_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> track_state_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> stand_solve_pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> stand_paint_pso_;

  // Depth-sized surfaces.
  nr::Size depth_size_;
  nr::Size tile_grid_;
  Microsoft::WRL::ComPtr<ID3D12Heap> depth_heap_;
  Texture tiles_;
  Texture tile_bits_;  // 5 x 90 R32_UINT packed tile mask bits
  Texture state_tex_;
  Texture pixel_closed_;
  uint64_t depth_bytes_ = 0u;
  bool reset_pending_ = true;

  // Motion-tracking depth-sized surfaces (allocated only when PersonMask != 0 and motion is present).
  nr::Size track_size_;
  uint32_t track_groups_ = 0u;
  uint32_t track_fit_groups_ = 0u;
  Microsoft::WRL::ComPtr<ID3D12Heap> track_heap_;       // NOT_ZEROED placed heap for 2D track textures
  Microsoft::WRL::ComPtr<ID3D12Heap> track_zero_heap_;  // OS-zeroed tiny heap for atomic counter textures
  std::array<Texture, 2> track_lq_;  // depth_size R32F ping-pong (exact log2 q)
  std::array<Texture, 2> track_p_;   // depth_size R16F ping-pong (confidence p)
  std::array<Texture, 2> track_hi_bits_; // ceil(w/16) x h R16_UINT ping-pong (1-bit p > 0.5)
  Texture track_prior_;
  Texture track_coeff_;              // 17 x 1 R32F (p[0..10], sig, med.xy, unit, noise, flow_med)
  Texture track_sample_pos_;
  Texture track_sample_vel_;
  Texture track_partial_;            // 51 x fit_groups R32F (IRLS normal eqs)
  Texture track_skip_cnt_;           // 1 x 1 R32_UINT
  Texture track_field_ec_;
  Texture track_flags_;              // depth_size RG8_UINT (.x=flags, .y=score_u8)
  Texture track_summary_;
  Texture track_support_;            // depth_size R8_UINT
  Texture track_total_;
  Texture track_decision_;
  Texture track_core_bins_;          // 450 x 1 R32_UINT
  Texture track_joined_;             // depth_size R8_UNORM
  Texture track_layer_;
  Texture track_zone_ref_;           // tw x th R32F (also reused as stand_m)
  Texture track_region_st_;
  Texture track_stand_buf_;          // depth_size R16F (stand and fill seeds)
  Texture track_lev_bins_;           // 1153 x 1 R32_UINT
  Texture track_stand_st_;
  Texture track_indirect_;           // 64B buffer (5 ExecuteIndirect DispatchArgs)
  uint64_t track_bytes_ = 0u;
  uint32_t track_prev_index_ = 0u;
  float track_prev_jitter_x_ = 0.f;
  float track_prev_jitter_y_ = 0.f;
  bool track_init_pending_ = true;
  bool track_reset_pending_ = true;

  Texture table_mask_;       // depth size, R8: all people
  Texture hero_mask_;        // depth size, R8: hero only
  Texture hero_depth_;
  Texture adapt_depth_;
  nr::Size table_depth_size_;
  nr::Size table_canvas_size_;
  nr::Size adapt_depth_size_;
  uint64_t table_mask_bytes_ = 0u;
  uint64_t adapt_depth_bytes_ = 0u;
  const PersonTable* active_table_ = nullptr;
  bool active_adapt_ = false;
  bool logged_table_ = false;
  PersonIdList logged_user_ids_{};

  // Capture copy surfaces (allocated ONLY during active 12-frame manual capture).
  nr::Size capture_size_;
  Texture capture_depth_;      // R32_FLOAT
  Texture capture_stencil_;    // R8_UINT (optional)
  uint64_t capture_bytes_ = 0u;

  // Canvas-sized surfaces.
  nr::Size canvas_size_;
  Microsoft::WRL::ComPtr<ID3D12Heap> canvas_heap_;
  std::array<Texture, 2> steady_hist_;  // canvas_size R16F ping-pong (Steady history)
  Texture mask_r8_;                     // canvas_size R8_UNORM (M, shared by Keep/Show/Capture)
  Texture control_mask_;
  Texture background_;
  uint64_t canvas_bytes_ = 0u;
  uint32_t steady_index_ = 0u;
  bool steady_reset_pending_ = true;

  // Keep-light / keep-color surfaces (work image size).
  nr::Size keep_size_;
  nr::Size keep_reduce_size_;
  Microsoft::WRL::ComPtr<ID3D12Heap> keep_heap_;
  Texture keep_reduce_;
  Texture keep_mean_;
  Texture keep_save_;
  Texture table_reduce_;
  Texture hero_reduce_;
  Texture table_near_;
  uint64_t table_keep_bytes_ = 0u;
  uint64_t keep_bytes_ = 0u;

  nr::Mark last_use_;
  bool logged_first_success_ = false;
  std::string last_error_logged_;
  bool no_stencil_logged_ = false;
  bool alloc_fail_logged_ = false;
};

}  // namespace calibra::sources
