#include "ui/calibra_widgets.hpp"
#include "ui/vertical_layout.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>

namespace calibra::ui::r24 {
namespace {
struct CachedMesh {
  std::vector<ImDrawVert> vertices;
  std::vector<ImDrawIdx> indices;
};

template <typename Key, size_t Capacity>
struct MeshCache {
  std::mutex mutex;
  FixedMeshCacheProbe<Key, Capacity> slots;
  std::array<std::shared_ptr<const CachedMesh>, Capacity> meshes;
};

MeshDrawState GetMeshDrawState(const ImDrawList* dl) {
  const auto white = ImGui::GetFontTexUvWhitePixel();
  return {std::bit_cast<uint32_t>(ImGui::GetStyle().Alpha), white.x, white.y,
          static_cast<uint32_t>(dl->Flags), dl->_FringeScale, ImGui::GetFont()->OwnerAtlas};
}

std::array<float, 8> MeshLineUv(const MeshDrawState& draw, float line_width, float ring_width) {
  const auto* atlas = static_cast<const ImFontAtlas*>(draw.atlas);
  if (atlas == nullptr || !(draw.draw_flags & ImDrawListFlags_AntiAliasedLinesUseTex)) return {};
  const auto uv = [atlas](float width) {
    return atlas->TexUvLines[static_cast<int>(std::clamp(width, 1.f, static_cast<float>(IM_DRAWLIST_TEX_LINES_WIDTH_MAX)))];
  };
  const auto line = uv(line_width);
  const auto ring = uv(ring_width);
  return {line.x, line.y, line.z, line.w, ring.x, ring.y, ring.z, ring.w};
}

bool ReplayMesh(ImDrawList* dl, const CachedMesh& mesh) {
  if (mesh.indices.empty()) return true;
  const auto count = static_cast<unsigned>(mesh.vertices.size());
  constexpr auto limit = std::numeric_limits<ImDrawIdx>::max();
  if (count - 1u > limit) return false;
  if (dl->_VtxCurrentIdx > limit - (count - 1u)) {
    // Keep the builder's per-primitive rollover point. The next draw list can still replay the cached mesh.
    return false;
  }
  dl->PrimReserve(static_cast<int>(mesh.indices.size()), static_cast<int>(count));
  const auto base = dl->_VtxCurrentIdx;
  std::memcpy(dl->_VtxWritePtr, mesh.vertices.data(), count * sizeof(ImDrawVert));
  dl->_VtxWritePtr += count;
  dl->_VtxCurrentIdx += count;
  for (const ImDrawIdx index : mesh.indices) dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + index));
  return true;
}

std::shared_ptr<const CachedMesh> CaptureMesh(ImDrawList* dl, const auto& build, bool cull_transparent) {
  const int cmd_count = dl->CmdBuffer.Size;
  const int vtx_start = dl->VtxBuffer.Size;
  const int idx_start = dl->IdxBuffer.Size;
  const auto base = dl->_VtxCurrentIdx;
  const auto offset = dl->_CmdHeader.VtxOffset;
  build();
  const int vtx_count = dl->VtxBuffer.Size - vtx_start;
  const int idx_count = dl->IdxBuffer.Size - idx_start;
  if (dl->CmdBuffer.Size != cmd_count || dl->_CmdHeader.VtxOffset != offset ||
      dl->_VtxCurrentIdx != base + static_cast<unsigned>(vtx_count) || vtx_count == 0 || idx_count == 0 ||
      base + static_cast<unsigned>(vtx_count) - 1u > std::numeric_limits<ImDrawIdx>::max()) return {};

  const auto* vertices = dl->VtxBuffer.Data + vtx_start;
  const auto* indices = dl->IdxBuffer.Data + idx_start;
  if (!std::all_of(indices, indices + idx_count, [&](ImDrawIdx index) {
        return index >= base && index < base + static_cast<unsigned>(vtx_count);
      })) return {};

  auto mesh = std::make_shared<CachedMesh>();
  if (!cull_transparent) {
    mesh->vertices.assign(vertices, vertices + vtx_count);
    mesh->indices.resize(idx_count);
    std::transform(indices, indices + idx_count, mesh->indices.begin(),
                   [base](ImDrawIdx index) { return static_cast<ImDrawIdx>(index - base); });
    return mesh;
  }

  // Keep the original scissor and AA edge vertices. Retessellating here would round
  // interpolated vertex alpha again and change blending at the chassis boundary.
  assert(idx_count % 3 == 0);
  std::vector<int> remap(vtx_count, -1);
  const auto alpha = [&](unsigned i) { return static_cast<uint8_t>(vertices[i].col >> 24u); };
  for (int i = 0; i < idx_count; i += 3) {
    const std::array tri{indices[i] - base, indices[i + 1] - base, indices[i + 2] - base};
    if (!HasVisibleTriangle(alpha(tri[0]), alpha(tri[1]), alpha(tri[2]))) continue;
    for (const auto index : tri) {
      if (remap[index] < 0) {
        remap[index] = static_cast<int>(mesh->vertices.size());
        mesh->vertices.push_back(vertices[index]);
      }
      mesh->indices.push_back(static_cast<ImDrawIdx>(remap[index]));
    }
  }
  return mesh;
}

template <typename Key, size_t Capacity, typename Build>
void ReplayOrCaptureMesh(ImDrawList* dl, MeshCache<Key, Capacity>& cache, const Key& key,
                         const Build& build, bool cull_transparent = false) {
  std::shared_ptr<const CachedMesh> cached;
  {
    const std::lock_guard lock(cache.mutex);
    if (const auto slot = cache.slots.Find(key)) cached = cache.meshes[*slot];
  }
  if (cached) {
    if (!ReplayMesh(dl, *cached)) build();
    return;
  }
  auto fresh = CaptureMesh(dl, build, cull_transparent);
  if (fresh) {
    const std::lock_guard lock(cache.mutex);
    fresh.swap(cache.meshes[cache.slots.Insert(key)]);
  }
}

ChassisMeshKey MakeChassisMeshKey(const ImDrawList* dl, ImVec2 min, ImVec2 max, float radius,
                                  Rgba geo_rgb, float line_width, float ring_width) {
  const auto draw = GetMeshDrawState(dl);
  return {min.x, min.y, max.x, max.y, radius, geo_rgb.PackAbgr(), draw.style_alpha_bits,
          draw.white_uv_x, draw.white_uv_y, draw.draw_flags, draw.fringe_scale,
          MeshLineUv(draw, line_width, ring_width), draw.atlas};
}

static_assert(IM_COL32(1, 2, 3, 4) == Rgba{1, 2, 3, 4}.PackAbgr(), "ImU32 ABGR packing must match Rgba::PackAbgr");

bool ReplayTranslatedMesh(ImDrawList* dl, const CachedMesh& mesh, ImVec2 origin) {
  if (mesh.indices.empty()) return true;
  const auto count = static_cast<unsigned>(mesh.vertices.size());
  constexpr auto limit = std::numeric_limits<ImDrawIdx>::max();
  if (count - 1u > limit || dl->_VtxCurrentIdx > limit - (count - 1u)) return false;
  dl->PrimReserve(static_cast<int>(mesh.indices.size()), static_cast<int>(count));
  const auto base = dl->_VtxCurrentIdx;
  for (unsigned i = 0u; i < count; ++i) {
    ImDrawVert v = mesh.vertices[i];
    v.pos.x += origin.x;
    v.pos.y += origin.y;
    dl->_VtxWritePtr[i] = v;
  }
  dl->_VtxWritePtr += count;
  dl->_VtxCurrentIdx += count;
  for (const ImDrawIdx index : mesh.indices) dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + index));
  return true;
}

std::shared_ptr<const CachedMesh> CaptureLocalMesh(ImDrawList* dl, ImVec2 origin, const auto& build) {
  auto mesh = CaptureMesh(dl, build, true);
  if (!mesh) return {};
  auto local = std::make_shared<CachedMesh>(*mesh);
  for (ImDrawVert& v : local->vertices) {
    v.pos.x -= origin.x;
    v.pos.y -= origin.y;
  }
  return local;
}

struct VerticalBackdropMeshKey {
  float width = 0.f;
  float height = 0.f;
  float rounding = 0.f;
  uint32_t geo_rgb = 0u;
  uint32_t geo_alpha_bits = 0u;
  uint32_t ui_scale_bits = 0u;
  MeshDrawState draw{};
  std::array<float, 8> line_uv{};
  friend bool operator==(const VerticalBackdropMeshKey&, const VerticalBackdropMeshKey&) = default;
};

struct TrayFrame {
  ImGuiID key = 0u;
  float right_extra = 0.f;
  bool auto_height = false;
  bool was_scrollable = false;
  bool draw_neumo_bg = false;
  float rounding = 0.f;
  bool alert_accent = false;
  bool recessed = false;
  float bg_alpha_top = 1.f;
  float bg_alpha_bot = 1.f;
  float shadow_scale = 1.f;
  float scrollbar_alpha = 1.f;
  float sb_width = -1.f;
  float sb_right_inset = -1.f;
  float sb_inset_top = -1.f;
  float sb_inset_bot = -1.f;
  float pad_bot_extra = 0.f;
  float group_alpha = 1.f;
  float start_screen_x = 0.f;
  float start_screen_y = 0.f;
  std::vector<vertical::RoundedHole> faded_holes;
  int pushed_colors = 0;
  int pushed_vars = 0;
};

thread_local int g_style_scope_depth = 0;
thread_local float g_current_ui_scale = 1.f;
thread_local VisualStyle g_visual_style = VisualStyle::ClassicR24;
thread_local const Palette* g_current_palette = nullptr;
thread_local bool g_any_continuous_drag = false;
thread_local std::vector<TrayFrame> g_tray_stack;

void RecordFadedRoundedHoleImpl(ImVec2 min, ImVec2 max, float rounding) {
  if (g_tray_stack.empty()) return;
  auto& frame = g_tray_stack.back();
  if (!frame.auto_height || !frame.draw_neumo_bg || frame.recessed || frame.group_alpha >= 0.99f) return;
  if (max.x > min.x + 1.f && max.y > min.y + 1.f) {
    frame.faded_holes.push_back({
        .min_x = min.x, .min_y = min.y, .max_x = max.x, .max_y = max.y,
        .rounding = std::max(0.f, rounding),
    });
  }
}

void RecordFadedCircleHoleImpl(ImVec2 center, float radius) {
  if (g_tray_stack.empty()) return;
  auto& frame = g_tray_stack.back();
  if (!frame.auto_height || !frame.draw_neumo_bg || frame.recessed || frame.group_alpha >= 0.99f) return;
  if (radius > 0.5f) {
    frame.faded_holes.push_back({
        .min_x = center.x - radius, .min_y = center.y - radius,
        .max_x = center.x + radius, .max_y = center.y + radius,
        .rounding = radius, .is_circle = true, .cx = center.x, .cy = center.y, .radius = radius,
    });
  }
}

void RecordFadedSliderHolesImpl(const vertical::FadedSliderDesc& desc) {
  if (g_tray_stack.empty()) return;
  auto& frame = g_tray_stack.back();
  if (!frame.auto_height || !frame.draw_neumo_bg || frame.recessed || frame.group_alpha >= 0.99f) return;
  vertical::BuildSliderCardHoles(desc, &frame.faded_holes);
}

[[nodiscard]] bool ParentTrayIsFadedGroupImpl(float* out_group_alpha = nullptr,
                                              Rgba* out_card_top = nullptr,
                                              Rgba* out_card_bot = nullptr) noexcept {
  if (g_tray_stack.empty()) return false;
  const auto& frame = g_tray_stack.back();
  if (!frame.auto_height || !frame.draw_neumo_bg || frame.recessed || frame.group_alpha >= 0.99f) return false;
  // An active row restores its own group before the widget applies disabled alpha.
  if (out_group_alpha != nullptr) *out_group_alpha = std::max(frame.group_alpha, ImGui::GetStyle().Alpha);
  const Palette& pal = CurrentPalette();
  if (out_card_top != nullptr) *out_card_top = ScaleAlpha(pal.card_top, frame.bg_alpha_top);
  if (out_card_bot != nullptr) *out_card_bot = ScaleAlpha(pal.card_bot, frame.bg_alpha_bot);
  return true;
}

[[nodiscard]] vertical::Rect2f CurrentDrawClipRect(const ImDrawList* dl) noexcept {
  if (dl == nullptr) return {};
  const ImVec2 cmin = dl->GetClipRectMin();
  const ImVec2 cmax = dl->GetClipRectMax();
  return {cmin.x, cmin.y, cmax.x, cmax.y};
}

[[nodiscard]] bool AnyPopupOrModalOpen() noexcept {
  return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

void EmitColoredTrianglesImpl(ImDrawList* dl, std::span<const vertical::ColoredTri2f> tris) {
  if (dl == nullptr || tris.empty()) return;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  constexpr size_t kMaxTrisPerChunk = 16384u;
  for (size_t offset = 0u; offset < tris.size(); offset += kMaxTrisPerChunk) {
    const size_t n = std::min(kMaxTrisPerChunk, tris.size() - offset);
    // Adjacent triangles from PushTrapezoid share a diagonal. Reserve the exact count
    // before writing so a 16-bit rollover always happens before the first vertex.
    const auto paired = [&](size_t i) {
      if (i + 1 >= n) return false;
      const auto& a = tris[offset + i];
      const auto& b = tris[offset + i + 1];
      return a.x0 == b.x0 && a.y0 == b.y0 && a.x2 == b.x1 && a.y2 == b.y1 &&
             a.c0 == b.c0 && a.c2 == b.c1;
    };
    int vertices = 0;
    for (size_t i = 0; i < n; ++i) {
      if (paired(i)) { vertices += 4; ++i; }
      else vertices += 3;
    }
    dl->PrimReserve(static_cast<int>(n * 3u), vertices);
    for (size_t i = 0; i < n; ++i) {
      const auto& t = tris[offset + i];
      const ImDrawIdx v = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
      dl->PrimWriteVtx({t.x0, t.y0}, uv, t.c0.PackAbgr());
      dl->PrimWriteVtx({t.x1, t.y1}, uv, t.c1.PackAbgr());
      dl->PrimWriteVtx({t.x2, t.y2}, uv, t.c2.PackAbgr());
      dl->PrimWriteIdx(v);
      dl->PrimWriteIdx(static_cast<ImDrawIdx>(v + 1u));
      dl->PrimWriteIdx(static_cast<ImDrawIdx>(v + 2u));
      if (paired(i)) {
        const auto& next = tris[offset + ++i];
        dl->PrimWriteVtx({next.x2, next.y2}, uv, next.c2.PackAbgr());
        dl->PrimWriteIdx(v);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(v + 2u));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(v + 3u));
      }
    }
  }
}

std::atomic<const void*> g_widget_owner_fast{nullptr};
std::atomic<ImGuiID> g_active_edit_id_fast{0u};
std::atomic<ImGuiID> g_active_silk_drag_id_fast{0u};
std::atomic<ImGuiID> g_active_sb_id_fast{0u};
std::atomic<size_t> g_scrollable_tray_count{0u};
std::atomic<uint64_t> g_tray_snapshot_version{0u};
std::array<std::atomic<ImGuiID>, 16> g_scrollable_trays_fast{};

struct PersistentWidgetState {
  const void* owner_ctx = nullptr;
  ImGuiID active_edit_id = 0u;
  float active_edit_buf = 0.f;
  std::array<char, 32> active_edit_text{};
  bool just_opened_edit = false;
  ImGuiID active_sb_id = 0u;
  float active_sb_start_mouse_y = 0.f;
  float active_sb_start_scroll_y = 0.f;
  ImGuiID active_silk_drag_id = 0u;
  float silk_drag_ratio = 0.f;
  uint64_t last_widget_reset_epoch = 0u;
  bool seen_edit_this_frame = false;
  bool seen_drag_this_frame = false;
  bool seen_sb_this_frame = false;
  std::unordered_set<ImGuiID> tray_scrollable;

  // Writers hold g_widget_state_mutex. Context switches publish the new owner last.
  void SetEdit(ImGuiID id) noexcept {
    active_edit_id = id;
    g_active_edit_id_fast.store(id, std::memory_order_release);
  }
  void SetSilkDrag(ImGuiID id) noexcept {
    active_silk_drag_id = id;
    g_active_silk_drag_id_fast.store(id, std::memory_order_release);
  }
  void SetScrollbarDrag(ImGuiID id) noexcept {
    active_sb_id = id;
    g_active_sb_id_fast.store(id, std::memory_order_release);
  }
  void PublishScrollableTrays() const noexcept {
    g_tray_snapshot_version.fetch_add(1u, std::memory_order_seq_cst);
    if (tray_scrollable.size() <= g_scrollable_trays_fast.size()) {
      size_t next = 0;
      for (const auto id : tray_scrollable) {
        g_scrollable_trays_fast[next++].store(id, std::memory_order_seq_cst);
      }
    }
    g_scrollable_tray_count.store(tray_scrollable.size(), std::memory_order_seq_cst);
    g_tray_snapshot_version.fetch_add(1u, std::memory_order_seq_cst);
  }
  void SetTrayScrollable(ImGuiID id, bool scrollable) {
    const bool changed = scrollable ? tray_scrollable.insert(id).second : tray_scrollable.erase(id) != 0u;
    if (changed) PublishScrollableTrays();
  }

  void ResetFor(const void* ctx) {
    g_widget_owner_fast.store(nullptr, std::memory_order_release);
    owner_ctx = ctx;
    SetEdit(0u);
    active_edit_buf = 0.f;
    active_edit_text.fill('\0');
    just_opened_edit = false;
    SetScrollbarDrag(0u);
    active_sb_start_mouse_y = 0.f;
    active_sb_start_scroll_y = 0.f;
    SetSilkDrag(0u);
    seen_edit_this_frame = false;
    seen_drag_this_frame = false;
    seen_sb_this_frame = false;
    tray_scrollable.clear();
    PublishScrollableTrays();
    g_widget_owner_fast.store(ctx, std::memory_order_release);
  }
};

std::mutex g_widget_state_mutex;
PersistentWidgetState g_widget_state;

[[nodiscard]] const void* CurrentImGuiContextOwner() noexcept {
  const auto* table = ::imgui_function_table_instance();
  if (table == nullptr || table->GetIO == nullptr) return nullptr;
  return static_cast<const void*>(&ImGui::GetIO());
}

[[nodiscard]] bool WidgetOwnerMatches(const void* ctx_owner) noexcept {
  return g_widget_owner_fast.load(std::memory_order_acquire) == ctx_owner;
}

[[nodiscard]] std::optional<bool> WasTrayScrollableFast(const void* owner, ImGuiID key) noexcept {
  const auto before = g_tray_snapshot_version.load(std::memory_order_seq_cst);
  if ((before & 1u) != 0u || !WidgetOwnerMatches(owner)) return std::nullopt;
  const auto count = g_scrollable_tray_count.load(std::memory_order_seq_cst);
  if (count > g_scrollable_trays_fast.size()) return std::nullopt;
  bool found = false;
  for (size_t i = 0; i < count; ++i) {
    if (g_scrollable_trays_fast[i].load(std::memory_order_seq_cst) == key) {
      found = true;
      break;
    }
  }
  if (before != g_tray_snapshot_version.load(std::memory_order_seq_cst) || !WidgetOwnerMatches(owner)) {
    return std::nullopt;
  }
  return found;
}

[[nodiscard]] ImU32 Col(Rgba c, float alpha_scale = 1.f) noexcept {
  return static_cast<ImU32>(ScaleAlpha(c, alpha_scale * ImGui::GetStyle().Alpha).PackAbgr());
}

[[nodiscard]] uint64_t ComputeAnchorHash(const OpticalTooltipRequest& req) noexcept {
  uint64_t h = 14695981039346656037ull;
  const auto mix_bytes = [&h](std::string_view sv) {
    for (unsigned char c : sv) {
      h ^= c;
      h *= 1099511628211ull;
    }
    h ^= 0xFFu;
    h *= 1099511628211ull;
  };
  const auto mix_i64 = [&h](int64_t v) {
    const uint64_t u = static_cast<uint64_t>(v);
    h ^= u;
    h *= 1099511628211ull;
  };
  mix_bytes(req.line1);
  mix_i64(static_cast<int64_t>(req.dock));
  mix_i64(std::llround(req.anchor_min.x * 0.25f));
  mix_i64(std::llround(req.anchor_min.y * 0.25f));
  return h == 0u ? 1u : h;
}

// Draws an outward-facing 180-degree semicircle cap fan with 1px AA outer fringe (zero overlap with the arc strip).
void DrawOutwardCapFan(ImDrawList* dl, ImVec2 ring_center, float radius, float thickness, float angle_rad,
                       bool is_start, Rgba color, int segments = 24) {
  if (dl == nullptr || segments < 4 || thickness <= 0.2f) return;
  const auto [cs, sn] = SampleUnitDirection(angle_rad);
  const ImVec2 u{cs, sn};
  // Forward arc tangent is (-sn, cs); start cap extends strictly in -tangent, end cap in +tangent.
  const float tan_sign = is_start ? -1.f : 1.f;
  const ImVec2 tau{-sn * tan_sign, cs * tan_sign};
  const ImVec2 cap_c{ring_center.x + u.x * radius, ring_center.y + u.y * radius};

  const float half_w = thickness * 0.5f;
  const float fringe = std::clamp(1.15f + 0.15f * g_current_ui_scale, 1.15f, 1.50f);
  const float outer_aa = half_w + fringe;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const ImU32 solid_col = Col(color);
  const ImU32 clear_col = Col(color.WithAlpha(0));

  const int vtx_count = 1 + (segments + 1) * 2;
  const int idx_count = segments * 9;
  dl->PrimReserve(idx_count, vtx_count);
  const auto base_vtx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
  dl->PrimWriteVtx(cap_c, uv, solid_col);

  constexpr float pi = std::numbers::pi_v<float>;
  for (int i = 0; i <= segments; ++i) {
    const float phi = pi * static_cast<float>(i) / static_cast<float>(segments);
    const auto [cp, sp] = SampleUnitDirection(phi);
    const float dx = u.x * cp + tau.x * sp;
    const float dy = u.y * cp + tau.y * sp;
    dl->PrimWriteVtx({cap_c.x + dx * half_w, cap_c.y + dy * half_w}, uv, solid_col);
    dl->PrimWriteVtx({cap_c.x + dx * outer_aa, cap_c.y + dy * outer_aa}, uv, clear_col);
  }

  for (int i = 0; i < segments; ++i) {
    const ImDrawIdx r0 = static_cast<ImDrawIdx>(base_vtx + 1 + i * 2);
    const ImDrawIdx a0 = static_cast<ImDrawIdx>(r0 + 1);
    const ImDrawIdx r1 = static_cast<ImDrawIdx>(r0 + 2);
    const ImDrawIdx a1 = static_cast<ImDrawIdx>(r0 + 3);
    // Solid inner wedge + 1px AA outer fringe quad.
    dl->PrimWriteIdx(base_vtx);
    dl->PrimWriteIdx(r0);
    dl->PrimWriteIdx(r1);

    dl->PrimWriteIdx(r0);
    dl->PrimWriteIdx(a0);
    dl->PrimWriteIdx(a1);
    dl->PrimWriteIdx(r0);
    dl->PrimWriteIdx(a1);
    dl->PrimWriteIdx(r1);
  }
}

[[nodiscard]] Rgba SampleLitArcColor(float t, const Palette& palette) noexcept {
  const float u = std::clamp(t, 0.f, 1.f);
  if (u <= 0.55f) {
    const float k = u / 0.55f;
    const uint8_t a = static_cast<uint8_t>(std::lround(36.f + (138.f - 36.f) * k));
    return palette.arc_rgb.WithAlpha(a);
  }
  if (u <= 0.94f) {
    const float k = (u - 0.55f) / 0.39f;
    const uint8_t a = static_cast<uint8_t>(std::lround(138.f + (245.f - 138.f) * k));
    return palette.arc_rgb.WithAlpha(a);
  }
  const float k = (u - 0.94f) / 0.06f;
  Rgba c = LerpRgb(palette.arc_rgb, palette.tip, k);
  c.a = static_cast<uint8_t>(std::lround(245.f + (255.f - 245.f) * k));
  return c;
}

// Emits a single-mesh feathered triangle strip (4 radial vertices per station -> 1px AA inner/outer fringe, zero seams).
void DrawLuminousArcStrip(ImDrawList* dl, ImVec2 center, float radius, float thickness, float start_deg, float end_deg,
                          bool lit_gradient, Rgba solid_track_col, const Palette& palette, int segments = 96) {
  if (dl == nullptr || segments < 2 || end_deg <= start_deg || thickness <= 0.2f || radius <= 1.f) return;
  const float half_w = thickness * 0.5f;
  const float fringe = std::clamp(1.15f + 0.15f * g_current_ui_scale, 1.15f, 1.50f);
  const float r_in_aa = std::max(0.5f, radius - half_w - fringe);
  const float r_in = std::max(0.5f, radius - half_w);
  const float r_out = radius + half_w;
  const float r_out_aa = radius + half_w + fringe;

  const int vtx_count = (segments + 1) * 4;
  const int idx_count = segments * 18;
  dl->PrimReserve(idx_count, vtx_count);

  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const auto base_vtx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
  const float span_deg = end_deg - start_deg;

  for (int i = 0; i <= segments; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(segments);
    const float rad = DegToRad(start_deg + span_deg * t);
    const auto [cs, sn] = SampleUnitDirection(rad);

    const Rgba c = lit_gradient ? SampleLitArcColor(t, palette) : solid_track_col;
    const ImU32 solid_col = Col(c);
    const ImU32 clear_col = Col(c.WithAlpha(0));

    dl->PrimWriteVtx({center.x + cs * r_in_aa, center.y + sn * r_in_aa}, uv, clear_col);
    dl->PrimWriteVtx({center.x + cs * r_in, center.y + sn * r_in}, uv, solid_col);
    dl->PrimWriteVtx({center.x + cs * r_out, center.y + sn * r_out}, uv, solid_col);
    dl->PrimWriteVtx({center.x + cs * r_out_aa, center.y + sn * r_out_aa}, uv, clear_col);
  }

  for (int i = 0; i < segments; ++i) {
    const ImDrawIdx row0 = static_cast<ImDrawIdx>(base_vtx + i * 4);
    const ImDrawIdx row1 = static_cast<ImDrawIdx>(row0 + 4);
    for (int band = 0; band < 3; ++band) {
      const ImDrawIdx a = static_cast<ImDrawIdx>(row0 + band);
      const ImDrawIdx b = static_cast<ImDrawIdx>(row0 + band + 1);
      const ImDrawIdx c = static_cast<ImDrawIdx>(row1 + band + 1);
      const ImDrawIdx d = static_cast<ImDrawIdx>(row1 + band);
      dl->PrimWriteIdx(a);
      dl->PrimWriteIdx(b);
      dl->PrimWriteIdx(c);
      dl->PrimWriteIdx(a);
      dl->PrimWriteIdx(c);
      dl->PrimWriteIdx(d);
    }
  }
}

void DrawRingGeometry(ImDrawList* dl, ImVec2 center, float radius, float thickness, float ratio, const Palette& palette,
                      int arc_segs = 96, int cap_segs = 24) {
  // Background 270-deg R24 translucent track + non-overlapping outward semicircular caps.
  const Rgba track = COL_RING_TRACK;
  const float a0 = DegToRad(RING_START_DEG);
  const float a1 = DegToRad(RING_END_DEG);
  DrawOutwardCapFan(dl, center, radius, thickness, a0, true, track, cap_segs);
  DrawLuminousArcStrip(dl, center, radius, thickness, RING_START_DEG, RING_END_DEG, false, track, palette, arc_segs);
  DrawOutwardCapFan(dl, center, radius, thickness, a1, false, track, cap_segs);

  const float clamped = std::clamp(ratio, 0.f, 1.f);
  if (clamped <= 0.003f) return;

  const float sweep = RING_SPAN_DEG * clamped;
  const float end_deg = RING_START_DEG + sweep;
  const float end_rad = DegToRad(end_deg);

  // Active arc_rgb alpha gradient arc with non-overlapping outward end caps (zero double-alpha hot spots).
  const Rgba c_start = SampleLitArcColor(0.f, palette);
  DrawOutwardCapFan(dl, center, radius, thickness, a0, true, c_start, cap_segs);
  DrawLuminousArcStrip(dl, center, radius, thickness, RING_START_DEG, end_deg, true, track, palette, arc_segs);
  DrawOutwardCapFan(dl, center, radius, thickness, end_rad, false, palette.tip, cap_segs);
}

