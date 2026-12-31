#include "../src/color/shader_values.h"
#include "vk_common.hlsli"

cbuffer FlowConstants : register(b0) {
  uint image_width;
  uint image_height;
  uint flags;
  float keep;
  float gamma;
  float motion_scale_x;
  float motion_scale_y;
  uint motion_x;
  uint motion_y;
  uint motion_width;
  uint motion_height;
  uint reserved0;
  uint4 reserved1;
};

Texture2D<float4> change_texture : register(t0);
Texture2D<float4> previous_texture : register(t1);
Texture2D<float4> motion_texture : register(t2);
Texture2D<float2> previous_motion : register(t3);
CALIBRA_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> current_texture : register(u0);
CALIBRA_IMAGE_FORMAT("rg16f") RWTexture2D<float2> current_motion : register(u1);

#ifndef CALIBRA_FLOW_CLASSIC
#define CALIBRA_FLOW_CLASSIC 0
#endif
#if CALIBRA_FLOW_CLASSIC
// The classic network's from-zero edits jitter about twice as far as the light one's, which every edit threshold below was set for.
float4 Scaled(float4 v) { return float4(v.xyz * CALIBRA_FLOW_CLASSIC_EDIT_SCALE, v.w); }
#define PREVIOUS(tap) Scaled(previous_texture.Load(tap))
#define CHANGE(tap) Scaled(change_texture.Load(tap))
#else
#define PREVIOUS(tap) previous_texture.Load(tap)
#define CHANGE(tap) change_texture.Load(tap)
#endif

// 8x8 group + 1px apron caches the 3x3 change neighbourhood across 64 threads (100 loads vs 576).
groupshared float4 s_change[10][10];

float2 MotionAt(uint2 pixel, uint2 image) {
  if ((flags & CALIBRA_FLOW_FLAG_VECTORS) == 0u) return 0.f;
  const uint2 rect = uint2(motion_width, motion_height);
  const float2 uv = (float2(pixel) + 0.5f) / float2(image);
  const uint2 texel = uint2(motion_x, motion_y) + min(uint2(uv * float2(rect)), rect - 1u);
  const float2 mv = motion_texture.Load(int3(texel, 0)).xy
                    * float2(motion_scale_x, motion_scale_y) / float2(rect) * float2(image);
  return all(isfinite(mv)) ? mv : 0.f;
}

float4 CubicWeights(float f) {
  const float f2 = f * f;
  const float f3 = f2 * f;
  return float4(-0.5f * f + f2 - 0.5f * f3, 1.f - 2.5f * f2 + 1.5f * f3,
                0.5f * f + 2.f * f2 - 1.5f * f3, -0.5f * f2 + 0.5f * f3);
}

float4 MeanWeights(float f) {
  const float omf = 1.f - f;
  const float a = -f * omf * (2.f - f) / 6.f + 0.25f * omf;
  const float b = f * (f * f - 1.f) / 6.f + 0.25f * f;
  return float4(a, omf - 2.f * a + b, f + a - 2.f * b, b);
}

