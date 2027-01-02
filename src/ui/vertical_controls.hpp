#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "color/encoding.hpp"
#include "nr/skip_reason.hpp"
#include "ui/calibra_copy.hpp"
#include "ui/overlay.hpp"
#include "ui/settings.hpp"
#include "ui/settings_schema.hpp"
#include "ui/standalone_lifecycle.hpp"
#include "ui/vertical_layout.hpp"

namespace calibra::ui::vertical {
enum class VerticalTab : uint32_t {
  Core = 0u,
  Shape = 1u,
  Face = 2u,
  Color = 3u,
  Pipe = 4u,
  System = 5u,
};

inline constexpr uint32_t VERTICAL_TAB_COUNT = static_cast<uint32_t>(copy::VERTICAL_TAB_COUNT);

[[nodiscard]] constexpr uint32_t ClampVerticalTab(uint32_t tab) noexcept {
  return tab < VERTICAL_TAB_COUNT ? tab : 0u;
}

[[nodiscard]] constexpr UiTab VerticalTabToUiTab(uint32_t tab) noexcept {
  switch (ClampVerticalTab(tab)) {
    case 0u: return UiTab::Core;
    case 1u: return UiTab::Shape;
    case 2u: return UiTab::Face;
    case 3u: return UiTab::Color;
    case 4u: return UiTab::Pipe;
    case 5u: return UiTab::System;
    default: return UiTab::Core;
  }
}

// Maps 6 vertical tabs to the existing 7-icon DrawNavTabIcon glyph table (skips old index 1 "multi").
[[nodiscard]] constexpr size_t VerticalTabToNavIconIndex(uint32_t tab) noexcept {
  constexpr std::array<size_t, 6> kMap{0u, 2u, 3u, 4u, 5u, 6u};
  return kMap[ClampVerticalTab(tab)];
}

// Frame-generation present option display order: Off(0), Before(2), After(1).
inline constexpr std::array<size_t, 3> FG_PRESENT_DISPLAY_ORDER{0u, 2u, 1u};

// Stable FNV-1a widget/row identifier isolated across tab, pass, side-swap, and thread switches.
[[nodiscard]] constexpr uint32_t MakeStableControlId(uint32_t tab, uint32_t pass, std::string_view key) noexcept {
  uint64_t h = FNV1A_OFFSET_64;
  h = MixFnv64(h, static_cast<uint64_t>(tab));
  h = MixFnv64(h, static_cast<uint64_t>(pass));
  for (const unsigned char c : key) {
    h ^= c;
    h *= 1099511628211ull;
  }
  const uint32_t folded = static_cast<uint32_t>((h >> 32u) ^ (h & 0xFFFFFFFFull));
  return folded == 0u ? 1u : folded;
}

// Maps SourcePick (0=Pre-DLSS, 1=After DLSS, 2=Present) to a 3-bucket index.
[[nodiscard]] constexpr uint32_t SourcePickToBucket(SourcePick pick) noexcept {
  switch (pick) {
    case SourcePick::BEFORE_UPSCALING: return 0u;
    case SourcePick::AFTER_DLSS:       return 1u;
    case SourcePick::PRESENT:          return 2u;
  }
  return 2u;
}

[[nodiscard]] inline uint32_t PassStageToBucket(PassStage stage, uint32_t fallback_bucket) noexcept {
  switch (stage) {
    case PassStage::BEFORE_UPSCALING: return 0u;
    case PassStage::AFTER_DLSS:       return 1u;
    case PassStage::PRESENT:          return 2u;
    case PassStage::SAME:             break;
  }
  return fallback_bucket;
}

[[nodiscard]] inline bool SharedPresentIsBeforeFg(const OverlayView& view, const Settings& settings) noexcept {
  return std::string_view(view.SharedPresentName(settings)) == NR_STAGE_NAMES[2];
}

[[nodiscard]] inline std::string_view SharedPresentLabelZh(const OverlayView& view, const Settings& settings) noexcept {
  return SharedPresentIsBeforeFg(view, settings) ? "插帧前" : "最终帧";
}

// Actual first-pass bucket (0=Pre-DLSS, 1=After DLSS, 2=Present) from OverlayView::setup.stage.
[[nodiscard]] inline uint32_t FirstPassActualBucket(const OverlayView& view, const Settings&) noexcept {
  return SourcePickToBucket(view.setup.stage);
}

[[nodiscard]] inline std::string_view PersonBaseUnavailable(const OverlayView& view, const Settings& settings) noexcept {
  if (!view.style_c_native_d3d12_device) return "仅支持 D3D12 游戏";
  if (view.setup.stage == SourcePick::AFTER_DLSS) return {};
  for (uint32_t pass = 2; pass <= std::min(settings.pass_count, MAX_PASSES); ++pass) {
    if (view.setup.pass_stages[pass - 2].runs == SourcePick::AFTER_DLSS) return {};
  }
  return "介入阶段选超分后即可使用";
}

enum class PersonAdaptUiState : uint8_t {
  BaseUnavailable = 0u,
  FixedTable = 1u,
  UserDone = 2u,
  Picking = 3u,
  Idle = 4u,
};

[[nodiscard]] inline PersonAdaptUiState ResolvePersonAdaptUiState(const OverlayView& view, const Settings& settings,
                                                                  bool picking) noexcept {
  if (!PersonBaseUnavailable(view, settings).empty()) return PersonAdaptUiState::BaseUnavailable;
  if (view.person_has_table) return PersonAdaptUiState::FixedTable;
  if (picking) return PersonAdaptUiState::Picking;
  if (!sources::ParsePersonIds(settings.person_ids).Empty()) return PersonAdaptUiState::UserDone;
  return PersonAdaptUiState::Idle;
}

[[nodiscard]] inline const copy::person::RuntimeNotice* PersonDepthNotice(const OverlayView& view) noexcept {
  if (view.person_depth_state == sources::PersonDepthState::NO_STENCIL) {
    return view.ray_reconstruction_active ? &copy::person::RAY_RECONSTRUCTION : &copy::person::MISSING_STENCIL;
  }
  if (view.person_depth_state == sources::PersonDepthState::UNAVAILABLE) return &copy::person::UNREADABLE_DEPTH;
  return nullptr;
}

[[nodiscard]] inline std::string_view PersonUnavailable(const OverlayView& view, const Settings& settings,
                                                        bool picking = false) noexcept {
  if (const auto base = PersonBaseUnavailable(view, settings); !base.empty()) return base;
  if (const auto* notice = PersonDepthNotice(view)) return notice->why;
  if (!view.person_has_table && (picking || sources::ParsePersonIds(settings.person_ids).Empty())) {
    return "先在下方适配本游戏才能用";
  }
  if (view.person_build_status == sources::PersonBuildStatus::FAILED) return copy::person::FAILED.why;
  return {};
}

[[nodiscard]] inline bool PersonActive(const OverlayView& view, const Settings& settings,
                                       bool picking = false) noexcept {
  return settings.person_mask != 0u && PersonUnavailable(view, settings, picking).empty();
}

inline bool ClearPersonAdapt(Settings* s) noexcept {
  if (s == nullptr) return false;
  if (s->person_ids.empty() && s->person_show == 0u) return false;
  s->person_ids.clear();
  s->person_show = 0u;
  return true;
}

[[nodiscard]] inline bool HasAnyOwnLaterPass(const Settings& settings) noexcept {
  const uint32_t count = std::min(settings.pass_count, MAX_PASSES);
  for (uint32_t pass = 2u; pass <= count; ++pass) {
    if (!settings.passes[pass - 2u].follow_pass1) return true;
  }
  return false;
}

[[nodiscard]] inline std::string_view FaceSkinStructureTipLine2(const Settings& settings) noexcept {
  return HasAnyOwnLaterPass(settings)
      ? "这里只管第一层，其他叠层请去核心画质页调"
      : "调低可让人物肤质更柔和干净";
}

[[nodiscard]] inline std::string_view PersonPickCursorTip(
    const sources::PersonPickUiState& st, sources::PersonDepthState depth = sources::PersonDepthState::UNKNOWN,
    bool ray_reconstruction = false) noexcept {
  if (!st.active || !st.hover_valid) return {};
  if (depth == sources::PersonDepthState::NO_STENCIL) {
    return ray_reconstruction ? copy::person::PICK_TIP_RR : copy::person::PICK_TIP_MISSING_STENCIL;
  }
  if (!st.hover_ready) return {};
  if (st.hover_id == 0u) return "这里没亮，选不了";
  if (st.hover_ratio > 0.5f) return "这是背景，移到人物身上再点";
  return "点击选中这类人物";
}

inline constexpr std::array<std::array<uint32_t, 4>, 3> PERSON_VALUES{{
    {0u, 100u, 100u, 100u}, {50u, 100u, 50u, 50u}, {75u, 100u, 25u, 25u}}};

[[nodiscard]] inline int PersonPlan(const Settings& s) noexcept {
  const std::array current{s.person_detail, s.person_light, s.person_keep_light, s.person_keep_color};
  for (size_t i = 0; i < PERSON_VALUES.size(); ++i)
    if (PERSON_VALUES[i] == current) return static_cast<int>(i);
  return -1;
}

inline bool SelectPersonPlan(Settings& s, int index) noexcept {
  if (index < 0 || static_cast<size_t>(index) >= PERSON_VALUES.size() || PersonPlan(s) == index) return false;
  const auto& values = PERSON_VALUES[static_cast<size_t>(index)];
  s.person_detail = values[0];
  s.person_light = values[1];
  s.person_keep_light = values[2];
  s.person_keep_color = values[3];
  return true;
}

struct PassStageDisplay {
  std::array<std::string_view, 3> labels{"超分前", "超分后", "最终帧"};
  uint32_t shown_bucket = 2u;   // 0..2 highlighted from runs
  uint32_t prev_bucket = 2u;    // 0..2 previous pass actual bucket
  bool starts_split_group = false;
  bool row_disabled = false;
  std::string_view row_disable_reason;
  std::array<std::string_view, 3> disable_reasons{};
};

[[nodiscard]] inline PassStageDisplay ComputePassStageDisplay(const OverlayView& view, const Settings& settings,
                                                              uint32_t pass) noexcept {
  PassStageDisplay out{};
  out.labels[2] = SharedPresentLabelZh(view, settings);
  const uint32_t p = std::clamp(pass, 2u, MAX_PASSES);
  const size_t idx = static_cast<size_t>(p - 2u);
  const SourcePick prev_runs = (p == 2u) ? view.setup.stage : view.setup.pass_stages[idx - 1u].runs;
  const auto& ps = view.setup.pass_stages[idx];

  out.prev_bucket = SourcePickToBucket(prev_runs);
  out.shown_bucket = SourcePickToBucket(ps.runs);
  out.starts_split_group = ps.starts_group;
  out.row_disabled = !view.setup.split_capable || view.setup.stopped;
  if (!view.setup.split_capable) {
    out.row_disable_reason = ONE_STAGE_REASON;
  } else if (view.setup.stopped) {
    out.row_disable_reason = ps.options[0].why;
  }
  for (size_t i = 0u; i < 3u; ++i) {
    out.disable_reasons[i] = ps.options[i + 1u].why;
  }
  return out;
}

// Stored PassStage value when user actively clicks 3-option bucket `clicked_bucket` (0..2) on Pass 2..10.
// Clicking the same bucket as the previous pass stores PassStage::SAME (0) for INI compatibility; others store i+1.
[[nodiscard]] constexpr PassStage PassStageClickStoredValue(uint32_t clicked_bucket, uint32_t prev_bucket) noexcept {
  const uint32_t clamped = std::min(clicked_bucket, 2u);
  if (clamped == prev_bucket) return PassStage::SAME;
  return static_cast<PassStage>(clamped + 1u);
}

struct PassPresetDisplay {
  uint32_t shown_ui_index = 0u;
  bool disabled = false;
  bool is_modified = false;      // Pass 1: preset != 1; Pass 2..10: stored pass preset != 0
  bool reset_allowed = false;
  std::string_view disable_reason;
};

[[nodiscard]] inline PassPresetDisplay ComputePassPresetDisplay(
    const OverlayView& view, const Settings& settings, uint32_t pass,
    const Settings& baseline = DefaultSettings()) noexcept {
  PassPresetDisplay out{};
  const uint32_t first_ui = (settings.preset == 2u) ? 1u : 0u;
  if (pass <= 1u) {
    out.shown_ui_index = view.legacy_runtime ? 0u : first_ui;
    out.is_modified = (settings.preset != baseline.preset);
  } else {
    const size_t idx = static_cast<size_t>(std::clamp(pass, 2u, MAX_PASSES) - 2u);
    const uint32_t stored = settings.passes[idx].preset;
    const uint32_t effective_ui = (stored == 0u) ? first_ui : (stored == 2u ? 1u : 0u);
    out.shown_ui_index = view.legacy_runtime ? 0u : effective_ui;
    const uint32_t base_stored = baseline.passes[idx].preset;
    const uint32_t eff_cur = (stored == 0u) ? settings.preset : stored;
    const uint32_t eff_base = (base_stored == 0u) ? baseline.preset : base_stored;
    out.is_modified = (base_stored == 0u && baseline.preset == DefaultSettings().preset)
        ? (stored != 0u)
        : (eff_cur != eff_base);
  }
  if (view.legacy_runtime) {
    out.disabled = true;
    out.disable_reason = "旧版运行时仅支持经典模型（需 NR 310.9+）";
  } else if (view.setup.stopped) {
    out.disabled = true;
    out.disable_reason = !view.setup.stage_options[0].why.empty()
        ? view.setup.stage_options[0].why
        : std::string_view("本次会话已停止");
  }
  out.reset_allowed = out.is_modified && !out.disabled;
  return out;
}

[[nodiscard]] constexpr uint32_t PassPresetClickStoredValue(uint32_t clicked_ui_index) noexcept {
  return clicked_ui_index == 1u ? 2u : 1u;
}

[[nodiscard]] constexpr uint32_t PassPresetResetStoredValue(uint32_t pass) noexcept {
  return pass <= 1u ? 1u : 0u;
}

[[nodiscard]] inline bool ApplyPassPresetClick(const PassPresetDisplay& disp, uint32_t clicked_ui_index,
                                               uint32_t* stored_preset) noexcept {
  if (disp.disabled || stored_preset == nullptr) return false;
  *stored_preset = PassPresetClickStoredValue(clicked_ui_index);
  return true;
}

[[nodiscard]] inline bool ApplyPassPresetReset(const PassPresetDisplay& disp, uint32_t pass,
                                               uint32_t* stored_preset,
                                               const Settings* baseline = nullptr) noexcept {
  if (!disp.reset_allowed || stored_preset == nullptr) return false;
  if (baseline != nullptr) {
    *stored_preset = (pass <= 1u)
        ? baseline->preset
        : baseline->passes[static_cast<size_t>(std::clamp(pass, 2u, MAX_PASSES) - 2u)].preset;
  } else {
    *stored_preset = PassPresetResetStoredValue(pass);
  }
  return true;
}

inline constexpr uint32_t STYLE_C_VALUE = 2u;

[[nodiscard]] inline uint32_t EffectivePassStyle(const Settings& settings, uint32_t pass_zero_based) noexcept {
  if (pass_zero_based == 0u) return settings.style;
  const size_t later = static_cast<size_t>(pass_zero_based - 1u);
  if (later >= settings.passes.size()) return settings.style;
  const PassSettings& p = settings.passes[later];
  return p.follow_pass1 ? settings.style : p.style;
}

[[nodiscard]] inline bool AnyActivePassUsesStyleC(const Settings& settings) noexcept {
  const uint32_t active_passes = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  for (uint32_t p = 0u; p < active_passes; ++p) {
    if (EffectivePassStyle(settings, p) == STYLE_C_VALUE) return true;
  }
  return false;
}

struct StyleCMemoryStored {
  uint32_t adapt = 1u;
  bool fresh = true;
};

[[nodiscard]] constexpr uint32_t StyleCFreshToUiIndex(uint32_t style_c_adapt, bool style_c_fresh) noexcept {
  return style_c_adapt != 0u ? 0u : (style_c_fresh ? 1u : 2u);
}

[[nodiscard]] constexpr std::optional<StyleCMemoryStored> StyleCFreshFromUiIndex(uint32_t ui_index) noexcept {
  if (ui_index == 0u) return StyleCMemoryStored{1u, true};
  if (ui_index == 1u) return StyleCMemoryStored{0u, true};
  if (ui_index == 2u) return StyleCMemoryStored{0u, false};
  return std::nullopt;
}

struct StyleCFreshDisplay {
  bool visible = false;
  bool disabled = true;
  uint32_t shown_ui_index = 0u;
  bool is_modified = false;
  bool reset_allowed = false;    // visible && !disabled && is_modified
  std::string_view disable_reason;
};

[[nodiscard]] inline StyleCFreshDisplay ComputeStyleCFreshDisplay(
    const OverlayView& view, const Settings& settings, const void* current_device,
    bool read_only = false, const Settings& baseline = DefaultSettings()) noexcept {
  StyleCFreshDisplay out{};
  out.shown_ui_index = StyleCFreshToUiIndex(settings.style_c_adapt, settings.style_c_fresh);
  out.is_modified = out.shown_ui_index != StyleCFreshToUiIndex(baseline.style_c_adapt, baseline.style_c_fresh);
  if (!AnyActivePassUsesStyleC(settings)) {
    return out;
  }
  out.visible = true;
  if (read_only) {
    out.disabled = true;
    out.disable_reason = "对比原厂默认模式下为只读预览";
    out.reset_allowed = false;
    return out;
  }

  const uint32_t active_passes = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  bool same_pass_supported = false;
  const bool native_d3d12_live =
      settings.enabled &&
      !view.setup.stopped &&
      view.style_c_native_d3d12_device != nullptr &&
      current_device != nullptr &&
      view.style_c_native_d3d12_device == current_device;

  if (native_d3d12_live) {
    // Only stage_runs[0] (Pre-DLSS) and stage_runs[1] (After DLSS) support Style C memory toggling.
    // stage_runs[2] (Before FG) and stage_runs[3] (On Present) are independent Present paths and never qualify.
    for (size_t slot = 0u; slot < 2u; ++slot) {
      const OverlayView::StageRun& run = view.stage_runs[slot];
      if (run.count == 0u) continue;
      if (run.first >= MAX_PASSES || run.count > MAX_PASSES - run.first) continue;
      if (run.first >= active_passes) continue;
      const uint32_t run_end = std::min(active_passes, run.first + run.count);
      for (uint32_t p = run.first; p < run_end; ++p) {
        if (EffectivePassStyle(settings, p) == STYLE_C_VALUE) {
          same_pass_supported = true;
          break;
        }
      }
      if (same_pass_supported) break;
    }
  }

  out.disabled = !same_pass_supported;
  if (out.disabled) {
    out.disable_reason = copy::STYLE_C_FRESH_UNAVAILABLE_TIP;
  }
  out.reset_allowed = out.visible && !out.disabled && out.is_modified;
  return out;
}

[[nodiscard]] inline bool ApplyStyleCFreshClick(const StyleCFreshDisplay& disp, uint32_t clicked_ui_index,
                                                Settings* settings) noexcept {
  if (!disp.visible || disp.disabled || settings == nullptr) return false;
  const std::optional<StyleCMemoryStored> target = StyleCFreshFromUiIndex(clicked_ui_index);
  if (!target.has_value() || StyleCFreshToUiIndex(settings->style_c_adapt, settings->style_c_fresh) == clicked_ui_index) return false;
  settings->style_c_adapt = target->adapt;
  settings->style_c_fresh = target->fresh;
  return true;
}

[[nodiscard]] inline bool ApplyStyleCFreshReset(const StyleCFreshDisplay& disp, Settings* settings,
                                                const Settings& baseline = DefaultSettings()) noexcept {
  if (!disp.reset_allowed || settings == nullptr) return false;
  const uint32_t target_idx = StyleCFreshToUiIndex(baseline.style_c_adapt, baseline.style_c_fresh);
  return ApplyStyleCFreshClick(disp, target_idx, settings);
}

[[nodiscard]] inline std::string_view StyleCAdaptInactiveReason(const OverlayView& view, const Settings& settings) noexcept {
  const uint32_t active_passes = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  // The layers set at a stage, unless the memory budget left the whole group out: what addon::ShapedGroup counts.
  const auto planned = [&](size_t slot) -> uint32_t {
    const OverlayView::StageRun& run = view.stage_runs[slot];
    if (run.first >= active_passes || (run.count == 0u && run.skip == nr::SkipReasonText(nr::SkipReason::BUDGET))) return 0u;
    return std::min(run.planned, active_passes - run.first);
  };
  std::string_view first_why;
  for (const size_t slot : {size_t{1}, size_t{0}}) {
    const OverlayView::StageRun& run = view.stage_runs[slot];
    const uint32_t layers = planned(slot);
    if (run.count == 0u || layers == 0u) continue;
    bool style_c = false;
    for (uint32_t p = run.first; p < run.first + std::min(run.count, layers); ++p) {
      if (EffectivePassStyle(settings, p) == STYLE_C_VALUE) style_c = true;
    }
    if (!style_c) continue;
    bool later = false;
    for (size_t after = slot + 1u; after < view.stage_runs.size(); ++after) later = later || planned(after) > 0u;
    std::string_view why;
    if (layers > 1u) {
      why = copy::STYLE_C_ADAPT_WHY_LAYERS;
    } else if (later) {
      why = copy::STYLE_C_ADAPT_WHY_LATER;
    } else if (!settings.look.enabled || settings.look.stabilize != look::StabilizeMode::MOTION) {
      why = copy::STYLE_C_ADAPT_WHY_STABILIZE;
    }
    if (why.empty()) return {};
    if (first_why.empty()) first_why = why;
  }
  return first_why;
}

struct RowResetInput {
  bool disabled = false;
  bool dirty = false;
  bool editing = false;
  bool dragging_any = false;
  bool popup_or_modal_open = false;
  bool imgui_row_hovered = false;
  Rect2f row_rect{};
  Rect2f clip_rect{};
  Rect2f button_rect{};
  float mouse_x = 0.f;
  float mouse_y = 0.f;
  bool left_clicked = false;
  bool right_clicked = false;
  bool allow_right_click = true;
};

struct RowResetOutcome {
  bool row_interactive_hovered = false;
  bool show_button = false;
  bool button_hovered = false;
  bool trigger_left_reset = false;
  bool trigger_right_reset = false;
  [[nodiscard]] constexpr bool Triggered() const noexcept { return trigger_left_reset || trigger_right_reset; }
};

[[nodiscard]] inline RowResetOutcome EvaluateRowResetInteraction(const RowResetInput& in) noexcept {
  RowResetOutcome out{};
  if (in.disabled || in.editing || in.popup_or_modal_open || !in.imgui_row_hovered) return out;
  if (!PointInRect(in.mouse_x, in.mouse_y, in.clip_rect)) return out;
  out.row_interactive_hovered = true;
  if (!in.dirty || in.dragging_any) return out;

  const Rect2f visible_btn = IntersectRect(in.button_rect, in.clip_rect);
  if (!visible_btn.Empty()) {
    out.show_button = true;
    out.button_hovered = PointInRect(in.mouse_x, in.mouse_y, visible_btn);
    out.trigger_left_reset = out.button_hovered && in.left_clicked;
  }
  if (in.allow_right_click && in.right_clicked) {
    out.trigger_right_reset = true;
  }
  return out;
}

struct ActiveWidgetInteractionState {
  uint32_t active_edit_id = 0u;
  uint32_t active_silk_drag_id = 0u;
  uint32_t active_sb_id = 0u;
  bool seen_edit_this_frame = false;
  bool seen_drag_this_frame = false;
  bool seen_sb_this_frame = false;
};

struct FrameFocusContext {
  bool panel_open = true;
  bool pinned = false;
  bool window_focused = true;
  bool left_mouse_down = false;
  bool any_item_active = false;
  bool popup_or_modal_open = false;
};

inline bool PruneOffscreenOrUnfocusedInteractions(ActiveWidgetInteractionState* st,
                                                  const FrameFocusContext& ctx) noexcept {
  if (st == nullptr) return false;
  bool pruned = false;
  const bool force_clear_all = !ctx.panel_open || ctx.pinned || !ctx.window_focused;
  if (st->active_edit_id != 0u &&
      (force_clear_all || !st->seen_edit_this_frame || ctx.popup_or_modal_open)) {
    st->active_edit_id = 0u;
    pruned = true;
  }
  if (st->active_silk_drag_id != 0u &&
      (force_clear_all || !st->seen_drag_this_frame || !ctx.left_mouse_down ||
       !ctx.any_item_active || ctx.popup_or_modal_open)) {
    st->active_silk_drag_id = 0u;
    pruned = true;
  }
  if (st->active_sb_id != 0u &&
      (force_clear_all || !st->seen_sb_this_frame || !ctx.left_mouse_down || ctx.popup_or_modal_open)) {
    st->active_sb_id = 0u;
    pruned = true;
  }
  return pruned;
}

[[nodiscard]] inline std::optional<int> ValidateComboPendingChoice(
    int pending_choice, bool row_disabled, size_t option_count,
    std::span<const std::string_view> disable_reasons) noexcept {
  if (row_disabled || pending_choice < 0) return std::nullopt;
  const size_t idx = static_cast<size_t>(pending_choice);
  if (idx >= option_count) return std::nullopt;
  if (idx < disable_reasons.size() && !disable_reasons[idx].empty()) return std::nullopt;
  return pending_choice;
}

[[nodiscard]] constexpr bool ShouldKeepComboPopupOpen(bool row_disabled, bool owner_seen) noexcept {
  return !row_disabled && owner_seen;
}

enum class ConfirmModalKind : uint8_t {
  None = 0u,
  FgPresent = 1u,
  CrossQueue = 2u,
  RestoreAll = 3u,
  PresetOverwrite = 4u,
  PresetDelete = 5u,
};

enum class ConfirmModalAction : uint8_t {
  Confirm = 0u,
  Cancel = 1u,
  Escape = 2u,
  Closed = 3u,
};

[[nodiscard]] inline std::string_view LookPresetErrorMessage(LookPresetError err) noexcept {
  switch (err) {
    case LookPresetError::Ok:           return {};
    case LookPresetError::Empty:        return copy::preset::ERR_EMPTY;
    case LookPresetError::TooLong:      return copy::preset::ERR_TOO_LONG;
    case LookPresetError::InvalidChars: return copy::preset::ERR_INVALID_CHARS;
    case LookPresetError::Duplicate:    return copy::preset::ERR_DUPLICATE;
    case LookPresetError::TooMany:      return copy::preset::ERR_TOO_MANY;
    case LookPresetError::IoFailed:
    case LookPresetError::NotFound:     return copy::preset::ERR_IO_FAILED;
  }
  return copy::preset::ERR_IO_FAILED;
}

inline void CancelLookPresetNaming(OverlayState* state) noexcept {
  if (state == nullptr) return;
  auto& ui = state->look_preset_ui;
  ui.editing_name = false;
  ui.focus_name_next_frame = false;
  ui.rename_target_id.clear();
  ui.name_error.clear();
  ui.pending_overwrite_name.clear();
}

inline void RefreshUserLookPresetsFromDisk(const OverlayView& view, OverlayState* state) {
  if (state == nullptr || view.presets_dir.empty()) return;
  auto& ui = state->look_preset_ui;
  ui.user_presets = LoadUserLookPresets(view.presets_dir);
  ui.user_presets_loaded = true;
  ++ui.user_presets_revision;
}

inline void EnsureLookPresetBaselineCache(const OverlayView& view, const Settings& settings, OverlayState* state) {
  if (state == nullptr) return;
  auto& ui = state->look_preset_ui;
  if (!ui.user_presets_loaded && !view.presets_dir.empty()) {
    RefreshUserLookPresetsFromDisk(view, state);
  }
  if (ui.cache_valid && ui.cached_key == settings.look_preset && ui.cached_revision == ui.user_presets_revision) {
    return;
  }
  ui.cached_key = settings.look_preset;
  ui.cached_revision = ui.user_presets_revision;
  ui.cache_valid = true;
  if (const ParsedLookPreset* resolved = ResolveActiveLookPreset(settings.look_preset, ui.user_presets);
      resolved != nullptr) {
    ui.cached_has_active = true;
    ui.cached_active = *resolved;
    if (FindBuiltinLookPreset(settings.look_preset) != nullptr) {
      ui.last_builtin_code = settings.look_preset;
    }
  } else {
    ui.cached_has_active = false;
    ui.cached_active = {};
  }
}

[[nodiscard]] inline bool IsActiveLookPresetDirty(const OverlayView& view, const Settings& settings,
                                                  const OverlayState* state) {
  if (state == nullptr || !state->look_preset_ui.cache_valid || !state->look_preset_ui.cached_has_active) {
    return false;
  }
  return IsLookPresetDirty(settings, state->look_preset_ui.cached_active, view.legacy_runtime);
}

inline void SetLookPresetNameBuffer(LookPresetUiState* ui, std::string_view text) {
  if (ui == nullptr) return;
  ui->name_buf.fill('\0');
  const size_t copy_len = std::min(text.size(), ui->name_buf.size() - 1u);
  if (copy_len > 0u) std::memcpy(ui->name_buf.data(), text.data(), copy_len);
  ui->name_buf[copy_len] = '\0';
}

inline void BeginLookPresetNaming(const OverlayView& view, const Settings& settings, OverlayState* state,
                                  bool always_fresh_name, std::string_view rename_id = {}) {
  if (state == nullptr) return;
  auto& ui = state->look_preset_ui;
  ui.mine_popup_open = false;
  ui.mine_popup_just_opened = false;
  ui.editing_name = true;
  ui.focus_name_next_frame = true;
  ui.name_error.clear();
  ui.pending_overwrite_name.clear();
  if (!rename_id.empty()) {
    ui.rename_target_id = std::string(rename_id);
    if (const UserLookPreset* existing = FindUserLookPresetById(ui.user_presets, rename_id); existing != nullptr) {
      SetLookPresetNameBuffer(&ui, existing->name);
    } else {
      SetLookPresetNameBuffer(&ui, "");
    }
    return;
  }
  ui.rename_target_id.clear();
  if (!always_fresh_name) {
    if (const auto active_uid = ParseUserLookPresetId(settings.look_preset); active_uid.has_value()) {
      if (const UserLookPreset* cur = FindUserLookPresetById(ui.user_presets, *active_uid); cur != nullptr) {
        SetLookPresetNameBuffer(&ui, cur->name);
        return;
      }
    }
  }
  if (!view.presets_dir.empty()) {
    RefreshUserLookPresetsFromDisk(view, state);
  }
  const std::string fresh = GenerateDefaultUserLookPresetName(ui.user_presets, copy::preset::DEFAULT_NAME_PREFIX);
  SetLookPresetNameBuffer(&ui, fresh);
}

// Applies a click on one of the 3 builtin rows: part_kind 0=kind (a/r), 1=layers (1/2), 2=level (0/1/2).
[[nodiscard]] inline bool ApplyBuiltinPresetPartClick(const OverlayView& view, Settings* settings,
                                                      OverlayState* state, int part_kind, int option_index) {
  if (settings == nullptr || state == nullptr || part_kind < 0 || part_kind > 2) return false;
  EnsureLookPresetBaselineCache(view, *settings, state);
  auto& ui = state->look_preset_ui;
  std::string code;
  if (FindBuiltinLookPreset(settings->look_preset) != nullptr) {
    code = settings->look_preset;
  } else if (FindBuiltinLookPreset(ui.last_builtin_code) != nullptr) {
    code = ui.last_builtin_code;
  } else {
    code = std::string(FirstRunPresetCodeForGame(view.game_exe_path));
  }
  if (code.size() != 3u) code = "r11";
  if (part_kind == 0) {
    if (option_index < 0 || option_index > 1) return false;
    code[0] = (option_index == 0) ? 'a' : 'r';
  } else if (part_kind == 1) {
    if (option_index < 0 || option_index > 1) return false;
    code[1] = static_cast<char>('1' + option_index);
  } else {
    if (option_index < 0 || option_index > 2) return false;
    code[2] = static_cast<char>('0' + option_index);
  }
  const ParsedLookPreset* target = GetBuiltinLookPreset(code);
  if (target == nullptr) return false;
  const uint32_t forced = ApplyLookPreset(settings, *target);
  settings->look_preset = code;
  settings->look_preset_picked = true;
  state->force_save_pass_mask |= forced;
  state->active_pass = std::clamp(state->active_pass, 1u, std::clamp(settings->pass_count, 1u, MAX_PASSES));
  ui.last_builtin_code = code;
  ui.mine_popup_open = false;
  CancelLookPresetNaming(state);
  EnsureLookPresetBaselineCache(view, *settings, state);
  return true;
}

[[nodiscard]] inline bool ApplyUserPresetPick(const OverlayView& view, Settings* settings,
                                              OverlayState* state, std::string_view user_id) {
  if (settings == nullptr || state == nullptr) return false;
  auto& ui = state->look_preset_ui;
  const UserLookPreset* target = FindUserLookPresetById(ui.user_presets, user_id);
  if (target == nullptr) return false;
  const uint32_t forced = ApplyLookPreset(settings, target->parsed);
  settings->look_preset = MakeUserLookPresetKey(target->id);
  settings->look_preset_picked = true;
  state->force_save_pass_mask |= forced;
  state->active_pass = std::clamp(state->active_pass, 1u, std::clamp(settings->pass_count, 1u, MAX_PASSES));
  ui.mine_popup_open = false;
  CancelLookPresetNaming(state);
  EnsureLookPresetBaselineCache(view, *settings, state);
  return true;
}

[[nodiscard]] inline bool ApplyLookPresetRevert(const OverlayView& view, Settings* settings, OverlayState* state) {
  if (settings == nullptr || state == nullptr) return false;
  EnsureLookPresetBaselineCache(view, *settings, state);
  if (!state->look_preset_ui.cached_has_active) return false;
  const uint32_t forced = ApplyLookPreset(settings, state->look_preset_ui.cached_active);
  state->force_save_pass_mask |= forced;
  state->active_pass = std::clamp(state->active_pass, 1u, std::clamp(settings->pass_count, 1u, MAX_PASSES));
  return true;
}

// Commits inline naming (save new / ask overwrite / rename). Refreshes presets_dir first so cross-game duplicates are caught.
[[nodiscard]] inline bool CommitLookPresetNaming(const OverlayView& view, Settings* settings, OverlayState* state) {
  if (settings == nullptr || state == nullptr) return false;
  auto& ui = state->look_preset_ui;
  if (!ui.editing_name) return false;
  RefreshUserLookPresetsFromDisk(view, state);

  std::string trimmed;
  const std::string_view raw(ui.name_buf.data());
  const LookPresetError name_err = ValidateUserLookPresetName(raw, &trimmed);
  if (name_err != LookPresetError::Ok) {
    ui.name_error = std::string(LookPresetErrorMessage(name_err));
    ui.focus_name_next_frame = true;
    return false;
  }

  if (!ui.rename_target_id.empty()) {
    UserLookPreset renamed{};
    const LookPresetError err = RenameUserLookPreset(view.presets_dir, ui.user_presets, ui.rename_target_id, trimmed, &renamed);
    if (err != LookPresetError::Ok) {
      ui.name_error = std::string(LookPresetErrorMessage(err));
      ui.focus_name_next_frame = true;
      return false;
    }
    RefreshUserLookPresetsFromDisk(view, state);
    CancelLookPresetNaming(state);
    EnsureLookPresetBaselineCache(view, *settings, state);
    return false;  // Renaming does not change image settings or LookPreset (Id stays identical).
  }

  if (FindUserLookPresetByName(ui.user_presets, trimmed) != nullptr) {
    ui.pending_overwrite_name = trimmed;
    ui.name_error.clear();
    return false;  // Open ConfirmModalKind::PresetOverwrite.
  }

  UserLookPreset saved{};
  const LookPresetError err = SaveUserLookPreset(view.presets_dir, ui.user_presets, trimmed, *settings, false, &saved);
  if (err != LookPresetError::Ok) {
    ui.name_error = std::string(LookPresetErrorMessage(err));
    ui.focus_name_next_frame = true;
    return false;
  }
  RefreshUserLookPresetsFromDisk(view, state);
  settings->look_preset = MakeUserLookPresetKey(saved.id);
  settings->look_preset_picked = true;
  CancelLookPresetNaming(state);
  EnsureLookPresetBaselineCache(view, *settings, state);
  return true;
}

inline void RequestDeleteUserLookPreset(const OverlayView& view, OverlayState* state, std::string_view user_id) {
  if (state == nullptr) return;
  auto& ui = state->look_preset_ui;
  ui.mine_popup_open = false;
  RefreshUserLookPresetsFromDisk(view, state);
  const UserLookPreset* target = FindUserLookPresetById(ui.user_presets, user_id);
  if (target == nullptr) return;
  ui.pending_delete_id = target->id;
  ui.pending_delete_name = target->name;
}

[[nodiscard]] inline ConfirmModalKind ActiveConfirmModalKind(const OverlayState& state) noexcept {
  if (state.enable_warning_key == "PresentWithFrameGen") return ConfirmModalKind::FgPresent;
  if (state.enable_warning_key == "AllowCrossQueuePasses") return ConfirmModalKind::CrossQueue;
  if (state.confirm_restore) return ConfirmModalKind::RestoreAll;
  if (!state.look_preset_ui.pending_overwrite_name.empty()) return ConfirmModalKind::PresetOverwrite;
  if (!state.look_preset_ui.pending_delete_id.empty()) return ConfirmModalKind::PresetDelete;
  return ConfirmModalKind::None;
}

[[nodiscard]] inline bool ShouldConfirmPresentStageFromCore(const OverlayView& view, const Settings& settings) noexcept {
  return view.frame_generation_active && settings.fg_present != Settings::FgPresent::AFTER;
}

[[nodiscard]] inline bool ApplyPrimaryStageClick(const OverlayView& view, uint32_t clicked_idx,
                                                 Settings* settings, OverlayState* state) noexcept {
  if (settings == nullptr || state == nullptr || clicked_idx > 3u) return false;
  if (clicked_idx == 3u && ShouldConfirmPresentStageFromCore(view, *settings)) {
    state->confirm_present_stage = true;
    state->enable_warning_key = "PresentWithFrameGen";
    return false;
  }
  const SourcePick target = (clicked_idx >= 2u) ? SourcePick::PRESENT : static_cast<SourcePick>(clicked_idx);
  SetSourcePick(settings, target, view.dlss_explicit);
  if (clicked_idx == 2u) {
    settings->fg_present = Settings::FgPresent::BEFORE;
  }
  state->setup_settle.Clicked(SetupRow::STAGE, static_cast<uint32_t>(target));
  return true;
}

[[nodiscard]] inline bool ApplyPipeFgPresentClick(Settings::FgPresent clicked_fg, Settings* settings,
                                                  OverlayState* state) noexcept {
  if (settings == nullptr || state == nullptr) return false;
  if (clicked_fg == Settings::FgPresent::AFTER && settings->fg_present != Settings::FgPresent::AFTER) {
    state->confirm_present_stage = false;
    state->enable_warning_key = "PresentWithFrameGen";
    return false;
  }
  settings->fg_present = clicked_fg;
  return true;
}

[[nodiscard]] inline bool ApplyConfirmModalAction(ConfirmModalKind kind, ConfirmModalAction action,
                                                  const OverlayView& view, Settings* settings,
                                                  OverlayState* state) {
  if (settings == nullptr || state == nullptr || kind == ConfirmModalKind::None) return false;
  bool changed = false;
  if (action == ConfirmModalAction::Confirm) {
    if (kind == ConfirmModalKind::FgPresent) {
      settings->fg_present = Settings::FgPresent::AFTER;
      if (std::exchange(state->confirm_present_stage, false)) {
        SetSourcePick(settings, SourcePick::PRESENT, view.dlss_explicit);
        state->setup_settle.Clicked(SetupRow::STAGE, static_cast<uint32_t>(SourcePick::PRESENT));
      }
      changed = true;
    } else if (kind == ConfirmModalKind::CrossQueue) {
      settings->allow_cross_queue_passes = true;
      changed = true;
    } else if (kind == ConfirmModalKind::RestoreAll) {
      const uint32_t mask = RestoreAllDefaultsAndFirstPreset(settings, view.game_exe_path);
      state->defaults_restored = true;
      state->force_save_pass_mask |= (ALL_LATER_PASSES_MASK | mask);
      state->capturing_key = false;
      state->capturing_key_target.reset();
      state->snippet_buf.fill('\0');
      state->snippet_synced.clear();
      state->setup_settle.Reset();
      state->active_pass = 1u;
      CancelLookPresetNaming(state);
      state->look_preset_ui.cache_valid = false;
      EnsureLookPresetBaselineCache(view, *settings, state);
      changed = true;
    } else if (kind == ConfirmModalKind::PresetOverwrite) {
      const std::string target_name = state->look_preset_ui.pending_overwrite_name;
      state->look_preset_ui.pending_overwrite_name.clear();
      RefreshUserLookPresetsFromDisk(view, state);
      UserLookPreset saved{};
      const LookPresetError err = SaveUserLookPreset(
          view.presets_dir, state->look_preset_ui.user_presets, target_name, *settings, /*overwrite=*/true, &saved);
      if (err == LookPresetError::Ok) {
        RefreshUserLookPresetsFromDisk(view, state);
        const std::string next_key = MakeUserLookPresetKey(saved.id);
        const bool was_picked = settings->look_preset_picked;
        settings->look_preset_picked = true;
        if (settings->look_preset != next_key || !was_picked) {
          settings->look_preset = next_key;
          changed = true;
        }
        CancelLookPresetNaming(state);
        EnsureLookPresetBaselineCache(view, *settings, state);
      } else {
        state->look_preset_ui.name_error = std::string(LookPresetErrorMessage(err));
        state->look_preset_ui.focus_name_next_frame = true;
      }
    } else if (kind == ConfirmModalKind::PresetDelete) {
      const std::string target_id = state->look_preset_ui.pending_delete_id;
      state->look_preset_ui.pending_delete_id.clear();
      state->look_preset_ui.pending_delete_name.clear();
      RefreshUserLookPresetsFromDisk(view, state);
      const LookPresetError err = DeleteUserLookPreset(view.presets_dir, state->look_preset_ui.user_presets, target_id);
      if (err == LookPresetError::Ok || err == LookPresetError::NotFound) {
        RefreshUserLookPresetsFromDisk(view, state);
        if (settings->look_preset == MakeUserLookPresetKey(target_id)) {
          settings->look_preset.clear();
          changed = true;
        }
        state->look_preset_ui.cache_valid = false;
        EnsureLookPresetBaselineCache(view, *settings, state);
      }
    }
  } else {
    if (kind == ConfirmModalKind::PresetOverwrite && state->look_preset_ui.editing_name) {
      state->look_preset_ui.focus_name_next_frame = true;
    }
    state->look_preset_ui.pending_overwrite_name.clear();
    state->look_preset_ui.pending_delete_id.clear();
    state->look_preset_ui.pending_delete_name.clear();
  }
  state->enable_warning_key = {};
  state->confirm_present_stage = false;
  state->confirm_restore = false;
  state->modal_was_open = false;
  return changed;
}

[[nodiscard]] inline bool IsResolutionReduced(ResolutionMode mode, float scale_pct) noexcept {
  return mode != ResolutionMode::FULL && (mode != ResolutionMode::CUSTOM || scale_pct < 100.f);
}

// True when Pass 1 and every active split stage group run at 100%, so Upsampling has no effect.
[[nodiscard]] inline bool IsVerticalUpsamplingDisabled(const OverlayView& view, const Settings& settings) noexcept {
  if (IsResolutionReduced(settings.resolution_mode, settings.resolution_scale)) return false;
  const uint32_t count = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  for (uint32_t p = 2u; p <= count; ++p) {
    const PassStageDisplay st = ComputePassStageDisplay(view, settings, p);
    if (!st.starts_split_group) continue;
    if (st.shown_bucket == 1u && IsResolutionReduced(settings.resolution_mode_after_dlss, settings.resolution_scale_after_dlss)) {
      return false;
    }
    if (st.shown_bucket == 2u && IsResolutionReduced(settings.resolution_mode_present, settings.resolution_scale_present)) {
      return false;
    }
  }
  return true;
}

// Color encoding & primaries derivation from actual OverlayView::encoding (never fabricates when nullopt).
[[nodiscard]] inline color::Encoding ResolveEffectiveEncoding(const OverlayView& view, const Settings& settings) noexcept {
  if (settings.encoding != color::Encoding::AUTO) return settings.encoding;
  return view.encoding.value_or(color::Encoding::AUTO);
}

[[nodiscard]] inline std::string_view EncodingDisplayNameZh(color::Encoding enc) noexcept {
  switch (enc) {
    case color::Encoding::LINEAR_BT709: return "线性 BT.709";
    case color::Encoding::SRGB:         return "标准 sRGB";
    case color::Encoding::PQ_BT2100:    return "HDR10 PQ";
    case color::Encoding::SCRGB:        return "线性 scRGB";
    case color::Encoding::SCRGB_NL:     return "非线性 scRGB";
    case color::Encoding::AUTO:         break;
  }
  return {};
}

[[nodiscard]] inline std::string FormatAutoEncodingLabel(const OverlayView& view) {
  if (!view.encoding.has_value()) return "自动";
  const std::string_view name = EncodingDisplayNameZh(*view.encoding);
  if (name.empty()) return "自动";
  return std::format("自动 {}", name);
}

[[nodiscard]] inline bool IsSdrEncoding(color::Encoding eff) noexcept {
  return eff == color::Encoding::SRGB;
}

[[nodiscard]] inline bool IsLinearUnitEncoding(color::Encoding eff) noexcept {
  return eff == color::Encoding::AUTO || eff == color::Encoding::LINEAR_BT709 ||
         eff == color::Encoding::SCRGB || eff == color::Encoding::SCRGB_NL;
}

[[nodiscard]] inline std::string FormatAutoPrimariesLabel(const OverlayView& view, const Settings& settings) {
  const color::Encoding eff = ResolveEffectiveEncoding(view, settings);
  if (eff == color::Encoding::AUTO || eff == color::Encoding::SRGB) return "自动";
  const color::Primaries resolved = color::ResolvePrimaries(color::Primaries::AUTO, eff);
  switch (resolved) {
    case color::Primaries::BT709:  return "自动 BT.709";
    case color::Primaries::BT2020: return "自动 BT.2020";
    case color::Primaries::AP1:    return "自动 ACEScg";
    case color::Primaries::AUTO:   break;
  }
  return "自动";
}

// Diffuse white snap rule: 0 = automatic, else strictly [48, 500] nit (no values in (0, 48)).
[[nodiscard]] inline float SnapDiffuseWhiteNits(float raw_nits) noexcept {
  if (!std::isfinite(raw_nits) || raw_nits <= 0.f) return 0.f;
  return std::clamp(raw_nits, 48.f, 500.f);
}

struct PipelineTopoGroup {
  uint32_t slot = 1u;
  uint32_t from_pass = 1u;
  uint32_t to_pass = 1u;
  std::string_view stage_name;
  float beacon_x = 0.f;      // [0, bay_width]
  float pill_center_x = 0.f; // [0, bay_width] after overlap repulsion
};

struct PipelineTopology {
  std::vector<PipelineTopoGroup> groups;
  uint32_t max_slot = 1u;
  uint32_t upstream_end_node = 2u;  // nodes with index > upstream_end_node are "after"
  float bus_fill_fraction = 0.f;    // [0.04, 1.0]
  float pill_width = 116.f;
};

[[nodiscard]] inline PipelineTopology BuildPipelineTopology(const OverlayView& view, const Settings& settings,
                                                            float bay_width = 380.f) {
  PipelineTopology topo{};
  const float w = std::max(120.f, bay_width);
  const float gap = 10.f;
  const float node_w = (w - 5.f * gap) / 6.f;
  const uint32_t present_slot = SharedPresentIsBeforeFg(view, settings) ? 2u : 3u;
  const uint32_t count = std::clamp(settings.pass_count, 1u, MAX_PASSES);

  const auto bucket_to_slot = [present_slot](uint32_t b) noexcept -> uint32_t {
    return b <= 1u ? b : present_slot;
  };
  const auto slot_name = [](uint32_t slot) noexcept -> std::string_view {
    return copy::STAGE_OPT_TIPS[std::min(slot, 3u)].label;
  };
  const auto slot_x = [node_w, gap](uint32_t slot) noexcept -> float {
    return static_cast<float>(slot + 2u) * (node_w + gap) - gap * 0.5f;
  };

  // Pass 1..count from actual setup chain.
  const uint32_t p1_bucket = FirstPassActualBucket(view, settings);
  topo.groups.push_back({
      .slot = bucket_to_slot(p1_bucket),
      .from_pass = 1u,
      .to_pass = 1u,
      .stage_name = slot_name(bucket_to_slot(p1_bucket)),
  });
  for (uint32_t p = 2u; p <= count; ++p) {
    const PassStageDisplay st = ComputePassStageDisplay(view, settings, p);
    const uint32_t slot = bucket_to_slot(st.shown_bucket);
    if (topo.groups.back().slot == slot) {
      topo.groups.back().to_pass = p;
    } else {
      topo.groups.push_back({
          .slot = slot,
          .from_pass = p,
          .to_pass = p,
          .stage_name = slot_name(slot),
      });
    }
  }

  topo.max_slot = 0u;
  for (const auto& g : topo.groups) {
    topo.max_slot = std::max(topo.max_slot, g.slot);
  }
  topo.upstream_end_node = topo.max_slot + 1u;
  const float max_sx = slot_x(topo.max_slot);
  topo.bus_fill_fraction = std::clamp((max_sx - 18.f) / std::max(1.f, w - 36.f), 0.04f, 1.f);

  topo.pill_width = (topo.groups.size() <= 1u) ? 116.f : (topo.groups.size() == 2u ? 112.f : 108.f);
  const float min_pad = topo.pill_width * 0.5f + 2.f;
  const float max_pad = std::max(min_pad, w - topo.pill_width * 0.5f - 2.f);
  for (auto& g : topo.groups) {
    g.beacon_x = slot_x(g.slot);
    g.pill_center_x = std::clamp(g.beacon_x, min_pad, max_pad);
  }
  const float min_sep = topo.pill_width + 8.f;
  for (size_t i = 1u; i < topo.groups.size(); ++i) {
    if (topo.groups[i].pill_center_x - topo.groups[i - 1u].pill_center_x < min_sep) {
      topo.groups[i].pill_center_x = std::min(max_pad, topo.groups[i - 1u].pill_center_x + min_sep);
    }
  }
  for (size_t i = topo.groups.size(); i >= 2u; --i) {
    const size_t cur = i - 2u;
    const size_t nxt = i - 1u;
    if (topo.groups[nxt].pill_center_x - topo.groups[cur].pill_center_x < min_sep) {
      topo.groups[cur].pill_center_x = std::max(min_pad, topo.groups[nxt].pill_center_x - min_sep);
    }
  }
  return topo;
}

// ReShade desktop minimal entry card model (UI_VERTICAL_SPEC §2.1.2).
struct EntryCardSummary {
  std::string_view title = "CaLibra 神经渲染已就绪";
  std::string_view stage_label;
  std::string_view model_label;
  std::string pass_count_label;
  std::string open_button_label;
  std::string note_text;
};

[[nodiscard]] inline EntryCardSummary BuildEntryCardSummary(const OverlayView& view, const Settings& settings,
                                                            std::string_view panel_key_name) {
  const std::string_view pk = panel_key_name.empty() ? std::string_view("F8") : panel_key_name;
  const uint32_t first_bucket = FirstPassActualBucket(view, settings);
  const std::string_view stage_lbl = (first_bucket == 0u) ? std::string_view("超分前")
      : (first_bucket == 1u) ? std::string_view("超分后")
      : SharedPresentLabelZh(view, settings);
  const PassPresetDisplay preset = ComputePassPresetDisplay(view, settings, 1u);
  const std::string_view model_lbl = (preset.shown_ui_index == 1u) ? std::string_view("轻量 FP8")
                                                                   : std::string_view("经典模型");
  const uint32_t count = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  return {
      .title = "CaLibra 神经渲染已就绪",
      .stage_label = stage_lbl,
      .model_label = model_lbl,
      .pass_count_label = std::format("{} 层", count),
      .open_button_label = std::format("打开 CaLibra 悬浮面板（{}）", pk),
      .note_text = std::format("桌面端仅保留一套独立面板，按 {} 随时呼出或钉住；VR 500×500 环境下会自动在此页签内直接展开同一套竖版界面。", pk),
  };
}

enum class ShellTopBarAction : uint8_t {
  None = 0u,
  TogglePower = 1u,
  ToggleSplit = 2u,
  SwapPanelSide = 3u,
  PinTopIsland = 4u,
  ClosePanel = 5u,
};

[[nodiscard]] inline bool ApplyShellTopBarAction(
    ShellTopBarAction action, Settings* settings, OverlayState* state, bool* out_close_combo = nullptr) noexcept {
  if (out_close_combo != nullptr) *out_close_combo = false;
  switch (action) {
    case ShellTopBarAction::None:
      return false;
    case ShellTopBarAction::TogglePower:
      if (settings == nullptr) return false;
      settings->enabled = !settings->enabled;
      if (!settings->enabled && state != nullptr) {
        CancelLookPresetNaming(state);
        state->look_preset_ui.mine_popup_open = false;
      }
      return true;
    case ShellTopBarAction::ToggleSplit:
      if (state == nullptr) return false;
      state->split_compare = !state->split_compare;
      if (!state->split_compare) state->split_dragging = false;
      return false;
    case ShellTopBarAction::SwapPanelSide:
      if (settings == nullptr) return false;
      settings->panel_side = (settings->panel_side == PANEL_SIDE_LEFT) ? PANEL_SIDE_RIGHT : PANEL_SIDE_LEFT;
      if (out_close_combo != nullptr) *out_close_combo = true;
      return true;
    case ShellTopBarAction::PinTopIsland:
      if (state == nullptr) return false;
      state->top_island_pinned = true;
      state->static_overlay_settle_frames = 8u;
      if (out_close_combo != nullptr) *out_close_combo = true;
      return false;
    case ShellTopBarAction::ClosePanel:
      // As the panel key and Esc close it. DrawHomeConsole resets the transient state once the frame is drawn.
      if (state == nullptr) return false;
      state->standalone_open = false;
      state->top_island_pinned = false;
      state->static_overlay_settle_frames = 8u;
      if (out_close_combo != nullptr) *out_close_combo = true;
      return false;
  }
  return false;
}

struct PipelineTopologyLayout {
  Rect2f card_rect{};
  float card_rounding = 0.f;
  Rect2f bay_rect{};
  float bay_rounding = 0.f;
  float inner_x = 0.f;
  float inner_w = 0.f;
  float stage_y = 0.f;
  float node_h = 0.f;
  float node_w = 0.f;
  float node_gap = 0.f;
  float node_rounding = 0.f;
  float cy = 0.f;
  Rect2f bus_rect{};
  float bus_fill_x = 0.f;
  float bus_fill_half_h = 0.f;
  float trace_y0 = 0.f;
  float trace_y1 = 0.f;
  float trace_mid_y = 0.f;
  float trace_half_w = 0.f;
  float drop_h = 0.f;
  float pill_h = 0.f;
  float pill_w = 0.f;
  float pill_rounding = 0.f;
  float beacon_halo_r = 0.f;
  float beacon_outer_r = 0.f;
  float beacon_core_r = 0.f;
  float ui_scale = 1.f;
  std::array<Rect2f, 6u> node_rects{};
  PipelineTopology topo{};
  std::vector<Rect2f> pill_rects;
};

[[nodiscard]] inline PipelineTopologyLayout ComputePipelineTopologyLayout(
    const OverlayView& view, const Settings& settings,
    Rect2f card_rect, float bay_min_x, float bay_min_y, float width, float ui_scale) {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  PipelineTopologyLayout out{};
  out.card_rect = card_rect;
  out.card_rounding = std::round(CARD_ROUNDING * s);
  out.ui_scale = s;
  width = std::round(width);
  const float pad_x = std::round(12.f * s);
  const float pad_top = std::round(13.f * s);
  const float pad_bot = std::round(12.f * s);
  out.node_h = std::round(28.f * s);
  out.drop_h = std::round(24.f * s);
  out.pill_h = std::round(26.f * s);
  const float bay_h = pad_top + out.node_h + out.drop_h + out.pill_h + pad_bot;
  out.bay_rect = {bay_min_x, bay_min_y, bay_min_x + width, bay_min_y + bay_h};
  out.bay_rounding = std::round(12.f * s);
  out.inner_x = bay_min_x + pad_x;
  out.inner_w = std::max(120.f, width - pad_x * 2.f);
  out.topo = BuildPipelineTopology(view, settings, out.inner_w / std::max(0.5f, s));
  out.stage_y = bay_min_y + pad_top;
  out.cy = out.stage_y + out.node_h * 0.5f;
  const float bus_inset = std::min(18.f * s, out.inner_w * 0.2f);
  out.bus_rect = {out.inner_x + bus_inset, out.cy - 2.5f * s,
                  out.inner_x + out.inner_w - bus_inset, out.cy + 2.5f * s};
  out.bus_fill_x = std::lerp(out.bus_rect.min_x, out.bus_rect.max_x, out.topo.bus_fill_fraction);
  out.bus_fill_half_h = 1.75f * s;
  out.node_gap = 10.f * s;
  out.node_w = (out.inner_w - 5.f * out.node_gap) / 6.f;
  out.node_rounding = std::round(8.f * s);
  for (size_t i = 0u; i < 6u; ++i) {
    const float nx = out.inner_x + static_cast<float>(i) * (out.node_w + out.node_gap);
    out.node_rects[i] = {std::round(nx), out.stage_y, std::round(nx + out.node_w), out.stage_y + out.node_h};
  }
  out.trace_y0 = out.stage_y + out.node_h;
  out.trace_y1 = out.trace_y0 + out.drop_h;
  out.trace_mid_y = out.trace_y0 + 13.f * s;
  out.trace_half_w = 0.75f * s;
  out.pill_w = std::round(out.topo.pill_width * s);
  out.pill_rounding = std::round(8.f * s);
  out.beacon_halo_r = 7.5f * s;
  out.beacon_outer_r = 5.2f * s;
  out.beacon_core_r = 2.4f * s;
  out.pill_rects.reserve(out.topo.groups.size());
  for (const auto& g : out.topo.groups) {
    const float tx = out.inner_x + g.pill_center_x * s;
    const float px0 = std::round(tx - out.pill_w * 0.5f);
    out.pill_rects.push_back({px0, out.trace_y1, px0 + out.pill_w, out.trace_y1 + out.pill_h});
  }
  return out;
}

inline void BuildFadedPipelineTopologyTriangles(
    const PipelineTopologyLayout& layout, const r24::Palette& pal, float group_alpha,
    std::vector<RoundedHole>* out_card_holes, std::vector<ColoredTri2f>* out_topo_tris,
    bool precomposite_over_card = false, r24::Rgba card_bg_top = {}, r24::Rgba card_bg_bot = {},
    float local_alpha = 1.f,
    const GlyphAtlasView& atlas = {},
    std::span<const FadedTextGroup> node_text_groups = {},
    std::span<const FadedTextGroup> pill_text_groups = {}) {
  if (out_topo_tris == nullptr || layout.bay_rect.Empty()) return;
  if (out_card_holes != nullptr) {
    out_card_holes->push_back({
        layout.bay_rect.min_x, layout.bay_rect.min_y,
        layout.bay_rect.max_x, layout.bay_rect.max_y,
        layout.bay_rounding,
    });
  }

  const float s = layout.ui_scale;
  const Rect2f bay = layout.bay_rect;
  const float bay_r = std::min(layout.bay_rounding, std::min(bay.Width(), bay.Height()) * 0.5f);
  const float hw = layout.trace_half_w;
  const float halo_r = layout.beacon_halo_r;
  const float outer_r = layout.beacon_outer_r;
  const float core_r = layout.beacon_core_r;
  const r24::Rgba halo_raw = pal.ac_hi.WithAlpha(41u);

  const auto finalize = [&](r24::Rgba raw_fg, float x, float y) noexcept -> r24::Rgba {
    if (precomposite_over_card && local_alpha < 0.999f) {
      const r24::Rgba card_xy = detail::SampleLinearGrad(layout.card_rect, card_bg_top, card_bg_bot, 142.f, 1.f, x, y);
      return PreCompositeOver(r24::ScaleAlpha(raw_fg, local_alpha), card_xy, group_alpha);
    }
    return r24::ScaleAlpha(raw_fg, group_alpha);
  };
  const auto bay_raw = [&](float x, float y) noexcept -> r24::Rgba {
    return detail::SampleLinearGrad(bay, pal.recess_top, pal.recess_bot, 142.f, 1.f, x, y);
  };
  const auto bay_col = [&](float x, float y) noexcept -> r24::Rgba {
    return finalize(bay_raw(x, y), x, y);
  };
  const auto node_raw = [&](size_t ni, float x, float y) noexcept -> r24::Rgba {
    const bool after = ni > static_cast<size_t>(layout.topo.upstream_end_node);
    return detail::SampleLinearGrad(layout.node_rects[ni], after ? pal.card_top : pal.ctrl_top,
                                    after ? pal.card_bot : pal.ctrl_bot, 142.f, 1.f, x, y);
  };
  const auto node_col = [&](size_t ni, float x, float y) noexcept -> r24::Rgba {
    return finalize(node_raw(ni, x, y), x, y);
  };
  const auto groove_raw = [&](float x, float y) noexcept -> r24::Rgba {
    return detail::SampleLinearGrad(layout.bus_rect, pal.groove_top, pal.groove_bot, 142.f, 1.f, x, y);
  };
  const auto bus_raw = [&](float x, float y) noexcept -> r24::Rgba {
    const r24::Rgba g = groove_raw(x, y);
    if (std::fabs(y - layout.cy) <= layout.bus_fill_half_h && x >= layout.bus_rect.min_x && x <= layout.bus_fill_x) {
      const float t = std::clamp((x - layout.bus_rect.min_x) /
                                     std::max(1e-4f, layout.bus_fill_x - layout.bus_rect.min_x), 0.f, 1.f);
      const r24::Rgba fill_c = r24::BlendRgba(pal.ac_lo.WithAlpha(199u), pal.ac_hi.WithAlpha(199u), t);
      return PreCompositeOver(fill_c, g, 1.f);
    }
    return g;
  };
  const auto bus_col = [&](float x, float y) noexcept -> r24::Rgba {
    return finalize(bus_raw(x, y), x, y);
  };
  const auto trace_raw = [&](float x, float y) noexcept -> r24::Rgba {
    const float t = std::clamp((y - layout.trace_y0) / std::max(1.f, layout.drop_h), 0.f, 1.f);
    const float a = std::lerp(0.90f, 0.48f, t);
    return PreCompositeOver(r24::ScaleAlpha(pal.ac_hi, a), bay_raw(x, y), 1.f);
  };
  const auto trace_col = [&](float x, float y) noexcept -> r24::Rgba {
    return finalize(trace_raw(x, y), x, y);
  };

  // Zone 1 (top pad) & Zone 5 (bottom pad), clipped to canonical bay rounded corners.
  detail::EmitRectClippedToOuterRounded({bay.min_x, bay.min_y, bay.max_x, layout.stage_y},
                                        bay, bay_r, bay_col, out_topo_tris);
  detail::EmitRectClippedToOuterRounded({bay.min_x, layout.trace_y1 + layout.pill_h, bay.max_x, bay.max_y},
                                        bay, bay_r, bay_col, out_topo_tris);

  // Collect active beacon X positions per gap (0..4).
  std::array<float, 5u> gap_beacon_x{};
  std::array<bool, 5u> gap_has_beacon{};
  for (const auto& g : layout.topo.groups) {
    const float sx = layout.inner_x + g.beacon_x * s;
    for (size_t gi = 0u; gi < 5u; ++gi) {
      if (sx >= layout.node_rects[gi].max_x - 1.f && sx <= layout.node_rects[gi + 1u].min_x + 1.f) {
        gap_beacon_x[gi] = sx;
        gap_has_beacon[gi] = true;
        break;
      }
    }
  }

  // Compute safe foreground text boxes inside each of the 6 nodes (strictly disjoint from beacon halo intrusions & corners).
  std::array<Rect2f, 6u> node_text_boxes{};
  std::array<const FadedTextGroup*, 6u> node_text_ptrs{};
  if (atlas.Valid() && !node_text_groups.empty()) {
    for (const auto& tg : node_text_groups) {
      if (tg.surface_slot < 0 || tg.surface_slot >= 6 || tg.glyphs.empty()) continue;
      const size_t ni = static_cast<size_t>(tg.surface_slot);
      const Rect2f& nr = layout.node_rects[ni];
      float safe_l = nr.min_x;
      float safe_r = nr.max_x;
      if (ni > 0u && gap_has_beacon[ni - 1u]) {
        safe_l = std::max(safe_l, std::ceil(gap_beacon_x[ni - 1u] + halo_r));
      }
      if (ni < 5u && gap_has_beacon[ni]) {
        safe_r = std::min(safe_r, std::floor(gap_beacon_x[ni] - halo_r));
      }
      const Rect2f tb = ComputeSafeTextBoxInRoundedRect(
          nr, layout.node_rounding, tg.glyphs, {safe_l, nr.min_y, safe_r, nr.max_y});
      if (!tb.Empty()) {
        node_text_boxes[ni] = tb;
        node_text_ptrs[ni] = &tg;
      }
    }
  }

  {
    const float z2_top = layout.stage_y;
    const float z2_bot = layout.trace_y0;
    const float cy = layout.cy;
    const float node_rad = std::min(layout.node_rounding,
        std::min(layout.node_rects[0].Width(), layout.node_rects[0].Height()) * 0.5f);

    std::vector<float> ys{z2_top, z2_bot};
    const auto push_y = [&](float y) {
      if (y > z2_top + 1e-4f && y < z2_bot - 1e-4f) ys.push_back(y);
    };
    const auto push_sym_y = [&](float dy) {
      if (dy < 0.f) return;
      push_y(cy - dy);
      push_y(cy + dy);
    };

    if (node_rad > 0.25f) {
      push_y(z2_top + node_rad);
      push_y(z2_bot - node_rad);
    }
    if (bay_r > 0.25f) {
      push_y(bay.min_y + bay_r);
      push_y(bay.max_y - bay_r);
    }
    push_sym_y(2.5f * s);
    push_sym_y(layout.bus_fill_half_h);

    for (size_t ni = 0u; ni < 6u; ++ni) {
      if (!node_text_boxes[ni].Empty()) {
        push_y(node_text_boxes[ni].min_y);
        push_y(node_text_boxes[ni].max_y);
      }
    }

    const auto push_circle_x_cross = [&](float sx, float r, float x_line) {
      const float dx = std::fabs(x_line - sx);
      if (dx < r) push_sym_y(std::sqrt(std::max(0.f, r * r - dx * dx)));
    };
    const auto push_two_circle_y = [&](float x1, float y1, float r1, float x2, float y2, float r2) {
      const float dx = x2 - x1;
      const float dy = y2 - y1;
      const float d = std::hypot(dx, dy);
      if (d <= 1e-4f || d >= r1 + r2 || d <= std::fabs(r1 - r2)) return;
      const float a = (r1 * r1 - r2 * r2 + d * d) / (2.f * d);
      const float h = std::sqrt(std::max(0.f, r1 * r1 - a * a));
      const float ym_i = y1 + a * dy / d;
      const float rx = -dy * (h / d);
      const float ry = dx * (h / d);
      (void)rx;
      push_y(ym_i + ry);
      push_y(ym_i - ry);
    };

    for (size_t gi = 0u; gi < 5u; ++gi) {
      if (!gap_has_beacon[gi]) continue;
      const float sx = gap_beacon_x[gi];
      push_sym_y(halo_r);
      push_sym_y(outer_r);
      push_sym_y(core_r);
      const float gx0 = layout.node_rects[gi].max_x;
      const float gx1 = layout.node_rects[gi + 1u].min_x;
      for (const float r : {halo_r, outer_r, core_r}) {
        push_circle_x_cross(sx, r, gx0);
        push_circle_x_cross(sx, r, gx1);
        push_circle_x_cross(sx, r, sx - hw);
        push_circle_x_cross(sx, r, sx + hw);
        if (layout.bus_fill_x > sx - r && layout.bus_fill_x < sx + r) {
          push_circle_x_cross(sx, r, layout.bus_fill_x);
        }
        if (node_rad > 0.25f) {
          // Exact crossings with adjacent nodes' top/bottom rounded corner circles.
          const Rect2f& nL = layout.node_rects[gi];
          const Rect2f& nR = layout.node_rects[gi + 1u];
          push_two_circle_y(sx, cy, r, nL.max_x - node_rad, z2_top + node_rad, node_rad);
          push_two_circle_y(sx, cy, r, nL.max_x - node_rad, z2_bot - node_rad, node_rad);
          push_two_circle_y(sx, cy, r, nR.min_x + node_rad, z2_top + node_rad, node_rad);
          push_two_circle_y(sx, cy, r, nR.min_x + node_rad, z2_bot - node_rad, node_rad);
        }
      }
    }

    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end(), [](float a, float b) { return std::fabs(a - b) < 1e-4f; }), ys.end());

