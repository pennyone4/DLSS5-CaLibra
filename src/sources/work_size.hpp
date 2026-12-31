#pragma once

#include <chrono>
#include <optional>

#include "nr/types.hpp"

namespace calibra::sources {
// The Resolution presets' scale of the output size.
inline constexpr double QUALITY_SCALE = 2.0 / 3.0;
inline constexpr double BALANCED_SCALE = 0.58;
inline constexpr double PERFORMANCE_SCALE = 0.5;

[[nodiscard]] nr::Size WorkSize(double target_width, double target_height, nr::Size output);
// The floor-sized canvas an image below the floor is padded into, landscape or
// portrait; `image` itself when it meets the floor.
[[nodiscard]] nr::Size CanvasSize(nr::Size image);

inline constexpr uint32_t LATER_LAYER_TIER_FULL = 0u;
inline constexpr uint32_t LATER_LAYER_TIER_50 = 1u;
inline constexpr uint32_t LATER_LAYER_TIER_75 = 2u;
[[nodiscard]] nr::Size LaterLayerSize(nr::Size canvas, uint32_t tier);
[[nodiscard]] constexpr bool IsTestedLaterLayerCanvas(nr::Size canvas) noexcept {
  return canvas.width == 1914u && canvas.height == 1196u;
}
[[nodiscard]] constexpr uint32_t NextLaterLayerTier(uint32_t tier) noexcept {
  return (tier < LATER_LAYER_TIER_75 ? tier + 1u : LATER_LAYER_TIER_FULL);
}
[[nodiscard]] constexpr bool ShouldCycleLaterLayerTier(uint32_t tier_key, uint32_t enable_key, bool key_pressed,
                                                       bool capturing_key, bool primary_runtime) noexcept {
  return primary_runtime && !capturing_key && tier_key != 0u && tier_key != enable_key && key_pressed;
}

class WorkSizeSettle {
 public:
  nr::Size Update(nr::Size target, std::chrono::steady_clock::time_point now, bool held);
  void Reset();

 private:
  nr::Size applied_;
  nr::Size last_target_;
  std::chrono::steady_clock::time_point target_since_;
  std::optional<std::chrono::steady_clock::time_point> differing_since_;
  bool was_held_ = false;
};

}  // namespace calibra::sources