[[nodiscard]] std::string_view ViewOrEmpty(const char* text) noexcept {
  return text != nullptr ? std::string_view{text} : std::string_view{};
}

[[nodiscard]] bool IsNeutralOffLabel(std::string_view label) noexcept {
  return label == "关闭" || label == "待选";
}

// Uses ReShade's exported GetForegroundDrawList when present; otherwise draws via a full-screen transparent window.
template <typename DrawFn>
void DrawOnForegroundOverlay(const char* fallback_win_id, DrawFn&& fn) {
  const auto* table = ::imgui_function_table_instance();
  if (table != nullptr && table->GetForegroundDrawList != nullptr) {
    if (ImDrawList* fg = ImGui::GetForegroundDrawList(nullptr)) {
      fn(fg);
      return;
    }
  }
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos({0.f, 0.f}, ImGuiCond_Always, {0.f, 0.f});
  ImGui::SetNextWindowSize(display, ImGuiCond_Always);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
      | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse
      | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground
      | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus
      | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
  if (ImGui::Begin(fallback_win_id, nullptr, flags)) {
    fn(ImGui::GetWindowDrawList());
  }
  ImGui::End();
}

// Draws behind regular ImGui console/island windows when GetBackgroundDrawList is available.
template <typename DrawFn>
void DrawOnBackgroundOverlay(const char* fallback_win_id, DrawFn&& fn) {
  const auto* table = ::imgui_function_table_instance();
  if (table != nullptr && table->GetBackgroundDrawList != nullptr) {
    if (ImDrawList* bg = ImGui::GetBackgroundDrawList(nullptr)) {
      fn(bg);
      return;
    }
  }
  DrawOnForegroundOverlay(fallback_win_id, std::forward<DrawFn>(fn));
}

void DrawRoundedTrackFill(ImDrawList* dl, ImVec2 groove_min, ImVec2 groove_max,
                          float fill_start, float fill_end, bool negative, float rounding, const Palette& palette) {
  if (fill_end <= fill_start + 1e-4f) return;
  const float width = groove_max.x - groove_min.x;
  const float x0 = groove_min.x + width * std::clamp(fill_start, 0.f, 1.f);
  const float x1 = groove_min.x + width * std::clamp(fill_end, 0.f, 1.f);
  if (x1 <= x0 + 0.5f) return;

  const float pill_r = std::min(rounding, (x1 - x0) * 0.5f);
  const int vtx_before = dl->VtxBuffer.Size;
  AddSmoothRectFilled(dl, {x0, groove_min.y}, {x1, groove_max.y}, 0xFFFFFFFFu, pill_r, 12);
  const int vtx_after = dl->VtxBuffer.Size;
  const float fill_w = std::max(1.f, x1 - x0);
  const float style_alpha = ImGui::GetStyle().Alpha;
  const Rgba base_rgb = negative ? COL_NEG_TRACK : palette.arc_rgb;
  const float a_left = negative ? 214.f : 46.f;
  const float a_right = negative ? 46.f : 224.f;
  for (int i = vtx_before; i < vtx_after; ++i) {
    const float u = std::clamp((dl->VtxBuffer[i].pos.x - x0) / fill_w, 0.f, 1.f);
    const float grad_a = a_left + (a_right - a_left) * u;
    const uint8_t aa_a = static_cast<uint8_t>((dl->VtxBuffer[i].col >> IM_COL32_A_SHIFT) & 0xFFu);
    const long final_a = std::lround(grad_a * (static_cast<float>(aa_a) / 255.f) * style_alpha);
    dl->VtxBuffer[i].col = static_cast<ImU32>(
        base_rgb.WithAlpha(static_cast<uint8_t>(std::clamp(final_a, 0l, 255l))).PackAbgr());
  }
}

}  // namespace

int StyleScopeDepth() noexcept {
  return g_style_scope_depth;
}

float CurrentUiScale() noexcept {
  return g_current_ui_scale;
}

VisualStyle CurrentVisualStyle() noexcept { return g_visual_style; }

const Palette& CurrentPalette() noexcept { return g_current_palette ? *g_current_palette : PALETTES[0]; }

bool AnyContinuousDragActive() noexcept {
  return g_any_continuous_drag;
}

bool IsScrollbarDragging() noexcept {
  const void* ctx_owner = CurrentImGuiContextOwner();
  if (!WidgetOwnerMatches(ctx_owner) || g_active_sb_id_fast.load(std::memory_order_acquire) == 0u) return false;
  std::lock_guard<std::mutex> lock(g_widget_state_mutex);
  return g_widget_state.owner_ctx == ctx_owner && g_widget_state.active_sb_id != 0u;
}

void ClearActiveWidgetInteractions() noexcept {
  std::lock_guard<std::mutex> lock(g_widget_state_mutex);
  g_widget_state.SetEdit(0u);
  g_widget_state.active_edit_buf = 0.f;
  g_widget_state.active_edit_text.fill('\0');
  g_widget_state.just_opened_edit = false;
  g_widget_state.SetSilkDrag(0u);
  g_widget_state.SetScrollbarDrag(0u);
  g_widget_state.seen_edit_this_frame = false;
  g_widget_state.seen_drag_this_frame = false;
  g_widget_state.seen_sb_this_frame = false;
  g_any_continuous_drag = false;
}

void BeginWidgetInteractionFrame(uint64_t widget_reset_epoch) noexcept {
  const void* ctx_owner = CurrentImGuiContextOwner();
  std::lock_guard<std::mutex> lock(g_widget_state_mutex);
  if (g_widget_state.owner_ctx != ctx_owner) {
    g_widget_state.ResetFor(ctx_owner);
    g_widget_state.last_widget_reset_epoch = widget_reset_epoch;
  } else if (g_widget_state.last_widget_reset_epoch != widget_reset_epoch) {
    g_widget_state.last_widget_reset_epoch = widget_reset_epoch;
    g_widget_state.SetEdit(0u);
    g_widget_state.active_edit_buf = 0.f;
    g_widget_state.active_edit_text.fill('\0');
    g_widget_state.just_opened_edit = false;
    g_widget_state.SetSilkDrag(0u);
    g_widget_state.SetScrollbarDrag(0u);
  }
  g_widget_state.seen_edit_this_frame = false;
  g_widget_state.seen_drag_this_frame = false;
  g_widget_state.seen_sb_this_frame = false;
}

void EndWidgetInteractionFrame(const vertical::FrameFocusContext& focus_ctx, OverlayState* state) noexcept {
  const void* ctx_owner = CurrentImGuiContextOwner();
  bool cleared_drag = false;
  {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx == ctx_owner) {
      vertical::ActiveWidgetInteractionState st{
          .active_edit_id = static_cast<uint32_t>(g_widget_state.active_edit_id),
          .active_silk_drag_id = static_cast<uint32_t>(g_widget_state.active_silk_drag_id),
          .active_sb_id = static_cast<uint32_t>(g_widget_state.active_sb_id),
          .seen_edit_this_frame = g_widget_state.seen_edit_this_frame,
          .seen_drag_this_frame = g_widget_state.seen_drag_this_frame,
          .seen_sb_this_frame = g_widget_state.seen_sb_this_frame,
      };
      const bool had_drag = (st.active_silk_drag_id != 0u);
      if (vertical::PruneOffscreenOrUnfocusedInteractions(&st, focus_ctx)) {
        if (st.active_edit_id == 0u && g_widget_state.active_edit_id != 0u) {
          g_widget_state.SetEdit(0u);
          g_widget_state.just_opened_edit = false;
        }
        if (st.active_silk_drag_id == 0u && had_drag) {
          g_widget_state.SetSilkDrag(0u);
          cleared_drag = true;
        }
        if (st.active_sb_id == 0u && g_widget_state.active_sb_id != 0u) {
          g_widget_state.SetScrollbarDrag(0u);
        }
      }
    }
  }
  if (cleared_drag || !focus_ctx.window_focused || !focus_ctx.panel_open || focus_ctx.pinned) {
    g_any_continuous_drag = false;
    if (state != nullptr) {
      state->continuous_drag_active = false;
      state->drag_focus_row_id = 0u;
      state->drag_focus_card_id = 0u;
      state->drag = {};
    }
  }
}

void EmitColoredTriangles(ImDrawList* dl, std::span<const vertical::ColoredTri2f> tris) {
  EmitColoredTrianglesImpl(dl, tris);
}

void RecordFadedCircleHole(ImVec2 center, float radius) {
  RecordFadedCircleHoleImpl(center, radius);
}

void RecordFadedRoundedHole(ImVec2 min, ImVec2 max, float rounding) {
  RecordFadedRoundedHoleImpl(min, max, rounding);
}

bool ParentTrayIsFadedGroup(float* out_group_alpha, Rgba* out_card_top, Rgba* out_card_bot) noexcept {
  return ParentTrayIsFadedGroupImpl(out_group_alpha, out_card_top, out_card_bot);
}

float TrayContentAvailX() noexcept {
  const float right_extra = g_tray_stack.empty() ? 0.f : g_tray_stack.back().right_extra;
  return std::max(80.f, ImGui::GetContentRegionAvail().x - right_extra);
}

bool IsInlineEditActive() noexcept {
  const void* ctx_owner = CurrentImGuiContextOwner();
  if (!WidgetOwnerMatches(ctx_owner) || g_active_edit_id_fast.load(std::memory_order_acquire) == 0u) return false;
  std::lock_guard<std::mutex> lock(g_widget_state_mutex);
  return g_widget_state.owner_ctx == ctx_owner && g_widget_state.active_edit_id != 0u;
}

StyleScope::StyleScope(float window_rounding, float ui_scale, const Palette* palette, VisualStyle visual_style)
    : prev_ui_scale_(g_current_ui_scale), prev_visual_style_(g_visual_style), prev_palette_(g_current_palette) {
  if (g_style_scope_depth == 0) {
    g_any_continuous_drag = false;
    g_tray_stack.clear();
  }
  ++g_style_scope_depth;
  g_current_ui_scale = std::clamp(ui_scale, 0.5f, 3.0f);
  g_visual_style = visual_style;
  g_current_palette = palette;
  const bool neumo = visual_style == VisualStyle::NeumoDark;
  const Palette& pal = CurrentPalette();
  const float s = g_current_ui_scale;

  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, std::round(window_rounding * s));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, std::round(HOME_TRAY_ROUNDING * s));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::round(10.f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, std::round(11.f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::round(9.f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, TRAY_SCROLLBAR_ROUNDING * s);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {std::round(8.f * s), std::floor(HOME_ROW_GAP * s)});
  var_count_ = 12;

  ImGui::PushStyleColor(ImGuiCol_Text, Col(neumo ? pal.ink : COL_TEXT_PRIMARY));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, Col(neumo ? pal.ink3 : COL_TEXT_MUTED));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, Col(neumo ? pal.chassis_top : COL_CHASSIS_BG));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, Col({0, 0, 0, 0}));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, Col(neumo ? pal.popup_top : COL_POPUP_BG));
  ImGui::PushStyleColor(ImGuiCol_Border, 0u);
  ImGui::PushStyleColor(ImGuiCol_BorderShadow, 0u);
  ImGui::PushStyleColor(ImGuiCol_NavCursor, 0u);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, Col(COL_SCROLLBAR_TRACK));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, Col(COL_SCROLLBAR_IDLE));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, Col(COL_SCROLLBAR_HOVER));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, Col(COL_SCROLLBAR_ACTIVE));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, Col({0, 0, 0, 138}));
  color_count_ = 13;
}

StyleScope::~StyleScope() {
  ImGui::PopStyleColor(color_count_);
  ImGui::PopStyleVar(var_count_);
  g_current_ui_scale = prev_ui_scale_;
  g_visual_style = prev_visual_style_;
  g_current_palette = prev_palette_;
  --g_style_scope_depth;
  assert(g_style_scope_depth >= 0);
  if (g_style_scope_depth == 0) {
    assert(g_visual_style == VisualStyle::ClassicR24 && g_current_palette == nullptr && g_tray_stack.empty());
  }
}

FontScope::FontScope(float px) {
  const ImGuiStyle& st = ImGui::GetStyle();
  const float unscaled = ComputeUnscaledFontArg(px, g_current_ui_scale, st.FontScaleMain, st.FontScaleDpi);
  ImGui::PushFont(nullptr, unscaled);
}

FontScope::~FontScope() {
  ImGui::PopFont();
}

namespace {
ImVec2 RotateToCorner(Vec2f point, int corner) {
  const std::array<ImVec2, 4> normals{{
      {-point.x, -point.y}, {point.y, -point.x}, {point.x, point.y}, {-point.y, point.x},
  }};
  return normals[corner];
}

void AppendQuarterCircle(ImDrawList* dl, ImVec2 center, float radius, std::span<const Vec2f> arc, int corner) {
  for (auto point : arc) {
    const auto [x, y] = RotateToCorner(point, corner);
    dl->PathLineTo({center.x + x * radius, center.y + y * radius});
  }
}

void AppendRoundedRect(ImDrawList* dl, ImVec2 min, ImVec2 max, float radius, int corner_segs) {
  const auto arc = QuarterCircleLut(std::clamp(corner_segs, 4, 24));
  dl->PathClear();
  AppendQuarterCircle(dl, {min.x + radius, min.y + radius}, radius, arc, 0);
  AppendQuarterCircle(dl, {max.x - radius, min.y + radius}, radius, arc, 1);
  AppendQuarterCircle(dl, {max.x - radius, max.y - radius}, radius, arc, 2);
  AppendQuarterCircle(dl, {min.x + radius, max.y - radius}, radius, arc, 3);
}

void DrawLutCircle(ImDrawList* dl, ImVec2 center, float radius, ImU32 color,
                   float thickness = 0.f, int segments = 0) {
  if ((color & IM_COL32_A_MASK) == 0u || radius < 0.5f) return;
  const auto directions = UnitCircleLut(segments > 0 ? segments : ComputeAdaptiveCircleSegs(radius));
  const float path_radius = thickness > 0.f ? radius - 0.5f : radius;
  std::array<ImVec2, CIRCLE_LUT_BUCKETS.back()> points;
  for (size_t i = 0; i < directions.size(); ++i) {
    points[i] = {center.x + path_radius * directions[i].x, center.y + path_radius * directions[i].y};
  }
  const int count = static_cast<int>(directions.size());
  if (thickness > 0.f) dl->AddPolyline(points.data(), count, color, ImDrawFlags_Closed, thickness);
  else dl->AddConvexPolyFilled(points.data(), count, color);
}

}  // namespace

void AddSmoothRectFilled(ImDrawList* draw_list, ImVec2 min, ImVec2 max, ImU32 col, float rounding, int corner_segs) {
  if (draw_list == nullptr || max.x <= min.x || max.y <= min.y) return;
  const float max_r = std::min(max.x - min.x, max.y - min.y) * 0.5f;
  const float r = std::clamp(rounding, 0.f, std::max(0.f, max_r - 0.05f));
  if (r < 0.5f) {
    draw_list->AddRectFilled(min, max, col, 0.f, ImDrawFlags_None);
    return;
  }
  AppendRoundedRect(draw_list, min, max, r, g_visual_style == VisualStyle::NeumoDark
                                               ? ComputeAdaptiveCornerSegs(r) : corner_segs);
  draw_list->PathFillConvex(col);
}

void AddSmoothRect(ImDrawList* draw_list, ImVec2 min, ImVec2 max, ImU32 col, float rounding,
                   int corner_segs, float thickness) {
  if (draw_list == nullptr || max.x <= min.x || max.y <= min.y || thickness <= 0.f) return;
  const float max_r = std::min(max.x - min.x, max.y - min.y) * 0.5f;
  const float r = std::clamp(rounding, 0.f, std::max(0.f, max_r - 0.05f));
  if (r < 0.5f) {
    draw_list->AddRect(min, max, col, 0.f, ImDrawFlags_None, thickness);
    return;
  }
  AppendRoundedRect(draw_list, min, max, r, g_visual_style == VisualStyle::NeumoDark
                                               ? ComputeAdaptiveCornerSegs(r) : corner_segs);
  draw_list->PathStroke(col, ImDrawFlags_Closed, thickness);
}

namespace {
struct ContourPoint {
  ImVec2 pos;
  ImVec2 normal;
};

struct RoundedContour {
  std::array<ContourPoint, 132> points{};
  int count = 0;
  float radius = 0.f;

  void Add(ImVec2 pos, ImVec2 normal) {
    if (count != 0) {
      const auto prev = points[count - 1].pos;
      if (std::abs(prev.x - pos.x) < 0.001f && std::abs(prev.y - pos.y) < 0.001f) return;
    }
    points[count++] = {pos, normal};
  }
};

RoundedContour MakeRoundedContour(ImVec2 min, ImVec2 max, float rounding) {
  const float half = std::min(max.x - min.x, max.y - min.y) * 0.5f;
  RoundedContour shape;
  if (!(half > 0.f)) return shape;
  float r = std::clamp(rounding, 0.f, half);
  if (half - r < 0.25f) r = half;
  shape.radius = r;
  if (r <= 0.01f) {
    shape.Add(min, {-1.f, -1.f});
    shape.Add({max.x, min.y}, {1.f, -1.f});
    shape.Add(max, {1.f, 1.f});
    shape.Add({min.x, max.y}, {-1.f, 1.f});
    return shape;
  }

  const std::array<ImVec2, 4> centers{{
      {min.x + r, min.y + r}, {max.x - r, min.y + r},
      {max.x - r, max.y - r}, {min.x + r, max.y - r},
  }};
  const auto arc = QuarterCircleLut(std::max(4, ComputeAdaptiveCornerSegs(r)));
  for (int c = 0; c < 4; ++c) {
    for (auto point : arc) {
      const ImVec2 n = RotateToCorner(point, c);
      shape.Add({centers[c].x + n.x * r, centers[c].y + n.y * r}, n);
    }
  }
  const ImVec2 first = shape.points[0].pos;
  const ImVec2 last = shape.points[shape.count - 1].pos;
  if (std::abs(first.x - last.x) < 0.001f && std::abs(first.y - last.y) < 0.001f) --shape.count;
  return shape;
}

RoundedContour MakeCircleContour(ImVec2 center, float radius) {
  RoundedContour shape;
  if (!(radius > 0.f)) return shape;
  shape.radius = radius;
  for (const auto point : UnitCircleLut(ComputeAdaptiveCircleSegs(radius))) {
    const ImVec2 n{point.x, point.y};
    shape.Add({center.x + n.x * radius, center.y + n.y * radius}, n);
  }
  return shape;
}

void WriteQuad(ImDrawList* dl, int a, int b, int c, int d) {
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(a));
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(b));
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(c));
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(a));
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(c));
  dl->PrimWriteIdx(static_cast<ImDrawIdx>(d));
}

void DrawAnalyticFill(ImDrawList* dl, const RoundedContour& shape, ImVec2 min, ImVec2 max,
                      Rgba top, Rgba bottom, float angle_deg, const Rgba* middle = nullptr, float fringe = 0.f) {
  if (dl == nullptr || shape.count < 3 || (top.a == 0u && bottom.a == 0u && middle == nullptr)) return;
  const float style_alpha = ImGui::GetStyle().Alpha;
  if (fringe <= 0.f) fringe = ComputeSmoothFringeWidth(g_current_ui_scale);
  const ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  dl->PrimReserve(shape.count * 9, shape.count * 2 + 1);
  const int base = static_cast<int>(dl->_VtxCurrentIdx);
  if (middle == nullptr && top == bottom) {
    const ImU32 solid = ScaleAlpha(top, style_alpha).PackAbgr();
    const ImU32 clear = solid & ~IM_COL32_A_MASK;
    dl->PrimWriteVtx(center, uv, solid);
    for (int i = 0; i < shape.count; ++i) {
      const auto& [pos, normal] = shape.points[i];
      dl->PrimWriteVtx(pos, uv, solid);
      dl->PrimWriteVtx({pos.x + normal.x * fringe, pos.y + normal.y * fringe}, uv, clear);
    }
  } else {
    constexpr ImVec2 direction_142{0.6156615f, 0.7880108f};
    constexpr ImVec2 direction_148{0.52991915f, 0.8480481f};
    const auto gradient_direction = [=](float degrees) {
      if (degrees == 142.f) return direction_142;
      if (degrees == 148.f) return direction_148;
      if (degrees == 90.f) return ImVec2{1.f, 0.f};
      const auto n = SampleUnitDirection(DegToRad(degrees));
      return ImVec2{n.y, -n.x};
    };
    const ImVec2 dir = gradient_direction(angle_deg);
    const float span = std::abs(dir.x) * (max.x - min.x) + std::abs(dir.y) * (max.y - min.y);
    const auto color_at = [&](ImVec2 pos) {
      const float t = std::clamp(0.5f + ((pos.x - center.x) * dir.x + (pos.y - center.y) * dir.y) / span, 0.f, 1.f);
      const Rgba color = middle == nullptr ? BlendRgba(top, bottom, t)
                        : t < 0.5f ? BlendRgba(top, *middle, t * 2.f)
                                   : BlendRgba(*middle, bottom, t * 2.f - 1.f);
      return ScaleAlpha(color, style_alpha);
    };
    dl->PrimWriteVtx(center, uv, color_at(center).PackAbgr());
    for (int i = 0; i < shape.count; ++i) {
      const auto& [pos, normal] = shape.points[i];
      const Rgba color = color_at(pos);
      dl->PrimWriteVtx(pos, uv, color.PackAbgr());
      dl->PrimWriteVtx({pos.x + normal.x * fringe, pos.y + normal.y * fringe}, uv, color.WithAlpha(0u).PackAbgr());
    }
  }
  for (int i = 0; i < shape.count; ++i) {
    const int a = base + 1 + 2 * i;
    const int b = base + 1 + 2 * ((i + 1) % shape.count);
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(a));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(b));
    WriteQuad(dl, a, a + 1, b + 1, b);
  }
}

// Each band shares its edge with the next band, and its vertices follow the contour normals.
template <size_t Rings, typename Prepare>
void DrawContourStripPrepared(ImDrawList* dl, const RoundedContour& shape, Prepare prepare) {
  if (shape.count < 3) return;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const float alpha = ImGui::GetStyle().Alpha;
  dl->PrimReserve(shape.count * static_cast<int>(Rings - 1) * 6, shape.count * static_cast<int>(Rings));
  const int base = static_cast<int>(dl->_VtxCurrentIdx);
  constexpr int rings = static_cast<int>(Rings);
  for (int i = 0; i < shape.count; ++i) {
    const auto& [pos, normal] = shape.points[i];
    const auto sample = prepare(normal);
    for (int ring = 0; ring < rings; ++ring) {
      const auto [distance, color] = sample(ring);
      dl->PrimWriteVtx({pos.x + normal.x * distance, pos.y + normal.y * distance},
                       uv, ScaleAlpha(color, alpha).PackAbgr());
    }
  }
  for (int i = 0; i < shape.count; ++i) {
    const int a = base + i * rings;
    const int b = base + ((i + 1) % shape.count) * rings;
    for (int j = 0; j < rings - 1; ++j) WriteQuad(dl, a + j, a + j + 1, b + j + 1, b + j);
  }
}

template <size_t Rings, typename Sample>
void DrawContourStrip(ImDrawList* dl, const RoundedContour& shape, Sample sample) {
  DrawContourStripPrepared<Rings>(dl, shape, [&](ImVec2 n) {
    return [&, n](int ring) { return sample(n, ring); };
  });
}

float ReliefLight(ImVec2 n) {
  return std::clamp(-0.7071068f * (n.x + n.y), -1.f, 1.f);
}

void DrawReliefOuter(ImDrawList* dl, const RoundedContour& shape, const Palette& pal, float strength,
                     NeumoRelief relief, bool clip_floating = true) {
  if (strength <= 0.f) return;
  const bool floating = relief == NeumoRelief::Floating || relief == NeumoRelief::DeepFloating;
  const bool card = relief == NeumoRelief::Card;
  const float s = g_current_ui_scale;
  constexpr std::array stops{0.f, 0.24f, 0.51f, 0.77f, 1.f};
  constexpr std::array opacity{1.f, 0.78f, 0.36f, 0.095f, 0.f};
  if (floating) {
    const auto params = ComputeFloatingShadowParams(relief == NeumoRelief::DeepFloating, strength);
    if (clip_floating) dl->PushClipRect({0.f, 0.f}, ImGui::GetIO().DisplaySize, false);
    const Rgba rim{8, 10, 14, RoundClampedByte(params.rim_alpha * 255.f)};
    DrawContourStripPrepared<6>(dl, shape, [&](ImVec2 n) {
      const float width = (params.base_width + std::max(0.f, n.y * params.down_width)) * s;
      const float lobe = EvaluateFloatingShadowLobe(params, n.y, strength);
      return [&, width, lobe](int ring) {
        if (ring == 0) return std::pair{0.f, rim};
        return std::pair{1.f + width * params.stops[ring - 1],
                         ScaleAlpha(Rgba{3, 5, 8, 255}, lobe * params.opacity[ring - 1])};
      };
    });
    if (clip_floating) dl->PopClipRect();
  } else {
    DrawContourStripPrepared<5>(dl, shape, [&](ImVec2 n) {
      const float light = ReliefLight(n);
      const bool lit = light > 0.f;
      const float width = lit ? (card ? 7.5f : 4.5f) + std::max(0.f, -(card ? 3.5f : 2.f) * (n.x + n.y))
                              : (card ? 10.5f : 5.f) + std::max(0.f, (card ? 5.f : 2.5f) * n.x +
                                                                       (card ? 6.f : 3.f) * n.y);
      const float spread = width * s;
      const float weight = std::abs(light) * strength;
      const auto color = lit ? pal.out_hi : pal.out_lo;
      return [&, spread, weight, color](int ring) {
        return std::pair{spread * stops[ring], ScaleAlpha(color, weight * opacity[ring])};
      };
    });
  }
}

void DrawReliefInset(ImDrawList* dl, const RoundedContour& shape, const Palette& pal, float depth) {
  if (depth <= 0.f || shape.radius <= 0.f) return;
  constexpr std::array stops{0.f, 0.24f, 0.58f, 1.f};
  constexpr std::array opacity{0.86f, 0.46f, 0.15f, 0.f};
  DrawContourStripPrepared<4>(dl, shape, [&](ImVec2 n) {
    const float light = ReliefLight(n);
    const float width = std::min(shape.radius, (light > 0.f ? 4.2f : 3.8f) * g_current_ui_scale * depth);
    const auto color = light > 0.f ? pal.recess_lo : pal.recess_hi;
    const float weight = std::abs(light);
    return [&, width, color, weight](int ring) {
      return std::pair{-width * stops[ring], ScaleAlpha(color, weight * opacity[ring])};
    };
  });
}

void DrawReliefBevel(ImDrawList* dl, const RoundedContour& shape, NeumoRelief relief) {
  const float width = std::min(1.f, shape.radius);
  DrawContourStripPrepared<2>(dl, shape, [&](ImVec2 n) {
    const float light = ReliefLight(n);
    const float shade = relief == NeumoRelief::Control ? 0.f :
                        std::max(0.f, n.x) * std::max(0.f, n.y) * 2.f;
    const Rgba color = light > 0.f ? ScaleAlpha(Rgba{235, 240, 246, 17}, light)
                                  : ScaleAlpha(Rgba{0, 0, 0, 36}, -light * shade);
    return [width, color](int ring) { return std::pair{-width * static_cast<float>(ring), color}; };
  });
}

void DrawCircleFill(ImDrawList* dl, const RoundedContour& shape, ImVec2 center, Rgba top, Rgba bottom,
                    const Rgba* middle = nullptr, float max_fringe = 0.f) {
  const float radius = shape.radius;
  const float fringe = ComputeMicroDotFringeWidth(radius, g_current_ui_scale);
  DrawAnalyticFill(dl, shape, {center.x - radius, center.y - radius},
                   {center.x + radius, center.y + radius}, top, bottom, 142.f, middle,
                   max_fringe > 0.f ? std::min(fringe, max_fringe) : fringe);
}

void DrawCircleRelief(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                      const Palette& palette, const Rgba* middle, bool inset) {
  const auto shape = MakeCircleContour(center, radius);
  if (!inset) DrawReliefOuter(dl, shape, palette, 0.75f, NeumoRelief::Control);
  DrawCircleFill(dl, shape, center, top, bottom, middle);
  if (inset) DrawReliefInset(dl, shape, palette, 0.8f);
  else DrawReliefBevel(dl, shape, NeumoRelief::Control);
}

