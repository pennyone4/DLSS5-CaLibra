#include "change_common.hlsli"

cbuffer Adapt : register(b0) {
  uint2 size;
  float share;
};
Texture2D<float4> inputA : register(t0);
Texture2D<float4> memory : register(t1);
Texture2D<float4> fresh : register(t2);

#if CALIBRA_ADAPT_APPLY
RWTexture2D<float4> blended : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint2 p = id.xy;
  if (any(p >= size)) return;
  blended[p] = share <= 0 ? memory[p] : share >= 1 ? fresh[p] : lerp(memory[p], fresh[p], share);
}
#else
RWTexture2D<float> grid : register(u0);
groupshared float2 sums[256];

float Guide(float3 model) {
  return log2(max(Luminance(SrgbDecode(model)), 0.f) + HDR_EPSILON);
}

[numthreads(16, 16, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  const uint2 cells = uint2(24, 15);
  uint2 lo = group.xy * size / cells;
  uint2 hi = (group.xy + 1) * size / cells;
  float2 sum = 0;
  for (uint y = lo.y + thread.y; y < hi.y; y += 16) {
    for (uint x = lo.x + thread.x; x < hi.x; x += 16) {
      uint2 p = uint2(x, y);
      float a = Guide(inputA[p].rgb);
      sum += float2(clamp(Guide(memory[p].rgb) - a, -3.f, 3.f) - clamp(Guide(fresh[p].rgb) - a, -3.f, 3.f), a);
    }
  }
  sums[lane] = sum;
  [unroll] for (uint stride = 128; stride; stride >>= 1) {
    GroupMemoryBarrierWithGroupSync();
    if (lane < stride) sums[lane] += sums[lane + stride];
  }
  if (!lane) {
    float2 mean = sums[0] / ((hi.x - lo.x) * (hi.y - lo.y));
    grid[group.xy] = mean.y < -11.f ? 0.f : mean.x;
  }
}
#endif
