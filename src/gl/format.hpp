#pragma once

#include <dxgiformat.h>

#include <string>

#include "gl/functions.hpp"
#include "gl/game_host.hpp"

namespace calibra::gl {
DXGI_FORMAT SharedFormatOf(DXGI_FORMAT reported);

GLenum InternalFormatOf(DXGI_FORMAT shared);

[[nodiscard]] std::string BackBufferProblem(const ImageInfo& frame, bool at_present);

}  // namespace calibra::gl
