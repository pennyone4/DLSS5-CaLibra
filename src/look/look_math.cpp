#include "look/look_math.hpp"

#include <algorithm>
#include <cmath>

#include "color/reference.hpp"
#include "color/shader_values.h"

namespace calibra::look {
namespace {
constexpr float SDR_EPSILON = 1.f / 4096.f;      // shaders/change_common.hlsli's
constexpr float HDR_EPSILON = 1.f / 16777216.f;
constexpr float CHANGE_LIMIT = 3.f;
constexpr float TONE_EPSILON = 1.f / 65536.f;    // ℓ_O = log2(Y(O)⁺ + 2^-16)
constexpr float MAX_MODEL_LUMINANCE = 1.f - 1.f / 4096.f;  // Neutwo's inverse diverges at 1
constexpr uint32_t MIN_LEVEL_SIDE = 4u;
constexpr uint32_t MAX_LEVELS = 16u;

Float4 Lerp(Float4 a, Float4 b, float t) {
  return {a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), a.z + t * (b.z - a.z), a.w + t * (b.w - a.w)};
}

// look_common.hlsli's LevelSample: one level's bilinear sample at work pixel (x, y), or a 3x3 tent of them.
Float4 LevelSample(const std::vector<Float4>& texels, const Atlas& atlas, uint32_t level, uint32_t x, uint32_t y, bool tent) {
  const nr::Size size = LevelSize(atlas.image, level);
  const uint32_t offset = LevelOffset(atlas.image, level);
  const float scale = static_cast<float>(1u << level);
  const float px = (static_cast<float>(x) + 0.5f) / scale - 0.5f;
  const float py = (static_cast<float>(y) + 0.5f) / scale - 0.5f;
  const auto bilinear = [&](float bx, float by) {
    const float cx = std::clamp(bx, 0.f, static_cast<float>(size.width) - 1.f);
    const float cy = std::clamp(by, 0.f, static_cast<float>(size.height) - 1.f);
    const auto x0 = static_cast<uint32_t>(std::floor(cx));
    const auto y0 = static_cast<uint32_t>(std::floor(cy));
    const uint32_t x1 = std::min(x0 + 1u, size.width - 1u);
    const uint32_t y1 = std::min(y0 + 1u, size.height - 1u);
    const auto at = [&](uint32_t tx, uint32_t ty) { return texels[size_t{ty} * atlas.size.width + offset + tx]; };
    const float fx = cx - static_cast<float>(x0);
    return Lerp(Lerp(at(x0, y0), at(x1, y0), fx), Lerp(at(x0, y1), at(x1, y1), fx), cy - static_cast<float>(y0));
  };
  if (!tent || level < 3u) return bilinear(px, py);
  Float4 sum = {};
  for (int32_t j = -1; j <= 1; ++j) {
    for (int32_t i = -1; i <= 1; ++i) {
      const float weight = (i == 0 ? 0.5f : 0.25f) * (j == 0 ? 0.5f : 0.25f);
      const Float4 tap = bilinear(px + static_cast<float>(i), py + static_cast<float>(j));
      sum = {sum.x + weight * tap.x, sum.y + weight * tap.y, sum.z + weight * tap.z, sum.w + weight * tap.w};
    }
  }
  return sum;
}

// look_calm_cs.hlsl's saturate and smoothstep: a NaN saturates to 0, as HLSL's does.
float CalmSaturate(float value) { return value > 0.f ? std::min(value, 1.f) : 0.f; }
float CalmStep(float low, float high, float value) {
  const float t = CalmSaturate((value - low) / (high - low));
  return t * t * (3.f - 2.f * t);
}
float CalmSign(float value) { return value > 0.f ? 1.f : (value < 0.f ? -1.f : 0.f); }

Float2 CalmMotionAt(const CalmMotion& motion, Float2 pixel, uint32_t width, uint32_t height) {
  if (motion.texels.empty()) return {};
  const float u = (std::clamp(pixel.x, 0.f, static_cast<float>(width) - 1.f) + 0.5f) / static_cast<float>(width);
  const float v = (std::clamp(pixel.y, 0.f, static_cast<float>(height) - 1.f) + 0.5f) / static_cast<float>(height);
  const uint32_t tx = motion.x + std::min(static_cast<uint32_t>(u * static_cast<float>(motion.width)), motion.width - 1u);
  const uint32_t ty = motion.y + std::min(static_cast<uint32_t>(v * static_cast<float>(motion.height)), motion.height - 1u);
  const Float2 raw = motion.texels[size_t{ty} * motion.texture_width + tx];
  const Float2 mv = {raw.x * motion.scale_x / static_cast<float>(motion.width) * static_cast<float>(width),
                     raw.y * motion.scale_y / static_cast<float>(motion.height) * static_cast<float>(height)};
  return (std::isfinite(mv.x) && std::isfinite(mv.y)) ? mv : Float2{};
}

// A bilinear sample of a row-major width x height field at (x, y), already inside it.
Float4 CalmSample(std::span<const Float4> texels, uint32_t width, uint32_t height, float x, float y) {
  const auto x0 = static_cast<uint32_t>(x);
  const auto y0 = static_cast<uint32_t>(y);
  const uint32_t x1 = std::min(x0 + 1u, width - 1u);
  const uint32_t y1 = std::min(y0 + 1u, height - 1u);
  const auto at = [&](uint32_t tx, uint32_t ty) { return texels[size_t{ty} * width + tx]; };
  const float fx = x - static_cast<float>(x0);
  return Lerp(Lerp(at(x0, y0), at(x1, y0), fx), Lerp(at(x0, y1), at(x1, y1), fx), y - static_cast<float>(y0));
}

// The tile image spread to work pixel (x, y): bilinear between the tile centres, held at the border.
Float4 CalmSpread(std::span<const Float4> tiles, uint32_t tiles_x, uint32_t tiles_y, float x, float y) {
  const float px = std::clamp((x + 0.5f) / 8.f - 0.5f, 0.f, static_cast<float>(tiles_x) - 1.f);
  const float py = std::clamp((y + 0.5f) / 8.f - 0.5f, 0.f, static_cast<float>(tiles_y) - 1.f);
  return CalmSample(tiles, tiles_x, tiles_y, px, py);
}

}  // namespace

CalmParameters CalmParametersFor(float strength, float frame_seconds, uint32_t mode) {
  const float gain = std::isfinite(strength) ? strength : 1.f;
  const float seconds = std::isfinite(frame_seconds) ? std::max(frame_seconds, 0.f) : 0.f;
  const float cap = std::clamp(CALIBRA_CALM_CAP_PER_STRENGTH * gain, CALIBRA_CALM_CAP_MIN, CALIBRA_CALM_CAP_MAX);
  const bool strong = (mode == 2u);
  return {.cap_luma = cap, .cap_chroma = cap / CALIBRA_CALM_CHROMA_DIVISOR,
          .keep = std::clamp(std::exp(-seconds / CALIBRA_CALM_TAU_SECONDS), CALIBRA_CALM_KEEP_MIN, CALIBRA_CALM_KEEP_MAX),
          .pixel_start = strong ? CALIBRA_CALM_STRONG_PIXEL_START : CALIBRA_CALM_PIXEL_START,
          .pixel_end = strong ? CALIBRA_CALM_STRONG_PIXEL_END : CALIBRA_CALM_PIXEL_END,
          .block_start = strong ? CALIBRA_CALM_STRONG_BLOCK_START : CALIBRA_CALM_BLOCK_START,
          .block_end = strong ? CALIBRA_CALM_STRONG_BLOCK_END : CALIBRA_CALM_BLOCK_END,
          .strong = strong};
}

