#include "ui/calibra_pages.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "ui/calibra_copy.hpp"
#include "ui/localization.hpp"
#include "ui/look_presets.hpp"
#include "ui/settings_schema.hpp"
#include "ui/vertical_controls.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui::pages {
namespace {
std::atomic<bool> g_last_text_input_active{false};

struct PersistentComboSlot {
  const OverlayState* owner = nullptr;
  r24::ComboPopupState popup;
};

std::mutex g_combo_slot_mutex;
PersistentComboSlot g_combo_slot;

[[nodiscard]] uint64_t HashAlertSignature(std::string_view kind, std::string_view summary, size_t count) noexcept {
  uint64_t h = 14695981039346656037ull;
  const auto mix = [&h](std::string_view sv) {
    for (unsigned char c : sv) {
      h ^= c;
      h *= 1099511628211ull;
    }
    h ^= 0xFFu;
    h *= 1099511628211ull;
  };
  mix(kind);
  mix(summary);
  h ^= static_cast<uint64_t>(count);
  h *= 1099511628211ull;
  return h;
}

constexpr float CAP_W_HERO = 258.f;
constexpr float CAP_W_EVEN = 244.f;
constexpr float CAP_W_SHAPE = 174.f;
constexpr float PASS_PILL_W = 26.f;

[[nodiscard]] ImU32 Col(r24::Rgba c) noexcept {
  return static_cast<ImU32>(r24::ScaleAlpha(c, ImGui::GetStyle().Alpha).PackAbgr());
}

[[nodiscard]] float RowHeightPx(float s) noexcept {
  return vertical::ComputeVerticalRowHeightPx(s);
}

[[nodiscard]] float RowGapPx(float s) noexcept {
  return std::floor(r24::HOME_ROW_GAP * s);
}

void ReplaceAll(std::string* text, std::string_view from, std::string_view to) {
  if (text == nullptr || from.empty()) return;
  size_t pos = 0u;
  while ((pos = text->find(from, pos)) != std::string::npos) {
    text->replace(pos, from.size(), to);
    pos += to.size();
  }
}

[[nodiscard]] bool IsAnyMouseDragging() noexcept {
  return ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsAnyItemActive();
}

void QueueTooltip(const PageRenderContext& ctx, std::string line1, std::string line2, bool line2_warning,
                  ImVec2 anchor_min, ImVec2 anchor_max) {
  if (ctx.suppress_tooltips || ctx.tooltips == nullptr || line1.empty() || IsAnyMouseDragging()) return;
  const float pop_top = (ctx.combo_popup != nullptr && ctx.combo_popup->open) ? ctx.combo_popup->popup_top_y : 1e9f;
  ctx.tooltips->Push({
      .line1 = std::move(line1),
      .line2 = std::move(line2),
      .line2_warning = line2_warning,
      .anchor_min = anchor_min,
      .anchor_max = anchor_max,
      .dock = ctx.tip_dock,
      .surface_min = ctx.surface_min,
      .surface_max = ctx.surface_max,
      .popup_top_y = pop_top,
  });
}

[[nodiscard]] const copy::SettingCopy* PageCopy(std::string_view key) noexcept {
  return copy::FindVerticalCopy(key);
}

[[nodiscard]] r24::Rgba TextPrimary() noexcept {
  return r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark ? r24::CurrentPalette().ink : r24::COL_TEXT_PRIMARY;
}

[[nodiscard]] r24::Rgba TextSecondary() noexcept {
  return r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark ? r24::CurrentPalette().ink2 : r24::COL_TEXT_SECONDARY;
}

[[nodiscard]] r24::Rgba TextMuted() noexcept {
  return r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark ? r24::CurrentPalette().ink3 : r24::COL_TEXT_MUTED;
}

void QueueKeyTooltip(const PageRenderContext& ctx, std::string_view copy_key, bool disabled,
                     std::string_view dis_reason, std::string_view extra_note,
                     ImVec2 anchor_min, ImVec2 anchor_max) {
  const copy::SettingCopy* c = PageCopy(copy_key);
  if (c == nullptr) return;
  std::string l1(c->tip_line1);
  std::string l2(c->tip_line2);
  bool warn = false;
  if (disabled && !dis_reason.empty()) {
    l2 = std::string(dis_reason);
    warn = true;
  } else if (!extra_note.empty()) {
    l2 = std::string(extra_note);
  }
  QueueTooltip(ctx, std::move(l1), std::move(l2), warn, anchor_min, anchor_max);
}

[[nodiscard]] float ComboWidthFor(const PageRenderContext& ctx, size_t /*columns*/) noexcept {
  const float s = r24::CurrentUiScale();
  const float base = (ctx.surface == SurfaceMode::VrVertical) ? vertical::VR_CAP_WIDTH : vertical::CAP_WIDTH;
  return std::round(base * s);
}

[[nodiscard]] std::string_view SettingLabel(std::string_view key, std::string_view fallback) noexcept {
  if (const copy::SettingCopy* c = PageCopy(key)) return c->label;
  return fallback;
}

// Per-draw card/row focus tracker for Drag-Fade (lives strictly on the call stack; never persists across frames).
struct VerticalFocusStack {
  uint32_t active_card_id = 0u;
  bool in_focus_card = false;
};

VerticalFocusStack* g_current_focus_stack = nullptr;

class CardAlphaGuard {
 public:
  CardAlphaGuard(const PageRenderContext& ctx, uint32_t card_id, float* out_bg_top, float* out_bg_bot,
                 float* out_shadow_scale) {
    const bool is_focus = (ctx.opacity.drag_fading && ctx.state != nullptr && ctx.state->drag_focus_card_id == card_id);
    const r24::Palette& pal = r24::PaletteFor(ctx.settings != nullptr ? ctx.settings->ui_palette : 0u);
    const vertical::CardFadePlan plan = vertical::ResolveR231CardFadePlan(
        ctx.opacity, ctx.settings != nullptr ? ctx.settings->enabled : true, pal);
    *out_bg_top = plan.bg_top_alpha;
    *out_bg_bot = plan.bg_bot_alpha;
    *out_shadow_scale = plan.shadow_scale;
    if (plan.card_alpha_push < 0.999f) {
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * plan.card_alpha_push);
      pushed_alpha_ = true;
    }
    if (g_current_focus_stack != nullptr) {
      prev_card_id_ = g_current_focus_stack->active_card_id;
      prev_in_focus_ = g_current_focus_stack->in_focus_card;
      g_current_focus_stack->active_card_id = card_id;
      g_current_focus_stack->in_focus_card = is_focus;
    }
  }
  ~CardAlphaGuard() {
    if (g_current_focus_stack != nullptr) {
      g_current_focus_stack->active_card_id = prev_card_id_;
      g_current_focus_stack->in_focus_card = prev_in_focus_;
    }
    if (pushed_alpha_) ImGui::PopStyleVar(1);
  }
  CardAlphaGuard(const CardAlphaGuard&) = delete;
  CardAlphaGuard& operator=(const CardAlphaGuard&) = delete;

 private:
  bool pushed_alpha_ = false;
  uint32_t prev_card_id_ = 0u;
  bool prev_in_focus_ = false;
};

class RowFocusGuard {
 public:
  RowFocusGuard(const PageRenderContext& ctx, uint32_t row_id) {
    if (!ctx.opacity.drag_fading) return;
    const float current = ImGui::GetStyle().Alpha;
    const float target = vertical::R231RowAlpha(ctx.opacity, current,
        g_current_focus_stack && g_current_focus_stack->in_focus_card,
        ctx.state && ctx.state->drag_focus_row_id == row_id);
    if (target != current) {
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, target);
      pushed_ = true;
    }
  }
  ~RowFocusGuard() {
    if (pushed_) ImGui::PopStyleVar(1);
  }
  RowFocusGuard(const RowFocusGuard&) = delete;
  RowFocusGuard& operator=(const RowFocusGuard&) = delete;

 private:
  bool pushed_ = false;
};

void NoteActiveDragRow(const PageRenderContext& ctx, uint32_t row_id) {
  if (ctx.state == nullptr) return;
  ctx.state->drag_focus_row_id = row_id;
  if (g_current_focus_stack != nullptr) {
    ctx.state->drag_focus_card_id = g_current_focus_stack->active_card_id;
  }
}

void DrawSectionEyebrow(const PageRenderContext& ctx, std::string_view title) {
  const float s = r24::CurrentUiScale();
  bool pushed = false;
  if (ctx.opacity.drag_fading) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * ctx.opacity.body_group_alpha);
    pushed = true;
  } else if (ctx.opacity.split_fading) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * ctx.opacity.body_group_alpha);
    pushed = true;
  }
  const r24::FontScope font(vertical::EYEBROW_FONT_PX);
  const ImVec2 pos = r24::SnapPos(ImGui::GetCursorScreenPos());
  const float top_pad = std::round(2.f * s);
  const float left_pad = std::round(vertical::EYEBROW_PAD_LEFT * s);
  const ImVec2 tsz = ImGui::CalcTextSize(title.data(), title.data() + title.size());
  ImGui::GetWindowDrawList()->AddText(r24::SnapPos(pos.x + left_pad, pos.y + top_pad), Col(TextMuted()),
                                      title.data(), title.data() + title.size());
  // Reserve eyebrow height minus 5px bottom pull (12px ItemSpacing - 5px = 7px gap to tray below, exact S2 spec).
  const float h = std::max(1.f, top_pad + tsz.y + std::round(vertical::EYEBROW_MARGIN_BOT * s));
  ImGui::Dummy({1.f, h});
  if (pushed) ImGui::PopStyleVar(1);
}

template <typename DrawFn>
void DrawVerticalCard(const PageRenderContext& ctx, const char* id, uint32_t card_id,
                      std::string_view eyebrow, float rounding, float pad_x, float pad_y, DrawFn&& draw_fn,
                      float pad_top = -1.f, float pad_bot = -1.f) {
  if (!eyebrow.empty()) {
    DrawSectionEyebrow(ctx, eyebrow);
  }
  const float s = r24::CurrentUiScale();
  float bg_top = ctx.opacity.card_top;
  float bg_bot = ctx.opacity.card_bot;
  float shadow_scale = 1.f;
  const CardAlphaGuard guard(ctx, card_id, &bg_top, &bg_bot, &shadow_scale);
  const r24::TraySpec spec{
      .id = id,
      .size = {0.f, 0.f},
      .rounding = rounding,
      .pad_x = pad_x,
      .pad_y = pad_y,
      .pad_top = pad_top,
      .pad_bot = pad_bot,
      .draw_bg = true,
      .expect_scrollbar = false,
      .auto_height = true,
      .bg_alpha_top = bg_top,
      .bg_alpha_bot = bg_bot,
      .shadow_scale = shadow_scale,
  };
  const bool vis = r24::BeginTray(spec);
  if (vis) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, vertical::ComputeVerticalRowGapPx(s)});
    draw_fn();
    ImGui::PopStyleVar(1);
  }
  r24::EndTray(vis, spec);
}

bool DrawScopeResetIfDirty(const PageRenderContext& ctx, bool row_hovered_interactive, bool disabled, bool dirty,
                           ImVec2 row_min, ImVec2 row_max, float ctrl_width, bool* out_btn_hovered = nullptr) {
  if (out_btn_hovered != nullptr) *out_btn_hovered = false;
  if (!dirty || disabled) return false;
  const float s = r24::CurrentUiScale();
  const float row_h = row_max.y - row_min.y;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 cmin = dl->GetClipRectMin();
  const ImVec2 cmax = dl->GetClipRectMax();
  const vertical::Rect2f btn_rect = vertical::ComputeScopeResetRect(row_min.y, row_h, row_max.x, ctrl_width, s);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool popup_open =
      (ctx.combo_popup != nullptr && ctx.combo_popup->open) ||
      (ctx.state != nullptr && ctx.state->modal_was_open) ||
      ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
  const vertical::RowResetOutcome eval = vertical::EvaluateRowResetInteraction({
      .disabled = disabled,
      .dirty = dirty,
      .editing = r24::IsInlineEditActive(),
      .dragging_any = r24::AnyContinuousDragActive(),
      .popup_or_modal_open = popup_open,
      .imgui_row_hovered = row_hovered_interactive,
      .row_rect = {row_min.x, row_min.y, row_max.x, row_max.y},
      .clip_rect = {cmin.x, cmin.y, cmax.x, cmax.y},
      .button_rect = btn_rect,
      .mouse_x = mouse.x,
      .mouse_y = mouse.y,
      .left_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left, false),
      .right_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right, false),
      .allow_right_click = true,
  });
  if (eval.show_button) {
    const ImVec2 bmin{btn_rect.min_x, btn_rect.min_y};
    const ImVec2 bmax{btn_rect.max_x, btn_rect.max_y};
    const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
    const float r = std::round(vertical::ROW_RESET_ROUNDING * s);
    r24::RecordFadedRoundedHole(bmin, bmax, r);
    if (eval.button_hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        r24::DrawNeumoRecessed(dl, bmin, bmax, r, pal.recess_top, pal.recess_bot, pal, 0.75f);
      } else {
        r24::DrawNeumoRaised(dl, bmin, bmax, r, pal.ctrl_hv_top, pal.ctrl_hv_bot, pal, 0.65f);
      }
      if (out_btn_hovered != nullptr) *out_btn_hovered = true;
      QueueKeyTooltip(ctx, "RowReset", false, {}, {}, bmin, bmax);
    } else {
      r24::DrawNeumoRaised(dl, bmin, bmax, r, pal.ctrl_top, pal.ctrl_bot, pal, 0.65f);
    }
    r24::DrawResetArcIcon(dl, {(bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f},
                          vertical::ROW_RESET_ICON_SIZE * s, eval.button_hovered ? pal.ac_hi : pal.ink2);
  }
  return eval.Triggered();
}

