#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace calibra::sources {
struct StyleCAdapt {
  enum Mode { Trial, FadeIn, Memory, FadeOut, Fresh };
  struct Rule {
    float line = .20f;
    unsigned trial_first = 4u;
    unsigned trial_seen = 16u;
    unsigned hold_first = 4u;
    unsigned hold_second = 60u;
    unsigned hold_third = 300u;
    bool cut_ends_fresh = true;
  };
  static constexpr Rule LightRule() { return {}; }
  static constexpr Rule ClassicRule() {
    return {.line = .24f, .trial_first = 20u, .trial_seen = 20u,
            .hold_first = 4u, .hold_second = 60u, .hold_third = 300u,
            .cut_ends_fresh = false};
  }
  struct Plan {
    bool reset, twin, sample, fresh;
    float share;
  };

  Rule rule{};
  Mode mode = Trial;
  double now = 0, since = 0, next = .2, until = 0, dense = 0;
  unsigned hold = 4, trial = 4, seen = 0, total_seen = 0, hits = 0, frames = 0;
  bool pending = false;
  float share = 1.f, start = 0.f;

  StyleCAdapt() = default;
  explicit StyleCAdapt(Rule r) : rule(r), hold(r.hold_first), trial(r.trial_first) {}

  // Seconds on the recording clock. One outstanding observation per generation.
  void Go(Mode to) {
    mode = to;
    since = now;
    next = now + .1;
    hits = frames = 0;
    pending = false;
    start = share;
  }

  Plan Step(double dt, bool cut, std::optional<float> value) {
    constexpr double eps = 1e-6;
    if (cut) {
      dense = now;
      hits = 0;
      pending = false;
      next = now + .1;
      if (mode == Fresh && rule.cut_ends_fresh) Go(Trial);
    }
    if (pending && value) {
      pending = false;
      hits = *value > rule.line ? hits + 1 : 0;
      next = now + (hits || mode != Memory ? dt : now - std::max(since, dense) < 2. - eps ? .1 : .2);
      if (hits >= 2) {
        const bool visible = mode != Trial;
        if (mode == Memory && now - since > 120. + eps) {
          hold = rule.hold_first;
          trial = rule.trial_first;
          seen = 0;
        }
        if (visible) {
          trial = rule.trial_seen;
          hold = std::max(hold, seen == 0 ? rule.hold_first : seen == 1 ? rule.hold_second : rule.hold_third);
          ++seen;
          ++total_seen;
        }
        until = now + hold;
        hold = std::max(hold, std::min(60u, hold * 2));
        Go(visible ? FadeOut : Fresh);
      }
    }
    if (mode == Fresh && now + eps >= until) Go(Trial);
    else if (mode == Trial && now - since + eps >= trial && !hits) Go(FadeIn);
    else if (mode == FadeIn && share == 0.f) Go(Memory);
    else if (mode == FadeOut && share == 1.f && frames) Go(Fresh);

    const double progress = std::min((now - since + dt) / .2, (frames + 1.) / 6.);
    const float k = progress >= 1. - eps ? 1.f : static_cast<float>(progress);
    share = mode == Memory ? 0.f : mode == FadeIn ? 1.f - k :
            mode == FadeOut && k < 1.f ? start + (1.f - start) * k : 1.f;
    const bool sample = mode <= Memory && !pending && now + eps >= next;
    pending |= sample;
    const bool reset = cut || mode == Fresh || (mode == Trial && !frames) || (mode == FadeOut && share == 1.f);
    ++frames;
    now += dt;
    return {reset, sample || mode == Trial || mode == FadeIn || mode == FadeOut, sample, mode != Memory, share};
  }
};

}  // namespace calibra::sources
