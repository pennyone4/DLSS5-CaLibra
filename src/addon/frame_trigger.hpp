#pragma once

#include <cstdint>
#include <string_view>

namespace calibra::addon {
enum class TriggerPoint : uint8_t {
  NONE,
  PRESENT,
  MARKER,         // the reshade_render_technique event of the CaLibra technique
  EARLY_MARKER,   // the marker rendered during the game frame; NR runs at Present
};

[[nodiscard]] std::string_view TriggerPointName(TriggerPoint point);

// Picks the one event per frame in which NR runs. The add-on calls it
// only for the primary swap chain, and only for events recorded on ReShade's immediate list.
class FrameTrigger {
 public:
  TriggerPoint OnPresent(bool marker_expected, bool effects_on = false, bool marker_rendered_early = false);
  // reshade_begin_effects; `usable` when NR's result there reaches the screen (ReShade renders into the back buffer, or OpenGL's own copy of it).
  TriggerPoint OnBeginEffects(bool usable);
  // reshade_render_technique; `is_marker` when the technique is the CaLibra technique.
  TriggerPoint OnTechnique(bool is_marker);
  // Only reshade_present ends the observation window. A manual render_technique also raises finish-effects.
  void EndFrame() { frame_open_ = false; }
  [[nodiscard]] bool MarkerMissed() const { return marker_missed_; }

 private:
  // PRESENT now, or, when `deferred`, at this frame's begin-effects event.
  TriggerPoint BeforeEffects(bool deferred);

  bool frame_open_ = false;
  bool waiting_ = false;  // an expected marker has not been observed since Present
  bool waiting_begin_ = false;  // NR before effects waits for this frame's begin-effects event
  bool begin_seen_ = false;     // a usable begin-effects event came since the last present
  bool marker_missed_ = false;
};

}  // namespace calibra::addon
