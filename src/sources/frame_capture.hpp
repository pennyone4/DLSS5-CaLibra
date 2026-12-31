#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/session.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/auto_exposure.hpp"

namespace calibra::sources::frame_capture {
using Clock = std::chrono::steady_clock;

inline constexpr uint32_t MAX_CAPTURE_FRAMES = 32u;
inline constexpr uint32_t MAX_SEGMENTS_PER_PROCESS = 8u;
inline constexpr uint32_t PERSON_CAPTURE_FRAMES = 12u;
inline constexpr uint32_t PERSON_MAX_SEGMENTS_PER_PROCESS = 8u;
inline constexpr auto MIN_SEGMENT_INTERVAL = std::chrono::seconds(3);
inline constexpr uint64_t MIN_FREE_BYTES = 4ull << 30;  // 4 GiB
inline constexpr size_t RING_SLOTS = 8u;
inline constexpr size_t PERSON_RING_SLOTS = PERSON_CAPTURE_FRAMES;
inline constexpr size_t MAX_RING_SLOTS = (PERSON_RING_SLOTS > RING_SLOTS) ? PERSON_RING_SLOTS : RING_SLOTS;

[[nodiscard]] constexpr bool ShouldCaptureModelOutput(uint32_t frame_index, uint32_t target_frames) noexcept {
  return frame_index == 0u || frame_index == 8u || frame_index == 16u ||
         (target_frames > 0u && frame_index + 1u == target_frames);
}

[[nodiscard]] DXGI_FORMAT TypedFormatForCopy(DXGI_FORMAT format) noexcept;
[[nodiscard]] std::string_view DxgiFormatName(DXGI_FORMAT format) noexcept;
[[nodiscard]] std::string ExtractPass1NetworkName(std::string_view network_diagnostic, nr::RecordedNetwork fallback_kind);
[[nodiscard]] std::optional<uint64_t> QueryFreeDiskSpace(const std::filesystem::path& path);

struct PolicyInputs {
  uint32_t capture_frames = 0u;
  bool native_after_dlss = false;
  uint32_t set = 0u;
  uint32_t slice_first = 0u;
  uint32_t passes_run = 0u;
  bool pipeline_reset = false;
  bool last_main_reset = false;
  bool blend_hint = false;
  Clock::time_point now{};
  uint64_t free_bytes = 0u;
  bool free_bytes_known = true;
};

enum class PolicyAction : uint8_t {
  NONE,
  START_AND_CAPTURE,
  CAPTURE_NEXT,
  SKIP_MULTIPASS,
  SKIP_LOW_SPACE,
  SKIP_LIMIT_REACHED,
  SKIP_COOLDOWN,
  CLOSE_ACTIVE,
};

struct PolicyDecision {
  PolicyAction action = PolicyAction::NONE;
  uint32_t segment_index = 0u;
  uint32_t frame_index = 0u;
  uint32_t target_frames = 0u;
  bool is_last_frame = false;
  bool capture_model_output = false;
  bool log_multipass_once = false;
  std::optional<uint64_t> checked_free_bytes;
};

class CapturePolicy {
 public:
  using FreeSpaceFn = std::function<std::optional<uint64_t>(const std::filesystem::path&)>;

  [[nodiscard]] PolicyDecision Step(const PolicyInputs& in,
                                    const std::function<std::optional<uint64_t>()>& query_free_space = {},
                                    std::atomic<uint32_t>* process_segments = nullptr);
  [[nodiscard]] bool Active() const noexcept { return active_; }
  void ForceClose() noexcept { active_ = false; }
  [[nodiscard]] uint32_t SegmentsStarted() const noexcept { return segments_started_; }

 private:
  bool active_ = false;
  uint32_t active_segment_index_ = 0u;
  uint32_t active_frame_index_ = 0u;
  uint32_t active_target_frames_ = 0u;
  uint32_t segments_started_ = 0u;
  bool has_last_start_ = false;
  Clock::time_point last_start_{};
  bool multipass_logged_ = false;
};

struct FrameCaptureRequest {
  uint32_t capture_frames = 0u;
  std::filesystem::path state_dir;
  bool native_after_dlss = false;
  uint32_t set = 0u;
  uint32_t slice_first = 0u;
  uint32_t passes_run = 0u;
  bool pipeline_reset = false;
  bool last_main_reset = false;
  bool blend_hint = false;
  nr::Mark mark{};

