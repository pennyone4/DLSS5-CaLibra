#pragma once

#include <utility>

#include "addon/reshade_api.hpp"
#include "nr/types.hpp"
#include "text/effect_names.hpp"

namespace calibra::addon {
// The CaLibra technique rendered before the add-on's present event: the technique and, when the motion producer rendered on a target of the same
// size in the same window, CALIBRA_MV's view with the rectangle it wrote. `technique` is 0 when none rendered this frame.
struct RenderedMarker {
  reshade::api::effect_technique technique{};
  reshade::api::resource_view motion{};
  nr::Size extent{};
  [[nodiscard]] bool Rendered() const { return technique.handle != 0u; }
};

struct EarlyMarker {
  bool observing = false;                     // the window is open: BeginObserving at reshade_present, until Take
  reshade::api::effect_technique producer{};  // the provider that rendered in this window, and its target's size
  nr::Size producer_extent{};
  RenderedMarker result{};                    // the marker that rendered in this window

  void BeginObserving() { *this = {.observing = true}; }
  // The window watches a render-technique event of the provider or the marker, on a real target.
  [[nodiscard]] bool Watches(reshade::api::effect_technique technique, reshade::api::effect_technique marker, reshade::api::effect_technique provider,
                             reshade::api::resource_view target) const {
    return observing && technique.handle != 0u && (technique == provider || technique == marker) && target.handle != 0u;
  }
  void ProducerRendered(reshade::api::effect_technique provider, nr::Size extent) {
    producer = provider;
    producer_extent = extent;
  }
  // CALIBRA_MV holds the provider's vectors for this frame only when the provider rendered in this window, on a target of the same, non-empty size.
  [[nodiscard]] bool ProducerMatches(reshade::api::effect_technique provider, nr::Size extent) const {
    return producer.handle != 0u && producer == provider && producer_extent == extent && !extent.Empty();
  }
  void MarkerRendered(reshade::api::effect_technique marker, reshade::api::effect_technique provider, nr::Size extent,
                      reshade::api::resource_view motion, nr::Size motion_size) {
    result = {.technique = marker};
    if (!ProducerMatches(provider, extent) || motion.handle == 0u) return;
    if (extent.width <= motion_size.width && extent.height <= motion_size.height) {
      result.motion = motion;
      result.extent = extent;
    }
  }
  // Take must read CALIBRA_MV's binding again: the marker saw motion, and the provider is still `provider`.
  [[nodiscard]] bool WantsBinding(reshade::api::effect_technique provider) const { return result.motion.handle != 0u && producer == provider; }
  // The window's outcome, consumed (the window closes either way): the marker when it rendered, with its motion while CALIBRA_MV's binding is still
  // `current`, the view it saw; none without a runtime, without a marker technique, or when the marker that rendered is not `marker`.
  RenderedMarker Decide(bool have_runtime, reshade::api::effect_technique marker, reshade::api::effect_technique provider,
                        reshade::api::resource_view current) {
    const EarlyMarker seen = std::exchange(*this, {});
    if (!have_runtime || marker.handle == 0u || seen.result.technique != marker) return {};
    if (seen.WantsBinding(provider) && current == seen.result.motion) return {.technique = marker, .motion = current, .extent = seen.result.extent};
    return {.technique = marker};
  }

  // The adapters. Observe: a render-technique event while the window is open (both add-ons' handlers). Take: the present event's read.
  void Observe(reshade::api::effect_runtime* runtime, reshade::api::effect_technique technique, reshade::api::effect_technique marker,
               reshade::api::effect_technique provider, reshade::api::resource_view target) {
    if (!Watches(technique, marker, provider, target)) return;
    reshade::api::device* const device = runtime->get_device();
    const nr::Size extent = SizeOf(device, target);
    if (technique == provider) {
      ProducerRendered(provider, extent);
      return;
    }
    const reshade::api::resource_view motion = (ProducerMatches(provider, extent) ? CalibraMvBinding(runtime) : reshade::api::resource_view{});
    MarkerRendered(marker, provider, extent, motion, (motion.handle != 0u ? SizeOf(device, motion) : nr::Size{}));
  }
  RenderedMarker Take(reshade::api::effect_runtime* runtime, reshade::api::effect_technique marker, reshade::api::effect_technique provider) {
    const reshade::api::resource_view current =
        (runtime != nullptr && WantsBinding(provider) ? CalibraMvBinding(runtime) : reshade::api::resource_view{});
    return Decide(runtime != nullptr, marker, provider, current);
  }

  static nr::Size SizeOf(reshade::api::device* device, reshade::api::resource_view view) {
    const reshade::api::resource_desc desc = device->get_resource_desc(device->get_resource_from_view(view));
    return {desc.texture.width, desc.texture.height};
  }
  static reshade::api::resource_view CalibraMvBinding(reshade::api::effect_runtime* runtime) {
    reshade::api::resource_view view{}, srgb{};
    runtime->get_texture_binding(runtime->find_texture_variable(calibra::text::CALIBRA_FX_EFFECT, calibra::text::CALIBRA_MOTION_TEXTURE), &view, &srgb);
    return view;
  }
};

}  // namespace calibra::addon
