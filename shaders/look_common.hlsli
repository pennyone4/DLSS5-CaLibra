#ifndef CALIBRA_LOOK_COMMON_HLSLI
#define CALIBRA_LOOK_COMMON_HLSLI

#include "change_common.hlsli"

static const float TONE_EPSILON = 1.f / 65536.f;               // ℓ_O = log2(Y(O)⁺ + 2^-16)
static const float MAX_MODEL_LUMINANCE = 1.f - 1.f / 4096.f;  // Neutwo's inverse diverges at 1

// ℓ_O in scene stops against diffuse white, from the change field's guide ℓ_M.
float ToneKey(bool sdr, float guide) {
  const float model = max(exp2(guide) - (sdr ? SDR_EPSILON : HDR_EPSILON), 0.f);
  if (sdr) return log2(model + TONE_EPSILON);
  const float bounded = min(model, MAX_MODEL_LUMINANCE);
  return log2(bounded / sqrt(1.f - bounded * bounded) + TONE_EPSILON);
}

float3 WeighTone(float key) {  // (shadows, midtones, highlights): they sum to 1
  const float shadows = 1.f - smoothstep(-4.5f, -2.5f, key);
  const float highlights = smoothstep(-1.f, 1.f, key);
  return float3(shadows, 1.f - shadows - highlights, highlights);
}

void SplitChroma(float2 delta, float2 basis, out float2 radial, out float2 tangential) {
  const float magnitude = sqrt(dot(basis, basis));
  const float weight = smoothstep(0.01f, 0.02f, magnitude);
  const float2 direction = (magnitude > 0.f ? basis / magnitude : float2(0.f, 0.f));
  radial = weight * dot(delta, direction) * direction + (1.f - weight) * delta;
  tangential = delta - radial;
}

float SoftLimit(float value, float limit) {
  if (limit <= 0.f) return value;
  const float ratio = value / limit;
  return value / sqrt(1.f + ratio * ratio);
}

float2 LimitChroma(float2 delta, float limit) {
  if (limit <= 0.f) return delta;
  const float ratio = sqrt(dot(delta, delta)) / limit;
  return delta / sqrt(1.f + ratio * ratio);
}

struct ShapeSettings {
  float tone;
  float detail;
  float halo;
  float brighten;
  float darken;
  float color;
  float hue;
  float shadows;
  float midtones;
  float highlights;
  float edit_strength;
  float max_brighten;
  float max_darken;
  float max_color;
};

struct ShapeInput {
  float low;           // ã_low
  float high;          // ã_high
  float2 chroma_low;   // δ̃_low
  float2 chroma_high;  // δ̃_high
  float reference;     // a_ref
  float peak;          // P_max
  float guide;         // ℓ_M
  float2 basis;        // κ_M
};

float3 ShapeChangeUnclamped(ShapeInput shape_input, ShapeSettings settings, bool sdr) {
  const float banded = settings.tone * shape_input.low + settings.detail * shape_input.high;
  const float2 chroma = shape_input.chroma_low + shape_input.chroma_high;
  const float halo_weight = smoothstep(1.f, 3.f, shape_input.peak - shape_input.guide);
  const float dehaloed = banded - settings.halo * halo_weight * min(banded - shape_input.reference, 0.f);
  const float split = settings.brighten * max(dehaloed, 0.f) + settings.darken * min(dehaloed, 0.f);
  float2 radial;
  float2 tangential;
  SplitChroma(chroma, shape_input.basis, radial, tangential);
  const float2 recoloured = settings.color * radial + settings.hue * tangential;
  const float3 tone = WeighTone(ToneKey(sdr, shape_input.guide));
  const float weight = settings.shadows * tone.x + settings.midtones * tone.y + settings.highlights * tone.z;
  const float strength = settings.edit_strength * weight;
  const float stops = strength * split;
  const float limited = SoftLimit(stops, (stops > 0.f ? settings.max_brighten : settings.max_darken));
  const float2 chroma_out = LimitChroma(strength * recoloured, settings.max_color);
  if (!isfinite(limited) || !all(isfinite(chroma_out))) return float3(0.f, 0.f, 0.f);
  return float3(limited, chroma_out);
}

