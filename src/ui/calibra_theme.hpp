#pragma once

// Pure C++20 visual tokens, material palettes, and geometry arithmetic for CaLibra UI.
// Intentionally free of ImGui/ReShade headers so calibra_unit_tests can test all math offline.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <string_view>

namespace calibra::ui::r24 {
enum class VisualStyle : uint8_t { ClassicR24 = 0u, NeumoDark = 1u };

enum class PaletteId : uint32_t {
  Slate = 0u,
  Moss = 1u,
  Clay = 2u,
  Teal = 3u,
  Plum = 4u,
};

struct Rgba {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t a = 255;

  [[nodiscard]] constexpr uint32_t PackAbgr() const noexcept {
    return (static_cast<uint32_t>(a) << 24u) | (static_cast<uint32_t>(b) << 16u) | (static_cast<uint32_t>(g) << 8u)
         | static_cast<uint32_t>(r);
  }

  [[nodiscard]] constexpr Rgba WithAlpha(uint8_t new_alpha) const noexcept {
    return {r, g, b, new_alpha};
  }

  [[nodiscard]] constexpr bool IsEmptyRgb() const noexcept {
    return r == 0u && g == 0u && b == 0u;
  }

  friend constexpr bool operator==(const Rgba&, const Rgba&) = default;
};

[[nodiscard]] inline uint8_t RoundClampedByte(float value) noexcept {
  const float clamped = std::clamp(value, 0.f, 255.f);
  const auto whole = static_cast<uint8_t>(clamped);
  return static_cast<uint8_t>(whole + (clamped - static_cast<float>(whole) >= 0.5f));
}

// Scales color alpha by ImGui style alpha (0..1); leaves alpha byte-identical when factor >= 0.999f.
[[nodiscard]] inline Rgba ScaleAlpha(Rgba c, float factor) noexcept {
  const float clamped = std::clamp(factor, 0.f, 1.f);
  if (clamped >= 0.999f) return c;
  c.a = RoundClampedByte(static_cast<float>(c.a) * clamped);
  return c;
}

struct ClassicR24Palette {
  std::string_view key;
  std::string_view name_zh;
  Rgba hi;
  Rgba mid;
  Rgba lo;
  Rgba dot;
  Rgba hi_top;
  Rgba hi_bot;
  Rgba hi_ink;
  Rgba opt_txt;
  Rgba opt_soft;
  Rgba arc_rgb;
  Rgba tip;
  Rgba pip;
};

inline constexpr std::array<ClassicR24Palette, 5> CLASSIC_R24_PALETTES{{
    {
        .key = "Champagne",
        .name_zh = "柔雾香槟",
        .hi = {246, 232, 206, 255},
        .mid = {216, 184, 136, 255},
        .lo = {142, 110, 66, 255},
        .dot = {229, 206, 166, 255},
        .hi_top = {234, 214, 179, 255},
        .hi_bot = {214, 188, 147, 255},
        .hi_ink = {23, 20, 14, 255},
        .opt_txt = {229, 206, 166, 255},
        .opt_soft = {229, 206, 166, 38},
        .arc_rgb = {232, 210, 172, 255},
        .tip = {251, 246, 236, 255},
        .pip = {229, 206, 166, 255},
    },
    {
        .key = "Glacier",
        .name_zh = "冰川雾蓝",
        .hi = {222, 239, 252, 255},
        .mid = {140, 184, 222, 255},
        .lo = {74, 116, 154, 255},
        .dot = {156, 193, 230, 255},
        .hi_top = {170, 208, 242, 255},
        .hi_bot = {136, 177, 218, 255},
        .hi_ink = {14, 21, 31, 255},
        .opt_txt = {164, 200, 236, 255},
        .opt_soft = {156, 193, 230, 38},
        .arc_rgb = {162, 198, 236, 255},
        .tip = {240, 247, 254, 255},
        .pip = {164, 200, 236, 255},
    },
    {
        .key = "Cardamom",
        .name_zh = "豆蔻浅翠",
        .hi = {220, 242, 232, 255},
        .mid = {140, 192, 168, 255},
        .lo = {76, 124, 104, 255},
        .dot = {159, 208, 188, 255},
        .hi_top = {174, 219, 200, 255},
        .hi_bot = {139, 192, 170, 255},
        .hi_ink = {13, 24, 20, 255},
        .opt_txt = {165, 213, 193, 255},
        .opt_soft = {159, 208, 188, 38},
        .arc_rgb = {164, 212, 192, 255},
        .tip = {239, 250, 245, 255},
        .pip = {165, 213, 193, 255},
    },
    {
        .key = "Sandstone",
        .name_zh = "晨曦暖砂",
        .hi = {248, 228, 214, 255},
        .mid = {216, 162, 132, 255},
        .lo = {146, 96, 70, 255},
        .dot = {226, 187, 176, 255},
        .hi_top = {234, 199, 189, 255},
        .hi_bot = {209, 166, 154, 255},
        .hi_ink = {26, 18, 16, 255},
        .opt_txt = {229, 193, 183, 255},
        .opt_soft = {226, 187, 176, 38},
        .arc_rgb = {230, 192, 182, 255},
        .tip = {252, 243, 240, 255},
        .pip = {229, 193, 183, 255},
    },
    {
        .key = "Iris",
        .name_zh = "月影鸢尾",
        .hi = {234, 228, 250, 255},
        .mid = {172, 156, 214, 255},
        .lo = {106, 90, 148, 255},
        .dot = {190, 184, 230, 255},
        .hi_top = {204, 199, 240, 255},
        .hi_bot = {169, 162, 214, 255},
        .hi_ink = {20, 18, 30, 255},
        .opt_txt = {197, 192, 234, 255},
        .opt_soft = {190, 184, 230, 38},
        .arc_rgb = {196, 190, 236, 255},
        .tip = {245, 244, 253, 255},
        .pip = {197, 192, 234, 255},
    },
}};

[[nodiscard]] constexpr const ClassicR24Palette& ClassicR24PaletteFor(uint32_t index) noexcept {
  return CLASSIC_R24_PALETTES[index < CLASSIC_R24_PALETTES.size() ? index : 0u];
}

struct Palette {
  PaletteId id = PaletteId::Slate;
  std::string_view key;
  std::string_view name_zh;
  Rgba swatch_bg;
  Rgba swatch_ac;
  Rgba geo_rgb;
  Rgba chassis_top;
  Rgba chassis_bot;
  Rgba card_top;
  Rgba card_bot;
  Rgba ctrl_top;
  Rgba ctrl_bot;
  Rgba ctrl_hv_top;
  Rgba ctrl_hv_bot;
  Rgba recess_top;
  Rgba recess_bot;
  Rgba recess_lo;
  Rgba recess_hi;
  Rgba groove_top;
  Rgba groove_bot;
  Rgba out_hi;
  Rgba out_lo;
  Rgba ink;
  Rgba ink2;
  Rgba ink3;
  Rgba ac_lo;
  Rgba ac_hi;
  Rgba ac_hot;
  Rgba ac_ink;
  Rgba sw_lo;
  Rgba sw_hi;
  Rgba sw_thumb_top;
  Rgba sw_thumb_bot;
  Rgba neg_lo;
  Rgba neg_hi;
  Rgba popup_top;
  Rgba popup_bot;
  Rgba tip_top;
  Rgba tip_bot;
  Rgba knob_cradle_lo;
  Rgba knob_cradle_hi;
  Rgba knob_cap_top;
  Rgba knob_cap_mid;
  Rgba knob_cap_bot;
  Rgba knob_dot_off;

