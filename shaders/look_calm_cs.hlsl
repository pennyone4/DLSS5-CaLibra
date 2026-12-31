#include "../src/color/shader_values.h"

#ifndef CALIBRA_CALM_CLASSIC
#define CALIBRA_CALM_CLASSIC 0
#endif
#ifndef CALIBRA_CALM_APPLY
#define CALIBRA_CALM_APPLY 0
#endif

cbuffer CalmConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint flags;
  float keep;
  float cap_luma;
  float cap_chroma;
  float motion_scale_x;
  float motion_scale_y;
  uint motion_x;
  uint motion_y;
  uint motion_width;
  uint motion_height;
#if CALIBRA_CALM_APPLY
  uint4 reserved;      // the reduce's two ranges, not read here
#else
  float2 pixel_range;  // a pixel's guide difference from the block's common change: distrusted from x to y stops
  float2 block_range;  // the common change itself: distrusted from x to y stops
#endif
};

Texture2D<float4> current_texture : register(t0);   // this frame's stabilised change: xyz the edit, w the guide
Texture2D<float4> previous_texture : register(t1);  // last frame's stabilised change
Texture2D<float4> motion_texture : register(t2);
Texture2D<float4> tile_texture : register(t3);      // reduce: last frame's tiles; apply: this frame's
RWTexture2D<float4> target_texture : register(u0);  // reduce: this frame's tiles; apply: the output

float4 Spread(float2 pixel, uint2 tiles) {
  const float2 p = clamp((pixel + 0.5f) / 8.f - 0.5f, 0.f, float2(tiles) - 1.f);
  const int2 a = int2(p);
  const int2 b = min(a + 1, int2(tiles) - 1);
  const float2 f = p - float2(a);
  return lerp(lerp(tile_texture.Load(int3(a, 0)), tile_texture.Load(int3(b.x, a.y, 0)), f.x),
              lerp(tile_texture.Load(int3(a.x, b.y, 0)), tile_texture.Load(int3(b, 0)), f.x), f.y);
}

#if CALIBRA_CALM_APPLY

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 image = uint2(image_width, image_height);
  if (any(id.xy >= image)) return;
  const float4 now = current_texture.Load(int3(id.xy, 0));
  const float3 c = Spread(float2(id.xy), (image + 7u) / 8u).xyz;
  target_texture[id.xy] = (all(c == 0.f) ? now : float4(now.xyz + c, now.w));
}

#else

groupshared float4 s_sum[64];
groupshared float2 s_guide[64];  // (guide difference, 1) times the pixel's share in the block's common change
groupshared float s_shift;       // that common change, stops
groupshared float2 s_mv[64];

// look_flow_cs.hlsl's MotionAt, for any position in the image.
float2 MotionAt(float2 pixel, uint2 image) {
  if ((flags & CALIBRA_CALM_FLAG_VECTORS) == 0u) return 0.f;
  const uint2 rect = uint2(motion_width, motion_height);
  const float2 uv = (clamp(pixel, 0.f, float2(image) - 1.f) + 0.5f) / float2(image);
  const uint2 texel = uint2(motion_x, motion_y) + min(uint2(uv * float2(rect)), rect - 1u);
  const float2 mv = motion_texture.Load(int3(texel, 0)).xy
                    * float2(motion_scale_x, motion_scale_y) / float2(rect) * float2(image);
  return all(isfinite(mv)) ? mv : 0.f;
}