// Shape bands, suppress halos, scale sign/chroma and tonal weights, then apply limits. Compose applies the mask.
// Non-finite results: no change.
float3 ShapeChange(ShapeInput shape_input, ShapeSettings settings, bool sdr) {
  const float3 raw = ShapeChangeUnclamped(shape_input, settings, sdr);
  return float3(clamp(raw.x, -CHANGE_LIMIT, CHANGE_LIMIT), raw.yz);
}

bool HasExcessGain(ShapeSettings settings) {
  return settings.tone > 1.f || settings.detail > 1.f || settings.brighten > 1.f || settings.darken > 1.f
         || settings.color > 1.f || settings.hue > 1.f || settings.shadows > 1.f || settings.midtones > 1.f
         || settings.highlights > 1.f || settings.edit_strength > 1.f;
}

float ShapeExcess(ShapeSettings settings) {
  const float max_part = max(max(max(settings.tone, settings.detail), max(settings.brighten, settings.darken)),
                             max(settings.color, settings.hue));
  const float max_band = max(max(settings.shadows, settings.midtones), settings.highlights);
  const float max_any = max(max(max_part, max_band), settings.edit_strength);
  return max(max_any, settings.edit_strength * max_part * max_band) - 1.f;
}

float SoftKneeLimit(float value, float limit) {
  const float abs_v = abs(value);
  const float knee = limit * 0.55f;
  if (abs_v <= knee) return value;
  const float headroom = max(limit - knee, 1e-4f);
  const float compressed = knee + headroom * tanh(clamp((abs_v - knee) / headroom, 0.f, 10.f));
  return (value >= 0.f ? compressed : -compressed);
}

// Reconstructs model-input sRGB saturation (max - min) from ℓ_M and κ_M.
float EstimateModelSat(bool sdr, float guide, float2 basis) {
  const float lum = max(exp2(guide) - (sdr ? SDR_EPSILON : HDR_EPSILON), 0.f);
  if (lum <= 0.f) return 0.f;
  const float3 unit_rgb = OkLabToLinear(float3(1.f, basis.x, basis.y));
  const float unit_lum = Luminance(unit_rgb);
  if (!isfinite(unit_lum) || unit_lum <= 0.f) return 0.f;
  const float3 srgb = SrgbEncode(saturate(unit_rgb * (lum / unit_lum)));
  return max(srgb.x, max(srgb.y, srgb.z)) - min(srgb.x, min(srgb.y, srgb.z));
}

#if !defined(CALIBRA_SHAPE_NO_SHADOW)
float4 TentTaps(float u) {
  return float4(0.25f * (1.f - u), 0.5f - 0.25f * u, 0.25f + 0.25f * u, 0.25f * u);
}

float SurroundGuide(float low_guide, float4 r0, float4 r1, float4 r2, float4 r3, float2 u) {
  const float4 wy = TentTaps(u.y);
  const float4 columns = wy.x * r0 + wy.y * r1 + wy.z * r2 + wy.w * r3;
  const float4 middle = lerp(float4(r0.y, r1.y, r2.y, r3.y), float4(r0.z, r1.z, r2.z, r3.z), u.x);
  const float left = lerp(columns.x, columns.y, u.x);
  const float right = lerp(columns.z, columns.w, u.x);
  const float across = min(left, right);
  const float along = min(lerp(middle.x, middle.y, u.y), lerp(middle.z, middle.w, u.y));
  const float clean = across + max(along - across, 0.f) * (1.f - smoothstep(0.5f, 1.2f, abs(left - right)));
  // The outer min changes no value: it keeps the compiler from folding this sum into the caller's `around - guide`, which would
  // round differently in each variant. `precise` would do it too, but it spreads back over the whole low pass and costs time.
  return min(low_guide + 0.85f * min(clean - low_guide, 0.f), low_guide);
}
#endif