// Both semicircular caps share their end edges with the arc and its feather.
void DrawBrandArc(ImDrawList* dl, ImVec2 center, float radius, float half_stroke,
                  int arc, ImU32 color) {
  constexpr int steps = BRAND_ARC_STEPS;
  constexpr int cap_steps = BRAND_CAP_STEPS;
  struct Directions {
    std::array<ImVec2, steps + 1> body;
    std::array<std::array<ImVec2, cap_steps - 1>, 2> caps;
  };
  static const auto directions = [] {
    std::array<Directions, 2> table{};
    const std::array starts{BRAND_EMBLEM_ARC_START_DEG, 32.f};
    const float span = DegToRad(BRAND_EMBLEM_ARC_SPAN_DEG);
    for (size_t j = 0; j < table.size(); ++j) {
      const float start = DegToRad(starts[j]);
      for (int i = 0; i <= steps; ++i) {
        const float angle = start + span * static_cast<float>(i) / steps;
        table[j].body[i] = {std::cos(angle), std::sin(angle)};
      }
      for (int i = 1; i < cap_steps; ++i) {
        const float delta = std::numbers::pi_v<float> * static_cast<float>(i) / cap_steps;
        table[j].caps[0][i - 1] = {std::cos(start - delta), std::sin(start - delta)};
        table[j].caps[1][i - 1] = {std::cos(start + span + delta), std::sin(start + span + delta)};
      }
    }
    return table;
  }();
  const auto& samples = directions[arc];
  const float fringe = std::min(0.55f, half_stroke);
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const ImU32 clear = color & ~IM_COL32_A_MASK;
  dl->PrimReserve(steps * 18 + 2 * cap_steps * 9, (steps + 1) * 4 + 2 * (1 + 2 * (cap_steps - 1)));
  const int base = static_cast<int>(dl->_VtxCurrentIdx);
  const auto triangle = [dl](int a, int b, int c) {
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(a));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(b));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(c));
  };
  const auto quad = [&](int a, int b, int c, int d) {
    triangle(a, b, c);
    triangle(a, c, d);
  };
  for (int i = 0; i <= steps; ++i) {
    const ImVec2 n = samples.body[i];
    const std::array offsets{-half_stroke - fringe, -half_stroke, half_stroke, half_stroke + fringe};
    for (size_t j = 0; j < offsets.size(); ++j) {
      const float r = radius + offsets[j];
      dl->PrimWriteVtx({center.x + r * n.x, center.y + r * n.y}, uv,
                       j == 0 || j == offsets.size() - 1 ? clear : color);
    }
  }
  for (int i = 0; i < steps; ++i) {
    const int a = base + i * 4;
    for (int band = 0; band < 3; ++band) quad(a + band, a + band + 4, a + band + 5, a + band + 1);
  }
  for (bool finish : {false, true}) {
    const auto normal = finish ? samples.body.back() : samples.body.front();
    const ImVec2 cap{center.x + radius * normal.x, center.y + radius * normal.y};
    const int edge = base + (finish ? steps * 4 : 0);
    const int hub = static_cast<int>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(cap, uv, color);
    int inner = edge + 2;
    int outer = edge + 3;
    for (int i = 1; i <= cap_steps; ++i) {
      int next_inner = edge + 1;
      int next_outer = edge;
      if (i < cap_steps) {
        const ImVec2 n = samples.caps[finish][i - 1];
        next_inner = static_cast<int>(dl->_VtxCurrentIdx);
        next_outer = next_inner + 1;
        dl->PrimWriteVtx({cap.x + half_stroke * n.x, cap.y + half_stroke * n.y}, uv, color);
        dl->PrimWriteVtx({cap.x + (half_stroke + fringe) * n.x, cap.y + (half_stroke + fringe) * n.y}, uv, clear);
      }
      triangle(hub, inner, next_inner);
      quad(inner, outer, next_outer, next_inner);
      inner = next_inner;
      outer = next_outer;
    }
  }
}

}  // namespace

void DrawCaLibraBrandEmblem(ImDrawList* dl, ImVec2 center, float size, Rgba color) {
  const float scale = size / 16.f;
  const float half_stroke = BRAND_EMBLEM_STROKE * scale * 0.5f;
  for (int arc : {0, 1}) {
    DrawBrandArc(dl, center, BRAND_EMBLEM_ARC_RADIUS * scale, half_stroke, arc, Col(color));
  }
  for (const float direction : {-1.f, 1.f}) {
    const float x0 = center.x + direction * BRAND_EMBLEM_BAR_INNER * scale;
    const float x1 = center.x + direction * BRAND_EMBLEM_BAR_OUTER * scale;
    AddAnalyticRoundedRectFilledGrad(dl, {std::min(x0, x1) - half_stroke, center.y - half_stroke},
                                         {std::max(x0, x1) + half_stroke, center.y + half_stroke},
                                         color, color, half_stroke, 142.f, std::min(half_stroke, 0.55f));
  }
  DrawAnalyticCircleFilledGrad(dl, center, BRAND_EMBLEM_DOT_RADIUS * scale, color, color, nullptr, 0.55f);
}

void DrawIslandButton(ImDrawList* dl, ImVec2 center, float radius, bool recessed, bool hovered,
                      const Palette& pal) {
  if (recessed) {
    DrawNeumoCircleRecessed(dl, center, radius, pal.recess_top, pal.recess_bot, pal);
  } else {
    DrawNeumoCircleRaised(dl, center, radius, hovered ? pal.ctrl_hv_top : pal.ctrl_top,
                              hovered ? pal.ctrl_hv_bot : pal.ctrl_bot, pal);
  }
}

void DrawSplitEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba col) {
  const auto pt = [&](float vx, float vy) -> ImVec2 {
    return {center.x + (vx - 8.f) * s, center.y + (vy - 8.f) * s};
  };
  dl->PathLineTo(pt(8.f, 3.2f));
  const float radius = 2.4f * s;
  const auto arc = QuarterCircleLut(std::max(4, ComputeAdaptiveCornerSegs(radius)));
  AppendQuarterCircle(dl, pt(11.4f, 5.6f), radius, arc, 1);
  AppendQuarterCircle(dl, pt(11.4f, 10.4f), radius, arc, 2);
  dl->PathLineTo(pt(8.f, 12.8f));
  dl->PathFillConvex(Col(col, 0.24f));
  AddSmoothRect(dl, pt(2.2f, 3.2f), pt(13.8f, 12.8f), Col(col), 2.4f * s, 12, 1.45f * s);
  dl->AddLine(pt(8.f, 1.6f), pt(8.f, 14.4f), Col(col), 1.6f * s);
  for (const auto p : {pt(8.f, 1.6f), pt(8.f, 14.4f)}) {
    DrawAnalyticCircleFilledGrad(dl, p, 0.8f * s, col, col);
  }
}

// Pure-vector 16x16 dock collapse/expand emblem for Top Island (scaled by s).
void DrawDockEmblem(ImDrawList* dl, ImVec2 center, float s, bool collapsed, ImU32 col) {
  const auto pt = [&](float vx, float vy) -> ImVec2 {
    return {center.x + (vx - 8.f) * s, center.y + (vy - 8.f) * s};
  };
  if (collapsed) {
    dl->AddRect(pt(2.f, 9.5f), pt(14.f, 13.5f), col, 1.8f * s, ImDrawFlags_RoundCornersAll, 1.3f * s);
    const std::array<ImVec2, 3> dn{pt(5.5f, 3.5f), pt(8.f, 6.0f), pt(10.5f, 3.5f)};
    dl->AddPolyline(dn.data(), static_cast<int>(dn.size()), col, ImDrawFlags_None, 1.5f * s);
  } else {
    dl->AddRectFilled(pt(vertical::DOCK_ICON_BAR_MIN_X, vertical::DOCK_ICON_BAR_MIN_Y),
                      pt(vertical::DOCK_ICON_BAR_MAX_X, vertical::DOCK_ICON_BAR_MAX_Y),
                      col, vertical::DOCK_ICON_BAR_ROUNDING * s, ImDrawFlags_RoundCornersAll);
    const std::array<ImVec2, 3> up{pt(5.4f, 5.8f), pt(8.f, 3.2f), pt(10.6f, 5.8f)};
    dl->AddPolyline(up.data(), static_cast<int>(up.size()), col, ImDrawFlags_None, vertical::DOCK_ICON_ARROW_STROKE * s);
  }
}

void DrawSwapSideEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color) {
  const ImU32 col = Col(color);
  const float u = (14.f * s) / 16.f;
  const float w = 1.35f * u;
  const auto pt = [&](float x, float y) -> ImVec2 { return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u}; };
  const std::array<ImVec2, 3> top{pt(3.f, 5.5f), pt(13.f, 5.5f), pt(10.6f, 3.1f)};
  const std::array<ImVec2, 3> bot{pt(13.f, 10.5f), pt(3.f, 10.5f), pt(5.4f, 12.9f)};
  dl->AddPolyline(top.data(), 3, col, ImDrawFlags_None, w);
  dl->AddPolyline(bot.data(), 3, col, ImDrawFlags_None, w);
}

void DrawPinEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color) {
  const ImU32 col = Col(color);
  const float u = (14.f * s) / 16.f;
  const float w = 1.35f * u;
  const auto pt = [&](float x, float y) -> ImVec2 { return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u}; };
  const std::array<ImVec2, 6> head{pt(5.5f, 3.f), pt(10.5f, 3.f), pt(9.7f, 7.2f),
                                   pt(11.7f, 9.f), pt(4.3f, 9.f), pt(6.3f, 7.2f)};
  dl->AddPolyline(head.data(), static_cast<int>(head.size()), col, ImDrawFlags_Closed, w);
  dl->AddLine(pt(8.f, 9.f), pt(8.f, 14.f), col, w);
}

void DrawCloseEmblem(ImDrawList* dl, ImVec2 center, float s, Rgba color) {
  const ImU32 col = Col(color);
  const float u = (14.f * s) / 16.f;
  const float w = 1.35f * u;
  const auto pt = [&](float x, float y) -> ImVec2 { return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u}; };
  dl->AddLine(pt(3.8f, 3.8f), pt(12.2f, 12.2f), col, w);
  dl->AddLine(pt(12.2f, 3.8f), pt(3.8f, 12.2f), col, w);
}

void DrawResetArcIcon(ImDrawList* dl, ImVec2 center, float size, Rgba color) {
  const ImU32 col = Col(color);
  const float u = size / 16.f;
  const float w = 1.55f * u;
  const auto pt = [&](float x, float y) -> ImVec2 { return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u}; };
  constexpr int kSegs = 20;
  std::array<ImVec2, kSegs + 1> arc{};
  const float start_rad = DegToRad(-152.f);
  const float sweep_rad = DegToRad(308.f);
  for (int i = 0; i <= kSegs; ++i) {
    const float a = start_rad + sweep_rad * (static_cast<float>(i) / static_cast<float>(kSegs));
    arc[static_cast<size_t>(i)] = pt(8.f + 5.0f * std::cos(a), 8.f + 5.0f * std::sin(a));
  }
  dl->AddPolyline(arc.data(), kSegs + 1, col, ImDrawFlags_None, w);
  const std::array<ImVec2, 3> head{pt(3.4f, 2.7f), pt(3.4f, 5.9f), pt(6.6f, 5.9f)};
  dl->AddPolyline(head.data(), 3, col, ImDrawFlags_None, w);
}

void DrawChevronIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color, bool up) {
  const ImU32 col = Col(color);
  const float u = 1.25f * s;
  const float w = std::max(1.1f, 1.35f * s);
  const float dy = up ? -1.5f * u : 1.5f * u;
  const std::array<ImVec2, 3> pts{
      ImVec2{center.x - 3.f * u, center.y - dy},
      ImVec2{center.x, center.y + dy},
      ImVec2{center.x + 3.f * u, center.y - dy},
  };
  dl->AddPolyline(pts.data(), 3, col, ImDrawFlags_None, w);
}

void DrawPencilIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color) {
  const ImU32 col = Col(color);
  const float u = (13.f * s) / 16.f;
  const float w = std::max(1.1f, 1.4f * u);
  const auto pt = [&](float x, float y) -> ImVec2 {
    return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u};
  };
  const std::array<ImVec2, 5> poly{
      pt(3.f, 13.f), pt(3.6f, 10.2f), pt(10.8f, 3.f), pt(13.f, 5.2f), pt(5.8f, 12.4f),
  };
  dl->AddPolyline(poly.data(), static_cast<int>(poly.size()), col, ImDrawFlags_Closed, w);
}

void DrawTrashIcon(ImDrawList* dl, ImVec2 center, float s, Rgba color) {
  const ImU32 col = Col(color);
  const float u = (13.f * s) / 16.f;
  const float w = std::max(1.1f, 1.4f * u);
  const auto pt = [&](float x, float y) -> ImVec2 {
    return {center.x + (x - 8.f) * u, center.y + (y - 8.f) * u};
  };
  dl->AddLine(pt(3.f, 4.6f), pt(13.f, 4.6f), col, w);
  const std::array<ImVec2, 4> lid{pt(6.2f, 4.4f), pt(6.2f, 2.8f), pt(9.8f, 2.8f), pt(9.8f, 4.4f)};
  dl->AddPolyline(lid.data(), static_cast<int>(lid.size()), col, ImDrawFlags_None, w);
  const std::array<ImVec2, 4> body{pt(4.4f, 4.8f), pt(5.f, 13.2f), pt(11.f, 13.2f), pt(11.6f, 4.8f)};
  dl->AddPolyline(body.data(), static_cast<int>(body.size()), col, ImDrawFlags_None, w);
}

// Pure-vector 15x15*scale icon for each of the 7 Home bottom navigation tabs (matching R24 SVG paths).
void DrawNavTabIcon(ImDrawList* dl, size_t tab_idx, ImVec2 center, float ui_scale, Rgba color) {
  const float s = (15.f * ui_scale) / 16.f;
  const ImU32 col = Col(color);
  const auto pt = [&](float x, float y) -> ImVec2 {
    return {center.x + (x - 8.f) * s, center.y + (y - 8.f) * s};
  };
  const auto line = [&](float x0, float y0, float x1, float y1, float width) {
    dl->AddLine(pt(x0, y0), pt(x1, y1), col, width * s);
  };
  switch (tab_idx) {
    case 0u:
      DrawLutCircle(dl, center, 5.6f * s, col, 1.5f * s);
      DrawLutCircle(dl, center, 2.3f * s, col);
      line(8.f, 2.4f, 8.f, 4.2f, 1.45f);
      break;
    case 1u: {
      const auto a = pt(8.f, 2.2f), b = pt(13.8f, 5.4f), c = pt(8.f, 8.6f), d = pt(2.2f, 5.4f);
      dl->AddQuadFilled(a, b, c, d, Col(color, 0.26f));
      dl->AddQuad(a, b, c, d, col, 1.4f * s);
      const std::array first{pt(2.6f, 8.6f), pt(8.f, 11.6f), pt(13.4f, 8.6f)};
      const std::array second{pt(2.6f, 11.4f), pt(8.f, 14.3f), pt(13.4f, 11.4f)};
      dl->AddPolyline(first.data(), 3, col, ImDrawFlags_None, 1.45f * s);
      dl->AddPolyline(second.data(), 3, col, ImDrawFlags_None, 1.45f * s);
      break;
    }
    case 2u: {
      const float radius = 5.6f * s;
      const auto arc = QuarterCircleLut(std::max(4, ComputeAdaptiveCornerSegs(radius)));
      AppendQuarterCircle(dl, center, radius, arc.first(arc.size() - 1u), 1);
      AppendQuarterCircle(dl, center, radius, arc, 2);
      dl->PathFillConvex(col);
      DrawLutCircle(dl, center, 5.6f * s, col, 1.45f * s);
      break;
    }
    case 3u:
      DrawLutCircle(dl, pt(8.f, 5.5f), 2.7f * s, Col(color, 0.22f));
      DrawLutCircle(dl, pt(8.f, 5.5f), 2.7f * s, col, 1.4f * s);
      dl->PathLineTo(pt(3.1f, 13.3f));
      dl->PathBezierCubicCurveTo(pt(3.7f, 10.6f), pt(5.6f, 9.4f), pt(8.f, 9.4f), 12);
      dl->PathBezierCubicCurveTo(pt(10.4f, 9.4f), pt(12.3f, 10.6f), pt(12.9f, 13.3f), 12);
      dl->PathStroke(col, ImDrawFlags_None, 1.5f * s);
      break;
    case 4u:
      DrawLutCircle(dl, center, 3.f * s, Col(color, 0.24f));
      DrawLutCircle(dl, center, 3.f * s, col, 1.4f * s);
      line(8.f, 1.7f, 8.f, 3.3f, 1.35f);
      line(8.f, 12.7f, 8.f, 14.3f, 1.35f);
      line(1.7f, 8.f, 3.3f, 8.f, 1.35f);
      line(12.7f, 8.f, 14.3f, 8.f, 1.35f);
      line(3.5f, 3.5f, 4.6f, 4.6f, 1.35f);
      line(11.4f, 11.4f, 12.5f, 12.5f, 1.35f);
      line(12.5f, 3.5f, 11.4f, 4.6f, 1.35f);
      line(4.6f, 11.4f, 3.5f, 12.5f, 1.35f);
      break;
    case 5u:
      DrawLutCircle(dl, pt(3.2f, 8.f), 2.f * s, col);
      for (const float y : {4.2f, 11.8f}) {
        DrawLutCircle(dl, pt(12.8f, y), 2.f * s, Col(color, 0.28f));
        DrawLutCircle(dl, pt(12.8f, y), 2.f * s, col, 1.35f * s);
        dl->AddBezierCubic(pt(7.4f, 8.f), pt(8.9f, 8.f), pt(9.2f, y), pt(10.7f, y), col, 1.4f * s, 12);
      }
      line(5.1f, 8.f, 7.4f, 8.f, 1.4f);
      break;
    default:
      line(2.6f, 5.2f, 4.1f, 5.2f, 1.45f);
      line(8.1f, 5.2f, 13.4f, 5.2f, 1.45f);
      line(2.6f, 10.8f, 8.2f, 10.8f, 1.45f);
      line(12.2f, 10.8f, 13.4f, 10.8f, 1.45f);
      DrawLutCircle(dl, pt(6.1f, 5.2f), 2.f * s, col, 1.45f * s);
      DrawLutCircle(dl, pt(10.2f, 10.8f), 2.f * s, col, 1.45f * s);
      break;
  }
}

void AddAnalyticRoundedRectFilledGrad(ImDrawList* dl, ImVec2 min, ImVec2 max, Rgba top, Rgba bottom,
                                      float rounding, float angle_deg, float fringe) {
  DrawAnalyticFill(dl, MakeRoundedContour(min, max, rounding), min, max, top, bottom, angle_deg, nullptr, fringe);
}

void DrawReshadeChassis(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, const Palette& pal) {
  const auto shape = MakeRoundedContour(min, max, rounding);
  const float sx = (max.x - min.x) / 488.f;
  if (sx <= 0.f || shape.count == 0) return;
  DrawAnalyticFill(dl, shape, min, max, pal.chassis_top, pal.chassis_bot, 148.f);

  static MeshCache<ChassisMeshKey, 1> cache;
  const auto key = MakeChassisMeshKey(dl, min, max, shape.radius, pal.geo_rgb, sx, sx);
  dl->PushClipRect(min, max, true);
  ReplayOrCaptureMesh(dl, cache, key, [&] {
    const auto pos = [&](float x, float y) -> ImVec2 { return {min.x + x * sx, min.y + y * sx}; };
    const float height = (max.y - min.y) / sx;
    const float corner = shape.radius / sx;
    const float style_alpha = ImGui::GetStyle().Alpha;
    const auto geo_color = [&](float alpha) { return ScaleAlpha(pal.geo_rgb, style_alpha * alpha).PackAbgr(); };

    // Tessellate the three SVG lobes in rows bounded by the disk and the rounded chassis.
    const auto lobe = [&](float cx, float cy, float radius, float focus_y, float peak, float mid, float edge) {
      const float top = std::max(0.f, cy - radius);
      const float bottom = std::min(height, cy + radius);
      if (top >= bottom) return;
      constexpr int columns = 10;
      constexpr int rows = 16;
      const auto row_directions = UnitCircleLut(rows * 2);
      const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
      dl->PrimReserve(rows * columns * 6, (rows + 1) * (columns + 1));
      const int base = static_cast<int>(dl->_VtxCurrentIdx);
      for (int row = 0; row <= rows; ++row) {
        // Cosine spacing gives finer resolution near the disk and rounded-window edges.
        const float y = std::lerp(top, bottom, 0.5f - 0.5f * row_directions[row].x);
        const float dy = y - cy;
        const float extent = std::sqrt(std::max(0.f, radius * radius - dy * dy));
        const float corner_dy = std::max(0.f, corner - std::min(y, height - y));
        const float inset = corner - std::sqrt(std::max(0.f, corner * corner - corner_dy * corner_dy));
        const float x0 = std::max(cx - extent, inset);
        const float x1 = std::max(x0, std::min(cx + extent, 488.f - inset));
        for (int col = 0; col <= columns; ++col) {
          const float x = std::lerp(x0, x1, static_cast<float>(col) / columns);
          const float t = std::min(1.f, std::hypot(x - cx, dy - focus_y * radius) / (1.2f * radius));
          const float alpha = t <= 0.70f ? std::lerp(peak, mid, t / 0.70f)
                                         : std::lerp(mid, edge, (t - 0.70f) / 0.30f);
          dl->PrimWriteVtx(pos(x, y), uv, geo_color(alpha));
        }
      }
      for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < columns; ++col) {
          const int a = base + row * (columns + 1) + col;
          WriteQuad(dl, a, a + 1, a + columns + 2, a + columns + 1);
        }
      }
    };
    lobe(96.f, -64.f, 188.f, 0.20f, 0.068f, 0.028f, 0.006f);
    lobe(176.f, -98.f, 196.f, 0.f, 0.034f, 0.034f, 0.034f);
    lobe(404.f, height + 10.f, 210.f, -0.20f, 0.062f, 0.025f, 0.005f);

    const auto stroke = [&](std::span<const ImVec2> points, ImDrawFlags flags) {
      const int first = dl->VtxBuffer.Size;
      dl->AddPolyline(points.data(), static_cast<int>(points.size()), IM_COL32_WHITE, flags, sx);
      for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        auto& v = dl->VtxBuffer[i];
        const float x = (v.pos.x - min.x) / sx;
        const float t = std::clamp(std::abs(x - 244.f) / 124.f, 0.f, 1.f);
        const float aa = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 255u) / 255.f;
        v.col = geo_color(aa * std::lerp(0.18f, 0.03f, t));
      }
    };
    constexpr int segments = 96;
    const auto ring = UnitCircleLut(segments);
    for (float x : {174.f, 314.f}) {
      std::array<ImVec2, segments> points{};
      for (int i = 0; i < segments; ++i) {
        points[i] = pos(x + 70.f * ring[i].x, 126.f + 70.f * ring[i].y);
      }
      stroke(points, ImDrawFlags_Closed);
    }
    const std::array axis{pos(78.f, 126.f), pos(120.f, 126.f), pos(244.f, 126.f),
                          pos(368.f, 126.f), pos(410.f, 126.f)};
    stroke(axis, ImDrawFlags_None);
    dl->AddLine(pos(244.f, 121.f), pos(244.f, 131.f), Col(pal.geo_rgb, 0.22f), sx);
  });

  DrawContourStrip<2>(dl, shape, [](ImVec2, int ring) {
    return std::pair{-static_cast<float>(ring), Rgba{8, 10, 14, 184}};
  });
  DrawReliefBevel(dl, shape, NeumoRelief::Card);
  dl->PopClipRect();
}

void DrawVerticalChassis(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, const Palette& pal,
                         float bg_alpha_top, float bg_alpha_bot, float geo_alpha,
                         float shadow_strength, bool draw_outer_shadow) {
  const float width = max.x - min.x;
  const float height = max.y - min.y;
  const auto shape = MakeRoundedContour(min, max, rounding);
  if (width <= 2.f || height <= 2.f || shape.count == 0) return;

  if (draw_outer_shadow && shadow_strength > 0.001f) {
    DrawReliefOuter(dl, shape, pal, shadow_strength, NeumoRelief::Floating);
  }

  const auto scale_fill = [](Rgba c, float alpha) -> Rgba {
    return c.WithAlpha(static_cast<uint8_t>(std::clamp(std::lround(255.f * std::clamp(alpha, 0.f, 1.f)), 0l, 255l)));
  };
  DrawAnalyticFill(dl, shape, min, max, scale_fill(pal.chassis_top, bg_alpha_top),
                   scale_fill(pal.chassis_bot, bg_alpha_bot), 148.f);

  const float s = g_current_ui_scale;
  const float eff_geo = std::clamp(geo_alpha, 0.f, 1.f);
  if (eff_geo > 0.005f) {
    static MeshCache<VerticalBackdropMeshKey, 4> vertical_cache;
    const auto anchors = vertical::ComputeVerticalBackdropAnchors(min.x, min.y, width, s);
    const auto draw = GetMeshDrawState(dl);
    const VerticalBackdropMeshKey key{
        .width = width,
        .height = height,
        .rounding = shape.radius,
        .geo_rgb = pal.geo_rgb.PackAbgr(),
        .geo_alpha_bits = std::bit_cast<uint32_t>(eff_geo),
        .ui_scale_bits = std::bit_cast<uint32_t>(s),
        .draw = draw,
        .line_uv = MeshLineUv(draw, anchors.scale_x, anchors.scale_x),
    };
    const auto build_backdrop = [&] {
      const float style_alpha = ImGui::GetStyle().Alpha * eff_geo;
      const auto sdf_clip_color = [&](ImVec2 p, float alpha) -> ImU32 {
        const float dist = SignedDistRoundedRect(p.x, p.y, min.x, min.y, max.x, max.y, shape.radius);
        const float edge_aa = std::clamp(-dist, 0.f, 1.f);
        return ScaleAlpha(pal.geo_rgb, style_alpha * alpha * edge_aa).PackAbgr();
      };
      const auto svg_pos = [&](float vx, float vy) -> ImVec2 {
        return {anchors.svg_origin_x + vx * anchors.scale_x, anchors.svg_origin_y + vy * anchors.scale_y};
      };

      // Top-anchored radial lobes matching RS_CHASSIS_GEO_SVG (viewBox 488x760 at 507x790 centered, top=0).
      const auto lobe = [&](float vcx, float vcy, float vr, float focus_y, float peak, float mid, float edge) {
        const float cx = anchors.svg_origin_x + vcx * anchors.scale_x;
        const float cy = anchors.svg_origin_y + vcy * anchors.scale_y;
        const float rx = vr * anchors.scale_x;
        const float ry = vr * anchors.scale_y;
        const float y_top = std::max(min.y, cy - ry);
        const float y_bot = std::min(max.y, cy + ry);
        if (y_top >= y_bot) return;
        constexpr int cols = 12;
        constexpr int rows = 18;
        const auto row_dirs = UnitCircleLut(rows * 2);
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        dl->PrimReserve(rows * cols * 6, (rows + 1) * (cols + 1));
        const int base = static_cast<int>(dl->_VtxCurrentIdx);
        for (int r = 0; r <= rows; ++r) {
          const float y = std::lerp(y_top, y_bot, 0.5f - 0.5f * row_dirs[r].x);
          const float ny = (y - cy) / std::max(1.f, ry);
          const float extent_x = rx * std::sqrt(std::max(0.f, 1.f - ny * ny));
          const float corner_dy = std::max(0.f, shape.radius - std::min(y - min.y, max.y - y));
          const float inset = shape.radius - std::sqrt(std::max(0.f, shape.radius * shape.radius - corner_dy * corner_dy));
          const float x0 = std::max(cx - extent_x, min.x + inset);
          const float x1 = std::max(x0, std::min(cx + extent_x, max.x - inset));
          for (int c = 0; c <= cols; ++c) {
            const float x = std::lerp(x0, x1, static_cast<float>(c) / static_cast<float>(cols));
            const float ux = (x - cx) / std::max(1.f, rx);
            const float uy = (y - cy) / std::max(1.f, ry) - focus_y;
            const float t = std::min(1.f, std::hypot(ux, uy) / 1.2f);
            const float a = t <= 0.70f ? std::lerp(peak, mid, t / 0.70f)
                                       : std::lerp(mid, edge, (t - 0.70f) / 0.30f);
            dl->PrimWriteVtx({x, y}, uv, sdf_clip_color({x, y}, a));
          }
        }
        for (int r = 0; r < rows; ++r) {
          for (int c = 0; c < cols; ++c) {
            const int a = base + r * (cols + 1) + c;
            WriteQuad(dl, a, a + 1, a + cols + 2, a + cols + 1);
          }
        }
      };
      lobe(96.f, -64.f, 188.f, 0.20f, 0.068f, 0.028f, 0.006f);
      lobe(176.f, -98.f, 196.f, 0.f, 0.034f, 0.034f, 0.034f);
      lobe(404.f, 770.f, 210.f, -0.20f, 0.062f, 0.025f, 0.005f);

      const auto stroke_twin = [&](std::span<const ImVec2> pts, ImDrawFlags flags) {
        const int first = dl->VtxBuffer.Size;
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), IM_COL32_WHITE, flags, anchors.scale_x);
        for (int i = first; i < dl->VtxBuffer.Size; ++i) {
          auto& v = dl->VtxBuffer[i];
          const float vx = (v.pos.x - anchors.svg_origin_x) / std::max(0.01f, anchors.scale_x);
          const float t = std::clamp(std::abs(vx - 244.f) / 124.f, 0.f, 1.f);
          const float aa = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 255u) / 255.f;
          v.col = sdf_clip_color(v.pos, aa * std::lerp(0.18f, 0.03f, t));
        }
      };
      constexpr int segments = 96;
      const auto ring = UnitCircleLut(segments);
      for (const float cx : {anchors.left_circle_cx, anchors.right_circle_cx}) {
        std::array<ImVec2, segments> pts{};
        for (int i = 0; i < segments; ++i) {
          pts[static_cast<size_t>(i)] = {cx + anchors.circle_rx * ring[i].x, anchors.circle_cy + anchors.circle_ry * ring[i].y};
        }
        stroke_twin(pts, ImDrawFlags_Closed);
      }
      const std::array<ImVec2, 5> axis{
          svg_pos(78.f, 126.f), svg_pos(120.f, 126.f), svg_pos(244.f, 126.f),
          svg_pos(368.f, 126.f), svg_pos(410.f, 126.f)};
      stroke_twin(axis, ImDrawFlags_None);
      const ImVec2 tick0{anchors.tick_x, anchors.tick_y0};
      const ImVec2 tick1{anchors.tick_x, anchors.tick_y1};
      dl->AddLine(tick0, tick1, sdf_clip_color(tick0, 0.22f), anchors.scale_x);
    };

    std::shared_ptr<const CachedMesh> cached;
    {
      const std::lock_guard lock(vertical_cache.mutex);
      if (const auto slot = vertical_cache.slots.Find(key)) cached = vertical_cache.meshes[*slot];
    }
    if (cached) {
      if (!ReplayTranslatedMesh(dl, *cached, min)) build_backdrop();
    } else {
      auto fresh = CaptureLocalMesh(dl, min, build_backdrop);
      if (fresh) {
        const std::lock_guard lock(vertical_cache.mutex);
        fresh.swap(vertical_cache.meshes[vertical_cache.slots.Insert(key)]);
      }
    }
  }

  if (bg_alpha_top >= 0.5f) {
    DrawReliefBevel(dl, shape, NeumoRelief::Card);
  } else {
    const uint8_t rim_a = bg_alpha_top >= 0.28f ? 11u : 8u;
    DrawContourStrip<2>(dl, shape, [rim_a](ImVec2 n, int ring) {
      return std::pair{-static_cast<float>(ring), Rgba{255u, 255u, 255u, static_cast<uint8_t>(std::lround(rim_a * std::max(0.f, ReliefLight(n))))}};
    });
  }
}