    const auto node_x_span = [&](size_t ni, float y) noexcept -> std::pair<float, float> {
      const Rect2f& nr = layout.node_rects[ni];
      if (node_rad <= 0.25f) return {nr.min_x, nr.max_x};
      if (y < z2_top + node_rad) {
        const float dy = (z2_top + node_rad) - y;
        const float dx = std::sqrt(std::max(0.f, node_rad * node_rad - dy * dy));
        return {nr.min_x + node_rad - dx, nr.max_x - node_rad + dx};
      }
      if (y > z2_bot - node_rad) {
        const float dy = y - (z2_bot - node_rad);
        const float dx = std::sqrt(std::max(0.f, node_rad * node_rad - dy * dy));
        return {nr.min_x + node_rad - dx, nr.max_x - node_rad + dx};
      }
      return {nr.min_x, nr.max_x};
    };

    const auto circ_dx = [&](float r, float y) noexcept -> float {
      const float dy = y - cy;
      const float sq = r * r - dy * dy;
      return sq > 0.f ? std::sqrt(sq) : -1.f;
    };

    struct CurvePt { float xa, xm, xb; };

    auto emit_slab_rec = [&](auto&& self, float ya, float yb, int depth) -> void {
      if (yb <= ya + 1e-5f) return;
      const float ym = (ya + yb) * 0.5f;
      const auto [bayLa, bayRa] = detail::OuterCanonicalXSpanAtY(bay, bay_r, ya);
      const auto [bayLm, bayRm] = detail::OuterCanonicalXSpanAtY(bay, bay_r, ym);
      const auto [bayLb, bayRb] = detail::OuterCanonicalXSpanAtY(bay, bay_r, yb);

      std::vector<CurvePt> pts;
      pts.reserve(48u);
      const auto add_clamped = [&](float xa, float xm, float xb) {
        pts.push_back({std::clamp(xa, bayLa, bayRa), std::clamp(xm, bayLm, bayRm), std::clamp(xb, bayLb, bayRb)});
      };
      pts.push_back({bayLa, bayLm, bayLb});
      pts.push_back({bayRa, bayRm, bayRb});

      for (size_t ni = 0u; ni < 6u; ++ni) {
        const auto [nLa, nRa] = node_x_span(ni, ya);
        const auto [nLm, nRm] = node_x_span(ni, ym);
        const auto [nLb, nRb] = node_x_span(ni, yb);
        add_clamped(nLa, nLm, nLb);
        add_clamped(nRa, nRm, nRb);
        const Rect2f& tb = node_text_boxes[ni];
        if (!tb.Empty() && ym > tb.min_y && ym < tb.max_y) {
          add_clamped(tb.min_x, tb.min_x, tb.min_x);
          add_clamped(tb.max_x, tb.max_x, tb.max_x);
        }
      }

      if (std::fabs(ym - cy) <= 2.5f * s) {
        add_clamped(layout.bus_rect.min_x, layout.bus_rect.min_x, layout.bus_rect.min_x);
        add_clamped(layout.bus_rect.max_x, layout.bus_rect.max_x, layout.bus_rect.max_x);
      }
      if (std::fabs(ym - cy) <= layout.bus_fill_half_h &&
          layout.bus_fill_x > bayLm && layout.bus_fill_x < bayRm) {
        add_clamped(layout.bus_fill_x, layout.bus_fill_x, layout.bus_fill_x);
      }

      for (size_t gi = 0u; gi < 5u; ++gi) {
        if (!gap_has_beacon[gi]) continue;
        const float sx = gap_beacon_x[gi];
        for (const float r : {halo_r, outer_r, core_r}) {
          if (circ_dx(r, ym) > 0.f) {
            const float da = std::max(0.f, circ_dx(r, ya));
            const float dm = std::max(0.f, circ_dx(r, ym));
            const float db = std::max(0.f, circ_dx(r, yb));
            add_clamped(sx - da, sx - dm, sx - db);
            add_clamped(sx + da, sx + dm, sx + db);
          }
        }
        if (ym > cy && std::fabs(ym - cy) > 2.5f * s) {
          add_clamped(sx - hw, sx - hw, sx - hw);
          add_clamped(sx + hw, sx + hw, sx + hw);
        }
      }

      std::sort(pts.begin(), pts.end(), [](const CurvePt& a, const CurvePt& b) {
        if (std::fabs(a.xm - b.xm) > 1e-5f) return a.xm < b.xm;
        return (a.xa + a.xb) < (b.xa + b.xb);
      });

      // Detect any curve inversion inside [ya, yb] and split cleanly at exact crossing Y.
      if (depth < 6) {
        for (size_t k = 0u; k + 1u < pts.size(); ++k) {
          const float da = pts[k].xa - pts[k + 1u].xa;
          const float db = pts[k].xb - pts[k + 1u].xb;
          if ((da > 1e-4f && db < -1e-4f) || (da < -1e-4f && db > 1e-4f)) {
            const float t = std::clamp(da / (da - db), 0.1f, 0.9f);
            const float yc = ya + (yb - ya) * t;
            self(self, ya, yc, depth + 1);
            self(self, yc, yb, depth + 1);
            return;
          }
        }
      }

      // Enforce monotonic non-crossing endpoints at top and bottom of slab.
      for (size_t k = 1u; k < pts.size(); ++k) {
        if (pts[k].xa < pts[k - 1u].xa) pts[k].xa = pts[k - 1u].xa;
        if (pts[k].xb < pts[k - 1u].xb) pts[k].xb = pts[k - 1u].xb;
      }

      for (size_t k = 0u; k + 1u < pts.size(); ++k) {
        const CurvePt& L = pts[k];
        const CurvePt& R = pts[k + 1u];
        if (R.xa - L.xa <= 1e-5f && R.xb - L.xb <= 1e-5f) continue;
        const float xm = (L.xm + R.xm) * 0.5f;

        // Determine if (xm, ym) lies inside any beacon circle.
        int hit_beacon_gi = -1;
        float hit_dist = 1e9f;
        for (size_t gi = 0u; gi < 5u; ++gi) {
          if (!gap_has_beacon[gi]) continue;
          const float d = std::hypot(xm - gap_beacon_x[gi], ym - cy);
          if (d < halo_r && d < hit_dist) {
            hit_dist = d;
            hit_beacon_gi = static_cast<int>(gi);
          }
        }

        // Determine if (xm, ym) lies inside any rounded node.
        int hit_node = -1;
        for (size_t ni = 0u; ni < 6u; ++ni) {
          const auto [nLm, nRm] = node_x_span(ni, ym);
          if (xm > nLm && xm < nRm) {
            hit_node = static_cast<int>(ni);
            break;
          }
        }

        if (hit_beacon_gi >= 0) {
          const size_t gi = static_cast<size_t>(hit_beacon_gi);
          const float sx = gap_beacon_x[gi];
          const Rect2f beacon_box{sx - outer_r, cy - outer_r, sx + outer_r, cy + outer_r};
          const auto b_col = [&](float x, float y) noexcept -> r24::Rgba {
            if (hit_dist < core_r) {
              return finalize(pal.ac_hot, x, y);
            }
            if (hit_dist < outer_r) {
              return finalize(detail::SampleLinearGrad(beacon_box, pal.recess_top, pal.recess_bot, 142.f, 1.f, x, y), x, y);
            }
            r24::Rgba under{};
            if (hit_node >= 0) under = node_raw(static_cast<size_t>(hit_node), x, y);
            else if (std::fabs(ym - cy) <= 2.5f * s && xm >= layout.bus_rect.min_x && xm <= layout.bus_rect.max_x) under = bus_raw(x, y);
            else if (ym > cy && std::fabs(xm - sx) <= hw) under = trace_raw(x, y);
            else under = bay_raw(x, y);
            return finalize(PreCompositeOver(halo_raw, under, 1.f), x, y);
          };
          detail::PushTrapezoid(out_topo_tris, L.xa, R.xa, ya, L.xb, R.xb, yb, b_col);
          continue;
        }

        if (hit_node >= 0) {
          const size_t ni = static_cast<size_t>(hit_node);
          const Rect2f& tb = node_text_boxes[ni];
          if (!tb.Empty() && ym > tb.min_y && ym < tb.max_y && xm > tb.min_x && xm < tb.max_x) {
            // Covered exactly by EmitPreCompositedTextBox(tb, ...) below!
            continue;
          }
          const auto n_col = [&](float x, float y) noexcept -> r24::Rgba {
            return node_col(ni, x, y);
          };
          detail::PushTrapezoid(out_topo_tris, L.xa, R.xa, ya, L.xb, R.xb, yb, n_col);
          continue;
        }

        if (std::fabs(ym - cy) <= 2.5f * s && xm >= layout.bus_rect.min_x && xm <= layout.bus_rect.max_x) {
          detail::PushTrapezoid(out_topo_tris, L.xa, R.xa, ya, L.xb, R.xb, yb, bus_col);
          continue;
        }

        bool on_trace = false;
        if (ym > cy) {
          for (size_t gi = 0u; gi < 5u; ++gi) {
            if (gap_has_beacon[gi] && std::fabs(xm - gap_beacon_x[gi]) <= hw) {
              on_trace = true;
              break;
            }
          }
        }
        if (on_trace) {
          detail::PushTrapezoid(out_topo_tris, L.xa, R.xa, ya, L.xb, R.xb, yb, trace_col);
        } else {
          detail::PushTrapezoid(out_topo_tris, L.xa, R.xa, ya, L.xb, R.xb, yb, bay_col);
        }
      }
    };

