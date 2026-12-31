#pragma once

#include <cstdint>

namespace calibra::sources {
enum class MotionSource : uint8_t {
  NONE,          // the all-zero texture
  DIRECT,        // the game's own DLSS motion vectors, bound in place (After DLSS, Before upscaling)
  PRESENT_COPY,  // the copy, made at a DLSS evaluate for this present (Source = Present)
  LAUNCHPAD,     // CALIBRA_MV from CaLibra.fx, bound on the Present path
};

}  // namespace calibra::sources
