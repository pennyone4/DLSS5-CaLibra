#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace calibra::sources {
struct StyleCClassic {
  enum Mode : uint8_t { Trial = 0, FadeIn = 1, Memory = 2, Fresh = 3 };
  enum class FallbackReason : uint8_t {
    NONE = 0,
    SURGE_HEAVY,
    SURGE_MILD,
    TIMEOUT,
    CUT,
    INSUFFICIENT_GOOD,
    READBACK_FULL,
  };

  static constexpr uint32_t PERIOD = 6u;
  static constexpr uint32_t UNEASY_PERIOD = 3u;  // a turn costs no time, so a deviation this near the line is looked at twice as often
  static constexpr float UNEASY = 0.15f;
  static constexpr float LINE = 0.19f;
  static constexpr float HEAVY = 0.24f;
  static constexpr double MILD_HOLD = 10.0;
  static constexpr double MILD_GAP = 60.0;
  static constexpr double TRIAL_SECONDS = 0.8;
  static constexpr double FADE_SECONDS = 0.2;
  static constexpr double RETRY_GAP = 10.0;
  static constexpr double CUT_MIN_HOLD = 2.0;
  static constexpr double CLEAR_STRIKES_SECONDS = 120.0;
  static constexpr uint32_t INFLIGHT_CAPACITY = 8u;

  struct Report {
    uint64_t origin = 0u;
    std::optional<float> alarm;  // first latched deviation of this generation (>= LINE), or nullopt if safe
    float dev = 0.f;             // this turn's own deviation
  };

  struct Plan {
    Mode mode = Trial;
    Mode before = Trial;
    bool reset = false;           // main pass resets history
    bool turn = false;            // the from-zero network runs in the main one's place and writes a check report
    bool new_generation = false;  // first frame of a new generation: clear GPU latch and anchor
    bool recovered = false;       // transitioned from Fresh -> Trial this frame
    float share = 1.f;            // how far the picture is held to the from-zero level (the GPU latch overrides it)
    uint64_t generation = 0u;
    uint64_t frame = 0u;
    FallbackReason fallback = FallbackReason::NONE;
    std::optional<float> bad_alarm;
    uint32_t dropped_reports = 0u;
  };

  uint64_t frame = 0u;
  uint32_t strikes = 0u;
  uint64_t generation = 0u;
  Mode mode = Trial;
  double now = 0.0;
  double begin = 0.0;
  double until = 0.0;
  double retry = 0.0;
  double mem_start = 0.0;
  double hit = -1e9;
  uint64_t first = 0u;
  int64_t last = -1;
  uint32_t good = 0u;
  bool uneasy = false;  // the last safe report was near the line
  std::array<uint64_t, INFLIGHT_CAPACITY> inflight_buf{};
  uint32_t inflight_head = 0u;
  uint32_t inflight_size = 0u;

  StyleCClassic() { Go(Trial); }

  void Go(Mode to) {
    mode = to;
    begin = now;
    first = frame;
    last = -1;
    good = 0u;
    uneasy = false;
    inflight_head = 0u;
    inflight_size = 0u;
    ++generation;
  }

  // Returns true when `bad` was classified as a mild hit (10 s cooldown, no strike).
  bool Hold(std::optional<float> bad) {
    bool mild = false;
    if (bad.has_value()) {
      mild = (*bad < HEAVY) && (now - hit >= MILD_GAP);
      hit = now;
    }
    if (bad.has_value() && mild) {
      until = now + MILD_HOLD;
    } else if (bad.has_value()) {
      static constexpr double kHeavyHolds[3] = {30.0, 120.0, 300.0};
      until = now + kHeavyHolds[std::min(strikes, 2u)];
      ++strikes;
    } else {
      until = std::max(std::max(now + CUT_MIN_HOLD, retry), until);
    }
    Go(Fresh);
    return mild;
  }