    for (size_t yi = 0u; yi + 1u < ys.size(); ++yi) {
      const float y_start = ys[yi];
      const float y_end = ys[yi + 1u];
      const float ym_seg = (y_start + y_end) * 0.5f;
      const bool in_node_corner = (node_rad > 0.25f) && (ym_seg < z2_top + node_rad || ym_seg > z2_bot - node_rad);
      bool in_beacon = false;
      for (size_t gi = 0u; gi < 5u; ++gi) {
        if (gap_has_beacon[gi] && std::fabs(ym_seg - cy) < halo_r) {
          in_beacon = true;
          break;
        }
      }
      const int sub_steps = (in_node_corner || in_beacon)
          ? std::max(4, static_cast<int>(std::ceil((y_end - y_start) / std::max(0.5f, 0.7f * s))))
          : 1;
      for (int st = 0; st < sub_steps; ++st) {
        const float ya = std::lerp(y_start, y_end, static_cast<float>(st) / static_cast<float>(sub_steps));
        const float yb = std::lerp(y_start, y_end, static_cast<float>(st + 1) / static_cast<float>(sub_steps));
        emit_slab_rec(emit_slab_rec, ya, yb, 0);
      }
    }

    // Emit zero-overlap pre-composited node foreground text boxes.
    for (size_t ni = 0u; ni < 6u; ++ni) {
      if (node_text_ptrs[ni] == nullptr || node_text_boxes[ni].Empty()) continue;
      const auto n_raw = [&](float x, float y) noexcept -> r24::Rgba {
        return node_raw(ni, x, y);
      };
      EmitPreCompositedTextBox(node_text_boxes[ni], atlas, node_text_ptrs[ni]->glyphs, n_raw, finalize, out_topo_tris);
    }
  }

  // Zone 3 (drop trace region) [trace_y0, trace_y1]: analytical inverse of quadratic bezier bends + bay partition.
  {
    std::vector<float> z3_ys{layout.trace_y0, layout.trace_y1};
    struct TraceSpec {
      float sx = 0.f;
      float tx = 0.f;
      float bend_r = 0.f;
      float dir = 1.f;
      bool has_bend = false;
    };
    std::vector<TraceSpec> traces;
    traces.reserve(layout.topo.groups.size());
    for (const auto& g : layout.topo.groups) {
      const float sx = layout.inner_x + g.beacon_x * s;
      const float tx = layout.inner_x + g.pill_center_x * s;
      const float dx = tx - sx;
      const float br = std::min(5.f * s, std::fabs(dx) * 0.45f);
      const bool has_bend = std::fabs(dx) >= 1.f;
      traces.push_back({sx, tx, br, dx >= 0.f ? 1.f : -1.f, has_bend});
      if (has_bend) {
        for (const float yv : {layout.trace_mid_y - br, layout.trace_mid_y - hw,
                               layout.trace_mid_y + hw, layout.trace_mid_y + br}) {
          if (yv > layout.trace_y0 + 1e-4f && yv < layout.trace_y1 - 1e-4f) z3_ys.push_back(yv);
        }
      }
    }
    std::sort(z3_ys.begin(), z3_ys.end());
    z3_ys.erase(std::unique(z3_ys.begin(), z3_ys.end(), [](float a, float b) { return std::fabs(a - b) < 1e-3f; }), z3_ys.end());

    const auto trace_span_at = [&](const TraceSpec& tr, float y, float ym) noexcept -> std::pair<float, float> {
      if (!tr.has_bend) return {tr.sx - hw, tr.sx + hw};
      const float my = layout.trace_mid_y;
      if (ym <= my - tr.bend_r) return {tr.sx - hw, tr.sx + hw};
      if (ym >= my + tr.bend_r) return {tr.tx - hw, tr.tx + hw};
      if (ym >= my - hw && ym <= my + hw) {
        if (tr.bend_r > hw + 1e-3f) {
          const float uh = 1.f - std::sqrt(std::clamp(hw / tr.bend_r, 0.f, 1.f));
          const float x1 = tr.sx + tr.dir * tr.bend_r * uh * uh;
          const float x2 = tr.tx - tr.dir * tr.bend_r * uh * uh;
          return {std::min(x1, x2) - hw, std::max(x1, x2) + hw};
        }
        return {std::min(tr.sx, tr.tx) - hw, std::max(tr.sx, tr.tx) + hw};
      }
      if (ym < my - hw) {
        const float u = 1.f - std::sqrt(std::clamp((my - y) / std::max(1e-4f, tr.bend_r), 0.f, 1.f));
        const float cx = tr.sx + tr.dir * tr.bend_r * u * u;
        return {cx - hw, cx + hw};
      }
      const float u = std::sqrt(std::clamp((y - my) / std::max(1e-4f, tr.bend_r), 0.f, 1.f));
      const float cx = tr.tx - tr.dir * tr.bend_r * (1.f - u) * (1.f - u);
      return {cx - hw, cx + hw};
    };

    for (size_t yi = 0u; yi + 1u < z3_ys.size(); ++yi) {
      const float y0 = z3_ys[yi], y1 = z3_ys[yi + 1u];
      const float ym_seg = (y0 + y1) * 0.5f;
      bool in_bend = false;
      for (const auto& tr : traces) {
        if (tr.has_bend && ym_seg > layout.trace_mid_y - tr.bend_r && ym_seg < layout.trace_mid_y + tr.bend_r &&
            std::fabs(ym_seg - layout.trace_mid_y) > hw) {
          in_bend = true;
          break;
        }
      }
      const int steps = in_bend ? 6 : 1;
      for (int st = 0; st < steps; ++st) {
        const float ya = std::lerp(y0, y1, static_cast<float>(st) / static_cast<float>(steps));
        const float yb = std::lerp(y0, y1, static_cast<float>(st + 1) / static_cast<float>(steps));
        const float ym = (ya + yb) * 0.5f;
        struct Span { float a0, a1, b0, b1; };
        std::vector<Span> spans;
        spans.reserve(traces.size());
        for (const auto& tr : traces) {
          const auto [a0, a1] = trace_span_at(tr, ya, ym);
          const auto [b0, b1] = trace_span_at(tr, yb, ym);
          spans.push_back({std::clamp(a0, bay.min_x, bay.max_x), std::clamp(a1, bay.min_x, bay.max_x),
                           std::clamp(b0, bay.min_x, bay.max_x), std::clamp(b1, bay.min_x, bay.max_x)});
        }
        std::sort(spans.begin(), spans.end(), [](const Span& u, const Span& v) { return (u.a0 + u.b0) < (v.a0 + v.b0); });
        float cur_a = bay.min_x, cur_b = bay.min_x;
        for (const auto& sp : spans) {
          const float s_a0 = std::max(cur_a, sp.a0);
          const float s_b0 = std::max(cur_b, sp.b0);
          const float s_a1 = std::max(s_a0, sp.a1);
          const float s_b1 = std::max(s_b0, sp.b1);
          if (s_a0 > cur_a + 1e-4f || s_b0 > cur_b + 1e-4f) {
            detail::PushTrapezoid(out_topo_tris, cur_a, s_a0, ya, cur_b, s_b0, yb, bay_col);
          }
          if (s_a1 > s_a0 + 1e-4f || s_b1 > s_b0 + 1e-4f) {
            detail::PushTrapezoid(out_topo_tris, s_a0, s_a1, ya, s_b0, s_b1, yb, trace_col);
          }
          cur_a = s_a1;
          cur_b = s_b1;
        }
        if (bay.max_x > cur_a + 1e-4f || bay.max_x > cur_b + 1e-4f) {
          detail::PushTrapezoid(out_topo_tris, cur_a, bay.max_x, ya, cur_b, bay.max_x, yb, bay_col);
        }
      }
    }
  }

  // Zone 4 (pass group pill row) [trace_y1, trace_y1 + pill_h]: bay minus pills + canonical pill crescents + pills minus text boxes + pre-composited pill text.
  {
    const Rect2f z4{bay.min_x, layout.trace_y1, bay.max_x, layout.trace_y1 + layout.pill_h};
    std::vector<Rect2f> pill_bboxes;
    pill_bboxes.reserve(layout.pill_rects.size());
    for (const auto& pr : layout.pill_rects) {
      const Rect2f clipped = IntersectRect(pr, z4);
      if (!clipped.Empty()) pill_bboxes.push_back(clipped);
    }
    std::vector<Rect2f> z4_strips;
    SubtractRects(z4, pill_bboxes, &z4_strips);
    for (const auto& st : z4_strips) {
      detail::EmitRectClippedToOuterRounded(st, bay, bay_r, bay_col, out_topo_tris);
    }
    const auto prep_pill = [&](r24::Rgba c, bool use_bot) noexcept -> r24::Rgba {
      return ResolveFadedControlColor(c, precomposite_over_card, use_bot ? card_bg_bot : card_bg_top, local_alpha);
    };
    for (size_t gi = 0u; gi < layout.pill_rects.size(); ++gi) {
      const Rect2f& pr = layout.pill_rects[gi];
      const float pr_r = std::min(layout.pill_rounding, std::min(pr.Width(), pr.Height()) * 0.5f);
      if (pr_r > 0.25f) {
        detail::EmitCornerCrescent({pr.min_x, pr.min_y, pr.min_x + pr_r, pr.min_y + pr_r},
                                   pr.min_x + pr_r, pr.min_y + pr_r, pr_r, true, true, bay, bay_r, bay_col, out_topo_tris);
        detail::EmitCornerCrescent({pr.min_x, pr.max_y - pr_r, pr.min_x + pr_r, pr.max_y},
                                   pr.min_x + pr_r, pr.max_y - pr_r, pr_r, true, false, bay, bay_r, bay_col, out_topo_tris);
        detail::EmitCornerCrescent({pr.max_x - pr_r, pr.min_y, pr.max_x, pr.min_y + pr_r},
                                   pr.max_x - pr_r, pr.min_y + pr_r, pr_r, false, true, bay, bay_r, bay_col, out_topo_tris);
        detail::EmitCornerCrescent({pr.max_x - pr_r, pr.max_y - pr_r, pr.max_x, pr.max_y},
                                   pr.max_x - pr_r, pr.max_y - pr_r, pr_r, false, false, bay, bay_r, bay_col, out_topo_tris);
      }
      const FadedTextGroup* pill_tg = nullptr;
      Rect2f pill_tb{};
      std::vector<RoundedHole> pill_holes;
      if (atlas.Valid() && !pill_text_groups.empty()) {
        for (const auto& tg : pill_text_groups) {
          if (tg.surface_slot == static_cast<int>(gi) && !tg.glyphs.empty()) {
            pill_tb = ComputeSafeTextBoxInRoundedRect(pr, pr_r, tg.glyphs);
            if (!pill_tb.Empty()) {
              pill_tg = &tg;
              pill_holes.push_back({pill_tb.min_x, pill_tb.min_y, pill_tb.max_x, pill_tb.max_y, 0.f});
            }
            break;
          }
        }
      }
      BuildRoundedRectMinusHoles(pr, pr_r, prep_pill(pal.ctrl_top, false), prep_pill(pal.ctrl_bot, true),
                                 142.f, group_alpha, pill_holes, out_topo_tris);
      if (pill_tg != nullptr && !pill_tb.Empty()) {
        const auto pill_raw = [&](float x, float y) noexcept -> r24::Rgba {
          return detail::SampleLinearGrad(pr, pal.ctrl_top, pal.ctrl_bot, 142.f, 1.f, x, y);
        };
        EmitPreCompositedTextBox(pill_tb, atlas, pill_tg->glyphs, pill_raw, finalize, out_topo_tris);
      }
    }
  }
}