std::vector<Float4> CalmReduceBlocks(std::span<const Float4> current, std::span<const Float4> previous,
                                     std::span<const Float4> previous_tiles, uint32_t width, uint32_t height,
                                     const CalmMotion& motion, const CalmParameters& parameters, bool reset) {
  const uint32_t tiles_x = (width + 7u) / 8u;
  const uint32_t tiles_y = (height + 7u) / 8u;
  std::vector<Float4> tiles(size_t{tiles_x} * tiles_y);
  const float right = static_cast<float>(width) - 1.f;
  const float bottom = static_cast<float>(height) - 1.f;
  for (uint32_t ty = 0u; ty < tiles_y; ++ty) {
    for (uint32_t tx = 0u; tx < tiles_x; ++tx) {
      // Each pixel's difference from last frame (xyz the edit, w the guide), where there is one to compare with.
      std::array<Float4, 64> differences = {};
      std::array<bool, 64> valid = {};
      for (uint32_t cy = 0u; cy < 8u && !reset; ++cy) {
        for (uint32_t cx = 0u; cx < 8u; ++cx) {
          const uint32_t x = tx * 8u + cx;
          const uint32_t y = ty * 8u + cy;
          if (x >= width || y >= height) continue;
          const Float2 mv = CalmMotionAt(motion, {static_cast<float>(x), static_cast<float>(y)}, width, height);
          const float px = static_cast<float>(x) + mv.x;
          const float py = static_cast<float>(y) + mv.y;
          if (!(px >= 0.f && py >= 0.f && px <= right && py <= bottom)) continue;
          const Float4 old = CalmSample(previous, width, height, px, py);
          const Float4 now = current[size_t{y} * width + x];
          const Float4 d = {old.x - now.x, old.y - now.y, old.z - now.z, old.w - now.w};
          differences[cy * 8u + cx] = d;
          valid[cy * 8u + cx] = std::isfinite(d.x) && std::isfinite(d.y) && std::isfinite(d.z) && std::isfinite(d.w);
        }
      }
      // The common guide change first, then each pixel by how far it is from it.
      float change = 0.f;
      float change_weight = 0.f;
      for (uint32_t i = 0u; i < 64u; ++i) {
        const float share = valid[i] ? 1.f - CalmStep(parameters.block_start, parameters.block_end, std::abs(differences[i].w)) : 0.f;
        if (!(share > 0.f)) continue;
        change += differences[i].w * share;
        change_weight += share;
      }
      const float shift = change_weight > 0.f ? change / change_weight : 0.f;
      Float4 sum = {};
      for (uint32_t i = 0u; i < 64u; ++i) {
        const Float4 d = differences[i];
        const float w = valid[i] ? 1.f - CalmStep(parameters.pixel_start, parameters.pixel_end, std::abs(d.w - shift)) : 0.f;
        if (w > 0.f) sum = {sum.x + d.x * w, sum.y + d.y * w, sum.z + d.z * w, sum.w + w};
      }
      const float whole = 1.f - CalmStep(parameters.block_start, parameters.block_end, std::abs(shift));
      sum = {sum.x * whole, sum.y * whole, sum.z * whole, sum.w * whole};
      const Float2 centre = {static_cast<float>(tx) * 8.f + 3.5f, static_cast<float>(ty) * 8.f + 3.5f};
      Float2 low = {};
      Float2 high = {};
      for (uint32_t cy = 0u; cy < 8u; cy += 2u) {
        for (uint32_t cx = 0u; cx < 8u; cx += 2u) {
          const Float2 mv = CalmMotionAt(motion, {centre.x + (static_cast<float>(cx) - 3.f) * CALIBRA_CALM_SAMPLE_STEP,
                                                  centre.y + (static_cast<float>(cy) - 3.f) * CALIBRA_CALM_SAMPLE_STEP},
                                         width, height);
          if (cx == 0u && cy == 0u) low = high = mv;
          low = {std::min(low.x, mv.x), std::min(low.y, mv.y)};
          high = {std::max(high.x, mv.x), std::max(high.y, mv.y)};
        }
      }
      const float spread = std::hypot(high.x - low.x, high.y - low.y);
      const float reach = std::hypot(std::max(std::abs(low.x), std::abs(high.x)), std::max(std::abs(low.y), std::abs(high.y)));
      float trust = CalmSaturate((sum.w - CALIBRA_CALM_TRUST_START) / CALIBRA_CALM_TRUST_SPAN);
      const Float2 back_mv = CalmMotionAt(motion, centre, width, height);
      const Float4 carried = reset ? Float4{}
                                   : CalmSpread(previous_tiles, tiles_x, tiles_y, std::clamp(centre.x + back_mv.x, 0.f, right),
                                                std::clamp(centre.y + back_mv.y, 0.f, bottom));
      const Float4 mean = sum.w > 0.f ? Float4{sum.x / sum.w + carried.x, sum.y / sum.w + carried.y, sum.z / sum.w + carried.z, 0.f}
                                      : Float4{};
      const float active = !parameters.strong
                               ? 0.f
                               : std::max(whole * CalmStep(CALIBRA_CALM_ACTIVE_START, CALIBRA_CALM_ACTIVE_END, std::abs(shift)),
                                          CALIBRA_CALM_ACTIVE_KEEP * CalmSaturate(carried.w));
      const float raise = 1.f + CALIBRA_CALM_STRONG_CAP_BOOST * active;
      if (!(reach >= 0.f)) trust = 0.f;
      if (spread > 0.f) trust *= 1.f - CalmStep(CALIBRA_CALM_EDGE_START, CALIBRA_CALM_EDGE_END, spread / std::max(reach, 1e-4f));
      const auto finish = [&](float value, float cap, float shrink) {
        const float kept = parameters.keep * trust * std::clamp(value, -cap * raise, cap * raise);
        const float shrunk = CalmSign(kept) * std::max(std::abs(kept) - shrink, 0.f);
        return std::isfinite(shrunk) ? shrunk : 0.f;
      };
      tiles[size_t{ty} * tiles_x + tx] = {finish(mean.x, parameters.cap_luma, CALIBRA_CALM_SHRINK_LUMA),
                                          finish(mean.y, parameters.cap_chroma, CALIBRA_CALM_SHRINK_CHROMA),
                                          finish(mean.z, parameters.cap_chroma, CALIBRA_CALM_SHRINK_CHROMA), active};
    }
  }
  return tiles;
}