  // The exact accents consumed by the classic ReShade controls.
  Rgba hi;
  Rgba mid;
  Rgba lo;
  Rgba dot;
  Rgba hi_top;
  Rgba hi_bot;
  Rgba hi_ink;
  Rgba opt_txt;
  Rgba opt_soft;
  Rgba arc_rgb;
  Rgba tip;
  Rgba pip;
};

inline constexpr std::array<Palette, 5> PALETTES{{
    {
        .id = PaletteId::Slate,
        .key = "Slate",
        .name_zh = "北境石板",
        .swatch_bg = {42, 52, 62, 255},
        .swatch_ac = {223, 210, 194, 255},
        .geo_rgb = {204, 218, 234, 255},
        .chassis_top = {30, 36, 43, 249},
        .chassis_bot = {23, 28, 34, 249},
        .card_top = {36, 44, 52, 255},
        .card_bot = {31, 38, 45, 255},
        .ctrl_top = {43, 52, 62, 255},
        .ctrl_bot = {36, 44, 53, 255},
        .ctrl_hv_top = {50, 60, 71, 255},
        .ctrl_hv_bot = {41, 50, 60, 255},
        .recess_top = {30, 37, 45, 255},
        .recess_bot = {34, 42, 51, 255},
        .recess_lo = {7, 10, 14, 138},
        .recess_hi = {124, 142, 164, 38},
        .groove_top = {24, 30, 37, 255},
        .groove_bot = {31, 38, 47, 255},
        .out_hi = {112, 130, 150, 43},
        .out_lo = {6, 9, 13, 173},
        .ink = {237, 231, 221, 255},
        .ink2 = {169, 180, 191, 255},
        .ink3 = {127, 139, 152, 255},
        .ac_lo = {109, 126, 143, 255},
        .ac_hi = {223, 210, 194, 255},
        .ac_hot = {245, 239, 230, 255},
        .ac_ink = {25, 30, 36, 255},
        .sw_lo = {102, 120, 136, 255},
        .sw_hi = {207, 195, 176, 255},
        .sw_thumb_top = {43, 52, 62, 255},
        .sw_thumb_bot = {29, 35, 42, 255},
        .neg_lo = {74, 90, 106, 255},
        .neg_hi = {136, 154, 170, 255},
        .popup_top = {39, 48, 57, 255},
        .popup_bot = {30, 37, 45, 255},
        .tip_top = {36, 44, 52, 250},
        .tip_bot = {27, 33, 40, 250},
        .knob_cradle_lo = {28, 35, 42, 255},
        .knob_cradle_hi = {40, 49, 58, 255},
        .knob_cap_top = {46, 56, 67, 255},
        .knob_cap_mid = {38, 46, 55, 255},
        .knob_cap_bot = {32, 39, 47, 255},
        .knob_dot_off = {169, 180, 191, 56},
        .hi = CLASSIC_R24_PALETTES[0].hi,
        .mid = CLASSIC_R24_PALETTES[0].mid,
        .lo = CLASSIC_R24_PALETTES[0].lo,
        .dot = CLASSIC_R24_PALETTES[0].dot,
        .hi_top = CLASSIC_R24_PALETTES[0].hi_top,
        .hi_bot = CLASSIC_R24_PALETTES[0].hi_bot,
        .hi_ink = CLASSIC_R24_PALETTES[0].hi_ink,
        .opt_txt = CLASSIC_R24_PALETTES[0].opt_txt,
        .opt_soft = CLASSIC_R24_PALETTES[0].opt_soft,
        .arc_rgb = CLASSIC_R24_PALETTES[0].arc_rgb,
        .tip = CLASSIC_R24_PALETTES[0].tip,
        .pip = CLASSIC_R24_PALETTES[0].pip,
    },
    {
        .id = PaletteId::Moss,
        .key = "Moss",
        .name_zh = "林深苔影",
        .swatch_bg = {30, 58, 46, 255},
        .swatch_ac = {199, 203, 184, 255},
        .geo_rgb = {188, 212, 194, 255},
        .chassis_top = {21, 33, 27, 249},
        .chassis_bot = {15, 24, 19, 249},
        .card_top = {28, 43, 35, 255},
        .card_bot = {22, 35, 28, 255},
        .ctrl_top = {34, 52, 43, 255},
        .ctrl_bot = {28, 43, 35, 255},
        .ctrl_hv_top = {40, 61, 50, 255},
        .ctrl_hv_bot = {32, 49, 40, 255},
        .recess_top = {22, 35, 28, 255},
        .recess_bot = {26, 40, 33, 255},
        .recess_lo = {5, 11, 8, 143},
        .recess_hi = {116, 146, 124, 41},
        .groove_top = {17, 28, 22, 255},
        .groove_bot = {23, 37, 30, 255},
        .out_hi = {104, 134, 112, 43},
        .out_lo = {4, 9, 6, 184},
        .ink = {230, 233, 220, 255},
        .ink2 = {162, 178, 162, 255},
        .ink3 = {119, 136, 120, 255},
        .ac_lo = {91, 115, 89, 255},
        .ac_hi = {199, 203, 184, 255},
        .ac_hot = {235, 238, 226, 255},
        .ac_ink = {19, 29, 23, 255},
        .sw_lo = {74, 102, 75, 255},
        .sw_hi = {159, 179, 149, 255},
        .sw_thumb_top = {34, 51, 42, 255},
        .sw_thumb_bot = {21, 32, 26, 255},
        .neg_lo = {59, 82, 67, 255},
        .neg_hi = {116, 142, 123, 255},
        .popup_top = {31, 48, 39, 255},
        .popup_bot = {22, 35, 28, 255},
        .tip_top = {28, 43, 35, 250},
        .tip_bot = {20, 32, 26, 250},
        .knob_cradle_lo = {20, 32, 26, 255},
        .knob_cradle_hi = {32, 49, 40, 255},
        .knob_cap_top = {37, 56, 46, 255},
        .knob_cap_mid = {30, 46, 38, 255},
        .knob_cap_bot = {23, 36, 29, 255},
        .knob_dot_off = {162, 178, 162, 56},
        .hi = CLASSIC_R24_PALETTES[1].hi,
        .mid = CLASSIC_R24_PALETTES[1].mid,
        .lo = CLASSIC_R24_PALETTES[1].lo,
        .dot = CLASSIC_R24_PALETTES[1].dot,
        .hi_top = CLASSIC_R24_PALETTES[1].hi_top,
        .hi_bot = CLASSIC_R24_PALETTES[1].hi_bot,
        .hi_ink = CLASSIC_R24_PALETTES[1].hi_ink,
        .opt_txt = CLASSIC_R24_PALETTES[1].opt_txt,
        .opt_soft = CLASSIC_R24_PALETTES[1].opt_soft,
        .arc_rgb = CLASSIC_R24_PALETTES[1].arc_rgb,
        .tip = CLASSIC_R24_PALETTES[1].tip,
        .pip = CLASSIC_R24_PALETTES[1].pip,
    },
    {
        .id = PaletteId::Clay,
        .key = "Clay",
        .name_zh = "暖陶炭影",
        .swatch_bg = {47, 42, 38, 255},
        .swatch_ac = {217, 119, 87, 255},
        .geo_rgb = {234, 214, 196, 255},
        .chassis_top = {34, 30, 27, 249},
        .chassis_bot = {26, 23, 21, 249},
        .card_top = {42, 37, 34, 255},
        .card_bot = {35, 31, 28, 255},
        .ctrl_top = {50, 44, 40, 255},
        .ctrl_bot = {41, 36, 33, 255},
        .ctrl_hv_top = {58, 51, 46, 255},
        .ctrl_hv_bot = {48, 42, 38, 255},
        .recess_top = {34, 30, 28, 255},
        .recess_bot = {39, 34, 31, 255},
        .recess_lo = {10, 8, 6, 138},
        .recess_hi = {156, 138, 124, 36},
        .groove_top = {27, 24, 22, 255},
        .groove_bot = {35, 31, 29, 255},
        .out_hi = {142, 126, 114, 41},
        .out_lo = {8, 6, 5, 178},
        .ink = {242, 236, 228, 255},
        .ink2 = {184, 172, 160, 255},
        .ink3 = {139, 128, 118, 255},
        .ac_lo = {158, 85, 59, 255},
        .ac_hi = {217, 119, 87, 255},
        .ac_hot = {242, 184, 162, 255},
        .ac_ink = {31, 20, 16, 255},
        .sw_lo = {152, 80, 56, 255},
        .sw_hi = {217, 119, 87, 255},
        .sw_thumb_top = {51, 45, 41, 255},
        .sw_thumb_bot = {33, 29, 26, 255},
        .neg_lo = {93, 86, 80, 255},
        .neg_hi = {155, 145, 136, 255},
        .popup_top = {46, 40, 37, 255},
        .popup_bot = {34, 30, 27, 255},
        .tip_top = {42, 37, 34, 250},
        .tip_bot = {32, 28, 25, 250},
        .knob_cradle_lo = {32, 28, 26, 255},
        .knob_cradle_hi = {46, 40, 37, 255},
        .knob_cap_top = {53, 47, 43, 255},
        .knob_cap_mid = {44, 39, 35, 255},
        .knob_cap_bot = {36, 32, 29, 255},
        .knob_dot_off = {184, 172, 160, 56},
        .hi = CLASSIC_R24_PALETTES[2].hi,
        .mid = CLASSIC_R24_PALETTES[2].mid,
        .lo = CLASSIC_R24_PALETTES[2].lo,
        .dot = CLASSIC_R24_PALETTES[2].dot,
        .hi_top = CLASSIC_R24_PALETTES[2].hi_top,
        .hi_bot = CLASSIC_R24_PALETTES[2].hi_bot,
        .hi_ink = CLASSIC_R24_PALETTES[2].hi_ink,
        .opt_txt = CLASSIC_R24_PALETTES[2].opt_txt,
        .opt_soft = CLASSIC_R24_PALETTES[2].opt_soft,
        .arc_rgb = CLASSIC_R24_PALETTES[2].arc_rgb,
        .tip = CLASSIC_R24_PALETTES[2].tip,
        .pip = CLASSIC_R24_PALETTES[2].pip,
    },
    {
        .id = PaletteId::Teal,
        .key = "Teal",
        .name_zh = "暗夜陶青",
        .swatch_bg = {25, 42, 48, 255},
        .swatch_ac = {146, 199, 202, 255},
        .geo_rgb = {182, 220, 226, 255},
        .chassis_top = {21, 32, 37, 249},
        .chassis_bot = {15, 24, 28, 249},
        .card_top = {28, 42, 48, 255},
        .card_bot = {22, 34, 40, 255},
        .ctrl_top = {34, 51, 58, 255},
        .ctrl_bot = {28, 42, 48, 255},
        .ctrl_hv_top = {41, 60, 68, 255},
        .ctrl_hv_bot = {32, 48, 55, 255},
        .recess_top = {22, 34, 40, 255},
        .recess_bot = {26, 39, 46, 255},
        .recess_lo = {5, 10, 13, 143},
        .recess_hi = {116, 152, 164, 41},
        .groove_top = {17, 27, 32, 255},
        .groove_bot = {24, 36, 42, 255},
        .out_hi = {104, 140, 152, 43},
        .out_lo = {4, 9, 12, 184},
        .ink = {231, 240, 240, 255},
        .ink2 = {159, 179, 184, 255},
        .ink3 = {116, 137, 143, 255},
        .ac_lo = {74, 130, 138, 255},
        .ac_hi = {146, 199, 202, 255},
        .ac_hot = {211, 236, 238, 255},
        .ac_ink = {16, 28, 32, 255},
        .sw_lo = {61, 114, 122, 255},
        .sw_hi = {133, 189, 194, 255},
        .sw_thumb_top = {35, 52, 59, 255},
        .sw_thumb_bot = {21, 32, 37, 255},
        .neg_lo = {58, 84, 94, 255},
        .neg_hi = {116, 146, 158, 255},
        .popup_top = {32, 48, 55, 255},
        .popup_bot = {22, 34, 40, 255},
        .tip_top = {28, 42, 48, 250},
        .tip_bot = {20, 31, 36, 250},
        .knob_cradle_lo = {20, 32, 37, 255},
        .knob_cradle_hi = {32, 48, 55, 255},
        .knob_cap_top = {38, 56, 64, 255},
        .knob_cap_mid = {30, 45, 52, 255},
        .knob_cap_bot = {24, 36, 42, 255},
        .knob_dot_off = {159, 179, 184, 56},
        .hi = CLASSIC_R24_PALETTES[3].hi,
        .mid = CLASSIC_R24_PALETTES[3].mid,
        .lo = CLASSIC_R24_PALETTES[3].lo,
        .dot = CLASSIC_R24_PALETTES[3].dot,
        .hi_top = CLASSIC_R24_PALETTES[3].hi_top,
        .hi_bot = CLASSIC_R24_PALETTES[3].hi_bot,
        .hi_ink = CLASSIC_R24_PALETTES[3].hi_ink,
        .opt_txt = CLASSIC_R24_PALETTES[3].opt_txt,
        .opt_soft = CLASSIC_R24_PALETTES[3].opt_soft,
        .arc_rgb = CLASSIC_R24_PALETTES[3].arc_rgb,
        .tip = CLASSIC_R24_PALETTES[3].tip,
        .pip = CLASSIC_R24_PALETTES[3].pip,
    },
    {
        .id = PaletteId::Plum,
        .key = "Plum",
        .name_zh = "雾紫烟灰",
        .swatch_bg = {42, 38, 51, 255},
        .swatch_ac = {202, 184, 203, 255},
        .geo_rgb = {218, 206, 232, 255},
        .chassis_top = {30, 27, 36, 249},
        .chassis_bot = {23, 20, 28, 249},
        .card_top = {38, 34, 46, 255},
        .card_bot = {32, 29, 39, 255},
        .ctrl_top = {45, 41, 55, 255},
        .ctrl_bot = {37, 34, 46, 255},
        .ctrl_hv_top = {53, 48, 64, 255},
        .ctrl_hv_bot = {43, 39, 52, 255},
        .recess_top = {31, 28, 38, 255},
        .recess_bot = {36, 32, 44, 255},
        .recess_lo = {8, 6, 12, 143},
        .recess_hi = {144, 132, 166, 38},
        .groove_top = {25, 22, 31, 255},
        .groove_bot = {32, 29, 40, 255},
        .out_hi = {130, 120, 152, 41},
        .out_lo = {6, 5, 10, 178},
        .ink = {237, 233, 242, 255},
        .ink2 = {174, 168, 186, 255},
        .ink3 = {131, 124, 144, 255},
        .ac_lo = {123, 107, 142, 255},
        .ac_hi = {202, 184, 203, 255},
        .ac_hot = {235, 225, 236, 255},
        .ac_ink = {26, 22, 32, 255},
        .sw_lo = {109, 92, 130, 255},
        .sw_hi = {187, 165, 190, 255},
        .sw_thumb_top = {47, 42, 57, 255},
        .sw_thumb_bot = {29, 26, 36, 255},
        .neg_lo = {79, 74, 92, 255},
        .neg_hi = {139, 133, 154, 255},
        .popup_top = {42, 38, 51, 255},
        .popup_bot = {31, 28, 38, 255},
        .tip_top = {38, 34, 46, 250},
        .tip_bot = {29, 26, 36, 250},
        .knob_cradle_lo = {29, 26, 36, 255},
        .knob_cradle_hi = {42, 38, 51, 255},
        .knob_cap_top = {49, 44, 59, 255},
        .knob_cap_mid = {40, 36, 49, 255},
        .knob_cap_bot = {33, 29, 40, 255},
        .knob_dot_off = {174, 168, 186, 56},
        .hi = CLASSIC_R24_PALETTES[4].hi,
        .mid = CLASSIC_R24_PALETTES[4].mid,
        .lo = CLASSIC_R24_PALETTES[4].lo,
        .dot = CLASSIC_R24_PALETTES[4].dot,
        .hi_top = CLASSIC_R24_PALETTES[4].hi_top,
        .hi_bot = CLASSIC_R24_PALETTES[4].hi_bot,
        .hi_ink = CLASSIC_R24_PALETTES[4].hi_ink,
        .opt_txt = CLASSIC_R24_PALETTES[4].opt_txt,
        .opt_soft = CLASSIC_R24_PALETTES[4].opt_soft,
        .arc_rgb = CLASSIC_R24_PALETTES[4].arc_rgb,
        .tip = CLASSIC_R24_PALETTES[4].tip,
        .pip = CLASSIC_R24_PALETTES[4].pip,
    },
}};

[[nodiscard]] constexpr const Palette& PaletteFor(uint32_t index) noexcept {
  return PALETTES[index < PALETTES.size() ? index : 0u];
}

[[nodiscard]] constexpr const Palette& PaletteFor(PaletteId id) noexcept {
  return PaletteFor(static_cast<uint32_t>(id));
}

inline constexpr Rgba COL_CHASSIS_BG{16, 18, 23, 242};
inline constexpr Rgba COL_ISLAND_BG_ACTIVE{16, 18, 23, 224};  // ~88% when dock expanded or top island interactive/hovered
inline constexpr Rgba COL_ISLAND_BG_IDLE{16, 18, 23, 184};    // ~72% when collapsed idle or pinned click-through gameplay
inline constexpr Rgba COL_CHASSIS_BORDER{0, 0, 0, 128};
inline constexpr Rgba COL_CHASSIS_TOP_SHEEN{255, 255, 255, 23};

inline constexpr Rgba COL_TRAY_BG{255, 255, 255, 7};

inline constexpr Rgba COL_TRACK_BG{0, 0, 0, 66};
inline constexpr Rgba COL_GROOVE_BG{0, 0, 0, 87};
inline constexpr Rgba COL_GROOVE_HOVER{0, 0, 0, 117};
inline constexpr Rgba COL_RING_SOCKET{0, 0, 0, 46};
inline constexpr Rgba COL_RING_SOCKET_HOVER{255, 255, 255, 9};
inline constexpr Rgba COL_RING_SOCKET_DRAG{255, 255, 255, 15};
inline constexpr Rgba COL_RING_TRACK{255, 255, 255, 17};

inline constexpr Rgba COL_TOP_ICON_IDLE{255, 255, 255, 14};
inline constexpr Rgba COL_TOP_ICON_HOVER{255, 255, 255, 24};

inline constexpr Rgba COL_PILL_IDLE_HOVER{255, 255, 255, 11};
inline constexpr Rgba COL_PILL_ON{255, 255, 255, 24};
inline constexpr Rgba COL_PILL_ON_HOVER{255, 255, 255, 32};
inline constexpr Rgba COL_PILL_PRESS{255, 255, 255, 17};
inline constexpr Rgba COL_PILL_TOP_SHEEN{255, 255, 255, 14};

inline constexpr Rgba COL_COMBO_BG{255, 255, 255, 17};
inline constexpr Rgba COL_COMBO_HOVER{255, 255, 255, 26};
inline constexpr Rgba COL_SWITCH_OFF{255, 255, 255, 22};
inline constexpr Rgba COL_SWITCH_OFF_HOVER{255, 255, 255, 33};
inline constexpr Rgba COL_RST_IDLE_BG{255, 255, 255, 13};

inline constexpr Rgba COL_POPUP_BG{18, 21, 27, 250};
inline constexpr Rgba COL_POPUP_BORDER{0, 0, 0, 158};
inline constexpr Rgba COL_TOOLTIP_BG{19, 22, 29, 250};
inline constexpr Rgba COL_TOOLTIP_BORDER{0, 0, 0, 148};

inline constexpr Rgba COL_SCROLLBAR_TRACK{0, 0, 0, 87};
inline constexpr Rgba COL_SCROLLBAR_IDLE{255, 255, 255, 54};
inline constexpr Rgba COL_SCROLLBAR_HOVER{255, 255, 255, 102};
inline constexpr Rgba COL_SCROLLBAR_ACTIVE{255, 255, 255, 143};

inline constexpr Rgba COL_TEXT_PRIMARY{242, 244, 248, 255};
inline constexpr Rgba COL_TEXT_SECONDARY{174, 182, 194, 255};
inline constexpr Rgba COL_TEXT_MUTED{126, 135, 148, 255};

inline constexpr Rgba COL_NEG_TRACK{184, 192, 204, 255};
inline constexpr Rgba COL_NEG_NEEDLE{230, 236, 245, 255};
inline constexpr Rgba COL_SPLIT_LINE{244, 246, 250, 184};
inline constexpr Rgba COL_SPLIT_TAG_BG{15, 17, 22, 235};

[[nodiscard]] inline Rgba LerpRgb(Rgba a, Rgba b, float t) noexcept {
  const float u = std::clamp(t, 0.f, 1.f);
  const auto mix = [u](uint8_t x, uint8_t y) -> uint8_t {
    return RoundClampedByte(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * u);
  };
  return {mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), 255u};
}