[[nodiscard]] inline FadedCardAssembly AssemblePipelineTopologyCard(
    const PipelineTopologyLayout& layout, const r24::Palette& pal,
    const VerticalOpacityState& opacity, bool is_focus_card, bool enabled,
    const GlyphAtlasView& atlas = {},
    std::span<const FadedTextGroup> node_text_groups = {},
    std::span<const FadedTextGroup> pill_text_groups = {}) {
  FadedCardAssembly out{};
  out.plan = ResolveCardFadePlan(opacity, is_focus_card, enabled, pal);
  BuildFadedPipelineTopologyTriangles(
      layout, pal, out.plan.effective_child_alpha,
      out.plan.card_is_faded_group ? &out.card_holes : nullptr, &out.child_tris,
      out.plan.precomposite_over_card, out.plan.card_bg_top, out.plan.card_bg_bot,
      out.plan.child_local_alpha, atlas, node_text_groups, pill_text_groups);
  BuildTrayCardTriangles(layout.card_rect, layout.card_rounding,
                         out.plan.card_bg_top, out.plan.card_bg_bot,
                         out.plan.card_group_alpha, out.card_holes, &out.card_tris);
  return out;
}

inline void AssemblePipelineTopologyCardTriangles(
    const PipelineTopologyLayout& layout, const r24::Palette& pal,
    const VerticalOpacityState& opacity, bool is_focus_card, bool enabled,
    std::vector<ColoredTri2f>* out_tris,
    const GlyphAtlasView& atlas = {},
    std::span<const FadedTextGroup> node_text_groups = {},
    std::span<const FadedTextGroup> pill_text_groups = {}) {
  if (out_tris == nullptr) return;
  const FadedCardAssembly assembled = AssemblePipelineTopologyCard(
      layout, pal, opacity, is_focus_card, enabled, atlas, node_text_groups, pill_text_groups);
  out_tris->insert(out_tris->end(), assembled.card_tris.begin(), assembled.card_tris.end());
  out_tris->insert(out_tris->end(), assembled.child_tris.begin(), assembled.child_tris.end());
}

