#include "sources/frame_capture.hpp"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "nr/log.hpp"
#include "sources/pipeline_rules.hpp"

namespace calibra::sources::frame_capture {
namespace {
constexpr D3D12_RESOURCE_STATES COMPUTE_READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES PIXEL_AND_COMPUTE_READ =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto GPU_WAIT_TIMEOUT = std::chrono::seconds(10);

std::atomic<uint32_t> g_process_segments_started{0u};
std::atomic<uint32_t> g_person_segments_started{0u};

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept {
  return (value + alignment - 1u) & ~(alignment - 1u);
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE};
  barrier.Transition = {.pResource = resource,
                        .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        .StateBefore = before,
                        .StateAfter = after};
  list->ResourceBarrier(1u, &barrier);
}

std::string_view PrimariesName(color::Primaries primaries) noexcept {
  switch (primaries) {
    case color::Primaries::BT709:  return "BT.709";
    case color::Primaries::BT2020: return "BT.2020";
    case color::Primaries::AP1:    return "AP1";
    case color::Primaries::AUTO:   return "Auto";
  }
  return "Auto";
}

std::string_view StabilizeModeName(look::StabilizeMode mode) noexcept {
  switch (mode) {
    case look::StabilizeMode::OFF:    return "off";
    case look::StabilizeMode::MOTION: return "motion";
  }
  return "off";
}

std::string_view RecordedNetworkName(nr::RecordedNetwork kind) noexcept {
  switch (kind) {
    case nr::RecordedNetwork::UNKNOWN:   return "unknown";
    case nr::RecordedNetwork::LEGACY:    return "legacy";
    case nr::RecordedNetwork::SMALL_FP8: return "small_fp8";
    case nr::RecordedNetwork::OTHER:     return "other";
  }
  return "unknown";
}

std::string JsonEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2u);
  out.push_back('"');
  for (unsigned char ch : text) {
    switch (ch) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (ch < 0x20u) {
          out += std::format("\\u{:04x}", static_cast<unsigned>(ch));
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

std::string JsonFloat(float value) {
  if (!std::isfinite(value)) return "null";
  return std::format("{:.9g}", static_cast<double>(value));
}

std::string MakeSegmentFolderName(uint32_t segment_index) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm local_tm{};
  localtime_s(&local_tm, &tt);
  return std::format("{:04d}{:02d}{:02d}-{:02d}{:02d}{:02d}_{:02d}",
                     local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday,
                     local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec, segment_index);
}

std::string PathToUtf8(const std::filesystem::path& path) {
  const auto u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool WritePackedBlock(const std::filesystem::path& path, const std::byte* mapped_buffer,
                      uint32_t width, uint32_t height, uint64_t offset, uint32_t row_pitch,
                      uint64_t row_bytes, uint64_t packed_bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) return false;
  const std::byte* base = mapped_buffer + offset;
  if (row_pitch == row_bytes || height <= 1u) {
    out.write(reinterpret_cast<const char*>(base), static_cast<std::streamsize>(packed_bytes));
  } else {
    constexpr size_t CHUNK_TARGET = 1u << 20;  // 1 MiB write chunks
    const uint32_t rows_per_chunk = std::max<uint32_t>(1u, static_cast<uint32_t>(CHUNK_TARGET / std::max<uint64_t>(1u, row_bytes)));
    std::vector<std::byte> chunk(static_cast<size_t>(rows_per_chunk) * static_cast<size_t>(row_bytes));
    uint32_t y = 0u;
    while (y < height) {
      const uint32_t batch = std::min<uint32_t>(rows_per_chunk, height - y);
      for (uint32_t i = 0u; i < batch; ++i) {
        std::memcpy(chunk.data() + static_cast<size_t>(i) * static_cast<size_t>(row_bytes),
                    base + static_cast<size_t>(y + i) * row_pitch,
                    static_cast<size_t>(row_bytes));
      }
      out.write(reinterpret_cast<const char*>(chunk.data()),
                static_cast<std::streamsize>(static_cast<uint64_t>(batch) * row_bytes));
      if (!out.good()) return false;
      y += batch;
    }
  }
  static_cast<void>(width);
  out.flush();
  return out.good();
}

}  // namespace

DXGI_FORMAT TypedFormatForCopy(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:       return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R8G8_TYPELESS:         return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UNORM;
    default:                                return format;
  }
}

std::string_view DxgiFormatName(DXGI_FORMAT format) noexcept {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return "R32G32B32A32_TYPELESS";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:    return "R32G32B32A32_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "R16G16B16A16_TYPELESS";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:    return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R32G32_TYPELESS:       return "R32G32_TYPELESS";
    case DXGI_FORMAT_R32G32_FLOAT:          return "R32G32_FLOAT";
    case DXGI_FORMAT_R11G11B10_FLOAT:       return "R11G11B10_FLOAT";
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return "R10G10B10A2_TYPELESS";
    case DXGI_FORMAT_R10G10B10A2_UNORM:     return "R10G10B10A2_UNORM";
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return "R8G8B8A8_TYPELESS";
    case DXGI_FORMAT_R8G8B8A8_UNORM:        return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return "B8G8R8A8_TYPELESS";
    case DXGI_FORMAT_B8G8R8A8_UNORM:        return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:   return "B8G8R8A8_UNORM_SRGB";
    case DXGI_FORMAT_R16G16_TYPELESS:       return "R16G16_TYPELESS";
    case DXGI_FORMAT_R16G16_FLOAT:          return "R16G16_FLOAT";
    case DXGI_FORMAT_R16G16_SNORM:          return "R16G16_SNORM";
    case DXGI_FORMAT_R16G16_UNORM:          return "R16G16_UNORM";
    case DXGI_FORMAT_R32G8X24_TYPELESS:      return "R32G8X24_TYPELESS";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:   return "D32_FLOAT_S8X24_UINT";
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return "R32_FLOAT_X8X24_TYPELESS";
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT: return "X32_TYPELESS_G8X24_UINT";
    case DXGI_FORMAT_R24G8_TYPELESS:         return "R24G8_TYPELESS";
    case DXGI_FORMAT_D24_UNORM_S8_UINT:      return "D24_UNORM_S8_UINT";
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:  return "R24_UNORM_X8_TYPELESS";
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:   return "X24_TYPELESS_G8_UINT";
    case DXGI_FORMAT_R32_TYPELESS:          return "R32_TYPELESS";
    case DXGI_FORMAT_D32_FLOAT:             return "D32_FLOAT";
    case DXGI_FORMAT_R32_FLOAT:             return "R32_FLOAT";
    case DXGI_FORMAT_R16_TYPELESS:          return "R16_TYPELESS";
    case DXGI_FORMAT_D16_UNORM:             return "D16_UNORM";
    case DXGI_FORMAT_R16_UNORM:             return "R16_UNORM";
    case DXGI_FORMAT_R16_FLOAT:             return "R16_FLOAT";
    case DXGI_FORMAT_R8G8_TYPELESS:         return "R8G8_TYPELESS";
    case DXGI_FORMAT_R8G8_UNORM:            return "R8G8_UNORM";
    case DXGI_FORMAT_R8_TYPELESS:           return "R8_TYPELESS";
    case DXGI_FORMAT_R8_UNORM:              return "R8_UNORM";
    case DXGI_FORMAT_R8_UINT:               return "R8_UINT";
    case DXGI_FORMAT_UNKNOWN:               return "UNKNOWN";
    default:                                return "OTHER";
  }
}

std::string ExtractPass1NetworkName(std::string_view network_diagnostic, nr::RecordedNetwork fallback_kind) {
  constexpr std::string_view prefix = "NR pass 1 network: ";
  const size_t pos = network_diagnostic.find(prefix);
  if (pos != std::string_view::npos) {
    const size_t start = pos + prefix.size();
    size_t end = network_diagnostic.find(" |", start);
    const size_t nl = network_diagnostic.find('\n', start);
    if (nl != std::string_view::npos && (end == std::string_view::npos || nl < end)) {
      end = nl;
    }
    const std::string_view name =
        (end == std::string_view::npos ? network_diagnostic.substr(start) : network_diagnostic.substr(start, end - start));
    if (!name.empty() && !name.starts_with("unconfirmed")) {
      return std::string(name);
    }
  }
  return std::string(RecordedNetworkName(fallback_kind));
}