[[nodiscard]] inline Rgba BlendRgba(Rgba a, Rgba b, float t) noexcept {
  const Rgba rgb = LerpRgb(a, b, t);
  return rgb.WithAlpha(RoundClampedByte(std::lerp(static_cast<float>(a.a), static_cast<float>(b.a), t)));
}

// Compute luminance proxy for monotonic tone-step verification.
[[nodiscard]] constexpr float RelativeLumaSrgb(Rgba c) noexcept {
  return 0.2126f * static_cast<float>(c.r) + 0.7152f * static_cast<float>(c.g) + 0.0722f * static_cast<float>(c.b);
}

// R24 locked layout geometry constants (pixels at reference scale).
inline constexpr float HOME_CONSOLE_WIDTH = 1156.f;
inline constexpr float HOME_CONSOLE_HEIGHT = 268.f;
inline constexpr float HOME_TOP_MARGIN = 12.f;
inline constexpr float HOME_BOTTOM_MARGIN = 12.f;
inline constexpr float HOME_SIDE_MARGIN = 16.f;
inline constexpr float HOME_TRACK_PAD = 3.f;
inline constexpr float PINNED_ISLAND_HEIGHT = 38.f;
inline constexpr float PINNED_FPS_REFRESH_SEC = 0.50f;
inline constexpr float HOME_CONSOLE_ROUNDING = 24.f;
inline constexpr float HOME_TRAY_HEIGHT = 195.f;
inline constexpr float HOME_TRAY_ROUNDING = 16.f;
inline constexpr float HOME_TRAY_PAD_X = 18.f;
inline constexpr float HOME_TRAY_PAD_Y = 13.f;
inline constexpr float HOME_ROW_HEIGHT = 31.f;
inline constexpr float HOME_ROW_GAP = 15.f;
inline constexpr float TRAY_SCROLLBAR_RIGHT_INSET = 6.f;
inline constexpr float TRAY_SCROLLBAR_INSET_Y = 14.f;
inline constexpr float TRAY_SCROLLBAR_WIDTH = 5.f;
inline constexpr float TRAY_SCROLLBAR_ROUNDING = 2.5f;
inline constexpr float TRAY_SCROLLBAR_MIN_THUMB = 24.f;
inline constexpr float SILK_TRACK_HEIGHT = 8.f;
inline constexpr float SILK_TRACK_ROUNDING = 4.f;
inline constexpr float SILK_SPECIAL_DEAD_ZONE = 0.06f;

[[nodiscard]] inline float ComputeTopIslandX(float display_w, float island_w, uint32_t top_island_pos,
                                             float ui_scale = 1.f) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.f);
  const float margin = std::round(HOME_SIDE_MARGIN * s);
  const float max_x = std::max(0.f, display_w - island_w);
  if (top_island_pos == 0u) return std::clamp(margin, 0.f, max_x);
  if (top_island_pos == 2u) return std::clamp(std::round(display_w - island_w - margin), 0.f, max_x);
  return std::clamp(std::round((display_w - island_w) * 0.5f), 0.f, max_x);
}

struct PinnedFpsTracker {
  uint32_t frame_count = 0u;
  float accum_sec = 0.f;
  uint32_t displayed_fps = 0u;
  bool initialized = false;

  void Reset() noexcept { *this = {}; }

  // Accumulates frame durations and reports a change only when the displayed integer changes.
  bool Tick(float dt_sec, float refresh_sec = PINNED_FPS_REFRESH_SEC) noexcept {
    if (!std::isfinite(dt_sec) || dt_sec <= 0.f) return false;

    const float dt = std::clamp(dt_sec, 0.0002f, 0.5f);
    ++frame_count;
    // Keep repeated frame durations from rounding a complete window below the refresh threshold.
    const float corrected_dt = dt - accum_error_sec_;
    const float elapsed = accum_sec + corrected_dt;
    accum_error_sec_ = (elapsed - accum_sec) - corrected_dt;
    accum_sec = elapsed;
    const float window_sec = initialized ? std::max(0.1f, refresh_sec) : 0.12f;
    if (accum_sec < window_sec) return false;

    const auto next_fps = static_cast<uint32_t>(std::clamp(
        std::lround(static_cast<double>(frame_count) / static_cast<double>(accum_sec)), 1l, 9999l));
    frame_count = 0u;
    accum_sec = 0.f;
    accum_error_sec_ = 0.f;
    initialized = true;
    if (next_fps == displayed_fps) return false;
    displayed_fps = next_fps;
    return true;
  }

 private:
  float accum_error_sec_ = 0.f;
};

// R24 Home unified proportional scale factor locked to 1440x810 preview ratio (1156/1440 = 80.3%).
[[nodiscard]] inline float ComputeHomeUiScale(float display_w, float display_h) noexcept {
  if (!(display_w > 0.f) || !(display_h > 0.f)) return 1.f;
  const float max_fit = (display_w - 32.f) / HOME_CONSOLE_WIDTH;
  const float raw = std::min(display_w / 1440.f, display_h / 810.f);
  const float clamped = std::clamp(std::min(raw, max_fit), 0.65f, 3.0f);
  return std::round(clamped * 40.f) / 40.f;
}

inline constexpr float MSYH_EM_TO_PIXEL_HEIGHT = 1.30f;

// Unscaled FontSizeBase argument passed to ImGui::PushFont(nullptr, arg), canceling host FontScaleMain * FontScaleDpi
// and compensating for Microsoft YaHei's (ascent + descent) / unitsPerEm = 1.3198 ratio.
[[nodiscard]] inline float ComputeUnscaledFontArg(float design_px, float ui_scale,
                                                  float host_font_scale_main,
                                                  float host_font_scale_dpi = 1.f) noexcept {
  const float target_px = std::max(11.f, std::round(design_px * MSYH_EM_TO_PIXEL_HEIGHT * std::max(0.5f, ui_scale)));
  const float host_product = std::max(0.25f, host_font_scale_main) * std::max(0.25f, host_font_scale_dpi);
  return target_px / host_product;
}

inline constexpr float TOOLTIP_DWELL_SECONDS = 0.180f;
inline constexpr float TOOLTIP_FADE_SECONDS = 0.120f;

struct TooltipDwellState {
  bool visible = false;
  float alpha = 0.f;
  float offset_y_px = 0.f;
};

// Pure time state machine enforcing 180ms hover dwell + 120ms smooth fade-in and immediate reset on drag/popup.
class TooltipDwellTracker {
 public:
  void Reset() noexcept {
    active_anchor_id_ = 0u;
    dwell_elapsed_sec_ = 0.f;
    visible_ = false;
    alpha_ = 0.f;
  }

