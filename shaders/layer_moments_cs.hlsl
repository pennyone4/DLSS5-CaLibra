#include "change_common.hlsli"

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
RWTexture2D<float4> u0 : register(u0);
RWTexture2D<float4> u1 : register(u1);
RWTexture2D<float4> u2 : register(u2);
RWTexture2D<float4> u3 : register(u3);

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

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= w || id.y >= h) return;
  uint2 s;
  t0.GetDimensions(s.x, s.y);
  float4 m0 = 0.f, m1 = 0.f, m2 = 0.f, m3 = 0.f;
  [unroll] for (int k = 0; k < 4; ++k) {
    const int2 q = min(int2(id.xy) * 2 + int2(k & 1, k >> 1), int2(s) - 1);
    const float4 c = ChangeField(SRGB, t0.Load(int3(q, 0)).rgb, t1.Load(int3(q, 0)).rgb, false);
    const float a = t2.Load(int3(q, 0)).x, g = c.w;
    m0 += float4(a, g, a * a, a * g);
    m1 += float4(c.xyz, g * g);
    m2 += float4(a * c.xyz, 0.f);
    m3 += float4(g * c.xyz, 0.f);
  }
  u0[id.xy] = m0 * .25f;
  u1[id.xy] = m1 * .25f;
  u2[id.xy] = m2 * .25f;
  u3[id.xy] = m3 * .25f;
}
