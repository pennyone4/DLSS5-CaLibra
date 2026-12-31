#include "../src/color/shader_values.h"
#include "look_common.hlsli"
#include "vk_common.hlsli"

cbuffer SunlitConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint levels;
  uint flags;           // CALIBRA_SUNLIT_FLAG_*
  float frame_seconds;
  float lift_scale;
  uint edge_level;      // look::SunlitEdgeLevel: where the edges are counted
};

Texture2D<float2> basis_texture : register(t1);  // NR's input chroma
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> gauss_atlas : register(u0);

static const uint THREADS = 256u;
static const uint COLUMNS = CALIBRA_SUNLIT_COLUMNS;
static const uint STRIP = 8u;       // columns left out at a time, 40% of the width
static const uint SETS = 8u;        // 0: every column; k: without columns 2(k-1) .. 2(k-1)+7
static const uint BINS = 48u;
static const float LOW_STOPS = -9.f;  // darker cells are letterbox bars
static const float BIN_STOPS = 0.25f;
static const float FIXED = 4096.f;
static const uint EDGE_TEXEL = 4u;  // the first column's count, after the state

groupshared uint g_count[COLUMNS * BINS];
groupshared int g_change[COLUMNS * BINS];
groupshared float2 g_set[SETS * BINS];  // cells and summed change of one set
groupshared float3 g_lit[SETS * BINS];  // for a dark cell of this bin: brighter cells, their mean change, how much brighter
groupshared int g_total[SETS * 4u];     // weight, how much brighter, brighter share, change (set 0) of the lifted dark cells
groupshared int g_guide;
groupshared uint g_edge;                // edges of real shadows in this group's column
groupshared int g_shift;                // summed guide less the remembered view's
groupshared uint g_moved;               // cells that no longer look like the remembered view
groupshared bool g_view;                // remember this view instead

bool LeftOut(uint set, uint column) {
  const uint first = (set - 1u) * 2u;
  return set != 0u && column >= first && column < first + STRIP;
}

// (change, guide) of cell `cell`; false for a cell that does not count.
bool Cell(uint cell, uint2 size, uint base, out float2 value, out uint column, out uint bin) {
  const uint2 at = uint2(cell % size.x, cell / size.x);
  value = gauss_atlas[uint2(base + at.x, at.y)].xw;
  column = at.x * COLUMNS / size.x;
  bin = 0u;
  if (!all(isfinite(value)) || value.y < LOW_STOPS) return false;
  value.x = clamp(value.x, -4.f, 4.f);
  bin = min(uint((value.y - LOW_STOPS) / BIN_STOPS), BINS - 1u);
  return true;
}

// The mean input chroma of a cell of `level`, from four of its pixels.
float2 CellHue(uint2 cell, uint level, uint2 image) {
  const uint low = (1u << level) >> 2u;
  const uint high = (1u << level) - 1u - low;
  const uint2 at = cell << level;
  const uint2 last = image - 1u;
  return 0.25f * (basis_texture.Load(int3(min(at + low, last), 0)) + basis_texture.Load(int3(min(at + high, last), 0))
                  + basis_texture.Load(int3(min(at + uint2(low, high), last), 0)) + basis_texture.Load(int3(min(at + uint2(high, low), last), 0)));
}

// A cell's guide less the remembered view's; far apart where either is not finite.
float Shift(uint cell, uint2 size, uint base, uint2 key) {
  const uint2 at = uint2(cell % size.x, cell / size.x);
  const float shift = max(gauss_atlas[uint2(base + at.x, at.y)].w, LOW_STOPS) - gauss_atlas[key + at].x;
  return (isfinite(shift) ? clamp(shift, -16.f, 16.f) : 16.f);
}

