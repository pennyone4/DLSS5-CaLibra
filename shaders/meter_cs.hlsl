#include "change_common.hlsli"
#include "vk_common.hlsli"

cbuffer MeterConstants : register(b0) {
  uint encoding;
  uint primaries;
  float input_scale;
  uint source_x;         // the region the encode reads
  uint source_y;
  uint source_width;
  uint source_height;
  uint snap;             // jump to the target: new exposure state or a changed metering basis
  uint smooth;           // ExposureAdapt: 0 Off (the target every frame), 1 Smooth
  float brighter_rate;   // stops per second toward a darker exposure
  float darker_rate;     // stops per second toward a brighter exposure
  float frame_seconds;   // Δt, or FIRST_FRAME_SECONDS on a new state
  uint probe;            // write texel (1, 0)
  uint has_game_texture;  // the game's ExposureTexture is bound at t2
  float game_factor;     // DLSS.Exposure.Scale ÷ DLSS.Pre.Exposure
  float game_weight;
  float jump_follow_stops;  // anchor jump threshold in stops; 0 = off
};

// On Vulkan's After DLSS the source is DLSS's output, read in place from its storage view (u2), as the encode reads it.
#if CALIBRA_VK_SOURCE_STORAGE
CALIBRA_IMAGE_FORMAT(CALIBRA_VK_TARGET_FORMAT) RWTexture2D<float4> source_texture : register(u2);
#define CALIBRA_LOAD_SOURCE(pixel) source_texture[uint2(pixel)]
#else
Texture2D<float4> source_texture : register(t0);
#define CALIBRA_LOAD_SOURCE(pixel) source_texture.Load(int3((pixel), 0))
#endif
CALIBRA_IMAGE_FORMAT("rgba32f") RWTexture2D<float4> state_texture : register(u0);  // Texel 0: (2^E, E, the last anchor, flags)
Texture2D<float> exposure_texture : register(t2);  // the game's exposure, as the encode binds it

static const uint BINS = 96u;
static const float LOW_STOPS = -16.f;
static const float BIN_STOPS = 0.25f;
static const uint GRID_WIDTH = 64u;
static const uint GRID_HEIGHT = 36u;
static const uint THREADS = 256u;
static const uint ZONE_COLS = 4u;
static const uint ZONE_ROWS = 2u;
static const uint ZONES = ZONE_COLS * ZONE_ROWS;
static const float ZONE_SAMPLES = float((GRID_WIDTH / ZONE_COLS) * (GRID_HEIGHT / ZONE_ROWS));
static const float ZONE_FIXED_SCALE = 256.f;
static const float TARGET_LIMIT = 10.f;
static const float DEADBAND = 0.1f;
static const float SCENE_CUT_STOPS = 2.5f;
static const float SPATIAL_CUT_STOPS = 2.25f;
static const float STRUCT_CUT_STOPS = 1.75f;
static const float BLACK_EXIT_CUT_STOPS = -8.f;
static const float NEAR_BLACK_ANCHOR_STOPS = -12.f;
static const float FIRST_FRAME_SECONDS = -1.f;
static const float MIDDLE_GREY = 0.18f;

groupshared uint g_bins[BINS];
groupshared int g_zone_sum[ZONES];

