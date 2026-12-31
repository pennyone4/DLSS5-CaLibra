#include "../src/color/shader_values.h"
#include "look_common.hlsli"
#include "vk_common.hlsli"

cbuffer FacesConstants : register(b0) {
  uint width;   // the canvas NR runs at
  uint height;
  uint levels;  // the atlas's (look::MakeAtlas)
  uint mode;    // FACES_MODE_*
  uint level;
  uint flags;   // FLAG_*
  float low_level;   // λ of the Lighting scale (look::MakeFacesParameters)
  float mask_level;  // where the mask reads the weights' coverage (Mask softness)
  float edge_level;  // where the add-back reads the weights' local coverage (Edge falloff)
  // Advanced tuning (look::FacesTuning): the weights from |D|: below dead_zone the two runs differ only by their own temporal
  // histories (noise), from full_weight on surely by NR's mask (always above dead_zone); and the mask's gain on its coverage.
  float dead_zone;      // fractions of the pixel's brightness
  float full_weight;
  float coverage_gain;
  float density;
  uint speck_radius;    // the despike ring's Chebyshev distance; 0: the combine removes the raw difference
  float fill_level;     // where the fill reads its pyramid (Fill radius)
  float fill_tolerance; // the chromaticity distance at which the fill's similarity reaches 0 (Colour tolerance)
};

static const uint FACES_MODE_LEVEL = CALIBRA_FACES_MODE_LEVEL;
static const uint FACES_MODE_FIRST = CALIBRA_FACES_MODE_FIRST;    // pass 1: L1 rewritten with its result, F1 with the mask
static const uint FACES_MODE_LATER = CALIBRA_FACES_MODE_LATER;    // a later pass's raw output rewritten with its result
static const uint FACES_MODE_SHOW = CALIBRA_FACES_MODE_SHOW;     // Show the face mask: the mask tinted into the result
static const uint FACES_MODE_DESPIKE = CALIBRA_FACES_MODE_DESPIKE;  // `changed` - `reference`, clamped to its ring's range, into the detail image
static const uint FLAG_FIRST = CALIBRA_FACES_FLAG_FIRST;          // LEVEL: pass 1 (the weights from |D|), else a later pass (the weights are pass 1's mask)
static const uint FLAG_FILL = CALIBRA_FACES_FLAG_FILL;           // LEVEL of pass 1 also writes the fill pyramid; FIRST fills the mask from it

static const float3 LUMA_WEIGHTS = float3(0.2126f, 0.7152f, 0.0722f);
static const float WEIGHT_FLOOR = 1.f / 1024.f;
// FirstWeight's brightness offset, so darks are judged against at least this much model-domain brightness instead of their own near-zero.
static const float DARK_OFFSET = 0.15f;
static const float3 MASK_TINT = float3(1.f, 0.f, 1.f);
static const float MASK_TINT_STRENGTH = 0.6f;
static const float FILL_BRIGHTNESS_FLOOR = 0.06f;
static const float FILL_DARK_SIMILARITY = 0.5f;
static const float FILL_GAIN = 4.f;
// The despike's group tile: the 8x8 group and an apron of the largest ring (look::FACES_MAX_SPECK_RADIUS).
static const int SPECK_MAX_RADIUS = 3;
static const int SPECK_TILE = 8 + 2 * SPECK_MAX_RADIUS;

Texture2D<float4> source_texture : register(t0);     // LEVEL 1, DESPIKE: `changed`; FIRST, LATER: the atlas
Texture2D<float4> reference_texture : register(t1);  // LEVEL 1, DESPIKE: `reference`; LATER, SHOW: the mask (M' in every channel)
Texture2D<float4> extra_texture : register(t2);      // LEVEL 1 of a later pass: the mask; LATER: `reference`
Texture2D<float4> detail_texture : register(t3);     // FIRST, LATER with a speck radius: the despiked difference
Texture2D<float4> fill_texture : register(t4);       // FIRST with FLAG_FILL: the fill pyramid
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> target_texture : register(u0);  // LEVEL: the atlas; FIRST, LATER: `changed`; SHOW: the result;
#if defined(__spirv__)
[[vk::binding(18, 0)]]
#endif
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> second_target : register(u1);  // FIRST: F1 in, the mask out; LEVEL with FLAG_FILL: the fill pyramid

groupshared float4 speck_tile[SPECK_TILE * SPECK_TILE];  // DESPIKE: (D, 1) of the tile's pixels; 0 outside the canvas or where not finite