std::vector<Float4> CalmApplyBlocks(std::span<const Float4> current, std::span<const Float4> tiles, uint32_t width,
                                    uint32_t height) {
  const uint32_t tiles_x = (width + 7u) / 8u;
  const uint32_t tiles_y = (height + 7u) / 8u;
  std::vector<Float4> output(current.begin(), current.end());
  for (uint32_t y = 0u; y < height; ++y) {
    for (uint32_t x = 0u; x < width; ++x) {
      const Float4 c = CalmSpread(tiles, tiles_x, tiles_y, static_cast<float>(x), static_cast<float>(y));
      if (c.x == 0.f && c.y == 0.f && c.z == 0.f) continue;  // the input's bits, signed zero included
      Float4& out = output[size_t{y} * width + x];
      out = {out.x + c.x, out.y + c.y, out.z + c.z, out.w};
    }
  }
  return output;
}

bool LookRuns(const LookSettings& settings) {
  return settings.enabled && (settings.shape != ShapeSettings{} || settings.stabilize != StabilizeMode::OFF);
}

float SmoothStep(float low, float high, float value) {
  const float t = std::clamp((value - low) / (high - low), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

float ToneKey(bool sdr, float guide) {
  const float model = std::max(std::exp2(guide) - (sdr ? SDR_EPSILON : HDR_EPSILON), 0.f);
  if (sdr) return std::log2(model + TONE_EPSILON);
  const float bounded = std::min(model, MAX_MODEL_LUMINANCE);
  return std::log2(bounded / std::sqrt(1.f - bounded * bounded) + TONE_EPSILON);
}

ToneWeights WeighTone(float key) {
  const float shadows = 1.f - SmoothStep(-4.5f, -2.5f, key);
  const float highlights = SmoothStep(-1.f, 1.f, key);
  return {.shadows = shadows, .midtones = 1.f - shadows - highlights, .highlights = highlights};
}

ChromaSplit SplitChroma(Float2 delta, Float2 basis) {
  const float magnitude = std::sqrt(basis.x * basis.x + basis.y * basis.y);
  const float weight = SmoothStep(0.01f, 0.02f, magnitude);
  const Float2 direction = (magnitude > 0.f ? Float2{basis.x / magnitude, basis.y / magnitude} : Float2{});
  const float along = delta.x * direction.x + delta.y * direction.y;
  const Float2 radial = {
      weight * along * direction.x + (1.f - weight) * delta.x,
      weight * along * direction.y + (1.f - weight) * delta.y,
  };
  return {.radial = radial, .tangential = {delta.x - radial.x, delta.y - radial.y}};
}

float SoftLimit(float value, float limit) {
  if (limit <= 0.f) return value;
  const float ratio = value / limit;
  return value / std::sqrt(1.f + ratio * ratio);
}

Float2 LimitChroma(Float2 delta, float limit) {
  if (limit <= 0.f) return delta;
  const float ratio = std::sqrt(delta.x * delta.x + delta.y * delta.y) / limit;
  const float root = std::sqrt(1.f + ratio * ratio);
  return {delta.x / root, delta.y / root};
}

namespace {
ShapedChange ShapeChangeUnclamped(const ShapeInput& input, const ShapeSettings& settings, bool sdr) {
  // The broad and fine bands.
  const float banded = settings.tone * input.low + settings.detail * input.high;
  const Float2 chroma = {input.chroma_low.x + input.chroma_high.x, input.chroma_low.y + input.chroma_high.y};
  // Halo suppression, before the sign split, so Darkening still scales what it leaves.
  const float halo_weight = SmoothStep(1.f, 3.f, input.peak - input.guide);
  const float dehaloed = banded - settings.halo * halo_weight * std::min(banded - input.reference, 0.f);
  // Brightening and darkening.
  const float split = settings.brighten * std::max(dehaloed, 0.f) + settings.darken * std::min(dehaloed, 0.f);
  // Colour and hue.
  const ChromaSplit parts = SplitChroma(chroma, input.basis);
  const Float2 recoloured = {
      settings.color * parts.radial.x + settings.hue * parts.tangential.x,
      settings.color * parts.radial.y + settings.hue * parts.tangential.y,
  };
  // The tonal weight on the game's own image, then Edit strength.
  const ToneWeights tone = WeighTone(ToneKey(sdr, input.guide));
  const float weight = settings.shadows * tone.shadows + settings.midtones * tone.midtones + settings.highlights * tone.highlights;
  const float strength = settings.edit_strength * weight;
  const float stops = strength * split;
  // The soft limits, last, so they hold whatever the multipliers are.
  const float limited = SoftLimit(stops, (stops > 0.f ? settings.max_brighten : settings.max_darken));
  const Float2 chroma_out = LimitChroma({strength * recoloured.x, strength * recoloured.y}, settings.max_color);
  if (!std::isfinite(limited) || !std::isfinite(chroma_out.x) || !std::isfinite(chroma_out.y)) return {};
  return {.stops = limited, .chroma = chroma_out};
}
}  // namespace

ShapedChange ShapeChange(const ShapeInput& input, const ShapeSettings& settings, bool sdr) {
  const ShapedChange raw = ShapeChangeUnclamped(input, settings, sdr);
  // The safety clamp.
  return {.stops = std::clamp(raw.stops, -CHANGE_LIMIT, CHANGE_LIMIT), .chroma = raw.chroma};
}

bool HasExcessGain(const ShapeSettings& settings) {
  return settings.tone > 1.f || settings.detail > 1.f || settings.brighten > 1.f || settings.darken > 1.f
         || settings.color > 1.f || settings.hue > 1.f || settings.shadows > 1.f || settings.midtones > 1.f
         || settings.highlights > 1.f || settings.edit_strength > 1.f;
}

float ShapeExcess(const ShapeSettings& settings) {
  const float max_part = std::max({settings.tone, settings.detail, settings.brighten, settings.darken, settings.color, settings.hue});
  const float max_band = std::max({settings.shadows, settings.midtones, settings.highlights});
  const float max_any = std::max({max_part, max_band, settings.edit_strength});
  return std::max(max_any, settings.edit_strength * max_part * max_band) - 1.f;
}

float SoftKneeLimit(float value, float limit) {
  const float abs_v = std::abs(value);
  const float knee = limit * 0.55f;
  if (abs_v <= knee) return value;
  const float headroom = std::max(limit - knee, 1e-4f);
  const float compressed = knee + headroom * std::tanh(std::clamp((abs_v - knee) / headroom, 0.f, 10.f));
  return (value >= 0.f ? compressed : -compressed);
}

float EstimateModelSat(bool sdr, float guide, Float2 basis) {
  const float lum = std::max(std::exp2(guide) - (sdr ? SDR_EPSILON : HDR_EPSILON), 0.f);
  if (lum <= 0.f) return 0.f;
  const color::Rgb unit_rgb = color::OkLabToLinear({1.f, basis.x, basis.y});
  const float unit_lum = color::Luminance(unit_rgb);
  if (!std::isfinite(unit_lum) || unit_lum <= 0.f) return 0.f;
  const float scale = lum / unit_lum;
  const color::Rgb clamped{
      std::clamp(unit_rgb.r * scale, 0.f, 1.f),
      std::clamp(unit_rgb.g * scale, 0.f, 1.f),
      std::clamp(unit_rgb.b * scale, 0.f, 1.f),
  };
  const color::Rgb srgb = color::SrgbEncode(clamped);
  return std::max({srgb.r, srgb.g, srgb.b}) - std::min({srgb.r, srgb.g, srgb.b});
}

std::vector<Float4> ComputeProtectField(const std::vector<Float4>& change_field, uint32_t width, uint32_t height) {
  std::vector<Float4> out(size_t{width} * height);
  if (width == 0u || height == 0u) return out;
  const int32_t max_x = static_cast<int32_t>(width) - 1;
  const int32_t max_y = static_cast<int32_t>(height) - 1;
  for (uint32_t y = 0u; y < height; ++y) {
    for (uint32_t x = 0u; x < width; ++x) {
      const float center_i = change_field[size_t{y} * width + x].w;
      float sum_di = 0.f;
      float sum_di2 = 0.f;
      float sum_w = 0.f;
      float sum_wp = 0.f;
      for (int32_t dy = -2; dy <= 2; ++dy) {
        const auto py = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(y) + dy, 0, max_y));
        for (int32_t dx = -2; dx <= 2; ++dx) {
          const auto px = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(x) + dx, 0, max_x));
          const Float4& tap = change_field[size_t{py} * width + px];
          const float di = tap.w - center_i;
          const float di2 = di * di;
          sum_di += di;
          sum_di2 += di2;
          const float wb = 1.f / (1.f + di2 * (4.08163f + di2 * 8.33f));
          sum_w += wb;
          sum_wp += wb * tap.x;
        }
      }
      const float mean_di = sum_di * (1.f / 25.f);
      const float mean_i = center_i + mean_di;
      const float var_i = std::max(sum_di2 * (1.f / 25.f) - mean_di * mean_di, 0.f);
      const float edge_contrast = std::clamp(var_i * 4.5f, 0.f, 1.f);
      const float bilat_a = sum_wp / std::max(sum_w, 1e-5f);
      out[size_t{y} * width + x] = {bilat_a, mean_i, edge_contrast, 0.f};
    }
  }
  return out;
}

