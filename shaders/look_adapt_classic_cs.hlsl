#include "change_common.hlsli"

#ifndef CALIBRA_ADAPT_CLASSIC_PASS
#define CALIBRA_ADAPT_CLASSIC_PASS 0
#endif

static const uint ADAPT_CLASSIC_FLAG_TURN = 1u;
static const uint ADAPT_CLASSIC_FLAG_CLEAR_LATCH = 2u;

static const uint ADAPT_CELLS_X = 24u;
static const uint ADAPT_CELLS_Y = 15u;
static const uint ADAPT_CELL_COUNT = 360u;
static const float ADAPT_DARK_FLOOR = -11.f;
static const float ADAPT_LINE = 0.19f;
static const float ADAPT_CUT_HOLD = 3.f;   // two safe turns bring it to 1, and it then lets go over ten frames
static const float ADAPT_CUT_FADE = 0.1f;
static const float ADAPT_CUT_POWER = 0.8f;  // memory carried over a cut overshoots, and its level has to do until the next turn

cbuffer AdaptClassic : register(b0) {
  uint2 size;
  uint flags;
  float share;
};

#if CALIBRA_ADAPT_CLASSIC_PASS == 0

Texture2D<float4> inputA : register(t0);
Texture2D<float4> edit : register(t1);
RWTexture2D<float2> current_grid : register(u0);  // (guide, edit)

groupshared float2 sums[256];

float Guide(float3 model) {
  return log2(max(Luminance(SrgbDecode(model)), 0.f) + HDR_EPSILON);
}

