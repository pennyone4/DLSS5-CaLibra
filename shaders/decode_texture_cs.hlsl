#include "decode_texture.hlsli"

RWTexture2D<float4> target_texture : register(u0);

// NR's result with source clarity into a region of a UAV target.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= width || id.y >= height) return;
  target_texture[uint2(origin_x, origin_y) + id.xy] = DecodeTexturePixel(id.xy);
}
