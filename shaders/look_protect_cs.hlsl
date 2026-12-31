#include "vk_common.hlsli"

cbuffer ProtectConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint reserved0;
  uint reserved1;
};

Texture2D<float4> change_texture : register(t0);
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> protect_texture : register(u0);

static const uint TILE_DIM = 12u;  // 8x8 group + 2-pixel apron on each side
groupshared float2 s_tile[TILE_DIM][TILE_DIM];  // (C.x, C.w)

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group_id : SV_GroupID, uint3 group_thread_id : SV_GroupThreadID) {
  const int2 max_coord = int2(max(image_width, 1u), max(image_height, 1u)) - 1;
  const int2 group_origin = int2(group_id.xy) * 8 - 2;
  const uint linear_id = group_thread_id.y * 8u + group_thread_id.x;
  for (uint idx = linear_id; idx < TILE_DIM * TILE_DIM; idx += 64u) {
    const uint ty = idx / TILE_DIM;
    const uint tx = idx - ty * TILE_DIM;
    const int2 coord = clamp(group_origin + int2(tx, ty), int2(0, 0), max_coord);
    const float4 sample_c = change_texture.Load(int3(coord, 0));
    s_tile[ty][tx] = float2(sample_c.x, sample_c.w);
  }
  GroupMemoryBarrierWithGroupSync();

  if (id.x >= image_width || id.y >= image_height) return;

  const uint cx = group_thread_id.x + 2u;
  const uint cy = group_thread_id.y + 2u;
  const float center_i = s_tile[cy][cx].y;

  float sum_di = 0.f;
  float sum_di2 = 0.f;
  float sum_w = 0.f;
  float sum_wp = 0.f;
  [unroll] for (int dy = -2; dy <= 2; ++dy) {
    [unroll] for (int dx = -2; dx <= 2; ++dx) {
      const float2 tap = s_tile[int(cy) + dy][int(cx) + dx];
      const float di = tap.y - center_i;
      const float di2 = di * di;
      sum_di += di;
      sum_di2 += di2;
      const float wb = 1.f / (1.f + di2 * (4.08163f + di2 * 8.33f));
      sum_w += wb;
      sum_wp += wb * tap.x;
    }
  }
  const float mean_di = sum_di * (1.f / 25.f);
  const float mean_i = center_i + mean_di;
  const float var_i = max(sum_di2 * (1.f / 25.f) - mean_di * mean_di, 0.f);
  const float edge_contrast = saturate(var_i * 4.5f);
  const float bilat_a = sum_wp / max(sum_w, 1e-5f);
  protect_texture[id.xy] = float4(bilat_a, mean_i, edge_contrast, 0.f);
}
