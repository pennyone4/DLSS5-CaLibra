#include "../src/color/shader_values.h"
#include "look_common.hlsli"
#include "vk_common.hlsli"

// The change field C rewritten in place with the shaped change (a*, δ*), keeping ℓ_M in w
// for the edge-aware upsample.
cbuffer ShapeConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint levels;
  uint flags;           // SHAPE_FLAG_*
  float low_level;      // λ
  uint peak_level;      // the halo's max-pyramid level
  float tone;           // look::ShapeSettings, in its order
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

#ifndef CALIBRA_SHAPE_VARIANT
#define CALIBRA_SHAPE_VARIANT 0
#endif

static const uint SHAPE_FLAG_SDR = CALIBRA_SHAPE_FLAG_SDR;
static const uint SHAPE_FLAG_STABILIZED = CALIBRA_SHAPE_FLAG_STABILIZED;  // t2 holds this frame's stabilised levels
static const uint SHAPE_FLAG_DETAIL = CALIBRA_SHAPE_FLAG_DETAIL;      // t4 holds this frame's stabilised fine band
static const uint SHAPE_FLAG_PROTECT = CALIBRA_SHAPE_FLAG_PROTECT;    // u1 holds this frame's precomputed Q
#if (defined(__spirv__) || defined(CALIBRA_SHAPE_HOLD)) && !defined(CALIBRA_SHAPE_NO_SHADOW)
static const uint SHAPE_FLAG_SHADOW_HOLD = CALIBRA_SHAPE_FLAG_SHADOW_HOLD;
static const uint SHAPE_FLAG_SHADOW_FULL = CALIBRA_SHAPE_FLAG_SHADOW_FULL;
#endif
#if CALIBRA_SHAPE_VARIANT != 0
static const uint SHAPE_FLAG_FAST_TENT = CALIBRA_SHAPE_FLAG_FAST_TENT;  // separable 4x4 tent low-pass (non-static D3D12)
static const uint SHAPE_FLAG_PROTECT_FUSED = CALIBRA_SHAPE_FLAG_PROTECT_FUSED;  // fuse 5x5 Q from t4 (C) and write shaped C to u1
#endif

Texture2D<float4> gauss_atlas : register(t0);
Texture2D<float> peak_atlas : register(t1);
Texture2D<float4> history_atlas : register(t2);
Texture2D<float2> basis_texture : register(t3);
Texture2D<float4> detail_texture : register(t4);
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> change_texture : register(u0);
#if defined(__spirv__)
[[vk::binding(18, 0)]]
#endif
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> protect_texture : register(u1);

#if CALIBRA_SHAPE_VARIANT == 2
static const uint PROTECT_TILE_DIM = 20u;  // 16x16 group + 2-pixel apron on each side
groupshared float s_prot_x[PROTECT_TILE_DIM][PROTECT_TILE_DIM + 1u];  // C.x (odd stride avoids 2-way bank conflicts)
groupshared float s_prot_w[PROTECT_TILE_DIM][PROTECT_TILE_DIM + 1u];  // C.w
#endif
#if CALIBRA_SHAPE_VARIANT != 0
groupshared float4 s_low0[5][5];   // cooperative 5x5 tile for fast-tent level `first` (level >= 4 at 16x16)
groupshared float4 s_low1[5][5];   // cooperative 5x5 tile for fast-tent level `second` (level >= 4 at 16x16)
groupshared float4 s_h0[5][16];    // horizontally filtered rows for level `first`
groupshared float4 s_h1[5][16];    // horizontally filtered rows for level `second`
#endif
#if CALIBRA_SHAPE_VARIANT == 1
groupshared float s_ref1[3][3];   // cooperative 3x3 tile for halo reference second level (level >= 4)
groupshared float s_peak[3][3];   // cooperative 3x3 tile for halo PeakAround (peak_level >= 4)
#endif