struct FloatSliderRowOutcome {
  bool changed = false;
  bool active_hold = false;
};

[[nodiscard]] inline FloatSliderRowOutcome ApplyFloatSliderRowOutcome(
    bool widget_changed, bool active_hold, bool disabled, float ui_val, float scale,
    uint32_t row_id, uint32_t card_id, float* storage, OverlayState* state) noexcept {
  if (active_hold && state != nullptr) {
    state->drag_focus_row_id = row_id;
    state->drag_focus_card_id = card_id;
  }
  bool changed = false;
  if (widget_changed && !disabled && storage != nullptr) {
    const float next = ui_val / scale;
    if (next != *storage) {
      *storage = next;
      changed = true;
    }
  }
  return {.changed = changed, .active_hold = active_hold};
}

struct HeroFaderRowFrameResult {
  bool changed = false;
  bool active_hold = false;
  float storage_value = 0.f;
};

[[nodiscard]] inline bool ApplyHeroFadersFrameResult(
    uint32_t pass_idx, bool read_only,
    const std::array<HeroFaderRowFrameResult, HERO_FADER_ROW_SPECS.size()>& rows,
    Settings* settings, OverlayState* state) noexcept {
  if (settings == nullptr || state == nullptr) return false;
  const bool is_p1 = (pass_idx == 1u);
  const bool follow_p1 = (!is_p1 && settings->passes[pass_idx - 2u].follow_pass1);
  const bool slider_dis = read_only || follow_p1;
  const bool auto_mask_on = (is_p1 || follow_p1) ? settings->auto_mask : settings->passes[pass_idx - 2u].auto_mask;
  const bool skin_dis = slider_dis || !auto_mask_on;

  bool changed = false;
  if (!slider_dis) {
    if (is_p1) {
      if (rows[0].changed) { settings->intensity = rows[0].storage_value; changed = true; }
      if (rows[1].changed) { settings->local_structure = rows[1].storage_value; changed = true; }
      if (rows[2].changed) { settings->local_tone = rows[2].storage_value; changed = true; }
      if (rows[3].changed && !skin_dis) { settings->skin_structure = rows[3].storage_value; changed = true; }
    } else {
      PassSettings& dst = settings->passes[pass_idx - 2u];
      if (rows[0].changed) { dst.intensity = rows[0].storage_value; changed = true; }
      if (rows[1].changed) { dst.local_structure = rows[1].storage_value; changed = true; }
      if (rows[2].changed) { dst.local_tone = rows[2].storage_value; changed = true; }
      if (rows[3].changed && !skin_dis) { dst.skin_structure = rows[3].storage_value; changed = true; }
    }
  }

  if (is_p1) {
    state->drag.local_structure = rows[1].active_hold;
    state->drag.local_tone = rows[2].active_hold;
    state->drag.skin_structure = rows[3].active_hold;
  } else {
    state->drag.pass_slider |= (rows[1].active_hold || rows[2].active_hold || rows[3].active_hold);
  }
  return changed;
}

