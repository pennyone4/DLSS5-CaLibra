#include "change_common.hlsli"

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
RWTexture2D<float4> u0 : register(u0);
RWTexture2D<float> r1 : register(u1);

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
  uint2 src;
  t0.GetDimensions(src.x, src.y);
  const float2 r = float2(src) / float2(w, h);
  const float2 center = (float2(id.xy) + .5f) * r - .5f;
  const int2 first = max(int2(floor(center - r)), int2(0, 0)), last = min(int2(ceil(center + r)), int2(src) - 1);
  float3 sum = 0.f;
  float low = 0.f, total = 0.f;
  [loop] for (int y = first.y; y <= min(last.y, first.y + 7); ++y) {
    const float wy = max(0.f, 1.f - abs(float(y) - center.y) / r.y);
    [loop] for (int x = first.x; x <= min(last.x, first.x + 7); ++x) {
      const float k = wy * max(0.f, 1.f - abs(float(x) - center.x) / r.x);
      if (k <= 0.f) continue;
      const float3 c = SrgbDecode(t0.Load(int3(x, y, 0)).rgb);
      sum += k * (all(isfinite(c)) ? c : 0.f);
      const float l = Luminance(SrgbDecode(t1.Load(int3(x, y, 0)).rgb));
      low += k * (isfinite(l) ? max(l, 0.f) : 0.f);
      total += k;
    }
  }
  const float3 model = SrgbEncode(sum / max(total, 1e-6f));
  u0[id.xy] = float4(model, 1.f);
  r1[id.xy] = Guide(model) - log2(low / max(total, 1e-6f) + ChangeEpsilon(SRGB));
}
