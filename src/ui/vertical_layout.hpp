#pragma once

#include <algorithm>
#include <type_traits>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "ui/calibra_theme.hpp"
#include "ui/settings.hpp"

namespace calibra::ui::vertical {
inline constexpr float PANEL_WIDTH = 468.f;
inline constexpr float SIDE_MARGIN = 8.f;
inline constexpr float TOP_MARGIN = 10.f;
inline constexpr float BOTTOM_MARGIN = 10.f;
inline constexpr float SHELL_ROUNDING = 20.f;
inline constexpr float VR_SHELL_ROUNDING = 16.f;
inline constexpr float CONTENT_PAD_X = 16.f;
inline constexpr float CARD_WIDTH = PANEL_WIDTH - CONTENT_PAD_X * 2.f;  // 436px
inline constexpr float CARD_ROUNDING = 16.f;
inline constexpr float COMPACT_CARD_ROUNDING = 14.f;

inline constexpr float HEAD_PAD_TOP = 12.f;
inline constexpr float HEAD_PAD_BOT = 10.f;
inline constexpr float HEAD_GAP = 10.f;
inline constexpr float BODY_PAD_TOP = 6.f;
inline constexpr float BODY_PAD_BOT = 14.f;
inline constexpr float BODY_GAP = 12.f;
inline constexpr float EYEBROW_FONT_PX = 13.f;
inline constexpr float EYEBROW_PAD_LEFT = 6.f;
inline constexpr float EYEBROW_MARGIN_BOT = -5.f;

inline constexpr float SCROLLBAR_WIDTH = 4.f;
inline constexpr float SCROLLBAR_RIGHT_INSET = 5.f;
inline constexpr float SCROLLBAR_INSET_TOP = 8.f;
inline constexpr float SCROLLBAR_INSET_BOT = 14.f;

inline constexpr float LABEL_WIDTH = 96.f;
inline constexpr float CAP_WIDTH = 244.f;
inline constexpr float VR_CAP_WIDTH = 236.f;
inline constexpr float VAL_WIDTH = 64.f;
inline constexpr float WIDE_VAL_WIDTH = 78.f;

inline constexpr float SLIDER_TRACK_HEIGHT = 8.f;
inline constexpr float SLIDER_THUMB_DIAMETER = 16.f;
inline constexpr float SLIDER_HIT_HEIGHT = 30.f;
inline constexpr float ROW_HEIGHT = 31.f;
inline constexpr float ROW_GAP = 12.f;

inline constexpr float ROW_RESET_SIZE = 22.f;
inline constexpr float ROW_RESET_ROUNDING = 7.f;
inline constexpr float ROW_RESET_GAP = 5.f;
inline constexpr float ROW_RESET_ICON_SIZE = 13.5f;

inline constexpr float CHASSIS_SHADOW_NORMAL = 0.42f;
inline constexpr float CHASSIS_SHADOW_FADED = 0.16f;

// Top-anchored SVG backdrop geometry: viewBox="0 0 488 760" rendered at 507x790 centered horizontally, top=0.
inline constexpr float BACKDROP_VIEW_W = 488.f;
inline constexpr float BACKDROP_VIEW_H = 760.f;
inline constexpr float BACKDROP_RENDER_W = 507.f;
inline constexpr float BACKDROP_RENDER_H = 790.f;
inline constexpr float BACKDROP_CIRCLE_Y = 126.f;
inline constexpr float BACKDROP_CIRCLE_L_X = 174.f;
inline constexpr float BACKDROP_CIRCLE_R_X = 314.f;
inline constexpr float BACKDROP_CIRCLE_RADIUS = 70.f;
inline constexpr float BACKDROP_AXIS_X0 = 78.f;
inline constexpr float BACKDROP_AXIS_X1 = 410.f;
inline constexpr float BACKDROP_TICK_X = 244.f;
inline constexpr float BACKDROP_TICK_Y0 = 121.f;
inline constexpr float BACKDROP_TICK_Y1 = 131.f;

struct Rect2f {
  float min_x = 0.f;
  float min_y = 0.f;
  float max_x = 0.f;
  float max_y = 0.f;

  [[nodiscard]] constexpr float Width() const noexcept { return std::max(0.f, max_x - min_x); }
  [[nodiscard]] constexpr float Height() const noexcept { return std::max(0.f, max_y - min_y); }
  [[nodiscard]] constexpr bool Empty() const noexcept { return max_x <= min_x || max_y <= min_y; }
};

// Proportional scale factor anchored to 1440x810 with 1/40 quantization, fitted to the 468px vertical panel width.
// Produces exact 0.90 at 1280x720, 1.00 at 1440x810 / 1440x900 / 1920x810, 1.325 at 1920x1080, 1.775 at 2560x1440, 2.675 at 3840x2160.
[[nodiscard]] inline float ComputeVerticalUiScale(float display_w, float display_h) noexcept {
  if (!(display_w > 0.f) || !(display_h > 0.f) || !std::isfinite(display_w) || !std::isfinite(display_h)) {
    return 1.f;
  }
  const float max_fit_w = (display_w - SIDE_MARGIN * 2.f) / PANEL_WIDTH;
  const float raw = std::min(display_w / 1440.f, display_h / 810.f);
  const float clamped = std::clamp(std::min(raw, max_fit_w), 0.65f, 3.0f);
  return std::round(clamped * 40.f) / 40.f;
}

// VR 500x500 (or embedded ReShade content area) scale factor: fits 468px logical width inside actual GetContentRegionAvail().x
// so horizontal overflow never occurs while honoring ReShade's host font scale ceiling.
[[nodiscard]] inline float ComputeVrVerticalUiScale(float avail_w, float avail_h,
                                                    float host_font_scale_product = 1.f) noexcept {
  const float safe_host = std::isfinite(host_font_scale_product) ? std::clamp(host_font_scale_product, 0.75f, 3.0f) : 1.f;
  if (!(avail_w > 0.f) || !std::isfinite(avail_w)) return std::round(safe_host * 40.f) / 40.f;
  const float fit_w = avail_w / PANEL_WIDTH;
  float fit = std::min(safe_host, fit_w);
  if (avail_h > 0.f && std::isfinite(avail_h) && avail_h < 320.f) {
    fit = std::min(fit, avail_h / 320.f);
  }
  const float clamped = std::clamp(fit, 0.65f, 3.0f);
  return std::round(clamped * 40.f) / 40.f;
}

struct VerticalPanelRect {
  float x = 0.f;
  float y = 0.f;
  float width = 0.f;
  float height = 0.f;
  float max_height = 0.f;
  float content_pad_x = 0.f;
  float card_width = 0.f;
  float scrollbar_x = 0.f;
  float scrollbar_w = 0.f;
};

[[nodiscard]] inline VerticalPanelRect ComputeVerticalPanelRect(float display_w, float display_h,
                                                                uint32_t panel_side, float desired_content_h,
                                                                float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float side_m = std::round(SIDE_MARGIN * s);
  const float top_m = std::round(TOP_MARGIN * s);
  const float bot_m = std::round(BOTTOM_MARGIN * s);
  const float max_w = std::max(1.f, display_w - side_m * 2.f);
  const float width = std::min(std::round(PANEL_WIDTH * s), std::floor(max_w));
  const float max_h = std::max(std::round(180.f * s), std::floor(display_h - top_m - bot_m));
  const float min_h = std::min(max_h, std::round(180.f * s));
  const float safe_desired = (std::isfinite(desired_content_h) && desired_content_h > 0.f) ? desired_content_h : max_h;
  const float height = std::clamp(std::ceil(safe_desired), min_h, max_h);
  const float x = (panel_side == PANEL_SIDE_LEFT)
      ? side_m
      : std::max(side_m, std::round(display_w - width - side_m));
  const float pad_x = std::round(CONTENT_PAD_X * s);
  const float card_w = std::max(1.f, width - pad_x * 2.f);
  const float sb_w = std::max(2.f, std::round(SCROLLBAR_WIDTH * s));
  const float sb_right = std::round(SCROLLBAR_RIGHT_INSET * s);
  return {
      .x = x,
      .y = top_m,
      .width = width,
      .height = height,
      .max_height = max_h,
      .content_pad_x = pad_x,
      .card_width = card_w,
      .scrollbar_x = x + width - sb_right - sb_w,
      .scrollbar_w = sb_w,
  };
}

// Top-anchored double-circle backdrop geometry in screen coordinates (independent of panel height).
struct VerticalBackdropAnchors {
  float svg_origin_x = 0.f;
  float svg_origin_y = 0.f;
  float scale_x = 1.f;
  float scale_y = 1.f;
  float left_circle_cx = 0.f;
  float right_circle_cx = 0.f;
  float circle_cy = 0.f;
  float circle_rx = 0.f;
  float circle_ry = 0.f;
  float axis_x0 = 0.f;
  float axis_x1 = 0.f;
  float tick_x = 0.f;
  float tick_y0 = 0.f;
  float tick_y1 = 0.f;
};

[[nodiscard]] inline VerticalBackdropAnchors ComputeVerticalBackdropAnchors(float panel_x, float panel_y,
                                                                            float panel_w, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float render_w = BACKDROP_RENDER_W * s;
  const float render_h = BACKDROP_RENDER_H * s;
  const float origin_x = panel_x + (panel_w - render_w) * 0.5f;
  const float origin_y = panel_y;  // Top-anchored: 0px vertical drift across any tab/layer height change.
  const float sx = render_w / BACKDROP_VIEW_W;
  const float sy = render_h / BACKDROP_VIEW_H;
  return {
      .svg_origin_x = origin_x,
      .svg_origin_y = origin_y,
      .scale_x = sx,
      .scale_y = sy,
      .left_circle_cx = origin_x + BACKDROP_CIRCLE_L_X * sx,
      .right_circle_cx = origin_x + BACKDROP_CIRCLE_R_X * sx,
      .circle_cy = origin_y + BACKDROP_CIRCLE_Y * sy,
      .circle_rx = BACKDROP_CIRCLE_RADIUS * sx,
      .circle_ry = BACKDROP_CIRCLE_RADIUS * sy,
      .axis_x0 = origin_x + BACKDROP_AXIS_X0 * sx,
      .axis_x1 = origin_x + BACKDROP_AXIS_X1 * sx,
      .tick_x = origin_x + BACKDROP_TICK_X * sx,
      .tick_y0 = origin_y + BACKDROP_TICK_Y0 * sy,
      .tick_y1 = origin_y + BACKDROP_TICK_Y1 * sy,
  };
}

// Exact compositing targets from UI_VERTICAL_SPEC §3.10.
struct VerticalOpacityState {
  float chassis_top = 0.82f;
  float chassis_bot = 0.84f;
  float top_bar_top = 0.93f;
  float top_bar_bot = 0.94f;
  float card_top = 0.93f;
  float card_bot = 0.94f;
  float focus_card_top = 0.93f;
  float focus_card_bot = 0.94f;
  float tooltip_top = 0.84f;
  float tooltip_bot = 0.86f;
  float geo_alpha = 1.0f;
  float top_bar_alpha = 1.0f;
  float rail_alpha = 1.0f;
  float stage_head_alpha = 1.0f;
  float body_group_alpha = 1.0f;
  float focus_other_row_alpha = 1.0f;
  float focus_active_row_alpha = 1.0f;
  float shadow_strength = CHASSIS_SHADOW_NORMAL;
  bool drag_fading = false;
  bool split_fading = false;
};

[[nodiscard]] inline VerticalOpacityState ComputeVerticalOpacityState(bool split_compare, bool drag_fading) noexcept {
  VerticalOpacityState st{};
  if (drag_fading) {
    // Drag-Fade takes priority over Split-Fade.
    st.drag_fading = true;
    st.chassis_top = 0.24f;
    st.chassis_bot = 0.26f;
    st.top_bar_top = 0.93f;
    st.top_bar_bot = 0.94f;
    st.card_top = 0.93f;
    st.card_bot = 0.94f;
    st.focus_card_top = 0.56f;
    st.focus_card_bot = 0.58f;
    st.geo_alpha = 0.20f;
    st.top_bar_alpha = 0.20f;
    st.rail_alpha = 0.20f;
    st.stage_head_alpha = 0.20f;
    st.body_group_alpha = 0.20f;
    st.focus_other_row_alpha = 0.22f;
    st.focus_active_row_alpha = 1.0f;
    st.shadow_strength = CHASSIS_SHADOW_FADED;
    return st;
  }
  if (split_compare) {
    st.split_fading = true;
    st.chassis_top = 0.30f;
    st.chassis_bot = 0.32f;
    st.top_bar_top = 0.52f;
    st.top_bar_bot = 0.54f;
    st.card_top = 0.93f;
    st.card_bot = 0.94f;
    st.focus_card_top = 0.93f;
    st.focus_card_bot = 0.94f;
    st.geo_alpha = 0.30f;
    st.top_bar_alpha = 1.0f;  // Top bar keeps crisp controls over 52-54% top-bar fill.
    st.rail_alpha = 0.30f;
    st.stage_head_alpha = 0.30f;
    st.body_group_alpha = 0.30f;
    st.focus_other_row_alpha = 1.0f;
    st.focus_active_row_alpha = 1.0f;
    st.shadow_strength = CHASSIS_SHADOW_FADED;
    return st;
  }
  return st;
}

// Porter-Duff source-over effective alpha for two overlapping translucent passes.
[[nodiscard]] constexpr float CompositeAlphaOver(float bottom_a, float top_a) noexcept {
  const float b = std::clamp(bottom_a, 0.f, 1.f);
  const float t = std::clamp(top_a, 0.f, 1.f);
  return t + b * (1.f - t);
}

// Pre-composites a foreground layer onto a background color inside a group before applying group_alpha once.
// Eliminates double-alpha inflation (e.g. 0.30 over 0.30 -> 0.51) when drawing faded groups without offscreen buffers.
[[nodiscard]] inline r24::Rgba PreCompositeOver(r24::Rgba fg, r24::Rgba bg, float group_alpha = 1.f) noexcept {
  const float af = static_cast<float>(fg.a) / 255.f;
  const float ab = static_cast<float>(bg.a) / 255.f;
  const float out_a = af + ab * (1.f - af);
  if (out_a <= 1e-5f) return {0u, 0u, 0u, 0u};
  const auto blend = [&](uint8_t cf, uint8_t cb) -> uint8_t {
    const float c = (static_cast<float>(cf) * af + static_cast<float>(cb) * ab * (1.f - af)) / out_a;
    return static_cast<uint8_t>(std::clamp(std::lround(c), 0l, 255l));
  };
  const float final_a = std::clamp(out_a * std::clamp(group_alpha, 0.f, 1.f), 0.f, 1.f);
  return {
      blend(fg.r, bg.r),
      blend(fg.g, bg.g),
      blend(fg.b, bg.b),
      static_cast<uint8_t>(std::clamp(std::lround(final_a * 255.f), 0l, 255l)),
  };
}

// Splits `outer` into non-overlapping sub-rectangles excluding every rectangle in `holes`.
// Used when rendering faded trays so card background fills do not stack underneath opaque child controls.
inline void SubtractRects(Rect2f outer, std::span<const Rect2f> holes, std::vector<Rect2f>* out) {
  if (out == nullptr) return;
  out->clear();
  if (outer.Empty()) return;
  std::vector<Rect2f> current{outer};
  std::vector<Rect2f> next;
  for (const Rect2f& hole : holes) {
    if (hole.Empty()) continue;
    next.clear();
    for (const Rect2f& r : current) {
      const float ix0 = std::max(r.min_x, hole.min_x);
      const float iy0 = std::max(r.min_y, hole.min_y);
      const float ix1 = std::min(r.max_x, hole.max_x);
      const float iy1 = std::min(r.max_y, hole.max_y);
      if (ix0 >= ix1 || iy0 >= iy1) {
        next.push_back(r);
        continue;
      }
      if (iy0 > r.min_y) next.push_back({r.min_x, r.min_y, r.max_x, iy0});
      if (iy1 < r.max_y) next.push_back({r.min_x, iy1, r.max_x, r.max_y});
      if (ix0 > r.min_x) next.push_back({r.min_x, iy0, ix0, iy1});
      if (ix1 < r.max_x) next.push_back({ix1, iy0, r.max_x, iy1});
    }
    current.swap(next);
    if (current.empty()) break;
  }
  *out = std::move(current);
}

// R1 hover single-row reset button geometry: 22x22 placed strictly to the left of the value text with 5px gap.
[[nodiscard]] inline Rect2f ComputeRowResetRect(float row_min_y, float row_height, float value_left_x,
                                                float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float sz = std::round(ROW_RESET_SIZE * s);
  const float gap = std::round(ROW_RESET_GAP * s);
  const float x1 = std::round(value_left_x - gap);
  const float x0 = x1 - sz;
  const float y0 = std::round(row_min_y + (row_height - sz) * 0.5f);
  return {x0, y0, x1, y0 + sz};
}

inline constexpr float HERO_CARD_PAD_X = 16.f;
inline constexpr float HERO_CARD_PAD_TOP = 13.f;
inline constexpr float HERO_CARD_PAD_BOT = 13.f;
inline constexpr float HERO_INNER_PAD_Y = 0.f;
inline constexpr float RES_MINI_VAL_WIDTH = 62.f;
inline constexpr float RES_MINI_GAP = 6.f;
inline constexpr float RES_MINI_GROOVE_MARGIN = 5.f;
inline constexpr float SCOPE_RESET_GAP = 6.f;
inline constexpr bool PHASE_KEEP_FACES_RESET_USES_CAP_WIDTH = true;
inline constexpr bool PASS_STAGE_HAS_SCOPE_RESET = false;

inline constexpr float DROPDOWN_MIN_WIDTH = 198.f;
inline constexpr float DROPDOWN_PAD = 5.f;
inline constexpr float DROPDOWN_ITEM_GAP = 3.f;
inline constexpr float DROPDOWN_ITEM_HEIGHT = 28.f;
inline constexpr float DROPDOWN_POPUP_ROUNDING = 13.f;
inline constexpr float DROPDOWN_ITEM_ROUNDING = 8.f;
inline constexpr float DROPDOWN_GAP = 5.f;
inline constexpr float DROPDOWN_MIN_TOP = 12.f;
inline constexpr float DROPDOWN_DESKTOP_BOTTOM_MARGIN = 14.f;
inline constexpr float DROPDOWN_VR_BOTTOM_MARGIN = 8.f;

inline constexpr float CONFIRM_MODAL_WIDTH = 432.f;
inline constexpr float CONFIRM_MODAL_ROUNDING = 18.f;
inline constexpr float CONFIRM_MODAL_PAD_X = 22.f;
inline constexpr float CONFIRM_MODAL_PAD_TOP = 20.f;
inline constexpr float CONFIRM_MODAL_PAD_BOT = 18.f;
inline constexpr float CONFIRM_MODAL_BTN_HEIGHT = 31.f;
inline constexpr float CONFIRM_MODAL_BTN_ROUNDING = 10.f;
inline constexpr float CONFIRM_MODAL_BTN_GAP = 10.f;

inline constexpr float HEADER_RESET_ICON_SIZE = 13.f;
inline constexpr float HEADER_RESET_ICON_GAP = 5.f;
inline constexpr bool HEADER_RESET_USES_ARC_ICON = true;
inline constexpr float ENTRY_CTA_ICON_GAP = 8.f;
inline constexpr float DOCK_ICON_BAR_MIN_X = 2.2f;
inline constexpr float DOCK_ICON_BAR_MIN_Y = 9.4f;
inline constexpr float DOCK_ICON_BAR_MAX_X = 13.8f;
inline constexpr float DOCK_ICON_BAR_MAX_Y = 13.2f;
inline constexpr float DOCK_ICON_BAR_ROUNDING = 1.6f;
inline constexpr float DOCK_ICON_ARROW_STROKE = 1.6f;

inline constexpr float SCROLLED_HEAD_SHADOW_HEIGHT = 18.f;
inline constexpr r24::Rgba SCROLLED_HEAD_BORDER_COL{255u, 255u, 255u, 14u};
inline constexpr r24::Rgba SCROLLED_HEAD_SHADOW_COL{4u, 7u, 11u, 87u};
inline constexpr r24::Rgba SCROLLBAR_TRACK_COL{12u, 16u, 22u, 97u};
inline constexpr r24::Rgba SCROLLBAR_THUMB_IDLE{215u, 220u, 226u, 66u};
inline constexpr r24::Rgba SCROLLBAR_THUMB_HOVER{215u, 220u, 226u, 117u};
inline constexpr r24::Rgba SCROLLBAR_THUMB_DRAG{235u, 238u, 242u, 168u};

inline constexpr float PINNED_TOP_MARGIN = 10.f;
inline constexpr float PINNED_SIDE_MARGIN = 8.f;
inline constexpr float PINNED_FPS_NUMBER_FONT_PX = 14.f;
inline constexpr float PINNED_CAPSULE_OPACITY = 0.86f;
inline constexpr float DISABLED_ROW_ALPHA = 0.35f;

[[nodiscard]] constexpr bool PointInRect(float x, float y, Rect2f r) noexcept {
  return !r.Empty() && x >= r.min_x && x <= r.max_x && y >= r.min_y && y <= r.max_y;
}

[[nodiscard]] constexpr Rect2f IntersectRect(Rect2f a, Rect2f b) noexcept {
  return {std::max(a.min_x, b.min_x), std::max(a.min_y, b.min_y),
          std::min(a.max_x, b.max_x), std::min(a.max_y, b.max_y)};
}

struct DropdownPopupMetrics {
  float min_width = 0.f;
  float width = 0.f;
  float height = 0.f;
  float pad = 0.f;
  float item_gap = 0.f;
  float item_height = 0.f;
  float popup_rounding = 0.f;
  float item_rounding = 0.f;
};

[[nodiscard]] inline DropdownPopupMetrics ComputeDropdownPopupMetrics(float anchor_w, size_t option_count,
                                                                      float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float pad = std::round(DROPDOWN_PAD * s);
  const float gap = std::round(DROPDOWN_ITEM_GAP * s);
  const float item_h = std::round(DROPDOWN_ITEM_HEIGHT * s);
  const float min_w = std::round(DROPDOWN_MIN_WIDTH * s);
  const float w = std::round(std::max(min_w, anchor_w));
  const float count = static_cast<float>(option_count);
  const float h = (option_count > 0u) ? (pad * 2.f + count * item_h + (count - 1.f) * gap) : (pad * 2.f);
  return {min_w, w, h, pad, gap, item_h, std::round(DROPDOWN_POPUP_ROUNDING * s),
          std::round(DROPDOWN_ITEM_ROUNDING * s)};
}

struct ConfirmModalMetrics {
  float width = 0.f;
  float rounding = 0.f;
  float pad_x = 0.f;
  float pad_top = 0.f;
  float pad_bot = 0.f;
  float btn_height = 0.f;
  float btn_rounding = 0.f;
  float btn_gap = 0.f;
};

[[nodiscard]] inline ConfirmModalMetrics ComputeConfirmModalMetrics(float display_w, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float target_w = std::round(CONFIRM_MODAL_WIDTH * s);
  const float w = (display_w > 0.f)
      ? std::round(std::min(target_w, std::max(std::round(240.f * s), display_w - std::round(32.f * s))))
      : target_w;
  return {w, std::round(CONFIRM_MODAL_ROUNDING * s), std::round(CONFIRM_MODAL_PAD_X * s),
          std::round(CONFIRM_MODAL_PAD_TOP * s), std::round(CONFIRM_MODAL_PAD_BOT * s),
          std::round(CONFIRM_MODAL_BTN_HEIGHT * s), std::round(CONFIRM_MODAL_BTN_ROUNDING * s),
          std::round(CONFIRM_MODAL_BTN_GAP * s)};
}

[[nodiscard]] inline float ComputePinnedCapsuleX(float display_w, float island_w, uint32_t top_island_pos,
                                                 float ui_scale = 1.f) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.f);
  const float margin = std::round(PINNED_SIDE_MARGIN * s);
  const float max_x = std::max(0.f, display_w - island_w);
  if (top_island_pos == 0u) return std::clamp(margin, 0.f, max_x);
  if (top_island_pos == 2u) return std::clamp(std::round(display_w - island_w - margin), 0.f, max_x);
  return std::clamp(std::round((display_w - island_w) * 0.5f), 0.f, max_x);
}