  [[nodiscard]] bool HasInflight() const { return inflight_size > 0u; }
  [[nodiscard]] uint64_t FrontInflight() const { return inflight_buf[inflight_head]; }
  [[nodiscard]] bool ContainsInflight(uint64_t origin) const {
    for (uint32_t k = 0u; k < inflight_size; ++k) {
      if (inflight_buf[(inflight_head + k) % INFLIGHT_CAPACITY] == origin) return true;
    }
    return false;
  }
  void PushInflight(uint64_t origin) {
    if (inflight_size < INFLIGHT_CAPACITY) {
      inflight_buf[(inflight_head + inflight_size) % INFLIGHT_CAPACITY] = origin;
      ++inflight_size;
    }
  }
  void PopInflight() {
    if (inflight_size > 0u) {
      inflight_head = (inflight_head + 1u) % INFLIGHT_CAPACITY;
      --inflight_size;
    }
  }

  Plan Step(double dt, bool cut, std::span<const Report> reports) {
    constexpr double eps = 1e-7;
    const double t = now;
    const uint64_t i = frame;
    const Mode before = mode;
    FallbackReason fallback = FallbackReason::NONE;
    std::optional<float> bad_alarm;
    uint32_t dropped = 0u;

    if (cut && i != 0u && mode != Fresh) {
      Hold(std::nullopt);
      fallback = FallbackReason::CUT;
    }
    if (mode != Fresh) {
      for (const Report& report : reports) {
        if (report.origin < first || !ContainsInflight(report.origin)) {
          ++dropped;
          continue;
        }
        if (report.origin != FrontInflight()) {
          ++dropped;
          continue;
        }
        PopInflight();
        if (report.alarm.has_value()) {
          bad_alarm = report.alarm;
          const bool mild = Hold(report.alarm);
          fallback = mild ? FallbackReason::SURGE_MILD : FallbackReason::SURGE_HEAVY;
          break;
        }
        ++good;
        uneasy = report.dev >= UNEASY;
      }
      if (mode != Fresh && inflight_size > 0u && i - FrontInflight() >= PERIOD) {
        Hold(std::nullopt);
        fallback = FallbackReason::TIMEOUT;
      }
      if (mode == Memory && t - mem_start >= CLEAR_STRIKES_SECONDS - eps) {
        strikes = 0u;
      }
    }

    bool recovered = false;
    if (mode == Fresh && t >= until - eps) {
      Go(Trial);
      recovered = true;
    }
    if (mode == Trial && i == first) {
      retry = t + RETRY_GAP;
    }
    const double age = t - begin;
    if (mode == Trial && age >= TRIAL_SECONDS - eps) {
      if (good < 2u) {
        Hold(std::nullopt);
        fallback = FallbackReason::INSUFFICIENT_GOOD;
      } else {
        mode = FadeIn;
      }
    }
    if (mode == FadeIn && age >= (TRIAL_SECONDS + FADE_SECONDS) - eps) {
      mode = Memory;
      mem_start = t;
    }

    // Trial and FadeIn take turns every other frame, on the even ones: the first is the main network's own from-zero answer. Memory gives up
    // one frame in PERIOD, or in UNEASY_PERIOD while the deviation is near the line.
    const bool turn = (mode == Trial || mode == FadeIn) ? (i != first && (i - first) % 2u == 0u)
                                                        : (mode == Memory && i - static_cast<uint64_t>(last) >= (uneasy ? UNEASY_PERIOD : PERIOD));
    if (turn) {
      last = static_cast<int64_t>(i);
      PushInflight(i);
    }
    const float share = (mode == FadeIn)
                            ? static_cast<float>(std::max(0.0, 1.0 - (age - TRIAL_SECONDS + dt) / FADE_SECONDS))
                            : (mode != Memory ? 1.f : 0.f);
    now += dt;
    ++frame;
    const bool reset = cut || mode == Fresh || i == first;
    return {
        .mode = mode,
        .before = before,
        .reset = reset,
        .turn = turn,
        .new_generation = (i == first),
        .recovered = recovered,
        .share = share,
        .generation = generation,
        .frame = i,
        .fallback = fallback,
        .bad_alarm = bad_alarm,
        .dropped_reports = dropped,
    };
  }
};

}  // namespace calibra::sources