void DrawPassSelectorStrip(const PageRenderContext& ctx, float strip_x, float row_y, float row_h,
                           float pill_w, bool read_only, bool* out_changed, float row_x, float avail_w) {
  const float s = r24::CurrentUiScale();
  const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
  const uint32_t pass_cnt = std::clamp(active.pass_count, 1u, MAX_PASSES);
  if (ctx.state->active_pass > pass_cnt) ctx.state->active_pass = pass_cnt;
  if (ctx.state->active_pass < 1u) ctx.state->active_pass = 1u;

  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const float min_strip_w = (ctx.surface == SurfaceMode::VrVertical) ? vertical::VR_CAP_WIDTH : vertical::CAP_WIDTH;
  const vertical::PassSelectorLayout layout = vertical::ComputePassSelectorLayout(
      {row_x, row_y, row_x + avail_w, row_y + row_h}, avail_w, row_x, row_y, row_h,
      pass_cnt, ctx.state->active_pass, s, min_strip_w);
  (void)strip_x;
  (void)pill_w;
  const ImVec2 smin{layout.strip_rect.min_x, layout.strip_rect.min_y};
  const ImVec2 smax{layout.strip_rect.max_x, layout.strip_rect.max_y};
  const float pill_h = layout.pill_height;
  const float pill_r = layout.pill_rounding;
  ImDrawList* dl = ImGui::GetWindowDrawList();

  std::array<bool, MAX_PASSES + 2u> hovered_flags{};
  int hovered_pill_index = -1;
  uint32_t active_pass_now = ctx.state->active_pass;
  for (uint32_t n = 1u; n <= pass_cnt; ++n) {
    const vertical::Rect2f& pr = layout.all_pill_rects[n - 1u];
    const ImVec2 pmin{pr.min_x, pr.min_y};
    const ImVec2 pmax{pr.max_x, pr.max_y};
    ImGui::PushID(static_cast<int>(n));
    ImGui::SetCursorScreenPos(pmin);
    const bool pressed = ImGui::InvisibleButton("##pass_pick", {layout.pill_width, pill_h});
    const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
    ImGui::PopID();
    hovered_flags[n - 1u] = hov;
    if (hov) {
      hovered_pill_index = static_cast<int>(n - 1u);
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      QueueTooltip(ctx, std::format("切换编辑第 {} 层参数", n), "", false, pmin, pmax);
    }
    if (pressed) {
      if (ctx.state->active_pass != n && ctx.combo_popup != nullptr) {
        ctx.combo_popup->open = false;
      }
      ctx.state->active_pass = n;
      active_pass_now = n;
    }
  }

  for (int step_idx = 0; step_idx < 2; ++step_idx) {
    const bool is_inc = (step_idx == 1);
    const bool step_dis = read_only || (is_inc ? (pass_cnt >= MAX_PASSES) : (pass_cnt <= 1u));
    const size_t slot_idx = static_cast<size_t>(pass_cnt) + static_cast<size_t>(step_idx);
    const vertical::Rect2f& pr = layout.all_pill_rects[slot_idx];
    const ImVec2 pmin{pr.min_x, pr.min_y};
    const ImVec2 pmax{pr.max_x, pr.max_y};
    ImGui::PushID(is_inc ? "p_inc" : "p_dec");
    ImGui::SetCursorScreenPos(pmin);
    ImGui::BeginDisabled(step_dis);
    const bool pressed = ImGui::InvisibleButton("##p_step", {layout.pill_width, pill_h});
    const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImGui::EndDisabled();
    ImGui::PopID();
    hovered_flags[slot_idx] = hov;
    if (!step_dis && hov) {
      hovered_pill_index = static_cast<int>(slot_idx);
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (hov) {
      QueueTooltip(ctx, std::string(is_inc ? copy::PASS_INCREASE_TIP : copy::PASS_DECREASE_TIP),
                   read_only ? "对比原厂默认模式下为只读预览" : "", read_only, pmin, pmax);
    }
    if (pressed && !step_dis) {
      if (is_inc && ctx.settings->pass_count < MAX_PASSES) {
        ++ctx.settings->pass_count;
        ctx.state->active_pass = ctx.settings->pass_count;
        if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
        if (out_changed != nullptr) *out_changed = true;
      } else if (!is_inc && ctx.settings->pass_count > 1u) {
        --ctx.settings->pass_count;
        if (ctx.state->active_pass > ctx.settings->pass_count) ctx.state->active_pass = ctx.settings->pass_count;
        if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
        if (out_changed != nullptr) *out_changed = true;
      }
    }
  }

  // Re-evaluate layout with active_pass_now and real card window bounds for exact visual alignment.
  const ImVec2 win_pos = ImGui::GetWindowPos();
  const ImVec2 win_sz = ImGui::GetWindowSize();
  const vertical::PassSelectorLayout draw_layout = vertical::ComputePassSelectorLayout(
      {win_pos.x, win_pos.y, win_pos.x + win_sz.x, win_pos.y + win_sz.y},
      avail_w, row_x, row_y, row_h, pass_cnt, active_pass_now, s, min_strip_w);
  const vertical::CardFadePlan fade_plan =
      vertical::ResolveR231CardFadePlan(ctx.opacity, ctx.settings->enabled, pal);

  if (fade_plan.use_faded_child_path) {
    const vertical::FadedCardAssembly assembled = vertical::AssembleR231PassStrip(
        draw_layout, pal, fade_plan, hovered_pill_index);
    for (const auto& h : assembled.card_holes) {
      r24::RecordFadedRoundedHole({h.min_x, h.min_y}, {h.max_x, h.max_y}, h.rounding);
    }
    r24::EmitColoredTriangles(dl, assembled.child_tris);
  } else {
    r24::DrawNeumoRaised(dl, smin, smax, draw_layout.strip_rounding, pal.ctrl_top, pal.ctrl_bot, pal, 0.65f);
    for (uint32_t n = 1u; n <= pass_cnt; ++n) {
      const vertical::Rect2f& pr = draw_layout.all_pill_rects[n - 1u];
      const ImVec2 pmin{pr.min_x, pr.min_y};
      const ImVec2 pmax{pr.max_x, pr.max_y};
      if (n == active_pass_now) {
        r24::DrawNeumoRecessed(dl, pmin, pmax, pill_r, pal.recess_top, pal.recess_bot, pal);
      } else if (hovered_flags[n - 1u]) {
        constexpr r24::Rgba hover{255, 255, 255, 8};
        r24::AddAnalyticRoundedRectFilledGrad(dl, pmin, pmax, hover, hover, pill_r);
      }
    }
    for (int step_idx = 0; step_idx < 2; ++step_idx) {
      const bool is_inc = (step_idx == 1);
      const bool step_dis = read_only || (is_inc ? (pass_cnt >= MAX_PASSES) : (pass_cnt <= 1u));
      const size_t slot_idx = static_cast<size_t>(pass_cnt) + static_cast<size_t>(step_idx);
      if (!step_dis && hovered_flags[slot_idx]) {
        const vertical::Rect2f& pr = draw_layout.all_pill_rects[slot_idx];
        constexpr r24::Rgba hover{255, 255, 255, 8};
        r24::AddAnalyticRoundedRectFilledGrad(dl, {pr.min_x, pr.min_y}, {pr.max_x, pr.max_y}, hover, hover, pill_r);
      }
    }
  }

  // Draw pass labels once over the assembled surfaces.
  {
    const r24::FontScope f12(12.f);
    for (uint32_t n = 1u; n <= pass_cnt; ++n) {
      const vertical::Rect2f& pr = draw_layout.all_pill_rects[n - 1u];
      const bool on = (n == active_pass_now);
      const bool hov = hovered_flags[n - 1u];
      const std::string num_s = std::to_string(n);
      const ImVec2 tsz = ImGui::CalcTextSize(num_s.c_str(), nullptr, false, -1.f);
      const r24::Rgba tc = on ? pal.ink : (hov ? TextPrimary() : TextMuted());
      dl->AddText(r24::SnapPos(pr.min_x + (draw_layout.pill_width - tsz.x) * 0.5f,
                               r24::ComputeOpticalTextCenterY(pr.min_y, pill_h, tsz.y, num_s)),
                  Col(tc), num_s.c_str());
    }
    for (int step_idx = 0; step_idx < 2; ++step_idx) {
      const bool is_inc = (step_idx == 1);
      const bool step_dis = read_only || (is_inc ? (pass_cnt >= MAX_PASSES) : (pass_cnt <= 1u));
      const size_t slot_idx = static_cast<size_t>(pass_cnt) + static_cast<size_t>(step_idx);
      const vertical::Rect2f& pr = draw_layout.all_pill_rects[slot_idx];
      const bool hov = hovered_flags[slot_idx];
      const r24::Rgba tc = step_dis
          ? r24::ScaleAlpha(TextMuted(), 0.28f)
          : (hov ? TextPrimary() : TextSecondary());
      const char* sym = is_inc ? "+" : "−";
      const ImVec2 tsz = ImGui::CalcTextSize(sym, nullptr, false, -1.f);
      dl->AddText(r24::SnapPos(pr.min_x + (draw_layout.pill_width - tsz.x) * 0.5f,
                               r24::ComputeOpticalTextCenterY(pr.min_y, pill_h, tsz.y, sym)),
                  Col(tc), sym);
    }
  }
}

bool DrawPassSelectorRow(const PageRenderContext& ctx, bool read_only) {
  const float s = r24::CurrentUiScale();
  bool changed = false;
  const uint32_t row_id = vertical::MakeStableControlId(0u, 0u, "RsPassStrip");
  const RowFocusGuard focus_guard(ctx, row_id);
  const float row_h = RowHeightPx(s);
  const float avail_w = std::max(1.f, r24::TrayContentAvailX());
  const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
  const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
  const uint32_t pass_cnt = std::clamp(active.pass_count, 1u, MAX_PASSES);
  const float min_strip_w = (ctx.surface == SurfaceMode::VrVertical) ? vertical::VR_CAP_WIDTH : vertical::CAP_WIDTH;
  const vertical::PassSelectorLayout layout = vertical::ComputePassSelectorLayout(
      {row_min.x, row_min.y, row_max.x, row_max.y}, avail_w, row_min.x, row_min.y, row_h,
      pass_cnt, ctx.state->active_pass, s, min_strip_w);
  const float strip_x = layout.strip_rect.min_x;

  ImGui::SetCursorScreenPos(row_min);
  ImGui::InvisibleButton("##rs_pass_lbl_hit", {std::max(10.f, strip_x - row_min.x - std::round(6.f * s)), row_h});
  const bool lbl_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  {
    const r24::FontScope f13(13.f);
    const std::string lbl_str(SettingLabel("RsPassStrip", "叠层选择"));
    const char* lbl = lbl_str.c_str();
    const ImVec2 lsz = ImGui::CalcTextSize(lbl, nullptr, false, -1.f);
    ImGui::GetWindowDrawList()->AddText(
        r24::SnapPos(row_min.x, r24::ComputeOpticalTextCenterY(row_min.y, row_h, lsz.y, lbl_str)),
        Col(lbl_hov ? TextPrimary() : TextSecondary()), lbl);
  }
  if (lbl_hov) {
    QueueKeyTooltip(ctx, "RsPassStrip", false, {}, {}, row_min, {strip_x, row_max.y});
  }

  DrawPassSelectorStrip(ctx, strip_x, row_min.y, row_h, layout.pill_width, read_only, &changed, row_min.x, avail_w);
  ImGui::SetCursorScreenPos({row_min.x, row_max.y});
  ImGui::Dummy({0.f, 0.f});
  return changed;
}

// Truncates UTF-8 text with "..." when it exceeds max_px at the current ImGui font size.
std::string EllipsizeText(std::string_view text, float max_px) {
  if (text.empty() || max_px <= 1.f) return {};
  if (ImGui::CalcTextSize(text.data(), text.data() + text.size()).x <= max_px) {
    return std::string(text);
  }
  constexpr std::string_view kEllipsis = "...";
  const float ell_w = ImGui::CalcTextSize(kEllipsis.data(), kEllipsis.data() + kEllipsis.size()).x;
  if (ell_w >= max_px) return std::string(kEllipsis);
  size_t best_end = 0u;
  size_t pos = 0u;
  while (pos < text.size()) {
    const unsigned char b = static_cast<unsigned char>(text[pos]);
    size_t step = (b < 0x80u) ? 1u : ((b & 0xE0u) == 0xC0u) ? 2u : ((b & 0xF0u) == 0xE0u) ? 3u : 4u;
    if (pos + step > text.size()) step = text.size() - pos;
    const size_t next = pos + step;
    if (ImGui::CalcTextSize(text.data(), text.data() + next).x + ell_w <= max_px) {
      best_end = next;
      pos = next;
    } else {
      break;
    }
  }
  std::string out(text.substr(0u, best_end));
  out += kEllipsis;
  return out;
}

struct PresetNameCallbackData {
  OverlayState* state = nullptr;
  bool paste_pressed = false;
};

int PresetNameInputCallback(ImGuiInputTextCallbackData* data) {
  if (data == nullptr || data->EventFlag != ImGuiInputTextFlags_CallbackEdit) return 0;
  auto* cb = static_cast<PresetNameCallbackData*>(data->UserData);
  std::string cur(data->Buf, static_cast<size_t>(std::max(0, data->BufTextLen)));
  const bool had_newline = (cur.find('\r') != std::string::npos || cur.find('\n') != std::string::npos);
  std::string next = (cb != nullptr && (cb->paste_pressed || had_newline))
      ? SanitizeLookPresetPasteText(cur)
      : cur;
  if (!(cb != nullptr && (cb->paste_pressed || had_newline))) {
    ClampLookPresetUtf8CodePoints(&next, MAX_USER_LOOK_PRESET_NAME_CODEPOINTS);
  }
  if (next != cur) {
    const size_t copy_n = std::min(next.size(), static_cast<size_t>(std::max(0, data->BufSize - 1)));
    std::memcpy(data->Buf, next.data(), copy_n);
    data->Buf[copy_n] = '\0';
    data->BufTextLen = static_cast<int>(copy_n);
    data->CursorPos = std::min(data->CursorPos, data->BufTextLen);
    data->SelectionStart = std::min(data->SelectionStart, data->BufTextLen);
    data->SelectionEnd = std::min(data->SelectionEnd, data->BufTextLen);
    data->BufDirty = true;
  }
  if (cb != nullptr && cb->state != nullptr) {
    cb->state->look_preset_ui.name_error.clear();
  }
  return 0;
}

std::string FormatCurrentPresetDisplayName(const Settings& active, const LookPresetUiState& ui) {
  if (FindBuiltinLookPreset(active.look_preset) != nullptr && active.look_preset.size() == 3u) {
    const size_t ki = (active.look_preset[0] == 'a') ? 0u : 1u;
    const size_t li = (active.look_preset[1] == '1') ? 0u : 1u;
    const size_t lv = std::min<size_t>(static_cast<size_t>(active.look_preset[2] - '0'), 2u);
    return std::format("{} {} {}", copy::preset::KIND_OPTS[ki], copy::preset::LAYER_OPTS[li], copy::preset::LEVEL_OPTS[lv]);
  }
  if (const auto uid = ParseUserLookPresetId(active.look_preset); uid.has_value()) {
    if (const UserLookPreset* u = FindUserLookPresetById(ui.user_presets, *uid); u != nullptr) {
      return u->name;
    }
  }
  return std::string(copy::preset::FOLD_CUSTOM);
}

bool DrawPresetCard(const PageRenderContext& ctx, bool read_only, float cap_width) {
  if (ctx.settings == nullptr || ctx.state == nullptr) return false;
  vertical::EnsureLookPresetBaselineCache(ctx.view, *ctx.settings, ctx.state);
  LookPresetUiState& ui = ctx.state->look_preset_ui;
  if (read_only) {
    if (ui.editing_name) vertical::CancelLookPresetNaming(ctx.state);
    if (ui.mine_popup_open) ui.mine_popup_open = false;
  }
  const float s = r24::CurrentUiScale();
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const bool folded = ctx.settings->look_preset_fold && !ui.editing_name;
  const bool dirty = !read_only && vertical::IsActiveLookPresetDirty(ctx.view, *ctx.settings, ctx.state);
  bool changed = false;

  const float pad_y = folded ? 9.f : 13.f;
  const uint32_t card_id = vertical::MakeStableControlId(0u, 0u, "core_preset_card");
  DrawVerticalCard(ctx, "##core_preset_card", card_id, {}, vertical::CARD_ROUNDING, 16.f, pad_y, [&] {
    const float row_h = RowHeightPx(s);
    const float avail_w = std::max(std::round(120.f * s), r24::TrayContentAvailX());
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Row 1: Header (.pr-head)
    {
      const uint32_t row_id = vertical::MakeStableControlId(0u, 0u, "preset_head");
      const RowFocusGuard fg(ctx, row_id);
      const ImVec2 rmin = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 rmax{rmin.x + avail_w, rmin.y + row_h};

      const float chev_w = std::round(14.f * s);
      const float gap = std::round(8.f * s);
      const float btn_gap = std::round(6.f * s);
      const float btn_pad = std::round(12.f * s);
      const float btn_r = std::round(10.f * s);
      float right_x = rmax.x - chev_w - gap;

      bool btn_interacted = false;
      bool btn_hovered = false;

      if (ui.editing_name) {
        const r24::FontScope fb(12.f);
        const float no_w = std::round(ImGui::CalcTextSize(copy::preset::BTN_CANCEL.data()).x + btn_pad * 2.f);
        const float ok_w = std::round(ImGui::CalcTextSize(copy::preset::BTN_OK.data()).x + btn_pad * 2.f);
        const float no_x = std::round(right_x - no_w);
        const float ok_x = std::round(no_x - btn_gap - ok_w);
        ImGui::SetCursorScreenPos({ok_x, rmin.y});
        const auto ok_btn = r24::CapsuleButton(
            {.id = "##pr_ok", .label = copy::preset::BTN_OK.data(), .width = ok_w, .height = row_h,
             .rounding = btn_r, .font_px = 12.f, .pad_x = btn_pad, .disabled = read_only},
            pal);
        ImGui::SetCursorScreenPos({no_x, rmin.y});
        const auto no_btn = r24::CapsuleButton(
            {.id = "##pr_no", .label = copy::preset::BTN_CANCEL.data(), .width = no_w, .height = row_h,
             .rounding = btn_r, .font_px = 12.f, .pad_x = btn_pad, .disabled = read_only},
            pal);
        btn_hovered = ok_btn.hovered || no_btn.hovered;
        if (ok_btn.changed && !read_only) {
          btn_interacted = true;
          changed |= vertical::CommitLookPresetNaming(ctx.view, ctx.settings, ctx.state);
        } else if (no_btn.changed) {
          btn_interacted = true;
          vertical::CancelLookPresetNaming(ctx.state);
        }
        right_x = ok_x - gap;
      } else if (!folded && dirty) {
        const r24::FontScope fb(12.f);
        const float sv_w = std::round(ImGui::CalcTextSize(copy::preset::BTN_SAVE.data()).x + btn_pad * 2.f);
        const float bk_w = std::round(ImGui::CalcTextSize(copy::preset::BTN_REVERT.data()).x + btn_pad * 2.f);
        const float sv_x = std::round(right_x - sv_w);
        const float bk_x = std::round(sv_x - btn_gap - bk_w);
        ImGui::SetCursorScreenPos({bk_x, rmin.y});
        const auto bk_btn = r24::CapsuleButton(
            {.id = "##pr_back", .label = copy::preset::BTN_REVERT.data(), .width = bk_w, .height = row_h,
             .rounding = btn_r, .font_px = 12.f, .pad_x = btn_pad, .disabled = read_only},
            pal);
        ImGui::SetCursorScreenPos({sv_x, rmin.y});
        const auto sv_btn = r24::CapsuleButton(
            {.id = "##pr_save", .label = copy::preset::BTN_SAVE.data(), .width = sv_w, .height = row_h,
             .rounding = btn_r, .font_px = 12.f, .pad_x = btn_pad, .disabled = read_only},
            pal);
        btn_hovered = bk_btn.hovered || sv_btn.hovered;
        if (bk_btn.hovered) {
          QueueTooltip(ctx, std::string(copy::preset::TIP_REVERT), "", false, bk_btn.rect_min, bk_btn.rect_max);
        } else if (sv_btn.hovered) {
          QueueTooltip(ctx, std::string(copy::preset::TIP_SAVE_L1), std::string(copy::preset::TIP_SAVE_L2), false,
                       sv_btn.rect_min, sv_btn.rect_max);
        }
        if (bk_btn.changed && !read_only) {
          btn_interacted = true;
          changed |= vertical::ApplyLookPresetRevert(ctx.view, ctx.settings, ctx.state);
        } else if (sv_btn.changed && !read_only) {
          btn_interacted = true;
          if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
          vertical::BeginLookPresetNaming(ctx.view, *ctx.settings, ctx.state, /*always_fresh_name=*/false);
        }
        const ImVec2 msz = ImGui::CalcTextSize(copy::preset::DIRTY_MARK.data());
        const float mx = std::round(bk_x - gap - msz.x);
        dl->AddText(r24::SnapPos(mx, r24::ComputeOpticalTextCenterY(rmin.y, row_h, msz.y, copy::preset::DIRTY_MARK)),
                    Col(pal.ac_hi), copy::preset::DIRTY_MARK.data());
        right_x = mx - gap;
      }

      // Header clickable strip (never overlaps action buttons).
      const bool has_head_btns = ui.editing_name || (!folded && dirty);
      bool head_clicked = false;
      bool head_hov = false;
      if (has_head_btns) {
        const float left_hit_w = std::max(10.f, right_x - rmin.x);
        ImGui::SetCursorScreenPos(rmin);
        const bool left_clicked = ImGui::InvisibleButton("##pr_head_hit", {left_hit_w, row_h});
        const bool left_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        const float right_hit_w = chev_w + gap;
        ImGui::SetCursorScreenPos({rmax.x - right_hit_w, rmin.y});
        const bool right_clicked = ImGui::InvisibleButton("##pr_head_chev_hit", {right_hit_w, row_h});
        const bool right_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        head_clicked = (left_clicked || right_clicked) && !btn_interacted && !btn_hovered;
        head_hov = (left_hov || right_hov) && !btn_hovered;
      } else {
        ImGui::SetCursorScreenPos(rmin);
        head_clicked = ImGui::InvisibleButton("##pr_head_hit", {avail_w, row_h}) && !btn_interacted && !btn_hovered;
        head_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !btn_hovered;
      }
      if (head_hov && !ui.editing_name && !read_only) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      if (head_clicked && !ui.editing_name && !read_only) {
        ctx.settings->look_preset_fold = !ctx.settings->look_preset_fold;
        ui.mine_popup_open = false;
        ui.mine_popup_just_opened = false;
        if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
        changed = true;
      }
      if (head_hov && !ui.editing_name) {
        QueueTooltip(ctx, std::string(folded ? copy::preset::TIP_OPEN : copy::preset::TIP_FOLD),
                     read_only ? "对比原厂默认模式下为只读预览" : "", read_only, rmin, rmax);
      }

      float left_end = rmin.x;
      {
        const r24::FontScope f13(13.f);
        const ImVec2 tsz = ImGui::CalcTextSize(copy::preset::CARD_TITLE.data());
        const r24::Rgba title_col = read_only ? r24::ScaleAlpha(pal.ink, vertical::DISABLED_ROW_ALPHA) : pal.ink;
        dl->AddText(r24::SnapPos(rmin.x, r24::ComputeOpticalTextCenterY(rmin.y, row_h, tsz.y, copy::preset::CARD_TITLE)),
                    Col(title_col), copy::preset::CARD_TITLE.data());
        left_end = rmin.x + tsz.x + gap;
      }

      if (folded) {
        float summary_right = rmax.x - chev_w - gap;
        if (dirty) {
          const r24::FontScope f12(12.f);
          const ImVec2 msz = ImGui::CalcTextSize(copy::preset::DIRTY_MARK.data());
          const float mx = std::round(summary_right - msz.x);
          dl->AddText(r24::SnapPos(mx, r24::ComputeOpticalTextCenterY(rmin.y, row_h, msz.y, copy::preset::DIRTY_MARK)),
                      Col(pal.ac_hi), copy::preset::DIRTY_MARK.data());
          summary_right = mx - gap;
        }
        const r24::FontScope f13(13.f);
        const std::string now_full = FormatCurrentPresetDisplayName(*ctx.settings, ui);
        const float max_now_w = std::max(10.f, summary_right - left_end);
        const std::string now_fit = EllipsizeText(now_full, max_now_w);
        const ImVec2 nsz = ImGui::CalcTextSize(now_fit.c_str());
        const r24::Rgba now_col = read_only ? r24::ScaleAlpha(pal.ink, vertical::DISABLED_ROW_ALPHA) : pal.ink;
        dl->AddText(r24::SnapPos(summary_right - nsz.x, r24::ComputeOpticalTextCenterY(rmin.y, row_h, nsz.y, now_fit)),
                    Col(now_col), now_fit.c_str());
      }

      // Right chevron (up when expanded, down when folded).
      const ImVec2 chev_c{rmax.x - chev_w * 0.5f, rmin.y + row_h * 0.5f};
      const r24::Rgba chev_col = (head_hov && !ui.editing_name && !read_only) ? pal.ink : pal.ink3;
      r24::DrawChevronIcon(dl, chev_c, s, chev_col, /*up=*/!folded);

      ImGui::SetCursorScreenPos({rmin.x, rmax.y});
      ImGui::Dummy({0.f, 0.f});
    }

    if (folded) return;

    const bool is_builtin = (FindBuiltinLookPreset(ctx.settings->look_preset) != nullptr && ctx.settings->look_preset.size() == 3u);
    const int kind_sel = is_builtin ? (ctx.settings->look_preset[0] == 'a' ? 0 : 1) : -1;
    const int layer_sel = is_builtin ? (ctx.settings->look_preset[1] == '1' ? 0 : 1) : -1;
    const int level_sel = is_builtin ? static_cast<int>(ctx.settings->look_preset[2] - '0') : -1;
    const float actual_cap_w = std::round(std::min(cap_width, std::max(std::round(96.f * s), avail_w - std::round(76.f * s))));
    const std::string_view ro_why = read_only ? "对比原厂默认模式下为只读预览" : std::string_view{};

    const auto draw_preset_seg = [&](const char* id_key, std::string_view lbl,
                                     std::span<const std::string_view> opts,
                                     std::span<const copy::OptionTip> tips,
                                     int sel, int part_kind) {
      const uint32_t row_id = vertical::MakeStableControlId(0u, 0u, id_key);
      const RowFocusGuard fg(ctx, row_id);
      const ImVec2 rmin = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 rmax{rmin.x + avail_w, rmin.y + row_h};
      ImGui::PushID(static_cast<int>(row_id));
      ImGui::SetCursorScreenPos(rmin);
      ImGui::InvisibleButton("##pr_seg_lbl", {std::max(10.f, avail_w - actual_cap_w), row_h});
      const bool lbl_hov_int = !read_only && ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      ImGui::SetCursorScreenPos({rmax.x - actual_cap_w, rmin.y});
      const r24::SegmentedResult seg = r24::SegmentedCapsule("##pr_seg", opts, sel, pal, actual_cap_w, read_only);
      ImGui::SetCursorScreenPos({rmin.x, rmax.y});
      ImGui::Dummy({0.f, 0.f});
      if (read_only) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
      {
        const r24::FontScope f13(13.f);
        const ImVec2 lsz = ImGui::CalcTextSize(lbl.data(), lbl.data() + lbl.size());
        const bool hot = !read_only && (lbl_hov_int || seg.hovered_interactive);
        dl->AddText(r24::SnapPos(rmin.x, r24::ComputeOpticalTextCenterY(rmin.y, row_h, lsz.y, lbl)),
                    Col(hot ? TextPrimary() : TextSecondary()), lbl.data(), lbl.data() + lbl.size());
      }
      if (read_only) ImGui::PopStyleVar(1);
      ImGui::PopID();
      if (seg.hovered >= 0 && static_cast<size_t>(seg.hovered) < tips.size()) {
        const auto& tip = tips[static_cast<size_t>(seg.hovered)];
        QueueTooltip(ctx, std::string(tip.tip_line1),
                     read_only ? std::string(ro_why) : std::string(tip.tip_line2),
                     read_only, seg.hovered_min, seg.hovered_max);
      }
      if (seg.clicked >= 0 && !read_only) {
        if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
        changed |= vertical::ApplyBuiltinPresetPartClick(ctx.view, ctx.settings, ctx.state, part_kind, seg.clicked);
      }
    };

    draw_preset_seg("pr_kind", copy::preset::ROW_KIND, copy::preset::KIND_OPTS, copy::preset::KIND_TIPS, kind_sel, 0);
    draw_preset_seg("pr_layer", copy::preset::ROW_LAYERS, copy::preset::LAYER_OPTS, copy::preset::LAYER_TIPS, layer_sel, 1);
    draw_preset_seg("pr_level", copy::preset::ROW_LEVEL, copy::preset::LEVEL_OPTS, copy::preset::LEVEL_TIPS, level_sel, 2);

    {
      const uint32_t row_id = vertical::MakeStableControlId(0u, 0u, ui.editing_name ? "pr_name_row" : "pr_mine_row");
      const RowFocusGuard fg(ctx, row_id);
      const ImVec2 rmin = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 rmax{rmin.x + avail_w, rmin.y + row_h};
      const ImVec2 field_min{rmax.x - actual_cap_w, rmin.y};
      ImGui::PushID(static_cast<int>(row_id));

      if (ui.editing_name) {
        ImGui::SetCursorScreenPos(rmin);
        ImGui::InvisibleButton("##pr_name_lbl", {std::max(10.f, avail_w - actual_cap_w - std::round(6.f * s)), row_h});
        r24::DrawTrayField(dl, field_min, rmax, 10.f * s, pal, /*recessed=*/true);

        const bool modal_active =
            (vertical::ActiveConfirmModalKind(*ctx.state) != vertical::ConfirmModalKind::None) ||
            ctx.state->modal_was_open;
        bool submitted = false;
        {
          const r24::FontScope in_font(12.f);
          const float real_font_h = ImGui::GetFontSize();
          const float pad_y = std::max(0.f, std::floor((row_h - real_font_h) * 0.5f));
          const float frame_h = real_font_h + pad_y * 2.f;
          const float field_y = std::floor(rmin.y + std::max(0.f, (row_h - frame_h) * 0.5f));
          ImGui::SetCursorScreenPos({field_min.x, field_y});
          ImGui::SetNextItemWidth(actual_cap_w);
          ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::round(10.f * s));
          ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {std::round(11.f * s), pad_y});
          ImGui::PushStyleColor(ImGuiCol_FrameBg, 0u);
          ImGui::PushStyleColor(ImGuiCol_Text, Col(TextPrimary()));
          ImGui::PushStyleColor(ImGuiCol_TextDisabled, Col(TextMuted()));
          ImGui::PushStyleColor(ImGuiCol_InputTextCursor, Col(pal.ac_hi));

          const bool focus_now = !modal_active && std::exchange(ui.focus_name_next_frame, false);
          if (focus_now) {
            ImGui::SetKeyboardFocusHere(0);
          }
          PresetNameCallbackData cb_data{
              .state = ctx.state,
              .paste_pressed = ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false),
          };
          const ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue |
                                            ImGuiInputTextFlags_CallbackEdit |
                                            (focus_now ? ImGuiInputTextFlags_AutoSelectAll : ImGuiInputTextFlags_None);
          submitted = ImGui::InputTextWithHint(
              "##pr_name_in", copy::preset::INPUT_HINT.data(), ui.name_buf.data(), ui.name_buf.size(),
              flags, &PresetNameInputCallback, &cb_data);
          const bool active_here = ImGui::IsItemActive() || ui.editing_name;
          ctx.state->page_text_input_active = active_here;
          g_last_text_input_active.store(active_here, std::memory_order_relaxed);
          ImGui::PopStyleColor(4);
          ImGui::PopStyleVar(2);
        }

        if (!modal_active && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
          vertical::CancelLookPresetNaming(ctx.state);
        } else if (!modal_active && submitted) {
          changed |= vertical::CommitLookPresetNaming(ctx.view, ctx.settings, ctx.state);
        }

        if (ui.editing_name && !ui.name_error.empty() && ctx.tooltips != nullptr) {
          ctx.tooltips->Push({
              .line1 = ui.name_error,
              .line2 = {},
              .line2_warning = true,
              .immediate_warning = true,
              .anchor_min = field_min,
              .anchor_max = rmax,
              .dock = ctx.tip_dock,
              .surface_min = ctx.surface_min,
              .surface_max = ctx.surface_max,
              .popup_top_y = 1e9f,
          });
        }

        const r24::FontScope f13(13.f);
        const ImVec2 lsz = ImGui::CalcTextSize(copy::preset::ROW_NAME.data());
        dl->AddText(r24::SnapPos(rmin.x, r24::ComputeOpticalTextCenterY(rmin.y, row_h, lsz.y, copy::preset::ROW_NAME)),
                    Col(TextPrimary()), copy::preset::ROW_NAME.data());
      } else {
        ImGui::SetCursorScreenPos(rmin);
        ImGui::InvisibleButton("##pr_mine_lbl", {std::max(10.f, avail_w - actual_cap_w), row_h});
        const bool lbl_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        const bool lbl_hov_int = !read_only && ImGui::IsItemHovered(ImGuiHoveredFlags_None);

        ImGui::SetCursorScreenPos(field_min);
        ImGui::BeginDisabled(read_only);
        const bool btn_clicked = ImGui::InvisibleButton("##pr_mine_drop", {actual_cap_w, row_h});
        const bool btn_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        const bool btn_hov_int = !read_only && ImGui::IsItemHovered(ImGuiHoveredFlags_None);
        ImGui::EndDisabled();
        if (btn_hov_int) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

        const auto active_uid = ParseUserLookPresetId(ctx.settings->look_preset);
        const UserLookPreset* active_user = active_uid.has_value()
            ? FindUserLookPresetById(ui.user_presets, *active_uid) : nullptr;
        const std::string display_lbl = active_user != nullptr
            ? active_user->name
            : std::string(ui.user_presets.empty() ? copy::preset::MINE_EMPTY : copy::preset::MINE_UNSELECTED);

        const float drop_r = std::round(10.f * s);
        float parent_group_alpha = 1.f;
        r24::Rgba parent_card_top{};
        r24::Rgba parent_card_bot{};
        const bool parent_faded = r24::ParentTrayIsFadedGroup(&parent_group_alpha, &parent_card_top, &parent_card_bot);
        if (parent_faded) {
          r24::RecordFadedRoundedHole(field_min, rmax, drop_r);
        }
        if (read_only) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
        if (parent_faded) {
          const float cur_alpha = ImGui::GetStyle().Alpha;
          const float child_local = std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f);
          const r24::Rgba top_c = ui.mine_popup_open ? pal.recess_top : (btn_hov_int ? pal.ctrl_hv_top : pal.ctrl_top);
          const r24::Rgba bot_c = ui.mine_popup_open ? pal.recess_bot : (btn_hov_int ? pal.ctrl_hv_bot : pal.ctrl_bot);
          std::vector<vertical::ColoredTri2f> btn_tris;
          vertical::BuildFadedRoundedControlTriangles(
              {field_min.x, field_min.y, rmax.x, rmax.y}, drop_r, top_c, bot_c,
              parent_group_alpha, true, parent_card_top, parent_card_bot, child_local, nullptr, &btn_tris);
          r24::EmitColoredTriangles(dl, btn_tris);
        } else if (ui.mine_popup_open) {
          r24::DrawNeumoRecessed(dl, field_min, rmax, drop_r, pal.recess_top, pal.recess_bot, pal);
        } else {
          r24::DrawNeumoRaised(dl, field_min, rmax, drop_r,
                               btn_hov_int ? pal.ctrl_hv_top : pal.ctrl_top,
                               btn_hov_int ? pal.ctrl_hv_bot : pal.ctrl_bot, pal, 0.72f);
        }
        {
          const r24::FontScope f12(12.f);
          const float txt_pad_l = std::round(12.f * s);
          const float txt_pad_r = std::round(24.f * s);
          const std::string fit = EllipsizeText(display_lbl, std::max(10.f, actual_cap_w - txt_pad_l - txt_pad_r));
          const ImVec2 tsz = ImGui::CalcTextSize(fit.c_str());
          const r24::Rgba tc = (active_user != nullptr) ? pal.ink : pal.ink3;
          dl->AddText(r24::SnapPos(field_min.x + txt_pad_l, r24::ComputeOpticalTextCenterY(field_min.y, row_h, tsz.y, fit)),
                      Col(tc), fit.c_str());
        }
        r24::DrawChevronIcon(dl, {rmax.x - std::round(13.f * s), rmin.y + row_h * 0.5f}, s * 0.85f,
                             btn_hov_int || ui.mine_popup_open ? pal.ink : pal.ink3, ui.mine_popup_open);
        {
          const r24::FontScope f13(13.f);
          const ImVec2 lsz = ImGui::CalcTextSize(copy::preset::ROW_MINE.data());
          const bool hot = !read_only && (lbl_hov_int || btn_hov_int || ui.mine_popup_open);
          dl->AddText(r24::SnapPos(rmin.x, r24::ComputeOpticalTextCenterY(rmin.y, row_h, lsz.y, copy::preset::ROW_MINE)),
                      Col(hot ? TextPrimary() : TextSecondary()), copy::preset::ROW_MINE.data());
        }
        if (read_only) ImGui::PopStyleVar(1);

        ui.mine_anchor_min = {field_min.x, field_min.y};
        ui.mine_anchor_max = {rmax.x, rmax.y};
        ui.mine_popup_owner_seen = true;

        if (btn_clicked && !read_only) {
          if (ui.mine_popup_open) {
            ui.mine_popup_open = false;
            ui.mine_popup_just_opened = false;
          } else {
            if (ctx.combo_popup != nullptr) ctx.combo_popup->open = false;
            vertical::RefreshUserLookPresetsFromDisk(ctx.view, ctx.state);
            ui.mine_popup_open = true;
            ui.mine_popup_just_opened = true;
          }
        }
        if ((lbl_hov || btn_hov) && !ui.mine_popup_open) {
          QueueTooltip(ctx, std::string(copy::preset::TIP_MINE_L1),
                       read_only ? std::string(ro_why) : std::string(copy::preset::TIP_MINE_L2),
                       read_only, rmin, rmax);
        }
      }

      ImGui::SetCursorScreenPos({rmin.x, rmax.y});
      ImGui::Dummy({0.f, 0.f});
      ImGui::PopID();
    }
  }, pad_y, pad_y);

  return changed;
}