  [[nodiscard]] TooltipDwellState Update(bool has_request, uint64_t anchor_id, float dt_sec,
                                         bool suppress, float ui_scale = 1.f) noexcept {
    if (suppress || !has_request || anchor_id == 0u) {
      Reset();
      return {};
    }
    const float dt = std::max(0.f, dt_sec);
    if (anchor_id != active_anchor_id_) {
      active_anchor_id_ = anchor_id;
      dwell_elapsed_sec_ = dt;
    } else {
      dwell_elapsed_sec_ += dt;
    }
    if (dwell_elapsed_sec_ + 1e-5f < TOOLTIP_DWELL_SECONDS) {
      visible_ = false;
      alpha_ = 0.f;
      return {};
    }
    const float raw_t = std::clamp((dwell_elapsed_sec_ + 1e-5f - TOOLTIP_DWELL_SECONDS) / TOOLTIP_FADE_SECONDS, 0.f, 1.f);
    const float fade_t = raw_t * raw_t * (3.f - 2.f * raw_t);
    visible_ = true;
    alpha_ = fade_t;
    return {
        .visible = true,
        .alpha = fade_t,
        .offset_y_px = (1.f - fade_t) * 3.f * std::max(0.5f, ui_scale),
    };
  }

  [[nodiscard]] uint64_t ActiveAnchorId() const noexcept { return active_anchor_id_; }
  [[nodiscard]] float DwellElapsedSec() const noexcept { return dwell_elapsed_sec_; }
  [[nodiscard]] bool Visible() const noexcept { return visible_; }
  [[nodiscard]] float Alpha() const noexcept { return alpha_; }

 private:
  uint64_t active_anchor_id_ = 0u;
  float dwell_elapsed_sec_ = 0.f;
  bool visible_ = false;
  float alpha_ = 0.f;
};

// 270-degree luminous ring geometry (clockwise from bottom-left 135 deg to bottom-right 405 deg).
inline constexpr float RING_START_DEG = 135.f;
inline constexpr float RING_SPAN_DEG = 270.f;
inline constexpr float RING_END_DEG = RING_START_DEG + RING_SPAN_DEG;

[[nodiscard]] constexpr float DegToRad(float deg) noexcept {
  return deg * (std::numbers::pi_v<float> / 180.f);
}

struct Vec2f {
  float x = 0.f;
  float y = 0.f;

  friend constexpr bool operator==(const Vec2f&, const Vec2f&) = default;
};

struct ClippedColoredVertex {
  Vec2f pos;
  Rgba color;
};

[[nodiscard]] constexpr bool HasVisibleTriangle(uint8_t a, uint8_t b, uint8_t c) noexcept {
  return (a | b | c) != 0u;
}

[[nodiscard]] inline size_t ClipTriangleToRect(std::array<ClippedColoredVertex, 3> tri,
    Vec2f rect_min, Vec2f rect_max, std::array<ClippedColoredVertex, 7>* out) noexcept {
  if (!HasVisibleTriangle(tri[0].color.a, tri[1].color.a, tri[2].color.a)) return 0u;
  struct Vertex {
    Vec2f pos;
    std::array<float, 4> color;
  };
  std::array<Vertex, 7> polygon{}, scratch{};
  for (size_t i = 0; i < tri.size(); ++i) {
    const auto c = tri[i].color;
    polygon[i] = {tri[i].pos, {float(c.r), float(c.g), float(c.b), float(c.a)}};
  }
  size_t count = tri.size();
  const auto clip = [&](float Vec2f::*axis, float edge, bool lower) {
    if (count == 0u) return;
    size_t kept = 0;
    auto previous = polygon[count - 1];
    const auto inside = [&](float p) { return lower ? p >= edge : p <= edge; };
    for (size_t i = 0; i < count; ++i) {
      const auto current = polygon[i];
      const float a = previous.pos.*axis;
      const float b = current.pos.*axis;
      if (inside(a) != inside(b) && a != edge && b != edge) {
        const float t = (edge - a) / (b - a);
        Vec2f pos{std::lerp(previous.pos.x, current.pos.x, t), std::lerp(previous.pos.y, current.pos.y, t)};
        pos.*axis = edge;
        Vertex intersection{pos, {}};
        for (size_t channel = 0; channel < intersection.color.size(); ++channel) {
          intersection.color[channel] = std::lerp(previous.color[channel], current.color[channel], t);
        }
        scratch[kept++] = intersection;
      }
      if (inside(b)) scratch[kept++] = current;
      previous = current;
    }
    count = kept;
    std::copy_n(scratch.begin(), kept, polygon.begin());
  };
  clip(&Vec2f::x, rect_min.x, true);
  clip(&Vec2f::x, rect_max.x, false);
  clip(&Vec2f::y, rect_min.y, true);
  clip(&Vec2f::y, rect_max.y, false);
  if (count < 3u) return 0u;
  for (size_t i = 0; i < count; ++i) {
    const auto& c = polygon[i].color;
    (*out)[i] = {polygon[i].pos, {RoundClampedByte(c[0]), RoundClampedByte(c[1]),
                                  RoundClampedByte(c[2]), RoundClampedByte(c[3])}};
  }
  return count;
}

// Emit each directed segment inside the band. A consumer can join adjacent segments at their shared endpoint.
template <typename EmitSegment>
void ClipClosedPolylineToYBand(std::span<const Vec2f> ring, float min_y, float max_y,
                              EmitSegment&& emit) {
  if (ring.size() < 2u) return;
  auto a = ring.back();
  for (const auto b : ring) {
    if (std::max(a.y, b.y) >= min_y && std::min(a.y, b.y) <= max_y) {
      const auto trim = [&](Vec2f p) {
        const float y = std::clamp(p.y, min_y, max_y);
        return y == p.y ? p : Vec2f{std::lerp(a.x, b.x, (y - a.y) / (b.y - a.y)), y};
      };
      const auto start = trim(a);
      const auto end = trim(b);
      if (start != end) emit(start, end);
    }
    a = b;
  }
}

[[nodiscard]] inline std::string_view FormatFloatReadoutInto(std::span<char> buf, float value,
    int decimals, std::string_view unit, bool special_zero, std::string_view zero_label) noexcept {
  if (buf.empty()) return {};
  size_t length = 0;
  const auto append = [&](std::string_view s) {
    const auto count = std::min(s.size(), buf.size() - length - 1u);
    if (count != 0u) std::copy_n(s.data(), count, buf.data() + length);
    length += count;
  };
  if (special_zero && value <= 0.f && !zero_label.empty()) {
    append(zero_label);
  } else {
    if (value == 0.f) value = 0.f;
    // Retain the original 63-byte limit for the numeric part.
    const auto numeric_capacity = std::min(buf.size(), size_t{64});
    const int written = decimals <= 0
        ? std::snprintf(buf.data(), numeric_capacity, "%lld", std::llround(value))
        : std::snprintf(buf.data(), numeric_capacity, "%.*f", decimals, static_cast<double>(value));
    length = std::min(static_cast<size_t>(std::max(0, written)), numeric_capacity - 1u);
    append(unit);
  }
  buf[length] = '\0';
  return {buf.data(), length};
}

[[nodiscard]] constexpr bool NeedsNavLabelClip(float weight, float text_w, float icon_w,
                                               float gap_px, float pill_w) noexcept {
  return weight < 0.999f || icon_w + gap_px + text_w + 2.f > pill_w;
}

inline constexpr float ADAPTIVE_SAGITTA_EPS_PX = 0.10f;
inline constexpr std::array CIRCLE_LUT_BUCKETS{10, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 96};

[[nodiscard]] inline float ComputeSagittaError(float radius_px, int circle_segs) noexcept {
  return static_cast<float>(radius_px * (1.0 - std::cos(std::numbers::pi / circle_segs)));
}

[[nodiscard]] inline float ComputeCornerSagittaError(float radius_px, int corner_segs) noexcept {
  return ComputeSagittaError(radius_px, 4 * corner_segs);
}

[[nodiscard]] inline int ComputeAdaptiveCornerSegs(float radius_px) noexcept {
  if (!(radius_px > 0.5f)) return 1;
  // Invert the sagitta once per segment count, so mesh generation needs no acos.
  static const auto radii = [] {
    std::array<double, 21> values{};
    for (size_t i = 0; i < values.size(); ++i) {
      values[i] = ADAPTIVE_SAGITTA_EPS_PX / (1.0 - std::cos(std::numbers::pi / (4.0 * (i + 4))));
    }
    return values;
  }();
  return std::min(24, 4 + static_cast<int>(std::lower_bound(radii.begin(), radii.end(), radius_px) - radii.begin()));
}

[[nodiscard]] inline int ComputeAdaptiveCircleSegs(float radius_px) noexcept {
  if (!std::isfinite(radius_px)) return CIRCLE_LUT_BUCKETS.front();
  static const auto radii = [] {
    std::array<double, CIRCLE_LUT_BUCKETS.size()> values{};
    for (size_t i = 0; i < values.size(); ++i) {
      values[i] = ADAPTIVE_SAGITTA_EPS_PX / (1.0 - std::cos(std::numbers::pi / CIRCLE_LUT_BUCKETS[i]));
    }
    return values;
  }();
  const auto bucket = std::lower_bound(radii.begin(), radii.end(), radius_px);
  return bucket == radii.end() ? CIRCLE_LUT_BUCKETS.back() : CIRCLE_LUT_BUCKETS[bucket - radii.begin()];
}

[[nodiscard]] inline std::span<const Vec2f> UnitCircleLut(int segments) noexcept {
  struct Tables {
    // Segment counts are unique multiples of two, so the lookup needs no search.
    std::array<std::span<const Vec2f>, 65> by_segments{};
    std::array<Vec2f, std::accumulate(CIRCLE_LUT_BUCKETS.begin(), CIRCLE_LUT_BUCKETS.end(), 128)> points{};

    Tables() {
      size_t offset = 0;
      const auto fill = [&](int count) {
        constexpr double tau = 2.0 * std::numbers::pi;
        for (int i = 0; i < count; ++i) {
          const double angle = tau * i / count;
          points[offset + i] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
        }
        by_segments[count / 2] = std::span(points).subspan(offset, count);
        offset += count;
      };
      for (int count : CIRCLE_LUT_BUCKETS) fill(count);
      fill(128);
    }
  };
  static const Tables tables;
  if (segments < 0 || segments > 128 || segments % 2 != 0) return {};
  return tables.by_segments[segments / 2];
}

[[nodiscard]] inline std::span<const Vec2f> QuarterCircleLut(int segments) noexcept {
  static const auto points = [] {
    // Sum of k + 1 for k = 4 through 24.
    std::array<Vec2f, 315> values{};
    size_t offset = 0;
    for (int count = 4; count <= 24; ++count) {
      values[offset++] = {1.f, 0.f};
      for (int i = 1; i < count; ++i) {
        const double angle = (std::numbers::pi * 0.5) * i / count;
        values[offset++] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
      }
      values[offset++] = {0.f, 1.f};
    }
    return values;
  }();
  if (segments < 4 || segments > 24) return {};
  const size_t offset = static_cast<size_t>((segments - 4) * (segments + 5) / 2);
  return std::span(points).subspan(offset, segments + 1);
}

// Continuous pointers and the legacy arcs sample between adjacent unit directions.
[[nodiscard]] inline Vec2f SampleUnitDirection(float radians) noexcept {
  constexpr int samples = 2048;
  constexpr double tau = 2.0 * std::numbers::pi;
  static const auto points = [] {
    std::array<Vec2f, samples + 1> values{};
    for (int i = 0; i < samples; ++i) {
      const double angle = tau * i / samples;
      values[i] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
    }
    values.back() = values.front();
    return values;
  }();
  if (!std::isfinite(radians)) return points.front();
  const double turns = static_cast<double>(radians) / tau;
  const double station = (turns - std::floor(turns)) * samples;
  const int index = static_cast<int>(station);
  const float fraction = static_cast<float>(station - index);
  return {std::lerp(points[index].x, points[index + 1].x, fraction),
          std::lerp(points[index].y, points[index + 1].y, fraction)};
}

