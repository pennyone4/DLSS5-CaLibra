#include "ui/overlay.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "addon/reshade_api.hpp"
#include "ui/calibra_copy.hpp"
#include "ui/calibra_pages.hpp"
#include "ui/calibra_theme.hpp"
#include "ui/calibra_widgets.hpp"
#include "ui/home_console.hpp"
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

void PushEntryTooltip(r24::OpticalTooltipQueue* tooltips, std::string line1, std::string line2,
                      bool warning, ImVec2 anchor_min, ImVec2 anchor_max,
                      ImVec2 surface_min, ImVec2 surface_max) {
  if (tooltips == nullptr || line1.empty() || IsMouseDraggingAny()) return;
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

bool DrawDesktopEntryCard(const OverlayView& view, Settings* settings, OverlayState* state,
                          ImVec2 host_min, ImVec2 host_max, float s, const r24::Palette& pal,
                          r24::OpticalTooltipQueue* tooltips) {
  bool changed = false;
  const r24::TraySpec scroll_spec{
      .id = "##calibra_rs_entry_scroll",
      .size = {0.f, 0.f},
      .rounding = vertical::VR_SHELL_ROUNDING,
      .pad_x = 16.f,
      .pad_y = 14.f,
      .draw_bg = false,
      .expect_scrollbar = false,
      .auto_height = false,
      .scrollbar_right_extra = 0.f,
      .scrollbar_width = vertical::SCROLLBAR_WIDTH,
      .scrollbar_right_inset = vertical::SCROLLBAR_RIGHT_INSET,
      .scrollbar_inset_top = vertical::SCROLLBAR_INSET_TOP,
      .scrollbar_inset_bot = vertical::SCROLLBAR_INSET_BOT,
  };
  const bool scroll_vis = r24::BeginTray(scroll_spec);
  if (scroll_vis) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, std::round(12.f * s)});

    // Preserve safety recovery feedback path inside the ReShade Home entry tab.
    const pages::AlertSummary alert = pages::EvaluateActiveAlert(view, *settings);
    if (alert.present && alert.signature != state->dismissed_alert_sig) {
      state->alert_dismissed = false;
    }
    if (alert.present && !state->alert_dismissed) {
      const r24::TraySpec alert_spec{
          .id = "##entry_alert_card",
          .size = {0.f, 0.f},
          .rounding = 14.f,
          .pad_x = 14.f,
          .pad_y = 11.f,
          .draw_bg = true,
          .expect_scrollbar = false,
          .auto_height = true,
          .bg_alpha_top = 0.93f,
          .bg_alpha_bot = 0.94f,
          .alert_accent = true,
      };
      const bool avis = r24::BeginTray(alert_spec);
      if (avis) {
        const float aw = std::max(1.f, r24::TrayContentAvailX());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, std::round(8.f * s)});
        {
          const r24::FontScope f13(13.f);
          const ImVec2 hpos = r24::SnapPos(ImGui::GetCursorScreenPos());
          const ImVec2 tsz = ImGui::CalcTextSize(alert.text.c_str(), nullptr, false, aw);
          ImGui::InvisibleButton("##entry_alert_head", {aw, std::max(tsz.y, std::round(18.f * s))});
          const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
          if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
          if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) state->alert_expanded = !state->alert_expanded;
          ImGui::GetWindowDrawList()->AddText(nullptr, 0.f, hpos, Col(pal.ac_hi, hov ? 0.88f : 1.f),
                                              alert.text.c_str(), nullptr, aw);
        }
        if (state->alert_expanded) {
          const r24::TraySpec det_spec{
              .id = "##entry_alert_detail",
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
            if (r24::CapsuleButton({.id = "##entry_alert_pri", .label = alert.primary_label.c_str(), .width = bw,
                                    .height = act_h, .rounding = act_r, .font_px = 12.f, .pad_x = act_pad,
                                    .active = true, .primary_cta = true}, pal).changed) {
              changed |= pages::ApplyAlertPrimaryAction(alert, view, settings, state);
            }
            ax += bw + act_gap;
          }
          if (!alert.secondary_label.empty()) {
            const float bw = std::round(ImGui::CalcTextSize(alert.secondary_label.c_str()).x + act_pad * 2.f);
            ImGui::SetCursorScreenPos({ax, row_pos.y});
            if (r24::CapsuleButton({.id = "##entry_alert_sec", .label = alert.secondary_label.c_str(), .width = bw,
                                    .height = act_h, .rounding = act_r, .font_px = 12.f, .pad_x = act_pad}, pal).changed) {
              changed |= pages::ApplyAlertSecondaryAction(alert, settings);
            }
            ax += bw + act_gap;
          }
          {
            const float bw = std::round(ImGui::CalcTextSize(copy::ALERT_DISMISS_ACTION.data()).x + act_pad * 2.f);
            ImGui::SetCursorScreenPos({ax, row_pos.y});
            if (r24::CapsuleButton({.id = "##entry_alert_hide", .label = copy::ALERT_DISMISS_ACTION.data(), .width = bw,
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
      r24::EndTray(avis, alert_spec);
    }

    const r24::TraySpec card_spec{
        .id = "##calibra_entry_card",
        .size = {0.f, 0.f},
        .rounding = 16.f,
        .pad_x = 16.f,
        .pad_y = 18.f,
        .draw_bg = true,
        .expect_scrollbar = false,
        .auto_height = true,
        .bg_alpha_top = 0.93f,
        .bg_alpha_bot = 0.94f,
    };
    const bool cvis = r24::BeginTray(card_spec);
    if (cvis) {
      const float cw = std::max(1.f, r24::TrayContentAvailX());
      const uint32_t pk = settings->panel_key != 0u ? settings->panel_key : static_cast<uint32_t>(VK_F8);
      const std::string key_name = r24::FormatVirtualKeyName(pk);
      const vertical::EntryCardSummary summary = vertical::BuildEntryCardSummary(view, *settings, key_name);
      ImDrawList* dl = ImGui::GetWindowDrawList();

      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, std::round(14.f * s)});

      {
        const float pwr_d = std::round(32.f * s);
        const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
        const ImVec2 pmax{row_min.x + pwr_d, row_min.y + pwr_d};
        const ImVec2 center{row_min.x + pwr_d * 0.5f, row_min.y + pwr_d * 0.5f};
        ImGui::SetCursorScreenPos(row_min);
        const bool clicked = ImGui::InvisibleButton("##entry_master_pwr", {pwr_d, pwr_d});
        const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
        const bool held = ImGui::IsItemActive();
        if (hovered) {
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
          if (const auto* cp = copy::FindCopy("Enabled")) {
            PushEntryTooltip(tooltips, std::string(cp->tip_line1), std::string(cp->tip_line2),
                             false, row_min, pmax, host_min, host_max);
          }
        }
        r24::DrawIslandButton(dl, center, pwr_d * 0.5f, settings->enabled || held, hovered, pal);
        r24::DrawCaLibraBrandEmblem(dl, center, 20.f * s, settings->enabled ? pal.ac_hi : pal.ink3);
        if (clicked) {
          changed |= vertical::ApplyDesktopEntryCardActions({.power_clicked = true}, settings, state);
        }
        {
          const r24::FontScope f15(15.f);
          const ImVec2 tsz = ImGui::CalcTextSize(summary.title.data(), summary.title.data() + summary.title.size());
          const float tx = pmax.x + std::round(11.f * s);
          dl->AddText(r24::SnapPos(tx, r24::ComputeOpticalTextCenterY(row_min.y, pwr_d, tsz.y, summary.title)),
                      Col(pal.ink), summary.title.data(), summary.title.data() + summary.title.size());
        }
        ImGui::SetCursorScreenPos({row_min.x, pmax.y});
        ImGui::Dummy({cw, 0.f});
      }

      {
        const float cell_gap = std::round(10.f * s);
        const float cell_w = std::floor((cw - cell_gap * 2.f) / 3.f);
        const float cell_pad_x = std::round(12.f * s);
        const float cell_pad_y = std::round(10.f * s);
        const float inner_gap = std::round(4.f * s);
        float lbl_h = 0.f;
        float val_h = 0.f;
        {
          const r24::FontScope f12(12.f);
          lbl_h = ImGui::CalcTextSize("介入阶段").y;
        }
        {
          const r24::FontScope f13(13.f);
          val_h = ImGui::CalcTextSize("超分后").y;
        }
        const float cell_h = std::round(cell_pad_y * 2.f + lbl_h + inner_gap + val_h);
        const ImVec2 row_min = r24::SnapPos(ImGui::GetCursorScreenPos());
        const std::array<std::pair<std::string_view, std::string_view>, 3> cells{{
            {"介入阶段", summary.stage_label},
            {"渲染模型", summary.model_label},
            {"叠加层数", summary.pass_count_label},
        }};
        for (size_t i = 0u; i < cells.size(); ++i) {
          const float cx0 = row_min.x + static_cast<float>(i) * (cell_w + cell_gap);
          const float cx1 = (i + 1u == cells.size()) ? (row_min.x + cw) : (cx0 + cell_w);
          const ImVec2 cmin{cx0, row_min.y};
          const ImVec2 cmax{cx1, row_min.y + cell_h};
          r24::DrawNeumoRecessed(dl, cmin, cmax, std::round(12.f * s), pal.recess_top, pal.recess_bot, pal);
          {
            const r24::FontScope f12(12.f);
            dl->AddText(r24::SnapPos(cmin.x + cell_pad_x, cmin.y + cell_pad_y), Col(pal.ink3),
                        cells[i].first.data(), cells[i].first.data() + cells[i].first.size());
          }
          {
            const r24::FontScope f13(13.f);
            dl->AddText(r24::SnapPos(cmin.x + cell_pad_x, cmin.y + cell_pad_y + lbl_h + inner_gap), Col(pal.ink),
                        cells[i].second.data(), cells[i].second.data() + cells[i].second.size());
          }
        }
        ImGui::SetCursorScreenPos({row_min.x, row_min.y + cell_h});
        ImGui::Dummy({cw, 0.f});
      }

      {
        const float btn_h = std::round(38.f * s);
        const r24::WidgetResult cta = r24::CapsuleButton(
            {.id = "##entry_open_standalone", .label = summary.open_button_label.c_str(), .width = cw,
             .height = btn_h, .rounding = std::round(12.f * s), .font_px = 13.f, .pad_x = std::round(14.f * s),
             .active = true, .primary_cta = true,
             .icon_gap = std::round(vertical::ENTRY_CTA_ICON_GAP * s), .icon = r24::CapsuleIcon::Dock},
            pal);
        if (cta.changed) {
          changed |= vertical::ApplyDesktopEntryCardActions({.open_standalone_clicked = true}, settings, state);
        }
        if (cta.hovered) {
          PushEntryTooltip(tooltips, "自动关闭 ReShade 菜单并呼出 CaLibra 独立面板",
                           std::format("日常可直接按 {} 开关独立面板，无需先开 ReShade 菜单", key_name),
                           false, cta.rect_min, cta.rect_max, host_min, host_max);
        }
      }

      // 4. Concise bottom explanation (plus key conflict notice if PanelKey collides with ReShade KeyOverlay).
      {
        const r24::FontScope f12(12.f);
        ImGui::PushStyleColor(ImGuiCol_Text, Col(pal.ink3));
        ImGui::TextWrapped("%s", summary.note_text.c_str());
        ImGui::PopStyleColor(1);
        if (settings->panel_key != 0u && settings->panel_key == view.reshade_overlay_vk) {
          ImGui::PushStyleColor(ImGuiCol_Text, Col(pal.ac_hi));
          ImGui::TextWrapped("%s", copy::PANEL_KEY_CONFLICT_TIP.data());
          ImGui::PopStyleColor(1);
        }
      }

      ImGui::PopStyleVar(1);
    }
    r24::EndTray(cvis, card_spec);

    ImGui::PopStyleVar(1);
  }
  r24::EndTray(scroll_vis, scroll_spec);
  return changed;
}

}  // namespace