#if !defined(CALIBRA_SHAPE_NO_SHADOW)
// SurroundGuide's footprint read directly: Vulkan, the legacy variant, and levels too fine for the shared tile.
float SurroundLoads(uint2 image, uint level, uint2 pixel, float low_guide) {
  const int2 base = int2(LevelOffset(image, level), 0);
  const int2 size = int2(LevelSize(image, level));
  const float2 position = LevelPosition(pixel, level);
  const int2 first = int2(floor(position)) - 1;
  float4 rows[4];
  [unroll] for (int j = 0; j < 4; ++j) {
    [unroll] for (int i = 0; i < 4; ++i) {
      rows[j][i] = gauss_atlas.Load(int3(base + clamp(first + int2(i, j), int2(0, 0), size - 1), 0)).w;
    }
  }
  return SurroundGuide(low_guide, rows[0], rows[1], rows[2], rows[3], position - floor(position));
}
#endif

#if CALIBRA_SHAPE_VARIANT == 2 && defined(CALIBRA_SHAPE_HOLD) && !defined(CALIBRA_SHAPE_NO_SHADOW)
// From level 5 up a texel spans at least 32 pixels, so one 16x16 group shares one footprint, loaded once.
#if defined(CALIBRA_SHAPE_FULL)
groupshared float4 s_scene;       // look_sunlit_cs: (share, world, change, guide)
groupshared float s_plain;        // look_sunlit_cs
#endif
groupshared float2 s_flat[4][4];  // (change, guide) of the footprint
groupshared float s_wide[2][2];   // the top level's guide around the group

#if !defined(CALIBRA_SHAPE_FULL)
float FlattenedShadow(uint2 pixel, uint level, bool shared_flat, float guide, float4 low) {
  const float2 position = LevelPosition(pixel, level);
  const float2 u = position - floor(position);
  const float4 wx = TentTaps(u.x);
  const float4 wy = TentTaps(u.y);
  float cover = 0.f;
  float sum = 0.f;
  float rise = 0.f;
  [branch] if (shared_flat) {
    [unroll] for (uint j = 0u; j < 4u; ++j) {
      AddFlatRow(wy[j] * wx, float4(s_flat[j][0].x, s_flat[j][1].x, s_flat[j][2].x, s_flat[j][3].x),
                 float4(s_flat[j][0].y, s_flat[j][1].y, s_flat[j][2].y, s_flat[j][3].y), low.w, cover, sum, rise);
    }
  }
  return FlatShadowWeight(cover, sum, rise, guide, low);
}
#else
float FlattenedShadow(uint2 pixel, uint level, float guide, float4 low) {
  float weight = 0.f;
  // PointShadowWeight is 0 unless some cell around changes by less and is brighter by as much as its ramps ask, which most pixels fail.
  float4 least = 1e6f;
  float4 most = -1e6f;
  [unroll] for (uint row = 0u; row < 4u; ++row) {
    least = min(least, float4(s_flat[row][0].x, s_flat[row][1].x, s_flat[row][2].x, s_flat[row][3].x));
    most = max(most, float4(s_flat[row][0].y, s_flat[row][1].y, s_flat[row][2].y, s_flat[row][3].y));
  }
  const bool may = (low.x - min(min(least.x, least.y), min(least.z, least.w)) > 0.03f && max(max(most.x, most.y), max(most.z, most.w)) - low.w > 0.9f);
  [branch] if (s_scene.x < 1.f && may) {
    const float2 position = LevelPosition(pixel, level);
    const float2 u = position - floor(position);
    const float4 wx = TentTaps(u.x);
    const float4 wy = TentTaps(u.y);
    const float4 below = float4(0.f, 0.f, 1.f - u.y, 1.f);
    const float4 beside = float4(0.f, 1.f - u.y, 1.f, 1.f);
    FlatColumns columns = (FlatColumns)0;
    [unroll] for (uint j = 0u; j < 4u; ++j) {
      AddFlatColumns(wy[j] * wx, below[j], beside[j], float4(s_flat[j][0].x, s_flat[j][1].x, s_flat[j][2].x, s_flat[j][3].x),
                     float4(s_flat[j][0].y, s_flat[j][1].y, s_flat[j][2].y, s_flat[j][3].y), low.w, columns);
    }
    weight = PointShadowWeight(columns, s_scene.y, s_plain, guide, low);
  }
  [branch] if (s_scene.x > 0.f) weight = lerp(weight, SunlitShadowWeight(s_scene.zw, guide, low), s_scene.x);
  return weight;
}
#endif
#endif