[numthreads(256, 1, 1)]
void main(uint3 group_thread : SV_GroupThreadID) {
  if (group_thread.x < BINS) {
    g_bins[group_thread.x] = 0u;
  }
  if (group_thread.x < ZONES) {
    g_zone_sum[group_thread.x] = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  // THREADS is a multiple of GRID_WIDTH. Each lane stays in the same zone column,
  // so it can accumulate both zone rows locally and issue two shared adds in total.
  const uint cell_x = group_thread.x % GRID_WIDTH;
  const uint zone_col = cell_x / (GRID_WIDTH / ZONE_COLS);
  int top_sum = 0;
  int bottom_sum = 0;
  const uint2 region = uint2(source_width, source_height);
  for (uint cell = group_thread.x; cell < GRID_WIDTH * GRID_HEIGHT; cell += THREADS) {
    const uint cell_y = cell / GRID_WIDTH;
    const float2 grid = (float2(cell_x, cell_y) + 0.5f) / float2(GRID_WIDTH, GRID_HEIGHT);
    const uint2 texel = uint2(source_x, source_y) + min(uint2(grid * float2(region)), region - 1u);
    const float3 light = LinearLight(encoding, primaries, CALIBRA_LOAD_SOURCE(texel).rgb, input_scale);
    const float stops = log2(max(Luminance(light), 0.f) + exp2(LOW_STOPS));
    const uint bin = min(uint(max((stops - LOW_STOPS) / BIN_STOPS, 0.f)), BINS - 1u);
    InterlockedAdd(g_bins[bin], 1u);
    // At most 288 samples per zone, each clamped to ±4096 in fixed point.
    const int quantized_stops = int(round((isnan(stops) ? LOW_STOPS : clamp(stops, LOW_STOPS, 16.f)) * ZONE_FIXED_SCALE));
    if (cell_y < GRID_HEIGHT / ZONE_ROWS) {
      top_sum += quantized_stops;
    } else {
      bottom_sum += quantized_stops;
    }
  }
  InterlockedAdd(g_zone_sum[zone_col], top_sum);
  InterlockedAdd(g_zone_sum[ZONE_COLS + zone_col], bottom_sum);
  GroupMemoryBarrierWithGroupSync();
  if (group_thread.x != 0u) return;
  uint total = 0u;
  for (uint counted = 0u; counted < BINS; ++counted) {
    total += g_bins[counted];
  }
  const float low = 0.4f * float(total);
  const float high = 0.9f * float(total);
  float below = 0.f;
  float sum = 0.f;
  for (uint bin_index = 0u; bin_index < BINS; ++bin_index) {
    const float count = float(g_bins[bin_index]);
    sum += max(min(below + count, high) - max(below, low), 0.f) * (LOW_STOPS + (float(bin_index) + 0.5f) * BIN_STOPS);
    below += count;
  }
  const float anchor = (total > 0u ? sum / (high - low) : log2(MIDDLE_GREY));
  const float target = clamp(log2(MIDDLE_GREY) - anchor, -TARGET_LIMIT, TARGET_LIMIT);
  // A new texture has no exposure history. A later snap may still need that history during black.
  float4 previous = 0.f;
  if (frame_seconds != FIRST_FRAME_SECONDS) {
    previous = state_texture[uint2(0, 0)];
  }
  const bool was_set = (previous.w > 0.5f && all(isfinite(previous)));
  const bool near_black = (anchor < NEAR_BLACK_ANCHOR_STOPS);
  const bool prev_near_black = (was_set && previous.z < NEAR_BLACK_ANCHOR_STOPS);
  const bool anchor_cut = !prev_near_black && abs(anchor - previous.z) > SCENE_CUT_STOPS;
  float exposure = (was_set ? previous.y : 0.f);
  if (!near_black) {
    if (snap != 0u || !was_set || smooth == 0u || anchor_cut) {
      exposure = target;
    } else {
      const float moved = anchor - previous.z;
      if (jump_follow_stops > 0.f && !prev_near_black && abs(moved) > jump_follow_stops) {
        const float scale = (probe != 0u && game_weight < 1.f) ? (1.f / (1.f - game_weight)) : 1.f;
        exposure = clamp(exposure - moved * scale, -TARGET_LIMIT, TARGET_LIMIT);
      }
      if (abs(target - exposure) > DEADBAND) {
        const float seconds = clamp(frame_seconds, 0.001f, 0.1f);
        exposure += clamp(target - exposure, -brighter_rate * seconds, darker_rate * seconds);
      }
    }
  }
  // Here x is what the encode and the decode multiply by; y stays the governor's E, which the next frame moves on from.
  float multiplier_stops = exposure;
  if (probe != 0u) {
    // (the game's texel, its factor, what the encode would multiply by, the meter's target in stops).
    const float texel = (has_game_texture != 0u ? exposure_texture.Load(int3(0, 0, 0)) : 1.f);
    const float game = GameExposure(has_game_texture, texel, game_factor);
    state_texture[uint2(1, 0)] = float4(texel, game_factor, game, target);
    // Blend: game + w · (E − game) in stops, written as E + (1 − w) · (game − E). GameExposure is finite and positive.
    multiplier_stops += game_weight * (log2(game) - exposure);
  }
  const float inv_zone = 1.f / (ZONE_SAMPLES * ZONE_FIXED_SCALE);
  const float4 zone_top = float4(g_zone_sum[0], g_zone_sum[1], g_zone_sum[2], g_zone_sum[3]) * inv_zone;
  const float4 zone_bot = float4(g_zone_sum[4], g_zone_sum[5], g_zone_sum[6], g_zone_sum[7]) * inv_zone;
  bool silent_cut = false;
  if (snap == 0u && was_set && !near_black) {
    if (prev_near_black) {
      silent_cut = anchor > BLACK_EXIT_CUT_STOPS;
    } else if (anchor_cut) {
      silent_cut = true;
    } else {
      const float4 prev_top = state_texture[uint2(2, 0)];
      const float4 prev_bot = state_texture[uint2(3, 0)];
      if (all(isfinite(prev_top)) && all(isfinite(prev_bot))) {
        const float4 ones = float4(1.f, 1.f, 1.f, 1.f);
        const float4 top_delta = zone_top - prev_top;
        const float4 bot_delta = zone_bot - prev_bot;
        const float spatial_mad = (dot(abs(top_delta), ones) + dot(abs(bot_delta), ones)) * 0.125f;
        const float mean_delta = (dot(top_delta, ones) + dot(bot_delta, ones)) * 0.125f;
        const float struct_mad = (dot(abs(top_delta - mean_delta), ones) +
                                  dot(abs(bot_delta - mean_delta), ones)) * 0.125f;
        silent_cut = spatial_mad > SPATIAL_CUT_STOPS || struct_mad > STRUCT_CUT_STOPS;
      }
    }
  }
  const float set_flag = (near_black && !was_set) ? 0.f : (silent_cut ? 2.f : 1.f);
  state_texture[uint2(0, 0)] = float4(exp2(multiplier_stops), exposure, anchor, set_flag);
  state_texture[uint2(2, 0)] = zone_top;
  state_texture[uint2(3, 0)] = zone_bot;
}
