#include "../src/color/shader_values.h"
#include "change_common.hlsli"

cbuffer PersonConstants : register(b0) {
  uint depth_x;        // depth subrect origin X
  uint depth_y;        // depth subrect origin Y
  uint depth_width;    // depth subrect width (render width)
  uint depth_height;   // depth subrect height (render height)
  uint tile_size;      // T = max(ceil(w/144), ceil(h/90))
  uint tile_width;     // tw = depth_width / T (<= 144)
  uint tile_height;    // th = depth_height / T (<= 90)
  uint canvas_width;   // ControlMask / work image width
  uint canvas_height;  // ControlMask / work image height
  uint flags;          // CALIBRA_PERSON_FLAG_*
  float frame_seconds; // dt in seconds
  float jitter_x;      // DLSS jitter offset X (render pixels)
  float jitter_y;      // DLSS jitter offset Y (render pixels)
  float detail;        // PersonDetail / 100
  float light;         // PersonLight / 100
  float keep_light;    // PersonKeepLight / 100
  float keep_color;    // PersonKeepColor / 100
  uint extra0;         // show: encoding | keep_sum: reduce_width | capture: mode
  uint extra1;         // show: primaries | keep_sum: reduce_height
  float extra2;        // show: input_scale
#if CALIBRA_PERSON_PASS >= 62
  uint4 adapt_bits0;
  uint4 adapt_bits1;
  uint4 pick_extra;
#endif
};

#ifndef CALIBRA_PERSON_PASS
#define CALIBRA_PERSON_PASS 0
#endif

#if CALIBRA_PERSON_PASS == 19 || CALIBRA_PERSON_PASS == 22 || CALIBRA_PERSON_PASS == 26
Texture2D<float2> velocities : register(t0);
#if CALIBRA_PERSON_PASS == 22
Texture2D<float> prev_lq : register(t1);
Texture2D<float> prev_p : register(t2);
Texture2D<float> raw_q : register(t3);
#else
Texture2D<uint> prev_hi_bits : register(t1);
#if CALIBRA_PERSON_PASS == 26
Texture2D<float> raw_q : register(t2);
#endif
#endif
float2 Velocity(uint2 p) {
  uint2 at = (canvas_width == depth_width && canvas_height == depth_height)
                 ? p
                 : (((2u * p + 1u) * uint2(canvas_width, canvas_height)) / (2u * uint2(depth_width, depth_height)));
  float2 m = velocities[uint2(extra0, extra1) + at] * float2(detail, light);
  return float2(isfinite(m.x) ? m.x : 0.f, isfinite(m.y) ? m.y : 0.f);
}
int2 Bound(int2 xy) {
  return clamp(xy,0,int2(depth_width,depth_height)-1);
}
#if CALIBRA_PERSON_PASS != 22
bool SkipPoint(uint2 p, float2 v) {
  if ((flags & CALIBRA_PERSON_FLAG_RESET) != 0u) return false;
  uint2 q = uint2(Bound(int2(round(float2(p) + v))));
  return ((prev_hi_bits[uint2(q.x >> 4u, q.y)] >> (q.x & 15u)) & 1u) != 0u;
}
#endif
#if CALIBRA_PERSON_PASS != 19
float DepthQ(uint2 p) {
  float d = raw_q[uint2(depth_x,depth_y)+p];
  return isfinite(d) ? max(0.f,(flags & CALIBRA_PERSON_FLAG_INVERTED)?d:1.f-d) : 0;
}
#endif
#endif

#if CALIBRA_PERSON_PASS == 22 || CALIBRA_PERSON_PASS == 23 || CALIBRA_PERSON_PASS == 28 || CALIBRA_PERSON_PASS == 30 || CALIBRA_PERSON_PASS == 31
// Exact FP32 log2(q) storage (R32_FLOAT) so carry 0.002 neighbor bias has zero quantization drift.
float PackLq(float l) { return l; }
float UnpackLq(float u) { return u; }
#endif

#if CALIBRA_PERSON_PASS == 17 || CALIBRA_PERSON_PASS == 20 || CALIBRA_PERSON_PASS == 21 || CALIBRA_PERSON_PASS == 22 || CALIBRA_PERSON_PASS == 25 || CALIBRA_PERSON_PASS == 26 || CALIBRA_PERSON_PASS == 27 || CALIBRA_PERSON_PASS == 29 || CALIBRA_PERSON_PASS == 31 || CALIBRA_PERSON_PASS == 32 || CALIBRA_PERSON_PASS == 33 || CALIBRA_PERSON_PASS == 34
uint SizeBin(float x) {
  return uint(clamp((log2(max(x,exp2(-14.f)))+14)*16,0,447));
}
uint DeepBin(float x) {
  return uint(clamp((x+30.f)*32.f,0.f,1151.f));
}
uint SpanBin(float x) {
  return uint(clamp(x*256.f,0.f,511.f));
}
#endif

#if CALIBRA_PERSON_PASS == 20 || CALIBRA_PERSON_PASS == 21 || CALIBRA_PERSON_PASS == 25 || CALIBRA_PERSON_PASS == 27 || CALIBRA_PERSON_PASS == 29 || CALIBRA_PERSON_PASS == 32 || CALIBRA_PERSON_PASS == 33 || CALIBRA_PERSON_PASS == 34
#if CALIBRA_PERSON_PASS == 20 || CALIBRA_PERSON_PASS == 21 || CALIBRA_PERSON_PASS == 25 || CALIBRA_PERSON_PASS == 29 || CALIBRA_PERSON_PASS == 34
static const uint AN3_RANK_THREADS = 512u;
#else
static const uint AN3_RANK_THREADS = 256u;
#endif
// 256 histogram buckets (5 bins each = 1280); supports 256- or 512-thread groups uniformly.
groupshared uint bins[1280], prefixCount[256], s_wave[128];
groupshared float result;
void ClearBins(uint lane) {
  GroupMemoryBarrierWithGroupSync();
  for(uint i=lane;i<1280u;i+=AN3_RANK_THREADS) bins[i]=0u;
  GroupMemoryBarrierWithGroupSync();
}
uint Prefix(uint lane, uint n) {
  const uint wsize = WaveGetLaneCount();
  const uint wlane = WaveGetLaneIndex();
  const uint wid = lane / wsize;
  const uint nwaves = max(AN3_RANK_THREADS / wsize, 1u);
  const uint wsum = WavePrefixSum(n) + n;
  if (wlane + 1u == wsize) s_wave[wid] = wsum;
  GroupMemoryBarrierWithGroupSync();
  if (wsize >= 32u && nwaves <= 32u) {
    if (wid == 0u) {
      uint wt = (wlane < nwaves) ? s_wave[wlane] : 0u;
      s_wave[wlane] = WavePrefixSum(wt);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint res = wsum + s_wave[wid];
    if (lane < 256u) prefixCount[lane] = res;
    GroupMemoryBarrierWithGroupSync();
    return res;
  }
  uint woff = 0u;
  for (uint w = 0u; w < wid; ++w) woff += s_wave[w];
  const uint res = wsum + woff;
  if (lane < 256u) prefixCount[lane] = res;
  GroupMemoryBarrierWithGroupSync();
  return res;
}
float RankKind(uint lane, uint part, uint kind, bool signedMedian) {
  GroupMemoryBarrierWithGroupSync();
  uint first=5u*lane, sum=0u;
  if(lane<256u) {
    [unroll] for(uint i=0u;i<5u;++i) sum+=bins[first+i];
  }
  uint start=Prefix(lane,sum)-sum;
  uint count=prefixCount[255], neg=prefixCount[89]; // negative half padded to 450
  uint target=(max(count,1u)-1u)*part/100u;
  bool minus=signedMedian && target<neg;
  uint base=0u;
  if(signedMedian) {
    uint at=minus?neg-1u-target:target-neg;
    uint last=max(minus?neg:count-neg,1u)-1u;
    base=minus?0u:450u;
    target=(minus?0u:neg)+((at*100u+last-1u)/max(last,1u))*last/100u;
  }
  if(!count && !lane) result=0.f;
  if(lane<256u && start<=target && target<start+sum) {
    [unroll] for(uint j=0u;j<5u;++j) {
      uint n=bins[first+j];
      if(start<=target && target<start+n) {
        float x=float(first+j-base)+(target-start+.5f)/n;
        if(kind==1u) result=x/32.f-30.f;
        else if(kind==2u) result=x/256.f;
        else result=(minus?-1.f:1.f)*exp2(x/16.f-14.f);
      }
      start+=n;
    }
  }
  GroupMemoryBarrierWithGroupSync();
  float r=result;
  GroupMemoryBarrierWithGroupSync();
  return r;
}
float Rank(uint lane, uint part, bool deep, bool signedMedian) {
  return RankKind(lane, part, deep ? 1u : 0u, signedMedian);
}
#endif

#if CALIBRA_PERSON_PASS == 22
Texture2D<float> fit : register(t4);
#endif

#if CALIBRA_PERSON_PASS == 24 || CALIBRA_PERSON_PASS == 25
// prior[3] anchor/wrong/known/since, [4] xy/idle/away, [5] size/mass,
// [6] rest/mode/alternative/valid, [7..8] home xy/level/valid and size/mass.
float3 Drift(Texture2D<float> fit, float2 at, float level) {
  float scale = 2.f / depth_width;
  float2 xy = (at + .5f) * scale - float2(1, float(depth_height) / depth_width);
  float4 v = float4(xy, 1, exp2(level) / fit[uint2(14,0)]);
  float c = dot(v.xyw,float3(fit[uint2(8,0)],fit[uint2(9,0)],fit[uint2(10,0)]));
  float2 d = 0;
  [unroll] for (uint i=0; i<4; ++i)
    d += v[i] * float2(fit[uint2(i,0)],fit[uint2(i+4,0)]);
  return float3((d - xy*c) / (1+c) / scale, max(1+c,.1f));
}
#endif

#if CALIBRA_PERSON_PASS == 0

Texture2D<float> depth_texture : register(t0);
Texture2D<float4> prior_tex : register(t1);
Texture2D<float> stand_buf_tex : register(t2);
RWTexture2D<float4> tiles_out : register(u0);
RWTexture2D<float> stand_m_out : register(u1); // R32F (optional stand seed when extra0 != 0)

groupshared float s_top[16][6];
groupshared float s_lo[16];
groupshared float s_sum[16];
groupshared uint s_cnt[16];
groupshared uint s_tight[16];
groupshared uint s_mcnt[16];

float ReadDepthQ(uint2 p) {
  float d = depth_texture.Load(int3(int2(depth_x + p.x, depth_y + p.y), 0));
  if (!isfinite(d)) return 0.f;
  float q = ((flags & CALIBRA_PERSON_FLAG_INVERTED) != 0u) ? d : (1.f - d);
  return max(q, 0.f);
}

void InsertTop6(inout float t0, inout float t1, inout float t2, inout float t3, inout float t4, inout float t5, float v) {
  if (v <= t5) return;
  t5 = v;
  float tmp;
  if (t5 > t4) { tmp = t4; t4 = t5; t5 = tmp; }
  if (t4 > t3) { tmp = t3; t3 = t4; t4 = tmp; }
  if (t3 > t2) { tmp = t2; t2 = t3; t3 = tmp; }
  if (t2 > t1) { tmp = t1; t1 = t2; t2 = tmp; }
  if (t1 > t0) { tmp = t0; t0 = t1; t1 = tmp; }
}

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  if (gid.x >= tile_width || gid.y >= tile_height) return;
  bool need_stand = false;
  if (extra0 != 0u) {
    float4 meta = prior_tex.Load(int3(2, 0, 0));
    need_stand = (meta.z > 0.5f);
    if (!need_stand && meta.w < 0.5f) return;
  }
  const uint T = tile_size;
  const uint ox = gid.x * T;
  const uint oy = gid.y * T;

  float t0 = -1e30f, t1 = -1e30f, t2 = -1e30f, t3 = -1e30f, t4 = -1e30f, t5 = -1e30f;
  float lo = 1e30f;
  uint m_cnt = 0u;

  float c0 = -1e30f, c1 = -1e30f, c2 = -1e30f, c3 = -1e30f;
  if (T <= 16u) {
    if (gtid.x < T && gtid.y < T) {
      c0 = ReadDepthQ(uint2(ox + gtid.x, oy + gtid.y));
      lo = min(lo, c0);
      if (need_stand && stand_buf_tex.Load(int3(ox + gtid.x, oy + gtid.y, 0)) < -0.5f) m_cnt += 1u;
    }
    if (gtid.x + 8u < T && gtid.y < T) {
      c1 = ReadDepthQ(uint2(ox + gtid.x + 8u, oy + gtid.y));
      lo = min(lo, c1);
      if (need_stand && stand_buf_tex.Load(int3(ox + gtid.x + 8u, oy + gtid.y, 0)) < -0.5f) m_cnt += 1u;
    }
    if (gtid.x < T && gtid.y + 8u < T) {
      c2 = ReadDepthQ(uint2(ox + gtid.x, oy + gtid.y + 8u));
      lo = min(lo, c2);
      if (need_stand && stand_buf_tex.Load(int3(ox + gtid.x, oy + gtid.y + 8u, 0)) < -0.5f) m_cnt += 1u;
    }
    if (gtid.x + 8u < T && gtid.y + 8u < T) {
      c3 = ReadDepthQ(uint2(ox + gtid.x + 8u, oy + gtid.y + 8u));
      lo = min(lo, c3);
      if (need_stand && stand_buf_tex.Load(int3(ox + gtid.x + 8u, oy + gtid.y + 8u, 0)) < -0.5f) m_cnt += 1u;
    }
    // 5-comparator optimal sorting network for N=4 (branchless, replaces 4x InsertTop6).
    float s0 = c0, s1 = c1, s2 = c2, s3 = c3, tmp;
    if (s0 < s1) { tmp = s0; s0 = s1; s1 = tmp; }
    if (s2 < s3) { tmp = s2; s2 = s3; s3 = tmp; }
    if (s0 < s2) { tmp = s0; s0 = s2; s2 = tmp; }
    if (s1 < s3) { tmp = s1; s1 = s3; s3 = tmp; }
    if (s1 < s2) { tmp = s1; s1 = s2; s2 = tmp; }
    t0 = s0; t1 = s1; t2 = s2; t3 = s3;
  } else {
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        float q = ReadDepthQ(uint2(ox + dx, oy + dy));
        InsertTop6(t0, t1, t2, t3, t4, t5, q);
        lo = min(lo, q);
        if (need_stand && stand_buf_tex.Load(int3(ox + dx, oy + dy, 0)) < -0.5f) m_cnt += 1u;
      }
    }
  }

  const uint wave_cnt = max(64u / WaveGetLaneCount(), 1u);
  const uint wave_id = flat / WaveGetLaneCount();
  const float w_lo = WaveActiveMin(lo);
  float cur0 = t0, cur1 = t1, cur2 = t2, cur3 = t3, cur4 = t4, cur5 = t5;
  float wt0 = -1e30f, wt1 = -1e30f, wt2 = -1e30f, wt3 = -1e30f, wt4 = -1e30f, wt5 = -1e30f;
  [unroll] for (uint k = 0u; k < 6u; ++k) {
    float wm = WaveActiveMax(cur0);
    if (k == 0u) wt0 = wm; else if (k == 1u) wt1 = wm; else if (k == 2u) wt2 = wm;
    else if (k == 3u) wt3 = wm; else if (k == 4u) wt4 = wm; else wt5 = wm;
    bool is_max = (cur0 == wm);
    if (is_max && WavePrefixCountBits(is_max) == 0u) {
      cur0 = cur1; cur1 = cur2; cur2 = cur3; cur3 = cur4; cur4 = cur5; cur5 = -1e30f;
    }
  }
  if (WaveIsFirstLane()) {
    s_top[wave_id][0] = wt0; s_top[wave_id][1] = wt1; s_top[wave_id][2] = wt2;
    s_top[wave_id][3] = wt3; s_top[wave_id][4] = wt4; s_top[wave_id][5] = wt5;
    s_lo[wave_id] = w_lo;
  }
  GroupMemoryBarrierWithGroupSync();

  float a0 = s_top[0][0], a1 = s_top[0][1], a2 = s_top[0][2];
  float a3 = s_top[0][3], a4 = s_top[0][4], a5 = s_top[0][5];
  float mlo = s_lo[0];
  for (uint wi = 1u; wi < wave_cnt; ++wi) {
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][0]);
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][1]);
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][2]);
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][3]);
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][4]);
    InsertTop6(a0, a1, a2, a3, a4, a5, s_top[wi][5]);
    mlo = min(mlo, s_lo[wi]);
  }
  const uint kth_idx = min(5u, T * T - 1u);
  const float sixth = max((kth_idx == 0u) ? a0 : (kth_idx == 1u) ? a1 : (kth_idx == 2u) ? a2
                        : (kth_idx == 3u) ? a3 : (kth_idx == 4u) ? a4 : a5, 0.f);
  const float tile_lo = (mlo > 1e29f) ? 0.f : mlo;
  const float near_thresh = sixth * 0.93f;

  float near_sum = 0.f;
  uint near_cnt = 0u;
  if (T <= 16u) {
    if (c0 >= 0.f && c0 >= near_thresh) { near_sum += c0; near_cnt += 1u; }
    if (c1 >= 0.f && c1 >= near_thresh) { near_sum += c1; near_cnt += 1u; }
    if (c2 >= 0.f && c2 >= near_thresh) { near_sum += c2; near_cnt += 1u; }
    if (c3 >= 0.f && c3 >= near_thresh) { near_sum += c3; near_cnt += 1u; }
  } else {
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        float q = ReadDepthQ(uint2(ox + dx, oy + dy));
        if (q >= near_thresh) { near_sum += q; near_cnt += 1u; }
      }
    }
  }

  float w_sum = WaveActiveSum(near_sum);
  uint w_cnt = WaveActiveSum(near_cnt);
  if (WaveIsFirstLane()) {
    s_sum[wave_id] = w_sum;
    s_cnt[wave_id] = w_cnt;
  }
  GroupMemoryBarrierWithGroupSync();

  float tot_sum = 0.f;
  uint tot_cnt = 0u;
  for (uint wi = 0u; wi < wave_cnt; ++wi) {
    tot_sum += s_sum[wi];
    tot_cnt += s_cnt[wi];
  }
  const float tq = tot_sum / float(max(tot_cnt, 1u));
  const float tight_band = 0.025f * tq;

  uint tight_cnt = 0u;
  if (T <= 16u) {
    if (c0 >= 0.f && abs(c0 - tq) < tight_band) tight_cnt += 1u;
    if (c1 >= 0.f && abs(c1 - tq) < tight_band) tight_cnt += 1u;
    if (c2 >= 0.f && abs(c2 - tq) < tight_band) tight_cnt += 1u;
    if (c3 >= 0.f && abs(c3 - tq) < tight_band) tight_cnt += 1u;
  } else {
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        float q = ReadDepthQ(uint2(ox + dx, oy + dy));
        if (abs(q - tq) < tight_band) tight_cnt += 1u;
      }
    }
  }
  uint w_tight = WaveActiveSum(tight_cnt);
  uint w_mcnt = WaveActiveSum(m_cnt);
  if (WaveIsFirstLane()) {
    s_tight[wave_id] = w_tight;
    s_mcnt[wave_id] = w_mcnt;
  }
  GroupMemoryBarrierWithGroupSync();

  if (flat == 0u) {
    uint tot_tight = 0u;
    uint tot_m = 0u;
    for (uint wi = 0u; wi < wave_cnt; ++wi) {
      tot_tight += s_tight[wi];
      tot_m += s_mcnt[wi];
    }
    const float tight = float(tot_tight) / float(max(T * T, 1u));
    tiles_out[gid.xy] = float4(tq, tight, tile_lo, log2(max(tq, 1e-7f)));
    if (need_stand) {
      stand_m_out[gid.xy] = (float(tot_m) > 0.3f * float(T * T)) ? 1.f : 0.f;
    }
  }
}

#elif CALIBRA_PERSON_PASS == 1

Texture2D<float4> tiles_tex : register(t0);
Texture2D<float4> prior_tex : register(t1);       // optional tracking meta when extra0 != 0
RWTexture2D<float4> state_tex : register(u0);
RWTexture2D<uint> tile_bits_out : register(u1);   // 5 x 90 R32_UINT packed tile mask bits

static const uint SOLVE_THREADS = 512u;
static const uint ROW_WORDS = 5u;  // ceil(144 / 32)

groupshared uint s_m[CALIBRA_PERSON_MAX_TH][ROW_WORDS];
groupshared uint s_upper[CALIBRA_PERSON_MAX_TH][ROW_WORDS];
groupshared uint s_allowed[CALIBRA_PERSON_MAX_TH][ROW_WORDS];
groupshared uint s_side[CALIBRA_PERSON_MAX_TH][ROW_WORDS];
groupshared uint s_down[CALIBRA_PERSON_MAX_TH][ROW_WORDS];
groupshared float s_rows[CALIBRA_PERSON_MAX_TH];
groupshared float s_red[128][9];  // up to 128 waves (safe even for wave size 4 on WARP)
groupshared uint s_row_lo[24];
groupshared uint s_row_hi[24];
groupshared uint s_row_cnt[2][24];
groupshared uint s_u16[16];
groupshared uint s_hist_u[64];
groupshared float s_soft[64];
groupshared int s_bottom[CALIBRA_PERSON_MAX_TW];
groupshared uint s_bhist[CALIBRA_PERSON_MAX_TH];
groupshared uint s_under[CALIBRA_PERSON_MAX_TW];
groupshared float4 s_shared_v[4];
groupshared uint s_shared_u[8];
groupshared uint s_vexit[6][ROW_WORDS];
groupshared uint s_vthru[6][ROW_WORDS];
groupshared uint s_ventry[6][ROW_WORDS];
groupshared uint s_vcarry[6][ROW_WORDS];

uint FloatToOrderUint(float v) {
  return (v <= 0.f || !isfinite(v)) ? 0u : asuint(v);
}

bool GetMaskBit(uint y, uint x) {
  return ((s_m[y][x >> 5u] >> (x & 31u)) & 1u) != 0u;
}

float3 SolveSym3x3(float m00, float m01, float m02, float m11, float m12, float m22,
                   float r0, float r1, float r2) {
  float c00 = m11 * m22 - m12 * m12;
  float c01 = m02 * m12 - m01 * m22;
  float c02 = m01 * m12 - m02 * m11;
  float det = m00 * c00 + m01 * c01 + m02 * c02;
  if (abs(det) < 1e-24f) return float3(0.f, 0.f, 0.f);
  float c11 = m00 * m22 - m02 * m02;
  float c12 = m01 * m02 - m00 * m12;
  float c22 = m00 * m11 - m01 * m01;
  float inv = 1.f / det;
  float3 res = float3(
      (c00 * r0 + c01 * r1 + c02 * r2) * inv,
      (c01 * r0 + c11 * r1 + c12 * r2) * inv,
      (c02 * r0 + c12 * r1 + c22 * r2) * inv);
  return all(isfinite(res)) ? res : float3(0.f, 0.f, 0.f);
}

void Reduce9(uint tid, float v0, float v1, float v2, float v3, float v4, float v5, float v6, float v7, float v8) {
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(SOLVE_THREADS / wsize, 1u);
  const uint wid = tid / wsize;
  v0 = WaveActiveSum(v0); v1 = WaveActiveSum(v1); v2 = WaveActiveSum(v2);
  v3 = WaveActiveSum(v3); v4 = WaveActiveSum(v4); v5 = WaveActiveSum(v5);
  v6 = WaveActiveSum(v6); v7 = WaveActiveSum(v7); v8 = WaveActiveSum(v8);
  if (WaveIsFirstLane()) {
    s_red[wid][0] = v0; s_red[wid][1] = v1; s_red[wid][2] = v2;
    s_red[wid][3] = v3; s_red[wid][4] = v4; s_red[wid][5] = v5;
    s_red[wid][6] = v6; s_red[wid][7] = v7; s_red[wid][8] = v8;
  }
  GroupMemoryBarrierWithGroupSync();
  if (WaveGetLaneCount() >= 16u) {
    float acc = 0.f;
    if (tid < 9u) {
      acc = s_red[0][tid];
      for (uint w = 1u; w < nwaves; ++w) acc += s_red[w][tid];
    }
    float r0 = WaveReadLaneAt(acc, 0u), r1 = WaveReadLaneAt(acc, 1u), r2 = WaveReadLaneAt(acc, 2u);
    float r3 = WaveReadLaneAt(acc, 3u), r4 = WaveReadLaneAt(acc, 4u), r5 = WaveReadLaneAt(acc, 5u);
    float r6 = WaveReadLaneAt(acc, 6u), r7 = WaveReadLaneAt(acc, 7u), r8 = WaveReadLaneAt(acc, 8u);
    if (tid == 0u) {
      s_red[0][0] = r0; s_red[0][1] = r1; s_red[0][2] = r2;
      s_red[0][3] = r3; s_red[0][4] = r4; s_red[0][5] = r5;
      s_red[0][6] = r6; s_red[0][7] = r7; s_red[0][8] = r8;
    }
  } else {
    if (tid == 0u) {
      for (uint w = 1u; w < nwaves; ++w) {
        [unroll] for (uint k = 0u; k < 9u; ++k) s_red[0][k] += s_red[w][k];
      }
    }
  }
}

float2 Reduce2(uint tid, float v0, float v1) {
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(SOLVE_THREADS / wsize, 1u);
  const uint wid = tid / wsize;
  v0 = WaveActiveSum(v0);
  v1 = WaveActiveSum(v1);
  if (WaveIsFirstLane()) {
    s_red[wid][0] = v0;
    s_red[wid][1] = v1;
  }
  GroupMemoryBarrierWithGroupSync();
  float s0 = 0.f, s1 = 0.f;
  for (uint w = 0u; w < nwaves; ++w) {
    s0 += s_red[w][0];
    s1 += s_red[w][1];
  }
  GroupMemoryBarrierWithGroupSync();
  return float2(s0, s1);
}

bool OnWall(float q, float x, float y, float3 b) {
  float p = b.x + b.y * x + b.z * y;
  return (p > 0.f) && (q < p * (1.f + CALIBRA_PERSON_BACK));
}

float HeightOf(float q, float x, float y, float3 g) {
  return 1.f - max(g.x + g.y * x + g.z * y, 0.f) / max(q, 1e-7f);
}

uint PropagateLeft32(uint m, uint sd, uint a) {
  uint e = sd & (a >> 1u);
  m |= (m & e) << 1u;  e &= (e >> 1u);
  m |= (m & e) << 2u;  e &= (e >> 2u);
  m |= (m & e) << 4u;  e &= (e >> 4u);
  m |= (m & e) << 8u;  e &= (e >> 8u);
  m |= (m & e) << 16u;
  return m;
}

uint PropagateRight32(uint m, uint sd, uint a) {
  uint e = (sd & a) << 1u;
  m |= (m & e) >> 1u;  e &= (e << 1u);
  m |= (m & e) >> 2u;  e &= (e << 2u);
  m |= (m & e) >> 4u;  e &= (e << 4u);
  m |= (m & e) >> 8u;  e &= (e << 8u);
  m |= (m & e) >> 16u;
  return m;
}

void RunGrow(uint tid, uint tw, uint th) {
  [loop] for (uint round = 0u; round < 8u; ++round) {
    if (tid == 0u) s_shared_u[7] = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (tid < th) {
      uint y = tid;
      uint diff = 0u;
      uint carry = 0u;
      [loop] for (uint w = 0u; w < ROW_WORDS; ++w) {
        uint o = s_m[y][w];
        uint a = s_allowed[y][w];
        uint sd = s_side[y][w];
        uint m = PropagateLeft32(o | (carry & a), sd, a);
        carry = ((m & sd) >> 31u) & 1u;
        s_m[y][w] = m;
        diff |= (m ^ o);
      }
      carry = 0u;
      [loop] for (int iw = int(ROW_WORDS) - 1; iw >= 0; --iw) {
        uint w = uint(iw);
        uint o = s_m[y][w];
        uint a = s_allowed[y][w];
        uint sd = s_side[y][w];
        uint m = PropagateRight32(o | ((carry << 31u) & sd & a), sd, a);
        carry = m & 1u;
        s_m[y][w] = m;
        diff |= (m ^ o);
      }
      if (diff != 0u) InterlockedOr(s_shared_u[7], 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    // 6-slice parallel vertical propagation (30 threads = 1 warp, max 16+6+16 steps instead of 176!).
    {
      const uint s = tid / ROW_WORDS;
      const uint w = tid - s * ROW_WORDS;
      const uint y0 = s * 16u;
      const uint y1 = min(y0 + 16u, th);

      // Downward local scan
      if (tid < 30u && y0 < y1) {
        uint m_cur = s_m[y0][w];
        uint thru = 0xFFFFFFFFu;
        uint vdiff = 0u;
        [loop] for (uint y = y0 + 1u; y < y1; ++y) {
          uint e = s_down[y - 1u][w] & s_allowed[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (y0 > 0u) ? (s_down[y0 - 1u][w] & s_allowed[y0][w]) : 0u;
        s_vexit[s][w] = m_cur;
        s_vthru[s][w] = thru & entry_e;
        s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_shared_u[7], 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (tid < ROW_WORDS) {
        uint carry = s_vexit[0][tid];
        [loop] for (uint si = 1u; si < 6u; ++si) {
          if (si * 16u >= th) break;
          s_vcarry[si][tid] = carry & s_ventry[si][tid];
          carry = s_vexit[si][tid] | (carry & s_vthru[si][tid]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (tid < 30u && s > 0u && y0 < y1) {
        uint c = s_vcarry[s][w];
        uint vdiff = 0u;
        [loop] for (uint y = y0; y < y1 && c != 0u; ++y) {
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (y + 1u < y1) c &= (s_down[y][w] & s_allowed[y + 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_shared_u[7], 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      // Upward local scan
      if (tid < 30u && y0 < y1) {
        uint m_cur = s_m[y1 - 1u][w];
        uint thru = 0xFFFFFFFFu;
        uint vdiff = 0u;
        [loop] for (int iy = int(y1) - 2; iy >= int(y0); --iy) {
          uint y = uint(iy);
          uint e = s_down[y][w] & s_allowed[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (y1 < th) ? (s_down[y1 - 1u][w] & s_allowed[y1 - 1u][w]) : 0u;
        s_vexit[s][w] = m_cur;
        s_vthru[s][w] = thru & entry_e;
        s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_shared_u[7], 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (tid < ROW_WORDS) {
        uint ns = (th + 15u) >> 4u;
        uint carry = s_vexit[ns - 1u][tid];
        [loop] for (int is = int(ns) - 2; is >= 0; --is) {
          uint si = uint(is);
          s_vcarry[si][tid] = carry & s_ventry[si][tid];
          carry = s_vexit[si][tid] | (carry & s_vthru[si][tid]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (tid < 30u && y1 < th && y0 < y1) {
        uint c = s_vcarry[s][w];
        uint vdiff = 0u;
        [loop] for (int iy = int(y1) - 1; iy >= int(y0) && c != 0u; --iy) {
          uint y = uint(iy);
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (iy > int(y0)) c &= (s_down[y - 1u][w] & s_allowed[y - 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_shared_u[7], 1u);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    const bool grew = (s_shared_u[7] != 0u);
    GroupMemoryBarrierWithGroupSync();
    if (!grew) break;
  }
}

[numthreads(SOLVE_THREADS, 1, 1)]
void main(uint3 gtid : SV_GroupThreadID) {
  if (extra0 != 0u && prior_tex.Load(int3(2, 0, 0)).w < 0.5f) return;
  const uint tid = gtid.x;
  const uint tw = min(tile_width, CALIBRA_PERSON_MAX_TW);
  const uint th = min(tile_height, CALIBRA_PERSON_MAX_TH);
  const uint total_tiles = tw * th;
  const float inv_tw = 1.f / float(max(tw, 1u));
  const float inv_th = 1.f / float(max(th, 1u));
  const float aspect = float(tw) / float(max(th, 1u)) / 1.6f;
  const float dt = clamp(frame_seconds, 0.f, 1.f);
  const bool is_reset = ((flags & CALIBRA_PERSON_FLAG_RESET) != 0u);
  const bool no_depth = ((flags & CALIBRA_PERSON_FLAG_NO_DEPTH) != 0u);

  if (tid == 0u) {
    if (is_reset) {
      s_shared_v[0] = float4(0.f, 0.f, 0.f, 0.f);
      s_shared_v[1] = float4(0.f, 0.f, 0.f, 0.f);
      s_shared_v[2] = float4(0.f, 0.f, 0.f, 0.f);
      s_shared_v[3] = float4(0.f, 0.f, 0.f, 0.f);
    } else {
      s_shared_v[0] = state_tex[uint2(0, 0)];
      s_shared_v[1] = state_tex[uint2(1, 0)];
      s_shared_v[2] = state_tex[uint2(2, 0)];
      s_shared_v[3] = state_tex[uint2(3, 0)];
    }
  }
  GroupMemoryBarrierWithGroupSync();

  const float4 prev_s0 = s_shared_v[0];
  const float4 prev_s1 = s_shared_v[1];
  const float4 prev_s2 = s_shared_v[2];
  const float4 prev_s3 = s_shared_v[3];
  const bool prev_has_state = (prev_s0.x > 0.5f);
  const float prev_q0 = prev_s0.y;
  const float prev_wait = prev_s0.z;
  const float prev_presence = prev_s0.w;
  const float prev_miss_time = prev_s1.x;

  bool found = false;
  float new_q0 = prev_q0;
  float new_wait = prev_wait;
  bool new_has_state = prev_has_state;
  float3 g = float3(0.f, 0.f, 0.f);
  float3 b = float3(0.f, 0.f, 0.f);
  float step = 0.f;
  float low_r_thresh = 0.f;

  for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
    s_m[wi / ROW_WORDS][wi % ROW_WORDS] = 0u;
  }
  GroupMemoryBarrierWithGroupSync();

  if (!no_depth && tw >= 4u && th >= 4u) {
    const uint y0 = uint(0.75f * float(th));
    const uint y_start = (y0 > 0u) ? (y0 - 1u) : 0u;
    const uint num_rows = min(th - y_start, 24u);
    const uint ridx = tid >> 4u;
    const uint lane16 = tid & 15u;
    const uint rank = uint(0.35f * float(tw));

    if (tid < 24u) {
      s_row_lo[tid] = 0xFFFFFFFFu;
      s_row_hi[tid] = 0u;
      s_row_cnt[0][tid] = 0u;
      s_row_cnt[1][tid] = 0u;
    }
    if (tid < th) s_rows[tid] = 0.f;
    GroupMemoryBarrierWithGroupSync();

    // Load each thread's <= 9 row values ONCE into scalar registers (tw <= 144 -> 144/16 = 9).
    uint v0 = 0u, v1 = 0u, v2 = 0u, v3 = 0u, v4 = 0u, v5 = 0u, v6 = 0u, v7 = 0u, v8 = 0u;
    uint vn = 0u;
    if (ridx < num_rows) {
      uint y = y_start + ridx;
      uint my_lo = 0xFFFFFFFFu, my_hi = 0u;
      uint x;
      x = lane16;        if (x < tw) { v0 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v0); my_hi = max(my_hi, v0); vn = 1u; }
      x = lane16 + 16u;  if (x < tw) { v1 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v1); my_hi = max(my_hi, v1); vn = 2u; }
      x = lane16 + 32u;  if (x < tw) { v2 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v2); my_hi = max(my_hi, v2); vn = 3u; }
      x = lane16 + 48u;  if (x < tw) { v3 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v3); my_hi = max(my_hi, v3); vn = 4u; }
      x = lane16 + 64u;  if (x < tw) { v4 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v4); my_hi = max(my_hi, v4); vn = 5u; }
      x = lane16 + 80u;  if (x < tw) { v5 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v5); my_hi = max(my_hi, v5); vn = 6u; }
      x = lane16 + 96u;  if (x < tw) { v6 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v6); my_hi = max(my_hi, v6); vn = 7u; }
      x = lane16 + 112u; if (x < tw) { v7 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v7); my_hi = max(my_hi, v7); vn = 8u; }
      x = lane16 + 128u; if (x < tw) { v8 = FloatToOrderUint(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v8); my_hi = max(my_hi, v8); vn = 9u; }
      if (vn > 0u) {
        InterlockedMin(s_row_lo[ridx], my_lo);
        InterlockedMax(s_row_hi[ridx], my_hi);
      }
    }
    GroupMemoryBarrierWithGroupSync();

    // Zero-barrier exact 24-bit bisection per row!
    // On wave32, lanes 0..15 and 16..31 are each 1 row -> half-warp WavePrefixSum needs 0 barriers & 0 atomics!
    if (WaveGetLaneCount() == 32u) {
      if (ridx < num_rows) {
        uint lo = s_row_lo[ridx];
        uint hi = s_row_hi[ridx];
        const uint lane32 = WaveGetLaneIndex();
        const uint half_hi = (lane32 & ~15u) + 15u;
        const bool is_upper = ((lane32 & 16u) != 0u);
        [loop] for (uint bit = 0u; bit < 24u; ++bit) {
          uint mid = lo + ((hi - lo) >> 1u);
          uint le = 0u;
          if (lo < hi) {
            if (vn > 0u && v0 <= mid) le += 1u;
            if (vn > 1u && v1 <= mid) le += 1u;
            if (vn > 2u && v2 <= mid) le += 1u;
            if (vn > 3u && v3 <= mid) le += 1u;
            if (vn > 4u && v4 <= mid) le += 1u;
            if (vn > 5u && v5 <= mid) le += 1u;
            if (vn > 6u && v6 <= mid) le += 1u;
            if (vn > 7u && v7 <= mid) le += 1u;
            if (vn > 8u && v8 <= mid) le += 1u;
          }
          uint psum = WavePrefixSum(le) + le;
          uint lowerSum = WaveReadLaneAt(psum, 15u);
        uint tot = WaveReadLaneAt(psum, half_hi) - lowerSum * uint(is_upper);
          if (lo < hi) {
            if (tot > rank) { hi = mid; }
            else { lo = mid + 1u; }
          }
        }
        if (lane16 == 0u) s_rows[y_start + ridx] = asfloat(lo);
      }
      GroupMemoryBarrierWithGroupSync();
    } else {
      [loop] for (uint bit = 0u; bit < 24u; ++bit) {
        const uint cur_b = bit & 1u;
        const uint nxt_b = cur_b ^ 1u;
        if (ridx < num_rows) {
          uint lo = s_row_lo[ridx], hi = s_row_hi[ridx];
          if (lo < hi) {
            uint mid = lo + ((hi - lo) >> 1u);
            uint le = 0u;
            if (vn > 0u && v0 <= mid) le += 1u;
            if (vn > 1u && v1 <= mid) le += 1u;
            if (vn > 2u && v2 <= mid) le += 1u;
            if (vn > 3u && v3 <= mid) le += 1u;
            if (vn > 4u && v4 <= mid) le += 1u;
            if (vn > 5u && v5 <= mid) le += 1u;
            if (vn > 6u && v6 <= mid) le += 1u;
            if (vn > 7u && v7 <= mid) le += 1u;
            if (vn > 8u && v8 <= mid) le += 1u;
            if (le > 0u) InterlockedAdd(s_row_cnt[cur_b][ridx], le);
          }
        }
        GroupMemoryBarrierWithGroupSync();
        if (tid < num_rows) {
          uint lo = s_row_lo[tid], hi = s_row_hi[tid];
          if (lo < hi) {
            uint mid = lo + ((hi - lo) >> 1u);
            if (s_row_cnt[cur_b][tid] > rank) {
              s_row_hi[tid] = mid;
            } else {
              s_row_lo[tid] = mid + 1u;
            }
          }
          s_row_cnt[nxt_b][tid] = 0u;
        }
        GroupMemoryBarrierWithGroupSync();
      }
      if (tid < num_rows) {
        s_rows[y_start + tid] = asfloat(s_row_lo[tid]);
      }
      GroupMemoryBarrierWithGroupSync();
    }

    if (tid == 0u) {
      float umax = 1e-7f;
      for (uint y = y0; y < th; ++y) umax = max(umax, s_rows[y]);
      s_shared_v[0].x = umax;
    }
    GroupMemoryBarrierWithGroupSync();
    const float unit = s_shared_v[0].x;
    const float inv_unit = 1.f / unit;

    const uint aligned_cols = ROW_WORDS * 32u;
    const uint aligned_total = th * aligned_cols;
    float3 fit = float3(0.f, 0.f, 0.f);
    [loop] for (uint iter = 0u; iter < 6u; ++iter) {
      float m00 = 0.f, m01 = 0.f, m02 = 0.f, m11 = 0.f, m12 = 0.f, m22 = 0.f;
      float r0 = 0.f, r1 = 0.f, r2 = 0.f;
      const float y_thresh = (iter < 3u) ? 0.25f : -0.3f;
      const float inv_sig = (iter < 2u) ? (1.f / 0.25f) : (1.f / 0.06f);
      const uint row_begin = (iter < 3u) ? y_start : uint(0.2f * float(th));
      const uint idx_begin = row_begin * aligned_cols;
      for (uint idx = idx_begin + tid; idx < aligned_total; idx += SOLVE_THREADS) {
        uint ty = idx / aligned_cols;
        uint tx = idx - ty * aligned_cols;
        if (tx >= tw) continue;
        float y = (float(ty) + 0.5f) * inv_th - 0.5f;
        if (y <= y_thresh) continue;
        float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
        float lo = tiles_tex.Load(int3(tx, ty, 0)).z;
        float base = (iter == 0u) ? s_rows[ty] : (fit.x + fit.y * x + fit.z * y);
        float ref = max(base, 0.06f * unit);
        float inv_ref = rcp(ref);
        float d = ((lo - base) * inv_ref) * inv_sig;
        if (abs(d) > 4.5f) continue;
        float inv_ref_n = unit * inv_ref;
        float w = exp2(-d * d * 1.44269504f) * (inv_ref_n * inv_ref_n);
        float lo_n = lo * inv_unit;
        m00 += w; m01 += w * x; m02 += w * y;
        m11 += w * x * x; m12 += w * x * y; m22 += w * y * y;
        r0 += w * lo_n; r1 += w * x * lo_n; r2 += w * y * lo_n;
      }
      Reduce9(tid, m00, m01, m02, m11, m12, m22, r0, r1, r2);
      if (tid == 0u) {
        float3 solved = SolveSym3x3(s_red[0][0] + 1e-6f, s_red[0][1], s_red[0][2],
                                    s_red[0][3] + 1e-6f, s_red[0][4], s_red[0][5] + 1e-6f,
                                    s_red[0][6], s_red[0][7], s_red[0][8]);
        s_shared_v[0].xyz = solved * unit;
      }
      GroupMemoryBarrierWithGroupSync();
      fit = s_shared_v[0].xyz;
    }

    float z_hit = 0.f, z_tot = 0.f;
    for (uint idx = y_start * aligned_cols + tid; idx < aligned_total; idx += SOLVE_THREADS) {
      uint ty = idx / aligned_cols;
      uint tx = idx - ty * aligned_cols;
      if (tx >= tw) continue;
      float y = (float(ty) + 0.5f) * inv_th - 0.5f;
      if (y <= 0.25f) continue;
      float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
      float lo = tiles_tex.Load(int3(tx, ty, 0)).z;
      float base = fit.x + fit.y * x + fit.z * y;
      z_tot += 1.f;
      if (abs(lo - base) < 0.06f * max(base, 0.06f * unit)) z_hit += 1.f;
    }
    const float2 z_res = Reduce2(tid, z_hit, z_tot);
    const float trust = (z_res.y > 0.f) ? (z_res.x / z_res.y) : 0.f;
    if (fit.z > 0.1f * unit && trust > 0.2f) {
      g = fit;
    }

    if (tid < 64u) s_hist_u[tid] = 0u;
    GroupMemoryBarrierWithGroupSync();

    const float seed_half_x = 0.2f / max(aspect, 1e-4f);
    const uint seed_x0 = uint(max(0, int(floor((0.5f - seed_half_x) * float(tw))) - 1));
    const uint seed_x1 = min(tw, uint(ceil((0.5f + seed_half_x) * float(tw))) + 1u);
    const uint seed_y0 = uint(max(0, int(floor(0.16f * float(th))) - 1));
    const uint seed_y1 = min(th, uint(ceil(0.82f * float(th))) + 1u);
    const uint seed_w = (seed_x1 > seed_x0) ? (seed_x1 - seed_x0) : 0u;
    const uint seed_h = (seed_y1 > seed_y0) ? (seed_y1 - seed_y0) : 0u;
    const uint seed_total = seed_w * seed_h;

    for (uint idx = tid; idx < seed_total; idx += SOLVE_THREADS) {
      uint ty = seed_y0 + (idx / seed_w);
      uint tx = seed_x0 + (idx - (ty - seed_y0) * seed_w);
      float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
      float y = (float(ty) + 0.5f) * inv_th - 0.5f;
      float X = x * aspect;
      if (abs(X) >= 0.2f || y <= -0.34f || y >= 0.32f) continue;
      float4 t = tiles_tex.Load(int3(tx, ty, 0));
      if (t.y <= CALIBRA_PERSON_SOLID) continue;
      float lq = t.w;
      if (lq <= -13.f) continue;
      float r = HeightOf(t.x, x, y, g);
      if (r <= 0.2f) continue;
      float xs = X * (1.f / 0.075f);
      float score = exp2(-xs * xs * 1.44269504f + 0.5f * lq);
      uint bi = uint(clamp(int(floor((lq + 14.f) * 4.5f)), 0, 63));
      uint qscore = uint(clamp(score * 65536.f + 0.5f, 0.f, 1048576.f));
      if (qscore > 0u) InterlockedAdd(s_hist_u[bi], qscore);
    }
    GroupMemoryBarrierWithGroupSync();

    if (tid < 64u) {
      float l = (tid > 0u) ? float(s_hist_u[tid - 1u]) : 0.f;
      float c = float(s_hist_u[tid]);
      float r = (tid < 63u) ? float(s_hist_u[tid + 1u]) : 0.f;
      s_soft[tid] = (0.5f * l + c + 0.5f * r) * (1.f / 65536.f);
    }
    GroupMemoryBarrierWithGroupSync();

    if (tid == 0u) {
      float smax = 0.f;
      [loop] for (uint k = 0u; k < 64u; ++k) smax = max(smax, s_soft[k]);
      uint status = 0u;
      uint best = 0u;
      if (smax > 0.f) {
        status = 1u;
        [loop] for (uint k = 0u; k < 64u; ++k) {
          float lv = s_soft[k > 0u ? k - 1u : 0u];
          float rv = s_soft[k < 63u ? k + 1u : 63u];
          if (s_soft[k] >= CALIBRA_PERSON_PEAK * smax && s_soft[k] >= lv && s_soft[k] >= rv) {
            best = k;
          }
        }
        if (prev_has_state) {
          int old = clamp(int(floor((prev_q0 + 14.f) * 4.5f)), 0, 63);
          int k0 = max(old - 1, 0);
          int k1 = min(old + 1, 63);
          int near_k = k0;
          float near_v = s_soft[k0];
          for (int k = k0 + 1; k <= k1; ++k) {
            if (s_soft[k] > near_v) {
              near_v = s_soft[k];
              near_k = k;
            }
          }
          if (near_v >= CALIBRA_PERSON_KEEP * smax) {
            best = uint(near_k);
          } else if (prev_wait + dt < CALIBRA_PERSON_WAIT) {
            status = 2u;
          }
        }
      }
      s_shared_u[0] = status;
      s_shared_u[1] = best;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint bin_status = s_shared_u[0];
    const int best_bin = int(s_shared_u[1]);
    if (bin_status == 2u) {
      new_wait = prev_wait + dt;
    } else if (bin_status == 1u) {
      float sum_lqm = 0.f, sum_m = 0.f;
      for (uint idx = tid; idx < seed_total; idx += SOLVE_THREADS) {
        uint ty = seed_y0 + (idx / seed_w);
        uint tx = seed_x0 + (idx - (ty - seed_y0) * seed_w);
        float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
        float y = (float(ty) + 0.5f) * inv_th - 0.5f;
        float X = x * aspect;
        if (abs(X) >= 0.2f || y <= -0.34f || y >= 0.32f) continue;
        float4 t = tiles_tex.Load(int3(tx, ty, 0));
        if (t.y <= CALIBRA_PERSON_SOLID) continue;
        float lq = t.w;
        if (lq <= -13.f) continue;
        float r = HeightOf(t.x, x, y, g);
        if (r <= 0.2f) continue;
        int bi = clamp(int(floor((lq + 14.f) * 4.5f)), 0, 63);
        if (abs(bi - best_bin) > 1) continue;
        float xs = X * (1.f / 0.075f);
        float xm = X * (1.f / 0.04f);
        float mid = exp2(-(xs * xs + xm * xm) * 1.44269504f + 0.5f * lq);
        sum_lqm += lq * mid;
        sum_m += mid;
      }
      const float2 q0_r1 = Reduce2(tid, sum_lqm, sum_m);
      if (q0_r1.y > 0.f) {
        const float q0_first = q0_r1.x / q0_r1.y;
        float sum_lqm2 = 0.f, sum_m2 = 0.f;
        for (uint idx = tid; idx < seed_total; idx += SOLVE_THREADS) {
          uint ty = seed_y0 + (idx / seed_w);
          uint tx = seed_x0 + (idx - (ty - seed_y0) * seed_w);
          float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
          float y = (float(ty) + 0.5f) * inv_th - 0.5f;
          float X = x * aspect;
          if (abs(X) >= 0.2f || y <= -0.34f || y >= 0.32f) continue;
          float4 t = tiles_tex.Load(int3(tx, ty, 0));
          if (t.y <= CALIBRA_PERSON_SOLID) continue;
          float lq = t.w;
          if (lq <= -13.f || lq <= q0_first - 0.05f) continue;
          float r = HeightOf(t.x, x, y, g);
          if (r <= 0.2f) continue;
          int bi = clamp(int(floor((lq + 14.f) * 4.5f)), 0, 63);
          if (abs(bi - best_bin) > 1) continue;
          float xs = X * (1.f / 0.075f);
          float xm = X * (1.f / 0.04f);
          float mid = exp2(-(xs * xs + xm * xm) * 1.44269504f + 0.5f * lq);
          sum_lqm2 += lq * mid;
          sum_m2 += mid;
        }
        const float2 q0_r2 = Reduce2(tid, sum_lqm2, sum_m2);
        const float q0 = (q0_r2.y > 0.f) ? (q0_r2.x / q0_r2.y) : q0_first;

        if (tid < th) {
          uint ty = tid;
          float y = (float(ty) + 0.5f) * inv_th - 0.5f;
          float row_max_r = -1e30f;
          bool has_body = false;
          if (y > -0.34f && y < 0.32f) {
            // Only scan center columns where abs(X) < 0.1.
            uint x_span = uint(ceil(0.1f / max(aspect, 1e-4f) * float(tw))) + 2u;
            uint x_lo = (tw / 2u > x_span) ? (tw / 2u - x_span) : 0u;
            uint x_hi = min(tw / 2u + x_span, tw);
            for (uint tx = x_lo; tx < x_hi; ++tx) {
              float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
              if (abs(x * aspect) >= 0.1f) continue;
              float4 t = tiles_tex.Load(int3(tx, ty, 0));
              if (t.y <= CALIBRA_PERSON_SOLID) continue;
              float lq = t.w;
              if (lq <= -13.f || abs(lq - q0) >= 0.1f) continue;
              float r = HeightOf(t.x, x, y, g);
              if (r <= 0.2f) continue;
              has_body = true;
              row_max_r = max(row_max_r, r);
            }
          }
          s_rows[ty] = has_body ? row_max_r : -1e30f;
        }
        GroupMemoryBarrierWithGroupSync();

        if (tid == 0u) {
          uint tall_cnt = 0u;
          uint min_r = th, max_r = 0u;
          float top_r = 0.f;
          for (uint y = 0u; y < th; ++y) {
            if (s_rows[y] > -1e20f) {
              tall_cnt += 1u;
              min_r = min(min_r, y);
              max_r = max(max_r, y);
              top_r = max(top_r, s_rows[y]);
            }
          }
          s_shared_u[0] = tall_cnt;
          s_shared_u[1] = (tall_cnt > 0u) ? (max_r - min_r + 1u) : 0u;
          s_shared_v[0].x = min(top_r, 1.f);
        }
        GroupMemoryBarrierWithGroupSync();

        if (s_shared_u[0] >= 4u) {
          const float top = s_shared_v[0].x;
          const float span_h = float(s_shared_u[1]);
          const float full = (g.z > 0.f) ? (exp2(q0) / g.z * float(th) * top) : 0.f;
          step = CALIBRA_PERSON_STEP * clamp(max(span_h, full), 26.f, 80.f);
          low_r_thresh = CALIBRA_PERSON_LOW * top;

          // Coalesced 32-texel-per-warp wall_use bitmask build into s_allowed.
          const bool wave32 = (WaveGetLaneCount() == 32u);
          if (!wave32) {
            for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
              s_allowed[wi / ROW_WORDS][wi % ROW_WORDS] = 0u;
            }
            GroupMemoryBarrierWithGroupSync();
          }
          float wall_cnt = 0.f;
          for (uint idx = tid; idx < aligned_total; idx += SOLVE_THREADS) {
            uint ty = idx / aligned_cols;
            uint tx = idx - ty * aligned_cols;
            uint w = tx >> 5u;
            bool is_w = false;
            if (tx < tw) {
              float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
              if (abs(x * aspect) > 0.1f) {
                float y = (float(ty) + 0.5f) * inv_th - 0.5f;
                float4 t = tiles_tex.Load(int3(tx, ty, 0));
                if (t.w > q0 - 0.6f && t.w < q0 + 0.02f && HeightOf(t.x, x, y, g) > 0.25f) {
                  is_w = true;
                  wall_cnt += 1.f;
                }
              }
            }
            if (wave32) {
              uint wb = WaveActiveBallot(is_w).x;
              if (WaveIsFirstLane()) s_allowed[ty][w] = wb;
            } else if (is_w) {
              InterlockedOr(s_allowed[ty][w], 1u << (tx & 31u));
            }
          }
          const uint wall_use_count = uint(Reduce2(tid, wall_cnt, 0.f).x + 0.5f);

          if (wall_use_count >= 200u) {
            if (tid == 0u) {
              s_shared_u[2] = 0u;
              s_shared_u[3] = wall_use_count / 2u;
            }
            GroupMemoryBarrierWithGroupSync();
            // 5 radix passes (bits 31..12 = sign + 8 exponent + 11 mantissa bits -> 0.05% precision for IRLS init).
            [loop] for (int shift = 28; shift >= 12; shift -= 4) {
              if (tid < 16u) s_u16[tid] = 0u;
              GroupMemoryBarrierWithGroupSync();
              uint prefix = s_shared_u[2];
              uint mask = (shift == 28) ? 0u : (~0u << (shift + 4));
              for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
                uint ty = wi / ROW_WORDS;
                uint w = wi - ty * ROW_WORDS;
                uint bits = s_allowed[ty][w];
                while (bits != 0u) {
                  uint bpos = firstbitlow(bits);
                  bits &= (bits - 1u);
                  uint tx = (w << 5u) + bpos;
                  uint u = FloatToOrderUint(tiles_tex.Load(int3(tx, ty, 0)).x);
                  if ((u & mask) == prefix) {
                    InterlockedAdd(s_u16[(u >> uint(shift)) & 15u], 1u);
                  }
                }
              }
              GroupMemoryBarrierWithGroupSync();
              if (tid == 0u) {
                uint rem = s_shared_u[3];
                uint pick = 0u;
                bool picked = false;
                [loop] for (uint bi = 0u; bi < 16u; ++bi) {
                  if (!picked) {
                    if (rem < s_u16[bi]) { pick = bi; picked = true; }
                    else { rem -= s_u16[bi]; }
                  }
                }
                s_shared_u[2] |= (pick << uint(shift));
                s_shared_u[3] = rem;
              }
              GroupMemoryBarrierWithGroupSync();
            }
            const float wall_med = max(asfloat(s_shared_u[2]), 1e-7f);
            const float inv_med = 1.f / wall_med;
            float3 wfit = float3(wall_med, 0.f, 0.f);
            [loop] for (uint iter = 0u; iter < 6u; ++iter) {
              float m00 = 0.f, m01 = 0.f, m02 = 0.f, m11 = 0.f, m12 = 0.f, m22 = 0.f;
              float r0 = 0.f, r1 = 0.f, r2 = 0.f;
              const float inv_sig = (iter < 2u) ? (1.f / 0.12f) : (1.f / 0.03f);
              for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
                uint ty = wi / ROW_WORDS;
                uint w = wi - ty * ROW_WORDS;
                float y = (float(ty) + 0.5f) * inv_th - 0.5f;
                uint bits = s_allowed[ty][w];
                while (bits != 0u) {
                  uint bpos = firstbitlow(bits);
                  bits &= (bits - 1u);
                  uint tx = (w << 5u) + bpos;
                  float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
                  float tq = tiles_tex.Load(int3(tx, ty, 0)).x;
                  float base = (iter == 0u) ? wall_med : max(wfit.x + wfit.y * x + wfit.z * y, 1e-7f);
                  float d = ((tq - base) / base) * inv_sig;
                  float wt = exp(-d * d);
                  float tq_n = tq * inv_med;
                  m00 += wt; m01 += wt * x; m02 += wt * y;
                  m11 += wt * x * x; m12 += wt * x * y; m22 += wt * y * y;
                  r0 += wt * tq_n; r1 += wt * x * tq_n; r2 += wt * y * tq_n;
                }
              }
              Reduce9(tid, m00, m01, m02, m11, m12, m22, r0, r1, r2);
              if (tid == 0u) {
                float3 solved = SolveSym3x3(s_red[0][0] + 1e-6f, s_red[0][1], s_red[0][2],
                                            s_red[0][3] + 1e-6f, s_red[0][4], s_red[0][5] + 1e-6f,
                                            s_red[0][6], s_red[0][7], s_red[0][8]);
                s_shared_v[0].xyz = solved * wall_med;
              }
              GroupMemoryBarrierWithGroupSync();
              wfit = s_shared_v[0].xyz;
            }
            float on_cnt = 0.f;
            for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
              uint ty = wi / ROW_WORDS;
              uint w = wi - ty * ROW_WORDS;
              float y = (float(ty) + 0.5f) * inv_th - 0.5f;
              uint bits = s_allowed[ty][w];
              while (bits != 0u) {
                uint bpos = firstbitlow(bits);
                bits &= (bits - 1u);
                uint tx = (w << 5u) + bpos;
                float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
                float tq = tiles_tex.Load(int3(tx, ty, 0)).x;
                float base = max(wfit.x + wfit.y * x + wfit.z * y, 1e-7f);
                if (abs(tq / base - 1.f) < CALIBRA_PERSON_BACK) on_cnt += 1.f;
              }
            }
            const float wall_on = Reduce2(tid, on_cnt, 0.f).x;
            if (wall_on > 0.5f * float(wall_use_count) && wall_on > 0.1f * float(total_tiles)) {
              b = wfit;
            }
          }

          const float slab_thresh = max(CALIBRA_PERSON_SLAB * step, 0.3f);
          [loop] for (uint attempt = 0u; attempt < 2u; ++attempt) {
            const float s = step * ((attempt == 0u) ? 1.f : 0.5f);
            if (!wave32) {
              for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
                uint ty = wi / ROW_WORDS, w = wi % ROW_WORDS;
                s_m[ty][w] = 0u; s_allowed[ty][w] = 0u; s_side[ty][w] = 0u; s_down[ty][w] = 0u;
              }
              GroupMemoryBarrierWithGroupSync();
            }
            for (uint idx = tid; idx < aligned_total; idx += SOLVE_THREADS) {
              uint ty = idx / aligned_cols;
              uint tx = idx - ty * aligned_cols;
              uint w = tx >> 5u;
              bool is_m = false, is_a = false, is_s = false, is_d = false;
              if (tx < tw) {
                float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
                float y = (float(ty) + 0.5f) * inv_th - 0.5f;
                float X = x * aspect;
                float4 t = tiles_tex.Load(int3(tx, ty, 0));
                float tq = t.x, solid = t.y, lq = t.w;
                float r = HeightOf(tq, x, y, g);
                bool high = (r > low_r_thresh);
                bool on_w = OnWall(tq, x, y, b);
                bool slab = (abs(lq - q0) < slab_thresh) && !on_w;
                bool seed = (abs(X) < 0.2f) && (y > -0.34f) && (y < 0.32f) && (r > 0.2f) && (solid > CALIBRA_PERSON_SOLID) && (lq > -13.f);
                bool core = seed && (abs(X) < 0.1f) && (abs(lq - q0) < 1.2f * step) && slab;
                is_m = core && high;
                is_a = is_m || (slab && high && ((solid > CALIBRA_PERSON_SOLID) || (r > 0.6f * top)));
                if (tx + 1u < tw) {
                  is_s = abs(tiles_tex.Load(int3(tx + 1u, ty, 0)).w - lq) < s;
                }
                if (ty + 1u < th) {
                  is_d = abs(tiles_tex.Load(int3(tx, ty + 1u, 0)).w - lq) < s;
                }
              }
              if (wave32) {
                uint bm = WaveActiveBallot(is_m).x;
                uint ba = WaveActiveBallot(is_a).x;
                uint bs = WaveActiveBallot(is_s).x;
                uint bd = WaveActiveBallot(is_d).x;
                if (WaveIsFirstLane()) {
                  s_m[ty][w] = bm; s_allowed[ty][w] = ba; s_side[ty][w] = bs; s_down[ty][w] = bd;
                }
              } else {
                uint bit = 1u << (tx & 31u);
                if (is_m) InterlockedOr(s_m[ty][w], bit);
                if (is_a) InterlockedOr(s_allowed[ty][w], bit);
                if (is_s) InterlockedOr(s_side[ty][w], bit);
                if (is_d) InterlockedOr(s_down[ty][w], bit);
              }
            }
            GroupMemoryBarrierWithGroupSync();

            // Single RunGrow call site via phase=0 (upper) / phase=1 (lower) to halve shader binary size!
            bool skip_attempt = false;
            [loop] for (uint phase = 0u; phase < 2u; ++phase) {
              if (phase == 1u) {
                float m_sum = 0.f;
                for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
                  uint ty = wi / ROW_WORDS, w = wi % ROW_WORDS;
                  uint mv = s_m[ty][w];
                  s_upper[ty][w] = mv;
                  m_sum += float(countbits(mv));
                }
                if (Reduce2(tid, m_sum, 0.f).x < 6.f) { skip_attempt = true; break; }

                if (tid < th) s_bhist[tid] = 0u;
                GroupMemoryBarrierWithGroupSync();

                if (tid < tw) {
                  uint tx = tid;
                  int bot = -1;
                  uint w = tx >> 5u, bit = 1u << (tx & 31u);
                  [loop] for (int ty = int(th) - 1; ty >= 0; --ty) {
                    if ((s_m[uint(ty)][w] & bit) != 0u) { bot = ty; break; }
                  }
                  s_bottom[tx] = bot;
                  if (bot >= 0) InterlockedAdd(s_bhist[uint(bot)], 1u);
                }
                GroupMemoryBarrierWithGroupSync();

                if (tid == 0u) {
                  uint valid_cnt = 0u;
                  [loop] for (uint y = 0u; y < th; ++y) valid_cnt += s_bhist[y];
                  float pos = 0.5f * float(max(valid_cnt, 1u) - 1u);
                  uint i0 = uint(floor(pos));
                  uint i1 = min(i0 + 1u, max(valid_cnt, 1u) - 1u);
                  float frac = pos - float(i0);
                  uint acc = 0u, v0_ = 0u, v1_ = 0u;
                  bool got0 = false, got1 = false;
                  [loop] for (uint y = 0u; y < th; ++y) {
                    acc += s_bhist[y];
                    if (!got0 && acc > i0) { v0_ = y; got0 = true; }
                    if (!got1 && acc > i1) { v1_ = y; got1 = true; }
                  }
                  s_shared_v[1].x = lerp(float(v0_), float(v1_), frac) - 6.f;
                }
                GroupMemoryBarrierWithGroupSync();

                if (tid < tw) {
                  s_under[tid] = (s_bottom[tid] >= 0 && float(s_bottom[tid]) >= s_shared_v[1].x) ? 1u : 0u;
                }
                GroupMemoryBarrierWithGroupSync();

                uint dilated_u = 0u;
                if (tid < tw) {
                  uint pl = (tid > 0u) ? (tid - 1u) : (tw - 1u);
                  uint pr = (tid + 1u < tw) ? (tid + 1u) : 0u;
                  dilated_u = s_under[tid] | s_under[pl] | s_under[pr];
                }
                GroupMemoryBarrierWithGroupSync();
                if (tid < tw) s_under[tid] = dilated_u;
                GroupMemoryBarrierWithGroupSync();

                if (!wave32) {
                  for (uint wi = tid; wi < th * ROW_WORDS; wi += SOLVE_THREADS) {
                    s_allowed[wi / ROW_WORDS][wi % ROW_WORDS] = s_m[wi / ROW_WORDS][wi % ROW_WORDS];
                  }
                  GroupMemoryBarrierWithGroupSync();
                }
                for (uint idx = tid; idx < aligned_total; idx += SOLVE_THREADS) {
                  uint ty = idx / aligned_cols;
                  uint tx = idx - ty * aligned_cols;
                  uint w = tx >> 5u;
                  bool add_low = false;
                  if (tx < tw && s_under[tx] != 0u) {
                    float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
                    float y = (float(ty) + 0.5f) * inv_th - 0.5f;
                    float4 t = tiles_tex.Load(int3(tx, ty, 0));
                    if (t.y > CALIBRA_PERSON_SOLID && abs(t.w - q0) < slab_thresh) {
                      float r = HeightOf(t.x, x, y, g);
                      if (r <= low_r_thresh && r > CALIBRA_PERSON_FOOT && !OnWall(t.x, x, y, b)) {
                        add_low = true;
                      }
                    }
                  }
                  if (wave32) {
                    uint ba = WaveActiveBallot(add_low).x;
                    if (WaveIsFirstLane()) s_allowed[ty][w] = s_m[ty][w] | ba;
                  } else if (add_low) {
                    InterlockedOr(s_allowed[ty][w], 1u << (tx & 31u));
                  }
                }
                GroupMemoryBarrierWithGroupSync();
              }
              RunGrow(tid, tw, th);
            }
            if (skip_attempt) continue;

            // Bit-parallel row self-check: zero texture loads, zero bit-loops!
            // Upper-body bits (s_upper) have r > low_r_thresh; newly added bits (s_m & ~s_upper) have r <= low_r_thresh.
            if (tid < th) {
              uint ty = tid;
              uint row_tot = 0u, row_low = 0u;
              uint r_min_c = tw, r_max_c = 0u;
              [unroll] for (uint w = 0u; w < ROW_WORDS; ++w) {
                uint bits = s_m[ty][w];
                if (bits != 0u) {
                  row_tot += countbits(bits);
                  row_low += countbits(bits & ~s_upper[ty][w]);
                  r_min_c = min(r_min_c, (w << 5u) + firstbitlow(bits));
                  r_max_c = max(r_max_c, (w << 5u) + firstbithigh(bits));
                }
              }
              uint r_lr = ((row_tot > 0u && r_min_c == 0u) ? 1u : 0u)
                        | ((row_tot > 0u && r_max_c + 1u == tw) ? 2u : 0u);
              s_red[ty][0] = float(row_tot);
              s_red[ty][1] = float(row_low);
              s_red[ty][2] = float(r_min_c);
              s_red[ty][3] = float(r_max_c);
              s_red[ty][4] = float(r_lr);
            }
            GroupMemoryBarrierWithGroupSync();

            if (tid == 0u) {
              uint total_m = 0u, low_m = 0u;
              uint min_row = th, max_row = 0u, min_col = tw, max_col = 0u, lr_bits = 0u;
              for (uint ty = 0u; ty < th; ++ty) {
                uint rt = uint(s_red[ty][0]);
                if (rt > 0u) {
                  total_m += rt;
                  low_m += uint(s_red[ty][1]);
                  min_row = min(min_row, ty);
                  max_row = max(max_row, ty);
                  min_col = min(min_col, uint(s_red[ty][2]));
                  max_col = max(max_col, uint(s_red[ty][3]));
                  lr_bits |= uint(s_red[ty][4]);
                }
              }
              bool ok = false;
              if (total_m > 0u) {
                bool wide = float(max_col - min_col + 1u) > 1.7f * float(max_row - min_row + 1u) + 6.f;
                bool span_lr = (lr_bits == 3u);
                bool too_low = float(low_m) > 0.62f * float(total_m);
                bool too_big = float(total_m) > 0.62f * float(total_tiles);
                ok = !(wide || span_lr || too_low || too_big);
              }
              s_shared_u[4] = ok ? 1u : 0u;
            }
            GroupMemoryBarrierWithGroupSync();

            if (s_shared_u[4] != 0u) {
              found = true;
              new_has_state = true;
              new_q0 = q0;
              new_wait = 0.f;
              break;
            }
          }
        }
      }
    }
  }

  if (tid == 0u) {
    float out_has_state = new_has_state ? 1.f : 0.f;
    float out_q0 = new_q0;
    float out_wait = new_wait;
    float out_presence = 0.f;
    float out_miss = 0.f;
    float out_found = found ? 1.f : 0.f;
    float out_step = step;
    float out_low_r = low_r_thresh;
    float3 out_g = g;
    float3 out_b = b;
    float out_active = 0.f;

    if (found) {
      out_presence = min(1.f, prev_presence + dt / CALIBRA_PERSON_RISE_SECONDS);
      out_miss = 0.f;
      out_active = 1.f;
      s_shared_u[5] = 1u;
      s_shared_u[6] = 0u;
    } else if (!is_reset && prev_presence >= CALIBRA_PERSON_CLEAR_WEIGHT) {
      float mtime = prev_miss_time + dt;
      float w = prev_presence;
      if (mtime > CALIBRA_PERSON_HOLD_SECONDS) {
        float decay_dt = min(dt, mtime - CALIBRA_PERSON_HOLD_SECONDS);
        w = prev_presence * exp(-decay_dt / CALIBRA_PERSON_DECAY_SECONDS);
      }
      if (w < CALIBRA_PERSON_CLEAR_WEIGHT) {
        out_has_state = 0.f; out_q0 = 0.f; out_wait = 0.f; out_presence = 0.f;
        out_miss = 0.f; out_step = 0.f; out_low_r = 0.f;
        out_g = float3(0.f, 0.f, 0.f); out_b = float3(0.f, 0.f, 0.f); out_active = 0.f;
        s_shared_u[5] = 0u;
        s_shared_u[6] = 1u;
      } else {
        out_presence = w;
        out_miss = mtime;
        out_step = prev_s1.z;
        out_low_r = prev_s1.w;
        out_g = prev_s2.xyz;
        out_b = prev_s3.xyz;
        out_active = 1.f;
        s_shared_u[5] = 0u;
        s_shared_u[6] = 0u;
      }
    } else {
      if (is_reset) { out_has_state = 0.f; out_q0 = 0.f; out_wait = 0.f; }
      out_presence = 0.f; out_miss = 0.f; out_step = 0.f; out_low_r = 0.f;
      out_g = float3(0.f, 0.f, 0.f); out_b = float3(0.f, 0.f, 0.f); out_active = 0.f;
      s_shared_u[5] = 0u;
      s_shared_u[6] = 1u;
    }

    state_tex[uint2(0, 0)] = float4(out_has_state, out_q0, out_wait, out_presence);
    state_tex[uint2(1, 0)] = float4(out_miss, out_found, out_step, out_low_r);
    state_tex[uint2(2, 0)] = float4(out_g, 0.f);
    state_tex[uint2(3, 0)] = float4(out_b, out_active);
  }
  GroupMemoryBarrierWithGroupSync();

  const bool update_ref = (s_shared_u[5] != 0u);
  const bool clear_ref = (s_shared_u[6] != 0u);

  // Only 450 UAV stores (5 x 90 R32_UINT) instead of 25,276!
  // When holding (!update_ref && !clear_ref), tile_bits_out retains previous frame's tile mask bits.
  if (update_ref || clear_ref) {
    if (tid < CALIBRA_PERSON_MAX_TH * ROW_WORDS) {
      uint ty = tid / ROW_WORDS;
      uint w = tid - ty * ROW_WORDS;
      tile_bits_out[uint2(w, ty)] = (update_ref && ty < th) ? s_m[ty][w] : 0u;
    }
  }
}

#elif CALIBRA_PERSON_PASS == 2

Texture2D<float> depth_texture : register(t0);
Texture2D<float4> tiles_tex : register(t1);
Texture2D<uint> tile_bits_tex : register(t2);
Texture2D<float4> state_tex : register(t3);
Texture2D<float4> prior_tex : register(t4);       // optional tracking meta when extra0 != 0
RWTexture2D<float> pixel_closed_out : register(u0);  // depth_width x depth_height R8_UNORM

groupshared uint s_raw[20][20];
groupshared uint s_dil[18][18];
groupshared float s_ref[8][8];

bool TileBit(uint tx, uint ty) {
  return ((tile_bits_tex.Load(int3(tx >> 5u, ty, 0)) >> (tx & 31u)) & 1u) != 0u;
}

float ComputeTileRef(uint tx, uint ty) {
  float acc = 0.f, cnt = 0.f;
  const uint w_c = tx >> 5u;
  const uint bit_c = tx & 31u;
  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    int ny = int(ty) + dy;
    if (ny < 0 || ny >= int(tile_height)) continue;
    uint word_c = tile_bits_tex.Load(int3(w_c, ny, 0));
    if (bit_c > 0u && bit_c < 31u) {
      if ((word_c & (7u << (bit_c - 1u))) == 0u) continue;
    }
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      int nx = int(tx) + dx;
      if (nx < 0 || nx >= int(tile_width)) continue;
      uint w = uint(nx) >> 5u;
      uint word = (w == w_c) ? word_c : tile_bits_tex.Load(int3(w, ny, 0));
      if (((word >> (uint(nx) & 31u)) & 1u) == 0u) continue;
      float wt = (dx == 0 && dy == 0) ? 1.f : 0.25f;
      acc += wt * tiles_tex.Load(int3(nx, ny, 0)).x;
      cnt += wt;
    }
  }
  return (cnt > 0.f) ? (acc / max(cnt, 1e-9f)) : 0.f;
}

uint EvalPaint(int2 p, uint max_w, uint max_h, uint tx0, uint ty0, bool use_cache,
               float3 g, float3 b, float step, float low_r) {
  if (p.x < 0 || p.y < 0 || uint(p.x) >= max_w || uint(p.y) >= max_h) return 0u;
  uint tx = uint(p.x) / tile_size;
  uint ty = uint(p.y) / tile_size;
  float ref = use_cache ? s_ref[ty - ty0][tx - tx0] : ComputeTileRef(tx, ty);
  if (ref <= 0.f) return 0u;
  float d = depth_texture.Load(int3(int2(depth_x, depth_y) + p, 0));
  if (!isfinite(d)) return 0u;
  float q = max(((flags & CALIBRA_PERSON_FLAG_INVERTED) != 0u) ? d : (1.f - d), 0.f);
  float x = (float(p.x) + 0.5f) / float(max_w) - 0.5f;
  float y = (float(p.y) + 0.5f) / float(max_h) - 0.5f;
  float r = 1.f - max(g.x + g.y * x + g.z * y, 0.f) / max(q, 1e-7f);
  if (r <= CALIBRA_PERSON_FOOT) return 0u;
  float wp = b.x + b.y * x + b.z * y;
  if (wp > 0.f && q < wp * (1.f + CALIBRA_PERSON_BACK)) return 0u;
  float thresh = ((r > low_r) ? CALIBRA_PERSON_PIXEL : CALIBRA_PERSON_PIXEL_LOW) * step;
  float diff = abs(log2(max(q, 1e-7f) / max(ref, 1e-7f)));
  return (diff < thresh) ? 1u : 0u;
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  if (extra0 != 0u && prior_tex.Load(int3(2, 0, 0)).w < 0.5f) return;
  const float4 s1 = state_tex.Load(int3(1, 0, 0));
  const float4 s2 = state_tex.Load(int3(2, 0, 0));
  const float4 s3 = state_tex.Load(int3(3, 0, 0));
  const bool active = (s3.w > 0.5f) && ((flags & CALIBRA_PERSON_FLAG_NO_DEPTH) == 0u);
  const uint2 out_p = gid.xy * 16u + gtid.xy;

  if (!active) {
    if (out_p.x < depth_width && out_p.y < depth_height) {
      pixel_closed_out[out_p] = 0.f;
    }
    return;
  }

  const uint max_w = tile_width * tile_size;
  const uint max_h = tile_height * tile_size;
  const int2 origin = int2(gid.xy * 16u) - int2(2, 2);

  // Zero-barrier uniform bitmask pre-check (all lanes read same <= 4 L1-cached uint32 words!).
  const uint tx0 = uint(max(origin.x, 0)) / tile_size;
  const uint ty0 = uint(max(origin.y, 0)) / tile_size;
  const uint tx1 = min(uint(max(origin.x + 19, 0)) / tile_size, tile_width - 1u);
  const uint ty1 = min(uint(max(origin.y + 19, 0)) / tile_size, tile_height - 1u);
  const uint ex0 = (tx0 > 0u) ? (tx0 - 1u) : 0u;
  const uint ey0 = (ty0 > 0u) ? (ty0 - 1u) : 0u;
  const uint ex1 = min(tx1 + 1u, tile_width - 1u);
  const uint ey1 = min(ty1 + 1u, tile_height - 1u);
  const uint w0 = ex0 >> 5u;
  const uint w1 = ex1 >> 5u;
  uint any_bits = 0u;
  for (uint ty = ey0; ty <= ey1; ++ty) {
    for (uint w = w0; w <= w1; ++w) {
      uint lo_b = (w == w0) ? (ex0 & 31u) : 0u;
      uint hi_b = (w == w1) ? (ex1 & 31u) : 31u;
      uint span = hi_b - lo_b + 1u;
      uint mask = (span >= 32u) ? 0xFFFFFFFFu : (((1u << span) - 1u) << lo_b);
      any_bits |= (tile_bits_tex.Load(int3(w, ty, 0)) & mask);
    }
  }
  if (any_bits == 0u) {
    if (out_p.x < depth_width && out_p.y < depth_height) {
      pixel_closed_out[out_p] = 0.f;
    }
    return;
  }

  const uint nx = tx1 - tx0 + 1u;
  const uint ny = ty1 - ty0 + 1u;
  const bool use_cache = (nx <= 8u && ny <= 8u);
  if (use_cache) {
    const uint ntot = nx * ny;
    if (flat < ntot) {
      uint ly = flat / nx;
      uint lx = flat - ly * nx;
      s_ref[ly][lx] = ComputeTileRef(tx0 + lx, ty0 + ly);
    }
    GroupMemoryBarrierWithGroupSync();
  }

  const float step = s1.z;
  const float low_r = s1.w;
  const float3 g = s2.xyz;
  const float3 b = s3.xyz;

  for (uint idx = flat; idx < 400u; idx += 256u) {
    uint ly = idx / 20u;
    uint lx = idx - ly * 20u;
    s_raw[ly][lx] = EvalPaint(origin + int2(int(lx), int(ly)), max_w, max_h, tx0, ty0, use_cache, g, b, step, low_r);
  }
  GroupMemoryBarrierWithGroupSync();

  for (uint idx = flat; idx < 324u; idx += 256u) {
    uint ly = idx / 18u;
    uint lx = idx - ly * 18u;
    uint ry = ly + 1u, rx = lx + 1u;
    s_dil[ly][lx] = s_raw[ry][rx] | s_raw[ry - 1u][rx] | s_raw[ry + 1u][rx] | s_raw[ry][rx - 1u] | s_raw[ry][rx + 1u];
  }
  GroupMemoryBarrierWithGroupSync();

  if (out_p.x < depth_width && out_p.y < depth_height) {
    uint dy = gtid.y + 1u, dx = gtid.x + 1u;
    uint c = s_dil[dy][dx];
    uint u = (out_p.y > 0u) ? s_dil[dy - 1u][dx] : 1u;
    uint d = (out_p.y + 1u < depth_height) ? s_dil[dy + 1u][dx] : 1u;
    uint l = (out_p.x > 0u) ? s_dil[dy][dx - 1u] : 1u;
    uint r = (out_p.x + 1u < depth_width) ? s_dil[dy][dx + 1u] : 1u;
    pixel_closed_out[out_p] = ((c & u & d & l & r) != 0u) ? 1.f : 0.f;
  }
}

#elif CALIBRA_PERSON_PASS == 3

Texture2D<float> pixel_closed_tex : register(t0);
RWTexture2D<float> soft_mask_out : register(u0);      // canvas_width x canvas_height R16_FLOAT (0..1)
SamplerState linear_clamp : register(s0);

groupshared float s_tile[24][40];
groupshared float s_horz[24][32];
groupshared uint s_flags;

float SampleDejitterBilinear(int2 cp, float2 inv_canvas, float2 jitter_uv) {
  int2 cc = clamp(cp, int2(0, 0), int2(int(canvas_width) - 1, int(canvas_height) - 1));
  float2 uv = (float2(cc) + 0.5f) * inv_canvas + jitter_uv;
  return pixel_closed_tex.SampleLevel(linear_clamp, uv, 0.f);
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  const uint y_out = gid.y * 16u + gtid.y;
  const uint x0_out = gid.x * 32u + gtid.x;
  const uint x1_out = x0_out + 16u;

  if (flat == 0u) s_flags = 0u;
  GroupMemoryBarrierWithGroupSync();

  const float2 inv_canvas = 1.f / float2(canvas_width, canvas_height);
  const float2 jitter_uv = float2(jitter_x, jitter_y) / float2(depth_width, depth_height);
  const int2 origin = int2(int(gid.x * 32u) - 4, int(gid.y * 16u) - 4);
  bool any_gt0 = false;
  bool any_lt1 = false;
  for (uint idx = flat; idx < 960u; idx += 256u) {
    uint ly = idx / 40u;
    uint lx = idx - ly * 40u;
    float sv = SampleDejitterBilinear(origin + int2(int(lx), int(ly)), inv_canvas, jitter_uv);
    s_tile[ly][lx] = sv;
    if (sv > 0.f) any_gt0 = true;
    if (sv < 1.f) any_lt1 = true;
  }
  uint wf = (WaveActiveAnyTrue(any_gt0) ? 1u : 0u) | (WaveActiveAnyTrue(any_lt1) ? 2u : 0u);
  if (WaveIsFirstLane() && wf != 0u) InterlockedOr(s_flags, wf);
  GroupMemoryBarrierWithGroupSync();

  const uint tile_flags = s_flags;
  if ((tile_flags & 1u) == 0u) {
    if (y_out < canvas_height) {
      if (x0_out < canvas_width) soft_mask_out[uint2(x0_out, y_out)] = 0.f;
      if (x1_out < canvas_width) soft_mask_out[uint2(x1_out, y_out)] = 0.f;
    }
    return;
  }
  if ((tile_flags & 2u) == 0u) {
    if (y_out < canvas_height) {
      if (x0_out < canvas_width) soft_mask_out[uint2(x0_out, y_out)] = 1.f;
      if (x1_out < canvas_width) soft_mask_out[uint2(x1_out, y_out)] = 1.f;
    }
    return;
  }

  // Exact 2x 5-tap box mean with per-pass edge clamp (equals 9-tap tent away from image borders).
  const int x0_base = int(gid.x * 32u);
  const int y0_base = int(gid.y * 16u);
  const bool x_border = (x0_base < 4) || (x0_base + 35 >= int(canvas_width));
  const bool y_border = (y0_base < 4) || (y0_base + 19 >= int(canvas_height));
  for (uint idx = flat; idx < 768u; idx += 256u) {
    uint ly = idx >> 5u;
    uint lx = idx & 31u;
    float h;
    if (!x_border) {
      h = ((s_tile[ly][lx] + s_tile[ly][lx + 8u]) * 1.f
         + (s_tile[ly][lx + 1u] + s_tile[ly][lx + 7u]) * 2.f
         + (s_tile[ly][lx + 2u] + s_tile[ly][lx + 6u]) * 3.f
         + (s_tile[ly][lx + 3u] + s_tile[ly][lx + 5u]) * 4.f
         + s_tile[ly][lx + 4u] * 5.f) * (1.f / 25.f);
    } else {
      int x_out = min(x0_base + int(lx), int(canvas_width) - 1);
      float acc = 0.f;
      [unroll] for (int d = -2; d <= 2; ++d) {
        int cx = clamp(x_out + d, 0, int(canvas_width) - 1);
        int c = clamp(cx - (x0_base - 4), 2, 37);
        acc += (s_tile[ly][c - 2] + s_tile[ly][c - 1] + s_tile[ly][c] + s_tile[ly][c + 1] + s_tile[ly][c + 2]);
      }
      h = acc * (1.f / 25.f);
    }
    s_horz[ly][lx] = h;
  }
  GroupMemoryBarrierWithGroupSync();

  if (y_out < canvas_height) {
    const uint ly = gtid.y;
    [unroll] for (uint k = 0u; k < 2u; ++k) {
      uint x_out = (k == 0u) ? x0_out : x1_out;
      if (x_out >= canvas_width) break;
      uint lx = gtid.x + k * 16u;
      float v;
      if (!y_border) {
        v = ((s_horz[ly][lx] + s_horz[ly + 8u][lx]) * 1.f
           + (s_horz[ly + 1u][lx] + s_horz[ly + 7u][lx]) * 2.f
           + (s_horz[ly + 2u][lx] + s_horz[ly + 6u][lx]) * 3.f
           + (s_horz[ly + 3u][lx] + s_horz[ly + 5u][lx]) * 4.f
           + s_horz[ly + 4u][lx] * 5.f) * (1.f / 25.f);
      } else {
        float acc = 0.f;
        [unroll] for (int d = -2; d <= 2; ++d) {
          int cy = clamp(int(y_out) + d, 0, int(canvas_height) - 1);
          int r = clamp(cy - (y0_base - 4), 2, 21);
          acc += (s_horz[r - 2][lx] + s_horz[r - 1][lx] + s_horz[r][lx] + s_horz[r + 1][lx] + s_horz[r + 2][lx]);
        }
        v = acc * (1.f / 25.f);
      }
      soft_mask_out[uint2(x_out, y_out)] = saturate(v);
    }
  }
}

#elif CALIBRA_PERSON_PASS == 5 || CALIBRA_PERSON_PASS == 38

Texture2D<float4> change_tex : register(t0);
Texture2D<float> mask_tex : register(t1);      // canvas R8_UNORM (M)
RWTexture2D<float2> reduce_out : register(u0); // (sum(m * dL), sum(m))
RWTexture2D<float4> save_out : register(u1);
#if CALIBRA_PERSON_PASS == 38
Texture2D<float4> hero_depth_tex : register(t2);
RWTexture2D<float4> people_reduce_out : register(u2);
RWTexture2D<float2> hero_reduce_out : register(u3);
groupshared float3 s_people[64];
groupshared float2 s_hero[64];
#endif

groupshared float2 s_acc[64];

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  const uint2 base = gid.xy * 64u + gtid.xy;
  float2 val = float2(0.f, 0.f);
#if CALIBRA_PERSON_PASS == 38
  float3 people = 0.f;
  float2 hero = 0.f;
#endif
  [unroll] for (uint dy = 0u; dy < 4u; ++dy) {
    uint y = base.y + dy * 16u;
    if (y >= canvas_height) break;
    [unroll] for (uint dx = 0u; dx < 4u; ++dx) {
      uint x = base.x + dx * 16u;
      if (x >= canvas_width) break;
      float m = mask_tex.Load(int3(x, y, 0));
#if CALIBRA_PERSON_PASS == 38
      const float4 hd = hero_depth_tex.Load(int3(x, y, 0));
      if (m > 0.f || hd.z > 0.f) {
        const float4 c = change_tex.Load(int3(x, y, 0));
        if (m > 0.f) save_out[uint2(x, y)] = c;
        if (isfinite(c.x)) {
          val += float2(m * c.x, m);
          const float other = hd.z - hd.x;
          people += float3(other * c.x, other, other * hd.y);
          hero += float2(hd.x * c.x, hd.x);
        }
      }
#else
      if (m > 0.f) {
        float4 c = change_tex.Load(int3(x, y, 0));
        save_out[uint2(x, y)] = c;
        if (isfinite(c.x)) val += float2(m * c.x, m);
      }
#endif
    }
  }
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(256u / wsize, 1u);
  const uint wid = flat / wsize;
  float2 wv = WaveActiveSum(val);
#if CALIBRA_PERSON_PASS == 38
  const float3 people_wave = WaveActiveSum(people);
  const float2 hero_wave = WaveActiveSum(hero);
  if (WaveIsFirstLane()) {
    s_people[wid] = people_wave;
    s_hero[wid] = hero_wave;
  }
#endif
  if (WaveIsFirstLane()) s_acc[wid] = wv;
  GroupMemoryBarrierWithGroupSync();

  if (flat == 0u) {
    float2 tot = float2(0.f, 0.f);
    for (uint w = 0u; w < nwaves; ++w) tot += s_acc[w];
    reduce_out[gid.xy] = tot;
#if CALIBRA_PERSON_PASS == 38
    float3 people_total = 0.f;
    float2 hero_total = 0.f;
    for (uint w = 0u; w < nwaves; ++w) {
      people_total += s_people[w];
      hero_total += s_hero[w];
    }
    people_reduce_out[gid.xy] = float4(people_total, tot.y);
    hero_reduce_out[gid.xy] = hero_total;
#endif
  }
}

#elif CALIBRA_PERSON_PASS == 6

Texture2D<float2> reduce_tex : register(t0);
RWTexture2D<float> mean_out : register(u0);

groupshared float2 s_acc[64];

[numthreads(256, 1, 1)]
void main(uint3 gtid : SV_GroupThreadID) {
  const uint tid = gtid.x;
  const uint rw = extra0;
  const uint rh = extra1;
  const uint total = rw * rh;
  float2 sum = float2(0.f, 0.f);
  for (uint idx = tid; idx < total; idx += 256u) {
    uint y = idx / rw;
    uint x = idx - y * rw;
    sum += reduce_tex.Load(int3(x, y, 0));
  }
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(256u / wsize, 1u);
  const uint wid = tid / wsize;
  float2 wv = WaveActiveSum(sum);
  if (WaveIsFirstLane()) s_acc[wid] = wv;
  GroupMemoryBarrierWithGroupSync();

  if (tid == 0u) {
    float2 tot = float2(0.f, 0.f);
    for (uint w = 0u; w < nwaves; ++w) tot += s_acc[w];
    float mean = (tot.y > 1e-4f) ? (tot.x / tot.y) : 0.f;
    mean_out[uint2(0, 0)] = isfinite(mean) ? mean : 0.f;
  }
}

#elif CALIBRA_PERSON_PASS == 7 || CALIBRA_PERSON_PASS == 14 || CALIBRA_PERSON_PASS == 40 || CALIBRA_PERSON_PASS == 52

Texture2D<float4> save_tex : register(t0);
Texture2D<float> mask_tex : register(t1);     // canvas R8_UNORM (M)
Texture2D<float2> reduce_tex : register(t2);  // 64x64 block reduction (.y == 0 => skip)
Texture2D<float> mean_tex : register(t3);     // 1x1 R32F
RWTexture2D<float4> change_io : register(u0);
#if CALIBRA_PERSON_PASS == 40 || CALIBRA_PERSON_PASS == 52
Texture2D<float4> hero_depth_tex : register(t4);
Texture2D<float4> near_tex : register(t5);

float KeepLocalMean(uint2 p, float hero_mean) {
  const float4 hd = hero_depth_tex.Load(int3(p, 0));
  const float part = hd.x / max(hd.z, 1e-6f);
  if (part >= 1.f) return hero_mean;
  const float2 at = (float2(p) + .5f) / 64.f - .5f;
  const int2 base = int2(floor(at));
  const float2 f = frac(at);
  float sum = 0.f, count = 0.f;
  [unroll] for (int y = 0; y <= 1; ++y) {
    [unroll] for (int x = 0; x <= 1; ++x) {
      const int2 cell = clamp(base + int2(x, y), 0, int2(extra0, extra1) - 1);
      const float4 v = near_tex.Load(int3(cell, 0));
      if (v.z <= 0.f) continue;
      const float delta = (v.y - hd.y) / .35f;
      const float weight = (x ? f.x : 1.f - f.x) * (y ? f.y : 1.f - f.y) * exp(-delta * delta) + 1e-6f;
      sum += weight * v.x;
      count += weight;
    }
  }
  const float other = sum / max(count, 1e-12f);
  return other * (1.f - part) + hero_mean * part;
}
#endif

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  if (reduce_tex.Load(int3(gid.xy / uint2(2u, 4u), 0)).y == 0.f) return;
#if CALIBRA_PERSON_PASS == 52
  if (near_tex.Load(int3(gid.xy / uint2(2u, 4u), 0)).z == 0.f) return;
#endif
  const float mean = (keep_light > 0.f) ? mean_tex.Load(int3(0, 0, 0)) : 0.f;
  const bool mean_ok = (keep_light > 0.f) && isfinite(mean);
  [unroll] for (uint k = 0u; k < 2u; ++k) {
    const uint2 p = gid.xy * uint2(32u, 16u) + gtid.xy + uint2(k * 16u, 0u);
    if (p.x >= canvas_width || p.y >= canvas_height) continue;
    const float m = mask_tex.Load(int3(p, 0));
    if (m <= 0.f) continue;
#if CALIBRA_PERSON_PASS == 52
    const float4 coverage = hero_depth_tex.Load(int3(p, 0));
    if (coverage.z <= coverage.x) continue;
#endif
    const float4 c = save_tex.Load(int3(p, 0));
    float3 o = c.xyz;
    if (mean_ok) {
#if CALIBRA_PERSON_PASS == 40 || CALIBRA_PERSON_PASS == 52
      o.x -= keep_light * m * KeepLocalMean(p, mean);
#else
      o.x -= keep_light * m * mean;
#endif
    }
    o.yz *= (1.f - keep_color * m);
#if CALIBRA_PERSON_PASS == 14 || CALIBRA_PERSON_PASS == 40 || CALIBRA_PERSON_PASS == 52
    // detail = 1 - amount, light = log2(1 + bright/100) for this pass only.
    o *= 1.f - detail * m;
    o.x += light * m;
#endif
    change_io[p] = float4(all(isfinite(o)) ? o : c.xyz, c.w);
  }
}

#elif CALIBRA_PERSON_PASS == 8

Texture2D<float4> decoded_copy_tex : register(t0);  // output-sized copy of decoded target
Texture2D<float> mask_tex : register(t1);           // canvas-sized R8_UNORM (M)
RWTexture2D<float4> target_out : register(u0);      // game target UAV
SamplerState linear_clamp : register(s0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  const uint out_w = depth_width;
  const uint out_h = depth_height;
  if (dtid.x >= out_w || dtid.y >= out_h) return;
  const float2 uv = (float2(dtid.xy) + 0.5f) / float2(out_w, out_h);
  const float m = saturate(mask_tex.SampleLevel(linear_clamp, uv, 0.f));
  if (!(m > 0.f)) return;
  const float4 src = decoded_copy_tex.Load(int3(dtid.xy, 0));
  const uint enc = extra0;
  const uint prim = extra1;
  const float scale = extra2;
  const float3 lin = IsSdr(enc) ? SrgbDecode(saturate(src.rgb)) : ToSceneLinear(enc, prim, src.rgb, scale);
  if (!all(isfinite(lin))) return;
  const float3 tinted = lerp(lin, float3(1.f, 0.f, 1.f), 0.6f * m);
  const float3 stored = IsSdr(enc) ? SrgbEncode(GamutClip(tinted)) : FromSceneLinear(enc, prim, tinted, scale);
  if (all(isfinite(stored))) {
    target_out[uint2(depth_x, depth_y) + dtid.xy] = float4(stored, src.a);
  }
}

#elif CALIBRA_PERSON_PASS == 9
Texture2D<uint2> stencil_tex : register(t0);
Texture2D<float> pixel_closed_tex : register(t1);
Texture2D<float4> state_tex : register(t2);
Texture2D<uint2> evidence : register(t3);
Texture2D<uint> names : register(t4);
Texture2D<float> log_depth : register(t5);
RWTexture2D<uint> hist_out : register(u0);
groupshared uint hist[7][256];

uint Label(uint2 p) {
  return stencil_tex[p+uint2(depth_x,depth_y)].y & 255u;
}
void Touch(uint2 a, uint2 b, uint id, uint edgeMask) {
  uint other=Label(b);
  if(id==other) return;
  InterlockedAdd(hist[5][id],1);
  InterlockedAdd(hist[5][other],1);
  if(abs(log_depth[a]-log_depth[b])<.1f) {
    if(names[uint2(64+other,0)]&edgeMask) InterlockedAdd(hist[6][id],1);
    if(names[uint2(64+id,0)]&edgeMask) InterlockedAdd(hist[6][other],1);
  }
}
[numthreads(16,16,1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  uint edgeMask=(!extra0 && extra1)?names[uint2(42,0)]:0u;
  [unroll] for(uint r=0;r<5;++r) hist[r][flat]=0;
  if(edgeMask) { hist[5][flat]=0; hist[6][flat]=0; }
  GroupMemoryBarrierWithGroupSync();
  bool waveCovers2x2=WaveGetLaneCount()>=32u;
  uint2 base=gid.xy*uint2(64,32)+gtid.xy;
  [unroll] for(uint i=0;i<8;++i) {
    uint2 p=base+uint2(i%4,i/4)*16;
    if(p.x>=depth_width || p.y>=depth_height) continue;
    uint id=Label(p);
    bool mine=pixel_closed_tex[p]>.5f;
    uint e=extra1?evidence[p].x:0;
    bool same=WaveActiveAllEqual(id);
    if(same) {
      uint n=WaveActiveCountBits(true), a=WaveActiveCountBits(mine);
      uint k=WaveActiveCountBits(e&16), w=WaveActiveCountBits(e&32), m=WaveActiveCountBits(e&1);
      if(WaveIsFirstLane()) {
        if(a) InterlockedAdd(hist[0][id],a);
        if(n>a) InterlockedAdd(hist[1][id],n-a);
        if(k) InterlockedAdd(hist[2][id],k);
        if(w) InterlockedAdd(hist[3][id],w);
        if(m) InterlockedAdd(hist[4][id],m);
      }
    } else {
      InterlockedAdd(hist[mine?0:1][id],1);
      if(e&16) InterlockedAdd(hist[2][id],1);
      if(e&32) InterlockedAdd(hist[3][id],1);
      if(e&1) InterlockedAdd(hist[4][id],1);
    }
    if(edgeMask && !((p.x|p.y)&1) && !(same && waveCovers2x2)) {
      if(p.x+1<depth_width) Touch(p,p+uint2(1,0),id,edgeMask);
      if(p.y+1<depth_height) Touch(p,p+uint2(0,1),id,edgeMask);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  [unroll] for(uint r=0;r<5;++r)
    if(hist[r][flat]) InterlockedAdd(hist_out[uint2(flat,r)],hist[r][flat]);
  if(edgeMask) {
    if(hist[5][flat]) InterlockedAdd(hist_out[uint2(flat,5)],hist[5][flat]);
    if(hist[6][flat]) InterlockedAdd(hist_out[uint2(flat,6)],hist[6][flat]);
  }
}
#elif CALIBRA_PERSON_PASS == 10
Texture2D<float4> track_prior : register(t0);
RWTexture2D<uint> hist_io : register(u0);
RWTexture2D<uint> stencil_state_io : register(u1);
RWTexture2D<float4> depth_state : register(u2);

groupshared uint sums[24], selected[8];
uint ReadName(uint i) { return extra0 ? 0 : stencil_state_io[uint2(i,0)]; }
void Add(uint slot, uint value) {
  uint count=WaveActiveSum(value);
  if(WaveIsFirstLane() && count) InterlockedAdd(sums[slot],count);
}
void Maximum(uint slot, uint value) {
  uint best=WaveActiveMax(value);
  if(WaveIsFirstLane()) InterlockedMax(sums[slot],best);
}

[numthreads(256,1,1)]
void main(uint lane : SV_GroupIndex) {
  if(lane<24) sums[lane]=0;
  if(lane<8) selected[lane]=0;
  uint a=hist_io[uint2(lane,0)], n=a+hist_io[uint2(lane,1)];
  uint k=hist_io[uint2(lane,2)], w=hist_io[uint2(lane,3)], go=hist_io[uint2(lane,4)];
  uint edge=hist_io[uint2(lane,5)], nearCount=hist_io[uint2(lane,6)];
  [unroll] for(uint row=0;row<7;++row) hist_io[uint2(lane,row)] = 0;
  uint old=ReadName(64+lane), mainId=ReadName(38), oldMain=mainId;
  float doubt=asfloat(ReadName(39)), gone=extra0?.25f:asfloat(ReadName(40));
  float limit=extra0?99:asfloat(ReadName(41));
  uint edgeMask=ReadName(42);
  bool look=edgeMask==4u, near=edgeMask==1u, loose=ReadName(43)!=0;
  float total=asfloat(ReadName(320+lane)), pair=asfloat(ReadName(576+lane));
  float dt=clamp(frame_seconds,0,.1f);
  uint pixels=depth_width*depth_height;
  bool cut=(flags & CALIBRA_PERSON_FLAG_RESET)!=0;
  bool was=(old&1)!=0, cast=(old&4)!=0, kin=(old&8)!=0, own=(old&64)!=0;
  bool up=lane && k+w>=20 && 10*k>=7*(k+w);
  bool down=k+w>=20 && 10*k<3*(k+w);
  bool join=up && 10*k>=3*n;
  GroupMemoryBarrierWithGroupSync();
  Add(0,k); Add(1,up?k:0); Add(2,(old&3)?n:0); Add(3,cast?n:0);
  Add(4,a); Add(5,go); Add(6,cast); Add(22,was?n:0); Add(23,was);
  Maximum(7,a);
  GroupMemoryBarrierWithGroupSync();
  uint every=sums[0], mine=sums[4];
  bool proof=every>.0015f*pixels, big=5*k>every;
  Add(8,big && k<w);
  Maximum(9,a==sums[7]?255-lane:0);
  GroupMemoryBarrierWithGroupSync();
  if(proof) {
    if(sums[8]) doubt=min(max(doubt,0.f)+10*dt,60.f);
    else if(5*sums[1]>4*every) doubt=max(doubt-dt,-3.f);
    bool away=doubt<=-.3f && mainId && sums[2]<=400;
    total=clamp(total+dt*float(up && ((old&3) || !away))-2*dt*float(down),0.f,3.f);
  }
  uint score=asuint((mainId || big)?total:0.f);
  Maximum(10,score);
  Maximum(11,mainId==lane+1?asuint(total):0);
  GroupMemoryBarrierWithGroupSync();
  Maximum(12,score==sums[10]?256-lane:0);
  GroupMemoryBarrierWithGroupSync();
  uint winner=257-sums[12];
  bool change=proof && asfloat(sums[10])>=.3f && winner!=mainId &&
              (!mainId || asfloat(sums[10])>asfloat(sums[11])+.5f);
  if(change) mainId=winner;
  bool primary=mainId==lane+1;
  Add(13,primary && up);
  GroupMemoryBarrierWithGroupSync();
  if(proof && mainId) {
    if(change) pair=(join && sums[13])?min(total,2.f):0.f;
    float gain=sums[13]?(join?dt:(n>=20?-dt:0.f)):0.f;
    pair=clamp(pair+gain-2*dt*float(down),0.f,2.f);
  }
  bool side=pair>=.2f && !primary;
  if(look && sums[6]) {
    if(edge>=4u) kin=10u*nearCount>=(kin?5u:7u)*edge && 5u*n<=sums[3];
    kin=kin && !cast && lane!=0u;
  } else if(near && sums[23]) {
    if(edge>=4u) own=10u*nearCount>=(own?5u:7u)*edge && n<=2u*sums[22];
    own=own && !was && lane!=0u;
  }
  if(mainId!=oldMain) own=false;
  if(doubt>0) { cast=false; kin=false; limit=99; }
  bool known=doubt<=-.3f && mainId;
  bool sampleOk=doubt<=0 && mine>400;
  bool v=lane && sampleOk && 100*a>=3*mine &&
         float(a)*max(pixels-mine,1u)>=20.f*(n-a)*mine;
  Add(14,(primary || side || own)?n:0);
  Add(15,v);
  Add(16,(cast || kin)?a:0);
  GroupMemoryBarrierWithGroupSync();
  bool showMain=known && sums[14]>400;
  bool told=sums[15]!=0;
  if(known && sampleOk && !told && (loose || !sums[6]) && lane && lane==255-sums[9] &&
     100*a>=95*mine && go>400 && float(go)*(pixels-n)>=20.f*(sums[5]-go)*n) v=true;
  if(showMain) v=false;
  Add(17,v); Add(18,v!=bool(old&16)); Add(19,v && cast); Add(20,v && !cast);
  GroupMemoryBarrierWithGroupSync();
  uint streak=!sums[17]?0:(sums[18]?1:min(ReadName(16)+1,60u));
  bool temp=!known && (streak>=10?v:(sums[17] && (old&32)));
  Add(21,temp);
  GroupMemoryBarrierWithGroupSync();
  uint source=0;
  if(showMain) {
    gone=0; limit=99; source=1;
  } else {
    gone=cut?.25f:min(gone+dt,.25f);
    if(!known) {
      if(sums[21]) source=3;
    } else {
      bool other=sums[17] && !sums[19], learn=streak>=10 && sums[20];
      if(learn) { cast=v || (cast && !other); kin=false; loose=!told; }
      if(told && (learn || sums[19])) loose=false;
      if(other || learn) limit=99;
      else if(gone>=.25f && sums[6]) {
        float level=extra1?track_prior[uint2(1,0)].z:-99;
        if(level>-50 && sampleOk && 2*sums[16]>mine) limit=min(limit,level-6);
        if(limit<99 && sums[3]>400) source=2;
      }
    }
  }
  bool selectedId=source==1?(primary || side || own):(source==2?(cast || kin):temp);
  if(selectedId) InterlockedOr(selected[lane>>5],1u<<(lane&31));
  uint membership=uint(primary)+2*uint(side)+4*uint(cast)+8*uint(kin)+16*uint(v)+32*uint(temp)+64*uint(own);
  GroupMemoryBarrierWithGroupSync();
  stencil_state_io[uint2(64+lane,0)] = membership;
  stencil_state_io[uint2(320+lane,0)] = asuint(total);
  stencil_state_io[uint2(576+lane,0)] = asuint(pair);
  if(lane<8) stencil_state_io[uint2(lane,0)] = selected[lane];
  if(!lane) {
    float weight=depth_state[uint2(0,0)].w;
    if(source==1 || source==2) {
      uint prevSource=ReadName(37);
      bool swap=(source==1u && prevSource==2u) || (source==2u && prevSource==1u);
      float previous=(!cut && !swap)?asfloat(ReadName(35)):0.f;
      weight=min(1.f,previous+clamp(frame_seconds,0.f,1.f)/CALIBRA_PERSON_RISE_SECONDS);
    }
    stencil_state_io[uint2(16,0)] = streak;
    stencil_state_io[uint2(17,0)] = uint(source!=0);
    stencil_state_io[uint2(35,0)] = asuint(weight);
    stencil_state_io[uint2(37,0)] = source;
    stencil_state_io[uint2(38,0)] = mainId;
    stencil_state_io[uint2(39,0)] = asuint(doubt);
    stencil_state_io[uint2(40,0)] = asuint(gone);
    stencil_state_io[uint2(41,0)] = asuint(limit);
    stencil_state_io[uint2(42,0)] = showMain?1u:((known && (sums[6] || (streak>=10u && sums[20])))?4u:0u);
    stencil_state_io[uint2(43,0)] = uint(loose);
    depth_state[uint2(2,0)]=float4(depth_state[uint2(2,0)].xyz,weight);
  }
}
#elif CALIBRA_PERSON_PASS == 36
// Pass 11 variant for a game with a known ID table. No state from earlier frames.
Texture2D<uint2> stencil_tex : register(t0);
Texture2D<float> depth_tex : register(t1);
RWTexture2D<float> people_out : register(u0);
RWTexture2D<float> hero_out : register(u1);

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  [unroll] for (uint i = 0u; i < 2u; ++i) {
    const uint2 p = gid.xy * uint2(32, 16) + gtid.xy + uint2(16u * i, 0u);
    if (p.x >= depth_width || p.y >= depth_height) continue;
    const uint2 at = p + uint2(depth_x, depth_y);
    const uint id = stencil_tex[at].y;
    const float d = depth_tex[at];
    const float q = (flags & CALIBRA_PERSON_FLAG_INVERTED) ? d : 1.f - d;
    const uint bit = (id < 32u && isfinite(q) && q > extra2) ? 1u << (id & 31u) : 0u;
    people_out[p] = float((extra0 & bit) != 0u);
    hero_out[p] = float((extra1 & bit) != 0u);
  }
}

#elif CALIBRA_PERSON_PASS == 11
Texture2D<uint2> stencil_tex : register(t0);
Texture2D<uint> stencil_state_tex : register(t1);
Texture2D<float> log_depth : register(t2);
RWTexture2D<float> pixel_closed_out : register(u0);

[numthreads(16,16,1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  uint source=stencil_state_tex[uint2(37,0)];
  if(!source) return;
  [unroll] for(uint i=0;i<2;++i) {
    uint2 p=gid.xy*uint2(32,16)+gtid.xy+uint2(16*i,0);
    if(p.x>=depth_width || p.y>=depth_height) continue;
    uint id=stencil_tex[p+uint2(depth_x,depth_y)].y&255;
    uint word=stencil_state_tex[uint2(id>>5,0)];
    bool useId=(word&(1u<<(id&31)))!=0;
    if(source==2) useId=useId && log_depth[p]>asfloat(stencil_state_tex[uint2(41,0)]);
    pixel_closed_out[p]=float(useId);
  }
}
#elif CALIBRA_PERSON_PASS == 12

Texture2D<float> depth_tex : register(t0);          // PlaneSlice=0 (raw depth, uninverted)
Texture2D<uint2> stencil_tex : register(t1);        // PlaneSlice=1 (bound only if HAS_STENCIL)
RWTexture2D<float> depth_copy_out : register(u0);   // depth_width x depth_height R32_FLOAT
RWTexture2D<uint> stencil_copy_out : register(u1);  // depth_width x depth_height R8_UINT

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  if (dtid.x >= depth_width || dtid.y >= depth_height) return;
  const int3 sp = int3(int(depth_x + dtid.x), int(depth_y + dtid.y), 0);
  depth_copy_out[dtid.xy] = depth_tex.Load(sp);
  if ((flags & CALIBRA_PERSON_FLAG_HAS_STENCIL) != 0u) {
    stencil_copy_out[dtid.xy] = stencil_tex.Load(sp).y & 255u;
  }
}

#elif CALIBRA_PERSON_PASS == 13

Texture2D<float4> save_tex : register(t0);
Texture2D<float> mask_tex : register(t1);     // canvas R8_UNORM (M)
Texture2D<float2> reduce_tex : register(t2);  // 64x64 block reduction (.y == 0 => skip)
RWTexture2D<float4> change_io : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  if (reduce_tex.Load(int3(gid.xy / uint2(2u, 4u), 0)).y == 0.f) return;
  [unroll] for (uint k = 0u; k < 2u; ++k) {
    const uint2 p = gid.xy * uint2(32u, 16u) + gtid.xy + uint2(k * 16u, 0u);
    if (p.x >= canvas_width || p.y >= canvas_height) continue;
    const float m = mask_tex.Load(int3(p, 0));
    if (m <= 0.f) continue;
    change_io[p] = save_tex.Load(int3(p, 0));
  }
}

#elif CALIBRA_PERSON_PASS == 15

Texture2D<float> coverage : register(t0);
Texture2D<float4> user_mask : register(t1);
RWTexture2D<float> composite_mask : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= canvas_width || id.y >= canvas_height) return;
  float value = 1.f - (1.f - light) * (1.f - coverage.Load(int3(id.xy, 0)));
  if (extra0 != 0u) {
    // Same pixel centers, clamping and non-finite fallback as decode_texture.
    uint2 size;
    user_mask.GetDimensions(size.x, size.y);
    float2 q = (float2(id.xy) + .5f) * float2(size) / float2(canvas_width, canvas_height) - .5f;
    int2 a = max(int2(floor(q)), 0), b = min(int2(floor(q)) + 1, int2(size) - 1);
    float2 f = frac(q);
    float t = lerp(user_mask.Load(int3(a, 0)).r, user_mask.Load(int3(b.x, a.y, 0)).r, f.x);
    float u = lerp(user_mask.Load(int3(a.x, b.y, 0)).r, user_mask.Load(int3(b, 0)).r, f.x);
    float m = lerp(t, u, f.y);
    value *= isfinite(m) ? saturate(m) : 1.f;
  }
  // Quantize in FP32 before the typed store. Intermediate rounding at half steps
  // on some GPUs otherwise exceeds half an R8 code.
  composite_mask[id.xy] = round(value * 255.f) * (1.f / 255.f);
}
#elif CALIBRA_PERSON_PASS == 16 || CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
Texture2D<float> current : register(t0);
Texture2D<float> history : register(t1);
Texture2D<float> raw_depth : register(t2);
Texture2D<float2> motion : register(t3);
#if CALIBRA_PERSON_PASS != 50
Texture2D<float4> state_tex : register(t4);
#endif
RWTexture2D<float> next_history : register(u0);
RWTexture2D<float4> control_mask_out : register(u1);
RWTexture2D<float> mask_r8_out : register(u2);
SamplerState linear_clamp : register(s0);

#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
Texture2D<float> hero_mask : register(t5);
#if CALIBRA_PERSON_PASS == 50
Texture2D<float4> original : register(t4);
Texture2D<uint> activity : register(t6);
#endif
RWTexture2D<float4> hero_depth_out : register(u3);
#define MASK_SAMPLE float2
#else
#define MASK_SAMPLE float
#endif
groupshared MASK_SAMPLE s_tile[26][26];
groupshared MASK_SAMPLE s_horz[26][18];
groupshared MASK_SAMPLE s_cur[18][18];
groupshared uint s_flags;

float SteadyDepthQ(int2 q) {
  if (q.x < 0 || q.y < 0 || q.x >= int(depth_width) || q.y >= int(depth_height)) return 0.f;
  float d = raw_depth.Load(int3(int2(depth_x, depth_y) + q, 0));
  return isfinite(d) ? max(0.f, ((flags & CALIBRA_PERSON_FLAG_INVERTED) != 0u) ? d : (1.f - d)) : 0.f;
}

#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
void StoreTableMask(int2 p, int2 size, float m, float hero) {
#if CALIBRA_PERSON_PASS == 50
  const float4 prev = original[p];
  hero = hero_mask[p];
  const float combined = max(hero, m);
  control_mask_out[p] = m > max(prev.w, hero) ? float4(1.f, 1.f-(1.f-light)*m, 1.f-(1.f-detail)*m, m) : prev;
  // Quantize once. A tiny positive residual on a hero-only block would give it
  // a vote in the local mean even though the R8 coverage never changed.
  const float code = round(combined * 255.f);
  m = code > round(hero * 255.f) ? code / 255.f : hero;
  mask_r8_out[p] = m;
#else
  control_mask_out[p] = float4(1.f, 1.f - (1.f - light) * m, 1.f - (1.f - detail) * m, m);
  mask_r8_out[p] = m;
#endif
  const int2 dims = int2(depth_width, depth_height);
  const int2 at = min(((p * 2 + 1) * dims) / (size * 2), dims - 1);
  const float lq = m > 0.f ? log2(max(SteadyDepthQ(at), 1e-9f)) : 0.f;
  hero_depth_out[p] = float4(min(m, hero), lq, m, 0.f);
}
#endif

float2 SteadyMotion(int2 q) {
  int2 qc = clamp(q, 0, int2(depth_width, depth_height) - 1);
  uint2 dims = uint2(max(tile_height, 1u), max(extra1, 1u));
  uint2 at = ((2u * uint2(qc) + 1u) * dims) / (2u * uint2(depth_width, depth_height));
  float2 m = motion.Load(int3(uint2(tile_size, tile_width) + at, 0)) * float2(keep_light, keep_color);
  return float2(isfinite(m.x) ? m.x : 0.f, isfinite(m.y) ? m.y : 0.f);
}

float2 Lead(int2 p) {
  const int2 offsets[12] = {
    int2(0,4), int2(0,-4), int2(4,0), int2(-4,0),
    int2(4,4), int2(-4,4), int2(4,-4), int2(-4,-4),
    int2(0,1), int2(0,-1), int2(1,0), int2(-1,0)
  };
  int2 pick = p;
  float best = SteadyDepthQ(p);
  [unroll] for (uint k = 0u; k < 12u; ++k) {
    int2 q = p + offsets[k];
    float z = SteadyDepthQ(q);
    if (z > 1.02f * best) {
      pick = q;
      best = z;
    }
  }
  return SteadyMotion(pick);
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  const int2 size = int2(canvas_width, canvas_height);
  const int2 p = int2(gid.xy * 16u + gtid.xy);
#if CALIBRA_PERSON_PASS == 50
  const float presence = 1.f;
  if (!activity[uint2(1,15)]) {
    if (all(p < size)) StoreTableMask(p,size,0,0);
    return;
  }
#else
  const float presence = ((flags & CALIBRA_PERSON_FLAG_UNIT_PRESENCE) != 0u) ? 1.f : state_tex.Load(int3(extra0 != 0u ? 2 : 0, 0, 0)).w;

#endif
#if CALIBRA_PERSON_PASS != 37 && CALIBRA_PERSON_PASS != 50
  if ((flags & 64u) != 0u) {
    int2 origin = int2(gid.xy * 16u) - int2(1, 1);
    for (uint idx = flat; idx < 324u; idx += 256u) {
      uint ly = idx / 18u;
      uint lx = idx - ly * 18u;
      int2 q = clamp(origin + int2(int(lx), int(ly)), 0, size - 1);
      s_cur[ly][lx] = current.Load(int3(q, 0));
    }
    GroupMemoryBarrierWithGroupSync();
  } else
#endif
  {
    if (flat == 0u) s_flags = 0u;
    GroupMemoryBarrierWithGroupSync();
    const float2 inv_canvas = 1.f / float2(canvas_width, canvas_height);
    const float2 depth_f = float2(depth_width, depth_height);
    const float2 inv_depth = 1.f / depth_f;
    const float2 jitter_uv = float2(jitter_x, jitter_y) * inv_depth;
    const int2 base5 = int2(gid.xy * 16u) - int2(5, 5);

    // Exact GatherRed bounding-box pre-check in depth-pixel space (~81 ops vs 676 bilinear samples).
    const int2 c_lo = clamp(base5, 0, size - 1);
    const int2 c_hi = clamp(base5 + int2(25, 25), 0, size - 1);
    const float2 uv_lo = (float2(c_lo) + 0.5f) * inv_canvas + jitter_uv;
    const float2 uv_hi = (float2(c_hi) + 0.5f) * inv_canvas + jitter_uv;
    const int2 d_lo = clamp(int2(floor(uv_lo * depth_f - 0.5f)) - 1, 0, int2(depth_width, depth_height) - 1);
    const int2 d_hi = clamp(int2(ceil(uv_hi * depth_f - 0.5f)) + 1, 0, int2(depth_width, depth_height) - 1);
    const uint gw = uint((d_hi.x - d_lo.x + 2) >> 1);
    const uint gh = uint((d_hi.y - d_lo.y + 2) >> 1);
    const uint gtot = gw * gh;
    bool any_gt0 = false;
    bool any_lt1 = false;
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
    bool hero_gt0 = false;
    bool hero_lt1 = false;
#endif
    for (uint idx = flat; idx < gtot; idx += 256u) {
      uint gy = idx / gw;
      uint gx = idx - gy * gw;
      float2 guv = (float2(d_lo + int2(int(gx * 2u), int(gy * 2u))) + 1.f) * inv_depth;
      float4 g = current.GatherRed(linear_clamp, guv);
      if (any(g > 0.f)) any_gt0 = true;
      if (any(g < 1.f)) any_lt1 = true;
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
#if CALIBRA_PERSON_PASS == 50
      const float4 h = 0;
#else
      const float4 h = hero_mask.GatherRed(linear_clamp, guv);
#endif
      hero_gt0 |= any(h > 0.f);
      hero_lt1 |= any(h < 1.f);
#endif
    }
    uint wf = (WaveActiveAnyTrue(any_gt0) ? 1u : 0u) | (WaveActiveAnyTrue(any_lt1) ? 2u : 0u);
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
    wf |= (WaveActiveAnyTrue(hero_gt0) ? 4u : 0u) | (WaveActiveAnyTrue(hero_lt1) ? 8u : 0u);
#endif
    if (WaveIsFirstLane() && wf != 0u) InterlockedOr(s_flags, wf);
    GroupMemoryBarrierWithGroupSync();

    const uint tf = s_flags;
    if ((tf & 1u) == 0u) {
      if (all(p < size)) {
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
        StoreTableMask(p, size, 0.f, 0.f);
#else
        next_history[uint2(p)] = 0.f;
        control_mask_out[uint2(p)] = float4(1.f, 1.f, 1.f, 0.f);
        mask_r8_out[uint2(p)] = 0.f;
#endif
      }
      return;
    }
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
    if ((tf & 2u) == 0u && (tf & 12u) != 12u) {
      if (all(p < size)) StoreTableMask(p, size, presence, (tf & 4u) ? presence : 0.f);
      return;
    }
#else
    if ((tf & 2u) == 0u) {
      if (all(p < size)) {
        next_history[uint2(p)] = 1.f;
        const float m = saturate(presence);
        control_mask_out[uint2(p)] = float4(1.f, 1.f - (1.f - light) * m, 1.f - (1.f - detail) * m, m);
        mask_r8_out[uint2(p)] = m;
      }
      return;
    }
#endif

    for (uint idx = flat; idx < 676u; idx += 256u) {
      uint ly = idx / 26u;
      uint lx = idx - ly * 26u;
      int2 cc = clamp(base5 + int2(int(lx), int(ly)), 0, size - 1);
      float2 uv = (float2(cc) + 0.5f) * inv_canvas + jitter_uv;
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
#if CALIBRA_PERSON_PASS == 50
      s_tile[ly][lx] = float2(current.SampleLevel(linear_clamp, uv, 0.f), 0);
#else
      s_tile[ly][lx] = float2(current.SampleLevel(linear_clamp, uv, 0.f), hero_mask.SampleLevel(linear_clamp, uv, 0.f));
#endif
#else
      s_tile[ly][lx] = current.SampleLevel(linear_clamp, uv, 0.f);
#endif
    }
    GroupMemoryBarrierWithGroupSync();

    const int x0_base = int(gid.x * 16u);
    const int y0_base = int(gid.y * 16u);
    const bool x_border = (x0_base < 5) || (x0_base + 20 >= size.x);
    const bool y_border = (y0_base < 5) || (y0_base + 20 >= size.y);
    for (uint idx = flat; idx < 468u; idx += 256u) {
      uint hy = idx / 18u;
      uint hx = idx - hy * 18u;
      MASK_SAMPLE h;
      if (!x_border) {
        h = ((s_tile[hy][hx] + s_tile[hy][hx + 8u]) * 1.f
           + (s_tile[hy][hx + 1u] + s_tile[hy][hx + 7u]) * 2.f
           + (s_tile[hy][hx + 2u] + s_tile[hy][hx + 6u]) * 3.f
           + (s_tile[hy][hx + 3u] + s_tile[hy][hx + 5u]) * 4.f
           + s_tile[hy][hx + 4u] * 5.f) * (1.f / 25.f);
      } else {
        int x_coord = clamp(x0_base - 1 + int(hx), 0, size.x - 1);
        MASK_SAMPLE acc = 0.f;
        [unroll] for (int d = -2; d <= 2; ++d) {
          int cx = clamp(x_coord + d, 0, size.x - 1);
          int c = clamp(cx - (x0_base - 5), 2, 23);
          acc += (s_tile[hy][c - 2] + s_tile[hy][c - 1] + s_tile[hy][c] + s_tile[hy][c + 1] + s_tile[hy][c + 2]);
        }
        h = acc * (1.f / 25.f);
      }
      s_horz[hy][hx] = h;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint idx = flat; idx < 324u; idx += 256u) {
      uint ly = idx / 18u;
      uint lx = idx - ly * 18u;
      MASK_SAMPLE v;
      if (!y_border) {
        v = ((s_horz[ly][lx] + s_horz[ly + 8u][lx]) * 1.f
           + (s_horz[ly + 1u][lx] + s_horz[ly + 7u][lx]) * 2.f
           + (s_horz[ly + 2u][lx] + s_horz[ly + 6u][lx]) * 3.f
           + (s_horz[ly + 3u][lx] + s_horz[ly + 5u][lx]) * 4.f
           + s_horz[ly + 4u][lx] * 5.f) * (1.f / 25.f);
      } else {
        int y_coord = clamp(y0_base - 1 + int(ly), 0, size.y - 1);
        MASK_SAMPLE acc = 0.f;
        [unroll] for (int d = -2; d <= 2; ++d) {
          int cy = clamp(y_coord + d, 0, size.y - 1);
          int r = clamp(cy - (y0_base - 5), 2, 23);
          acc += (s_horz[r - 2][lx] + s_horz[r - 1][lx] + s_horz[r][lx] + s_horz[r + 1][lx] + s_horz[r + 2][lx]);
        }
        v = acc * (1.f / 25.f);
      }
      s_cur[ly][lx] = saturate(v);
    }
    GroupMemoryBarrierWithGroupSync();
  }

  if (any(p >= size)) return;
#if CALIBRA_PERSON_PASS == 37 || CALIBRA_PERSON_PASS == 50
  const float2 now = s_cur[gtid.y + 1u][gtid.x + 1u] * presence;
  StoreTableMask(p, size, now.x, now.y);
#else
  float now = s_cur[gtid.y + 1u][gtid.x + 1u];
  float value = now;
  if (!(flags & CALIBRA_PERSON_FLAG_RESET)) {
    float lo = now, hi = now;
    [unroll] for (int y = 0; y <= 2; ++y)
      [unroll] for (int x = 0; x <= 2; ++x) {
        float v = s_cur[gtid.y + uint(y)][gtid.x + uint(x)];
        lo = min(lo, v);
        hi = max(hi, v);
      }
    if (lo < hi) {
      int2 d = int2(depth_width, depth_height);
      float2 xy = float2(p) + Lead((p * d) / size) * (float2(size) / float2(d));
      if (all(xy > -.5f) && all(xy < float2(size) - .5f)) {
        xy = clamp(xy, 0.f, max(float2(size) - 1.001f, 0.f));
        int2 a = int2(xy), b = min(a + 1, size - 1);
        float2 f = frac(xy);
        float old = lerp(lerp(history.Load(int3(a, 0)), history.Load(int3(b.x, a.y, 0)), f.x),
                         lerp(history.Load(int3(a.x, b.y, 0)), history.Load(int3(b, 0)), f.x), f.y);
        value = lerp(now, clamp(old, lo, hi), exp(-frame_seconds / .12f));
      }
    }
  }
  next_history[uint2(p)] = value;
  const float m = saturate(value * presence);
  control_mask_out[uint2(p)] = float4(1.f, 1.f - (1.f - light) * m, 1.f - (1.f - detail) * m, m);
  mask_r8_out[uint2(p)] = m;
#endif
}
#undef MASK_SAMPLE
#elif CALIBRA_PERSON_PASS == 17
// Multi-SM wave-reduced IRLS normal-equation builder: 1 sample per thread, stays in UAV_STATE (zero transition barriers).
Texture2D<float4> sample_pos : register(t0);
Texture2D<float2> sample_vel : register(t1);
RWTexture2D<float> partial : register(u0);    // 51 x num_fit_groups R32F
RWTexture2D<float> coeff : register(u1);      // 17 x 1 R32F: p[0..10], sig0, med.xy, unit, valid_ok

groupshared float s_c[16];
groupshared float s_mat[51][64];

[numthreads(256, 1, 1)]
void main(uint3 gid : SV_GroupID, uint lane : SV_GroupIndex, uint3 id : SV_DispatchThreadID) {
  if (lane < 16u) s_c[lane] = coeff[uint2(lane, 0)];
  GroupMemoryBarrierWithGroupSync();
  if (s_c[15] < 0.5f) return;

  const uint count = ((depth_width + 7u) / 16u) * ((depth_height + 7u) / 16u);
  const uint c = id.x;
  const float s = 2.f / float(depth_width);
  const float unit = s_c[14];
  const float sig = max(s_c[11] * exp2(-float(extra0)), .16f / float(depth_width));
  const float2 med = float2(s_c[12], s_c[13]);

  float4 X = 0.f, wX = 0.f;
  float3 pos = 0.f;
  float2 end = 0.f, r = 0.f;
  float wt = 0.f;
  if (c < count) {
    uint2 idx = uint2(c & 63u, c >> 6u);
    float4 pr = sample_pos.Load(int3(idx, 0));
    float z = pr.z / unit;
    if (pr.w > 0.5f && z > 1.e-6f) {
      pos = float3(pr.xy, z);
      float2 uv = sample_vel.Load(int3(idx, 0)) * s;
      X = float4(pos.xy, 1.f, pos.z);
      float4 px = float4(s_c[0], s_c[1], s_c[2], s_c[3]);
      float4 py = float4(s_c[4], s_c[5], s_c[6], s_c[7]);
      float3 pc = float3(s_c[8], s_c[9], s_c[10]);
      float cc = dot(pc, pos);
      end = pos.xy + uv;
      r = uv - (float2(dot(px, X), dot(py, X)) - end * cc);
      float2 off = extra0 ? (r / max(1.f + cc, .1f)) : (uv - med);
      float t = length(off) / (extra0 ? sig : (3.f * sig));
      float w = 1.f + pos.z * pos.z * .25f;
      float den = 1.f + t * t;
      wt = 1.f / (w * w * (extra0 ? (den * den) : den));
      wX = wt * X;
    }
  }

  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(256u / wsize, 1u);
  const uint wid = lane / wsize;
  const bool wfirst = WaveIsFirstLane();
  const float4 neg_wX_ex = -end.x * wX;
  const float4 neg_wX_ey = -end.y * wX;
  const float wee = wt * dot(end, end);
  const float wr_end = -wt * dot(end, r);

  #define AN3_FB(IDX, VAL) { float _wv = WaveActiveSum(VAL); if (wfirst) s_mat[IDX][wid] = _wv; }
  AN3_FB(0,  wX.x * X.x);
  AN3_FB(1,  wX.y * X.x); AN3_FB(2,  wX.y * X.y);
  AN3_FB(3,  wX.z * X.x); AN3_FB(4,  wX.z * X.y); AN3_FB(5,  wX.z);
  AN3_FB(6,  wX.w * X.x); AN3_FB(7,  wX.w * X.y); AN3_FB(8,  wX.w); AN3_FB(9, wX.w * X.w);
  AN3_FB(10, pos.x * neg_wX_ex.x); AN3_FB(11, pos.x * neg_wX_ex.y); AN3_FB(12, pos.x * neg_wX_ex.z); AN3_FB(13, pos.x * neg_wX_ex.w);
  AN3_FB(14, pos.x * neg_wX_ey.x); AN3_FB(15, pos.x * neg_wX_ey.y); AN3_FB(16, pos.x * neg_wX_ey.z); AN3_FB(17, pos.x * neg_wX_ey.w);
  AN3_FB(18, wee * pos.x * pos.x);
  AN3_FB(19, pos.y * neg_wX_ex.x); AN3_FB(20, pos.y * neg_wX_ex.y); AN3_FB(21, pos.y * neg_wX_ex.z); AN3_FB(22, pos.y * neg_wX_ex.w);
  AN3_FB(23, pos.y * neg_wX_ey.x); AN3_FB(24, pos.y * neg_wX_ey.y); AN3_FB(25, pos.y * neg_wX_ey.z); AN3_FB(26, pos.y * neg_wX_ey.w);
  AN3_FB(27, wee * pos.y * pos.x); AN3_FB(28, wee * pos.y * pos.y);
  AN3_FB(29, pos.z * neg_wX_ex.x); AN3_FB(30, pos.z * neg_wX_ex.y); AN3_FB(31, pos.z * neg_wX_ex.z); AN3_FB(32, pos.z * neg_wX_ex.w);
  AN3_FB(33, pos.z * neg_wX_ey.x); AN3_FB(34, pos.z * neg_wX_ey.y); AN3_FB(35, pos.z * neg_wX_ey.z); AN3_FB(36, pos.z * neg_wX_ey.w);
  AN3_FB(37, wee * pos.z * pos.x); AN3_FB(38, wee * pos.z * pos.y); AN3_FB(39, wee * pos.z * pos.z);
  AN3_FB(40, wX.x * r.x); AN3_FB(41, wX.y * r.x); AN3_FB(42, wX.z * r.x); AN3_FB(43, wX.w * r.x);
  AN3_FB(44, wX.x * r.y); AN3_FB(45, wX.y * r.y); AN3_FB(46, wX.z * r.y); AN3_FB(47, wX.w * r.y);
  AN3_FB(48, wr_end * pos.x); AN3_FB(49, wr_end * pos.y); AN3_FB(50, wr_end * pos.z);
  #undef AN3_FB

  GroupMemoryBarrierWithGroupSync();
  if (lane < 51u) {
    float sum = 0.f;
    for (uint w0 = 0u; w0 < nwaves; ++w0) sum += s_mat[lane][w0];
    partial[uint2(lane, gid.x)] = sum;
  }
}
#elif CALIBRA_PERSON_PASS == 18
// Single-group 64-thread IRLS Cholesky solve (reads partial as UAV to avoid 12 UAV<->SRV transition flushes).
RWTexture2D<float> coefficients : register(u0);
RWTexture2D<float> partial : register(u1);
groupshared float mat[51];
groupshared float s_L[121];
groupshared float s_yv[11];

[numthreads(64, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  if (coefficients[uint2(15, 0)] < 0.5f) return;
  if (lane < 51u) {
    float v = 0.f;
    for (uint i = 0u; i < extra1; ++i) v += partial[uint2(lane, i)];
    mat[lane] = v;
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane) return;
  uint n = 10u;
  [unroll] for (uint i = 0u; i < 11u; ++i) {
    float rhs = mat[40u + i];
    [unroll] for (uint k = 0u; k <= i; ++k) {
      float m = 0.f;
      if (i >= 8u) m = mat[n++];
      else if (i / 4u == k / 4u) m = mat[(i % 4u) * ((i % 4u) + 1u) / 2u + k % 4u];
      if (i == k) m += 1.e-6f * m + 1.e-7f * mat[5];
      float acc = 0.f;
      [unroll] for (uint j = 0u; j < k; ++j) acc += s_L[i * 11u + j] * s_L[k * 11u + j];
      float l = (i == k) ? sqrt(max(m - acc, 1.e-20f)) : (m - acc) / s_L[k * 11u + k];
      s_L[i * 11u + k] = l;
      if (k < i) rhs -= l * s_yv[k];
    }
    s_yv[i] = rhs / s_L[i * 11u + i];
  }
  [unroll] for (int a = 10; a >= 0; --a) {
    float b = s_yv[a];
    [unroll] for (int j = a + 1; j < 11; ++j) b -= s_L[j * 11 + a] * s_yv[j];
    s_yv[a] = b / s_L[a * 11 + a];
    coefficients[uint2(a, 0)] += s_yv[a];
  }
}
#elif CALIBRA_PERSON_PASS == 19
// Contiguous-row wave-reduced skip counter.
RWTexture2D<uint> skip_total : register(u0);
groupshared uint hits;
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  if ((flags & CALIBRA_PERSON_FLAG_RESET) != 0u) return;
  if (!lane) hits = 0u;
  GroupMemoryBarrierWithGroupSync();
  uint n = 0u;
  uint x = gid.x * 16u + gtid.x;
  uint y0 = gid.y * 64u + gtid.y * 4u;
  if (x < depth_width) {
    [unroll] for (uint i = 0u; i < 4u; ++i) {
      uint y = y0 + i;
      if (y < depth_height) n += SkipPoint(uint2(x, y), Velocity(uint2(x, y)));
    }
  }
  uint ws = WaveActiveSum(n);
  if (WaveIsFirstLane() && ws) InterlockedAdd(hits, ws);
  GroupMemoryBarrierWithGroupSync();
  if (!lane && hits) InterlockedAdd(skip_total[uint2(0, 0)], hits);
}
#elif CALIBRA_PERSON_PASS == 20
// Single-group 512-thread quantile init: unit from Pass 26 depth_bins, fused med.xy, sig0, initialize coeff.
Texture2D<float4> sample_pos : register(t0);
Texture2D<float2> sample_vel : register(t1);
RWTexture2D<float> params_out : register(u0); // 17 x 1 R32F: p[0..10]=0, sig0, med.xy, unit, valid_ok
RWTexture2D<uint> skip_total : register(u1);  // 1 x 1 R32_UINT (cleared back to 0)
RWTexture2D<uint> depth_bins : register(u2);  // 1153 x 1 R32_UINT (read & cleared back to 0)

groupshared uint bins2[1280];

[numthreads(512, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  if (!lane) skip_total[uint2(0, 0)] = 0u;
  const uint count = ((depth_width + 7u) / 16u) * ((depth_height + 7u) / 16u);
  const float s = 2.f / float(depth_width);

  ClearBins(lane);
  for (uint k = lane; k < 1152u; k += 512u) {
    bins[k] = depth_bins[uint2(k, 0u)];
    depth_bins[uint2(k, 0u)] = 0u;
  }
  const float unit = exp2(Rank(lane, 90, true, false));

  ClearBins(lane);
  for (uint i = lane; i < 1280u; i += 512u) bins2[i] = 0u;
  GroupMemoryBarrierWithGroupSync();
  for (uint b = lane; b < count; b += 512u) {
    uint2 idx = uint2(b & 63u, b >> 6u);
    float4 pr = sample_pos.Load(int3(idx, 0));
    if (pr.w > 0.5f && pr.z / unit > 1.e-6f) {
      float2 v = sample_vel.Load(int3(idx, 0));
      uint bx = SizeBin(abs(v.x)) + (v.x < 0.f ? 0u : 450u);
      uint by = SizeBin(abs(v.y)) + (v.y < 0.f ? 0u : 450u);
      if (WaveActiveAllEqual(bx)) {
        uint cnt = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(bins[bx], cnt);
      } else {
        InterlockedAdd(bins[bx], 1u);
      }
      if (WaveActiveAllEqual(by)) {
        uint cnt = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(bins2[by], cnt);
      } else {
        InterlockedAdd(bins2[by], 1u);
      }
    }
  }
  float2 med;
  med.x = Rank(lane, 50, false, true) * s;
  for (uint i = lane; i < 1280u; i += 512u) bins[i] = bins2[i];
  med.y = Rank(lane, 50, false, true) * s;
  const uint valid = prefixCount[255];

  ClearBins(lane);
  for (uint c = lane; c < count; c += 512u) {
    uint2 idx = uint2(c & 63u, c >> 6u);
    float4 pr = sample_pos.Load(int3(idx, 0));
    if (pr.w > 0.5f && pr.z / unit > 1.e-6f) {
      float2 uv = sample_vel.Load(int3(idx, 0)) * s;
      uint bs = SizeBin(length(uv - med) / s);
      if (WaveActiveAllEqual(bs)) {
        uint cnt = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(bins[bs], cnt);
      } else {
        InterlockedAdd(bins[bs], 1u);
      }
    }
  }
  const float sig0 = max(.5f, Rank(lane, 70, false, false)) * s;

  if (lane < 11u) params_out[uint2(lane, 0)] = 0.f;
  if (!lane) {
    params_out[uint2(11, 0)] = sig0;
    params_out[uint2(12, 0)] = med.x;
    params_out[uint2(13, 0)] = med.y;
    params_out[uint2(14, 0)] = unit;
    params_out[uint2(15, 0)] = (valid >= 60u) ? 1.f : 0.f;
  }
}
#elif CALIBRA_PERSON_PASS == 21
// Single-group 512-thread fused noise & flow_med quantiles from L1-cached SRV samples.
Texture2D<float4> sample_pos : register(t0);
Texture2D<float2> sample_vel : register(t1);
RWTexture2D<float> coeff : register(u0);

groupshared uint bins2[1280];
groupshared float s_c[15];

[numthreads(512, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  if (lane < 15u) s_c[lane] = coeff[uint2(lane, 0)];
  ClearBins(lane);
  for (uint i = lane; i < 448u; i += 512u) bins2[i] = 0u;
  GroupMemoryBarrierWithGroupSync();

  const uint count = ((depth_width + 7u) / 16u) * ((depth_height + 7u) / 16u);
  const float unit = s_c[14];
  const float4 px = float4(s_c[0], s_c[1], s_c[2], s_c[3]);
  const float4 py = float4(s_c[4], s_c[5], s_c[6], s_c[7]);
  const float3 pc = float3(s_c[8], s_c[9], s_c[10]);
  const float half_w = 0.5f * float(depth_width);

  for (uint c = lane; c < count; c += 512u) {
    uint2 idx = uint2(c & 63u, c >> 6u);
    float4 pr = sample_pos.Load(int3(idx, 0));
    float3 pos = float3(pr.xy, pr.z / unit);
    float2 v = sample_vel.Load(int3(idx, 0));
    float4 X = float4(pos.xy, 1.f, pos.z);
    float cc = dot(pc, pos);
    float2 f = (float2(dot(px, X), dot(py, X)) - pos.xy * cc) / (1.f + cc) * half_w;
    uint b0 = SizeBin(length(v - f));
    uint b1 = SizeBin(length(f));
    if (WaveActiveAllEqual(b0)) {
      uint cnt = WaveActiveCountBits(true);
      if (WaveIsFirstLane()) InterlockedAdd(bins[b0], cnt);
    } else {
      InterlockedAdd(bins[b0], 1u);
    }
    if (WaveActiveAllEqual(b1)) {
      uint cnt = WaveActiveCountBits(true);
      if (WaveIsFirstLane()) InterlockedAdd(bins2[b1], cnt);
    } else {
      InterlockedAdd(bins2[b1], 1u);
    }
  }
  const float lim0 = .02f + 5.f * Rank(lane, 50, false, false);
  for (uint i = lane; i < 1280u; i += 512u) bins[i] = (i < 448u) ? bins2[i] : 0u;
  const float lim1 = Rank(lane, 50, false, false);
  if (!lane) {
    coeff[uint2(15, 0)] = lim0;
    coeff[uint2(16, 0)] = lim1;
  }
}
#elif CALIBRA_PERSON_PASS == 22
RWTexture2D<float> cur_lq_out : register(u0);      // R16_UNORM packed [-30, +6]
RWTexture2D<float2> field_ec_out : register(u1);
RWTexture2D<uint> core_bins_io : register(u2);     // 448 x 1 R32_UINT
RWTexture2D<uint2> flags_score_out : register(u3); // RG8_UINT: .x=flags, .y=score_u8
#ifdef AN3_COMPARE
RWTexture2D<float4> compare_out : register(u4);
#endif

groupshared uint s_any_have;
groupshared uint s_cbins[448];
groupshared float s_fit[17];

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint flat : SV_GroupIndex) {
  if (!flat) s_any_have = 0u;
  if (flat < 17u) s_fit[flat] = fit[uint2(flat, 0)];
  GroupMemoryBarrierWithGroupSync();

  uint2 p = id.xy;
  bool in_bounds = (p.x < depth_width && p.y < depth_height);
  float e = 0.f;
  bool is_have = false, follow = false;
  if (in_bounds) {
    float q = DepthQ(p), l = log2(max(q, 1.e-9f));
    float2 xy = (float2(p) + .5f) * (2.f / depth_width) - float2(1.f, float(depth_height) / depth_width);
    float3 xyz = float3(xy, q / s_fit[14]);
    float4 px = float4(s_fit[0], s_fit[1], s_fit[2], s_fit[3]);
    float4 py = float4(s_fit[4], s_fit[5], s_fit[6], s_fit[7]);
    float3 pc = float3(s_fit[8], s_fit[9], s_fit[10]);
    float4 X = float4(xyz.xy, 1.f, xyz.z);
    float c = dot(pc, xyz);
    float3 f = float3((float2(dot(px, X), dot(py, X)) - xyz.xy * c) / (1.f + c) * (.5f * depth_width), max(1.f + c, .1f));
    float2 v = Velocity(p);
    e = length(v - f.xy);
    float thr = s_fit[15] + .003f * length(f.xy);
    float still = saturate(1.f - (e - thr) / (3.f * thr));
    float2 old = float2(p) + v - (float2(jitter_x, jitter_y) - float2(keep_light, keep_color));
    float val = -1.f;
    if (!(flags & CALIBRA_PERSON_FLAG_RESET) && all(old > -.5f) && all(old < float2(depth_width, depth_height) - .5f)) {
      float shift = -log2(f.z) * still;
      int2 center = int2(round(old));
      int2 best_nb = Bound(center);
      float best = abs(UnpackLq(prev_lq[best_nb]) - l - shift);
      if (best > .002f) {
        [unroll] for (int y = 0; y < 3; y++)
          [unroll] for (int x = 0; x < 3; x++) {
            if ((x | y) == 0) continue;
            int2 offset = int2(x == 1 ? -1 : x / 2, y == 1 ? -1 : y / 2);
            int2 nb = Bound(center + offset);
            float d = abs(UnpackLq(prev_lq[nb]) - l - shift) + .002f;
            if (d < best) { best = d; best_nb = nb; }
          }
      }
      if (best < .012f + .068f * (1.f - still)) val = prev_p[best_nb];
    }
    bool mov = (e > thr && q > 1.e-7f);
    is_have = (val > .5f);
    uint fl = (mov ? 1u : 0u) | (is_have ? 2u : 0u) | ((val < 0.f) ? 4u : 0u) | ((val > 0.f) ? 8u : 0u);
    bool see = q > 1.e-7f && length(f.xy) > 1.5f * depth_height / 800.f;
    follow = see && mov && length(v) < .5f * length(f.xy);
    fl |= (follow ? 16u : 0u) | (see && !mov ? 32u : 0u);
    float thr_floor = .02f * float(depth_height) / 800.f;
    uint sc_u8 = mov ? uint(round(saturate(e / max(thr, thr_floor) * 0.05f) * 255.f)) : 0u;
    cur_lq_out[p] = PackLq(l);
    field_ec_out[p] = float2(e, val);
    flags_score_out[p] = uint2(fl, sc_u8);
#ifdef AN3_COMPARE
    compare_out[p] = float4(f, still);
#endif
  }

  uint every = WaveActiveCountBits(follow);
  uint inside = WaveActiveCountBits(follow && is_have);
  if (WaveIsFirstLane() && every) {
    InterlockedAdd(core_bins_io[uint2(448,0)], every);
    InterlockedAdd(core_bins_io[uint2(449,0)], inside);
  }
  if (WaveActiveAnyTrue(is_have) && WaveIsFirstLane()) InterlockedOr(s_any_have, 1u);
  GroupMemoryBarrierWithGroupSync();
  if (s_any_have != 0u) {
    for (uint k = flat; k < 448u; k += 256u) s_cbins[k] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (is_have) InterlockedAdd(s_cbins[SizeBin(e)], 1u);
    GroupMemoryBarrierWithGroupSync();
    for (uint k = flat; k < 448u; k += 256u) {
      uint c = s_cbins[k];
      if (c != 0u) InterlockedAdd(core_bins_io[uint2(k, 0u)], c);
    }
  }
}
#elif CALIBRA_PERSON_PASS == 23
// 64-thread active-halo tile score & 8-neighbor moving support (R8_UINT), zero-div shift for T==12.
Texture2D<float> cur_lq : register(t0);
Texture2D<uint2> flags_score : register(t1); // RG8_UINT: .x=flags, .y=score_u8
RWTexture2D<float4> summary : register(u0);  // score, front, firm count, have count
RWTexture2D<uint> support : register(u1);    // R8_UINT: written ONLY on moving pixels (flags & 1)

groupshared float s_lq[20][20];
groupshared uint s_flg[20][20];
groupshared uint s_any_mov;
groupshared float4 tilePart[16];

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  const int2 offsets[8] = {int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
                           int2(-1,-1), int2(-1,1), int2(1,-1), int2(1,1)};
  float4 t = float4(0.f, -99.f, 0.f, 0.f);
  const uint T = tile_size;
  const uint area = T * T;
  const uint2 org = gid.xy * T;

  if (T <= 16u) {
    if (!lane) s_any_mov = 0u;
    GroupMemoryBarrierWithGroupSync();
    bool any_mov = false;
    [unroll] for (uint iy = 0u; iy < 2u; ++iy) {
      uint dy = gtid.y + iy * 8u;
      if (dy >= T) break;
      [unroll] for (uint ix = 0u; ix < 2u; ++ix) {
        uint dx = gtid.x + ix * 8u;
        if (dx >= T) break;
        uint2 p = org + uint2(dx, dy);
        uint packed = 0u;
        if (p.x < depth_width && p.y < depth_height) {
          uint2 fs = flags_score[p];
          packed = fs.x | (fs.y << 8u);
          if ((packed & 2u) != 0u) t.w += 1.f;
          if ((packed & 1u) != 0u) any_mov = true;
        }
        s_flg[dy + 2u][dx + 2u] = packed;
      }
    }
    if (WaveActiveAnyTrue(any_mov) && WaveIsFirstLane()) InterlockedOr(s_any_mov, 1u);
    GroupMemoryBarrierWithGroupSync();

    if (s_any_mov != 0u) {
      const uint sw = T + 4u;
      const uint tot = sw * sw;
      const int2 base = int2(org) - int2(2, 2);
      for (uint idx = lane; idx < tot; idx += 64u) {
        uint ly = (T == 12u) ? (idx >> 4u) : (idx / sw);
        uint lx = (T == 12u) ? (idx & 15u) : (idx - ly * sw);
        bool is_halo = (lx < 2u || lx >= T + 2u || ly < 2u || ly >= T + 2u);
        uint packed = is_halo ? 0u : s_flg[ly][lx];
        int2 q = base + int2(int(lx), int(ly));
        if (is_halo) {
          if (q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height)) {
            packed = flags_score[uint2(q)].x;
          }
          s_flg[ly][lx] = packed;
        }
        s_lq[ly][lx] = ((packed & 1u) != 0u) ? cur_lq[uint2(q)] : -99.f;
      }
      GroupMemoryBarrierWithGroupSync();

      [unroll] for (uint iy = 0u; iy < 2u; ++iy) {
        uint dy = gtid.y + iy * 8u;
        if (dy >= T) break;
        [unroll] for (uint ix = 0u; ix < 2u; ++ix) {
          uint dx = gtid.x + ix * 8u;
          if (dx >= T) break;
          uint2 p = org + uint2(dx, dy);
          if (p.x < depth_width && p.y < depth_height) {
            uint fl = s_flg[dy + 2u][dx + 2u];
            if ((fl & 1u) != 0u) {
              float lq = s_lq[dy + 2u][dx + 2u];
              uint n = 1u;
              [unroll] for (uint j = 0u; j < 8u; ++j) {
                uint ny = dy + 2u + uint(offsets[j].y);
                uint nx = dx + 2u + uint(offsets[j].x);
                n += ((s_flg[ny][nx] & 1u) != 0u && abs(s_lq[ny][nx] - lq) < .03f) ? 1u : 0u;
              }
              if (n >= 7u) {
                t.x += float(fl >> 8u) * (1.f / 255.f) + ((fl & 16u) ? 4.f : 0.f);
                t.y = max(t.y, lq);
                t.z += 1.f;
              }
              support[p] = n;
            }
          }
        }
      }
    }
  } else {
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        uint2 p = org + uint2(dx, dy);
        if (p.x >= depth_width || p.y >= depth_height) continue;
        uint2 fs = flags_score[p];
        if ((fs.x & 2u) != 0u) t.w += 1.f;
        if ((fs.x & 1u) != 0u) {
          float lq = cur_lq[p];
          uint n = 1u;
          [unroll] for (uint j = 0u; j < 8u; ++j) {
            int2 nb = int2(p) + offsets[j];
            if (nb.x >= 0 && nb.y >= 0 && nb.x < int(depth_width) && nb.y < int(depth_height)) {
              if ((flags_score[uint2(nb)].x & 1u) != 0u && abs(cur_lq[uint2(nb)] - lq) < .03f) n++;
            }
          }
          if (n >= 7u) {
            t.x += float(fs.y) * (1.f / 255.f) + ((fs.x & 16u) ? 4.f : 0.f);
            t.y = max(t.y, lq);
            t.z += 1.f;
          }
          support[p] = n;
        }
      }
    }
  }

  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(64u / wsize, 1u);
  const uint wid = lane / wsize;
  float4 wt = float4(WaveActiveSum(t.x), WaveActiveMax(t.y), WaveActiveSum(t.z), WaveActiveSum(t.w));
  if (WaveIsFirstLane()) tilePart[wid] = wt;
  GroupMemoryBarrierWithGroupSync();
  if (!lane) {
    t = tilePart[0];
    for (uint w = 1u; w < nwaves; ++w) {
      float4 b = tilePart[w];
      t.xzw += b.xzw;
      t.y = max(t.y, b.y);
    }
    float2 xy = (float2(gid.xy) + .5f) / float2(tile_width, tile_height) - .5f;
    xy = (xy - float2(0.f, .05f)) * float2(float(depth_width) / float(depth_height) / .6f, 2.f);
    t.x = t.x / float(area) * exp2(.7f * clamp(t.y + 6.f, -12.f, 6.f)) * exp(-dot(xy, xy));
    if (gid.x >= tile_width || gid.y >= tile_height) t.xyz = 0.f;
    summary[gid.xy] = t;
  }
}
#elif CALIBRA_PERSON_PASS == 24
Texture2D<float> fit24 : register(t2);
Texture2D<float4> summary : register(t0);
Texture2D<float4> prior : register(t1);
RWTexture2D<float2> total : register(u0);
groupshared float2 window[18][18];
groupshared float2 vertical[8][18];
[numthreads(8,8,1)]
void main(uint3 gid : SV_GroupID, uint lane : SV_GroupIndex, uint3 id : SV_DispatchThreadID) {
  for(uint i=lane;i<324;i+=64) {
    int2 pos=int2(i%18,i/18);
    float4 t=summary[int2(gid.xy*8)+pos-5];
    float level=(flags & CALIBRA_PERSON_FLAG_RESET)?-99:prior[uint2(1,0)].z;
    if (prior[uint2(4,0)].w > 0 && level > -50)
      level += log2(Drift(fit24,prior[uint2(4,0)].xy,level).z);
    window[pos.y][pos.x]=float2(t.x,t.z>.25f*tile_size*tile_size && abs(t.y-level)<.3f?t.x:0);
  }
  GroupMemoryBarrierWithGroupSync();
  for(uint j=lane;j<144;j+=64) {
    float2 v=0;
    [unroll] for(int y=10;y>=0;y--) v+=window[j/18+y][j%18];
    vertical[j/18][j%18]=v;
  }
  GroupMemoryBarrierWithGroupSync();
  if(id.x>=tile_width || id.y>=tile_height) return;
  float2 s=0;
  [unroll] for(int x=10;x>=0;x--) s+=vertical[lane/8][lane%8+x];
  total[id.xy]=s;
}
#elif CALIBRA_PERSON_PASS == 25
// 512-thread zero-div fused peak/branch choice + core quantile (reads and clears core_bins_io).
Texture2D<float4> summary : register(t0);
Texture2D<float2> total : register(t1);
Texture2D<float4> prior : register(t2);
Texture2D<float> coeff : register(t3);
RWTexture2D<float4> decision : register(u0);      // 8x1: [0..3]=choice, [4]=rules(core,sep,foot,sure)
RWTexture2D<uint> core_bins_io : register(u1);    // 448x1 R32_UINT (cleared back to 0 here)
groupshared float3 maxima[128];
groupshared uint2 peaks[128], counts[128], rows[128];
void Best(inout float score, inout uint index, float value, uint at) {
  if(value>score || (value==score && at<index)) {
    score=value;
    index=at;
  }
}
[numthreads(512,1,1)]
void main(uint lane : SV_GroupIndex) {
  uint nx=(depth_width+tile_size-1)/tile_size, ny=(depth_height+tile_size-1)/tile_size;
  float3 high=-1;
  uint2 peak=0, num=0, extent=uint2(tile_height,0);
  const float area_thr=.3f*float(tile_size*tile_size);
  const uint wlane=lane&31u;
  const uint rgrp=lane>>5u;
  for(uint ty=rgrp;ty<ny;ty+=16u) {
    uint row_base=ty*nx;
    for(uint tx=wlane;tx<nx;tx+=32u) {
      uint2 tile=uint2(tx,ty);
      float4 t=summary[tile];
      num.x+=uint(t.w);
      if(tx>=tile_width || ty>=tile_height) continue;
      float2 v=total[tile];
      uint idx=row_base+tx;
      Best(high.x,peak.x,v.x,idx);
      Best(high.y,peak.y,v.y,idx);
      if(t.w>area_thr) {
        high.z=max(high.z,v.x);
        num.y++;
        extent=uint2(min(extent.x,ty),max(extent.y,ty));
      }
    }
  }
  const uint wsize=WaveGetLaneCount();
  const uint nwaves=max(512u/wsize,1u);
  const uint wid=lane/wsize;
  float wx=WaveActiveMax(high.x);
  uint wpx=WaveActiveMin((high.x==wx)?peak.x:0xFFFFFFFFu);
  float wy=WaveActiveMax(high.y);
  uint wpy=WaveActiveMin((high.y==wy)?peak.y:0xFFFFFFFFu);
  float wz=WaveActiveMax(high.z);
  uint2 wnum=uint2(WaveActiveSum(num.x),WaveActiveSum(num.y));
  uint2 wext=uint2(WaveActiveMin(extent.x),WaveActiveMax(extent.y));
  if(WaveIsFirstLane()) {
    maxima[wid]=float3(wx,wy,wz);
    peaks[wid]=uint2(wpx,wpy);
    counts[wid]=wnum;
    rows[wid]=wext;
  }
  GroupMemoryBarrierWithGroupSync();
  if(!lane) {
    high=maxima[0]; peak=peaks[0]; num=counts[0]; extent=rows[0];
    for(uint w=1u;w<nwaves;++w) {
      Best(high.x,peak.x,maxima[w].x,peaks[w].x);
      Best(high.y,peak.y,maxima[w].y,peaks[w].y);
      high.z=max(high.z,maxima[w].z);
      num+=counts[w];
      extent=uint2(min(extent.x,rows[w].x),max(extent.y,rows[w].y));
    }
  }

  // Load and clear core_bins_io, then compute core median.
  ClearBins(lane);
  if(lane<448u) {
    bins[lane]=core_bins_io[uint2(lane,0u)];
    core_bins_io[uint2(lane,0u)]=0u;
  }
  float core=Rank(lane,50,false,false);
  if(lane) return;

  float dt=clamp(frame_seconds,0,.1f);
  bool reset=(flags & CALIBRA_PERSON_FLAG_RESET)!=0;
  float4 state=reset?float4(0,0,9,.4f):prior[uint2(0,0)]; // sure, wait, gone, span
  float2 spot=reset?0:prior[uint2(1,0)].xy;
  int2 pick=int2(peak.x%nx,peak.x/nx);
  bool lost=num.x<150 || num.y<4;
  float4 proof=reset?0:prior[uint2(3,0)];
  float4 pos=reset?0:prior[uint2(4,0)];
  float level=reset?-99:prior[uint2(1,0)].z;
  if (pos.z > .5f) {
    float3 motion=Drift(coeff,pos.xy,level);
    pos.xy-=motion.xy;
    if(pos.w>0) level+=log2(motion.z);
  }
  uint every=core_bins_io[uint2(448,0)], inside=core_bins_io[uint2(449,0)];
  core_bins_io[uint2(448,0)]=0;
  core_bins_io[uint2(449,0)]=0;
  proof.w+=dt;
  if(!lost) {
    if(10*inside>3*num.x) {
      proof.x=min(1.f,proof.x+dt);
      if(proof.x>=.3f) proof.z=1;
    }
    proof.y=(every-inside>.0015f*depth_width*depth_height && 10*inside<num.x)?proof.y+dt:0;
  }
  bool rival=proof.x<.1f && !lost && high.x>3*high.z;
  if(rival) {
    for(int y=max(0,pick.y-6);y<=min(int(tile_height)-1,pick.y+6);y++)
      for(int x=max(0,pick.x-6);x<=min(int(tile_width)-1,pick.x+6);x++)
        if(summary[int2(x,y)].w>.3f*tile_size*tile_size) rival=false;
  }
  state.y=rival && all(abs(float2(pick)-spot)<9)?state.y+dt:0;
  if(state.y==0) spot=pick;
  state.z=lost?state.z+dt:0;
  bool parked=lost && state.x>.5f && pos.z>.5f && pos.w<3;
  pos.w=parked?pos.w+dt:0;
  bool hidden=parked || (lost && state.x>.5f && state.z<.5f);
  if(hidden) pick=int2(peak.y%nx,peak.y/nx);
  uint how=0; // follow
  if(hidden && (parked || high.y<.5f)) how=2; // wait
  else if(lost || proof.y>.15f || state.y>(state.x>.5f?1.5f:.3f)) {
    how=1; // acquire
    proof.y=0;
    if(!hidden) { proof.x=0; pos=0; }
    state.xyz=float3(hidden?state.x:0,0,9);
  }
  if(num.x<=150u) core=0.f;
  float foot=(float(extent.y)+1.f-.2f*(float(extent.y)-float(extent.x)+1.f))*float(tile_size);
  bool sep=core>max(float(depth_height)/800.f,6.f*(coeff[uint2(15,0)]+.003f*coeff[uint2(16,0)]));
  decision[uint2(0,0)]=state;
  decision[uint2(1,0)]=float4(spot,level,hidden);
  decision[uint2(5,0)]=proof;
  decision[uint2(6,0)]=pos;
  decision[uint2(7,0)]=float4(lost,parked,coeff[uint2(16,0)],!reset && prior[uint2(6,0)].w && (hidden || how!=1));
  decision[uint2(2,0)]=float4(pick,how,num.x);
  decision[uint2(3,0)]=float4(extent,num.y,high.x);
  decision[uint2(4,0)]=float4(core,sep?1.f:0.f,foot,state.x);
}
#elif CALIBRA_PERSON_PASS == 26
Texture2D<uint> skip_total : register(t3);
RWTexture2D<float4> sample_pos : register(u0);
RWTexture2D<float2> sample_vel : register(u1);
RWTexture2D<uint> depth_bins : register(u2);   // 1153 x 1 R32_UINT (reuses level_bins during Stage 1)

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex, uint3 gid : SV_GroupID) {
  const uint nx = (depth_width + 7u) / 16u;
  const uint ny = (depth_height + 7u) / 16u;
  const uint count = nx * ny;
  const uint c = id.x;
  if (c >= count) return;
  const bool exclude = !(flags & CALIBRA_PERSON_FLAG_RESET) && (skip_total[uint2(0, 0)] * 2u < depth_width * depth_height);
  const uint2 p = uint2(c % nx, c / nx) * 16u + 8u;
  const float q = DepthQ(p);
  const float2 v = Velocity(p);
  const bool ok_skip = !(exclude && SkipPoint(p, v));
  const float s = 2.f / float(depth_width);
  const float x = (float(p.x) + .5f) * s - 1.f;
  const float y = (float(p.y) + .5f) * s - float(depth_height) / float(depth_width);
  sample_pos[uint2(lane, gid.x)] = float4(x, y, q, ok_skip ? 1.f : 0.f);
  sample_vel[uint2(lane, gid.x)] = v;
  uint db = DeepBin(log2(max(q, 1.e-9f)));
  if (WaveActiveAllEqual(db)) {
    uint cnt = WaveActiveCountBits(true);
    if (WaveIsFirstLane()) InterlockedAdd(depth_bins[uint2(db, 0u)], cnt);
  } else {
    InterlockedAdd(depth_bins[uint2(db, 0u)], 1u);
  }
}
#elif CALIBRA_PERSON_PASS == 27
Texture2D<float> core_bins : register(t0);
Texture2D<float4> decision : register(t1);
Texture2D<float> limits : register(t2);
RWTexture2D<float4> rules : register(u0);
[numthreads(256,1,1)]
void main(uint lane : SV_GroupIndex) {
  ClearBins(lane);
  for(uint k=lane;k<448;k+=256) {
    uint n=0;
    for(uint i=0;i<extra0;i++) n+=uint(core_bins[uint2(k,i)]);
    bins[k]=n;
  }
  float core=Rank(lane,50,false,false);
  if(lane) return;
  if(decision[uint2(2,0)].w<=150) core=0;
  float2 rows=decision[uint2(3,0)].xy;
  float foot=(rows.y+1-.2f*(rows.y-rows.x+1))*tile_size;
  bool sep=core>max(depth_height/800.f,6*(limits[uint2(0,0)]+.003f*limits[uint2(1,0)]));
  rules[uint2(0,0)]=float4(core,sep,foot,decision[uint2(0,0)].x);
}
#elif CALIBRA_PERSON_PASS == 28
Texture2D<float> cur_lq : register(t0);
Texture2D<float2> field_ec : register(t1);
Texture2D<uint> support : register(t2);
Texture2D<float4> decision : register(t3);
Texture2D<uint2> flags_score : register(t4);   // RG8_UINT: .x=flags
RWTexture2D<float> joined : register(u0);      // written ONLY when how==0 && (raw & 1)
RWTexture2D<float2> layer : register(u1);      // depth of front layer, count before depth filtering

groupshared float s_lq[20][20];
groupshared uint s_flg[20][20];
groupshared uint s_any_act;
groupshared float2 parts[16];
groupshared float2 s_top;

bool CanJoin(uint n, float e, float4 rule) {
  return rule.y > 0.f ? (n > 0u && e > .3f * rule.x) : (rule.w < .5f && n >= 7u);
}

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  const uint how = uint(decision[uint2(2, 0)].z);
  if (how == 2u) return;
  const float4 rule = decision[uint2(4, 0)];
  const int2 offsets[8] = {int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
                           int2(-1,-1), int2(-1,1), int2(1,-1), int2(1,1)};
  const uint T = tile_size;
  const uint2 org = gid.xy * T;
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(64u / wsize, 1u);
  const uint wid = lane / wsize;
  float2 t = float2(-99.f, 0.f);

  if (T <= 16u) {
    if (!lane) s_any_act = 0u;
    GroupMemoryBarrierWithGroupSync();
    const uint act_mask = (how == 1u) ? 1u : 3u;
    const bool sep = (rule.y > 0.f);
    const bool can_any_join = sep || (rule.w < 0.5f);
    const float core_thr = .3f * rule.x;
    bool any_act = false;
    [unroll] for (uint iy = 0u; iy < 2u; ++iy) {
      uint dy = gtid.y + iy * 8u;
      if (dy >= T) break;
      [unroll] for (uint ix = 0u; ix < 2u; ++ix) {
        uint dx = gtid.x + ix * 8u;
        if (dx >= T) break;
        uint2 p = org + uint2(dx, dy);
        uint raw = (p.x < depth_width && p.y < depth_height) ? flags_score[p].x : 0u;
        s_flg[dy + 2u][dx + 2u] = raw;
        if ((raw & act_mask) != 0u) any_act = true;
      }
    }
    if (WaveActiveAnyTrue(any_act) && WaveIsFirstLane()) InterlockedOr(s_any_act, 1u);
    GroupMemoryBarrierWithGroupSync();

    if (s_any_act == 0u) {
      if (!lane && gid.x < tile_width && gid.y < tile_height) layer[gid.xy] = float2(-99.f, 0.f);
      return;
    }

    const uint sw = T + 4u;
    const uint tot = sw * sw;
    const int2 base = int2(org) - int2(2, 2);
    for (uint idx = lane; idx < tot; idx += 64u) {
      uint ly = (T == 12u) ? (idx >> 4u) : (idx / sw);
      uint lx = (T == 12u) ? (idx & 15u) : (idx - ly * sw);
      bool is_halo = (lx < 2u || lx >= T + 2u || ly < 2u || ly >= T + 2u);
      int2 q = base + int2(int(lx), int(ly));
      uint raw = is_halo
                     ? ((q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height))
                            ? flags_score[uint2(q)].x : 0u)
                     : s_flg[ly][lx];
      if ((raw & act_mask) != 0u) {
        float lq = cur_lq[uint2(q)];
        uint f = 0u;
        if (how == 1u) {
          if (support[uint2(q)] >= 7u) f = 8u;
        } else {
          bool hv = ((raw & 2u) != 0u);
          bool cj = can_any_join && ((raw & 1u) != 0u)
                        ? (sep ? (field_ec[uint2(q)].x > core_thr) : (support[uint2(q)] >= 7u))
                        : false;
          if (hv || cj) f |= 1u;
          if (cj) f |= 2u;
          if (hv) f |= 4u;
          if ((raw & 1u) != 0u) f |= 32u;
        }
        s_lq[ly][lx] = lq;
        s_flg[ly][lx] = f;
      } else {
        s_lq[ly][lx] = -99.f;
        s_flg[ly][lx] = 0u;
      }
    }
    GroupMemoryBarrierWithGroupSync();

    float lq0 = -99.f, lq1 = -99.f, lq2 = -99.f, lq3 = -99.f;
    [unroll] for (uint iy = 0u; iy < 2u; ++iy) {
      uint dy = gtid.y + iy * 8u;
      if (dy >= T) break;
      [unroll] for (uint ix = 0u; ix < 2u; ++ix) {
        uint dx = gtid.x + ix * 8u;
        if (dx >= T) break;
        uint2 p = org + uint2(dx, dy);
        if (p.x >= depth_width || p.y >= depth_height) continue;
        uint f = s_flg[dy + 2u][dx + 2u];
        float lq = s_lq[dy + 2u][dx + 2u];
        bool join = false;
        if (how == 0u && (f & 32u) != 0u) {
          if ((f & 2u) != 0u) {
            uint same = 0u;
            [unroll] for (uint j = 0u; j < 8u; ++j) {
              uint ny = dy + 2u + uint(offsets[j].y);
              uint nx = dx + 2u + uint(offsets[j].x);
              same += ((s_flg[ny][nx] & 1u) != 0u && abs(lq - s_lq[ny][nx]) < .03f) ? 1u : 0u;
            }
            join = (same >= (float(p.y) > rule.z ? 7u : 5u));
          }
          joined[p] = join ? 1.f : 0.f;
        }
        bool inc = (how == 1u) ? ((f & 8u) != 0u) : (join || ((f & 4u) != 0u));
        if (inc) {
          t.x = max(t.x, lq);
          t.y += 1.f;
          uint slot = (iy << 1u) | ix;
          if (slot == 0u) lq0 = lq;
          else if (slot == 1u) lq1 = lq;
          else if (slot == 2u) lq2 = lq;
          else lq3 = lq;
        }
      }
    }
    float2 wt = float2(WaveActiveMax(t.x), WaveActiveSum(t.y));
    if (WaveIsFirstLane()) parts[wid] = wt;
    GroupMemoryBarrierWithGroupSync();
    if (!lane) {
      float2 top = parts[0];
      for (uint w = 1u; w < nwaves; ++w) top = float2(max(top.x, parts[w].x), top.y + parts[w].y);
      s_top = top;
    }
    GroupMemoryBarrierWithGroupSync();
    float2 top = s_top;
    if (top.y == 0.f) {
      if (!lane && gid.x < tile_width && gid.y < tile_height) layer[gid.xy] = float2(-99.f, 0.f);
      return;
    }
    t = 0.f;
    float cut = top.x - .3f;
    if (lq0 > -50.f && lq0 > cut) t += float2(lq0, 1.f);
    if (lq1 > -50.f && lq1 > cut) t += float2(lq1, 1.f);
    if (lq2 > -50.f && lq2 > cut) t += float2(lq2, 1.f);
    if (lq3 > -50.f && lq3 > cut) t += float2(lq3, 1.f);
    float2 wt2 = float2(WaveActiveSum(t.x), WaveActiveSum(t.y));
    if (WaveIsFirstLane()) parts[wid] = wt2;
    GroupMemoryBarrierWithGroupSync();
    if (!lane && gid.x < tile_width && gid.y < tile_height) {
      float2 s = parts[0];
      for (uint w = 1u; w < nwaves; ++w) s += parts[w];
      layer[gid.xy] = float2(s.x / max(s.y, 1.f), top.y);
    }
  } else {
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        uint2 p = org + uint2(dx, dy);
        if (p.x >= depth_width || p.y >= depth_height) continue;
        uint raw = flags_score[p].x;
        uint n = ((raw & 1u) != 0u) ? support[p] : 0u;
        bool join = false;
        float lq = -99.f;
        if (how == 0u && (raw & 1u) != 0u) {
          if (CanJoin(n, field_ec[p].x, rule)) {
            lq = UnpackLq(cur_lq[p]);
            uint same = 0u;
            [unroll] for (uint j = 0u; j < 8u; ++j) {
              int2 xy = int2(p) + offsets[j];
              if (xy.x >= 0 && xy.y >= 0 && xy.x < int(depth_width) && xy.y < int(depth_height)) {
                uint braw = flags_score[uint2(xy)].x;
                if ((braw & 3u) != 0u && abs(lq - UnpackLq(cur_lq[uint2(xy)])) < .03f) {
                  bool bhv = (braw & 2u) != 0u;
                  bool bcj = (!bhv && (braw & 1u) != 0u) ? CanJoin(support[uint2(xy)], field_ec[uint2(xy)].x, rule) : false;
                  if (bhv || bcj) same++;
                }
              }
            }
            join = (same >= (float(p.y) > rule.z ? 7u : 5u));
          }
          joined[p] = join ? 1.f : 0.f;
        }
        if (how == 1u ? n >= 7u : (join || ((raw & 2u) != 0u))) {
          if (lq < -50.f) lq = UnpackLq(cur_lq[p]);
          t.x = max(t.x, lq);
          t.y += 1.f;
        }
      }
    }
    float2 wt = float2(WaveActiveMax(t.x), WaveActiveSum(t.y));
    if (WaveIsFirstLane()) parts[wid] = wt;
    GroupMemoryBarrierWithGroupSync();
    if (!lane) {
      float2 top = parts[0];
      for (uint w = 1u; w < nwaves; ++w) top = float2(max(top.x, parts[w].x), top.y + parts[w].y);
      s_top = top;
    }
    GroupMemoryBarrierWithGroupSync();
    float2 top = s_top;
    if (top.y == 0.f) {
      if (!lane && gid.x < tile_width && gid.y < tile_height) layer[gid.xy] = float2(-99.f, 0.f);
      return;
    }
    t = 0.f;
    for (uint dy = gtid.y; dy < T; dy += 8u) {
      for (uint dx = gtid.x; dx < T; dx += 8u) {
        uint2 p = org + uint2(dx, dy);
        if (p.x >= depth_width || p.y >= depth_height) continue;
        uint raw = flags_score[p].x;
        bool inc = (how == 1u) ? (((raw & 1u) != 0u) && support[p] >= 7u) : (((raw & 2u) != 0u) || (((raw & 1u) != 0u) && joined[p] > .5f));
        if (inc) {
          float lq = UnpackLq(cur_lq[p]);
          if (lq > top.x - .3f) t += float2(lq, 1.f);
        }
      }
    }
    float2 wt2 = float2(WaveActiveSum(t.x), WaveActiveSum(t.y));
    if (WaveIsFirstLane()) parts[wid] = wt2;
    GroupMemoryBarrierWithGroupSync();
    if (!lane && gid.x < tile_width && gid.y < tile_height) {
      float2 s = parts[0];
      for (uint w = 1u; w < nwaves; ++w) s += parts[w];
      layer[gid.xy] = float2(s.x / max(s.y, 1.f), top.y);
    }
  }
}
#elif CALIBRA_PERSON_PASS == 29
// Single-group 512-thread Track.region(): WaveActiveBallot bitmask builders + 6-slice parallel vertical grow.
Texture2D<float4> summary : register(t0);
Texture2D<float2> layer : register(t1);
Texture2D<float4> decision : register(t2);
RWTexture2D<float> zone_ref : register(u0);
RWTexture2D<float4> region_state : register(u1);
#ifdef AN3_COMPARE
RWTexture2D<float> region_mask_out : register(u2);
#endif

static const uint TRACK_ROW_WORDS = 5u;
groupshared uint s_m[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_lim[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_side[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_down[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_seed[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_tmp[CALIBRA_PERSON_MAX_TH][TRACK_ROW_WORDS];
groupshared uint s_vexit[6][TRACK_ROW_WORDS];
groupshared uint s_vthru[6][TRACK_ROW_WORDS];
groupshared uint s_ventry[6][TRACK_ROW_WORDS];
groupshared uint s_vcarry[6][TRACK_ROW_WORDS];
groupshared uint s_cand_cnt;

// Reuse the rank scratch after the last quantile. Rows and columns are
// integer histograms. Prefix scans select zero-based order statistics.
float4 MeasureBody(uint lane, uint th, uint tw, out float2 center) {
  ClearBins(lane);
  if (lane<th) {
    uint n=0;
    [unroll] for(uint w=0;w<5;++w) {
      uint bits=s_m[lane][w];
      n+=countbits(bits);
      while(bits) {
        InterlockedAdd(bins[96+w*32+firstbitlow(bits)],1);
        bits&=bits-1;
      }
    }
    bins[lane]=n;
    if(n) {
      InterlockedAdd(bins[256],n);
      InterlockedMax(bins[257],th-lane);
      InterlockedMax(bins[258],lane);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint n=bins[256], target=(max(n,1u)-1)/2;
  if(lane<2) {
    uint sum=0;
    for(uint k=0;k<(lane?tw:th);++k) {
      sum+=bins[(lane?96:0)+k];
      if(sum>target) { bins[259+lane]=k; break; }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint y=bins[259], x=bins[260];
  center=float2(x,y)+.5f;
  uint halfWidth=0;
  if(!lane && n) {
    uint sum=bins[96+x];
    [loop] while(sum<=(n-1)*90/100 && halfWidth<tw) {
      ++halfWidth;
      if(x>=halfWidth) sum+=bins[96+x-halfWidth];
      if(x+halfWidth<tw) sum+=bins[96+x+halfWidth];
    }
  }
  return float4(float(y)+.5f-float(th-bins[257]),float(bins[258])+.5f-y,halfWidth+.5f,n);
}
groupshared uint s_changed;

uint TrackPropLeft32(uint m, uint sd, uint a) {
  uint e = sd & (a >> 1u);
  m |= (m & e) << 1u;  e &= (e >> 1u);
  m |= (m & e) << 2u;  e &= (e >> 2u);
  m |= (m & e) << 4u;  e &= (e >> 4u);
  m |= (m & e) << 8u;  e &= (e >> 8u);
  m |= (m & e) << 16u;
  return m;
}
uint TrackPropRight32(uint m, uint sd, uint a) {
  uint e = (sd & a) << 1u;
  m |= (m & e) >> 1u;  e &= (e << 1u);
  m |= (m & e) >> 2u;  e &= (e << 2u);
  m |= (m & e) >> 4u;  e &= (e << 4u);
  m |= (m & e) >> 8u;  e &= (e << 8u);
  m |= (m & e) >> 16u;
  return m;
}
void RunTrackGrow(uint lane, uint tw, uint th) {
  [loop] for (uint round = 0u; round < 8u; ++round) {
    if (!lane) s_changed = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (lane < th) {
      uint y = lane, diff = 0u, carry = 0u;
      [unroll] for (uint w = 0u; w < TRACK_ROW_WORDS; ++w) {
        uint orig = s_m[y][w], a = s_lim[y][w], sd = s_side[y][w];
        uint m = TrackPropLeft32(orig | (carry & a), sd, a);
        carry = ((m & sd) >> 31u) & 1u;
        s_m[y][w] = m;
        diff |= (m ^ orig);
      }
      carry = 0u;
      [unroll] for (int w2 = int(TRACK_ROW_WORDS) - 1; w2 >= 0; --w2) {
        uint orig = s_m[y][w2], a = s_lim[y][w2], sd = s_side[y][w2];
        uint m = TrackPropRight32(orig | ((carry << 31u) & sd & a), sd, a);
        carry = m & 1u;
        s_m[y][w2] = m;
        diff |= (m ^ orig);
      }
      if (diff != 0u) InterlockedOr(s_changed, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    // 6-slice parallel vertical propagation (30 threads = 1 warp, max 16+6+16 steps instead of 178).
    {
      const uint s = lane / TRACK_ROW_WORDS;
      const uint w = lane - s * TRACK_ROW_WORDS;
      const uint y0 = s * 16u;
      const uint y1 = min(y0 + 16u, th);

      if (lane < 30u && y0 < y1) {
        uint m_cur = s_m[y0][w], thru = 0xFFFFFFFFu, vdiff = 0u;
        [loop] for (uint y = y0 + 1u; y < y1; ++y) {
          uint e = s_down[y - 1u][w] & s_lim[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (y0 > 0u) ? (s_down[y0 - 1u][w] & s_lim[y0][w]) : 0u;
        s_vexit[s][w] = m_cur; s_vthru[s][w] = thru & entry_e; s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_changed, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < TRACK_ROW_WORDS) {
        uint carry = s_vexit[0][lane];
        [loop] for (uint si = 1u; si < 6u; ++si) {
          if (si * 16u >= th) break;
          s_vcarry[si][lane] = carry & s_ventry[si][lane];
          carry = s_vexit[si][lane] | (carry & s_vthru[si][lane]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && s > 0u && y0 < y1) {
        uint c = s_vcarry[s][w], vdiff = 0u;
        [loop] for (uint y = y0; y < y1 && c != 0u; ++y) {
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (y + 1u < y1) c &= (s_down[y][w] & s_lim[y + 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_changed, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && y0 < y1) {
        uint m_cur = s_m[y1 - 1u][w], thru = 0xFFFFFFFFu, vdiff = 0u;
        [loop] for (int iy = int(y1) - 2; iy >= int(y0); --iy) {
          uint y = uint(iy);
          uint e = s_down[y][w] & s_lim[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (y1 < th) ? (s_down[y1 - 1u][w] & s_lim[y1 - 1u][w]) : 0u;
        s_vexit[s][w] = m_cur; s_vthru[s][w] = thru & entry_e; s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_changed, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < TRACK_ROW_WORDS) {
        uint ns = (th + 15u) >> 4u;
        uint carry = s_vexit[ns - 1u][lane];
        [loop] for (int is = int(ns) - 2; is >= 0; --is) {
          uint si = uint(is);
          s_vcarry[si][lane] = carry & s_ventry[si][lane];
          carry = s_vexit[si][lane] | (carry & s_vthru[si][lane]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && y1 < th && y0 < y1) {
        uint c = s_vcarry[s][w], vdiff = 0u;
        [loop] for (int iy = int(y1) - 1; iy >= int(y0) && c != 0u; --iy) {
          uint y = uint(iy);
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (iy > int(y0)) c &= (s_down[y - 1u][w] & s_lim[y - 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_changed, 1u);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    const bool grew = (s_changed != 0u);
    GroupMemoryBarrierWithGroupSync();
    if (!grew) break;
  }
}

[numthreads(512, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  const uint tw = min(tile_width, CALIBRA_PERSON_MAX_TW);
  const uint th = min(tile_height, CALIBRA_PERSON_MAX_TH);
  const float area = float(tile_size * tile_size);
  float4 state = decision[uint2(0, 0)]; // sure, wait, gone, span
  float4 meta = decision[uint2(1, 0)];  // spot.xy, level, hidden
  float4 pick4 = decision[uint2(2, 0)]; // pick.xy, how, have_sum
  float4 rule = decision[uint2(4, 0)];  // core, sep, foot, sure
  const uint how = uint(pick4.z);
  const bool hidden = (meta.w > 0.5f);
  const float dt = clamp(frame_seconds, 0.f, 0.1f);
  const bool is_w32 = (WaveGetLaneCount() == 32u);
  const uint nwords = th * TRACK_ROW_WORDS;

  for (uint i = lane; i < CALIBRA_PERSON_MAX_TH * TRACK_ROW_WORDS; i += 512u) {
    uint y = i / TRACK_ROW_WORDS, w = i % TRACK_ROW_WORDS;
    s_m[y][w] = 0u; s_lim[y][w] = 0u; s_side[y][w] = 0u;
    s_down[y][w] = 0u; s_seed[y][w] = 0u; s_tmp[y][w] = 0u;
  }
  if (!lane) s_cand_cnt = 0u;
  GroupMemoryBarrierWithGroupSync();

  bool cand_ok = true;
  bool run_region = (how != 2u);
  if (how == 1u) {
    int2 pk = int2(pick4.xy);
    int x0 = max(0, pk.x - 5), x1 = min(int(tw) - 1, pk.x + 5);
    int y0 = max(0, pk.y - 5), y1 = min(int(th) - 1, pk.y + 5);
    uint bw = uint(x1 - x0 + 1), bh = uint(y1 - y0 + 1);
    ClearBins(lane);
    uint local_cand = 0u;
    for (uint i = lane; i < bw * bh; i += 512u) {
      uint tx = uint(x0) + (i % bw), ty = uint(y0) + (i / bw);
      float4 t = summary[uint2(tx, ty)];
      if (t.z > 0.25f * area) {
        local_cand++;
        InterlockedAdd(bins[DeepBin(t.y)], 1u);
      }
    }
    uint w_cand = WaveActiveSum(local_cand);
    if (WaveIsFirstLane() && w_cand > 0u) InterlockedAdd(s_cand_cnt, w_cand);
    float cut = RankKind(lane, 60u, 1u, false) - 0.25f;
    cand_ok = (s_cand_cnt >= 3u);
    run_region = cand_ok;
    if (cand_ok) {
      for (uint i = lane; i < bw * bh; i += 512u) {
        uint tx = uint(x0) + (i % bw), ty = uint(y0) + (i / bw);
        float4 t = summary[uint2(tx, ty)];
        if (t.z > 0.25f * area && t.y > cut) {
          InterlockedOr(s_seed[ty][tx >> 5u], 1u << (tx & 31u));
        }
      }
      GroupMemoryBarrierWithGroupSync();
    }
  } else if (how == 0u) {
    if (is_w32) {
      const uint wid = lane >> 5u;
      const uint wlane = lane & 31u;
      for (uint wi = wid; wi < nwords; wi += 16u) {
        uint ty = wi / TRACK_ROW_WORDS, w = wi - ty * TRACK_ROW_WORDS;
        uint tx = w * 32u + wlane;
        bool is_s = (tx < tw) && (summary[uint2(tx, ty)].w > 0.3f * area);
        uint sw = WaveActiveBallot(is_s).x;
        if (!wlane) s_seed[ty][w] = sw;
      }
    } else {
      for (uint wi = lane; wi < nwords; wi += 512u) {
        uint ty = wi / TRACK_ROW_WORDS, w = wi - ty * TRACK_ROW_WORDS;
        uint tx_base = w * 32u, x_end = min(tx_base + 32u, tw), sw = 0u;
        for (uint tx = tx_base; tx < x_end; ++tx) {
          if (summary[uint2(tx, ty)].w > 0.3f * area) sw |= (1u << (tx - tx_base));
        }
        s_seed[ty][w] = sw;
      }
    }
    GroupMemoryBarrierWithGroupSync();
  }

  float span_out = state.w;
  float sure_out = state.x;
  float ever_now = 0.f;

  if (run_region) {
    float level_use = meta.z;
    if (how == 1u || level_use < -50.f) {
      ClearBins(lane);
      if (lane < nwords) {
        uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
        uint bits = s_seed[ty][w];
        while (bits != 0u) {
          uint tx = (w << 5u) + firstbitlow(bits);
          bits &= bits - 1u;
          float2 la = layer[uint2(tx, ty)];
          if (la.y > 0.08f * area) InterlockedAdd(bins[DeepBin(la.x)], 1u);
        }
      }
      float lev_a = RankKind(lane, 50u, 1u, false);
      uint cnt_a = prefixCount[255];
      if (cnt_a > 0u) {
        level_use = lev_a;
      } else {
        ClearBins(lane);
        if (lane < nwords) {
          uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
          uint bits = s_seed[ty][w];
          while (bits != 0u) {
            uint tx = (w << 5u) + firstbitlow(bits);
            bits &= bits - 1u;
            InterlockedAdd(bins[DeepBin(layer[uint2(tx, ty)].x)], 1u);
          }
        }
        level_use = RankKind(lane, 50u, 1u, false);
      }
    }

    float span_use = (how == 1u) ? (hidden ? state.w : 1.6f) : state.w;
    if (is_w32) {
      const uint wid = lane >> 5u;
      const uint wlane = lane & 31u;
      for (uint wi = wid; wi < nwords; wi += 16u) {
        uint ty = wi / TRACK_ROW_WORDS, w = wi - ty * TRACK_ROW_WORDS;
        uint tx = w * 32u + wlane;
        float2 la = (tx < tw) ? layer[uint2(tx, ty)] : float2(-99.f, 0.f);
        bool lim = (tx < tw) && (la.y > 0.08f * area) && (abs(la.x - level_use) < span_use);
        float next_l = WaveReadLaneAt(la.x, min(wlane + 1u, 31u));
        if (wlane == 31u && lim && tx + 1u < tw) next_l = layer[uint2(tx + 1u, ty)].x;
        bool side_ok = lim && (tx + 1u < tw) && (abs(next_l - la.x) < 0.16f);
        bool down_ok = lim && (ty + 1u < th) && (abs(layer[uint2(tx, ty + 1u)].x - la.x) < 0.16f);
        uint lim_w = WaveActiveBallot(lim).x;
        uint side_w = WaveActiveBallot(side_ok).x;
        uint down_w = WaveActiveBallot(down_ok).x;
        if (!wlane) {
          s_lim[ty][w] = lim_w;
          s_m[ty][w] = lim_w & s_seed[ty][w];
          s_side[ty][w] = side_w;
          s_down[ty][w] = down_w;
        }
      }
    } else {
      for (uint wi = lane; wi < nwords; wi += 512u) {
        uint ty = wi / TRACK_ROW_WORDS, w = wi - ty * TRACK_ROW_WORDS;
        uint tx_base = w * 32u, x_end = min(tx_base + 32u, tw);
        uint seed_w = s_seed[ty][w], lim_w = 0u, side_w = 0u, down_w = 0u;
        float prev_l = 0.f; bool prev_lim = false;
        for (uint tx = tx_base; tx < x_end; ++tx) {
          uint bit = 1u << (tx - tx_base);
          float2 la = layer[uint2(tx, ty)];
          bool lim = (la.y > 0.08f * area) && (abs(la.x - level_use) < span_use);
          if (lim) {
            lim_w |= bit;
            if (tx > tx_base && prev_lim && abs(la.x - prev_l) < 0.16f) side_w |= (bit >> 1u);
            if (ty + 1u < th && abs(layer[uint2(tx, ty + 1u)].x - la.x) < 0.16f) down_w |= bit;
          }
          prev_l = la.x; prev_lim = lim;
        }
        if (prev_lim && x_end < tw && abs(layer[uint2(x_end, ty)].x - prev_l) < 0.16f) side_w |= 0x80000000u;
        s_lim[ty][w] = lim_w; s_m[ty][w] = lim_w & seed_w; s_side[ty][w] = side_w; s_down[ty][w] = down_w;
      }
    }
    GroupMemoryBarrierWithGroupSync();

    RunTrackGrow(lane, tw, th);
    [unroll] for (uint gap = 0u; gap < 2u; ++gap) {
      if (!lane) s_changed = 0u;
      GroupMemoryBarrierWithGroupSync();
      if (lane < th) {
        uint y = lane, diff = 0u;
        [unroll] for (uint w = 0u; w < TRACK_ROW_WORDS; ++w) {
          uint c = s_m[y][w];
          uint pw = (w > 0u) ? (s_m[y][w - 1u] >> 31u) : 0u;
          uint nw = (w + 1u < TRACK_ROW_WORDS) ? (s_m[y][w + 1u] << 31u) : 0u;
          uint horiz = c | (c << 1u) | pw | (c >> 1u) | nw;
          uint up = (y > 0u) ? s_m[y - 1u][w] : 0u;
          uint dn = (y + 1u < th) ? s_m[y + 1u][w] : 0u;
          uint nxt = (horiz | up | dn) & s_lim[y][w];
          s_tmp[y][w] = nxt;
          diff |= (nxt ^ c);
        }
        if (diff != 0u) InterlockedOr(s_changed, 1u);
      }
      GroupMemoryBarrierWithGroupSync();
      const bool gap_added = (s_changed != 0u);
      GroupMemoryBarrierWithGroupSync();
      if (!gap_added) break;
      if (lane < th) {
        uint y = lane;
        [unroll] for (uint w = 0u; w < TRACK_ROW_WORDS; ++w) s_m[y][w] = s_tmp[y][w];
      }
      GroupMemoryBarrierWithGroupSync();
      RunTrackGrow(lane, tw, th);
    }

    if (how == 1u && !hidden) {
      ClearBins(lane);
      if (lane < nwords) {
        uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
        uint bits = s_m[ty][w];
        while (bits != 0u) {
          uint tx = (w << 5u) + firstbitlow(bits);
          bits &= bits - 1u;
          InterlockedAdd(bins[DeepBin(layer[uint2(tx, ty)].x)], 1u);
        }
      }
      float med = RankKind(lane, 50u, 1u, false);
      uint cnt = prefixCount[255];
      if (cnt == 0u) {
        span_out = 0.4f;
      } else {
        ClearBins(lane);
        if (lane < nwords) {
          uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
          uint bits = s_m[ty][w];
          while (bits != 0u) {
            uint tx = (w << 5u) + firstbitlow(bits);
            bits &= bits - 1u;
            InterlockedAdd(bins[SpanBin(abs(layer[uint2(tx, ty)].x - med))], 1u);
          }
        }
        float r95 = RankKind(lane, 95u, 2u, false);
        span_out = clamp(r95 + 0.15f, 0.4f, 1.6f);
      }
    } else if (how == 0u) {
      ClearBins(lane);
      if (lane < nwords) {
        uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
        uint bits = s_m[ty][w] & s_seed[ty][w];
        while (bits != 0u) {
          uint tx = (w << 5u) + firstbitlow(bits);
          bits &= bits - 1u;
          InterlockedAdd(bins[DeepBin(layer[uint2(tx, ty)].x)], 1u);
        }
      }
      float med = RankKind(lane, 50u, 1u, false);
      uint cnt = prefixCount[255];
      if (cnt > 0u) {
        ClearBins(lane);
        if (lane < nwords) {
          uint ty = lane / TRACK_ROW_WORDS, w = lane - ty * TRACK_ROW_WORDS;
          uint bits = s_m[ty][w] & s_seed[ty][w];
          while (bits != 0u) {
            uint tx = (w << 5u) + firstbitlow(bits);
            bits &= bits - 1u;
            InterlockedAdd(bins[SpanBin(abs(layer[uint2(tx, ty)].x - med))], 1u);
          }
        }
        float r95 = RankKind(lane, 95u, 2u, false);
        float thk = clamp(r95 + 0.15f, 0.4f, 1.6f);
        span_out += clamp(thk - span_out, -0.05f, 0.05f);
      }
      if (rule.y > 0.5f) {
        sure_out = min(sure_out + dt / 0.1f, 1.f);
        if (sure_out > 0.5f) ever_now = 1.f;
      }
    }
  }

  if (run_region && lane < th) {
    uint y = lane;
    [unroll] for (uint w = 0u; w < TRACK_ROW_WORDS; ++w) {
      uint r_any = s_m[y][w] | ((y > 0u) ? s_m[y - 1u][w] : 0u) | ((y + 1u < th) ? s_m[y + 1u][w] : 0u);
      uint r_prev = (w > 0u) ? ((s_m[y][w - 1u] | ((y > 0u) ? s_m[y - 1u][w - 1u] : 0u) | ((y + 1u < th) ? s_m[y + 1u][w - 1u] : 0u)) >> 31u) : 0u;
      uint r_next = (w + 1u < TRACK_ROW_WORDS) ? ((s_m[y][w + 1u] | ((y > 0u) ? s_m[y - 1u][w + 1u] : 0u) | ((y + 1u < th) ? s_m[y + 1u][w + 1u] : 0u)) << 31u) : 0u;
      s_tmp[y][w] = r_any | (r_any << 1u) | r_prev | (r_any >> 1u) | r_next;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  for (uint ty = lane >> 5u; ty < th; ty += 16u) {
    uint wlane = lane & 31u;
    [unroll] for (uint w = 0u; w < TRACK_ROW_WORDS; ++w) {
      uint tx = w * 32u + wlane;
      if (tx >= tw) break;
      float ref = 99.f;
      if (run_region && ((s_tmp[ty][w] >> wlane) & 1u) != 0u) {
        float acc = 0.f, cnt = 0.f;
        [unroll] for (int dy = -1; dy <= 1; ++dy) {
          int ny = int(ty) + dy;
          if (ny < 0 || ny >= int(th)) continue;
          [unroll] for (int dx = -1; dx <= 1; ++dx) {
            int nx = int(tx) + dx;
            if (nx < 0 || nx >= int(tw)) continue;
            if (((s_m[ny][nx >> 5u] >> (nx & 31u)) & 1u) != 0u) {
              float k = (dx == 0 && dy == 0) ? 1.f : 0.25f;
              acc += k * layer[uint2(nx, ny)].x;
              cnt += k;
            }
          }
        }
        if (cnt > 0.f) ref = acc / max(cnt, 1e-9f);
      }
      zone_ref[uint2(tx, ty)] = ref;
#ifdef AN3_COMPARE
      region_mask_out[uint2(tx, ty)] = (run_region && ((s_m[ty][w] >> wlane) & 1u) != 0u) ? 1.f : 0.f;
#endif
    }
  }

  float2 center=0;
  float4 body=0;
  if(how==0 && sure_out>=.5f)
    body=MeasureBody(lane,th,tw,center);
  if (!lane) {
    region_state[uint2(4,0)]=decision[uint2(5,0)];
    region_state[uint2(5,0)]=decision[uint2(6,0)];
    region_state[uint2(6,0)]=decision[uint2(7,0)];
    region_state[uint2(7,0)]=body;
    region_state[uint2(2,0)]=float4(center,float(how),cand_ok ? 1.f : 0.f);
    region_state[uint2(0, 0)] = float4(sure_out, state.y, state.z, span_out);
    region_state[uint2(1, 0)] = meta;

    region_state[uint2(3, 0)] = float4(rule.xyz, ever_now);
  }
}
#elif CALIBRA_PERSON_PASS == 30
// Flag-skipped per-pixel join/decay/acquire/wait update before hole filling (R16F p_mid).
Texture2D<float> cur_lq : register(t0);
Texture2D<float2> field_ec : register(t1);
Texture2D<uint> support : register(t2);
Texture2D<float> joined : register(t3);
Texture2D<float> zone_ref : register(t4);
Texture2D<float4> region_state : register(t5);
Texture2D<uint2> flags_score : register(t6);   // RG8_UINT: .x=flags
RWTexture2D<float> p_mid : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint2 p = id.xy;
  if (p.x >= depth_width || p.y >= depth_height) return;
  uint fl = flags_score[p].x;
  if ((fl & 9u) == 0u) {
    p_mid[p] = 0.f;
    return;
  }
  float4 r2 = region_state[uint2(2, 0)];
  uint how = uint(r2.z);
  if (how == 2u) {
    p_mid[p] = ((fl & 8u) != 0u) ? (max(field_ec[p].y, 0.f) * 0.5f) : 0.f;
    return;
  }
  float lq = UnpackLq(cur_lq[p]);
  uint2 tile = min(p / tile_size, uint2(tile_width - 1u, tile_height - 1u));
  bool zone = abs(lq - zone_ref[tile]) < 0.3f;
  if (how == 1u) {
    bool cand_ok = (r2.w > 0.5f);
    p_mid[p] = (cand_ok && ((fl & 1u) != 0u) && support[p] >= 4u && zone) ? 1.f : 0.f;
    return;
  }
  float4 r3 = region_state[uint2(3, 0)]; // core, sep, foot
  float core = r3.x;
  bool sep = (r3.y > 0.5f);
  float foot = r3.z;
  bool join = ((fl & 1u) != 0u) ? (joined[p] > 0.5f) : false;
  bool have = ((fl & 2u) != 0u);
  float2 ec = field_ec[p];
  float p_in = max(ec.y, 0.f);
  float v = (join && zone) ? 1.f : p_in;
  if (sep && v > 0.f) {
    float dt = clamp(frame_seconds, 0.f, 0.1f);
    bool feet = (float(p.y) > foot);
    if (!join && ec.x < 0.12f * core) {
      v *= exp(-dt / (feet ? 0.6f : 0.15f));
    }
    if (have) {
      const int2 offsets[8] = {int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
                               int2(-1,-1), int2(-1,1), int2(1,-1), int2(1,1)};
      uint n = 0u;
      [unroll] for (uint j = 0u; j < 8u; ++j) {
        int2 q = int2(p) + offsets[j];
        if (q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height)) {
          if ((flags_score[uint2(q)].x & 2u) != 0u && abs(UnpackLq(cur_lq[uint2(q)]) - lq) < 0.03f) n++;
        }
      }
      if (n < (feet ? 5u : 3u)) {
        v *= exp(-dt / 0.15f);
      }
    }
  }
  p_mid[p] = v;
}
#elif CALIBRA_PERSON_PASS == 31
// Fused decay + hole fill + close(r=1) + sparse level_bins + 1-bit packed cur_hi_bits (eliminates p_mid texture & Pass 30).
Texture2D<float> cur_lq : register(t0);
Texture2D<float2> field_ec : register(t1);
Texture2D<uint> support : register(t2);        // R8_UINT
Texture2D<float> joined : register(t3);        // R8_UNORM
Texture2D<uint2> flags_score : register(t4);   // RG8_UINT: .x=flags (bit0=mover, bit1=have, bit2=fresh, bit3=val>0)
Texture2D<float> zone_ref : register(t5);      // R32F
Texture2D<float4> region_state : register(t6);
RWTexture2D<float> cur_p_out : register(u0);      // R16F
RWTexture2D<float> pixel_closed : register(u1);   // R8_UNORM close(p >= 0.25)
RWTexture2D<float> stand_buf : register(u2);      // R16F (p or -1-p when close(p>0.5)), written when stand or fill can run
RWTexture2D<uint> level_bins_io : register(u3);   // 1153 x 1 R32_UINT
RWTexture2D<uint> cur_hi_bits : register(u4);     // ceil(w/16) x h R16_UINT: bit (x&15) = (p > 0.5)

groupshared uint s_fl[24][24];
groupshared float s_pmid[24][24];
groupshared uint s_raw[20][20];
groupshared uint s_dil[18][18];
groupshared float s_val[16][16];
groupshared uint s_lbins[1152];
groupshared uint s_hi_row[16];
groupshared uint s_any_act;
groupshared uint s_any_pos;
groupshared uint s_any_hi;
groupshared uint s_out_cnt;

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  const float sure = region_state[uint2(0, 0)].x;
  const float4 r2 = region_state[uint2(2, 0)];
  const uint how = uint(r2.z);
  const bool cand_ok = (r2.w > 0.5f);
  const float4 r3 = region_state[uint2(3, 0)];
  const float core = r3.x;
  const bool sep = (r3.y > 0.5f);
  const float foot = r3.z;
  const float dt = clamp(frame_seconds, 0.f, 0.1f);
  const uint2 out_p = gid.xy * 16u + gtid.xy;
  const bool in_b = (out_p.x < depth_width && out_p.y < depth_height);

  if (!flat) { s_any_act = 0u; s_any_pos = 0u; s_any_hi = 0u; s_out_cnt = 0u; }
  if (flat < 16u) s_hi_row[flat] = 0u;
  GroupMemoryBarrierWithGroupSync();

  // Step 1: Load 24x24 flags only (2 B/px, zero divergence).
  const int2 origin24 = int2(gid.xy * 16u) - int2(4, 4);
  bool any_act = false;
  for (uint idx = flat; idx < 576u; idx += 256u) {
    uint ly = idx / 24u;
    uint lx = idx - ly * 24u;
    int2 q = origin24 + int2(int(lx), int(ly));
    uint fl = (q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height))
                  ? flags_score[uint2(q)].x : 0u;
    // Only the original carry flags belong here. Bits 5/6 cache zone below.
    s_fl[ly][lx] = fl & 15u;
    if ((fl & 9u) != 0u) any_act = true;
  }
  if (WaveActiveAnyTrue(any_act) && WaveIsFirstLane()) InterlockedOr(s_any_act, 1u);
  GroupMemoryBarrierWithGroupSync();

  if (s_any_act == 0u) {
    if (in_b) {
      cur_p_out[out_p] = 0.f;
      pixel_closed[out_p] = 0.f;
      if (sure < .5f || !sep || how != 0) stand_buf[out_p] = 0.f;
      if (gtid.x == 0u) cur_hi_bits[uint2(gid.x, out_p.y)] = 0u;
    }
    return;
  }

  // Step 2: Compute fused p_mid on 24x24 active tiles in groupshared, caching zone bit in s_fl[ly][lx].
  const int2 offsets[8] = {int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
                           int2(-1,-1), int2(-1,1), int2(1,-1), int2(1,1)};
  bool any_pos = false;
  for (uint idx = flat; idx < 576u; idx += 256u) {
    uint ly = idx / 24u;
    uint lx = idx - ly * 24u;
    uint fl = s_fl[ly][lx];
    float pv = 0.f;
    if ((fl & 9u) != 0u) {
      int2 q = origin24 + int2(int(lx), int(ly));
      uint2 uq = uint2(q);
      if (how == 2u) {
        pv = ((fl & 8u) != 0u) ? (max(field_ec[uq].y, 0.f) * 0.5f) : 0.f;
      } else {
        float lq = cur_lq[uq];
        uint2 tile = min((tile_size == 12u) ? (uq / 12u) : (uq / tile_size), uint2(tile_width - 1u, tile_height - 1u));
        bool zone = abs(lq - zone_ref[tile]) < 0.3f;
        s_fl[ly][lx] = fl | 64u | (zone ? 32u : 0u);
        if (how == 1u) {
          pv = (cand_ok && ((fl & 1u) != 0u) && support[uq] >= 4u && zone) ? 1.f : 0.f;
        } else {
          bool join = ((fl & 1u) != 0u) ? (joined[uq] > 0.5f) : false;
          bool have = ((fl & 2u) != 0u);
          float2 ec = field_ec[uq];
          float v = (join && zone) ? 1.f : max(ec.y, 0.f);
          if (sep && v > 0.f) {
            bool feet = (float(uq.y) > foot);
            if (!join && ec.x < 0.12f * core) {
              v *= exp(-dt / (feet ? 0.6f : 0.15f));
            }
            if (have) {
              uint n = 0u;
              [unroll] for (uint j = 0u; j < 8u; ++j) {
                int2 nb = q + offsets[j];
                if (nb.x >= 0 && nb.y >= 0 && nb.x < int(depth_width) && nb.y < int(depth_height)) {
                  if ((flags_score[uint2(nb)].x & 2u) != 0u && abs(cur_lq[uint2(nb)] - lq) < 0.03f) n++;
                }
              }
              if (n < (feet ? 5u : 3u)) {
                v *= exp(-dt / 0.15f);
              }
            }
          }
          pv = v;
        }
      }
    }
    s_pmid[ly][lx] = pv;
    if (pv > 0.f) any_pos = true;
  }
  if (WaveActiveAnyTrue(any_pos) && WaveIsFirstLane()) InterlockedOr(s_any_pos, 1u);
  GroupMemoryBarrierWithGroupSync();

  if (s_any_pos == 0u) {
    if (in_b) {
      cur_p_out[out_p] = 0.f;
      pixel_closed[out_p] = 0.f;
      if (sure < .5f || !sep || how != 0) stand_buf[out_p] = 0.f;
      if (gtid.x == 0u) cur_hi_bits[uint2(gid.x, out_p.y)] = 0u;
    }
    return;
  }

  // Step 3: 20x20 hole fill + zone decay + 16x16 cur_p_out write (uses cached zone bit when available).
  const int2 origin20 = int2(gid.xy * 16u) - int2(2, 2);
  for (uint idx = flat; idx < 400u; idx += 256u) {
    uint ly = idx / 20u;
    uint lx = idx - ly * 20u;
    int2 q = origin20 + int2(int(lx), int(ly));
    uint bits = 0u;
    if (q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height)) {
      float v = s_pmid[ly + 2u][lx + 2u];
      if (how == 0u) {
        uint ring = (s_pmid[ly][lx] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly][lx + 2u] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly][lx + 4u] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly + 2u][lx] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly + 2u][lx + 4u] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly + 4u][lx] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly + 4u][lx + 2u] > 0.5f ? 1u : 0u)
                  + (s_pmid[ly + 4u][lx + 4u] > 0.5f ? 1u : 0u);
        if (v > 0.f || ring >= 5u) {
          uint fl = s_fl[ly + 2u][lx + 2u];
          bool mover = (fl & 1u) != 0u;
          bool have = (fl & 2u) != 0u;
          bool fresh = (fl & 4u) != 0u;
          bool hole = (fresh || (mover && !sep) || (ring == 8u)) && (ring >= 5u) && (!sep || (field_ec[uint2(q)].x > 0.12f * core));
          bool zone;
          if ((fl & 64u) != 0u) {
            zone = ((fl & 32u) != 0u);
          } else {
            uint2 tile = min((tile_size == 12u) ? (uint2(q) / 12u) : (uint2(q) / tile_size), uint2(tile_width - 1u, tile_height - 1u));
            zone = abs(cur_lq[uint2(q)] - zone_ref[tile]) < 0.3f;
          }
          if (hole && v < 0.5f && zone) v = 0.8f;
          if (!(zone || (sure < 0.5f && v >= 0.25f && !have))) v *= 0.5f;
          if (have && v <= 0.5f) v = 0.f;
        }
      }
      if (lx >= 2u && lx < 18u && ly >= 2u && ly < 18u) {
        s_val[ly - 2u][lx - 2u] = v;
        cur_p_out[uint2(q)] = v;
      }
      bits = (v >= 0.25f ? 1u : 0u) | (v > 0.5f ? 2u : 0u);
    }
    s_raw[ly][lx] = bits;
  }
  GroupMemoryBarrierWithGroupSync();

  for (uint idx = flat; idx < 324u; idx += 256u) {
    uint ly = idx / 18u;
    uint lx = idx - ly * 18u;
    uint ry = ly + 1u, rx = lx + 1u;
    s_dil[ly][lx] = s_raw[ry][rx] | s_raw[ry - 1u][rx] | s_raw[ry + 1u][rx] | s_raw[ry][rx - 1u] | s_raw[ry][rx + 1u];
  }
  GroupMemoryBarrierWithGroupSync();

  bool is_out = false;
  bool is_hi = false;
  float my_lq = -99.f;
  if (in_b) {
    uint dy = gtid.y + 1u, dx = gtid.x + 1u;
    uint c = s_dil[dy][dx];
    uint u = (out_p.y > 0u) ? s_dil[dy - 1u][dx] : 3u;
    uint d = (out_p.y + 1u < depth_height) ? s_dil[dy + 1u][dx] : 3u;
    uint l = (out_p.x > 0u) ? s_dil[dy][dx - 1u] : 3u;
    uint r = (out_p.x + 1u < depth_width) ? s_dil[dy][dx + 1u] : 3u;
    uint closed = c & u & d & l & r;
    is_out = ((closed & 1u) != 0u);
    pixel_closed[out_p] = is_out ? 1.f : 0.f;
    float v = s_val[gtid.y][gtid.x];
    if (sure < .5f || !sep || how != 0) {
      stand_buf[out_p] = ((closed & 2u) != 0u) ? (-1.f - v) : v;
    }
    if (v > 0.5f) {
      is_hi = true;
      my_lq = UnpackLq(cur_lq[out_p]);
    }
  }

  if (WaveGetLaneCount() == 32u) {
    uint b = WaveActiveBallot(is_hi).x;
    if (gtid.x == 0u) s_hi_row[gtid.y] = ((gtid.y & 1u) == 0u) ? (b & 0xFFFFu) : (b >> 16u);
  } else {
    if (is_hi) InterlockedOr(s_hi_row[gtid.y], 1u << gtid.x);
  }
  uint w_out = WaveActiveCountBits(is_out);
  if (WaveIsFirstLane() && w_out != 0u) InterlockedAdd(s_out_cnt, w_out);
  if (WaveActiveAnyTrue(is_hi) && WaveIsFirstLane()) InterlockedOr(s_any_hi, 1u);
  GroupMemoryBarrierWithGroupSync();

  if (gtid.x == 0u && out_p.y < depth_height) cur_hi_bits[uint2(gid.x, out_p.y)] = s_hi_row[gtid.y];
  if (!flat && s_out_cnt != 0u) InterlockedAdd(level_bins_io[uint2(1152u, 0u)], s_out_cnt);
  if (s_any_hi != 0u) {
    for (uint k = flat; k < 1152u; k += 256u) s_lbins[k] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (is_hi) {
      uint db = DeepBin(my_lq);
      if (WaveActiveAllEqual(db)) {
        uint cnt = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(s_lbins[db], cnt);
      } else {
        InterlockedAdd(s_lbins[db], 1u);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = flat; k < 1152u; k += 256u) {
      uint c = s_lbins[k];
      if (c != 0u) InterlockedAdd(level_bins_io[uint2(k, 0u)], c);
    }
  }
}
#elif CALIBRA_PERSON_PASS == 32
// Legacy unused pass stub kept for build-list compatibility.
Texture2D<float2> next_prev : register(t0);
Texture2D<float> pixel_closed : register(t1);
RWTexture2D<float> level_bins : register(u0);
[numthreads(256, 1, 1)]
void main(uint3 gid : SV_GroupID, uint lane : SV_GroupIndex) {
  if (!lane && gid.x == 0u) level_bins[uint2(0u, 0u)] = 0.f;
}
#elif CALIBRA_PERSON_PASS == 33
// Finalize level, ever, quiet, need_stand, need_fallback, presence, clear level_bins_io, and write indirect dispatch args.
Texture2D<float4> region_state : register(t0);
RWTexture2D<float4> prior_io : register(u0);
RWTexture2D<float4> state_tex : register(u1);
RWTexture2D<uint> level_bins_io : register(u2);   // 1153x1 R32_UINT (cleared back to 0 here)
RWBuffer<uint> indirect_args : register(u3);      // 15 uints = 5 DispatchArgs (tiles, stand_solve, stand_paint, fb2_solve, fb2_paint)

groupshared uint total_out_s;

[numthreads(256, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  ClearBins(lane);
  for (uint k = lane; k < 1152u; k += 256u) {
    bins[k] = level_bins_io[uint2(k, 0u)];
    level_bins_io[uint2(k, 0u)] = 0u;
  }
  if (!lane) {
    total_out_s = level_bins_io[uint2(1152u, 0u)];
    level_bins_io[uint2(1152u, 0u)] = 0u;
  }
  float now_level = RankKind(lane, 50u, 1u, false);
  uint p_hi_cnt = prefixCount[255];
  if (lane) return;

  float4 s0 = region_state[uint2(0, 0)]; // sure, wait, gone, span
  float4 s1 = region_state[uint2(1, 0)]; // spot.xy, level_in, hidden
  float4 s2 = region_state[uint2(2, 0)]; // pick.xy, how, cand_ok
  float4 s3 = region_state[uint2(3, 0)]; // core, sep, foot, ever_now
  uint how = uint(s2.z);
  float level = s1.z;
  if (p_hi_cnt > 0u) {
    level = (level < -50.f || how == 1u) ? now_level : (level + clamp(now_level - level, -0.05f, 0.05f));
  }

  bool init = (extra1 != 0u);
  bool reset = (flags & CALIBRA_PERSON_FLAG_RESET) != 0u;
  float dt = clamp(frame_seconds, 0.f, 0.1f);
  float4 old_meta = init ? float4(0.f, 0.f, 0.f, 0.f) : prior_io[uint2(2, 0)];
  float ever = (old_meta.x > 0.5f || s3.w > 0.5f) ? 1.f : 0.f;
  bool has_out = (total_out_s > 0u);
  float quiet = has_out ? 0.f : (old_meta.y + dt);
  float4 proof=region_state[uint2(4,0)], pos=region_state[uint2(5,0)];
  float4 info=region_state[uint2(6,0)], body=region_state[uint2(7,0)];
  float4 size=reset?0:prior_io[uint2(5,0)];
  float rest=reset?0:prior_io[uint2(6,0)].x;
  float4 home=init?0:prior_io[uint2(7,0)];
  float4 oldSize=init?0:prior_io[uint2(8,0)];
  if(reset && !init && prior_io[uint2(3,0)].z && prior_io[uint2(6,0)].w && prior_io[uint2(5,0)].w>0) {
    home=float4(prior_io[uint2(4,0)].xy,prior_io[uint2(1,0)].z,1);
    oldSize=prior_io[uint2(5,0)];
  }
  bool sep=how==0 && s3.y>.5f, valid=info.w>.5f;
  float unit=tile_size*exp2(-level);
  if(sep && s0.x>=1 && body.w>0) {
    float3 dims=body.xyz*unit;
    size.xyz=size.w>0?max(dims,lerp(size.xyz,dims,dt*2)):dims;
    size.w=body.w*unit*unit;
    pos.xy=s2.xy*tile_size;
    valid=true;
  }
  bool calm=how==0 && !info.x && !sep && s0.x>=.5f && size.w>0 && valid;
  bool recall=home.w && proof.w<=1 && proof.x<.1f && !(pos.z && !info.x);
  bool refresh=calm && p_hi_cnt && (info.z>.3f*depth_height/800 || body.w*unit*unit<.9f*size.w || rest+dt>=.1f);
  // 1 stand, 2 home, 3 parked, 4 calm, 5 calm without refresh (rest updated in Pass 34 if home fails).
  uint alt=info.y?3:(refresh?4:((s0.x<.5f && p_hi_cnt)?1:0));
  uint mode=recall?2:alt;
  if(calm && !recall) rest=refresh?0:rest+dt;
  if(recall && calm && !refresh) alt=5;
  pos.z=calm || (pos.z && how!=1 && !sep);
  prior_io[uint2(3,0)]=proof;
  prior_io[uint2(4,0)]=pos;
  prior_io[uint2(5,0)]=size;
  prior_io[uint2(6,0)]=float4(rest,mode,alt,valid);
  prior_io[uint2(7,0)]=home;
  prior_io[uint2(8,0)]=oldSize;
  bool need_stand=mode!=0;
  bool need_fallback = (ever < 0.5f) && (quiet > 1.f - 1e-5f);

  prior_io[uint2(0, 0)] = s0;
  prior_io[uint2(1, 0)] = float4(s1.xy, level, float(how));
  prior_io[uint2(2, 0)] = float4(ever, quiet, need_stand ? 1.f : 0.f, need_fallback ? 1.f : 0.f);

  // Write ExecuteIndirect DispatchArgs (0,0,0 when unneeded -> zero GPU launch cost).
  uint px_gx = (depth_width + 15u) / 16u;
  uint px_gy = (depth_height + 15u) / 16u;
  bool need_tiles = need_stand || need_fallback;
  indirect_args[0] = need_tiles ? tile_width : 0u;
  indirect_args[1] = need_tiles ? tile_height : 0u;
  indirect_args[2] = need_tiles ? 1u : 0u;
  indirect_args[3] = need_stand ? 1u : 0u;
  indirect_args[4] = need_stand ? 1u : 0u;
  indirect_args[5] = need_stand ? 1u : 0u;
  indirect_args[6] = need_stand ? px_gx : 0u;
  indirect_args[7] = need_stand ? px_gy : 0u;
  indirect_args[8] = need_stand ? 1u : 0u;
  indirect_args[9] = need_fallback ? 1u : 0u;
  indirect_args[10] = need_fallback ? 1u : 0u;
  indirect_args[11] = need_fallback ? 1u : 0u;
  indirect_args[12] = need_fallback ? px_gx : 0u;
  indirect_args[13] = need_fallback ? px_gy : 0u;
  indirect_args[14] = need_fallback ? 1u : 0u;

  if (init || reset) {
    if (init) {
      state_tex[uint2(0, 0)] = 0.f;
      state_tex[uint2(1, 0)] = 0.f;
      state_tex[uint2(2, 0)] = 0.f;
      state_tex[uint2(3, 0)] = 0.f;
    } else {
      state_tex[uint2(0, 0)] = float4(0.f, 0.f, 0.f, 0.f);
      state_tex[uint2(1, 0)] = float4(0.f, 0.f, 0.f, 0.f);
    }
  }
  if (!need_fallback) {
    float4 ps0 = state_tex[uint2(0, 0)];
    float4 ps1 = state_tex[uint2(1, 0)];
    float prev_p = (init || reset) ? 0.f : ps0.w;
    float prev_miss = (init || reset) ? 0.f : ps1.x;
    float dt_w = clamp(frame_seconds, 0.f, 1.f);
    float presence = 0.f;
    float miss = 0.f;
    if (has_out) {
      presence = min(1.f, prev_p + dt_w / CALIBRA_PERSON_RISE_SECONDS);
      miss = 0.f;
    } else if (!init && !reset && prev_p >= CALIBRA_PERSON_CLEAR_WEIGHT) {
      miss = prev_miss + dt_w;
      presence = prev_p;
      if (miss > CALIBRA_PERSON_HOLD_SECONDS) {
        presence *= exp(-min(dt_w, miss - CALIBRA_PERSON_HOLD_SECONDS) / CALIBRA_PERSON_DECAY_SECONDS);
      }
      if (presence < CALIBRA_PERSON_CLEAR_WEIGHT) {
        presence = 0.f;
        miss = 0.f;
      }
    }
    state_tex[uint2(0, 0)] = float4(ps0.xyz, presence);
    state_tex[uint2(1, 0)] = float4(miss, has_out ? 1.f : 0.f, ps1.z, ps1.w);
    state_tex[uint2(3, 0)] = float4(state_tex[uint2(3, 0)].xyz, has_out ? 1.f : 0.f);
  }
}
#elif CALIBRA_PERSON_PASS == 34
// Fallback 1: 512-thread Track.stand() with 1-batch ground(low), WaveActiveBallot, and 6-slice vertical grow.
Texture2D<float4> tiles_tex : register(t0);
Texture2D<float> stand_m_tex : register(t1);
RWTexture2D<float4> prior_tex : register(u2);
RWTexture2D<float4> stand_state : register(u0); // 2x1: [0]=(active, step, low_r, 0), [1]=(g.xyz, 0)
RWTexture2D<uint> tile_bits_out : register(u1); // 5x90 R32_UINT

static const uint STAND_ROW_WORDS = 5u;
groupshared uint s_m[CALIBRA_PERSON_MAX_TH][STAND_ROW_WORDS];
groupshared uint s_ok[CALIBRA_PERSON_MAX_TH][STAND_ROW_WORDS];
groupshared uint s_side[CALIBRA_PERSON_MAX_TH][STAND_ROW_WORDS];
groupshared uint s_down[CALIBRA_PERSON_MAX_TH][STAND_ROW_WORDS];
groupshared uint s_vexit[6][STAND_ROW_WORDS];
groupshared uint s_vthru[6][STAND_ROW_WORDS];
groupshared uint s_ventry[6][STAND_ROW_WORDS];
groupshared uint s_vcarry[6][STAND_ROW_WORDS];
groupshared float s_rows[CALIBRA_PERSON_MAX_TH];
groupshared uint s_row_lo[24];
groupshared uint s_row_hi[24];
groupshared float s_red[128][9];
groupshared uint s_bounds[6]; // min_r, max_r, min_c, max_c, m_sum, big_sum
groupshared uint s_stand_chg;
groupshared float4 s_fit_v;

// Reuse the rank scratch after the last quantile. Rows and columns are
// integer histograms. Prefix scans select zero-based order statistics.
float4 MeasureBody(uint lane, uint th, uint tw, out float2 center) {
  ClearBins(lane);
  if (lane<th) {
    uint n=0;
    [unroll] for(uint w=0;w<5;++w) {
      uint bits=s_m[lane][w];
      n+=countbits(bits);
      while(bits) {
        InterlockedAdd(bins[96+w*32+firstbitlow(bits)],1);
        bits&=bits-1;
      }
    }
    bins[lane]=n;
    if(n) {
      InterlockedAdd(bins[256],n);
      InterlockedMax(bins[257],th-lane);
      InterlockedMax(bins[258],lane);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint n=bins[256], target=(max(n,1u)-1)/2;
  if(lane<2) {
    uint sum=0;
    for(uint k=0;k<(lane?tw:th);++k) {
      sum+=bins[(lane?96:0)+k];
      if(sum>target) { bins[259+lane]=k; break; }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint y=bins[259], x=bins[260];
  center=float2(x,y)+.5f;
  uint halfWidth=0;
  if(!lane && n) {
    uint sum=bins[96+x];
    [loop] while(sum<=(n-1)*90/100 && halfWidth<tw) {
      ++halfWidth;
      if(x>=halfWidth) sum+=bins[96+x-halfWidth];
      if(x+halfWidth<tw) sum+=bins[96+x+halfWidth];
    }
  }
  return float4(float(y)+.5f-float(th-bins[257]),float(bins[258])+.5f-y,halfWidth+.5f,n);
}

bool IsSeed(uint2 t, uint mode, float2 center, float level) {
  if (mode==2 || mode==3)
    return all(abs(float2(t)-center)<=3) && abs(tiles_tex[t].w-level)<.08f;
  return stand_m_tex[t]>.5f;
}
uint StandFloatToOrder(float v) {
  return (v <= 0.f || !isfinite(v)) ? 0u : asuint(v);
}
float3 StandSolveSym3x3(float m00, float m01, float m02, float m11, float m12, float m22,
                        float r0, float r1, float r2) {
  float c00 = m11 * m22 - m12 * m12;
  float c01 = m02 * m12 - m01 * m22;
  float c02 = m01 * m12 - m02 * m11;
  float det = m00 * c00 + m01 * c01 + m02 * c02;
  if (abs(det) < 1e-24f) return float3(0.f, 0.f, 0.f);
  float c11 = m00 * m22 - m02 * m02;
  float c12 = m01 * m02 - m00 * m12;
  float c22 = m00 * m11 - m01 * m01;
  float inv = 1.f / det;
  float3 res = float3(
      (c00 * r0 + c01 * r1 + c02 * r2) * inv,
      (c01 * r0 + c11 * r1 + c12 * r2) * inv,
      (c02 * r0 + c12 * r1 + c22 * r2) * inv);
  return all(isfinite(res)) ? res : float3(0.f, 0.f, 0.f);
}
void StandReduce9(uint tid, float v0, float v1, float v2, float v3, float v4, float v5, float v6, float v7, float v8) {
  const uint wsize = WaveGetLaneCount();
  const uint nwaves = max(512u / wsize, 1u);
  const uint wid = tid / wsize;
  v0 = WaveActiveSum(v0); v1 = WaveActiveSum(v1); v2 = WaveActiveSum(v2);
  v3 = WaveActiveSum(v3); v4 = WaveActiveSum(v4); v5 = WaveActiveSum(v5);
  v6 = WaveActiveSum(v6); v7 = WaveActiveSum(v7); v8 = WaveActiveSum(v8);
  if (WaveIsFirstLane()) {
    s_red[wid][0] = v0; s_red[wid][1] = v1; s_red[wid][2] = v2;
    s_red[wid][3] = v3; s_red[wid][4] = v4; s_red[wid][5] = v5;
    s_red[wid][6] = v6; s_red[wid][7] = v7; s_red[wid][8] = v8;
  }
  GroupMemoryBarrierWithGroupSync();
  if (tid < 9u) {
    float acc = s_red[0][tid];
    for (uint w = 1u; w < nwaves; ++w) acc += s_red[w][tid];
    s_red[0][tid] = acc;
  }
  GroupMemoryBarrierWithGroupSync();
}
uint StandPropLeft32(uint m, uint sd, uint a) {
  uint e = sd & (a >> 1u);
  m |= (m & e) << 1u;  e &= (e >> 1u);
  m |= (m & e) << 2u;  e &= (e >> 2u);
  m |= (m & e) << 4u;  e &= (e >> 4u);
  m |= (m & e) << 8u;  e &= (e >> 8u);
  m |= (m & e) << 16u;
  return m;
}
uint StandPropRight32(uint m, uint sd, uint a) {
  uint e = (sd & a) << 1u;
  m |= (m & e) >> 1u;  e &= (e << 1u);
  m |= (m & e) >> 2u;  e &= (e << 2u);
  m |= (m & e) >> 4u;  e &= (e << 4u);
  m |= (m & e) >> 8u;  e &= (e << 8u);
  m |= (m & e) >> 16u;
  return m;
}

[numthreads(512, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  float4 path=prior_tex[uint2(6,0)];
  uint mode=uint(path.y);
  [loop] for(uint attempt=0;attempt<2;++attempt) {
  if (!mode) {
    if (!lane) {
      path.y=0;
      prior_tex[uint2(6,0)]=path;
      stand_state[uint2(0, 0)] = 0.f;
    }
    return;
  }
  float4 home=prior_tex[uint2(7,0)];
  float4 shape=prior_tex[uint2(mode==2?8:5,0)];
  float4 pos=prior_tex[uint2(4,0)];
  float4 meta=prior_tex[uint2(1,0)];
  float level=mode==2?home.z:meta.z;
  float2 center=(mode==2?home.xy:pos.xy)/tile_size-.5f;
  float scale=exp2(level)/tile_size;
  float3 extent=shape.xyz*scale*1.1f+1;
  float4 box=float4(center.x-extent.z,center.y-extent.x,center.x+extent.z,center.y+extent.y);
  bool fill=mode!=1;
  const uint tw = min(tile_width, CALIBRA_PERSON_MAX_TW);
  const uint th = min(tile_height, CALIBRA_PERSON_MAX_TH);
  const float inv_tw = 1.f / float(max(tw, 1u));
  const float inv_th = 1.f / float(max(th, 1u));
  const bool is_w32 = (WaveGetLaneCount() == 32u);
  const uint nwords = th * STAND_ROW_WORDS;

  for (uint i = lane; i < CALIBRA_PERSON_MAX_TH * STAND_ROW_WORDS; i += 512u) {
    uint y = i / STAND_ROW_WORDS, w = i % STAND_ROW_WORDS;
    s_m[y][w] = 0u; s_ok[y][w] = 0u; s_side[y][w] = 0u; s_down[y][w] = 0u;
  }
  if (lane < 6u) s_bounds[lane] = (lane == 0u) ? th : (lane == 2u) ? tw : 0u;
  if (lane < 24u) { s_row_lo[lane] = 0xFFFFFFFFu; s_row_hi[lane] = 0u; }
  if (lane < th) s_rows[lane] = 0.f;
  ClearBins(lane);
  GroupMemoryBarrierWithGroupSync();

  uint local_m = 0u, l_min_r = th, l_max_r = 0u, l_min_c = tw, l_max_c = 0u;
  if (is_w32) {
    const uint wid = lane >> 5u;
    const uint wlane = lane & 31u;
    for (uint wi = wid; wi < nwords; wi += 16u) {
      uint ty = wi / STAND_ROW_WORDS, w = wi - ty * STAND_ROW_WORDS;
      uint tx = w * 32u + wlane;
      bool is_m = (tx < tw) && (IsSeed(uint2(tx,ty),mode,center,level));
      if (is_m) {
        local_m++;
        l_min_r = min(l_min_r, ty); l_max_r = max(l_max_r, ty);
        l_min_c = min(l_min_c, tx); l_max_c = max(l_max_c, tx);
        InterlockedAdd(bins[DeepBin(tiles_tex.Load(int3(tx, ty, 0)).w)], 1u);
      }
      uint mw = WaveActiveBallot(is_m).x;
      if (!wlane) s_m[ty][w] = mw;
    }
  } else {
    for (uint wi = lane; wi < nwords; wi += 512u) {
      uint ty = wi / STAND_ROW_WORDS, w = wi - ty * STAND_ROW_WORDS;
      uint tx_base = w * 32u, x_end = min(tx_base + 32u, tw), mw = 0u;
      for (uint tx = tx_base; tx < x_end; ++tx) {
        if (IsSeed(uint2(tx,ty),mode,center,level)) {
          mw |= (1u << (tx - tx_base));
          local_m++;
          l_min_r = min(l_min_r, ty); l_max_r = max(l_max_r, ty);
          l_min_c = min(l_min_c, tx); l_max_c = max(l_max_c, tx);
          InterlockedAdd(bins[DeepBin(tiles_tex.Load(int3(tx, ty, 0)).w)], 1u);
        }
      }
      s_m[ty][w] = mw;
    }
  }
  uint wm = WaveActiveSum(local_m);
  uint wmin_r = WaveActiveMin(l_min_r), wmax_r = WaveActiveMax(l_max_r);
  uint wmin_c = WaveActiveMin(l_min_c), wmax_c = WaveActiveMax(l_max_c);
  if (WaveIsFirstLane() && wm > 0u) {
    InterlockedAdd(s_bounds[4], wm);
    InterlockedMin(s_bounds[0], wmin_r); InterlockedMax(s_bounds[1], wmax_r);
    InterlockedMin(s_bounds[2], wmin_c); InterlockedMax(s_bounds[3], wmax_c);
  }
  float med_l = RankKind(lane, 50u, 1u, false);
  uint m_sum = s_bounds[4];
  if (m_sum < (fill?3u:6u) || tw < 4u || th < 4u) {
    if(mode==2) {
      uint next_mode=uint(path.z);
      if(next_mode==4u) path.x=0.f;
      else if(next_mode==5u) { path.x+=clamp(frame_seconds,0.f,0.1f); next_mode=0u; }
      mode=next_mode;
      GroupMemoryBarrierWithGroupSync();
      continue;
    }
    if (!lane) {
      path.y=mode;
      prior_tex[uint2(6,0)]=path;
      stand_state[uint2(0, 0)] = 0.f;
    }
    return;
  }

  // ground(low) — single-batch 512-thread (16 threads/row x up to 32 rows) zero-barrier bisection on wave32.
  const uint y0 = uint(0.75f * float(th));
  const uint y_start = (y0 > 0u) ? (y0 - 1u) : 0u;
  const uint num_rows = min(th - y_start, 24u);
  const uint rank_col = uint(0.35f * float(tw));
  if (is_w32) {
    const uint lane16 = lane & 15u;
    const uint lane32 = WaveGetLaneIndex();
    const uint half_hi = (lane32 & ~15u) + 15u;
    const bool is_upper = ((lane32 & 16u) != 0u);
    const uint ridx = lane >> 4u;
    uint v0 = 0u, v1 = 0u, v2 = 0u, v3 = 0u, v4 = 0u, v5 = 0u, v6 = 0u, v7 = 0u, v8 = 0u;
    uint vn = 0u, my_lo = 0xFFFFFFFFu, my_hi = 0u;
    if (ridx < num_rows) {
      uint y = y_start + ridx;
      uint x;
      x = lane16;        if (x < tw) { v0 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v0); my_hi = max(my_hi, v0); vn = 1u; }
      x = lane16 + 16u;  if (x < tw) { v1 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v1); my_hi = max(my_hi, v1); vn = 2u; }
      x = lane16 + 32u;  if (x < tw) { v2 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v2); my_hi = max(my_hi, v2); vn = 3u; }
      x = lane16 + 48u;  if (x < tw) { v3 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v3); my_hi = max(my_hi, v3); vn = 4u; }
      x = lane16 + 64u;  if (x < tw) { v4 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v4); my_hi = max(my_hi, v4); vn = 5u; }
      x = lane16 + 80u;  if (x < tw) { v5 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v5); my_hi = max(my_hi, v5); vn = 6u; }
      x = lane16 + 96u;  if (x < tw) { v6 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v6); my_hi = max(my_hi, v6); vn = 7u; }
      x = lane16 + 112u; if (x < tw) { v7 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v7); my_hi = max(my_hi, v7); vn = 8u; }
      x = lane16 + 128u; if (x < tw) { v8 = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z); my_lo = min(my_lo, v8); my_hi = max(my_hi, v8); vn = 9u; }
      if (vn > 0u) {
        InterlockedMin(s_row_lo[ridx], my_lo);
        InterlockedMax(s_row_hi[ridx], my_hi);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    if (ridx < num_rows) {
      uint lo = s_row_lo[ridx], hi = s_row_hi[ridx];
      [loop] for (uint bit = 0u; bit < 32u; ++bit) {
        if (!WaveActiveAnyTrue(lo < hi)) break;
        uint mid = lo + ((hi - lo) >> 1u);
        uint le = 0u;
        if (lo < hi) {
          if (vn > 0u && v0 <= mid) le++;
          if (vn > 1u && v1 <= mid) le++;
          if (vn > 2u && v2 <= mid) le++;
          if (vn > 3u && v3 <= mid) le++;
          if (vn > 4u && v4 <= mid) le++;
          if (vn > 5u && v5 <= mid) le++;
          if (vn > 6u && v6 <= mid) le++;
          if (vn > 7u && v7 <= mid) le++;
          if (vn > 8u && v8 <= mid) le++;
        }
        uint psum = WavePrefixSum(le) + le;
        uint lowerSum = WaveReadLaneAt(psum, 15u);
        uint tot = WaveReadLaneAt(psum, half_hi) - lowerSum * uint(is_upper);
        if (lo < hi) { if (tot > rank_col) hi = mid; else lo = mid + 1u; }
      }
      if (lane16 == 0u) s_rows[y_start + ridx] = asfloat(lo);
    }
    GroupMemoryBarrierWithGroupSync();
  } else {
    for (uint r = lane; r < num_rows; r += 512u) {
      uint y = y_start + r;
      uint lo = 0xFFFFFFFFu, hi = 0u;
      for (uint x = 0u; x < tw; ++x) {
        uint v = StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z);
        lo = min(lo, v); hi = max(hi, v);
      }
      [loop] for (uint bit = 0u; bit < 32u; ++bit) {
        if (lo >= hi) break;
        uint mid = lo + ((hi - lo) >> 1u);
        uint le = 0u;
        for (uint x = 0u; x < tw; ++x) {
          if (StandFloatToOrder(tiles_tex.Load(int3(x, y, 0)).z) <= mid) le++;
        }
        if (le > rank_col) hi = mid; else lo = mid + 1u;
      }
      s_rows[y] = asfloat(lo);
    }
    GroupMemoryBarrierWithGroupSync();
  }

  if (!lane) {
    float umax = 1e-7f;
    for (uint y = y0; y < th; ++y) umax = max(umax, s_rows[y]);
    s_fit_v.x = umax;
  }
  GroupMemoryBarrierWithGroupSync();
  const float unit = s_fit_v.x;
  const float inv_unit = 1.f / unit;

  float3 fit = float3(0.f, 0.f, 0.f);
  const uint y_bot = uint(max(int(0.75f * float(th)) - 1, 0));
  const uint y_mid = uint(max(int(0.20f * float(th)) - 1, 0));
  const uint wlane_r = lane & 31u;
  const uint wid_r = lane >> 5u;
  // Load tiles_tex.z once into 25 scalar registers for all 6 IRLS rounds + z_hit (5x fewer texture loads!).
  float lo_c[5][5];
  [unroll] for (uint ri = 0u; ri < 5u; ++ri) {
    uint ty = y_mid + wid_r + ri * 16u;
    [unroll] for (uint ci = 0u; ci < 5u; ++ci) {
      uint tx = wlane_r + ci * 32u;
      lo_c[ri][ci] = (ty < th && tx < tw) ? tiles_tex.Load(int3(tx, ty, 0)).z : 0.f;
    }
  }
  [loop] for (uint iter = 0u; iter < 6u; ++iter) {
    float m00 = 0.f, m01 = 0.f, m02 = 0.f, m11 = 0.f, m12 = 0.f, m22 = 0.f;
    float r0 = 0.f, r1 = 0.f, r2 = 0.f;
    const float y_thresh = (iter < 3u) ? 0.25f : -0.3f;
    const float inv_sig = (iter < 2u) ? (1.f / 0.25f) : (1.f / 0.06f);
    [unroll] for (uint ri = 0u; ri < 5u; ++ri) {
      uint ty = y_mid + wid_r + ri * 16u;
      if (ty >= th) break;
      float y = (float(ty) + 0.5f) * inv_th - 0.5f;
      if (y <= y_thresh) continue;
      float row_b = (iter == 0u) ? s_rows[ty] : (fit.x + fit.z * y);
      [unroll] for (uint ci = 0u; ci < 5u; ++ci) {
        uint tx = wlane_r + ci * 32u;
        if (tx >= tw) break;
        float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
        float lo = lo_c[ri][ci];
        float base = (iter == 0u) ? row_b : (row_b + fit.y * x);
        float ref = max(base, 0.06f * unit);
        float inv_ref = rcp(ref);
        float d = ((lo - base) * inv_ref) * inv_sig;
        if (abs(d) > 4.5f) continue;
        float inv_ref_n = unit * inv_ref;
        float w = exp2(-d * d * 1.44269504f) * (inv_ref_n * inv_ref_n);
        float lo_n = lo * inv_unit;
        m00 += w; m01 += w * x; m02 += w * y;
        m11 += w * x * x; m12 += w * x * y; m22 += w * y * y;
        r0 += w * lo_n; r1 += w * x * lo_n; r2 += w * y * lo_n;
      }
    }
    StandReduce9(lane, m00, m01, m02, m11, m12, m22, r0, r1, r2);
    if (!lane) {
      float3 solved = StandSolveSym3x3(s_red[0][0] + 1e-6f, s_red[0][1], s_red[0][2],
                                       s_red[0][3] + 1e-6f, s_red[0][4], s_red[0][5] + 1e-6f,
                                       s_red[0][6], s_red[0][7], s_red[0][8]);
      s_fit_v.xyz = solved * unit;
    }
    GroupMemoryBarrierWithGroupSync();
    fit = s_fit_v.xyz;
  }

  float z_hit = 0.f, z_tot = 0.f;
  [unroll] for (uint ri = 0u; ri < 5u; ++ri) {
    uint ty = y_mid + wid_r + ri * 16u;
    if (ty >= th) break;
    float y = (float(ty) + 0.5f) * inv_th - 0.5f;
    if (y <= 0.25f) continue;
    float row_b = fit.x + fit.z * y;
    [unroll] for (uint ci = 0u; ci < 5u; ++ci) {
      uint tx = wlane_r + ci * 32u;
      if (tx >= tw) break;
      float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
      float lo = lo_c[ri][ci];
      float base = row_b + fit.y * x;
      z_tot += 1.f;
      if (abs(lo - base) < 0.06f * max(base, 0.06f * unit)) z_hit += 1.f;
    }
  }
  StandReduce9(lane, z_hit, z_tot, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f);
  float trust = (s_red[0][1] > 0.f) ? (s_red[0][0] / s_red[0][1]) : 0.f;
  float3 g = (fit.z > 0.1f * unit && trust > 0.2f) ? fit : float3(0.f, 0.f, 0.f);

  uint min_r = s_bounds[0], max_r = s_bounds[1], min_c = s_bounds[2], max_c = s_bounds[3];
  uint box_y0 = (min_r > 0u) ? (min_r - 1u) : 0u;
  uint box_x0 = (min_c > 0u) ? (min_c - 1u) : 0u;
  uint box_x1 = min(max_c + 1u, tw - 1u);
  float step = CALIBRA_PERSON_STEP * clamp(float(max_r - min_r + 1u) * 1.3f, 26.f, 80.f);
  float slab_lim = max(CALIBRA_PERSON_SLAB * step, 0.3f);

  if(fill) {
    med_l=level;
    slab_lim=.3f;
    step=CALIBRA_PERSON_STEP*clamp((extent.x+extent.y)*1.3f,26.f,80.f);
    box_y0=uint(clamp(floor(box.y)+1,0.f,float(th)));
    box_x0=uint(clamp(floor(box.x)+1,0.f,float(tw)));
    box_x1=uint(clamp(ceil(box.z)-1,0.f,float(tw-1)));
  }
  if (is_w32) {
    const uint bw0 = box_x0 >> 5u;
    const uint bw1 = box_x1 >> 5u;
    for (uint ty = box_y0 + wid_r; ty < th; ty += 16u) {
      float y = (float(ty) + 0.5f) * inv_th - 0.5f;
      float gy_term = g.x + g.z * y;
      for (uint w = bw0; w <= bw1; ++w) {
        uint tx = w * 32u + wlane_r;
        float4 t = (tx < tw) ? tiles_tex.Load(int3(tx, ty, 0)) : float4(0.f, 0.f, 0.f, -99.f);
        float l = t.w;
        bool in_box = (tx >= box_x0 && tx <= box_x1 && tx < tw);
        float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
        float r = 1.f - max(gy_term + g.y * x, 0.f) / max(t.x, 1e-7f);
        bool is_ok = (!fill || ty<box.w) && in_box && (abs(l - med_l) < slab_lim) && (r > CALIBRA_PERSON_FOOT) && (t.y > CALIBRA_PERSON_SOLID);
        float next_l = WaveReadLaneAt(l, min(wlane_r + 1u, 31u));
        if (wlane_r == 31u && is_ok && tx + 1u <= box_x1 && tx + 1u < tw) next_l = tiles_tex.Load(int3(tx + 1u, ty, 0)).w;
        bool side_ok = is_ok && (tx + 1u <= box_x1 && tx + 1u < tw) && (abs(next_l - l) < step);
        bool down_ok = is_ok && (ty + 1u < th) && (abs(tiles_tex.Load(int3(tx, ty + 1u, 0)).w - l) < step);
        uint ok_w = WaveActiveBallot(is_ok).x;
        uint side_w = WaveActiveBallot(side_ok).x;
        uint down_w = WaveActiveBallot(down_ok).x;
        if (!wlane_r) {
          s_ok[ty][w] = ok_w;
          s_side[ty][w] = side_w;
          s_down[ty][w] = down_w;
        }
      }
    }
  } else {
    for (uint wi = lane; wi < nwords; wi += 512u) {
      uint ty = wi / STAND_ROW_WORDS, w = wi - ty * STAND_ROW_WORDS;
      uint tx_base = w * 32u, ok_w = 0u, side_w = 0u, down_w = 0u;
      if (ty >= box_y0 && tx_base < tw && tx_base <= box_x1 && tx_base + 31u >= box_x0) {
        float y = (float(ty) + 0.5f) * inv_th - 0.5f;
        uint x_lo = max(tx_base, box_x0), x_hi = min(min(tx_base + 32u, tw), box_x1 + 1u);
        float prev_l = 0.f; bool prev_ok = false;
        for (uint tx = x_lo; tx < x_hi; ++tx) {
          uint bit = 1u << (tx - tx_base);
          float4 t = tiles_tex.Load(int3(tx, ty, 0));
          float l = t.w;
          float x = (float(tx) + 0.5f) * inv_tw - 0.5f;
          float r = 1.f - max(g.x + g.y * x + g.z * y, 0.f) / max(t.x, 1e-7f);
          bool is_ok = (!fill || ty<box.w) && (abs(l - med_l) < slab_lim && r > CALIBRA_PERSON_FOOT && t.y > CALIBRA_PERSON_SOLID);
          if (is_ok) {
            ok_w |= bit;
            if (tx > x_lo && prev_ok && abs(l - prev_l) < step) side_w |= (bit >> 1u);
            if (ty + 1u < th && abs(tiles_tex.Load(int3(tx, ty + 1u, 0)).w - l) < step) down_w |= bit;
          }
          prev_l = l; prev_ok = is_ok;
        }
        if (prev_ok && x_hi == tx_base + 32u && x_hi <= box_x1 && x_hi < tw &&
            abs(tiles_tex.Load(int3(x_hi, ty, 0)).w - prev_l) < step) side_w |= 0x80000000u;
      }
      s_ok[ty][w] = ok_w; s_side[ty][w] = side_w; s_down[ty][w] = down_w;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (lane < th) {
    [unroll] for (uint w = 0u; w < STAND_ROW_WORDS; ++w) s_m[lane][w] &= s_ok[lane][w];
  }
  GroupMemoryBarrierWithGroupSync();

  if(fill && lane<th) {
    uint count=0;
    [unroll] for(uint w=0;w<5;++w) count+=countbits(s_m[lane][w]);
    InterlockedAdd(s_bounds[5],count);
  }
  GroupMemoryBarrierWithGroupSync();
  uint seeds=s_bounds[5];
  GroupMemoryBarrierWithGroupSync();
  if(!lane) s_bounds[5]=0;
  GroupMemoryBarrierWithGroupSync();
  [loop] for (uint round = 0u; round < 8u; ++round) {
    if (!lane) s_stand_chg = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (lane >= box_y0 && lane < th) {
      uint y = lane, diff = 0u, carry = 0u;
      [unroll] for (uint w = 0u; w < STAND_ROW_WORDS; ++w) {
        uint orig = s_m[y][w], a = s_ok[y][w], sd = s_side[y][w];
        uint m = StandPropLeft32(orig | (carry & a), sd, a);
        carry = ((m & sd) >> 31u) & 1u;
        s_m[y][w] = m;
        diff |= (m ^ orig);
      }
      carry = 0u;
      [unroll] for (int w2 = int(STAND_ROW_WORDS) - 1; w2 >= 0; --w2) {
        uint orig = s_m[y][w2], a = s_ok[y][w2], sd = s_side[y][w2];
        uint m = StandPropRight32(orig | ((carry << 31u) & sd & a), sd, a);
        carry = m & 1u;
        s_m[y][w2] = m;
        diff |= (m ^ orig);
      }
      if (diff != 0u) InterlockedOr(s_stand_chg, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    // 6-slice parallel vertical propagation.
    {
      const uint s = lane / STAND_ROW_WORDS;
      const uint w = lane - s * STAND_ROW_WORDS;
      const uint sy0 = s * 16u;
      const uint sy1 = min(sy0 + 16u, th);

      if (lane < 30u && sy0 < sy1) {
        uint m_cur = s_m[sy0][w], thru = 0xFFFFFFFFu, vdiff = 0u;
        [loop] for (uint y = sy0 + 1u; y < sy1; ++y) {
          uint e = s_down[y - 1u][w] & s_ok[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (sy0 > 0u) ? (s_down[sy0 - 1u][w] & s_ok[sy0][w]) : 0u;
        s_vexit[s][w] = m_cur; s_vthru[s][w] = thru & entry_e; s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_stand_chg, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < STAND_ROW_WORDS) {
        uint carry = s_vexit[0][lane];
        [loop] for (uint si = 1u; si < 6u; ++si) {
          if (si * 16u >= th) break;
          s_vcarry[si][lane] = carry & s_ventry[si][lane];
          carry = s_vexit[si][lane] | (carry & s_vthru[si][lane]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && s > 0u && sy0 < sy1) {
        uint c = s_vcarry[s][w], vdiff = 0u;
        [loop] for (uint y = sy0; y < sy1 && c != 0u; ++y) {
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (y + 1u < sy1) c &= (s_down[y][w] & s_ok[y + 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_stand_chg, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && sy0 < sy1) {
        uint m_cur = s_m[sy1 - 1u][w], thru = 0xFFFFFFFFu, vdiff = 0u;
        [loop] for (int iy = int(sy1) - 2; iy >= int(sy0); --iy) {
          uint y = uint(iy);
          uint e = s_down[y][w] & s_ok[y][w];
          uint old_m = s_m[y][w];
          m_cur = old_m | (m_cur & e);
          if (m_cur != old_m) { s_m[y][w] = m_cur; vdiff = 1u; }
          thru &= e;
        }
        uint entry_e = (sy1 < th) ? (s_down[sy1 - 1u][w] & s_ok[sy1 - 1u][w]) : 0u;
        s_vexit[s][w] = m_cur; s_vthru[s][w] = thru & entry_e; s_ventry[s][w] = entry_e;
        if (vdiff != 0u) InterlockedOr(s_stand_chg, 1u);
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < STAND_ROW_WORDS) {
        uint ns = (th + 15u) >> 4u;
        uint carry = s_vexit[ns - 1u][lane];
        [loop] for (int is = int(ns) - 2; is >= 0; --is) {
          uint si = uint(is);
          s_vcarry[si][lane] = carry & s_ventry[si][lane];
          carry = s_vexit[si][lane] | (carry & s_vthru[si][lane]);
        }
      }
      GroupMemoryBarrierWithGroupSync();

      if (lane < 30u && sy1 < th && sy0 < sy1) {
        uint c = s_vcarry[s][w], vdiff = 0u;
        [loop] for (int iy = int(sy1) - 1; iy >= int(sy0) && c != 0u; --iy) {
          uint y = uint(iy);
          uint old_m = s_m[y][w];
          uint nxt = old_m | c;
          if (nxt != old_m) { s_m[y][w] = nxt; vdiff = 1u; }
          if (iy > int(sy0)) c &= (s_down[y - 1u][w] & s_ok[y - 1u][w]);
        }
        if (vdiff != 0u) InterlockedOr(s_stand_chg, 1u);
      }
    }
    GroupMemoryBarrierWithGroupSync();
    const bool grew = (s_stand_chg != 0u);
    GroupMemoryBarrierWithGroupSync();
    if (!grew) break;
  }

  uint local_big = 0u;
  if (lane < th) {
    [unroll] for (uint w = 0u; w < STAND_ROW_WORDS; ++w) local_big += countbits(s_m[lane][w]);
  }
  uint w_big = WaveActiveSum(local_big);
  if (WaveIsFirstLane() && w_big > 0u) InterlockedAdd(s_bounds[5], w_big);
  GroupMemoryBarrierWithGroupSync();

  uint big_sum = s_bounds[5];
  bool valid = fill ? seeds>=3 : (big_sum>=6 && big_sum<=5*m_sum);
  float2 mid=0;
  float4 bounds=0;
  if(valid && (mode==2 || mode==4)) bounds=MeasureBody(lane,th,tw,mid);
  if(mode==2 && !(valid && big_sum>.5f*shape.w*scale*scale && bounds.x+bounds.y>.7f*(shape.x+shape.y)*scale)) {
    uint next_mode=uint(path.z);
    if(next_mode==4u) path.x=0.f;
    else if(next_mode==5u) { path.x+=clamp(frame_seconds,0.f,0.1f); next_mode=0u; }
    mode=next_mode;
    GroupMemoryBarrierWithGroupSync();
    continue;
  }
  GroupMemoryBarrierWithGroupSync();
  if (!lane) {
    stand_state[uint2(0, 0)] = float4(valid, step, CALIBRA_PERSON_LOW, mode);
    stand_state[uint2(2,0)]=box;
    path.y=mode;
    if(valid && mode==2) {
      prior_tex[uint2(0,0)]=float4(1,0,0,.4f);
      prior_tex[uint2(1,0)]=float4(meta.xy,level,0);
      float4 proof=prior_tex[uint2(3,0)];
      prior_tex[uint2(3,0)]=float4(1,proof.y,1,proof.w);
      prior_tex[uint2(4,0)]=float4(home.xy,1,0);
      prior_tex[uint2(5,0)]=shape;
      path.w=1;
    } else if(valid && mode==3) {
      float4 state=prior_tex[uint2(0,0)];
      prior_tex[uint2(0,0)]=float4(state.xy,0,state.w);
      prior_tex[uint2(1,0)]=float4(meta.xyz,0);
      prior_tex[uint2(4,0)]=float4(pos.xyz,0);
    } else if(valid && mode==4 && big_sum>=.6f*shape.w*scale*scale) {
      prior_tex[uint2(4,0)]=float4(mid*tile_size,pos.zw);
    }
    prior_tex[uint2(6,0)]=path;
    stand_state[uint2(1, 0)] = float4(g, 0.f);
  }
  if (valid) {
    for (uint i = lane; i < CALIBRA_PERSON_MAX_TH * STAND_ROW_WORDS; i += 512u) {
      uint y = i / STAND_ROW_WORDS, w = i % STAND_ROW_WORDS;
      tile_bits_out[uint2(w, y)] = (y < th) ? s_m[y][w] : 0u;
    }
  }
  return;
  }
}
#elif CALIBRA_PERSON_PASS == 35
RWTexture2D<uint> hi_bits_out : register(u2);
groupshared uint hiRows[16];
// Fallback 1 paint + nested close(r=1) + merge p=max(p, 0.49) + recompute close(p>=0.25).
// Uniform tile_bits pre-check skips empty groups with zero pixel work.
Texture2D<float> depth_texture : register(t0);
Texture2D<float4> tiles_tex : register(t1);
Texture2D<uint> tile_bits_tex : register(t2);
Texture2D<float4> stand_state : register(t3);
Texture2D<float> stand_buf : register(t4);
RWTexture2D<float> cur_p_out : register(u0);     // R16F
RWTexture2D<float> pixel_closed : register(u1);  // R8_UNORM

groupshared uint s_raw[24][24];
groupshared uint s_dil[22][22];
groupshared uint s_raw2[20][20];
groupshared uint s_dil2[18][18];
groupshared float s_ref[8][8];
groupshared uint s_any_raw;
groupshared uint s_any_bits;

float ComputeStandRef(uint tx, uint ty) {
  float acc = 0.f, cnt = 0.f;
  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    int ny = int(ty) + dy;
    if (ny < 0 || ny >= int(tile_height)) continue;
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      int nx = int(tx) + dx;
      if (nx < 0 || nx >= int(tile_width)) continue;
      uint word = tile_bits_tex.Load(int3(uint(nx) >> 5u, ny, 0));
      if (((word >> (uint(nx) & 31u)) & 1u) == 0u) continue;
      float wt = (dx == 0 && dy == 0) ? 1.f : 0.25f;
      acc += wt * tiles_tex.Load(int3(nx, ny, 0)).x;
      cnt += wt;
    }
  }
  return (cnt > 0.f) ? log2(max(acc / max(cnt, 1e-9f), 1e-7f)) : -99.f;
}

float ReadStandQ(int2 p) {
  float d = depth_texture.Load(int3(int2(depth_x, depth_y) + p, 0));
  if (!isfinite(d)) return 0.f;
  return max(((flags & CALIBRA_PERSON_FLAG_INVERTED) != 0u) ? d : (1.f - d), 0.f);
}

uint EvalStandPaint(int2 p, uint max_w, uint max_h, uint tx0, uint ty0, bool use_cache,
                    float3 g, float step, float low_r) {
  if (p.x < 0 || p.y < 0 || uint(p.x) >= max_w || uint(p.y) >= max_h) return 0u;
  uint tx = (tile_size == 12u) ? (uint(p.x) / 12u) : (uint(p.x) / tile_size);
  uint ty = (tile_size == 12u) ? (uint(p.y) / 12u) : (uint(p.y) / tile_size);
  float log_ref = use_cache ? s_ref[ty - ty0][tx - tx0] : ComputeStandRef(tx, ty);
  if (log_ref < -50.f) return 0u;
  float q = ReadStandQ(p);
  float x = (float(p.x) + 0.5f) / float(max_w) - 0.5f;
  float y = (float(p.y) + 0.5f) / float(max_h) - 0.5f;
  float r = 1.f - max(g.x + g.y * x + g.z * y, 0.f) / max(q, 1e-7f);
  if (r <= CALIBRA_PERSON_FOOT) return 0u;
  float thresh = ((r > low_r) ? CALIBRA_PERSON_PIXEL : CALIBRA_PERSON_PIXEL_LOW) * step;
  float diff = abs(log2(max(q, 1e-7f)) - log_ref);
  return (diff < thresh) ? 1u : 0u;
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint flat : SV_GroupIndex) {
  float4 st0 = stand_state.Load(int3(0, 0, 0));
  if (st0.x < 0.5f) return;
  uint mode=uint(st0.w);
  float4 box=stand_state[uint2(2,0)];
  if(flat<16) hiRows[flat]=0;

  int2 origin24 = int2(gid.xy * 16u) - int2(4, 4);
  const uint tx0 = (tile_size == 12u) ? (uint(max(origin24.x, 0)) / 12u) : (uint(max(origin24.x, 0)) / tile_size);
  const uint ty0 = (tile_size == 12u) ? (uint(max(origin24.y, 0)) / 12u) : (uint(max(origin24.y, 0)) / tile_size);
  const uint tx1 = min((tile_size == 12u) ? (uint(max(origin24.x + 23, 0)) / 12u) : (uint(max(origin24.x + 23, 0)) / tile_size), tile_width - 1u);
  const uint ty1 = min((tile_size == 12u) ? (uint(max(origin24.y + 23, 0)) / 12u) : (uint(max(origin24.y + 23, 0)) / tile_size), tile_height - 1u);
  if (!flat) {
    const uint ex0 = (tx0 > 0u) ? (tx0 - 1u) : 0u;
    const uint ey0 = (ty0 > 0u) ? (ty0 - 1u) : 0u;
    const uint ex1 = min(tx1 + 1u, tile_width - 1u);
    const uint ey1 = min(ty1 + 1u, tile_height - 1u);
    const uint w0 = ex0 >> 5u;
    const uint w1 = ex1 >> 5u;
    uint ab = 0u;
    for (uint ty = ey0; ty <= ey1; ++ty) {
      for (uint w = w0; w <= w1; ++w) {
        uint lo_b = (w == w0) ? (ex0 & 31u) : 0u;
        uint hi_b = (w == w1) ? (ex1 & 31u) : 31u;
        uint span = hi_b - lo_b + 1u;
        uint mask = (span >= 32u) ? 0xFFFFFFFFu : (((1u << span) - 1u) << lo_b);
        ab |= (tile_bits_tex.Load(int3(w, ty, 0)) & mask);
      }
    }
    s_any_bits = ab;
    s_any_raw = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (s_any_bits == 0u && mode!=2) return;

  const uint nx = tx1 - tx0 + 1u;
  const uint ny = ty1 - ty0 + 1u;
  const bool use_cache = (nx <= 8u && ny <= 8u);
  if (use_cache) {
    if (flat < nx * ny) {
      uint ly = flat / nx;
      uint lx = flat - ly * nx;
      s_ref[ly][lx] = ComputeStandRef(tx0 + lx, ty0 + ly);
    }
    GroupMemoryBarrierWithGroupSync();
  }

  float step = st0.y;
  float low_r = st0.z;
  float3 g = stand_state.Load(int3(1, 0, 0)).xyz;
  uint max_w = tile_width * tile_size;
  uint max_h = tile_height * tile_size;

  bool any_raw = false;
  for (uint idx = flat; idx < 576u; idx += 256u) {
    uint ly = idx / 24u;
    uint lx = idx - ly * 24u;
    uint b = EvalStandPaint(origin24 + int2(int(lx), int(ly)), max_w, max_h, tx0, ty0, use_cache, g, step, low_r);
    s_raw[ly][lx] = b;
    if (b != 0u) any_raw = true;
  }
  if (WaveActiveAnyTrue(any_raw) && WaveIsFirstLane()) InterlockedOr(s_any_raw, 1u);
  GroupMemoryBarrierWithGroupSync();
  if (s_any_raw == 0u && mode!=2) return;

  for (uint idx = flat; idx < 484u; idx += 256u) {
    uint ly = idx / 22u;
    uint lx = idx - ly * 22u;
    uint ry = ly + 1u, rx = lx + 1u;
    s_dil[ly][lx] = s_raw[ry][rx] | s_raw[ry - 1u][rx] | s_raw[ry + 1u][rx] | s_raw[ry][rx - 1u] | s_raw[ry][rx + 1u];
  }
  GroupMemoryBarrierWithGroupSync();

  int2 origin20 = int2(gid.xy * 16u) - int2(2, 2);
  for (uint idx = flat; idx < 400u; idx += 256u) {
    uint ly = idx / 20u;
    uint lx = idx - ly * 20u;
    int2 q = origin20 + int2(int(lx), int(ly));
    uint bit = 0u;
    if (q.x >= 0 && q.y >= 0 && q.x < int(depth_width) && q.y < int(depth_height)) {
      uint dy = ly + 1u, dx = lx + 1u;
      uint c = s_dil[dy][dx];
      uint u = (q.y > 0) ? s_dil[dy - 1u][dx] : 1u;
      uint d = (q.y + 1 < int(depth_height)) ? s_dil[dy + 1u][dx] : 1u;
      uint l = (q.x > 0) ? s_dil[dy][dx - 1u] : 1u;
      uint r = (q.x + 1 < int(depth_width)) ? s_dil[dy][dx + 1u] : 1u;
      bool stand_on = ((c & u & d & l & r) != 0u);
      float sb = stand_buf.Load(int3(q, 0));
      float p_old = (sb < -0.5f) ? (-1.f - sb) : sb;
      float2 tile=float2(uint2(q)/tile_size);
      if(mode!=1) stand_on=stand_on && all(tile>box.xy) && all(tile<box.zw) && all(tile<float2(tile_width,tile_height));
      float p_new=mode==2?float(stand_on):(stand_on?max(p_old,mode==1?.49f:(mode==3?1.f:.8f)):p_old);
      if (lx >= 2u && lx < 18u && ly >= 2u && ly < 18u) {
        cur_p_out[uint2(q)] = p_new;
        if(p_new>.5f) InterlockedOr(hiRows[ly-2],1u<<(lx-2));
      }
      bit = (p_new >= 0.25f) ? 1u : 0u;
    }
    s_raw2[ly][lx] = bit;
  }
  GroupMemoryBarrierWithGroupSync();

  for (uint idx = flat; idx < 324u; idx += 256u) {
    uint ly = idx / 18u;
    uint lx = idx - ly * 18u;
    uint ry = ly + 1u, rx = lx + 1u;
    s_dil2[ly][lx] = s_raw2[ry][rx] | s_raw2[ry - 1u][rx] | s_raw2[ry + 1u][rx] | s_raw2[ry][rx - 1u] | s_raw2[ry][rx + 1u];
  }
  GroupMemoryBarrierWithGroupSync();

  if(flat<16 && gid.y*16+flat<depth_height)
    hi_bits_out[uint2(gid.x,gid.y*16+flat)]=hiRows[flat];
  uint2 out_p = gid.xy * 16u + gtid.xy;
  if (out_p.x < depth_width && out_p.y < depth_height) {
    uint dy = gtid.y + 1u, dx = gtid.x + 1u;
    uint c = s_dil2[dy][dx];
    uint u = (out_p.y > 0u) ? s_dil2[dy - 1u][dx] : 1u;
    uint d = (out_p.y + 1u < depth_height) ? s_dil2[dy + 1u][dx] : 1u;
    uint l = (out_p.x > 0u) ? s_dil2[dy][dx - 1u] : 1u;
    uint r = (out_p.x + 1u < depth_width) ? s_dil2[dy][dx + 1u] : 1u;
    pixel_closed[out_p] = ((c & u & d & l & r) != 0u) ? 1.f : 0.f;
  }
}

#elif CALIBRA_PERSON_PASS == 39 || CALIBRA_PERSON_PASS == 51
#if CALIBRA_PERSON_PASS == 51
Texture2D<float4> many_plane : register(t2);
#define extra2 (many_plane[uint2(0,0)].w * tile_size / depth_height)
#endif
// One group computes the hero's frame-wide mean and the local mean for each occupied cell.
Texture2D<float4> people_reduce_tex : register(t0);
#if CALIBRA_PERSON_PASS == 39
Texture2D<float2> hero_reduce_tex : register(t1);
RWTexture2D<float> mean_out : register(u0);
#endif
RWTexture2D<float4> near_out : register(u1);

static const uint CACHED_CELLS = 40u * 25u;
groupshared float3 cells[CACHED_CELLS];
#if CALIBRA_PERSON_PASS == 39
groupshared float2 hero_sums[64];
#endif

float3 ReadCell(uint2 at) {
  const float3 v = people_reduce_tex.Load(int3(at, 0)).xyz;
  return float3(v.xy, v.z / max(v.y, 1e-6f));
}

[numthreads(256, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  const uint count = extra0 * extra1;
#if CALIBRA_PERSON_PASS == 39
  float2 hero = 0.f;
#endif
  for (uint idx = lane; idx < count; idx += 256u) {
    const uint2 at = uint2(idx % extra0, idx / extra0);
    if (idx < CACHED_CELLS) cells[idx] = ReadCell(at);
#if CALIBRA_PERSON_PASS == 39
    hero += hero_reduce_tex.Load(int3(at, 0));
#endif
  }
#if CALIBRA_PERSON_PASS == 39
  const uint wave_size = WaveGetLaneCount();
  const float2 hero_wave = WaveActiveSum(hero);
  if (WaveIsFirstLane()) hero_sums[lane / wave_size] = hero_wave;
#endif
  GroupMemoryBarrierWithGroupSync();

#if CALIBRA_PERSON_PASS == 39
  if (lane == 0u) {
    float2 sum = 0.f;
    for (uint w = 0u; w < 256u / wave_size; ++w) sum += hero_sums[w];
    const float mean = sum.y > 1e-4f ? sum.x / sum.y : 0.f;
    mean_out[uint2(0, 0)] = isfinite(mean) ? mean : 0.f;
  }
#endif
  for (uint idx = lane; idx < count; idx += 256u) {
    const uint2 at = uint2(idx % extra0, idx / extra0);
    const float3 own = idx < CACHED_CELLS ? cells[idx] : ReadCell(at);
    float2 sum = 0.f;
    if (own.y > 0.f) {
      const float radius = clamp(.3f * extra2 * exp2(own.z) * float(canvas_height) / 64.f, .5f, 30.f);
      const float inv_r2 = 1.f / (radius * radius);
      for (uint n = 0u; n < count; ++n) {
        const uint2 near_at = uint2(n % extra0, n / extra0);
        const float3 cell = n < CACHED_CELLS ? cells[n] : ReadCell(near_at);
        if (cell.y <= 0.f) continue;
        const float2 xy = float2(near_at) - float2(at);
        const float dz = (cell.z - own.z) / .35f;
        sum += exp(-dot(xy, xy) * inv_r2 - dz * dz) * cell.xy;
      }
    }
    near_out[at] = float4(own.y > 0.f ? sum.x / sum.y : 0.f, own.z, own.y, 0.f);
  }
}

#elif CALIBRA_PERSON_PASS >= 41 && CALIBRA_PERSON_PASS <= 49
#define W depth_width
#define H depth_height
#define T tile_size
#define N tile_width
#define M tile_height
// Keep close-to-threshold idle times without a 64-bit atomic sum.
static const float MANY_AGE_SCALE = 268435456.f;
static const uint MANY_AGE_SPLIT = 65536u;
#if CALIBRA_PERSON_PASS == 41 || CALIBRA_PERSON_PASS == 43 || CALIBRA_PERSON_PASS == 49
Texture2D<float> manyDepth:register(t0);
float SampleDepth(uint2 p) {
  float z=manyDepth[p+uint2(depth_x,depth_y)];
  return isfinite(z)?max(0.f,(flags&CALIBRA_PERSON_FLAG_INVERTED)?z:1.f-z):0;
}
#if CALIBRA_PERSON_PASS != 41
Texture2D<uint2> movingFlags:register(t1);
Texture2D<uint> movingSupport:register(t4);
bool Firm(uint2 p) {return (movingFlags[p].x&1)!=0&&movingSupport[p]>=7;}
#endif
#endif
#define HEAD [numthreads(8,8,1)] void main(uint2 p:SV_DispatchThreadID)
#define SMALL if(p.x>=N||p.y>=M)return;
uint id(uint2 p){return p.y*N+p.x;}
uint2 xy(uint a){return uint2(a%N,a/N);}
#if CALIBRA_PERSON_PASS >= 43 && CALIBRA_PERSON_PASS != 45 && CALIBRA_PERSON_PASS != 46
Texture2D<float4> groundInfo:register(t3);
#define g groundInfo[uint2(0,0)].xyz
#define tall groundInfo[uint2(0,0)].w
#endif
#if CALIBRA_PERSON_PASS == 41
Texture2D<float> primary:register(t1);
RWTexture2D<float> low:register(u0);
RWTexture2D<float2> rows:register(u1);
groupshared float value[144];
groupshared uint found;
[numthreads(256,1,1)]
void main(uint3 gid:SV_GroupID,uint lane:SV_GroupIndex){
 uint2 p=uint2(lane,gid.x);
 if(!lane)found=0;
 GroupMemoryBarrierWithGroupSync();
 if(lane<N){
   float z=1e30;uint n=0;
   [unroll]for(uint y=1;y<10;y+=2)[unroll]for(uint x=1;x<10;x+=2){
     uint2 at=min(p*T+uint2(x,y)*T/10,uint2(W,H)-1);
     z=min(z,SampleDepth(at));n+=primary[at]>.5;
   }
   value[lane]=z;low[p]=z;if(n>=8)InterlockedOr(found,1);
 }
 GroupMemoryBarrierWithGroupSync();
 if(lane<N){
   uint k=0;
   for(uint i=0;i<N;i++) k+=value[i]<value[lane]||(value[i]==value[lane]&&i<lane);
   if(k==35*N/100)rows[uint2(gid.x,0)]=float2(value[lane],found);
 }
}
#elif CALIBRA_PERSON_PASS == 42
Texture2D<float> low:register(t0);
Texture2D<float2> rows:register(t1);
RWTexture2D<float4> plane:register(u0);
Texture2D<float4> priorData:register(t2);
groupshared float3 acc[128][3];
groupshared float3 fit;
groupshared float scale,person;
[numthreads(512,1,1)]
void main(uint lane:SV_GroupIndex){
 if(!lane){
   float u=1e-7;uint head=M,toe=0;
   for(uint j=0;j<M;j++){
     float2 v=rows[uint2(j,0)];
     if(j>=3*M/4)u=max(u,v.x);
     if(v.y>0){head=min(head,j);toe=max(toe,j);}
   }
   float level=priorData[uint2(1,0)].z;
   float priorTall=dot(priorData[uint2(5,0)].xy,1.f.xx)/T;
   scale=u;person=head==M||level < -30?0:(priorTall>0?priorTall:(toe-head+1)*exp2(-level));fit=0;
 }
 GroupMemoryBarrierWithGroupSync();
 uint nw=512/WaveGetLaneCount(),wi=lane/WaveGetLaneCount();
 [loop]for(uint it=0;it<=6;it++){
   float3 a=0,b=0,c=0;
   for(uint i=lane;i<N*M;i+=512){
     uint2 p=xy(i);float2 uv=(float2(p)+.5)/float2(N,M)-.5;
     float z=low[p],base=it?dot(fit,float3(1,uv)):rows[uint2(p.y,0)].x;
     float refv=max(base,.06*scale);
     if(it==6){if(uv.y>.25){a.x+=abs(z-base)<.06*refv;a.y++;}}
     else if(uv.y>(it<3?.25:-.3)){
       float diff=(z-base)/refv/(it<2?.25:.06);
       float w=exp(-diff*diff)/(refv*refv);
       float3 v=float3(1,uv);
       a+=w*v;b+=w*float3(uv.x*uv.x,uv.x*uv.y,uv.y*uv.y);
       c+=w*(it ? z-base : z)*v;
     }
   }
   a=WaveActiveSum(a);b=WaveActiveSum(b);c=WaveActiveSum(c);
   if(WaveIsFirstLane()){acc[wi][0]=a;acc[wi][1]=b;acc[wi][2]=c;}
   GroupMemoryBarrierWithGroupSync();
   if(!lane){
     a=0;b=0;c=0;
     for(uint k=0;k<nw;k++){a+=acc[k][0];b+=acc[k][1];c+=acc[k][2];}
     if(it==6)plane[uint2(0,0)]=float4((fit.z>.1*scale&&a.x>.2*a.y)?fit:0,person);
     else{
       float eps=1e-6/(scale*scale);a.x+=eps;b.xz+=eps;
       // After the initial fit, solve for the residual with the same regularizer.
       c-=eps*fit;
       float3 r=float3(a.y,b.xy),s=float3(a.z,b.yz);
       float det=dot(a,cross(r,s));
       fit=det>0?fit+float3(dot(c,cross(r,s)),dot(c,cross(s,a)),dot(c,cross(a,r)))/det:0;
     }
   }
   GroupMemoryBarrierWithGroupSync();
 }
}
#elif CALIBRA_PERSON_PASS == 43
Texture2D<float> hero:register(t2);
RWTexture2D<float4> features:register(u0);
RWTexture2D<uint> a:register(u1),b:register(u2),stats:register(u3);
HEAD {
 SMALL
 uint2 edge=uint2(W,H)-1;
 float q=SampleDepth(min(p*T+T/2,edge)); uint hard=0,f=0,m=0;
 [unroll] for(uint y=1;y<10;y+=2) [unroll] for(uint x=1;x<10;x+=2){
  uint2 at=min(p*T+uint2(x,y)*T/10,edge);
  bool same=abs(SampleDepth(at)-q)<.035*q;
  hard+=same; f+=same&&Firm(at); m+=hero[at]>.5;
 }
 float r=1-max(0,dot(g,float3(1,(float2(p)+.5)/float2(N,M)-.5)))/max(q,1e-7);
 features[p]=float4(log2(max(q,1e-9)),r>.05?hard:0,f,m);
 if(id(p)<2)stats[uint2(id(p),15)]=0;
 a[p]=id(p); b[p]=id(p);
 [unroll] for(uint i=0;i<15;i++)stats[uint2(id(p),i)]=0;
 stats[uint2(id(p),16)]=0;
}
#elif CALIBRA_PERSON_PASS == 44
Texture2D<float4> feat:register(t0),old:register(t1);
Texture2D<float2> mv:register(t2);
RWTexture2D<float4> tile:register(u0);
RWTexture2D<uint> count:register(u1);
Texture2D<float4> priorData:register(t4);
#define level priorData[uint2(1,0)].z
bool allowed(float4 v){return v.y>=12&&abs(v.x-level)<1.2&&tall*exp2(v.x)>12;}
HEAD {
 SMALL
 float4 v=feat[p]; float stepL=clamp(tall*exp2(v.x)*.0019,.045,.12);
 uint n=0;
 if(allowed(v)) [unroll] for(int j=-5;j<=5;j++){
    float4 o=feat[int2(p)+int2(0,j)];
    n+=allowed(o)&&abs(v.x-o.x)<stepL*1.35;
 }
 uint2 c=min(p*T+T/2,uint2(W,H)-1);
 uint2 at=(2*c+1)*uint2(canvas_width,canvas_height)/(2*uint2(W,H));
 float2 vel=mv[uint2(extra0,extra1)+at]*float2(detail,light);
 vel=float2(isfinite(vel.x)?vel.x:0,isfinite(vel.y)?vel.y:0);
 int2 back=int2(floor(float2(p)+.5+vel/T));
 float4 prior=old[back];
 bool ok=!(flags&CALIBRA_PERSON_FLAG_RESET)&&all(back>=0)&&all(back<int2(N,M))&&abs(prior.x-v.x)<.12;
 uint total=WaveActiveCountBits(ok);
 if(WaveIsFirstLane())InterlockedAdd(count[uint2(0,15)],total);
 tile[p]=float4(v.x,n>=6?stepL:0,ok?prior.zw:0);
}
#elif CALIBRA_PERSON_PASS == 45
Texture2D<float4> tile:register(t0);
Texture2D<uint> src:register(t1);
RWTexture2D<uint> dest:register(u0);
// Hook from a frozen snapshot. The target retains the previous minima.
HEAD {
 SMALL
 float2 v=tile[p].xy;
 if(!v.y)return;
 uint a=src[p];
 InterlockedMin(dest[p],a);
 [unroll]for(uint k=0;k<2;k++){
   uint2 j=p+uint2(k,1-k);
   float2 u=tile[j].xy;
   if(abs(v.x-u.x)<min(v.y,u.y)){
     uint b=src[j];
     if(a!=b) InterlockedMin(dest[xy(max(a,b))],min(a,b));
   }
 }
}
#elif CALIBRA_PERSON_PASS == 46
Texture2D<uint> linked:register(t0);
RWTexture2D<uint> labels:register(u0);
HEAD {
 SMALL
 labels[p]=linked[xy(linked[p])];
}
#elif CALIBRA_PERSON_PASS == 47
Texture2D<float4> priorData:register(t4);
#define level priorData[uint2(1,0)].z
Texture2D<float4> tile:register(t0),feat:register(t1);
Texture2D<uint> lab:register(t2);
RWTexture2D<uint> stats:register(u0);

#define ADD(I,V) InterlockedAdd(stats[uint2(a,I)],uint(V))
#define MAXI(I,V) InterlockedMax(stats[uint2(a,I)],uint(V))
HEAD {
 SMALL
 float4 t=tile[p],v=feat[p];
 if(t.y<=0)return;
 uint a=lab[p];

 uint z=uint(round((v.x-level+2)*65536));
 MAXI(0,N-p.x); MAXI(1,p.x); MAXI(2,M-p.y); MAXI(3,p.y);
 MAXI(4,z); MAXI(5,262144-z);
 // Grid size is at most 144 * 90, so neither count can spill into the other.
 ADD(6,1u+uint(v.z>=6)*MANY_AGE_SPLIT); ADD(8,v.w); ADD(9,v.y); ADD(10,z);
 ADD(11,round(min(1000.f,tall*exp2(v.x))*256)); ADD(12,t.z>0); ADD(13,round(t.z*131072));
 if(t.z>0){
   MAXI(7,asuint(t.w));
   uint age=uint(round(t.w*MANY_AGE_SCALE));
   ADD(14,age/MANY_AGE_SPLIT);
   ADD(16,age%MANY_AGE_SPLIT);
 }
}
#elif CALIBRA_PERSON_PASS == 48

float Repeated(float x, uint count) {
  uint q=count/8, tail=count%8, bits=0, depth=0;
  [loop] while (q*8+tail>128) {
    bits=bits*2+(q&1); depth++; q=(q+1)/2;
  }
  precise float full=0, less=0;
  [loop] for(uint i=0;i<q;i++){less=full; full+=x;}
  full*=8; less*=8;
  precise float total=full;
  [loop] for(uint j=0;j<tail;j++) total+=x;
  [loop] while(depth>0){
    uint odd=bits&1;
    precise float left=odd?less:full;
    total+=left;
    q=2*q-odd;
    less=left+less;
    full=left+full;
    if(q==16 || q==17){
      precise float fifteen=0;
      [loop] for(uint i=0;i<15;i++) fifteen+=x;
      if(q==16) {less=8*fifteen; full=8*(fifteen+x);}
      else less=8*(fifteen+x);
    }
    depth--; bits>>=1;
  }
  return total;
}
// Divide a positive float sum by the match count, rounding ties to even.
float Mean32(float s, uint count) {
  if(s==0) return 0;
  uint u=asuint(s), m=(u&0x7fffffu)|0x800000u;
  uint shift=firstbithigh(count);
  if((m>> (23-shift))<count) shift++;
  uint rem=(m%count)<<shift;
  uint quot=((m/count)<<shift)+rem/count;
  uint twice=(rem%count)*2;
  quot+=uint(twice>count || (twice==count && (quot&1)!=0));
  return asfloat(((u&0xff800000u)-((shift+1)<<23))+quot);
}
float AgeMean(uint hi,uint lo,uint peak,uint count) {
  uint fixedPeak=uint(round(asfloat(peak)*MANY_AGE_SCALE));
  uint lowProduct=(fixedPeak%65536u)*count;
  uint highProduct=(fixedPeak/65536u)*count;
  // Mixed components retain the contributions of all matched cells.
  precise float sum=(float(hi)*MANY_AGE_SPLIT+float(lo))/MANY_AGE_SCALE;
  if(hi+lo/65536u==highProduct+lowProduct/65536u && lo%65536u==lowProduct%65536u){
    if(peak==0) return 0;
    float x=asfloat(peak);
    sum=Repeated(x,count);
  }
  return Mean32(sum,count);
}
Texture2D<float4> tile:register(t0);
Texture2D<uint> root:register(t1);
RWTexture2D<float4> state:register(u0);
RWTexture2D<uint> activity:register(u1);
Texture2D<float4> decision:register(t4);
#define dt frame_seconds
#define calm (decision[uint2(7,0)].z<=.8*H/800)
#define S(I) activity[uint2(a,I)]
HEAD {
 SMALL
 float4 v=tile[p];
 uint a=root[p];
 bool valid=activity[uint2(0,15)]*100>=55*N*M;
 if(!valid)v.zw=0;
 float w=max(0,v.z-dt*5), age=w>0?v.w:0;
 if(v.y>0&&(S(6)&65535u)>=12){
   float n=S(6)&65535u,u=S(11)/256.f/n;
   float h=(S(3)+S(2)+1-M)/u,x=(S(0)+S(1)+1-N)/u;
   bool found=S(4)+S(5)>262144+.065*65536 && u>=25&& h>.42&&h<1.45&&x>.12&&x<.65&&n>.05*u*u&&n<.39*u*u&&S(9)>20*n&&abs(S(10)/65536.f/n-2)<1&&S(8)<5*n;
   bool proof=(S(6)>>16)>=.16*n,carry=valid&&S(12)>=.35*n;
   if(found&&(carry||(proof&&calm))){
     precise float priorAge=0;
     [branch] if(carry&&!proof) priorAge=AgeMean(S(14),S(16),S(7),max(1u,S(12)));
     precise float tick=(!proof&&calm)?dt:0;
     precise float current=priorAge+tick;
     // Keep the addition remainder for comparisons before storing a float.
     precise float lost=tick-(current-priorAge);
     age=min(2.f,current);
     // Decimal 1.8 is this far above its float representation.
     const float startFadeRemainder=4.76837158203125e-8f;
     bool rising=current<1.8f || (current==1.8f && lost<startFadeRemainder);
     bool done=current>2.f || (current==2.f && lost>=0);
     w=done?0:saturate((carry?S(13)/131072.f/max(1u,S(12)):0)+dt*(rising?10:-5));
   }
 }
 state[p]=float4(v.x,0,w,age);
 if(w>0) InterlockedOr(activity[uint2(1,15)],1);
}
#elif CALIBRA_PERSON_PASS == 49
Texture2D<uint> activity:register(t5);
Texture2D<float4> state:register(t2);
RWTexture2D<float> alpha:register(u0);
HEAD {
 if(p.x>=W||p.y>=H)return;
 if(!activity[uint2(1,15)]) {alpha[p]=0;return;}
 float q=SampleDepth(p), z=log2(max(q,1e-9)),v=0;
 bool moving=Firm(p);
 int2 cell=p/T;
 [unroll]for(int y=-1;y<=1;y++) [unroll]for(int x=-1;x<=1;x++){
  float4 a=state[cell+int2(x,y)];
  if(abs(z-a.x)<.10)v=max(v,a.z);
 }
 if(moving&&v==0){
  [loop]for(int i=-3;i<=3;i++)[loop]for(int j=-3;j<=3;j++){
   float4 b=state[cell+int2(i,j)];
   if(abs(z-b.x)<.10)v=max(v,b.z);
  }
 }
 if(v>0&&!moving){
  uint votes=0;
  [unroll]for(int k=-5;k<=5;k++){
    int y=int(p.y)+k*int(T);
    if(y>=0&&y<int(H))votes+=abs(log2(max(SampleDepth(uint2(p.x,y)),1e-9))-z)<.11;
  }
  if(votes<6)v=0;
 }
 float r=1-max(0,dot(g,float3(1,(float2(p)+.5)/float2(W,H)-.5)))/max(q,1e-7);
 alpha[p]=r>.05?v:0;
}
#endif
#elif CALIBRA_PERSON_PASS >= 53 && CALIBRA_PERSON_PASS <= 56
#define W depth_width
#define H depth_height
#define T tile_size
#define N tile_width
#define M tile_height
#define HEAD [numthreads(8,8,1)] void main(uint2 p:SV_DispatchThreadID)
#define SMALL if(p.x>=N||p.y>=M)return;
uint id(uint2 p){return p.y*N+p.x;}
uint FloatToOrdered(float f) {
  uint u = asuint(f);
  return (u & 0x80000000u) ? ~u : (u | 0x80000000u);
}
float OrderedToFloat(uint o) {
  return (o & 0x80000000u) ? asfloat(o & 0x7FFFFFFFu) : asfloat(~o);
}
float ExactLog2(float x) {
  uint u = asuint(x);
  int e = int(u >> 23u) - 127;
  float m = asfloat((u & 0x7FFFFFu) | 0x3F800000u);
  if (m >= 1.41421356f) { m *= 0.5f; e += 1; }
  precise float t = (m - 1.f) / (m + 1.f);
  float t2 = t * t;
  float p = t * (2.88539008f + t2 * (0.96179669f + t2 * (0.57707802f + t2 * 0.41219858f)));
  return float(e) + p;
}
Texture2D<float4> groundInfo:register(t3);
#define g groundInfo[uint2(0,0)].xyz
#define tall groundInfo[uint2(0,0)].w

#if CALIBRA_PERSON_PASS == 53
Texture2D<float4> feat:register(t0), nearOld:register(t1);
Texture2D<float2> mv:register(t2);
Texture2D<float4> priorData:register(t4);
Texture2D<float> manyDepth:register(t5);
RWTexture2D<float4> tile:register(u0);
RWTexture2D<uint> labels:register(u1), linked:register(u2), stats:register(u3);
#define level priorData[uint2(1,0)].z
float SampleDepth(uint2 p) {
  float z = manyDepth[p + uint2(depth_x, depth_y)];
  return isfinite(z) ? max(0.f, (flags & CALIBRA_PERSON_FLAG_INVERTED) ? z : 1.f - z) : 0.f;
}
bool NearValid(float4 v) {
  return v.y >= 16.f && abs(v.x - level) < 1.25f && tall * exp2(v.x) > 10.f;
}
HEAD {
  SMALL
  float4 v = feat[p];
  float high = tall * exp2(v.x);
  float stepL = clamp(high * .0019f, .045f, .085f);
  uint n = 0u;
  bool selfValid = NearValid(v);
  if (selfValid) {
    [unroll] for (int j = -5; j <= 5; j++) {
      float4 o = feat[int2(p) + int2(0, j)];
      n += NearValid(o) && abs(v.x - o.x) < stepL * 1.35f;
    }
  }
  uint2 c = min(p * T + T / 2, uint2(W, H) - 1);
  float exactZ = ExactLog2(max(SampleDepth(c), 1e-9f));
  uint2 at = (2 * c + 1) * uint2(canvas_width, canvas_height) / (2 * uint2(W, H));
  float2 vel = mv[uint2(extra0, extra1) + at] * float2(detail, light);
  vel = float2(isfinite(vel.x) ? vel.x : 0.f, isfinite(vel.y) ? vel.y : 0.f);
  int2 back = int2(floor(float2(p) + .5f + vel / T));
  bool reset = (flags & CALIBRA_PERSON_FLAG_RESET) != 0u;
  float4 prior = nearOld[back];
  bool ok = !reset && all(back >= 0) && all(back < int2(N, M)) && abs(exactZ - prior.x) < .12f;
  float4 selfPrev = nearOld[p];
  bool restored = !reset && (selfPrev.w > frame_seconds) && (abs(exactZ - selfPrev.z) < .12f);
  tile[p] = float4(exactZ, (selfValid && n >= 6u) ? stepL : 0.f, ok ? prior.y : -1.f, restored ? 1.f : 0.f);
  uint idx = id(p);
  labels[p] = idx;
  linked[p] = idx;
  if (idx == 0u) {
    stats[uint2(2u, 15u)] = 0u;
    stats[uint2(3u, 15u)] = 0u;
  }
  [unroll] for (uint i = 0u; i < 15u; i++) stats[uint2(idx, i)] = 0u;
  stats[uint2(idx, 16u)] = 0u;
}
#elif CALIBRA_PERSON_PASS == 54
Texture2D<float4> tile:register(t0), feat:register(t1);
Texture2D<uint> lab:register(t2);
RWTexture2D<uint> stats:register(u0);
#define ADD(I,V) InterlockedAdd(stats[uint2(a,I)], uint(V))
#define MAXI(I,V) InterlockedMax(stats[uint2(a,I)], uint(V))
HEAD {
  bool inBounds = p.x < N && p.y < M;
  float4 t = inBounds ? tile[p] : float4(0, 0, -1, 0);
  uint totalOk = WaveActiveCountBits(inBounds && t.z >= 0.f);
  if (WaveIsFirstLane() && totalOk > 0u) InterlockedAdd(stats[uint2(2u, 15u)], totalOk);
  if (!inBounds || t.y <= 0.f) return;
  float4 v = feat[p];
  uint a = lab[p];
  uint ord = FloatToOrdered(v.x);
  MAXI(0, N - p.x); MAXI(1, p.x); MAXI(2, M - p.y); MAXI(3, p.y);
  MAXI(4, ord); MAXI(5, ~ord);
  ADD(6, 1u + (uint(v.z >= 6.f) << 16u));
  ADD(7, uint(round(v.w)));
  ADD(8, uint(round(v.y)));
  ADD(9, uint(round(min(1000.f, tall * exp2(v.x)) * 256.f)));
  ADD(10, uint(t.z > 0.f) + (uint(t.w > .5f) << 16u));
  ADD(11, uint(round(max(0.f, t.z) * 131072.f)));
  int2 ip = int2(p);
  int2 qT = ip + int2(0, -3), qL = ip + int2(-3, 0), qR = ip + int2(3, 0);
  bool inT = qT.y >= 0;
  bool inL = qL.x >= 0;
  bool inR = qR.x < int(N);
  float4 tT = inT ? tile[qT] : 0;
  float4 tL = inL ? tile[qL] : 0;
  float4 tR = inR ? tile[qR] : 0;
  bool eT = inT && !(tT.y > 0.f && lab[qT] == a);
  bool eL = inL && !(tL.y > 0.f && lab[qL] == a);
  bool eR = inR && !(tR.y > 0.f && lab[qR] == a);
  bool gT = eT && (v.x - tT.x > .15f);
  bool gL = eL && (v.x - tL.x > .15f);
  bool gR = eR && (v.x - tR.x > .15f);
  if (eT) ADD(12, 1u + (uint(gT) << 16u));
  if (eL) ADD(13, 1u + (uint(gL) << 16u));
  if (eR) ADD(14, 1u + (uint(gR) << 16u));
}
#elif CALIBRA_PERSON_PASS == 55
Texture2D<float4> tile:register(t0);
Texture2D<uint> root:register(t1);
Texture2D<float4> nearOld:register(t2);
Texture2D<float4> decision:register(t4);
RWTexture2D<float4> nearNext:register(u0);
RWTexture2D<uint> activity:register(u1);
#define dt frame_seconds
#define S(I) activity[uint2(a, I)]
HEAD {
  bool inBounds = p.x < N && p.y < M;
  float result = 0.f;
  if (inBounds) {
    float4 v = tile[p];
    uint a = root[p];
    bool reset = (flags & CALIBRA_PERSON_FLAG_RESET) != 0u;
    bool valid = !reset && (activity[uint2(2u, 15u)] * 100u >= 55u * N * M);
    float prior = (valid && v.z > 0.f) ? v.z : 0.f;
    float saved = 0.f, ttl = 0.f;
    if (valid) {
      float4 prev = nearOld[p];
      bool strong = prev.y >= .9f;
      float target = strong ? prev.x : prev.z;
      float left = (strong ? 3.f : prev.w) - dt;
      if (left > 0.f && (v.x - target) > .12f) {
        saved = target;
        ttl = left;
      }
    }
    result = max(prior - 5.f * dt, 0.f);
    if (tall > 0.f && v.y > 0.f) {
      uint s6 = S(6);
      uint count = s6 & 65535u;
      if (count >= 24u) {
        uint xMin = N - S(0), xMax = S(1);
        uint yMin = M - S(2), yMax = S(3);
        uint width = xMax - xMin + 1u;
        uint height = yMax - yMin + 1u;
        float fcount = float(count);
        float scale = (float(S(9)) / 256.f) / fcount;
        float ratio = float(width) / float(height);
        float fill = fcount / float(width * height);
        float span = OrderedToFloat(S(4)) - OrderedToFloat(~S(5));
        if (4u * S(7) <= 15u * count && 2u * S(8) >= 43u * count && span > .05f
            && height >= 18u && scale >= 20.f
            && float(width) / scale > .12f && float(width) / scale < .55f
            && fcount / (scale * scale) > .04f && fcount / (scale * scale) < .35f
            && ratio > .10f && ratio < .90f
            && float(height) / scale > .26f && float(height) / scale < 1.45f) {
          uint s12 = S(12), s13 = S(13), s14 = S(14);
          float top = float(s12 >> 16u) / float(max(1u, s12 & 65535u));
          float leftG = float(s13 >> 16u) / float(max(1u, s13 & 65535u));
          float rightG = float(s14 >> 16u) / float(max(1u, s14 & 65535u));
          float sides = (leftG + rightG) * .5f;
          if (sides > .60f && top > .30f) {
            float action = float(s6 >> 16u) / fcount;
            bool bottom = (yMax == M - 1u);
            float hScale = float(height) / scale;
            bool full = hScale > .47f && ratio < .62f;
            bool cropped = bottom && height >= 30u && fill > .58f && top > .60f && sides > .70f;
            bool dyn = action > .20f && span > .065f;
            bool standing = fill > .63f && top > .68f && sides > .78f && yMin >= 3u
                         && ratio > .17f && ratio < .44f && !bottom;
            if ((full || cropped) && (dyn || standing || (cropped && action > .07f))) {
              bool partial = cropped && hScale <= .47f;
              bool actFlag = dyn || (cropped && action > .07f);
              uint s10 = S(10);
              uint keepCnt = s10 & 65535u;
              uint recallCnt = s10 >> 16u;
              bool carry = valid && (keepCnt * 100u >= 35u * count);
              bool recall = valid && (recallCnt * 100u >= 35u * count);
              bool calm = decision[uint2(7, 0)].z <= .8f * float(H) / 800.f;
              bool okRun = true;
              if (!(carry || recall) && calm && !partial) okRun = false;
              if (!actFlag && calm && !(carry || recall)) okRun = false;
              if (okRun) {
                float base = carry ? (float(S(11)) / 131072.f / float(max(1u, keepCnt))) : 0.f;
                result = recall ? 1.f : min(1.f, base + 10.f * dt);
              }
            }
          }
        }
      }
    }
    nearNext[p] = float4(v.x, result, saved, ttl);
  }
  if (WaveActiveAnyTrue(result > 0.f) && WaveIsFirstLane()) {
    InterlockedOr(activity[uint2(3u, 15u)], 1u);
    InterlockedOr(activity[uint2(1u, 15u)], 1u);
  }
}
#elif CALIBRA_PERSON_PASS == 56
Texture2D<float> manyDepth:register(t0);
Texture2D<uint2> movingFlags:register(t1);
Texture2D<float4> nearState:register(t2);
Texture2D<uint> movingSupport:register(t4);
Texture2D<uint> activity:register(t5);
RWTexture2D<float> alpha:register(u0);
float SampleDepth(uint2 p) {
  float z = manyDepth[p + uint2(depth_x, depth_y)];
  return isfinite(z) ? max(0.f, (flags & CALIBRA_PERSON_FLAG_INVERTED) ? z : 1.f - z) : 0.f;
}
bool Firm(uint2 p) { return (movingFlags[p].x & 1u) != 0u && movingSupport[p] >= 7u; }
HEAD {
  if (p.x >= W || p.y >= H) return;
  if (!activity[uint2(3u, 15u)]) return;
  float q = SampleDepth(p), z = ExactLog2(max(q, 1e-9f)), v = 0.f;
  bool moving = Firm(p);
  int2 cell = p / T;
  [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) {
    float4 a = nearState[cell + int2(x, y)];
    if (abs(z - a.x) < .10f) v = max(v, a.y);
  }
  if (moving && v == 0.f) {
    [loop] for (int i = -3; i <= 3; i++) [loop] for (int j = -3; j <= 3; j++) {
      float4 b = nearState[cell + int2(i, j)];
      if (abs(z - b.x) < .10f) v = max(v, b.y);
    }
  }
  if (v > 0.f && !moving) {
    uint votes = 0u;
    [unroll] for (int k = -5; k <= 5; k++) {
      int y = int(p.y) + k * int(T);
      if (y >= 0 && y < int(H)) votes += abs(ExactLog2(max(SampleDepth(uint2(p.x, y)), 1e-9f)) - z) < .11f;
    }
    if (votes < 6u) v = 0.f;
  }
  float s2 = float(2u * W * H);
  float dx = float(int(2u * p.x + 1u) - int(W));
  float dy = float(int(2u * p.y + 1u) - int(H));
  float gplane = g.x * s2 + g.y * (dx * float(H)) + g.z * (dy * float(W));
  v = (gplane < 0.95f * max(q, 1e-7f) * s2) ? v : 0.f;
  if (v > 0.f) alpha[p] = max(alpha[p], v);
}
#endif
#elif CALIBRA_PERSON_PASS >= 57 && CALIBRA_PERSON_PASS <= 61
#define W depth_width
#define H depth_height
#define S 2u
#define dt frame_seconds

Texture2D<float> spanDepth : register(t0);
Texture2D<float2> spanErr : register(t1);
Texture2D<float2> spanMv : register(t2);

float SpanDepth(int2 p) {
  if (p.x < 0 || p.y < 0 || p.x >= int(W) || p.y >= int(H)) return 0.f;
  float z = spanDepth[uint2(p) + uint2(depth_x, depth_y)];
  return isfinite(z) ? max(0.f, (flags & CALIBRA_PERSON_FLAG_INVERTED) ? z : 1.f - z) : 0.f;
}
float SpanErr(int2 p) {
  if (p.x < 0 || p.y < 0 || p.x >= int(W) || p.y >= int(H)) return 0.f;
  float e = spanErr[uint2(p)].x;
  return isfinite(e) ? e : 0.f;
}
float2 SpanMotion(int2 p) {
  if (p.x < 0 || p.y < 0 || p.x >= int(W) || p.y >= int(H)) return 0.f;
  uint2 up = uint2(p);
  uint2 at = (canvas_width == W && canvas_height == H)
                 ? up
                 : (((2u * up + 1u) * uint2(canvas_width, canvas_height)) / (2u * uint2(W, H)));
  float2 m = spanMv[uint2(extra0, extra1) + at] * float2(detail, light);
  return float2(isfinite(m.x) ? m.x : 0.f, isfinite(m.y) ? m.y : 0.f);
}

#if CALIBRA_PERSON_PASS == 57
Texture2D<uint> spanPrev : register(t3);
RWTexture2D<float2> spanMeta : register(u0);
groupshared uint s_hist[256];
groupshared uint s_agree;
[numthreads(256, 1, 1)]
void main(uint lane : SV_GroupIndex) {
  s_hist[lane] = 0u;
  if (lane == 0u) s_agree = 0u;
  GroupMemoryBarrierWithGroupSync();
  bool reset = (flags & CALIBRA_PERSON_FLAG_RESET) != 0u;
  uint nx = (W + 7u) / 16u;
  uint n = nx * ((H + 7u) / 16u);
  uint count = 0u;
  for (uint i = lane; i < n; i += 256u) {
    uint2 p = uint2(i % nx, i / nx) * 16u + 8u;
    uint bin = uint(min(255.f, round(max(0.f, SpanErr(int2(p))) * 4096.f)));
    InterlockedAdd(s_hist[bin], 1u);
    if (!reset) {
      int2 at = int2(round(float2(p) + SpanMotion(int2(p))));
      float q = SpanDepth(int2(p));
      count += uint(all(at >= 0) && at.x < int(W) && at.y < int(H) &&
                    abs(f16tof32(spanPrev[uint2(at)] >> 16u) - q) <= max(1e-6f, q * .12f));
    }
  }
  InterlockedAdd(s_agree, count);
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0u) {
    uint s = 0u, j = 0u;
    for (; j < 255u; j++) {
      s += s_hist[j];
      if (s * 5u >= n) break;
    }
    spanMeta[uint2(0u, 0u)] = float2(float(j) / 2048.f, (!reset && s_agree * 100u >= 55u * n) ? 1.f : 0.f);
  }
}
#elif CALIBRA_PERSON_PASS == 58
Texture2D<float2> spanMeta : register(t3);
RWTexture2D<float4> seeds : register(u0);
RWTexture2D<uint> hit : register(u1);

float SpanQuality(int2 p, float q, float r, float th) {
  int a = max(1, int(round(.55f * r)));
  int b = max(2, int(round(1.55f * r)));
  int c = max(2, int(round(1.9f * r)));
  float band = clamp(q * 2.45f, .02f, .093f) * q;
  int2 u = int2(a, 0), v = u.yx;
  if (abs(SpanDepth(p - u) - q) > band || abs(SpanDepth(p + u) - q) > band ||
      abs(SpanDepth(p - v) - q) > band || abs(SpanDepth(p + v) - q) > band) return 0.f;
  float gap = max(.045f, 3.f * q) * q;
  uint top = 0u, left = 0u, right = 0u, body = 0u;
  float e0 = 0.f, e1 = 0.f, elo = 10000.f, ehi = 0.f;
  uint act = 0u;
  [unroll] for (int k = -1; k <= 1; k++) {
    top += uint(SpanDepth(p + int2(k * a, -b)) < q - gap);
    left += uint(SpanDepth(p + int2(-b, k * a)) < q - gap);
    right += uint(SpanDepth(p + int2(b, k * a)) < q - gap);
  }
  if (top < 2u || left < 1u || right < 1u || left + right + top < 7u) return 0.f;
  [unroll] for (int j = -1; j <= 1; j++) {
    [unroll] for (int k = -1; k <= 1; k++) {
      int2 s = p + int2(k * a, j * a);
      if (abs(SpanDepth(s) - q) < band) {
        float e = SpanErr(s);
        e0 += 1.f;
        act += uint(e > th);
        elo = min(elo, e);
        ehi = max(ehi, e);
      }
    }
  }
  if (e0 < 8.f || act < 6u || ehi < .008f * float(H) / 800.f) return 0.f;
  int pitch = max(1, int(round(.267f * r)));
  uint rough = 0u, core = 0u, curved = 0u;
  [unroll] for (int l = -2; l <= 2; l++) {
    float z0 = 0.f, z1 = 0.f;
    [unroll] for (int j = -2; j <= 2; j++) {
      int2 at = p + int2(l, j) * pitch;
      float z = SpanDepth(at);
      core += uint(abs(z - q) < band);
      if (j >= 0) {
        float curvature = abs(z - 2.f * z1 + z0);
        rough += uint(curvature > band * .65f);
        curved += uint(curvature > .00012f * q && curvature < band * .65f);
      }
      z0 = z1;
      z1 = z;
    }
  }
  if (core < 22u || rough > 6u || curved < 4u) return 0.f;
  float cb = clamp(q * 5.f, .039f, .16f) * q;
  [unroll] for (int row = 0; row < 3; row++) {
    uint rowN = 0u;
    [unroll] for (int i = -2; i <= 2; i++) {
      int2 s = p + int2(int(round(float(i) * r * .76f)), c + int(round(float(row) * r * 1.15f)));
      if (abs(SpanDepth(s) - q) < cb) {
        rowN++;
        float e = SpanErr(s);
        e1 += float(e > th * .50f);
        elo = min(elo, e);
        ehi = max(ehi, e);
      }
    }
    if (rowN < 2u) return 0.f;
    body += rowN;
  }
  if (body < 9u || e1 < 5.f || ehi - elo < max(th * 1.3f, .012f * float(H) / 800.f) || ehi < .014f * float(H) / 800.f) return 0.f;
  return float(body + top + left + right + act) + e1;
}

float SpanSmallHead(int2 p, float q, float r, float th) {
  int a = max(1, int(round(r * .48f)));
  int b = int(round(r * 1.55f));
  int inside = 0, outside = 0, c = 0;
  float hi = 0.f, lo = 10.f;
  [unroll] for (int j = -1; j <= 1; j++) {
    int2 x = int2(b, j * a);
    outside += int(SpanDepth(p + x) < q * .955f);
    outside += int(SpanDepth(p - x) < q * .955f);
    c += int(SpanDepth(p - int2(j * a, b)) < q * .955f);
    [unroll] for (int k = -1; k <= 1; k++) {
      int2 u = p + int2(j, k) * a;
      float e = SpanErr(u);
      bool ok = abs(SpanDepth(u) - q) < .019f * q;
      inside += int(ok && e > th);
      if (ok) { hi = max(hi, e); lo = min(lo, e); }
    }
  }
  if (inside < (hi > .08f * float(H) / 800.f ? 6 : 7) || outside < 4 || c < 2 || outside + c < 7) return 0.f;
  if (float(p.y) < r * 2.f || float(p.x) < r * 4.f || float(p.x) > float(W) - r * 4.f || float(p.y) > float(H) - r * 9.f) return 0.f;
  int total = 0, active = 0, le = 0, ri = 0, tie = 0;
  [unroll] for (int j = 2; j <= 7; j++) {
    int n = 0;
    [unroll] for (int k = -2; k <= 2; k++) {
      int2 u = p + int2(int(round(float(k) * .74f * r)), int(round(float(j) * r)));
      if (abs(SpanDepth(u) - q) < .035f * q) {
        float e = SpanErr(u);
        hi = max(hi, e);
        lo = min(lo, e);
        active += int(e > th);
        n++;
      }
    }
    int2 shift = int2(int(round(3.4f * r)), int(round(float(j) * r)));
    le += int(SpanDepth(p + int2(-shift.x, shift.y)) < q * .90f);
    ri += int(SpanDepth(p + shift) < q * .90f);
    tie += int(abs(SpanDepth(p + int2(0, shift.y)) - q) < .022f * q);
    if (n < 2) return 0.f;
    total += n;
  }
  if (le < 5 || ri < 5 || tie < 5 || total < 19 || active < 12 || hi - lo < .005f * float(H) / 800.f || hi < .006f * float(H) / 800.f) return 0.f;
  return float(total + active + inside + outside + c);
}

[numthreads(8, 8, 1)]
void main(uint2 pix : SV_DispatchThreadID) {
  uint sw = (W + 1u) / 2u, sh = (H + 1u) / 2u;
  if (pix.x >= sw || pix.y >= sh) return;
  [unroll] for (uint j = 0u; j < 2u; j++) {
    [unroll] for (uint i = 0u; i < 2u; i++) {
      uint2 hp = pix * 2u + uint2(i, j);
      if (hp.x < W && hp.y < H) hit[hp] = 0u;
    }
  }
  seeds[pix] = 0.f;
  int2 p = int2(pix * S + S / 2u);
  if (p.x >= int(W) || p.y >= int(H)) return;
  float q = SpanDepth(p);
  float f = spanMeta[uint2(0u, 0u)].x;
  if (q > .00145f && q < .00395f && f <= .008f * float(H) / 800.f) {
    float4 hitSmall = 0.f;
    [loop] for (int k = 0; k < 4; k++) {
      int2 u = p - int2(k % 2, k / 2);
      float z = SpanDepth(u);
      if (abs(q - z) > .02f * q || SpanErr(u) <= max(f, .0018f * float(H) / 800.f)) continue;
      [loop] for (int j = 0; j < 3; j++) {
        float r = float(H) * z * (1.20f + .31f * float(j));
        if (r < 1.7f) continue;
        float sc = SpanSmallHead(u, z, r, max(f, .0018f * float(H) / 800.f + .00032f * length(SpanMotion(u))));
        if (sc > hitSmall.z) hitSmall = float4(z, r, sc, float(k + 1));
      }
    }
    if (hitSmall.z > 0.f) { seeds[pix] = hitSmall; return; }
  }
  float th = max(f, .004f * float(H) / 800.f + .00060f * length(SpanMotion(p)));
  if (!(q > 0.f && SpanErr(p) > th)) return;
  float r = float(H) * q;
  float best = 0.f, R = 0.f;
  [unroll] for (int i = 0; i < 3; i++) {
    float size = r * (1.12f + .4f * float(i));
    if (size < 1.75f || size > float(H) * .080f || float(p.y) < size * 2.f || float(p.x) < size * 2.f ||
        float(p.x) > float(W) - size * 2.f || float(p.y) > float(H) - size * 4.6f) continue;
    float score = SpanQuality(p, q, size, th);
    if (score > best) { best = score; R = size; }
  }
  if (best > 0.f) seeds[pix] = float4(q, R, best, 0.f);
}
#elif CALIBRA_PERSON_PASS == 59
Texture2D<float4> spanSeed : register(t3);
RWTexture2D<float4> heads : register(u0);
groupshared uint s_winner;
groupshared float s_still[84], s_face[9];
groupshared uint s_count;
groupshared float s_calm, s_own;

[numthreads(16, 16, 1)]
void main(uint2 p : SV_DispatchThreadID, uint2 gid : SV_GroupID, uint lane : SV_GroupIndex) {
  if (lane == 0u) s_winner = 0u;
  GroupMemoryBarrierWithGroupSync();
  float4 a = spanSeed[p];
  if (a.x > 0.f) {
    float r = a.y;
    int st = max(1, int(round(.27f * r / float(S))));
    uint support = 0u;
    [unroll] for (int y = -2; y <= 2; y++) {
      [unroll] for (int x = -2; x <= 2; x++) {
        float4 b = spanSeed[int2(p) + int2(x, y) * st];
        support += uint(abs(b.x - a.x) < .06f * a.x);
      }
    }
    if (a.w > 0.f || support >= uint(min(6, max(2, int(round(.083f * r * r * 4.f / float(S * S))))))) {
      InterlockedMax(s_winner, ((uint(a.z) * 2u + support * 4u) << 8u) + lane);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint2 at = gid * 16u + uint2(s_winner & 15u, (s_winner >> 4u) & 15u);
  float4 s = spanSeed[at];
  int k = max(0, int(s.w) - 1);
  float2 c = float2(at * S + S / 2u) - float2(float(k % 2), float(k / 2));
  float r = 1.48f * float(H) * s.x;
  bool near = (s_winner != 0u) && (s.x >= .0095f);
  if (lane < 84u) {
    float band = clamp(s.x * 5.8f, .042f, .155f) * s.x;
    uint col = lane % 6u;
    float dx = col < 3u ? -4.f + .5f * float(col) : 1.5f + .5f * float(col);
    int2 u = int2(round(c + float2(dx, float(lane / 6u)) * r));
    s_still[lane] = (near && abs(SpanDepth(u) - s.x) < band) ? SpanErr(u) : -1.f;
  }
  if (lane < 9u) {
    int step = max(1, int(round(.35f * r)));
    s_face[lane] = SpanErr(int2(c) + (int2(int(lane % 3u), int(lane / 3u)) - 1) * step);
  }
  if (lane == 0u) { s_count = 0u; s_calm = 0.f; s_own = 0.f; }
  GroupMemoryBarrierWithGroupSync();
  if (lane < 84u && s_still[lane] >= 0.f) InterlockedAdd(s_count, 1u);
  GroupMemoryBarrierWithGroupSync();
  if (lane < 84u && s_still[lane] >= 0.f) {
    uint rank = 0u;
    for (uint i = 0u; i < 84u; i++) {
      rank += uint(s_still[i] >= 0.f && (s_still[i] < s_still[lane] || (s_still[i] == s_still[lane] && i < lane)));
    }
    if (rank == s_count / 2u) s_calm = s_still[lane];
  }
  if (lane < 9u) {
    uint rank = 0u;
    for (uint i = 0u; i < 9u; i++) {
      rank += uint(s_face[i] < s_face[lane] || (s_face[i] == s_face[lane] && i < lane));
    }
    if (rank == 4u) s_own = s_face[lane];
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0u) {
    heads[gid] = (s_winner != 0u) ? float4(c, s.x, (near && s_count >= 4u) ? min(1.35f * s_calm, .35f * s_own) : 0.f) : 0.f;
  }
}
#elif CALIBRA_PERSON_PASS == 60
Texture2D<float4> heads : register(t3);
Texture2D<float2> spanMeta : register(t4);
Texture2D<float> primaryMask : register(t5);
RWTexture2D<uint> hit : register(u0);

[numthreads(16, 8, 1)]
void main(uint2 g : SV_GroupID, uint2 idx : SV_GroupThreadID) {
  float4 h = heads[g / 4u];
  if (h.z <= 0.f || primaryMask[int2(h.xy)] > .5f) return;
  float r = 1.48f * float(H) * h.z;
  int2 lo = max(0, int2(h.xy - r * float2(4.1f, 1.78f)));
  int2 hi = min(int2(W, H), int2(h.xy + r * float2(4.1f, 13.4f)));
  float band = clamp(h.z * 5.8f, .042f, .155f) * h.z;
  uint stop = 14u;
  [loop] for (uint j = 2u; j < 14u; j++) {
    int n = 0;
    [unroll] for (int k = -3; k <= 3; k++) {
      int2 u = int2(round(h.xy + float2(float(k) * .57f, float(j)) * r));
      n += int(abs(SpanDepth(u) - h.z) < band);
    }
    if (n < 2) { stop = j; break; }
  }
  if (stop <= 5u) return;
  hi.y = min(hi.y, int(h.y + float(stop) * r));
  float noise = spanMeta[uint2(0u, 0u)].x;
  for (int y = lo.y + int(idx.y) + int(g.y % 4u) * 8; y < hi.y; y += 32) {
    for (int x = lo.x + int(idx.x) + int(g.x % 4u) * 16; x < hi.x; x += 64) {
      int2 p = int2(x, y);
      float2 d = (float2(p) - h.xy) / r;
      if (abs(d.x) > clamp(1.68f + d.y * .78f, 1.46f, d.y > 4.5f ? 2.6f : 3.85f)) continue;
      float q = SpanDepth(p);
      if (abs(q - h.z) > band) continue;
      if (abs(d.x) > 1.45f && q < h.z * (1.f - clamp(h.z * 2.1f, .025f, .085f))) continue;
      float e = SpanErr(p);
      float threshold = max(noise * .50f, (.0008f + max(0.f, d.y - 4.f) * .00032f) * float(H) / 800.f + .00021f * r + .00085f * length(SpanMotion(p)));
      if ((d.y < 4.45f && abs(d.x) < 2.52f) || (h.z < .0095f && d.y < 8.f)) {
        threshold = min(threshold, max(.00075f * float(H) / 800.f, noise * .44f));
      }
      if (e < threshold) continue;
      if (d.y > 3.5f && e < h.w) continue;
      int pitch = clamp(int(round(r * .2f)), 1, 5), votes = 0;
      [unroll] for (int j = -1; j <= 1; j++) {
        [unroll] for (int k = -1; k <= 1; k++) {
          int2 u = p + int2(k, j) * pitch;
          votes += int(abs(SpanDepth(u) - q) < band * .42f && SpanErr(u) >= threshold * .72f);
        }
      }
      if (votes < 5 && !(d.y < 4.f && abs(d.x) < 1.6f && abs(q - h.z) < band * .88f)) continue;
      if (d.y > 6.8f || abs(d.x) > 2.25f) {
        int solid = 0;
        [unroll] for (int j = -1; j <= 1; j++) {
          [unroll] for (int k = -1; k <= 1; k++) {
            int2 u = p + int2(k, j);
            solid += int(abs(SpanDepth(u) - q) < .011f * q && abs(SpanErr(u) - e) < .004f + .28f * e);
          }
        }
        if (solid < 8) continue;
        int broad = 0;
        int bstep = max(1, int(round(.31f * r)));
        [unroll] for (int j = -1; j <= 1; j++) {
          [unroll] for (int k = -1; k <= 1; k++) {
            int2 u = p + int2(k, j) * bstep;
            broad += int(abs(SpanDepth(u) - q) < .024f * q && abs(SpanErr(u) - e) < .008f + .64f * e);
          }
        }
        if (broad < 8) continue;
      }
      InterlockedMax(hit[uint2(p)], 1u);
    }
  }
}
#elif CALIBRA_PERSON_PASS == 61
Texture2D<uint> spanHit : register(t3);
Texture2D<uint> spanPrev : register(t4);
Texture2D<float2> spanMeta : register(t5);
RWTexture2D<uint> spanHist : register(u0);
RWTexture2D<float> alphaOut : register(u1);
RWTexture2D<uint> activity : register(u2);

uint ReadPrev(int2 p) {
  if (p.x < 0 || p.y < 0 || p.x >= int(W) || p.y >= int(H)) return 0u;
  return spanPrev[uint2(p)];
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID) {
  bool inBounds = (p.x < W && p.y < H);
  bool added = false;
  if (inBounds) {
    float2 v = SpanMotion(int2(p));
    bool now = spanHit[p] != 0u;
    float2 bath = spanMeta[uint2(0u, 0u)];
    uint old = (bath.y == 0.f) ? 0u : ReadPrev(int2(round(float2(p) + v)));
    float q = SpanDepth(int2(p));
    uint q16 = f32tof16(q);
    uint packed = q16 << 16u;
    if ((now || (old & 65535u) != 0u) && (q > 0.f && q < 1.f)) {
      if (abs(f16tof32(old >> 16u) - q) > q * .042f) old = 0u;
      uint age = (old >> 8u) & 255u, alpha = old & 255u;
      if (now && alpha < 255u && bath.y != 0.f) {
        int2 center = int2(round(float2(p) + v));
        [unroll] for (int j = -1; j <= 1; j++) {
          [unroll] for (int k = -1; k <= 1; k++) {
            uint a = ReadPrev(center + int2(k, j));
            if ((a & 255u) > alpha && abs(f16tof32(a >> 16u) - q) < .026f * q) { alpha = a & 255u; old = a; }
          }
        }
      }
      bool writeState = true;
      if (now) {
        if ((old & 65535u) != 0u) alpha = min(255u, alpha + uint(round(dt * 2550.f)));
        age = 1u;
      } else {
        if (alpha == 0u ||
            (abs(f16tof32(old >> 16u) - q) > .012f * q &&
             SpanErr(int2(p)) < max(bath.x * .16f, min(.00066f * length(v) + .00013f * float(H) * q, .009f)))) {
          writeState = false;
        } else {
          bool resting = (alpha >= 230u) && (age <= 125u) && (length(v) < .012f) &&
                         (SpanErr(int2(p)) < .0001f) && ((old >> 16u) == q16);
          if (resting) {
            [unroll] for (int j = -1; j <= 1; j++) {
              [unroll] for (int k = -1; k <= 1; k++) {
                int2 u = int2(p) + int2(k, j);
                resting = resting && ((ReadPrev(u) >> 16u) == f32tof16(SpanDepth(u)));
              }
            }
          }
          age = resting ? 1u : (age + uint(round(dt * 1000.f)));
          if (age > 125u) alpha = uint(max(0, int(alpha) - int(round(dt * 2550.f))));
          if (alpha == 0u || age >= 250u) writeState = false;
        }
      }
      if (writeState) {
        packed = (q16 << 16u) | (age << 8u) | alpha;
        if (alpha > 0u) {
          float w = float(alpha) / 255.f;
          float cur = alphaOut[p];
          if (w > cur) {
            alphaOut[p] = w;
            added = true;
          }
        }
      }
    }
    spanHist[p] = packed;
  }
  if (WaveActiveAnyTrue(added) && WaveIsFirstLane()) {
    InterlockedOr(activity[uint2(1u, 15u)], 1u);
  }
}
#endif
#elif CALIBRA_PERSON_PASS == 62
Texture2D<uint2> stencil_tex : register(t0);
Texture2D<float> depth_tex : register(t1);
RWTexture2D<float> picked_depth_out : register(u0);
RWTexture2D<float> hero_out : register(u1);

uint AdaptBitWord62(uint w) {
  if (w == 0u) return adapt_bits0.x;
  if (w == 1u) return adapt_bits0.y;
  if (w == 2u) return adapt_bits0.z;
  if (w == 3u) return adapt_bits0.w;
  if (w == 4u) return adapt_bits1.x;
  if (w == 5u) return adapt_bits1.y;
  if (w == 6u) return adapt_bits1.z;
  return adapt_bits1.w;
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
  [unroll] for (uint i = 0u; i < 2u; ++i) {
    const uint2 p = gid.xy * uint2(32u, 16u) + gtid.xy + uint2(16u * i, 0u);
    if (p.x >= depth_width || p.y >= depth_height) continue;
    const uint2 at = p + uint2(depth_x, depth_y);
    const uint id = stencil_tex[at].y & 255u;
    const float d = depth_tex[at];
    const float q = (flags & CALIBRA_PERSON_FLAG_INVERTED) ? d : 1.f - d;
    const bool in_list = (id != 0u) && ((AdaptBitWord62(id >> 5u) & (1u << (id & 31u))) != 0u);
    picked_depth_out[p] = (in_list && isfinite(q) && q > extra2) ? q : 0.f;
    hero_out[p] = 0.f;
  }
}

#elif CALIBRA_PERSON_PASS == 63
Texture2D<float> picked_depth_tex : register(t0);
Texture2D<float> depth_tex : register(t1);
RWTexture2D<float> people_out : register(u0);

static const int ADAPT_REACH[12] = {1, 2, 4, 7, 12, 20, 32, 48, 72, 104, 144, 192};
static const int2 ADAPT_DIRS[8] = {
    int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1),
    int2(1, 1), int2(-1, 1), int2(1, -1), int2(-1, -1)
};

[numthreads(16, 16, 1)]
void main(uint2 p : SV_DispatchThreadID) {
  if (p.x >= depth_width || p.y >= depth_height) return;
  if (picked_depth_tex[p] > 0.f) {
    people_out[p] = 1.f;
    return;
  }
  const float d = depth_tex[p + uint2(depth_x, depth_y)];
  const float q = (flags & CALIBRA_PERSON_FLAG_INVERTED) ? d : 1.f - d;
  people_out[p] = 0.f;
  if (!(isfinite(q) && q > extra2)) return;
  const float band = clamp(0.6f * q, 0.04f, 0.2f) * q;
  const float k = max(1.f, round(float(depth_height) / 800.f * 1000.f)) / 1000.f;
  uint miss = 0u;
  [loop] for (uint dir = 0u; dir < 8u; ++dir) {
    bool hit = false;
    [loop] for (uint i = 0u; i < 12u; ++i) {
      const int2 at = int2(p) + ADAPT_DIRS[dir] * max(1, int(round(float(ADAPT_REACH[i]) * k)));
      if (any(at < 0) || at.x >= int(depth_width) || at.y >= int(depth_height)) break;
      const float v = picked_depth_tex[at];
      if (v > 0.f && abs(v - q) < band) {
        hit = true;
        break;
      }
    }
    if (!hit && ++miss > 1u) return;
  }
  people_out[p] = 1.f;
}

#elif CALIBRA_PERSON_PASS == 64
Texture2D<float4> source_copy_tex : register(t0);
Texture2D<float> depth_tex : register(t1);
Texture2D<uint2> stencil_tex : register(t2);
Texture2D<float> enclosed_tex : register(t3);
RWTexture2D<float4> target_out : register(u0);
RWBuffer<uint> pick_readback_out : register(u1);

uint SampleValidStencilId(int2 dp) {
  if ((flags & CALIBRA_PERSON_FLAG_HAS_STENCIL) == 0u) return 0u;
  if (dp.x < 0 || dp.y < 0 || dp.x >= int(depth_width) || dp.y >= int(depth_height)) return 0u;
  const uint2 at = uint2(depth_x, depth_y) + uint2(dp);
  const uint id = stencil_tex[at].y & 255u;
  if (id == 0u) return 0u;
  const float d = depth_tex[at];
  const float q = (flags & CALIBRA_PERSON_FLAG_INVERTED) ? d : 1.f - d;
  return (isfinite(q) && q > (1.f / 8192.f)) ? id : 0u;
}

int2 OutputToDepthPixel(int2 out_p, uint out_w, uint out_h) {
  const int2 dp = int2(floor((float2(out_p) + 0.5f) * float2(depth_width, depth_height) / float2(out_w, out_h)));
  return clamp(dp, int2(0, 0), int2(int(depth_width) - 1, int(depth_height) - 1));
}

bool IsHoverOutputPixel(int2 out_p, uint out_w, uint out_h, uint hover_id) {
  if (out_p.x < 0 || out_p.y < 0 || out_p.x >= int(out_w) || out_p.y >= int(out_h)) return false;
  return SampleValidStencilId(OutputToDepthPixel(out_p, out_w, out_h)) == hover_id;
}

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  const uint out_w = canvas_width;
  const uint out_h = canvas_height;
  const bool has_stencil = (flags & CALIBRA_PERSON_FLAG_HAS_STENCIL) != 0u;
  const uint hover_id = ((flags & CALIBRA_PERSON_PICK_FLAG_HOVER) != 0u)
      ? SampleValidStencilId(int2(pick_extra.x, pick_extra.y)) : 0u;
  if (dtid.x == 0u && dtid.y == 0u) {
    pick_readback_out[0] = hover_id;
    pick_readback_out[2] = out_w * out_h;
    pick_readback_out[3] = ((flags & CALIBRA_PERSON_PICK_FLAG_CLICK) != 0u)
        ? SampleValidStencilId(int2(pick_extra.z, pick_extra.w)) : 0u;
  }

  const bool in_bounds = (dtid.x < out_w && dtid.y < out_h);
  bool is_hover = false;
  if (in_bounds) {
    const int2 dp = OutputToDepthPixel(int2(dtid.xy), out_w, out_h);
    const uint id = has_stencil ? SampleValidStencilId(dp) : 0u;
    is_hover = (hover_id != 0u) && (id == hover_id);
    const bool has_selected = has_stencil && ((flags & CALIBRA_PERSON_PICK_FLAG_HAS_SELECTED) != 0u);
    const bool is_picked = has_selected && (enclosed_tex[uint2(dp)] > 0.5f);
    const bool has_any = (hover_id != 0u) || has_selected;

    const float4 src = source_copy_tex.Load(int3(dtid.xy, 0));
    const uint2 dst_p = uint2(tile_size, tile_width) + dtid.xy;
    if (!has_any) {
      target_out[dst_p] = src;
    } else {
      const uint enc = extra0;
      const uint prim = extra1;
      const float scale = extra2;
      const float3 lin = IsSdr(enc) ? SrgbDecode(saturate(src.rgb)) : ToSceneLinear(enc, prim, src.rgb, scale);
      if (all(isfinite(lin))) {
        bool is_edge = false;
        if (is_hover) {
          const int2 op = int2(dtid.xy);
          is_edge = !IsHoverOutputPixel(op + int2(-2, 0), out_w, out_h, hover_id) ||
                    !IsHoverOutputPixel(op + int2(2, 0), out_w, out_h, hover_id) ||
                    !IsHoverOutputPixel(op + int2(0, -2), out_w, out_h, hover_id) ||
                    !IsHoverOutputPixel(op + int2(0, 2), out_w, out_h, hover_id);
        }
        float3 out_lin = lin;
        if (is_picked) {
          out_lin = lerp(lin, float3(1.f, 0.f, 1.f), 0.6f);
          if (is_hover && is_edge) {
            out_lin = lerp(out_lin, float3(1.f, 1.f, 1.f), 0.5f);
          }
        } else if (is_hover) {
          out_lin = lin * 1.28f;
          if (IsSdr(enc)) out_lin = saturate(out_lin);
          if (is_edge) {
            out_lin = lerp(out_lin, float3(1.f, 1.f, 1.f), 0.5f);
          }
        } else {
          out_lin = lin * 0.093f;
        }
        const float3 stored = IsSdr(enc) ? SrgbEncode(GamutClip(out_lin)) : FromSceneLinear(enc, prim, out_lin, scale);
        if (all(isfinite(stored))) {
          target_out[dst_p] = float4(stored, src.a);
        }
      }
    }
  }

  const uint wave_hits = WaveActiveCountBits(is_hover);
  if (wave_hits > 0u && WaveIsFirstLane()) {
    InterlockedAdd(pick_readback_out[1], wave_hits);
  }
}

#elif CALIBRA_PERSON_PASS == 65
Texture2D<float> rr_depth_in : register(t0);
RWTexture2D<float> reversed_depth_out : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  if (dtid.x >= depth_width || dtid.y >= depth_height) return;
  const float z = rr_depth_in[dtid.xy];
  precise float q = 0.f;
  if (extra0 != 0u) {
    if (isfinite(z)) {
      q = ((flags & CALIBRA_PERSON_FLAG_INVERTED) != 0u) ? z : (1.f - z);
    }
  } else {
    if (z > 0.f && isfinite(z)) {
      precise const float inv_z = extra2 / z;
      q = min(inv_z, 1.f);
    }
  }
  reversed_depth_out[dtid.xy] = q;
}
#endif
