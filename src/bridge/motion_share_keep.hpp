#pragma once

#include <cstdint>

namespace calibra::bridge {
inline constexpr uint32_t MOTION_KEEP_PRESENTS = 30u;

class MotionShareKeep {
 public:
  // A recording that came with motion: the run ends.
  void Arrived() { missed_ = 0u; }
  // A recording without motion while the share is held: true once the run is longer than MOTION_KEEP_PRESENTS (the share goes), and the count starts again.
  [[nodiscard]] bool RetireOnMiss() {
    if (++missed_ <= MOTION_KEEP_PRESENTS) return false;
    missed_ = 0u;
    return true;
  }

 private:
  uint32_t missed_ = 0u;  // recordings in a row without motion since the last one with it
};

}  // namespace calibra::bridge