float ApplyShadowHold(float edit_strength, float f_a, float out_a, float guide, float wide_guide, float rel, float ec,
                      float flattened, float reach) {
  const float b = std::clamp(1.25f * (edit_strength - 1.f), 0.f, 1.f);
  if (b <= 0.f) return out_a;
  const float goal = 0.5f * f_a / edit_strength;
  if (out_a < 0.f) {
    const float w = SmoothStep(0.f, 1.2f, guide - wide_guide);
    return out_a + b * w * std::max(goal - out_a, 0.f);
  }
  if (out_a > 0.f) {
    const float m = 1.f + 0.5f * ec * (1.f - SmoothStep(1.f, 2.f, wide_guide - guide));
    const float held = out_a + b * rel * std::min(m * goal - out_a, 0.f);
    return held + b * flattened * std::min(reach * f_a / edit_strength - held, 0.f);
  }
  return out_a;
}

float SurroundGuide(float low_guide, const std::array<float, 16>& g, Float2 u) {
  const std::array<float, 4> wy = {0.25f * (1.f - u.y), 0.5f - 0.25f * u.y, 0.25f + 0.25f * u.y, 0.25f * u.y};
  const auto mix = [](float a, float b, float t) { return a + t * (b - a); };
  float left = 0.f;
  float right = 0.f;
  std::array<float, 4> middle{};
  for (size_t j = 0u; j < 4u; ++j) {
    left += wy[j] * mix(g[j * 4u], g[j * 4u + 1u], u.x);
    right += wy[j] * mix(g[j * 4u + 2u], g[j * 4u + 3u], u.x);
    middle[j] = mix(g[j * 4u + 1u], g[j * 4u + 2u], u.x);
  }
  const float across = std::min(left, right);
  const float along = std::min(mix(middle[0], middle[1], u.y), mix(middle[2], middle[3], u.y));
  const float clean = across + std::max(along - across, 0.f) * (1.f - SmoothStep(0.5f, 1.2f, std::abs(left - right)));
  return std::min(low_guide + 0.85f * std::min(clean - low_guide, 0.f), low_guide);
}

float SurroundGuide(const std::vector<Float4>& atlas_texels, const Atlas& atlas, float low_level, uint32_t x, uint32_t y,
                    float low_guide) {
  const auto level = static_cast<uint32_t>(std::floor(std::clamp(low_level, 1.f, static_cast<float>(atlas.levels))));
  const nr::Size size = LevelSize(atlas.image, level);
  const uint32_t offset = LevelOffset(atlas.image, level);
  const float scale = static_cast<float>(1u << level);
  const float px = (static_cast<float>(x) + 0.5f) / scale - 0.5f;
  const float py = (static_cast<float>(y) + 0.5f) / scale - 0.5f;
  const auto first_x = static_cast<int32_t>(std::floor(px)) - 1;
  const auto first_y = static_cast<int32_t>(std::floor(py)) - 1;
  std::array<float, 16> g{};
  for (int32_t j = 0; j < 4; ++j) {
    for (int32_t i = 0; i < 4; ++i) {
      const auto tx = static_cast<uint32_t>(std::clamp(first_x + i, 0, static_cast<int32_t>(size.width) - 1));
      const auto ty = static_cast<uint32_t>(std::clamp(first_y + j, 0, static_cast<int32_t>(size.height) - 1));
      g[static_cast<size_t>(j * 4 + i)] = atlas_texels[size_t{ty} * atlas.size.width + offset + tx].w;
    }
  }
  return SurroundGuide(low_guide, g, {px - std::floor(px), py - std::floor(py)});
}

float FlattenedShadowWeight(const std::array<Float2, 16>& taps, Float2 u, float guide, float low_change, float low_guide,
                            bool full) {
  // The ramps of look_common.hlsli's CALIBRA_FLAT_PICK, {without style B, with style B}.
  const float lift_end = (full ? 0.25f : 0.15f);
  const Float2 own_ramp = (full ? Float2{0.5f, 1.8f} : Float2{0.3f, 1.f});
  const auto tent = [](float t) {
    return std::array<float, 4>{0.25f * (1.f - t), 0.5f - 0.25f * t, 0.25f + 0.25f * t, 0.25f * t};
  };
  const std::array<float, 4> wx = tent(u.x);
  const std::array<float, 4> wy = tent(u.y);
  float cover = 0.f;
  float sum = 0.f;
  float rise = 0.f;
  for (size_t j = 0u; j < 4u; ++j) {
    for (size_t i = 0u; i < 4u; ++i) {
      const Float2 tap = taps[j * 4u + i];
      const float w = wy[j] * wx[i] * SmoothStep(0.3f, 1.2f, tap.y - low_guide);
      cover += w;
      sum += w * tap.x;
      rise += w * (tap.y - low_guide);
    }
  }
  const float lift = low_change - sum / std::max(cover, 1e-6f);
  const float contrast = (full ? SmoothStep(0.9f, 1.15f, rise / std::max(cover, 1e-6f)) : 1.f);
  return SmoothStep(0.f, 0.05f, cover) * SmoothStep(0.03f, lift_end, lift)
         * (1.f - SmoothStep(own_ramp.x, own_ramp.y, guide - low_guide)) * contrast;
}