[numthreads(16, 16, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  const uint2 cells = uint2(ADAPT_CELLS_X, ADAPT_CELLS_Y);
  const uint2 lo = group.xy * size / cells;
  const uint2 hi = (group.xy + 1u) * size / cells;
  const float dark_guide = log2(HDR_EPSILON);
  float2 sum = float2(0.f, 0.f);
  for (uint y = lo.y + thread.y; y < hi.y; y += 16u) {
    for (uint x = lo.x + thread.x; x < hi.x; x += 16u) {
      const uint2 p = uint2(x, y);
      const float3 in_rgb = inputA[p].rgb;
      const bool in_ok = all(isfinite(in_rgb));
      const float a = in_ok ? Guide(in_rgb) : dark_guide;
      const float3 edit_rgb = edit[p].rgb;
      const float d = (in_ok && all(isfinite(edit_rgb))) ? clamp(Guide(edit_rgb) - a, -3.f, 3.f) : 0.f;
      sum += float2(a, d);
    }
  }
  sums[lane] = sum;
  [unroll] for (uint stride = 128u; stride > 0u; stride >>= 1u) {
    GroupMemoryBarrierWithGroupSync();
    if (lane < stride) sums[lane] += sums[lane + stride];
  }
  if (lane == 0u) {
    const uint count = (hi.x > lo.x && hi.y > lo.y) ? ((hi.x - lo.x) * (hi.y - lo.y)) : 0u;
    const float2 mean = (count > 0u) ? (sums[0] / float(count)) : float2(dark_guide, 0.f);
    current_grid[group.xy] = float2(isfinite(mean.x) ? mean.x : dark_guide, isfinite(mean.y) ? mean.y : 0.f);
  }
}

#elif CALIBRA_ADAPT_CLASSIC_PASS == 1

Texture2D<float2> current_grid : register(t0);
Texture2D<float2> previous_grid : register(t1);  // the frame before's
RWTexture2D<float2> corr_grid : register(u0);    // (corr, 0)
// 24x31 R32F. Row 0: alarm, first_hit, dev, hold. Rows 1-15 and 16-30: the reference's guide and edit.
RWTexture2D<float> state_tex : register(u1);

groupshared float4 s_reduce[256];
groupshared float s_change[256];
groupshared float s_corr[ADAPT_CELL_COUNT];
groupshared float4 s_params;  // alpha, reduce, held, 1 where this frame becomes the reference

float Smooth(float x) {
  const float a = saturate(x);
  return a * a * (3.f - 2.f * a);
}

float Rms(float sum) {
  const float value = sqrt(max(sum, 0.f) / float(ADAPT_CELL_COUNT));
  return isfinite(value) ? value : 0.f;
}

uint2 Cell(uint idx) {
  return uint2(idx % ADAPT_CELLS_X, idx / ADAPT_CELLS_X);
}

float Corr(int x, int y) {
  return s_corr[uint(clamp(y, 0, int(ADAPT_CELLS_Y) - 1)) * ADAPT_CELLS_X + uint(clamp(x, 0, int(ADAPT_CELLS_X) - 1))];
}

// The bilinear reading of PASS 2 blurs the grid by 1/8, 3/4, 1/8 a side. Adding the difference once makes a cell's mean land on its value.
float Unblurred(int x, int y) {
  const float middle = 0.125f * (Corr(x - 1, y) + Corr(x + 1, y)) + 0.75f * Corr(x, y);
  const float above = 0.125f * (Corr(x - 1, y - 1) + Corr(x + 1, y - 1)) + 0.75f * Corr(x, y - 1);
  const float below = 0.125f * (Corr(x - 1, y + 1) + Corr(x + 1, y + 1)) + 0.75f * Corr(x, y + 1);
  return 2.f * Corr(x, y) - (0.125f * (above + below) + 0.75f * middle);
}

float2 Reference(uint2 cell, bool turn) {
  if (turn) return previous_grid.Load(int3(cell, 0));
  return float2(state_tex[cell + uint2(0u, 1u)], state_tex[cell + uint2(0u, 1u + ADAPT_CELLS_Y)]);
}

[numthreads(256, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  const bool turn = (flags & ADAPT_CLASSIC_FLAG_TURN) != 0u;
  const bool clear_latch = (flags & ADAPT_CLASSIC_FLAG_CLEAR_LATCH) != 0u;

  float4 local = float4(0.f, 0.f, 0.f, 0.f);
  float change = 0.f;
  float2 against[2] = {float2(0.f, 0.f), float2(0.f, 0.f)};
  [unroll] for (uint pass = 0u; pass < 2u; ++pass) {
    const uint idx = lane + pass * 256u;
    if (idx < ADAPT_CELL_COUNT) {
      const float2 cur = current_grid.Load(int3(Cell(idx), 0));
      const float2 refv = Reference(Cell(idx), turn);
      against[pass] = refv;
      const bool valid = (cur.x >= ADAPT_DARK_FLOOR) && (refv.x >= ADAPT_DARK_FLOOR);
      const float a = valid ? cur.y : 0.f;
      const float b = valid ? refv.y : 0.f;
      const float ab = a - b;
      const float dg = cur.x - refv.x;
      local += float4(ab * ab, a * a, b * b, dg * dg);
      const float step_g = cur.x - previous_grid.Load(int3(Cell(idx), 0)).x;
      change += step_g * step_g;
    }
  }

  s_reduce[lane] = local;
  s_change[lane] = change;
  [unroll] for (uint stride = 128u; stride > 0u; stride >>= 1u) {
    GroupMemoryBarrierWithGroupSync();
    if (lane < stride) {
      s_reduce[lane] += s_reduce[lane + stride];
      s_change[lane] += s_change[lane + stride];
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (lane == 0u) {
    const float prev_alarm = clear_latch ? 0.f : state_tex[uint2(0u, 0u)];
    const float prev_first = clear_latch ? 0.f : state_tex[uint2(1u, 0u)];
    float hold = clear_latch ? 0.f : state_tex[uint2(3u, 0u)];
    float alarm = (prev_alarm > 0.5f) ? 1.f : 0.f;
    float first_hit = prev_first;
    float dev = clear_latch ? 0.f : state_tex[uint2(2u, 0u)];

    // The picture changed as a whole between two frames: another scene, which the game did not announce, or a very fast turn.
    const bool cut = !clear_latch && Rms(s_change[0]) >= 0.5f;
    const float e = Rms(s_reduce[0].x);
    const float trust = 1.f - Smooth((Rms(s_reduce[0].w) - 0.25f) / 0.25f);
    float alpha = 0.f, reduce = 0.f, held = 0.f;
    bool safe = false;
    if (turn) {
      // Here `e` is how far the memory edit of the frame before is from this from-zero edit. Across a cut there is nothing to compare.
      const bool known = trust >= 0.5f;
      const bool hit = known && e >= ADAPT_LINE;
      if (alarm < 0.5f) first_hit = hit ? e : 0.f;
      alarm = hit ? 1.f : alarm;
      dev = known ? e : 0.f;
      safe = known && !hit;
    } else if (!clear_latch) {
      const float power = Rms(s_reduce[0].y) / max(Rms(s_reduce[0].z), 0.06f);
      const float w = Smooth((e - 0.19f) / 0.04f);
      alpha = trust * w * (1.f - 0.10f / max(e, 0.10f));
      reduce = (1.f - trust) * Smooth((power - 1.10f) / 0.18f) * w * (1.f - min(1.f, (cut ? ADAPT_CUT_POWER : 0.92f) / max(power, 0.01f)));
    }
    if (cut) {
      hold = ADAPT_CUT_HOLD;
    } else if (hold > 1.f) {
      hold -= safe ? 1.f : 0.f;
    } else {
      hold = max(hold - ADAPT_CUT_FADE, 0.f);
    }
    const float level = max(alarm, max(saturate(share), saturate(hold)));
    if (!clear_latch) held = (turn ? 1.f - level : level) * trust;
    const bool ok = isfinite(alpha) && isfinite(reduce) && isfinite(held);
    s_params = ok ? float4(alpha, reduce, held, (turn || clear_latch || cut) ? 1.f : 0.f) : float4(0.f, 0.f, 0.f, 0.f);
    state_tex[uint2(0u, 0u)] = alarm;
    state_tex[uint2(1u, 0u)] = first_hit;
    state_tex[uint2(2u, 0u)] = dev;
    state_tex[uint2(3u, 0u)] = hold;
  }
  GroupMemoryBarrierWithGroupSync();

  const float alpha = s_params.x;
  const float reduce = s_params.y;
  const float held = s_params.z;
  const bool active = (alpha != 0.f || reduce != 0.f || held != 0.f);
  [unroll] for (uint fill = 0u; fill < 2u; ++fill) {
    const uint idx = lane + fill * 256u;
    if (idx < ADAPT_CELL_COUNT) {
      const float2 cur = current_grid.Load(int3(Cell(idx), 0));
      const float2 refv = against[fill];
      float corr = 0.f;
      if (active && cur.x >= ADAPT_DARK_FLOOR && refv.x >= ADAPT_DARK_FLOOR) {
        const float delta = alpha * (refv.y - cur.y) - reduce * cur.y;
        const float value = delta + held * ((refv.y - cur.y) - delta);
        corr = isfinite(value) ? value : 0.f;
      }
      s_corr[idx] = corr;
      if (s_params.w > 0.5f) {
        // The first frame of a generation and a turn are from-zero answers. Across a cut the level shown now has to do until the next turn.
        state_tex[Cell(idx) + uint2(0u, 1u)] = cur.x;
        state_tex[Cell(idx) + uint2(0u, 1u + ADAPT_CELLS_Y)] = turn ? cur.y : cur.y + corr;
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();

  [unroll] for (uint done = 0u; done < 2u; ++done) {
    const uint idx = lane + done * 256u;
    if (idx < ADAPT_CELL_COUNT) {
      const uint2 cell = Cell(idx);
      corr_grid[cell] = float2(s_corr[idx] != 0.f ? Unblurred(int(cell.x), int(cell.y)) : 0.f, 0.f);
    }
  }
}

#else

Texture2D<float4> edit : register(t0);
Texture2D<float2> corr_grid : register(t1);
RWTexture2D<float4> output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint2 p = id.xy;
  if (any(p >= size)) return;
  const float4 m = edit[p];
  const float u = clamp((float(p.x) + 0.5f) * float(ADAPT_CELLS_X) / float(size.x) - 0.5f, 0.f, float(ADAPT_CELLS_X - 1u));
  const float v = clamp((float(p.y) + 0.5f) * float(ADAPT_CELLS_Y) / float(size.y) - 0.5f, 0.f, float(ADAPT_CELLS_Y - 1u));
  const int x0 = int(floor(u));
  const int y0 = int(floor(v));
  const int x1 = min(x0 + 1, int(ADAPT_CELLS_X - 1u));
  const int y1 = min(y0 + 1, int(ADAPT_CELLS_Y - 1u));
  const float fx = u - float(x0);
  const float fy = v - float(y0);
  const float c00 = corr_grid.Load(int3(x0, y0, 0)).x;
  const float c10 = corr_grid.Load(int3(x1, y0, 0)).x;
  const float c01 = corr_grid.Load(int3(x0, y1, 0)).x;
  const float c11 = corr_grid.Load(int3(x1, y1, 0)).x;
  const float corr = lerp(lerp(c00, c10, fx), lerp(c01, c11, fx), fy);
  if (!isfinite(corr) || corr == 0.f || !all(isfinite(m.rgb))) {
    output[p] = m;
    return;
  }
  const float3 lin = SrgbDecode(m.rgb);
  const float gain = exp2(clamp(corr, -6.f, 6.f));
  const float3 encoded = SrgbEncode(lin * gain);
  output[p] = (all(isfinite(encoded)) && all(abs(encoded) <= 65504.f)) ? float4(encoded, m.a) : m;
}

#endif