struct ProtectInput {
  float bilat_a;        // Q.x: 5x5 guide-bilateral C.x
  float mean_guide;     // Q.y: 5x5 mean ℓ_M
  float edge_contrast;  // Q.z: clamped 4.5 * var(ℓ_M)
  float low_guide;      // low.w: λ-level Gaussian low-pass of ℓ_M
  float wide_guide;     // top-level Gaussian low-pass of ℓ_M (bilinear, no tent)
#if !defined(CALIBRA_SHAPE_NO_SHADOW)
  float around;
#endif
#if (defined(__spirv__) || defined(CALIBRA_SHAPE_HOLD)) && !defined(CALIBRA_SHAPE_NO_SHADOW)
  float flattened;      // FlatShadowWeight: how much a wide shadow is lifted more than the ground around it
  float reach;
#endif
};

#if (defined(__spirv__) || defined(CALIBRA_SHAPE_HOLD)) && !defined(CALIBRA_SHAPE_NO_SHADOW)
#if defined(__spirv__)
#define CALIBRA_FLAT_PARAM , bool full
#define CALIBRA_FLAT_PICK(light, wide) (full ? (wide) : (light))
#elif defined(CALIBRA_SHAPE_FULL)
#define CALIBRA_FLAT_PARAM
#define CALIBRA_FLAT_PICK(light, wide) (wide)
#else
#define CALIBRA_FLAT_PARAM
#define CALIBRA_FLAT_PICK(light, wide) (light)
#endif

void AddFlatRow(float4 tent, float4 change, float4 guide, float low_guide, inout float cover, inout float sum,
                inout float rise) {
  const float4 w = tent * smoothstep(0.3f, 1.2f, guide - low_guide);
  cover += dot(w, float4(1.f, 1.f, 1.f, 1.f));
  sum += dot(w, change);
  rise += dot(w, guide - low_guide);
}

float FlatShadowWeight(float cover, float sum, float rise, float guide, float4 low CALIBRA_FLAT_PARAM) {
  const float inverse = 1.f / max(cover, 1e-6f);
  const float lift = low.x - sum * inverse;
  return smoothstep(0.f, 0.05f, cover) * smoothstep(0.03f, CALIBRA_FLAT_PICK(0.15f, 0.25f), lift)
         * (1.f - smoothstep(CALIBRA_FLAT_PICK(0.3f, 0.5f), CALIBRA_FLAT_PICK(1.f, 1.8f), guide - low.w))
         * CALIBRA_FLAT_PICK(1.f, smoothstep(0.9f, 1.15f, rise * inverse));
}

#if defined(CALIBRA_SHAPE_FULL)
float SunlitShadowWeight(float2 lit, float guide, float4 low) {
  return smoothstep(0.03f, 0.25f, low.x - lit.x) * smoothstep(0.3f, 1.2f, lit.y - low.w) * (1.f - smoothstep(0.5f, 1.8f, guide - low.w));
}

struct FlatColumns {
  float4 cover;
  float4 sum;
  float4 rise;
  float below;
  float beside;
};

void AddFlatColumns(float4 tent, float below, float beside, float4 change, float4 guide, float low_guide, inout FlatColumns columns) {
  const float4 w = tent * smoothstep(0.3f, 1.2f, guide - low_guide);
  columns.cover += w;
  columns.sum += w * change;
  columns.rise += w * (guide - low_guide);
  columns.below += below * dot(w, float4(1.f, 1.f, 1.f, 1.f));
  columns.beside += beside * dot(w, guide - low_guide);
}

// FlatShadowWeight's ramps for the columns `keep` picks; `need` is how much brighter they must be on average.
float FlatColumnsWeight(FlatColumns columns, float4 keep, float low_change, float2 need) {
  const float cover = dot(columns.cover, keep);
  const float inverse = 1.f / max(cover, 1e-6f);
  return smoothstep(0.f, 0.05f, cover) * smoothstep(0.03f, 0.25f, low_change - dot(columns.sum, keep) * inverse)
         * smoothstep(need.x, need.y, dot(columns.rise, keep) * inverse);
}