void FinishSetup(OverlayView* view, OverlayState* state, const void* device, const SetupFacts& facts, std::chrono::steady_clock::time_point now) {
  if (state->setup_device != device) {
    state->setup_device = device;
    state->setup_settle.Reset();
    state->activity_since = {};
    state->activity_seconds = 0.0;
  }
  view->first_stage_input = facts.frame;
  view->first_stage_canvas = facts.canvas.Empty() ? facts.work : facts.canvas;
  view->setup = state->setup_settle.Update(ResolveSetup(facts), now);
  if (view->card.working) {
    view->live = BuildLiveCard(facts, view->setup);
  }
}

void OverlayView::AddStartupLocks(const Settings& settings, bool vulkan, bool d3d9) {
  if (d3d9 && (settings.startup_latches & Settings::LATCH_D3D9EX)) {
    safety_locks.push_back({"Direct3D 9Ex", "The previous 9Ex startup ended before the first frame.", &Settings::use_d3d9ex});
  }
  if (vulkan && (settings.startup_latches & Settings::LATCH_VK_DEVICE)) {
    safety_locks.push_back({"Vulkan device adjustments", "The previous startup ended before the adjusted device presented a frame.", &Settings::adjust_vulkan_devices});
  }
  if (vulkan && (settings.startup_latches & Settings::LATCH_VK_NGX)) {
    safety_locks.push_back({"Vulkan NGX device extensions", "The previous startup with these extensions ended before the first frame.", &Settings::adjust_vulkan_devices_for_ngx});
  }
}

