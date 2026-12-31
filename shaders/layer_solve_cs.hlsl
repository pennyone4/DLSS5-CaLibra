Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
RWTexture2D<float4> u0 : register(u0);
RWTexture2D<float4> u1 : register(u1);
RWTexture2D<float4> u2 : register(u2);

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

static const float G5[3] = {.402620f, .244201f, .054489f};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= w || id.y >= h) return;
  float4 m0 = 0.f, m1 = 0.f, m2 = 0.f, m3 = 0.f;
  [unroll] for (int y = -2; y <= 2; ++y)
    [unroll] for (int x = -2; x <= 2; ++x) {
      const int3 q = int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(w, h) - 1), 0);
      const float k = G5[abs(x)] * G5[abs(y)];
      m0 += k * t0.Load(q);
      m1 += k * t1.Load(q);
      m2 += k * t2.Load(q);
      m3 += k * t3.Load(q);
    }
  const float a = m0.x, g = m0.y;
  const float3 v = m1.xyz;
  const float aa = m0.z - a * a + p0, ag = m0.w - a * g, gg = m1.w - g * g + p1;
  const float3 av = m2.xyz - a * v, gv = m3.xyz - g * v;
  const float det = max(aa * gg - ag * ag, 1e-9f);
  const float3 k1 = (gg * av - ag * gv) / det, k2 = (aa * gv - ag * av) / det;
  u0[id.xy] = float4(k1, a);
  u1[id.xy] = float4(k2, g);
  u2[id.xy] = float4(v - k1 * a - k2 * g, 0.f);
}
