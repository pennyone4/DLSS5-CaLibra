#include "sources/look_plan.hpp"

namespace calibra::sources {
bool UpdateFlowSettings(const LookConfig& config, look::LookSettings& last_enabled) {
  const auto& next = config.look;
  if (!next.enabled || next == last_enabled) return false;
  const auto previous = last_enabled;
  last_enabled = next;
  if (!config.excess_protect || next.stabilize != look::StabilizeMode::MOTION
      || look::HasExcessGain(previous.shape) == look::HasExcessGain(next.shape)) return true;

  // Ignore only the ten gains on a protected threshold crossing. Keep every other reset.
  auto adjusted = previous;
  adjusted.shape = next.shape;
  adjusted.shape.halo = previous.shape.halo;
  adjusted.shape.max_brighten = previous.shape.max_brighten;
  adjusted.shape.max_darken = previous.shape.max_darken;
  adjusted.shape.max_color = previous.shape.max_color;
  return adjusted != next;
}

LookPlan PlanLook(const LookConfig& config, nr::Size image, bool look_loads) {
  const bool shape = (look::LookRuns(config.look) && look_loads);
  return {
      .image = (shape ? image : nr::Size{}),
      .shape = shape,
      .flow = (shape && config.look.stabilize == look::StabilizeMode::MOTION),
      .protect = (shape && config.excess_protect && look::HasExcessGain(config.look.shape)),
  };
}

uint64_t FaceSurfaceBytes(nr::Size canvas) {
  constexpr uint64_t RGBA16F_BYTES = 8u;
  return (2u * canvas.Pixels() + 2u * look::MakeAtlas(canvas).size.Pixels()) * RGBA16F_BYTES;
}

nr::Controls FaceTwinControls(const nr::Controls& pass1, float protection) {
  nr::Controls twin = pass1;
  twin.auto_mask = true;
  twin.skin_structure = protection;
  return twin;
}

}  // namespace calibra::sources