#if CALIBRA_SHAPE_VARIANT == 0 && defined(__spirv__) && !defined(CALIBRA_SHAPE_NO_SHADOW)
// Vulkan's per-pixel twin of the shared footprint: the same sixteen texels, read directly. `full`: the group has a style B pass.
float FlattenedShadow(uint2 image, uint2 pixel, bool full, float guide, float4 low) {
  if (levels < 6u) return 0.f;
  const uint level = levels;
  const int2 base = int2(LevelOffset(image, level), 0);
  const int2 size = int2(LevelSize(image, level));
  const float2 position = LevelPosition(pixel, level);
  const int2 first = int2(floor(position)) - 1;
  const float2 u = position - floor(position);
  const float4 wx = TentTaps(u.x);
  const float4 wy = TentTaps(u.y);
  float cover = 0.f;
  float sum = 0.f;
  float rise = 0.f;
  [unroll] for (int j = 0; j < 4; ++j) {
    float4 change;
    float4 guides;
    [unroll] for (int i = 0; i < 4; ++i) {
      const float2 tap = gauss_atlas.Load(int3(base + clamp(first + int2(i, j), int2(0, 0), size - 1), 0)).xw;
      change[i] = tap.x;
      guides[i] = tap.y;
    }
    AddFlatRow(wy[j] * wx, change, guides, low.w, cover, sum, rise);
  }
  return FlatShadowWeight(cover, sum, rise, guide, low, full);
}
#endif

#if CALIBRA_SHAPE_VARIANT == 0
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 image = uint2(image_width, image_height);
  if (id.x >= image.x || id.y >= image.y) return;
  const float4 change = change_texture[id.xy];
  const float4 low = LowPass(gauss_atlas, image, levels, low_level, id.xy, true);
  float4 stable_low = low;
  if ((flags & SHAPE_FLAG_STABILIZED) != 0u) {
    stable_low = LowPass(history_atlas, image, levels, low_level, id.xy, true);
  }
  float4 high = float4(change.xyz - low.xyz, 0.f);
  if ((flags & SHAPE_FLAG_DETAIL) != 0u) {
    high = detail_texture.Load(int3(id.xy, 0));
  }
  // In field order: (low, high, chroma_low, chroma_high, reference, peak, guide, basis).
  const ShapeInput shape_input = {stable_low.x, high.x, stable_low.yz, high.yz,
                                  LowPass(gauss_atlas, image, levels, low_level + 1.f, id.xy, false).x,
                                  PeakAround(peak_atlas, image, peak_level, id.xy), change.w, basis_texture.Load(int3(id.xy, 0))};
  const ShapeSettings settings = {tone, detail, halo, brighten, darken, color, hue, shadows, midtones, highlights, edit_strength,
                                  max_brighten, max_darken, max_color};
  const bool sdr = (flags & SHAPE_FLAG_SDR) != 0u;
  if ((flags & SHAPE_FLAG_PROTECT) == 0u) {
    change_texture[id.xy] = float4(ShapeChange(shape_input, settings, sdr), change.w);
    return;
  }
  const float4 q = protect_texture[id.xy];
