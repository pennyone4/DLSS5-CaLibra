#pragma once

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <memory>
#include <new>
#include <optional>
#include <string>

#include "nr/log.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"

namespace calibra::sources::field_trace {
using Clock = std::chrono::steady_clock;
inline constexpr auto INTERVAL = std::chrono::milliseconds(200);
inline constexpr uint32_t ROWS = 12u;
inline constexpr uint32_t COLUMNS = 32u;
inline constexpr uint32_t PIXEL_BYTES = 8u;
inline constexpr uint32_t ROW_PITCH = 4096u * PIXEL_BYTES;
inline constexpr size_t BUFFER_BYTES = ROWS * ROW_PITCH;
static_assert(ROW_PITCH % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0u);
static_assert(ROW_PITCH % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0u);

[[nodiscard]] constexpr bool ValidSize(nr::Size image) {
  return image.width >= COLUMNS && image.width <= 4096u && image.height >= ROWS;
}

[[nodiscard]] constexpr uint32_t CenterOfBin(uint32_t bin, uint32_t extent, uint32_t bins) {
  return static_cast<uint32_t>((2ull * bin + 1u) * extent / (2u * bins));
}

using Grid = std::array<float, ROWS * COLUMNS>;

struct Statistics {
  double guide = 0., center_in = 0., mean = 0., mad = 0., rms = 0., center = 0., center_abs = 0.;
  double grid = -1., center_grid = -1.;
};

// Each copied row starts ROW_PITCH bytes into the readback. The two used channels are FP16 x and w.
[[nodiscard]] inline std::optional<Statistics> Measure(nr::Size image, const std::byte* rows, Grid* history = nullptr, bool compare = false) {
  if (!ValidSize(image)) return std::nullopt;
  Statistics result;
  double sum = 0., central = 0.;
  for (uint32_t j = 0; j < ROWS; ++j) {
    const std::byte* row = rows + j * ROW_PITCH;
    for (uint32_t i = 0; i < COLUMNS; ++i) {
      const uint32_t x = CenterOfBin(i, image.width, COLUMNS);
      std::array<uint16_t, 4> pixel;
      std::memcpy(pixel.data(), row + x * PIXEL_BYTES, PIXEL_BYTES);
      const double delta = DirectX::PackedVector::XMConvertHalfToFloat(pixel[0]);
      const double guide = DirectX::PackedVector::XMConvertHalfToFloat(pixel[3]);
      if (!std::isfinite(delta) || !std::isfinite(guide)) return std::nullopt;
      const bool center = i >= 14u && i <= 17u && j >= 4u && j <= 9u;
      if (history) {
        auto& previous = (*history)[j * COLUMNS + i];
        if (compare) {
          const double difference = std::abs(guide - previous);
          sum += difference;
          if (center) central += difference;
        }
        previous = static_cast<float>(guide);
      }
      result.guide += guide;
      result.mean += delta;
      result.mad += std::abs(delta);
      result.rms += delta * delta;
      if (center) {
        result.center_in += guide;
        result.center += delta;
        result.center_abs += std::abs(delta);
      }
    }
  }
  constexpr double total = ROWS * COLUMNS;
  constexpr double center_total = 4u * 6u;
  return Statistics{.guide = result.guide / total, .center_in = result.center_in / center_total,
                    .mean = result.mean / total, .mad = result.mad / total, .rms = std::sqrt(result.rms / total),
                    .center = result.center / center_total, .center_abs = result.center_abs / center_total,
                    .grid = compare && history ? sum / total : -1.,
                    .center_grid = compare && history ? central / center_total : -1.};
}

struct Settings {
  nr::Size image;
  uint32_t style;
  float blend;
  uint64_t dropped_tokens = 0u;  // IsComplete also becomes true for a discarded command list whose copy never ran.
  uint64_t settings_generation = 0u;  // An off/on cycle during GRACE can leave every visible value unchanged.
  friend bool operator==(const Settings&, const Settings&) = default;
};

inline float GameFactor(bool present, bool texture, float factor) {
  return present && !texture ? factor : 0.f;
}

struct Motion {
  bool present;
  uint32_t x, y, width, height;
  float scale_x, scale_y;
  friend bool operator==(const Motion&, const Motion&) = default;
};

inline Motion MotionOf(nr::BoundResource input, float sx, float sy) {
  const auto& r = input.rect;
  return {input.resource != nullptr, r.x, r.y, r.width, r.height, sx, sy};
}

struct Interval {
  uint64_t call = 0, resets = 0, prev_seq = 0;
  double factor_step = -1.;
  int mv_changed = -1;
};

struct Sample {
  nr::Mark mark;
  Clock::time_point recorded_at;
  Settings settings;
  uint64_t sequence;
  Interval interval{};
};

struct ResetEvent {
  uint64_t call, resets;
  bool pipeline_reset, blend_hint;
  uint64_t generation, drops;
};

inline std::string Format(const ResetEvent& e) {
  return std::format("Field reset call={} resets={} pipeline_reset={} blend_hint={} generation={} drops={}",
                     e.call, e.resets, int(e.pipeline_reset), int(e.blend_hint), e.generation, e.drops);
}

// A single slot prevents a second recording until the previous reading has been published or discarded.
class History {
 public:
  void Break() { published_ = 0; }

