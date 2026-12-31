#pragma once

#include "ui/calibra_widgets.hpp"
#include "ui/overlay.hpp"
#include "ui/settings.hpp"
#include "ui/status_text.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui {
bool DrawHomeConsole(const OverlayView& view, Settings* settings, OverlayState* state);

// Shared 6-tab vertical shell content used identically by desktop standalone and VR 500x500 embedded view.
bool DrawVerticalShellContent(const OverlayView& view, Settings* settings, OverlayState* state, bool is_vr,
                              ImVec2 shell_min, ImVec2 shell_max, float ui_scale,
                              const vertical::VerticalOpacityState& opacity,
                              r24::ComboPopupState* combo_popup, r24::OpticalTooltipQueue* tooltips,
                              bool* out_any_modal_open, float* out_desired_height);

void DrawStartupToast(const Settings& settings, float alpha);

}  // namespace calibra::ui