// Counts the edges of real shadows in one column of the finer level, every other row and fifth column of cells, per thousand of all the places looked
// at and as if the level had CALIBRA_SUNLIT_EDGE_ROWS rows, into the texel `column` after the state.
void CountEdges(uint lane, uint column, uint2 image) {
  if (lane == 0u) g_edge = 0u;
  GroupMemoryBarrierWithGroupSync();
  const uint fine = edge_level;
  const uint2 size = LevelSize(image, fine);
  const uint base = LevelOffset(image, fine);
  const uint2 apart = uint2(CALIBRA_SUNLIT_EDGE_APART, 2u);
  const uint2 span = (size - CALIBRA_SUNLIT_EDGE_STEP + apart - 1u) / apart;
  // The x looked at with x * COLUMNS / size.x == column.
  const uint first = ((column * size.x + COLUMNS - 1u) / COLUMNS + apart.x - 1u) / apart.x;
  const uint last = min((((column + 1u) * size.x + COLUMNS - 1u) / COLUMNS + apart.x - 1u) / apart.x, span.x);
  const uint width = last - min(first, last);
  float edges = 0.f;
  for (uint i = lane; i < width * span.y; i += THREADS) {
    const uint2 at = apart * uint2(first + i % width, i / width);
    const float2 here = gauss_atlas[uint2(base + at.x, at.y)].xw;
    [unroll] for (uint axis = 0u; axis < 2u; ++axis) {
      const uint2 next = at + (axis == 0u ? uint2(CALIBRA_SUNLIT_EDGE_STEP, 0u) : uint2(0u, CALIBRA_SUNLIT_EDGE_STEP));
      const float2 there = gauss_atlas[uint2(base + next.x, next.y)].xw;
      const float rise = there.y - here.y;
      const float w = smoothstep(0.4f, 1.f, abs(rise)) * smoothstep(0.1f * lift_scale, 0.3f * lift_scale, (here.x - there.x) * sign(rise));
      [branch] if (w > 0.f && min(here.y, there.y) >= LOW_STOPS) {
        const float2 hue = CellHue(at, fine, image) - CellHue(next, fine, image);
        edges += w * (1.f - smoothstep(0.02f, 0.06f, sqrt(dot(hue, hue))));
      }
    }
  }
  if (edges > 0.f) InterlockedAdd(g_edge, uint(round(edges * 1024.f)));
  GroupMemoryBarrierWithGroupSync();
  if (lane != 0u) return;
  const float share = float(g_edge) * (1000.f / 1024.f / CALIBRA_SUNLIT_EDGE_ROWS) * float(size.y) / float(2u * span.x * span.y);
  const float coarse = f16tof32(f32tof16(share));
  gauss_atlas[SunlitTexel(image) + uint2(EDGE_TEXEL + column, 0u)] = float4(coarse, share - coarse, 0.f, 0.f);
}