namespace {
NeumoRectMeshKey MakeNeumoRectKey(const ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding,
                                 Rgba top, Rgba bottom, Rgba hi, Rgba lo, float scale, uint8_t kind) {
  return {min.x, min.y, max.x, max.y, rounding, top.PackAbgr(), bottom.PackAbgr(), hi.PackAbgr(), lo.PackAbgr(),
          std::bit_cast<uint32_t>(scale), std::bit_cast<uint32_t>(g_current_ui_scale), kind, GetMeshDrawState(dl)};
}

MeshCache<NeumoRectMeshKey, 48> g_neumo_rect_meshes;

}  // namespace

void DrawNeumoRaised(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, Rgba top, Rgba bottom,
                     const Palette& palette, float shadow_scale, NeumoRelief relief) {
  const auto build = [&] {
    const auto shape = MakeRoundedContour(min, max, rounding);
    DrawReliefOuter(dl, shape, palette, shadow_scale, relief);
    DrawAnalyticFill(dl, shape, min, max, top, bottom, 142.f);
    DrawReliefBevel(dl, shape, relief);
  };
  if (relief != NeumoRelief::Control && relief != NeumoRelief::Card) {
    build();
    return;
  }
  const auto key = MakeNeumoRectKey(dl, min, max, rounding, top, bottom, palette.out_hi, palette.out_lo,
                                    shadow_scale, relief == NeumoRelief::Card ? 1u : 0u);
  ReplayOrCaptureMesh(dl, g_neumo_rect_meshes, key, build);
}

void DrawNeumoRecessed(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, Rgba top, Rgba bottom,
                       const Palette& palette, float depth_scale) {
  const auto key = MakeNeumoRectKey(dl, min, max, rounding, top, bottom, palette.recess_hi, palette.recess_lo,
                                    depth_scale, 2u);
  ReplayOrCaptureMesh(dl, g_neumo_rect_meshes, key, [&] {
    const auto shape = MakeRoundedContour(min, max, rounding);
    DrawAnalyticFill(dl, shape, min, max, top, bottom, 142.f);
    DrawReliefInset(dl, shape, palette, depth_scale);
  });
}

void DrawNeumoRaisedOutlineOnly(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding,
                                const Palette& palette, float shadow_scale, NeumoRelief relief) {
  const auto shape = MakeRoundedContour(min, max, rounding);
  DrawReliefOuter(dl, shape, palette, shadow_scale, relief);
  DrawReliefBevel(dl, shape, relief);
}

void DrawNeumoRecessedOutlineOnly(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding,
                                  const Palette& palette, float depth_scale) {
  const auto shape = MakeRoundedContour(min, max, rounding);
  DrawReliefInset(dl, shape, palette, depth_scale);
}

void DrawAnalyticCircleFilledGrad(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom, const Rgba* middle, float max_fringe) {
  DrawCircleFill(dl, MakeCircleContour(center, radius), center, top, bottom, middle, max_fringe);
}

void DrawNeumoCircleRaised(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                           const Palette& palette, const Rgba* middle) {
  DrawCircleRelief(dl, center, radius, top, bottom, palette, middle, false);
}

void DrawNeumoCircleRecessed(ImDrawList* dl, ImVec2 center, float radius, Rgba top, Rgba bottom,
                             const Palette& palette, const Rgba* middle) {
  DrawCircleRelief(dl, center, radius, top, bottom, palette, middle, true);
}

void DrawChassisShadow(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                       float shadow_strength, int corner_segs) {
  if (draw_list == nullptr || max.x <= min.x || max.y <= min.y) return;
  corner_segs = std::clamp(corner_segs, 6, 24);
  const float s = g_current_ui_scale;
  const float style_alpha = ImGui::GetStyle().Alpha;
  const float max_r = std::min(max.x - min.x, max.y - min.y) * 0.5f;
  const float r = std::clamp(rounding, 0.5f, std::max(0.5f, max_r - 0.05f));

  const float rim_a = 0.40f * style_alpha;
  const float strength = std::clamp(shadow_strength, 0.f, 1.25f);
  constexpr int kRings = 5;
  const int per_corner = corner_segs + 1;
  const int station_count = 4 * per_corner;
  draw_list->PrimReserve(station_count * (kRings - 1) * 6, station_count * kRings);

  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const auto base_vtx = static_cast<ImDrawIdx>(draw_list->_VtxCurrentIdx);

  const auto arc = QuarterCircleLut(corner_segs);
  const std::array<ImVec2, 4> centers{{
      {min.x + r, min.y + r},
      {max.x - r, min.y + r},
      {max.x - r, max.y - r},
      {min.x + r, max.y - r},
  }};
  for (int c = 0; c < 4; ++c) {
    for (const auto point : arc) {
      const auto [nx, ny] = RotateToCorner(point, c);
      const ImVec2 p{centers[c].x + nx * r, centers[c].y + ny * r};
      const float dir_spread = (11.f + 5.f * ny) * s;
      const float base_a = (0.19f + 0.09f * ny) * strength * style_alpha;

      const std::array<float, kRings> dists{
          0.f,
          1.f,
          1.f + dir_spread * 0.34f,
          1.f + dir_spread * 0.68f,
          1.f + dir_spread,
      };
      const std::array<float, kRings> alphas{
          rim_a,
          (strength > 0.001f) ? base_a : 0.f,
          base_a * 0.40f,
          base_a * 0.10f,
          0.f,
      };
      for (int ring = 0; ring < kRings; ++ring) {
        const uint8_t a_u8 = static_cast<uint8_t>(std::clamp(std::lround(alphas[ring] * 255.f), 0l, 255l));
        draw_list->PrimWriteVtx({p.x + nx * dists[ring], p.y + ny * dists[ring]}, uv, IM_COL32(0, 0, 0, a_u8));
      }
    }
  }

  for (int i = 0; i < station_count; ++i) {
    const int j = (i + 1 < station_count) ? (i + 1) : 0;
    const ImDrawIdx s0 = static_cast<ImDrawIdx>(base_vtx + i * kRings);
    const ImDrawIdx s1 = static_cast<ImDrawIdx>(base_vtx + j * kRings);
    for (int band = 0; band < kRings - 1; ++band) {
      const ImDrawIdx v00 = static_cast<ImDrawIdx>(s0 + band);
      const ImDrawIdx v01 = static_cast<ImDrawIdx>(s0 + band + 1);
      const ImDrawIdx v11 = static_cast<ImDrawIdx>(s1 + band + 1);
      const ImDrawIdx v10 = static_cast<ImDrawIdx>(s1 + band);
      draw_list->PrimWriteIdx(v00);
      draw_list->PrimWriteIdx(v01);
      draw_list->PrimWriteIdx(v11);
      draw_list->PrimWriteIdx(v00);
      draw_list->PrimWriteIdx(v11);
      draw_list->PrimWriteIdx(v10);
    }
  }
}

namespace {
void DrawChassisNeumoUnclipped(ImDrawList* dl, ImVec2 min, ImVec2 max, float radius,
                               Rgba top, Rgba bottom, float shadow_strength, bool deep_shadow) {
  const auto shape = MakeRoundedContour(min, max, radius);
  const auto relief = deep_shadow ? NeumoRelief::DeepFloating : NeumoRelief::Floating;
  DrawReliefOuter(dl, shape, CurrentPalette(), shadow_strength, relief, false);
  DrawAnalyticFill(dl, shape, min, max, top, bottom, 142.f);
  DrawReliefBevel(dl, shape, relief);
}

Rgba UnpackColor(uint32_t packed) noexcept {
  return {static_cast<uint8_t>(packed), static_cast<uint8_t>(packed >> 8u),
          static_cast<uint8_t>(packed >> 16u), static_cast<uint8_t>(packed >> 24u)};
}

}  // namespace

DockBackdropMeshKey MakeDockBackdropMeshKey(const ImDrawList* dl, ImVec2 min, ImVec2 max, float radius,
    const Palette& palette, float line_width, float ring_width, float shadow_strength, bool deep_shadow) {
  const auto draw = GetMeshDrawState(dl);
  return {min.x, min.y, max.x, max.y, radius, std::bit_cast<uint32_t>(g_current_ui_scale),
          palette.chassis_top.PackAbgr(), palette.chassis_bot.WithAlpha(palette.chassis_top.a).PackAbgr(),
          palette.geo_rgb.PackAbgr(), std::bit_cast<uint32_t>(shadow_strength), deep_shadow, draw,
          MeshLineUv(draw, line_width, ring_width)};
}

void ReplayOrCaptureDockBackdropMesh(ImDrawList* dl, const DockBackdropMeshKey& key,
                                     const void* motif, void (*draw_motif)(const void*)) {
  const ImVec2 min{key.min_x, key.min_y};
  const ImVec2 max{key.max_x, key.max_y};
  const auto chassis = [&] {
    DrawChassisNeumoUnclipped(dl, SnapPos(min), SnapPos(max), key.radius,
                              UnpackColor(key.chassis_top_packed), UnpackColor(key.chassis_bot_packed),
                              std::bit_cast<float>(key.shadow_strength_bits), key.deep_shadow);
  };
  // Chassis shadows extend outside the dock. The motif still needs the original
  // intersected scissor for triangles whose visible portion reaches the edge.
  static MeshCache<DockBackdropMeshKey, 1> chassis_cache;
  static MeshCache<DockBackdropMeshKey, 1> motif_cache;
  dl->PushClipRect({0.f, 0.f}, ImGui::GetIO().DisplaySize, false);
  ReplayOrCaptureMesh(dl, chassis_cache, key, chassis);
  dl->PopClipRect();
  dl->PushClipRect(min, max, true);
  ReplayOrCaptureMesh(dl, motif_cache, key, [&] { draw_motif(motif); }, true);
  dl->PopClipRect();
}

void DrawChassis(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                 Rgba bg_override, float shadow_strength, bool deep_shadow) {
  if (draw_list == nullptr) return;
  min = SnapPos(min);
  max = SnapPos(max);
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (g_visual_style == VisualStyle::NeumoDark) {
    const Palette& pal = CurrentPalette();
    draw_list->PushClipRect({0.f, 0.f}, display, false);
    DrawChassisNeumoUnclipped(draw_list, min, max, rounding, pal.chassis_top.WithAlpha(bg_override.a),
                              pal.chassis_bot.WithAlpha(bg_override.a), shadow_strength, deep_shadow);
    draw_list->PopClipRect();
    return;
  }
  draw_list->PushClipRect({0.f, 0.f}, {std::max(1.f, display.x), std::max(1.f, display.y)}, false);
  DrawChassisShadow(draw_list, min, max, rounding, shadow_strength, 20);
  draw_list->PopClipRect();

  AddSmoothRectFilled(draw_list, min, max, Col(bg_override), rounding, 20);
  // Zero-clip straight top-segment 1px specular sheen (never enters rounded corner arcs).
  if (max.x - min.x > 2.f * rounding + 4.f) {
    draw_list->AddRectFilled({min.x + rounding, min.y}, {max.x - rounding, min.y + 1.f},
                             Col(COL_CHASSIS_TOP_SHEEN));
  }
}

void DrawChassisOutlineOnly(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                            float shadow_strength, bool deep_shadow) {
  if (draw_list == nullptr) return;
  min = SnapPos(min);
  max = SnapPos(max);
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const auto shape = MakeRoundedContour(min, max, rounding);
  const auto relief = deep_shadow ? NeumoRelief::DeepFloating : NeumoRelief::Floating;
  draw_list->PushClipRect({0.f, 0.f}, display, false);
  DrawReliefOuter(draw_list, shape, CurrentPalette(), shadow_strength, relief, false);
  DrawReliefBevel(draw_list, shape, relief);
  draw_list->PopClipRect();
}

ImVec2 ComputeOpticalTooltipPos(ImVec2 box_size, ImVec2 display_size, const OpticalTooltipRequest& req, float ui_scale) noexcept {
  const TooltipPlacementInput input{
      .anchor_min = {req.anchor_min.x, req.anchor_min.y},
      .anchor_max = {req.anchor_max.x, req.anchor_max.y},
      .dock = req.dock,
      .surface_min = {req.surface_min.x, req.surface_min.y},
      .surface_max = {req.surface_max.x, req.surface_max.y},
      .popup_top_y = req.popup_top_y,
  };
  const Vec2f pos = ComputeOpticalTooltipPosPure(
      {box_size.x, box_size.y}, {display_size.x, display_size.y}, input, ui_scale);
  return {pos.x, pos.y};
}

ImVec2 ComputeComboPopupPos(ImVec2 anchor_min, ImVec2 anchor_max, ImVec2 pop_size,
                            ImVec2 display_size, bool open_upward, float ui_scale) noexcept {
  const Vec2f pos = ComputeComboPopupPosPure(
      {anchor_min.x, anchor_min.y}, {anchor_max.x, anchor_max.y},
      {pop_size.x, pop_size.y}, {display_size.x, display_size.y}, open_upward, ui_scale);
  return {pos.x, pos.y};
}

void OpticalTooltipQueue::Push(OpticalTooltipRequest request) {
  if (request.line1.empty()) return;
  if (request.anchor_id == 0u) {
    request.anchor_id = ComputeAnchorHash(request);
  }
  pending_ = true;
  current_ = std::move(request);
}

void OpticalTooltipQueue::Clear() noexcept {
  pending_ = false;
  current_ = {};
}

void OpticalTooltipQueue::Flush(const Palette& palette, TooltipDwellTracker* dwell, bool suppress, float dt_sec) {
  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  TooltipDwellState dwell_state{.visible = true, .alpha = 1.f, .offset_y_px = 0.f};
  if (pending_ && current_.immediate_warning && !current_.line1.empty()) {
    dwell_state = {.visible = true, .alpha = 1.f, .offset_y_px = 0.f};
  } else if (dwell != nullptr) {
    dwell_state = dwell->Update(pending_ && !current_.line1.empty(), current_.anchor_id, dt_sec, suppress, s);
    if (!dwell_state.visible || dwell_state.alpha <= 0.002f) {
      Clear();
      return;
    }
  } else if (!pending_ || current_.line1.empty() || suppress) {
    Clear();
    return;
  }

  const FontScope font(13.f);
  const ImVec2 pad{std::round(14.f * s), std::round(9.f * s)};
  const float line_gap = std::round(4.f * s);
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const float margin = std::round(14.f * s);
  const float max_box_w = (display.x > margin * 2.f + 40.f)
      ? std::round(std::min(std::round(428.f * s), display.x - margin * 2.f))
      : std::round(428.f * s);
  const float max_wrap = std::max(std::round(80.f * s), max_box_w - pad.x * 2.f);

  const ImVec2 sz1 = ImGui::CalcTextSize(current_.line1.c_str(), nullptr, false, max_wrap);
  const bool has_l2 = !current_.line2.empty();
  const ImVec2 sz2 = has_l2 ? ImGui::CalcTextSize(current_.line2.c_str(), nullptr, false, max_wrap) : ImVec2{0.f, 0.f};

  const float content_w = std::max(sz1.x, sz2.x);
  const float content_h = sz1.y + (has_l2 ? (line_gap + sz2.y) : 0.f);
  const ImVec2 box_size{
      std::round(std::min(max_box_w, content_w + pad.x * 2.f)),
      std::round(content_h + pad.y * 2.f + std::round(1.f * s)),
  };

  ImVec2 pos = ComputeOpticalTooltipPos(box_size, display, current_, s);
  pos.y = std::round(pos.y + dwell_state.offset_y_px);
  const ImVec2 box_max{pos.x + box_size.x, pos.y + box_size.y};
  const float tip_r = std::round(10.f * s);

  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * dwell_state.alpha);
  DrawOnForegroundOverlay("##calibra_opt_tip_overlay", [&](ImDrawList* dl) {
    if (neumo) {
      DrawNeumoRaised(dl, pos, box_max, 12.f * s, palette.tip_top.WithAlpha(214u), palette.tip_bot.WithAlpha(219u),
                      palette, 0.7f, NeumoRelief::Floating);
    } else {
      DrawChassisShadow(dl, pos, box_max, tip_r, 0.70f, 12);
      AddSmoothRectFilled(dl, pos, box_max, Col(COL_TOOLTIP_BG), tip_r, 12);
      if (box_max.x - pos.x > 2.f * tip_r + 4.f) {
        dl->AddRectFilled({pos.x + tip_r, pos.y}, {box_max.x - tip_r, pos.y + 1.f},
                          Col(COL_CHASSIS_TOP_SHEEN));
      }
    }

    dl->AddText(nullptr, 0.f, SnapPos(pos.x + pad.x, pos.y + pad.y), Col(neumo ? palette.ink : COL_TEXT_PRIMARY),
                current_.line1.c_str(), nullptr, max_wrap);
    if (has_l2) {
      const ImU32 sub_col = Col(neumo ? (current_.line2_warning ? palette.ac_hi : palette.ink2) :
                                 (current_.line2_warning ? palette.opt_txt : COL_TEXT_SECONDARY));
      dl->AddText(nullptr, 0.f, SnapPos(pos.x + pad.x, pos.y + pad.y + sz1.y + line_gap), sub_col,
                  current_.line2.c_str(), nullptr, max_wrap);
    }
  });
  ImGui::PopStyleVar(1);
  Clear();
}

namespace {
const char* InlineFloatFormat(int decimals) {
  return decimals >= 3 ? "%.3f" : decimals == 2 ? "%.2f" : decimals == 1 ? "%.1f" : "%.0f";
}

bool DrawInlineNumber(const char* id, bool neumo, float* value, std::array<char, 32>& text,
                      const char* format, float width, float height, const Palette& palette) {
  const float s = g_current_ui_scale;
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::round(6.f * s));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, neumo ? 0u : Col({10, 12, 16, 255}));
  ImGui::PushStyleColor(ImGuiCol_Text, Col(neumo ? palette.ink : palette.opt_txt));
  constexpr auto flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
  bool enter;
  if (neumo) {
    const float pad_x = std::floor(std::max(4.f * s, (width - ImGui::CalcTextSize(text.data()).x) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {pad_x, std::max(0.f, (height - ImGui::GetFontSize()) * 0.5f)});
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, Col(palette.ac_hi));
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Col(palette.ac_hi.WithAlpha(64u)));
    enter = ImGui::InputText(id, text.data(), text.size(), flags | ImGuiInputTextFlags_CharsDecimal);
    char* end = nullptr;
    const float parsed = std::strtof(text.data(), &end);
    *value = end != text.data() && *end == '\0' ? parsed : std::numeric_limits<float>::quiet_NaN();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
  } else {
    enter = ImGui::InputScalar(id, ImGuiDataType_Float, value, nullptr, nullptr, format, flags);
  }
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar();
  return enter;
}

void DrawKnobHalo(ImDrawList* dl, ImVec2 center, float inner, float outer, Rgba color, uint8_t mid_alpha) {
  const auto shape = MakeCircleContour(center, inner);
  DrawContourStrip<3>(dl, shape, [&](ImVec2, int ring) {
    constexpr std::array stops{0.f, 0.48f, 1.f};
    const std::array<uint8_t, 3> alpha{color.a, mid_alpha, 0u};
    return std::pair{(outer - inner) * stops[ring], color.WithAlpha(alpha[ring])};
  });
}

void DrawKnobRim(ImDrawList* dl, const RoundedContour& shape, float width, Rgba top, Rgba middle, Rgba bottom) {
  DrawContourStripPrepared<2>(dl, shape, [&](ImVec2 n) {
    const float light = ReliefLight(n);
    const auto color = light > 0.f ? BlendRgba(middle, top, light) : BlendRgba(middle, bottom, -light);
    return [width, color](int ring) { return std::pair{-width * static_cast<float>(ring), color}; };
  });
}

template <size_t Count>
const std::array<Vec2f, Count>& KnobDotDirections() {
  static const auto directions = [] {
    std::array<Vec2f, Count> values{};
    for (size_t i = 0; i < Count; ++i) {
      const float u = static_cast<float>(i) / static_cast<float>(Count - 1u);
      const float angle = DegToRad(KNOB_START_DEG + KNOB_SPAN_DEG * u);
      values[i] = {std::cos(angle), std::sin(angle)};
    }
    return values;
  }();
  return directions;
}

struct PositionedKnobBodyKey {
  KnobBodyMeshKey body;
  float center_x, center_y;

  friend bool operator==(const PositionedKnobBodyKey&, const PositionedKnobBodyKey&) = default;
};

void DrawLargeKnobBody(ImDrawList* dl, ImVec2 center, float s, const Palette& pal, bool active) {
  const auto top = active ? pal.ctrl_hv_top : pal.knob_cap_top;
  const auto cradle = MakeCircleContour(center, 39.2f * s);
  DrawCircleFill(dl, cradle, center, pal.knob_cradle_lo, pal.knob_cradle_hi, &pal.card_bot);
  DrawKnobRim(dl, cradle, 1.f, {4, 7, 10, 87}, {0, 0, 0, 0}, {255, 255, 255, 17});
  DrawKnobHalo(dl, {center.x - 4.f * s, center.y - 4.f * s}, 28.8f * 0.52f * s, 35.3f * s,
               {255, 255, 255, 19}, 5u);
  DrawKnobHalo(dl, {center.x + 4.5f * s, center.y + 5.5f * s}, 28.8f * 0.45f * s, 36.8f * s,
               {4, 6, 10, 148}, 61u);
  const auto cap = MakeCircleContour(center, 28.8f * s);
  DrawCircleFill(dl, cap, center, top, pal.knob_cap_bot, &pal.knob_cap_mid);
  DrawKnobRim(dl, cap, 1.f, {255, 255, 255, 33}, {255, 255, 255, 5}, {0, 0, 0, 66});
}

void DrawMaterialKnobPrimitives(ImDrawList* dl, ImVec2 center, float s, float ratio, const Palette& pal,
                      bool mini, bool active, const KnobBodyMeshKey& body_key) {
  const std::span<const Vec2f> directions = mini ? std::span<const Vec2f>(KnobDotDirections<MINI_KNOB_DOT_COUNT>())
                                                 : std::span<const Vec2f>(KnobDotDirections<KNOB_DOT_COUNT>());
  const size_t count = directions.size();
  const float orbit = (mini ? 13.8f : 47.5f) * s;
  if (mini) {
    DrawNeumoCircleRecessed(dl, center, 17.f * s, pal.recess_top, pal.recess_bot, pal);
  }
  for (size_t i = 0; i < count; ++i) {
    const auto dot = ComputeKnobDotSample(i, count, ratio, mini ? 0.72f : 1.f, mini ? 0.55f : 1.15f,
                                          mini ? 0.f : 0.3f);
    const auto [x, y] = directions[i];
    const Rgba col = !dot.lit ? pal.knob_dot_off : dot.is_head ? pal.ac_hot : LerpRgb(pal.ac_lo, pal.ac_hi, dot.lit_t);
    DrawAnalyticCircleFilledGrad(dl, {center.x + x * orbit, center.y + y * orbit},
                                 dot.radius_px * s, col, col);
  }
  const auto top = active ? pal.ctrl_hv_top : pal.knob_cap_top;
  if (mini) {
    const auto cap = MakeCircleContour(center, 9.f * s);
    DrawCircleFill(dl, cap, center, top, pal.knob_cap_bot);
    DrawKnobRim(dl, cap, 0.8f * s, {255, 255, 255, 26}, {255, 255, 255, 0}, {255, 255, 255, 0});
  } else {
    // Keep the original screen-space float arithmetic on a body miss.
    static MeshCache<PositionedKnobBodyKey, 8> bodies;
    ReplayOrCaptureMesh(dl, bodies, PositionedKnobBodyKey{body_key, center.x, center.y},
                        [&] { DrawLargeKnobBody(dl, center, s, pal, active); });
  }
  const auto [x, y] = SampleUnitDirection(ComputeKnobAngleRad(ratio));
  const Rgba pointer = ratio > 0.004f ? pal.ac_hi : pal.ink3;
  if (mini) {
    DrawAnalyticCircleFilledGrad(dl, {center.x + x * 5.6f * s, center.y + y * 5.6f * s}, 1.35f * s, pointer, pointer);
  } else {
    const ImVec2 base{center.x + x * 18.8f * s, center.y + y * 18.8f * s};
    dl->AddTriangleFilled({center.x + x * 23.6f * s, center.y + y * 23.6f * s},
                          {base.x - y * 2.4f * s, base.y + x * 2.4f * s},
                          {base.x + y * 2.4f * s, base.y - x * 2.4f * s}, Col(pointer));
  }
}

void DrawMaterialKnob(ImDrawList* dl, ImVec2 center, float s, float ratio, const Palette& pal,
                      bool mini, bool active) {
  const KnobBodyMeshKey body{
      std::bit_cast<uint32_t>(s), std::bit_cast<uint32_t>(g_current_ui_scale), static_cast<uint32_t>(pal.id),
      mini, active, GetMeshDrawState(dl),
      {pal.knob_cradle_lo.PackAbgr(), pal.knob_cradle_hi.PackAbgr(), pal.card_bot.PackAbgr(),
       pal.knob_cap_top.PackAbgr(), pal.knob_cap_mid.PackAbgr(), pal.knob_cap_bot.PackAbgr(),
       pal.ctrl_hv_top.PackAbgr(), pal.recess_top.PackAbgr(), pal.recess_bot.PackAbgr(),
       pal.recess_hi.PackAbgr(), pal.recess_lo.PackAbgr()}};
  const KnobMeshKey key{center.x, center.y, std::bit_cast<uint32_t>(ratio), body,
      {pal.knob_dot_off.PackAbgr(), pal.ac_hot.PackAbgr(), pal.ac_lo.PackAbgr(),
       pal.ac_hi.PackAbgr(), pal.ink3.PackAbgr()}};
  static MeshCache<KnobMeshKey, 16> knobs;
  ReplayOrCaptureMesh(dl, knobs, key, [&] { DrawMaterialKnobPrimitives(dl, center, s, ratio, pal, mini, active, body); });
}

}  // namespace

