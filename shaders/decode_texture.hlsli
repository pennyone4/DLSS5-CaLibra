#ifndef CALIBRA_DECODE_TEXTURE_HLSLI
#define CALIBRA_DECODE_TEXTURE_HLSLI

#include "change_common.hlsli"
#include "vk_common.hlsli"

cbuffer DecodeTextureConstants : register(b0) {
  uint encoding;
  uint target_srgb;     // decode_texture_ps only: the RTV sRGB-encodes, so the shader writes linear values
  float input_scale;
  float transfer_strength;
  float color_strength;
  uint has_exposure;
  float exposure_factor;
  uint origin_x;        // decode_texture_cs only: the region's top-left corner in the target
  uint origin_y;
  uint width;           // the region: the output size
  uint height;
  uint upsampling;      // change-field reads: 0 direct (100%), 1 Classic (bilinear), 2 Edge-aware
  uint source_x;        // the region's top-left corner in the source
  uint source_y;
  uint options;         // OPTION_* (the primaries, Consistent transfer, the mask, split wipe)
  float chroma_clamp;   // stops; 0 = off
  float clarity;        // Clarity / 100.f (0..1)
};

Texture2D<float4> source_texture : register(t0);
#define CALIBRA_LOAD_SOURCE(pixel) source_texture.Load(int3((pixel), 0))
Texture2D<float4> change_texture : register(t1);
Texture2D<float> exposure_texture : register(t2);
Texture2D<float4> mask_texture : register(t3);  // CaLibra's copy of CALIBRA_MASK, read with OPTION_MASK

static const float SPATIAL_RADIUS = 1.5f;  // the tent's half-width, in work pixels
static const float RANGE_SIGMA = 0.5f;     // the range kernel's width, in stops
static const float MIN_WEIGHT = 1e-4f;     // below this total the edge-aware sample falls back to bilinear

// Classic: a bilinear sample of the change field at `position` (work pixels), clamped to its texels.
float3 ChangeBilinear(float2 position, uint2 size) {
  const float2 clamped = clamp(position, float2(0.f, 0.f), float2(size) - 1.f);
  const int2 first = int2(floor(clamped));
  const int2 last = min(first + 1, int2(size) - 1);
  const float2 fraction = clamped - float2(first);
  const float3 top = lerp(change_texture.Load(int3(first, 0)).xyz, change_texture.Load(int3(last.x, first.y, 0)).xyz, fraction.x);
  const float3 bottom = lerp(change_texture.Load(int3(first.x, last.y, 0)).xyz, change_texture.Load(int3(last, 0)).xyz, fraction.x);
  return lerp(top, bottom, fraction.y);
}

float3 ChangeEdgeAware(float2 position, uint2 size, float guide) {
  const int2 first = int2(floor(position));
  const int2 base = first + int2(position - float2(first) >= 0.5f);
  float3 sum = float3(0.f, 0.f, 0.f);
  float total = 0.f;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 tap = base + int2(x, y);
      const float2 gap = abs(position - float2(tap));  // not `distance`: an HLSL intrinsic
      const float spatial = max(1.f - gap.x / SPATIAL_RADIUS, 0.f) * max(1.f - gap.y / SPATIAL_RADIUS, 0.f);
      const float4 change = change_texture.Load(int3(clamp(tap, int2(0, 0), int2(size) - 1), 0));
      const float difference = guide - change.w;
      const float weight = spatial * exp(-difference * difference / (2.f * RANGE_SIGMA * RANGE_SIGMA));
      if (weight > 0.f && all(isfinite(change))) {
        sum += weight * change.xyz;
        total += weight;
      }
    }
  }
  return (total >= MIN_WEIGHT ? sum / total : ChangeBilinear(position, size));
}

// Log2 linear luminance at source pixel `p`, clamped to the active region; non-finite neighbors count as black.
float TapClarityLinear709(int2 p, int2 lo, int2 hi, float scale) {
  const float3 v = CALIBRA_LOAD_SOURCE(uint2(clamp(p, lo, hi))).rgb * scale;
  const float lum = (all(isfinite(v)) ? Luminance(v) : 0.f);
  return log2(max(lum, 0.f) + 1.f / 1024.f);
}

