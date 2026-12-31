#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>

#include "addon/reshade_api.hpp"
#include "gl/functions.hpp"
#include "gl/game_host.hpp"

namespace calibra::addon {
// ReShade's description of an OpenGL image as the ReShade-free side wants it (api::format is DXGI-numbered; the handle is ReShade's own). A null resource is an
// empty description.
[[nodiscard]] gl::ImageInfo GlImageInfo(reshade::api::device* device, reshade::api::resource resource);

// Requires the GL context to be current. GL_VENDOR must identify NVIDIA or the error uses NVIDIA_GPU_REQUIRED_LINE.
// Read GL_DEVICE_LUID_EXT when available, otherwise DXGI's NVIDIA adapter as in VulkanAdapterLuid. Return false with `error` set if no LUID is found.
[[nodiscard]] bool GlAdapterLuid(const gl::Functions& gl, LUID* luid, std::string* error);

enum class RuntimeContext {
  NONE,
  CURRENT,  // both are the same queue, and wglGetCurrentContext() is that queue's HGLRC
  OTHER,
};
[[nodiscard]] RuntimeContext CheckRuntimeContext(reshade::api::command_queue* queue, reshade::api::command_queue* present_queue);

class ReshadeGlHost final : public gl::GameHost {
 public:
  ReshadeGlHost(const gl::Functions& gl, reshade::api::command_queue* queue, reshade::api::command_queue* present_queue = nullptr);

  [[nodiscard]] bool Valid() const override { return context_ == RuntimeContext::CURRENT; }
  [[nodiscard]] bool WrongContext() const override { return context_ == RuntimeContext::OTHER; }
  void Copy(const gl::ImageInfo& source, const gl::ImageInfo& destination) override;
  void TextureDeleted(GLuint name) override;

 private:
  const gl::Functions& gl_;
  reshade::api::command_queue* queue_;
  reshade::api::command_list* list_;
  RuntimeContext context_;
};

}  // namespace calibra::addon
