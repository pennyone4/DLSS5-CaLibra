#include "ui/home_console.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "addon/reshade_api.hpp"
#include "ui/calibra_copy.hpp"
#include "ui/calibra_pages.hpp"
#include "ui/calibra_theme.hpp"
#include "ui/calibra_widgets.hpp"
#include "ui/settings_schema.hpp"
#include "ui/standalone_lifecycle.hpp"
#include "ui/vertical_controls.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui {
namespace {
[[nodiscard]] ImU32 Col(r24::Rgba rgba, float alpha_scale = 1.f) noexcept {
  return static_cast<ImU32>(r24::ScaleAlpha(rgba, alpha_scale * ImGui::GetStyle().Alpha).PackAbgr());
}

[[nodiscard]] bool IsMouseDraggingAny() noexcept {
  return ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsAnyItemActive();
}

void PushShellTooltip(r24::OpticalTooltipQueue* tooltips, std::string line1, std::string line2,
                      bool warning, ImVec2 anchor_min, ImVec2 anchor_max,
                      ImVec2 surface_min, ImVec2 surface_max, const r24::ComboPopupState* combo_popup) {
  if (tooltips == nullptr || line1.empty() || IsMouseDraggingAny()) return;
  if (combo_popup != nullptr && combo_popup->open) return;
  tooltips->Push({
      .line1 = std::move(line1),
      .line2 = std::move(line2),
      .line2_warning = warning,
      .anchor_min = anchor_min,
      .anchor_max = anchor_max,
      .dock = r24::DockMode::ReshadeSideRim,
      .surface_min = surface_min,
      .surface_max = surface_max,
      .popup_top_y = 1e9f,
  });
}

void PushShellCopyTooltip(r24::OpticalTooltipQueue* tooltips, std::string_view key,
                          ImVec2 anchor_min, ImVec2 anchor_max,
                          ImVec2 surface_min, ImVec2 surface_max,
                          const r24::ComboPopupState* combo_popup, std::string_view override_l2 = {}) {
  const copy::SettingCopy* c = copy::FindCopy(key);
  if (c == nullptr || c->tip_line1.empty()) return;
  PushShellTooltip(tooltips, std::string(c->tip_line1),
                   std::string(override_l2.empty() ? c->tip_line2 : override_l2),
                   false, anchor_min, anchor_max, surface_min, surface_max, combo_popup);
}

// Draws a 31x31 neumo square icon button in the standalone top bar (Split / SwapSide / Pin / Close).
bool DrawTopSquareIconButton(const char* id, ImVec2 pos, float size, const r24::Palette& pal,
                             const auto& draw_icon, bool* out_hovered, ImVec2* out_min, ImVec2* out_max,
                             bool toggled = false) {
  const float s = r24::CurrentUiScale();
  const ImVec2 bmin = r24::SnapPos(pos);
  const ImVec2 bmax{bmin.x + size, bmin.y + size};
  ImGui::SetCursorScreenPos(bmin);
  const bool clicked = ImGui::InvisibleButton(id, {size, size});
  const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  const bool active = ImGui::IsItemActive();
  if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float r = std::round(10.f * s);
  if (toggled) {
    r24::DrawNeumoRaised(dl, bmin, bmax, r, hovered ? pal.ac_hot : pal.ac_hi, pal.sw_lo, pal, 0.72f);
  } else if (active) {
    r24::DrawNeumoRecessed(dl, bmin, bmax, r, pal.recess_top, pal.recess_bot, pal);
  } else if (hovered) {
    r24::DrawNeumoRaised(dl, bmin, bmax, r, pal.ctrl_hv_top, pal.ctrl_hv_bot, pal, 0.72f);
  } else {
    r24::DrawNeumoRaised(dl, bmin, bmax, r, pal.ctrl_top, pal.ctrl_bot, pal, 0.72f);
  }
  const r24::Rgba icon_col = toggled ? pal.ac_ink : (hovered ? pal.ink : pal.ink2);
  draw_icon(dl, {(bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f}, s, icon_col);

  if (out_hovered != nullptr) *out_hovered = hovered;
  if (out_min != nullptr) *out_min = bmin;
  if (out_max != nullptr) *out_max = bmax;
  return clicked;
}

}  // namespace

bool DrawVerticalShellContent(const OverlayView& view, Settings* settings, OverlayState* state, bool is_vr,
                              ImVec2 shell_min, ImVec2 shell_max, float ui_scale,
                              const vertical::VerticalOpacityState& opacity,
                              r24::ComboPopupState* combo_popup, r24::OpticalTooltipQueue* tooltips,
                              bool* out_any_modal_open, float* out_desired_height) {
  if (settings == nullptr || state == nullptr) return false;
  const float s = ui_scale;
  const r24::Palette& pal = r24::PaletteFor(settings->ui_palette);
  state->active_tab = vertical::ClampVerticalTab(state->active_tab);
  state->defaults_view = false;
  settings->pass_count = std::clamp(settings->pass_count, 1u, MAX_PASSES);
  state->active_pass = std::clamp(state->active_pass, 1u, settings->pass_count);

  bool changed = false;
  const float pad_x = std::round(vertical::CONTENT_PAD_X * s);
  const float head_pad_top = std::round(vertical::HEAD_PAD_TOP * s);
  const float head_pad_bot = std::round(vertical::HEAD_PAD_BOT * s);
  const float head_gap = std::round(vertical::HEAD_GAP * s);
  const float content_x = shell_min.x + pad_x;
  const float content_w = std::max(1.f, (shell_max.x - shell_min.x) - pad_x * 2.f);
  const float right_edge_x = content_x + content_w;
  float cur_y = shell_min.y + head_pad_top;

  const bool fade_whole_head = opacity.drag_fading;
  if (fade_whole_head) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * opacity.top_bar_alpha);
  }

  // 1a. Top Bar (.rs-top): Power emblem + EnableKey capsule | [Split + SwapSide + Pin + Close on desktop]
  {
    const float row_h = std::round(32.f * s);
    const float btn_h = std::round(31.f * s);
    const float top_pad_x = std::round(12.f * s);
    const float top_pad_y = std::round(8.f * s);
    const float top_h = row_h + top_pad_y * 2.f;
    const ImVec2 top_min{content_x, cur_y};
    const ImVec2 top_max{content_x + content_w, cur_y + top_h};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float top_bg_a0 = opacity.split_fading ? opacity.top_bar_top : opacity.card_top;
    const float top_bg_a1 = opacity.split_fading ? opacity.top_bar_bot : opacity.card_bot;
    const float top_shadow = (opacity.split_fading || opacity.drag_fading) ? opacity.shadow_strength : 1.f;
    const float top_r = std::round(14.f * s);

    const float inner_y = top_min.y + top_pad_y;
    const float gap = std::round(8.f * s);
    float left_x = top_min.x + top_pad_x;
    const float btn_y = inner_y + std::round((row_h - btn_h) * 0.5f);

    // Precompute button rects so Drag-Fade top bar splits cleanly around opaque controls with zero double-alpha.
    const ImVec2 pwr_center{left_x + row_h * 0.5f, inner_y + row_h * 0.5f};
    const float hk_min_w = std::round(66.f * s);
    float hk_actual_w = hk_min_w;
    {
      const r24::FontScope f12(12.f);
      const bool capturing_en = state->capturing_key && state->capturing_key_target.value_or("") == "EnableKey";
      const std::string hk_txt = capturing_en ? std::string("请按键...") : r24::FormatVirtualKeyName(settings->enable_key);
      hk_actual_w = std::round(std::max(hk_min_w, ImGui::CalcTextSize(hk_txt.c_str()).x + 26.f * s));
    }
    const float hk_x = left_x + row_h + gap;
    const float sp_w = is_vr ? 0.f : btn_h;

    if (ImGui::GetStyle().Alpha < 0.99f) {
      std::vector<vertical::RoundedHole> top_holes;
      top_holes.push_back({
          .min_x = pwr_center.x - row_h * 0.5f, .min_y = pwr_center.y - row_h * 0.5f,
          .max_x = pwr_center.x + row_h * 0.5f, .max_y = pwr_center.y + row_h * 0.5f,
          .rounding = row_h * 0.5f, .is_circle = true,
          .cx = pwr_center.x, .cy = pwr_center.y, .radius = row_h * 0.5f,
      });
      top_holes.push_back({
          .min_x = hk_x, .min_y = btn_y, .max_x = hk_x + hk_actual_w, .max_y = btn_y + btn_h,
          .rounding = std::round(10.f * s),
      });
      if (!is_vr) {
        const float close_x = top_max.x - top_pad_x - btn_h;
        const float pin_x = close_x - gap - btn_h;
        const float swap_x = pin_x - gap - btn_h;
        const float sp_x = swap_x - gap - sp_w;
        const float btn_r = std::round(10.f * s);
        top_holes.push_back({.min_x = sp_x, .min_y = btn_y, .max_x = sp_x + sp_w, .max_y = btn_y + btn_h, .rounding = btn_r});
        top_holes.push_back({.min_x = swap_x, .min_y = btn_y, .max_x = swap_x + btn_h, .max_y = btn_y + btn_h, .rounding = btn_r});
        top_holes.push_back({.min_x = pin_x, .min_y = btn_y, .max_x = pin_x + btn_h, .max_y = btn_y + btn_h, .rounding = btn_r});
        top_holes.push_back({.min_x = close_x, .min_y = btn_y, .max_x = close_x + btn_h, .max_y = btn_y + btn_h, .rounding = btn_r});
      }
      std::vector<vertical::ColoredTri2f> top_tris;
      vertical::BuildRoundedRectMinusHoles(
          {top_min.x, top_min.y, top_max.x, top_max.y}, top_r,
          r24::ScaleAlpha(pal.card_top, top_bg_a0), r24::ScaleAlpha(pal.card_bot, top_bg_a1),
          142.f, ImGui::GetStyle().Alpha, top_holes, &top_tris);
      r24::EmitColoredTriangles(dl, top_tris);
    } else {
      r24::DrawNeumoRaised(dl, top_min, top_max, top_r,
                           r24::ScaleAlpha(pal.card_top, top_bg_a0),
                           r24::ScaleAlpha(pal.card_bot, top_bg_a1),
                           pal, top_shadow, r24::NeumoRelief::Card);
    }

    {
      const ImVec2 pmin{left_x, inner_y};
      const ImVec2 pmax{left_x + row_h, inner_y + row_h};
      const ImVec2 center{left_x + row_h * 0.5f, inner_y + row_h * 0.5f};
      ImGui::SetCursorScreenPos(pmin);
      const bool clicked = ImGui::InvisibleButton("##sv_master_pwr", {row_h, row_h});
      const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      const bool held = ImGui::IsItemActive();
      if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        PushShellCopyTooltip(tooltips, "Enabled", pmin, pmax, shell_min, shell_max, combo_popup);
      }
      r24::DrawIslandButton(dl, center, row_h * 0.5f, settings->enabled || held, hovered, pal);
      r24::DrawCaLibraBrandEmblem(dl, center, 20.f * s, settings->enabled ? pal.ac_hi : pal.ink3);
      if (clicked) {
        changed |= vertical::ApplyShellTopBarAction(vertical::ShellTopBarAction::TogglePower, settings, state);
      }
      left_x = pmax.x + gap;
    }

    {
      ImGui::SetCursorScreenPos({left_x, btn_y});
      const r24::HotkeyPillResult hk = r24::HotkeyPill(
          "##sv_top_enable_key", "EnableKey", &settings->enable_key, DefaultSettings().enable_key,
          /*clearable=*/true, state, view.last_key_pressed, pal, hk_min_w);
      if (hk.changed) changed = true;
      if (hk.hovered) {
        PushShellCopyTooltip(tooltips, "EnableKey", hk.rect_min, hk.rect_max, shell_min, shell_max, combo_popup);
      }
    }

    // Desktop right-side action buttons: SplitCompare + SwapSide + Pin + Close.
    if (!is_vr) {
      float rx = top_max.x - top_pad_x;

      // Close button (31x31 square), the mouse's way to do what the panel key does.
      {
        rx -= btn_h;
        bool close_hov = false;
        ImVec2 bmin{}, bmax{};
        if (DrawTopSquareIconButton("##sv_close_btn", {rx, btn_y}, btn_h, pal, r24::DrawCloseEmblem, &close_hov, &bmin, &bmax)) {
          bool close_combo = false;
          changed |= vertical::ApplyShellTopBarAction(vertical::ShellTopBarAction::ClosePanel, settings, state, &close_combo);
          if (close_combo && combo_popup != nullptr) combo_popup->open = false;
        }
        if (close_hov) {
          const uint32_t pk = settings->panel_key != 0u ? settings->panel_key : static_cast<uint32_t>(VK_F8);
          PushShellTooltip(tooltips, "关闭面板", std::format("按 {} 再次打开", r24::FormatVirtualKeyName(pk)),
                           false, bmin, bmax, shell_min, shell_max, combo_popup);
        }
        rx -= gap;
      }

      // Pin button (31x31 square).
      {
        rx -= btn_h;
        bool pin_hov = false;
        ImVec2 bmin{}, bmax{};
        if (DrawTopSquareIconButton("##sv_pin_btn", {rx, btn_y}, btn_h, pal, r24::DrawPinEmblem, &pin_hov, &bmin, &bmax)) {
          bool close_combo = false;
          changed |= vertical::ApplyShellTopBarAction(vertical::ShellTopBarAction::PinTopIsland, settings, state, &close_combo);
          if (close_combo && combo_popup != nullptr) combo_popup->open = false;
        }
        if (pin_hov) {
          const uint32_t pk = settings->panel_key != 0u ? settings->panel_key : static_cast<uint32_t>(VK_F8);
          const std::string key_name = r24::FormatVirtualKeyName(pk);
          PushShellTooltip(tooltips, "钉住为顶部极简帧率胶囊（透传游玩）",
                           std::format("收起侧栏仅保留开关状态与帧率，按 {} 随时展开", key_name),
                           false, bmin, bmax, shell_min, shell_max, combo_popup);
        }
        rx -= gap;
      }

      // Swap Left/Right side button (31x31 square; persists PanelSide without NR publish).
      {
        rx -= btn_h;
        bool swap_hov = false;
        ImVec2 bmin{}, bmax{};
        if (DrawTopSquareIconButton("##sv_swap_side_btn", {rx, btn_y}, btn_h, pal, r24::DrawSwapSideEmblem, &swap_hov, &bmin, &bmax)) {
          bool close_combo = false;
          changed |= vertical::ApplyShellTopBarAction(vertical::ShellTopBarAction::SwapPanelSide, settings, state, &close_combo);
          if (close_combo && combo_popup != nullptr) combo_popup->open = false;
        }
        if (swap_hov) {
          PushShellCopyTooltip(tooltips, "SwapSide", bmin, bmax, shell_min, shell_max, combo_popup);
        }
        rx -= gap;
      }

      // Split Compare button (31x31 square icon button aligned with the others).
      {
        rx -= btn_h;
        bool sp_hov = false;
        ImVec2 bmin{}, bmax{};
        const auto draw_split = [](ImDrawList* draw_list, ImVec2 center, float sc, r24::Rgba col) {
          r24::DrawSplitEmblem(draw_list, center, (14.f / 16.f) * sc, col);
        };
        if (DrawTopSquareIconButton("##sv_split_btn", {rx, btn_y}, btn_h, pal, draw_split, &sp_hov, &bmin, &bmax,
                                    state->split_compare)) {
          changed |= vertical::ApplyShellTopBarAction(vertical::ShellTopBarAction::ToggleSplit, settings, state);
        }
        if (sp_hov) {
          PushShellCopyTooltip(tooltips, "SplitCompare", bmin, bmax, shell_min, shell_max, combo_popup);
        }
      }
    }

    cur_y = top_max.y + head_gap;
  }

  // 1b. On-demand Alert Card (.rs-alert, 0px hidden when none or dismissed).
  {
    const pages::AlertSummary alert = pages::EvaluateActiveAlert(view, *settings);
    if (alert.present && alert.signature != state->dismissed_alert_sig) {
      state->alert_dismissed = false;
    }
    if (alert.present && !state->alert_dismissed) {
      const bool split_fade_alert = opacity.split_fading && !fade_whole_head;
      if (split_fade_alert) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * opacity.rail_alpha);
      }
      ImGui::SetCursorScreenPos({content_x, cur_y});
      const r24::TraySpec alert_spec{
          .id = "##sv_alert_card",
          .size = {content_w, 0.f},
          .rounding = 14.f,
          .pad_x = 14.f,
          .pad_y = 11.f,
          .draw_bg = true,
          .expect_scrollbar = false,
          .auto_height = true,
          .bg_alpha_top = opacity.card_top,
          .bg_alpha_bot = opacity.card_bot,
          .shadow_scale = (opacity.split_fading || opacity.drag_fading) ? opacity.shadow_strength : 1.f,
          .alert_accent = true,
      };
      const bool vis = r24::BeginTray(alert_spec);
      if (vis) {
        const float aw = std::max(1.f, r24::TrayContentAvailX());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, std::round(8.f * s)});
        {
          const r24::FontScope f13(13.f);
          const ImVec2 hpos = r24::SnapPos(ImGui::GetCursorScreenPos());
          const ImVec2 tsz = ImGui::CalcTextSize(alert.text.c_str(), nullptr, false, aw);
          ImGui::InvisibleButton("##sv_alert_head", {aw, std::max(tsz.y, std::round(18.f * s))});
          const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
          if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            PushShellTooltip(tooltips,
                             state->alert_expanded ? "点击收起详细异常诊断与自救选项" : "点击展开详细异常原因与恢复选项",
                             "", false, hpos, {hpos.x + aw, hpos.y + tsz.y}, shell_min, shell_max, combo_popup);
          }
          if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            state->alert_expanded = !state->alert_expanded;
          }
          ImGui::GetWindowDrawList()->AddText(nullptr, 0.f, hpos, Col(pal.ac_hi, hov ? 0.88f : 1.f),
                                              alert.text.c_str(), nullptr, aw);
        }
        if (state->alert_expanded) {
          const r24::TraySpec det_spec{
              .id = "##sv_alert_detail",
              .size = {aw, 0.f},
              .rounding = 10.f,
              .pad_x = 11.f,
              .pad_y = 9.f,
              .draw_bg = true,
              .expect_scrollbar = false,
              .auto_height = true,
              .recessed = true,
          };
          const bool dvis = r24::BeginTray(det_spec);
          if (dvis) {
            const r24::FontScope f12(12.f);
            ImGui::PushStyleColor(ImGuiCol_Text, Col(pal.ink2));
            if (!view.safety_locks.empty()) {
              for (const auto& lk : view.safety_locks) {
                const std::string line = std::format("{}：{}", pages::LocalizeSafetyFeatureZh(lk.feature),
                                                     pages::LocalizeReasonZh(lk.reason));
                ImGui::TextWrapped("%s", line.c_str());
              }
            } else if (!view.card.reason.empty()) {
              ImGui::TextWrapped("%s", pages::LocalizeReasonZh(view.card.reason).c_str());
            }
            ImGui::PopStyleColor(1);
          }
          r24::EndTray(dvis, det_spec);
        }
        {
          const r24::FontScope f12(12.f);
          const float act_h = std::round(28.f * s);
          const float act_r = std::round(9.f * s);
          const float act_pad = std::round(11.f * s);
          const float act_gap = std::round(7.f * s);
          const ImVec2 row_pos = r24::SnapPos(ImGui::GetCursorScreenPos());
          float ax = row_pos.x;
          if (!alert.primary_label.empty()) {
            const float bw = std::round(ImGui::CalcTextSize(alert.primary_label.c_str()).x + act_pad * 2.f);
            ImGui::SetCursorScreenPos({ax, row_pos.y});
            if (r24::CapsuleButton({.id = "##sv_alert_pri", .label = alert.primary_label.c_str(), .width = bw,
                                    .height = act_h, .rounding = act_r, .font_px = 12.f, .pad_x = act_pad,
                                    .active = true, .primary_cta = true}, pal).changed) {
              changed |= pages::ApplyAlertPrimaryAction(alert, view, settings, state);
            }
            ax += bw + act_gap;
          }
          if (!alert.secondary_label.empty()) {
            const float bw = std::round(ImGui::CalcTextSize(alert.secondary_label.c_str()).x + act_pad * 2.f);
            ImGui::SetCursorScreenPos({ax, row_pos.y});
            if (r24::CapsuleButton({.id = "##sv_alert_sec", .label = alert.secondary_label.c_str(), .width = bw,
                                    .height = act_h, .rounding = act_r, .font_px = 12.f, .pad_x = act_pad}, pal).changed) {
              changed |= pages::ApplyAlertSecondaryAction(alert, settings);
            }
            ax += bw + act_gap;
          }
          {
            const float bw = std::round(ImGui::CalcTextSize(copy::ALERT_DISMISS_ACTION.data()).x + act_pad * 2.f);
            ImGui::SetCursorScreenPos({ax, row_pos.y});
            if (r24::CapsuleButton({.id = "##sv_alert_hide", .label = copy::ALERT_DISMISS_ACTION.data(), .width = bw,
                                    .height = act_h, .rounding = act_r, .font_px = 12.f, .pad_x = act_pad}, pal).changed) {
              state->alert_dismissed = true;
              state->dismissed_alert_sig = alert.signature;
              state->alert_expanded = false;
            }
          }
          ImGui::SetCursorScreenPos({row_pos.x, row_pos.y + act_h});
          ImGui::Dummy({aw, 0.f});
        }
        ImGui::PopStyleVar(1);
      }
      r24::EndTray(vis, alert_spec);
      cur_y = ImGui::GetItemRectMax().y + head_gap;
      if (split_fade_alert) ImGui::PopStyleVar(1);
    } else {
      state->alert_expanded = false;
    }
  }

  // 1c. 6-Tab Navigation Rail (.rs-rail.cols-6, 31px = 3 + 25 + 3).
  {
    const bool split_fade_rail = opacity.split_fading && !fade_whole_head;
    if (split_fade_rail) {
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * opacity.rail_alpha);
    }
    const float rail_h = std::floor(vertical::ROW_HEIGHT * s);
    float pill_h = 0.f;
    const float pad = r24::ComputeSymmetricTrackInset(rail_h, s, &pill_h);
    const float gap = std::round(2.f * s);
    const ImVec2 rmin{content_x, cur_y};
    const ImVec2 rmax{content_x + content_w, cur_y + rail_h};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float tab_r = std::round(7.f * s);
    const float cell_w = (content_w - pad * 2.f - gap * static_cast<float>(vertical::VERTICAL_TAB_COUNT - 1u)) /
                         static_cast<float>(vertical::VERTICAL_TAB_COUNT);

    // Avoid double-alpha under active tab pill when rail is faded (preserve 10px outer & 7px inner rounded corners).
    const float rail_r = std::round(10.f * s);
    if (ImGui::GetStyle().Alpha < 0.99f) {
      const float ax0 = std::round(rmin.x + pad + static_cast<float>(state->active_tab) * (cell_w + gap));
      const float ax1 = (state->active_tab + 1u == vertical::VERTICAL_TAB_COUNT) ? (rmax.x - pad) : std::round(ax0 + cell_w);
      const std::array<vertical::RoundedHole, 1> holes{{
          {.min_x = ax0, .min_y = rmin.y + pad, .max_x = ax1, .max_y = rmin.y + pad + pill_h, .rounding = tab_r},
      }};
      std::vector<vertical::ColoredTri2f> rail_tris;
      vertical::BuildRoundedRectMinusHoles(
          {rmin.x, rmin.y, rmax.x, rmax.y}, rail_r, pal.ctrl_top, pal.ctrl_bot,
          142.f, ImGui::GetStyle().Alpha, holes, &rail_tris);
      r24::EmitColoredTriangles(dl, rail_tris);
    } else {
      r24::DrawNeumoRaised(dl, rmin, rmax, rail_r, pal.ctrl_top, pal.ctrl_bot, pal, 0.65f);
    }

    const r24::FontScope f12(12.f);
    for (uint32_t i = 0u; i < vertical::VERTICAL_TAB_COUNT; ++i) {
      const float tx0 = std::round(rmin.x + pad + static_cast<float>(i) * (cell_w + gap));
      const float tx1 = (i + 1u == vertical::VERTICAL_TAB_COUNT) ? (rmax.x - pad) : std::round(tx0 + cell_w);
      const ImVec2 pmin{tx0, rmin.y + pad};
      const ImVec2 pmax{tx1, rmin.y + pad + pill_h};
      const bool on = (state->active_tab == i);
      ImGui::PushID(static_cast<int>(i));
      ImGui::SetCursorScreenPos(pmin);
      const bool pressed = ImGui::InvisibleButton("##sv_nav_tab", {pmax.x - pmin.x, pill_h});
      const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      ImGui::PopID();
      if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (pressed && state->active_tab != i) {
        state->active_tab = i;
        r24::ClearActiveWidgetInteractions();
        state->drag_focus_row_id = 0u;
        state->drag_focus_card_id = 0u;
        state->continuous_drag_active = false;
        vertical::CancelLookPresetNaming(state);
        state->look_preset_ui.mine_popup_open = false;
        state->look_preset_ui.mine_popup_just_opened = false;
        if (combo_popup != nullptr) combo_popup->open = false;
      }
      if (on) {
        r24::DrawNeumoRecessed(dl, pmin, pmax, tab_r, pal.recess_top, pal.recess_bot, pal);
      } else if (hov) {
        constexpr r24::Rgba hover{255u, 255u, 255u, 9u};
        r24::AddAnalyticRoundedRectFilledGrad(dl, pmin, pmax, hover, hover, tab_r);
      }
      const std::string_view lbl = copy::VERTICAL_TAB_NAMES[i];
      const ImVec2 tsz = ImGui::CalcTextSize(lbl.data(), lbl.data() + lbl.size());
      const r24::Rgba tc = on ? pal.ink : (hov ? pal.ink2 : pal.ink3);
      dl->AddText(r24::SnapPos(pmin.x + (pmax.x - pmin.x - tsz.x) * 0.5f,
                               r24::ComputeOpticalTextCenterY(pmin.y, pill_h, tsz.y, lbl)),
                  Col(tc), lbl.data(), lbl.data() + lbl.size());
    }
    cur_y = rmax.y + head_gap;
    if (split_fade_rail) ImGui::PopStyleVar(1);
  }

  // 1d. Page Header (.stage-head): 15px Icon + Title | Right Header Controls (dimmed 0.46 when NR off).
  const pages::PageRenderContext page_ctx{
      .surface = is_vr ? pages::SurfaceMode::VrVertical : pages::SurfaceMode::StandaloneVertical,
      .view = view,
      .settings = settings,
      .state = state,
      .combo_popup = combo_popup,
      .tooltips = tooltips,
      .tip_dock = r24::DockMode::ReshadeSideRim,
      .surface_min = shell_min,
      .surface_max = shell_max,
      .suppress_tooltips = (combo_popup != nullptr && combo_popup->open) || state->look_preset_ui.mine_popup_open,
      .opacity = opacity,
  };
  {
    const float head_h = std::floor(vertical::ROW_HEIGHT * s);
    float head_alpha = settings->enabled ? 1.f : 0.46f;
    if (opacity.split_fading && !fade_whole_head) head_alpha *= opacity.stage_head_alpha;
    const bool push_ha = (head_alpha < 0.999f);
    if (push_ha) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * head_alpha);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ico_cx = content_x + std::round(2.f * s + 7.5f * s);
    const float ico_cy = cur_y + head_h * 0.5f;
    r24::DrawNavTabIcon(dl, vertical::VerticalTabToNavIconIndex(state->active_tab), {ico_cx, ico_cy}, s, pal.ac_hi);

    {
      const r24::FontScope f15(15.f);
      const std::string_view title = copy::VERTICAL_TAB_NAMES[state->active_tab];
      const ImVec2 tsz = ImGui::CalcTextSize(title.data(), title.data() + title.size());
      const float title_x = content_x + std::round(2.f * s + 15.f * s + 7.f * s);
      dl->AddText(r24::SnapPos(title_x, r24::ComputeOpticalTextCenterY(cur_y, head_h, tsz.y, title)),
                  Col(pal.ink), title.data(), title.data() + title.size());
    }

    changed |= pages::DrawTabHeaderControls(state->active_tab, page_ctx, right_edge_x, cur_y);
    cur_y += head_h;

    if (push_ha) ImGui::PopStyleVar(1);
  }

  cur_y += head_pad_bot;
  const float pinned_head_h = cur_y - shell_min.y;

  if (fade_whole_head) {
    ImGui::PopStyleVar(1);
  }

  const float body_avail_h = std::max(std::round(80.f * s), shell_max.y - cur_y);
  ImGui::SetCursorScreenPos({shell_min.x, cur_y});

  const bool body_dim = !settings->enabled;
  if (body_dim) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.46f);
  }
  const float sb_fade_alpha = (opacity.split_fading || opacity.drag_fading) ? opacity.body_group_alpha : 1.f;
  const r24::TraySpec body_spec{
      .id = "##sv_body_scroll",
      .size = {shell_max.x - shell_min.x, body_avail_h},
      .rounding = 0.f,
      .pad_x = vertical::CONTENT_PAD_X,
      .pad_y = vertical::BODY_PAD_TOP,
      .pad_top = vertical::BODY_PAD_TOP,
      .pad_bot = vertical::BODY_PAD_BOT,
      .draw_bg = false,
      .expect_scrollbar = false,
      .auto_height = false,
      .scrollbar_right_extra = 0.f,  // Locked 436px cards: 4px scrollbar lives inside right 16px margin, 0px jump!
      .scrollbar_width = vertical::SCROLLBAR_WIDTH,
      .scrollbar_right_inset = vertical::SCROLLBAR_RIGHT_INSET,
      .scrollbar_inset_top = vertical::SCROLLBAR_INSET_TOP,
      .scrollbar_inset_bot = vertical::SCROLLBAR_INSET_BOT,
      .scrollbar_alpha = sb_fade_alpha,
  };
  float body_content_h = 0.f;
  const bool body_vis = r24::BeginTray(body_spec);
  if (body_vis) {
    const float scroll_y = ImGui::GetScrollY();
    state->vertical_scrolled = (scroll_y > 2.f);
    const float start_y = ImGui::GetCursorPosY();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, std::round(vertical::BODY_GAP * s)});
    changed |= pages::DrawTabBody(state->active_tab, page_ctx, {content_w, body_avail_h});
    ImGui::PopStyleVar(1);
    const float end_y = ImGui::GetCursorPosY();
    body_content_h = std::max(0.f, end_y - start_y) +
                     std::floor(vertical::BODY_PAD_TOP * s) + std::floor(vertical::BODY_PAD_BOT * s) + 2.f;
  }
  r24::EndTray(body_vis, body_spec);
  if (body_dim) {
    ImGui::PopStyleVar(1);
  }

  if (state->vertical_scrolled) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float head_shadow_a = opacity.drag_fading ? opacity.stage_head_alpha
        : opacity.split_fading                      ? opacity.stage_head_alpha
                                                    : 1.f;
    dl->AddLine({shell_min.x, cur_y - 1.f}, {shell_max.x, cur_y - 1.f},
                Col(vertical::SCROLLED_HEAD_BORDER_COL, head_shadow_a));
    const float sh_h = std::min(body_avail_h, std::round(vertical::SCROLLED_HEAD_SHADOW_HEIGHT * s));
    if (sh_h > 1.f) {
      constexpr int kSteps = 6;
      const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
      for (int i = 0; i < kSteps; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(kSteps);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(kSteps);
        const float y0 = cur_y + sh_h * t0;
        const float y1 = cur_y + sh_h * t1;
        const float w0 = (1.f - t0) * (1.f - t0);
        const float w1 = (1.f - t1) * (1.f - t1);
        const ImU32 c0 = Col(vertical::SCROLLED_HEAD_SHADOW_COL, head_shadow_a * w0);
        const ImU32 c1 = Col(vertical::SCROLLED_HEAD_SHADOW_COL, head_shadow_a * w1);
        dl->PrimReserve(6, 4);
        const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        dl->PrimWriteVtx({shell_min.x, y0}, uv, c0);
        dl->PrimWriteVtx({shell_max.x, y0}, uv, c0);
        dl->PrimWriteVtx({shell_max.x, y1}, uv, c1);
        dl->PrimWriteVtx({shell_min.x, y1}, uv, c1);
        dl->PrimWriteIdx(base);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
        dl->PrimWriteIdx(base);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 3));
      }
    }
  }

  if (out_desired_height != nullptr && body_content_h > 0.f) {
    *out_desired_height = pinned_head_h + body_content_h;
  }

  // Root-scope combo popup, preset mine popup & confirmation modals.
  if (combo_popup != nullptr) {
    (void)r24::DrawActiveComboPopup(combo_popup, pal, tooltips, r24::DockMode::ReshadeSideRim,
                                    shell_min, shell_max, is_vr);
    if (combo_popup->open) {
      state->look_preset_ui.mine_popup_open = false;
      state->look_preset_ui.mine_popup_just_opened = false;
    }
  }
  changed |= pages::DrawPresetMinePopup(page_ctx, is_vr);
  bool modal_changed = false;
  bool any_modal_open = false;
  pages::DrawConfirmationModals(page_ctx, &modal_changed, &any_modal_open);
  changed |= modal_changed;
  if (out_any_modal_open != nullptr) *out_any_modal_open = any_modal_open;

  return changed;
}