  ID3D12Resource* source_copy = nullptr;
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT source_raw_format = DXGI_FORMAT_UNKNOWN;
  nr::Size source_size{};
  nr::Rect source_region{};

  nr::BoundResource motion{};
  float motion_scale_x = 1.f;
  float motion_scale_y = 1.f;
  bool depth_inverted = false;

  ID3D12Resource* meter_state = nullptr;  // non-null only when metered or probe ran this frame

  ID3D12Resource* model_a = nullptr;
  ID3D12Resource* nr_output = nullptr;
  nr::Size work_size{};
  nr::Size canvas_size{};

  color::Encoding encoding = color::Encoding::SRGB;
  color::Primaries primaries = color::Primaries::BT709;
  float input_scale = 1.f;
  float diffuse_white_nits = 100.f;
  float linear_unit_nits = 0.f;
  uint32_t shader_options = 0u;

  float exposure_factor = 1.f;
  bool has_exposure_factor = false;
  bool has_exposure_texture = false;
  float effective_exposure_factor = 1.f;
  bool exposure_metered = false;
  bool exposure_probe = false;
  float game_weight = 0.f;
  color::InputExposure input_exposure_mode = color::InputExposure::AUTO;
  color::AutoExposureMode auto_exposure_mode = color::AutoExposureMode::BLEND;
  float auto_exposure_blend = 0.8f;
  ExposureUse exposure_use = ExposureUse::NONE;
  bool smooth_adapt = true;
  float adapt_brighter = 2.f;
  float adapt_darker = 0.7f;
  float jump_follow = 0.f;

  float frame_seconds = 1.f / 60.f;
  nr::Controls controls{};
  const nr::Session* session = nullptr;

  float edit_strength = 1.f;
  bool look_enabled = false;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  look::StabilizeMode stabilize_mode = look::StabilizeMode::OFF;
  float stabilize_ms = 250.f;
  bool stabilize_detail = false;
};

struct PersonCaptureRequest {
  uint64_t trigger_nonce = 0u;
  std::filesystem::path state_dir;
  bool native_after_dlss = false;
  uint32_t set = 0u;
  uint32_t slice_first = 0u;
  nr::Mark mark{};

  ID3D12Resource* source_copy = nullptr;
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT source_raw_format = DXGI_FORMAT_UNKNOWN;
  nr::Size source_size{};
  nr::Rect source_region{};

  nr::BoundResource motion{};
  float motion_scale_x = 1.f;
  float motion_scale_y = 1.f;

  // Private R32_FLOAT depth and optional R8_UINT stencil copies produced by PersonMask::RecordCaptureCopy.
  ID3D12Resource* depth_r32f = nullptr;
  ID3D12Resource* stencil_r8 = nullptr;
  nr::Size depth_size{};
  nr::Rect depth_region{};
  DXGI_FORMAT depth_raw_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth_view_format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT stencil_view_format = DXGI_FORMAT_UNKNOWN;
  bool depth_inverted = false;
  float jitter_x = 0.f;
  float jitter_y = 0.f;

  // Private R8_UNORM person mask (canvas size), nullptr if PersonMask was off or not ready.
  ID3D12Resource* mask_r8 = nullptr;
  nr::Size mask_size{};

  nr::Size work_size{};
  nr::Size canvas_size{};
  color::Encoding encoding = color::Encoding::SRGB;
  color::Primaries primaries = color::Primaries::BT709;
  float input_scale = 1.f;
  float frame_seconds = 1.f / 60.f;
  bool pipeline_reset = false;
  nr::Controls controls{};
  const nr::Session* session = nullptr;