  [[nodiscard]] bool Changed(const Settings& current) const { return settings_ && *settings_ != current; }

  std::optional<ResetEvent> Observe(const Settings& current, bool reset, bool pipeline_reset, bool blend_hint,
                                    float factor, Motion motion) {
    ++call_;
    if (reset || Changed(current)) Break();
    settings_ = current;
    const bool valid = factor > 0.f && std::isfinite(factor);
    const double value = valid ? std::log2(static_cast<double>(factor)) : 0.;
    if (!valid) step_ = -1.;
    if (step_ >= 0.) step_ = std::max(step_, std::abs(value - last_value_));
    moved_ |= motion != last_motion_;
    last_motion_ = motion;
    last_value_ = value;
    valid_ = valid;
    if (!reset) return std::nullopt;
    return ResetEvent{call_, ++resets_, pipeline_reset, blend_hint, current.settings_generation, current.dropped_tokens};
  }

  Interval Seal(Clock::time_point now) {
    Interval result{call_, resets_};
    if (published_ && now - recorded_ <= std::chrono::milliseconds(300)) {
      result = {call_, resets_, published_, step_, int(moved_)};
    }
    Break();
    recorded_ = now;
    step_ = valid_ ? 0. : -1.;
    moved_ = false;
    return result;
  }

  std::optional<Statistics> Read(const Sample& sample, const std::byte* rows, Grid& grid) {
    Break();
    return Measure(sample.settings.image, rows, &grid, sample.interval.prev_seq != 0);
  }

  bool Confirm(const Sample& sample, bool delivered) {
    published_ = delivered ? sample.sequence : 0;
    return delivered;
  }

 private:
  std::optional<Settings> settings_;
  uint64_t call_ = 0, resets_ = 0, published_ = 0;
  Clock::time_point recorded_{};
  Motion last_motion_{};
  double last_value_ = 0., step_ = -1.;
  bool valid_ = false, moved_ = false;
};

class SampleSlot {
 public:
  [[nodiscard]] bool Pending() const { return pending_.has_value(); }
  [[nodiscard]] bool CanAttempt(Clock::time_point now) const { return !pending_ && now >= next_attempt_; }
  void Throttle(Clock::time_point now) { next_attempt_ = now + INTERVAL; }

  void Submit(Sample sample) {
    Throttle(sample.recorded_at);
    pending_ = sample;
    discarded_ = false;
  }

  // Keep the slot busy until its GPU work completes even if the data is no longer useful.
  void Discard() { discarded_ = true; }
  void Clear() { pending_.reset(); }