[[nodiscard]] inline Rect2f ComputeScopeResetRect(float row_min_y, float row_height, float row_max_x,
                                                  float ctrl_width, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float sz = std::round(ROW_RESET_SIZE * s);
  const float gap = std::round(SCOPE_RESET_GAP * s);
  const float x1 = std::round(row_max_x - ctrl_width - gap);
  const float x0 = x1 - sz;
  const float y0 = std::round(row_min_y + (row_height - sz) * 0.5f);
  return {x0, y0, x1, y0 + sz};
}

// 30px-tall track hit zone spanning [groove_x0 - end_pad, groove_x1 + end_pad] (.sk-hit-wrap / .hf-rail).
[[nodiscard]] inline Rect2f ComputeSliderHitRect(float row_min_y, float row_height, float groove_x0, float groove_x1,
                                                 float end_pad, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float hit_h = std::min(row_height, std::round(SLIDER_HIT_HEIGHT * s));
  const float y0 = row_min_y + (row_height - hit_h) * 0.5f;
  return {groove_x0 - end_pad, y0, groove_x1 + end_pad, y0 + hit_h};
}

[[nodiscard]] inline r24::SilkTrackInteraction EvaluateVerticalSliderPress(
    float mouse_x, float mouse_y, Rect2f row_rect, Rect2f hit_rect, float /*groove_x0*/, float /*groove_x1*/,
    bool ctrl_down, bool double_click, bool left_click, float /*ui_scale*/) noexcept {
  r24::SilkTrackInteraction out{};
  if (!PointInRect(mouse_x, mouse_y, row_rect)) return out;
  if (double_click || (ctrl_down && left_click)) {
    out.open_inline_edit = true;
    return out;
  }
  if (left_click && PointInRect(mouse_x, mouse_y, hit_rect)) {
    out.start_drag = true;
  }
  return out;
}

[[nodiscard]] inline VerticalOpacityState ComputeSurfaceOpacityState(bool is_vr, bool split_compare,
                                                                     bool drag_fading) noexcept {
  // VR 500x500 disables desktop split-screen fade while preserving full Drag-Fade and release recovery.
  return ComputeVerticalOpacityState(!is_vr && split_compare, drag_fading);
}

struct ColoredTri2f {
  float x0 = 0.f, y0 = 0.f;
  float x1 = 0.f, y1 = 0.f;
  float x2 = 0.f, y2 = 0.f;
  r24::Rgba c0{};
  r24::Rgba c1{};
  r24::Rgba c2{};
};

struct RoundedHole {
  float min_x = 0.f, min_y = 0.f, max_x = 0.f, max_y = 0.f;
  float rounding = 0.f;
  bool round_left = true;
  bool round_right = true;
  bool is_circle = false;
  float cx = 0.f, cy = 0.f, radius = 0.f;
  float slot_min_y = 0.f, slot_max_y = 0.f;
  float slot_min_x = 0.f, slot_max_x = 0.f;
  bool has_slot_band = false;
  float inset = 0.f, dimple = 0.f;
  float tick_scale = 0.f, tick_alpha = 0.f;
  float tick_x = 0.f;
  bool has_tick_x = false;
};

struct CompositeSample {
  uint32_t hit_count = 0u;
  float alpha = 0.f;
  float r = 0.f;
  float g = 0.f;
  float b = 0.f;
};

// GPU-equivalent Top-Left Fill Rule triangle rasterizer & source-over compositor for offline verification.
[[nodiscard]] inline CompositeSample SampleTrianglesCompositeAt(std::span<const ColoredTri2f> tris,
                                                                float px, float py) noexcept {
  CompositeSample out{};
  float pr = 0.f, pg = 0.f, pb = 0.f, pa = 0.f;
  const auto is_top_left = [](float ax, float ay, float bx, float by) noexcept -> bool {
    return (ay > by) || (ay == by && ax < bx);
  };
  for (const ColoredTri2f& raw : tris) {
    float x0 = raw.x0, y0 = raw.y0, x1 = raw.x1, y1 = raw.y1, x2 = raw.x2, y2 = raw.y2;
    r24::Rgba c0 = raw.c0, c1 = raw.c1, c2 = raw.c2;
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (std::fabs(area) < 1e-6f) continue;
    if (area < 0.f) {
      std::swap(x1, x2);
      std::swap(y1, y2);
      std::swap(c1, c2);
      area = -area;
    }
    const float e0 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
    const float e1 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
    const float e2 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
    const bool ok0 = is_top_left(x0, y0, x1, y1) ? (e0 >= 0.f) : (e0 > 0.f);
    const bool ok1 = is_top_left(x1, y1, x2, y2) ? (e1 >= 0.f) : (e1 > 0.f);
    const bool ok2 = is_top_left(x2, y2, x0, y0) ? (e2 >= 0.f) : (e2 > 0.f);
    if (!ok0 || !ok1 || !ok2) continue;
    const float w0 = e1 / area;
    const float w1 = e2 / area;
    const float w2 = 1.f - w0 - w1;
    const float a = std::clamp((w0 * c0.a + w1 * c1.a + w2 * c2.a) / 255.f, 0.f, 1.f);
    if (a <= 1e-5f) continue;
    const float r = std::clamp((w0 * c0.r + w1 * c1.r + w2 * c2.r) / 255.f, 0.f, 1.f);
    const float g = std::clamp((w0 * c0.g + w1 * c1.g + w2 * c2.g) / 255.f, 0.f, 1.f);
    const float b = std::clamp((w0 * c0.b + w1 * c1.b + w2 * c2.b) / 255.f, 0.f, 1.f);
    ++out.hit_count;
    pr = r * a + pr * (1.f - a);
    pg = g * a + pg * (1.f - a);
    pb = b * a + pb * (1.f - a);
    pa = a + pa * (1.f - a);
  }
  out.alpha = pa;
  if (pa > 1e-5f) {
    out.r = pr / pa;
    out.g = pg / pa;
    out.b = pb / pa;
  }
  return out;
}

struct FadedSliderDesc {
  float groove_x0 = 0.f, groove_y0 = 0.f, groove_x1 = 0.f, groove_y1 = 0.f;
  float track_r = 4.f;
  float fill_inset = 1.f;
  float fill_start = 0.f;
  float fill_end = 0.f;
  bool bidirectional = false;
  float anchor_ratio = 0.5f;
  float zero_x = 0.f;
  float thumb_x = 0.f, thumb_y = 0.f;
  float thumb_r = 8.f;
  float dimple_r = 2.75f;
  float ui_scale = 1.f;
  float group_alpha = 1.f;
  r24::Rgba groove_top{};
  r24::Rgba groove_bot{};
  r24::Rgba fill_lo{};
  r24::Rgba fill_hi{};
  r24::Rgba thumb_top{};
  r24::Rgba thumb_bot{};
  r24::Rgba dimple_col{};
  bool on_faded_card = false;
  float local_alpha = 1.f;
  const r24::Palette* relief = nullptr;
};