WidgetResult LuminousRing(const RingSpec& spec, float* value, const Palette& palette) {
  WidgetResult res;
  if (value == nullptr) return res;

  ImGui::PushID(spec.id ? spec.id : (spec.label ? spec.label : "ring"));
  ImGui::BeginGroup();

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  const float diameter = spec.diameter;
  const float knob_s = std::min(s, diameter / 118.f);
  const float stage_h = neumo ? std::round(112.f * knob_s) : diameter;
  const float radius = (diameter < 86.f * s ? 30.2f : 37.2f) * s;
  const ImVec2 sock_pos = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 sock_max{sock_pos.x + diameter, sock_pos.y + stage_h};
  const ImVec2 center{sock_pos.x + diameter * 0.5f, sock_pos.y + (neumo ? 58.f * knob_s : diameter * 0.5f)};
  const ImGuiID widget_id = ImGui::GetID("##ring_hit");
  const void* ctx_owner = CurrentImGuiContextOwner();
  bool editing = false;
  if (!WidgetOwnerMatches(ctx_owner) || g_active_edit_id_fast.load(std::memory_order_acquire) != 0u) {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx != ctx_owner) {
      g_widget_state.ResetFor(ctx_owner);
    }
    editing = (g_widget_state.active_edit_id == widget_id && !spec.disabled);
  }

  ImGui::BeginDisabled(spec.disabled);

  if (!editing) {
    ImGui::SetCursorScreenPos(sock_pos);
    ImGui::InvisibleButton("##ring_hit", {diameter, neumo ? stage_h + 32.f * s : diameter}, ImGuiButtonFlags_None);
  } else {
    ImGui::Dummy({diameter, stage_h});
  }

  const bool hovered = !editing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool active = !editing && !spec.disabled && ImGui::IsItemActive();
  if (neumo && !spec.disabled && (hovered || active)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

  if (!spec.disabled && !editing) {
    if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || (ImGui::GetIO().KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left, false)))) {
      std::lock_guard<std::mutex> lock(g_widget_state_mutex);
      if (g_widget_state.owner_ctx != ctx_owner) {
        g_widget_state.ResetFor(ctx_owner);
      }
      g_widget_state.SetEdit(widget_id);
      g_widget_state.active_edit_buf = *value;
      if (neumo) std::snprintf(g_widget_state.active_edit_text.data(), g_widget_state.active_edit_text.size(),
                               InlineFloatFormat(spec.decimals), *value);
      g_widget_state.just_opened_edit = true;
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
      if (*value != spec.default_val) {
        *value = spec.default_val;
        res.changed = true;
      }
      res.reset = true;
    } else if (active) {
      res.active_hold = true;
      g_any_continuous_drag = true;
      const ImVec2 delta = ImGui::GetIO().MouseDelta;
      const float move = delta.x - delta.y;
      if (move != 0.f) {
        const float fine = ImGui::GetIO().KeyShift ? 0.25f : 1.f;
        const float step = (spec.slider_max - spec.min_val) * (move / (145.f * s)) * fine;
        const float updated = std::clamp(*value + step, spec.min_val, spec.slider_max);
        if (updated != *value) {
          *value = updated;
          res.changed = true;
        }
      }
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (hovered && ImGui::GetIO().MouseWheel != 0.f) {
      const float dir = (ImGui::GetIO().MouseWheel > 0.f) ? 1.f : -1.f;
      const float step = (spec.slider_max - spec.min_val) * 0.02f * dir;
      const float updated = std::clamp(*value + step, spec.min_val, spec.slider_max);
      if (updated != *value) {
        *value = updated;
        res.changed = true;
      }
    }
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const Rgba sock_bg = spec.disabled ? COL_RING_SOCKET
      : active                       ? COL_RING_SOCKET_DRAG
      : hovered                      ? COL_RING_SOCKET_HOVER
                                     : COL_RING_SOCKET;
  if (!neumo) DrawLutCircle(dl, center, diameter * 0.5f, Col(sock_bg), 0.f, 96);
  if (spec.disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.36f);
  }
  const float ratio = RingRatioFromValue(*value, spec.min_val, spec.slider_max);
  if (neumo) {
    DrawMaterialKnob(dl, center, knob_s, ratio, palette, false, active);
  } else {
    DrawRingGeometry(dl, center, radius, spec.thickness, ratio, palette, 96, 24);
  }

  const auto meta_y = sock_max.y + std::round(10.f * s);
  const float meta_gap = std::round(7.f * s);
  const auto meta_label = spec.label != nullptr ? spec.label : "";
  if (neumo) {
    const FontScope font(13.f);
    const ImVec2 label_size = ImGui::CalcTextSize(meta_label);
    std::array<char, 32> readout_buf;
    const auto readout = FormatFloatReadoutInto(readout_buf, *value, spec.decimals, ViewOrEmpty(spec.unit), false, {});
    const auto* readout_end = readout.data() + readout.size();
    const float text_w = ImGui::CalcTextSize(readout.data(), readout_end).x;
    const float shown_w = std::max(24.f * s, text_w);
    const float value_w = editing ? std::round(50.f * s) : shown_w;
    const float left = center.x - (label_size.x + meta_gap + value_w) * 0.5f;
    dl->AddText(SnapPos(left, meta_y), Col(hovered || active ? palette.ink : palette.ink2), meta_label);
    if (!editing) {
      const float x = left + label_size.x + meta_gap + shown_w - text_w;
      dl->AddText(SnapPos(x, meta_y), Col(hovered || active ? palette.ac_hi : palette.ink), readout.data(), readout_end);
    }
  }

  float edit_bottom = meta_y;
  if (editing) {
    float edit_buf = *value;
    std::array<char, 32> edit_text{};
    bool just_opened = false;
    {
      std::lock_guard<std::mutex> lock(g_widget_state_mutex);
      if (g_widget_state.owner_ctx == ctx_owner && g_widget_state.active_edit_id == widget_id) {
        edit_buf = g_widget_state.active_edit_buf;
        edit_text = g_widget_state.active_edit_text;
        just_opened = std::exchange(g_widget_state.just_opened_edit, false);
      }
    }
    const float edit_w = std::round((neumo ? 50.f : 54.f) * s);
    const float edit_h = std::round((neumo ? 23.f : 25.f) * s);
    std::optional<FontScope> edit_font;
    if (neumo) edit_font.emplace(13.f);
    const ImVec2 label_size = ImGui::CalcTextSize(meta_label);
    const ImVec2 edit_pos = neumo
        ? SnapPos(center.x + (label_size.x + meta_gap - edit_w) * 0.5f, meta_y - (edit_h - label_size.y) * 0.5f)
        : SnapPos(center.x - edit_w * 0.5f, center.y - edit_h * 0.5f);
    edit_bottom = edit_pos.y + edit_h;
    ImGui::SetCursorScreenPos(edit_pos);
    ImGui::SetNextItemWidth(edit_w);
    if (just_opened) {
      ImGui::SetKeyboardFocusHere(0);
    }
    if (neumo) {
      DrawNeumoRecessed(dl, edit_pos, {edit_pos.x + edit_w, edit_bottom}, 6.f * s,
                         palette.groove_top, palette.groove_bot, palette);
    }
    const bool enter = DrawInlineNumber("##ring_edit", neumo, &edit_buf, edit_text,
                                        InlineFloatFormat(spec.decimals), edit_w, edit_h, palette);
    const bool commit = enter || ImGui::IsItemDeactivatedAfterEdit();
    const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || (ImGui::IsItemDeactivated() && !commit);
    {
      std::lock_guard<std::mutex> lock(g_widget_state_mutex);
      if (g_widget_state.owner_ctx != ctx_owner) {
        g_widget_state.ResetFor(ctx_owner);
      } else if (commit) {
        if (std::isfinite(edit_buf)) {
          const float clamped = std::clamp(edit_buf, spec.min_val, spec.manual_max);
          if (clamped != *value) {
            *value = clamped;
            res.changed = true;
          }
        }
        g_widget_state.SetEdit(0u);
      } else if (cancel) {
        g_widget_state.SetEdit(0u);
      } else if (g_widget_state.active_edit_id == widget_id) {
        g_widget_state.active_edit_buf = edit_buf;
        g_widget_state.active_edit_text = edit_text;
      }
    }
    ImGui::SetCursorScreenPos({sock_pos.x, sock_max.y});
  } else if (!neumo) {
    const FontScope num_font(diameter < 86.f * s ? 20.f : 21.f);
    std::array<char, 32> readout_buf;
    const auto num_txt = FormatFloatReadoutInto(readout_buf, *value, spec.decimals, ViewOrEmpty(spec.unit), false, {});
    const auto* num_end = num_txt.data() + num_txt.size();
    const ImVec2 tsz = ImGui::CalcTextSize(num_txt.data(), num_end);
    const ImU32 num_col = Col(active ? palette.opt_txt : COL_TEXT_PRIMARY);
    dl->AddText(SnapPos(center.x - tsz.x * 0.5f, center.y - tsz.y * 0.5f + 1.f * s), num_col, num_txt.data(), num_end);
  }

  if (!neumo && spec.label != nullptr && spec.label[0] != '\0') {
    const FontScope lbl_font(13.f);
    const ImVec2 lsz = ImGui::CalcTextSize(spec.label, nullptr, false, -1.f);
    const float lbl_y = sock_max.y + std::round(9.f * s);
    const float lbl_x = center.x - lsz.x * 0.5f;
    const ImU32 lbl_col = Col((hovered || active) ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY);
    dl->AddText(SnapPos(lbl_x, lbl_y), lbl_col, spec.label);
    ImGui::SetCursorScreenPos({sock_pos.x, lbl_y + lsz.y});
    ImGui::Dummy({diameter, 1.f});
  }

  if (spec.disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::EndDisabled();
  if (neumo && editing) {
    ImGui::SetCursorScreenPos({sock_pos.x, edit_bottom});
    ImGui::Dummy({diameter, 1.f});
  }
  ImGui::EndGroup();

  res.hovered = hovered;
  res.rect_min = ImGui::GetItemRectMin();
  res.rect_max = ImGui::GetItemRectMax();
  ImGui::PopID();
  return res;
}

WidgetResult TopMiniRing(const char* id, float* value, float min_val, float slider_max, float default_val,
                         const Palette& palette, float socket_size, float ring_diameter) {
  WidgetResult res;
  if (value == nullptr) return res;

  const float s = g_current_ui_scale;
  ImGui::PushID(id ? id : "top_mini_ring");
  const ImVec2 pos = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 center{pos.x + socket_size * 0.5f, pos.y + socket_size * 0.5f};

  ImGui::SetCursorScreenPos(pos);
  ImGui::InvisibleButton("##mini_hit", {socket_size, socket_size}, ImGuiButtonFlags_None);
  const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  const bool active = ImGui::IsItemActive();
  if (g_visual_style == VisualStyle::NeumoDark && (hovered || active)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
    if (*value != default_val) {
      *value = default_val;
      res.changed = true;
    }
    res.reset = true;
  } else if (active) {
    res.active_hold = true;
    g_any_continuous_drag = true;
    const float move = ImGui::GetIO().MouseDelta.x - ImGui::GetIO().MouseDelta.y;
    if (move != 0.f) {
      const float step = (slider_max - min_val) * (move * 0.7f / (100.f * s));
      const float updated = std::clamp(*value + step, min_val, slider_max);
      if (updated != *value) {
        *value = updated;
        res.changed = true;
      }
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  } else if (hovered && ImGui::GetIO().MouseWheel != 0.f) {
    const float dir = (ImGui::GetIO().MouseWheel > 0.f) ? 1.f : -1.f;
    const float step = (slider_max - min_val) * 0.02f * dir;
    const float updated = std::clamp(*value + step, min_val, slider_max);
    if (updated != *value) {
      *value = updated;
      res.changed = true;
    }
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float ratio = RingRatioFromValue(*value, min_val, slider_max);
  if (g_visual_style == VisualStyle::NeumoDark) {
    DrawMaterialKnob(dl, center, socket_size / 34.f, ratio, palette, true, active);
  } else {
    DrawLutCircle(dl, center, socket_size * 0.5f, Col(hovered || active ? COL_GROOVE_HOVER : COL_TRACK_BG), 0.f, 64);
    DrawRingGeometry(dl, center, 11.6f * s, 3.1f * s, ratio, palette, 64, 24);
  }
  (void)ring_diameter;

  res.hovered = hovered;
  res.rect_min = ImGui::GetItemRectMin();
  res.rect_max = ImGui::GetItemRectMax();
  ImGui::PopID();
  return res;
}

WidgetResult SilkTrack(const SilkTrackSpec& spec, float* value, const Palette& palette) {
  WidgetResult res;
  if (value == nullptr) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(spec.id ? spec.id : (spec.label ? spec.label : "silk"));
  const float avail_w = std::max(std::round(80.f * s), spec.width > 0.f ? spec.width : TrayContentAvailX());
  const bool has_label = (spec.label != nullptr && spec.label[0] != '\0');
  const float val_w = spec.value_width > 0.f ? spec.value_width : std::round((spec.wide_value ? 76.f : 58.f) * s);
  const float gap = spec.gap > 0.f ? spec.gap : std::round(10.f * s);
  const float lbl_w = has_label ? spec.label_width : 0.f;
  const float end_pad = neumo ? (spec.groove_margin >= 0.f ? spec.groove_margin : std::round(7.f * s)) : 0.f;
  const float groove_w = (neumo && spec.groove_margin >= 0.f)
      ? std::max(std::round(24.f * s), avail_w - (has_label ? lbl_w + gap : 0.f) - gap - val_w - 2.f * end_pad)
      : ComputeSilkGrooveWidth(avail_w, has_label ? lbl_w + gap : 0.f, gap, val_w, s, neumo);
  const float track_h = std::round(SILK_TRACK_HEIGHT * s);
  const float track_r = track_h * 0.5f;

  const ImVec2 row_min = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 row_max{row_min.x + avail_w, row_min.y + spec.row_height};
  const float groove_x0 = std::round(row_min.x + (has_label ? lbl_w + gap : 0.f) + end_pad);
  const float groove_x1 = std::round(groove_x0 + groove_w);
  const float groove_y0 = std::round(row_min.y + (spec.row_height - track_h) * 0.5f);
  const float groove_y1 = groove_y0 + track_h;
  const vertical::Rect2f row_rect{row_min.x, row_min.y, row_max.x, row_max.y};
  const vertical::Rect2f hit_rect = vertical::ComputeSliderHitRect(row_min.y, spec.row_height, groove_x0, groove_x1, end_pad, s);
  const ImGuiID widget_id = ImGui::GetID("##silk_hit");
  const void* ctx_owner = CurrentImGuiContextOwner();
  bool editing = false;
  if (!WidgetOwnerMatches(ctx_owner) || g_active_edit_id_fast.load(std::memory_order_acquire) != 0u) {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx != ctx_owner) {
      g_widget_state.ResetFor(ctx_owner);
    }
    editing = (g_widget_state.active_edit_id == widget_id && !spec.disabled);
    if (editing) g_widget_state.seen_edit_this_frame = true;
  }

  const float group_alpha_before_disabled = spec.disabled ? ImGui::GetStyle().Alpha : 1.f;
  ImGui::BeginDisabled(spec.disabled);

  if (!editing) {
    ImGui::SetCursorScreenPos(row_min);
    ImGui::InvisibleButton("##silk_hit", {avail_w, spec.row_height}, ImGuiButtonFlags_None);
  } else {
    ImGui::Dummy({avail_w, spec.row_height});
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const vertical::Rect2f clip_rect = CurrentDrawClipRect(dl);
  const bool popup_open = AnyPopupOrModalOpen();
  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const bool mouse_in_clip = vertical::PointInRect(mouse_pos.x, mouse_pos.y, clip_rect);
  const bool hovered_for_tip = !editing && !popup_open && mouse_in_clip &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool hovered_interactive = !editing && !spec.disabled && !popup_open && mouse_in_clip &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  const bool item_active = !editing && !spec.disabled && ImGui::IsItemActive();
  if (neumo && hovered_interactive && vertical::PointInRect(mouse_pos.x, mouse_pos.y, hit_rect)) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }
  bool silk_drag_is_me = false;
  if (!WidgetOwnerMatches(ctx_owner) || g_active_silk_drag_id_fast.load(std::memory_order_acquire) != 0u) {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx != ctx_owner) {
      g_widget_state.ResetFor(ctx_owner);
    }
    if ((!item_active || spec.disabled || editing) && g_widget_state.active_silk_drag_id == widget_id) {
      g_widget_state.SetSilkDrag(0u);
    }
    silk_drag_is_me = (g_widget_state.active_silk_drag_id == widget_id);
    if (silk_drag_is_me) g_widget_state.seen_drag_this_frame = true;
  }

  const bool is_modified = !spec.disabled && (spec.is_modified || std::fabs(*value - spec.default_val) > 1e-4f);
  std::array<char, 32> readout_buf;
  const auto val_txt = FormatFloatReadoutInto(readout_buf, *value, spec.decimals, ViewOrEmpty(spec.unit),
                                              spec.special_zero_snap, ViewOrEmpty(spec.special_zero_label));
  const auto* val_end = val_txt.data() + val_txt.size();
  ImVec2 vsz{};
  {
    const FontScope measure_font(13.f);
    vsz = ImGui::CalcTextSize(val_txt.data(), val_end);
  }
  const float val_x0 = row_max.x - vsz.x;
  const vertical::Rect2f rbtn_rect = vertical::ComputeRowResetRect(row_min.y, spec.row_height, val_x0, s);
  const bool any_drag_active = AnyContinuousDragActive() || g_active_silk_drag_id_fast.load(std::memory_order_acquire) != 0u;
  const vertical::RowResetOutcome rst_eval = vertical::EvaluateRowResetInteraction({
      .disabled = spec.disabled,
      .dirty = spec.show_row_reset && neumo && is_modified,
      .editing = editing,
      .dragging_any = any_drag_active,
      .popup_or_modal_open = popup_open,
      .imgui_row_hovered = hovered_interactive,
      .row_rect = row_rect,
      .clip_rect = clip_rect,
      .button_rect = rbtn_rect,
      .mouse_x = mouse_pos.x,
      .mouse_y = mouse_pos.y,
      .left_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left, false),
      .right_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right, false),
      .allow_right_click = true,
  });
  const bool show_r1_reset = rst_eval.show_button;
  const bool rbtn_hovered = rst_eval.button_hovered;

  // NOTE: SilkTrack intentionally does NOT consume MouseWheel so parent BeginTray scrolls uninterrupted.
  if (!spec.disabled && !editing) {
    const ImGuiIO& io = ImGui::GetIO();
    if (rst_eval.trigger_left_reset) {
      if (*value != spec.default_val) {
        *value = spec.default_val;
        res.changed = true;
      }
      res.reset = true;
    } else {
      const bool dbl_click = hovered_interactive && !rbtn_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
      const bool item_activated = !rbtn_hovered && !popup_open && mouse_in_clip && ImGui::IsItemActivated();
      const bool left_click = !rbtn_hovered && (item_activated || (hovered_interactive && ImGui::IsMouseClicked(ImGuiMouseButton_Left, false)));
      const bool right_click = hovered_interactive && !any_drag_active && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false);
      const SilkTrackInteraction press = neumo
          ? vertical::EvaluateVerticalSliderPress(
                io.MousePos.x, io.MousePos.y, row_rect, hit_rect, groove_x0, groove_x1,
                io.KeyCtrl, dbl_click, left_click, s)
          : EvaluateSilkTrackPress(
                io.MousePos.x, groove_x0, groove_x1, io.KeyCtrl, dbl_click, left_click, 4.f * s);
      if (press.open_inline_edit && hovered_interactive) {
        {
          std::lock_guard<std::mutex> lock(g_widget_state_mutex);
          if (g_widget_state.owner_ctx != ctx_owner) g_widget_state.ResetFor(ctx_owner);
          g_widget_state.SetSilkDrag(0u);
          g_widget_state.SetEdit(widget_id);
          g_widget_state.seen_edit_this_frame = true;
          g_widget_state.active_edit_buf = *value;
          if (neumo) {
            std::snprintf(g_widget_state.active_edit_text.data(), g_widget_state.active_edit_text.size(),
                          InlineFloatFormat(spec.decimals), *value);
          }
          g_widget_state.just_opened_edit = true;
        }
        silk_drag_is_me = false;
      } else if (right_click) {
        {
          std::lock_guard<std::mutex> lock(g_widget_state_mutex);
          if (g_widget_state.owner_ctx == ctx_owner && g_widget_state.active_silk_drag_id == widget_id) {
            g_widget_state.SetSilkDrag(0u);
          }
        }
        silk_drag_is_me = false;
        if (*value != spec.default_val) {
          *value = spec.default_val;
          res.changed = true;
        }
        res.reset = true;
      } else {
        const float width = std::max(1.f, groove_w);
        const bool starting_drag = item_activated && press.start_drag;
        float cur_ratio = 0.f;
        if (neumo && (starting_drag || silk_drag_is_me)) {
          std::lock_guard<std::mutex> lock(g_widget_state_mutex);
          if (g_widget_state.owner_ctx != ctx_owner) g_widget_state.ResetFor(ctx_owner);
          cur_ratio = g_widget_state.silk_drag_ratio;
        }
        const vertical::SliderDragStepResult step = vertical::StepVerticalSliderDrag(
            {
                .min_val = spec.min_val,
                .slider_max = spec.slider_max,
                .zero_anchor = spec.zero_anchor,
                .anchor_ratio = spec.anchor_ratio,
                .bidirectional = spec.bidirectional,
                .special_zero_snap = spec.special_zero_snap,
                .neumo = neumo,
                .disabled = spec.disabled,
                .groove_x0 = groove_x0,
                .groove_w = width,
                .mouse_x = io.MousePos.x,
                .mouse_delta_x = io.MouseDelta.x,
                .key_shift = io.KeyShift,
                .starting_drag = starting_drag,
                .item_active = item_active,
                .drag_owner_is_me = silk_drag_is_me,
            },
            *value, cur_ratio);
        if (starting_drag || step.active_hold) {
          std::lock_guard<std::mutex> lock(g_widget_state_mutex);
          if (g_widget_state.owner_ctx != ctx_owner) g_widget_state.ResetFor(ctx_owner);
          if (starting_drag) {
            g_widget_state.SetSilkDrag(widget_id);
            silk_drag_is_me = true;
          }
          g_widget_state.seen_drag_this_frame = true;
          if (neumo) g_widget_state.silk_drag_ratio = step.new_drag_ratio;
        }
        if (step.active_hold) {
          res.active_hold = true;
          g_any_continuous_drag = true;
          if (step.changed) {
            *value = step.new_value;
            res.changed = true;
          }
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
      }
    }
  }

  const bool hovered = hovered_for_tip;
  const bool dragging = item_active && silk_drag_is_me;
  res.hovered_interactive = hovered_interactive;

  float parent_group_alpha = 1.f;
  Rgba parent_card_top{};
  Rgba parent_card_bot{};
  const bool parent_faded = ParentTrayIsFadedGroupImpl(&parent_group_alpha, &parent_card_top, &parent_card_bot);
  if (spec.disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, group_alpha_before_disabled * vertical::DISABLED_ROW_ALPHA);
  }
  const FontScope font(13.f);

  if (has_label) {
    const ImVec2 lsz = ImGui::CalcTextSize(spec.label, nullptr, false, -1.f);
    const ImU32 lbl_col = Col(neumo ? (hovered || dragging ? palette.ink : palette.ink2) :
                                 (hovered || dragging ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY));
    dl->AddText(SnapPos(row_min.x, ComputeTextCenterY(neumo, row_min.y, spec.row_height, lsz.y, spec.label)), lbl_col, spec.label);
  }

  const SilkTrackFill fill = ComputeSilkTrackFill(*value, spec.min_val, spec.slider_max,
                                                  spec.bidirectional, spec.zero_anchor, spec.special_zero_snap,
                                                  SILK_SPECIAL_DEAD_ZONE, spec.anchor_ratio);
  if (neumo) {
    const ImVec2 groove_min{groove_x0, groove_y0};
    const ImVec2 groove_max{groove_x1, groove_y1};
    const float midpoint_y = (groove_y0 + groove_y1) * 0.5f;
    const ImVec2 thumb{groove_x0 + groove_w * fill.ratio, midpoint_y};
    const Rgba dimple = spec.bidirectional && fill.neutral ? palette.ink3 :
                        fill.negative ? palette.neg_hi : hovered || dragging ? palette.ac_hi : palette.groove_top;
    const float cur_alpha = ImGui::GetStyle().Alpha;
    const float zero_x = (spec.bidirectional && spec.slider_max > spec.min_val)
        ? (groove_x0 + groove_w * std::clamp(spec.anchor_ratio, 0.f, 1.f))
        : 0.f;
    if (parent_faded || cur_alpha < 0.99f) {
      // Zero-overlap analytic slider rendering for Split-Fade, Drag-Fade, NR-off, and disabled states.
      // When local alpha < 1 (disabled) inside a faded card, pre-composite over card bg once.
      const float child_local_alpha = parent_faded
          ? std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f)
          : 1.f;
      const auto prep_col = [&](Rgba fg) noexcept -> Rgba {
        return vertical::ResolveFadedControlColor(fg, parent_faded, parent_card_top, child_local_alpha);
      };
      const float effective_group_alpha = parent_faded ? parent_group_alpha : cur_alpha;
      const vertical::FadedSliderDesc slider_desc{
          .groove_x0 = groove_x0, .groove_y0 = groove_y0, .groove_x1 = groove_x1, .groove_y1 = groove_y1,
          .track_r = track_r, .fill_inset = s, .fill_start = fill.fill_start, .fill_end = fill.fill_end,
          .bidirectional = spec.bidirectional && spec.slider_max > spec.min_val,
          .anchor_ratio = spec.anchor_ratio, .zero_x = zero_x,
          .thumb_x = thumb.x, .thumb_y = thumb.y, .thumb_r = 8.f * s, .dimple_r = 2.75f * s,
          .ui_scale = s, .group_alpha = effective_group_alpha,
          .groove_top = prep_col(palette.groove_top), .groove_bot = prep_col(palette.groove_bot),
          .fill_lo = prep_col(fill.negative ? palette.neg_hi : palette.ac_lo),
          .fill_hi = prep_col(fill.negative ? palette.neg_lo : palette.ac_hi),
          .thumb_top = prep_col(palette.ctrl_hv_top), .thumb_bot = prep_col(palette.ctrl_bot),
          .dimple_col = prep_col(dimple),
          .on_faded_card = parent_faded, .local_alpha = child_local_alpha,
          .relief = spec.bidirectional ? &palette : nullptr,
      };
      if (parent_faded) {
        RecordFadedSliderHolesImpl(slider_desc);
      }
      std::vector<vertical::ColoredTri2f> slider_tris;
      slider_tris.reserve(spec.bidirectional ? 512u : 256u);
      vertical::BuildFadedSliderTriangles(slider_desc, &slider_tris);
      EmitColoredTrianglesImpl(dl, slider_tris);
    } else {
      DrawNeumoRecessed(dl, groove_min, groove_max, track_r, palette.groove_top, palette.groove_bot, palette);
      if (fill.fill_end > fill.fill_start) {
        const ImVec2 from{groove_x0 + groove_w * fill.fill_start, groove_y0 + s};
        const ImVec2 to{groove_x0 + groove_w * fill.fill_end, groove_y1 - s};
        AddAnalyticRoundedRectFilledGrad(dl, from, to, fill.negative ? palette.neg_hi : palette.ac_lo,
                                         fill.negative ? palette.neg_lo : palette.ac_hi, track_r - s, 90.f);
      }
      if (spec.bidirectional && spec.slider_max > spec.min_val) {
        constexpr Rgba tick{215, 220, 226, 61};
        AddAnalyticRoundedRectFilledGrad(dl, {zero_x - s, midpoint_y - 6.f * s},
                                         {zero_x + s, midpoint_y + 6.f * s}, tick, tick, s);
      }
      DrawNeumoCircleRaised(dl, thumb, 8.f * s, palette.ctrl_hv_top, palette.ctrl_bot, palette);
      const ThumbDimpleColors dimple_cols = ComputeThumbDimpleColors(dimple);
      DrawAnalyticCircleFilledGrad(dl, thumb, 2.75f * s, dimple_cols.top_left, dimple_cols.bottom_right,
                                   &dimple_cols.center, 0.55f);
    }
  } else {
    AddSmoothRectFilled(dl, {groove_x0, groove_y0}, {groove_x1, groove_y1},
                        Col((hovered || dragging) ? COL_GROOVE_HOVER : COL_GROOVE_BG),
                        track_r, 12);

    if (spec.bidirectional && spec.slider_max > spec.min_val) {
      const float zero_t = std::clamp((spec.zero_anchor - spec.min_val) / (spec.slider_max - spec.min_val), 0.f, 1.f);
      const float zero_x = groove_x0 + groove_w * zero_t;
      dl->AddRectFilled({zero_x - 0.75f * s, groove_y0 - 2.f * s}, {zero_x + 0.75f * s, groove_y1 + 2.f * s},
                        Col({255, 255, 255, 56}), 1.f * s, ImDrawFlags_RoundCornersAll);
    }

    DrawRoundedTrackFill(dl, {groove_x0, groove_y0}, {groove_x1, groove_y1},
                         fill.fill_start, fill.fill_end, fill.negative, track_r, palette);

    const float needle_x = groove_x0 + groove_w * fill.ratio;
    const Rgba needle_col = fill.neutral ? palette.pip.WithAlpha(224)
        : fill.negative                  ? COL_NEG_NEEDLE
                                         : palette.tip;
    dl->AddRectFilled({needle_x - 1.5f * s, groove_y0 - 2.f * s}, {needle_x + 1.5f * s, groove_y1 + 2.f * s},
                      Col(needle_col), 1.5f * s, ImDrawFlags_RoundCornersAll);
  }

  if (editing) {
    float edit_buf = *value;
    std::array<char, 32> edit_text{};
    bool just_opened = false;
    {
      std::lock_guard<std::mutex> lock(g_widget_state_mutex);
      if (g_widget_state.owner_ctx == ctx_owner && g_widget_state.active_edit_id == widget_id) {
        edit_buf = g_widget_state.active_edit_buf;
        edit_text = g_widget_state.active_edit_text;
        just_opened = std::exchange(g_widget_state.just_opened_edit, false);
      }
    }
    const float edit_w = std::min(val_w, std::round(60.f * s));
    const float edit_h = std::round(25.f * s);
    ImGui::SetCursorScreenPos(SnapPos(row_max.x - edit_w, row_min.y + (spec.row_height - edit_h) * 0.5f));
    ImGui::SetNextItemWidth(edit_w);
    if (just_opened) {
      ImGui::SetKeyboardFocusHere(0);
    }
    if (neumo) {
      const ImVec2 edit_pos = ImGui::GetCursorScreenPos();
      DrawNeumoRecessed(dl, edit_pos, {edit_pos.x + edit_w, edit_pos.y + edit_h}, 6.f * s,
                         palette.groove_top, palette.groove_bot, palette);
    }
    const bool enter = DrawInlineNumber("##silk_edit", neumo, &edit_buf, edit_text,
                                        InlineFloatFormat(spec.decimals), edit_w, edit_h, palette);
    const bool commit = enter || ImGui::IsItemDeactivatedAfterEdit();
    const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || (ImGui::IsItemDeactivated() && !commit);
    {
      std::lock_guard<std::mutex> lock(g_widget_state_mutex);
      if (g_widget_state.owner_ctx != ctx_owner) {
        g_widget_state.ResetFor(ctx_owner);
      } else if (commit) {
        if (std::isfinite(edit_buf)) {
          const float hi = spec.always_clamp ? spec.slider_max : spec.manual_max;
          float updated = *value;
          if (spec.special_zero_snap && edit_buf <= 0.f) {
            updated = 0.f;
          } else {
            updated = std::clamp(edit_buf, spec.min_val, hi);
          }
          if (updated != *value) {
            *value = updated;
            res.changed = true;
          }
        }
        g_widget_state.SetEdit(0u);
      } else if (cancel) {
        g_widget_state.SetEdit(0u);
      } else if (g_widget_state.active_edit_id == widget_id) {
        g_widget_state.active_edit_buf = edit_buf;
        g_widget_state.active_edit_text = edit_text;
      }
    }
    ImGui::SetCursorScreenPos({row_min.x, row_max.y});
    ImGui::Dummy({0.f, 0.f});
  } else {
    if (show_r1_reset) {
      const ImVec2 rb_min{rbtn_rect.min_x, rbtn_rect.min_y};
      const ImVec2 rb_max{rbtn_rect.max_x, rbtn_rect.max_y};
      const float rb_r = std::round(vertical::ROW_RESET_ROUNDING * s);
      if (rbtn_hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
          DrawNeumoRecessed(dl, rb_min, rb_max, rb_r, palette.recess_top, palette.recess_bot, palette, 0.75f);
        } else {
          DrawNeumoRaised(dl, rb_min, rb_max, rb_r, palette.ctrl_hv_top, palette.ctrl_hv_bot, palette, 0.65f);
        }
      } else {
        DrawNeumoRaised(dl, rb_min, rb_max, rb_r, palette.ctrl_top, palette.ctrl_bot, palette, 0.65f);
      }
      DrawResetArcIcon(dl, {(rb_min.x + rb_max.x) * 0.5f, (rb_min.y + rb_max.y) * 0.5f},
                       vertical::ROW_RESET_ICON_SIZE * s, rbtn_hovered ? palette.ac_hi : palette.ink2);
      res.reset_hovered = rbtn_hovered;
      res.reset_min = rb_min;
      res.reset_max = rb_max;
    }
    const bool accent_val = dragging || (spec.show_row_reset && is_modified);
    const ImU32 val_col = Col(neumo ? (accent_val ? palette.ac_hi : palette.ink) : (dragging ? palette.opt_txt : COL_TEXT_PRIMARY));
    dl->AddText(SnapPos(val_x0, ComputeTextCenterY(neumo, row_min.y, spec.row_height, vsz.y, val_txt)), val_col, val_txt.data(), val_end);
  }

  if (spec.disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::EndDisabled();

  res.hovered = hovered;
  res.rect_min = row_min;
  res.rect_max = row_max;
  ImGui::PopID();
  return res;
}