float PointShadowWeight(FlatColumns columns, float world, float plain, float guide, float4 low) {
  const float all_columns = FlatColumnsWeight(columns, float4(1.f, 1.f, 1.f, 1.f), low.x, float2(0.9f, 1.15f)) * (1.f - smoothstep(0.5f, 1.8f, guide - low.w));
  [branch] if (all_columns <= 0.f) return 0.f;
  [branch] if (plain >= 1.f) return all_columns;
  float feet = 0.f;
  [branch] if (world > 0.f) {  // without it the line below is the strict one anyway
    const float4 rise = columns.rise;
    const float inverse = 1.f / max(rise.x + rise.y + rise.z + rise.w, 1e-6f);
    feet = smoothstep(0.55f, 0.95f, max(rise.x + rise.y, max(rise.y + rise.z, rise.z + rise.w)) * inverse) * smoothstep(0.3f, 0.6f, columns.beside * inverse);
  }
  const float tall = smoothstep(0.05f, 0.2f, columns.below / max(dot(columns.cover, float4(1.f, 1.f, 1.f, 1.f)), 1e-6f));
  const float figure = max(max(tall, feet), 1.f - world) * (1.f - plain);
  [branch] if (figure <= 0.f) return all_columns;
  const float2 need = lerp(float2(1.05f, 1.45f), lerp(float2(0.3f, 0.9f), float2(0.6f, 1.2f), feet), world);
  const float without = min(FlatColumnsWeight(columns, float4(0.f, 0.f, 1.f, 1.f), low.x, need),
                            min(FlatColumnsWeight(columns, float4(1.f, 0.f, 0.f, 1.f), low.x, need),
                                FlatColumnsWeight(columns, float4(1.f, 1.f, 0.f, 0.f), low.x, need)));
  return min(lerp(all_columns, without * (1.f - smoothstep(0.5f, 1.8f, guide - low.w)), figure), all_columns);
}
#endif

float ApplyShadowHold(float edit_strength, float f_a, float out_a, float guide, float wide_guide, float rel, float ec = 0.f,
                      float flattened = 0.f, float reach = 1.f) {
  const float b = saturate(1.25f * (edit_strength - 1.f));
  if (b <= 0.f) return out_a;
  const float goal = 0.5f * f_a / edit_strength;
  if (out_a < 0.f) {
    const float w = smoothstep(0.f, 1.2f, guide - wide_guide);
    return out_a + b * w * max(goal - out_a, 0.f);
  }
  if (out_a > 0.f) {
    const float m = 1.f + 0.5f * ec * (1.f - smoothstep(1.f, 2.f, wide_guide - guide));
    const float held = out_a + b * rel * min(m * goal - out_a, 0.f);
    return held + b * flattened * min(reach * f_a / edit_strength - held, 0.f);
  }
  return out_a;
}
#endif

