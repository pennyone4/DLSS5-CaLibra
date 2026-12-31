#include "change_common.hlsli"

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
RWTexture2D<float4> u0 : register(u0);
SamplerState linear_clamp : register(s0);

cbuffer LayerScaleConstants : register(b0) {
  uint w;
  uint h;
  float p0;
  float p1;
  float p2;
  float p3;
  uint flags;
  uint q1;
};

static const uint SRGB = 2u;

float Guide(float3 model) {
  return log2(max(Luminance(SrgbDecode(model)), 0.f) + ChangeEpsilon(SRGB));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= w || id.y >= h) return;
  const float2 uv = (float2(id.xy) + .5f) / float2(w, h);
  const float4 x = t0.Load(int3(id.xy, 0));
  const float g = Guide(x.rgb), a = g - Guide(u0[id.xy].rgb);
  float3 c = t1.SampleLevel(linear_clamp, uv, 0).xyz * a + t2.SampleLevel(linear_clamp, uv, 0).xyz * g
             + t3.SampleLevel(linear_clamp, uv, 0).xyz;
  c.x = clamp(c.x, -CHANGE_LIMIT, CHANGE_LIMIT);
  u0[id.xy] = float4(Compose(SRGB, 0u, x.rgb, c, 1.f, 1.f, 1.f, 0u, 0.f), x.a);
}
