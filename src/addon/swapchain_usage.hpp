#pragma once

namespace calibra::addon {
void RegisterCreateSwapchainEvent(bool desc_has_fullscreen_state);

void NoteD3D9ExRequested();

// A Vulkan swap chain went through the handler since the process started.
[[nodiscard]] bool CreateSwapchainEventSeen();

}  // namespace calibra::addon