// Five-layer (L4, L6, L7, L8, L9) protection for the portion of ShapeChange exceeding the 100% reference.
// When protect_enabled is false or no gain exceeds 1, returns ShapeChange bit-for-bit.
float3 ShapeChangeProtected(ShapeInput shape_input, ProtectInput protect_input, ShapeSettings settings, bool sdr, bool protect_enabled,
                            bool shadow_hold = false) {
  if (!protect_enabled || !HasExcessGain(settings)) return ShapeChange(shape_input, settings, sdr);
  const float3 shaped = ShapeChangeUnclamped(shape_input, settings, sdr);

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
  const float3 ref = ShapeChange(shape_input, ref_settings, sdr);

  const float u_excess = ShapeExcess(settings);
  const float boost = min(1.25f * u_excess, 1.f);

  const float f_a = shaped.x;
  const float r_a = ref.x;
  const bool m_a = (f_a * r_a > 0.f) && (abs(f_a) > abs(r_a));
  const float e0 = (m_a ? (f_a - r_a) : 0.f);
  const float t = (m_a ? clamp(e0 / r_a, 0.f, u_excess) : 0.f);
  const float bilat_p = t * protect_input.bilat_a;
  const float e_low = t * shape_input.low;

  const float guide = shape_input.guide;
#if defined(CALIBRA_SHAPE_NO_SHADOW)
  const float rel = 0.f;
  const float eos = 0.f;
#else
  const float rel = smoothstep(0.25f, 1.f, max(protect_input.around - guide, 0.f));
  const float edge = saturate(3.f * max(protect_input.mean_guide - guide, 0.f)) * (0.25f + 0.75f * protect_input.edge_contrast);
  const float eos = saturate(max(rel, edge));
#endif

  // L6 (e_hf == 0 branch): dark-edge spill suppression, bilateral overshoot clamp, relative-shadow pull-back.
  float e = e0;
  if (e > bilat_p && eos > 0.f) {
    const float w_spill = saturate(protect_input.edge_contrast * eos * 0.85f);
    e = e + w_spill * (bilat_p - e);
  }
  const float pos_dz = (0.075f - 0.030f * boost) * (1.f - eos);
  const float neg_dz = 0.095f - 0.035f * boost;
  const float b_over = max(e - bilat_p - pos_dz, 0.f);
  const float d_over = min(e - bilat_p + neg_dz, 0.f);
  const float base_hw = (0.20f + 0.48f * boost) * (0.35f + 0.65f * protect_input.edge_contrast);
  const float eff_hw = base_hw + eos * (0.98f - base_hw);
  const float dark_hw = (0.12f + 0.33f * boost) * (0.30f + 0.70f * protect_input.edge_contrast);
  e = e - eff_hw * b_over - dark_hw * d_over;

  const float shadow_ref = max(min(e_low, bilat_p), 0.f);
  const float target_pos = shadow_ref * (1.f - 0.85f * rel);
  if (rel > 0.f && e > target_pos) {
    e = e + rel * (target_pos - e);
  }

  // Clamp excess: reduce only, never reverse sign.
  if (m_a) {
    e = (r_a > 0.f ? clamp(e, 0.f, e0) : clamp(e, e0, 0.f));
  } else {
    e = 0.f;
  }

  // L4: soft-knee total stops limit (+1.65 / -1.80 stops, knee 0.55), excess only.
  const float total = r_a + e;
  const float limited = SoftKneeLimit(total, (total >= 0.f ? 1.65f : 1.80f));
  const float e_lim = limited - r_a;
  if (m_a) {
    e = (r_a > 0.f ? clamp(e_lim, 0.f, e0) : clamp(e_lim, e0, 0.f));
  } else {
    e = 0.f;
  }

  // Chroma excess protection: scalar w in [0, 1], never turns direction.
  const float2 f_d = shaped.yz;
  const float2 r_d = ref.yz;
  const bool m_d = (dot(f_d, r_d) > 0.f) && (dot(f_d, f_d) > dot(r_d, r_d));
  const float2 e_d = (m_d ? (f_d - r_d) : float2(0.f, 0.f));

  // L7: shadow chroma retraction on positive luminance excess.
  float w = 1.f - 0.85f * eos * smoothstep(0.f, 0.08f, e0);

  // L8: low-saturation chroma excess compression.
  const float sat = EstimateModelSat(sdr, guide, shape_input.basis);
  const float cw = smoothstep(0.04f, 0.22f, sat);
  const float g_low = 1.f + 0.65f * tanh(min(u_excess, 10.f));
  const float g = min(lerp(g_low, 1.f + u_excess, cw), 2.25f);
  w *= saturate((g - 1.f) / max(u_excess, 1e-6f));

  // L9: desaturation floor (do not cross grey axis).
  const float k_norm = length(shape_input.basis);
  if (k_norm >= 0.02f && m_d) {
    const float2 u_dir = shape_input.basis / k_norm;
    const float r100 = k_norm + dot(u_dir, r_d);
    const float e_rad = dot(u_dir, w * e_d);
    const float floor_r = min(r100, 0.25f * k_norm);
    if (r100 + e_rad < floor_r && e_rad < -1e-12f) {
      w *= saturate((r100 - floor_r) / (-e_rad));
    }
  }

  float out_a = (m_a ? clamp(r_a + e, -CHANGE_LIMIT, CHANGE_LIMIT) : clamp(f_a, -CHANGE_LIMIT, CHANGE_LIMIT));
#if (defined(__spirv__) || defined(CALIBRA_SHAPE_HOLD)) && !defined(CALIBRA_SHAPE_NO_SHADOW)
  if (shadow_hold) {
    out_a = ApplyShadowHold(settings.edit_strength, f_a, out_a, guide, protect_input.wide_guide, rel,
                            protect_input.edge_contrast, protect_input.flattened, protect_input.reach);
  }
#endif
  const float2 out_d = (m_d ? (r_d + w * e_d) : f_d);
  if (!isfinite(out_a) || !all(isfinite(out_d))) return float3(0.f, 0.f, 0.f);
  return float3(out_a, out_d);
}