// Renders a standard row with left label and right-aligned SwitchPill.
bool DrawSwitchRow(const PageRenderContext& ctx, std::string_view key, bool* value, bool default_value,
                   bool disabled, std::string_view dis_reason = {}, std::string_view extra_note = {},
                   bool show_scope_reset = false, bool* out_scope_reset = nullptr,
                   float scope_reset_ctrl_w = 0.f) {
  const uint32_t row_id = vertical::MakeStableControlId(ctx.state->active_tab, ctx.state->active_pass, key);
  const RowFocusGuard focus_guard(ctx, row_id);
  const float s = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s);
  const std::string label_str(SettingLabel(key, key));
  const float avail_w = std::max(std::round(120.f * s), r24::TrayContentAvailX());
  const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
  const float sw_w = std::round(44.f * s);
  const float sw_h = std::round(22.f * s);

  ImGui::PushID(static_cast<int>(row_id));
  ImGui::SetCursorScreenPos(row_min);
  ImGui::InvisibleButton("##sw_row_lbl", {std::max(10.f, avail_w - sw_w), row_h});
  const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool lbl_hovered_interactive = !disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_None);

  ImGui::SetCursorScreenPos(r24::SnapPos(row_max.x - sw_w, row_min.y + (row_h - sw_h) * 0.5f));
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const r24::WidgetResult sw = r24::SwitchPill("##sw", value, default_value, pal, disabled);

  ImGui::SetCursorScreenPos({row_min.x, row_max.y});
  ImGui::Dummy({0.f, 0.f});

  const bool row_hovered_interactive = lbl_hovered_interactive || sw.hovered_interactive;
  const bool row_hovered = lbl_hovered || sw.hovered;
  const float reset_col_w = (vertical::PHASE_KEEP_FACES_RESET_USES_CAP_WIDTH && scope_reset_ctrl_w > 0.f)
      ? std::round(std::min(scope_reset_ctrl_w, std::max(sw_w, avail_w - std::round(76.f * s))))
      : sw_w;
  bool rst_hov = false;
  if (show_scope_reset && DrawScopeResetIfDirty(ctx, row_hovered_interactive, disabled, *value != default_value,
                                                row_min, row_max, reset_col_w, &rst_hov)) {
    if (out_scope_reset != nullptr) *out_scope_reset = true;
  }

  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
  }
  const r24::FontScope font(13.f);
  const ImVec2 lsz = ImGui::CalcTextSize(label_str.c_str(), nullptr, false, -1.f);
  const ImU32 lbl_col = Col(row_hovered_interactive && !disabled ? TextPrimary() : TextSecondary());
  ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x,
      r24::ComputeTextCenterY(r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark, row_min.y, row_h, lsz.y, label_str)),
      lbl_col, label_str.c_str());
  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::PopID();

  if (row_hovered && !rst_hov) {
    QueueKeyTooltip(ctx, key, disabled, dis_reason, extra_note, row_min, row_max);
  }
  return sw.changed;
}

// Renders a standard row with left label and right-aligned SegmentedCapsule.
int DrawSegRow(const PageRenderContext& ctx, std::string_view key, std::span<const std::string_view> options,
               int selected, float cap_width, bool disabled, std::span<const std::string_view> opt_dis_reasons,
               std::span<const copy::OptionTip> per_option_tips, std::string_view row_dis_reason = {},
               std::string_view extra_note = {}, std::span<const size_t> display_order = {},
               bool localize_reasons = false, bool scope_dirty = false, bool* out_scope_reset = nullptr) {
  const uint32_t row_id = vertical::MakeStableControlId(ctx.state->active_tab, ctx.state->active_pass, key);
  const RowFocusGuard focus_guard(ctx, row_id);
  const float s = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s);
  const auto label = SettingLabel(key, key);
  const float avail_w = std::max(std::round(120.f * s), r24::TrayContentAvailX());
  const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
  const float actual_cap_w = std::round(std::min(cap_width, std::max(std::round(96.f * s), avail_w - std::round(76.f * s))));

  ImGui::PushID(static_cast<int>(row_id));
  ImGui::SetCursorScreenPos(row_min);
  ImGui::InvisibleButton("##seg_row_lbl", {std::max(10.f, avail_w - actual_cap_w), row_h});
  const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool lbl_hovered_interactive = !disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_None);

  ImGui::SetCursorScreenPos({row_max.x - actual_cap_w, row_min.y});
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const r24::SegmentedResult seg = r24::SegmentedCapsule(
      "##seg", options, selected, pal, actual_cap_w, disabled, opt_dis_reasons, display_order);

  ImGui::SetCursorScreenPos({row_min.x, row_max.y});
  ImGui::Dummy({0.f, 0.f});

  const bool row_hovered_interactive = lbl_hovered_interactive || seg.hovered_interactive;
  bool rst_hov = false;
  if (scope_dirty && DrawScopeResetIfDirty(ctx, row_hovered_interactive, disabled, true,
                                           row_min, row_max, actual_cap_w, &rst_hov)) {
    if (out_scope_reset != nullptr) *out_scope_reset = true;
  }

  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
  }
  const r24::FontScope font(13.f);
  const char* label_end = label.data() + label.size();
  const ImVec2 lsz = ImGui::CalcTextSize(label.data(), label_end);
  const ImU32 lbl_col = Col(row_hovered_interactive && !disabled ? TextPrimary() : TextSecondary());
  ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x,
      r24::ComputeTextCenterY(r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark, row_min.y, row_h, lsz.y, label)),
      lbl_col, label.data(), label_end);
  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::PopID();

  if (!rst_hov) {
    if (seg.hovered >= 0) {
      const size_t idx = static_cast<size_t>(seg.hovered);
      const std::string_view opt_why = (idx < opt_dis_reasons.size()) ? opt_dis_reasons[idx] : std::string_view{};
      if (!opt_why.empty()) {
        QueueTooltip(ctx, std::format("{}在此处不可选", options[idx]),
                     localize_reasons ? LocalizeReasonZh(opt_why) : std::string(opt_why), true,
                     seg.hovered_min, seg.hovered_max);
      } else if (disabled && !row_dis_reason.empty()) {
        QueueKeyTooltip(ctx, key, true, localize_reasons ? LocalizeReasonZh(row_dis_reason) : row_dis_reason, {},
                        seg.hovered_min, seg.hovered_max);
      } else if (idx < per_option_tips.size() && !per_option_tips[idx].tip_line1.empty()) {
        const std::string_view l2 = !extra_note.empty() ? extra_note : per_option_tips[idx].tip_line2;
        QueueTooltip(ctx, std::string(per_option_tips[idx].tip_line1), std::string(l2), false,
                     seg.hovered_min, seg.hovered_max);
      } else {
        QueueKeyTooltip(ctx, key, disabled, row_dis_reason, extra_note, seg.hovered_min, seg.hovered_max);
      }
    } else if (lbl_hovered) {
      QueueKeyTooltip(ctx, key, disabled,
                      localize_reasons && disabled ? LocalizeReasonZh(row_dis_reason) : row_dis_reason,
                      extra_note, row_min, row_max);
    }
  }
  return rst_hov ? -1 : seg.clicked;
}

// Renders a standard row with left label and right-aligned ComboCapsule.
r24::ComboResult DrawComboRow(const PageRenderContext& ctx, std::string_view key,
                              std::span<const std::string_view> options, int selected, float cap_width,
                              bool disabled, std::span<const std::string_view> opt_dis_reasons = {},
                              std::span<const copy::OptionTip> per_option_tips = {},
                              std::string_view dis_reason = {}, std::string_view extra_note = {},
                              std::string (*localize_reason)(std::string_view) = nullptr,
                              bool scope_dirty = false, bool* out_scope_reset = nullptr) {
  const uint32_t row_id = vertical::MakeStableControlId(ctx.state->active_tab, ctx.state->active_pass, key);
  const RowFocusGuard focus_guard(ctx, row_id);
  const float s = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s);
  const auto label = SettingLabel(key, key);
  const float avail_w = std::max(std::round(120.f * s), r24::TrayContentAvailX());
  const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
  const float actual_cap_w = std::round(std::min(cap_width, std::max(std::round(96.f * s), avail_w - std::round(76.f * s))));

  std::array<std::string_view, 8> t1{};
  std::array<std::string_view, 8> t2{};
  const size_t n = std::min<size_t>(options.size(), 8u);
  for (size_t i = 0u; i < n && i < per_option_tips.size(); ++i) {
    t1[i] = per_option_tips[i].tip_line1;
    t2[i] = per_option_tips[i].tip_line2;
  }

  ImGui::PushID(static_cast<int>(row_id));
  ImGui::SetCursorScreenPos(row_min);
  ImGui::InvisibleButton("##cmb_row_lbl", {std::max(10.f, avail_w - actual_cap_w), row_h});
  const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool lbl_hovered_interactive = !disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_None);

  ImGui::SetCursorScreenPos({row_max.x - actual_cap_w, row_min.y});
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const bool open_upward = false;
  r24::ComboResult cmb = r24::ComboCapsule(
      "##cmb", options, selected, ctx.combo_popup, pal, actual_cap_w, disabled, {}, open_upward,
      opt_dis_reasons, std::span<const std::string_view>(t1.data(), n), std::span<const std::string_view>(t2.data(), n),
      localize_reason);

  ImGui::SetCursorScreenPos({row_min.x, row_max.y});
  ImGui::Dummy({0.f, 0.f});

  const bool row_hovered_interactive = lbl_hovered_interactive || cmb.hovered_interactive;
  bool rst_hov = false;
  if (scope_dirty && DrawScopeResetIfDirty(ctx, row_hovered_interactive, disabled, true,
                                           row_min, row_max, actual_cap_w, &rst_hov)) {
    if (out_scope_reset != nullptr) *out_scope_reset = true;
    cmb.changed = false;
  }

  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
  }
  const r24::FontScope font(13.f);
  const char* label_end = label.data() + label.size();
  const ImVec2 lsz = ImGui::CalcTextSize(label.data(), label_end);
  const ImU32 lbl_col = Col(row_hovered_interactive && !disabled ? TextPrimary() : TextSecondary());
  ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x,
      r24::ComputeTextCenterY(r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark, row_min.y, row_h, lsz.y, label)),
      lbl_col, label.data(), label_end);
  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::PopID();

  if ((lbl_hovered || cmb.hovered) && !rst_hov) {
    QueueKeyTooltip(ctx, key, disabled, dis_reason, extra_note, row_min, row_max);
  }
  return cmb;
}

// Renders a SilkTrack row bound to a float value with optional display scale (e.g. 100.f for 0..1 -> 0..100%).
r24::WidgetResult DrawFloatSilkRow(const PageRenderContext& ctx, std::string_view key, float* storage,
                                   float min_ui, float slider_max_ui, float manual_max_ui, float default_ui,
                                   float scale, int decimals, const char* unit, bool bidirectional,
                                   bool special_zero_snap, bool always_clamp, bool wide_value,
                                   bool disabled, std::string_view dis_reason = {},
                                   const char* special_zero_label = "自动", float label_w = vertical::LABEL_WIDTH,
                                   bool /*shape_home*/ = false, uint32_t pass_scope = 0u,
                                   float anchor_ratio = 0.5f, std::string_view extra_note = {},
                                   float zero_anchor_ui = -1e9f) {
  const uint32_t eff_pass = pass_scope > 0u ? pass_scope : ctx.state->active_pass;
  const uint32_t row_id = vertical::MakeStableControlId(ctx.state->active_tab, eff_pass, key);
  const RowFocusGuard focus_guard(ctx, row_id);
  const float s = r24::CurrentUiScale();
  float ui_val = (*storage) * scale;
  if (special_zero_snap && *storage <= 0.f) ui_val = 0.f;

  ImGui::PushID(static_cast<int>(row_id));
  const r24::SilkTrackSpec spec{
      .id = "##silk",
      .label = SettingLabel(key, key).data(),
      .min_val = min_ui,
      .slider_max = slider_max_ui,
      .manual_max = manual_max_ui,
      .default_val = default_ui,
      .zero_anchor = bidirectional ? (zero_anchor_ui > -1e8f ? zero_anchor_ui : default_ui) : 0.f,
      .anchor_ratio = anchor_ratio,
      .bidirectional = bidirectional,
      .special_zero_snap = special_zero_snap,
      .always_clamp = always_clamp,
      .wide_value = wide_value,
      .disabled = disabled,
      .show_row_reset = true,
      .decimals = decimals,
      .unit = unit,
      .special_zero_label = special_zero_label,
      .label_width = std::round(label_w * s),
      .row_height = RowHeightPx(s),
      .value_width = std::round((wide_value ? vertical::WIDE_VAL_WIDTH : vertical::VAL_WIDTH) * s),
  };
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  r24::WidgetResult res = r24::SilkTrack(spec, &ui_val, pal);
  ImGui::PopID();

  const uint32_t card_id = (g_current_focus_stack != nullptr) ? g_current_focus_stack->active_card_id : 0u;
  const vertical::FloatSliderRowOutcome applied = vertical::ApplyFloatSliderRowOutcome(
      res.changed, res.active_hold, disabled, ui_val, scale, row_id, card_id, storage, ctx.state);
  res.changed = applied.changed;
  if (res.reset_hovered) {
    QueueKeyTooltip(ctx, "RowReset", false, {}, {}, res.reset_min, res.reset_max);
  } else if (res.hovered && !res.active_hold) {
    QueueKeyTooltip(ctx, key, disabled, dis_reason, extra_note, res.rect_min, res.rect_max);
  }
  return res;
}

// Helper for ResolutionMode + inline ResolutionScale row (used by Pass 1 Core and Pass 2+ split groups).
bool DrawResolutionRow(const PageRenderContext& ctx, std::string_view mode_key, std::string_view scale_key,
                       ResolutionMode* mode, float* scale_pct, bool* scale_held,
                       float cap_width, bool setup_row, bool read_only, StageGroup stage_group = StageGroup::None) {
  std::array<std::string_view, 6> opts{};
  std::array<std::string_view, 6> opt_why{};
  std::array<std::string_view, 6> opt_t1{};
  std::array<std::string_view, 6> opt_t2{};

  const size_t stored_idx = std::min(static_cast<size_t>(*mode), size_t{5u});
  const size_t shown_idx = setup_row ? static_cast<size_t>(ctx.view.setup.resolution) : stored_idx;
  for (size_t i = 0u; i < 6u; ++i) {
    opts[i] = copy::RESOLUTION_OPT_TIPS[i].label;
    opt_t1[i] = copy::RESOLUTION_OPT_TIPS[i].tip_line1;
    opt_t2[i] = copy::RESOLUTION_OPT_TIPS[i].tip_line2;
    const OptionState& st_opt = ctx.view.setup.resolution_options[i];
    if (!st_opt.why.empty() && (setup_row || ctx.view.setup.stopped || i != shown_idx)) {
      opt_why[i] = st_opt.why;
    }
  }

  char saved_buf[128];
  std::string_view saved_note;
  if (shown_idx != stored_idx &&
      (ctx.view.setup.resolution_options[stored_idx].why.empty() ||
       ctx.view.setup.resolution_options[stored_idx].temporary)) {
    std::snprintf(saved_buf, sizeof(saved_buf), "已保存偏好：%.*s（可用时将自动恢复）",
                  static_cast<int>(opts[stored_idx].size()), opts[stored_idx].data());
    saved_note = saved_buf;
  }

  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const bool open_upward = false;
  const bool is_custom = (*mode == ResolutionMode::CUSTOM);
  const bool group_dirty = (stage_group != StageGroup::None) && IsStageGroupResolutionDirty(stage_group, *ctx.settings);

  if (!is_custom) {
    bool scope_reset = false;
    const r24::ComboResult cmb = DrawComboRow(
        ctx, mode_key, opts, static_cast<int>(shown_idx), cap_width, read_only, opt_why,
        copy::RESOLUTION_OPT_TIPS, {}, saved_note, LocalizeReasonZh, group_dirty, &scope_reset);
    if (scale_held != nullptr) *scale_held = false;
    if (scope_reset && !read_only && stage_group != StageGroup::None) {
      return ResetStageGroupResolution(stage_group, ctx.settings);
    }
    if (cmb.changed && !read_only) {
      *mode = static_cast<ResolutionMode>(cmb.selected_index);
      if (setup_row) {
        ctx.state->setup_settle.Clicked(SetupRow::RESOLUTION, static_cast<uint32_t>(cmb.selected_index));
      }
      return true;
    }
    return false;
  }

  const uint32_t row_id = vertical::MakeStableControlId(ctx.state->active_tab, ctx.state->active_pass, scale_key);
  const RowFocusGuard focus_guard(ctx, row_id);
  const float s = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s);
  const auto label = SettingLabel(mode_key, mode_key);
  const float avail_w = std::max(std::round(140.f * s), r24::TrayContentAvailX());
  const float actual_cap_w = std::round(std::min(cap_width, std::max(std::round(130.f * s), avail_w - std::round(76.f * s))));
  const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
  const float mini_cmb_w = std::round(72.f * s);
  const float inner_gap = std::round(8.f * s);
  const float mini_sl_w = std::max(std::round(80.f * s), actual_cap_w - mini_cmb_w - inner_gap);

  ImGui::PushID(static_cast<int>(row_id));
  ImGui::SetCursorScreenPos(row_min);
  ImGui::InvisibleButton("##res_lbl", {std::max(10.f, avail_w - actual_cap_w), row_h});
  const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool lbl_hovered_interactive = !read_only && ImGui::IsItemHovered(ImGuiHoveredFlags_None);

  ImGui::SetCursorScreenPos({row_max.x - actual_cap_w, row_min.y});
  const r24::ComboResult cmb = r24::ComboCapsule(
      "##res_cmb", opts, static_cast<int>(shown_idx), ctx.combo_popup, pal, mini_cmb_w, read_only,
      "自定", open_upward, opt_why, opt_t1, opt_t2, LocalizeReasonZh);

  ImGui::SetCursorScreenPos({row_max.x - mini_sl_w, row_min.y});
  float pct_val = *scale_pct;
  const r24::SilkTrackSpec sl_spec{
      .id = "##res_scale",
      .label = nullptr,
      .min_val = 25.f,
      .slider_max = 100.f,
      .manual_max = 100.f,
      .default_val = 100.f,
      .always_clamp = true,
      .disabled = read_only,
      .show_row_reset = true,
      .decimals = 0,
      .unit = "%",
      .label_width = 0.f,
      .row_height = row_h,
      .width = mini_sl_w,
      .value_width = std::round(vertical::RES_MINI_VAL_WIDTH * s),
      .gap = std::round(vertical::RES_MINI_GAP * s),
      .groove_margin = std::round(vertical::RES_MINI_GROOVE_MARGIN * s),
  };
  const r24::WidgetResult sl = r24::SilkTrack(sl_spec, &pct_val, pal);

  ImGui::SetCursorScreenPos({row_min.x, row_max.y});
  ImGui::Dummy({0.f, 0.f});

  bool scope_rst_hov = false;
  bool scope_reset = false;
  if (group_dirty && DrawScopeResetIfDirty(ctx, lbl_hovered_interactive || cmb.hovered_interactive, read_only, true,
                                           row_min, row_max, actual_cap_w, &scope_rst_hov)) {
    scope_reset = true;
  }

  if (read_only) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * vertical::DISABLED_ROW_ALPHA);
  }
  const r24::FontScope font(13.f);
  const char* label_end = label.data() + label.size();
  const ImVec2 lsz = ImGui::CalcTextSize(label.data(), label_end);
  const ImU32 lbl_col = Col((lbl_hovered || cmb.hovered || sl.hovered) && !read_only
                                ? TextPrimary()
                                : TextSecondary());
  ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x,
      r24::ComputeTextCenterY(r24::CurrentVisualStyle() == r24::VisualStyle::NeumoDark, row_min.y, row_h, lsz.y, label)),
      lbl_col, label.data(), label_end);
  if (read_only) {
    ImGui::PopStyleVar(1);
  }
  ImGui::PopID();

  if (scale_held != nullptr) {
    *scale_held = sl.active_hold;
  }
  if (sl.active_hold) {
    NoteActiveDragRow(ctx, row_id);
  }

  bool changed = false;
  if (scope_reset && !read_only && stage_group != StageGroup::None) {
    return ResetStageGroupResolution(stage_group, ctx.settings);
  }
  if (cmb.changed && !read_only) {
    *mode = static_cast<ResolutionMode>(cmb.selected_index);
    if (setup_row) {
      ctx.state->setup_settle.Clicked(SetupRow::RESOLUTION, static_cast<uint32_t>(cmb.selected_index));
    }
    changed = true;
  }
  if (sl.changed && !read_only) {
    // Slider R1/right-click reset clears ONLY the scale (100%), leaving mode intact!
    *scale_pct = pct_val;
    changed = true;
  }

  if (!scope_rst_hov) {
    if (sl.reset_hovered) {
      QueueKeyTooltip(ctx, "RowReset", false, {}, {}, sl.reset_min, sl.reset_max);
    } else if (sl.hovered && !sl.active_hold) {
      QueueKeyTooltip(ctx, scale_key, read_only, {}, saved_note, sl.rect_min, sl.rect_max);
    } else if (lbl_hovered || cmb.hovered) {
      QueueKeyTooltip(ctx, mode_key, read_only, {}, saved_note, row_min, row_max);
    }
  }
  return changed;
}