struct ChassisMeshKey {
  float min_x, min_y, max_x, max_y, radius;
  uint32_t geo_rgb_packed, style_alpha_q;
  float white_uv_x, white_uv_y;
  uint32_t draw_flags = 0u;
  float fringe_scale = 0.f;
  std::array<float, 8> line_uv{};
  const void* atlas = nullptr;

  friend bool operator==(const ChassisMeshKey&, const ChassisMeshKey&) = default;
};

struct ChassisMeshCacheProbe {
  [[nodiscard]] bool Hit(const ChassisMeshKey& key) const noexcept { return valid_ && key_ == key; }
  void Store(const ChassisMeshKey& key) noexcept {
    key_ = key;
    valid_ = true;
  }

 private:
  bool valid_ = false;
  ChassisMeshKey key_{};
};

struct MeshDrawState {
  uint32_t style_alpha_bits;
  float white_uv_x, white_uv_y;
  uint32_t draw_flags;
  float fringe_scale;
  const void* atlas;

  friend bool operator==(const MeshDrawState&, const MeshDrawState&) = default;
};

struct DockBackdropMeshKey {
  float min_x, min_y, max_x, max_y, radius;
  uint32_t ui_scale_bits, chassis_top_packed, chassis_bot_packed, geo_rgb_packed, shadow_strength_bits;
  bool deep_shadow;
  MeshDrawState draw;
  std::array<float, 8> line_uv;

  friend bool operator==(const DockBackdropMeshKey&, const DockBackdropMeshKey&) = default;
};

struct KnobBodyMeshKey {
  uint32_t knob_s_bits, ui_scale_bits, palette_id;
  bool mini, active;
  MeshDrawState draw;
  std::array<uint32_t, 11> colors;

  friend bool operator==(const KnobBodyMeshKey&, const KnobBodyMeshKey&) = default;
};

struct KnobMeshKey {
  float center_x, center_y;
  uint32_t ratio_bits;
  KnobBodyMeshKey body;
  std::array<uint32_t, 5> detail_colors;

  friend bool operator==(const KnobMeshKey&, const KnobMeshKey&) = default;
};

struct NeumoRectMeshKey {
  float min_x, min_y, max_x, max_y, rounding;
  uint32_t top_packed, bot_packed, accent_hi_packed, accent_lo_packed, scale_param_bits, ui_scale_bits;
  uint8_t kind;
  MeshDrawState draw;

  friend bool operator==(const NeumoRectMeshKey&, const NeumoRectMeshKey&) = default;
};

template <typename Key, size_t Capacity>
class FixedMeshCacheProbe {
 public:
  [[nodiscard]] std::optional<size_t> Find(const Key& key) noexcept {
    for (size_t i = 0; i < size_; ++i) {
      if (entries_[i].key == key) {
        entries_[i].last_used = ++clock_;
        return i;
      }
    }
    return std::nullopt;
  }

  size_t Insert(const Key& key) noexcept {
    if (const auto hit = Find(key)) return *hit;
    const size_t slot = size_ < Capacity ? size_++ : static_cast<size_t>(
        std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
          return a.last_used < b.last_used;
        }) - entries_.begin());
    entries_[slot] = {key, ++clock_};
    return slot;
  }

 private:
  static_assert(Capacity > 0u);
  struct Entry {
    Key key{};
    uint64_t last_used = 0;
  };
  std::array<Entry, Capacity> entries_{};
  size_t size_ = 0;
  uint64_t clock_ = 0;
};

inline constexpr int HOME_LOBE_AROUND = 48;
inline constexpr int HOME_LOBE_RADIAL = 4;
struct HomeLobe {
  float x, y, radius, focal_y, peak, middle, rim;
};
inline constexpr std::array HOME_LOBES{
    HomeLobe{420.f, -102.f, 196.f, 0.24f, 0.092f, 0.044f, 0.012f},
    HomeLobe{518.f, -142.f, 212.f, 0.f, 0.048f, 0.048f, 0.048f},
    HomeLobe{736.f, 264.f, 218.f, -0.24f, 0.086f, 0.040f, 0.010f},
    HomeLobe{914.f, 296.f, 228.f, 0.f, 0.046f, 0.046f, 0.046f}};

template <typename Emit>
void ForEachHomeLobeTriangle(Emit&& emit) {
  for (int i = 0; i < HOME_LOBE_AROUND; ++i) {
    const int next = (i + 1) % HOME_LOBE_AROUND;
    emit(0, 1 + i, 1 + next);
    for (int band = 0; band < HOME_LOBE_RADIAL - 1; ++band) {
      const int a = 1 + band * HOME_LOBE_AROUND + i;
      const int b = 1 + band * HOME_LOBE_AROUND + next;
      emit(a, a + HOME_LOBE_AROUND, b + HOME_LOBE_AROUND);
      emit(a, b + HOME_LOBE_AROUND, b);
    }
  }
}

template <typename Emit>
void ForEachHomeLobeVertex(const HomeLobe& lobe, Emit&& emit) {
  const auto make_vertex = [&](float x, float y) {
    const float metric = std::hypot(x - lobe.x, y - lobe.y - lobe.focal_y * lobe.radius) / (1.2f * lobe.radius);
    const float u = std::min(1.f, metric);
    const float alpha = u < 0.68f ? std::lerp(lobe.peak, lobe.middle, u / 0.68f)
                                  : std::lerp(lobe.middle, lobe.rim, (u - 0.68f) / 0.32f);
    emit(x, y, alpha);
  };
  make_vertex(lobe.x, lobe.y);
  const auto unit_circle = UnitCircleLut(HOME_LOBE_AROUND);
  for (int band = 1; band <= HOME_LOBE_RADIAL; ++band) {
    const float r = lobe.radius * (static_cast<float>(band) / static_cast<float>(HOME_LOBE_RADIAL));
    for (const auto point : unit_circle) make_vertex(lobe.x + point.x * r, lobe.y + point.y * r);
  }
}

inline constexpr int HOME_INNER_RING_SEGMENTS = 96;
inline constexpr int HOME_OUTER_RING_SEGMENTS = 128;
inline constexpr int BRAND_ARC_STEPS = 16;
inline constexpr int BRAND_CAP_STEPS = 4;

[[nodiscard]] constexpr float ComputeSmoothFringeWidth(float ui_scale) noexcept {
  return std::clamp(1.15f + 0.15f * ui_scale, 1.15f, 1.45f);
}

[[nodiscard]] inline float ComputeMicroDotFringeWidth(float radius_px, float ui_scale) noexcept {
  const float narrow = std::clamp(radius_px * 0.35f, 0.45f, 0.65f);
  const float t = std::clamp((radius_px - 3.5f) / 4.5f, 0.f, 1.f);
  return std::lerp(narrow, ComputeSmoothFringeWidth(ui_scale), t * t * (3.f - 2.f * t));
}

inline constexpr float BRAND_EMBLEM_ARC_RADIUS = 5.75f;
inline constexpr float BRAND_EMBLEM_ARC_START_DEG = -148.f;
inline constexpr float BRAND_EMBLEM_ARC_SPAN_DEG = 116.f;
inline constexpr float BRAND_EMBLEM_STROKE = 1.00f;
inline constexpr float BRAND_EMBLEM_BAR_INNER = 3.35f;
inline constexpr float BRAND_EMBLEM_BAR_OUTER = 6.75f;
inline constexpr float BRAND_EMBLEM_DOT_RADIUS = 0.72f;

[[nodiscard]] constexpr bool HasNonAsciiBytes(std::string_view text) noexcept {
  return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x80u; });
}

[[nodiscard]] constexpr float ComputeOpticalTextCenterY(float box_y0, float box_h, float text_h,
                                                        std::string_view text) noexcept {
  return box_y0 + (box_h - text_h) * 0.5f - text_h * (HasNonAsciiBytes(text) ? 0.075f : 0.02f);
}

[[nodiscard]] constexpr float ComputeTextCenterY(bool neumo, float box_y0, float box_h, float text_h,
                                                 std::string_view text) noexcept {
  return neumo ? ComputeOpticalTextCenterY(box_y0, box_h, text_h, text) : box_y0 + (box_h - text_h) * 0.5f;
}

inline void ComputeSegmentedSlotWidths(float inner_w, float gap, float min_pad,
                                       std::span<float> text_widths) noexcept {
  if (text_widths.empty()) return;
  const float available = std::max(0.f, inner_w - gap * static_cast<float>(text_widths.size() - 1u));
  float needed = 0.f;
  for (float& width : text_widths) {
    width += 2.f * min_pad;
    needed += width;
  }
  if (needed > available) {
    for (float& width : text_widths) width *= available / needed;
    return;
  }
  float remaining = available;
  size_t flexible = text_widths.size();
  float share;
  // A slot that exceeds the equal share keeps its minimum. Recompute the share for the rest.
  do {
    share = remaining / static_cast<float>(flexible);
    size_t next_flexible = 0u;
    float next_remaining = available;
    for (float width : text_widths) {
      if (width > share) next_remaining -= width;
      else ++next_flexible;
    }
    if (next_flexible == flexible || next_flexible == 0u) break;
    flexible = next_flexible;
    remaining = next_remaining;
  } while (true);
  for (float& width : text_widths) width = std::max(width, share);
}

struct PinnedFpsChamberLayout {
  float capsule_w;
  float sep_x;
  float reading_x;
};

[[nodiscard]] inline PinnedFpsChamberLayout ComputePinnedFpsChamberLayout(
    float pad_left, float badge_d, float sep_gap, float pad_right, float digit_w, float fps_gap,
    float fps_w, size_t digit_count, float ui_scale) noexcept {
  const float suffix_w = fps_gap + fps_w;
  const float chamber_w = std::max(std::round(52.f * ui_scale), std::ceil(3.f * digit_w + suffix_w));
  const float sep_x = pad_left + badge_d + sep_gap;
  const float chamber_x = sep_x + 1.f + sep_gap;
  const float reading_w = digit_w * static_cast<float>(digit_count) + suffix_w;
  return {chamber_x + chamber_w + pad_right, sep_x, chamber_x + (chamber_w - reading_w) * 0.5f};
}

inline constexpr float SHAPE_SILK_LABEL_WIDTH = 80.f;
inline constexpr float SHAPE_SILK_GAP = 7.f;
[[nodiscard]] constexpr float ShapeSilkValueWidth(bool wide) noexcept { return wide ? 54.f : 44.f; }

[[nodiscard]] inline float ComputeSilkGrooveWidth(float available, float label, float gap,
                                                 float value, float scale, bool neumo) noexcept {
  const float end_pad = neumo ? std::round(7.f * scale) : 0.f;
  return std::max(std::round(36.f * scale), available - label - gap - value) - 2.f * end_pad;
}

inline constexpr float KNOB_START_DEG = 145.f;
inline constexpr float KNOB_SPAN_DEG = 250.f;
inline constexpr size_t KNOB_DOT_COUNT = 19u;
inline constexpr size_t MINI_KNOB_DOT_COUNT = 11u;

struct KnobDotSample {
  float angle_deg;
  float radius_px;
  bool lit;
  bool is_head;
  float lit_t;
};

[[nodiscard]] inline KnobDotSample ComputeKnobDotSample(size_t index, size_t count, float ratio, float base_r,
                                                        float delta_r, float head_bonus_r) noexcept {
  const size_t last = std::max(count, size_t{2}) - 1u;
  index = std::min(index, last);
  const float u = static_cast<float>(index) / static_cast<float>(last);
  const float clamped = std::clamp(std::isfinite(ratio) ? ratio : 0.f, 0.f, 1.f);
  const auto lit_idx = static_cast<size_t>(std::lround(clamped * static_cast<float>(last)));
  const bool lit = clamped > 0.004f && index <= lit_idx;
  const bool head = lit && index == lit_idx;
  return {KNOB_START_DEG + KNOB_SPAN_DEG * u, base_r + u * delta_r + (head ? head_bonus_r : 0.f), lit, head,
          lit_idx > 0u ? static_cast<float>(index) / static_cast<float>(lit_idx) : 1.f};
}