// The pyramid's [1 3 3 1]/8 kernel at stride 2 (look_pyramid_cs.hlsl, faces_cs.hlsl).
static const float PYRAMID_KERNEL[4] = {0.125f, 0.375f, 0.375f, 0.125f};

// The pyramid atlas (look::MakeAtlas): level k is ceil(image / 2^k), at x = the widths of levels 1..k-1.
uint2 LevelSize(uint2 image, uint level) {
  return (image + (1u << level) - 1u) >> level;
}

uint LevelOffset(uint2 image, uint level) {
  uint offset = 0u;
  for (uint below = 1u; below < level; ++below) {
    offset += LevelSize(image, below).x;
  }
  return offset;
}

uint2 SunlitTexel(uint2 image) {
  return uint2(LevelOffset(image, 2u), LevelSize(image, 1u).y - 1u);
}

uint2 SunlitKeyTexel(uint2 image) {
  return uint2(LevelOffset(image, 2u), LevelSize(image, 2u).y + 1u);
}

// Work pixel `pixel`'s centre in level `level`'s texels.
float2 LevelPosition(uint2 pixel, uint level) {
  return (float2(pixel) + 0.5f) / float(1u << level) - 0.5f;
}

// A bilinear sample of the `size` region at `base` of `atlas`, clamped to that region.
float4 RegionBilinear(Texture2D<float4> atlas, int2 base, int2 size, float2 position) {
  const float2 clamped = clamp(position, float2(0.f, 0.f), float2(size - 1));
  const int2 first = int2(floor(clamped));
  const int2 last = min(first + 1, size - 1);
  const float2 fraction = clamped - float2(first);
  const float4 top = lerp(atlas.Load(int3(base + first, 0)), atlas.Load(int3(base + int2(last.x, first.y), 0)), fraction.x);
  const float4 bottom = lerp(atlas.Load(int3(base + int2(first.x, last.y), 0)), atlas.Load(int3(base + last, 0)), fraction.x);
  return lerp(top, bottom, fraction.y);
}

// One level's sample at a work pixel: bilinear, or with `tent` a 3x3 tent of bilinear taps from level 3 up.
float4 LevelSample(Texture2D<float4> atlas, uint2 image, uint level, uint2 pixel, bool tent) {
  const int2 base = int2(LevelOffset(image, level), 0);
  const int2 size = int2(LevelSize(image, level));
  const float2 position = LevelPosition(pixel, level);
  if (!tent || level < 3u) return RegionBilinear(atlas, base, size, position);
  float4 sum = float4(0.f, 0.f, 0.f, 0.f);
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const float weight = (x == 0 ? 0.5f : 0.25f) * (y == 0 ? 0.5f : 0.25f);
      sum += weight * RegionBilinear(atlas, base, size, position + float2(x, y));
    }
  }
  return sum;
}