namespace {
// The (change, guide) of the 4x4 tent footprint at the top level around work pixel (x, y), and the fractions of its position.
std::pair<std::array<Float2, 16>, Float2> ShadowTaps(const std::vector<Float4>& atlas_texels, const Atlas& atlas, uint32_t x, uint32_t y) {
  const uint32_t level = atlas.levels;
  const nr::Size size = LevelSize(atlas.image, level);
  const uint32_t offset = LevelOffset(atlas.image, level);
  const float scale = static_cast<float>(1u << level);
  const float px = (static_cast<float>(x) + 0.5f) / scale - 0.5f;
  const float py = (static_cast<float>(y) + 0.5f) / scale - 0.5f;
  const auto first_x = static_cast<int32_t>(std::floor(px)) - 1;
  const auto first_y = static_cast<int32_t>(std::floor(py)) - 1;
  std::array<Float2, 16> taps{};
  for (int32_t j = 0; j < 4; ++j) {
    for (int32_t i = 0; i < 4; ++i) {
      const auto tx = static_cast<uint32_t>(std::clamp(first_x + i, 0, static_cast<int32_t>(size.width) - 1));
      const auto ty = static_cast<uint32_t>(std::clamp(first_y + j, 0, static_cast<int32_t>(size.height) - 1));
      const Float4& texel = atlas_texels[size_t{ty} * atlas.size.width + offset + tx];
      taps[static_cast<size_t>(j * 4 + i)] = {texel.x, texel.w};
    }
  }
  return {taps, {px - std::floor(px), py - std::floor(py)}};
}
}  // namespace

float FlattenedShadow(const std::vector<Float4>& atlas_texels, const Atlas& atlas, uint32_t x, uint32_t y, float guide,
                      float low_change, float low_guide, bool full) {
  if (atlas.levels < 6u) return 0.f;
  const auto [taps, u] = ShadowTaps(atlas_texels, atlas, x, y);
  return FlattenedShadowWeight(taps, u, guide, low_change, low_guide, full);
}

float PointShadowWeight(const std::array<Float2, 16>& taps, Float2 u, float world, float plain, float guide, float low_change, float low_guide) {
  const auto tent = [](float t) {
    return std::array<float, 4>{0.25f * (1.f - t), 0.5f - 0.25f * t, 0.25f + 0.25f * t, 0.25f * t};
  };
  const std::array<float, 4> wx = tent(u.x);
  const std::array<float, 4> wy = tent(u.y);
  const std::array<float, 4> below = {0.f, 0.f, 1.f - u.y, 1.f};
  const std::array<float, 4> beside = {0.f, 1.f - u.y, 1.f, 1.f};
  std::array<float, 4> cover{}, sum{}, rise{};
  float low_part = 0.f, level_part = 0.f;
  for (size_t j = 0u; j < 4u; ++j) {
    for (size_t i = 0u; i < 4u; ++i) {
      const Float2 tap = taps[j * 4u + i];
      const float w = wy[j] * wx[i] * SmoothStep(0.3f, 1.2f, tap.y - low_guide);
      cover[i] += w;
      sum[i] += w * tap.x;
      rise[i] += w * (tap.y - low_guide);
      low_part += below[j] * w;
      level_part += beside[j] * w * (tap.y - low_guide);
    }
  }
  const auto weigh = [&](const std::array<bool, 4>& keep, float from, float to) {
    float covered = 0.f, summed = 0.f, risen = 0.f;
    for (size_t i = 0u; i < 4u; ++i) {
      if (!keep[i]) continue;
      covered += cover[i];
      summed += sum[i];
      risen += rise[i];
    }
    const float inverse = 1.f / std::max(covered, 1e-6f);
    return SmoothStep(0.f, 0.05f, covered) * SmoothStep(0.03f, 0.25f, low_change - summed * inverse) * SmoothStep(from, to, risen * inverse);
  };
  const float all_columns = weigh({true, true, true, true}, 0.9f, 1.15f);
  const float risen = std::max(rise[0] + rise[1] + rise[2] + rise[3], 1e-6f);
  const float feet = SmoothStep(0.55f, 0.95f, std::max({rise[0] + rise[1], rise[1] + rise[2], rise[2] + rise[3]}) / risen)
                     * SmoothStep(0.3f, 0.6f, level_part / risen);
  const float from = 1.05f + world * (0.3f + feet * (0.6f - 0.3f) - 1.05f), to = 1.45f + world * (0.9f + feet * (1.2f - 0.9f) - 1.45f);
  const float without = std::min({weigh({false, false, true, true}, from, to), weigh({true, false, false, true}, from, to),
                                  weigh({true, true, false, false}, from, to)});
  const float tall = SmoothStep(0.05f, 0.2f, low_part / std::max(cover[0] + cover[1] + cover[2] + cover[3], 1e-6f));
  const float figure = std::max({tall, feet, 1.f - world}) * (1.f - plain);
  return std::min(all_columns + figure * (without - all_columns), all_columns) * (1.f - SmoothStep(0.5f, 1.8f, guide - low_guide));
}

float StyleBShadow(const std::vector<Float4>& atlas_texels, const Atlas& atlas, const SunlitState& state, uint32_t x, uint32_t y,
                   float guide, float low_change, float low_guide) {
  if (atlas.levels < 6u) return 0.f;
  const auto [taps, u] = ShadowTaps(atlas_texels, atlas, x, y);
  const float point = PointShadowWeight(taps, u, state.world, state.plain, guide, low_change, low_guide);
  return point + state.share * (SunlitShadowWeight(state, guide, low_change, low_guide) - point);
}

float SunlitLiftScale(uint32_t layers) { return std::pow(static_cast<float>(std::max(layers, 1u)), CALIBRA_SUNLIT_LAYER_POWER); }

float SunlitLiftScale(uint32_t layers, const ClassicLift& classic, const Atlas& atlas, bool first) {
  const float scale = SunlitLiftScale(layers);
  const float height = static_cast<float>(atlas.image.height);
  if (classic.layers == 0u || atlas.levels < 6u || height <= CALIBRA_SUNLIT_CLASSIC_ROWS) return scale;
  const float rows = static_cast<float>(LevelSize(atlas.image, SunlitEdgeLevel(atlas)).height);
  const float fine = rows / CALIBRA_SUNLIT_EDGE_ROWS * std::pow(height / CALIBRA_SUNLIT_CLASSIC_ROWS, CALIBRA_SUNLIT_CLASSIC_HEIGHT_POWER);
  const float end = (classic.style_c ? CALIBRA_SUNLIT_CLASSIC_FINE_END_C : CALIBRA_SUNLIT_CLASSIC_FINE_END);
  const float steep = std::clamp((fine - CALIBRA_SUNLIT_CLASSIC_FINE_START) / (end - CALIBRA_SUNLIT_CLASSIC_FINE_START), 0.f, 1.f);
  const float lift = (1.f + (CALIBRA_SUNLIT_CLASSIC_LIFT - 1.f) * steep) * (first && layers <= 1u ? CALIBRA_SUNLIT_CLASSIC_FIRST : 1.f);
  return scale * (1.f + (lift - 1.f) * std::min(static_cast<float>(classic.layers) / static_cast<float>(std::max(layers, 1u)), 1.f));
}