  [[nodiscard]] std::optional<Sample> TakeCompleted(const nr::Timeline& timeline, const Settings& current) {
    if (!pending_) return std::nullopt;
    if (pending_->settings != current) Discard();
    if (!timeline.IsComplete(pending_->mark)) return std::nullopt;
    const auto sample = discarded_ ? std::nullopt : pending_;
    Clear();
    return sample;
  }

 private:
  Clock::time_point next_attempt_ = Clock::time_point::min();
  std::optional<Sample> pending_;
  bool discarded_ = false;
};

struct Reading {
  Sample sample;
  Statistics stats;
};

[[nodiscard]] inline std::string Format(const Reading& reading, Clock::time_point now) {
  const auto& [mark, recorded_at, settings, sequence, interval] = reading.sample;
  const auto& s = reading.stats;
  const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - recorded_at).count();
  return std::format("Field trace seq={} age_ms={} w={} h={} style={} blend={} "
                     "guide={:.8f} center_in={:.8f} mean={:.8f} mad={:.8f} rms={:.8f} center={:.8f} center_abs={:.8f} "
                     "call={} resets={} generation={} drops={} prev_seq={} factor_step={:.8f} mv_changed={} grid={:.8f} center_grid={:.8f}",
                     sequence, age, settings.image.width, settings.image.height, settings.style, settings.blend,
                     s.guide, s.center_in, s.mean, s.mad, s.rms, s.center, s.center_abs,
                     interval.call, interval.resets, settings.settings_generation, settings.dropped_tokens, interval.prev_seq,
                     interval.factor_step, interval.mv_changed, s.grid, s.center_grid);
}

[[nodiscard]] inline bool Deliver(const Reading& reading, Clock::time_point now) {
  if (!nr::IsLogEnabled(nr::LogLevel::TRACE)) return false;
  try {
    return nr::TryLog(nr::LogLevel::TRACE, Format(reading, now));
  } catch (...) {
    return false;
  }
}

class Readback {
 public:
  [[nodiscard]] bool HasBuffer() const { return buffer_ != nullptr; }
  [[nodiscard]] bool SettingsChanged(const Settings& current) const { return history_.Changed(current); }
  void Discard() {
    slot_.Discard();
    history_.Break();
  }

  std::optional<ResetEvent> Observe(const Settings& current, bool reset, bool pipeline_reset, bool blend_hint,
                                    float factor, Motion motion) {
    if (reset || history_.Changed(current)) slot_.Discard();
    return history_.Observe(current, reset, pipeline_reset, blend_hint, factor, motion);
  }

  void Retire(nr::Timeline& timeline) {
    if (!buffer_) return;
    Discard();
    grid_.reset();
    if (!timeline.IsComplete(last_use_)) {
      try {
        timeline.ReleaseAfter(last_use_, [hold = buffer_] {});
      } catch (const std::bad_alloc&) {
        return;  // Keep ownership and the discarded slot if the retirement could not be queued.
      }
      retired_ = buffer_;
    }
    buffer_.reset();
    slot_.Clear();
  }

  [[nodiscard]] std::optional<Reading> Poll(const nr::Timeline& timeline, const Settings& current, Clock::time_point now) {
    if (history_.Changed(current)) Discard();
    const auto sample = slot_.TakeCompleted(timeline, current);
    if (!sample) return std::nullopt;
    const nr::Size image = sample->settings.image;
    const D3D12_RANGE range{0u, (ROWS - 1u) * ROW_PITCH + image.width * PIXEL_BYTES};
    void* mapped = nullptr;
    if (FAILED((*buffer_)->Map(0u, &range, &mapped))) {
      slot_.Throttle(now);
      return std::nullopt;
    }
    const auto stats = history_.Read(*sample, static_cast<const std::byte*>(mapped), *grid_);
    const D3D12_RANGE no_writes{};
    (*buffer_)->Unmap(0u, &no_writes);
    if (!stats) return std::nullopt;
    return Reading{*sample, *stats};
  }