namespace detail {
[[nodiscard]] inline uint32_t StageSlotToBucket(size_t slot) noexcept {
  return slot <= 1u ? static_cast<uint32_t>(slot) : 2u;
}

[[nodiscard]] inline bool StageRunActive(const OverlayView::StageRun& run, uint32_t active_passes) noexcept {
  if (run.first >= active_passes) return false;
  if (run.count > 0u) return true;
  return run.planned > 0u && run.skip != nr::SkipReasonText(nr::SkipReason::BUDGET);
}

[[nodiscard]] inline std::optional<uint32_t> LastActiveStageGroupBucket(
    const OverlayView& view, const Settings& settings) noexcept {
  const uint32_t active_passes = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  std::optional<uint32_t> from_runs;
  for (size_t slot = 0u; slot < view.stage_runs.size(); ++slot) {
    if (StageRunActive(view.stage_runs[slot], active_passes)) {
      from_runs = StageSlotToBucket(slot);
    }
  }
  if (from_runs.has_value()) return from_runs;

  const bool has_setup_state =
      view.vulkan_nr_running.has_value() || view.dlss_explicit || !view.live.stage.empty() ||
      view.setup.stage != SourcePick::PRESENT || view.setup.split_capable || view.setup.chain_split;
  if (!has_setup_state) return std::nullopt;

  uint32_t max_bucket = FirstPassActualBucket(view, settings);
  for (uint32_t p = 2u; p <= active_passes; ++p) {
    max_bucket = std::max(max_bucket, ComputePassStageDisplay(view, settings, p).shown_bucket);
  }
  return max_bucket;
}

[[nodiscard]] inline std::optional<uint32_t> PassActualBucketFromRuns(
    const OverlayView& view, uint32_t pass_one_based, uint32_t active_passes) noexcept {
  const uint32_t zero_idx = pass_one_based > 0u ? (pass_one_based - 1u) : 0u;
  for (size_t slot = 0u; slot < view.stage_runs.size(); ++slot) {
    const auto& run = view.stage_runs[slot];
    if (!StageRunActive(run, active_passes)) continue;
    const uint32_t span = std::max(run.count, run.planned);
    if (zero_idx >= run.first && zero_idx - run.first < span) {
      return StageSlotToBucket(slot);
    }
  }
  return std::nullopt;
}

}  // namespace detail