bool DrawPrimaryStageRow(const PageRenderContext& ctx, float cap_width, bool compact_inline = false) {
  const auto& opts = std::array<std::string_view, 4>{
      copy::STAGE_OPT_TIPS[0].label,
      copy::STAGE_OPT_TIPS[1].label,
      copy::STAGE_OPT_TIPS[2].label,
      copy::STAGE_OPT_TIPS[3].label,
  };
  const SourcePick preferred = SourcePickOf(*ctx.settings, ctx.view.dlss_explicit);
  const SourcePick shown = ctx.view.setup.stage;
  const bool before_fg =
      ctx.view.frame_generation_active && ctx.settings->fg_present == Settings::FgPresent::BEFORE;
  const int selected_idx = (shown == SourcePick::PRESENT)
      ? (before_fg ? 2 : 3)
      : static_cast<int>(shown);

  std::array<std::string_view, 4> why{};
  for (size_t i = 0u; i < 4u; ++i) {
    const SourcePick src = static_cast<SourcePick>(std::min(i, size_t{2u}));
    std::string_view raw = ctx.view.setup.stage_options[static_cast<size_t>(src)].why;
    if (i == 3u && raw == FG_PRESENT_OFF_REASON) raw = {};
    if (i == 2u && !ctx.view.before_fg_unavailable.empty() && raw.empty()) {
      raw = ctx.view.before_fg_unavailable;
    }
    why[i] = raw;
  }

  char extra_buf[128];
  std::string_view extra_note;
  if (shown != preferred) {
    const size_t pref_idx = (preferred == SourcePick::PRESENT)
        ? (ctx.settings->fg_present == Settings::FgPresent::BEFORE ? 2u : 3u)
        : static_cast<size_t>(preferred);
    const auto& opt_state = ctx.view.setup.stage_options[static_cast<size_t>(preferred)];
    if (opt_state.why.empty() || opt_state.temporary) {
      std::snprintf(extra_buf, sizeof(extra_buf), "已保存偏好：%.*s（条件满足时自动切回）",
                    static_cast<int>(opts[pref_idx].size()), opts[pref_idx].data());
      extra_note = extra_buf;
    }
  } else if (selected_idx == 0 && ctx.view.setup.before_upscaling_on_rr) {
    extra_note = "光线重建模式下将在光线重建输入端执行";
  }

  int clicked = -1;
  if (compact_inline) {
    const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
    const r24::SegmentedResult seg = r24::SegmentedCapsule(
        "##pipe_stage_taps", opts, selected_idx, pal, cap_width, ctx.view.setup.stopped, why);
    clicked = seg.clicked;
    if (seg.hovered >= 0) {
      const size_t idx = static_cast<size_t>(seg.hovered);
      if (!why[idx].empty()) {
        QueueTooltip(ctx, std::format("{}在此处不可选", opts[idx]), LocalizeReasonZh(why[idx]), true,
                     seg.hovered_min, seg.hovered_max);
      } else {
        QueueTooltip(ctx, std::string(copy::STAGE_OPT_TIPS[idx].tip_line1),
                     std::string(!extra_note.empty() ? extra_note : copy::STAGE_OPT_TIPS[idx].tip_line2),
                     false, seg.hovered_min, seg.hovered_max);
      }
    }
  } else {
    const std::string_view stopped_why =
        ctx.view.setup.stopped ? ctx.view.setup.stage_options[0].why : std::string_view{};
    clicked = DrawSegRow(ctx, "Source", opts, selected_idx, cap_width, ctx.view.setup.stopped,
                         why, copy::STAGE_OPT_TIPS, stopped_why, extra_note, {}, true);
  }

  if (clicked < 0) return false;
  return vertical::ApplyPrimaryStageClick(ctx.view, static_cast<uint32_t>(clicked), ctx.settings, ctx.state);
}

bool DrawPrimaryPresetRow(const PageRenderContext& ctx, float cap_width) {
  const std::array<std::string_view, 2> opts{copy::PRESET_OPT_TIPS[0].label, copy::PRESET_OPT_TIPS[1].label};
  const Settings& base = DefaultSettings();
  const vertical::PassPresetDisplay disp = vertical::ComputePassPresetDisplay(ctx.view, *ctx.settings, 1u, base);
  const int clicked = DrawSegRow(ctx, "Preset", opts, static_cast<int>(disp.shown_ui_index), cap_width,
                                 disp.disabled, {}, copy::PRESET_OPT_TIPS, disp.disable_reason, {}, {}, true);
  if (clicked >= 0) {
    return vertical::ApplyPassPresetClick(disp, static_cast<uint32_t>(clicked), &ctx.settings->preset);
  }
  return false;
}

// Shared global Style C memory row (directly under Style in Core tab for Pass 1..10; independent + VR shared).
bool DrawStyleCFreshRow(const PageRenderContext& ctx, const Settings& view_settings, bool read_only, float cap_width) {
  const Settings& base = DefaultSettings();
  const vertical::StyleCFreshDisplay disp = vertical::ComputeStyleCFreshDisplay(
      ctx.view, view_settings, ctx.state != nullptr ? ctx.state->setup_device : nullptr, read_only, base);
  if (!disp.visible) return false;
  const std::array<std::string_view, 3> opts{
      copy::STYLE_C_FRESH_OPT_TIPS[0].label,
      copy::STYLE_C_FRESH_OPT_TIPS[1].label,
      copy::STYLE_C_FRESH_OPT_TIPS[2].label,
  };
  auto tips = copy::STYLE_C_FRESH_OPT_TIPS;
  if (const std::string_view why = vertical::StyleCAdaptInactiveReason(ctx.view, view_settings); !why.empty()) {
    tips[0].tip_line2 = why;
  }
  bool scope_reset = false;
  const int clicked = DrawSegRow(
      ctx, "StyleCFresh", opts, static_cast<int>(disp.shown_ui_index), cap_width,
      disp.disabled, {}, tips, disp.disable_reason, {}, {},
      false, disp.reset_allowed, &scope_reset);
  if (scope_reset) {
    return vertical::ApplyStyleCFreshReset(disp, ctx.settings, base);
  }
  if (clicked >= 0) {
    return vertical::ApplyStyleCFreshClick(disp, static_cast<uint32_t>(clicked), ctx.settings);
  }
  return false;
}

// Pass 1 settings card rows in Core tab.
bool DrawPass1RightRows(const PageRenderContext& ctx, bool read_only, float cap_width) {
  bool changed = false;
  const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;

  // 1. Style (InDefaultsView == true)
  uint32_t style_val = active.style;
  if (const int c = DrawSegRow(ctx, "Style", copy::STYLE_CHOICES, static_cast<int>(std::min(style_val, 2u)),
                               cap_width, read_only, {}, {},
                               read_only ? "对比原厂默认模式下为只读预览" : std::string_view{});
      c >= 0 && !read_only) {
    ctx.settings->style = static_cast<uint32_t>(c);
    changed = true;
  }

  changed |= DrawStyleCFreshRow(ctx, read_only ? active : *ctx.settings, read_only, cap_width);

  // 2. Stage (Core Pass 1)
  changed |= DrawPrimaryStageRow(ctx, cap_width);

  // 3. Preset (NETWORK_PRESET)
  changed |= DrawPrimaryPresetRow(ctx, cap_width);

  // 4. ResolutionMode + inline ResolutionScale
  bool res_held = false;
  changed |= DrawResolutionRow(ctx, "ResolutionMode", "ResolutionScale",
                               &ctx.settings->resolution_mode, &ctx.settings->resolution_scale,
                               &res_held, cap_width, /*setup_row=*/true, /*read_only=*/false);
  ctx.state->drag.resolution_scale = res_held;
  return changed;
}

bool DrawHeroFadersTray(const PageRenderContext& ctx, uint32_t pass_idx, bool read_only) {
  bool changed = DrawPassSelectorRow(ctx, read_only);
  pass_idx = std::clamp(ctx.state->active_pass, 1u, std::clamp(ctx.settings->pass_count, 1u, MAX_PASSES));
  const Settings& live = *ctx.settings;
  const Settings view_settings = read_only ? DefaultsView(live) : live;
  const Settings& base = DefaultSettings();

  const bool is_p1 = (pass_idx == 1u);
  const PassSettings* pass_ptr = is_p1 ? nullptr : &view_settings.passes[pass_idx - 2u];
  const PassSettings* base_pass_ptr = is_p1 ? nullptr : &base.passes[pass_idx - 2u];
  const bool follow_p1 = (!is_p1 && pass_ptr->follow_pass1);
  const bool slider_dis = read_only || follow_p1;
  const bool auto_mask_on = (is_p1 || follow_p1) ? view_settings.auto_mask : pass_ptr->auto_mask;
  const bool person_active = vertical::PersonActive(ctx.view, view_settings,
                                                    ctx.state != nullptr && ctx.state->person_pick.active);
  const bool skin_dis = slider_dis || person_active || !auto_mask_on;

  std::array<float, vertical::HERO_FADER_ROW_SPECS.size()> vals{
      (is_p1 || follow_p1) ? view_settings.intensity : pass_ptr->intensity,
      (is_p1 || follow_p1) ? view_settings.local_structure : pass_ptr->local_structure,
      (is_p1 || follow_p1) ? view_settings.local_tone : pass_ptr->local_tone,
      0.f,
  };
  const float raw_skin = (is_p1 || follow_p1) ? view_settings.skin_structure : pass_ptr->skin_structure;
  vals[3] = (raw_skin < 0.f ? vals[1] : raw_skin);

  const bool base_follow_p1 = (!is_p1 && base_pass_ptr->follow_pass1);
  const float base_raw_skin = (is_p1 || base_follow_p1) ? base.skin_structure : base_pass_ptr->skin_structure;
  const float base_struct = (is_p1 || base_follow_p1) ? base.local_structure : base_pass_ptr->local_structure;
  const std::array<float, vertical::HERO_FADER_ROW_SPECS.size()> base_ui{
      ((is_p1 || base_follow_p1) ? base.intensity : base_pass_ptr->intensity) * 100.f,
      base_struct * 100.f,
      ((is_p1 || base_follow_p1) ? base.local_tone : base_pass_ptr->local_tone) * 100.f,
      (base_raw_skin < 0.f ? base_struct : base_raw_skin) * 100.f,
  };

  const std::string_view follow_reason =
      read_only ? "对比原厂默认模式下为只读预览" : (follow_p1 ? "已开启沿用首层画质，关闭后可单独调节" : "");
  const std::string_view skin_reason =
      !follow_reason.empty() ? follow_reason : person_active ? "人物画质已开启，请到该页调节" :
      (!auto_mask_on ? "已关闭角色识别，开启后恢复调节" : "");

  std::array<vertical::HeroFaderRowFrameResult, vertical::HERO_FADER_ROW_SPECS.size()> outcomes{};
  for (size_t i = 0u; i < vertical::HERO_FADER_ROW_SPECS.size(); ++i) {
    const auto& sp = vertical::HERO_FADER_ROW_SPECS[i];
    const std::string_view key = is_p1 ? sp.pass1_key : sp.pass_later_key;
    const bool row_dis = sp.requires_auto_mask ? skin_dis : slider_dis;
    const std::string_view reason = sp.requires_auto_mask ? skin_reason : follow_reason;
    const auto r = DrawFloatSilkRow(ctx, key, &vals[i], 0.f, sp.slider_max, sp.manual_max, base_ui[i], sp.scale,
                                    0, "%", false, false, false, false, row_dis, reason,
                                    "自动", vertical::LABEL_WIDTH, false, pass_idx);
    outcomes[i] = {.changed = r.changed, .active_hold = r.active_hold, .storage_value = vals[i]};
  }
  changed |= vertical::ApplyHeroFadersFrameResult(pass_idx, read_only, outcomes, ctx.settings, ctx.state);

  const vertical::ClarityDisplay clarity_disp = vertical::ComputeClarityDisplay(ctx.view, live, read_only);
  float clarity_ui = static_cast<float>(std::min(view_settings.clarity, 100u));
  const float base_clarity_ui = static_cast<float>(std::min(base.clarity, 100u));
  const auto clarity_res = DrawFloatSilkRow(
      ctx, "Clarity", &clarity_ui, 0.f, 100.f, 100.f, base_clarity_ui, 1.f,
      0, "%", false, false, true, false, clarity_disp.disabled, clarity_disp.disable_reason,
      "自动", vertical::LABEL_WIDTH, false, pass_idx);
  if (clarity_res.changed && !clarity_disp.disabled) {
    const uint32_t next_clarity = static_cast<uint32_t>(std::clamp(std::lround(clarity_ui), 0l, 100l));
    if (next_clarity != ctx.settings->clarity) {
      ctx.settings->clarity = next_clarity;
      changed = true;
    }
  }

  const bool def_shadow = (base.shadow_hold != 0u);
  bool shadow_on = (view_settings.shadow_hold != 0u);
  if (DrawSwitchRow(ctx, "ShadowHold", &shadow_on, def_shadow, read_only) && !read_only) {
    ctx.settings->shadow_hold = (shadow_on ? 1u : 0u);
    changed = true;
  }
  return changed;
}

bool DrawPassLaterRightRows(const PageRenderContext& ctx, uint32_t pass_idx, bool read_only, float cap_width) {
  const size_t later = static_cast<size_t>(pass_idx - 2u);
  const Settings view_settings = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
  const Settings& base = DefaultSettings();
  const PassSettings& p_view = view_settings.passes[later];
  const PassSettings& p_base = base.passes[later];
  PassSettings& p_live = ctx.settings->passes[later];
  const bool locked = p_view.follow_pass1 || read_only;
  const std::string_view lock_reason =
      read_only ? "对比原厂默认模式下为只读预览" : (p_view.follow_pass1 ? "已开启沿用首层画质，关闭后可单独调节" : "");
  bool changed = false;

  // 1. FollowPass1 (InDefaultsView == true)
  bool follow_val = p_view.follow_pass1;
  if (DrawSwitchRow(ctx, "PassFollowPass1", &follow_val, p_base.follow_pass1, read_only,
                    read_only ? "对比原厂默认模式下为只读预览" : std::string_view{}) &&
      !read_only) {
    p_live.follow_pass1 = follow_val;
    changed = true;
  }

  // 2. Style (locked when follow_pass1)
  const uint32_t style_shown = p_view.follow_pass1 ? view_settings.style : p_view.style;
  if (const int c = DrawSegRow(ctx, "PassStyle", copy::STYLE_CHOICES,
                               static_cast<int>(std::min(style_shown, 2u)), cap_width, locked, {}, {}, lock_reason);
      c >= 0 && !locked) {
    p_live.style = static_cast<uint32_t>(c);
    changed = true;
  }

  changed |= DrawStyleCFreshRow(ctx, read_only ? view_settings : *ctx.settings, read_only, cap_width);

  const vertical::PassStageDisplay st = vertical::ComputePassStageDisplay(ctx.view, *ctx.settings, pass_idx);
  const std::array<copy::OptionTip, 3> stage_tips{{
      copy::STAGE_OPT_TIPS[0],
      copy::STAGE_OPT_TIPS[1],
      (st.labels[2] == "插帧前") ? copy::STAGE_OPT_TIPS[2] : copy::STAGE_OPT_TIPS[3],
  }};
  std::array<std::string, 3> stage_why_owned{};
  std::array<std::string_view, 3> stage_why{};
  const SourcePick prev_runs = (pass_idx == 2u) ? ctx.view.setup.stage : ctx.view.setup.pass_stages[later - 1u].runs;
  for (size_t i = 0u; i < 3u; ++i) {
    if (!st.disable_reasons[i].empty()) {
      if (st.disable_reasons[i].starts_with("Pass ")) {
        stage_why_owned[i] = std::format(
            "不可选：第 {} 层已在{}运行，后续层不可倒退",
            pass_idx - 1u, FormatStageZh(prev_runs, vertical::SharedPresentIsBeforeFg(ctx.view, *ctx.settings)));
      } else {
        stage_why_owned[i] = LocalizeReasonZh(st.disable_reasons[i]);
      }
      stage_why[i] = stage_why_owned[i];
    }
  }
  const std::string stage_dis_reason = st.row_disabled ? LocalizeReasonZh(st.row_disable_reason) : std::string{};
  const PassStageRow& st_row = ctx.view.setup.pass_stages[later];
  std::string stage_saved;
  if (st_row.shown != p_live.stage && !st.row_disabled) {
    const size_t stored_st = static_cast<size_t>(p_live.stage);
    if (stored_st >= 1u && stored_st <= 3u &&
        (st_row.options[stored_st].why.empty() || st_row.options[stored_st].temporary)) {
      stage_saved = std::format("已保存偏好：{}（条件满足时自动恢复）", st.labels[stored_st - 1u]);
    }
  }
  if (const int c = DrawSegRow(ctx, "PassStage", st.labels, static_cast<int>(st.shown_bucket), cap_width,
                               st.row_disabled, stage_why, stage_tips, stage_dis_reason, stage_saved, {},
                               false, vertical::PASS_STAGE_HAS_SCOPE_RESET && (p_live.stage != PassStage::SAME), nullptr);
      c >= 0 && !st.row_disabled) {
    p_live.stage = vertical::PassStageClickStoredValue(static_cast<uint32_t>(c), st.prev_bucket);
    changed = true;
  }

  const vertical::PassPresetDisplay preset_disp =
      vertical::ComputePassPresetDisplay(ctx.view, *ctx.settings, pass_idx, base);
  const std::array<std::string_view, 2> preset_opts{
      copy::PASS_PRESET_VERTICAL_OPT_TIPS[0].label,
      copy::PASS_PRESET_VERTICAL_OPT_TIPS[1].label,
  };
  bool preset_reset = false;
  if (const int c = DrawSegRow(ctx, "PassPreset", preset_opts, static_cast<int>(preset_disp.shown_ui_index),
                               cap_width, preset_disp.disabled, {}, copy::PASS_PRESET_VERTICAL_OPT_TIPS,
                               preset_disp.disable_reason, {}, {}, true, preset_disp.reset_allowed, &preset_reset);
      preset_reset) {
    changed |= vertical::ApplyPassPresetReset(preset_disp, pass_idx, &p_live.preset, &base);
  } else if (c >= 0) {
    changed |= vertical::ApplyPassPresetClick(preset_disp, static_cast<uint32_t>(c), &p_live.preset);
  }

  const vertical::LaterLayerTierDisplay tier_disp =
      vertical::ComputeLaterLayerTierDisplay(ctx.view, *ctx.settings, pass_idx, read_only);
  const std::array tier_opts{
      copy::LATER_LAYER_TIER_OPT_TIPS[0].label,
      copy::LATER_LAYER_TIER_OPT_TIPS[1].label,
      copy::LATER_LAYER_TIER_OPT_TIPS[2].label,
  };
  bool tier_reset = false;
  if (const int c = DrawSegRow(ctx, "LaterLayerTier", tier_opts, tier_disp.shown_ui_index,
                               cap_width, tier_disp.disabled, {}, copy::LATER_LAYER_TIER_OPT_TIPS,
                               tier_disp.disable_reason, {}, {}, false, tier_disp.reset_allowed, &tier_reset);
      tier_reset) {
    changed |= vertical::ApplyLaterLayerTierReset(tier_disp, &ctx.settings->later_layer_tier);
  } else if (c >= 0) {
    changed |= vertical::ApplyLaterLayerTierClick(tier_disp, static_cast<uint32_t>(c), &ctx.settings->later_layer_tier);
  }

  // 5. PassNAutoMask
  bool auto_mask_val = p_view.follow_pass1 ? view_settings.auto_mask : p_view.auto_mask;
  const bool base_auto_mask = p_base.follow_pass1 ? base.auto_mask : p_base.auto_mask;
  const bool mask_locked = locked || vertical::PersonActive(ctx.view, view_settings);
  if (DrawSwitchRow(ctx, "PassAutoMask", &auto_mask_val, base_auto_mask, mask_locked,
                    locked ? lock_reason : "人物画质开启时由该页接管") && !mask_locked) {
    p_live.auto_mask = auto_mask_val;
    changed = true;
  }

  // 6 & 7. PassNTransferStrength & PassNColorStrength
  float xfer_storage = p_view.follow_pass1 ? view_settings.transfer_strength : p_view.transfer_strength;
  float col_storage = p_view.follow_pass1 ? view_settings.color_strength : p_view.color_strength;
  const float base_xfer_ui = (p_base.follow_pass1 ? base.transfer_strength : p_base.transfer_strength) * 100.f;
  const float base_col_ui = (p_base.follow_pass1 ? base.color_strength : p_base.color_strength) * 100.f;
  if (DrawFloatSilkRow(ctx, "PassTransferStrength", &xfer_storage, 0.f, 100.f, 1000.f, base_xfer_ui, 100.f,
                       0, "%", false, false, false, false, locked, lock_reason,
                       "自动", vertical::LABEL_WIDTH, false, pass_idx).changed &&
      !locked) {
    p_live.transfer_strength = xfer_storage;
    changed = true;
  }
  if (DrawFloatSilkRow(ctx, "PassColorStrength", &col_storage, 0.f, 100.f, 1000.f, base_col_ui, 100.f,
                       0, "%", false, false, false, false, locked, lock_reason,
                       "自动", vertical::LABEL_WIDTH, false, pass_idx).changed &&
      !locked) {
    p_live.color_strength = col_storage;
    changed = true;
  }

  // 8. Dynamic split-stage group resolution when starts_split_group && shown_bucket != 0
  if (st.starts_split_group && st.shown_bucket != 0u) {
    const bool after_dlss = (st.shown_bucket == 1u);
    const StageGroup grp = after_dlss ? StageGroup::AfterDlss : StageGroup::Present;
    ResolutionMode* grp_mode = after_dlss ? &ctx.settings->resolution_mode_after_dlss : &ctx.settings->resolution_mode_present;
    float* grp_scale = after_dlss ? &ctx.settings->resolution_scale_after_dlss : &ctx.settings->resolution_scale_present;
    bool held_grp = false;
    changed |= DrawResolutionRow(
        ctx,
        after_dlss ? "ResolutionAfterDlss" : "ResolutionPresent",
        after_dlss ? "ResolutionScaleAfterDlss" : "ResolutionScalePresent",
        grp_mode, grp_scale, &held_grp, cap_width, /*setup_row=*/false, /*read_only=*/false, grp);
    if (after_dlss) ctx.state->drag.resolution_scale_after_dlss = held_grp;
    else ctx.state->drag.resolution_scale_present = held_grp;

  }
  return changed;
}