bool BeginTray(const TraySpec& spec) {
  const float s = g_current_ui_scale;
  const char* child_id = spec.id ? spec.id : "##tray";
  const void* ctx_owner = CurrentImGuiContextOwner();
  const ImGuiID tray_key = ImGui::GetID(child_id);
  const float parent_right_extra = g_tray_stack.empty() ? 0.f : g_tray_stack.back().right_extra;

  const vertical::TrayPaddingLayout pad_layout =
      vertical::ComputeTrayPaddingLayout(spec.pad_x, spec.pad_y, spec.pad_top, spec.pad_bot, s);
  const float pad_x = pad_layout.pad_x;
  const float pad_top = pad_layout.pad_top;
  const float pad_bot_extra = pad_layout.pad_bot_extra;
  const float rounding = std::round(spec.rounding * s);
  const float tray_group_alpha = ImGui::GetStyle().Alpha;

  const ImVec2 tray_min = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float avail_x = std::max(1.f, avail.x - parent_right_extra);
  const float resolved_w = std::round(spec.size.x > 0.f ? spec.size.x : avail_x);

  if (spec.auto_height) {
    const bool neumo = g_visual_style == VisualStyle::NeumoDark;
    g_tray_stack.push_back(TrayFrame{
        .key = tray_key,
        .right_extra = 0.f,
        .auto_height = true,
        .draw_neumo_bg = neumo && spec.draw_bg,
        .rounding = rounding,
        .alert_accent = spec.alert_accent,
        .recessed = spec.recessed,
        .bg_alpha_top = spec.bg_alpha_top,
        .bg_alpha_bot = spec.bg_alpha_bot,
        .shadow_scale = spec.shadow_scale,
        .scrollbar_alpha = spec.scrollbar_alpha,
        .pad_bot_extra = pad_bot_extra,
        .group_alpha = tray_group_alpha,
        .pushed_colors = 1,
        .pushed_vars = 3,
    });
    ImGui::PushStyleColor(ImGuiCol_ChildBg, !neumo && spec.draw_bg ? Col(spec.bg_color) : 0u);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad_x, pad_top});
    // Match ReShade runtime_gui.cpp:3300 (AutoResizeY + NoScrollbar without NoScrollWithMouse):
    // per imgui.h:1202, pairing NoScrollbar + NoScrollWithMouse blocks mouse-wheel forwarding to parent.
    const bool vis = ImGui::BeginChild(child_id, {resolved_w, 0.f},
                                       ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY,
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking);
    if (vis && !g_tray_stack.empty()) {
      const ImVec2 sc = ImGui::GetCursorScreenPos();
      g_tray_stack.back().start_screen_x = sc.x;
      g_tray_stack.back().start_screen_y = sc.y;
    }
    return vis;
  }

  auto previous_scrollability = WasTrayScrollableFast(ctx_owner, tray_key);
  if (!previous_scrollability.has_value()) {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx != ctx_owner) {
      g_widget_state.ResetFor(ctx_owner);
    }
    previous_scrollability = g_widget_state.tray_scrollable.contains(tray_key);
  }
  const bool was_scrollable = *previous_scrollability;
  const float base_extra = (spec.scrollbar_right_extra >= 0.f) ? spec.scrollbar_right_extra : (22.f - HOME_TRAY_PAD_X);
  const float right_extra = (spec.expect_scrollbar || was_scrollable) ? std::round(base_extra * s) : 0.f;
  g_tray_stack.push_back(TrayFrame{
      .key = tray_key,
      .right_extra = right_extra,
      .auto_height = false,
      .was_scrollable = was_scrollable,
      .bg_alpha_top = spec.bg_alpha_top,
      .bg_alpha_bot = spec.bg_alpha_bot,
      .shadow_scale = spec.shadow_scale,
      .scrollbar_alpha = spec.scrollbar_alpha,
      .sb_width = spec.scrollbar_width,
      .sb_right_inset = spec.scrollbar_right_inset,
      .sb_inset_top = spec.scrollbar_inset_top,
      .sb_inset_bot = spec.scrollbar_inset_bot,
      .pad_bot_extra = pad_bot_extra,
      .group_alpha = tray_group_alpha,
      .pushed_colors = 0,
      .pushed_vars = 1,
  });

  const ImVec2 size{
      resolved_w,
      std::round(spec.size.y > 0.f ? spec.size.y : avail.y),
  };
  if (spec.draw_bg) {
    ImDrawList* parent_dl = ImGui::GetWindowDrawList();
    const ImVec2 tray_max{tray_min.x + size.x, tray_min.y + size.y};
    if (g_visual_style == VisualStyle::NeumoDark) {
      const Palette& pal = CurrentPalette();
      const Rgba top_c = ScaleAlpha(pal.card_top, spec.bg_alpha_top);
      const Rgba bot_c = ScaleAlpha(pal.card_bot, spec.bg_alpha_bot);
      DrawNeumoRaised(parent_dl, tray_min, tray_max, rounding, top_c, bot_c, pal, spec.shadow_scale, NeumoRelief::Card);
    } else {
      AddSmoothRectFilled(parent_dl, tray_min, tray_max, Col(spec.bg_color), rounding, 20);
    }
  }
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad_x, pad_top});
  const bool vis = ImGui::BeginChild(child_id, size, ImGuiChildFlags_AlwaysUseWindowPadding,
                                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking);
  if (vis && !g_tray_stack.empty()) {
    const ImVec2 sc = ImGui::GetCursorScreenPos();
    g_tray_stack.back().start_screen_x = sc.x;
    g_tray_stack.back().start_screen_y = sc.y;
  }
  return vis;
}

void EndTray(bool child_visible, const TraySpec& spec) {
  const float s = g_current_ui_scale;
  const void* ctx_owner = CurrentImGuiContextOwner();
  TrayFrame frame{};
  if (!g_tray_stack.empty()) {
    frame = g_tray_stack.back();
    g_tray_stack.pop_back();
  } else {
    frame.auto_height = spec.auto_height;
    frame.pushed_vars = 1;
  }

  if (child_visible && frame.pad_bot_extra > 0.5f) {
    const float extra_y = vertical::ComputeTrayPadBotCursorY(
        frame.start_screen_y, ImGui::GetItemRectMax().y, ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorScreenPos({frame.start_screen_x, extra_y});
    ImGui::Dummy({0.f, frame.pad_bot_extra});
  }

  bool scrollable_now = false;
  if (!frame.auto_height && child_visible) {
    const float scroll_y = ImGui::GetScrollY();
    const float scroll_max_y = ImGui::GetScrollMaxY();
    const ImVec2 win_pos = ImGui::GetWindowPos();
    const ImVec2 win_size = ImGui::GetWindowSize();
    const float inset_top = std::round((frame.sb_inset_top >= 0.f ? frame.sb_inset_top : TRAY_SCROLLBAR_INSET_Y) * s);
    const float inset_bot = std::round((frame.sb_inset_bot >= 0.f ? frame.sb_inset_bot : TRAY_SCROLLBAR_INSET_Y) * s);
    const float inset_y = 0.5f * (inset_top + inset_bot);
    const float min_thumb = std::round(TRAY_SCROLLBAR_MIN_THUMB * s);
    const float sb_right = std::round((frame.sb_right_inset >= 0.f ? frame.sb_right_inset : TRAY_SCROLLBAR_RIGHT_INSET) * s);
    const float sb_width = std::max(2.f, std::round((frame.sb_width >= 0.f ? frame.sb_width : TRAY_SCROLLBAR_WIDTH) * s));
    const float sb_rounding = sb_width * 0.5f;

    const TrayScrollbarMetrics sb = ComputeTrayScrollbar(win_size.y, scroll_y, scroll_max_y, inset_y, min_thumb);
    scrollable_now = sb.visible;
    if (sb.visible) {
      const float track_x0 = std::round(win_pos.x + win_size.x - sb_right - sb_width);
      const float track_x1 = track_x0 + sb_width;
      const float track_y0 = std::round(win_pos.y + inset_top);
      const float track_y1 = track_y0 + sb.track_height;
      const float thumb_y0 = track_y0 + sb.thumb_offset_y;
      const float thumb_y1 = thumb_y0 + sb.thumb_height;

      const float slop = std::round(3.f * s);
      const ImVec2 hit_min{track_x0 - slop, track_y0};
      const ImVec2 hit_max{track_x1 + slop, track_y1};
      const ImGuiID sb_id = ImGui::GetID("##tray_sb_hit");
      ImGui::SetCursorScreenPos(hit_min);
      ImGui::InvisibleButton("##tray_sb_hit", {hit_max.x - hit_min.x, hit_max.y - hit_min.y}, ImGuiButtonFlags_None);

      const bool sb_activated = ImGui::IsItemActivated();
      const bool sb_active = ImGui::IsItemActive();
      const ImVec2 mouse = ImGui::GetIO().MousePos;
      const bool thumb_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None)
          && mouse.y >= thumb_y0 && mouse.y <= thumb_y1;
      if (g_visual_style == VisualStyle::NeumoDark && thumb_hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

      float jump_scroll_y = -1.f;
      float drag_scroll_y = -1.f;
      bool thumb_dragging_now = false;
      if (sb_activated || !WidgetOwnerMatches(ctx_owner) ||
          g_active_sb_id_fast.load(std::memory_order_acquire) != 0u) {
        std::lock_guard<std::mutex> lock(g_widget_state_mutex);
        if (g_widget_state.owner_ctx != ctx_owner) {
          g_widget_state.ResetFor(ctx_owner);
        }
        if (sb_activated) {
          g_widget_state.SetScrollbarDrag(sb_id);
          g_widget_state.seen_sb_this_frame = true;
          g_widget_state.active_sb_start_mouse_y = mouse.y;
          if (mouse.y >= thumb_y0 && mouse.y <= thumb_y1) {
            g_widget_state.active_sb_start_scroll_y = scroll_y;
          } else {
            jump_scroll_y = ComputeTrayScrollFromTrackClick(mouse.y - track_y0, scroll_max_y, sb);
            g_widget_state.active_sb_start_scroll_y = jump_scroll_y;
          }
        } else if (sb_active && g_widget_state.active_sb_id == sb_id) {
          g_widget_state.seen_sb_this_frame = true;
          drag_scroll_y = ComputeTrayScrollFromDrag(
              g_widget_state.active_sb_start_scroll_y,
              mouse.y - g_widget_state.active_sb_start_mouse_y, scroll_max_y, sb);
        } else if (g_widget_state.active_sb_id == sb_id && !sb_active) {
          g_widget_state.SetScrollbarDrag(0u);
        }
        thumb_dragging_now = (sb_active && g_widget_state.active_sb_id == sb_id);
      }

      if (jump_scroll_y >= 0.f) {
        ImGui::SetScrollY(jump_scroll_y);
      } else if (drag_scroll_y >= 0.f) {
        ImGui::SetScrollY(drag_scroll_y);
      }

      ImDrawList* dl = ImGui::GetWindowDrawList();
      const float drawn_y0 = std::round(track_y0 + ComputeTrayScrollbar(win_size.y, ImGui::GetScrollY(), scroll_max_y, inset_y, min_thumb).thumb_offset_y);
      const float drawn_y1 = drawn_y0 + sb.thumb_height;
      if (g_visual_style == VisualStyle::NeumoDark) {
        const float sb_a = std::clamp(frame.scrollbar_alpha * ImGui::GetStyle().Alpha, 0.f, 1.f);
        const Rgba track_c = ScaleAlpha(vertical::SCROLLBAR_TRACK_COL, sb_a);
        const Rgba thumb_raw = thumb_dragging_now ? vertical::SCROLLBAR_THUMB_DRAG
            : thumb_hovered                       ? vertical::SCROLLBAR_THUMB_HOVER
                                                  : vertical::SCROLLBAR_THUMB_IDLE;
        const Rgba thumb_c = vertical::PreCompositeOver(thumb_raw, vertical::SCROLLBAR_TRACK_COL, sb_a);
        std::vector<vertical::ColoredTri2f> sb_tris;
        const std::array<vertical::RoundedHole, 1> thumb_hole{{
            {.min_x = track_x0, .min_y = drawn_y0, .max_x = track_x1, .max_y = drawn_y1, .rounding = sb_rounding},
        }};
        vertical::BuildRoundedRectMinusHoles({track_x0, track_y0, track_x1, track_y1}, sb_rounding,
                                             track_c, track_c, 180.f, 1.f, thumb_hole, &sb_tris);
        vertical::BuildRoundedRectMinusHoles({track_x0, drawn_y0, track_x1, drawn_y1}, sb_rounding,
                                             thumb_c, thumb_c, 180.f, 1.f, {}, &sb_tris);
        EmitColoredTrianglesImpl(dl, sb_tris);
      } else {
        dl->AddRectFilled({track_x0, track_y0}, {track_x1, track_y1},
                          Col(COL_SCROLLBAR_TRACK), sb_rounding, ImDrawFlags_RoundCornersAll);
        const Rgba thumb_col = thumb_dragging_now ? COL_SCROLLBAR_ACTIVE
            : thumb_hovered                       ? COL_SCROLLBAR_HOVER
                                                  : COL_SCROLLBAR_IDLE;
        dl->AddRectFilled({track_x0, drawn_y0}, {track_x1, drawn_y0 + sb.thumb_height},
                          Col(thumb_col), sb_rounding, ImDrawFlags_RoundCornersAll);
      }
    }
  }
  if (!frame.auto_height && frame.key != 0u &&
      (!WidgetOwnerMatches(ctx_owner) || scrollable_now != frame.was_scrollable)) {
    std::lock_guard<std::mutex> lock(g_widget_state_mutex);
    if (g_widget_state.owner_ctx != ctx_owner) {
      g_widget_state.ResetFor(ctx_owner);
    }
    g_widget_state.SetTrayScrollable(frame.key, scrollable_now);
  }
  ImGui::EndChild();
  if (child_visible && frame.draw_neumo_bg) {
    // The parent draw list is submitted before the child's content.
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    if (max.x > min.x + 1.f && max.y > min.y + 1.f) {
      const Palette& pal = CurrentPalette();
      ImDrawList* dl = ImGui::GetWindowDrawList();
      if (frame.recessed) {
        DrawNeumoRecessed(dl, min, max, frame.rounding, pal.recess_top, pal.recess_bot, pal);
      } else {
        const Rgba top_c = ScaleAlpha(pal.card_top, frame.bg_alpha_top);
        const Rgba bot_c = ScaleAlpha(pal.card_bot, frame.bg_alpha_bot);
        if (frame.group_alpha < 0.99f && !frame.faded_holes.empty()) {
          const auto shape = MakeRoundedContour(min, max, frame.rounding);
          DrawReliefOuter(dl, shape, pal, frame.shadow_scale, NeumoRelief::Card);
          std::vector<vertical::ColoredTri2f> card_tris;
          vertical::BuildTrayCardTriangles({min.x, min.y, max.x, max.y}, shape.radius,
                                           top_c, bot_c, frame.group_alpha,
                                           frame.faded_holes, &card_tris);
          EmitColoredTrianglesImpl(dl, card_tris);
          DrawReliefBevel(dl, shape, NeumoRelief::Card);
        } else {
          DrawNeumoRaised(dl, min, max, frame.rounding, top_c, bot_c, pal, frame.shadow_scale, NeumoRelief::Card);
        }
        if (frame.alert_accent) {
          DrawContourStrip<2>(dl, MakeRoundedContour(min, max, frame.rounding), [&](ImVec2 n, int ring) {
            return std::pair{-static_cast<float>(ring), ScaleAlpha(pal.ac_hi, 0.14f * std::max(0.f, ReliefLight(n)))};
          });
        }
      }
    }
  }
  if (frame.pushed_vars > 0) {
    ImGui::PopStyleVar(frame.pushed_vars);
  }
  if (frame.pushed_colors > 0) {
    ImGui::PopStyleColor(frame.pushed_colors);
  }
}

SegmentedResult SegmentedCapsule(const char* id, std::span<const std::string_view> options, int selected,
                                   const Palette& palette, float width, bool disabled,
                                   std::span<const std::string_view> disable_reasons,
                                   std::span<const size_t> display_order) {
  SegmentedResult res;
  if (options.empty()) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(id ? id : "seg");
  const float track_h = std::floor(HOME_ROW_HEIGHT * s);
  float neumo_inner = 0.f;
  const float pad = neumo ? ComputeSymmetricTrackInset(track_h, s, &neumo_inner) : std::round(2.f * s);
  const float gap = std::round(2.f * s);
  const float track_r = std::round(10.f * s);
  const float seg_r = std::round((neumo ? 7.f : 8.f) * s);
  const size_t count = options.size();
  const ImVec2 track_min = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 track_max{track_min.x + std::round(width), track_min.y + track_h};
  res.rect_min = track_min;
  res.rect_max = track_max;

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const vertical::Rect2f clip_rect = CurrentDrawClipRect(dl);
  const bool popup_open = AnyPopupOrModalOpen();
  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const bool mouse_in_clip = vertical::PointInRect(mouse_pos.x, mouse_pos.y, clip_rect);
  float parent_group_alpha = 1.f;
  Rgba parent_card_top{};
  Rgba parent_card_bot{};
  const bool parent_faded = ParentTrayIsFadedGroupImpl(&parent_group_alpha, &parent_card_top, &parent_card_bot);
  const float group_alpha_before_disabled = ImGui::GetStyle().Alpha;
  if (parent_faded) {
    RecordFadedRoundedHoleImpl(track_min, track_max, track_r);
  }
  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, group_alpha_before_disabled * vertical::DISABLED_ROW_ALPHA);
  }
  const float inner_w = std::max(8.f, (track_max.x - track_min.x) - pad * 2.f - gap * static_cast<float>(count - 1u));
  const float seg_w = inner_w / static_cast<float>(count);
  const float seg_h = neumo ? neumo_inner : track_h - pad * 2.f;
  const FontScope font(12.f);
  constexpr size_t inline_count = 16;
  std::array<float, inline_count> inline_widths;
  std::array<ImVec2, inline_count> inline_text;
  std::vector<float> overflow_widths;
  std::vector<ImVec2> overflow_text;
  std::span<float> widths;
  std::span<ImVec2> text_sizes;
  float next_x = track_min.x + pad;
  if (neumo) {
    if (count <= inline_count) {
      widths = std::span(inline_widths).first(count);
      text_sizes = std::span(inline_text).first(count);
    } else {
      overflow_widths.resize(count);
      overflow_text.resize(count);
      widths = overflow_widths;
      text_sizes = overflow_text;
    }
    for (size_t col = 0u; col < count; ++col) {
      const auto label = options[col < display_order.size() ? display_order[col] : col];
      text_sizes[col] = label.empty() ? ImGui::CalcTextSize("") :
          ImGui::CalcTextSize(label.data(), label.data() + label.size());
      widths[col] = text_sizes[col].x;
    }
    ComputeSegmentedSlotWidths(track_max.x - track_min.x - pad * 2.f, gap, std::round(4.f * s), widths);
  }

  if (neumo) {
    const float cur_alpha = ImGui::GetStyle().Alpha;
    const float child_local_alpha = parent_faded
        ? std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f)
        : 1.f;
    const float eff_a = parent_faded ? parent_group_alpha : cur_alpha;
    const auto prep_c = [&](Rgba fg, bool use_bot = false) noexcept -> Rgba {
      return vertical::ResolveFadedControlColor(fg, parent_faded, use_bot ? parent_card_bot : parent_card_top,
                                                child_local_alpha);
    };
    if (cur_alpha < 0.99f && selected >= 0 && selected < static_cast<int>(count)) {
      // Split track fill around active recessed pill with exact rounded corners (zero double-alpha, zero corner gaps).
      vertical::RoundedHole active_hole{};
      float scan_x = track_min.x + pad;
      for (size_t col = 0u; col < count; ++col) {
        const size_t idx = (col < display_order.size()) ? display_order[col] : col;
        const float left = scan_x;
        const float right = left + widths[col];
        if (selected == static_cast<int>(idx)) {
          active_hole = {.min_x = std::round(left), .min_y = track_min.y + pad,
                         .max_x = std::round(right), .max_y = track_min.y + pad + seg_h, .rounding = seg_r};
          break;
        }
        scan_x = right + gap;
      }
      const auto shape = MakeRoundedContour(track_min, track_max, track_r);
      DrawReliefOuter(dl, shape, palette, 0.65f, NeumoRelief::Control);
      std::vector<vertical::ColoredTri2f> track_tris;
      const std::array<vertical::RoundedHole, 1> holes{active_hole};
      vertical::BuildRoundedRectMinusHoles({track_min.x, track_min.y, track_max.x, track_max.y}, shape.radius,
                                           prep_c(palette.ctrl_top, false), prep_c(palette.ctrl_bot, true), 142.f, eff_a,
                                           holes, &track_tris);
      EmitColoredTrianglesImpl(dl, track_tris);
      DrawReliefBevel(dl, shape, NeumoRelief::Control);
    } else if (parent_faded && child_local_alpha < 0.999f) {
      std::vector<vertical::ColoredTri2f> track_tris;
      vertical::BuildRoundedRectMinusHoles({track_min.x, track_min.y, track_max.x, track_max.y}, track_r,
                                           prep_c(palette.ctrl_top, false), prep_c(palette.ctrl_bot, true),
                                           142.f, eff_a, {}, &track_tris);
      EmitColoredTrianglesImpl(dl, track_tris);
    } else {
      DrawNeumoRaised(dl, track_min, track_max, track_r, palette.ctrl_top, palette.ctrl_bot, palette, 0.65f);
    }
  } else {
    AddSmoothRectFilled(dl, track_min, track_max, Col(COL_TRACK_BG), track_r, 12);
  }

  for (size_t col = 0u; col < count; ++col) {
    const size_t idx = (col < display_order.size()) ? display_order[col] : col;
    const std::string_view label = options[idx];
    const std::string_view reason = (idx < disable_reasons.size()) ? disable_reasons[idx] : std::string_view{};
    const bool opt_disabled = disabled || !reason.empty();
    const bool is_on = (selected == static_cast<int>(idx));

    const float left = neumo ? next_x : track_min.x + pad + static_cast<float>(col) * (seg_w + gap);
    const ImVec2 seg_min{std::round(left), track_min.y + pad};
    const float right = neumo ? left + widths[col] : seg_min.x + seg_w;
    const ImVec2 seg_max{std::round(right), seg_min.y + seg_h};
    next_x = right + gap;

    ImGui::PushID(static_cast<int>(idx));
    ImGui::SetCursorScreenPos(seg_min);
    ImGui::BeginDisabled(opt_disabled);
    const bool pressed = ImGui::InvisibleButton("##seg_opt", {seg_max.x - seg_min.x, seg_h}, ImGuiButtonFlags_None);
    const bool opt_hovered_tip = !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    const bool opt_hovered_inter = !opt_disabled && !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_None);
    if (neumo && opt_hovered_inter) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const bool opt_held = !opt_disabled && ImGui::IsItemActive();
    ImGui::EndDisabled();
    ImGui::PopID();

    if (pressed && !opt_disabled && !popup_open && mouse_in_clip) {
      res.clicked = static_cast<int>(idx);
    }
    if (opt_hovered_tip) {
      res.hovered = static_cast<int>(idx);
      res.hovered_min = seg_min;
      res.hovered_max = seg_max;
    }
    if (opt_hovered_inter) {
      res.hovered_interactive = true;
    }
    const bool opt_hovered = opt_hovered_tip;

    if (opt_disabled && !disabled) {
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.28f);
    }
    if (neumo) {
      if (is_on) {
        const float pill_alpha = ImGui::GetStyle().Alpha;
        if (pill_alpha < 0.99f) {
          const float pill_local = parent_faded
              ? std::clamp(pill_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f)
              : 1.f;
          std::vector<vertical::ColoredTri2f> pill_tris;
          vertical::BuildFadedRoundedControlTriangles(
              {seg_min.x, seg_min.y, seg_max.x, seg_max.y}, seg_r,
              palette.recess_top, palette.recess_bot,
              parent_faded ? parent_group_alpha : pill_alpha, parent_faded,
              parent_card_top, parent_card_bot, pill_local, nullptr, &pill_tris);
          EmitColoredTrianglesImpl(dl, pill_tris);
        } else {
          DrawNeumoRecessed(dl, seg_min, seg_max, seg_r, palette.recess_top, palette.recess_bot, palette);
        }
      } else if (!opt_disabled && (opt_hovered || opt_held)) {
        constexpr Rgba hover{255, 255, 255, 8};
        AddAnalyticRoundedRectFilledGrad(dl, seg_min, seg_max, hover, hover, seg_r);
      }
    } else if (is_on) {
      const Rgba fill = opt_held ? COL_PILL_PRESS : (opt_hovered ? COL_PILL_ON_HOVER : COL_PILL_ON);
      AddSmoothRectFilled(dl, seg_min, seg_max, Col(fill), seg_r, 12);
      if (seg_max.x - seg_min.x > 2.f * seg_r + 2.f) {
        dl->AddRectFilled({seg_min.x + seg_r, seg_min.y}, {seg_max.x - seg_r, seg_min.y + 1.f},
                          Col(COL_PILL_TOP_SHEEN));
      }
    } else if (!opt_disabled && (opt_hovered || opt_held)) {
      AddSmoothRectFilled(dl, seg_min, seg_max, Col(opt_held ? COL_PILL_PRESS : COL_PILL_IDLE_HOVER), seg_r, 12);
    }

    const Rgba txt_col = neumo ? (is_on ? palette.ink : opt_hovered && !opt_disabled ? palette.ink2 : palette.ink3)
        : is_on ? (IsNeutralOffLabel(label) ? COL_TEXT_PRIMARY : palette.opt_txt)
        : (opt_hovered && !opt_disabled ? COL_TEXT_PRIMARY : COL_TEXT_MUTED);
    const char* label_begin = label.empty() ? "" : label.data();
    const char* label_end = label_begin + label.size();
    const ImVec2 tsz = neumo ? text_sizes[col] : ImGui::CalcTextSize(label_begin, label_end);
    dl->AddText(SnapPos(seg_min.x + (seg_max.x - seg_min.x - tsz.x) * 0.5f, ComputeTextCenterY(neumo, seg_min.y, seg_h, tsz.y, label)),
                Col(txt_col), label_begin, label_end);

    if (opt_disabled && !disabled) {
      ImGui::PopStyleVar(1);
    }
  }

  ImGui::SetCursorScreenPos({track_min.x, track_max.y});
  ImGui::Dummy({track_max.x - track_min.x, 0.f});
  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::PopID();
  return res;
}

