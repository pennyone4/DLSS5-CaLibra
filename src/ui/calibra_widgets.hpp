#pragma once

// CaLibra R24 pure-vector Dear ImGui 1.92.5 (19250) widget library for ReShade 6.8+.
// All ImGui calls route through ReShade's imgui_function_table_19250 (addon/reshade_api.hpp).

#include <cmath>
#include <memory>
#include <mutex>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "addon/reshade_api.hpp"
#include "ui/calibra_theme.hpp"
#include "ui/overlay.hpp"
#include "ui/vertical_controls.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui::r24 {
[[nodiscard]] DockBackdropMeshKey MakeDockBackdropMeshKey(const ImDrawList* dl, ImVec2 min, ImVec2 max,
    float radius, const Palette& palette, float line_width, float ring_width,
    float shadow_strength, bool deep_shadow);

void ReplayOrCaptureDockBackdropMesh(ImDrawList* dl, const DockBackdropMeshKey& key,
                                     const void* motif, void (*draw_motif)(const void*));

template <typename Build>
void ReplayOrCaptureDockBackdropMesh(ImDrawList* dl, const DockBackdropMeshKey& key, const Build& build) {
  ReplayOrCaptureDockBackdropMesh(dl, key, &build,
      [](const void* builder) { (*static_cast<const Build*>(builder))(); });
}

// Returns the current thread's active RAII StyleScope nesting depth (must be 0 outside CaLibra scopes).
[[nodiscard]] int StyleScopeDepth() noexcept;

// Returns the active UI scale factor inside the current StyleScope (1.0 at reference 1440x810).
[[nodiscard]] float CurrentUiScale() noexcept;
[[nodiscard]] VisualStyle CurrentVisualStyle() noexcept;
[[nodiscard]] const Palette& CurrentPalette() noexcept;

// Snaps coordinates to integer screen pixels so fonts and vector borders never blur.
[[nodiscard]] inline ImVec2 SnapPos(ImVec2 p) noexcept {
  return {std::round(p.x), std::round(p.y)};
}
[[nodiscard]] inline ImVec2 SnapPos(float x, float y) noexcept {
  return {std::round(x), std::round(y)};
}

// Returns true if any Ring, TopMiniRing, or SilkTrack is actively being dragged this frame.
[[nodiscard]] bool AnyContinuousDragActive() noexcept;

// Returns true if a tray scrollbar thumb/track is actively being dragged this frame.
[[nodiscard]] bool IsScrollbarDragging() noexcept;

// Per-frame widget interaction lifecycle: clears departed/unfocused inline-edit, drag, and scrollbar ownership.
void ClearActiveWidgetInteractions() noexcept;
void BeginWidgetInteractionFrame(uint64_t widget_reset_epoch) noexcept;
void EndWidgetInteractionFrame(const vertical::FrameFocusContext& focus_ctx, OverlayState* state) noexcept;

// Emits pre-built zero-overlap analytic triangles directly into an ImDrawList.
void EmitColoredTriangles(ImDrawList* dl, std::span<const vertical::ColoredTri2f> tris);
void RecordFadedCircleHole(ImVec2 center, float radius);
void RecordFadedRoundedHole(ImVec2 min, ImVec2 max, float rounding);
[[nodiscard]] bool ParentTrayIsFadedGroup(float* out_group_alpha = nullptr,
                                          Rgba* out_card_top = nullptr,
                                          Rgba* out_card_bot = nullptr) noexcept;

// Returns available content width inside the active BeginTray (reserves 22*s right margin when scrollable).
[[nodiscard]] float TrayContentAvailX() noexcept;

// RAII style isolation scope: pushes CaLibra R24 vars/colors and pops them symmetrically on exit.
// Never mutates ImGui::GetStyle() globally.
class StyleScope {
 public:
  explicit StyleScope(float window_rounding = HOME_CONSOLE_ROUNDING, float ui_scale = 1.f,
                      const Palette* palette = nullptr, VisualStyle visual_style = VisualStyle::ClassicR24);
  ~StyleScope();
  StyleScope(const StyleScope&) = delete;
  StyleScope& operator=(const StyleScope&) = delete;

 private:
  int var_count_ = 0;
  int color_count_ = 0;
  float prev_ui_scale_ = 1.f;
  VisualStyle prev_visual_style_ = VisualStyle::ClassicR24;
  const Palette* prev_palette_ = nullptr;
};

// RAII font-size scope using ImGui 1.92.5 unscaled FontSizeBase (never GetFontSize(), avoiding double DPI scaling).
class FontScope {
 public:
  explicit FontScope(float px = 13.f);
  ~FontScope();
  FontScope(const FontScope&) = delete;
  FontScope& operator=(const FontScope&) = delete;
};