bool DrawShapeCols(const PageRenderContext& ctx, bool read_only) {
  const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
  const Settings& base = DefaultSettings();
  look::LookSettings& dst = ctx.settings->look;
  look::LookSettings tmp = active.look;
  look::LookSettings* target = read_only ? &tmp : &dst;
  const bool dis = !active.look.enabled || read_only;
  const std::string_view dis_reason =
      read_only ? "对比原厂默认模式下为只读预览" : (!active.look.enabled ? "请先开启顶部“启用光影调度”开关" : "");
  bool changed = false;

  DrawVerticalCard(ctx, "##shape_t1", vertical::MakeStableControlId(1u, 0u, "shape_t1"), "光影明暗",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    changed |= DrawFloatSilkRow(ctx, "EditStrength", &target->shape.edit_strength, 0.f, 300.f, 2000.f,
                                base.look.shape.edit_strength * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 1.f / 3.f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "Midtones", &target->shape.midtones, 0.f, 200.f, 2000.f,
                                base.look.shape.midtones * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "Highlights", &target->shape.highlights, 0.f, 200.f, 2000.f,
                                base.look.shape.highlights * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "Shadows", &target->shape.shadows, 0.f, 200.f, 2000.f,
                                base.look.shape.shadows * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "Brighten", &target->shape.brighten, 0.f, 200.f, 2000.f,
                                base.look.shape.brighten * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "Darken", &target->shape.darken, 0.f, 200.f, 2000.f,
                                base.look.shape.darken * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
  });

  DrawVerticalCard(ctx, "##shape_t2", vertical::MakeStableControlId(1u, 0u, "shape_t2"), "色彩质感",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    changed |= DrawFloatSilkRow(ctx, "ResultColor", &target->shape.color, 0.f, 200.f, 2000.f,
                                base.look.shape.color * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "HueShift", &target->shape.hue, 0.f, 200.f, 2000.f,
                                base.look.shape.hue * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "LargeScaleTone", &target->shape.tone, 0.f, 200.f, 2000.f,
                                base.look.shape.tone * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "FineDetail", &target->shape.detail, 0.f, 200.f, 2000.f,
                                base.look.shape.detail * 100.f, 100.f,
                                0, "%", true, false, false, false, dis, dis_reason,
                                "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 100.f).changed;
    changed |= DrawFloatSilkRow(ctx, "DetailRadius", &target->detail_radius, 0.25f, 10.f, 100.f,
                                base.look.detail_radius, 1.f,
                                2, "%", false, false, false, false, dis, dis_reason).changed;
  });

  DrawVerticalCard(ctx, "##shape_t3", vertical::MakeStableControlId(1u, 0u, "shape_t3"), "限幅防闪",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    bool stab_on = (target->stabilize != look::StabilizeMode::OFF);
    const bool base_stab_on = (base.look.stabilize != look::StabilizeMode::OFF);
    if (DrawSwitchRow(ctx, "Stabilize", &stab_on, base_stab_on, dis, dis_reason) && !dis) {
      target->stabilize = stab_on ? look::StabilizeMode::MOTION : look::StabilizeMode::OFF;
      changed = true;
    }

    changed |= DrawFloatSilkRow(ctx, "MaxBrighten", &target->shape.max_brighten, 0.f, 3.f, 30.f,
                                base.look.shape.max_brighten, 1.f,
                                1, " 档", false, false, false, false, dis, dis_reason).changed;
    changed |= DrawFloatSilkRow(ctx, "MaxDarken", &target->shape.max_darken, 0.f, 3.f, 30.f,
                                base.look.shape.max_darken, 1.f,
                                1, " 档", false, false, false, false, dis, dis_reason).changed;
    changed |= DrawFloatSilkRow(ctx, "MaxColorChange", &target->shape.max_color, 0.f, 0.5f, 5.f,
                                base.look.shape.max_color, 1.f,
                                2, "", false, false, false, false, dis, dis_reason).changed;
    changed |= DrawFloatSilkRow(ctx, "HaloSuppression", &target->shape.halo, 0.f, 100.f, 1000.f,
                                base.look.shape.halo * 100.f, 100.f,
                                0, "%", false, false, false, false, dis, dis_reason).changed;
  });

  return changed && !read_only;
}

bool DrawFaceCols(const PageRenderContext& ctx, bool read_only) {
  Settings& s = *ctx.settings;
  const Settings active = read_only ? DefaultsView(s) : s;
  const Settings& def = DefaultSettings();
  const float sc = r24::CurrentUiScale();
  const r24::Palette& pal = r24::PaletteFor(s.ui_palette);

  if (ctx.state->person_pick.active) {
    const bool base_ok = vertical::PersonBaseUnavailable(ctx.view, active).empty();
    if (!s.enabled || !base_ok || ctx.view.person_has_table) {
      sources::CancelPersonPick(&ctx.state->person_pick);
    } else {
      static_cast<void>(sources::ApplyPersonPickFeedback(&ctx.state->person_pick, ctx.view.person_pick));
    }
  }

  const bool picking = ctx.state->person_pick.active;
  const vertical::PersonAdaptUiState ui_state = vertical::ResolvePersonAdaptUiState(ctx.view, active, picking);
  const auto unavailable = vertical::PersonUnavailable(ctx.view, active, picking);
  const auto* depth_notice = vertical::PersonDepthNotice(ctx.view);
  const bool on = vertical::PersonActive(ctx.view, active, picking);
  const bool disabled = read_only || !on;
  const std::string_view why = read_only ? "对比原厂默认模式下为只读预览" :
      !unavailable.empty() ? unavailable : "请先开启顶部启用开关";
  bool changed = false;

  const auto draw_adapt_line = [&](const char* text, float font_px, r24::Rgba col) {
    const r24::FontScope f(font_px);
    ImGui::PushStyleColor(ImGuiCol_Text, Col(col));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor(1);
  };
  const auto draw_adapt_step = [&](const char* num, const char* text) {
    const r24::FontScope f(13.f);
    const float num_w = std::max(std::round(8.f * sc), ImGui::CalcTextSize(num).x);
    const float gap = std::round(10.f * sc);
    const float avail = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = r24::SnapPos(ImGui::GetCursorScreenPos());
    ImGui::GetWindowDrawList()->AddText(pos, Col(pal.ac_hi), num);
    const float text_x = pos.x + num_w + gap;
    const float text_w = std::max(20.f, avail - num_w - gap);
    ImGui::SetCursorScreenPos({text_x, pos.y});
    ImGui::PushTextWrapPos(text_x + text_w);
    ImGui::PushStyleColor(ImGuiCol_Text, Col(pal.ink));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor(1);
    ImGui::PopTextWrapPos();
    ImGui::SetCursorScreenPos({pos.x, ImGui::GetCursorScreenPos().y});
  };
  const auto draw_skin_card = [&] {
    DrawVerticalCard(ctx, "##face_t3", vertical::MakeStableControlId(2u, 0u, "face_t3"), "皮肤细节",
                     vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
      const bool auto_dis = read_only || on;
      const std::string_view auto_why =
          read_only ? "对比原厂默认模式下为只读预览" : "人物画质开着，皮肤改由上方控制";
      bool mask = active.auto_mask;
      if (DrawSwitchRow(ctx, "AutoMask", &mask, def.auto_mask, auto_dis, auto_why) && !auto_dis) {
        s.auto_mask = mask;
        changed = true;
      }

      const bool skin_dis = read_only || on || !active.auto_mask;
      const std::string_view skin_why =
          read_only ? "对比原厂默认模式下为只读预览" :
          on ? "人物画质开着，皮肤改由上方控制" :
          (!active.auto_mask ? "已关闭角色识别，开启后恢复调节" : std::string_view{});
      const std::string_view skin_note = vertical::HasAnyOwnLaterPass(active)
          ? vertical::FaceSkinStructureTipLine2(active)
          : std::string_view{};
      const auto& sp = vertical::HERO_FADER_ROW_SPECS[3];
      float skin_val = (active.skin_structure < 0.f ? active.local_structure : active.skin_structure);
      const float base_skin_ui = (def.skin_structure < 0.f ? def.local_structure : def.skin_structure) * sp.scale;
      const auto r = DrawFloatSilkRow(ctx, "SkinStructure", &skin_val, 0.f, sp.slider_max, sp.manual_max,
                                      base_skin_ui, sp.scale, 0, "%", false, false, false, false,
                                      skin_dis, skin_why, "自动", vertical::LABEL_WIDTH, false, 1u, 0.5f, skin_note);
      if (r.changed && !skin_dis) {
        s.skin_structure = skin_val;
        changed = true;
      }
      if (!read_only) {
        ctx.state->drag.skin_structure = r.active_hold;
      }
    });
  };

  if (ui_state == vertical::PersonAdaptUiState::Idle) {
    DrawVerticalCard(ctx, "##face_adapt", vertical::MakeStableControlId(2u, 0u, "face_adapt"), "适配本游戏（试验功能）",
                     vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
      if (depth_notice == &copy::person::RAY_RECONSTRUCTION) {
        draw_adapt_line(depth_notice->lead, 13.f, pal.ink);
        draw_adapt_line(copy::person::IDLE_RR_ACTION, 13.f, pal.ink2);
        draw_adapt_line(copy::person::IDLE_RR_NOTE, 12.f, pal.ink3);
      } else if (depth_notice != nullptr) {
        draw_adapt_line(depth_notice == &copy::person::MISSING_STENCIL
                            ? copy::person::IDLE_MISSING_STENCIL : copy::person::IDLE_UNREADABLE_DEPTH,
                        13.f, pal.ink);
        draw_adapt_line(copy::person::IDLE_DEPTH_ACTION, 13.f, pal.ink2);
        draw_adapt_line(copy::person::IDLE_DEPTH_NOTE, 12.f, pal.ink3);
      } else {
        draw_adapt_line("先在画面里标出人物，才能单独调人物画质", 13.f, pal.ink);
        draw_adapt_line("用鼠标点一下主角和路人，每款游戏只用配一次", 13.f, pal.ink2);
        draw_adapt_line("写实类游戏通常用不了，直接调下面的皮肤结构", 12.f, pal.ink3);
      }
      const r24::FontScope fb(12.f);
      const char* lbl = "开始适配";
      const float pad_x = std::round(12.f * sc);
      const float bw = std::round(ImGui::CalcTextSize(lbl).x + pad_x * 2.f);
      const float bh = std::round(31.f * sc);
      const float avail = ImGui::GetContentRegionAvail().x;
      const ImVec2 row_pos = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos({row_pos.x + std::max(0.f, avail - bw), row_pos.y});
      const bool start_disabled = read_only || depth_notice != nullptr;
      const r24::WidgetResult btn = r24::CapsuleButton(
          {.id = "##face_adapt_start", .label = lbl, .width = bw, .height = bh,
           .rounding = std::round(10.f * sc), .font_px = 12.f, .pad_x = pad_x,
           .active = !start_disabled, .disabled = start_disabled, .primary_cta = !start_disabled},
          pal);
      if (btn.changed && !start_disabled) {
        sources::BeginPersonPick(&ctx.state->person_pick, {}, false);
      }
      if (btn.hovered && depth_notice != nullptr) {
        QueueKeyTooltip(ctx, "PersonMask", true, why, {}, btn.rect_min, btn.rect_max);
      }
    });
    draw_skin_card();
    return changed;
  }

  if (ui_state == vertical::PersonAdaptUiState::FixedTable || ui_state == vertical::PersonAdaptUiState::UserDone) {
    const auto* notice = depth_notice;
    if (notice == nullptr && ctx.view.person_build_status == sources::PersonBuildStatus::FAILED) {
      notice = &copy::person::FAILED;
    }
    if (notice != nullptr) {
      DrawVerticalCard(ctx, "##face_notice", vertical::MakeStableControlId(2u, 0u, "face_notice"),
                       copy::person::NOTICE_TITLE, vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
        draw_adapt_line(notice->lead, 13.f, pal.ink);
        draw_adapt_line(notice->note, 12.f, pal.ink3);
      });
    }
  }

  if (ui_state == vertical::PersonAdaptUiState::Picking) {
    DrawVerticalCard(ctx, "##face_adapt", vertical::MakeStableControlId(2u, 0u, "face_adapt"), "适配本游戏（试验功能）",
                     vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
      draw_adapt_step("1", "鼠标移到主角身上，整个人亮起来再点");
      draw_adapt_step("2", "再点一个路人，其他路人会跟着一起选中");
      draw_adapt_step("3", "选中后会变粉，点错了再点一下取消");
      draw_adapt_line("移过去不亮，或整个画面一起亮，说明这款游戏用不了", 12.f, pal.ink3);

      const bool has_picks = !ctx.state->person_pick.draft_ids.Empty();
      const char* status_lbl = has_picks ? "已选中，还能继续选" : "还没选人物";
      const char* cancel_lbl = "取消";
      const char* done_lbl = "完成";
      const float pad_x = std::round(12.f * sc);
      const float bh = std::round(31.f * sc);
      const float gap = std::round(8.f * sc);
      float cancel_w = 0.f, done_w = 0.f;
      {
        const r24::FontScope fb(12.f);
        cancel_w = std::round(ImGui::CalcTextSize(cancel_lbl).x + pad_x * 2.f);
        done_w = std::round(ImGui::CalcTextSize(done_lbl).x + pad_x * 2.f);
      }
      const float avail = ImGui::GetContentRegionAvail().x;
      const ImVec2 row_pos = r24::SnapPos(ImGui::GetCursorScreenPos());
      {
        const r24::FontScope fs(13.f);
        const ImVec2 ssz = ImGui::CalcTextSize(status_lbl);
        ImGui::GetWindowDrawList()->AddText(
            r24::SnapPos(row_pos.x, r24::ComputeOpticalTextCenterY(row_pos.y, bh, ssz.y, status_lbl)),
            Col(pal.ink2), status_lbl);
      }
      const float done_x = row_pos.x + std::max(0.f, avail - done_w);
      const float cancel_x = std::max(row_pos.x, done_x - gap - cancel_w);
      ImGui::SetCursorScreenPos({cancel_x, row_pos.y});
      const r24::WidgetResult cancel_btn = r24::CapsuleButton(
          {.id = "##face_adapt_cancel", .label = cancel_lbl, .width = cancel_w, .height = bh,
           .rounding = std::round(10.f * sc), .font_px = 12.f, .pad_x = pad_x},
          pal);
      ImGui::SetCursorScreenPos({done_x, row_pos.y});
      const bool done_dis = read_only || !has_picks;
      const r24::WidgetResult done_btn = r24::CapsuleButton(
          {.id = "##face_adapt_done", .label = done_lbl, .width = done_w, .height = bh,
           .rounding = std::round(10.f * sc), .font_px = 12.f, .pad_x = pad_x,
           .active = !done_dis, .disabled = done_dis, .primary_cta = !done_dis},
          pal);
      if (cancel_btn.changed) {
        sources::CancelPersonPick(&ctx.state->person_pick);
      } else if (done_btn.changed && !done_dis) {
        s.person_ids = sources::FormatPersonIds(ctx.state->person_pick.draft_ids);
        s.person_mask = 2u;
        s.person_show = 0u;
        sources::CancelPersonPick(&ctx.state->person_pick);
        changed = true;
      }
    });
    return changed;
  }

  const auto percent = [&](const char* key, uint32_t Settings::*field) {
    float value = static_cast<float>(active.*field);
    if (DrawFloatSilkRow(ctx, key, &value, 0.f, 100.f, 100.f, static_cast<float>(def.*field), 1.f,
                         0, "%", false, false, true, false, disabled, why).changed && !disabled) {
      s.*field = static_cast<uint32_t>(std::clamp(std::lround(value), 0l, 100l));
      changed = true;
    }
  };
  DrawVerticalCard(ctx, "##face_t1", vertical::MakeStableControlId(2u, 0u, "face_t1"), "人物效果",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    const int plan = DrawSegRow(ctx, "PersonPlan", copy::PERSON_PLANS, vertical::PersonPlan(active),
                                ComboWidthFor(ctx, 3), disabled, {}, copy::PERSON_PLAN_TIPS, why);
    if (!disabled) changed |= vertical::SelectPersonPlan(s, plan);
    percent("PersonAmount", &Settings::person_amount);
    percent("PersonBackAmount", &Settings::person_back_amount);
    percent("PersonDetail", &Settings::person_detail);
    percent("PersonLight", &Settings::person_light);
  });
  DrawVerticalCard(ctx, "##face_t2", vertical::MakeStableControlId(2u, 0u, "face_t2"), "亮度颜色",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    percent("PersonKeepLight", &Settings::person_keep_light);
    percent("PersonKeepColor", &Settings::person_keep_color);
    float bright = active.person_bright;
    if (DrawFloatSilkRow(ctx, "PersonBright", &bright, -30.f, 30.f, 30.f, def.person_bright, 1.f,
                         0, "%", true, false, true, false, disabled, why,
                         "自动", vertical::LABEL_WIDTH, false, 0u, 0.5f, {}, 0.f).changed && !disabled) {
      s.person_bright = std::round(std::clamp(bright, -30.f, 30.f));
      changed = true;
    }
  });
  draw_skin_card();

  if (ui_state == vertical::PersonAdaptUiState::UserDone) {
    DrawVerticalCard(ctx, "##face_again", vertical::MakeStableControlId(2u, 0u, "face_again"), {},
                     vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
      const float row_h = RowHeightPx(sc);
      const float avail = ImGui::GetContentRegionAvail().x;
      const ImVec2 row_pos = r24::SnapPos(ImGui::GetCursorScreenPos());
      const char* lbl = "本游戏已适配";
      const char* clear_lbl = "清除适配";
      const char* again_lbl = "重新点选";
      {
        const r24::FontScope fl(13.f);
        const ImVec2 lsz = ImGui::CalcTextSize(lbl);
        ImGui::GetWindowDrawList()->AddText(
            r24::SnapPos(row_pos.x, r24::ComputeOpticalTextCenterY(row_pos.y, row_h, lsz.y, lbl)),
            Col(pal.ink), lbl);
      }
      const r24::FontScope fb(12.f);
      const float pad_x = std::round(11.f * sc);
      const float gap = std::round(8.f * sc);
      const float clear_w = std::round(ImGui::CalcTextSize(clear_lbl).x + pad_x * 2.f);
      const float again_w = std::round(ImGui::CalcTextSize(again_lbl).x + pad_x * 2.f);
      const float bh = std::round(28.f * sc);
      const float by = row_pos.y + std::round((row_h - bh) * 0.5f);
      const float again_x = row_pos.x + std::max(0.f, avail - again_w);
      const float clear_x = std::max(row_pos.x, again_x - gap - clear_w);
      ImGui::SetCursorScreenPos({clear_x, by});
      const r24::WidgetResult clear_btn = r24::CapsuleButton(
          {.id = "##face_adapt_clear", .label = clear_lbl, .width = clear_w, .height = bh,
           .rounding = std::round(9.f * sc), .font_px = 12.f, .pad_x = pad_x, .disabled = read_only},
          pal);
      ImGui::SetCursorScreenPos({again_x, by});
      const bool again_disabled = read_only || depth_notice != nullptr;
      const r24::WidgetResult again_btn = r24::CapsuleButton(
          {.id = "##face_adapt_again", .label = again_lbl, .width = again_w, .height = bh,
           .rounding = std::round(9.f * sc), .font_px = 12.f, .pad_x = pad_x, .disabled = again_disabled},
          pal);
      ImGui::SetCursorScreenPos({row_pos.x, row_pos.y + row_h});
      ImGui::Dummy({avail, 0.f});
      const ImVec2 row_max{row_pos.x + avail, row_pos.y + row_h};
      if (clear_btn.changed && !read_only) {
        changed |= vertical::ClearPersonAdapt(&s);
      } else if (again_btn.changed && !again_disabled) {
        sources::BeginPersonPick(&ctx.state->person_pick, sources::ParsePersonIds(s.person_ids), true);
      }
      if (clear_btn.hovered) {
        QueueKeyTooltip(ctx, "PersonCancel", read_only, "对比原厂默认模式下为只读预览", {},
                        clear_btn.rect_min, clear_btn.rect_max);
      } else if (again_btn.hovered || ImGui::IsMouseHoveringRect(row_pos, row_max)) {
        QueueKeyTooltip(ctx, "PersonAgain", read_only, "对比原厂默认模式下为只读预览", {}, row_pos, row_max);
      }
    });
  }
  return changed;
}