std::optional<uint64_t> QueryFreeDiskSpace(const std::filesystem::path& path) {
  if (path.empty()) return std::nullopt;
  std::error_code ec;
  std::filesystem::path probe = std::filesystem::absolute(path, ec);
  if (ec || probe.empty()) probe = path;
  for (int depth = 0; depth < 32 && !probe.empty(); ++depth) {
    if (std::filesystem::exists(probe, ec) && !ec) break;
    const auto parent = probe.parent_path();
    if (parent == probe) break;
    probe = parent;
  }
  if (probe.empty() || !std::filesystem::exists(probe, ec)) {
    probe = path.root_path();
  }
  if (probe.empty()) return std::nullopt;
  ULARGE_INTEGER free_available{};
  if (!GetDiskFreeSpaceExW(probe.c_str(), &free_available, nullptr, nullptr)) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(free_available.QuadPart);
}

PolicyDecision CapturePolicy::Step(const PolicyInputs& in,
                                   const std::function<std::optional<uint64_t>()>& query_free_space,
                                   std::atomic<uint32_t>* process_segments) {
  if (active_) {
    if (in.capture_frames == 0u) {
      active_ = false;
      return {.action = PolicyAction::CLOSE_ACTIVE};
    }
    if (!in.native_after_dlss || in.set != 0u || in.slice_first != 0u) {
      return {.action = PolicyAction::NONE};
    }
    if (in.passes_run > 1u) {
      active_ = false;
      const bool log_once = !multipass_logged_;
      multipass_logged_ = true;
      return {.action = PolicyAction::CLOSE_ACTIVE, .log_multipass_once = log_once};
    }
    if (in.passes_run == 0u) {
      return {.action = PolicyAction::NONE};
    }
    const uint32_t frame_idx = active_frame_index_++;
    const bool is_last = (frame_idx + 1u >= active_target_frames_);
    if (is_last) active_ = false;
    return {
        .action = PolicyAction::CAPTURE_NEXT,
        .segment_index = active_segment_index_,
        .frame_index = frame_idx,
        .target_frames = active_target_frames_,
        .is_last_frame = is_last,
        .capture_model_output = ShouldCaptureModelOutput(frame_idx, active_target_frames_),
    };
  }

  if (in.capture_frames == 0u || !in.native_after_dlss || in.set != 0u || in.slice_first != 0u) {
    return {.action = PolicyAction::NONE};
  }
  if (in.passes_run > 1u) {
    const bool log_once = !multipass_logged_;
    multipass_logged_ = true;
    return {.action = PolicyAction::SKIP_MULTIPASS, .log_multipass_once = log_once};
  }
  if (in.passes_run != 1u) {
    return {.action = PolicyAction::NONE};
  }
  if (!(in.pipeline_reset || in.last_main_reset || in.blend_hint)) {
    return {.action = PolicyAction::NONE};
  }

  const uint32_t current_segments =
      (process_segments != nullptr ? process_segments->load(std::memory_order_relaxed) : segments_started_);
  if (current_segments >= MAX_SEGMENTS_PER_PROCESS) {
    return {.action = PolicyAction::SKIP_LIMIT_REACHED};
  }
  if (has_last_start_ && (in.now - last_start_) < MIN_SEGMENT_INTERVAL) {
    return {.action = PolicyAction::SKIP_COOLDOWN};
  }

  std::optional<uint64_t> free_bytes;
  if (query_free_space) {
    free_bytes = query_free_space();
  } else if (in.free_bytes_known) {
    free_bytes = in.free_bytes;
  }
  if (!free_bytes.has_value() || *free_bytes < MIN_FREE_BYTES) {
    return {.action = PolicyAction::SKIP_LOW_SPACE, .checked_free_bytes = free_bytes};
  }

  uint32_t seg_index = 0u;
  if (process_segments != nullptr) {
    uint32_t cur = process_segments->load(std::memory_order_relaxed);
    while (cur < MAX_SEGMENTS_PER_PROCESS &&
           !process_segments->compare_exchange_weak(cur, cur + 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
    }
    if (cur >= MAX_SEGMENTS_PER_PROCESS) {
      return {.action = PolicyAction::SKIP_LIMIT_REACHED};
    }
    seg_index = cur + 1u;
    segments_started_ = seg_index;
  } else {
    seg_index = ++segments_started_;
  }

  active_target_frames_ = std::min(in.capture_frames, MAX_CAPTURE_FRAMES);
  active_segment_index_ = seg_index;
  active_frame_index_ = 1u;
  last_start_ = in.now;
  has_last_start_ = true;
  const bool is_last = (1u >= active_target_frames_);
  active_ = !is_last;

  return {
      .action = PolicyAction::START_AND_CAPTURE,
      .segment_index = seg_index,
      .frame_index = 0u,
      .target_frames = active_target_frames_,
      .is_last_frame = is_last,
      .capture_model_output = ShouldCaptureModelOutput(0u, active_target_frames_),
      .checked_free_bytes = free_bytes,
  };
}

Recorder::Recorder(ID3D12Device* device, nr::Timeline& timeline)
    : device_(device), timeline_(timeline) {}

Recorder::~Recorder() {
  Shutdown();
}

void Recorder::EnsureWorkerStarted() {
  if (worker_started_.load(std::memory_order_acquire)) return;
  {
    std::lock_guard lock(queue_mutex_);
    stop_requested_ = false;
  }
  worker_ = std::thread(&Recorder::WorkerMain, this);
  worker_started_.store(true, std::memory_order_release);
}

void Recorder::CloseActiveSegment() {
  policy_.ForceClose();
  if (!active_segment_) return;
  FrameJob close_job;
  close_job.kind = FrameJob::Kind::CLOSE_SEGMENT;
  close_job.segment = std::move(active_segment_);
  if (worker_started_.load(std::memory_order_acquire)) {
    {
      std::lock_guard lock(queue_mutex_);
      queue_.push_back(std::move(close_job));
    }
    queue_cv_.notify_one();
  } else if (close_job.segment) {
    ReleaseSegmentBuffers(*close_job.segment);
  }
}

void Recorder::CloseActivePersonSegment() {
  person_active_ = false;
  if (!person_segment_) return;
  FrameJob close_job;
  close_job.kind = FrameJob::Kind::CLOSE_SEGMENT;
  close_job.segment = std::move(person_segment_);
  if (worker_started_.load(std::memory_order_acquire)) {
    {
      std::lock_guard lock(queue_mutex_);
      queue_.push_back(std::move(close_job));
    }
    queue_cv_.notify_one();
  } else if (close_job.segment) {
    ReleaseSegmentBuffers(*close_job.segment);
  }
}

void Recorder::Shutdown() {
  CloseActiveSegment();
  CloseActivePersonSegment();
  if (!worker_started_.load(std::memory_order_acquire)) return;
  {
    std::lock_guard lock(queue_mutex_);
    stop_requested_ = true;
  }
  queue_cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
  worker_started_.store(false, std::memory_order_release);
}

void Recorder::WaitIdleForTest() {
  if (!worker_started_.load(std::memory_order_acquire)) return;
  std::unique_lock lock(queue_mutex_);
  idle_cv_.wait(lock, [&] { return queue_.empty() && in_progress_jobs_ == 0u; });
}

std::filesystem::path Recorder::LastSegmentDirForTest() const {
  std::lock_guard lock(queue_mutex_);
  return last_segment_dir_;
}

std::filesystem::path Recorder::LastPersonSegmentDirForTest() const {
  std::lock_guard lock(queue_mutex_);
  return last_person_segment_dir_;
}

bool Recorder::EnsureReadbackBuffer(Microsoft::WRL::ComPtr<ID3D12Resource>& buffer, uint64_t& capacity,
                                    uint64_t needed, const wchar_t* name) {
  if (needed == 0u) return true;
  if (buffer && capacity >= needed) return true;
  const bool had_buffer = (buffer != nullptr);
  if (had_buffer) {
    buffer.Reset();
    capacity = 0u;
    live_buffers_.fetch_sub(1u, std::memory_order_acq_rel);
  }
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = 1u, .VisibleNodeMask = 1u};
  const D3D12_RESOURCE_DESC desc{
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Alignment = 0u,
      .Width = needed,
      .Height = 1u,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_UNKNOWN,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
      .Flags = D3D12_RESOURCE_FLAG_NONE,
  };
  Microsoft::WRL::ComPtr<ID3D12Resource> created;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&created)))) {
    return false;
  }
  if (name != nullptr) created->SetName(name);
  buffer = std::move(created);
  capacity = needed;
  live_buffers_.fetch_add(1u, std::memory_order_acq_rel);
  return true;
}