// One envelope for the rail and thumb. Both renderers use exactly the same horizontal cuts.
[[nodiscard]] inline RoundedHole SliderEnvelope(const FadedSliderDesc& d) {
  // At the midpoint the entire 2 x 12 mark is behind the thumb.
  const float far_x = std::abs(d.zero_x-d.thumb_x)+d.ui_scale;
  const bool visible = d.bidirectional && far_x*far_x + 36.f*d.ui_scale*d.ui_scale > d.thumb_r*d.thumb_r;
  return {.min_x = std::min(d.groove_x0, d.thumb_x - d.thumb_r), .min_y = d.thumb_y - d.thumb_r,
          .max_x = std::max(d.groove_x1, d.thumb_x + d.thumb_r), .max_y = d.thumb_y + d.thumb_r,
          .rounding = d.track_r, .cx = d.thumb_x, .cy = d.thumb_y, .radius = d.thumb_r,
          .slot_min_y = d.groove_y0, .slot_max_y = d.groove_y1,
          .slot_min_x = d.groove_x0, .slot_max_x = d.groove_x1, .has_slot_band = true,
          .inset = d.fill_inset, .dimple = d.dimple_r,
          .tick_scale = visible ? d.ui_scale : 0.f, .tick_alpha = d.group_alpha * d.local_alpha,
          .tick_x = d.zero_x, .has_tick_x = d.bidirectional && d.anchor_ratio != 0.5f};
}

inline void BuildSliderCardHoles(const FadedSliderDesc& d, std::vector<RoundedHole>* out) {
  if (out) out->push_back(SliderEnvelope(d));
}

namespace detail {
[[nodiscard]] inline r24::Rgba SampleLinearGrad(Rect2f box, r24::Rgba top, r24::Rgba bottom,
                                                float angle_deg, float group_alpha, float x, float y) noexcept {
  const float cx = (box.min_x + box.max_x) * 0.5f;
  const float cy = (box.min_y + box.max_y) * 0.5f;
  float dx = 0.f, dy = 1.f;
  if (angle_deg == 142.f) {
    dx = 0.6156615f;
    dy = 0.7880108f;
  } else if (angle_deg == 148.f) {
    dx = 0.52991915f;
    dy = 0.8480481f;
  } else if (angle_deg == 90.f) {
    dx = 1.f;
    dy = 0.f;
  } else if (angle_deg == 180.f) {
    dx = 0.f;
    dy = 1.f;
  } else {
    const float rad = angle_deg * 0.0174532925f;
    dx = std::sin(rad);
    dy = -std::cos(rad);
  }
  const float span = std::max(1e-4f, std::abs(dx) * box.Width() + std::abs(dy) * box.Height());
  const float t = std::clamp(0.5f + ((x - cx) * dx + (y - cy) * dy) / span, 0.f, 1.f);
  return r24::ScaleAlpha(r24::BlendRgba(top, bottom, t), group_alpha);
}

inline void PushTrapezoid(std::vector<ColoredTri2f>* out, float x0a, float x1a, float ya,
                          float x0b, float x1b, float yb, const auto& color_at) {
  if (yb <= ya + 1e-5f) return;
  const bool top_ok = (x1a > x0a + 1e-5f);
  const bool bot_ok = (x1b > x0b + 1e-5f);
  if (!top_ok && !bot_ok) return;
  const r24::Rgba c0a = color_at(x0a, ya), c1a = color_at(x1a, ya);
  const r24::Rgba c0b = color_at(x0b, yb), c1b = color_at(x1b, yb);
  if (top_ok && bot_ok) {
    out->push_back({x0a, ya, x1a, ya, x1b, yb, c0a, c1a, c1b});
    out->push_back({x0a, ya, x1b, yb, x0b, yb, c0a, c1b, c0b});
  } else if (top_ok) {
    out->push_back({x0a, ya, x1a, ya, x0b, yb, c0a, c1a, c0b});
  } else {
    out->push_back({x0a, ya, x1b, yb, x0b, yb, c0a, c1b, c0b});
  }
}

inline constexpr int kCanonicalArcSteps = 16;

// Canonical quarter-circle polyline ordered monotonically by ascending Y.
// Shared verbatim by rounded-rect interiors, corner crescents, and circular holes/disks so opposing sides share identical chords.
struct CanonicalQuarterArc {
  std::array<float, kCanonicalArcSteps + 1> ys{};
  std::array<float, kCanonicalArcSteps + 1> xs{};
};

[[nodiscard]] inline CanonicalQuarterArc BuildCanonicalQuarterArc(
    float cx, float cy, float r, bool left_side, bool top_half) noexcept {
  CanonicalQuarterArc arc{};
  // Fixed 16-step quarter circle, sampled at float(pi/2)*k/16, exact endpoints.
  constexpr std::array<float,kCanonicalArcSteps+1> sine{0.f,
      0.098017141f, 0.195090324f, 0.290284663f, 0.382683456f, 0.471396744f,
      0.555570245f, 0.634393334f, 0.707106769f, 0.773010433f, 0.831469655f,
      0.881921291f, 0.923879504f, 0.956940353f, 0.980785310f, 0.995184720f, 1.f};
  constexpr std::array<float,kCanonicalArcSteps+1> cosine{1.f,
      0.995184720f, 0.980785251f, 0.956940353f, 0.923879504f, 0.881921232f,
      0.831469595f, 0.773010433f, 0.707106769f, 0.634393275f, 0.555570185f,
      0.471396655f, 0.382683426f, 0.290284634f, 0.195090234f, 0.098017134f, 0.f};
  const float sx = left_side ? -r : r;
  const float sy = top_half ? -r : r;
  for (int i = 0; i <= kCanonicalArcSteps; ++i) {
    const int k = top_half ? (kCanonicalArcSteps - i) : i;
    arc.ys[i] = cy + sy * sine[k];
    arc.xs[i] = cx + sx * cosine[k];
  }
  return arc;
}

[[nodiscard]] inline float EvalCanonicalArcX(const CanonicalQuarterArc& arc, float y) noexcept {
  if (y <= arc.ys.front()) return arc.xs.front();
  if (y >= arc.ys.back()) return arc.xs.back();
  for (int i = 0; i < kCanonicalArcSteps; ++i) {
    const float y0 = arc.ys[static_cast<size_t>(i)];
    const float y1 = arc.ys[static_cast<size_t>(i + 1)];
    if (y <= y1) {
      if (y == y0) return arc.xs[static_cast<size_t>(i)];
      if (y == y1) return arc.xs[static_cast<size_t>(i + 1)];
      const float t = (y - y0) / std::max(1e-7f, y1 - y0);
      return arc.xs[static_cast<size_t>(i)] + (arc.xs[static_cast<size_t>(i + 1)] - arc.xs[static_cast<size_t>(i)]) * t;
    }
  }
  return arc.xs.back();
}

inline void PushArcVerticalCrossings(const CanonicalQuarterArc& arc, float x_line, float y_min, float y_max,
                                     std::vector<float>* ys) {
  for (int i = 0; i < kCanonicalArcSteps; ++i) {
    const float x0 = arc.xs[static_cast<size_t>(i)];
    const float x1 = arc.xs[static_cast<size_t>(i + 1)];
    const float y0 = arc.ys[static_cast<size_t>(i)];
    const float y1 = arc.ys[static_cast<size_t>(i + 1)];
    if ((x_line > std::min(x0, x1) + 1e-5f) && (x_line < std::max(x0, x1) - 1e-5f)) {
      const float t = (x_line - x0) / (x1 - x0);
      const float yc = y0 + (y1 - y0) * t;
      if (yc > y_min + 1e-4f && yc < y_max - 1e-4f) ys->push_back(yc);
    }
  }
}

[[nodiscard]] inline std::pair<float, float> OuterCanonicalXSpanAtY(Rect2f outer, float r, float y) noexcept {
  if (r <= 0.25f) return {outer.min_x, outer.max_x};
  const float ty = outer.min_y + r;
  const float by = outer.max_y - r;
  if (y < ty) {
    const auto tl = BuildCanonicalQuarterArc(outer.min_x + r, ty, r, true, true);
    const auto tr = BuildCanonicalQuarterArc(outer.max_x - r, ty, r, false, true);
    return {EvalCanonicalArcX(tl, y), EvalCanonicalArcX(tr, y)};
  }
  if (y > by) {
    const auto bl = BuildCanonicalQuarterArc(outer.min_x + r, by, r, true, false);
    const auto br = BuildCanonicalQuarterArc(outer.max_x - r, by, r, false, false);
    return {EvalCanonicalArcX(bl, y), EvalCanonicalArcX(br, y)};
  }
  return {outer.min_x, outer.max_x};
}

[[nodiscard]] inline std::pair<float, float> OuterRoundedXSpanAtY(Rect2f outer, float r, float y) noexcept {
  if (r <= 0.f) return {outer.min_x, outer.max_x};
  float dy = 0.f;
  if (y < outer.min_y + r) dy = (outer.min_y + r) - y;
  else if (y > outer.max_y - r) dy = y - (outer.max_y - r);
  else return {outer.min_x, outer.max_x};
  const float dx = std::sqrt(std::max(0.f, r * r - dy * dy));
  return {outer.min_x + r - dx, outer.max_x - r + dx};
}

inline void EmitRectClippedToOuterRounded(Rect2f sub, Rect2f outer, float outer_r,
                                          const auto& color_at, std::vector<ColoredTri2f>* out) {
  if (sub.Empty()) return;
  if (outer_r <= 0.25f) {
    PushTrapezoid(out, sub.min_x, sub.max_x, sub.min_y, sub.min_x, sub.max_x, sub.max_y, color_at);
    return;
  }
  const float lx = outer.min_x + outer_r;
  const float rx = outer.max_x - outer_r;
  const float ty = outer.min_y + outer_r;
  const float by = outer.max_y - outer_r;

  const std::array<float, 4> xs{sub.min_x, std::clamp(lx, sub.min_x, sub.max_x),
                                std::clamp(rx, sub.min_x, sub.max_x), sub.max_x};
  const std::array<float, 4> ys{sub.min_y, std::clamp(ty, sub.min_y, sub.max_y),
                                std::clamp(by, sub.min_y, sub.max_y), sub.max_y};
  for (int iy = 0; iy < 3; ++iy) {
    const float y0 = ys[static_cast<size_t>(iy)], y1 = ys[static_cast<size_t>(iy + 1)];
    if (y1 <= y0 + 1e-4f) continue;
    const bool in_top = (y0 < ty - 1e-4f);
    const bool in_bot = (y1 > by + 1e-4f);
    const bool in_y_corner = in_top || in_bot;
    for (int ix = 0; ix < 3; ++ix) {
      const float x0 = xs[static_cast<size_t>(ix)], x1 = xs[static_cast<size_t>(ix + 1)];
      if (x1 <= x0 + 1e-4f) continue;
      const bool in_left = (x0 < lx - 1e-4f);
      const bool in_right = (x1 > rx + 1e-4f);
      if ((!in_left && !in_right) || !in_y_corner) {
        PushTrapezoid(out, x0, x1, y0, x0, x1, y1, color_at);
        continue;
      }
      const float cy = in_top ? ty : by;
      const float cx = in_left ? lx : rx;
      const CanonicalQuarterArc arc = BuildCanonicalQuarterArc(cx, cy, outer_r, in_left, in_top);
      std::vector<float> y_pts;
      y_pts.reserve(kCanonicalArcSteps + 6u);
      y_pts.push_back(y0);
      y_pts.push_back(y1);
      for (const float ay : arc.ys) {
        if (ay > y0 + 1e-4f && ay < y1 - 1e-4f) y_pts.push_back(ay);
      }
      PushArcVerticalCrossings(arc, x0, y0, y1, &y_pts);
      PushArcVerticalCrossings(arc, x1, y0, y1, &y_pts);
      std::sort(y_pts.begin(), y_pts.end());
      y_pts.erase(std::unique(y_pts.begin(), y_pts.end(), [](float a, float b) { return std::fabs(a - b) < 1e-4f; }),
                  y_pts.end());
      for (size_t s = 0u; s + 1u < y_pts.size(); ++s) {
        const float ya = y_pts[s];
        const float yb = y_pts[s + 1u];
        const float oxa = EvalCanonicalArcX(arc, ya);
        const float oxb = EvalCanonicalArcX(arc, yb);
        if (in_left) {
          PushTrapezoid(out, std::max(x0, oxa), x1, ya, std::max(x0, oxb), x1, yb, color_at);
        } else {
          PushTrapezoid(out, x0, std::min(x1, oxa), ya, x0, std::min(x1, oxb), yb, color_at);
        }
      }
    }
  }
}

inline void EmitCornerCrescent(Rect2f q, float cx, float cy, float r, bool arc_on_right, bool top_half,
                               Rect2f outer, float outer_r, const auto& color_at,
                               std::vector<ColoredTri2f>* out) {
  if (q.Empty() || r <= 0.25f) return;
  const CanonicalQuarterArc hole_arc = BuildCanonicalQuarterArc(cx, cy, r, /*left_side=*/arc_on_right, top_half);
  // Entire quadrant inside the straight part of the card. No clipping, sorting or temporary vectors.
  const bool interior = (q.min_x >= outer.min_x + outer_r && q.max_x <= outer.max_x - outer_r) ||
                        (q.min_y >= outer.min_y + outer_r && q.max_y <= outer.max_y - outer_r);
  if (interior && q.min_y == hole_arc.ys.front() && q.max_y == hole_arc.ys.back() &&
      q.min_x == (arc_on_right ? cx - r : cx) && q.max_x == (arc_on_right ? cx : cx + r)) {
    for (int i = 0; i < kCanonicalArcSteps; ++i) {
      const float ya = hole_arc.ys[i], yb = hole_arc.ys[i+1];
      const float xa = hole_arc.xs[i], xb = hole_arc.xs[i+1];
      if (arc_on_right) PushTrapezoid(out, q.min_x, xa, ya, q.min_x, xb, yb, color_at);
      else PushTrapezoid(out, xa, q.max_x, ya, xb, q.max_x, yb, color_at);
    }
    return;
  }
  std::vector<float> y_pts;
  y_pts.reserve(kCanonicalArcSteps * 2u + 12u);
  y_pts.push_back(q.min_y);
  y_pts.push_back(q.max_y);
  for (const float ay : hole_arc.ys) {
    if (ay > q.min_y + 1e-4f && ay < q.max_y - 1e-4f) y_pts.push_back(ay);
  }
  PushArcVerticalCrossings(hole_arc, q.min_x, q.min_y, q.max_y, &y_pts);
  PushArcVerticalCrossings(hole_arc, q.max_x, q.min_y, q.max_y, &y_pts);

  if (outer_r > 0.25f) {
    const float o_ty = outer.min_y + outer_r;
    const float o_by = outer.max_y - outer_r;
    const auto add_outer_arc = [&](const CanonicalQuarterArc& o_arc) {
      for (const float oy : o_arc.ys) {
        if (oy > q.min_y + 1e-4f && oy < q.max_y - 1e-4f) y_pts.push_back(oy);
      }
      PushArcVerticalCrossings(o_arc, q.min_x, q.min_y, q.max_y, &y_pts);
      PushArcVerticalCrossings(o_arc, q.max_x, q.min_y, q.max_y, &y_pts);
    };
    if (q.min_y < o_ty) {
      if (q.min_x < outer.min_x + outer_r) add_outer_arc(BuildCanonicalQuarterArc(outer.min_x + outer_r, o_ty, outer_r, true, true));
      if (q.max_x > outer.max_x - outer_r) add_outer_arc(BuildCanonicalQuarterArc(outer.max_x - outer_r, o_ty, outer_r, false, true));
    }
    if (q.max_y > o_by) {
      if (q.min_x < outer.min_x + outer_r) add_outer_arc(BuildCanonicalQuarterArc(outer.min_x + outer_r, o_by, outer_r, true, false));
      if (q.max_x > outer.max_x - outer_r) add_outer_arc(BuildCanonicalQuarterArc(outer.max_x - outer_r, o_by, outer_r, false, false));
    }
  }

  std::sort(y_pts.begin(), y_pts.end());
  y_pts.erase(std::unique(y_pts.begin(), y_pts.end(), [](float a, float b) { return std::fabs(a - b) < 1e-4f; }),
              y_pts.end());

  // Also split any slab where hole_arc crosses outer boundary so clipping never flips mid-slab.
  std::vector<float> refined;
  refined.reserve(y_pts.size() + 4u);
  refined.push_back(y_pts.front());
  for (size_t i = 0u; i + 1u < y_pts.size(); ++i) {
    const float ya = y_pts[i], yb = y_pts[i + 1u];
    const float hxa = EvalCanonicalArcX(hole_arc, ya), hxb = EvalCanonicalArcX(hole_arc, yb);
    const auto [oxLa, oxRa] = OuterCanonicalXSpanAtY(outer, outer_r, ya);
    const auto [oxLb, oxRb] = OuterCanonicalXSpanAtY(outer, outer_r, yb);
    const auto check_cross = [&](float a0, float b0, float a1, float b1) {
      const float d0 = a0 - a1;
      const float d1 = b0 - b1;
      if ((d0 < -1e-5f && d1 > 1e-5f) || (d0 > 1e-5f && d1 < -1e-5f)) {
        const float t = d0 / (d0 - d1);
        const float yc = ya + (yb - ya) * t;
        if (yc > ya + 1e-4f && yc < yb - 1e-4f) refined.push_back(yc);
      }
    };
    check_cross(hxa, hxb, oxLa, oxLb);
    check_cross(hxa, hxb, oxRa, oxRb);
    refined.push_back(yb);
  }
  std::sort(refined.begin(), refined.end());
  refined.erase(std::unique(refined.begin(), refined.end(), [](float a, float b) { return std::fabs(a - b) < 1e-4f; }),
                refined.end());

  for (size_t i = 0u; i + 1u < refined.size(); ++i) {
    const float ya = refined[i];
    const float yb = refined[i + 1u];
    const float hxa = EvalCanonicalArcX(hole_arc, ya);
    const float hxb = EvalCanonicalArcX(hole_arc, yb);
    const auto [oxLa, oxRa] = OuterCanonicalXSpanAtY(outer, outer_r, ya);
    const auto [oxLb, oxRb] = OuterCanonicalXSpanAtY(outer, outer_r, yb);
    if (arc_on_right) {
      const float x0a = std::max(q.min_x, oxLa), x1a = std::min({q.max_x, hxa, oxRa});
      const float x0b = std::max(q.min_x, oxLb), x1b = std::min({q.max_x, hxb, oxRb});
      PushTrapezoid(out, x0a, x1a, ya, x0b, x1b, yb, color_at);
    } else {
      const float x0a = std::max({q.min_x, hxa, oxLa}), x1a = std::min(q.max_x, oxRa);
      const float x0b = std::max({q.min_x, hxb, oxLb}), x1b = std::min(q.max_x, oxRb);
      PushTrapezoid(out, x0a, x1a, ya, x0b, x1b, yb, color_at);
    }
  }
}

// Canonical filled circle minus disjoint axis-aligned rectangular holes (shares exact CanonicalQuarterArc vertices
// with BuildRoundedRectMinusHoles circular holes -> 0 gaps and 0 overlaps at every scale).
inline void EmitCircleMinusRectHoles(float cx, float cy, float r, std::span<const Rect2f> rect_holes,
                                     const auto& color_at, std::vector<ColoredTri2f>* out) {
  if (out == nullptr || r <= 0.25f) return;
  const CanonicalQuarterArc tl = BuildCanonicalQuarterArc(cx, cy, r, true, true);
  const CanonicalQuarterArc tr = BuildCanonicalQuarterArc(cx, cy, r, false, true);
  const CanonicalQuarterArc bl = BuildCanonicalQuarterArc(cx, cy, r, true, false);
  const CanonicalQuarterArc br = BuildCanonicalQuarterArc(cx, cy, r, false, false);
  const float y_min = cy - r;
  const float y_max = cy + r;

  std::vector<float> y_pts;
  y_pts.reserve(kCanonicalArcSteps * 2u + rect_holes.size() * 6u + 4u);
  for (const float y : tl.ys) y_pts.push_back(y);
  for (const float y : bl.ys) y_pts.push_back(y);
  for (const auto& h : rect_holes) {
    if (h.Empty()) continue;
    if (h.min_y > y_min + 1e-4f && h.min_y < y_max - 1e-4f) y_pts.push_back(h.min_y);
    if (h.max_y > y_min + 1e-4f && h.max_y < y_max - 1e-4f) y_pts.push_back(h.max_y);
    for (const auto* arc : {&tl, &tr, &bl, &br}) {
      PushArcVerticalCrossings(*arc, h.min_x, y_min, y_max, &y_pts);
      PushArcVerticalCrossings(*arc, h.max_x, y_min, y_max, &y_pts);
    }
  }
  std::sort(y_pts.begin(), y_pts.end());
  y_pts.erase(std::unique(y_pts.begin(), y_pts.end(), [](float a, float b) { return std::fabs(a - b) < 1e-4f; }),
              y_pts.end());

  const auto circle_span_at = [&](float y, bool use_top) noexcept -> std::pair<float, float> {
    if (use_top) return {EvalCanonicalArcX(tl, y), EvalCanonicalArcX(tr, y)};
    return {EvalCanonicalArcX(bl, y), EvalCanonicalArcX(br, y)};
  };

  for (size_t i = 0u; i + 1u < y_pts.size(); ++i) {
    const float ya = y_pts[i];
    const float yb = y_pts[i + 1u];
    const float ym = (ya + yb) * 0.5f;
    const bool use_top = (ym < cy);
    const auto [cLa, cRa] = circle_span_at(ya, use_top);
    const auto [cLb, cRb] = circle_span_at(yb, use_top);

    std::vector<std::pair<float, float>> active_holes;
    for (const auto& h : rect_holes) {
      if (!h.Empty() && ym > h.min_y && ym < h.max_y) {
        active_holes.emplace_back(h.min_x, h.max_x);
      }
    }
    if (active_holes.empty()) {
      PushTrapezoid(out, cLa, cRa, ya, cLb, cRb, yb, color_at);
      continue;
    }
    std::sort(active_holes.begin(), active_holes.end());
    float cur_a = cLa;
    float cur_b = cLb;
    for (const auto& [hx0, hx1] : active_holes) {
      const float r_a = std::min(cRa, hx0);
      const float r_b = std::min(cRb, hx0);
      if (r_a > cur_a + 1e-4f || r_b > cur_b + 1e-4f) {
        PushTrapezoid(out, cur_a, std::max(cur_a, r_a), ya, cur_b, std::max(cur_b, r_b), yb, color_at);
      }
      cur_a = std::max(cur_a, hx1);
      cur_b = std::max(cur_b, hx1);
    }
    if (cRa > cur_a + 1e-4f || cRb > cur_b + 1e-4f) {
      PushTrapezoid(out, cur_a, std::max(cur_a, cRa), ya, cur_b, std::max(cur_b, cRb), yb, color_at);
    }
  }
}

}  // namespace detail