bool DrawColorCols(const PageRenderContext& ctx) {
  Settings& s = *ctx.settings;
  const Settings& def = DefaultSettings();
  const color::Encoding eff_enc = vertical::ResolveEffectiveEncoding(ctx.view, s);
  const std::optional<color::Encoding> effective_opt =
      (eff_enc == color::Encoding::AUTO) ? std::nullopt : std::optional<color::Encoding>(eff_enc);
  const std::string white_unavail = LocalizeReasonZh(DiffuseWhiteUnavailable(effective_opt));
  const std::string prim_unavail = LocalizeReasonZh(ColorFixUnavailable("SourcePrimaries", effective_opt));
  const std::string lin_unavail = LocalizeReasonZh(ColorFixUnavailable("LinearUnitNits", effective_opt));
  const std::string neural_unavail = LocalizeReasonZh(ColorFixUnavailable("NeuralTransfer", effective_opt));
  const bool dw_in_exp = DiffuseWhiteInExposureGroup(s);
  const float cap_w = ComboWidthFor(ctx, 1u);
  bool changed = false;

  const auto draw_diffuse_white = [&] {
    std::string note;
    if (s.diffuse_white_nits <= 0.f && ctx.view.effective_diffuse_white_nits > 0.f) {
      note = std::format("当前自动解析漫反射白点为 {:.0f} nit", ctx.view.effective_diffuse_white_nits);
    }
    const auto r = DrawFloatSilkRow(
        ctx, "DiffuseWhiteNits", &s.diffuse_white_nits, 48.f, 500.f, 500.f, 0.f, 1.f,
        0, " nit", false, /*special_zero_snap=*/true, /*always_clamp=*/true, true, !white_unavail.empty(),
        white_unavail, "自动", vertical::LABEL_WIDTH);
    if (r.changed) {
      s.diffuse_white_nits = vertical::SnapDiffuseWhiteNits(s.diffuse_white_nits);
      changed = true;
    }
    if (r.hovered && !r.active_hold && !r.reset_hovered && white_unavail.empty() && !note.empty()) {
      QueueKeyTooltip(ctx, "DiffuseWhiteNits", false, {}, note, r.rect_min, r.rect_max);
    }
  };

  DrawVerticalCard(ctx, "##color_t1", vertical::MakeStableControlId(3u, 0u, "color_t1"), "色彩传递",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    const std::string auto_enc_lbl = vertical::FormatAutoEncodingLabel(ctx.view);
    const std::array<std::string_view, 6> enc_opts{
        auto_enc_lbl,
        copy::ENCODING_CHOICES[1],
        copy::ENCODING_CHOICES[2],
        copy::ENCODING_CHOICES[3],
        copy::ENCODING_CHOICES[4],
        copy::ENCODING_CHOICES[5],
    };
    const auto enc_cmb = DrawComboRow(ctx, "Encoding", enc_opts, static_cast<int>(s.encoding), cap_w, false);
    if (enc_cmb.changed) {
      s.encoding = static_cast<color::Encoding>(enc_cmb.selected_index);
      changed = true;
    }

    const std::string auto_prim_lbl = vertical::FormatAutoPrimariesLabel(ctx.view, s);
    const std::array<std::string_view, 4> prim_opts{
        auto_prim_lbl,
        copy::PRIMARIES_CHOICES[1],
        copy::PRIMARIES_CHOICES[2],
        copy::PRIMARIES_CHOICES[3],
    };
    const auto prim_cmb = DrawComboRow(ctx, "SourcePrimaries", prim_opts,
                                       static_cast<int>(s.source_primaries), cap_w, !prim_unavail.empty(),
                                       {}, {}, prim_unavail);
    if (prim_cmb.changed) {
      s.source_primaries = static_cast<color::Primaries>(prim_cmb.selected_index);
      changed = true;
    }

    if (!dw_in_exp) {
      draw_diffuse_white();
    }

    changed |= DrawFloatSilkRow(ctx, "LinearUnitNits", &s.linear_unit_nits, 1.f, 1000.f, 10000.f, 0.f, 1.f,
                                0, " nit", false, /*special_zero_snap=*/true, false, true, !lin_unavail.empty(),
                                lin_unavail, "自动", vertical::LABEL_WIDTH).changed;
    changed |= DrawFloatSilkRow(ctx, "TransferStrength", &s.transfer_strength, 0.f, 100.f, 1000.f,
                                def.transfer_strength * 100.f, 100.f, 0, "%", false, false, false, false,
                                false, {}, "自动", vertical::LABEL_WIDTH).changed;
    changed |= DrawFloatSilkRow(ctx, "ColorStrength", &s.color_strength, 0.f, 100.f, 1000.f,
                                def.color_strength * 100.f, 100.f, 0, "%", false, false, false, false,
                                false, {}, "自动", vertical::LABEL_WIDTH).changed;

    const std::array<std::string_view, 2> nt_opts{
        copy::NEURAL_TRANSFER_OPT_TIPS[0].label,
        copy::NEURAL_TRANSFER_OPT_TIPS[1].label,
    };
    if (const int c = DrawSegRow(ctx, "NeuralTransfer", nt_opts, static_cast<int>(s.neural_transfer), cap_w,
                                 !neural_unavail.empty(), {}, copy::NEURAL_TRANSFER_OPT_TIPS, neural_unavail);
        c >= 0) {
      s.neural_transfer = static_cast<color::NeuralTransfer>(c);
      changed = true;
    }
  });

  DrawVerticalCard(ctx, "##color_t2", vertical::MakeStableControlId(3u, 0u, "color_t2"), "曝光防溢",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    const std::array<std::string_view, 4> ie_opts{
        copy::INPUT_EXPOSURE_OPT_TIPS[0].label,
        copy::INPUT_EXPOSURE_OPT_TIPS[1].label,
        copy::INPUT_EXPOSURE_OPT_TIPS[2].label,
        copy::INPUT_EXPOSURE_OPT_TIPS[3].label,
    };
    const std::array<std::string_view, 4> ie_why{{{}, {}, {}, white_unavail}};
    const auto ie_cmb = DrawComboRow(ctx, "InputExposure", ie_opts, static_cast<int>(s.input_exposure),
                                     cap_w, false, ie_why, copy::INPUT_EXPOSURE_OPT_TIPS);
    if (ie_cmb.changed) {
      s.input_exposure = static_cast<color::InputExposure>(ie_cmb.selected_index);
      changed = true;
    }

    if (dw_in_exp) {
      draw_diffuse_white();
    }

    // AutoExposureMode shown whenever InputExposure == AUTO; hidden preserving value otherwise.
    if (const SettingDescriptor* ae_desc = FindSetting("AutoExposureMode");
        ae_desc != nullptr && !RowHidden(*ae_desc, s)) {
      if (const int c = DrawSegRow(ctx, "AutoExposureMode", copy::AUTO_EXPOSURE_MODE_CHOICES,
                                   static_cast<int>(s.auto_exposure_mode), cap_w, false, {}, {});
          c >= 0) {
        s.auto_exposure_mode = static_cast<color::AutoExposureMode>(c);
        changed = true;
      }
    }

    const SettingDescriptor* blend_desc = FindSetting("AutoExposureBlend");
    const bool blend_dis = (blend_desc != nullptr && RowHidden(*blend_desc, s));
    changed |= DrawFloatSilkRow(ctx, "AutoExposureBlend", &s.auto_exposure_blend, 0.f, 100.f, 100.f,
                                def.auto_exposure_blend * 100.f, 100.f, 0, "%", false, false, true, false,
                                blend_dis, "仅在自动混合模式下生效", "自动", vertical::LABEL_WIDTH).changed;

    const SettingDescriptor* adapt_desc = FindSetting("ExposureAdapt");
    const bool meter_unused = (adapt_desc != nullptr && RowHidden(*adapt_desc, s));
    if (const int c = DrawSegRow(ctx, "ExposureAdapt", copy::EXPOSURE_ADAPT_CHOICES,
                                 static_cast<int>(s.exposure_adapt), cap_w, meter_unused, {}, {},
                                 "当前曝光来源未启用独立测光");
        c >= 0) {
      s.exposure_adapt = static_cast<ExposureAdapt>(c);
      changed = true;
    }

    const bool smooth_dis = meter_unused || (s.exposure_adapt != ExposureAdapt::SMOOTH);
    const std::string_view smooth_reason =
        meter_unused ? "当前曝光来源未启用独立测光" : "仅在开启“平滑适应”时生效";
    changed |= DrawFloatSilkRow(ctx, "AdaptBrighterStops", &s.adapt_brighter_stops, 0.1f, 20.0f, 200.f,
                                def.adapt_brighter_stops, 1.f, 1, " 档/s", false, false, false, true,
                                smooth_dis, smooth_reason, "自动", vertical::LABEL_WIDTH).changed;
    changed |= DrawFloatSilkRow(ctx, "AdaptDarkerStops", &s.adapt_darker_stops, 0.1f, 20.0f, 200.f,
                                def.adapt_darker_stops, 1.f, 1, " 档/s", false, false, false, true,
                                smooth_dis, smooth_reason, "自动", vertical::LABEL_WIDTH).changed;

    changed |= DrawFloatSilkRow(ctx, "ChromaClamp", &s.chroma_clamp, 0.f, 3.0f, 30.f,
                                def.chroma_clamp, 1.f, 1, " 档", false, false, false, false,
                                false, {}, "自动", vertical::LABEL_WIDTH).changed;
    changed |= DrawSwitchRow(ctx, "NearBlackGuard", &s.near_black_guard, def.near_black_guard, false);
  });

  return changed;
}

bool DrawPipeCols(const PageRenderContext& ctx) {
  Settings& s_live = *ctx.settings;
  const Settings& def = DefaultSettings();
  const float cap_w = ComboWidthFor(ctx, 1u);
  bool changed = false;

  DrawVerticalCard(ctx, "##pipe_t1", vertical::MakeStableControlId(4u, 0u, "pipe_t1"), "阶段矢量",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    changed |= DrawFloatSilkRow(ctx, "MotionScaleX", &s_live.motion_scale_x, -4.f, 4.f, 40.f,
                                def.motion_scale_x, 1.f, 2, "", true, false, false, false, false, {},
                                "自动", vertical::LABEL_WIDTH).changed;
    changed |= DrawFloatSilkRow(ctx, "MotionScaleY", &s_live.motion_scale_y, -4.f, 4.f, 40.f,
                                def.motion_scale_y, 1.f, 2, "", true, false, false, false, false, {},
                                "自动", vertical::LABEL_WIDTH).changed;

    const bool cq_dis = !ctx.view.cross_queue_passes_available;
    bool cq_val = s_live.allow_cross_queue_passes;
    if (DrawSwitchRow(ctx, "AllowCrossQueuePasses", &cq_val, def.allow_cross_queue_passes, cq_dis,
                      cq_dis ? "仅支持 64 位 Direct3D 12 游戏" : std::string_view{}) &&
        !cq_dis) {
      if (cq_val) {
        ctx.state->enable_warning_key = "AllowCrossQueuePasses";
      } else {
        s_live.allow_cross_queue_passes = false;
        changed = true;
      }
    }

    const bool upsamp_dis = vertical::IsVerticalUpsamplingDisabled(ctx.view, s_live);
    if (const int c = DrawSegRow(ctx, "Upsampling", copy::UPSAMPLING_CHOICES,
                                 static_cast<int>(s_live.upsampling), cap_w, upsamp_dis,
                                 {}, {}, upsamp_dis ? "当前工作分辨率为 100%，无需升采样" : std::string_view{});
        c >= 0 && !upsamp_dis) {
      s_live.upsampling = static_cast<color::Upsampling>(c);
      changed = true;
    }
  });

  DrawVerticalCard(ctx, "##pipe_t2", vertical::MakeStableControlId(4u, 0u, "pipe_t2"), "插帧兼容",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    // 1. PresentWithFrameGen (FG_ORDER = {0, 2, 1}: Off=0, Before=2, After=1; confirm never touches Pass 1 stage)
    const std::array<std::string_view, 3> fg_opts{
        copy::FG_PRESENT_OPT_TIPS[0].label,
        copy::FG_PRESENT_OPT_TIPS[1].label,
        copy::FG_PRESENT_OPT_TIPS[2].label,
    };
    std::array<std::string, 3> fg_why_owned{};
    std::array<std::string_view, 3> fg_why{};
    if (!ctx.view.before_fg_unavailable.empty()) {
      fg_why_owned[2] = LocalizeReasonZh(ctx.view.before_fg_unavailable);
      fg_why[2] = fg_why_owned[2];
    }
    if (const int c = DrawSegRow(ctx, "PresentWithFrameGen", fg_opts, static_cast<int>(s_live.fg_present),
                                 cap_w, false, fg_why, copy::FG_PRESENT_OPT_TIPS, {}, {},
                                 vertical::FG_PRESENT_DISPLAY_ORDER);
        c >= 0) {
      changed |= vertical::ApplyPipeFgPresentClick(static_cast<Settings::FgPresent>(c), &s_live, ctx.state);
    }

    // 2. UICorrection
    const std::array<std::string_view, 3> ui_opts{
        copy::UI_CORRECTION_OPT_TIPS[0].label,
        copy::UI_CORRECTION_OPT_TIPS[1].label,
        copy::UI_CORRECTION_OPT_TIPS[2].label,
    };
    const std::string ui_note = LocalizeReasonZh(ctx.view.ui_correction_note);
    if (const int c = DrawSegRow(ctx, "UICorrection", ui_opts, static_cast<int>(s_live.ui_correction),
                                 cap_w, false, {}, copy::UI_CORRECTION_OPT_TIPS, {}, ui_note);
        c >= 0) {
      s_live.ui_correction = static_cast<UiCorrection>(c);
      changed = true;
    }

    // 3. VulkanNr (preserves VkRoutePickMovesStage in addon.cpp)
    const std::array<std::string_view, 3> vk_opts{
        copy::VULKAN_NR_OPT_TIPS[0].label,
        copy::VULKAN_NR_OPT_TIPS[1].label,
        copy::VULKAN_NR_OPT_TIPS[2].label,
    };
    const bool vk_dis = !ctx.view.vulkan_nr_unavailable.empty();
    const std::string vk_dis_zh = vk_dis ? LocalizeReasonZh(ctx.view.vulkan_nr_unavailable) : std::string{};
    std::array<std::string, 3> vk_why_owned{};
    std::array<std::string_view, 3> vk_why{};
    if (!vk_dis) {
      if (!ctx.view.vulkan_native_unavailable.empty()) {
        vk_why_owned[0] = LocalizeReasonZh(ctx.view.vulkan_native_unavailable);
        vk_why[0] = vk_why_owned[0];
      }
      if (!ctx.view.vulkan_d3d12_unavailable.empty()) {
        vk_why_owned[1] = LocalizeReasonZh(ctx.view.vulkan_d3d12_unavailable);
        vk_why[1] = vk_why_owned[1];
      }
    }
    const int vk_shown = ctx.view.vulkan_nr_running
        ? static_cast<int>(*ctx.view.vulkan_nr_running)
        : static_cast<int>(s_live.vulkan_nr);
    const std::string vk_note = vk_dis ? std::string{} : LocalizeReasonZh(ctx.view.vulkan_nr_note);
    if (const int c = DrawSegRow(ctx, "VulkanNr", vk_opts, vk_shown, cap_w, vk_dis, vk_why,
                                 copy::VULKAN_NR_OPT_TIPS, vk_dis_zh, vk_note);
        c >= 0 && !vk_dis) {
      s_live.vulkan_nr = static_cast<VulkanNrMode>(c);
      changed = true;
    }

    // 4. HideHudless
    const SettingDescriptor* hh_desc = FindSetting("HideHudless");
    const bool hh_dis = (hh_desc != nullptr && RowHidden(*hh_desc, s_live));
    changed |= DrawSwitchRow(ctx, "HideHudless", &s_live.hide_hudless, def.hide_hudless, hh_dis,
                             "仅在插帧呈现策略未关闭时生效");
  });

  return changed;
}

bool DrawSysCols(const PageRenderContext& ctx) {
  const float s_scale = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s_scale);
  Settings& s = *ctx.settings;
  const Settings& def = DefaultSettings();
  const r24::Palette& pal = r24::PaletteFor(s.ui_palette);
  const float cap_w = ComboWidthFor(ctx, 1u);
  bool changed = false;

  DrawVerticalCard(ctx, "##sys_t1", vertical::MakeStableControlId(5u, 0u, "sys_t1"), "外观热键",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    // 1. UiPalette (5 swatches)
    {
      const uint32_t row_id = vertical::MakeStableControlId(5u, 0u, "UiPalette");
      const RowFocusGuard focus_guard(ctx, row_id);
      const float avail_w = std::max(std::round(140.f * s_scale), r24::TrayContentAvailX());
      const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
      const float dots_w = 4.f * std::round(20.f * s_scale) + std::round(36.f * s_scale) + 4.f * std::round(9.f * s_scale);
      const float dots_h = std::round(26.f * s_scale);

      ImGui::PushID(static_cast<int>(row_id));
      ImGui::SetCursorScreenPos(row_min);
      ImGui::InvisibleButton("##pal_lbl", {std::max(10.f, avail_w - dots_w - std::round(8.f * s_scale)), row_h});
      const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);

      ImGui::SetCursorScreenPos(r24::SnapPos(row_max.x - dots_w, row_min.y + (row_h - dots_h) * 0.5f));
      const r24::PaletteDotsResult dots = r24::PaletteDots("##pal_dots", &s.ui_palette);
      if (dots.changed) changed = true;

      ImGui::SetCursorScreenPos({row_min.x, row_max.y});
      ImGui::Dummy({0.f, 0.f});

      const r24::FontScope font(13.f);
      const std::string lbl(SettingLabel("UiPalette", "界面配色"));
      const ImVec2 lsz = ImGui::CalcTextSize(lbl.c_str(), nullptr, false, -1.f);
      const ImU32 lbl_col = Col((lbl_hovered || dots.hovered >= 0) ? TextPrimary() : TextSecondary());
      ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x, r24::ComputeOpticalTextCenterY(row_min.y, row_h, lsz.y, lbl)),
                                          lbl_col, lbl.c_str());
      ImGui::PopID();

      if (dots.hovered >= 0) {
        const auto idx = static_cast<uint32_t>(dots.hovered);
        QueueTooltip(ctx, std::string(r24::PaletteFor(idx).name_zh),
                     "", false, dots.hovered_min, dots.hovered_max);
      } else if (lbl_hovered) {
        QueueKeyTooltip(ctx, "UiPalette", false, {}, {}, row_min, row_max);
      }
    }

    // 2. TopIslandPos
    {
      constexpr auto& tips = copy::TOP_ISLAND_POS_OPT_TIPS;
      constexpr std::array options{tips[0].label, tips[1].label, tips[2].label};
      if (const int selected = DrawSegRow(ctx, "TopIslandPos", options, static_cast<int>(s.top_island_pos),
                                          cap_w, false, {}, tips); selected >= 0) {
        s.top_island_pos = static_cast<uint32_t>(selected);
        changed = true;
      }
    }

    // 3. PanelKey (cannot clear; right-click resets to VK_F8)
    {
      const uint32_t row_id = vertical::MakeStableControlId(5u, 0u, "PanelKey");
      const RowFocusGuard focus_guard(ctx, row_id);
      const float avail_w = std::max(std::round(140.f * s_scale), r24::TrayContentAvailX());
      const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
      const float hk_w = r24::ComputeHalfCapsuleWidth(cap_w);

      ImGui::PushID(static_cast<int>(row_id));
      ImGui::SetCursorScreenPos(row_min);
      ImGui::InvisibleButton("##pk_lbl", {std::max(10.f, avail_w - hk_w - std::round(8.f * s_scale)), row_h});
      const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);

      ImGui::SetCursorScreenPos(r24::SnapPos(row_max.x - hk_w, row_min.y));
      const r24::HotkeyPillResult hk = r24::HotkeyPill(
          "##pk_pill", "PanelKey", &s.panel_key, def.panel_key, /*clearable=*/false,
          ctx.state, ctx.view.last_key_pressed, pal, hk_w);
      if (hk.changed) changed = true;

      ImGui::SetCursorScreenPos({row_min.x, row_max.y});
      ImGui::Dummy({0.f, 0.f});

      const r24::FontScope font(13.f);
      const std::string lbl(SettingLabel("PanelKey", "面板呼出热键"));
      const ImVec2 lsz = ImGui::CalcTextSize(lbl.c_str(), nullptr, false, -1.f);
      const ImU32 lbl_col = Col((lbl_hovered || hk.hovered) ? TextPrimary() : TextSecondary());
      ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x, r24::ComputeOpticalTextCenterY(row_min.y, row_h, lsz.y, lbl)),
                                          lbl_col, lbl.c_str());
      ImGui::PopID();

      if (lbl_hovered || hk.hovered) {
        if (s.panel_key != 0u && s.panel_key == ctx.view.reshade_overlay_vk) {
          QueueTooltip(ctx, std::string(PageCopy("PanelKey")->tip_line1),
                       std::string(copy::PANEL_KEY_CONFLICT_TIP), true, row_min, row_max);
        } else {
          QueueKeyTooltip(ctx, "PanelKey", false, {}, {}, row_min, row_max);
        }
      }
    }

    // 4. EnableKey (clearable by right-click)
    {
      const uint32_t row_id = vertical::MakeStableControlId(5u, 0u, "EnableKey");
      const RowFocusGuard focus_guard(ctx, row_id);
      const float avail_w = std::max(std::round(140.f * s_scale), r24::TrayContentAvailX());
      const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 row_max{row_min.x + avail_w, row_min.y + row_h};
      const float hk_w = r24::ComputeHalfCapsuleWidth(cap_w);

      ImGui::PushID(static_cast<int>(row_id));
      ImGui::SetCursorScreenPos(row_min);
      ImGui::InvisibleButton("##ek_lbl", {std::max(10.f, avail_w - hk_w - std::round(8.f * s_scale)), row_h});
      const bool lbl_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);

      ImGui::SetCursorScreenPos(r24::SnapPos(row_max.x - hk_w, row_min.y));
      const r24::HotkeyPillResult hk = r24::HotkeyPill(
          "##ek_pill", "EnableKey", &s.enable_key, def.enable_key, /*clearable=*/true,
          ctx.state, ctx.view.last_key_pressed, pal, hk_w);
      if (hk.changed) changed = true;

      ImGui::SetCursorScreenPos({row_min.x, row_max.y});
      ImGui::Dummy({0.f, 0.f});

      const r24::FontScope font(13.f);
      const std::string lbl(SettingLabel("EnableKey", "效果开关热键"));
      const ImVec2 lsz = ImGui::CalcTextSize(lbl.c_str(), nullptr, false, -1.f);
      const ImU32 lbl_col = Col((lbl_hovered || hk.hovered) ? TextPrimary() : TextSecondary());
      ImGui::GetWindowDrawList()->AddText(r24::SnapPos(row_min.x, r24::ComputeOpticalTextCenterY(row_min.y, row_h, lsz.y, lbl)),
                                          lbl_col, lbl.c_str());
      ImGui::PopID();

      if (lbl_hovered || hk.hovered) {
        QueueKeyTooltip(ctx, "EnableKey", false, {}, {}, row_min, row_max);
      }
    }
  });

  DrawVerticalCard(ctx, "##sys_t2", vertical::MakeStableControlId(5u, 0u, "sys_t2"), "运行兼容",
                   vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
    // 1. GraceSeconds
    changed |= DrawFloatSilkRow(ctx, "GraceSeconds", &s.grace_seconds, 0.f, 60.f, 600.f,
                                def.grace_seconds, 1.f, 0, " 秒", false, false, false, false,
                                false, {}, "自动", vertical::LABEL_WIDTH).changed;

    // 2. AutoRetry
    changed |= DrawSwitchRow(ctx, "AutoRetry", &s.auto_retry, def.auto_retry, false);

    // 3. NgxHooks
    if (const int c = DrawSegRow(ctx, "NgxHooks", copy::NGX_HOOKS_CHOICES, static_cast<int>(s.ngx_hooks), cap_w,
                                 false, {}, {});
        c >= 0) {
      s.ngx_hooks = static_cast<NgxHooksMode>(c);
      changed = true;
    }

    // 4. ForeignNr
    if (const int c = DrawSegRow(ctx, "ForeignNr", copy::FOREIGN_NR_CHOICES, static_cast<int>(s.foreign_nr), cap_w,
                                 false, {}, {});
        c >= 0) {
      s.foreign_nr = static_cast<ForeignNrMode>(c);
      changed = true;
    }

    // 5. StateRestore
    const bool sr_dis = !ctx.view.dlss_unavailable.empty();
    const std::string sr_reason = sr_dis ? LocalizeReasonZh(ctx.view.dlss_unavailable) : std::string{};
    if (const int c = DrawSegRow(ctx, "StateRestore", copy::STATE_RESTORE_CHOICES,
                                 static_cast<int>(s.state_restore), cap_w, sr_dis, {}, {}, sr_reason);
        c >= 0 && !sr_dis) {
      s.state_restore = static_cast<StateRestore>(c);
      changed = true;
    }

    // 6. Conditional UseD3D9Ex (shown only in Direct3D 9 games)
    if (ctx.view.d3d9ex_unavailable.empty()) {
      const std::string note = LocalizeReasonZh(ctx.view.d3d9ex_readout);
      changed |= DrawSwitchRow(ctx, "UseD3D9Ex", &s.use_d3d9ex, def.use_d3d9ex, false, {}, note);
    }

    // 7. LogLevel
    const auto log_cmb = DrawComboRow(ctx, "LogLevel", copy::LOG_LEVEL_CHOICES,
                                      static_cast<int>(s.log_level), cap_w, false);
    if (log_cmb.changed) {
      s.log_level = static_cast<nr::LogLevel>(log_cmb.selected_index);
      changed = true;
    }
  });

  return changed;
}

}  // namespace