[numthreads(256, 1, 1)]
void main(uint lane : SV_GroupIndex, uint3 group : SV_GroupID) {
  const uint2 image = uint2(image_width, image_height);
  if ((flags & CALIBRA_SUNLIT_FLAG_EDGES) != 0u) {
    if (group.x < COLUMNS) CountEdges(lane, group.x, image);
    return;
  }
  const uint level = levels - 3u;
  const uint2 size = LevelSize(image, level);
  const uint base = LevelOffset(image, level);
  const uint cells = size.x * size.y;
  const uint2 key = SunlitKeyTexel(image);
  uint i;
  for (i = lane; i < COLUMNS * BINS; i += THREADS) {
    g_count[i] = 0u;
    g_change[i] = 0;
  }
  if (lane < SETS * 4u) g_total[lane] = 0;
  if (lane == 0u) {
    g_guide = 0;
    g_shift = 0;
    g_moved = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  float2 value;
  uint column;
  uint bin;
  int shift = 0;
  for (i = lane; i < cells; i += THREADS) {
    shift += int(round(Shift(i, size, base, key) * 1024.f));
    if (!Cell(i, size, base, value, column, bin)) continue;
    InterlockedAdd(g_count[column * BINS + bin], 1u);
    InterlockedAdd(g_change[column * BINS + bin], int(round(value.x * 1024.f)));
  }
  InterlockedAdd(g_shift, shift);
  GroupMemoryBarrierWithGroupSync();
  for (i = lane; i < SETS * BINS; i += THREADS) {
    float2 sum = float2(0.f, 0.f);
    for (uint c = 0u; c < COLUMNS; ++c) {
      if (!LeftOut(i / BINS, c)) sum += float2(g_count[c * BINS + i % BINS], float(g_change[c * BINS + i % BINS]) / 1024.f);
    }
    g_set[i] = sum;
  }
  GroupMemoryBarrierWithGroupSync();
  for (i = lane; i < SETS * BINS; i += THREADS) {
    const uint own = i % BINS;
    float3 sum = float3(0.f, 0.f, 0.f);
    float all_cells = 0.f;
    for (uint b = 0u; b < BINS; ++b) {
      const float2 other = g_set[i - own + b];
      all_cells += other.x;
      if (b <= own) continue;
      const float rise = float(b - own) * BIN_STOPS;
      sum += smoothstep(0.3f, 1.2f, rise) * float3(other, other.x * rise);
    }
    const float inverse = 1.f / max(sum.x, 1e-6f);
    g_lit[i] = float3(sum.x / max(all_cells, 1.f), sum.y * inverse, sum.z * inverse);
  }
  GroupMemoryBarrierWithGroupSync();
  float4 mine[SETS];
  float guide = 0.f;
  float moved = 0.f;
  const float mean_shift = float(g_shift) / 1024.f / float(cells);
  uint k;
  [unroll] for (k = 0u; k < SETS; ++k) mine[k] = float4(0.f, 0.f, 0.f, 0.f);
  for (i = lane; i < cells; i += THREADS) {
    moved += smoothstep(0.2f, 0.5f, abs(Shift(i, size, base, key) - mean_shift));
    if (!Cell(i, size, base, value, column, bin)) continue;
    for (k = 0u; k < SETS; ++k) {
      const float3 lit = g_lit[k * BINS + bin];
      if (LeftOut(k, column) || lit.x <= 0.f) continue;
      const float w = smoothstep(0.03f, 0.25f, value.x - lit.y) * smoothstep(0.05f, 0.2f, value.x);
      mine[k] += w * float4(1.f, lit.z, lit.x, lit.y);
      if (k == 0u) guide += w * (value.y + lit.z);
    }
  }
  [unroll] for (k = 0u; k < SETS; ++k) {
    [unroll] for (uint part = 0u; part < 4u; ++part) InterlockedAdd(g_total[k * 4u + part], int(round(mine[k][part] * FIXED)));
  }
  InterlockedAdd(g_guide, int(round(guide * FIXED)));
  InterlockedAdd(g_moved, uint(round(moved * 1024.f)));

  GroupMemoryBarrierWithGroupSync();

  if (lane == 0u) {
    // How much brighter the lit cells are without each strip, less a share of what leaving it out cost: most of the light sitting
    // in one strip is what a figure looks like.
    const float whole = float(g_total[1]) / max(float(g_total[0]), 1.f);
    float least = 1e6f;
    [unroll] for (k = 1u; k < SETS; ++k) {
      const float weight = max(float(g_total[k * 4u]), 1.f);
      const float rest = float(g_total[k * 4u + 1u]) / weight * smoothstep(0.02f, 0.06f, float(g_total[k * 4u + 2u]) / weight);
      least = min(least, rest - CALIBRA_SUNLIT_LEAN * max(whole - rest, 0.f));
    }
    const float world = smoothstep(CALIBRA_SUNLIT_WORLD_START, CALIBRA_SUNLIT_WORLD_END, least);
    const bool seen = (g_total[0] > int(FIXED));
    const float2 lit_now = float2(g_total[3], g_guide) / max(float(g_total[0]), 1.f);

    // Edges of real shadows, without the fullest columns.
    const uint2 at = SunlitTexel(image);
    float edges = 0.f;
    float fullest[CALIBRA_SUNLIT_EDGE_DROP];  // in falling order
    uint c;
    [unroll] for (c = 0u; c < CALIBRA_SUNLIT_EDGE_DROP; ++c) fullest[c] = 0.f;
    [unroll] for (c = 0u; c < COLUMNS; ++c) {
      const float2 stored = gauss_atlas[at + uint2(EDGE_TEXEL + c, 0u)].xy;
      float value_here = stored.x + stored.y;
      [unroll] for (uint rank = 0u; rank < CALIBRA_SUNLIT_EDGE_DROP; ++rank) {  // the smaller of the two moves on
        const float larger = max(value_here, fullest[rank]);
        value_here = min(value_here, fullest[rank]);
        fullest[rank] = larger;
      }
      edges += value_here;
    }
    const float sun = smoothstep(CALIBRA_SUNLIT_EDGE_START, CALIBRA_SUNLIT_EDGE_END, edges);
    const float plain = smoothstep(CALIBRA_SUNLIT_PLAIN_START, CALIBRA_SUNLIT_PLAIN_END, edges);
    float4 state[2];
    bool usable = ((flags & CALIBRA_SUNLIT_FLAG_RESET) == 0u);
    uint t;
    // Half floats alone would stop a slow change at a high frame rate, so each value is kept in two of them.
    [unroll] for (t = 0u; t < 2u; ++t) {
      state[t] = gauss_atlas[at + uint2(t, 0u)] + gauss_atlas[at + uint2(t + 2u, 0u)];
      usable = usable && all(isfinite(state[t]));
    }
    const float dt = clamp(frame_seconds, 0.f, 0.5f);
    const float quick = 1.f - exp(-dt / CALIBRA_SUNLIT_RISE_SECONDS);
    const float ease = 1.f - exp(-dt / CALIBRA_SUNLIT_EASE_SECONDS);
    g_view = !usable || float(g_moved) / 1024.f > CALIBRA_SUNLIT_VIEW_CHANGED * float(cells);
    if (usable) {
      // After a cut everything but the memory is this frame's at once: the picture is a new one anyway.
      const bool cut = ((flags & CALIBRA_SUNLIT_FLAG_CUT) != 0u);
      state[1].z += (cut ? 1.f : ease) * (sun - state[1].z);
      const float steady = smoothstep(CALIBRA_SUNLIT_STEADY_START, CALIBRA_SUNLIT_STEADY_END, state[1].z);
      state[1].x = max(state[1].x + quick * sun * steady * (1.f - state[1].x) - (g_view ? 1.f / CALIBRA_SUNLIT_VIEWS : 0.f), 0.f);
      if (cut) state[1].x = max(state[1].x, sun);
      const float share = smoothstep(0.f, CALIBRA_SUNLIT_FADE, state[1].x);
      state[0].x += (cut ? 1.f : ease) * (share - state[0].x);
      state[0].y += (cut ? 1.f : ease) * (world - state[0].y);
      state[1].y += (cut ? 1.f : ease) * (plain - state[1].y);
      if (seen) state[0].zw += (cut ? 1.f : ease) * (lit_now - state[0].zw);
    } else {
      state[1] = float4(sun, plain, sun, 0.f);
      state[0] = float4(smoothstep(0.f, CALIBRA_SUNLIT_FADE, sun), world, (seen ? lit_now : float2(0.f, LOW_STOPS)));
    }
    [unroll] for (t = 0u; t < 2u; ++t) {
      const float4 coarse = f16tof32(f32tof16(state[t]));
      gauss_atlas[at + uint2(t, 0u)] = coarse;
      gauss_atlas[at + uint2(t + 2u, 0u)] = state[t] - coarse;
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (!g_view) return;
  for (i = lane; i < cells; i += THREADS) {
    const uint2 at = uint2(i % size.x, i / size.x);
    const float now = gauss_atlas[uint2(base + at.x, at.y)].w;
    gauss_atlas[key + at] = float4((isfinite(now) ? max(now, LOW_STOPS) : LOW_STOPS), 0.f, 0.f, 0.f);
  }
}
