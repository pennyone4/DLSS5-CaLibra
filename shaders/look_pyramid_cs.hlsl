#include "../src/color/shader_values.h"
#include "look_common.hlsli"
#include "vk_common.hlsli"

// One level of the Gaussian pyramid of the change field ([1 3 3 1]/8 at stride 2) and of the
// max pyramid of ℓ_M, each into its atlas. Dispatched once per level, with a UAV barrier between levels.
cbuffer PyramidConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint level;  // written by this dispatch; level - 1 is read (0: the change field)
  uint flags;  // CALIBRA_PYRAMID_FLAG_*
};

static const uint PYRAMID_FLAG_NO_PEAKS = CALIBRA_PYRAMID_FLAG_NO_PEAKS;

Texture2D<float4> change_texture : register(t0);
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> gauss_atlas : register(u0);
CALIBRA_IMAGE_FORMAT("r16f") RWTexture2D<float> peak_atlas : register(u1);

// A texel of level - 1, clamped to it: the change field, zeroed where not finite, or the atlas.
float4 SourceTexel(int2 texel, int2 size, int base) {
  const int2 clamped = clamp(texel, int2(0, 0), size - 1);
  if (level == 1u) {
    const float4 value = change_texture.Load(int3(clamped, 0));
    return (all(isfinite(value)) ? value : float4(0.f, 0.f, 0.f, 0.f));
  }
  return gauss_atlas[uint2(base + clamped.x, clamped.y)];
}

float SourcePeak(int2 texel, int2 size, int base) {
  if (level == 1u) return SourceTexel(texel, size, base).w;
  const int2 clamped = clamp(texel, int2(0, 0), size - 1);
  return peak_atlas[uint2(base + clamped.x, clamped.y)];
}

static const uint PYR_TILE_DIM = 18u;  // 8x8 output group -> 16x16 stride-2 source + 1px apron on each side
groupshared float4 s_pyr[PYR_TILE_DIM][PYR_TILE_DIM];

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID) {
  const uint2 image = uint2(image_width, image_height);
  const uint2 size = LevelSize(image, level);
  const int2 source_size = int2(level == 1u ? image : LevelSize(image, level - 1u));
  const int source_base = (level == 1u ? 0 : int(LevelOffset(image, level - 1u)));
  const int2 group_src_origin = int2(group_id.xy) * 16 - 1;
  const uint linear_id = group_thread_id.y * 8u + group_thread_id.x;
  for (uint idx = linear_id; idx < PYR_TILE_DIM * PYR_TILE_DIM; idx += 64u) {
    const uint ty = idx / PYR_TILE_DIM;
    const uint tx = idx - ty * PYR_TILE_DIM;
    s_pyr[ty][tx] = SourceTexel(group_src_origin + int2(int(tx), int(ty)), source_size, source_base);
  }
  GroupMemoryBarrierWithGroupSync();

  if (id.x >= size.x || id.y >= size.y) return;
  const uint ox = group_thread_id.x * 2u;
  const uint oy = group_thread_id.y * 2u;
  float4 sum = float4(0.f, 0.f, 0.f, 0.f);
  [unroll] for (uint y = 0u; y < 4u; ++y) {
    [unroll] for (uint x = 0u; x < 4u; ++x) {
      sum += (PYRAMID_KERNEL[x] * PYRAMID_KERNEL[y]) * s_pyr[oy + y][ox + x];
    }
  }
  const uint base = LevelOffset(image, level);
  gauss_atlas[uint2(base + id.x, id.y)] = sum;
  if ((flags & PYRAMID_FLAG_NO_PEAKS) == 0u) {
    float peak;
    if (level == 1u) {
      peak = s_pyr[oy + 1u][ox + 1u].w;
      peak = max(peak, s_pyr[oy + 1u][ox + 2u].w);
      peak = max(peak, s_pyr[oy + 2u][ox + 1u].w);
      peak = max(peak, s_pyr[oy + 2u][ox + 2u].w);
    } else {
      const int2 origin = int2(id.xy) * 2;
      peak = SourcePeak(origin, source_size, source_base);
      peak = max(peak, SourcePeak(origin + int2(1, 0), source_size, source_base));
      peak = max(peak, SourcePeak(origin + int2(0, 1), source_size, source_base));
      peak = max(peak, SourcePeak(origin + int2(1, 1), source_size, source_base));
    }
    peak_atlas[uint2(base + id.x, id.y)] = peak;
  }
}