std::string LocalizeReasonZh(std::string_view reason) {
  if (reason.empty()) return {};
  if (reason == FG_PRESENT_OFF_REASON) return "已开启帧生成：请先在管线路由中开启插帧呈现策略";
  if (reason == DLSS_NOT_SEEN_REASON) return "游戏使用 DLSS 渲染后即可选择";
  if (reason == DLSS_OFF_REASON) return "游戏当前未开启 DLSS，请先在游戏设置中启用";
  if (reason == VULKAN_CPU_ORDERED_MOTION) return "需要支持 GPU 排序的 Vulkan 桥接，当前设备不支持";
  if (reason == VULKAN_SECOND_QUEUE_MOTION) return "游戏在独立队列执行呈现，复制 DLSS 矢量会阻塞渲染线程";
  if (reason == VULKAN_NGX_SHUT_DOWN_REASON) return "游戏已关闭此设备的 NVIDIA NGX，重启游戏前帧内阶段保持禁用";
  if (reason == VULKAN_NGX_SHUT_DOWN_PRESENT_REASON) return "NR 在帧内运行时游戏关闭了 NGX，重启前将保持停用";
  if (reason == D3D12_NGX_SHUT_DOWN_REASON) return "游戏已关闭 NVIDIA NGX，等待游戏重新启动 DLSS 后自动恢复";
  if (reason == D3D12_NGX_ABANDONED_REASON) return "游戏在 NR 尚未完成时关闭了 NGX，重启游戏前此设备保持停用";
  if (reason == PRIVATE_DEVICE_STOPPED_TWICE_REASON) return "NR 本次运行已连续停止两次，重启游戏前保持停用";
  if (reason == PRIVATE_DEVICE_STOPPED_FINAL_REASON) return "NR 已停止且此游戏 D3D12 运行时无法新建设备，请重启游戏";
  if (reason == VULKAN_MATCH_GAME_REASON) return "Vulkan 下，跟随游戏仅在超分后或超分前阶段可用";
  if (reason == FOREIGN_D3D12_DLSS_REASON) return "游戏 DLSS 运行在独立的第三方 D3D12 设备上，仅可在最终帧运行";
  if (reason == ONE_STAGE_REASON) return "当前后端路由下所有叠层均在同一阶段运行";
  if (reason == BRIDGED_DLSS_REASON) return "超分前与超分后需要 64 位 Direct3D 11 / 12 或 Vulkan 游戏";
  if (reason == BEFORE_FG_API_REASON) return "插帧前仅支持 Direct3D 12 与 Vulkan 上的 Streamline 帧生成";
  if (reason == BEFORE_FG_NO_STREAMLINE_REASON) return "插帧前需要游戏已加载 Streamline 帧生成模块";
  if (reason == BEFORE_FG_FG_OFF_REASON) return "插帧前需要游戏设置中已开启帧生成功能";
  if (reason == DIFFUSE_WHITE_SRGB_REASON) return "标准 sRGB 画面为显示参考信号，无需调整漫反射白点";
  if (reason == SRGB_FIX_REASON) return "标准 sRGB 画面不经过场景线性转换，此项自动跳过";
  if (reason == LINEAR_UNIT_REASON) return "线性基准亮度仅对线性 BT.709 与 scRGB 编码画面生效";

  std::string out = ui::Localize(Language::SIMPLIFIED_CHINESE, reason);
  // Normalize legacy stage terms and strip middle dots / corner brackets if any appeared.
  ReplaceAll(&out, "DLSS前", "超分前");
  ReplaceAll(&out, "DLSS后", "超分后");
  ReplaceAll(&out, "最终渲染", "最终帧");
  ReplaceAll(&out, "“", "");
  ReplaceAll(&out, "”", "");
  ReplaceAll(&out, "\xE3\x80\x8C", "");
  ReplaceAll(&out, "\xE3\x80\x8D", "");
  ReplaceAll(&out, "\xE3\x80\x8E", "");
  ReplaceAll(&out, "\xE3\x80\x8F", "");
  ReplaceAll(&out, "\xC2\xB7", " ");
  ReplaceAll(&out, "\xE2\x80\xA2", " ");
  return out;
}

std::string FormatStageZh(SourcePick stage, bool before_framegen) {
  switch (stage) {
    case SourcePick::BEFORE_UPSCALING: return "超分前";
    case SourcePick::AFTER_DLSS:       return "超分后";
    case SourcePick::PRESENT:          return before_framegen ? "插帧前" : "最终帧";
  }
  return "最终帧";
}

bool IsTabDirty(uint32_t tab_index, const Settings& s, uint32_t active_pass,
                const Settings& baseline, bool legacy_runtime) {
  if (legacy_runtime) {
    Settings eff = s;
    eff.preset = baseline.preset;
    for (size_t i = 0u; i < eff.passes.size(); ++i) {
      eff.passes[i].preset = baseline.passes[i].preset;
    }
    return IsVerticalTabDirty(vertical::VerticalTabToUiTab(tab_index), eff, active_pass, baseline);
  }
  return IsVerticalTabDirty(vertical::VerticalTabToUiTab(tab_index), s, active_pass, baseline);
}

bool ResetTabToDefaults(uint32_t tab_index, const OverlayView& view, Settings* settings, OverlayState* state) {
  if (settings == nullptr || state == nullptr) return false;
  const uint32_t tab = vertical::ClampVerticalTab(tab_index);
  const UiTab ui_tab = vertical::VerticalTabToUiTab(tab);
  const uint32_t p = std::clamp(state->active_pass, 1u, MAX_PASSES);
  const Settings& d = DefaultSettings();
  const uint32_t keep_p1_preset = settings->preset;
  const uint32_t keep_later_preset = (p >= 2u && p <= MAX_PASSES) ? settings->passes[p - 2u].preset : 0u;
  const bool changed = ResetVerticalTab(ui_tab, settings, p, d);
  if (view.legacy_runtime && tab == 0u) {
    if (p <= 1u) settings->preset = keep_p1_preset;
    else settings->passes[p - 2u].preset = keep_later_preset;
  }
  if (tab == 0u) {
    if (p <= 1u) {
      state->setup_settle.ClickedBest(SetupRow::STAGE, static_cast<uint32_t>(SourcePickOf(d, view.dlss_explicit)), view.setup);
      state->setup_settle.ClickedBest(SetupRow::RESOLUTION, static_cast<uint32_t>(d.resolution_mode), view.setup);
    } else {
      state->force_save_pass_mask |= (1u << (p - 2u));
    }
  } else if (tab == 4u) {
    // Pipe reset explicitly preserves Pass 1 stage (Source/PreUpscale).
    state->setup_settle.ClickedBest(SetupRow::MOTION, static_cast<uint32_t>(MotionPickOf(d)), view.setup, true);
  } else if (tab == 5u) {
    state->capturing_key = false;
    state->capturing_key_target.reset();
    state->snippet_buf.fill('\0');
    state->snippet_synced.clear();
  }
  return changed;
}

std::string LocalizeSafetyFeatureZh(std::string_view feature) {
  if (feature == "Direct3D 9Ex") return "Direct3D 9Ex 兼容路径";
  if (feature == "Vulkan device adjustments") return "Vulkan 设备扩展适配";
  if (feature == "Vulkan NGX device extensions") return "Vulkan NGX 扩展适配";
  if (feature == "After DLSS") return "超分后接入阶段";
  if (feature == "Vulkan Native NR") return "Vulkan 原生路径";
  return LocalizeReasonZh(feature);
}

AlertSummary EvaluateActiveAlert(const OverlayView& view, const Settings& settings) {
  AlertSummary out;

  const bool before_fg_conflict =
      settings.before_fg_motion == Settings::FgMotion::SELECT &&
      (view.card.reason.find("after frame generation") != std::string_view::npos ||
       view.details_note.find("after frame generation") != std::string_view::npos ||
       view.card.before_fg_note.find("after frame generation") != std::string_view::npos);

  if (!view.safety_locks.empty()) {
    out.present = true;
    out.kind = "safety_locks";
    out.text = std::string(copy::ALERT_SAFETY_LOCK_TEXT);
    for (const auto& lock : view.safety_locks) {
      if (lock.setting != nullptr && settings.*(lock.setting) != lock.restore_value) {
        out.can_clear_locks = true;
      }
      if (lock.retry_now) {
        out.can_retry = true;
      }
    }
    if (out.can_clear_locks) {
      out.primary_label = std::string(copy::ALERT_SAFETY_LOCK_ACTION);
    } else if (out.can_retry) {
      out.primary_label = std::string(copy::ALERT_RETRY_ACTION);
    }
    out.signature = HashAlertSignature(out.kind, out.text, view.safety_locks.size());
    return out;
  }

  if (view.card.stage == CardStage::RUNTIME) {
    out.present = true;
    out.kind = "runtime";
    size_t variant = 1u;
    if (view.card.runtime_problem == nr::RuntimeLoadProblem::INVALID_FILE) {
      out.text = std::string(copy::ALERT_BAD_RUNTIME_TEXT);
      variant = 3u;
    } else if (view.card.runtime_problem == nr::RuntimeLoadProblem::MISSING_DEPENDENCY) {
      out.text = std::string(copy::ALERT_DEP_RUNTIME_TEXT);
      variant = 4u;
    } else {
      const bool copy_from_game = (view.card.runtime_problem == nr::RuntimeLoadProblem::ALREADY_MAPPED) ||
                                  (view.card.runtime_problem == nr::RuntimeLoadProblem::NONE &&
                                   view.card.title.find("not found") == std::string_view::npos);
      out.text = std::string(copy_from_game ? copy::ALERT_COPY_RUNTIME_TEXT : copy::ALERT_MISSING_RUNTIME_TEXT);
      variant = copy_from_game ? 2u : 1u;
    }
    out.signature = HashAlertSignature(out.kind, out.text, variant);
    return out;
  }

  if (before_fg_conflict) {
    out.present = true;
    out.kind = "before_fg_motion";
    out.text = std::string(copy::ALERT_BEFORE_FG_MOTION_TEXT);
    out.primary_label = std::string(copy::ALERT_BEFORE_FG_DLSS_ACTION);
    out.secondary_label = std::string(copy::ALERT_BEFORE_FG_OFF_ACTION);
    out.is_before_fg_conflict = true;
    out.signature = HashAlertSignature(out.kind, out.text, 1u);
    return out;
  }

  if (view.card.button == CardButton::RETRY_NOW &&
      (view.card.stage == CardStage::SESSION || view.card.stage == CardStage::DEVICE)) {
    out.present = true;
    out.kind = "retry";
    out.text = std::string(copy::ALERT_CONNECTION_LOST_TEXT);
    out.primary_label = std::string(copy::ALERT_RETRY_ACTION);
    out.can_retry = true;
    out.signature = HashAlertSignature(out.kind, out.text, 1u);
    return out;
  }

  if (view.card.button == CardButton::CLEAR_LATCH && settings.dlss_placement_blocked) {
    out.present = true;
    out.kind = "dlss_latch";
    out.text = std::string(copy::ALERT_SAFETY_LOCK_TEXT);
    out.primary_label = std::string(copy::ALERT_SAFETY_LOCK_ACTION);
    out.can_clear_locks = true;
    out.signature = HashAlertSignature(out.kind, out.text, 1u);
    return out;
  }

  return out;
}

bool ApplyAlertPrimaryAction(const AlertSummary& alert, const OverlayView& view, Settings* settings, OverlayState* state) {
  if (settings == nullptr || state == nullptr) return false;
  bool changed = false;
  if (alert.is_before_fg_conflict) {
    settings->before_fg_motion = Settings::FgMotion::DLSS;
    changed = true;
  } else if (alert.can_clear_locks) {
    for (const auto& lock : view.safety_locks) {
      if (lock.setting != nullptr && settings->*(lock.setting) != lock.restore_value) {
        settings->*(lock.setting) = lock.restore_value;
        changed = true;
      }
    }
    if (settings->dlss_placement_blocked) {
      settings->dlss_placement_blocked = false;
      changed = true;
    }
  } else if (alert.can_retry) {
    state->retry_now = true;
  }
  return changed;
}

bool ApplyAlertSecondaryAction(const AlertSummary& alert, Settings* settings) {
  if (settings == nullptr || !alert.is_before_fg_conflict) return false;
  settings->before_fg_motion = Settings::FgMotion::OFF;
  return true;
}

bool HandleEnableKeyCapture(const OverlayView& view, Settings* settings, OverlayState* state, bool widget_hovered) {
  if (settings == nullptr || state == nullptr) return false;
  if (!state->capturing_key || state->capturing_key_target != "EnableKey") return false;
  state->capture_seen = std::chrono::steady_clock::now();
  if (widget_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
    const bool changed = (settings->enable_key != 0u);
    settings->enable_key = 0u;
    state->capturing_key = false;
    state->capturing_key_target.reset();
    return changed;
  }
  if (view.last_key_pressed != 0u) {
    bool changed = false;
    if (view.last_key_pressed != VK_ESCAPE && view.last_key_pressed <= 255u) {
      if (settings->enable_key != view.last_key_pressed) {
        settings->enable_key = view.last_key_pressed;
        changed = true;
      }
    }
    state->capturing_key = false;
    state->capturing_key_target.reset();
    state->key_captured_this_frame = true;
    return changed;
  }
  return false;
}

r24::ComboPopupState TakeOrResetComboPopup(const OverlayState* owner, bool clear_now) {
  std::lock_guard<std::mutex> lock(g_combo_slot_mutex);
  if (g_combo_slot.owner != owner || clear_now) {
    g_combo_slot.owner = owner;
    g_combo_slot.popup = {};
    return {};
  }
  return std::move(g_combo_slot.popup);
}

void StoreComboPopup(const OverlayState* owner, r24::ComboPopupState popup) {
  std::lock_guard<std::mutex> lock(g_combo_slot_mutex);
  g_combo_slot.owner = owner;
  g_combo_slot.popup = std::move(popup);
}

void ClearComboPopupIfOwner(const OverlayState* owner) {
  std::lock_guard<std::mutex> lock(g_combo_slot_mutex);
  if (g_combo_slot.owner == owner) {
    g_combo_slot.popup = {};
  }
}

bool DrawTabHeaderControls(uint32_t tab_index, const PageRenderContext& ctx, float right_edge_x, float row_y) {
  if (ctx.settings == nullptr || ctx.state == nullptr) return false;
  const Settings& base = DefaultSettings();
  const uint32_t tab = vertical::ClampVerticalTab(tab_index);
  const float s = r24::CurrentUiScale();
  const float row_h = RowHeightPx(s);
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const bool read_only = ctx.state->defaults_view;
  bool changed = false;

  const auto draw_reset_btn = [&](float right_x) -> float {
    char rst_buf[32];
    const char* rst_lbl = "复位本页";
    const uint32_t active_p = std::clamp(ctx.state->active_pass, 1u, std::max(1u, ctx.settings->pass_count));
    if (tab == 0u && ctx.settings->pass_count > 1u) {
      std::snprintf(rst_buf, sizeof(rst_buf), "复位第 %u 层", active_p);
      rst_lbl = rst_buf;
    }
    const r24::FontScope f(12.f);
    const ImVec2 tsz = ImGui::CalcTextSize(rst_lbl, nullptr, false, -1.f);
    const float pad_x = std::round(12.f * s);
    const float ico_sz = std::round(vertical::HEADER_RESET_ICON_SIZE * s);
    const float ico_gap = std::round(vertical::HEADER_RESET_ICON_GAP * s);
    const float bw = std::round(ico_sz + ico_gap + tsz.x + pad_x * 2.f);
    const float bh = row_h;
    const float bx = std::round(right_x - bw);
    const float by = row_y + std::round((row_h - bh) * 0.5f);
    const bool lock_reset = read_only && (tab <= 2u);
    const bool dis = lock_reset || !IsTabDirty(tab, *ctx.settings, active_p, base, ctx.view.legacy_runtime);

    ImGui::SetCursorScreenPos({bx, by});
    const r24::WidgetResult r = r24::CapsuleButton(
        {.id = "##page_rst_btn", .label = rst_lbl, .width = bw, .height = bh,
         .rounding = std::round(10.f * s), .font_px = 12.f, .pad_x = pad_x,
         .disabled = dis, .reset_icon = true},
        pal);
    if (r.changed && !dis) {
      changed |= ResetTabToDefaults(tab, ctx.view, ctx.settings, ctx.state);
    }
    if (r.hovered) {
      if (tab == 0u) {
        QueueTooltip(ctx, std::format("复位第 {} 层", active_p),
                     lock_reset ? "对比原厂默认模式下不可复位个人参数" : "", lock_reset, r.rect_min, r.rect_max);
      } else {
        QueueKeyTooltip(ctx, "ResetCurrentPage", lock_reset, "对比原厂默认模式下不可复位个人参数", {}, r.rect_min, r.rect_max);
      }
    }
    return bx;
  };

  if (tab == 5u) {
    const auto& row_copy = *PageCopy("RestoreAllDefaults");
    const r24::FontScope font(12.f);
    const float pad = std::round(12.f * s);
    const float all_w = std::round(ImGui::CalcTextSize(row_copy.label.data()).x + 2.f * pad +
                                   std::round(vertical::HEADER_RESET_ICON_SIZE * s) +
                                   std::round(vertical::HEADER_RESET_ICON_GAP * s));
    const float all_x = std::round(right_edge_x - all_w);
    ImGui::SetCursorScreenPos({all_x, row_y});
    const auto button = r24::CapsuleButton(
        {.id = "##ask_rst_all", .label = row_copy.label.data(), .width = all_w,
         .height = row_h, .rounding = std::round(10.f * s), .pad_x = pad, .reset_icon = true}, pal);
    if (button.changed) ctx.state->confirm_restore = true;
    if (button.hovered) QueueKeyTooltip(ctx, "RestoreAllDefaults", false, {}, {}, button.rect_min, button.rect_max);
    (void)draw_reset_btn(all_x - std::round(8.f * s));
    return changed;
  }

  float next_right = draw_reset_btn(right_edge_x);

  if (tab == 1u) {
    const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
    bool val = active.look.enabled;
    const float sw_w = std::round(44.f * s);
    const float sw_h = std::round(22.f * s);
    const float gap_after_sw = std::round(8.f * s);
    const float gap_before_sw = std::round(6.f * s);
    const r24::FontScope f12(12.f);
    const char* lbl = "启用";
    const ImVec2 tsz = ImGui::CalcTextSize(lbl, nullptr, false, -1.f);
    const float sw_x = std::round(next_right - gap_after_sw - sw_w);
    const float lbl_x = std::round(sw_x - gap_before_sw - tsz.x);
    ImGui::GetWindowDrawList()->AddText(r24::SnapPos(lbl_x, r24::ComputeOpticalTextCenterY(row_y, row_h, tsz.y, lbl)),
                                        Col(TextSecondary()), lbl);
    ImGui::SetCursorScreenPos(r24::SnapPos(sw_x, row_y + (row_h - sw_h) * 0.5f));
    const r24::WidgetResult sw = r24::SwitchPill("##hdr_shape_en", &val, true, pal, read_only);
    if (sw.changed && !read_only) {
      ctx.settings->look.enabled = val;
      changed = true;
    }
    if (sw.hovered) {
      QueueKeyTooltip(ctx, "ShapeResult", read_only, "对比原厂默认模式下为只读预览", {}, sw.rect_min, sw.rect_max);
    }
  } else if (tab == 2u) {
    const Settings active = read_only ? DefaultsView(*ctx.settings) : *ctx.settings;
    const bool picking = ctx.state->person_pick.active;
    const auto unavail = vertical::PersonUnavailable(ctx.view, active, picking);
    const bool mask_dis = read_only || !unavail.empty() || active.person_mask == 0u;

    const r24::FontScope f12(12.f);
    const char* mask_lbl = "显示范围";
    const float mask_pad_x = std::round(12.f * s);
    const ImVec2 msz = ImGui::CalcTextSize(mask_lbl, nullptr, false, -1.f);
    const float mask_w = std::round(msz.x + mask_pad_x * 2.f);
    const float gap_ctrl = std::round(8.f * s);
    const float gap_before_sw = std::round(6.f * s);
    const float mask_x = std::round(next_right - gap_ctrl - mask_w);
    ImGui::SetCursorScreenPos(r24::SnapPos(mask_x, row_y));
    const r24::WidgetResult mb = r24::CapsuleButton(
        {.id = "##hdr_person_show", .label = mask_lbl, .width = mask_w, .height = row_h,
         .rounding = std::round(10.f * s), .pad_x = mask_pad_x,
         .active = active.person_show != 0u && !mask_dis, .disabled = mask_dis},
        pal);
    if (mb.changed && !mask_dis) {
      ctx.settings->person_show = active.person_show ? 0u : 1u;
      changed = true;
    }
    if (mb.hovered) {
      QueueKeyTooltip(ctx, "PersonShow", mask_dis,
                      read_only ? "对比原厂默认模式下为只读预览" : !unavail.empty() ? unavail : "请先开启启用开关", {},
                      mb.rect_min, mb.rect_max);
    }

    const float sw_w = std::round(44.f * s);
    const float sw_h = std::round(22.f * s);
    const char* person_lbl = "启用";
    const ImVec2 ksz = ImGui::CalcTextSize(person_lbl, nullptr, false, -1.f);
    const float sw_x = std::round(mask_x - gap_ctrl - sw_w);
    const float lbl_x = std::round(sw_x - gap_before_sw - ksz.x);
    ImGui::GetWindowDrawList()->AddText(r24::SnapPos(lbl_x, r24::ComputeOpticalTextCenterY(row_y, row_h, ksz.y, person_lbl)),
                                        Col(TextSecondary()), person_lbl);
    const bool retry_switch = active.person_mask != 0u && unavail == copy::person::FAILED.why;
    const bool person_dis = read_only || (!unavail.empty() && !retry_switch);
    bool person_val = active.person_mask != 0u && (unavail.empty() || retry_switch);
    ImGui::SetCursorScreenPos(r24::SnapPos(sw_x, row_y + (row_h - sw_h) * 0.5f));
    const r24::WidgetResult sw = r24::SwitchPill("##hdr_person", &person_val, false, pal, person_dis);
    if (sw.changed && !person_dis) {
      ctx.settings->person_mask = person_val ? 2u : 0u;
      changed = true;
    }
    if (sw.hovered || ImGui::IsMouseHoveringRect({lbl_x, row_y}, {sw_x + sw_w, row_y + row_h})) {
      QueueKeyTooltip(ctx, "PersonMask", person_dis,
                      read_only ? "对比原厂默认模式下为只读预览" : std::string_view(unavail), {},
                      sw.rect_min, sw.rect_max);
    }
  }

  return changed;
}