// Pass 1's weight c of a pixel's change D against its brightness in F1 (`reference`): 0 in the dead zone, 1 from full_weight on.
float FirstWeight(float3 change, float3 reference) {
  const float relative = dot(abs(change), LUMA_WEIGHTS) / (max(dot(reference, LUMA_WEIGHTS), 0.f) + DARK_OFFSET);
  return saturate((relative - dead_zone) / (full_weight - dead_zone));
}

// The normalised rgb chromaticity (r, g) / (r + g + b) of a model-domain colour.
float2 Chromaticity(float3 value) {
  const float3 positive = max(value, float3(0.f, 0.f, 0.f));
  const float sum = positive.r + positive.g + positive.b;
  return (sum > 0.f ? positive.rg / sum : float2(1.f / 3.f, 1.f / 3.f));
}

// Level 1's two texels at a canvas pixel, clamped to it: the pass's weighted change (c·D, c) and the fill's (c·k·u, c·k·v, c·k, c); zero where
// not finite.
void FirstLevelTexels(int2 texel, int2 size, out float4 weighted, out float4 fill) {
  const int2 clamped = clamp(texel, int2(0, 0), size - 1);
  const float3 reference = reference_texture.Load(int3(clamped, 0)).rgb;
  const float3 change = source_texture.Load(int3(clamped, 0)).rgb - reference;
  weighted = float4(0.f, 0.f, 0.f, 0.f);
  fill = float4(0.f, 0.f, 0.f, 0.f);
  if (!all(isfinite(change))) return;
  const float weight = ((flags & FLAG_FIRST) != 0u ? FirstWeight(change, reference) : saturate(extra_texture.Load(int3(clamped, 0)).a));
  weighted = float4(weight * change, weight);
  const float coloured = (dot(reference, LUMA_WEIGHTS) >= FILL_BRIGHTNESS_FLOOR ? weight : 0.f);
  fill = float4(coloured * Chromaticity(reference), coloured, weight);
}

// The kept lighting at a pixel before the edge falloff: LPn(D), the weighted mean of D at the Lighting scale, times the density gate
// saturate(LP(c) / density), clamped to |LP(c·D)| / density per channel (the header's bound).
float3 BroadChange(uint2 pixel) {
  const float4 low = LowPass(source_texture, uint2(width, height), levels, low_level, pixel, true);
  if (low.a <= WEIGHT_FLOOR) return float3(0.f, 0.f, 0.f);
  const float3 bound = abs(low.rgb) / density;
  return clamp(saturate(low.a / density) * (low.rgb / low.a), -bound, bound);
}

// The weights' coverage around a pixel at `at_level` (the atlas's alpha).
float Coverage(uint2 pixel, float at_level) {
  return LowPass(source_texture, uint2(width, height), levels, at_level, pixel, false).a;
}

void Level(uint2 id) {
  const uint2 image = uint2(width, height);
  const uint2 size = LevelSize(image, level);
  if (id.x >= size.x || id.y >= size.y) return;
  const bool fill = ((flags & FLAG_FILL) != 0u);
  const int2 source_size = int2(level == 1u ? image : LevelSize(image, level - 1u));
  const int source_base = (level == 1u ? 0 : int(LevelOffset(image, level - 1u)));
  const int2 origin = int2(id) * 2;
  float4 sum = float4(0.f, 0.f, 0.f, 0.f);
  float4 fill_sum = float4(0.f, 0.f, 0.f, 0.f);
  [unroll] for (int y = 0; y < 4; ++y) {
    [unroll] for (int x = 0; x < 4; ++x) {
      const float kernel = PYRAMID_KERNEL[x] * PYRAMID_KERNEL[y];
      const int2 texel = origin + int2(x - 1, y - 1);
      if (level == 1u) {
        float4 weighted;
        float4 coloured;
        FirstLevelTexels(texel, source_size, weighted, coloured);
        sum += kernel * weighted;
        fill_sum += kernel * coloured;
      } else {
        const uint2 at = uint2(source_base + clamp(texel.x, 0, source_size.x - 1), clamp(texel.y, 0, source_size.y - 1));
        sum += kernel * target_texture[at];
        if (fill) {
          fill_sum += kernel * second_target[at];
        }
      }
    }
  }
  const uint2 written = uint2(LevelOffset(image, level) + id.x, id.y);
  target_texture[written] = sum;
  if (fill) {
    second_target[written] = fill_sum;
  }
}

// A pixel's difference (DESPIKE: source_texture is `changed`, reference_texture `reference`, neither written in this dispatch).
float3 DifferenceAt(int2 pixel) {
  return source_texture.Load(int3(pixel, 0)).rgb - reference_texture.Load(int3(pixel, 0)).rgb;
}