ComboResult ComboCapsule(const char* id, std::span<const std::string_view> options, int selected,
                         ComboPopupState* popup, const Palette& palette, float width, bool disabled,
                         std::string_view button_override, bool open_upward,
                         std::span<const std::string_view> disable_reasons,
                         std::span<const std::string_view> tip_line1,
                         std::span<const std::string_view> tip_line2,
                         std::string (*localize_reason)(std::string_view)) {
  ComboResult res;
  res.selected_index = selected;
  if (options.empty()) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(id ? id : "combo");
  const ImGuiID widget_id = ImGui::GetID("##combo_btn");
  if (popup != nullptr && popup->pending_choice >= 0 && popup->pending_owner_id == static_cast<uint32_t>(widget_id)) {
    const int pending = std::exchange(popup->pending_choice, -1);
    popup->pending_owner_id = 0u;
    if (const auto valid = vertical::ValidateComboPendingChoice(pending, disabled, options.size(), disable_reasons)) {
      res.selected_index = *valid;
      res.changed = true;
    }
  }

  const float row_h = std::floor(HOME_ROW_HEIGHT * s);
  const float rounding = std::round(10.f * s);
  const ImVec2 btn_min = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 btn_max{btn_min.x + std::round(width), btn_min.y + row_h};
  res.rect_min = btn_min;
  res.rect_max = btn_max;
  float parent_group_alpha = 1.f;
  Rgba parent_card_top{};
  Rgba parent_card_bot{};
  const bool parent_faded = ParentTrayIsFadedGroupImpl(&parent_group_alpha, &parent_card_top, &parent_card_bot);
  if (parent_faded) {
    RecordFadedRoundedHoleImpl(btn_min, btn_max, rounding);
  }

  const float row_alpha = disabled ? ImGui::GetStyle().Alpha : 1.f;
  ImGui::BeginDisabled(disabled);
  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, row_alpha * vertical::DISABLED_ROW_ALPHA);
  }
  ImGui::SetCursorScreenPos(btn_min);
  const bool pressed = ImGui::InvisibleButton("##combo_btn", {btn_max.x - btn_min.x, row_h}, ImGuiButtonFlags_None);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const bool mouse_in_clip = vertical::PointInRect(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y, CurrentDrawClipRect(dl));
  const bool popup_open = AnyPopupOrModalOpen();
  const bool hovered = !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool hovered_interactive = !disabled && !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  if (neumo && hovered_interactive) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  res.hovered = hovered;
  res.hovered_interactive = hovered_interactive;
  if (neumo) {
    const bool active = !disabled && (ImGui::IsItemActive() ||
        (popup != nullptr && popup->open && popup->owner_id == static_cast<uint32_t>(widget_id)));
    const float cur_alpha = ImGui::GetStyle().Alpha;
    if (parent_faded) {
      const float child_local = std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f);
      const Rgba top_c = active ? palette.recess_top : (hovered && !disabled ? palette.ctrl_hv_top : palette.ctrl_top);
      const Rgba bot_c = active ? palette.recess_bot : (hovered && !disabled ? palette.ctrl_hv_bot : palette.ctrl_bot);
      std::vector<vertical::ColoredTri2f> btn_tris;
      vertical::BuildFadedRoundedControlTriangles(
          {btn_min.x, btn_min.y, btn_max.x, btn_max.y}, rounding, top_c, bot_c,
          parent_group_alpha, true, parent_card_top, parent_card_bot, child_local, nullptr, &btn_tris);
      EmitColoredTrianglesImpl(dl, btn_tris);
      if (!disabled) {
        if (active) DrawNeumoRecessedOutlineOnly(dl,btn_min,btn_max,rounding,palette);
        else DrawNeumoRaisedOutlineOnly(dl,btn_min,btn_max,rounding,palette,0.65f);
      }
    } else if (active) {
      DrawNeumoRecessed(dl, btn_min, btn_max, rounding, palette.recess_top, palette.recess_bot, palette);
    } else {
      DrawNeumoRaised(dl, btn_min, btn_max, rounding, hovered && !disabled ? palette.ctrl_hv_top : palette.ctrl_top,
                       hovered && !disabled ? palette.ctrl_hv_bot : palette.ctrl_bot, palette, 0.65f);
    }
  } else {
    AddSmoothRectFilled(dl, btn_min, btn_max, Col(!disabled && hovered ? COL_COMBO_HOVER : COL_COMBO_BG), rounding, 12);
  }

  const size_t safe_idx = (res.selected_index >= 0 && static_cast<size_t>(res.selected_index) < options.size())
      ? static_cast<size_t>(res.selected_index)
      : 0u;
  const auto label = button_override.empty() ? options[safe_idx] : button_override;
  {
    const FontScope font(12.f);
    const char* label_begin = label.empty() ? "" : label.data();
    const char* label_end = label_begin + label.size();
    const ImVec2 tsz = ImGui::CalcTextSize(label_begin, label_end);
    const ImU32 txt_col = Col(neumo ? palette.ink : button_override.empty() ? COL_TEXT_PRIMARY : palette.opt_txt);
    dl->AddText(SnapPos(btn_min.x + 12.f * s, ComputeTextCenterY(neumo, btn_min.y, row_h, tsz.y, label)),
                txt_col, label_begin, label_end);
  }
  // Vector downward V mark on the right (single 3-point polyline -> zero vertex alpha doubling at apex).
  const float cx = btn_max.x - std::round(15.f * s);
  const float cy = btn_min.y + row_h * 0.5f;
  const std::array<ImVec2, 3> chev{
      ImVec2{cx - 3.f * s, cy - 1.5f * s},
      ImVec2{cx, cy + 1.5f * s},
      ImVec2{cx + 3.f * s, cy - 1.5f * s},
  };
  dl->AddPolyline(chev.data(), static_cast<int>(chev.size()), Col(neumo ? palette.ink2 : COL_TEXT_SECONDARY), ImDrawFlags_None, 1.3f * s);

  const auto sync_popup_contents = [&] {
    popup->open_upward = open_upward;
    popup->anchor_min = btn_min;
    popup->anchor_max = btn_max;
    popup->selected = static_cast<int>(safe_idx);
    popup->owner_seen_this_frame = true;
    popup->options.clear();
    popup->disable_reasons.clear();
    popup->tip_line1.clear();
    popup->tip_line2.clear();
    for (size_t i = 0u; i < options.size(); ++i) {
      popup->options.emplace_back(options[i]);
      const auto reason = i < disable_reasons.size() ? disable_reasons[i] : std::string_view{};
      if (localize_reason != nullptr && !reason.empty()) {
        popup->disable_reasons.push_back(localize_reason(reason));
      } else {
        popup->disable_reasons.emplace_back(reason);
      }
      popup->tip_line1.emplace_back(i < tip_line1.size() ? tip_line1[i] : std::string_view{});
      popup->tip_line2.emplace_back(i < tip_line2.size() ? tip_line2[i] : std::string_view{});
    }
  };

  if (popup != nullptr && popup->open && popup->owner_id == static_cast<uint32_t>(widget_id)) {
    if (!vertical::ShouldKeepComboPopupOpen(disabled, true)) {
      popup->open = false;
      popup->pending_choice = -1;
      popup->pending_owner_id = 0u;
    } else {
      sync_popup_contents();
    }
  }

  if (pressed && !disabled && popup != nullptr) {
    if (popup->open && popup->owner_id == static_cast<uint32_t>(widget_id)) {
      popup->open = false;
    } else {
      popup->open = true;
      popup->just_opened = true;
      popup->owner_id = static_cast<uint32_t>(widget_id);
      sync_popup_contents();
    }
  }

  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::EndDisabled();
  ImGui::PopID();
  return res;
}

bool DrawActiveComboPopup(ComboPopupState* popup, const Palette& palette, OpticalTooltipQueue* tooltips,
                          DockMode tip_dock, ImVec2 surface_min, ImVec2 surface_max, bool is_vr) {
  if (popup == nullptr || !popup->open || popup->options.empty() ||
      !vertical::ShouldKeepComboPopupOpen(false, popup->owner_seen_this_frame)) {
    if (popup != nullptr) {
      popup->open = false;
      popup->pending_choice = -1;
      popup->pending_owner_id = 0u;
      popup->popup_top_y = 1e9f;
    }
    return false;
  }
  popup->owner_seen_this_frame = false;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  constexpr const char* POPUP_ID = "##calibra_combo_popup";
  if (std::exchange(popup->just_opened, false)) {
    ImGui::OpenPopup(POPUP_ID, ImGuiPopupFlags_None);
  }

  const vertical::DropdownPopupMetrics dm =
      vertical::ComputeDropdownPopupMetrics(popup->anchor_max.x - popup->anchor_min.x, popup->options.size(), s);
  const float item_h = neumo ? dm.item_height : std::round(28.f * s);
  const float item_gap = neumo ? dm.item_gap : std::round(2.f * s);
  const float pad = neumo ? dm.pad : std::round(4.f * s);
  const float pop_w = neumo ? dm.width : std::round(std::max(184.f * s, popup->anchor_max.x - popup->anchor_min.x));
  const float pop_h = neumo ? dm.height
      : (pad * 2.f + static_cast<float>(popup->options.size()) * item_h +
         static_cast<float>(popup->options.size() - 1u) * item_gap);

  const ImVec2 display = ImGui::GetIO().DisplaySize;
  ImVec2 pop_pos{};
  if (neumo) {
    const Vec2f vp = vertical::ComputeVerticalDropdownPos({
        .anchor_min_x = popup->anchor_min.x,
        .anchor_min_y = popup->anchor_min.y,
        .anchor_max_x = popup->anchor_max.x,
        .anchor_max_y = popup->anchor_max.y,
        .popup_w = pop_w,
        .popup_h = pop_h,
        .display_w = display.x,
        .display_h = display.y,
        .is_vr = is_vr,
        .host_bottom_y = surface_max.y,
        .ui_scale = s,
    });
    pop_pos = {vp.x, vp.y};
  } else {
    pop_pos = ComputeComboPopupPos(
        popup->anchor_min, popup->anchor_max, {pop_w, pop_h}, display, popup->open_upward, s);
  }
  const float pop_x = pop_pos.x;
  const float pop_y = pop_pos.y;
  popup->popup_top_y = pop_y;

  constexpr float kBleed = 2.f;
  ImGui::SetNextWindowPos({pop_x - kBleed, pop_y - kBleed}, ImGuiCond_Always, {0.f, 0.f});
  ImGui::SetNextWindowSize({pop_w + kBleed * 2.f, pop_h + kBleed * 2.f}, ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, 0u);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad + kBleed, pad + kBleed});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, item_gap});

  bool selected_now = false;
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
      | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings
      | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
  if (ImGui::BeginPopup(POPUP_ID, flags)) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 win_pos = SnapPos(ImGui::GetWindowPos());
    const ImVec2 wmin{win_pos.x + kBleed, win_pos.y + kBleed};
    const ImVec2 wmax{wmin.x + pop_w, wmin.y + pop_h};
    const float pop_r = neumo ? dm.popup_rounding : std::round(11.f * s);
    const float item_r = neumo ? dm.item_rounding : std::round(7.f * s);
    if (neumo) {
      dl->PushClipRect({0.f, 0.f}, {std::max(1.f, display.x), std::max(1.f, display.y)}, false);
      DrawNeumoRaised(dl, wmin, wmax, pop_r, palette.popup_top, palette.popup_bot, palette, 0.85f, NeumoRelief::Floating);
      dl->PopClipRect();
    } else {
      dl->PushClipRect({0.f, 0.f}, {std::max(1.f, display.x), std::max(1.f, display.y)}, false);
      DrawChassisShadow(dl, wmin, wmax, pop_r, 0.85f, 16);
      dl->PopClipRect();
      AddSmoothRectFilled(dl, wmin, wmax, Col(COL_POPUP_BG), pop_r, 20);
      if (wmax.x - wmin.x > 2.f * pop_r + 4.f) {
        dl->AddRectFilled({wmin.x + pop_r, wmin.y}, {wmax.x - pop_r, wmin.y + 1.f},
                          Col(COL_CHASSIS_TOP_SHEEN));
      }
    }

    {  // the font goes back before EndPopup, which checks the stacks
      const FontScope font(12.f);
      for (size_t i = 0u; i < popup->options.size(); ++i) {
        const bool opt_disabled = !popup->disable_reasons[i].empty();
        const bool is_on = (popup->selected == static_cast<int>(i));
        const ImVec2 item_min = SnapPos(ImGui::GetCursorScreenPos());
        const float item_w = pop_w - pad * 2.f;
        const ImVec2 item_max{item_min.x + item_w, item_min.y + item_h};

        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(opt_disabled);
        const bool clicked = ImGui::InvisibleButton("##pop_item", {item_w, item_h}, ImGuiButtonFlags_None);
        const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        if (neumo && hovered && !opt_disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::EndDisabled();
        ImGui::PopID();

        if (opt_disabled) {
          ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.32f);
        }
        if (neumo) {
          if (is_on) {
            DrawNeumoRecessed(dl, item_min, item_max, item_r, palette.recess_top, palette.recess_bot, palette);
          } else if (hovered && !opt_disabled) {
            constexpr Rgba hover{255, 255, 255, 11};
            AddAnalyticRoundedRectFilledGrad(dl, item_min, item_max, hover, hover, item_r);
          }
        } else if (is_on) {
          AddSmoothRectFilled(dl, item_min, item_max, Col(palette.opt_soft), item_r, 12);
        } else if (hovered && !opt_disabled) {
          AddSmoothRectFilled(dl, item_min, item_max, Col(COL_PILL_IDLE_HOVER), item_r, 12);
        }
        const ImVec2 tsz = ImGui::CalcTextSize(popup->options[i].c_str(), nullptr, false, -1.f);
        const Rgba col = neumo ? (is_on || (hovered && !opt_disabled) ? palette.ink : palette.ink2)
                               : is_on ? palette.opt_txt : (hovered && !opt_disabled ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY);
        dl->AddText(SnapPos(item_min.x + 10.f * s, ComputeTextCenterY(neumo, item_min.y, item_h, tsz.y, popup->options[i])), Col(col), popup->options[i].c_str());
        if (opt_disabled) {
          ImGui::PopStyleVar(1);
        }

        if (hovered && tooltips != nullptr) {
          if (opt_disabled) {
            tooltips->Push({
                .line1 = popup->options[i] + "在此处不可选",
                .line2 = popup->disable_reasons[i],
                .line2_warning = true,
                .anchor_min = item_min,
                .anchor_max = item_max,
                .dock = tip_dock,
                .surface_min = surface_min,
                .surface_max = surface_max,
                .popup_top_y = pop_y,
            });
          } else if (!popup->tip_line1[i].empty()) {
            tooltips->Push({
                .line1 = popup->tip_line1[i],
                .line2 = popup->tip_line2[i],
                .line2_warning = false,
                .anchor_min = item_min,
                .anchor_max = item_max,
                .dock = tip_dock,
                .surface_min = surface_min,
                .surface_max = surface_max,
                .popup_top_y = pop_y,
            });
          }
        }

        if (clicked && !opt_disabled) {
          popup->pending_choice = static_cast<int>(i);
          popup->pending_owner_id = popup->owner_id;
          popup->open = false;
          selected_now = true;
          ImGui::CloseCurrentPopup();
        }
      }
    }
    ImGui::EndPopup();
  } else {
    popup->open = false;
    popup->popup_top_y = 1e9f;
  }

  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(1);
  return selected_now;
}

WidgetResult SwitchPill(const char* id, bool* value, bool default_value, const Palette& palette, bool disabled) {
  WidgetResult res;
  if (value == nullptr) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(id ? id : "sw");
  const float w = std::round((neumo ? 44.f : 38.f) * s);
  const float h = std::round((neumo ? 22.f : 21.f) * s);
  const float pad = std::round(3.f * s);
  const float knob_r = (neumo ? 8.f : 7.5f) * s;
  const ImVec2 pos = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 max{pos.x + w, pos.y + h};

  float parent_group_alpha = 1.f;
  Rgba parent_card_top{};
  Rgba parent_card_bot{};
  const bool parent_faded = ParentTrayIsFadedGroupImpl(&parent_group_alpha, &parent_card_top, &parent_card_bot);
  const float group_alpha_before_disabled = ImGui::GetStyle().Alpha;
  ImGui::BeginDisabled(disabled);
  if (disabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, group_alpha_before_disabled * vertical::DISABLED_ROW_ALPHA);
  }
  ImGui::SetCursorScreenPos(pos);
  const bool pressed = ImGui::InvisibleButton("##sw_pill", {w, h}, ImGuiButtonFlags_None);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const bool mouse_in_clip = vertical::PointInRect(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y, CurrentDrawClipRect(dl));
  const bool popup_open = AnyPopupOrModalOpen();
  const bool hovered = !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  const bool hovered_interactive = !disabled && !popup_open && mouse_in_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  if (neumo && hovered_interactive) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  res.hovered = hovered;
  res.hovered_interactive = hovered_interactive;
  res.rect_min = pos;
  res.rect_max = max;
  if (parent_faded) {
    RecordFadedRoundedHoleImpl(pos, max, h * 0.5f);
  }

  if (!disabled && !popup_open && mouse_in_clip) {
    if (pressed) {
      *value = !(*value);
      res.changed = true;
    } else if (hovered_interactive && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
      if (*value != default_value) {
        *value = default_value;
        res.changed = true;
      }
      res.reset = true;
    }
  }

  const float cx = *value ? (max.x - pad - knob_r) : (pos.x + pad + knob_r);
  const float cy = pos.y + h * 0.5f;
  if (neumo) {
    const float cur_alpha = ImGui::GetStyle().Alpha;
    if (cur_alpha < 0.99f) {
      const float child_local = parent_faded
          ? std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f)
          : 1.f;
      const auto prep_c = [&](Rgba fg) noexcept -> Rgba {
        return vertical::ResolveFadedControlColor(fg, parent_faded, parent_card_top, child_local);
      };
      const float eff_a = parent_faded ? parent_group_alpha : cur_alpha;
      std::vector<vertical::ColoredTri2f> sw_tris;
      vertical::BuildFadedSwitchTriangles({
          .rect = {pos.x, pos.y, max.x, max.y},
          .knob_cx = cx, .knob_cy = cy, .knob_r = knob_r, .group_alpha = eff_a,
          .track_top = prep_c(*value ? palette.sw_lo : palette.groove_top),
          .track_bot = prep_c(*value ? palette.sw_hi : palette.groove_bot),
          .knob_top = prep_c(*value ? palette.sw_thumb_top : palette.ctrl_hv_top),
          .knob_bot = prep_c(*value ? palette.sw_thumb_bot : palette.ctrl_bot),
      }, &sw_tris);
      EmitColoredTrianglesImpl(dl, sw_tris);
    } else {
      if (*value) AddAnalyticRoundedRectFilledGrad(dl, pos, max, palette.sw_lo, palette.sw_hi, h * 0.5f, 90.f);
      else DrawNeumoRecessed(dl, pos, max, h * 0.5f, palette.groove_top, palette.groove_bot, palette);
      DrawNeumoCircleRaised(dl, {cx, cy}, knob_r, *value ? palette.sw_thumb_top : palette.ctrl_hv_top,
                             *value ? palette.sw_thumb_bot : palette.ctrl_bot, palette);
    }
  } else {
    const Rgba track_col = *value ? palette.opt_txt : (hovered && !disabled ? COL_SWITCH_OFF_HOVER : COL_SWITCH_OFF);
    AddSmoothRectFilled(dl, pos, max, Col(track_col), h * 0.5f, 12);
    DrawLutCircle(dl, {cx, cy}, knob_r, Col(*value ? palette.hi_ink : COL_TEXT_SECONDARY), 0.f, 36);
  }

  if (disabled) {
    ImGui::PopStyleVar(1);
  }
  ImGui::EndDisabled();
  ImGui::PopID();
  return res;
}

namespace {
void DrawFadedField(ImDrawList* dl, ImVec2 min, ImVec2 max, float radius, const Palette& pal,
                    bool recessed, bool hovered, float alpha, const Palette* swatch = nullptr) {
  using namespace vertical;
  const float s = g_current_ui_scale;
  const ImVec2 center{(min.x + max.x) * .5f, (min.y + max.y) * .5f};
  const Rgba top = recessed ? pal.recess_top : hovered ? pal.ctrl_hv_top : pal.ctrl_top;
  const Rgba bot = recessed ? pal.recess_bot : hovered ? pal.ctrl_hv_bot : pal.ctrl_bot;
  RecordFadedRoundedHoleImpl(min, max, radius);
  if (!recessed)
    DrawReliefOuter(dl, MakeRoundedContour(min, max, radius), pal, swatch ? .6f : .65f, NeumoRelief::Control);

  const auto base = [&](ImVec2 p) {
    return vertical::detail::SampleLinearGrad({min.x,min.y,max.x,max.y}, top, bot, 142.f, 1.f, p.x, p.y);
  };
  const auto distance = [&](ImVec2 p) { return (p.x - center.x) + (p.y - center.y); };
  constexpr int steps = vertical::detail::kCanonicalArcSteps;
  constexpr int count = 4 * (steps + 1);
  constexpr std::array stops{0.f, .24f, .58f, 1.f};
  constexpr std::array weights{.86f, .46f, .15f, 0.f};
  const int rings = (recessed ? 4 : 2) + (swatch ? 1 : 0);
  const auto uv = ImGui::GetFontTexUvWhitePixel();
  std::array<ImVec2, count> inner{};
  dl->PrimReserve(count * (rings - 1) * 6 + (swatch ? 0 : count*3), count * rings + (swatch ? 0 : 1));
  const int start = int(dl->_VtxCurrentIdx);
  for (int q = 0; q < 4; ++q) {
    const bool left = q == 0 || q == 3;
    const bool upper = q < 2;
    const float cx = left ? min.x + radius : max.x - radius;
    const float cy = upper ? min.y + radius : max.y - radius;
    const auto arc = vertical::detail::BuildCanonicalQuarterArc(cx, cy, radius, left, upper);
    for (int j = 0; j <= steps; ++j) {
      const int k = left ? steps - j : j;
      const ImVec2 p{arc.xs[k], arc.ys[k]};
      const ImVec2 n{(p.x - cx) / radius, (p.y - cy) / radius};
      const float light = ReliefLight(n);
      const float depth = recessed ? (light > 0.f ? 4.2f : 3.8f) * s : 1.f;
      const int i = q * (steps + 1) + j;
      for (int r = 0; r < (recessed ? 4 : 2); ++r) {
        const float inset = depth * (recessed ? stops[r] : float(r));
        const ImVec2 pt{p.x - inset*n.x, p.y - inset*n.y};
        const Rgba tint = recessed ? ScaleAlpha(light > 0.f ? pal.recess_lo : pal.recess_hi,
                                                 std::abs(light) * weights[r])
                                   : ScaleAlpha({235,240,246,17}, std::max(0.f,light));
        dl->PrimWriteVtx(pt, uv, PreCompositeOver(tint, base(pt), alpha).PackAbgr());
      }
      if (swatch) {
        const float rad = (recessed ? 4.f : 5.f)*s;
        const float offset = recessed ? (left ? -7.f : 7.f)*s : 0.f;
        inner[i] = {center.x + offset + n.x*rad, center.y + n.y*rad};
        dl->PrimWriteVtx(inner[i], uv, ScaleAlpha(base(inner[i]),alpha).PackAbgr());
      }
      for (int r = 1; r < rings; ++r) {
        const int a = start + i*rings + r, b = start + ((i+1)%count)*rings + r;
        WriteQuad(dl, a-1, b-1, b, a);
      }
    }
  }
  if (!swatch) {
    const auto middle = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(center, uv, ScaleAlpha(base(center),alpha).PackAbgr());
    for (int i=0;i<count;++i) {
      dl->PrimWriteIdx(middle);
      dl->PrimWriteIdx(static_cast<ImDrawIdx>(start + i*rings + rings-1));
      dl->PrimWriteIdx(static_cast<ImDrawIdx>(start + ((i+1)%count)*rings + rings-1));
    }
    return;
  }
  const auto wedge = [&](ImVec2 a, ImVec2 b, float side) {
    const ImU32 color = ScaleAlpha(side < 0.f ? swatch->swatch_bg : swatch->swatch_ac, alpha).PackAbgr();
    dl->PrimReserve(3,3);
    const auto first = dl->_VtxCurrentIdx;
    dl->PrimWriteVtx(center,uv,color);
    dl->PrimWriteVtx(a,uv,color);
    dl->PrimWriteVtx(b,uv,color);
    for (unsigned j=0;j<3;++j) dl->PrimWriteIdx(static_cast<ImDrawIdx>(first+j));
  };
  for (int i=0;i<count;++i) {
    const auto a=inner[i], b=inner[(i+1)%count];
    const float da=distance(a), db=distance(b);
    if (da*db < 0.f) {
      const float t=da/(da-db);
      const ImVec2 mid{std::lerp(a.x,b.x,t),std::lerp(a.y,b.y,t)};
      wedge(a,mid,da);
      wedge(mid,b,db);
    } else wedge(a,b,da+db);
  }
}

void DrawPaletteSwatch(ImDrawList* dl, ImVec2 center, ImVec2 half, const Palette& palette) {
  const auto shape = MakeRoundedContour({center.x - half.x, center.y - half.y},
                                       {center.x + half.x, center.y + half.y}, half.y);
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const float fringe = ComputeSmoothFringeWidth(g_current_ui_scale);
  const auto distance = [center](ImVec2 p) { return p.x + p.y - center.x - center.y; };
  const auto draw = [&](const ContourPoint& a, const ContourPoint& b, Rgba col) {
    dl->PrimReserve(9, 5);
    const int base = static_cast<int>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(center, uv, col.PackAbgr());
    for (const auto& [p, n] : {a, b}) {
      dl->PrimWriteVtx(p, uv, col.PackAbgr());
      dl->PrimWriteVtx({p.x + n.x * fringe, p.y + n.y * fringe}, uv, col.WithAlpha(0u).PackAbgr());
    }
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1));
    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 3));
    WriteQuad(dl, base + 1, base + 2, base + 4, base + 3);
  };
  Rgba bg = ScaleAlpha(palette.swatch_bg, ImGui::GetStyle().Alpha);
  Rgba accent = ScaleAlpha(palette.swatch_ac, ImGui::GetStyle().Alpha);
  for (int i = 0; i < shape.count; ++i) {
    const auto& a = shape.points[i];
    const auto& b = shape.points[(i + 1) % shape.count];
    const float d0 = distance(a.pos);
    const float d1 = distance(b.pos);
    if (d0 * d1 < 0.f) {
      const float t = d0 / (d0 - d1);
      const ContourPoint split{{std::lerp(a.pos.x, b.pos.x, t), std::lerp(a.pos.y, b.pos.y, t)},
                               {std::lerp(a.normal.x, b.normal.x, t), std::lerp(a.normal.y, b.normal.y, t)}};
      draw(a, split, d0 < 0.f ? bg : accent);
      draw(split, b, d1 < 0.f ? bg : accent);
    } else {
      draw(a, b, d0 + d1 < 0.f ? bg : accent);
    }
  }
}

}  // namespace

