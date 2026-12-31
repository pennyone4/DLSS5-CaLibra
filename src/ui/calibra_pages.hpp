#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "ui/calibra_widgets.hpp"
#include "ui/overlay.hpp"
#include "ui/vertical_controls.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui::pages {
enum class SurfaceMode : uint8_t {
  HomeHorizontal = 0u,
  ReshadeVertical = 1u,
  StandaloneVertical = 2u,
  VrVertical = 3u,
};

struct PageRenderContext {
  SurfaceMode surface = SurfaceMode::StandaloneVertical;
  const OverlayView& view;
  Settings* settings = nullptr;
  OverlayState* state = nullptr;
  r24::ComboPopupState* combo_popup = nullptr;
  r24::OpticalTooltipQueue* tooltips = nullptr;
  r24::DockMode tip_dock = r24::DockMode::ReshadeSideRim;
  ImVec2 surface_min{};
  ImVec2 surface_max{};
  bool suppress_tooltips = false;
  vertical::VerticalOpacityState opacity{};
};

// Translates backend/runtime English status or disable reasons into pure Simplified Chinese.
[[nodiscard]] std::string LocalizeReasonZh(std::string_view reason);

// Translates a view.card / status summary into concise Simplified Chinese for the Top Island & diagnostics.
[[nodiscard]] std::string FormatStageZh(SourcePick stage, bool before_framegen = false);

struct AlertSummary {
  bool present = false;
  std::string kind;
  std::string text;
  std::string primary_label;
  std::string secondary_label;
  bool can_clear_locks = false;
  bool can_retry = false;
  bool is_before_fg_conflict = false;
  uint64_t signature = 0u;
};

[[nodiscard]] std::string LocalizeSafetyFeatureZh(std::string_view feature);
[[nodiscard]] AlertSummary EvaluateActiveAlert(const OverlayView& view, const Settings& settings);
bool ApplyAlertPrimaryAction(const AlertSummary& alert, const OverlayView& view, Settings* settings, OverlayState* state);
bool ApplyAlertSecondaryAction(const AlertSummary& alert, Settings* settings);

// Completes a pending "EnableKey" hotkey capture when Tab 6 HotkeyPill is not active this frame.
bool HandleEnableKeyCapture(const OverlayView& view, Settings* settings, OverlayState* state, bool widget_hovered);

// Thread-safe per-OverlayState combo popup persistence across Present threads (never held across ImGui calls).
[[nodiscard]] r24::ComboPopupState TakeOrResetComboPopup(const OverlayState* owner, bool clear_now);
void StoreComboPopup(const OverlayState* owner, r24::ComboPopupState popup);
void ClearComboPopupIfOwner(const OverlayState* owner);

// Returns true when any setting belonging to `tab_index` (or active pass in tab 0) differs from `baseline`.
[[nodiscard]] bool IsTabDirty(uint32_t tab_index, const Settings& settings, uint32_t active_pass,
                              const Settings& baseline = DefaultSettings(), bool legacy_runtime = false);

// Resets settings owned by `tab_index` (or active pass in tab 0) to DefaultSettings, whatever preset is selected.
bool ResetTabToDefaults(uint32_t tab_index, const OverlayView& view, Settings* settings, OverlayState* state);

// Renders right-aligned header controls (Enable switches, Layer 1..10 strip, Reset button) for the active tab.
// Returns true if any setting changed.
bool DrawTabHeaderControls(uint32_t tab_index, const PageRenderContext& ctx, float right_edge_x, float row_y);

// Renders the 7-domain body content inside the Home console body region (or ReShade 520 trays).
// Returns true if any setting changed.
bool DrawTabBody(uint32_t tab_index, const PageRenderContext& ctx, ImVec2 body_size);

bool DrawPresetMinePopup(const PageRenderContext& ctx, bool is_vr);

// Draws centered R24 DrawChassis confirmation modals for PresentWithFrameGen, AllowCrossQueuePasses, RestoreAllDefaults, and presets.
void DrawConfirmationModals(const PageRenderContext& ctx, bool* settings_changed, bool* any_modal_open);

// Returns true if any ImGui text input widget inside pages is currently active (for Esc arbitration).
[[nodiscard]] bool IsPageTextInputActive() noexcept;

}  // namespace calibra::ui::pages