uint32_t SunlitEdgeLevel(const Atlas& atlas) {
  const uint32_t level = atlas.levels - 5u;
  return (level > 1u && LevelSize(atlas.image, level).height <= 140u ? level - 1u : level);
}

SunlitFrame MeasureSunlit(const std::vector<Float4>& atlas_texels, const Atlas& atlas, const std::vector<Float2>& basis, uint32_t layers,
                          const ClassicLift& classic) {
  constexpr size_t columns = 20u, strip = 8u, sets = 8u, bins = 48u;
  constexpr float low_stops = -9.f, bin_stops = 0.25f;
  SunlitFrame out;
  if (atlas.levels < 6u) return out;
  const nr::Size size = LevelSize(atlas.image, atlas.levels - 3u);
  const uint32_t offset = LevelOffset(atlas.image, atlas.levels - 3u);
  struct Cell { size_t column; size_t bin; float change; float guide; };
  std::vector<Cell> cells;
  for (uint32_t y = 0u; y < size.height; ++y) {
    for (uint32_t x = 0u; x < size.width; ++x) {
      const Float4& t = atlas_texels[size_t{y} * atlas.size.width + offset + x];
      out.view.push_back(std::isfinite(t.w) ? std::max(t.w, low_stops) : low_stops);
      if (!std::isfinite(t.x) || !std::isfinite(t.w) || t.w < low_stops) continue;
      cells.push_back({size_t{x} * columns / size.width, std::min(static_cast<size_t>((t.w - low_stops) / bin_stops), bins - 1u),
                       std::clamp(t.x, -4.f, 4.f), t.w});
    }
  }
  std::array<double, sets> rests{};
  double whole = 0.;
  for (size_t set = 0u; set < sets; ++set) {
    const size_t first = (set == 0u ? columns : (set - 1u) * 2u);
    const auto left_out = [&](const Cell& cell) { return cell.column >= first && cell.column < first + strip; };
    std::array<double, bins> count{}, change{};
    double kept = 0.;
    for (const Cell& cell : cells) {
      if (left_out(cell)) continue;
      count[cell.bin] += 1.;
      change[cell.bin] += cell.change;
      kept += 1.;
    }
    std::array<double, bins> cover{}, lit{}, gap{};
    for (size_t own = 0u; own < bins; ++own) {
      for (size_t other = own + 1u; other < bins; ++other) {
        const float rise = static_cast<float>(other - own) * bin_stops;
        const double w = SmoothStep(0.3f, 1.2f, rise);
        cover[own] += w * count[other];
        lit[own] += w * change[other];
        gap[own] += w * count[other] * rise;
      }
      const double inverse = 1. / std::max(cover[own], 1e-6);
      lit[own] *= inverse;
      gap[own] *= inverse;
      cover[own] /= std::max(kept, 1.);
    }
    double weight = 0., gaps = 0., covers = 0., changes = 0., guides = 0.;
    for (const Cell& cell : cells) {
      if (left_out(cell) || cover[cell.bin] <= 0.) continue;
      const double w = SmoothStep(0.03f, 0.25f, cell.change - static_cast<float>(lit[cell.bin])) * SmoothStep(0.05f, 0.2f, cell.change);
      weight += w;
      gaps += w * gap[cell.bin];
      covers += w * cover[cell.bin];
      changes += w * lit[cell.bin];
      guides += w * (cell.guide + gap[cell.bin]);
    }
    const double inverse = 1. / std::max(weight, 1. / 4096.);
    if (set == 0u) {
      whole = gaps * inverse;
      out.seen = weight > 1.;
      if (out.seen) {
        out.lit_change = static_cast<float>(changes * inverse);
        out.lit_guide = static_cast<float>(guides * inverse);
      }
      continue;
    }
    rests[set] = gaps * inverse * SmoothStep(0.02f, 0.06f, static_cast<float>(covers * inverse));
  }
  out.rest = 1e6f;
  for (size_t set = 1u; set < sets; ++set) {
    out.rest = std::min(out.rest, static_cast<float>(rests[set] - CALIBRA_SUNLIT_LEAN * std::max(whole - rests[set], 0.)));
  }

  // Edges of real shadows, on a finer level, every other row and fifth column of cells.
  const uint32_t fine = SunlitEdgeLevel(atlas);
  constexpr uint32_t step = CALIBRA_SUNLIT_EDGE_STEP;
  const nr::Size fine_size = LevelSize(atlas.image, fine);
  const uint32_t fine_offset = LevelOffset(atlas.image, fine);
  const auto hue = [&](uint32_t x, uint32_t y) {  // the mean chroma of a cell, from four of its pixels
    const uint32_t low = (1u << fine) >> 2u, high = (1u << fine) - 1u - low;
    Float2 total{};
    if (basis.empty()) return total;
    for (const uint32_t dy : {low, high}) {
      for (const uint32_t dx : {low, high}) {
        const Float2& t = basis[size_t{std::min((y << fine) + dy, atlas.image.height - 1u)} * atlas.image.width
                                + std::min((x << fine) + dx, atlas.image.width - 1u)];
        total.x += 0.25f * t.x;
        total.y += 0.25f * t.y;
      }
    }
    return total;
  };
  const float scale = SunlitLiftScale(layers, classic, atlas);
  std::array<double, columns> edges{};
  size_t places = 0u;
  for (uint32_t y = 0u; y + step < fine_size.height; y += 2u) {
    for (uint32_t x = 0u; x + step < fine_size.width; x += CALIBRA_SUNLIT_EDGE_APART) {
      const Float4& here = atlas_texels[size_t{y} * atlas.size.width + fine_offset + x];
      for (const auto& [nx, ny] : {std::pair{x + step, y}, std::pair{x, y + step}}) {
        ++places;
        const Float4& there = atlas_texels[size_t{ny} * atlas.size.width + fine_offset + nx];
        const float rise = there.w - here.w;
        const float w = SmoothStep(0.4f, 1.f, std::abs(rise)) * SmoothStep(0.1f * scale, 0.3f * scale, (here.x - there.x) * (rise < 0.f ? -1.f : 1.f));
        if (!(w > 0.f) || !(std::min(here.w, there.w) >= low_stops)) continue;
        const Float2 a = hue(x, y), b = hue(nx, ny);
        edges[size_t{x} * columns / fine_size.width] += w * (1.f - SmoothStep(0.02f, 0.06f, std::hypot(a.x - b.x, a.y - b.y)));
      }
    }
  }
  std::sort(edges.begin(), edges.end());
  double sum = 0.;
  for (size_t c = 0u; c < columns - CALIBRA_SUNLIT_EDGE_DROP; ++c) sum += edges[c];
  out.edges = static_cast<float>(1000. * sum / static_cast<double>(std::max(places, size_t{1u})) * fine_size.height / CALIBRA_SUNLIT_EDGE_ROWS);
  return out;
}