#if defined(__spirv__) && !defined(CALIBRA_SHAPE_NO_SHADOW)
  const bool shadow_hold = ((flags & SHAPE_FLAG_SHADOW_HOLD) != 0u);
  const float wide_guide = (shadow_hold
                                ? RegionBilinear(gauss_atlas, int2(LevelOffset(image, levels), 0),
                                                 int2(LevelSize(image, levels)), LevelPosition(id.xy, levels)).w
                                : 0.f);
  const float around = SurroundLoads(image, uint(floor(clamp(low_level, 1.f, float(levels)))), id.xy, low.w);
  float flattened = 0.f;
  const bool full = ((flags & SHAPE_FLAG_SHADOW_FULL) != 0u);
  [branch] if (shadow_hold) flattened = FlattenedShadow(image, id.xy, full, change.w, float4(low.xyz, around));
  const ProtectInput protect_input = {q.x, q.y, q.z, low.w, wide_guide, around, flattened, (full ? 1.f : 2.f)};
  change_texture[id.xy] = float4(ShapeChangeProtected(shape_input, protect_input, settings, sdr, true, shadow_hold), change.w);
#else
#if defined(CALIBRA_SHAPE_NO_SHADOW)
  const ProtectInput protect_input = {q.x, q.y, q.z, low.w, 0.f};
#else
  const ProtectInput protect_input = {q.x, q.y, q.z, low.w, 0.f, SurroundLoads(image, uint(floor(clamp(low_level, 1.f, float(levels)))), id.xy, low.w)};
#endif
  change_texture[id.xy] = float4(ShapeChangeProtected(shape_input, protect_input, settings, sdr, true), change.w);