void Despike(uint2 group_origin, uint2 local, uint local_index) {
  const int2 tile_origin = int2(group_origin) - SPECK_MAX_RADIUS;
  for (uint entry = local_index; entry < uint(SPECK_TILE * SPECK_TILE); entry += 64u) {
    const int2 pixel = tile_origin + int2(int(entry) % SPECK_TILE, int(entry) / SPECK_TILE);
    float4 value = float4(0.f, 0.f, 0.f, 0.f);
    if (all(pixel >= int2(0, 0)) && pixel.x < int(width) && pixel.y < int(height)) {
      const float3 difference = DifferenceAt(pixel);
      if (all(isfinite(difference))) {
        value = float4(difference, 1.f);
      }
    }
    speck_tile[entry] = value;
  }
  GroupMemoryBarrierWithGroupSync();
  const uint2 id = group_origin + local;
  if (id.x >= width || id.y >= height) return;
  const int radius = int(speck_radius);
  const int2 centre = int2(local) + SPECK_MAX_RADIUS;
  const float4 own = speck_tile[centre.y * SPECK_TILE + centre.x];
  float3 low = float3(1.e30f, 1.e30f, 1.e30f);
  float3 high = -low;
  bool any = false;
  for (int y = -radius; y <= radius; ++y) {
    for (int x = -radius; x <= radius; ++x) {
      if (max(abs(x), abs(y)) != radius) continue;  // the ring only: everything inside it is excluded
      const float4 ring = speck_tile[(centre.y + y) * SPECK_TILE + centre.x + x];
      if (ring.w == 0.f) continue;
      low = min(low, ring.rgb);
      high = max(high, ring.rgb);
      any = true;
    }
  }
  target_texture[id] = float4((own.w != 0.f && any ? clamp(own.rgb, low, high) : DifferenceAt(int2(id))), 0.f);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID, uint local_index : SV_GroupIndex, uint3 group : SV_GroupID) {
  if (mode == FACES_MODE_DESPIKE) {
    Despike(group.xy * 8u, local.xy, local_index);  // before any early return: the whole group loads its tile
    return;
  }
  if (mode == FACES_MODE_LEVEL) {
    Level(id.xy);
    return;
  }
  if (id.x >= width || id.y >= height) return;
  const float4 changed = target_texture[id.xy];
  if (mode == FACES_MODE_SHOW) {
    const float shown = reference_texture.Load(int3(id.xy, 0)).a;
    target_texture[id.xy] = float4(lerp(changed.rgb, MASK_TINT, MASK_TINT_STRENGTH * saturate(shown)), changed.a);
    return;
  }
  const float broad_coverage = Coverage(id.xy, mask_level);
  float3 reference;
  float mask;
  if (mode == FACES_MODE_FIRST) {
    reference = second_target[id.xy].rgb;
    mask = saturate(coverage_gain * broad_coverage);
    if ((flags & FLAG_FILL) != 0u) {
      // The mask grows over skin of the marked skin's colour (M' = max(M, F)).
      const float4 skin = LowPass(fill_texture, uint2(width, height), levels, fill_level, id.xy, false);
      float similarity = 0.f;
      if (skin.z > WEIGHT_FLOOR) {
        similarity = (dot(reference, LUMA_WEIGHTS) >= FILL_BRIGHTNESS_FLOOR
                          ? saturate(1.f - length(Chromaticity(reference) - skin.xy / skin.z) / fill_tolerance)
                          : FILL_DARK_SIMILARITY);
      }
      const float filled = saturate(FILL_GAIN * skin.w) * similarity;
      mask = max(mask, (isfinite(filled) ? filled : 0.f));
    }
    second_target[id.xy] = float4(mask, mask, mask, mask);
  } else {
    reference = extra_texture.Load(int3(id.xy, 0)).rgb;
    mask = reference_texture.Load(int3(id.xy, 0)).a;
  }
  // Below level 1 the local coverage blends toward the pixel's own weight (level 0: pass 1's c, a later pass's M').
  const float3 change = changed.rgb - reference;
  const float own_weight = (mode == FACES_MODE_FIRST ? (all(isfinite(change)) ? FirstWeight(change, reference) : 0.f) : saturate(mask));
  const float local_coverage = (edge_level >= 1.f ? Coverage(id.xy, edge_level) : lerp(own_weight, Coverage(id.xy, 1.f), edge_level));
  const float add_back = (broad_coverage > WEIGHT_FLOOR ? saturate(local_coverage / broad_coverage) : 0.f);
  const float3 removed = (speck_radius != 0u ? detail_texture.Load(int3(id.xy, 0)).rgb : change);  // the despiked difference
  const float3 kept = changed.rgb - mask * (removed - add_back * BroadChange(id.xy));
  target_texture[id.xy] = float4((all(isfinite(kept)) ? kept : changed.rgb), changed.a);
}