void Recorder::ReleaseSegmentBuffers(Segment& segment) {
  std::lock_guard lock(segment.slot_mutex);
  for (Slot& slot : segment.slots) {
    if (slot.base_buffer) {
      slot.base_buffer.Reset();
      slot.base_capacity = 0u;
      live_buffers_.fetch_sub(1u, std::memory_order_acq_rel);
    }
    if (slot.extra_buffer) {
      slot.extra_buffer.Reset();
      slot.extra_capacity = 0u;
      live_buffers_.fetch_sub(1u, std::memory_order_acq_rel);
    }
    slot.state = Slot::State::FREE;
  }
}

void Recorder::ObserveAndRecord(ID3D12GraphicsCommandList* list, const FrameCaptureRequest& req) {
  if (req.capture_frames == 0u && !policy_.Active() && !active_segment_) return;
  if (list == nullptr || device_ == nullptr) return;

  if (req.native_after_dlss && req.set == 0u && req.slice_first == 0u && req.passes_run > 0u) {
    ++call_index_;
  }

  const Clock::time_point now = clock_fn_();
  const std::filesystem::path capture_root =
      (req.state_dir.empty() ? std::filesystem::path{} : req.state_dir / L"frame_capture");

  const PolicyInputs pin{
      .capture_frames = req.capture_frames,
      .native_after_dlss = req.native_after_dlss,
      .set = req.set,
      .slice_first = req.slice_first,
      .passes_run = req.passes_run,
      .pipeline_reset = req.pipeline_reset,
      .last_main_reset = req.last_main_reset,
      .blend_hint = req.blend_hint,
      .now = now,
      .free_bytes = 0u,
      .free_bytes_known = false,
  };

  auto query_space = [&]() -> std::optional<uint64_t> {
    if (free_space_fn_) return free_space_fn_(capture_root);
    return QueryFreeDiskSpace(capture_root);
  };

  const PolicyDecision decision =
      policy_.Step(pin, query_space, use_process_limit_ ? &g_process_segments_started : nullptr);

  if (decision.log_multipass_once) {
    nr::Logf(nr::LogLevel::INFO, "Frame capture: multi-pass ({} passes) is not captured; switch to 1 pass",
             req.passes_run);
  }
  if (decision.action == PolicyAction::CLOSE_ACTIVE) {
    CloseActiveSegment();
    return;
  }
  if (decision.action == PolicyAction::SKIP_LOW_SPACE) {
    const double free_gib = decision.checked_free_bytes
                                ? static_cast<double>(*decision.checked_free_bytes) / static_cast<double>(1ull << 30)
                                : -1.0;
    nr::Logf(nr::LogLevel::INFO, "Frame capture: skipped segment start, free disk space {:.2f} GiB < 4.00 GiB (path={})",
             free_gib, PathToUtf8(capture_root));
    return;
  }
  if (decision.action != PolicyAction::START_AND_CAPTURE && decision.action != PolicyAction::CAPTURE_NEXT) {
    return;
  }

  if (decision.action == PolicyAction::START_AND_CAPTURE) {
    if (capture_root.empty()) {
      policy_.ForceClose();
      return;
    }
    auto seg = std::make_shared<Segment>();
    seg->index = decision.segment_index;
    seg->target_frames = decision.target_frames;
    seg->dir = capture_root / MakeSegmentFolderName(decision.segment_index);
    active_segment_ = seg;
    {
      std::lock_guard lock(queue_mutex_);
      last_segment_dir_ = seg->dir;
    }
    EnsureWorkerStarted();
  }

  std::shared_ptr<Segment> seg = active_segment_;
  if (!seg) return;

  FrameJob job;
  job.kind = FrameJob::Kind::FRAME;
  job.segment = seg;
  job.mark = req.mark;
  job.ends_segment = decision.is_last_frame;
  job.segment_index = decision.segment_index;
  job.frame_index = decision.frame_index;
  job.target_frames = decision.target_frames;
  job.call_index = call_index_;
  job.timestamp_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  job.pipeline_reset = req.pipeline_reset;
  job.last_main_reset = req.last_main_reset;
  job.blend_hint = req.blend_hint;

  job.encoding = req.encoding;
  job.primaries = req.primaries;
  job.input_scale = req.input_scale;
  job.diffuse_white_nits = req.diffuse_white_nits;
  job.linear_unit_nits = req.linear_unit_nits;
  job.shader_options = req.shader_options;

  job.exposure_factor = req.exposure_factor;
  job.has_exposure_factor = req.has_exposure_factor;
  job.has_exposure_texture = req.has_exposure_texture;
  job.effective_exposure_factor = req.effective_exposure_factor;
  job.exposure_metered = req.exposure_metered;
  job.exposure_probe = req.exposure_probe;
  job.game_weight = req.game_weight;
  job.input_exposure_mode = req.input_exposure_mode;
  job.auto_exposure_mode = req.auto_exposure_mode;
  job.auto_exposure_blend = req.auto_exposure_blend;
  job.exposure_use = req.exposure_use;
  job.smooth_adapt = req.smooth_adapt;
  job.adapt_brighter = req.adapt_brighter;
  job.adapt_darker = req.adapt_darker;
  job.jump_follow = req.jump_follow;

  job.frame_seconds = req.frame_seconds;
  job.source_size = req.source_size;
  job.source_view_format = req.source_view_format;
  job.source_raw_format = req.source_raw_format;
  job.source_region = req.source_region;
  job.work_size = req.work_size;
  job.canvas_size = req.canvas_size;

  job.motion_present = (req.motion.resource != nullptr);
  job.motion_scale_x = req.motion_scale_x;
  job.motion_scale_y = req.motion_scale_y;
  job.depth_inverted = req.depth_inverted;

  job.controls = req.controls;
  if (req.session != nullptr) {
    job.network_kind = req.session->PassNetwork(0u);
    job.network_name = ExtractPass1NetworkName(req.session->Status().network_diagnostic, job.network_kind);
  } else {
    job.network_kind = nr::RecordedNetwork::UNKNOWN;
    job.network_name = "unknown";
  }

  job.edit_strength = req.edit_strength;
  job.look_enabled = req.look_enabled;
  job.transfer_strength = req.transfer_strength;
  job.color_strength = req.color_strength;
  job.stabilize_mode = req.stabilize_mode;
  job.stabilize_ms = req.stabilize_ms;
  job.stabilize_detail = req.stabilize_detail;

  // Resolve motion texture metadata & copyability
  D3D12_RESOURCE_DESC motion_desc{};
  bool motion_copyable = false;
  if (req.motion.resource == nullptr) {
    job.motion_omitted_reason = "no_motion";
  } else {
    motion_desc = req.motion.resource->GetDesc();
    job.motion_raw_format = motion_desc.Format;
    job.motion_view_format = TypedFormatForCopy(motion_desc.Format);
    const auto resolved_rect =
        MotionRectOf(req.motion.rect, {static_cast<uint32_t>(motion_desc.Width), motion_desc.Height});
    if (motion_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || motion_desc.SampleDesc.Count != 1u) {
      job.motion_omitted_reason = "unsupported_dimension";
    } else if (!resolved_rect) {
      job.motion_omitted_reason = "invalid_rect";
    } else {
      job.motion_rect = *resolved_rect;
      motion_copyable = true;
    }
  }

  // Acquire a free slot without ever waiting on the render thread.
  size_t slot_index = RING_SLOTS;
  {
    std::lock_guard lock(seg->slot_mutex);
    for (size_t i = 0u; i < RING_SLOTS; ++i) {
      if (seg->slots[i].state == Slot::State::FREE) {
        seg->slots[i].state = Slot::State::IN_FLIGHT;
        slot_index = i;
        break;
      }
    }
  }

  const std::string pfx = std::format("f{:02d}_", decision.frame_index);

  auto plan_block = [&](DXGI_FORMAT fmt, uint32_t w, uint32_t h, uint64_t& cursor, bool in_extra,
                        std::string filename) -> std::optional<BlockLayout> {
    if (w == 0u || h == 0u || fmt == DXGI_FORMAT_UNKNOWN) return std::nullopt;
    D3D12_RESOURCE_DESC sub{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0u,
        .Width = w,
        .Height = h,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = fmt,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    const uint64_t aligned_offset = AlignUp(cursor, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0u;
    UINT64 row_bytes = 0u;
    UINT64 total = 0u;
    device_->GetCopyableFootprints(&sub, 0u, 1u, aligned_offset, &fp, &num_rows, &row_bytes, &total);
    if (total == 0u || row_bytes == 0u || num_rows != h) return std::nullopt;
    cursor = AlignUp(fp.Offset + total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    return BlockLayout{
        .present = true,
        .in_extra = in_extra,
        .filename = std::move(filename),
        .format = fmt,
        .width = w,
        .height = h,
        .offset = fp.Offset,
        .row_pitch = fp.Footprint.RowPitch,
        .row_bytes = row_bytes,
        .packed_bytes = row_bytes * h,
    };
  };

  if (slot_index == RING_SLOTS) {
    job.dropped = true;
    job.drop_reason = "slots_busy";
    if (job.motion_omitted_reason.empty()) job.motion_omitted_reason = "dropped";
  } else {
    uint64_t base_cursor = 0u;
    uint64_t extra_cursor = 0u;

    if (req.source_copy != nullptr) {
      if (auto blk = plan_block(TypedFormatForCopy(req.source_view_format), req.source_size.width,
                                req.source_size.height, base_cursor, false, pfx + "source.bin")) {
        job.source = std::move(*blk);
      }
    }
    if (motion_copyable) {
      if (auto blk = plan_block(job.motion_view_format, job.motion_rect.width, job.motion_rect.height,
                                base_cursor, false, pfx + "motion.bin")) {
        job.motion = std::move(*blk);
      } else {
        job.motion_omitted_reason = "unsupported_format";
      }
    }
    if (req.meter_state != nullptr) {
      if (auto blk = plan_block(DXGI_FORMAT_R32G32B32A32_FLOAT, METER_STATE_STORAGE_TEXELS, 1u,
                                base_cursor, false, pfx + "state.bin")) {
        job.state = std::move(*blk);
      }
    }
    if (decision.capture_model_output) {
      if (req.model_a != nullptr) {
        if (auto blk = plan_block(DXGI_FORMAT_R16G16B16A16_FLOAT, req.work_size.width, req.work_size.height,
                                  extra_cursor, true, pfx + "model.bin")) {
          job.model = std::move(*blk);
        }
      }
      if (req.nr_output != nullptr) {
        if (auto blk = plan_block(DXGI_FORMAT_R16G16B16A16_FLOAT, req.work_size.width, req.work_size.height,
                                  extra_cursor, true, pfx + "output.bin")) {
          job.output = std::move(*blk);
        }
      }
    }

    ID3D12Resource* base_res = nullptr;
    ID3D12Resource* extra_res = nullptr;
    bool alloc_ok = false;
    {
      std::lock_guard lock(seg->slot_mutex);
      Slot& slot = seg->slots[slot_index];
      const bool ok_base =
          EnsureReadbackBuffer(slot.base_buffer, slot.base_capacity, base_cursor, L"CaLibra FrameCapture base readback");
      const bool ok_extra =
          (extra_cursor == 0u) ||
          EnsureReadbackBuffer(slot.extra_buffer, slot.extra_capacity, extra_cursor, L"CaLibra FrameCapture extra readback");
      if (ok_base && ok_extra) {
        base_res = slot.base_buffer.Get();
        extra_res = slot.extra_buffer.Get();
        alloc_ok = true;
      } else {
        slot.state = Slot::State::FREE;
      }
    }

    if (!alloc_ok) {
      job.dropped = true;
      job.drop_reason = "alloc_failed";
      job.source.present = false;
      job.motion.present = false;
      job.state.present = false;
      job.model.present = false;
      job.output.present = false;
      if (job.motion_omitted_reason.empty()) job.motion_omitted_reason = "dropped";
    } else {
      job.slot_index = slot_index;
      auto record_copy = [&](ID3D12Resource* src, D3D12_RESOURCE_STATES src_state, const BlockLayout& blk,
                             uint32_t sx, uint32_t sy) {
        if (!blk.present || src == nullptr) return;
        ID3D12Resource* dst_buf = (blk.in_extra ? extra_res : base_res);
        if (dst_buf == nullptr) return;
        Transition(list, src, src_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        const D3D12_TEXTURE_COPY_LOCATION src_loc{
            .pResource = src, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
        const D3D12_TEXTURE_COPY_LOCATION dst_loc{
            .pResource = dst_buf,
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {
                .Offset = blk.offset,
                .Footprint = {.Format = blk.format, .Width = blk.width, .Height = blk.height, .Depth = 1u,
                              .RowPitch = blk.row_pitch},
            }};
        const D3D12_BOX box{.left = sx, .top = sy, .front = 0u, .right = sx + blk.width, .bottom = sy + blk.height, .back = 1u};
        list->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, &box);
        Transition(list, src, D3D12_RESOURCE_STATE_COPY_SOURCE, src_state);
      };

      record_copy(req.source_copy, COMPUTE_READ, job.source, 0u, 0u);
      record_copy(req.motion.resource, COMPUTE_READ, job.motion, job.motion_rect.x, job.motion_rect.y);
      record_copy(req.meter_state, PIXEL_AND_COMPUTE_READ, job.state, 0u, 0u);
      record_copy(req.model_a, COMPUTE_READ, job.model, 0u, 0u);
      record_copy(req.nr_output, COMPUTE_READ, job.output, 0u, 0u);
    }
  }

  if (decision.is_last_frame) {
    active_segment_.reset();
  }

  {
    std::lock_guard lock(queue_mutex_);
    queue_.push_back(std::move(job));
  }
  queue_cv_.notify_one();
}

void Recorder::ObserveAndRecordPerson(ID3D12GraphicsCommandList* list, const PersonCaptureRequest& req) {
  if (list == nullptr || device_ == nullptr) return;
  if (!req.native_after_dlss || req.set != 0u || req.slice_first != 0u) return;

  const Clock::time_point now = clock_fn_();
  const std::filesystem::path capture_root =
      (req.state_dir.empty() ? std::filesystem::path{} : req.state_dir / L"person_capture");

  if (req.trigger_nonce != last_person_nonce_) {
    last_person_nonce_ = req.trigger_nonce;
    if (!person_active_ && req.trigger_nonce != 0u) {
      if (capture_root.empty()) {
        nr::Log(nr::LogLevel::INFO, "Person capture: skipped segment start, capture directory is empty");
        return;
      }
      const uint32_t current = use_process_limit_ ? g_person_segments_started.load(std::memory_order_relaxed)
                                                  : person_segments_started_;
      if (current >= PERSON_MAX_SEGMENTS_PER_PROCESS) {
        nr::Logf(nr::LogLevel::INFO, "Person capture: skipped segment start, reached limit of {} segments per session",
                 PERSON_MAX_SEGMENTS_PER_PROCESS);
        return;
      }
      const std::optional<uint64_t> free_bytes =
          free_space_fn_ ? free_space_fn_(capture_root) : QueryFreeDiskSpace(capture_root);
      if (!free_bytes.has_value() || *free_bytes < MIN_FREE_BYTES) {
        const double free_gib =
            free_bytes ? static_cast<double>(*free_bytes) / static_cast<double>(1ull << 30) : -1.0;
        nr::Logf(nr::LogLevel::INFO,
                 "Person capture: skipped segment start, free disk space {:.2f} GiB < 4.00 GiB (path={})",
                 free_gib, PathToUtf8(capture_root));
        return;
      }
      uint32_t seg_index = 0u;
      if (use_process_limit_) {
        uint32_t cur = g_person_segments_started.load(std::memory_order_relaxed);
        while (cur < PERSON_MAX_SEGMENTS_PER_PROCESS &&
               !g_person_segments_started.compare_exchange_weak(cur, cur + 1u, std::memory_order_acq_rel,
                                                                std::memory_order_relaxed)) {
        }
        if (cur >= PERSON_MAX_SEGMENTS_PER_PROCESS) {
          nr::Logf(nr::LogLevel::INFO, "Person capture: skipped segment start, reached limit of {} segments per session",
                   PERSON_MAX_SEGMENTS_PER_PROCESS);
          return;
        }
        seg_index = cur + 1u;
        person_segments_started_ = seg_index;
      } else {
        seg_index = ++person_segments_started_;
      }

      auto seg = std::make_shared<Segment>();
      seg->index = seg_index;
      seg->target_frames = PERSON_CAPTURE_FRAMES;
      seg->dir = capture_root / MakeSegmentFolderName(seg_index);
      person_segment_ = seg;
      person_segment_index_ = seg_index;
      person_frame_index_ = 0u;
      person_active_ = true;
      {
        std::lock_guard lock(queue_mutex_);
        last_person_segment_dir_ = seg->dir;
      }
      EnsureWorkerStarted();
      nr::Logf(nr::LogLevel::INFO, "Person capture segment {} started: dir={} target_frames={}",
               seg_index, PathToUtf8(seg->dir), PERSON_CAPTURE_FRAMES);
    }
  }

  if (!person_active_ || !person_segment_) return;
  std::shared_ptr<Segment> seg = person_segment_;

  const uint32_t frame_idx = person_frame_index_++;
  const bool is_last = (frame_idx + 1u >= PERSON_CAPTURE_FRAMES);
  if (is_last) {
    person_active_ = false;
    person_segment_.reset();
  }

  FrameJob job;
  job.kind = FrameJob::Kind::PERSON_FRAME;
  job.segment = seg;
  job.mark = req.mark;
  job.ends_segment = is_last;
  job.segment_index = person_segment_index_;
  job.frame_index = frame_idx;
  job.target_frames = PERSON_CAPTURE_FRAMES;
  job.call_index = ++call_index_;
  job.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  job.pipeline_reset = req.pipeline_reset;
  job.encoding = req.encoding;
  job.primaries = req.primaries;
  job.input_scale = req.input_scale;
  job.frame_seconds = req.frame_seconds;
  job.source_size = req.source_size;
  job.source_view_format = req.source_view_format;
  job.source_raw_format = req.source_raw_format;
  job.source_region = req.source_region;
  job.work_size = req.work_size;
  job.canvas_size = req.canvas_size;
  job.motion_present = (req.motion.resource != nullptr);
  job.motion_scale_x = req.motion_scale_x;
  job.motion_scale_y = req.motion_scale_y;
  job.depth_inverted = req.depth_inverted;
  job.depth_size = req.depth_size;
  job.depth_region = req.depth_region;
  job.depth_raw_format = req.depth_raw_format;
  job.depth_view_format = req.depth_view_format;
  job.stencil_view_format = req.stencil_view_format;
  job.stencil_present = (req.stencil_r8 != nullptr);
  job.jitter_x = req.jitter_x;
  job.jitter_y = req.jitter_y;
  job.mask_size = req.mask_size;
  job.person_mask = req.person_mask;
  job.person_detail = req.person_detail;
  job.person_light = req.person_light;
  job.person_keep_light = req.person_keep_light;
  job.person_keep_color = req.person_keep_color;
  job.person_show = req.person_show;
  job.keep_faces_enabled = req.keep_faces_enabled;
  job.controls = req.controls;
  if (req.session != nullptr) {
    job.network_kind = req.session->PassNetwork(0u);
    job.network_name = ExtractPass1NetworkName(req.session->Status().network_diagnostic, job.network_kind);
  } else {
    job.network_kind = nr::RecordedNetwork::UNKNOWN;
    job.network_name = "unknown";
  }

  D3D12_RESOURCE_DESC motion_desc{};
  bool motion_copyable = false;
  if (req.motion.resource == nullptr) {
    job.motion_omitted_reason = "no_motion";
  } else {
    motion_desc = req.motion.resource->GetDesc();
    job.motion_raw_format = motion_desc.Format;
    job.motion_view_format = TypedFormatForCopy(motion_desc.Format);
    const auto resolved_rect =
        MotionRectOf(req.motion.rect, {static_cast<uint32_t>(motion_desc.Width), motion_desc.Height});
    if (motion_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || motion_desc.SampleDesc.Count != 1u) {
      job.motion_omitted_reason = "unsupported_dimension";
    } else if (!resolved_rect) {
      job.motion_omitted_reason = "invalid_rect";
    } else {
      job.motion_rect = *resolved_rect;
      motion_copyable = true;
    }
  }

  size_t slot_index = PERSON_RING_SLOTS;
  {
    std::lock_guard lock(seg->slot_mutex);
    for (size_t i = 0u; i < PERSON_RING_SLOTS; ++i) {
      if (seg->slots[i].state == Slot::State::FREE) {
        seg->slots[i].state = Slot::State::IN_FLIGHT;
        slot_index = i;
        break;
      }
    }
  }

  const std::string pfx = std::format("f{:02d}_", frame_idx);
  auto plan_block = [&](DXGI_FORMAT fmt, uint32_t w, uint32_t h, uint64_t& cursor,
                        std::string filename) -> std::optional<BlockLayout> {
    if (w == 0u || h == 0u || fmt == DXGI_FORMAT_UNKNOWN) return std::nullopt;
    D3D12_RESOURCE_DESC sub{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0u,
        .Width = w,
        .Height = h,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = fmt,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    const uint64_t aligned_offset = AlignUp(cursor, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0u;
    UINT64 row_bytes = 0u;
    UINT64 total = 0u;
    device_->GetCopyableFootprints(&sub, 0u, 1u, aligned_offset, &fp, &num_rows, &row_bytes, &total);
    if (total == 0u || row_bytes == 0u || num_rows != h) return std::nullopt;
    cursor = AlignUp(fp.Offset + total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    return BlockLayout{
        .present = true,
        .in_extra = false,
        .filename = std::move(filename),
        .format = fmt,
        .width = w,
        .height = h,
        .offset = fp.Offset,
        .row_pitch = fp.Footprint.RowPitch,
        .row_bytes = row_bytes,
        .packed_bytes = row_bytes * h,
    };
  };

  if (slot_index == PERSON_RING_SLOTS) {
    job.dropped = true;
    job.drop_reason = "slots_busy";
  } else {
    uint64_t base_cursor = 0u;
    if (req.source_copy != nullptr) {
      if (auto blk = plan_block(TypedFormatForCopy(req.source_view_format), req.source_size.width,
                                req.source_size.height, base_cursor, pfx + "source.bin")) {
        job.source = std::move(*blk);
      }
    }
    if (motion_copyable) {
      if (auto blk = plan_block(job.motion_view_format, job.motion_rect.width, job.motion_rect.height,
                                base_cursor, pfx + "motion.bin")) {
        job.motion = std::move(*blk);
      } else {
        job.motion_omitted_reason = "unsupported_format";
      }
    }
    if (req.depth_r32f != nullptr) {
      if (auto blk = plan_block(DXGI_FORMAT_R32_FLOAT, req.depth_size.width, req.depth_size.height,
                                base_cursor, pfx + "depth.bin")) {
        job.depth = std::move(*blk);
      }
    }
    if (req.stencil_r8 != nullptr) {
      if (auto blk = plan_block(DXGI_FORMAT_R8_UINT, req.depth_size.width, req.depth_size.height,
                                base_cursor, pfx + "stencil.bin")) {
        job.stencil = std::move(*blk);
      }
    }
    if (req.mask_r8 != nullptr) {
      if (auto blk = plan_block(DXGI_FORMAT_R8_UNORM, req.mask_size.width, req.mask_size.height,
                                base_cursor, pfx + "mask.bin")) {
        job.mask = std::move(*blk);
      }
    }

    ID3D12Resource* base_res = nullptr;
    bool alloc_ok = false;
    {
      std::lock_guard lock(seg->slot_mutex);
      Slot& slot = seg->slots[slot_index];
      if (EnsureReadbackBuffer(slot.base_buffer, slot.base_capacity, base_cursor, L"CaLibra PersonCapture readback")) {
        base_res = slot.base_buffer.Get();
        alloc_ok = true;
      } else {
        slot.state = Slot::State::FREE;
      }
    }

    if (!alloc_ok) {
      job.dropped = true;
      job.drop_reason = "alloc_failed";
      job.source.present = false;
      job.motion.present = false;
      job.depth.present = false;
      job.stencil.present = false;
      job.mask.present = false;
    } else {
      job.slot_index = slot_index;
      auto record_copy = [&](ID3D12Resource* src, D3D12_RESOURCE_STATES src_state, const BlockLayout& blk,
                             uint32_t sx, uint32_t sy) {
        if (!blk.present || src == nullptr || base_res == nullptr) return;
        Transition(list, src, src_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        const D3D12_TEXTURE_COPY_LOCATION src_loc{
            .pResource = src, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
        const D3D12_TEXTURE_COPY_LOCATION dst_loc{
            .pResource = base_res,
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {
                .Offset = blk.offset,
                .Footprint = {.Format = blk.format, .Width = blk.width, .Height = blk.height, .Depth = 1u,
                              .RowPitch = blk.row_pitch},
            }};
        const D3D12_BOX box{.left = sx, .top = sy, .front = 0u, .right = sx + blk.width, .bottom = sy + blk.height, .back = 1u};
        list->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, &box);
        Transition(list, src, D3D12_RESOURCE_STATE_COPY_SOURCE, src_state);
      };

      record_copy(req.source_copy, COMPUTE_READ, job.source, 0u, 0u);
      record_copy(req.motion.resource, COMPUTE_READ, job.motion, job.motion_rect.x, job.motion_rect.y);
      record_copy(req.depth_r32f, COMPUTE_READ, job.depth, 0u, 0u);
      record_copy(req.stencil_r8, COMPUTE_READ, job.stencil, 0u, 0u);
      record_copy(req.mask_r8, COMPUTE_READ, job.mask, 0u, 0u);
    }
  }

  {
    std::lock_guard lock(queue_mutex_);
    queue_.push_back(std::move(job));
  }
  queue_cv_.notify_one();
}

void Recorder::WorkerMain() {
  for (;;) {
    FrameJob job;
    {
      std::unique_lock lock(queue_mutex_);
      queue_cv_.wait(lock, [&] { return stop_requested_ || !queue_.empty(); });
      if (queue_.empty()) {
        if (stop_requested_) break;
        continue;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
      ++in_progress_jobs_;
    }

    if (job.kind == FrameJob::Kind::CLOSE_SEGMENT) {
      if (job.segment) {
        FinalizeSegment(*job.segment);
      }
    } else if (job.kind == FrameJob::Kind::PERSON_FRAME) {
      ProcessPersonFrameJob(job);
      if (job.ends_segment && job.segment) {
        FinalizeSegment(*job.segment);
      }
    } else {
      ProcessFrameJob(job);
      if (job.ends_segment && job.segment) {
        FinalizeSegment(*job.segment);
      }
    }

    {
      std::lock_guard lock(queue_mutex_);
      --in_progress_jobs_;
      if (queue_.empty() && in_progress_jobs_ == 0u) {
        idle_cv_.notify_all();
      }
    }
  }
}

void Recorder::ProcessFrameJob(FrameJob& job) {
  if (!job.segment) return;
  Segment& seg = *job.segment;

  auto ensure_dir = [&]() -> bool {
    if (seg.dir_created) return true;
    std::error_code ec;
    std::filesystem::create_directories(seg.dir, ec);
    seg.dir_created = (!ec && std::filesystem::is_directory(seg.dir, ec));
    return seg.dir_created;
  };

  if (!job.dropped && job.slot_index < RING_SLOTS) {
    const auto wait_start = Clock::now();
    bool gpu_done = false;
    for (;;) {
      if (timeline_.IsComplete(job.mark)) {
        gpu_done = true;
        break;
      }
      if (device_->GetDeviceRemovedReason() != S_OK) {
        job.dropped = true;
        job.drop_reason = "device_removed";
        break;
      }
      if (Clock::now() - wait_start >= GPU_WAIT_TIMEOUT) {
        job.dropped = true;
        job.drop_reason = "gpu_wait_timeout";
        break;
      }
      std::unique_lock lock(queue_mutex_);
      if (stop_requested_) {
        job.dropped = true;
        job.drop_reason = "shutdown";
        break;
      }
      queue_cv_.wait_for(lock, std::chrono::milliseconds(1), [&] { return stop_requested_; });
    }

    Microsoft::WRL::ComPtr<ID3D12Resource> base_buf;
    uint64_t base_cap = 0u;
    Microsoft::WRL::ComPtr<ID3D12Resource> extra_buf;
    uint64_t extra_cap = 0u;
    {
      std::lock_guard lock(seg.slot_mutex);
      Slot& slot = seg.slots[job.slot_index];
      base_buf = slot.base_buffer;
      base_cap = slot.base_capacity;
      extra_buf = slot.extra_buffer;
      extra_cap = slot.extra_capacity;
    }

    if (gpu_done && !job.dropped) {
      if (!ensure_dir()) {
        job.dropped = true;
        job.drop_reason = "mkdir_failed";
      } else {
        auto write_buffer_blocks = [&](ID3D12Resource* buf, uint64_t cap,
                                       std::initializer_list<BlockLayout*> blocks) -> bool {
          bool any = false;
          for (BlockLayout* b : blocks) {
            if (b->present) any = true;
          }
          if (!any) return true;
          if (buf == nullptr) return false;
          void* mapped = nullptr;
          const D3D12_RANGE read_range{0u, static_cast<SIZE_T>(cap)};
          if (FAILED(buf->Map(0u, &read_range, &mapped)) || mapped == nullptr) {
            return false;
          }
          bool ok = true;
          const auto* bytes = static_cast<const std::byte*>(mapped);
          for (BlockLayout* b : blocks) {
            if (!b->present) continue;
            if (!WritePackedBlock(seg.dir / b->filename, bytes, b->width, b->height, b->offset,
                                  b->row_pitch, b->row_bytes, b->packed_bytes)) {
              ok = false;
              b->present = false;
            }
          }
          const D3D12_RANGE no_write{0u, 0u};
          buf->Unmap(0u, &no_write);
          return ok;
        };

        const bool ok_base = write_buffer_blocks(base_buf.Get(), base_cap, {&job.source, &job.motion, &job.state});
        const bool ok_extra = write_buffer_blocks(extra_buf.Get(), extra_cap, {&job.model, &job.output});
        if (!ok_base || !ok_extra) {
          job.dropped = true;
          job.drop_reason = "write_failed";
        }
      }
    }

    // Release extra_buffer immediately after use; return slot to FREE if GPU is done.
    base_buf.Reset();
    extra_buf.Reset();
    {
      std::lock_guard lock(seg.slot_mutex);
      Slot& slot = seg.slots[job.slot_index];
      if (gpu_done) {
        if (slot.extra_buffer) {
          slot.extra_buffer.Reset();
          slot.extra_capacity = 0u;
          live_buffers_.fetch_sub(1u, std::memory_order_acq_rel);
        }
        slot.state = Slot::State::FREE;
      }
    }
  }

  if (job.dropped) {
    ++seg.dropped_frames;
  } else {
    ++seg.written_frames;
  }

  // Write one JSONL line to meta.jsonl
  if (!ensure_dir()) return;
  std::ostringstream js;
  js << "{"
     << "\"segment\":" << job.segment_index
     << ",\"frame\":" << job.frame_index
     << ",\"target_frames\":" << job.target_frames
     << ",\"call\":" << job.call_index
     << ",\"timestamp_ms\":" << job.timestamp_ms
     << ",\"dropped\":" << (job.dropped ? "true" : "false");
  if (job.dropped && !job.drop_reason.empty()) {
    js << ",\"drop_reason\":" << JsonEscape(job.drop_reason);
  }
  js << ",\"resets\":{"
     << "\"pipeline_reset\":" << (job.pipeline_reset ? "true" : "false")
     << ",\"last_main_reset\":" << (job.last_main_reset ? "true" : "false")
     << ",\"blend_hint\":" << (job.blend_hint ? "true" : "false")
     << "}"
     << ",\"encoding\":" << JsonEscape(color::EncodingName(job.encoding))
     << ",\"encoding_id\":" << static_cast<uint32_t>(job.encoding)
     << ",\"primaries\":" << JsonEscape(PrimariesName(job.primaries))
     << ",\"input_scale\":" << JsonFloat(job.input_scale)
     << ",\"diffuse_white_nits\":" << JsonFloat(job.diffuse_white_nits)
     << ",\"linear_unit_nits\":" << JsonFloat(job.linear_unit_nits)
     << ",\"shader_options\":" << job.shader_options
     << ",\"exposure\":{"
     << "\"factor\":" << JsonFloat(job.exposure_factor)
     << ",\"has_factor\":" << (job.has_exposure_factor ? "true" : "false")
     << ",\"has_texture\":" << (job.has_exposure_texture ? "true" : "false")
     << ",\"effective_factor\":" << JsonFloat(job.effective_exposure_factor)
     << ",\"metered\":" << (job.exposure_metered ? "true" : "false")
     << ",\"probe\":" << (job.exposure_probe ? "true" : "false")
     << ",\"game_weight\":" << JsonFloat(job.game_weight)
     << ",\"input_exposure_mode\":" << static_cast<uint32_t>(job.input_exposure_mode)
     << ",\"auto_exposure_mode\":" << static_cast<uint32_t>(job.auto_exposure_mode)
     << ",\"auto_exposure_blend\":" << JsonFloat(job.auto_exposure_blend)
     << ",\"exposure_use\":" << static_cast<uint32_t>(job.exposure_use)
     << ",\"smooth_adapt\":" << (job.smooth_adapt ? "true" : "false")
     << ",\"adapt_brighter\":" << JsonFloat(job.adapt_brighter)
     << ",\"adapt_darker\":" << JsonFloat(job.adapt_darker)
     << ",\"jump_follow\":" << JsonFloat(job.jump_follow)
     << "}"
     << ",\"frame_seconds\":" << JsonFloat(job.frame_seconds)
     << ",\"source\":{"
     << "\"width\":" << job.source_size.width
     << ",\"height\":" << job.source_size.height
     << ",\"format\":" << JsonEscape(DxgiFormatName(job.source_view_format))
     << ",\"format_id\":" << static_cast<uint32_t>(job.source_view_format)
     << ",\"raw_format\":" << JsonEscape(DxgiFormatName(job.source_raw_format))
     << ",\"region\":{\"x\":" << job.source_region.x << ",\"y\":" << job.source_region.y
     << ",\"width\":" << job.source_region.width << ",\"height\":" << job.source_region.height << "}"
     << "}"
     << ",\"work\":{"
     << "\"width\":" << job.work_size.width
     << ",\"height\":" << job.work_size.height
     << ",\"canvas_width\":" << job.canvas_size.width
     << ",\"canvas_height\":" << job.canvas_size.height
     << "}"
     << ",\"motion\":{"
     << "\"present\":" << (job.motion_present ? "true" : "false")
     << ",\"written\":" << (job.motion.present ? "true" : "false")
     << ",\"format\":" << (job.motion_present ? JsonEscape(DxgiFormatName(job.motion_view_format)) : "null")
     << ",\"format_id\":" << static_cast<uint32_t>(job.motion_present ? job.motion_view_format : DXGI_FORMAT_UNKNOWN)
     << ",\"raw_format\":" << (job.motion_present ? JsonEscape(DxgiFormatName(job.motion_raw_format)) : "null")
     << ",\"rect\":";
  if (job.motion_present && job.motion_rect.width > 0u && job.motion_rect.height > 0u) {
    js << "{\"x\":" << job.motion_rect.x << ",\"y\":" << job.motion_rect.y
       << ",\"width\":" << job.motion_rect.width << ",\"height\":" << job.motion_rect.height << "}";
  } else {
    js << "null";
  }
  js << ",\"scale_x\":" << JsonFloat(job.motion_scale_x)
     << ",\"scale_y\":" << JsonFloat(job.motion_scale_y)
     << ",\"flip_y\":false"
     << ",\"depth_inverted\":" << (job.depth_inverted ? "true" : "false");
  if (!job.motion.present && !job.motion_omitted_reason.empty()) {
    js << ",\"omitted_reason\":" << JsonEscape(job.motion_omitted_reason);
  }
  js << "}"
     << ",\"controls\":{"
     << "\"intensity\":" << JsonFloat(job.controls.intensity)
     << ",\"local_tone\":" << JsonFloat(job.controls.local_tone)
     << ",\"local_structure\":" << JsonFloat(job.controls.local_structure)
     << ",\"global_tone\":" << JsonFloat(job.controls.global_tone)
     << ",\"auto_mask\":" << (job.controls.auto_mask ? "true" : "false")
     << ",\"skin_structure\":" << JsonFloat(job.controls.skin_structure)
     << ",\"style\":" << job.controls.style
     << ",\"mask_blend_mode\":" << job.controls.mask_blend_mode
     << "}"
     << ",\"network\":" << JsonEscape(job.network_name)
     << ",\"network_kind\":" << JsonEscape(RecordedNetworkName(job.network_kind))
     << ",\"auto_exposure_blend\":" << JsonFloat(job.auto_exposure_blend)
     << ",\"edit_strength\":" << JsonFloat(job.edit_strength)
     << ",\"look_enabled\":" << (job.look_enabled ? "true" : "false")
     << ",\"transfer_strength\":" << JsonFloat(job.transfer_strength)
     << ",\"color_strength\":" << JsonFloat(job.color_strength)
     << ",\"stabilize_mode\":" << JsonEscape(StabilizeModeName(job.stabilize_mode))
     << ",\"stabilize_mode_id\":" << static_cast<uint32_t>(job.stabilize_mode)
     << ",\"stabilize_ms\":" << JsonFloat(job.stabilize_ms)
     << ",\"stabilize_detail\":" << (job.stabilize_detail ? "true" : "false")
     << ",\"blocks\":{";

  bool first_block = true;
  auto emit_block = [&](std::string_view key, const BlockLayout& blk) {
    if (!blk.present) return;
    if (!first_block) js << ",";
    first_block = false;
    js << JsonEscape(key) << ":{"
       << "\"file\":" << JsonEscape(blk.filename)
       << ",\"width\":" << blk.width
       << ",\"height\":" << blk.height
       << ",\"format\":" << JsonEscape(DxgiFormatName(blk.format))
       << ",\"bytes\":" << blk.packed_bytes
       << "}";
  };
  emit_block("source", job.source);
  emit_block("motion", job.motion);
  emit_block("state", job.state);
  emit_block("model", job.model);
  emit_block("output", job.output);
  js << "}}\n";

  std::ofstream meta(seg.dir / L"meta.jsonl", std::ios::binary | std::ios::app);
  if (meta.is_open()) {
    const std::string line = js.str();
    meta.write(line.data(), static_cast<std::streamsize>(line.size()));
    meta.flush();
  }
}

void Recorder::ProcessPersonFrameJob(FrameJob& job) {
  if (!job.segment) return;
  Segment& seg = *job.segment;

  auto ensure_dir = [&]() -> bool {
    if (seg.dir_created) return true;
    std::error_code ec;
    std::filesystem::create_directories(seg.dir, ec);
    seg.dir_created = (!ec && std::filesystem::is_directory(seg.dir, ec));
    return seg.dir_created;
  };

  if (!job.dropped && job.slot_index < PERSON_RING_SLOTS) {
    const auto wait_start = Clock::now();
    bool gpu_done = false;
    for (;;) {
      if (timeline_.IsComplete(job.mark)) {
        gpu_done = true;
        break;
      }
      if (device_->GetDeviceRemovedReason() != S_OK) {
        job.dropped = true;
        job.drop_reason = "device_removed";
        break;
      }
      if (Clock::now() - wait_start >= GPU_WAIT_TIMEOUT) {
        job.dropped = true;
        job.drop_reason = "gpu_wait_timeout";
        break;
      }
      std::unique_lock lock(queue_mutex_);
      if (stop_requested_) {
        job.dropped = true;
        job.drop_reason = "shutdown";
        break;
      }
      queue_cv_.wait_for(lock, std::chrono::milliseconds(1), [&] { return stop_requested_; });
    }

    Microsoft::WRL::ComPtr<ID3D12Resource> base_buf;
    uint64_t base_cap = 0u;
    {
      std::lock_guard lock(seg.slot_mutex);
      Slot& slot = seg.slots[job.slot_index];
      base_buf = slot.base_buffer;
      base_cap = slot.base_capacity;
    }

    if (gpu_done && !job.dropped) {
      if (!ensure_dir()) {
        job.dropped = true;
        job.drop_reason = "mkdir_failed";
      } else {
        bool any = job.source.present || job.motion.present || job.depth.present || job.stencil.present || job.mask.present;
        if (any && base_buf != nullptr) {
          void* mapped = nullptr;
          const D3D12_RANGE read_range{0u, static_cast<SIZE_T>(base_cap)};
          if (FAILED(base_buf->Map(0u, &read_range, &mapped)) || mapped == nullptr) {
            job.dropped = true;
            job.drop_reason = "map_failed";
          } else {
            bool ok = true;
            const auto* bytes = static_cast<const std::byte*>(mapped);
            for (BlockLayout* b : {&job.source, &job.motion, &job.depth, &job.stencil, &job.mask}) {
              if (!b->present) continue;
              if (!WritePackedBlock(seg.dir / b->filename, bytes, b->width, b->height, b->offset,
                                    b->row_pitch, b->row_bytes, b->packed_bytes)) {
                ok = false;
                b->present = false;
              }
            }
            const D3D12_RANGE no_write{0u, 0u};
            base_buf->Unmap(0u, &no_write);
            if (!ok) {
              job.dropped = true;
              job.drop_reason = "write_failed";
            }
          }
        }
      }
    }

    base_buf.Reset();
    {
      std::lock_guard lock(seg.slot_mutex);
      if (gpu_done) seg.slots[job.slot_index].state = Slot::State::FREE;
    }
  }

  if (job.dropped) {
    ++seg.dropped_frames;
  } else {
    ++seg.written_frames;
  }

  if (!ensure_dir()) return;
  std::ostringstream js;
  js << "{"
     << "\"kind\":\"person_capture\""
     << ",\"segment\":" << job.segment_index
     << ",\"frame\":" << job.frame_index
     << ",\"target_frames\":" << job.target_frames
     << ",\"call\":" << job.call_index
     << ",\"timestamp_ms\":" << job.timestamp_ms
     << ",\"dropped\":" << (job.dropped ? "true" : "false");
  if (job.dropped && !job.drop_reason.empty()) {
    js << ",\"drop_reason\":" << JsonEscape(job.drop_reason);
  }
  js << ",\"pipeline_reset\":" << (job.pipeline_reset ? "true" : "false")
     << ",\"frame_seconds\":" << JsonFloat(job.frame_seconds)
     << ",\"encoding\":" << JsonEscape(color::EncodingName(job.encoding))
     << ",\"primaries\":" << JsonEscape(PrimariesName(job.primaries))
     << ",\"input_scale\":" << JsonFloat(job.input_scale)
     << ",\"source\":{\"width\":" << job.source_size.width << ",\"height\":" << job.source_size.height
     << ",\"format\":" << JsonEscape(DxgiFormatName(job.source_view_format))
     << ",\"raw_format\":" << JsonEscape(DxgiFormatName(job.source_raw_format))
     << ",\"region\":{\"x\":" << job.source_region.x << ",\"y\":" << job.source_region.y
     << ",\"width\":" << job.source_region.width << ",\"height\":" << job.source_region.height << "}}"
     << ",\"work\":{\"width\":" << job.work_size.width << ",\"height\":" << job.work_size.height
     << ",\"canvas_width\":" << job.canvas_size.width << ",\"canvas_height\":" << job.canvas_size.height << "}"
     << ",\"motion\":{\"present\":" << (job.motion_present ? "true" : "false")
     << ",\"written\":" << (job.motion.present ? "true" : "false")
     << ",\"format\":" << (job.motion_present ? JsonEscape(DxgiFormatName(job.motion_view_format)) : "null")
     << ",\"scale_x\":" << JsonFloat(job.motion_scale_x)
     << ",\"scale_y\":" << JsonFloat(job.motion_scale_y) << "}"
     << ",\"depth\":{\"width\":" << job.depth_size.width << ",\"height\":" << job.depth_size.height
     << ",\"region\":{\"x\":" << job.depth_region.x << ",\"y\":" << job.depth_region.y
     << ",\"width\":" << job.depth_region.width << ",\"height\":" << job.depth_region.height << "}"
     << ",\"raw_format\":" << JsonEscape(DxgiFormatName(job.depth_raw_format))
     << ",\"view_format\":" << JsonEscape(DxgiFormatName(job.depth_view_format))
     << ",\"inverted\":" << (job.depth_inverted ? "true" : "false")
     << ",\"jitter_x\":" << JsonFloat(job.jitter_x)
     << ",\"jitter_y\":" << JsonFloat(job.jitter_y)
     << ",\"stencil_present\":" << (job.stencil_present ? "true" : "false")
     << ",\"stencil_format\":" << (job.stencil_present ? JsonEscape(DxgiFormatName(job.stencil_view_format)) : "null") << "}"
     << ",\"mask\":{\"width\":" << job.mask_size.width << ",\"height\":" << job.mask_size.height
     << ",\"written\":" << (job.mask.present ? "true" : "false") << "}"
     << ",\"person_settings\":{\"mode\":" << job.person_mask
     << ",\"detail\":" << job.person_detail
     << ",\"light\":" << job.person_light
     << ",\"keep_light\":" << job.person_keep_light
     << ",\"keep_color\":" << job.person_keep_color
     << ",\"show\":" << job.person_show
     << ",\"keep_faces_enabled\":" << (job.keep_faces_enabled ? "true" : "false") << "}"
     << ",\"controls\":{\"intensity\":" << JsonFloat(job.controls.intensity)
     << ",\"local_tone\":" << JsonFloat(job.controls.local_tone)
     << ",\"local_structure\":" << JsonFloat(job.controls.local_structure)
     << ",\"global_tone\":" << JsonFloat(job.controls.global_tone)
     << ",\"style\":" << job.controls.style << ",\"mask_blend_mode\":" << job.controls.mask_blend_mode << "}"
     << ",\"network\":" << JsonEscape(job.network_name)
     << ",\"blocks\":{";

  bool first_block = true;
  auto emit_block = [&](std::string_view key, const BlockLayout& blk) {
    if (!blk.present) return;
    if (!first_block) js << ",";
    first_block = false;
    js << JsonEscape(key) << ":{"
       << "\"file\":" << JsonEscape(blk.filename)
       << ",\"width\":" << blk.width
       << ",\"height\":" << blk.height
       << ",\"format\":" << JsonEscape(DxgiFormatName(blk.format))
       << ",\"bytes\":" << blk.packed_bytes
       << "}";
  };
  emit_block("source", job.source);
  emit_block("motion", job.motion);
  emit_block("depth", job.depth);
  emit_block("stencil", job.stencil);
  emit_block("mask", job.mask);
  js << "}}\n";

  std::ofstream meta(seg.dir / L"meta.jsonl", std::ios::binary | std::ios::app);
  if (meta.is_open()) {
    const std::string line = js.str();
    meta.write(line.data(), static_cast<std::streamsize>(line.size()));
    meta.flush();
  }
}

void Recorder::FinalizeSegment(Segment& segment) {
  ReleaseSegmentBuffers(segment);
  nr::Logf(nr::LogLevel::INFO, "Frame capture segment {} finished: dir={} written={} dropped={}",
           segment.index, PathToUtf8(segment.dir), segment.written_frames, segment.dropped_frames);
}

}  // namespace calibra::sources::frame_capture