struct ClarityDisplay {
  bool disabled = false;
  std::string_view disable_reason;
};

[[nodiscard]] inline ClarityDisplay ComputeClarityDisplay(
    const OverlayView& view, const Settings& settings, bool read_only = false) noexcept {
  if (read_only) {
    return {.disabled = true, .disable_reason = "对比原厂默认模式下为只读预览"};
  }
  const std::optional<uint32_t> last_bucket = detail::LastActiveStageGroupBucket(view, settings);
  const bool native_route = (view.vulkan_nr_running == VulkanNrMode::NATIVE);
  const bool is_vulkan = view.dlss_explicit || view.vulkan_nr_running.has_value();
  const bool native_dlss_only = is_vulkan && last_bucket.has_value() && (*last_bucket < 2u);
  if (native_route || native_dlss_only) {
    return {.disabled = true, .disable_reason = copy::CLARITY_VULKAN_UNSUPPORTED_TIP};
  }
  if (last_bucket.has_value() && *last_bucket == 0u) {
    return {.disabled = true, .disable_reason = copy::CLARITY_PRE_SR_UNSUPPORTED_TIP};
  }
  return {};
}

inline constexpr std::array<uint32_t, 3> LATER_LAYER_TIERS_IN_UI_ORDER{0u, 2u, 1u};