bool DrawOverlay(const OverlayView& view, Settings* settings, OverlayState* state) {
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (settings == nullptr || state == nullptr || avail.x < 120.f || avail.y < 80.f ||
      display.x <= 1.f || display.y <= 1.f) {
    r24::ClearActiveWidgetInteractions();
    if (state != nullptr) pages::ClearComboPopupIfOwner(state);
    return false;
  }

  const ImGuiStyle& host_style = ImGui::GetStyle();
  const float host_font_scale = host_style.FontScaleMain * host_style.FontScaleDpi;
  const bool is_vr = r24::IsVrOverlaySurface(display.x, display.y);
  const float s = is_vr
      ? vertical::ComputeVrVerticalUiScale(avail.x, avail.y, host_font_scale)
      : r24::ComputeReshadeUiScale(avail.x, host_font_scale);

  state->active_tab = vertical::ClampVerticalTab(state->active_tab);
  state->defaults_view = false;
  settings->pass_count = std::clamp(settings->pass_count, 1u, MAX_PASSES);
  state->active_pass = std::clamp(state->active_pass, 1u, settings->pass_count);

  bool changed = false;
  const r24::Palette& pal = r24::PaletteFor(settings->ui_palette);
  r24::BeginWidgetInteractionFrame(state->widget_reset_epoch);
  r24::ComboPopupState combo_popup = pages::TakeOrResetComboPopup(state, !is_vr);
  combo_popup.owner_seen_this_frame = false;
  r24::OpticalTooltipQueue tooltips;

  ImVec2 host_min = r24::SnapPos(ImGui::GetCursorScreenPos());
  ImVec2 host_max{host_min.x + std::floor(avail.x), host_min.y + std::floor(avail.y)};
  bool any_modal_open = false;
  bool host_focused = true;

  {
    const r24::StyleScope style_scope(vertical::VR_SHELL_ROUNDING, s, &pal, r24::VisualStyle::NeumoDark);

    const float host_w = std::floor(avail.x);
    const float host_h = std::floor(avail.y);
    const float host_r = std::round(vertical::VR_SHELL_ROUNDING * s);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, 0u);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, host_r);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
    constexpr ImGuiWindowFlags host_flags =
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    const bool host_visible =
        ImGui::BeginChild("##calibra_rs_host", {host_w, host_h}, ImGuiChildFlags_None, host_flags);

    if (host_visible) {
      host_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
                     ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
      host_min = r24::SnapPos(ImGui::GetWindowPos());
      const ImVec2 hsz = ImGui::GetWindowSize();
      host_max = {host_min.x + std::round(hsz.x), host_min.y + std::round(hsz.y)};

      if (is_vr) {
        const bool vr_drag_fading = (state->drag_focus_row_id != 0u) && state->continuous_drag_active;
        const vertical::VerticalOpacityState vr_opacity =
            vertical::ComputeSurfaceOpacityState(/*is_vr=*/true, state->split_compare, vr_drag_fading);
        r24::DrawVerticalChassis(ImGui::GetWindowDrawList(), host_min, host_max, host_r, pal,
                                 vr_opacity.chassis_top, vr_opacity.chassis_bot, vr_opacity.geo_alpha, 0.f,
                                 /*draw_outer_shadow=*/false);
        changed |= DrawVerticalShellContent(view, settings, state, /*is_vr=*/true, host_min, host_max, s,
                                            vr_opacity, &combo_popup, &tooltips, &any_modal_open, nullptr);
      } else {
        r24::DrawVerticalChassis(ImGui::GetWindowDrawList(), host_min, host_max, host_r, pal,
                                 0.82f, 0.84f, 1.f, 0.f, /*draw_outer_shadow=*/false);
        changed |= DrawDesktopEntryCard(view, settings, state, host_min, host_max, s, pal, &tooltips);
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(1);

    const bool any_combo_open = combo_popup.open || state->look_preset_ui.mine_popup_open;
    r24::EndWidgetInteractionFrame(
        {
            .panel_open = true,
            .pinned = false,
            .window_focused = host_focused,
            .left_mouse_down = ImGui::IsMouseDown(ImGuiMouseButton_Left),
            .any_item_active = ImGui::IsAnyItemActive(),
            .popup_or_modal_open = any_combo_open || any_modal_open,
        },
        state);

    const bool page_text_active =
        is_vr && (state->page_text_input_active || state->look_preset_ui.editing_name || pages::IsPageTextInputActive());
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

    const bool showing_preset_err =
        is_vr && state->look_preset_ui.editing_name && !state->look_preset_ui.name_error.empty() && !any_modal_open;
    const bool suppress_tips =
        !showing_preset_err &&
        (state->continuous_drag_active || state->split_dragging || r24::IsScrollbarDragging() ||
         any_modal_open || state->alert_expanded || state->capturing_key ||
         r24::IsInlineEditActive() || page_text_active || ImGui::GetIO().WantTextInput);
    const float dt_sec = std::clamp(ImGui::GetIO().DeltaTime, 0.f, 0.1f);
    tooltips.Flush(pal, &state->tooltip_dwell, suppress_tips, dt_sec);
  }

  pages::StoreComboPopup(state, std::move(combo_popup));
  assert(r24::StyleScopeDepth() == 0);
  return changed;
}

}  // namespace calibra::ui