bool DrawTabBody(uint32_t tab_index, const PageRenderContext& ctx, ImVec2 /*body_size*/) {
  if (ctx.settings == nullptr || ctx.state == nullptr) {
    g_last_text_input_active.store(false, std::memory_order_relaxed);
    return false;
  }
  const uint32_t tab = vertical::ClampVerticalTab(tab_index);
  vertical::EnsureLookPresetBaselineCache(ctx.view, *ctx.settings, ctx.state);
  ctx.state->drag = {};
  if (tab != 2u && ctx.state->person_pick.active) {
    sources::CancelPersonPick(&ctx.state->person_pick);
  }
  if (tab != 0u) {
    if (ctx.state->look_preset_ui.editing_name) vertical::CancelLookPresetNaming(ctx.state);
    ctx.state->look_preset_ui.mine_popup_open = false;
    ctx.state->look_preset_ui.mine_popup_just_opened = false;
  }
  if (tab != 0u || !ctx.state->look_preset_ui.editing_name) {
    ctx.state->page_text_input_active = false;
    g_last_text_input_active.store(false, std::memory_order_relaxed);
  }

  VerticalFocusStack focus_stack{};
  VerticalFocusStack* prev_stack = std::exchange(g_current_focus_stack, &focus_stack);
  const auto restore_stack = [&] { g_current_focus_stack = prev_stack; };
  const bool read_only = ctx.state->defaults_view;

  bool changed = false;
  if (tab == 0u) {
    const float cap_w = ComboWidthFor(ctx, 1u);
    changed |= DrawPresetCard(ctx, read_only, cap_w);

    const uint32_t active_count = read_only ? 1u : std::clamp(ctx.settings->pass_count, 1u, MAX_PASSES);
    ctx.state->active_pass = std::clamp(ctx.state->active_pass, 1u, active_count);
    const uint32_t pass_idx = std::clamp(ctx.state->active_pass, 1u, std::clamp(ctx.settings->pass_count, 1u, MAX_PASSES));

    DrawVerticalCard(ctx, "##core_hero_faders", vertical::MakeStableControlId(0u, pass_idx, "hero_faders"),
                     {}, vertical::HERO_CARD_LAYOUT_SPEC.rounding, vertical::HERO_CARD_LAYOUT_SPEC.pad_x,
                     vertical::HERO_CARD_LAYOUT_SPEC.pad_bot, [&] {
      changed |= DrawHeroFadersTray(ctx, pass_idx, read_only);
    }, vertical::HERO_CARD_LAYOUT_SPEC.pad_top, vertical::HERO_CARD_LAYOUT_SPEC.pad_bot);

    const uint32_t pass_idx_after =
        std::clamp(ctx.state->active_pass, 1u, std::clamp(ctx.settings->pass_count, 1u, MAX_PASSES));
    DrawVerticalCard(ctx, "##core_rows", vertical::MakeStableControlId(0u, pass_idx_after, "core_rows"),
                     {}, vertical::CARD_ROUNDING, 16.f, 13.f, [&] {
      if (pass_idx_after <= 1u) {
        changed |= DrawPass1RightRows(ctx, read_only, cap_w);
      } else {
        changed |= DrawPassLaterRightRows(ctx, pass_idx_after, read_only, cap_w);
      }
    });
  } else if (tab == 1u) {
    changed |= DrawShapeCols(ctx, read_only);
  } else if (tab == 2u) {
    changed |= DrawFaceCols(ctx, read_only);
  } else if (tab == 3u) {
    changed |= DrawColorCols(ctx);
  } else if (tab == 4u) {
    changed |= DrawPipeCols(ctx);
  } else {
    changed |= DrawSysCols(ctx);
  }

  restore_stack();
  return changed;
}

bool DrawPresetMinePopup(const PageRenderContext& ctx, bool is_vr) {
  if (ctx.settings == nullptr || ctx.state == nullptr) return false;
  LookPresetUiState& ui = ctx.state->look_preset_ui;
  if (!ui.mine_popup_open || !ui.mine_popup_owner_seen) {
    ui.mine_popup_open = false;
    ui.mine_popup_just_opened = false;
    ui.mine_popup_owner_seen = false;
    return false;
  }
  ui.mine_popup_owner_seen = false;

  const float s = r24::CurrentUiScale();
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  constexpr const char* POPUP_ID = "##calibra_preset_mine_popup";
  if (std::exchange(ui.mine_popup_just_opened, false)) {
    ImGui::OpenPopup(POPUP_ID, ImGuiPopupFlags_None);
  }

  const float item_h = std::round(vertical::DROPDOWN_ITEM_HEIGHT * s);
  const float item_gap = std::round(vertical::DROPDOWN_ITEM_GAP * s);
  const float pad = std::round(vertical::DROPDOWN_PAD * s);
  const float sep_extra = ui.user_presets.empty() ? 0.f : std::round(6.f * s);
  const size_t total_rows = ui.user_presets.size() + 1u;
  const float pop_w = std::round(std::max(184.f * s, ui.mine_anchor_max.x - ui.mine_anchor_min.x));
  const float natural_h = pad * 2.f + static_cast<float>(total_rows) * item_h +
                          static_cast<float>(total_rows > 0u ? total_rows - 1u : 0u) * item_gap + sep_extra;
  const float max_pop_h = std::round(280.f * s);
  const bool scrollable = natural_h > max_pop_h;
  const float pop_h = std::min(natural_h, max_pop_h);

  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const r24::Vec2f vp = vertical::ComputeVerticalDropdownPos({
      .anchor_min_x = ui.mine_anchor_min.x,
      .anchor_min_y = ui.mine_anchor_min.y,
      .anchor_max_x = ui.mine_anchor_max.x,
      .anchor_max_y = ui.mine_anchor_max.y,
      .popup_w = pop_w,
      .popup_h = pop_h,
      .display_w = display.x,
      .display_h = display.y,
      .is_vr = is_vr,
      .host_bottom_y = ctx.surface_max.y,
      .ui_scale = s,
  });

  constexpr float kBleed = 2.f;
  ImGui::SetNextWindowPos({vp.x - kBleed, vp.y - kBleed}, ImGuiCond_Always, {0.f, 0.f});
  ImGui::SetNextWindowSize({pop_w + kBleed * 2.f, pop_h + kBleed * 2.f}, ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, 0u);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {kBleed, kBleed});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 0.f});

  bool changed = false;
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
  if (ImGui::BeginPopup(POPUP_ID, flags)) {
    ImDrawList* pop_dl = ImGui::GetWindowDrawList();
    const ImVec2 win_pos = r24::SnapPos(ImGui::GetWindowPos());
    const ImVec2 wmin{win_pos.x + kBleed, win_pos.y + kBleed};
    const ImVec2 wmax{wmin.x + pop_w, wmin.y + pop_h};
    const float pop_r = std::round(12.f * s);
    const float item_r = std::round(8.f * s);

    pop_dl->PushClipRect({0.f, 0.f}, {std::max(1.f, display.x), std::max(1.f, display.y)}, false);
    r24::DrawNeumoRaised(pop_dl, wmin, wmax, pop_r, pal.popup_top, pal.popup_bot, pal, 0.85f, r24::NeumoRelief::Floating);
    pop_dl->PopClipRect();

    const auto active_uid = ParseUserLookPresetId(ctx.settings->look_preset);
    const float ico_sz = item_h;
    const float ico_gap = std::round(2.f * s);
    std::string picked_id;
    std::string rename_id;
    std::string delete_id;
    bool create_new = false;

    const r24::TraySpec list_spec{
        .id = "##pr_mine_list",
        .size = {pop_w, pop_h},
        .rounding = 0.f,
        .pad_x = vertical::DROPDOWN_PAD,
        .pad_y = vertical::DROPDOWN_PAD,
        .pad_top = vertical::DROPDOWN_PAD,
        .pad_bot = vertical::DROPDOWN_PAD,
        .draw_bg = false,
        .expect_scrollbar = scrollable,
        .auto_height = false,
        .scrollbar_right_extra = scrollable ? 6.f : 0.f,
        .scrollbar_width = vertical::SCROLLBAR_WIDTH,
        .scrollbar_right_inset = 3.f,
        .scrollbar_inset_top = 8.f,
        .scrollbar_inset_bot = 8.f,
    };
    const bool list_vis = r24::BeginTray(list_spec);
    if (list_vis) {
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, item_gap});
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const float row_w = std::max(20.f, r24::TrayContentAvailX());
      const float pick_w = std::max(20.f, row_w - (ico_sz + ico_gap) * 2.f);
      const r24::FontScope f12(12.f);
      for (size_t i = 0u; i < ui.user_presets.size(); ++i) {
      const UserLookPreset& m = ui.user_presets[i];
      const bool is_on = active_uid.has_value() && (*active_uid == m.id);
      const ImVec2 rmin = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 pick_max{rmin.x + pick_w, rmin.y + item_h};
      const ImVec2 ren_min{pick_max.x + ico_gap, rmin.y};
      const ImVec2 ren_max{ren_min.x + ico_sz, rmin.y + item_h};
      const ImVec2 del_min{ren_max.x + ico_gap, rmin.y};
      const ImVec2 del_max{del_min.x + ico_sz, rmin.y + item_h};

      ImGui::PushID(static_cast<int>(i));
      ImGui::SetCursorScreenPos(rmin);
      const bool pick_clicked = ImGui::InvisibleButton("##pr_use", {pick_w, item_h});
      const bool pick_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      ImGui::SetCursorScreenPos(ren_min);
      const bool ren_clicked = ImGui::InvisibleButton("##pr_ren", {ico_sz, item_h});
      const bool ren_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      ImGui::SetCursorScreenPos(del_min);
      const bool del_clicked = ImGui::InvisibleButton("##pr_del", {ico_sz, item_h});
      const bool del_hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      ImGui::PopID();

      if (pick_hov || ren_hov || del_hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

      constexpr r24::Rgba hover_bg{255u, 255u, 255u, 11u};
      if (is_on) {
        r24::DrawNeumoRecessed(dl, rmin, pick_max, item_r, pal.recess_top, pal.recess_bot, pal);
      } else if (pick_hov) {
        r24::AddAnalyticRoundedRectFilledGrad(dl, rmin, pick_max, hover_bg, hover_bg, item_r);
      }
      const float pad_l = std::round(10.f * s);
      const std::string fit = EllipsizeText(m.name, std::max(8.f, pick_w - pad_l - std::round(6.f * s)));
      const ImVec2 tsz = ImGui::CalcTextSize(fit.c_str());
      dl->AddText(r24::SnapPos(rmin.x + pad_l, r24::ComputeOpticalTextCenterY(rmin.y, item_h, tsz.y, fit)),
                  Col(is_on || pick_hov ? pal.ink : pal.ink2), fit.c_str());

      if (ren_hov) r24::AddAnalyticRoundedRectFilledGrad(dl, ren_min, ren_max, hover_bg, hover_bg, item_r);
      r24::DrawPencilIcon(dl, {(ren_min.x + ren_max.x) * 0.5f, (ren_min.y + ren_max.y) * 0.5f},
                          s, ren_hov ? pal.ink : pal.ink3);

      if (del_hov) r24::AddAnalyticRoundedRectFilledGrad(dl, del_min, del_max, hover_bg, hover_bg, item_r);
      r24::DrawTrashIcon(dl, {(del_min.x + del_max.x) * 0.5f, (del_min.y + del_max.y) * 0.5f},
                         s, del_hov ? pal.ink : pal.ink3);

      if (ren_hov && ctx.tooltips != nullptr) {
        ctx.tooltips->Push({
            .line1 = std::string(copy::preset::TIP_ICON_RENAME),
            .anchor_min = ren_min,
            .anchor_max = ren_max,
            .dock = ctx.tip_dock,
            .surface_min = ctx.surface_min,
            .surface_max = ctx.surface_max,
            .popup_top_y = vp.y,
        });
      } else if (del_hov && ctx.tooltips != nullptr) {
        ctx.tooltips->Push({
            .line1 = std::string(copy::preset::TIP_ICON_DELETE),
            .anchor_min = del_min,
            .anchor_max = del_max,
            .dock = ctx.tip_dock,
            .surface_min = ctx.surface_min,
            .surface_max = ctx.surface_max,
            .popup_top_y = vp.y,
        });
      }

      if (pick_clicked) picked_id = m.id;
      else if (ren_clicked) rename_id = m.id;
      else if (del_clicked) delete_id = m.id;

      ImGui::SetCursorScreenPos({rmin.x, rmin.y + item_h});
      ImGui::Dummy({0.f, 0.f});
    }

    if (!ui.user_presets.empty()) {
      const ImVec2 sep_p = r24::SnapPos(ImGui::GetCursorScreenPos());
      dl->AddLine({sep_p.x, sep_p.y + std::round(1.f * s)}, {sep_p.x + row_w, sep_p.y + std::round(1.f * s)},
                  Col({255u, 255u, 255u, 18u}), 1.f);
      ImGui::Dummy({0.f, std::round(3.f * s)});
    }
    {
      const ImVec2 rmin = r24::SnapPos(ImGui::GetCursorScreenPos());
      const ImVec2 rmax{rmin.x + row_w, rmin.y + item_h};
      const bool clicked = ImGui::InvisibleButton("##pr_new_item", {row_w, item_h});
      const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        constexpr r24::Rgba hover_bg{255u, 255u, 255u, 11u};
        r24::AddAnalyticRoundedRectFilledGrad(dl, rmin, rmax, hover_bg, hover_bg, item_r);
      }
      const ImVec2 tsz = ImGui::CalcTextSize(copy::preset::MENU_SAVE_NEW.data());
      dl->AddText(r24::SnapPos(rmin.x + std::round(10.f * s),
                               r24::ComputeOpticalTextCenterY(rmin.y, item_h, tsz.y, copy::preset::MENU_SAVE_NEW)),
                  Col(pal.ink), copy::preset::MENU_SAVE_NEW.data());
      if (clicked) create_new = true;
    }
      ImGui::PopStyleVar(1);
    }
    r24::EndTray(list_vis, list_spec);

    if (!picked_id.empty()) {
      changed |= vertical::ApplyUserPresetPick(ctx.view, ctx.settings, ctx.state, picked_id);
      ImGui::CloseCurrentPopup();
    } else if (!rename_id.empty()) {
      vertical::BeginLookPresetNaming(ctx.view, *ctx.settings, ctx.state, /*always_fresh_name=*/false, rename_id);
      ImGui::CloseCurrentPopup();
    } else if (!delete_id.empty()) {
      vertical::RequestDeleteUserLookPreset(ctx.view, ctx.state, delete_id);
      ImGui::CloseCurrentPopup();
    } else if (create_new) {
      vertical::BeginLookPresetNaming(ctx.view, *ctx.settings, ctx.state, /*always_fresh_name=*/true);
      ImGui::CloseCurrentPopup();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      ui.mine_popup_open = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  } else {
    ui.mine_popup_open = false;
  }

  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(1);
  return changed;
}

void DrawConfirmationModals(const PageRenderContext& ctx, bool* settings_changed, bool* any_modal_open) {
  if (settings_changed != nullptr) *settings_changed = false;
  if (any_modal_open != nullptr) *any_modal_open = false;
  if (ctx.settings == nullptr || ctx.state == nullptr) return;

  const vertical::ConfirmModalKind active_kind = vertical::ActiveConfirmModalKind(*ctx.state);

  constexpr const char* MODAL_ID = "##calibra_confirm_modal";
  if (active_kind != vertical::ConfirmModalKind::None && !ctx.state->modal_was_open) {
    ImGui::OpenPopup(MODAL_ID, ImGuiPopupFlags_None);
  }

  if (active_kind == vertical::ConfirmModalKind::None) {
    ctx.state->modal_was_open = false;
    if (ctx.state->person_pick.active) {
      const bool base_ok = vertical::PersonBaseUnavailable(ctx.view, *ctx.settings).empty();
      if (ctx.state->active_tab != 2u || !ctx.settings->enabled || !base_ok || ctx.view.person_has_table) {
        sources::CancelPersonPick(&ctx.state->person_pick);
      } else {
        const bool popup_open = (ctx.combo_popup != nullptr && ctx.combo_popup->open);
        r24::DrawPersonPickOverlay(ctx.state, r24::PaletteFor(ctx.settings->ui_palette),
                                   ctx.surface_min, ctx.surface_max, popup_open, ctx.view.person_depth_state,
                                   ctx.view.ray_reconstruction_active);
      }
    }
    return;
  }

  const float s = r24::CurrentUiScale();
  std::string dynamic_body;
  copy::ModalCopy copy_data{};
  if (active_kind == vertical::ConfirmModalKind::FgPresent) {
    copy_data = copy::MODAL_FG_PRESENT;
  } else if (active_kind == vertical::ConfirmModalKind::CrossQueue) {
    copy_data = copy::MODAL_CROSS_QUEUE;
  } else if (active_kind == vertical::ConfirmModalKind::PresetOverwrite) {
    dynamic_body = std::string(copy::preset::MODAL_OVERWRITE_BODY);
    ReplaceAll(&dynamic_body, "某某", ctx.state->look_preset_ui.pending_overwrite_name);
    copy_data = {copy::preset::MODAL_OVERWRITE_TITLE, dynamic_body, copy::preset::MODAL_CANCEL, copy::preset::MODAL_OVERWRITE_OK};
  } else if (active_kind == vertical::ConfirmModalKind::PresetDelete) {
    dynamic_body = std::string(copy::preset::MODAL_DELETE_BODY);
    ReplaceAll(&dynamic_body, "某某", ctx.state->look_preset_ui.pending_delete_name);
    copy_data = {copy::preset::MODAL_DELETE_TITLE, dynamic_body, copy::preset::MODAL_CANCEL, copy::preset::MODAL_DELETE_OK};
  } else {
    copy_data = copy::MODAL_RESTORE_DEFAULTS;
  }
  const r24::Palette& pal = r24::PaletteFor(ctx.settings->ui_palette);
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const vertical::ConfirmModalMetrics mm = vertical::ComputeConfirmModalMetrics(display.x, s);
  ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::SetNextWindowSize({mm.width, 0.f}, ImGuiCond_Always);

  const float top_extra = std::max(0.f, mm.pad_top - mm.pad_bot);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {mm.pad_x, mm.pad_bot});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, mm.rounding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, static_cast<ImU32>(r24::Rgba{0, 0, 0, 0}.PackAbgr()));

  bool open = true;
  const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
  if (ImGui::BeginPopupModal(MODAL_ID, &open, flags)) {
    ctx.state->modal_was_open = true;
    if (any_modal_open != nullptr) *any_modal_open = true;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wmin = ImGui::GetWindowPos();
    const ImVec2 wsz = ImGui::GetWindowSize();
    const ImVec2 wmax{wmin.x + wsz.x, wmin.y + wsz.y};
    dl->PushClipRect({0.f, 0.f}, {std::max(1.f, display.x), std::max(1.f, display.y)}, false);
    r24::DrawNeumoRaised(dl, wmin, wmax, mm.rounding, pal.popup_top, pal.popup_bot, pal,
                         1.f, r24::NeumoRelief::DeepFloating);
    dl->PopClipRect();

    if (top_extra > 0.5f) {
      ImGui::Dummy({0.f, top_extra});
    }
    {
      const r24::FontScope title_font(15.f);
      ImGui::PushStyleColor(ImGuiCol_Text, Col(pal.ac_hi));
      ImGui::TextWrapped("%s", copy_data.title.data());
      ImGui::PopStyleColor(1);
    }
    ImGui::Dummy({0.f, std::round(6.f * s)});
    {
      const r24::FontScope body_font(13.f);
      ImGui::PushStyleColor(ImGuiCol_Text, Col(TextSecondary()));
      ImGui::TextWrapped("%s", copy_data.body.data());
      ImGui::PopStyleColor(1);
    }
    ImGui::Dummy({0.f, std::round(10.f * s)});

    bool cancel = false;
    bool confirm = false;
    {
      const r24::FontScope btn_font(12.f);
      const float btn_pad = std::round(24.f * s);
      const float btn_h = mm.btn_height;
      const float btn_r = mm.btn_rounding;
      const float btn_gap = mm.btn_gap;
      const float cw = std::round(ImGui::CalcTextSize(copy_data.cancel_label.data(), nullptr, false, -1.f).x + btn_pad);
      const float ow = std::round(ImGui::CalcTextSize(copy_data.confirm_label.data(), nullptr, false, -1.f).x + btn_pad);
      const float avail = ImGui::GetContentRegionAvail().x;
      const float start_x = ImGui::GetCursorPosX() + std::round(std::max(0.f, avail - (cw + btn_gap + ow)));
      const float by = ImGui::GetCursorPosY();

      ImGui::SetCursorPos({start_x, by});
      cancel = r24::CapsuleButton(
          {.id = "##modal_cancel", .label = copy_data.cancel_label.data(), .width = cw, .height = btn_h, .rounding = btn_r},
          pal).changed;
      ImGui::SetCursorPos({start_x + cw + btn_gap, by});
      confirm = r24::CapsuleButton(
          {.id = "##modal_ok", .label = copy_data.confirm_label.data(), .width = ow, .height = btn_h, .rounding = btn_r,
           .active = true, .primary_cta = true},
          pal).changed;
    }

    const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (confirm) {
      if (vertical::ApplyConfirmModalAction(active_kind, vertical::ConfirmModalAction::Confirm,
                                            ctx.view, ctx.settings, ctx.state) &&
          settings_changed != nullptr) {
        *settings_changed = true;
      }
      ImGui::CloseCurrentPopup();
    } else if (cancel || esc || !open) {
      const auto act = cancel ? vertical::ConfirmModalAction::Cancel
          : esc               ? vertical::ConfirmModalAction::Escape
                              : vertical::ConfirmModalAction::Closed;
      (void)vertical::ApplyConfirmModalAction(active_kind, act, ctx.view, ctx.settings, ctx.state);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  } else {
    (void)vertical::ApplyConfirmModalAction(active_kind, vertical::ConfirmModalAction::Closed,
                                            ctx.view, ctx.settings, ctx.state);
  }

  ImGui::PopStyleColor(1);
  ImGui::PopStyleVar(3);
}

bool IsPageTextInputActive() noexcept {
  return g_last_text_input_active.load(std::memory_order_relaxed);
}

}  // namespace calibra::ui::pages
