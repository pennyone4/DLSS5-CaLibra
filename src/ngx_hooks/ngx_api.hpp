#pragma once

#include <cstdint>

namespace calibra::ngx_hooks {
enum class NgxApi : uint8_t {
  D3D12,
  VULKAN,
  D3D11,
};

}  // namespace calibra::ngx_hooks
