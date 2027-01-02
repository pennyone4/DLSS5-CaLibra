Texture2D<float4> t0 : register(t0);
RWTexture2D<float4> u0 : register(u0);
cbuffer C : register(b0) { uint w; uint h; }

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= w || id.y >= h) return;
  uint2 src; t0.GetDimensions(src.x, src.y);
  const float2 r = float2(src) / float2(w, h);
  const float2 center = (float2(id.xy) + .5f) * r - .5f;
  const int2 first = max(int2(floor(center - r)), int2(0, 0)), last = min(int2(ceil(center + r)), int2(src) - 1);
  float4 sum = 0.f; float total = 0.f;
  [loop] for (int y = first.y; y <= min(last.y, first.y + 7); ++y) {
    const float wy = max(0.f, 1.f - abs(float(y) - center.y) / r.y);
    [loop] for (int x = first.x; x <= min(last.x, first.x + 7); ++x) {
      const float k = wy * max(0.f, 1.f - abs(float(x) - center.x) / r.x);
      sum += k * t0.Load(int3(x, y, 0)); total += k;
    }
  }
  u0[id.xy] = sum / max(total, 1e-6f);
}