// High-subdivision rounded rectangle primitives (eliminates polygonal corner faceting at 2x-3x HiDPI scales).
void AddSmoothRectFilled(ImDrawList* draw_list, ImVec2 min, ImVec2 max, ImU32 col, float rounding, int corner_segs = 12);
void AddSmoothRect(ImDrawList* draw_list, ImVec2 min, ImVec2 max, ImU32 col, float rounding,
                   int corner_segs = 12, float thickness = 1.f);

// Draws a restrained, zero-overdraw, single-mesh directional Gaussian floating shadow + 1px optical rim
// strictly outside [min, max] (never darkens translucent chassis interior; clips cleanly to [0, display]).
void DrawChassisShadow(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                       float shadow_strength = 1.f, int corner_segs = 20);

// Draws the R24 chassis: unified outer optical rim + subtle floating shadow + translucent fill + 1px top specular.
void DrawChassis(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding = HOME_CONSOLE_ROUNDING,
                 Rgba bg_override = COL_CHASSIS_BG, float shadow_strength = 1.f, bool deep_shadow = false);
void DrawChassisOutlineOnly(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                            float shadow_strength = 1.f, bool deep_shadow = false);

void AddAnalyticRoundedRectFilledGrad(ImDrawList* dl, ImVec2 min, ImVec2 max, Rgba top, Rgba bottom,
                                      float rounding, float angle_deg = 142.f, float fringe = 0.f);
enum class NeumoRelief { Control, Card, Floating, DeepFloating };
void DrawNeumoRaised(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, Rgba top, Rgba bottom,
                     const Palette& palette, float shadow_scale = 1.f,
                     NeumoRelief relief = NeumoRelief::Control);
void DrawTrayField(ImDrawList* dl, ImVec2 min, ImVec2 max, float radius, const Palette& palette,
                   bool recessed, bool hovered = false);
void DrawNeumoRecessed(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, Rgba top, Rgba bottom,
                       const Palette& palette, float depth_scale = 1.f);
void DrawNeumoRaisedOutlineOnly(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding,
                                const Palette& palette, float shadow_scale = 1.f,
                                NeumoRelief relief = NeumoRelief::Control);
void DrawNeumoRecessedOutlineOnly(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding,
                                  const Palette& palette, float depth_scale = 1.f);
void DrawAnalyticCircleFilledGrad(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                                  const Rgba* middle = nullptr, float max_fringe = 0.f);
void DrawNeumoCircleRaised(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                           const Palette& palette, const Rgba* middle = nullptr);
void DrawNeumoCircleRecessed(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                             const Palette& palette, const Rgba* middle = nullptr);

struct OpticalTooltipRequest {
  uint64_t anchor_id = 0u;
  std::string line1;
  std::string line2;
  bool line2_warning = false;
  bool immediate_warning = false;
  ImVec2 anchor_min{};
  ImVec2 anchor_max{};
  DockMode dock = DockMode::HomeTopRim;
  ImVec2 surface_min{};
  ImVec2 surface_max{};
  float popup_top_y = 1e9f;
};

[[nodiscard]] ImVec2 ComputeOpticalTooltipPos(ImVec2 box_size, ImVec2 display_size,
                                              const OpticalTooltipRequest& req, float ui_scale = 1.f) noexcept;

class OpticalTooltipQueue {
 public:
  void Push(OpticalTooltipRequest request);
  void Clear() noexcept;
  [[nodiscard]] bool HasPending() const noexcept { return pending_; }
  void Flush(const Palette& palette, TooltipDwellTracker* dwell = nullptr, bool suppress = false, float dt_sec = 0.f);

 private:
  bool pending_ = false;
  OpticalTooltipRequest current_{};
};

struct WidgetResult {
  bool changed = false;
  bool active_hold = false;
  bool hovered = false;
  bool hovered_interactive = false;
  bool reset = false;
  bool reset_hovered = false;
  ImVec2 rect_min{};
  ImVec2 rect_max{};
  ImVec2 reset_min{};
  ImVec2 reset_max{};
};

struct RingSpec {
  const char* id = nullptr;
  const char* label = nullptr;
  float min_val = 0.f;
  float slider_max = 100.f;
  float manual_max = 100.f;
  float default_val = 100.f;
  float diameter = 96.f;
  float thickness = 7.5f;
  int decimals = 0;
  const char* unit = "";
  bool disabled = false;
};

// Draws a 270-degree luminous graded ring using a single feathered triangle strip (PrimReserve/PrimWriteVtx/Idx).
[[nodiscard]] WidgetResult LuminousRing(const RingSpec& spec, float* value, const Palette& palette);

