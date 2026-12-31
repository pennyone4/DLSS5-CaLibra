#ifndef CALIBRA_VK_COMMON_HLSLI
#define CALIBRA_VK_COMMON_HLSLI

#if defined(__spirv__)
#define CALIBRA_IMAGE_FORMAT(format) [[vk::image_format(format)]]
#else
#define CALIBRA_IMAGE_FORMAT(format)
#endif

#ifndef CALIBRA_VK_SOURCE_STORAGE
#define CALIBRA_VK_SOURCE_STORAGE 0
#endif
#ifndef CALIBRA_VK_TARGET_FORMAT
#define CALIBRA_VK_TARGET_FORMAT "rgba16f"
#endif

#endif  // CALIBRA_VK_COMMON_HLSLI