#endif
#else
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID) {
  const uint2 image = uint2(image_width, image_height);
  const uint linear_id = group_thread_id.y * 16u + group_thread_id.x;
  const float clamped_low = clamp(low_level, 1.f, float(levels));
  const uint low_first = uint(floor(clamped_low));
  const uint low_second = min(low_first + 1u, levels);
  const bool shared_low = (low_first >= 4u);
  int2 k_min0 = int2(0, 0);
  int2 k_min1 = int2(0, 0);

#if CALIBRA_SHAPE_VARIANT == 1
  const float clamped_ref = clamp(low_level + 1.f, 1.f, float(levels));
  const uint ref_first = uint(floor(clamped_ref));
  const uint ref_second = min(ref_first + 1u, levels);
  const bool shared_halo_ref = (halo != 0.f) && shared_low && (low_second != low_first) && (ref_first == low_second);
  const bool shared_halo_peak = (halo != 0.f) && (peak_level >= 4u);
  int2 k_min_r1 = int2(0, 0);
  int2 k_min_pk = int2(0, 0);
#endif

#if CALIBRA_SHAPE_VARIANT == 2
  {
    const int2 max_coord = int2(max(image_width, 1u), max(image_height, 1u)) - 1;
    const int2 group_origin = int2(group_id.xy) * 16 - 2;
    for (uint idx = linear_id; idx < PROTECT_TILE_DIM * PROTECT_TILE_DIM; idx += 256u) {
      const uint ty = idx / PROTECT_TILE_DIM;
      const uint tx = idx - ty * PROTECT_TILE_DIM;
      const int2 coord = clamp(group_origin + int2(tx, ty), int2(0, 0), max_coord);
      const float4 sample_c = detail_texture.Load(int3(coord, 0));
      s_prot_x[ty][tx] = sample_c.x;
      s_prot_w[ty][tx] = sample_c.w;
    }
  }
#endif
#if CALIBRA_SHAPE_VARIANT == 2 && defined(CALIBRA_SHAPE_HOLD) && !defined(CALIBRA_SHAPE_NO_SHADOW)
  const uint flat_level = levels;
  const bool shared_flat = (levels >= 6u);
  if (shared_flat && linear_id >= 64u && linear_id < 84u) {
    const uint2 group_px = group_id.xy * 16u;
    if (linear_id < 80u) {
      const uint t = linear_id - 64u;
      const int2 at = int2(floor(LevelPosition(group_px, flat_level))) + int2(int(t & 3u) - 1, int(t >> 2u) - 1);
      s_flat[t >> 2u][t & 3u] = gauss_atlas.Load(int3(int2(LevelOffset(image, flat_level), 0)
                                                      + clamp(at, int2(0, 0), int2(LevelSize(image, flat_level)) - 1), 0)).xw;
#if defined(CALIBRA_SHAPE_FULL)
      if (t == 0u) s_scene = gauss_atlas.Load(int3(SunlitTexel(image), 0));
      if (t == 1u) s_plain = gauss_atlas.Load(int3(SunlitTexel(image) + uint2(1u, 0u), 0)).y;
#endif
    } else {
      const uint t = linear_id - 80u;
      const int2 at = int2(floor(LevelPosition(group_px, levels))) + int2(int(t & 1u), int(t >> 1u));
      s_wide[t >> 1u][t & 1u] = gauss_atlas.Load(int3(int2(LevelOffset(image, levels), 0)
                                                      + clamp(at, int2(0, 0), int2(LevelSize(image, levels)) - 1), 0)).w;
    }
  }
#endif
  if (shared_low) {
    const uint2 group_px = group_id.xy * 16u;
    k_min0 = int2(floor(LevelPosition(group_px, low_first)));
    k_min1 = int2(floor(LevelPosition(group_px, low_second)));
    if (linear_id < 25u) {
      const int2 base0 = int2(LevelOffset(image, low_first), 0);
      const int2 size0 = int2(LevelSize(image, low_first));
      const uint ty = linear_id / 5u;
      const uint tx = linear_id - ty * 5u;
      const int2 coord = clamp(k_min0 + int2(int(tx) - 1, int(ty) - 1), int2(0, 0), size0 - 1);
      s_low0[ty][tx] = gauss_atlas.Load(int3(base0 + coord, 0));
    } else if (linear_id < 50u && low_second != low_first) {
      const int2 base1 = int2(LevelOffset(image, low_second), 0);
      const int2 size1 = int2(LevelSize(image, low_second));
      const uint idx = linear_id - 25u;
      const uint ty = idx / 5u;
      const uint tx = idx - ty * 5u;
      const int2 coord = clamp(k_min1 + int2(int(tx) - 1, int(ty) - 1), int2(0, 0), size1 - 1);
      s_low1[ty][tx] = gauss_atlas.Load(int3(base1 + coord, 0));
    }
#if CALIBRA_SHAPE_VARIANT == 1
    if (shared_halo_ref && ref_second != ref_first) {
      const int2 size_r1 = int2(LevelSize(image, ref_second));
      k_min_r1 = clamp(int2(floor(LevelPosition(group_px, ref_second))), int2(0, 0), size_r1 - 1);
      if (linear_id >= 50u && linear_id < 59u) {
        const int2 base_r1 = int2(LevelOffset(image, ref_second), 0);
        const uint idx = linear_id - 50u;
        const uint ty = idx / 3u;
        const uint tx = idx - ty * 3u;
        const int2 coord = min(k_min_r1 + int2(int(tx), int(ty)), size_r1 - 1);
        s_ref1[ty][tx] = gauss_atlas.Load(int3(base_r1 + coord, 0)).x;
      }
    }
#endif
  }
#if CALIBRA_SHAPE_VARIANT == 1
  if (shared_halo_peak) {
    const uint2 group_px = group_id.xy * 16u;
    const int2 size_pk = int2(LevelSize(image, peak_level));
    k_min_pk = clamp(int2(floor(LevelPosition(group_px, peak_level))), int2(0, 0), size_pk - 1);
    if (linear_id >= 59u && linear_id < 68u) {
      const int2 base_pk = int2(LevelOffset(image, peak_level), 0);
      const uint idx = linear_id - 59u;
      const uint ty = idx / 3u;
      const uint tx = idx - ty * 3u;
      const int2 coord = min(k_min_pk + int2(int(tx), int(ty)), size_pk - 1);
      s_peak[ty][tx] = peak_atlas.Load(int3(base_pk + coord, 0));
    }
  }
  if (shared_low || shared_halo_peak) {
    GroupMemoryBarrierWithGroupSync();
  }
#else
  GroupMemoryBarrierWithGroupSync();
#endif
  if (shared_low) {
    if (linear_id < 80u) {
      const uint row = linear_id >> 4u;
      const uint gx = linear_id & 15u;
      const float pos_x = (float(group_id.x * 16u + gx) + 0.5f) / float(1u << low_first) - 0.5f;
      const int kx = int(floor(pos_x));
      const float ux = pos_x - float(kx);
      const int dx = kx - k_min0.x;
      s_h0[row][gx] = (0.25f * (1.f - ux)) * s_low0[row][dx + 0]
                    + (0.5f - 0.25f * ux) * s_low0[row][dx + 1]
                    + (0.25f + 0.25f * ux) * s_low0[row][dx + 2]
                    + (0.25f * ux) * s_low0[row][dx + 3];
    } else if (linear_id < 160u && low_second != low_first) {
      const uint idx = linear_id - 80u;
      const uint row = idx >> 4u;
      const uint gx = idx & 15u;
      const float pos_x = (float(group_id.x * 16u + gx) + 0.5f) / float(1u << low_second) - 0.5f;
      const int kx = int(floor(pos_x));
      const float ux = pos_x - float(kx);
      const int dx = kx - k_min1.x;
      s_h1[row][gx] = (0.25f * (1.f - ux)) * s_low1[row][dx + 0]
                    + (0.5f - 0.25f * ux) * s_low1[row][dx + 1]
                    + (0.25f + 0.25f * ux) * s_low1[row][dx + 2]
                    + (0.25f * ux) * s_low1[row][dx + 3];
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (id.x >= image.x || id.y >= image.y) return;

#if CALIBRA_SHAPE_VARIANT == 2
  // Compute 5x5 protect statistics first to minimize live registers before loading low-pass/basis/shaping.
  float3 q_half;
  {
    const uint cx = group_thread_id.x + 2u;
    const uint cy = group_thread_id.y + 2u;
    const float center_i = s_prot_w[cy][cx];
    float sum_di = 0.f;
    float sum_di2 = 0.f;
    float sum_w = 0.f;
    float sum_wp = 0.f;
    [unroll] for (int dy = -2; dy <= 2; ++dy) {
      [unroll] for (int dx = -2; dx <= 2; ++dx) {
        const float tap_x = s_prot_x[int(cy) + dy][int(cx) + dx];
        const float tap_w = s_prot_w[int(cy) + dy][int(cx) + dx];
        const float di = tap_w - center_i;
        const float di2 = di * di;
        sum_di += di;
        sum_di2 += di2;
        const float wb = 1.f / (1.f + di2 * (4.08163f + di2 * 8.33f));
        sum_w += wb;
        sum_wp += wb * tap_x;
      }
    }
    const float mean_di = sum_di * (1.f / 25.f);
    const float mean_i = center_i + mean_di;
    const float var_i = max(sum_di2 * (1.f / 25.f) - mean_di * mean_di, 0.f);
    const float edge_contrast = saturate(var_i * 4.5f);
    const float bilat_a = sum_wp / max(sum_w, 1e-5f);
    q_half = QuantizeHalf(float3(bilat_a, mean_i, edge_contrast));
  }
  const float4 change = detail_texture.Load(int3(id.xy, 0));
#else
  const float4 change = change_texture[id.xy];
#endif

  float4 low;
  if (shared_low) {
    const uint gx = group_thread_id.x;
    const float pos0_y = (float(id.y) + 0.5f) / float(1u << low_first) - 0.5f;
    const int k0_y = int(floor(pos0_y));
    const float u0_y = pos0_y - float(k0_y);
    const int d0_y = k0_y - k_min0.y;
    const float4 s0 = (0.25f * (1.f - u0_y)) * s_h0[d0_y + 0][gx]
                    + (0.5f - 0.25f * u0_y) * s_h0[d0_y + 1][gx]
                    + (0.25f + 0.25f * u0_y) * s_h0[d0_y + 2][gx]
                    + (0.25f * u0_y) * s_h0[d0_y + 3][gx];
    if (low_second == low_first) {
      low = s0;
    } else {
      const float pos1_y = (float(id.y) + 0.5f) / float(1u << low_second) - 0.5f;
      const int k1_y = int(floor(pos1_y));
      const float u1_y = pos1_y - float(k1_y);
      const int d1_y = k1_y - k_min1.y;
      const float4 s1 = (0.25f * (1.f - u1_y)) * s_h1[d1_y + 0][gx]
                      + (0.5f - 0.25f * u1_y) * s_h1[d1_y + 1][gx]
                      + (0.25f + 0.25f * u1_y) * s_h1[d1_y + 2][gx]
                      + (0.25f * u1_y) * s_h1[d1_y + 3][gx];
      low = lerp(s0, s1, clamped_low - float(low_first));
    }
  } else {
    low = LowPassFastTent(gauss_atlas, image, levels, low_level, id.xy);
  }

#if CALIBRA_SHAPE_VARIANT == 2
#if !defined(CALIBRA_SHAPE_NO_SHADOW)
  float around;
  if (shared_low) {
    const float2 at = LevelPosition(id.xy, low_first);
    const int2 k = int2(floor(at)) - k_min0;
    float4 rows[4];
    [unroll] for (int j = 0; j < 4; ++j) {
      rows[j] = float4(s_low0[k.y + j][k.x].w, s_low0[k.y + j][k.x + 1].w, s_low0[k.y + j][k.x + 2].w, s_low0[k.y + j][k.x + 3].w);
    }
    around = SurroundGuide(low.w, rows[0], rows[1], rows[2], rows[3], at - floor(at));
  } else {
    around = SurroundLoads(image, low_first, id.xy, low.w);
  }
#endif
#endif
  const float3 high = change.xyz - low.xyz;
#if CALIBRA_SHAPE_VARIANT == 1
  float reference = 0.f;
  if (halo != 0.f) {
    if (shared_halo_ref) {
      const int2 size1 = int2(LevelSize(image, ref_first));
      const float2 cl0 = clamp(LevelPosition(id.xy, ref_first), float2(0.f, 0.f), float2(size1 - 1));
      const int2 f0 = int2(floor(cl0));
      const int2 l0 = min(f0 + 1, size1 - 1);
      const float2 fr0 = cl0 - float2(f0);
      const int2 tf0 = f0 - k_min1 + 1;
      const int2 tl0 = l0 - k_min1 + 1;
      const float top0 = lerp(s_low1[tf0.y][tf0.x].x, s_low1[tf0.y][tl0.x].x, fr0.x);
      const float bot0 = lerp(s_low1[tl0.y][tf0.x].x, s_low1[tl0.y][tl0.x].x, fr0.x);
      const float r0 = lerp(top0, bot0, fr0.y);
      if (ref_second == ref_first) {
        reference = r0;
      } else {
        const int2 size_r1 = int2(LevelSize(image, ref_second));
        const float2 cl1 = clamp(LevelPosition(id.xy, ref_second), float2(0.f, 0.f), float2(size_r1 - 1));
        const int2 f1 = int2(floor(cl1));
        const int2 l1 = min(f1 + 1, size_r1 - 1);
        const float2 fr1 = cl1 - float2(f1);
        const int2 tf1 = f1 - k_min_r1;
        const int2 tl1 = l1 - k_min_r1;
        const float top1 = lerp(s_ref1[tf1.y][tf1.x], s_ref1[tf1.y][tl1.x], fr1.x);
        const float bot1 = lerp(s_ref1[tl1.y][tf1.x], s_ref1[tl1.y][tl1.x], fr1.x);
        const float r1 = lerp(top1, bot1, fr1.y);
        reference = lerp(r0, r1, clamped_ref - float(ref_first));
      }
    } else {
      reference = LowPass(gauss_atlas, image, levels, low_level + 1.f, id.xy, false).x;
    }
  }
  float peak = change.w;
  if (halo != 0.f) {
    if (shared_halo_peak) {
      const int2 size_pk = int2(LevelSize(image, peak_level));
      const int2 fp = clamp(int2(floor(LevelPosition(id.xy, peak_level))), int2(0, 0), size_pk - 1);
      const int2 lp = min(fp + 1, size_pk - 1);
      const int2 df = fp - k_min_pk;
      const int2 dl = lp - k_min_pk;
      peak = max(max(s_peak[df.y][df.x], s_peak[df.y][dl.x]), max(s_peak[dl.y][df.x], s_peak[dl.y][dl.x]));
    } else {
      peak = PeakAround(peak_atlas, image, peak_level, id.xy);
    }
  }
#else
  const float reference = (halo != 0.f ? LowPass(gauss_atlas, image, levels, low_level + 1.f, id.xy, false).x : 0.f);
  const float peak = (halo != 0.f ? PeakAround(peak_atlas, image, peak_level, id.xy) : change.w);
#endif
  const ShapeInput shape_input = {low.x, high.x, low.yz, high.yz,
                                  reference, peak, change.w, basis_texture.Load(int3(id.xy, 0))};
  const ShapeSettings settings = {tone, detail, halo, brighten, darken, color, hue, shadows, midtones, highlights, edit_strength,
                                  max_brighten, max_darken, max_color};
  const bool sdr = (flags & SHAPE_FLAG_SDR) != 0u;

#if CALIBRA_SHAPE_VARIANT == 2
#if defined(CALIBRA_SHAPE_HOLD) && !defined(CALIBRA_SHAPE_NO_SHADOW)
  float wide_guide;
  [branch] if (shared_flat) {
    const float2 f = frac(LevelPosition(id.xy, levels));
    wide_guide = lerp(lerp(s_wide[0][0], s_wide[0][1], f.x), lerp(s_wide[1][0], s_wide[1][1], f.x), f.y);
  } else {
    wide_guide = RegionBilinear(gauss_atlas, int2(LevelOffset(image, levels), 0),
                                int2(LevelSize(image, levels)), LevelPosition(id.xy, levels)).w;
  }
#if defined(CALIBRA_SHAPE_FULL)
  float flattened = 0.f;
  [branch] if (shared_flat) flattened = FlattenedShadow(id.xy, flat_level, change.w, float4(low.xyz, around));
#else
  const float flattened = FlattenedShadow(id.xy, flat_level, shared_flat, change.w, float4(low.xyz, around));
#endif
  const ProtectInput protect_input = {q_half.x, q_half.y, q_half.z, low.w, wide_guide, around, flattened,
                                      ((flags & SHAPE_FLAG_SHADOW_FULL) != 0u ? 1.f : 2.f)};
  protect_texture[id.xy] = float4(ShapeChangeProtected(shape_input, protect_input, settings, sdr, true, true), change.w);
#else
#if defined(CALIBRA_SHAPE_NO_SHADOW)
  const ProtectInput protect_input = {q_half.x, q_half.y, q_half.z, low.w, 0.f};
#else
  const ProtectInput protect_input = {q_half.x, q_half.y, q_half.z, low.w, 0.f, around};
#endif
  protect_texture[id.xy] = float4(ShapeChangeProtected(shape_input, protect_input, settings, sdr, true), change.w);
#endif
#else
  change_texture[id.xy] = float4(ShapeChange(shape_input, settings, sdr), change.w);
#endif
#endif
}
