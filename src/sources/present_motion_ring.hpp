#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace calibra::sources {
inline constexpr size_t PRESENT_MOTION_MIN_SLOTS = 4u;
inline constexpr size_t PRESENT_MOTION_SLOTS = 8u;  // the most a ring grows to (its arrays' size)
// A present whose own copy is missing binds the newest copy at most this many frames older, so NR keeps DLSS's vectors (no source switch, no history
// reset, no zero motion); only with none that recent does it fall back (zeros of the copies' shape natively, Launchpad's or none on a bridge).
inline constexpr uint64_t PRESENT_MOTION_MAX_AGE = 2u;
// At present P the evaluate for P+1 may already have written its slot, (P+1) % N, which held the copy for P+1-N, P's copy of age N-1.
// So a copy of age N-2 is the oldest a present can always still find; the limit holds for the smallest ring, before any growth.
static_assert(PRESENT_MOTION_MAX_AGE + 2u <= PRESENT_MOTION_MIN_SLOTS, "an older copy must still be in a four-slot ring when its present binds it");
static_assert(PRESENT_MOTION_MIN_SLOTS <= PRESENT_MOTION_SLOTS);

// The slot a copy for `frame` is written to, in a ring of `slots`. Pure.
[[nodiscard]] constexpr size_t PresentMotionSlotOf(uint64_t frame, size_t slots) { return static_cast<size_t>(frame % slots); }

struct PresentMotionPick {
  std::optional<size_t> slot;  // none: no copy within the age limit
  uint64_t age = 0u;           // frames between the copy and the present: 0 is the present's own copy
};

// The copy a present for `frame` binds: its own, else the newest one older than it by at most `max_age` frames. `frames` holds each slot's copy frame (0:
// none). A copy for a later frame (an evaluate that ran ahead of this present) is never bound. Pure.
[[nodiscard]] inline PresentMotionPick PickPresentMotion(std::span<const uint64_t> frames, uint64_t frame, uint64_t max_age = PRESENT_MOTION_MAX_AGE) {
  PresentMotionPick pick;
  if (frame == 0u) return pick;
  uint64_t newest = 0u;
  for (size_t index = 0u; index < frames.size(); ++index) {
    const uint64_t copied = frames[index];
    if (copied == 0u || copied > frame || frame - copied > max_age || copied <= newest) continue;
    newest = copied;
    pick.slot = index;
  }
  if (pick.slot) {
    pick.age = frame - newest;
  }
  return pick;
}

// Why an evaluate made no copy (the per-second counters' gates).
enum class PresentMotionWrite : uint8_t {
  WRITTEN,
  NO_INPUT,   // no readable vectors, or the copy's pipeline or images could not be made
  RING_BUSY,  // the copy pipeline's constants ring slot is still read by the GPU
  SLOT_BUSY,  // the copy slot's last reader is not complete yet
};

// A ring of `slots` grows to PRESENT_MOTION_SLOTS after a copy skipped because its slot was still read. Pure.
[[nodiscard]] constexpr bool PresentMotionGrows(size_t slots, PresentMotionWrite write) {
  return write == PresentMotionWrite::SLOT_BUSY && slots < PRESENT_MOTION_SLOTS;
}

}  // namespace calibra::sources