SunlitState StepSunlit(const SunlitState* previous, const SunlitFrame& frame, float frame_seconds, bool cut) {
  const float sun = SmoothStep(CALIBRA_SUNLIT_EDGE_START, CALIBRA_SUNLIT_EDGE_END, frame.edges);
  const float plain = SmoothStep(CALIBRA_SUNLIT_PLAIN_START, CALIBRA_SUNLIT_PLAIN_END, frame.edges);
  const float world = SmoothStep(CALIBRA_SUNLIT_WORLD_START, CALIBRA_SUNLIT_WORLD_END, frame.rest);
  if (previous == nullptr) {
    return {SmoothStep(0.f, CALIBRA_SUNLIT_FADE, sun), world, frame.lit_change, frame.lit_guide, sun, plain, sun, frame.view};
  }
  const float dt = std::clamp(frame_seconds, 0.f, 0.5f);
  const auto rate = [dt](float seconds) { return 1.f - std::exp(-dt / seconds); };
  SunlitState out = *previous;
  double shift = 0.;
  for (size_t i = 0u; i < frame.view.size(); ++i) shift += static_cast<double>(frame.view[i] - out.view[i]);
  shift /= static_cast<double>(std::max(frame.view.size(), size_t{1u}));
  double moved = 0.;
  for (size_t i = 0u; i < frame.view.size(); ++i) {
    moved += SmoothStep(0.2f, 0.5f, std::abs(frame.view[i] - out.view[i] - static_cast<float>(shift)));
  }
  const bool another = moved > CALIBRA_SUNLIT_VIEW_CHANGED * static_cast<double>(frame.view.size());
  if (another) out.view = frame.view;
  const float ease = (cut ? 1.f : rate(CALIBRA_SUNLIT_EASE_SECONDS));
  out.lately += ease * (sun - out.lately);
  const float steady = SmoothStep(CALIBRA_SUNLIT_STEADY_START, CALIBRA_SUNLIT_STEADY_END, out.lately);
  out.memory = std::max(out.memory + rate(CALIBRA_SUNLIT_RISE_SECONDS) * sun * steady * (1.f - out.memory)
                            - (another ? 1.f / CALIBRA_SUNLIT_VIEWS : 0.f), 0.f);
  if (cut) out.memory = std::max(out.memory, sun);
  out.share += ease * (SmoothStep(0.f, CALIBRA_SUNLIT_FADE, out.memory) - out.share);
  out.plain += ease * (plain - out.plain);
  out.world += ease * (world - out.world);
  if (frame.seen) {
    out.lit_change += ease * (frame.lit_change - out.lit_change);
    out.lit_guide += ease * (frame.lit_guide - out.lit_guide);
  }
  return out;
}

float SunlitShadowWeight(const SunlitState& state, float guide, float low_change, float low_guide) {
  return SmoothStep(0.03f, 0.25f, low_change - state.lit_change) * SmoothStep(0.3f, 1.2f, state.lit_guide - low_guide)
         * (1.f - SmoothStep(0.5f, 1.8f, guide - low_guide));
}

ShapedChange ShapeChangeProtected(const ShapeInput& input, const ProtectInput& protect_input,
                                  const ShapeSettings& settings, bool sdr, bool protect_enabled, bool shadow_hold,
                                  bool skip_shadow) {
  if (!protect_enabled || !HasExcessGain(settings)) return ShapeChange(input, settings, sdr);
  const ShapedChange shaped = ShapeChangeUnclamped(input, settings, sdr);

  ShapeSettings ref_settings = settings;
  ref_settings.tone = 1.f;
  ref_settings.detail = 1.f;
  ref_settings.brighten = 1.f;
  ref_settings.darken = 1.f;
  ref_settings.color = 1.f;
  ref_settings.hue = 1.f;
  ref_settings.shadows = 1.f;
  ref_settings.midtones = 1.f;
  ref_settings.highlights = 1.f;
  ref_settings.edit_strength = 1.f;
  const ShapedChange ref = ShapeChange(input, ref_settings, sdr);

  const float u_excess = ShapeExcess(settings);
  const float boost = std::min(1.25f * u_excess, 1.f);

  const float f_a = shaped.stops;
  const float r_a = ref.stops;
  const bool m_a = (f_a * r_a > 0.f) && (std::abs(f_a) > std::abs(r_a));
  const float e0 = (m_a ? (f_a - r_a) : 0.f);
  const float t = (m_a ? std::clamp(e0 / r_a, 0.f, u_excess) : 0.f);
  const float bilat_p = t * protect_input.bilat_a;
  const float e_low = t * input.low;

  const float guide = input.guide;
  const float rel = (skip_shadow ? 0.f : SmoothStep(0.25f, 1.f, std::max(std::min(protect_input.low_guide, protect_input.around) - guide, 0.f)));
  const float edge = (skip_shadow ? 0.f
                                  : std::clamp(3.f * std::max(protect_input.mean_guide - guide, 0.f), 0.f, 1.f)
                                        * (0.25f + 0.75f * protect_input.edge_contrast));
  const float eos = (skip_shadow ? 0.f : std::clamp(std::max(rel, edge), 0.f, 1.f));

  // L6 (e_hf == 0 branch).
  float e = e0;
  if (e > bilat_p && eos > 0.f) {
    const float w_spill = std::clamp(protect_input.edge_contrast * eos * 0.85f, 0.f, 1.f);
    e = e + w_spill * (bilat_p - e);
  }
  const float pos_dz = (0.075f - 0.030f * boost) * (1.f - eos);
  const float neg_dz = 0.095f - 0.035f * boost;
  const float b_over = std::max(e - bilat_p - pos_dz, 0.f);
  const float d_over = std::min(e - bilat_p + neg_dz, 0.f);
  const float base_hw = (0.20f + 0.48f * boost) * (0.35f + 0.65f * protect_input.edge_contrast);
  const float eff_hw = base_hw + eos * (0.98f - base_hw);
  const float dark_hw = (0.12f + 0.33f * boost) * (0.30f + 0.70f * protect_input.edge_contrast);
  e = e - eff_hw * b_over - dark_hw * d_over;

  const float shadow_ref = std::max(std::min(e_low, bilat_p), 0.f);
  const float target_pos = shadow_ref * (1.f - 0.85f * rel);
  if (rel > 0.f && e > target_pos) {
    e = e + rel * (target_pos - e);
  }

  // Clamp excess: reduce only, never reverse sign.
  if (m_a) {
    e = (r_a > 0.f ? std::clamp(e, 0.f, e0) : std::clamp(e, e0, 0.f));
  } else {
    e = 0.f;
  }

  // L4: soft-knee total stops limit (+1.65 / -1.80 stops, knee 0.55), excess only.
  const float total = r_a + e;
  const float limited = SoftKneeLimit(total, (total >= 0.f ? 1.65f : 1.80f));
  const float e_lim = limited - r_a;
  if (m_a) {
    e = (r_a > 0.f ? std::clamp(e_lim, 0.f, e0) : std::clamp(e_lim, e0, 0.f));
  } else {
    e = 0.f;
  }

  // Chroma excess protection.
  const Float2 f_d = shaped.chroma;
  const Float2 r_d = ref.chroma;
  const float dot_fr = f_d.x * r_d.x + f_d.y * r_d.y;
  const float norm_f2 = f_d.x * f_d.x + f_d.y * f_d.y;
  const float norm_r2 = r_d.x * r_d.x + r_d.y * r_d.y;
  const bool m_d = (dot_fr > 0.f) && (norm_f2 > norm_r2);
  const Float2 e_d = (m_d ? Float2{f_d.x - r_d.x, f_d.y - r_d.y} : Float2{});

  // L7: shadow chroma retraction on positive luminance excess.
  float w = 1.f - 0.85f * eos * SmoothStep(0.f, 0.08f, e0);

  // L8: low-saturation chroma excess compression.
  const float sat = EstimateModelSat(sdr, guide, input.basis);
  const float cw = SmoothStep(0.04f, 0.22f, sat);
  const float g_low = 1.f + 0.65f * std::tanh(std::min(u_excess, 10.f));
  const float g = std::min(g_low + ((1.f + u_excess) - g_low) * cw, 2.25f);
  w *= std::clamp((g - 1.f) / std::max(u_excess, 1e-6f), 0.f, 1.f);

  // L9: desaturation floor (do not cross grey axis).
  const float k_norm = std::sqrt(input.basis.x * input.basis.x + input.basis.y * input.basis.y);
  if (k_norm >= 0.02f && m_d) {
    const Float2 u_dir{input.basis.x / k_norm, input.basis.y / k_norm};
    const float r100 = k_norm + u_dir.x * r_d.x + u_dir.y * r_d.y;
    const float e_rad = u_dir.x * (w * e_d.x) + u_dir.y * (w * e_d.y);
    const float floor_r = std::min(r100, 0.25f * k_norm);
    if (r100 + e_rad < floor_r && e_rad < -1e-12f) {
      w *= std::clamp((r100 - floor_r) / (-e_rad), 0.f, 1.f);
    }
  }

  float out_a = (m_a ? std::clamp(r_a + e, -CHANGE_LIMIT, CHANGE_LIMIT) : std::clamp(f_a, -CHANGE_LIMIT, CHANGE_LIMIT));
  if (shadow_hold && !skip_shadow) {
    out_a = ApplyShadowHold(settings.edit_strength, f_a, out_a, guide, protect_input.wide_guide, rel,
                            protect_input.edge_contrast, protect_input.flattened, protect_input.reach);
  }
  const Float2 out_d = (m_d ? Float2{r_d.x + w * e_d.x, r_d.y + w * e_d.y} : f_d);
  if (!std::isfinite(out_a) || !std::isfinite(out_d.x) || !std::isfinite(out_d.y)) return {};
  return {.stops = out_a, .chroma = out_d};
}

