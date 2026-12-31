#pragma once

#include "gl/functions.hpp"

namespace calibra::gl {
class DefaultFramebufferGuard {
 public:
  explicit DefaultFramebufferGuard(const Functions& gl);
  DefaultFramebufferGuard(const DefaultFramebufferGuard&) = delete;
  DefaultFramebufferGuard& operator=(const DefaultFramebufferGuard&) = delete;
  ~DefaultFramebufferGuard();

 private:
  const Functions& gl_;
  GLint read_binding_ = 0;
  GLint draw_binding_ = 0;
  GLint read_buffer_ = 0;
  GLint draw_buffer_ = 0;
  bool discard_ = false;
};

}  // namespace calibra::gl