struct SliderSlice {
  float y, left, right, thumb_left, thumb_right, dot_left, dot_right;
};

// Concentrate cuts at arc tips. Each interval is disjoint, including at either travel limit.
inline void VisitSliderBands(const RoundedHole& h, const auto& visit) {
  const Rect2f track{h.slot_min_x, h.slot_min_y, h.slot_max_x, h.slot_max_y};
  const float inset = std::clamp(h.inset, 0.f, track.Height() * 0.4f);
  const float dot = std::clamp(h.dimple, 0.f, std::min(h.radius,track.Height()*0.5f));
  const auto slice = [&](float y) {
    const float dy = y - h.cy;
    const auto extent = [&](float r) { return std::sqrt(std::max(0.f, r*r - dy*dy)); };
    const float t = extent(h.radius), d = extent(dot);
    const auto [l,r] = detail::OuterRoundedXSpanAtY(track, h.rounding, y);
    return SliderSlice{y,l,r,h.cx-t,h.cx+t,h.cx-d,h.cx+d};
  };
  const float half = track.Height() * 0.5f;
  const float inside = half - inset;
  for (float sign : {-1.f, 1.f}) {
    SliderSlice prev = slice(h.cy);
    const auto step = [&](float distance) {
      const auto next = slice(h.cy + sign * distance);
      if (sign < 0.f) visit(next, prev);
      else visit(prev, next);
      prev = next;
    };
    // Quarter-circle ordinates, with explicit track and fill boundary cuts.
    constexpr std::array<float, 6> arc{0.258819f,0.5f,0.707107f,0.866025f,0.965926f,1.f};
    bool fill_cut = false;
    for (float t : arc) {
      if (!fill_cut && dot*t >= inside) { step(inside); fill_cut = true; }
      step(dot*t);
    }
    if (!fill_cut) step(inside);
    step(half - inset * 0.45f);
    step(half - inset * 0.10f);
    step(half);
    if (h.tick_scale > 0.f) {
      // Shared cuts for the rounded tips of the 2 x 12 reference mark.
      for (float t : {5.f,5.382683f,5.707107f,5.923880f,6.f}) step(t*h.tick_scale);
    } else {
      for (float t : {0.608761f,0.707107f}) if (t*h.radius > half) step(t*h.radius);
    }
    for (float t : {0.793353f,0.866025f,0.923880f,0.965926f,0.991445f,1.f})
      if (t*h.radius > half) step(t*h.radius);
  }
}

inline constexpr r24::Rgba kZeroTick{215u,220u,226u,61u};

// Only the exposed part of the marker survives. The thumb can cover either end or both.
inline void EmitTickCaps(const RoundedHole& h, SliderSlice a, SliderSlice b,
                         const auto& background, const auto& marker,
                         std::vector<ColoredTri2f>* out) {
  const float x = h.has_tick_x ? h.tick_x : (h.slot_min_x + h.slot_max_x)*.5f;
  const float s = h.tick_scale;
  const auto span = [&](float y) {
    return detail::OuterRoundedXSpanAtY({x-s,h.cy-6*s,x+s,h.cy+6*s},s,y);
  };
  const auto [la,ra] = span(a.y);
  const auto [lb,rb] = span(b.y);
  const auto side = [&](float a0,float a1,float b0,float b1) {
    const float x0 = std::clamp(la,a0,a1), x1 = std::clamp(ra,a0,a1);
    const float u0 = std::clamp(lb,b0,b1), u1 = std::clamp(rb,b0,b1);
    if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(background)>,std::nullptr_t>) {
      detail::PushTrapezoid(out,a0,x0,a.y,b0,u0,b.y,background);
      detail::PushTrapezoid(out,x1,a1,a.y,u1,b1,b.y,background);
    }
    detail::PushTrapezoid(out,x0,x1,a.y,u0,u1,b.y,marker);
  };
  side(h.min_x,a.thumb_left,h.min_x,b.thumb_left);
  side(a.thumb_right,h.max_x,b.thumb_right,h.max_x);
}

// Analytic zero-overlap rounded rectangle minus disjoint rounded/circular holes.
// Uses canonical corner-arc vertices on both interior and exterior crescents -> 0 gaps, 0 overlaps at every scale.
inline void BuildRoundedRectMinusHoles(Rect2f outer, float outer_r, r24::Rgba top, r24::Rgba bottom,
                                       float angle_deg, float group_alpha,
                                       std::span<const RoundedHole> holes, std::vector<ColoredTri2f>* out) {
  if (out == nullptr || outer.Empty()) return;
  const float r_out = std::min(outer_r, std::min(outer.Width(), outer.Height()) * 0.5f);
  const auto color_at = [&](float x, float y) noexcept -> r24::Rgba {
    return detail::SampleLinearGrad(outer, top, bottom, angle_deg, group_alpha, x, y);
  };

  std::vector<Rect2f> bboxes;
  bboxes.reserve(holes.size());
  for (const auto& h : holes) {
    const Rect2f bb = h.is_circle
        ? Rect2f{h.cx - h.radius, h.cy - h.radius, h.cx + h.radius, h.cy + h.radius}
        : Rect2f{h.min_x, h.min_y, h.max_x, h.max_y};
    const Rect2f clipped = IntersectRect(bb, outer);
    if (!clipped.Empty()) bboxes.push_back(clipped);
  }
  std::vector<Rect2f> strips;
  SubtractRects(outer, bboxes, &strips);
  for (const auto& st : strips) {
    detail::EmitRectClippedToOuterRounded(st, outer, r_out, color_at, out);
  }

  for (const auto& h : holes) {
    if (h.has_slot_band) {
      VisitSliderBands(h, [&](SliderSlice a, SliderSlice b) {
        const bool track = (a.y+b.y)*0.5f >= h.slot_min_y && (a.y+b.y)*0.5f <= h.slot_max_y;
        if (!track && std::abs((a.y+b.y)*.5f-h.cy) < 6.f*h.tick_scale) {
          const auto marker = [&](float x,float y) {
            if (h.tick_alpha > group_alpha) {
              return PreCompositeOver(r24::ScaleAlpha(kZeroTick,h.tick_alpha),color_at(x,y));
            }
            const auto raw = detail::SampleLinearGrad(outer,top,bottom,angle_deg,1.f,x,y);
            return PreCompositeOver(r24::ScaleAlpha(kZeroTick,h.tick_alpha/std::max(.0001f,group_alpha)),
                                    raw,group_alpha);
          };
          EmitTickCaps(h,a,b,color_at,marker,out);
          return;
        }
        const auto left = [track](SliderSlice v) { return track ? std::min(v.left,v.thumb_left) : v.thumb_left; };
        const auto right = [track](SliderSlice v) { return track ? std::max(v.right,v.thumb_right) : v.thumb_right; };
        detail::PushTrapezoid(out,h.min_x,left(a),a.y,h.min_x,left(b),b.y,color_at);
        detail::PushTrapezoid(out,right(a),h.max_x,a.y,right(b),h.max_x,b.y,color_at);
      });
    } else if (h.is_circle) {
      const float r = h.radius;
      if (r <= 0.25f) continue;
      for (bool left : {false,true}) for (bool top_half : {false,true}) {
        const Rect2f q{left ? h.cx-r : h.cx, top_half ? h.cy-r : h.cy,
                       left ? h.cx : h.cx+r, top_half ? h.cy : h.cy+r};
        detail::EmitCornerCrescent(IntersectRect(q,outer),h.cx,h.cy,r,left,top_half,outer,r_out,color_at,out);
      }
    } else {
      const float r = std::min(h.rounding, std::min(h.max_x - h.min_x, h.max_y - h.min_y) * 0.5f);
      if (r <= 0.25f) continue;
      if (h.round_left) {
        detail::EmitCornerCrescent(IntersectRect({h.min_x, h.min_y, h.min_x + r, h.min_y + r}, outer),
                                   h.min_x + r, h.min_y + r, r, true, true, outer, r_out, color_at, out);
        detail::EmitCornerCrescent(IntersectRect({h.min_x, h.max_y - r, h.min_x + r, h.max_y}, outer),
                                   h.min_x + r, h.max_y - r, r, true, false, outer, r_out, color_at, out);
      }
      if (h.round_right) {
        detail::EmitCornerCrescent(IntersectRect({h.max_x - r, h.min_y, h.max_x, h.min_y + r}, outer),
                                   h.max_x - r, h.min_y + r, r, false, true, outer, r_out, color_at, out);
        detail::EmitCornerCrescent(IntersectRect({h.max_x - r, h.max_y - r, h.max_x, h.max_y}, outer),
                                   h.max_x - r, h.max_y - r, r, false, false, outer, r_out, color_at, out);
      }
    }
  }
}