// Three steps, each spread over the block's 64 threads with thread 0 adding up in between: one thread looping over the
// pixels instead costs more than twice as much.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex) {
  const uint2 image = uint2(image_width, image_height);
  const bool reset = (flags & CALIBRA_CALM_FLAG_RESET) != 0u;
  float3 d = 0.f;
  float dg = 0.f;
  bool valid = false;
  if (!reset && all(id.xy < image)) {
    const float2 p = float2(id.xy) + MotionAt(float2(id.xy), image);
    if (all(p >= 0.f) && all(p <= float2(image) - 1.f)) {
      const int2 a = int2(p);
      const int2 b = min(a + 1, int2(image) - 1);
      const float2 f = p - float2(a);
      const float4 old = lerp(lerp(previous_texture.Load(int3(a, 0)), previous_texture.Load(int3(b.x, a.y, 0)), f.x),
                              lerp(previous_texture.Load(int3(a.x, b.y, 0)), previous_texture.Load(int3(b, 0)), f.x), f.y);
      const float4 now = current_texture.Load(int3(id.xy, 0));
      d = old.xyz - now.xyz;  // last frame's correction is smooth: the block adds it once, at its centre, below
      dg = old.w - now.w;
      valid = all(isfinite(d)) && isfinite(dg);
    }
  }
  // A light patch moves a whole block's guide together; another surface or a misalignment leaves its pixels scattered.
  const float share = (valid ? 1.f - smoothstep(block_range.x, block_range.y, abs(dg)) : 0.f);
  s_guide[index] = (share > 0.f ? float2(dg * share, share) : 0.f);
  // The motion edge is judged on every other thread's sample, spread past the block so an outline just outside it counts.
  const float2 centre = float2(gid.xy) * 8.f + 3.5f;
  const uint2 cell = id.xy - gid.xy * 8u;
  if (all((cell & 1u) == 0u)) s_mv[index] = MotionAt(centre + (float2(cell) - 3.f) * CALIBRA_CALM_SAMPLE_STEP, image);
  GroupMemoryBarrierWithGroupSync();
  if (index == 0u) {
    float2 total = 0.f;
    for (uint k = 0u; k < 64u; ++k) total += s_guide[k];
    s_shift = (total.y > 0.f ? total.x / total.y : 0.f);
  }
  GroupMemoryBarrierWithGroupSync();
  const float shift = s_shift;
  const float w = (valid ? 1.f - smoothstep(pixel_range.x, pixel_range.y, abs(dg - shift)) : 0.f);
  s_sum[index] = (w > 0.f ? float4(d * w, w) : 0.f);
  GroupMemoryBarrierWithGroupSync();
  if (index != 0u) return;
  float4 sum = 0.f;
  float2 low = s_mv[0];
  float2 high = s_mv[0];
  for (uint i = 0u; i < 64u; ++i) {
    sum += s_sum[i];
    if ((i & 9u) == 0u) {
      low = min(low, s_mv[i]);
      high = max(high, s_mv[i]);
    }
  }
  const float whole = 1.f - smoothstep(block_range.x, block_range.y, abs(shift));
  sum *= whole;  // a block that changed as a whole speaks for fewer of its pixels
  const float spread = length(high - low);
  const float reach = length(max(abs(low), abs(high)));
  // Under a quarter of the block is not trusted, five eighths and up fully: a few pixels may not speak for the block.
  float trust = saturate((sum.w - CALIBRA_CALM_TRUST_START) / CALIBRA_CALM_TRUST_SPAN);
  const float2 back = centre + MotionAt(centre, image);
  const float4 carried = (!reset ? Spread(clamp(back, 0.f, float2(image) - 1.f), (image + 7u) / 8u) : 0.f);
  const float3 mean = (sum.w > 0.f ? sum.xyz / sum.w + carried.xyz : 0.f);
  // The strong tier's raised cap lingers after the block's brightness stops changing, so it does not flick on and off.
#if CALIBRA_CALM_CLASSIC
  // The classic network flips whole patches between two strengths. Such a patch needs its correction in the opposite direction each
  // time; a trail always needs the same one. The tile keeps in w how far the patch last flipped, and the cap opens up to it.
  const float turned = (mean.x * carried.x < 0.f ? min(abs(mean.x), 8.f * abs(carried.x)) * saturate(abs(carried.x) / (0.5f * cap_luma)) : 0.f);
  const float active = max(whole * turned, CALIBRA_CALM_CLASSIC_FLIP_KEEP * max(carried.w, 0.f));
  const float3 cap = float3(cap_luma, cap_chroma, cap_chroma) * (1.f + min(CALIBRA_CALM_CLASSIC_FLIP_SHARE * active / cap_luma, CALIBRA_CALM_CLASSIC_FLIP_MAX_BOOST));
#else
  float active = 0.f;
  if ((flags & CALIBRA_CALM_FLAG_STRONG) != 0u) {
    active = max(whole * smoothstep(CALIBRA_CALM_ACTIVE_START, CALIBRA_CALM_ACTIVE_END, abs(shift)),
                 CALIBRA_CALM_ACTIVE_KEEP * saturate(carried.w));
  }
  const float3 cap = float3(cap_luma, cap_chroma, cap_chroma) * (1.f + CALIBRA_CALM_STRONG_CAP_BOOST * active);
#endif
  if (!(reach >= 0.f)) trust = 0.f;
  if (spread > 0.f) trust *= 1.f - smoothstep(CALIBRA_CALM_EDGE_START, CALIBRA_CALM_EDGE_END, spread / max(reach, 1e-4f));
  float3 c = keep * trust * clamp(mean, -cap, cap);
  // A further pull of a hair toward zero each frame (too small to see), so a still picture returns to its own bits.
  c = sign(c) * max(abs(c) - float3(CALIBRA_CALM_SHRINK_LUMA, CALIBRA_CALM_SHRINK_CHROMA, CALIBRA_CALM_SHRINK_CHROMA), 0.f);
  target_texture[gid.xy] = float4(all(isfinite(c)) ? c : 0.f, active);
}

#endif