struct LaterLayerTierDisplay {
  int shown_ui_index = -1;
  bool disabled = false;
  bool is_modified = false;
  bool reset_allowed = false;
  std::string_view disable_reason;
};

[[nodiscard]] inline LaterLayerTierDisplay ComputeLaterLayerTierDisplay(
    const OverlayView& view, const Settings& settings, uint32_t pass_idx, bool read_only = false) noexcept {
  LaterLayerTierDisplay out{};
  const auto& tiers = LATER_LAYER_TIERS_IN_UI_ORDER;
  if (const auto it = std::find(tiers.begin(), tiers.end(), settings.later_layer_tier); it != tiers.end()) {
    out.shown_ui_index = static_cast<int>(it - tiers.begin());
  }
  out.is_modified = (settings.later_layer_tier != DefaultSettings().later_layer_tier);

  if (read_only) {
    out.disabled = true;
    out.disable_reason = "对比原厂默认模式下为只读预览";
    out.reset_allowed = false;
    return out;
  }

  const uint32_t active_passes = std::clamp(settings.pass_count, 1u, MAX_PASSES);
  const uint32_t p = std::clamp(pass_idx, 2u, MAX_PASSES);
  const uint32_t p1_bucket =
      detail::PassActualBucketFromRuns(view, 1u, active_passes).value_or(FirstPassActualBucket(view, settings));
  const uint32_t pass_bucket =
      detail::PassActualBucketFromRuns(view, p, active_passes)
          .value_or(ComputePassStageDisplay(view, settings, p).shown_bucket);

  const bool native_route = (view.vulkan_nr_running == VulkanNrMode::NATIVE);
  const bool is_vulkan = view.dlss_explicit || view.vulkan_nr_running.has_value();
  const bool native_first_group = is_vulkan && (p1_bucket < 2u);
  if (native_route || native_first_group) {
    out.disabled = true;
    out.disable_reason = copy::LATER_LAYER_TIER_VULKAN_TIP;
  } else if (MotionPickOf(settings) == MotionPick::OFF) {
    out.disabled = true;
    out.disable_reason = copy::LATER_LAYER_TIER_NO_MOTION_TIP;
  } else if (pass_bucket != p1_bucket) {
    out.disabled = true;
    out.disable_reason = copy::LATER_LAYER_TIER_DIFF_STAGE_TIP;
  }

  out.reset_allowed = !out.disabled && out.is_modified;
  return out;
}

[[nodiscard]] inline bool ApplyLaterLayerTierClick(
    const LaterLayerTierDisplay& disp, uint32_t clicked_ui_index, uint32_t* stored_tier) noexcept {
  if (disp.disabled || stored_tier == nullptr || clicked_ui_index >= LATER_LAYER_TIERS_IN_UI_ORDER.size()) return false;
  const uint32_t tier = LATER_LAYER_TIERS_IN_UI_ORDER[clicked_ui_index];
  if (*stored_tier == tier) return false;
  *stored_tier = tier;
  return true;
}

[[nodiscard]] inline bool ApplyLaterLayerTierReset(
    const LaterLayerTierDisplay& disp, uint32_t* stored_tier) noexcept {
  if (!disp.reset_allowed || stored_tier == nullptr) return false;
  if (*stored_tier == 0u) return false;
  *stored_tier = 0u;
  return true;
}

struct VerticalShellDrawSignals {
  bool top_bar_changed = false;
  bool header_changed = false;
  bool body_changed = false;
  bool modal_changed = false;
  bool any_continuous_drag = false;
  bool any_modal_open = false;
  bool combo_open = false;
  bool alert_expanded = false;
  bool inline_edit_active = false;
  bool page_text_active = false;
  bool want_text_input = false;
};

[[nodiscard]] inline bool FinalizeVerticalShellFrame(
    const VerticalShellDrawSignals& sig, OverlayState* state,
    ActiveWidgetInteractionState* widget_state = nullptr,
    const FrameFocusContext* cleanup_in = nullptr) noexcept {
  bool drag_active = sig.any_continuous_drag;
  if (widget_state != nullptr && cleanup_in != nullptr) {
    (void)PruneOffscreenOrUnfocusedInteractions(widget_state, *cleanup_in);
    drag_active = drag_active && (widget_state->active_silk_drag_id != 0u) &&
                  cleanup_in->panel_open && !cleanup_in->pinned && cleanup_in->window_focused &&
                  cleanup_in->left_mouse_down && cleanup_in->any_item_active && !cleanup_in->popup_or_modal_open;
  }
  if (state != nullptr) {
    state->continuous_drag_active = drag_active;
    if (!state->continuous_drag_active) {
      state->drag_focus_row_id = 0u;
      state->drag_focus_card_id = 0u;
    }
    state->popup_or_modal_open =
        sig.combo_open || sig.any_modal_open || sig.alert_expanded ||
        sig.inline_edit_active || sig.page_text_active || sig.want_text_input;
  }
  return sig.top_bar_changed || sig.header_changed || sig.body_changed || sig.modal_changed;
}

[[nodiscard]] inline bool StepPinnedCapsuleDrawFrame(
    const Settings& settings, OverlayState* state, float display_w, float display_h) noexcept {
  if (state == nullptr) return false;
  state->page_text_input_active = false;
  state->modal_was_open = false;
  state->enable_warning_key = {};
  state->confirm_present_stage = false;
  state->confirm_restore = false;
  state->drag = {};
  state->drag_focus_row_id = 0u;
  state->drag_focus_card_id = 0u;
  state->continuous_drag_active = false;
  state->popup_or_modal_open = false;
  CancelLookPresetNaming(state);
  state->look_preset_ui.mine_popup_open = false;
  state->look_preset_ui.mine_popup_just_opened = false;
  const uint64_t pinned_sig = r24::ComputePinnedOverlaySig(
      settings.enabled, settings.ui_palette, settings.top_island_pos, state->pinned_fps.initialized,
      state->pinned_fps.displayed_fps, state->split_compare, state->split_ratio, display_w, display_h);
  UpdateStaticOverlaySettle(state, pinned_sig);
  return false;
}

struct DesktopEntryCardActionInput {
  bool alert_primary_changed = false;
  bool alert_secondary_changed = false;
  bool power_clicked = false;
  bool open_standalone_clicked = false;
};

[[nodiscard]] inline bool ApplyDesktopEntryCardActions(
    const DesktopEntryCardActionInput& in, Settings* settings, OverlayState* state) noexcept {
  bool changed = in.alert_primary_changed || in.alert_secondary_changed;
  if (in.power_clicked) {
    changed |= ApplyShellTopBarAction(ShellTopBarAction::TogglePower, settings, state);
  }
  if (in.open_standalone_clicked && state != nullptr) {
    state->switch_to_standalone = true;
  }
  return changed;
}

}  // namespace calibra::ui::vertical