// Analytic zero-overlap slider renderer for faded states: groove, fill, zero tick, thumb annulus, and dimple
// partition the plane with 0 overlapping pixels (strictly 1 layer = group_alpha everywhere).
inline void BuildFadedSliderTriangles(const FadedSliderDesc& d, std::vector<ColoredTri2f>* out) {
  if (out == nullptr) return;
  const Rect2f groove{d.groove_x0, d.groove_y0, d.groove_x1, d.groove_y1};
  const float gw = groove.Width();
  const float gh = groove.Height();
  if (gw <= 0.5f || gh <= 0.5f) return;

  const float rg = std::min(d.track_r, std::min(gw, gh) * 0.5f);
  const float inset = std::clamp(d.fill_inset, 0.f, gh * 0.4f);
  const float fy0 = d.groove_y0 + inset;
  const float fy1 = d.groove_y1 - inset;
  const float fill_x0 = d.groove_x0 + gw * std::clamp(d.fill_start, 0.f, 1.f);
  const float fill_x1 = d.groove_x0 + gw * std::clamp(d.fill_end, 0.f, 1.f);
  const bool has_fill = (fill_x1 > fill_x0 + 0.25f) && (fy1 > fy0 + 0.25f);
  const float fill_r = std::clamp(rg - inset, 0.f, std::max(0.f,(fill_x1-fill_x0)*0.5f));
  const float tick_x0 = d.zero_x - d.ui_scale;
  const float tick_x1 = d.zero_x + d.ui_scale;
  const auto tick_tint = r24::ScaleAlpha(kZeroTick,d.local_alpha);

  const auto envelope = SliderEnvelope(d);
  const auto groove_raw = [&](float y) noexcept -> r24::Rgba {
    const float t = std::clamp((y - d.groove_y0) / std::max(1e-4f, gh), 0.f, 1.f);
    const auto raw = r24::BlendRgba(d.groove_top, d.groove_bot, t);
    if (!d.relief) return raw;
    // Sample the rail inset before fading, including beneath the translucent reference mark.
    const bool upper = t < .5f;
    const float edge = std::min(t,1.f-t) * 2.f;
    const float weight = .61f * (1.f-edge) * (1.f-edge) * d.local_alpha;
    const auto tint = upper ? d.relief->recess_lo : d.relief->recess_hi;
    return r24::LerpRgb(raw,tint,tint.a*weight/255.f).WithAlpha(raw.a);
  };
  const auto fill_raw = [&](float x) noexcept -> r24::Rgba {
    const float t = std::clamp((x - fill_x0) / std::max(1e-4f, fill_x1 - fill_x0), 0.f, 1.f);
    return r24::BlendRgba(d.fill_lo, d.fill_hi, t);
  };
  const auto fill_col = [&](float x, float) noexcept -> r24::Rgba {
    return r24::ScaleAlpha(fill_raw(x), d.group_alpha);
  };
  const auto tick_over_groove = [&](float, float y) noexcept -> r24::Rgba {
    return PreCompositeOver(tick_tint, groove_raw(y), d.group_alpha);
  };
  const auto tick_over_fill = [&](float x, float) noexcept -> r24::Rgba {
    return PreCompositeOver(tick_tint, fill_raw(x), d.group_alpha);
  };

  const Rect2f thumb_box{d.thumb_x-d.thumb_r,envelope.min_y,d.thumb_x+d.thumb_r,envelope.max_y};
  const auto thumb = [&](float x,float y) {
    const auto base = detail::SampleLinearGrad(thumb_box,d.thumb_top,d.thumb_bot,142.f,1.f,x,y);
    if (!d.relief) return r24::ScaleAlpha(base,d.group_alpha);
    const float light = std::clamp((d.thumb_x-x+d.thumb_y-y)*.7071068f/d.thumb_r,0.f,1.f);
    const float dx=x-d.thumb_x, dy=y-d.thumb_y;
    const float bevel = std::clamp(std::sqrt(dx*dx+dy*dy)-d.thumb_r+1.f,0.f,1.f);
    if (light<=0.f || bevel<=0.f) return r24::ScaleAlpha(base,d.group_alpha);
    const auto lit = r24::LerpRgb(base,{235,240,246,17},17.f/255.f*light*bevel*d.local_alpha);
    return r24::ScaleAlpha(lit.WithAlpha(base.a),d.group_alpha);
  };
  const auto colors = r24::ComputeThumbDimpleColors(d.dimple_col);
  const auto dot = [&](float x,float y) {
    if (!d.bidirectional) return r24::ScaleAlpha(d.dimple_col,d.group_alpha);
    const float t = std::clamp(((d.thumb_x-x)*.6156615f + (d.thumb_y-y)*.7880108f) /
                               (1.4036723f*d.dimple_r),0.f,1.f);
    return r24::ScaleAlpha(r24::BlendRgba(colors.center,colors.top_left,t),d.group_alpha);
  };
  VisitSliderBands(envelope, [&](SliderSlice a, SliderSlice b) {
      const auto [ya,gxLa,gxRa,txLa,txRa,da0,da1] = a;
      const auto [yb,gxLb,gxRb,txLb,txRb,db0,db1] = b;
      if (d.relief) {
        // Use the same center fan as DrawCircleFill, bounded by the shared dimple contour.
        // The perimeter is shaded once per point; no interpolation across the center.
        const auto edge = [&](float ax,float ay,float bx,float by) {
          if (ay==by || (ax==d.thumb_x && bx==d.thumb_x)) return;
          out->push_back({d.thumb_x,d.thumb_y,ax,ay,bx,by,
                          r24::ScaleAlpha(colors.center,d.group_alpha),dot(ax,ay),dot(bx,by)});
        };
        edge(da0,ya,db0,yb);
        edge(db1,yb,da1,ya);
        // Keep the relief local to the rim. The lower right bevel is transparent.
        const auto rim = [&](float y, float x) {
          const float r = d.thumb_r - 1.f, dy = y-d.thumb_y;
          const float extent = std::sqrt(std::max(0.f,r*r-dy*dy));
          return x < d.thumb_x ? d.thumb_x-extent : d.thumb_x+extent;
        };
        const float ia = rim(ya,txLa), ib = rim(yb,txLb);
        detail::PushTrapezoid(out,txLa,ia,ya,txLb,ib,yb,thumb);
        detail::PushTrapezoid(out,ia,da0,ya,ib,db0,yb,thumb);
        if (txRa+ya < d.thumb_x+d.thumb_y || txRb+yb < d.thumb_x+d.thumb_y) {
          const float ja = rim(ya,txRa), jb = rim(yb,txRb);
          detail::PushTrapezoid(out,da1,ja,ya,db1,jb,yb,thumb);
          detail::PushTrapezoid(out,ja,txRa,ya,jb,txRb,yb,thumb);
        } else {
          detail::PushTrapezoid(out,da1,txRa,ya,db1,txRb,yb,thumb);
        }
      } else {
        detail::PushTrapezoid(out,txLa,da0,ya,txLb,db0,yb,thumb);
        detail::PushTrapezoid(out,da0,da1,ya,db0,db1,yb,dot);
        detail::PushTrapezoid(out,da1,txRa,ya,db1,txRb,yb,thumb);
      }
      const float mid = (ya+yb)*0.5f;
      if (mid < groove.min_y || mid > groove.max_y) {
        if (!d.on_faded_card && std::abs(mid-d.thumb_y)<6*envelope.tick_scale)
          EmitTickCaps(envelope,a,b,nullptr,[&](float,float) {
            return r24::ScaleAlpha(tick_tint,d.group_alpha);
          },out);
        return;
      }
      const bool is_mid = mid >= fy0 && mid <= fy1;
      // The inset is a function of height only. Share both ends across all horizontal pieces.
      const auto ga = d.relief ? r24::ScaleAlpha(groove_raw(ya),d.group_alpha) : r24::Rgba{};
      const auto gb = d.relief ? r24::ScaleAlpha(groove_raw(yb),d.group_alpha) : r24::Rgba{};
      const auto groove_col = [&](float x, float y) {
        if (d.relief) return y == ya ? ga : gb;
        return detail::SampleLinearGrad(groove, d.groove_top, d.groove_bot, 180.f, d.group_alpha, x, y);
      };

      const Rect2f fill_box{fill_x0,fy0,fill_x1,fy1};
      const bool filled = is_mid && has_fill;
      const auto [fa0,fa1] = filled ? detail::OuterRoundedXSpanAtY(fill_box,fill_r,ya) : std::pair{gxLa,gxLa};
      const auto [fb0,fb1] = filled ? detail::OuterRoundedXSpanAtY(fill_box,fill_r,yb) : std::pair{gxLb,gxLb};
      // Clamp each boundary at both ends. A band tapering to zero must keep the shared endpoint.
      const auto side = [&](float la, float ra, float lb, float rb) {
        if (la >= ra && lb >= rb) return;
        // Stop the outer relief on the rail locally instead of tinting the whole fill.
        const auto strip = [&](float l0,float r0,float l1,float r1,const auto& color) {
          if (l0 >= r0 && l1 >= r1) return;
          const bool left = r0 <= d.thumb_x;
          const float end = d.thumb_x + (left ? -14.f : 16.f)*d.ui_scale;
          if (!d.relief || (left ? std::max(r0,r1) <= end : std::min(l0,l1) >= end)) {
            detail::PushTrapezoid(out,l0,r0,ya,l1,r1,yb,color);
            return;
          }
          const auto shade = [&](float x,float y) {
            const float dx=x-d.thumb_x, dy=y-d.thumb_y;
            const float light = std::clamp(-.7071068f*(dx+dy)/d.thumb_r,-1.f,1.f);
            const float width = (left ? 6.f : 8.f)*d.ui_scale;
            const float t = std::clamp(1.f-(std::sqrt(dx*dx+dy*dy)-d.thumb_r)/width,0.f,1.f);
            const auto tint = r24::ScaleAlpha(left ? d.relief->out_hi : d.relief->out_lo,
                                              .75f*std::abs(light)*t*t*d.local_alpha);
            const auto raw = color(x,y);
            return r24::LerpRgb(raw,tint,tint.a/255.f).WithAlpha(raw.a);
          };
          const float u=std::clamp(end,l0,r0), v=std::clamp(end,l1,r1);
          if (left) {
            detail::PushTrapezoid(out,l0,u,ya,l1,v,yb,color);
            detail::PushTrapezoid(out,u,r0,ya,v,r1,yb,shade);
          } else {
            detail::PushTrapezoid(out,l0,u,ya,l1,v,yb,shade);
            detail::PushTrapezoid(out,u,r0,ya,v,r1,yb,color);
          }
        };
        const auto part = [&](float l0,float r0,float l1,float r1,const auto& base,const auto& tick) {
          if (l0 >= r0 && l1 >= r1) return;
          if (envelope.tick_scale == 0.f || std::max(r0,r1) <= tick_x0 || std::min(l0,l1) >= tick_x1) {
            strip(l0,r0,l1,r1,base);
            return;
          }
          const float ta = std::clamp(tick_x0,l0,r0), tb = std::clamp(tick_x0,l1,r1);
          const float ua = std::clamp(tick_x1,l0,r0), ub = std::clamp(tick_x1,l1,r1);
          strip(l0,ta,l1,tb,base);
          strip(ta,ua,tb,ub,tick);
          strip(ua,r0,ub,r1,base);
        };
        const float xa = std::clamp(fa0,la,ra), xb = std::clamp(fb0,lb,rb);
        const float za = std::clamp(fa1,xa,ra), zb = std::clamp(fb1,xb,rb);
        part(la,xa,lb,xb,groove_col,tick_over_groove);
        part(xa,za,xb,zb,fill_col,tick_over_fill);
        part(za,ra,zb,rb,groove_col,tick_over_groove);
      };
      side(std::min(gxLa,txLa),txLa,std::min(gxLb,txLb),txLb);
      side(txRa,std::max(gxRa,txRa),txRb,std::max(gxRb,txRb));
  });
}

struct FadedSwitchDesc {
  Rect2f rect{};
  float knob_cx = 0.f;
  float knob_cy = 0.f;
  float knob_r = 8.f;
  float group_alpha = 1.f;
  r24::Rgba track_top{};
  r24::Rgba track_bot{};
  r24::Rgba knob_top{};
  r24::Rgba knob_bot{};
};

// Analytic zero-overlap switch renderer: pill track minus circular knob + canonical circular knob.
inline void BuildFadedSwitchTriangles(const FadedSwitchDesc& d, std::vector<ColoredTri2f>* out) {
  if (out == nullptr || d.rect.Empty()) return;
  const std::array<RoundedHole, 1> knob_hole{{
      {.min_x = d.knob_cx - d.knob_r, .min_y = d.knob_cy - d.knob_r,
       .max_x = d.knob_cx + d.knob_r, .max_y = d.knob_cy + d.knob_r,
       .rounding = d.knob_r, .is_circle = true, .cx = d.knob_cx, .cy = d.knob_cy, .radius = d.knob_r},
  }};
  BuildRoundedRectMinusHoles(d.rect, d.rect.Height() * 0.5f, d.track_top, d.track_bot, 90.f, d.group_alpha,
                             knob_hole, out);
  const Rect2f knob_box{d.knob_cx - d.knob_r, d.knob_cy - d.knob_r, d.knob_cx + d.knob_r, d.knob_cy + d.knob_r};
  const auto knob_col = [&](float x, float y) noexcept -> r24::Rgba {
    return detail::SampleLinearGrad(knob_box, d.knob_top, d.knob_bot, 142.f, d.group_alpha, x, y);
  };
  detail::EmitCircleMinusRectHoles(d.knob_cx, d.knob_cy, d.knob_r, {}, knob_col, out);
}

// Read-only view of an 8-bit or 32-bit font atlas bitmap (live ReShade ImFontAtlas::TexData or offline test atlas).
struct GlyphAtlasView {
  const uint8_t* pixels = nullptr;
  int width = 0;
  int height = 0;
  int bytes_per_pixel = 1;

  [[nodiscard]] bool Valid() const noexcept {
    return pixels != nullptr && width > 0 && height > 0 &&
           (bytes_per_pixel == 1 || bytes_per_pixel == 4);
  }

  [[nodiscard]] uint8_t SampleAlpha(float u, float v) const noexcept {
    if (!Valid()) return 0u;
    const float fx = std::clamp(u * static_cast<float>(width) - 0.5f, 0.f, static_cast<float>(width - 1));
    const float fy = std::clamp(v * static_cast<float>(height) - 0.5f, 0.f, static_cast<float>(height - 1));
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const int x1 = std::min(x0 + 1, width - 1);
    const int y1 = std::min(y0 + 1, height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const auto at = [&](int x, int y) noexcept -> float {
      const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) *
                         static_cast<size_t>(bytes_per_pixel);
      return static_cast<float>(pixels[idx + static_cast<size_t>(bytes_per_pixel - 1)]);
    };
    const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
    const float bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return static_cast<uint8_t>(std::clamp(std::lround(top + (bot - top) * ty), 0l, 255l));
  }
};