// Compact 23.2px (r=11.6) ring inside a 34px socket for the top floating island.
[[nodiscard]] WidgetResult TopMiniRing(const char* id, float* value, float min_val, float slider_max, float default_val,
                                        const Palette& palette, float socket_size = 34.f, float ring_diameter = 23.2f);

struct SilkTrackSpec {
  const char* id = nullptr;
  const char* label = nullptr;  // nullptr omits label & value columns or uses compact inline layout
  float min_val = 0.f;
  float slider_max = 100.f;
  float manual_max = 100.f;
  float default_val = 100.f;
  float zero_anchor = 0.f;
  float anchor_ratio = 0.5f;
  bool bidirectional = false;
  bool special_zero_snap = false;
  bool always_clamp = false;
  bool wide_value = false;
  bool disabled = false;
  bool show_row_reset = false;
  bool is_modified = false;
  int decimals = 0;
  const char* unit = "";
  const char* special_zero_label = "自动";
  float label_width = 94.f;
  float row_height = HOME_ROW_HEIGHT;
  float width = 0.f;        // 0 = GetContentRegionAvail().x
  float value_width = 0.f;  // 0 = wide_value ? 76.f : 58.f
  float gap = 0.f;
  float groove_margin = -1.f;  // <0 uses default 7*s in NeumoDark
};

// Returns true when an inline numeric editor (LuminousRing / SilkTrack double-click or Ctrl+click) is currently open.
[[nodiscard]] bool IsInlineEditActive() noexcept;

// 8px knobless silk-light vernier track. Never captures mouse wheel (leaves wheel to parent BeginTray).
[[nodiscard]] WidgetResult SilkTrack(const SilkTrackSpec& spec, float* value, const Palette& palette);

void DrawCaLibraBrandEmblem(ImDrawList* dl, ImVec2 center, float size, Rgba color);
void DrawIslandButton(ImDrawList* dl, ImVec2 center, float radius, bool recessed, bool hovered, const Palette& pal);
void DrawSplitEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawDockEmblem(ImDrawList* dl, ImVec2 center, float s, bool collapsed, ImU32 color);
void DrawSwapSideEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawPinEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawCloseEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawResetArcIcon(ImDrawList* dl, ImVec2 center, float size, Rgba color);
void DrawChevronIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color, bool up);
void DrawPencilIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawTrashIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color);
void DrawNavTabIcon(ImDrawList* dl, size_t tab_idx, ImVec2 center, float ui_scale, Rgba color);
void DrawReshadeChassis(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, const Palette& pal);
void DrawVerticalChassis(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, const Palette& pal,
                         float bg_alpha_top = 0.82f, float bg_alpha_bot = 0.84f,
                         float geo_alpha = 1.f, float shadow_strength = 0.42f, bool draw_outer_shadow = true);

struct TraySpec {
  const char* id = nullptr;
  ImVec2 size{0.f, HOME_TRAY_HEIGHT};
  float rounding = HOME_TRAY_ROUNDING;
  float pad_x = HOME_TRAY_PAD_X;
  float pad_y = HOME_TRAY_PAD_Y;
  float pad_top = -1.f;
  float pad_bot = -1.f;
  bool draw_bg = true;
  bool expect_scrollbar = false;
  bool auto_height = false;
  float scrollbar_right_extra = -1.f;
  float scrollbar_width = -1.f;
  float scrollbar_right_inset = -1.f;
  float scrollbar_inset_top = -1.f;
  float scrollbar_inset_bot = -1.f;
  float bg_alpha_top = 1.f;
  float bg_alpha_bot = 1.f;
  float shadow_scale = 1.f;
  float scrollbar_alpha = 1.f;
  Rgba bg_color = COL_TRAY_BG;
  bool alert_accent = false;
  bool recessed = false;
};

// Opens a BeginChild tray with NoScrollbar; EndTray renders the R24 inset 5px dark-track + neutral-grey thumb when scrollable.
bool BeginTray(const TraySpec& spec);
void EndTray(bool child_visible = true, const TraySpec& spec = {});

struct SegmentedResult {
  int clicked = -1;
  int hovered = -1;
  bool hovered_interactive = false;
  ImVec2 hovered_min{};
  ImVec2 hovered_max{};
  ImVec2 rect_min{};
  ImVec2 rect_max{};
};

// 2px concentric inset segmented capsule with independent per-option hover reporting.
[[nodiscard]] SegmentedResult SegmentedCapsule(const char* id, std::span<const std::string_view> options, int selected,
                                               const Palette& palette, float width = 258.f, bool disabled = false,
                                               std::span<const std::string_view> disable_reasons = {},
                                               std::span<const size_t> display_order = {});