bool DrawHomeConsole(const OverlayView& view, Settings* settings, OverlayState* state) {
  if (settings == nullptr || state == nullptr || !state->standalone_open) {
    r24::ClearActiveWidgetInteractions();
    if (state != nullptr) {
      pages::ClearComboPopupIfOwner(state);
      vertical::CancelLookPresetNaming(state);
      state->look_preset_ui.mine_popup_open = false;
      state->look_preset_ui.mine_popup_just_opened = false;
    }
    return false;
  }

  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x <= 1.f || display.y <= 1.f) return false;

  state->active_tab = vertical::ClampVerticalTab(state->active_tab);
  state->defaults_view = false;
  settings->pass_count = std::clamp(settings->pass_count, 1u, MAX_PASSES);
  state->active_pass = std::clamp(state->active_pass, 1u, settings->pass_count);

  bool changed = false;
  const float s = vertical::ComputeVerticalUiScale(display.x, display.y);
  const r24::Palette& palette = r24::PaletteFor(settings->ui_palette);
  struct StyleDepthExitGuard {
    ~StyleDepthExitGuard() { assert(r24::StyleScopeDepth() == 0); }
  } const style_depth_guard;
  const r24::StyleScope style_scope(vertical::SHELL_ROUNDING, s, &palette, r24::VisualStyle::NeumoDark);
  r24::OpticalTooltipQueue tooltips;

  const bool pinned = state->top_island_pinned;

  if (pinned) {
    r24::ClearActiveWidgetInteractions();
    pages::ClearComboPopupIfOwner(state);
    if (state->split_compare) {
      r24::DrawSplitScreenOverlay(state, palette, /*interactive=*/false, nullptr);
    } else {
      state->split_dragging = false;
    }

    const auto now = std::chrono::steady_clock::now();
    if (state->fps_last_tick != std::chrono::steady_clock::time_point{}) {
      const std::chrono::duration<float> elapsed = now - state->fps_last_tick;
      (void)state->pinned_fps.Tick(elapsed.count());
    }
    state->fps_last_tick = now;
    const std::string reading = state->pinned_fps.initialized ? std::to_string(state->pinned_fps.displayed_fps) : "--";

    constexpr float kBleed = 2.f;
    const float top_y = std::round(vertical::PINNED_TOP_MARGIN * s);
    const float island_h = std::round(r24::PINNED_ISLAND_HEIGHT * s);
    const float island_pad_x = std::round(7.f * s);
    const float status_d = std::round(26.f * s);
    float digit_width = 0.f;
    float num_h = 0.f;
    {
      const r24::FontScope f14(vertical::PINNED_FPS_NUMBER_FONT_PX);
      num_h = ImGui::CalcTextSize("0").y;
      for (const char* digit : {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "-"}) {
        digit_width = std::max(digit_width, ImGui::CalcTextSize(digit).x);
      }
    }
    const float fps_gap = std::round(4.f * s);
    ImVec2 unit_size{};
    r24::PinnedFpsChamberLayout fps_layout{};
    {
      const r24::FontScope f12(12.f);
      unit_size = ImGui::CalcTextSize("FPS");
      fps_layout = r24::ComputePinnedFpsChamberLayout(
          island_pad_x, status_d, std::round(7.f * s), std::round(11.f * s),
          digit_width, fps_gap, unit_size.x, reading.size(), s);
    }
    const float island_w = fps_layout.capsule_w;
    const float island_x = vertical::ComputePinnedCapsuleX(display.x, island_w, settings->top_island_pos, s);

    ImGui::SetNextWindowPos({island_x - kBleed, top_y - kBleed}, ImGuiCond_Always, {0.f, 0.f});
    ImGui::SetNextWindowSize({island_w + kBleed * 2.f, island_h + kBleed * 2.f}, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {island_pad_x + kBleed, kBleed});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 0.f});

    constexpr ImGuiWindowFlags pinned_flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##calibra_home_top_island", nullptr, pinned_flags)) {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 wpos = r24::SnapPos(ImGui::GetWindowPos());
      const ImVec2 top_min{wpos.x + kBleed, wpos.y + kBleed};
      const ImVec2 top_max{top_min.x + island_w, top_min.y + island_h};
      const float num_y = r24::ComputeOpticalTextCenterY(top_min.y, island_h, num_h, reading);
      const float fps_y = num_y + (num_h - unit_size.y) * 0.80f;
      const float fps_x = top_min.x + fps_layout.reading_x + digit_width * static_cast<float>(reading.size()) + fps_gap;

      // Only the chassis carries the pinned background opacity.
      r24::DrawChassis(dl, top_min, top_max, island_h * 0.5f, palette.chassis_top.WithAlpha(214u),
                       r24::HOME_TOP_ISLAND_SHADOW_PINNED);
      const float cy = top_min.y + island_h * 0.5f;
      const ImVec2 badge{top_min.x + island_pad_x + status_d * 0.5f, cy};
      r24::DrawIslandButton(dl, badge, status_d * 0.5f, settings->enabled, false, palette);
      r24::DrawCaLibraBrandEmblem(dl, badge, 16.5f * s, settings->enabled ? palette.ac_hi : palette.ink3);
      const float line_x = top_min.x + fps_layout.sep_x;
      const float line_half_h = std::round(7.f * s);
      dl->AddRectFilled({line_x, cy - line_half_h}, {line_x + 1.f, cy + line_half_h}, Col({255, 255, 255, 26}));
      float x = top_min.x + fps_layout.reading_x;
      {
        const r24::FontScope f14(vertical::PINNED_FPS_NUMBER_FONT_PX);
        const auto number_color = r24::BlendRgba(palette.ink2, palette.ink, 0.25f);
        for (const char& digit : reading) {
          const float glyph_w = ImGui::CalcTextSize(&digit, &digit + 1).x;
          dl->AddText(r24::SnapPos(x + (digit_width - glyph_w) * 0.5f, num_y),
                      Col(number_color), &digit, &digit + 1);
          x += digit_width;
        }
      }
      const r24::FontScope f12(12.f);
      dl->AddText(r24::SnapPos(fps_x, fps_y), Col(palette.ink3.WithAlpha(224u)), "FPS");
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    return vertical::StepPinnedCapsuleDrawFrame(*settings, state, display.x, display.y);
  }

  state->dock_collapsed = false;
  r24::BeginWidgetInteractionFrame(state->widget_reset_epoch);
  r24::ComboPopupState combo_popup = pages::TakeOrResetComboPopup(state, false);
  combo_popup.owner_seen_this_frame = false;
  const bool combo_was_open = combo_popup.open;

  if (state->split_compare) {
    r24::DrawSplitScreenOverlay(state, palette, /*interactive=*/true, &tooltips);
  } else {
    state->split_dragging = false;
  }

  const bool drag_fading = (state->drag_focus_row_id != 0u) && state->continuous_drag_active;
  const vertical::VerticalOpacityState opacity =
      vertical::ComputeSurfaceOpacityState(/*is_vr=*/false, state->split_compare, drag_fading);

  if (state->vertical_measured_tab != state->active_tab || state->vertical_measured_pass != state->active_pass) {
    r24::ClearActiveWidgetInteractions();
    state->drag_focus_row_id = 0u;
    state->drag_focus_card_id = 0u;
    state->continuous_drag_active = false;
    state->vertical_desired_height = 0.f;
    state->vertical_scrolled = false;
  }
  const vertical::VerticalPanelRect rect = vertical::ComputeVerticalPanelRect(
      display.x, display.y, settings->panel_side, state->vertical_desired_height, s);

  constexpr float kBleed = 2.f;
  ImGui::SetNextWindowPos({rect.x - kBleed, rect.y - kBleed}, ImGuiCond_Always, {0.f, 0.f});
  ImGui::SetNextWindowSize({rect.width + kBleed * 2.f, rect.height + kBleed * 2.f}, ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 0.f});

  constexpr ImGuiWindowFlags panel_flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav |
      ImGuiWindowFlags_NoDocking;

  bool any_modal_open = false;
  bool panel_focused = true;
  float measured_h = 0.f;
  if (ImGui::Begin("##calibra_vertical_panel", nullptr, panel_flags)) {
    panel_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
                    ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wpos = r24::SnapPos(ImGui::GetWindowPos());
    const ImVec2 shell_min{wpos.x + kBleed, wpos.y + kBleed};
    const ImVec2 shell_max{shell_min.x + rect.width, shell_min.y + rect.height};
    const float shell_r = std::round(vertical::SHELL_ROUNDING * s);

    // Draw L0 468px vertical chassis with outer floating shadow and top-anchored double-circle backdrop.
    dl->PushClipRect({0.f, 0.f}, display, false);
    r24::DrawVerticalChassis(dl, shell_min, shell_max, shell_r, palette,
                             opacity.chassis_top, opacity.chassis_bot,
                             opacity.geo_alpha, opacity.shadow_strength, /*draw_outer_shadow=*/true);
    dl->PopClipRect();

    changed |= DrawVerticalShellContent(view, settings, state, /*is_vr=*/false, shell_min, shell_max, s,
                                        opacity, &combo_popup, &tooltips, &any_modal_open, &measured_h);
  }
  ImGui::End();
  ImGui::PopStyleVar(2);

  if (measured_h > 0.f) {
    state->vertical_desired_height = measured_h;
    state->vertical_measured_tab = state->active_tab;
    state->vertical_measured_pass = state->active_pass;
  }

  const bool page_text_active =
      state->page_text_input_active || state->look_preset_ui.editing_name || pages::IsPageTextInputActive();
  const bool any_combo_open = combo_popup.open || state->look_preset_ui.mine_popup_open;
  if (state->alert_expanded && !combo_was_open && !any_combo_open && !any_modal_open &&
      !r24::IsInlineEditActive() && !page_text_active &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    state->alert_expanded = false;
  }

  r24::EndWidgetInteractionFrame(
      {
          .panel_open = state->standalone_open,
          .pinned = state->top_island_pinned,
          .window_focused = panel_focused,
          .left_mouse_down = ImGui::IsMouseDown(ImGuiMouseButton_Left),
          .any_item_active = ImGui::IsAnyItemActive(),
          .popup_or_modal_open = any_combo_open || any_modal_open,
      },
      state);

  changed = vertical::FinalizeVerticalShellFrame(
      {
          .body_changed = changed,
          .any_continuous_drag = r24::AnyContinuousDragActive(),
          .any_modal_open = any_modal_open,
          .combo_open = any_combo_open,
          .alert_expanded = state->alert_expanded,
          .inline_edit_active = r24::IsInlineEditActive(),
          .page_text_active = page_text_active,
          .want_text_input = ImGui::GetIO().WantTextInput,
      },
      state);

  const bool showing_preset_err = state->look_preset_ui.editing_name && !state->look_preset_ui.name_error.empty() && !any_modal_open;
  const bool suppress_tips =
      !showing_preset_err &&
      (state->continuous_drag_active || state->split_dragging || r24::IsScrollbarDragging() ||
       any_modal_open || state->alert_expanded || state->capturing_key ||
       r24::IsInlineEditActive() || page_text_active || ImGui::GetIO().WantTextInput);
  const float dt_sec = std::clamp(ImGui::GetIO().DeltaTime, 0.f, 0.1f);
  tooltips.Flush(palette, &state->tooltip_dwell, suppress_tips, dt_sec);

  pages::StoreComboPopup(state, std::move(combo_popup));
  if (!state->standalone_open) ResetTransientOverlayState(state);  // the close button was pressed in this frame
  return changed;
}