  bool Publish(const Reading& reading, Clock::time_point now) {
    return history_.Confirm(reading.sample, Deliver(reading, now));
  }

  struct StepResult {
    std::optional<Statistics> stats;
    bool discarded = false;
  };

  // Deliver a completed sample before sealing the next interval so a failed log never leaks into a same-frame recording.
  StepResult Step(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* change,
                                 const nr::Timeline& timeline, const std::optional<Settings>& settings, const nr::Mark& mark,
                                 Clock::time_point now, Clock::time_point (*clock)() = &Clock::now) {
    StepResult completed;
    if (settings) {
      const bool pending = slot_.Pending();
      if (const auto reading = Poll(timeline, *settings, now)) {
        static_cast<void>(Publish(*reading, clock()));
        completed.stats = reading->stats;
      } else {
        // Poll consumed the slot but mapping or measurement failed, or the sample was discarded.
        completed.discarded = pending && !slot_.Pending();
      }
    }
    static_cast<void>(Record(device, list, change, settings, mark, now));
    return completed;
  }

  // Record only after RecordChange has restored NON_PIXEL_SHADER_RESOURCE. There are no bindings to restore.
  [[nodiscard]] bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* change,
                            const std::optional<Settings>& settings, const nr::Mark& mark, Clock::time_point now) {
    if (!settings || !ValidSize(settings->image)) {
      if (buffer_) Discard();
      return false;
    }
    if (!slot_.CanAttempt(now) || !retired_.expired()) return false;
    const nr::Size image = settings->image;
    constexpr auto format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    const auto desc = change->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != format ||
        desc.Width < image.width || desc.Height < image.height || desc.DepthOrArraySize != 1u ||
        desc.SampleDesc.Count != 1u) {
      Discard();
      return false;
    }
    if (!grid_) grid_.reset(new (std::nothrow) Grid);
    if (!grid_ || (!buffer_ && !Allocate(device))) {
      Discard();
      grid_.reset();
      slot_.Throttle(now);
      return false;
    }

    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition = {change, 0u, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = change, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                             .SubresourceIndex = 0u};
    D3D12_TEXTURE_COPY_LOCATION target{.pResource = buffer_->Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                       .PlacedFootprint = {.Footprint = {format, image.width, 1u, 1u, ROW_PITCH}}};
    list->ResourceBarrier(1u, &barrier);
    for (uint32_t j = 0; j < ROWS; ++j) {
      const uint32_t y = CenterOfBin(j, image.height, ROWS);
      const D3D12_BOX box{0u, y, 0u, image.width, y + 1u, 1u};
      target.PlacedFootprint.Offset = j * ROW_PITCH;
      list->CopyTextureRegion(&target, 0u, 0u, 0u, &source, &box);
    }
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1u, &barrier);

    last_use_ = mark;
    slot_.Submit({mark, now, *settings, ++sequence_, history_.Seal(now)});
    return true;
  }

 private:
  using Buffer = Microsoft::WRL::ComPtr<ID3D12Resource>;

  bool Allocate(ID3D12Device* device) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = 1u, .VisibleNodeMask = 1u};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = BUFFER_BYTES, .Height = 1u,
                                   .DepthOrArraySize = 1u, .MipLevels = 1u, .SampleDesc = {1u, 0u},
                                   .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    Buffer buffer;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&buffer)))) return false;
    try {
      buffer_ = std::make_shared<Buffer>(std::move(buffer));
    } catch (const std::bad_alloc&) {
      return false;
    }
    return true;
  }

  History history_;
  std::unique_ptr<Grid> grid_;
  SampleSlot slot_;
  nr::Mark last_use_;
  uint64_t sequence_ = 0u;
  std::shared_ptr<Buffer> buffer_;
  std::weak_ptr<Buffer> retired_;  // No replacement until the timeline has released the previous allocation.
};

}  // namespace calibra::sources::field_trace