struct ComboPopupState {
  bool open = false;
  bool just_opened = false;
  bool open_upward = true;
  bool owner_seen_this_frame = false;
  uint32_t owner_id = 0u;
  ImVec2 anchor_min{};
  ImVec2 anchor_max{};
  int selected = 0;
  int pending_choice = -1;
  uint32_t pending_owner_id = 0u;
  std::vector<std::string> options;
  std::vector<std::string> disable_reasons;
  std::vector<std::string> tip_line1;
  std::vector<std::string> tip_line2;
  float popup_top_y = 1e9f;
};

struct ComboResult {
  bool changed = false;
  bool hovered = false;
  bool hovered_interactive = false;
  int selected_index = 0;
  ImVec2 rect_min{};
  ImVec2 rect_max{};
};

// Trigger capsule for root-level combo popups (bypasses 195px BeginChild clipping rect).
[[nodiscard]] ComboResult ComboCapsule(const char* id, std::span<const std::string_view> options, int selected,
                                       ComboPopupState* popup, const Palette& palette, float width = 258.f,
                                       bool disabled = false, std::string_view button_override = {},
                                       bool open_upward = true,
                                       std::span<const std::string_view> disable_reasons = {},
                                       std::span<const std::string_view> tip_line1 = {},
                                       std::span<const std::string_view> tip_line2 = {},
                                       std::string (*localize_reason)(std::string_view) = nullptr);

// Pure geometry computation for root-level combo popup placement (auto-flips upward near viewport bottom).
[[nodiscard]] ImVec2 ComputeComboPopupPos(ImVec2 anchor_min, ImVec2 anchor_max, ImVec2 pop_size,
                                          ImVec2 display_size, bool open_upward, float ui_scale = 1.f) noexcept;

// Renders the active combo popup at root window scope and queues per-option tooltips.
bool DrawActiveComboPopup(ComboPopupState* popup, const Palette& palette, OpticalTooltipQueue* tooltips = nullptr,
                          DockMode tip_dock = DockMode::HomeTopRim, ImVec2 surface_min = {}, ImVec2 surface_max = {},
                          bool is_vr = false);

// 38x21 pill toggle switch with right-click reset to default_value.
[[nodiscard]] WidgetResult SwitchPill(const char* id, bool* value, bool default_value, const Palette& palette, bool disabled = false);

struct PaletteDotsResult {
  bool changed = false;
  int selected = 0;
  int hovered = -1;
  ImVec2 hovered_min{};
  ImVec2 hovered_max{};
};

// 14->28x14 glazed palette swatch strip for the 5 R24 themes.
[[nodiscard]] PaletteDotsResult PaletteDots(const char* id, uint32_t* selected_palette);

[[nodiscard]] std::string FormatVirtualKeyName(uint32_t vk);

struct HotkeyPillResult {
  bool changed = false;
  bool hovered = false;
  ImVec2 rect_min{};
  ImVec2 rect_max{};
};

// Interactive hotkey recorder capsule supporting Esc cancel (preserves old key) and right-click clear/reset.
[[nodiscard]] HotkeyPillResult HotkeyPill(const char* id, std::string_view target_key, uint32_t* vk, uint32_t default_vk,
                                          bool clearable, OverlayState* state, uint32_t last_key_pressed,
                                          const Palette& palette, float min_width = 132.f);

enum class CapsuleIcon : uint8_t { None = 0u, Reset = 1u, Split = 2u, Dock = 3u };

struct CapsuleButtonSpec {
  const char* id = nullptr;
  const char* label = nullptr;
  float width = 0.f;   // 0 = auto-fit from label + pad_x*2
  float height = 30.f;
  float rounding = 9.f;
  float font_px = 12.f;
  float pad_x = 13.f;
  bool active = false;
  bool soft_active = false;
  bool disabled = false;
  bool subtle_bg = false;
  bool reset_icon = false;
  bool primary_cta = false;
  float icon_gap = -1.f;
  CapsuleIcon icon = CapsuleIcon::None;
};

// Pure-vector R24 capsule action/toggle button.
[[nodiscard]] WidgetResult CapsuleButton(const CapsuleButtonSpec& spec, const Palette& palette);

// Draws the full-screen split-screen wipe divider, 38px drag grip, and left/right tags when state->split_compare is true.
void DrawSplitScreenOverlay(OverlayState* state, const Palette& palette, bool interactive,
                            OpticalTooltipQueue* tooltips = nullptr);

void DrawPersonPickOverlay(OverlayState* state, const Palette& palette, ImVec2 panel_min, ImVec2 panel_max,
                           bool popup_or_modal_open, sources::PersonDepthState depth, bool ray_reconstruction);

}  // namespace calibra::ui::r24