  uint32_t person_mask = 0u;
  uint32_t person_detail = 0u;
  uint32_t person_light = 100u;
  uint32_t person_keep_light = 100u;
  uint32_t person_keep_color = 100u;
  uint32_t person_show = 0u;
  bool keep_faces_enabled = false;
};

class Recorder {
 public:
  Recorder(ID3D12Device* device, nr::Timeline& timeline);
  ~Recorder();
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  [[nodiscard]] bool Active() const noexcept { return policy_.Active(); }
  [[nodiscard]] bool PersonActive() const noexcept { return person_active_; }
  void ObserveAndRecord(ID3D12GraphicsCommandList* list, const FrameCaptureRequest& req);
  void ObserveAndRecordPerson(ID3D12GraphicsCommandList* list, const PersonCaptureRequest& req);
  void CloseActiveSegment();
  void CloseActivePersonSegment();
  void Shutdown();

  void SetUseProcessLimitForTest(bool use) { use_process_limit_ = use; }
  void SetFreeSpaceQueryForTest(CapturePolicy::FreeSpaceFn fn) { free_space_fn_ = std::move(fn); }
  void SetClockForTest(Clock::time_point (*fn)()) { clock_fn_ = (fn != nullptr ? fn : &Clock::now); }
  void WaitIdleForTest();
  [[nodiscard]] std::filesystem::path LastSegmentDirForTest() const;
  [[nodiscard]] std::filesystem::path LastPersonSegmentDirForTest() const;
  [[nodiscard]] uint32_t PersonSegmentsStartedForTest() const noexcept { return person_segments_started_; }
  [[nodiscard]] uint64_t LiveBufferCountForTest() const noexcept { return live_buffers_.load(std::memory_order_acquire); }
  [[nodiscard]] bool WorkerStartedForTest() const noexcept { return worker_started_.load(std::memory_order_acquire); }

 private:
  struct BlockLayout {
    bool present = false;
    bool in_extra = false;
    std::string filename;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint64_t offset = 0u;
    uint32_t row_pitch = 0u;
    uint64_t row_bytes = 0u;
    uint64_t packed_bytes = 0u;
  };

  struct Slot {
    enum class State : uint8_t { FREE, IN_FLIGHT };
    State state = State::FREE;
    Microsoft::WRL::ComPtr<ID3D12Resource> base_buffer;
    uint64_t base_capacity = 0u;
    Microsoft::WRL::ComPtr<ID3D12Resource> extra_buffer;
    uint64_t extra_capacity = 0u;
  };

  struct Segment {
    uint32_t index = 0u;
    uint32_t target_frames = 0u;
    std::filesystem::path dir;
    std::mutex slot_mutex;
    std::array<Slot, MAX_RING_SLOTS> slots{};
    uint32_t written_frames = 0u;
    uint32_t dropped_frames = 0u;
    bool dir_created = false;
  };

  struct FrameJob {
    enum class Kind : uint8_t { FRAME, PERSON_FRAME, CLOSE_SEGMENT };
    Kind kind = Kind::FRAME;
    std::shared_ptr<Segment> segment;
    size_t slot_index = MAX_RING_SLOTS;
    nr::Mark mark{};
    bool dropped = false;
    bool ends_segment = false;
    std::string drop_reason;

    BlockLayout source;
    BlockLayout motion;
    BlockLayout state;
    BlockLayout model;
    BlockLayout output;
    BlockLayout depth;
    BlockLayout stencil;
    BlockLayout mask;

    // Person capture specific metadata (used when kind == PERSON_FRAME).
    nr::Size depth_size{};
    nr::Rect depth_region{};
    DXGI_FORMAT depth_raw_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT depth_view_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT stencil_view_format = DXGI_FORMAT_UNKNOWN;
    bool stencil_present = false;
    float jitter_x = 0.f;
    float jitter_y = 0.f;
    nr::Size mask_size{};
    uint32_t person_mask = 0u;
    uint32_t person_detail = 0u;
    uint32_t person_light = 100u;
    uint32_t person_keep_light = 100u;
    uint32_t person_keep_color = 100u;
    uint32_t person_show = 0u;
    bool keep_faces_enabled = false;