[[nodiscard]] constexpr float ComputeKnobAngleRad(float ratio) noexcept {
  return DegToRad(KNOB_START_DEG + KNOB_SPAN_DEG * std::clamp(ratio, 0.f, 1.f));
}

[[nodiscard]] inline float ComputeSymmetricTrackInset(float track_h, float ui_scale, float* out_inner_h) noexcept {
  const float pad = std::round(HOME_TRACK_PAD * ui_scale);
  if (out_inner_h != nullptr) *out_inner_h = std::max(1.f, track_h - 2.f * pad);
  return pad;
}

[[nodiscard]] inline float ComputeHalfCapsuleWidth(float cap_w) noexcept {
  return std::round(std::max(1.f, cap_w) * 0.5f);
}

[[nodiscard]] inline float SignedDistRoundedRect(float px, float py, float min_x, float min_y,
                                                  float max_x, float max_y, float radius) noexcept {
  const float hx = (max_x - min_x) * 0.5f;
  const float hy = (max_y - min_y) * 0.5f;
  const float r = std::clamp(radius, 0.f, std::max(0.f, std::min(hx, hy)));
  const float x = std::abs(px - (min_x + hx)) - hx + r;
  const float y = std::abs(py - (min_y + hy)) - hy + r;
  const float ox = std::max(0.f, x);
  const float oy = std::max(0.f, y);
  return std::sqrt(ox * ox + oy * oy) + std::min(0.f, std::max(x, y)) - r;
}

inline constexpr float HOME_GEOMETRY_AXIS_X = 578.f;
inline constexpr float HOME_GEOMETRY_AXIS_Y = 30.f;
inline constexpr float HOME_GEOMETRY_INNER_RADIUS = 78.f;
inline constexpr float HOME_GEOMETRY_OUTER_RADIUS = 196.f;
inline constexpr std::array HOME_GEOMETRY_INNER_X{500.f, 656.f};
inline constexpr std::array HOME_GEOMETRY_OUTER_X{382.f, 774.f};
inline constexpr std::array HOME_GEOMETRY_TICKS{374.f, 442.f, 510.f, 646.f, 714.f, 782.f};

struct ThumbDimpleColors {
  Rgba top_left{};
  Rgba center{};
  Rgba bottom_right{};
};

[[nodiscard]] inline ThumbDimpleColors ComputeThumbDimpleColors(Rgba dimple) noexcept {
  return {BlendRgba(dimple, Rgba{4, 6, 10, dimple.a}, 0.45f), dimple, dimple};
}

struct FloatingShadowParams {
  float rim_alpha = 0.f;
  float base_width = 0.f;
  float down_width = 0.f;
  float lobe_base = 0.f;
  float lobe_y = 0.f;
  std::array<float, 5> stops{0.f, 0.22f, 0.48f, 0.76f, 1.f};
  std::array<float, 5> opacity{1.f, 0.46f, 0.17f, 0.042f, 0.f};
};

[[nodiscard]] inline float ComputeFloatingRimAlpha(float strength) noexcept {
  return std::clamp(0.18f + 0.34f * std::clamp(strength, 0.f, 1.5f), 0.18f, 0.56f);
}

[[nodiscard]] inline FloatingShadowParams ComputeFloatingShadowParams(bool deep, float strength) noexcept {
  return {ComputeFloatingRimAlpha(strength), deep ? 7.5f : 5.f, deep ? 10.5f : 7.5f,
          deep ? 0.28f : 0.24f, deep ? 0.22f : 0.20f};
}

[[nodiscard]] inline float EvaluateFloatingShadowLobe(const FloatingShadowParams& p, float ny, float strength) noexcept {
  return std::max(0.f, (p.lobe_base + p.lobe_y * ny) * strength);
}

inline constexpr float HOME_TOP_ISLAND_SHADOW_PINNED = 0.26f;
inline constexpr float HOME_TOP_ISLAND_SHADOW_IDLE = 0.42f;
inline constexpr float HOME_TOP_ISLAND_SHADOW_ACTIVE = 0.54f;
inline constexpr float HOME_DOCK_SHADOW_STRENGTH = 0.80f;

struct PipelineGeometry {
  float gap;
  float node_width;
  float beacon_x;
  float tap_x;
  float bus_fill_ratio;
  float trace_radius;
};

[[nodiscard]] inline PipelineGeometry ComputePipelineGeometry(float inner_w, uint32_t stage_idx, float s,
                                                                 float preferred_gap = 18.f,
                                                                 float preferred_bus_inset = 24.f) noexcept {
  const float gap = std::min(std::round(preferred_gap * s), inner_w / 6.f);
  const float node_w = (inner_w - 5.f * gap) / 6.f;
  const float stage = static_cast<float>(std::min(stage_idx, 3u));
  const float beacon = (stage + 2.f) * (node_w + gap) - 0.5f * gap;
  const float tap_pad = ComputeSymmetricTrackInset(31.f * s, s, nullptr);
  const float tap_gap = std::round(2.f * s);
  const float tap_w = (inner_w - 2.f * tap_pad - 3.f * tap_gap) * 0.25f;
  const float tap_left = std::round(tap_pad + stage * (tap_w + tap_gap));
  const float tap = (tap_left + std::round(tap_left + tap_w)) * 0.5f;
  const float bus_inset = std::min(preferred_bus_inset * s, inner_w * 0.25f);
  const float fill = std::clamp((beacon - bus_inset) / std::max(1.f, inner_w - 2.f * bus_inset), 0.02f, 1.f);
  return {gap, node_w, beacon, tap, fill, std::min(7.f * s, std::abs(tap - beacon) * 0.45f)};
}

[[nodiscard]] constexpr uint64_t ComputePinnedOverlaySig(bool enabled, uint32_t ui_palette, uint32_t top_island_pos,
                                                         bool fps_initialized, uint32_t displayed_fps, bool split_compare,
                                                         float split_ratio, float display_w, float display_h) noexcept {
  uint64_t sig = 14695981039346656037ull;
  const std::array<uint32_t, 9> values{enabled, ui_palette, top_island_pos, fps_initialized,
      fps_initialized ? displayed_fps : 0u, split_compare, split_compare ? std::bit_cast<uint32_t>(split_ratio) : 0u,
      std::bit_cast<uint32_t>(display_w), std::bit_cast<uint32_t>(display_h)};
  for (const uint32_t value : values) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
      sig = (sig ^ ((value >> shift) & 0xffu)) * 1099511628211ull;
    }
  }
  return sig == 0u ? 1u : sig;
}

[[nodiscard]] inline float RingRatioFromValue(float value, float min_val, float slider_max) noexcept {
  if (slider_max <= min_val || !std::isfinite(value)) return 0.f;
  return std::clamp((value - min_val) / (slider_max - min_val), 0.f, 1.f);
}

[[nodiscard]] inline float RingValueFromRatio(float ratio, float min_val, float slider_max) noexcept {
  const float clamped = std::clamp(ratio, 0.f, 1.f);
  return min_val + clamped * (slider_max - min_val);
}

[[nodiscard]] inline float RingAngleDegFromValue(float value, float min_val, float slider_max) noexcept {
  return RING_START_DEG + RING_SPAN_DEG * RingRatioFromValue(value, min_val, slider_max);
}

[[nodiscard]] inline float RingAngleRadFromValue(float value, float min_val, float slider_max) noexcept {
  return DegToRad(RingAngleDegFromValue(value, min_val, slider_max));
}

[[nodiscard]] inline float RingValueFromAngleDeg(float angle_deg, float min_val, float slider_max) noexcept {
  const float ratio = (angle_deg - RING_START_DEG) / RING_SPAN_DEG;
  return RingValueFromRatio(ratio, min_val, slider_max);
}

// SilkTrack special-zero dead-zone snap (e.g. DiffuseWhiteNits: special 0.f vs active [48.f, 500.f]).
[[nodiscard]] inline float SilkSnapValueFromRatio(float ratio, float active_min, float slider_max, bool special_zero_snap,
                                                  float dead_zone = SILK_SPECIAL_DEAD_ZONE) noexcept {
  const float clamped = std::clamp(ratio, 0.f, 1.f);
  if (!special_zero_snap) {
    return active_min + clamped * (slider_max - active_min);
  }
  const float zone = std::clamp(dead_zone, 0.01f, 0.5f);
  if (clamped <= zone) {
    return 0.f;
  }
  const float t = (clamped - zone) / (1.f - zone);
  return std::clamp(active_min + t * (slider_max - active_min), active_min, slider_max);
}

[[nodiscard]] inline float SilkRatioFromSnapValue(float value, float active_min, float slider_max, bool special_zero_snap,
                                                  float dead_zone = SILK_SPECIAL_DEAD_ZONE) noexcept {
  if (!std::isfinite(value)) return 0.f;
  if (!special_zero_snap) {
    if (slider_max <= active_min) return 0.f;
    return std::clamp((value - active_min) / (slider_max - active_min), 0.f, 1.f);
  }
  if (value <= 0.f || value < active_min * 0.5f) {
    return 0.f;
  }
  const float zone = std::clamp(dead_zone, 0.01f, 0.5f);
  if (slider_max <= active_min) return zone;
  const float t = std::clamp((value - active_min) / (slider_max - active_min), 0.f, 1.f);
  return zone + t * (1.f - zone);
}

struct SilkTrackFill {
  float ratio = 0.f;
  float fill_start = 0.f;
  float fill_end = 0.f;
  bool negative = false;
  bool neutral = false;
  bool bidirectional = false;
};

[[nodiscard]] inline SilkTrackFill ComputeSilkTrackFill(float value, float min_val, float slider_max, bool bidirectional,
                                                        float zero_anchor = 0.f, bool special_zero_snap = false,
                                                        float dead_zone = SILK_SPECIAL_DEAD_ZONE,
                                                        float anchor_ratio = 0.5f) noexcept {
  SilkTrackFill out;
  out.bidirectional = bidirectional;
  if (slider_max <= min_val || !std::isfinite(value)) return out;

  if (special_zero_snap && !bidirectional) {
    out.ratio = SilkRatioFromSnapValue(value, min_val, slider_max, true, dead_zone);
    out.fill_start = 0.f;
    out.fill_end = out.ratio;
    out.neutral = (value <= 0.f);
    return out;
  }

  const float span = slider_max - min_val;
  out.ratio = std::clamp((value - min_val) / span, 0.f, 1.f);
  if (!bidirectional) {
    out.fill_start = 0.f;
    out.fill_end = out.ratio;
    out.neutral = (out.ratio <= 1e-5f);
    return out;
  }

  // Bidirectional rows default to midpoint 0.5; EditStrength (0-300%, default 100%) passes 1/3.
  const float anchor = std::clamp(anchor_ratio, 0.f, 1.f);
  out.fill_start = std::min(anchor, out.ratio);
  out.fill_end = std::max(anchor, out.ratio);
  const float diff = value - zero_anchor;
  out.neutral = std::abs(diff) <= 1e-4f * std::max(1.f, span);
  out.negative = !out.neutral && (diff < 0.f);
  return out;
}

struct TrayScrollbarMetrics {
  bool visible = false;
  float track_height = 0.f;
  float thumb_height = 0.f;
  float thumb_offset_y = 0.f;
};

[[nodiscard]] inline TrayScrollbarMetrics ComputeTrayScrollbar(float viewport_height, float scroll_y, float scroll_max_y,
                                                               float inset_y = TRAY_SCROLLBAR_INSET_Y,
                                                               float min_thumb_height = TRAY_SCROLLBAR_MIN_THUMB) noexcept {
  if (scroll_max_y <= 0.5f || viewport_height <= 1.f) {
    return {};
  }
  const float track_h = std::max(min_thumb_height, viewport_height - 2.f * inset_y);
  const float total_h = viewport_height + scroll_max_y;
  const float thumb_h = std::min(track_h, std::max(min_thumb_height, track_h * (viewport_height / total_h)));
  const float t = std::clamp(scroll_y / scroll_max_y, 0.f, 1.f);
  const float offset_y = t * std::max(0.f, track_h - thumb_h);
  return {
      .visible = true,
      .track_height = track_h,
      .thumb_height = thumb_h,
      .thumb_offset_y = offset_y,
  };
}

