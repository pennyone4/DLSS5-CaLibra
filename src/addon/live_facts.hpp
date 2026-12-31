#pragma once

#include <optional>

#include "ipc/protocol.hpp"
#include "ui/settings.hpp"
#include "ui/status_text.hpp"
#if defined(_WIN64)
#include "addon/device_context.hpp"
#include "ngx_hooks/feature_registry.hpp"
#endif

namespace calibra::addon {
// The stored preference, read and never written. `explicit_dlss`: a Vulkan device, where Auto stays at Present (ui::SourcePickOf).
void FillPreference(ui::SetupFacts* facts, const ui::Settings& settings, bool explicit_dlss);

#if defined(_WIN64)
// Once observed, the game's evaluated feature wins; registry ranking is only the pre-evaluate fallback.
[[nodiscard]] bool SetupRayReconstruction(const ngx_hooks::FeatureRegistry& registry, const void* device, nr::Size swapchain,
                                           ngx_hooks::NgxApi api, std::optional<NVSDK_NGX_Feature> observed);
#endif

// What runs: the decided placement (none for NONE), the latest recording's motion provider only while `working` (the card says NR works), the gaps, the
// applied resolution and the sizes, from a context's status (64-bit add-on) or the helper's (the 32-bit add-on, and Direct3D 9 in the 64-bit one).
#if defined(_WIN64)
void FillRunning(ui::SetupFacts* facts, const ContextStatus& status, bool working);
#endif
void FillRunning(ui::SetupFacts* facts, const ipc::Status& status, bool working);

}  // namespace calibra::addon