    // Metadata captured on the render thread.
    uint32_t segment_index = 0u;
    uint32_t frame_index = 0u;
    uint32_t target_frames = 0u;
    uint64_t call_index = 0u;
    int64_t timestamp_ms = 0;
    bool pipeline_reset = false;
    bool last_main_reset = false;
    bool blend_hint = false;

    color::Encoding encoding = color::Encoding::SRGB;
    color::Primaries primaries = color::Primaries::BT709;
    float input_scale = 1.f;
    float diffuse_white_nits = 100.f;
    float linear_unit_nits = 0.f;
    uint32_t shader_options = 0u;

    float exposure_factor = 1.f;
    bool has_exposure_factor = false;
    bool has_exposure_texture = false;
    float effective_exposure_factor = 1.f;
    bool exposure_metered = false;
    bool exposure_probe = false;
    float game_weight = 0.f;
    color::InputExposure input_exposure_mode = color::InputExposure::AUTO;
    color::AutoExposureMode auto_exposure_mode = color::AutoExposureMode::BLEND;
    float auto_exposure_blend = 0.8f;
    ExposureUse exposure_use = ExposureUse::NONE;
    bool smooth_adapt = true;
    float adapt_brighter = 2.f;
    float adapt_darker = 0.7f;
    float jump_follow = 0.f;

    float frame_seconds = 1.f / 60.f;
    nr::Size source_size{};
    DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT source_raw_format = DXGI_FORMAT_UNKNOWN;
    nr::Rect source_region{};
    nr::Size work_size{};
    nr::Size canvas_size{};

    bool motion_present = false;
    DXGI_FORMAT motion_view_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT motion_raw_format = DXGI_FORMAT_UNKNOWN;
    nr::Rect motion_rect{};
    float motion_scale_x = 1.f;
    float motion_scale_y = 1.f;
    bool depth_inverted = false;
    std::string motion_omitted_reason;

    nr::Controls controls{};
    std::string network_name;
    nr::RecordedNetwork network_kind = nr::RecordedNetwork::UNKNOWN;

    float edit_strength = 1.f;
    bool look_enabled = false;
    float transfer_strength = 1.f;
    float color_strength = 1.f;
    look::StabilizeMode stabilize_mode = look::StabilizeMode::OFF;
    float stabilize_ms = 250.f;
    bool stabilize_detail = false;
  };

  void EnsureWorkerStarted();
  void WorkerMain();
  void ProcessFrameJob(FrameJob& job);
  void ProcessPersonFrameJob(FrameJob& job);
  void FinalizeSegment(Segment& segment);
  void ReleaseSegmentBuffers(Segment& segment);
  [[nodiscard]] bool EnsureReadbackBuffer(Microsoft::WRL::ComPtr<ID3D12Resource>& buffer, uint64_t& capacity,
                                          uint64_t needed, const wchar_t* name);

  ID3D12Device* device_ = nullptr;
  nr::Timeline& timeline_;
  CapturePolicy policy_;
  uint64_t call_index_ = 0u;
  bool use_process_limit_ = true;
  CapturePolicy::FreeSpaceFn free_space_fn_;
  Clock::time_point (*clock_fn_)() = &Clock::now;

  std::shared_ptr<Segment> active_segment_;
  std::filesystem::path last_segment_dir_;

  bool person_active_ = false;
  uint64_t last_person_nonce_ = 0u;
  uint32_t person_segment_index_ = 0u;
  uint32_t person_frame_index_ = 0u;
  uint32_t person_segments_started_ = 0u;
  std::shared_ptr<Segment> person_segment_;
  std::filesystem::path last_person_segment_dir_;

  mutable std::mutex queue_mutex_;
  std::condition_variable queue_cv_;
  std::condition_variable idle_cv_;
  std::deque<FrameJob> queue_;
  uint32_t in_progress_jobs_ = 0u;
  bool stop_requested_ = false;
  std::atomic<bool> worker_started_{false};
  std::atomic<uint64_t> live_buffers_{0u};
  std::thread worker_;
};

}  // namespace calibra::sources::frame_capture