struct FadedGlyphQuad {
  Rect2f rect{};
  float u0 = 0.f, v0 = 0.f, u1 = 0.f, v1 = 0.f;
  r24::Rgba fg_color{};
};

struct FadedTextGroup {
  int surface_slot = 0;  // pill index, node index, or surface id
  std::vector<FadedGlyphQuad> glyphs;
};

[[nodiscard]] inline Rect2f ComputeSafeTextBoxInRoundedRect(
    Rect2f parent, float parent_r, std::span<const FadedGlyphQuad> glyphs,
    Rect2f extra_clamp = {}) noexcept {
  if (parent.Empty() || glyphs.empty()) return {};
  float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
  for (const auto& g : glyphs) {
    if (g.rect.Empty()) continue;
    min_x = std::min(min_x, g.rect.min_x);
    min_y = std::min(min_y, g.rect.min_y);
    max_x = std::max(max_x, g.rect.max_x);
    max_y = std::max(max_y, g.rect.max_y);
  }
  if (max_x <= min_x || max_y <= min_y) return {};
  Rect2f box{std::floor(min_x), std::floor(min_y), std::ceil(max_x), std::ceil(max_y)};
  box = IntersectRect(box, {std::ceil(parent.min_x), std::ceil(parent.min_y),
                            std::floor(parent.max_x), std::floor(parent.max_y)});
  if (!extra_clamp.Empty()) {
    box = IntersectRect(box, extra_clamp);
  }
  if (box.Empty()) return {};
  const float r = std::min(parent_r, std::min(parent.Width(), parent.Height()) * 0.5f);
  if (r > 0.25f) {
    const auto [oxL0, oxR0] = detail::OuterCanonicalXSpanAtY(parent, r, box.min_y);
    const auto [oxL1, oxR1] = detail::OuterCanonicalXSpanAtY(parent, r, box.max_y);
    const float safe_l = std::ceil(std::max(oxL0, oxL1));
    const float safe_r = std::floor(std::min(oxR0, oxR1));
    box.min_x = std::max(box.min_x, safe_l);
    box.max_x = std::min(box.max_x, safe_r);
  }
  if (box.max_x <= box.min_x + 0.5f || box.max_y <= box.min_y + 0.5f) return {};
  return box;
}

inline void EmitPreCompositedTextBox(
    Rect2f box, const GlyphAtlasView& atlas, std::span<const FadedGlyphQuad> glyphs,
    const auto& bg_raw_at, const auto& finalize_col, std::vector<ColoredTri2f>* out) {
  if (out == nullptr || box.Empty() || !atlas.Valid()) return;
  const int ix0 = static_cast<int>(std::lround(box.min_x));
  const int iy0 = static_cast<int>(std::lround(box.min_y));
  const int ix1 = static_cast<int>(std::lround(box.max_x));
  const int iy1 = static_cast<int>(std::lround(box.max_y));
  const int w = ix1 - ix0;
  const int h = iy1 - iy0;
  if (w <= 0 || h <= 0) return;

  struct Cell {
    uint8_t cov = 0u;
    r24::Rgba fg{};
  };
  std::vector<Cell> grid(static_cast<size_t>(w) * static_cast<size_t>(h));
  for (const auto& gq : glyphs) {
    const float gw = gq.rect.Width();
    const float gh = gq.rect.Height();
    if (gw <= 1e-4f || gh <= 1e-4f) continue;
    const int gx0 = std::max(ix0, static_cast<int>(std::floor(gq.rect.min_x)));
    const int gy0 = std::max(iy0, static_cast<int>(std::floor(gq.rect.min_y)));
    const int gx1 = std::min(ix1, static_cast<int>(std::ceil(gq.rect.max_x)));
    const int gy1 = std::min(iy1, static_cast<int>(std::ceil(gq.rect.max_y)));
    for (int py = gy0; py < gy1; ++py) {
      const float cy = static_cast<float>(py) + 0.5f;
      if (cy < gq.rect.min_y || cy > gq.rect.max_y) continue;
      const float tv = std::clamp((cy - gq.rect.min_y) / gh, 0.f, 1.f);
      const float v = gq.v0 + (gq.v1 - gq.v0) * tv;
      for (int px = gx0; px < gx1; ++px) {
        const float cx = static_cast<float>(px) + 0.5f;
        if (cx < gq.rect.min_x || cx > gq.rect.max_x) continue;
        const float tu = std::clamp((cx - gq.rect.min_x) / gw, 0.f, 1.f);
        const float u = gq.u0 + (gq.u1 - gq.u0) * tu;
        const uint8_t a = atlas.SampleAlpha(u, v);
        if (a == 0u) continue;
        Cell& cell = grid[static_cast<size_t>(py - iy0) * static_cast<size_t>(w) + static_cast<size_t>(px - ix0)];
        if (cell.cov == 0u || a >= cell.cov) {
          cell.cov = a;
          cell.fg = gq.fg_color;
        }
      }
    }
  }

  for (int row = 0; row < h; ++row) {
    const float y0 = static_cast<float>(iy0 + row);
    const float y1 = y0 + 1.f;
    const float yc = y0 + 0.5f;
    const Cell* line = &grid[static_cast<size_t>(row) * static_cast<size_t>(w)];
    int col = 0;
    while (col < w) {
      const Cell c = line[col];
      int end = col + 1;
      while (end < w && line[end].cov == c.cov &&
             (c.cov == 0u || line[end].fg.PackAbgr() == c.fg.PackAbgr())) {
        ++end;
      }
      const float x0 = static_cast<float>(ix0 + col);
      const float x1 = static_cast<float>(ix0 + end);
      if (c.cov == 0u) {
        const auto bg_fin = [&](float x, float y) noexcept -> r24::Rgba {
          return finalize_col(bg_raw_at(x, y), x, y);
        };
        detail::PushTrapezoid(out, x0, x1, y0, x0, x1, y1, bg_fin);
      } else {
        const float cov_f = static_cast<float>(c.cov) / 255.f;
        const r24::Rgba fg_scaled = r24::ScaleAlpha(c.fg, cov_f);
        const auto fg_fin = [&](float x, float y) noexcept -> r24::Rgba {
          return finalize_col(PreCompositeOver(fg_scaled, bg_raw_at(x, yc), 1.f), x, y);
        };
        detail::PushTrapezoid(out, x0, x1, y0, x0, x1, y1, fg_fin);
      }
      col = end;
    }
  }
}

// Analytic signed-distance 4x4 supersampled coverage [0..255] of the 5-primitive CaLibra Brand Emblem
// (matches calibra_widgets.cpp::DrawCaLibraBrandEmblem & calibra_theme.hpp::BRAND_EMBLEM_* verbatim).
[[nodiscard]] inline uint8_t EvalBrandEmblemCoverage(float px, float py, float cx, float cy, float size) noexcept {
  if (size <= 0.5f) return 0u;
  const float scale = size / 16.f;
  const float half_stroke = r24::BRAND_EMBLEM_STROKE * scale * 0.5f;
  const float arc_r = r24::BRAND_EMBLEM_ARC_RADIUS * scale;
  const float bar_in = r24::BRAND_EMBLEM_BAR_INNER * scale;
  const float bar_out = r24::BRAND_EMBLEM_BAR_OUTER * scale;
  const float dot_r = r24::BRAND_EMBLEM_DOT_RADIUS * scale;
  constexpr float kCos32 = 0.84804810f;
  constexpr float kSin32 = 0.52991926f;
  const float cap_x = arc_r * kCos32;
  const float cap_y = arc_r * kSin32;

  const auto sd_emblem = [&](float sx, float sy) noexcept -> float {
    const float ax = std::fabs(sx - cx);
    const float ay = std::fabs(sy - cy);
    const float d_dot = std::hypot(ax, ay) - dot_r;
    const float bx = ax - std::clamp(ax, bar_in, bar_out);
    const float d_bar = std::hypot(bx, ay) - half_stroke;
    const float d_arc = (ay * kCos32 >= ax * kSin32)
        ? (std::fabs(std::hypot(ax, ay) - arc_r) - half_stroke)
        : (std::hypot(ax - cap_x, ay - cap_y) - half_stroke);
    return std::min({d_dot, d_bar, d_arc});
  };

  int hits = 0;
  for (int sy = 0; sy < 4; ++sy) {
    const float oy = (static_cast<float>(sy) + 0.5f) * 0.25f - 0.5f;
    for (int sx = 0; sx < 4; ++sx) {
      const float ox = (static_cast<float>(sx) + 0.5f) * 0.25f - 0.5f;
      if (sd_emblem(px + ox, py + oy) <= 0.f) ++hits;
    }
  }
  return static_cast<uint8_t>((hits * 255 + 8) / 16);
}

[[nodiscard]] inline Rect2f ComputeBrandEmblemBox(float cx, float cy, float badge_r, float emblem_size) noexcept {
  if (badge_r <= 2.f || emblem_size <= 0.5f) return {};
  const float scale = emblem_size / 16.f;
  const float reach = (r24::BRAND_EMBLEM_BAR_OUTER + r24::BRAND_EMBLEM_STROKE * 0.5f) * scale + 1.f;
  const float max_inscribed = std::max(1.f, std::floor(badge_r * 0.695f));
  const float half = std::min(std::ceil(reach), max_inscribed);
  return {std::floor(cx - half), std::floor(cy - half), std::ceil(cx + half), std::ceil(cy + half)};
}

inline void EmitPreCompositedBrandEmblemBox(
    Rect2f box, float cx, float cy, float emblem_size, r24::Rgba emblem_raw,
    const auto& badge_raw_at, float group_alpha, std::vector<ColoredTri2f>* out) {
  if (out == nullptr || box.Empty()) return;
  const int ix0 = static_cast<int>(std::lround(box.min_x));
  const int iy0 = static_cast<int>(std::lround(box.min_y));
  const int ix1 = static_cast<int>(std::lround(box.max_x));
  const int iy1 = static_cast<int>(std::lround(box.max_y));
  const int w = ix1 - ix0;
  const int h = iy1 - iy0;
  if (w <= 0 || h <= 0) return;

  std::vector<uint8_t> row_cov(static_cast<size_t>(w));
  for (int row = 0; row < h; ++row) {
    const float y0 = static_cast<float>(iy0 + row);
    const float y1 = y0 + 1.f;
    const float yc = y0 + 0.5f;
    for (int col = 0; col < w; ++col) {
      row_cov[static_cast<size_t>(col)] =
          EvalBrandEmblemCoverage(static_cast<float>(ix0 + col) + 0.5f, yc, cx, cy, emblem_size);
    }
    int col = 0;
    while (col < w) {
      const uint8_t cov = row_cov[static_cast<size_t>(col)];
      int end = col + 1;
      while (end < w && row_cov[static_cast<size_t>(end)] == cov) ++end;
      const float x0 = static_cast<float>(ix0 + col);
      const float x1 = static_cast<float>(ix0 + end);
      if (cov == 0u) {
        const auto bg_fin = [&](float x, float y) noexcept -> r24::Rgba {
          return r24::ScaleAlpha(badge_raw_at(x, y), group_alpha);
        };
        detail::PushTrapezoid(out, x0, x1, y0, x0, x1, y1, bg_fin);
      } else {
        const float cov_f = static_cast<float>(cov) / 255.f;
        const r24::Rgba fg_scaled = r24::ScaleAlpha(emblem_raw, cov_f);
        const auto fg_fin = [&](float x, float) noexcept -> r24::Rgba {
          return PreCompositeOver(fg_scaled, badge_raw_at(x, yc), group_alpha);
        };
        detail::PushTrapezoid(out, x0, x1, y0, x0, x1, y1, fg_fin);
      }
      col = end;
    }
  }
}

[[nodiscard]] inline r24::Rgba ResolveFadedControlColor(
    r24::Rgba fg, bool parent_faded, r24::Rgba card_bg, float child_local_alpha) noexcept {
  if (parent_faded && child_local_alpha < 0.999f) {
    return PreCompositeOver(r24::ScaleAlpha(fg, child_local_alpha), card_bg, 1.f);
  }
  return fg;
}

struct CardFadePlan {
  float bg_top_alpha = 0.93f;
  float bg_bot_alpha = 0.94f;
  float shadow_scale = 1.f;
  float card_alpha_push = 1.f;        // StyleVar_Alpha multiplier pushed by CardAlphaGuard (relative to body_dim)
  float card_group_alpha = 1.f;       // Total ImGui::GetStyle().Alpha on the card (base_dim * card_alpha_push)
  float child_local_alpha = 1.f;      // Additional local row alpha (e.g. 0.22 inside focus card)
  float effective_child_alpha = 1.f;  // Alpha at which zero-overlap child triangles are emitted
  bool card_is_faded_group = false;   // True => punch child holes into card bg via BuildTrayCardTriangles
  bool precomposite_over_card = false;
  bool use_faded_child_path = false;
  r24::Rgba card_bg_top{};
  r24::Rgba card_bg_bot{};
};

[[nodiscard]] inline CardFadePlan ResolveCardFadePlan(
    const VerticalOpacityState& opacity, bool is_focus_card, bool enabled,
    const r24::Palette& pal, bool is_active_row = false) noexcept {
  CardFadePlan p{};
  const float base_dim = enabled ? 1.f : 0.46f;
  p.bg_top_alpha = opacity.card_top;
  p.bg_bot_alpha = opacity.card_bot;
  p.shadow_scale = 1.f;
  p.card_alpha_push = 1.f;
  p.child_local_alpha = 1.f;

  if (opacity.drag_fading) {
    p.shadow_scale = opacity.shadow_strength;
    if (is_focus_card) {
      p.bg_top_alpha = opacity.focus_card_top;
      p.bg_bot_alpha = opacity.focus_card_bot;
      p.child_local_alpha = is_active_row ? opacity.focus_active_row_alpha : opacity.focus_other_row_alpha;
    } else {
      p.card_alpha_push = opacity.body_group_alpha;
    }
  } else if (opacity.split_fading) {
    p.shadow_scale = opacity.shadow_strength;
    p.card_alpha_push = opacity.body_group_alpha;
  }

  p.card_group_alpha = base_dim * p.card_alpha_push;
  p.card_is_faded_group = (p.card_group_alpha < 0.99f);
  p.precomposite_over_card = p.card_is_faded_group && (p.child_local_alpha < 0.999f);
  p.use_faded_child_path = p.card_is_faded_group || (p.child_local_alpha < 0.99f);
  p.effective_child_alpha = p.card_is_faded_group ? p.card_group_alpha : p.child_local_alpha;
  p.card_bg_top = r24::ScaleAlpha(pal.card_top, p.bg_top_alpha);
  p.card_bg_bot = r24::ScaleAlpha(pal.card_bot, p.bg_bot_alpha);
  return p;
}

[[nodiscard]] inline CardFadePlan ResolveR231CardFadePlan(
    const VerticalOpacityState& opacity, bool enabled, const r24::Palette& pal) noexcept {
  return ResolveCardFadePlan(opacity, false, enabled, pal);
}

[[nodiscard]] inline float R231RowAlpha(const VerticalOpacityState& opacity, float card_alpha,
                                         bool active_card, bool active_row) noexcept {
  // Undo only the card multiplier. Preserve the host and power-off alpha.
  return opacity.drag_fading && active_card && active_row
      ? card_alpha / opacity.body_group_alpha : card_alpha;
}

struct FadedCardAssembly {
  CardFadePlan plan{};
  std::vector<RoundedHole> card_holes;
  std::vector<ColoredTri2f> card_tris;
  std::vector<ColoredTri2f> child_tris;
};