// Low pass: trilinear between floor(level) and the next level, clamped to [1, levels].
float4 LowPass(Texture2D<float4> atlas, uint2 image, uint levels, float level, uint2 pixel, bool tent) {
  const float clamped = clamp(level, 1.f, float(levels));
  const uint first = uint(floor(clamped));
  const uint second = min(first + 1u, levels);
  return lerp(LevelSample(atlas, image, first, pixel, tent), LevelSample(atlas, image, second, pixel, tent),
              clamped - float(first));
}

// Separable 4x4 equivalent of LevelSample(..., true) for level >= 3 (16 loads vs 36).
// Algebraically identical to 0.25*B(p-1) + 0.5*B(p) + 0.25*B(p+1) for all positions including boundary clamps.
float4 LevelSampleFastTent(Texture2D<float4> atlas, uint2 image, uint level, uint2 pixel) {
  const int2 base = int2(LevelOffset(image, level), 0);
  const int2 size = int2(LevelSize(image, level));
  const float2 position = LevelPosition(pixel, level);
  if (level < 3u) return RegionBilinear(atlas, base, size, position);
  const int2 k = int2(floor(position));
  const float2 u = position - float2(k);
  const float wx0 = 0.25f * (1.f - u.x);
  const float wx1 = 0.5f - 0.25f * u.x;
  const float wx2 = 0.25f + 0.25f * u.x;
  const float wx3 = 0.25f * u.x;
  const float wy[4] = {0.25f * (1.f - u.y), 0.5f - 0.25f * u.y, 0.25f + 0.25f * u.y, 0.25f * u.y};
  const int x0 = base.x + clamp(k.x - 1, 0, size.x - 1);
  const int x1 = base.x + clamp(k.x, 0, size.x - 1);
  const int x2 = base.x + clamp(k.x + 1, 0, size.x - 1);
  const int x3 = base.x + clamp(k.x + 2, 0, size.x - 1);
  float4 sum = float4(0.f, 0.f, 0.f, 0.f);
  [unroll] for (int j = 0; j < 4; ++j) {
    const int ty = base.y + clamp(k.y + j - 1, 0, size.y - 1);
    const float4 row = wx0 * atlas.Load(int3(x0, ty, 0))
                     + wx1 * atlas.Load(int3(x1, ty, 0))
                     + wx2 * atlas.Load(int3(x2, ty, 0))
                     + wx3 * atlas.Load(int3(x3, ty, 0));
    sum += wy[j] * row;
  }
  return sum;
}

float4 LowPassFastTent(Texture2D<float4> atlas, uint2 image, uint levels, float level, uint2 pixel) {
  const float clamped = clamp(level, 1.f, float(levels));
  const uint first = uint(floor(clamped));
  const uint second = min(first + 1u, levels);
  return lerp(LevelSampleFastTent(atlas, image, first, pixel), LevelSampleFastTent(atlas, image, second, pixel),
              clamped - float(first));
}

// The halo's P_max: the largest of the 2x2 texels of `level` around the work pixel.
float PeakAround(Texture2D<float> peaks, uint2 image, uint level, uint2 pixel) {
  const int2 base = int2(LevelOffset(image, level), 0);
  const int2 size = int2(LevelSize(image, level));
  const int2 first = clamp(int2(floor(LevelPosition(pixel, level))), int2(0, 0), size - 1);
  const int2 last = min(first + 1, size - 1);
  return max(max(peaks.Load(int3(base + first, 0)), peaks.Load(int3(base + int2(last.x, first.y), 0))),
             max(peaks.Load(int3(base + int2(first.x, last.y), 0)), peaks.Load(int3(base + last, 0))));
}

#endif  // CALIBRA_LOOK_COMMON_HLSLI