nr::Size LevelSize(nr::Size image, uint32_t level) {
  const uint32_t round_up = (1u << level) - 1u;
  return {(image.width + round_up) >> level, (image.height + round_up) >> level};
}

uint32_t LevelOffset(nr::Size image, uint32_t level) {
  uint32_t offset = 0u;
  for (uint32_t below = 1u; below < level; ++below) {
    offset += LevelSize(image, below).width;
  }
  return offset;
}

Atlas MakeAtlas(nr::Size image) {
  uint32_t levels = 1u;
  while (levels < MAX_LEVELS) {
    const nr::Size next = LevelSize(image, levels + 1u);
    if (std::min(next.width, next.height) < MIN_LEVEL_SIDE) break;
    ++levels;
  }
  return {.image = image, .levels = levels, .size = {LevelOffset(image, levels + 1u), LevelSize(image, 1u).height}};
}

Bands MakeBands(float detail_radius, uint32_t height, uint32_t levels) {
  const float sigma = std::max(detail_radius / 100.f * static_cast<float>(height), 0.5f);
  const float top = static_cast<float>(levels);
  const float low_level = std::clamp(std::log2(2.f * sigma), 1.f, top);
  return {
      .low_level = low_level,
      .peak_level = static_cast<uint32_t>(std::clamp(std::ceil(std::log2(sigma)), 1.f, top)),
      .stable_level = static_cast<uint32_t>(std::floor(low_level)),
  };
}

FacesParameters MakeFacesParameters(float lighting_scale, const FacesTuning& tuning, uint32_t height, uint32_t levels) {
  return {.low_level = MakeBands(lighting_scale, height, levels).low_level,
          .mask_level = MakeBands(tuning.softness, height, levels).low_level,
          // Edge falloff reaches the combine's per-pixel weights at level zero; the other bands stop at the first pyramid level.
          .edge_level = std::clamp(std::log2(2.f * std::max(tuning.edge_falloff / 100.f * static_cast<float>(height), 0.5f)), 0.f, static_cast<float>(levels)),
          .dead_zone = tuning.threshold * FACES_PERCENT,
          .full_weight = std::max(tuning.full, tuning.threshold + FACES_MIN_SPAN) * FACES_PERCENT,
          .coverage_gain = tuning.strength,
          .density = std::max(tuning.density, FACES_MIN_DENSITY),
          .speck_radius = std::min(tuning.speck_size, FACES_MAX_SPECK_RADIUS),
          .fill = tuning.fill_skin,
          .fill_level = MakeBands(tuning.fill_radius, height, levels).low_level,
          .fill_tolerance = std::max(tuning.fill_tolerance, FACES_MIN_FILL_TOLERANCE)};
}

float StabilizeRate(float frame_seconds, float stabilize_ms) {
  const float seconds = std::clamp(frame_seconds, 0.001f, 0.1f);
  return 1.f - std::exp(-seconds / (stabilize_ms / 1000.f));
}

Float4 LowPass(const std::vector<Float4>& atlas_texels, const Atlas& atlas, float level, uint32_t x, uint32_t y, bool tent) {
  const float clamped = std::clamp(level, 1.f, static_cast<float>(atlas.levels));
  const auto first = static_cast<uint32_t>(std::floor(clamped));
  const uint32_t second = std::min(first + 1u, atlas.levels);
  return Lerp(LevelSample(atlas_texels, atlas, first, x, y, tent), LevelSample(atlas_texels, atlas, second, x, y, tent),
              clamped - static_cast<float>(first));
}

float PeakAround(const std::vector<float>& peaks, const Atlas& atlas, uint32_t level, uint32_t x, uint32_t y) {
  const nr::Size size = LevelSize(atlas.image, level);
  const uint32_t offset = LevelOffset(atlas.image, level);
  const float scale = static_cast<float>(1u << level);
  const auto first_x = static_cast<uint32_t>(std::clamp(
      static_cast<int32_t>(std::floor((static_cast<float>(x) + 0.5f) / scale - 0.5f)), 0, static_cast<int32_t>(size.width) - 1));
  const auto first_y = static_cast<uint32_t>(std::clamp(
      static_cast<int32_t>(std::floor((static_cast<float>(y) + 0.5f) / scale - 0.5f)), 0, static_cast<int32_t>(size.height) - 1));
  const uint32_t last_x = std::min(first_x + 1u, size.width - 1u);
  const uint32_t last_y = std::min(first_y + 1u, size.height - 1u);
  const auto at = [&](uint32_t px, uint32_t py) { return peaks[size_t{py} * atlas.size.width + offset + px]; };
  return std::max({at(first_x, first_y), at(last_x, first_y), at(first_x, last_y), at(last_x, last_y)});
}

}  // namespace calibra::look