[[nodiscard]] inline float ComputeTrayScrollFromDrag(float start_scroll_y, float drag_delta_y, float scroll_max_y,
                                                     const TrayScrollbarMetrics& metrics) noexcept {
  if (!metrics.visible || scroll_max_y <= 0.5f) return 0.f;
  const float travel = std::max(1.f, metrics.track_height - metrics.thumb_height);
  return std::clamp(start_scroll_y + (drag_delta_y / travel) * scroll_max_y, 0.f, scroll_max_y);
}

[[nodiscard]] inline float ComputeTrayScrollFromTrackClick(float local_track_y, float scroll_max_y,
                                                           const TrayScrollbarMetrics& metrics) noexcept {
  if (!metrics.visible || scroll_max_y <= 0.5f) return 0.f;
  const float travel = std::max(1.f, metrics.track_height - metrics.thumb_height);
  const float t = std::clamp((local_track_y - metrics.thumb_height * 0.5f) / travel, 0.f, 1.f);
  return t * scroll_max_y;
}

struct SilkTrackInteraction {
  bool start_drag = false;
  bool open_inline_edit = false;
};

[[nodiscard]] constexpr bool IsInSilkGrooveHitZone(float mouse_x, float groove_x0, float groove_x1,
                                                   float pad_px = 4.f) noexcept {
  return mouse_x >= (groove_x0 - pad_px) && mouse_x <= (groove_x1 + pad_px);
}

// Gates SilkTrack dragging exclusively to initial non-Ctrl presses inside the interactive groove, preventing
// accidental value snaps when double-clicking the right numeric readout or clicking the row label.
[[nodiscard]] constexpr SilkTrackInteraction EvaluateSilkTrackPress(float mouse_x, float groove_x0, float groove_x1,
                                                                    bool ctrl_down, bool left_double_clicked,
                                                                    bool left_clicked, float pad_px = 4.f) noexcept {
  if (left_double_clicked || (ctrl_down && left_clicked)) {
    return {.start_drag = false, .open_inline_edit = true};
  }
  if (left_clicked && !ctrl_down && IsInSilkGrooveHitZone(mouse_x, groove_x0, groove_x1, pad_px)) {
    return {.start_drag = true, .open_inline_edit = false};
  }
  return {};
}

// Scheme-D 324px conserved single-focus Home bottom navigation rail (zero external width jitter,
// monotonic hover containment, 2px inter-pill gap lock, and hover/leave timing).
inline constexpr size_t HOME_NAV_TAB_COUNT = 7u;
inline constexpr float NAV_HOVER_INTENT_SEC = 0.032f;
inline constexpr float NAV_LEAVE_GRACE_SEC = 0.055f;
inline constexpr float NAV_SPRING_OMEGA = 18.5f;