inline void BuildTrayCardTriangles(Rect2f card_rect, float rounding, r24::Rgba top_c, r24::Rgba bot_c,
                                   float group_alpha, std::span<const RoundedHole> holes,
                                   std::vector<ColoredTri2f>* out_tris) {
  BuildRoundedRectMinusHoles(card_rect, rounding, top_c, bot_c, 142.f, group_alpha, holes, out_tris);
}

// Single-layer faded rounded control inside an optionally faded card (disabled controls pre-composite over card bg, never dig holes).
inline void BuildFadedRoundedControlTriangles(Rect2f ctrl_rect, float rounding, r24::Rgba top_c, r24::Rgba bot_c,
                                              float parent_group_alpha, bool parent_faded,
                                              r24::Rgba card_bg_top, r24::Rgba card_bg_bot,
                                              float child_local_alpha, std::vector<RoundedHole>* out_card_holes,
                                              std::vector<ColoredTri2f>* out_tris) {
  if (out_tris == nullptr || ctrl_rect.Empty()) return;
  if (parent_faded && out_card_holes != nullptr) {
    out_card_holes->push_back({ctrl_rect.min_x, ctrl_rect.min_y, ctrl_rect.max_x, ctrl_rect.max_y, rounding});
  }
  const r24::Rgba eff_top = ResolveFadedControlColor(top_c, parent_faded, card_bg_top, child_local_alpha);
  const r24::Rgba eff_bot = ResolveFadedControlColor(bot_c, parent_faded, card_bg_bot, child_local_alpha);
  const float eff_a = parent_faded ? parent_group_alpha : (parent_group_alpha * child_local_alpha);
  BuildRoundedRectMinusHoles(ctrl_rect, rounding, eff_top, eff_bot, 142.f, eff_a, {}, out_tris);
}

struct PassSelectorLayout {
  Rect2f card_rect{};
  float card_rounding = 0.f;
  Rect2f strip_rect{};
  float strip_rounding = 0.f;
  float pill_rounding = 0.f;
  uint32_t pass_count = 1u;
  uint32_t active_pass = 1u;
  float pill_width = 0.f;
  float pill_height = 0.f;
  float pad = 0.f;
  float gap = 0.f;
  Rect2f active_pill_rect{};
  std::array<Rect2f, MAX_PASSES + 2u> all_pill_rects{};
};

[[nodiscard]] inline PassSelectorLayout ComputePassSelectorLayout(
    Rect2f card_rect, float avail_w, float row_x, float row_y, float row_h,
    uint32_t pass_count, uint32_t active_pass, float ui_scale, float min_strip_w = CAP_WIDTH) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  PassSelectorLayout out{};
  out.card_rect = card_rect;
  out.card_rounding = std::round(CARD_ROUNDING * s);
  out.pass_count = std::clamp(pass_count, 1u, MAX_PASSES);
  out.active_pass = std::clamp(active_pass, 1u, out.pass_count);
  out.pill_width = r24::ComputePassStripPillWidth(avail_w, out.pass_count, s);
  out.pad = r24::ComputeSymmetricTrackInset(row_h, s, &out.pill_height);
  out.gap = std::round(2.f * s);
  const float natural_w = out.pad * 2.f + static_cast<float>(out.pass_count + 2u) * out.pill_width +
                          static_cast<float>(out.pass_count + 1u) * out.gap;
  const float max_strip_w = std::max(natural_w, avail_w - std::round(r24::RESHADE_PASS_LABEL_SPACE * s));
  const float target_min_w = std::round(std::max(0.f, min_strip_w) * s);
  const float strip_w = std::min(max_strip_w, std::max(target_min_w, natural_w));
  const float strip_x = std::round(row_x + avail_w - strip_w);
  out.strip_rect = {strip_x, row_y, strip_x + strip_w, row_y + row_h};
  out.strip_rounding = std::round(10.f * s);
  out.pill_rounding = std::round(7.f * s);
  // Layer numbers 1..N align left inside the strip; - and + align right with elastic gap between (PR2).
  float cx = strip_x + out.pad;
  for (uint32_t i = 0u; i < out.pass_count; ++i) {
    out.all_pill_rects[i] = {cx, row_y + out.pad, cx + out.pill_width, row_y + out.pad + out.pill_height};
    if (i + 1u == out.active_pass) {
      out.active_pill_rect = out.all_pill_rects[i];
    }
    cx += out.pill_width + out.gap;
  }
  const float inc_x = out.strip_rect.max_x - out.pad - out.pill_width;
  const float dec_x = inc_x - out.gap - out.pill_width;
  out.all_pill_rects[out.pass_count] = {dec_x, row_y + out.pad, dec_x + out.pill_width, row_y + out.pad + out.pill_height};
  out.all_pill_rects[out.pass_count + 1u] = {inc_x, row_y + out.pad, inc_x + out.pill_width, row_y + out.pad + out.pill_height};
  return out;
}

// Production-shared zero-overlap pass selector strip geometry for Split-Fade / Drag-Fade / NR-off.
// Registers strip hole in parent card, partitions strip around active/hovered pills AND pre-composites foreground text.
inline void BuildFadedPassSelectorTriangles(
    const PassSelectorLayout& layout, const r24::Palette& pal, float group_alpha,
    int hovered_pill_index, std::vector<RoundedHole>* out_card_holes,
    std::vector<ColoredTri2f>* out_strip_tris,
    bool precomposite_over_card = false, r24::Rgba card_bg_top = {}, r24::Rgba card_bg_bot = {},
    float local_alpha = 1.f,
    const GlyphAtlasView& atlas = {}, std::span<const FadedTextGroup> text_groups = {}) {
  if (out_strip_tris == nullptr || layout.strip_rect.Empty()) return;
  if (out_card_holes != nullptr) {
    out_card_holes->push_back({
        layout.strip_rect.min_x, layout.strip_rect.min_y,
        layout.strip_rect.max_x, layout.strip_rect.max_y,
        layout.strip_rounding,
    });
  }
  const auto finalize = [&](r24::Rgba raw_fg, float x, float y) noexcept -> r24::Rgba {
    if (precomposite_over_card && local_alpha < 0.999f) {
      const r24::Rgba card_xy = detail::SampleLinearGrad(layout.card_rect, card_bg_top, card_bg_bot, 142.f, 1.f, x, y);
      return PreCompositeOver(r24::ScaleAlpha(raw_fg, local_alpha), card_xy, group_alpha);
    }
    return r24::ScaleAlpha(raw_fg, group_alpha);
  };
  const auto prep = [&](r24::Rgba fg, bool use_bot) noexcept -> r24::Rgba {
    return ResolveFadedControlColor(fg, precomposite_over_card, use_bot ? card_bg_bot : card_bg_top, local_alpha);
  };

  const int active_slot = static_cast<int>(layout.active_pass - 1u);
  const bool has_hover = hovered_pill_index >= 0 &&
                         hovered_pill_index < static_cast<int>(layout.pass_count + 2u) &&
                         hovered_pill_index != active_slot;

  std::vector<RoundedHole> strip_holes;
  strip_holes.reserve(layout.pass_count + 4u);
  if (!layout.active_pill_rect.Empty()) {
    strip_holes.push_back({
        layout.active_pill_rect.min_x, layout.active_pill_rect.min_y,
        layout.active_pill_rect.max_x, layout.active_pill_rect.max_y,
        layout.pill_rounding,
    });
  }
  if (has_hover) {
    const Rect2f& hr = layout.all_pill_rects[static_cast<size_t>(hovered_pill_index)];
    if (!hr.Empty()) {
      strip_holes.push_back({hr.min_x, hr.min_y, hr.max_x, hr.max_y, layout.pill_rounding});
    }
  }

  std::vector<RoundedHole> active_text_holes;
  std::vector<RoundedHole> hover_text_holes;
  struct PendingTextBox {
    int slot = -1;
    Rect2f box{};
    const FadedTextGroup* grp = nullptr;
  };
  std::vector<PendingTextBox> pending_texts;
  if (atlas.Valid() && !text_groups.empty()) {
    pending_texts.reserve(text_groups.size());
    for (const auto& tg : text_groups) {
      if (tg.glyphs.empty() || tg.surface_slot < 0 ||
          tg.surface_slot >= static_cast<int>(layout.pass_count + 2u)) continue;
      const Rect2f& slot_r = layout.all_pill_rects[static_cast<size_t>(tg.surface_slot)];
      const bool is_active = (tg.surface_slot == active_slot);
      const bool is_hover = (has_hover && tg.surface_slot == hovered_pill_index);
      const Rect2f safe_box = ComputeSafeTextBoxInRoundedRect(
          is_active ? layout.active_pill_rect : (is_hover ? slot_r : layout.strip_rect),
          (is_active || is_hover) ? layout.pill_rounding : layout.strip_rounding,
          tg.glyphs, slot_r);
      if (safe_box.Empty()) continue;
      if (is_active) {
        active_text_holes.push_back({safe_box.min_x, safe_box.min_y, safe_box.max_x, safe_box.max_y, 0.f});
      } else if (is_hover) {
        hover_text_holes.push_back({safe_box.min_x, safe_box.min_y, safe_box.max_x, safe_box.max_y, 0.f});
      } else {
        strip_holes.push_back({safe_box.min_x, safe_box.min_y, safe_box.max_x, safe_box.max_y, 0.f});
      }
      pending_texts.push_back({tg.surface_slot, safe_box, &tg});
    }
  }

  BuildRoundedRectMinusHoles(layout.strip_rect, layout.strip_rounding,
                             prep(pal.ctrl_top, false), prep(pal.ctrl_bot, true),
                             142.f, group_alpha, strip_holes, out_strip_tris);
  if (!layout.active_pill_rect.Empty()) {
    BuildRoundedRectMinusHoles(layout.active_pill_rect, layout.pill_rounding,
                               prep(pal.recess_top, false), prep(pal.recess_bot, true),
                               142.f, group_alpha, active_text_holes, out_strip_tris);
  }
  r24::Rgba hover_top{}, hover_bot{};
  if (has_hover) {
    const Rect2f& hr = layout.all_pill_rects[static_cast<size_t>(hovered_pill_index)];
    constexpr r24::Rgba kHoverTint{255u, 255u, 255u, 8u};
    hover_top = PreCompositeOver(kHoverTint,
        detail::SampleLinearGrad(layout.strip_rect, pal.ctrl_top, pal.ctrl_bot, 142.f, 1.f, hr.min_x, hr.min_y), 1.f);
    hover_bot = PreCompositeOver(kHoverTint,
        detail::SampleLinearGrad(layout.strip_rect, pal.ctrl_top, pal.ctrl_bot, 142.f, 1.f, hr.max_x, hr.max_y), 1.f);
    BuildRoundedRectMinusHoles(hr, layout.pill_rounding, prep(hover_top, false), prep(hover_bot, true),
                               142.f, group_alpha, hover_text_holes, out_strip_tris);
  }

  for (const auto& pt : pending_texts) {
    if (pt.slot == active_slot) {
      const auto bg_raw = [&](float x, float y) noexcept -> r24::Rgba {
        return detail::SampleLinearGrad(layout.active_pill_rect, pal.recess_top, pal.recess_bot, 142.f, 1.f, x, y);
      };
      EmitPreCompositedTextBox(pt.box, atlas, pt.grp->glyphs, bg_raw, finalize, out_strip_tris);
    } else if (has_hover && pt.slot == hovered_pill_index) {
      const Rect2f& hr = layout.all_pill_rects[static_cast<size_t>(hovered_pill_index)];
      const auto bg_raw = [&](float x, float y) noexcept -> r24::Rgba {
        return detail::SampleLinearGrad(hr, hover_top, hover_bot, 142.f, 1.f, x, y);
      };
      EmitPreCompositedTextBox(pt.box, atlas, pt.grp->glyphs, bg_raw, finalize, out_strip_tris);
    } else {
      const auto bg_raw = [&](float x, float y) noexcept -> r24::Rgba {
        return detail::SampleLinearGrad(layout.strip_rect, pal.ctrl_top, pal.ctrl_bot, 142.f, 1.f, x, y);
      };
      EmitPreCompositedTextBox(pt.box, atlas, pt.grp->glyphs, bg_raw, finalize, out_strip_tris);
    }
  }
}

[[nodiscard]] inline FadedCardAssembly AssembleR231PassStrip(
    const PassSelectorLayout& layout, const r24::Palette& pal, const CardFadePlan& plan,
    int hovered_pill_index) {
  FadedCardAssembly out{};
  out.plan = plan;
  BuildFadedPassSelectorTriangles(layout, pal, plan.effective_child_alpha, hovered_pill_index,
                                 &out.card_holes, &out.child_tris);
  return out;
}

[[nodiscard]] inline FadedCardAssembly AssemblePassStripCard(
    const PassSelectorLayout& layout, const r24::Palette& pal,
    const VerticalOpacityState& opacity, bool is_focus_card, bool enabled,
    int hovered_pill_index,
    const GlyphAtlasView& atlas = {}, std::span<const FadedTextGroup> text_groups = {}) {
  FadedCardAssembly out{};
  out.plan = ResolveCardFadePlan(opacity, is_focus_card, enabled, pal);
  if (out.plan.use_faded_child_path) {
    BuildFadedPassSelectorTriangles(
        layout, pal, out.plan.effective_child_alpha, hovered_pill_index,
        out.plan.card_is_faded_group ? &out.card_holes : nullptr, &out.child_tris,
        out.plan.precomposite_over_card, out.plan.card_bg_top, out.plan.card_bg_bot,
        out.plan.child_local_alpha, atlas, text_groups);
  } else {
    BuildFadedPassSelectorTriangles(
        layout, pal, 1.f, hovered_pill_index, nullptr, &out.child_tris,
        false, {}, {}, 1.f, atlas, text_groups);
  }
  BuildTrayCardTriangles(layout.card_rect, layout.card_rounding,
                         out.plan.card_bg_top, out.plan.card_bg_bot,
                         out.plan.card_group_alpha, out.card_holes, &out.card_tris);
  return out;
}

inline void AssemblePassStripCardTriangles(
    const PassSelectorLayout& layout, const r24::Palette& pal,
    const VerticalOpacityState& opacity, bool is_focus_card, bool enabled,
    int hovered_pill_index, std::vector<ColoredTri2f>* out_tris,
    const GlyphAtlasView& atlas = {}, std::span<const FadedTextGroup> text_groups = {}) {
  if (out_tris == nullptr) return;
  const FadedCardAssembly assembled = AssemblePassStripCard(
      layout, pal, opacity, is_focus_card, enabled, hovered_pill_index, atlas, text_groups);
  out_tris->insert(out_tris->end(), assembled.card_tris.begin(), assembled.card_tris.end());
  out_tris->insert(out_tris->end(), assembled.child_tris.begin(), assembled.child_tris.end());
}

struct VerticalDropdownPosInput {
  float anchor_min_x = 0.f;
  float anchor_min_y = 0.f;
  float anchor_max_x = 0.f;
  float anchor_max_y = 0.f;
  float popup_w = 0.f;
  float popup_h = 0.f;
  float display_w = 0.f;
  float display_h = 0.f;
  bool is_vr = false;
  float host_bottom_y = 0.f;
  float ui_scale = 1.f;
};