float4 Stabilize(float4 c, int2 pixel, uint2 local, int2 last, float2 mv) {
  const float2 p1 = float2(pixel) + mv;
  if (any(p1 < 0.f) || any(p1 > float2(last))) return c;

  const int2 base = int2(floor(p1));
  const float2 f = p1 - float2(base);
  float4 center[4];
  float2 center_mv[4];
  float dmv = 0.f;
  [unroll] for (int y = 0; y < 2; ++y) {
    [unroll] for (int x = 0; x < 2; ++x) {
      const int3 tap = int3(min(base + int2(x, y), last), 0);
      center[y * 2 + x] = PREVIOUS(tap);
      const float2 old_mv = previous_motion.Load(tap);
      if (!all(isfinite(old_mv))) return c;
      center_mv[y * 2 + x] = old_mv;
      dmv = max(dmv, length(old_mv - mv));
    }
  }
  const float4 hb = lerp(lerp(center[0], center[1], f.x), lerp(center[2], center[3], f.x), f.y);
  if (!all(isfinite(hb))) return c;

  float reject = 0.f;
  [branch] if (dmv > CALIBRA_FLOW_MOTION_START) {
    // Camera acceleration changes the whole ring together. A disocclusion leaves a motion edge.
    const float radius = clamp(CALIBRA_FLOW_RING_SCALE * dmv, CALIBRA_FLOW_RING_MIN, CALIBRA_FLOW_RING_MAX);
    const float2 dirs[8] = {
        float2(1.f, 0.f), float2(-1.f, 0.f), float2(0.f, 1.f), float2(0.f, -1.f),
        float2(0.7071f, 0.7071f), float2(-0.7071f, 0.7071f),
        float2(0.7071f, -0.7071f), float2(-0.7071f, -0.7071f),
    };
    float edge = 0.f;
    [unroll] for (int i = 1; i < 4; ++i) {
      edge = max(edge, length(center_mv[i] - center_mv[0]));
    }
    [unroll] for (int i = 0; i < 8; ++i) {
      const int2 tap = clamp(int2(round(p1 + dirs[i] * radius)), 0, last);
      const float2 old_mv = previous_motion.Load(int3(tap, 0));
      if (!all(isfinite(old_mv))) return c;
      edge = max(edge, length(old_mv - center_mv[0]));
    }
    reject = smoothstep(CALIBRA_FLOW_MOTION_START, CALIBRA_FLOW_MOTION_END, dmv)
        * smoothstep(CALIBRA_FLOW_RING_EDGE_START, CALIBRA_FLOW_RING_EDGE_END, edge / dmv);
  }

  const bool fresh = (flags & CALIBRA_FLOW_FLAG_FRESH) != 0u;
  [branch] if (fresh) {
    float min_luma = c.w;
    float max_luma = c.w;
    float3 min_edit = c.xyz;
    float3 max_edit = c.xyz;
    [unroll] for (int y = -1; y <= 1; ++y) {
      [unroll] for (int x = -1; x <= 1; ++x) {
        if (x != 0 || y != 0) {
          const float4 nb = s_change[int(local.y) + y][int(local.x) + x];
          min_luma = min(min_luma, nb.w);
          max_luma = max(max_luma, nb.w);
          min_edit = min(min_edit, nb.xyz);
          max_edit = max(max_edit, nb.xyz);
        }
      }
    }

    float motion_u = 0.f;
    float motion_v = 0.f;
    [branch] if (reject > 0.f && dmv > CALIBRA_FLOW_FRESH_MOTION_DMV_START && keep > 0.f) {
      const float m_e = hb.x - c.x;
      const float m_r = max_luma - min_luma;
      const float m_prev_min_x = min(min(center[0].x, center[1].x), min(center[2].x, center[3].x));
      const float m_prev_max_x = max(max(center[0].x, center[1].x), max(center[2].x, center[3].x));
      const float m_j = max(max_edit.x - min_edit.x, m_prev_max_x - m_prev_min_x);
      const float m_d = abs(hb.w - c.w);
      const float m_gap = max(0.f, max(hb.w - max_luma, min_luma - hb.w));
      const float m_gate_gap = 1.f - smoothstep(CALIBRA_FLOW_GAP_START, CALIBRA_FLOW_GAP_END, m_gap);
      const float m_p =
          smoothstep(CALIBRA_FLOW_FRESH_MOTION_DMV_START, CALIBRA_FLOW_FRESH_MOTION_DMV_END, dmv)
          * smoothstep(CALIBRA_FLOW_FRESH_MOTION_REJECT_START, CALIBRA_FLOW_FRESH_MOTION_REJECT_END, reject)
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MOTION_DIFF_START, CALIBRA_FLOW_FRESH_MOTION_DIFF_END, m_d))
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MOTION_ERR_START, CALIBRA_FLOW_FRESH_MOTION_ERR_END, abs(m_e)))
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MOTION_SPAN_START, CALIBRA_FLOW_FRESH_MOTION_SPAN_END, m_j))
          * smoothstep(CALIBRA_FLOW_FRESH_MOTION_RAW_START, CALIBRA_FLOW_FRESH_MOTION_RAW_END, m_r)
          * m_gate_gap;
      const float m_u = keep * m_p * clamp(m_e, -CALIBRA_FLOW_FRESH_MOTION_CAP, CALIBRA_FLOW_FRESH_MOTION_CAP);
      const float m_v = c.x + m_u;
      if (m_u != 0.f && isfinite(m_u) && isfinite(m_v)) {
        motion_u = m_u;
        motion_v = m_v;
      }
    }

    const float gap = max(0.f, max(hb.w - max_luma, min_luma - hb.w));
    const float gate_gap = 1.f - smoothstep(CALIBRA_FLOW_GAP_START, CALIBRA_FLOW_GAP_END, gap);
    const float gate_luma = 1.f - smoothstep(CALIBRA_FLOW_LUMA_START, CALIBRA_FLOW_LUMA_END, abs(hb.w - c.w));
    const float gate_motion = 1.f - reject;
    const float weight = keep * gate_gap * gate_luma * gate_motion;
    if (weight == 0.f) return (motion_u != 0.f ? float4(motion_v, c.yzw) : c);

    float3 h = center[0].xyz;
    float prev_mean = 0.f;
    const bool subpixel = any(f != 0.f);
    [branch] if (subpixel) {
      const float4 wx = CubicWeights(f.x);
      const float4 wy = CubicWeights(f.y);
      const float4 mwx = MeanWeights(f.x);
      const float4 mwy = MeanWeights(f.y);
      h = 0.f;
      [unroll] for (int y = -1; y <= 2; ++y) {
        float row_mean = 0.f;
        [unroll] for (int x = -1; x <= 2; ++x) {
          float3 tap;
          if (x >= 0 && x < 2 && y >= 0 && y < 2) {
            tap = center[y * 2 + x].xyz;
          } else {
            tap = PREVIOUS(int3(clamp(base + int2(x, y), 0, last), 0)).xyz;
          }
          h += wx[x + 1] * wy[y + 1] * tap;
          row_mean += mwx[x + 1] * tap.x;
        }
        prev_mean += mwy[y + 1] * row_mean;
      }
      if (!all(isfinite(h))) return c;
      const float3 lower = min(min(center[0].xyz, center[1].xyz), min(center[2].xyz, center[3].xyz));
      const float3 upper = max(max(center[0].xyz, center[1].xyz), max(center[2].xyz, center[3].xyz));
      h = clamp(h, lower, upper);
    }

    const float3 scale = float3(CALIBRA_FLOW_FRESH_SCALE_LUMA, CALIBRA_FLOW_FRESH_SCALE_CHROMA,
                                CALIBRA_FLOW_FRESH_SCALE_CHROMA);
    const float3 prev_min = min(min(center[0].xyz, center[1].xyz), min(center[2].xyz, center[3].xyz));
    const float3 prev_max = max(max(center[0].xyz, center[1].xyz), max(center[2].xyz, center[3].xyz));
    const float3 sep = max(prev_min - max_edit, min_edit - prev_max);
    const float3 outside = h - clamp(h, min_edit, max_edit);
    const float luma_diff = abs(hb.w - c.w);
    const float3 unsafe =
        smoothstep(CALIBRA_FLOW_FRESH_LUMA_DIFF_START, CALIBRA_FLOW_FRESH_LUMA_DIFF_END, luma_diff)
        * smoothstep(CALIBRA_FLOW_FRESH_OUTSIDE_START, CALIBRA_FLOW_FRESH_OUTSIDE_END, abs(outside) / scale);
    const float3 jump = smoothstep(CALIBRA_FLOW_FRESH_JUMP_START, CALIBRA_FLOW_FRESH_JUMP_END,
                                   (sep - (max_edit - min_edit)) / scale);
    const float3 delta = (h - c.xyz) - outside * max(unsafe, jump);
    const float luma_range = max_edit.x - min_edit.x;
    const float raw_range = max_luma - min_luma;
    const float speed = length(mv);
    const float luma_err = abs(h.x - c.x);
    const float luma_unc = abs(h.x - hb.x);
    const float boundary = smoothstep(CALIBRA_FLOW_FRESH_BOUNDARY_START, CALIBRA_FLOW_FRESH_BOUNDARY_END, reject);
    const float trust_risk = max(max(CALIBRA_FLOW_FRESH_TRUST_RISK_DIF * luma_diff,
                                     CALIBRA_FLOW_FRESH_TRUST_RISK_UNC * luma_unc),
                                 CALIBRA_FLOW_FRESH_TRUST_RISK_ERR * luma_err);
    const float trust =
        smoothstep(CALIBRA_FLOW_FRESH_TRUST_RAW_START, CALIBRA_FLOW_FRESH_TRUST_RAW_END, raw_range)
        * smoothstep(CALIBRA_FLOW_FRESH_TRUST_SPEED_START, CALIBRA_FLOW_FRESH_TRUST_SPEED_END, speed)
        * (1.f - smoothstep(CALIBRA_FLOW_FRESH_TRUST_RISK_START, CALIBRA_FLOW_FRESH_TRUST_RISK_END, trust_risk))
        * (1.f - boundary);
    const float luma_follow =
        CALIBRA_FLOW_FRESH_FOLLOW_MIN
        + CALIBRA_FLOW_FRESH_FOLLOW_SPAN
              * smoothstep(CALIBRA_FLOW_FRESH_FOLLOW_START, CALIBRA_FLOW_FRESH_FOLLOW_END,
                           max(abs(delta.x), luma_diff)
                               + CALIBRA_FLOW_FRESH_FOLLOW_RANGE_WEIGHT * luma_range);
    float3 threshold = CALIBRA_FLOW_GAP_WEIGHT * gap + gamma * abs(h - hb.xyz);
    threshold.x = CALIBRA_FLOW_GAP_WEIGHT * gap * luma_follow
                      * (1.f - CALIBRA_FLOW_FRESH_TRUST_GAP_DAMP * trust)
                  + gamma * luma_unc;
    const float3 mag = max(abs(delta) - threshold, 0.f);
    const float flat = 1.f - smoothstep(CALIBRA_FLOW_FRESH_FLAT_START, CALIBRA_FLOW_FRESH_FLAT_END, raw_range);
    const float3 step_cap = float3(CALIBRA_FLOW_FRESH_STEP_LUMA, CALIBRA_FLOW_FRESH_STEP_CHROMA,
                                   CALIBRA_FLOW_FRESH_STEP_CHROMA);
    const float3 pull = (1.f - keep) * min(mag, step_cap);
    const float luma_texture =
        1.f - CALIBRA_FLOW_FRESH_TEXTURE_DAMP
                  * smoothstep(CALIBRA_FLOW_FRESH_TEXTURE_START, CALIBRA_FLOW_FRESH_TEXTURE_END, luma_range);
    float3 adv = flat * min(CALIBRA_FLOW_FRESH_ADV_RATIO * mag,
                            CALIBRA_FLOW_FRESH_ADV_SPEED * speed * scale);
    adv.x = flat * min(CALIBRA_FLOW_FRESH_ADV_RATIO * mag.x * luma_texture,
                       CALIBRA_FLOW_FRESH_ADV_SPEED * speed)
            * luma_follow;
    const float still = flat * (1.f - smoothstep(CALIBRA_FLOW_FRESH_STILL_SPEED_START,
                                                 CALIBRA_FLOW_FRESH_STILL_SPEED_END, speed));
    const float3 amount = mag - pull - keep * adv;
    const float3 blended = amount + still * (keep * keep * mag - amount);
    const float3 signed_blended = sign(delta) * blended;
    const float base_gate = gate_gap * gate_luma * gate_motion;
    float4 old_out = c;
    if (!all(signed_blended == 0.f)) {
      const float edge_range = smoothstep(CALIBRA_FLOW_FRESH_EDGE_RANGE_START, CALIBRA_FLOW_FRESH_EDGE_RANGE_END,
                                          luma_range);
      const float edge_diff = smoothstep(CALIBRA_FLOW_FRESH_EDGE_DIFF_START, CALIBRA_FLOW_FRESH_EDGE_DIFF_END,
                                         luma_err);
      const float edge_strong = smoothstep(CALIBRA_FLOW_FRESH_STRONG_START, CALIBRA_FLOW_FRESH_STRONG_END,
                                           luma_err);
      const float edge_mismatch =
          smoothstep(CALIBRA_FLOW_FRESH_EDGE_MISMATCH_START, CALIBRA_FLOW_FRESH_EDGE_MISMATCH_END,
                     max(luma_diff, luma_unc) * (1.f + CALIBRA_FLOW_FRESH_STRONG_MISMATCH_BOOST * edge_strong));
      const float edge_factor = (1.f - edge_range * edge_diff * edge_mismatch * (1.f - trust))
                                * (1.f - boundary * edge_strong);
      const float gate = base_gate * edge_factor;
      if (gate != 0.f) {
        const float4 candidate = float4(c.xyz + gate * signed_blended, c.w);
        if (all(isfinite(candidate))) old_out = candidate;
      }
    }

    const float guide_mismatch = max(luma_diff, luma_unc);
    [branch] if (luma_range > CALIBRA_FLOW_FRESH_EDGE_RANGE_START
                 && raw_range > CALIBRA_FLOW_FRESH_GUIDE_RAW_START
                 && guide_mismatch > CALIBRA_FLOW_FRESH_GUIDE_MISMATCH_START
                 && boundary < 1.f
                 && luma_err < CALIBRA_FLOW_FRESH_GUIDE_CURR_END) {
      const float4 guide_raw = float4(center[0].w, center[1].w, center[2].w, center[3].w);
      const float4 guide_edit = float4(center[0].x, center[1].x, center[2].x, center[3].x);
      const float4 guide_dx = guide_raw - 0.25f * (guide_raw.x + guide_raw.y + guide_raw.z + guide_raw.w);
      const float4 guide_de = guide_edit - 0.25f * (guide_edit.x + guide_edit.y + guide_edit.z + guide_edit.w);
      const float guide_var = dot(guide_dx, guide_dx);
      const float guide_evar = dot(guide_de, guide_de);
      const float guide_cov = dot(guide_dx, guide_de);
      const float guide_slope = guide_cov / max(guide_var, CALIBRA_FLOW_FRESH_GUIDE_VAR_FLOOR);
      const float guide_r2 =
          (guide_cov * guide_cov) / max(guide_var * guide_evar, CALIBRA_FLOW_FRESH_GUIDE_R2_FLOOR);
      const float guide_fit =
          smoothstep(CALIBRA_FLOW_FRESH_GUIDE_FIT_START, CALIBRA_FLOW_FRESH_GUIDE_FIT_END, guide_r2)
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_GUIDE_SLOPE_START, CALIBRA_FLOW_FRESH_GUIDE_SLOPE_END,
                              abs(guide_slope)));
      const float guide_a = guide_slope * (min_luma - c.w);
      const float guide_b = guide_slope * (max_luma - c.w);
      const float guide_end_err = max(abs(min(guide_a, guide_b) + c.x - min_edit.x),
                                      abs(max(guide_a, guide_b) + c.x - max_edit.x));
      const float guide_pred = hb.x + guide_slope * (c.w - hb.w);
      const float guide_edge_range =
          smoothstep(CALIBRA_FLOW_FRESH_EDGE_RANGE_START, CALIBRA_FLOW_FRESH_EDGE_RANGE_END, luma_range);
      const float guide_w =
          base_gate * guide_fit * guide_edge_range
          * smoothstep(CALIBRA_FLOW_FRESH_GUIDE_VAR_START, CALIBRA_FLOW_FRESH_GUIDE_VAR_END, guide_var)
          * smoothstep(CALIBRA_FLOW_FRESH_GUIDE_RAW_START, CALIBRA_FLOW_FRESH_GUIDE_RAW_END, raw_range)
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_GUIDE_ERR_START, CALIBRA_FLOW_FRESH_GUIDE_ERR_END, guide_end_err))
          * smoothstep(CALIBRA_FLOW_FRESH_GUIDE_MISMATCH_START, CALIBRA_FLOW_FRESH_GUIDE_MISMATCH_END, guide_mismatch)
          * (1.f - boundary)
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_GUIDE_PRED_START, CALIBRA_FLOW_FRESH_GUIDE_PRED_END,
                              abs(guide_pred - c.x)))
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_GUIDE_CURR_START, CALIBRA_FLOW_FRESH_GUIDE_CURR_END, luma_err));
      if (guide_w != 0.f && isfinite(guide_w)) {
        const float guided = c.x + CALIBRA_FLOW_FRESH_GUIDE_KEEP_SCALE * keep * (guide_pred - c.x);
        const float add_x = guide_w * (guided - old_out.x);
        if (add_x != 0.f && isfinite(add_x)) {
          const float next_x = old_out.x + add_x;
          if (isfinite(next_x)) old_out.x = next_x;
        }
      }
    }

    const float mean_frac = max(f.x * (1.f - f.x), f.y * (1.f - f.y));
    [branch] if (subpixel
                 && boundary < 1.f
                 && mean_frac > CALIBRA_FLOW_FRESH_MEAN_FRAC_START
                 && raw_range > CALIBRA_FLOW_FRESH_MEAN_RAW_START
                 && luma_range > CALIBRA_FLOW_FRESH_MEAN_EDIT_LO_START
                 && luma_range < CALIBRA_FLOW_FRESH_MEAN_EDIT_HI_END
                 && luma_err < CALIBRA_FLOW_FRESH_MEAN_CURR_END) {
      const float4 c_tl = s_change[local.y - 1u][local.x - 1u];
      const float4 c_tr = s_change[local.y - 1u][local.x + 1u];
      const float4 c_bl = s_change[local.y + 1u][local.x - 1u];
      const float4 c_br = s_change[local.y + 1u][local.x + 1u];
      const float cur_row0 = 0.25f * (c_tl.x + c_tr.x) + 0.5f * s_change[local.y - 1u][local.x].x;
      const float cur_row1 = 0.25f * (s_change[local.y][local.x - 1u].x + s_change[local.y][local.x + 1u].x) + 0.5f * c.x;
      const float cur_row2 = 0.25f * (c_bl.x + c_br.x) + 0.5f * s_change[local.y + 1u][local.x].x;
      const float cur_mean = 0.25f * (cur_row0 + cur_row2) + 0.5f * cur_row1;
      const float mean_shift = prev_mean - cur_mean;
      const float4 corner_w = float4(c_tl.w, c_tr.w, c_bl.w, c_br.w);
      const float4 corner_mid = min(abs(corner_w - c.w), min(corner_w - min_luma, max_luma - corner_w));
      const float mean_spread = corner_mid.x + corner_mid.y + corner_mid.z + corner_mid.w;
      const float mean_w =
          base_gate * (1.f - boundary)
          * smoothstep(CALIBRA_FLOW_FRESH_MEAN_FRAC_START, CALIBRA_FLOW_FRESH_MEAN_FRAC_END, mean_frac)
          * smoothstep(CALIBRA_FLOW_FRESH_MEAN_SPREAD_START, CALIBRA_FLOW_FRESH_MEAN_SPREAD_END, mean_spread)
          * smoothstep(CALIBRA_FLOW_FRESH_MEAN_RAW_START, CALIBRA_FLOW_FRESH_MEAN_RAW_END, raw_range)
          * smoothstep(CALIBRA_FLOW_FRESH_MEAN_EDIT_LO_START, CALIBRA_FLOW_FRESH_MEAN_EDIT_LO_END, luma_range)
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MEAN_SHIFT_START, CALIBRA_FLOW_FRESH_MEAN_SHIFT_END,
                              abs(mean_shift)))
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MEAN_CURR_START, CALIBRA_FLOW_FRESH_MEAN_CURR_END, luma_err))
          * (1.f - smoothstep(CALIBRA_FLOW_FRESH_MEAN_EDIT_HI_START, CALIBRA_FLOW_FRESH_MEAN_EDIT_HI_END,
                              luma_range));
      if (mean_w != 0.f && isfinite(mean_w) && isfinite(mean_shift)) {
        const float target_x = c.x + CALIBRA_FLOW_FRESH_MEAN_KEEP_SCALE * keep * mean_shift;
        const float add_x = mean_w * (target_x - old_out.x);
        if (add_x != 0.f && isfinite(add_x)) {
          const float next_x = old_out.x + add_x;
          if (isfinite(next_x)) old_out.x = next_x;
        }
      }
    }
    if (motion_u != 0.f && (motion_v - old_out.x) * motion_u > 0.f) {
      old_out.x = motion_v;
    }
    return old_out;
  } else {
    float min_luma = c.w;
    float max_luma = c.w;
    [unroll] for (int y = -1; y <= 1; ++y) {
      [unroll] for (int x = -1; x <= 1; ++x) {
        if (x != 0 || y != 0) {
          const float luma = s_change[int(local.y) + y][int(local.x) + x].w;
          min_luma = min(min_luma, luma);
          max_luma = max(max_luma, luma);
        }
      }
    }
    const float gap = max(0.f, max(hb.w - max_luma, min_luma - hb.w));
    const float gate_gap = 1.f - smoothstep(CALIBRA_FLOW_GAP_START, CALIBRA_FLOW_GAP_END, gap);
    const float gate_luma = 1.f - smoothstep(CALIBRA_FLOW_LUMA_START, CALIBRA_FLOW_LUMA_END, abs(hb.w - c.w));
    const float gate_motion = 1.f - reject;
    const float weight = keep * gate_gap * gate_luma * gate_motion;
    if (weight == 0.f) return c;

    float3 h = center[0].xyz;
    [branch] if (any(f != 0.f)) {
      const float4 wx = CubicWeights(f.x);
      const float4 wy = CubicWeights(f.y);
      h = 0.f;
      [unroll] for (int y = -1; y <= 2; ++y) {
        [unroll] for (int x = -1; x <= 2; ++x) {
          float3 tap;
          if (x >= 0 && x < 2 && y >= 0 && y < 2) {
            tap = center[y * 2 + x].xyz;
          } else {
            tap = PREVIOUS(int3(clamp(base + int2(x, y), 0, last), 0)).xyz;
          }
          h += wx[x + 1] * wy[y + 1] * tap;
        }
      }
      if (!all(isfinite(h))) return c;
      const float3 lower = min(min(center[0].xyz, center[1].xyz), min(center[2].xyz, center[3].xyz));
      const float3 upper = max(max(center[0].xyz, center[1].xyz), max(center[2].xyz, center[3].xyz));
      h = clamp(h, lower, upper);
    }

    float3 d = h - c.xyz;
    const float3 threshold = CALIBRA_FLOW_GAP_WEIGHT * gap + gamma * abs(h - hb.xyz);
    d = sign(d) * max(abs(d) - threshold, 0.f);
    const float3 scaled = d / CALIBRA_FLOW_SOFT_CAP;
    d = d / sqrt(1.f + scaled * scaled);
    if (all(d == 0.f)) return c;  // Preserve the input's bits, including signed zero.
    const float4 result = float4(c.xyz + weight * d, c.w);
    return all(isfinite(result)) ? result : c;
  }
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gidx : SV_GroupIndex) {
  const uint2 image = uint2(image_width, image_height);
  if ((flags & CALIBRA_FLOW_FLAG_RESET) != 0u) {
    if (any(id.xy >= image)) return;
    current_motion[id.xy] = MotionAt(id.xy, image);
    current_texture[id.xy] = change_texture.Load(int3(id.xy, 0));
    return;
  }
  const int2 last = int2(image) - 1;
  const int2 group_origin = int2(gid.xy) * 8 - 1;
  {
    const uint sy0 = gidx / 10u;
    const uint sx0 = gidx - sy0 * 10u;
    s_change[sy0][sx0] = CHANGE(int3(clamp(group_origin + int2(int(sx0), int(sy0)), 0, last), 0));
    if (gidx < 36u) {
      const uint slot1 = gidx + 64u;
      const uint sy1 = slot1 / 10u;
      const uint sx1 = slot1 - sy1 * 10u;
      s_change[sy1][sx1] = CHANGE(int3(clamp(group_origin + int2(int(sx1), int(sy1)), 0, last), 0));
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (any(id.xy >= image)) return;
  const uint2 local = gtid.xy + 1u;
  const float4 c = s_change[local.y][local.x];
  const float2 mv = MotionAt(id.xy, image);
  current_motion[id.xy] = mv;
#if CALIBRA_FLOW_CLASSIC
  const float4 raw = change_texture.Load(int3(id.xy, 0));
  const float4 calmed = Stabilize(c, int2(id.xy), local, last, mv);
  current_texture[id.xy] = all(calmed.xyz == c.xyz) ? raw : float4(calmed.xyz / CALIBRA_FLOW_CLASSIC_EDIT_SCALE, raw.w);  // untouched: the input's own bits
#else
  current_texture[id.xy] = Stabilize(c, int2(id.xy), local, last, mv);
#endif
}