[[nodiscard]] constexpr float SmoothStep01(float x) noexcept {
  const float t = std::clamp(x, 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

struct ConservedNavState {
  std::array<float, HOME_NAV_TAB_COUNT> weights{1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
  std::array<float, HOME_NAV_TAB_COUNT> vel{};
  int held_hover_tab = -1;
  int pending_hover_tab = -1;
  float hover_intent_sec = 0.f;
  float leave_grace_sec = 0.f;
  bool initialized = false;

  void SnapTo(uint32_t active_tab) noexcept {
    const size_t idx = (active_tab < HOME_NAV_TAB_COUNT) ? static_cast<size_t>(active_tab) : 0u;
    weights.fill(0.f);
    weights[idx] = 1.f;
    vel.fill(0.f);
    held_hover_tab = -1;
    pending_hover_tab = -1;
    hover_intent_sec = 0.f;
    leave_grace_sec = 0.f;
    initialized = true;
  }
};

inline size_t StepConservedNav(ConservedNavState* nav, uint32_t active_tab, int hovered_tab,
                               bool pointer_in_rail, float dt_sec, float rate_hz = NAV_SPRING_OMEGA) noexcept {
  const size_t active_idx = (active_tab < HOME_NAV_TAB_COUNT) ? static_cast<size_t>(active_tab) : 0u;
  if (nav == nullptr) return active_idx;
  if (!nav->initialized) {
    nav->SnapTo(static_cast<uint32_t>(active_idx));
  }

  const float dt = std::isfinite(dt_sec) ? std::clamp(dt_sec, 0.f, 0.05f) : 0.f;
  if (hovered_tab >= 0 && hovered_tab < static_cast<int>(HOME_NAV_TAB_COUNT)) {
    nav->leave_grace_sec = 0.f;
    nav->hover_intent_sec = (nav->pending_hover_tab == hovered_tab) ? nav->hover_intent_sec + dt : dt;
    nav->pending_hover_tab = hovered_tab;
    if (static_cast<size_t>(hovered_tab) == active_idx || hovered_tab == nav->held_hover_tab || dt <= 0.f ||
        nav->hover_intent_sec >= NAV_HOVER_INTENT_SEC) {
      nav->held_hover_tab = hovered_tab;
      nav->pending_hover_tab = -1;
      nav->hover_intent_sec = 0.f;
    }
  } else {
    nav->pending_hover_tab = -1;
    nav->hover_intent_sec = 0.f;
    nav->leave_grace_sec = pointer_in_rail ? 0.f : nav->leave_grace_sec + dt;
    if (nav->leave_grace_sec >= NAV_LEAVE_GRACE_SEC) {
      nav->held_hover_tab = -1;
    }
  }

  const size_t target_idx =
      (nav->held_hover_tab >= 0 && nav->held_hover_tab < static_cast<int>(HOME_NAV_TAB_COUNT))
          ? static_cast<size_t>(nav->held_hover_tab)
          : active_idx;

  double init_sum = 0.0;
  bool invalid_weight = false;
  for (float& wi : nav->weights) {
    if (!std::isfinite(wi) || wi < 0.f) {
      wi = 0.f;
      invalid_weight = true;
    }
    init_sum += wi;
  }
  if (init_sum <= 1e-6) {
    nav->weights.fill(0.f);
    nav->weights[active_idx] = 1.f;
    nav->vel.fill(0.f);
  } else if (invalid_weight || std::abs(init_sum - 1.0) > 1e-4) {
    for (float& wi : nav->weights) wi = static_cast<float>(wi / init_sum);
    nav->vel.fill(0.f);
  }
  if (std::ranges::any_of(nav->vel, [](float v) { return !std::isfinite(v); })) nav->vel.fill(0.f);

  const double omega = (std::isfinite(rate_hz) && rate_hz > 0.f) ? rate_hz : NAV_SPRING_OMEGA;
  const double e = std::exp(-omega * dt);
  bool settled = true;
  size_t last_velocity = 0u;
  for (size_t i = 0u; i < HOME_NAV_TAB_COUNT; ++i) {
    const float target = (i == target_idx) ? 1.f : 0.f;
    const double d = static_cast<double>(nav->weights[i]) - target;
    const double v = nav->vel[i];
    const double travel = (v + omega * d) * dt;
    nav->weights[i] = std::clamp(static_cast<float>(target + (d + travel) * e), 0.f, 1.f);
    nav->vel[i] = static_cast<float>((v - omega * travel) * e);
    if (nav->vel[i] != 0.f) last_velocity = i;
    settled &= std::abs(nav->weights[i] - target) < 0.0008f && std::abs(nav->vel[i]) < 0.004f;
  }
  if (settled) {
    nav->weights.fill(0.f);
    nav->weights[target_idx] = 1.f;
    nav->vel.fill(0.f);
    return target_idx;
  }

  // Correct float roundoff at the target first. If later additions still round away the correction,
  // close the sum at the last nonzero component, leaving inactive trailing tabs at zero.
  const float error = 1.f - std::accumulate(nav->weights.begin(), nav->weights.end(), 0.f);
  if (error != 0.f) {
    nav->weights[target_idx] = std::clamp(nav->weights[target_idx] + error, 0.f, 1.f);
    if (std::accumulate(nav->weights.begin(), nav->weights.end(), 0.f) != 1.f) {
      size_t last_weight = HOME_NAV_TAB_COUNT - 1u;
      while (last_weight > 0u && nav->weights[last_weight] == 0.f) --last_weight;
      float prefix = 0.f;
      for (size_t i = 0; i < last_weight; ++i) {
        if (prefix + nav->weights[i] > 1.f) nav->weights[i] = 1.f - prefix;
        prefix += nav->weights[i];
      }
      nav->weights[last_weight] = 1.f - prefix;
    }
  }
  nav->vel[last_velocity] = -std::accumulate(nav->vel.begin(), nav->vel.begin() + last_velocity, 0.f);
  return target_idx;
}

struct NavPillSpan {
  float x0 = 0.f;
  float x1 = 0.f;
};

[[nodiscard]] inline std::array<NavPillSpan, HOME_NAV_TAB_COUNT> ComputeConservedNavBounds(
    float rail_x, float pad_px, float gap_px, float collapsed_w, float extra_w,
    const std::array<float, HOME_NAV_TAB_COUNT>& weights, float* out_rail_right = nullptr) noexcept {
  const float pad_i = std::round(pad_px);
  const float gap_i = std::round(gap_px);
  const float inner_left = std::round(rail_x) + pad_i;
  const float safe_collapsed = std::max(1.f, collapsed_w);
  const float safe_extra = std::max(0.f, extra_w);
  const float inner_pills_w = std::round(static_cast<float>(HOME_NAV_TAB_COUNT) * safe_collapsed + safe_extra);
  const float inner_right = inner_left + inner_pills_w + static_cast<float>(HOME_NAV_TAB_COUNT - 1u) * gap_i;
  if (out_rail_right != nullptr) {
    *out_rail_right = inner_right + pad_i;
  }

  std::array<float, HOME_NAV_TAB_COUNT> wn{};
  float wsum = 0.f;
  for (size_t i = 0u; i < HOME_NAV_TAB_COUNT; ++i) {
    const float wi = (std::isfinite(weights[i]) && weights[i] > 0.f) ? weights[i] : 0.f;
    wn[i] = wi;
    wsum += wi;
  }
  if (wsum > 1e-6f) {
    const float inv = 1.f / wsum;
    for (float& wi : wn) wi *= inv;
  } else {
    wn[0] = 1.f;
  }

  std::array<NavPillSpan, HOME_NAV_TAB_COUNT> spans{};
  float cum_w = 0.f;
  float cur_x0 = inner_left;
  for (size_t i = 0u; i < HOME_NAV_TAB_COUNT; ++i) {
    cum_w += safe_collapsed + safe_extra * wn[i];
    spans[i].x0 = cur_x0;
    if (i + 1u == HOME_NAV_TAB_COUNT) {
      spans[i].x1 = std::max(cur_x0 + 1.f, inner_right);
    } else {
      const float raw_x1 = inner_left + std::round(cum_w) + static_cast<float>(i) * gap_i;
      spans[i].x1 = std::max(cur_x0 + 1.f, raw_x1);
      cur_x0 = spans[i].x1 + gap_i;
    }
  }
  return spans;
}

inline constexpr float RESHADE_HOST_PADDING_X = 14.f;
inline constexpr float RESHADE_HOST_PADDING_Y = 12.f;
inline constexpr float RESHADE_HOST_ROUNDING = 16.f;
inline constexpr float RESHADE_SCROLLBAR_RIGHT_EXTRA = 5.f;

[[nodiscard]] inline bool IsVrOverlaySurface(float display_w, float display_h) noexcept {
  return display_w > 0.f && display_h > 0.f && display_w <= 505.f && display_h <= 505.f;
}

[[nodiscard]] inline float ComputeReshadeUiScale(float avail_w, float host_font_scale_product) noexcept {
  const float safe_host = std::isfinite(host_font_scale_product) ? host_font_scale_product : 1.0f;
  const float host = std::clamp(safe_host, 0.75f, 3.0f);
  if (!(avail_w > 0.f)) return std::round(host * 40.f) / 40.f;
  const float clamped = std::clamp(std::min(host, avail_w / 456.f), 0.72f, 3.0f);
  return std::round(clamped * 40.f) / 40.f;
}

inline constexpr float RESHADE_PASS_LABEL_SPACE = 78.f;

[[nodiscard]] inline float ComputePassStripPillWidth(float inner_w, uint32_t pass_count, float ui_scale) noexcept {
  const float s = std::clamp(std::isfinite(ui_scale) ? ui_scale : 1.f, 0.5f, 3.0f);
  const uint32_t clamped_passes = std::clamp(pass_count, 1u, 10u);
  const uint32_t total_pills = clamped_passes + 2u;
  const float pad = ComputeSymmetricTrackInset(std::floor(HOME_ROW_HEIGHT * s), s, nullptr);
  const float gap_p = std::round(2.f * s);
  const float safe_inner = std::isfinite(inner_w) ? inner_w : 0.f;
  const float max_strip_w = std::max(0.f, safe_inner - std::round(RESHADE_PASS_LABEL_SPACE * s));
  const float avail_pills_w = std::max(0.f, max_strip_w - pad * 2.f - static_cast<float>(total_pills - 1u) * gap_p);
  const float raw_pill_w = std::floor(avail_pills_w / static_cast<float>(total_pills));
  const float preferred = std::round((clamped_passes >= 8u ? 22.f : 24.f) * s);
  return std::clamp(raw_pill_w, 1.f, preferred);
}

// Scheme-A 13px Optical Micro-Tooltip docking modes.
enum class DockMode : uint8_t {
  HomeTopRim = 0u,
  TopIslandBottom = 1u,
  ReshadeSideRim = 2u,
};

struct TooltipPlacementInput {
  Vec2f anchor_min{};
  Vec2f anchor_max{};
  DockMode dock = DockMode::HomeTopRim;
  Vec2f surface_min{};
  Vec2f surface_max{};
  float popup_top_y = 1e9f;
};

[[nodiscard]] inline Vec2f ComputeOpticalTooltipPosPure(Vec2f box_size, Vec2f display_size,
                                                        const TooltipPlacementInput& req,
                                                        float ui_scale = 1.f) noexcept {
  const float s = std::max(0.5f, ui_scale);
  const float margin = std::round(14.f * s);
  const float gap = std::round(10.f * s);
  const float anchor_cx = (req.anchor_min.x + req.anchor_max.x) * 0.5f;
  const float anchor_cy = (req.anchor_min.y + req.anchor_max.y) * 0.5f;
  float x = margin;
  float y = margin;

  switch (req.dock) {
    case DockMode::HomeTopRim: {
      const float min_x = (req.surface_max.x > req.surface_min.x) ? req.surface_min.x : margin;
      const float max_x = (req.surface_max.x > req.surface_min.x)
          ? (req.surface_max.x - box_size.x)
          : (display_size.x - box_size.x - margin);
      x = std::clamp(anchor_cx - box_size.x * 0.5f, min_x, std::max(min_x, max_x));
      const float top_bound = std::min(req.surface_min.y, req.popup_top_y);
      y = std::max(margin, top_bound - box_size.y - gap);
      break;
    }
    case DockMode::TopIslandBottom: {
      x = std::clamp(anchor_cx - box_size.x * 0.5f, margin, std::max(margin, display_size.x - box_size.x - margin));
      const float ref_top = (req.surface_max.y > req.surface_min.y) ? req.surface_min.y : req.anchor_min.y;
      const float ref_bot = (req.surface_max.y > req.surface_min.y) ? req.surface_max.y : req.anchor_max.y;
      y = (ref_top < std::round(120.f * s)) ? (ref_bot + gap) : std::max(margin, ref_top - box_size.y - gap);
      break;
    }
    case DockMode::ReshadeSideRim: {
      const float side_gap = std::round(12.f * s);
      const float max_x = std::max(margin, display_size.x - box_size.x - margin);
      const float max_y = std::max(margin, display_size.y - box_size.y - margin);
      const float right_x = req.surface_max.x + side_gap;
      const float left_x = req.surface_min.x - box_size.x - side_gap;
      if (right_x + box_size.x <= display_size.x - margin) {
        x = right_x;
        y = std::clamp(anchor_cy - box_size.y * 0.5f, margin, max_y);
      } else if (left_x >= margin) {
        x = left_x;
        y = std::clamp(anchor_cy - box_size.y * 0.5f, margin, max_y);
      } else {
        x = std::clamp(anchor_cx - box_size.x * 0.5f, margin, max_x);
        const float tip_gap_v = std::round(8.f * s);
        const float below_y = req.anchor_max.y + tip_gap_v;
        const float above_y = req.anchor_min.y - box_size.y - tip_gap_v;
        if (below_y + box_size.y <= display_size.y - margin) {
          y = std::max(margin, below_y);
        } else if (above_y >= margin) {
          y = above_y;
        } else {
          const float space_below = (display_size.y - margin) - req.anchor_max.y;
          const float space_above = req.anchor_min.y - margin;
          const float raw_y = (space_above > space_below) ? above_y : below_y;
          y = std::clamp(raw_y, margin, max_y);
        }
      }
      break;
    }
  }
  return {std::round(x), std::round(y)};
}

[[nodiscard]] inline Vec2f ComputeComboPopupPosPure(Vec2f anchor_min, Vec2f anchor_max, Vec2f pop_size,
                                                    Vec2f display_size, bool open_upward,
                                                    float ui_scale = 1.f) noexcept {
  const float s = std::max(0.5f, ui_scale);
  const float edge = std::round(10.f * s);
  const float edge_y = std::round(14.f * s);
  const float max_x = std::max(edge, display_size.x - pop_size.x - edge);
  const float max_y = std::max(edge_y, display_size.y - pop_size.y - edge_y);
  const float pop_x = std::round(std::clamp(anchor_max.x - pop_size.x, edge, max_x));

  const float up_y = anchor_min.y - pop_size.y - std::round(6.f * s);
  const float down_y = anchor_max.y + std::round(5.f * s);
  float pop_y = open_upward ? up_y : down_y;

  if (!open_upward && down_y + pop_size.y > display_size.y - edge_y) {
    const float space_below = (display_size.y - edge_y) - anchor_max.y;
    const float space_above = anchor_min.y - edge_y;
    if (up_y >= edge_y || space_above > space_below) {
      pop_y = up_y;
    }
  } else if (open_upward && up_y < edge_y) {
    const float space_above = anchor_min.y - edge_y;
    const float space_below = (display_size.y - edge_y) - anchor_max.y;
    if (down_y + pop_size.y <= display_size.y - edge_y || space_below > space_above) {
      pop_y = down_y;
    }
  }

  pop_y = std::round(std::clamp(pop_y, edge_y, max_y));
  return {pop_x, pop_y};
}

struct NeumoVertexBudget {
  int top_island;
  int main_knob;
  int slider;
  int home_full;
};

// Geometry budget for Home's core-quality page. Text, popups and optional overlays
// depend on live data. Polyline counts budget the four-vertex AA path.
[[nodiscard]] inline NeumoVertexBudget EstimateNeumoFrameVertexBudget(float s) noexcept {
  const auto circle = [](float radius) { return ComputeAdaptiveCircleSegs(radius); };
  const auto rect = [](float radius) { return 4 * (1 + std::max(4, ComputeAdaptiveCornerSegs(radius))); };
  const auto dot_strip = [&](size_t count, float base, float delta, float bonus) {
    int vertices = 0;
    for (size_t i = 0; i < count; ++i) {
      const auto size = ComputeKnobDotSample(i, count, 0.f, base, delta, bonus).radius_px;
      vertices += 2 * circle(size * s) + 1;
    }
    // At most one dot receives the head bonus. Bound its largest bucket jump.
    int head_extra = 0;
    for (size_t i = 0; i < count; ++i) {
      const auto size = ComputeKnobDotSample(i, count, 0.f, base, delta, bonus).radius_px;
      head_extra = std::max(head_extra, 2 * (circle((size + bonus) * s) - circle(size * s)));
    }
    return vertices + head_extra;
  };
  const int main_knob = dot_strip(KNOB_DOT_COUNT, 1.f, 1.15f, 0.3f) +
      4 * (circle(39.2f * s) + circle(28.8f * s)) + 2 +
      3 * (circle(28.8f * 0.52f * s) + circle(28.8f * 0.45f * s)) + 6;
  const float mini_scale = std::round(34.f * s) / 34.f;
  const int mini_knob = 6 * circle(17.f * mini_scale) + 1 +
      dot_strip(MINI_KNOB_DOT_COUNT, 0.72f, 0.55f, 0.f) +
      4 * circle(9.f * mini_scale) + 2 * circle(1.35f * mini_scale) + 2;
  const float emblem_scale = 20.f * s / 16.f;
  const int emblem = 2 * (4 * (BRAND_ARC_STEPS + 1) + 2 * (1 + 2 * (BRAND_CAP_STEPS - 1))) +
      2 * (2 * rect(0.5f * emblem_scale) + 1) + 2 * circle(BRAND_EMBLEM_DOT_RADIUS * emblem_scale) + 1;
  const int island_icons = 4 * (2 * (1 + std::max(4, ComputeAdaptiveCornerSegs(2.4f * s))) +
                               rect(2.4f * s) + 2) + 2 * (2 * circle(0.8f * s) + 1) +
                           4 * (rect(1.8f * s) + 3);
  const int top_island = 10 * rect(std::round(48.f * s) * 0.5f) + 1 +
      3 * (9 * circle(std::round(32.f * s) * 0.5f) + 1) + mini_knob + emblem + island_icons;

  const float track_radius = std::round(SILK_TRACK_HEIGHT * s) * 0.5f;
  const int slider = 6 * rect(track_radius) + 2 * (rect(track_radius - s) + rect(s)) +
      9 * circle(8.f * s) + 2 * circle(2.75f * s) + 5;
  const int home_watermark = 4 * (1 + HOME_LOBE_AROUND * HOME_LOBE_RADIAL) +
      8 * (HOME_INNER_RING_SEGMENTS + HOME_OUTER_RING_SEGMENTS) + 4 * (5 + 2 * 17 + 15 * 2);
  const int dock = 10 * rect(std::round(HOME_CONSOLE_ROUNDING * s)) + 1 + home_watermark;
  const float icon_scale = s * (15.f / 16.f) * (15.f / 16.f);
  const int nav_icons = 8 * circle(5.6f * icon_scale) + 2 * circle(2.3f * icon_scale) +
      6 * (circle(2.7f * icon_scale) + circle(3.f * icon_scale)) + 16 * circle(2.f * icon_scale) +
      4 * (1 + std::max(4, ComputeAdaptiveCornerSegs(5.6f * icon_scale))) +
      4 * (2 + 4 + 3 + 3 + 25 + 16 + 2 * 13 + 2 + 8);
  const int nav = 9 * rect(std::round(10.f * s)) + 6 * rect(std::round(7.f * s)) + 2 +
      2 * (2 * rect(std::round(7.f * s)) + 1) + nav_icons;
  const int tray = 9 * rect(std::round(HOME_TRAY_ROUNDING * s)) + 1;
  const int home_full = top_island + dock + nav + 2 * tray + 4 * main_knob + 4 * slider;
  return {.top_island = top_island, .main_knob = main_knob, .slider = slider, .home_full = home_full};
}

}  // namespace calibra::ui::r24
