#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "nr/types.hpp"

namespace calibra::look {
// Anti-flicker stabilization mode (retired STATIC=1 maps to MOTION on load).
enum class StabilizeMode : uint32_t {
  OFF = 0u,
  MOTION = 2u,  // reprojected along the motion vectors; without them, change-gated static
};

// Shape multipliers and limits, in the order of operations.
struct ShapeSettings {
  float tone = 1.f;           // k_T, Large-scale tone
  float detail = 1.f;         // k_F, Fine detail
  float halo = 0.f;           // h, Halo suppression
  float brighten = 1.f;       // k_B
  float darken = 1.f;         // k_D
  float color = 1.f;          // k_C: movement toward or away from grey
  float hue = 1.f;            // k_H: the hue turn
  float shadows = 1.f;        // k_sh
  float midtones = 1.f;       // k_mid
  float highlights = 1.f;     // k_hi
  float edit_strength = 1.f;  // k_E
  float max_brighten = 0.f;   // M_B, stops; 0 = no limit
  float max_darken = 0.f;     // M_D, stops; 0 = no limit
  float max_color = 0.f;      // M_C, normalised chroma; 0 = no limit
  friend bool operator==(const ShapeSettings&, const ShapeSettings&) = default;
};

// Shape result and its rows. All live: none restarts NR's history.
struct LookSettings {
  bool enabled = true;
  ShapeSettings shape;
  float detail_radius = 2.f;  // % of the work image's height: where broad change ends
  StabilizeMode stabilize = StabilizeMode::MOTION;
  float stabilize_ms = 250.f;  // τ
  bool stabilize_detail = false;
  friend bool operator==(const LookSettings&, const LookSettings&) = default;
};

// Whether the look stage runs: Shape result is on and a control would change NR's result.
[[nodiscard]] bool LookRuns(const LookSettings& settings);

struct Float2 { float x = 0.f; float y = 0.f; };
struct Float4 { float x = 0.f; float y = 0.f; float z = 0.f; float w = 0.f; };

[[nodiscard]] float SmoothStep(float low, float high, float value);  // HLSL's smoothstep
// ℓ_O, the tone key in scene stops against diffuse white, from the change field's guide ℓ_M:
// Neutwo's luminance inverse on HDR paths (encode's gamut clip keeps luminance), the value itself on SDR.
[[nodiscard]] float ToneKey(bool sdr, float guide);
struct ToneWeights { float shadows = 0.f; float midtones = 0.f; float highlights = 0.f; };
[[nodiscard]] ToneWeights WeighTone(float key);  // tonal bands; they sum to 1
struct ChromaSplit { Float2 radial; Float2 tangential; };  // R(δ): toward or away from grey; T(δ): the hue turn
// δ split along NR's input chroma κ_M; near grey only saturation is meaningful, so all of it is radial.
[[nodiscard]] ChromaSplit SplitChroma(Float2 delta, Float2 basis);
// Soft limit, value / sqrt(1 + (value/limit)²): 0.71·limit at the limit; 0 = no limit.
[[nodiscard]] float SoftLimit(float value, float limit);
[[nodiscard]] Float2 LimitChroma(Float2 delta, float limit);

// One pixel's broad/fine change bands, halo reference, model guide and input chroma for the shape pass.
struct ShapeInput {
  float low = 0.f;        // ã_low: the broad change (stabilised with Stabilize on), stops
  float high = 0.f;       // ã_high: the fine change a − a_low (stabilised with Stabilize detail)
  Float2 chroma_low;      // δ̃_low
  Float2 chroma_high;     // δ̃_high
  float reference = 0.f;  // a_ref: the halo's wider band
  float peak = 0.f;       // P_max: the brightest ℓ_M within the radius
  float guide = 0.f;      // ℓ_M
  Float2 basis;           // κ_M: NR's input chroma
};
struct ShapedChange { float stops = 0.f; Float2 chroma; };  // (a*, δ*)
// Shapes the bands, halo, sign, chroma and tonal weights, then applies soft limits and the safety clamp. Compose applies the mask; non-finite output is no change.
[[nodiscard]] ShapedChange ShapeChange(const ShapeInput& input, const ShapeSettings& settings, bool sdr);

// CPU twins for >100% excess protection (shaders/look_protect_cs.hlsl and shaders/look_common.hlsli).
[[nodiscard]] bool HasExcessGain(const ShapeSettings& settings);
[[nodiscard]] float ShapeExcess(const ShapeSettings& settings);
[[nodiscard]] float SoftKneeLimit(float value, float limit);
[[nodiscard]] float EstimateModelSat(bool sdr, float guide, Float2 basis);

struct ProtectInput {
  float bilat_a = 0.f;        // Q.x: 5x5 guide-bilateral C.x
  float mean_guide = 0.f;     // Q.y: 5x5 mean ℓ_M
  float edge_contrast = 0.f;  // Q.z: clamped 4.5 * var(ℓ_M)
  float low_guide = 0.f;      // low.w: λ-level Gaussian low-pass of ℓ_M
  float wide_guide = 0.f;     // top-level Gaussian low-pass of ℓ_M (bilinear, no tent)
  float flattened = 0.f;      // FlattenedShadow: how much a wide shadow is lifted more than the ground around it
  float reach = 1.f;
  float around = std::numeric_limits<float>::infinity();
};
[[nodiscard]] float ApplyShadowHold(float edit_strength, float f_a, float out_a, float guide, float wide_guide, float rel,
                                    float ec = 0.f, float flattened = 0.f, float reach = 1.f);
// Precomputed Q texel (x = bilat_a, y = mean_guide, z = edge_contrast, w = 0) over a width x height change field C.
[[nodiscard]] std::vector<Float4> ComputeProtectField(const std::vector<Float4>& change_field, uint32_t width, uint32_t height);
[[nodiscard]] ShapedChange ShapeChangeProtected(const ShapeInput& input, const ProtectInput& protect_input,
                                                const ShapeSettings& settings, bool sdr, bool protect_enabled,
                                                bool shadow_hold = false, bool skip_shadow = false);

// The pyramid's levels 1..levels side by side in one atlas texture: level k is ceil(image / 2^k), at x = the widths
// of levels 1..k-1, y = 0 (level 0 is the image). look_common.hlsli derives the same layout.
[[nodiscard]] nr::Size LevelSize(nr::Size image, uint32_t level);
[[nodiscard]] uint32_t LevelOffset(nr::Size image, uint32_t level);
struct Atlas { nr::Size image; uint32_t levels = 0u; nr::Size size; };  // levels: down to a shorter side of 4, at least 1
[[nodiscard]] Atlas MakeAtlas(nr::Size image);

struct SunlitFrame {
  float rest = 0.f;
  float edges = 0.f;          // edges of real shadows outside the five fullest of twenty columns, per thousand places
  float lit_change = 0.f;     // the lit cells' mean change and guide
  float lit_guide = -9.f;
  bool seen = false;          // false: too few lifted dark cells, the lit values are not updated
  std::vector<float> view;    // the coarse cells' guide, at least -9
};
struct SunlitState {
  float share = 0.f;          // how sure direct sunlight falls here, [0, 1]
  float world = 0.f;
  float lit_change = 0.f;
  float lit_guide = -9.f;
  float memory = 0.f;         // of direct sunlight, spent by changes of view only
  float plain = 0.f;
  float lately = 0.f;         // sunlight seen lately; only when steady does it go into the memory
  std::vector<float> view;    // the view remembered
};
[[nodiscard]] float SunlitLiftScale(uint32_t layers);
struct ClassicLift {
  uint32_t layers = 0u;   // those of style B or C on that network; 0: the ramp is just the one above
  bool style_c = false;   // one of `layers` is style C
};
// The same for such a group on the image of `atlas`: bit for bit the one above without a Classic pass and up to CALIBRA_SUNLIT_CLASSIC_ROWS rows.
// `first`: the first frame after a cut or a reset.
[[nodiscard]] float SunlitLiftScale(uint32_t layers, const ClassicLift& classic, const Atlas& atlas, bool first = false);
[[nodiscard]] uint32_t SunlitEdgeLevel(const Atlas& atlas);
// `basis`: NR's input chroma, one texel per image pixel, row by row; empty is none. `layers` and `classic`: SunlitLiftScale's.
[[nodiscard]] SunlitFrame MeasureSunlit(const std::vector<Float4>& atlas_texels, const Atlas& atlas, const std::vector<Float2>& basis,
                                        uint32_t layers = 1u, const ClassicLift& classic = {});
// `previous` null: no usable state, so the frame's own answer is taken as it is.
// `cut`: `previous` is from before a cut; it keeps its memory and takes the rest from this frame.
[[nodiscard]] SunlitState StepSunlit(const SunlitState* previous, const SunlitFrame& frame, float frame_seconds, bool cut = false);
// CPU twins of look_common.hlsli's SunlitShadowWeight and PointShadowWeight; `low_guide` is SurroundGuide's result, `taps` and `u`
// FlattenedShadowWeight's.
[[nodiscard]] float SunlitShadowWeight(const SunlitState& state, float guide, float low_change, float low_guide);
[[nodiscard]] float PointShadowWeight(const std::array<Float2, 16>& taps, Float2 u, float world, float plain, float guide, float low_change,
                                      float low_guide);
// The weight with a style B pass at work pixel (x, y): the two above, met at `state.share`; 0 with fewer than six levels.
[[nodiscard]] float StyleBShadow(const std::vector<Float4>& atlas_texels, const Atlas& atlas, const SunlitState& state, uint32_t x,
                                 uint32_t y, float guide, float low_change, float low_guide);

// Where the bands sit for Detail radius (% of height) on a work image of `height` rows:
// λ = log2(2σ) clamped to [1, levels]; the halo's max level ceil(log2 σ); the stabiliser's floor(λ) (and the next).
struct Bands { float low_level = 1.f; uint32_t peak_level = 1u; uint32_t stable_level = 1u; };
[[nodiscard]] Bands MakeBands(float detail_radius, uint32_t height, uint32_t levels);
struct FacesTuning {
  float threshold = 1.5f;
  float full = 6.f;
  float strength = 2.f;
  float softness = 0.5f;       // FaceMaskSoftness: the mask's radius, % of the height
  float edge_falloff = 0.15f;
  float density = 0.3f;
  // FaceSpeckSize, the despike ring's Chebyshev distance in pixels (spikes up to 2r - 1 px wide keep NR's normal result); 0: off.
  uint32_t speck_size = 2u;
  bool fill_skin = true;         // FaceFillSkin: the mask grows over skin of the marked skin's colour
  float fill_radius = 3.f;       // FaceFillRadius: how far it grows, % of the height
  float fill_tolerance = 0.04f;
  friend bool operator==(const FacesTuning&, const FacesTuning&) = default;
};
inline constexpr float FACES_PERCENT = 0.01f;
inline constexpr float FACES_MIN_SPAN = 0.25f;  // in percent
inline constexpr float FACES_MIN_DENSITY = 0.01f;
inline constexpr uint32_t FACES_MAX_SPECK_RADIUS = 3u;  // faces_cs.hlsl's despike tile apron (SPECK_MAX_RADIUS)
inline constexpr float FACES_MIN_FILL_TOLERANCE = 0.001f;
struct FacesParameters {
  float low_level = 1.f;
  float mask_level = 1.f;
  float edge_level = 1.f;
  float dead_zone = 1.5f * FACES_PERCENT;
  float full_weight = 6.f * FACES_PERCENT;
  float coverage_gain = 2.f;
  float density = 0.3f;
  uint32_t speck_radius = 2u;    // FacesTuning::speck_size, at most FACES_MAX_SPECK_RADIUS; 0: no despike
  bool fill = true;              // FacesTuning::fill_skin
  float fill_level = 1.f;        // MakeBands' λ for the Fill radius
  float fill_tolerance = 0.04f;  // at least FACES_MIN_FILL_TOLERANCE
};
[[nodiscard]] FacesParameters MakeFacesParameters(float lighting_scale, const FacesTuning& tuning, uint32_t height, uint32_t levels);
// α = 1 − exp(−Δt/τ), with Δt clamped to [1 ms, 100 ms]: frame-rate independent smoothing.
[[nodiscard]] float StabilizeRate(float frame_seconds, float stabilize_ms);

struct CalmParameters {
  float cap_luma = 0.03f;
  float cap_chroma = 0.0075f;
  float keep = 0.9f;
  float pixel_start = 0.15f;
  float pixel_end = 0.40f;
  float block_start = 0.12f;
  float block_end = 0.30f;
  bool strong = false;
};
[[nodiscard]] CalmParameters CalmParametersFor(float strength, float frame_seconds, uint32_t mode = 1u);
// The motion vectors as the shader reads them: `width` x `height` texels at (x, y) of a `texture_width` wide image,
// current -> previous, times `scale` in those texels. Empty `texels`: no vectors.
struct CalmMotion {
  std::span<const Float2> texels;
  uint32_t texture_width = 0u;
  uint32_t x = 0u;
  uint32_t y = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  float scale_x = 1.f;
  float scale_y = 1.f;
};
[[nodiscard]] std::vector<Float4> CalmReduceBlocks(std::span<const Float4> current, std::span<const Float4> previous,
                                                   std::span<const Float4> previous_tiles, uint32_t width, uint32_t height,
                                                   const CalmMotion& motion, const CalmParameters& parameters, bool reset);
// The apply pass: `tiles` spread bilinearly back onto `current`; a pixel without a correction keeps its value.
[[nodiscard]] std::vector<Float4> CalmApplyBlocks(std::span<const Float4> current, std::span<const Float4> tiles, uint32_t width,
                                                  uint32_t height);

// look_common.hlsli's LowPass at work pixel (x, y) of an atlas (row-major texels): trilinear between floor(level) and
// the next level, each a bilinear sample, or with `tent` a 3x3 tent of them from level 3 up.
[[nodiscard]] Float4 LowPass(const std::vector<Float4>& atlas_texels, const Atlas& atlas, float level, uint32_t x, uint32_t y,
                             bool tent);
// The largest of the 2x2 texels of `level` around work pixel (x, y): the halo's P_max.
[[nodiscard]] float PeakAround(const std::vector<float>& peaks, const Atlas& atlas, uint32_t level, uint32_t x, uint32_t y);

[[nodiscard]] float SurroundGuide(float low_guide, const std::array<float, 16>& guides, Float2 u);
[[nodiscard]] float SurroundGuide(const std::vector<Float4>& atlas_texels, const Atlas& atlas, float low_level, uint32_t x, uint32_t y,
                                  float low_guide);

[[nodiscard]] float FlattenedShadowWeight(const std::array<Float2, 16>& taps, Float2 u, float guide, float low_change,
                                          float low_guide, bool full = false);
// The same at work pixel (x, y), with the taps from the top atlas level; 0 when the atlas has fewer than six levels.
[[nodiscard]] float FlattenedShadow(const std::vector<Float4>& atlas_texels, const Atlas& atlas, uint32_t x, uint32_t y,
                                    float guide, float low_change, float low_guide, bool full = false);

}  // namespace calibra::look