float TapClarityGeneral(int2 p, int2 lo, int2 hi, uint primaries, float scale) {
  const float3 raw = CALIBRA_LOAD_SOURCE(uint2(clamp(p, lo, hi))).rgb;
  const float3 v = (all(isfinite(raw)) ? LinearLight(encoding, primaries, raw, scale) : float3(0.f, 0.f, 0.f));
  return log2(max(Luminance(v), 0.f) + 1.f / 1024.f);
}

float ClarityStops(int2 p, float center_log, uint primaries, float scale, float strength) {
  const int2 lo = int2(source_x, source_y);
  const int2 hi = lo + int2(width, height) - 1;
  static const int2 dir[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
  float4 a, b;  // right, left, down, up at distance 1 and 2
  [branch] if (encoding == ENCODING_LINEAR_BT709 && primaries == PRIMARIES_AUTO) {
    [unroll] for (int i = 0; i < 4; ++i) {
      a[i] = TapClarityLinear709(p + dir[i], lo, hi, scale);
      b[i] = TapClarityLinear709(p + 2 * dir[i], lo, hi, scale);
    }
  } else {
    [unroll] for (int i = 0; i < 4; ++i) {
      a[i] = TapClarityGeneral(p + dir[i], lo, hi, primaries, scale);
      b[i] = TapClarityGeneral(p + 2 * dir[i], lo, hi, primaries, scale);
    }
  }
  const float d = 0.25f * (center_log - dot(a, 0.25f)) + 0.8f * (center_log - dot(b, 0.25f));
  const float y = strength * d;
  const float light = 0.5f * exp2(center_log);
  return y / (1.f + abs(y) / (encoding == ENCODING_LINEAR_BT709 ? 0.35f : 0.30f)) / (1.f + light * light);
}

float TapCode(int2 p, int2 lo, int2 hi, float3 weights) {
  const float3 raw = CALIBRA_LOAD_SOURCE(uint2(clamp(p, lo, hi))).rgb;
  return (all(isfinite(raw)) ? dot(saturate(raw), weights) : 0.f);
}

float ClarityStopsCoded(int2 p, float center_light, float scale, float strength) {
  const int2 lo = int2(source_x, source_y);
  const int2 hi = lo + int2(width, height) - 1;
  const bool sdr = IsSdr(encoding);
  const float3 weights = (sdr ? BT709_LUMINANCE : float3(0.2627f, 0.6780f, 0.0593f));
  const float c = TapCode(p, lo, hi, weights);
  static const int2 dir[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
  float4 a, b;
  [unroll] for (int i = 0; i < 4; ++i) {
    a[i] = TapCode(p + dir[i], lo, hi, weights);
    b[i] = TapCode(p + 2 * dir[i], lo, hi, weights);
  }
  const float d = 0.25f * (c - dot(a, 0.25f)) + 0.8f * (c - dot(b, 0.25f));
  const float m = saturate(c - d / 2.1f);  // two-ring weight sum 1.05; midpoint between center and neighbors
  float light, slope;  // midpoint linear light and d(light)/d(code)
  if (sdr) {
    const float base = (m + 0.055f) / 1.055f;
    light = (m <= 0.04045f ? m / 12.92f : pow(base, 2.4f));
    slope = (m <= 0.04045f ? 1.f / 12.92f : 2.4f / 1.055f * light / base);
  } else {
    const float power = pow(m, 1.f / PQ_M2);
    const float top = max(power - PQ_C1, 1e-6f);
    const float bottom = PQ_C2 - PQ_C3 * power;
    light = 10000.f * scale * pow(top / bottom, 1.f / PQ_M1);
    slope = light * (1.f / top + PQ_C3 / bottom) * power / (PQ_M1 * PQ_M2 * max(m, 1e-4f));
  }
  const float y = strength * d * slope * 1.442695f / (light + 1.f / 1024.f);
  const float half_light = 0.5f * (center_light + 1.f / 1024.f);
  return y / (1.f + abs(y) / 0.30f) / (1.f + half_light * half_light);
}

// The mask's R channel, bilinear at this output pixel whatever the mask's size, clamped to [0, 1]; 1 when not finite.
float MaskAt(uint2 pixel) {
  uint2 size;
  mask_texture.GetDimensions(size.x, size.y);
  const float2 position = (float2(pixel) + 0.5f) * (float2(size) / float2(width, height)) - 0.5f;
  const float2 clamped = clamp(position, float2(0.f, 0.f), float2(size) - 1.f);
  const int2 first = int2(floor(clamped));
  const int2 last = min(first + 1, int2(size) - 1);
  const float2 fraction = clamped - float2(first);
  const float top = lerp(mask_texture.Load(int3(first, 0)).r, mask_texture.Load(int3(last.x, first.y, 0)).r, fraction.x);
  const float bottom = lerp(mask_texture.Load(int3(first.x, last.y, 0)).r, mask_texture.Load(int3(last, 0)).r, fraction.x);
  const float value = lerp(top, bottom, fraction.y);
  return (isfinite(value) ? saturate(value) : 1.f);
}

// Region pixel `pixel` (0-based) in the stored encoding, with the source's alpha.
float4 DecodeTexturePixel(uint2 pixel) {
  const float4 source = CALIBRA_LOAD_SOURCE(uint2(source_x, source_y) + pixel);
  if ((options & OPTION_SPLIT_WIPE) != 0u && pixel.x < (options >> 16u)) {
    return source;
  }
  // SDR encoding can clamp infinities to finite values before linear conversion or guide computation.
  if (!all(isfinite(source.rgb))) return source;
  precise float scale = input_scale * GameExposure(has_exposure, exposure_texture.Load(int3(0, 0, 0)), exposure_factor);
  const uint primaries = options & OPTION_PRIMARIES_MASK;
  float3 change;
  if (upsampling == 0u) {
    change = change_texture.Load(int3(pixel, 0)).xyz;
  } else {
    uint2 size;
    change_texture.GetDimensions(size.x, size.y);
    const float2 position = (float2(pixel) + 0.5f) * (float2(size) / float2(width, height)) - 0.5f;
    if (upsampling == 2u) {
      // Edge-aware guide stays on the unmodified source pixel.
      const float3 model = EncodeModel(encoding, primaries, source.rgb, scale);
      change = ChangeEdgeAware(position, size, log2(max(Luminance(SrgbDecode(model)), 0.f) + ChangeEpsilon(encoding)));
    } else {
      change = ChangeBilinear(position, size);
    }
  }
  // The mask scales only NR's change; clarity still applies when NR change or mask is 0.
  if ((options & OPTION_MASK) != 0u) {
    change *= MaskAt(pixel);
  }
  const float3 original =
      (IsSdr(encoding) ? SrgbDecode(saturate(source.rgb)) : ToSceneLinear(encoding, primaries, source.rgb, scale));
  if (!all(isfinite(original)) || !all(isfinite(change))) return source;
  float gain;
  [branch] if (IsSdr(encoding) || encoding == ENCODING_PQ_BT2100) {
    gain = exp2(ClarityStopsCoded(int2(source_x, source_y) + int2(pixel), max(Luminance(original), 0.f), scale, clarity));
    if (IsSdr(encoding)) {
      const float top = max(original.r, max(original.g, original.b)) * exp2(transfer_strength * change.x);
      gain = min(gain, max(1.f, 1.f / max(top, 1e-3f)));
    }
  } else {
    const float center_log = log2(max(Luminance(original), 0.f) + 1.f / 1024.f);
    gain = exp2(ClarityStops(int2(source_x, source_y) + int2(pixel), center_log, primaries, scale, clarity));
  }
  if (!isfinite(gain)) return source;
  const float3 clear_original = original * gain;
  if (!all(isfinite(clear_original))) return source;
  const float3 rebuilt =
      (all(change == float3(0.f, 0.f, 0.f))
           ? clear_original
           : Rebuild(encoding, clear_original, change, transfer_strength, color_strength, options, chroma_clamp));
  const float3 stored =
      (IsSdr(encoding) ? SrgbEncode(GamutClip(rebuilt)) : FromSceneLinear(encoding, primaries, rebuilt, scale));
  return float4(all(isfinite(stored)) ? stored : source.rgb, source.a);
}

#endif  // CALIBRA_DECODE_TEXTURE_HLSLI