[[nodiscard]] inline r24::Vec2f ComputeVerticalDropdownPos(const VerticalDropdownPosInput& in) noexcept {
  const float s = std::clamp(std::isfinite(in.ui_scale) ? in.ui_scale : 1.f, 0.5f, 3.0f);
  const float gap = std::round(DROPDOWN_GAP * s);
  const float min_top = std::round(DROPDOWN_MIN_TOP * s);
  const float max_bot = (in.is_vr && in.host_bottom_y > 0.f)
      ? (in.host_bottom_y - std::round(DROPDOWN_VR_BOTTOM_MARGIN * s))
      : (in.display_h - std::round(DROPDOWN_DESKTOP_BOTTOM_MARGIN * s));
  float pop_x = std::round(in.anchor_max_x - in.popup_w);
  if (in.display_w > 0.f) {
    pop_x = std::clamp(pop_x, 0.f, std::max(0.f, in.display_w - in.popup_w));
  }
  float pop_top = std::round(in.anchor_max_y + gap);
  if (pop_top + in.popup_h > max_bot) {
    pop_top = std::max(min_top, std::round(in.anchor_min_y - in.popup_h - gap));
  }
  return {pop_x, pop_top};
}

struct TrayPaddingLayout {
  float pad_x = 0.f;
  float pad_top = 0.f;
  float pad_bot = 0.f;
  float pad_bot_extra = 0.f;
};

[[nodiscard]] inline TrayPaddingLayout ComputeTrayPaddingLayout(
    float spec_pad_x, float spec_pad_y, float spec_pad_top, float spec_pad_bot, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const float px = std::round(spec_pad_x * s);
  const float pt = std::floor((spec_pad_top >= 0.f ? spec_pad_top : spec_pad_y) * s);
  const float pb = std::floor((spec_pad_bot >= 0.f ? spec_pad_bot : spec_pad_y) * s);
  return {px, pt, pb, std::max(0.f, pb - pt)};
}

// Production EndTray pad_bot_extra cursor anchor: places extra bottom padding right at last item bottom
// (eliminates ImGui's trailing ItemSpacing.y inflation in AutoResizeY and scrollable trays).
[[nodiscard]] inline float ComputeTrayPadBotCursorY(float start_screen_y, float last_item_max_y,
                                                    float /*current_cursor_y*/) noexcept {
  return std::max(start_screen_y, last_item_max_y);
}

// Production-shared Hero Faders card & row specification consumed directly by calibra_pages.cpp AND offline layout tests.
struct HeroFaderRowSpec {
  std::string_view pass1_key;
  std::string_view pass_later_key;
  float slider_max = 100.f;
  float manual_max = 100.f;
  float default_ui = 100.f;
  float scale = 100.f;
  bool requires_auto_mask = false;
};

inline constexpr std::array<HeroFaderRowSpec, 4u> HERO_FADER_ROW_SPECS{{
    {"Intensity",      "PassIntensity",      100.f, 1000.f, 100.f, 100.f, false},
    {"LocalStructure", "PassLocalStructure", 100.f,  100.f, 100.f, 100.f, false},
    {"LocalTone",      "PassLocalTone",      100.f,  100.f, 100.f, 100.f, false},
    {"SkinStructure",  "PassSkinStructure",  100.f,  100.f, 100.f, 100.f, true},
}};

inline constexpr size_t HERO_CARD_ROW_COUNT = HERO_FADER_ROW_SPECS.size() + 3u;

struct HeroCardLayoutSpec {
  float pad_x = HERO_CARD_PAD_X;
  float pad_top = HERO_CARD_PAD_TOP + HERO_INNER_PAD_Y;
  float pad_bot = HERO_CARD_PAD_BOT + HERO_INNER_PAD_Y;
  float rounding = CARD_ROUNDING;
  size_t row_count = HERO_CARD_ROW_COUNT;
};

inline constexpr HeroCardLayoutSpec HERO_CARD_LAYOUT_SPEC{};

[[nodiscard]] inline float ComputeVerticalRowHeightPx(float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  return std::floor(ROW_HEIGHT * s);
}

[[nodiscard]] inline float ComputeVerticalRowGapPx(float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  return std::round(ROW_GAP * s);
}

struct AutoResizeTrayLayout {
  size_t row_count = 0u;
  float row_height = 0.f;
  float row_gap = 0.f;
  float first_row_offset_y = 0.f;
  float last_row_bottom_y = 0.f;
  float last_row_to_bottom = 0.f;
  float card_height = 0.f;
  std::array<Rect2f, HERO_CARD_ROW_COUNT> row_rects{};
};

[[nodiscard]] inline AutoResizeTrayLayout ComputeHeroCardAutoResizeLayout(float ui_scale, float card_w = CARD_WIDTH) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const TrayPaddingLayout pad = ComputeTrayPaddingLayout(
      HERO_CARD_LAYOUT_SPEC.pad_x, HERO_CARD_LAYOUT_SPEC.pad_bot,
      HERO_CARD_LAYOUT_SPEC.pad_top, HERO_CARD_LAYOUT_SPEC.pad_bot, s);
  const float row_h = ComputeVerticalRowHeightPx(s);
  const float row_gap = ComputeVerticalRowGapPx(s);
  const float start_y = pad.pad_top;
  float cursor_y = start_y;
  float cursor_max_y = start_y;
  float last_item_max_y = start_y;
  AutoResizeTrayLayout out{};
  out.row_count = HERO_CARD_LAYOUT_SPEC.row_count;
  out.row_height = row_h;
  out.row_gap = row_gap;
  out.first_row_offset_y = start_y;
  for (size_t i = 0u; i < HERO_CARD_LAYOUT_SPEC.row_count; ++i) {
    const float y0 = cursor_y;
    const float y1 = y0 + row_h;
    out.row_rects[i] = {pad.pad_x, y0, std::max(pad.pad_x, card_w - pad.pad_x), y1};
    last_item_max_y = y1;
    cursor_max_y = std::max(cursor_max_y, y1);
    cursor_y = y1 + row_gap;
  }
  out.last_row_bottom_y = last_item_max_y;
  if (pad.pad_bot_extra > 0.5f) {
    const float extra_y = ComputeTrayPadBotCursorY(start_y, last_item_max_y, cursor_y);
    cursor_max_y = std::max(cursor_max_y, extra_y + pad.pad_bot_extra);
  }
  out.card_height = cursor_max_y + pad.pad_top;
  out.last_row_to_bottom = out.card_height - out.last_row_bottom_y;
  return out;
}

struct PinnedCapsuleLayout {
  Rect2f capsule_rect{};
  float rounding = 0.f;
  float badge_cx = 0.f;
  float badge_cy = 0.f;
  float badge_r = 0.f;
  float emblem_size = 16.5f;
  Rect2f divider_rect{};
};

struct PinnedCapsuleResolvedStyle {
  float group_alpha = PINNED_CAPSULE_OPACITY;
  r24::Rgba bg_top{};
  r24::Rgba bg_bot{};
  r24::Rgba badge_top{};
  r24::Rgba badge_bot{};
  r24::Rgba emblem_raw{};
  r24::Rgba emblem_effective{};
  r24::Rgba divider_effective{};
  r24::Rgba number_raw{};
  r24::Rgba number_effective{};
  r24::Rgba unit_raw{};
  r24::Rgba unit_effective{};
};

[[nodiscard]] inline PinnedCapsuleResolvedStyle ResolvePinnedCapsuleStyle(
    const r24::Palette& pal, bool enabled) noexcept {
  const r24::Rgba bg_top = pal.chassis_top.WithAlpha(255u);
  const r24::Rgba bg_bot = pal.chassis_bot.WithAlpha(255u);
  const r24::Rgba bg_mid = r24::BlendRgba(bg_top, bg_bot, 0.5f);
  const r24::Rgba emb = enabled ? pal.ac_hi : pal.ink3;
  const r24::Rgba num = r24::BlendRgba(pal.ink2, pal.ink, 0.25f);
  const r24::Rgba unit = pal.ink3;
  constexpr r24::Rgba kSepRaw{255u, 255u, 255u, 28u};
  return {
      .group_alpha = PINNED_CAPSULE_OPACITY,
      .bg_top = bg_top,
      .bg_bot = bg_bot,
      .badge_top = enabled ? pal.recess_top : pal.ctrl_top,
      .badge_bot = enabled ? pal.recess_bot : pal.ctrl_bot,
      .emblem_raw = emb,
      .emblem_effective = r24::ScaleAlpha(emb, PINNED_CAPSULE_OPACITY),
      .divider_effective = PreCompositeOver(kSepRaw, bg_mid, PINNED_CAPSULE_OPACITY),
      .number_raw = num,
      .number_effective = r24::ScaleAlpha(num, PINNED_CAPSULE_OPACITY),
      .unit_raw = unit,
      .unit_effective = r24::ScaleAlpha(unit, PINNED_CAPSULE_OPACITY),
  };
}

// Zero-overlap pinned capsule builder: capsule bg minus badge circle, divider & foreground text box + canonical badge circle
// minus analytic brand emblem box + pre-composited emblem + pre-composited divider + pre-composited FPS digits & unit, ALL strictly 1 layer at 0.86.
inline void BuildPinnedCapsuleTriangles(const PinnedCapsuleLayout& layout,
                                        const PinnedCapsuleResolvedStyle& style,
                                        std::vector<ColoredTri2f>* out_tris,
                                        const GlyphAtlasView& atlas = {},
                                        std::span<const FadedGlyphQuad> text_quads = {}) {
  if (out_tris == nullptr || layout.capsule_rect.Empty()) return;
  std::vector<RoundedHole> holes;
  holes.reserve(4u);
  if (layout.badge_r > 0.5f) {
    holes.push_back({
        .min_x = layout.badge_cx - layout.badge_r, .min_y = layout.badge_cy - layout.badge_r,
        .max_x = layout.badge_cx + layout.badge_r, .max_y = layout.badge_cy + layout.badge_r,
        .rounding = layout.badge_r, .is_circle = true,
        .cx = layout.badge_cx, .cy = layout.badge_cy, .radius = layout.badge_r,
    });
  }
  if (!layout.divider_rect.Empty()) {
    holes.push_back({
        layout.divider_rect.min_x, layout.divider_rect.min_y,
        layout.divider_rect.max_x, layout.divider_rect.max_y, 0.f,
    });
  }
  Rect2f text_box{};
  if (atlas.Valid() && !text_quads.empty()) {
    const float left_limit = !layout.divider_rect.Empty()
        ? std::ceil(layout.divider_rect.max_x)
        : (layout.badge_r > 0.5f ? std::ceil(layout.badge_cx + layout.badge_r) : layout.capsule_rect.min_x);
    text_box = ComputeSafeTextBoxInRoundedRect(
        layout.capsule_rect, layout.rounding, text_quads,
        {left_limit, layout.capsule_rect.min_y, layout.capsule_rect.max_x, layout.capsule_rect.max_y});
    if (!text_box.Empty()) {
      holes.push_back({text_box.min_x, text_box.min_y, text_box.max_x, text_box.max_y, 0.f});
    }
  }

  BuildRoundedRectMinusHoles(layout.capsule_rect, layout.rounding, style.bg_top, style.bg_bot,
                             148.f, style.group_alpha, holes, out_tris);

  if (layout.badge_r > 0.5f) {
    const Rect2f b_box{layout.badge_cx - layout.badge_r, layout.badge_cy - layout.badge_r,
                       layout.badge_cx + layout.badge_r, layout.badge_cy + layout.badge_r};
    const auto badge_raw = [&](float x, float y) noexcept -> r24::Rgba {
      return detail::SampleLinearGrad(b_box, style.badge_top, style.badge_bot, 142.f, 1.f, x, y);
    };
    const auto badge_col = [&](float x, float y) noexcept -> r24::Rgba {
      return r24::ScaleAlpha(badge_raw(x, y), style.group_alpha);
    };
    const Rect2f emb_box = ComputeBrandEmblemBox(layout.badge_cx, layout.badge_cy, layout.badge_r, layout.emblem_size);
    if (!emb_box.Empty()) {
      const std::array<Rect2f, 1> emb_holes{emb_box};
      detail::EmitCircleMinusRectHoles(layout.badge_cx, layout.badge_cy, layout.badge_r, emb_holes, badge_col, out_tris);
      EmitPreCompositedBrandEmblemBox(emb_box, layout.badge_cx, layout.badge_cy, layout.emblem_size,
                                      style.emblem_raw, badge_raw, style.group_alpha, out_tris);
    } else {
      detail::EmitCircleMinusRectHoles(layout.badge_cx, layout.badge_cy, layout.badge_r, {}, badge_col, out_tris);
    }
  }
  if (!layout.divider_rect.Empty()) {
    BuildRoundedRectMinusHoles(layout.divider_rect, 0.f, style.divider_effective, style.divider_effective,
                               180.f, 1.f, {}, out_tris);
  }
  if (!text_box.Empty()) {
    const auto cap_bg_raw = [&](float x, float y) noexcept -> r24::Rgba {
      return detail::SampleLinearGrad(layout.capsule_rect, style.bg_top, style.bg_bot, 148.f, 1.f, x, y);
    };
    const auto cap_fin = [&](r24::Rgba raw, float, float) noexcept -> r24::Rgba {
      return r24::ScaleAlpha(raw, style.group_alpha);
    };
    EmitPreCompositedTextBox(text_box, atlas, text_quads, cap_bg_raw, cap_fin, out_tris);
  }
}

struct SliderDragStepInput {
  float min_val = 0.f;
  float slider_max = 100.f;
  float zero_anchor = 0.f;
  float anchor_ratio = 0.5f;
  bool bidirectional = false;
  bool special_zero_snap = false;
  bool neumo = true;
  bool disabled = false;
  float groove_x0 = 0.f;
  float groove_w = 1.f;
  float mouse_x = 0.f;
  float mouse_delta_x = 0.f;
  bool key_shift = false;
  bool starting_drag = false;
  bool item_active = false;
  bool drag_owner_is_me = false;
};

struct SliderDragStepResult {
  bool active_hold = false;
  bool changed = false;
  float new_value = 0.f;
  float new_drag_ratio = 0.f;
};

[[nodiscard]] inline SliderDragStepResult StepVerticalSliderDrag(
    const SliderDragStepInput& in, float current_value, float current_drag_ratio) noexcept {
  SliderDragStepResult res{
      .active_hold = false,
      .changed = false,
      .new_value = current_value,
      .new_drag_ratio = current_drag_ratio,
  };
  if (in.disabled) return res;
  const float width = std::max(1.f, in.groove_w);
  float ratio = current_drag_ratio;
  bool owner = in.drag_owner_is_me;
  if (in.starting_drag) {
    owner = true;
    if (in.neumo) {
      ratio = in.key_shift
          ? r24::ComputeSilkTrackFill(current_value, in.min_val, in.slider_max,
                                      in.bidirectional, in.zero_anchor, in.special_zero_snap,
                                      r24::SILK_SPECIAL_DEAD_ZONE, in.anchor_ratio).ratio
          : std::clamp((in.mouse_x - in.groove_x0) / width, 0.f, 1.f);
    }
  }
  if (in.item_active && owner) {
    res.active_hold = true;
    float t = std::clamp((in.mouse_x - in.groove_x0) / width, 0.f, 1.f);
    if (in.neumo) {
      if (!in.starting_drag) {
        const float delta = in.mouse_delta_x * (in.key_shift ? 0.25f : 1.f) / width;
        ratio = std::clamp(ratio + delta, 0.f, 1.f);
      }
      t = ratio;
    }
    const float updated = in.special_zero_snap
        ? r24::SilkSnapValueFromRatio(t, in.min_val, in.slider_max, true)
        : std::clamp(in.min_val + t * (in.slider_max - in.min_val), in.min_val, in.slider_max);
    if (updated != current_value) {
      res.new_value = updated;
      res.changed = true;
    }
  }
  res.new_drag_ratio = ratio;
  return res;
}

}  // namespace calibra::ui::vertical
