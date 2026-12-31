#pragma once

#include <vulkan/vulkan.h>

#include <dxgiformat.h>

namespace calibra::vk {
[[nodiscard]] VkFormat VkFormatOf(DXGI_FORMAT format);

[[nodiscard]] DXGI_FORMAT SharedFormatOf(DXGI_FORMAT format);

}  // namespace calibra::vk