void DrawTrayField(ImDrawList* dl, ImVec2 min, ImVec2 max, float radius, const Palette& pal,
                   bool recessed, bool hovered) {
  float alpha = 1.f;
  if (ParentTrayIsFadedGroupImpl(&alpha)) {
    DrawFadedField(dl, min, max, radius, pal, recessed, hovered, alpha);
  } else if (recessed) {
    DrawNeumoRecessed(dl, min, max, radius, pal.recess_top, pal.recess_bot, pal);
  } else {
    DrawNeumoRaised(dl, min, max, radius, hovered ? pal.ctrl_hv_top : pal.ctrl_top,
                    hovered ? pal.ctrl_hv_bot : pal.ctrl_bot, pal, .65f);
  }
}

PaletteDotsResult PaletteDots(const char* id, uint32_t* selected_palette) {
  PaletteDotsResult res;
  if (selected_palette == nullptr) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(id ? id : "pal_dots");
  const float gap = std::round(9.f * s);
  const float dot_h = std::round((neumo ? 20.f : 14.f) * s);
  const float row_h = std::round((neumo ? 26.f : 22.f) * s);
  const ImVec2 start = SnapPos(ImGui::GetCursorScreenPos());
  ImDrawList* dl = ImGui::GetWindowDrawList();

  float cursor_x = start.x;
  const float y = std::round(start.y + (row_h - dot_h) * 0.5f);
  for (uint32_t i = 0u; i < static_cast<uint32_t>(PALETTES.size()); ++i) {
    const bool is_on = (*selected_palette == i);
    const float dot_w = std::round((neumo ? (is_on ? 36.f : 20.f) : (is_on ? 28.f : 14.f)) * s);
    const ImVec2 dmin{cursor_x, y};
    const ImVec2 dmax{cursor_x + dot_w, y + dot_h};

    ImGui::PushID(static_cast<int>(i));
    ImGui::SetCursorScreenPos({cursor_x, start.y});
    if (ImGui::InvisibleButton("##pal_dot", {dot_w, row_h}, ImGuiButtonFlags_None)) {
      if (*selected_palette != i) {
        *selected_palette = i;
        res.changed = true;
      }
    }
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
    if (neumo && hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();

    if (hovered) {
      res.hovered = static_cast<int>(i);
      res.hovered_min = dmin;
      res.hovered_max = dmax;
    }

    if (neumo) {
      const Palette& pal = CurrentPalette();
      float alpha = 1.f;
      if (ParentTrayIsFadedGroupImpl(&alpha)) {
        DrawFadedField(dl, dmin, dmax, dot_h * .5f, pal, is_on, hovered, alpha, &PALETTES[i]);
      } else {
        if (is_on) DrawNeumoRecessed(dl, dmin, dmax, dot_h * 0.5f, pal.recess_top, pal.recess_bot, pal);
        else DrawNeumoRaised(dl, dmin, dmax, dot_h * 0.5f, hovered ? pal.ctrl_hv_top : pal.ctrl_top,
                              hovered ? pal.ctrl_hv_bot : pal.ctrl_bot, pal, 0.6f);
        DrawPaletteSwatch(dl, {(dmin.x + dmax.x) * 0.5f, (dmin.y + dmax.y) * 0.5f},
                           {(is_on ? 11.f : 5.f) * s, (is_on ? 4.f : 5.f) * s}, PALETTES[i]);
      }
    } else {
      const Rgba dot_col = is_on ? PALETTES[i].dot : ScaleAlpha(PALETTES[i].dot, hovered ? 0.76f : 0.38f);
      AddSmoothRectFilled(dl, dmin, dmax, Col(dot_col), dot_h * 0.5f, 12);
    }
    cursor_x += dot_w + gap;
  }

  res.selected = static_cast<int>(*selected_palette < PALETTES.size() ? *selected_palette : 0u);
  ImGui::SetCursorScreenPos({start.x, start.y + row_h});
  ImGui::Dummy({cursor_x - start.x, 0.f});
  ImGui::PopID();
  return res;
}

std::string FormatVirtualKeyName(uint32_t vk) {
  if (vk == 0u) return "未绑定";
  if (vk >= VK_F1 && vk <= VK_F24) return std::format("F{}", vk - VK_F1 + 1u);
  switch (vk) {
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_INSERT: return "Insert";
    case VK_DELETE: return "Delete";
    case VK_PRIOR: return "PageUp";
    case VK_NEXT: return "PageDown";
    case VK_UP: return "Up";
    case VK_DOWN: return "Down";
    case VK_LEFT: return "Left";
    case VK_RIGHT: return "Right";
    case VK_SPACE: return "Space";
    case VK_TAB: return "Tab";
    case VK_BACK: return "Backspace";
    case VK_RETURN: return "Enter";
    case VK_PAUSE: return "Pause";
    default: break;
  }
  const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
  if (sc != 0u) {
    std::array<wchar_t, 64> wbuf{};
    const int wlen = GetKeyNameTextW(static_cast<LONG>(sc << 16u), wbuf.data(), static_cast<int>(wbuf.size()));
    if (wlen > 0) {
      const int bytes = WideCharToMultiByte(CP_UTF8, 0, wbuf.data(), wlen, nullptr, 0, nullptr, nullptr);
      if (bytes > 0) {
        std::string utf8(static_cast<size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wbuf.data(), wlen, utf8.data(), bytes, nullptr, nullptr);
        return utf8;
      }
    }
  }
  return std::format("Key {:#04x}", vk);
}

HotkeyPillResult HotkeyPill(const char* id, std::string_view target_key, uint32_t* vk, uint32_t default_vk,
                            bool clearable, OverlayState* state, uint32_t last_key_pressed,
                            const Palette& palette, float min_width) {
  HotkeyPillResult res;
  if (vk == nullptr || state == nullptr) return res;

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  ImGui::PushID(id ? id : "hk_pill");
  const bool capturing_here = state->capturing_key && state->capturing_key_target == target_key;
  const std::string text = capturing_here ? std::string("请按键...") : FormatVirtualKeyName(*vk);
  const FontScope font(12.f);
  const ImVec2 tsz = ImGui::CalcTextSize(text.c_str(), nullptr, false, -1.f);
  const float w = std::round(std::max(min_width, tsz.x + 26.f * s));
  const float h = std::round((neumo ? 31.f : 30.f) * s);
  const ImVec2 pos = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 max{pos.x + w, pos.y + h};
  res.rect_min = pos;
  res.rect_max = max;

  ImGui::SetCursorScreenPos(pos);
  const bool pressed = ImGui::InvisibleButton("##hk_btn", {w, h}, ImGuiButtonFlags_None);
  const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
  if (neumo && hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  res.hovered = hovered;

  if (capturing_here) {
    state->capture_seen = std::chrono::steady_clock::now();
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
      if (clearable && *vk != 0u) {
        *vk = 0u;
        res.changed = true;
      } else if (!clearable && *vk != default_vk) {
        *vk = default_vk;
        res.changed = true;
      }
      state->capturing_key = false;
      state->capturing_key_target.reset();
    } else if (last_key_pressed != 0u) {
      if (last_key_pressed != VK_ESCAPE && last_key_pressed <= 255u) {
        if (*vk != last_key_pressed) {
          *vk = last_key_pressed;
          res.changed = true;
        }
      }
      state->capturing_key = false;
      state->capturing_key_target.reset();
      state->key_captured_this_frame = true;
    }
  } else {
    if (pressed) {
      state->capturing_key = true;
      state->capturing_key_target = target_key;
      state->capture_seen = std::chrono::steady_clock::now();
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false)) {
      const uint32_t target_reset = clearable ? 0u : default_vk;
      if (*vk != target_reset) {
        *vk = target_reset;
        res.changed = true;
      }
    }
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (neumo) {
    DrawTrayField(dl, pos, max, 10.f * s, palette, capturing_here, hovered);
  } else {
    const Rgba bg = capturing_here ? palette.opt_txt : (hovered ? COL_COMBO_HOVER : COL_COMBO_BG);
    AddSmoothRectFilled(dl, pos, max, Col(bg), std::round(9.f * s), 12);
  }
  const Rgba txt_col = neumo ? (capturing_here ? palette.ac_hi : *vk == 0u ? palette.ink3 : palette.ink)
      : capturing_here ? palette.hi_ink : (*vk == 0u ? COL_TEXT_MUTED : palette.opt_txt);
  dl->AddText(SnapPos(pos.x + (w - tsz.x) * 0.5f, ComputeTextCenterY(neumo, pos.y, h, tsz.y, text)), Col(txt_col), text.c_str());

  ImGui::PopID();
  return res;
}

WidgetResult CapsuleButton(const CapsuleButtonSpec& spec, const Palette& palette) {
  WidgetResult res;
  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  const char* lbl = spec.label ? spec.label : "";
  ImGui::PushID(spec.id ? spec.id : lbl);
  const FontScope font(spec.font_px);
  const ImVec2 tsz = ImGui::CalcTextSize(lbl, nullptr, false, -1.f);
  const CapsuleIcon icon = spec.reset_icon ? CapsuleIcon::Reset : spec.icon;
  const bool reset = icon == CapsuleIcon::Reset;
  const float ico_sz = reset ? std::round((neumo ? vertical::HEADER_RESET_ICON_SIZE : 12.f) * s)
                             : (icon == CapsuleIcon::None ? 0.f : 14.f * s);
  const float default_gap = reset ? std::round((neumo ? vertical::HEADER_RESET_ICON_GAP : 6.f) * s)
                                  : (icon == CapsuleIcon::None ? 0.f : std::round(5.f * s));
  const float ico_gap = (icon == CapsuleIcon::None) ? 0.f : (spec.icon_gap >= 0.f ? spec.icon_gap : default_gap);
  const float content_w = ico_sz + ico_gap + tsz.x;
  const float w = std::round(spec.width > 0.f ? spec.width : (content_w + spec.pad_x * 2.f));
  const float h = std::round(spec.height);
  const ImVec2 pos = SnapPos(ImGui::GetCursorScreenPos());
  const ImVec2 max{pos.x + w, pos.y + h};
  res.rect_min = pos;
  res.rect_max = max;

  float parent_group_alpha = 1.f;
  Rgba parent_card_top{};
  Rgba parent_card_bot{};
  const bool parent_faded = ParentTrayIsFadedGroupImpl(&parent_group_alpha, &parent_card_top, &parent_card_bot);
  const bool alpha_fade = spec.disabled;
  ImGui::BeginDisabled(neumo ? false : spec.disabled);
  if (alpha_fade) {
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (reset && !neumo ? 0.30f : 0.34f));
  }
  ImGui::SetCursorScreenPos(pos);
  if (neumo && spec.disabled) ImGui::BeginDisabled();
  const bool pressed = ImGui::InvisibleButton("##cap_btn", {w, h}, ImGuiButtonFlags_None);
  if (neumo && spec.disabled) ImGui::EndDisabled();
  const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  if (neumo && hovered && !spec.disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  const bool held = !spec.disabled && ImGui::IsItemActive();
  res.hovered = hovered;
  res.changed = pressed && !spec.disabled;

  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (parent_faded) {
    RecordFadedRoundedHoleImpl(pos, max, spec.rounding);
  }
  Rgba txt_col;
  if (neumo) {
    const float cur_alpha = ImGui::GetStyle().Alpha;
    if (parent_faded) {
      const float child_local = std::clamp(cur_alpha / std::max(1e-4f, parent_group_alpha), 0.f, 1.f);
      const Rgba top_c = spec.disabled ? palette.card_top
          : (held || (spec.active && !spec.primary_cta)) ? palette.recess_top
          : (spec.primary_cta ? (hovered ? palette.ac_hot : palette.ac_hi)
                              : (hovered ? palette.ctrl_hv_top : palette.ctrl_top));
      const Rgba bot_c = spec.disabled ? palette.card_bot
          : (held || (spec.active && !spec.primary_cta)) ? palette.recess_bot
          : (spec.primary_cta ? palette.sw_lo : (hovered ? palette.ctrl_hv_bot : palette.ctrl_bot));
      std::vector<vertical::ColoredTri2f> btn_tris;
      vertical::BuildFadedRoundedControlTriangles(
          {pos.x, pos.y, max.x, max.y}, spec.rounding, top_c, bot_c,
          parent_group_alpha, true, parent_card_top, parent_card_bot, child_local, nullptr, &btn_tris);
      EmitColoredTrianglesImpl(dl, btn_tris);
      if (!spec.disabled) {
        if (held || (spec.active && !spec.primary_cta))
          DrawNeumoRecessedOutlineOnly(dl,pos,max,spec.rounding,palette);
        else DrawNeumoRaisedOutlineOnly(dl,pos,max,spec.rounding,palette,0.7f);
      }
    } else if (spec.disabled) {
      AddAnalyticRoundedRectFilledGrad(dl, pos, max, palette.card_top, palette.card_bot, spec.rounding);
    } else if (held || (spec.active && !spec.primary_cta)) {
      DrawNeumoRecessed(dl, pos, max, spec.rounding, palette.recess_top, palette.recess_bot, palette);
    } else {
      const Rgba top = spec.primary_cta ? (hovered ? palette.ac_hot : palette.ac_hi)
                                        : hovered ? palette.ctrl_hv_top : palette.ctrl_top;
      const Rgba bot = spec.primary_cta ? palette.sw_lo : hovered ? palette.ctrl_hv_bot : palette.ctrl_bot;
      DrawNeumoRaised(dl, pos, max, spec.rounding, top, bot, palette, 0.7f);
    }
    txt_col = spec.disabled ? palette.ink3 :
        spec.primary_cta && !held ? palette.ac_ink : held ? palette.ink :
        spec.active ? palette.ac_hi : reset && !hovered ? palette.ink2 : palette.ink;
  } else {
    Rgba bg{};
    if (reset) {
      bg = held                         ? COL_PILL_PRESS
          : (hovered && !spec.disabled) ? COL_PILL_ON
                                        : COL_RST_IDLE_BG;
    } else {
      bg = spec.active ? palette.opt_txt
          : spec.soft_active      ? (hovered && !spec.disabled ? COL_PILL_ON_HOVER : COL_PILL_ON)
          : held                  ? COL_PILL_PRESS
          : (hovered && !spec.disabled) ? (spec.subtle_bg ? COL_PILL_ON : COL_COMBO_HOVER)
                                        : (spec.subtle_bg ? COL_PILL_IDLE_HOVER : COL_COMBO_BG);
    }
    AddSmoothRectFilled(dl, pos, max, Col(bg), spec.rounding, 12);

    txt_col = reset ? ((hovered && !spec.disabled) ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY)
        : spec.active                    ? palette.hi_ink
        : (spec.soft_active || (hovered && !spec.disabled)) ? COL_TEXT_PRIMARY
                                                            : COL_TEXT_SECONDARY;
  }
  const ImU32 txt_u32 = Col(txt_col);
  const float start_x = pos.x + (w - content_w) * 0.5f;
  const ImVec2 ic{start_x + ico_sz * 0.5f, pos.y + h * 0.5f};
  if (reset) {
    if (neumo && vertical::HEADER_RESET_USES_ARC_ICON) {
      DrawResetArcIcon(dl, ic, ico_sz, txt_col);
    } else {
      const float vs = ico_sz / 16.f;
      const auto pt = [&](float vx, float vy) -> ImVec2 {
        return {ic.x + (vx - 8.f) * vs, ic.y + (vy - 8.f) * vs};
      };
      dl->PathClear();
      static const auto arc = [] {
        std::array<Vec2f, 33> points{};
        for (size_t i = 0; i < points.size(); ++i) {
          const float angle = DegToRad(-150.f + 305.f * static_cast<float>(i) / 32.f);
          points[i] = {std::cos(angle), std::sin(angle)};
        }
        return points;
      }();
      const float arc_radius = 4.8f * vs;
      for (const auto [x, y] : arc) dl->PathLineTo({ic.x + arc_radius * x, ic.y + arc_radius * y});
      dl->PathStroke(txt_u32, ImDrawFlags_None, 1.4f * s);
      const std::array<ImVec2, 3> arrow{pt(2.6f, 4.2f), pt(4.1f, 6.6f), pt(6.5f, 5.4f)};
      dl->AddPolyline(arrow.data(), static_cast<int>(arrow.size()), txt_u32, ImDrawFlags_None, 1.4f * s);
    }
  } else if (icon == CapsuleIcon::Split) {
    DrawSplitEmblem(dl, ic, (14.f / 16.f) * s, txt_col);
  } else if (icon == CapsuleIcon::Dock) {
    DrawDockEmblem(dl, ic, (14.f / 16.f) * s, false, txt_u32);
  }
  dl->AddText(SnapPos(start_x + ico_sz + ico_gap, ComputeTextCenterY(neumo, pos.y, h, tsz.y, lbl)), txt_u32, lbl);

  if (alpha_fade) {
    ImGui::PopStyleVar(1);
  }
  ImGui::EndDisabled();
  ImGui::PopID();
  return res;
}

void DrawSplitScreenOverlay(OverlayState* state, const Palette& palette, bool interactive,
                            OpticalTooltipQueue* tooltips) {
  if (state == nullptr || !state->split_compare) {
    if (state != nullptr) state->split_dragging = false;
    return;
  }

  const float s = g_current_ui_scale;
  const bool neumo = g_visual_style == VisualStyle::NeumoDark;
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x <= 1.f || display.y <= 1.f) return;

  state->split_ratio = std::clamp(state->split_ratio, SPLIT_RATIO_MIN, SPLIT_RATIO_MAX);
  const float split_x = std::round(state->split_ratio * display.x);
  const float grip_y = std::round(display.y * 0.41f);
  const float grip_r = std::round(19.f * s);
  const float win_half = std::round(22.f * s);

  const ImVec2 grip_min{split_x - grip_r, grip_y - grip_r};
  const ImVec2 grip_max{split_x + grip_r, grip_y + grip_r};

  if (interactive) {
    ImGui::SetNextWindowPos({split_x - win_half, grip_y - win_half}, ImGuiCond_Always, {0.f, 0.f});
    ImGui::SetNextWindowSize({win_half * 2.f, win_half * 2.f}, ImGuiCond_Always);
    const ImGuiWindowFlags grip_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##calibra_split_grip_host", nullptr, grip_flags)) {
      ImGui::SetCursorScreenPos({split_x - win_half, grip_y - win_half});
      ImGui::InvisibleButton("##calibra_split_grip", {win_half * 2.f, win_half * 2.f}, ImGuiButtonFlags_None);
      state->split_dragging = ImGui::IsItemActive();
      const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_None);
      if (hovered || state->split_dragging) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      }
      if (state->split_dragging) {
        state->split_ratio = std::clamp(ImGui::GetIO().MousePos.x / display.x, SPLIT_RATIO_MIN, SPLIT_RATIO_MAX);
      } else if (hovered && tooltips != nullptr) {
        tooltips->Push({
            .line1 = "左右拖动分屏线实时比对原画与增强效果",
            .line2 = "",
            .line2_warning = false,
            .anchor_min = grip_min,
            .anchor_max = grip_max,
            .dock = DockMode::TopIslandBottom,
            .surface_min = grip_min,
            .surface_max = grip_max,
        });
      }
    }
    ImGui::End();
  } else {
    state->split_dragging = false;
  }

  const float live_x = std::round(state->split_ratio * display.x);
  DrawOnBackgroundOverlay("##calibra_split_overlay", [&](ImDrawList* dl) {
    const float line_hw = std::max(1.f, std::round(1.f * s));
    dl->AddRectFilled({live_x - line_hw, 0.f}, {live_x + line_hw, display.y}, Col(COL_SPLIT_LINE), 0.f, ImDrawFlags_None);

    const FontScope tag_font(12.f);
    constexpr const char* TAG_LEFT = "原画";
    constexpr const char* TAG_RIGHT = "CaLibra";
    const ImVec2 lsz = ImGui::CalcTextSize(TAG_LEFT, nullptr, false, -1.f);
    const ImVec2 rsz = ImGui::CalcTextSize(TAG_RIGHT, nullptr, false, -1.f);
    const float tag_h = std::round(26.f * s);
    const float tag_y0 = std::round((neumo ? 68.f : 82.f) * s);
    const float tag_y1 = tag_y0 + tag_h;
    const float tag_pad_x = std::round(12.f * s);
    const float tag_gap = std::round(14.f * s);
    const float tag_margin = std::round(8.f * s);
    const float tag_r = tag_h * 0.5f;

    const float lw = std::round(lsz.x + tag_pad_x * 2.f);
    const float lx1 = std::round(std::max(lw + tag_margin, live_x - tag_gap));
    const float lx0 = lx1 - lw;
    if (neumo) {
      DrawNeumoRaised(dl, {lx0, tag_y0}, {lx1, tag_y1}, tag_r, palette.card_top, palette.card_bot, palette, 0.65f);
    } else {
      AddSmoothRectFilled(dl, {lx0, tag_y0}, {lx1, tag_y1}, Col(COL_SPLIT_TAG_BG), tag_r, 12);
      AddSmoothRect(dl, {lx0 - 0.5f, tag_y0 - 0.5f}, {lx1 + 0.5f, tag_y1 + 0.5f}, Col(COL_CHASSIS_BORDER), tag_r + 0.5f, 12, 1.f);
    }
    dl->AddText(SnapPos(lx0 + tag_pad_x, ComputeTextCenterY(neumo, tag_y0, tag_h, lsz.y, TAG_LEFT)), Col(neumo ? palette.ink2 : COL_TEXT_SECONDARY), TAG_LEFT);

    const float rw = std::round(rsz.x + tag_pad_x * 2.f);
    const float rx0 = std::round(std::min(display.x - rw - tag_margin, live_x + tag_gap));
    const float rx1 = rx0 + rw;
    if (neumo) {
      DrawNeumoRaised(dl, {rx0, tag_y0}, {rx1, tag_y1}, tag_r, palette.card_top, palette.card_bot, palette, 0.65f);
    } else {
      AddSmoothRectFilled(dl, {rx0, tag_y0}, {rx1, tag_y1}, Col(COL_SPLIT_TAG_BG), tag_r, 12);
      AddSmoothRect(dl, {rx0 - 0.5f, tag_y0 - 0.5f}, {rx1 + 0.5f, tag_y1 + 0.5f}, Col(COL_CHASSIS_BORDER), tag_r + 0.5f, 12, 1.f);
    }
    dl->AddText(SnapPos(rx0 + tag_pad_x, ComputeTextCenterY(neumo, tag_y0, tag_h, rsz.y, TAG_RIGHT)), Col(neumo ? palette.ink : palette.opt_txt), TAG_RIGHT);

    const ImVec2 grip_center{live_x, grip_y};
    if (neumo) {
      DrawNeumoCircleRaised(dl, grip_center, grip_r, palette.ac_hi, palette.sw_lo, palette);
    } else {
      DrawLutCircle(dl, grip_center, grip_r, Col(palette.opt_txt));
      DrawLutCircle(dl, grip_center, grip_r + 0.5f, Col(COL_CHASSIS_BORDER), 1.f);
    }
    dl->AddLine({live_x - 3.2f * s, grip_y - 5.f * s}, {live_x - 3.2f * s, grip_y + 5.f * s}, Col(neumo ? palette.ac_ink : palette.hi_ink), 1.6f * s);
    dl->AddLine({live_x + 3.2f * s, grip_y - 5.f * s}, {live_x + 3.2f * s, grip_y + 5.f * s}, Col(neumo ? palette.ac_ink : palette.hi_ink), 1.6f * s);
  });
}

void DrawPersonPickOverlay(OverlayState* state, const Palette& palette, ImVec2 panel_min, ImVec2 panel_max,
                           bool popup_or_modal_open, sources::PersonDepthState depth, bool ray_reconstruction) {
  if (state == nullptr || !state->person_pick.active) return;

  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 display = io.DisplaySize;
  if (display.x <= 1.f || display.y <= 1.f) return;

  const float s = g_current_ui_scale;
  const ImVec2 mouse = io.MousePos;
  static_cast<void>(sources::StepPersonPickPointer(
      &state->person_pick,
      {.mouse_x = mouse.x,
       .mouse_y = mouse.y,
       .display_w = display.x,
       .display_h = display.y,
       .panel_x0 = panel_min.x,
       .panel_y0 = panel_min.y,
       .panel_x1 = panel_max.x,
       .panel_y1 = panel_max.y,
       .left_down = ImGui::IsMouseDown(ImGuiMouseButton_Left),
       .left_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left, false),
       .left_released = ImGui::IsMouseReleased(ImGuiMouseButton_Left),
       .popup_or_modal_open = popup_or_modal_open}));

  const std::string_view tip = vertical::PersonPickCursorTip(state->person_pick, depth, ray_reconstruction);
  if (tip.empty()) return;
  DrawOnForegroundOverlay("##calibra_person_pick_tip", [&](ImDrawList* dl) {
    const FontScope tip_font(13.f);
    const ImVec2 tsz = ImGui::CalcTextSize(tip.data(), tip.data() + tip.size());
    const float pad_x = std::round(12.f * s);
    const float pad_y = std::round(7.f * s);
    const float box_w = std::round(tsz.x + pad_x * 2.f);
    const float box_h = std::round(tsz.y + pad_y * 2.f);
    const float rounding = std::round(9.f * s);
    const float margin = std::round(8.f * s);
    float x0 = std::round(mouse.x + 22.f * s);
    float y0 = std::round(mouse.y + 14.f * s);
    if (x0 + box_w + margin > display.x) x0 = std::round(std::max(margin, mouse.x - box_w - 14.f * s));
    if (y0 + box_h + margin > display.y) y0 = std::round(std::max(margin, mouse.y - box_h - 12.f * s));
    const ImVec2 bmin{x0, y0};
    const ImVec2 bmax{x0 + box_w, y0 + box_h};
    DrawNeumoRaised(dl, bmin, bmax, rounding, palette.popup_top, palette.popup_bot, palette, 0.94f, NeumoRelief::DeepFloating);
    AddSmoothRect(dl, bmin, bmax, Col(palette.ink3.WithAlpha(88u)), rounding, 12, 1.f);
    dl->AddText(SnapPos(x0 + pad_x, ComputeTextCenterY(true, y0, box_h, tsz.y, tip)),
                Col(palette.ink), tip.data(), tip.data() + tip.size());
  });
}

}  // namespace calibra::ui::r24
