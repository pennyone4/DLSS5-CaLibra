Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);
Texture2D<float4> t5 : register(t5);
Texture2D<float4> t6 : register(t6);
RWTexture2D<float4> u0 : register(u0);
RWTexture2D<float4> u1 : register(u1);
RWTexture2D<float4> u2 : register(u2);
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

static const float G5[3] = {.402620f, .244201f, .054489f};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= w || id.y >= h) return;
  float4 a = 0.f, b = 0.f, c = 0.f;
  [unroll] for (int y = -2; y <= 2; ++y)
    [unroll] for (int x = -2; x <= 2; ++x) {
      const int3 q = int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(w, h) - 1), 0);
      const float k = G5[abs(x)] * G5[abs(y)];
      a += k * t0.Load(q);
      b += k * t1.Load(q);
      c += k * t2.Load(q);
    }
  const float2 uv0 = (float2(id.xy) + .5f) / float2(w, h);
  uint2 ms;
  t6.GetDimensions(ms.x, ms.y);
  const float2 uv = uv0 + t6.SampleLevel(linear_clamp, uv0, 0).xy / float2(ms);
  const float keep = ((flags & 1u) != 0u || any(uv < 0.f) || any(uv > 1.f)) ? 0.f : p0;
  if (keep > 0.f) {
    const float3 ha = t3.SampleLevel(linear_clamp, uv, 0).xyz, hb = t4.SampleLevel(linear_clamp, uv, 0).xyz;
    float3 hc = t5.SampleLevel(linear_clamp, uv, 0).xyz;
    const float3 gap = (ha * a.w + hb * b.w + hc) - (a.xyz * a.w + b.xyz * b.w + c.xyz), limit = float3(p1, p2, p2);
    hc += clamp(gap, -limit, limit) - gap;
    if (all(isfinite(ha + hb + hc))) {
      a.xyz = lerp(a.xyz, ha, keep);
      b.xyz = lerp(b.xyz, hb, keep);
      c.xyz = lerp(c.xyz, hc, keep);
    }
  }
  u0[id.xy] = a;
  u1[id.xy] = b;
  u2[id.xy] = c;
}