void DrawStartupToast(const Settings& settings, float alpha) {
  if (alpha <= 0.f) return;
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x <= 0.f || display.y <= 0.f) return;
  const float s = vertical::ComputeVerticalUiScale(display.x, display.y);
  const auto& palette = r24::PaletteFor(settings.ui_palette);
  const r24::StyleScope style_scope(vertical::SHELL_ROUNDING, s, &palette, r24::VisualStyle::NeumoDark);
  const uint32_t pkey = settings.panel_key != 0u ? settings.panel_key : static_cast<uint32_t>(VK_F8);
  const std::string key = r24::FormatVirtualKeyName(pkey);
  const r24::FontScope font(13.f);
  const ImVec2 prefix = ImGui::CalcTextSize(copy::STARTUP_TOAST_PREFIX.data());
  const ImVec2 suffix = ImGui::CalcTextSize(copy::STARTUP_TOAST_SUFFIX.data());
  ImVec2 key_text{};
  {
    const r24::FontScope key_font(12.f);
    key_text = ImGui::CalcTextSize(key.c_str());
  }

  const float logo = 16.5f * s;
  const float pad = std::round(13.f * s);
  const float gap = 6.f * s;
  const float logo_gap = 9.f * s;
  const float key_pad = 8.f * s;
  const float key_w = std::round(key_text.x + 2.f * key_pad);
  const float width = std::ceil(2.f * pad + logo + logo_gap + prefix.x + gap + key_w + gap + suffix.x);
  const float height = std::round(38.f * s);
  const ImVec2 pos = r24::SnapPos((display.x - width) * 0.5f, display.y - height - 24.f * s);
  const ImVec2 end{pos.x + width, pos.y + height};

  ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize({width, height}, ImGuiCond_Always);
  constexpr auto flags = ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::clamp(alpha, 0.f, 1.f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
  if (ImGui::Begin("##calibra_startup_toast", nullptr, flags)) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    r24::DrawChassis(dl, pos, end, height * 0.5f, palette.chassis_top.WithAlpha(224u), 0.75f);
    dl->PushClipRect({0.f, 0.f}, display, false);
    float x = pos.x + pad;
    const float cy = pos.y + height * 0.5f;
    r24::DrawCaLibraBrandEmblem(dl, {x + logo * 0.5f, cy}, logo, palette.ac_hi);
    x += logo + logo_gap;
    dl->AddText(r24::SnapPos(x, r24::ComputeOpticalTextCenterY(pos.y, height, prefix.y, copy::STARTUP_TOAST_PREFIX)),
                Col(palette.ink2), copy::STARTUP_TOAST_PREFIX.data());
    x += prefix.x + gap;
    const float key_h = std::round(22.f * s);
    const float key_y = cy - key_h * 0.5f;
    r24::DrawNeumoRaised(dl, {x, key_y}, {x + key_w, key_y + key_h}, 7.f * s,
                         palette.ctrl_top, palette.ctrl_bot, palette, 0.65f);
    {
      const r24::FontScope key_font(12.f);
      dl->AddText(r24::SnapPos(x + key_pad, r24::ComputeOpticalTextCenterY(key_y, key_h, key_text.y, key)),
                  Col(palette.ink), key.c_str());
    }
    x += key_w + gap;
    dl->AddText(r24::SnapPos(x, r24::ComputeOpticalTextCenterY(pos.y, height, suffix.y, copy::STARTUP_TOAST_SUFFIX)),
                Col(palette.ink2), copy::STARTUP_TOAST_SUFFIX.data());
    dl->PopClipRect();
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
}

}  // namespace calibra::ui
