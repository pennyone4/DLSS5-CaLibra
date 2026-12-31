#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include "color/shader_values.h"

namespace calibra::color::shader {
inline constexpr size_t WORD_BYTES = 4u;
inline constexpr size_t ENCODE_WORDS = 16u;
inline constexpr size_t ENCODE_SHAPE_WORDS = 31u;
inline constexpr size_t DECODE_WORDS = 16u;
inline constexpr size_t DECODE_TEXTURE_WORDS = 17u;
inline constexpr size_t MOTION_WORDS = 16u;
inline constexpr size_t METER_WORDS = 17u;
inline constexpr size_t PYRAMID_WORDS = 4u;
inline constexpr size_t FLOW_WORDS = 16u;
inline constexpr size_t CALM_WORDS = 16u;
inline constexpr size_t PROTECT_WORDS = 4u;
inline constexpr size_t SHAPE_WORDS = 20u;
inline constexpr size_t RESOLVE_WORDS = 4u;
inline constexpr size_t FACES_WORDS = 16u;
inline constexpr size_t PERSON_WORDS = 20u;
inline constexpr size_t PERSON_ADAPT_WORDS = 32u;

enum EncodeChangeMode : uint32_t {
  ENCODE_INPUT = 0u,  // Encode the source for NR.
  CHANGE_RECOMPUTED = 1u,  // Extract changes after recomputing the model input.
  CHANGE_PRESERVED = 2u,  // Extract changes using preserved FP16 model input.
};
enum FacesMode : uint32_t {
  FACES_MODE_LEVEL = CALIBRA_FACES_MODE_LEVEL,  // Build one pyramid level.
  FACES_MODE_FIRST = CALIBRA_FACES_MODE_FIRST,  // Combine the first pass and write its mask.
  FACES_MODE_LATER = CALIBRA_FACES_MODE_LATER,  // Combine a later pass using that mask.
  FACES_MODE_SHOW = CALIBRA_FACES_MODE_SHOW,  // Tint the displayed mask.
  FACES_MODE_DESPIKE = CALIBRA_FACES_MODE_DESPIKE,  // Despike the pass difference.
};
enum FacesFlag : uint32_t {
  FACES_FLAG_FIRST = CALIBRA_FACES_FLAG_FIRST,  // LEVEL derives weights from the first pass.
  FACES_FLAG_FILL = CALIBRA_FACES_FLAG_FILL,  // Build or consume the fill pyramid.
};
enum PyramidFlag : uint32_t {
  PYRAMID_FLAG_NO_PEAKS = CALIBRA_PYRAMID_FLAG_NO_PEAKS,  // Skip computing and writing peak_atlas (when halo == 0).
};
enum ShapeFlag : uint32_t {
  SHAPE_FLAG_SDR = CALIBRA_SHAPE_FLAG_SDR,  // Use SDR tone interpretation.
  SHAPE_FLAG_STABILIZED = CALIBRA_SHAPE_FLAG_STABILIZED,  // Stable low-band history is bound.
  SHAPE_FLAG_DETAIL = CALIBRA_SHAPE_FLAG_DETAIL,  // Stable fine-band history is bound.
  SHAPE_FLAG_PROTECT = CALIBRA_SHAPE_FLAG_PROTECT,  // >100% excess protection is active; u1 holds Q.
  SHAPE_FLAG_FAST_TENT = CALIBRA_SHAPE_FLAG_FAST_TENT,  // Use separable 4x4 tent low-pass for non-static shaping.
  SHAPE_FLAG_PROTECT_FUSED = CALIBRA_SHAPE_FLAG_PROTECT_FUSED,  // Compute 5x5 Q in groupshared from t4 (C) and write shaped C to u1 (protect).
  SHAPE_FLAG_SHADOW_HOLD = CALIBRA_SHAPE_FLAG_SHADOW_HOLD,
  SHAPE_FLAG_SHADOW_FULL = CALIBRA_SHAPE_FLAG_SHADOW_FULL,
};
enum ChangeShapeFlag : uint32_t {
  CHANGE_SHAPE_FLAG_ENABLE = CALIBRA_CHANGE_SHAPE_FLAG_ENABLE,  // Apply point-wise ShapeChange in place before writing C.
};

static_assert(sizeof(uint32_t) == WORD_BYTES && sizeof(float) == WORD_BYTES);
// These scalar layouts mirror the named HLSL cbuffers; value initialization zeroes reserved words.

// encode_cs.hlsl: EncodeConstants.
struct EncodeConstants {
  uint32_t encoding{};  // Resolved color::Encoding value.
  uint32_t width{};  // Work image width after source-region resampling.
  uint32_t height{};
  float input_scale{};  // Linear input multiplier before model encoding.
  uint32_t second_output{};  // Clear motion in encode mode; write input chroma in change mode.
  uint32_t has_exposure{};  // Whether the game exposure input is present.
  float exposure_factor{};  // DLSS exposure scale divided by pre-exposure.
  uint32_t source_x{};  // Source region origin.
  uint32_t source_y{};  // Source region origin.
  uint32_t source_width{};
  uint32_t source_height{};
  uint32_t canvas_width{};  // Model image width including mirrored padding.
  uint32_t canvas_height{};  // Model image height including mirrored padding.
  uint32_t change_mode{};  // EncodeChangeMode selects encode or change-field extraction.
  uint32_t options{};  // shader_options flags.
  uint32_t reserved0{};
};
static_assert(std::is_standard_layout_v<EncodeConstants> && std::is_trivially_copyable_v<EncodeConstants>);
static_assert(sizeof(EncodeConstants) == ENCODE_WORDS * WORD_BYTES);
static_assert(offsetof(EncodeConstants, encoding) == 0u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, width) == 1u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, height) == 2u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, input_scale) == 3u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, second_output) == 4u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, has_exposure) == 5u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, exposure_factor) == 6u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, source_x) == 7u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, source_y) == 8u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, source_width) == 9u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, source_height) == 10u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, canvas_width) == 11u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, canvas_height) == 12u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, change_mode) == 13u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, options) == 14u * WORD_BYTES);
static_assert(offsetof(EncodeConstants, reserved0) == 15u * WORD_BYTES);

// encode_cs.hlsl (-DCALIBRA_CHANGE_POINTWISE_SHAPE=1): EncodeConstants + point-wise ShapeSettings + shape_flags.
struct EncodeShapeConstants {
  EncodeConstants encode{};
  float tone{};
  float detail{};
  float halo{};
  float brighten{};
  float darken{};
  float color{};
  float hue{};
  float shadows{};
  float midtones{};
  float highlights{};
  float edit_strength{};
  float max_brighten{};
  float max_darken{};
  float max_color{};
  uint32_t shape_flags{};
};
static_assert(std::is_standard_layout_v<EncodeShapeConstants> && std::is_trivially_copyable_v<EncodeShapeConstants>);
static_assert(ENCODE_SHAPE_WORDS <= 32u);
static_assert(sizeof(EncodeShapeConstants) == ENCODE_SHAPE_WORDS * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, encode) == 0u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, tone) == 16u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, detail) == 17u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, halo) == 18u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, brighten) == 19u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, darken) == 20u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, color) == 21u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, hue) == 22u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, shadows) == 23u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, midtones) == 24u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, highlights) == 25u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, edit_strength) == 26u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, max_brighten) == 27u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, max_darken) == 28u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, max_color) == 29u * WORD_BYTES);
static_assert(offsetof(EncodeShapeConstants, shape_flags) == 30u * WORD_BYTES);

// decode_common.hlsli: DecodeConstants.
struct DecodeConstants {
  uint32_t encoding{};  // Resolved color::Encoding value.
  uint32_t target_srgb{};  // The pixel-shader RTV applies sRGB encoding to linear output.
  float input_scale{};  // Linear input multiplier used by the matching encode.
  float transfer_strength{};  // Strength of the luminance change.
  float color_strength{};  // Strength of the chroma change.
  uint32_t has_exposure{};  // Whether the game exposure input is present.
  float exposure_factor{};  // DLSS exposure scale divided by pre-exposure.
  uint32_t origin_x{};  // Compute decode destination-region origin.
  uint32_t origin_y{};  // Compute decode destination-region origin.
  uint32_t width{};  // Output region width.
  uint32_t height{};
  uint32_t upsampling{};  // Direct reads or the encoded resampling choice.
  uint32_t source_x{};  // Source-region origin.
  uint32_t source_y{};  // Source-region origin.
  uint32_t options{};  // shader_options flags, including the optional mask.
  float chroma_clamp{};  // Chroma-change limit in stops; zero disables it.
};
static_assert(std::is_standard_layout_v<DecodeConstants> && std::is_trivially_copyable_v<DecodeConstants>);
static_assert(sizeof(DecodeConstants) == DECODE_WORDS * WORD_BYTES);
static_assert(offsetof(DecodeConstants, encoding) == 0u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, target_srgb) == 1u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, input_scale) == 2u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, transfer_strength) == 3u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, color_strength) == 4u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, has_exposure) == 5u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, exposure_factor) == 6u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, origin_x) == 7u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, origin_y) == 8u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, width) == 9u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, height) == 10u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, upsampling) == 11u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, source_x) == 12u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, source_y) == 13u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, options) == 14u * WORD_BYTES);
static_assert(offsetof(DecodeConstants, chroma_clamp) == 15u * WORD_BYTES);

// decode_texture.hlsli: DecodeTextureConstants (DecodeConstants + clarity).
struct DecodeTextureConstants {
  DecodeConstants decode{};
  float clarity{};  // Clarity / 100.f (0..1)
};
static_assert(std::is_standard_layout_v<DecodeTextureConstants> && std::is_trivially_copyable_v<DecodeTextureConstants>);
static_assert(DECODE_TEXTURE_WORDS <= 32u);
static_assert(sizeof(DecodeTextureConstants) == DECODE_TEXTURE_WORDS * WORD_BYTES);
static_assert(offsetof(DecodeTextureConstants, decode) == 0u * WORD_BYTES);
static_assert(offsetof(DecodeTextureConstants, clarity) == 16u * WORD_BYTES);

// motion_cs.hlsl: MotionConstants.
struct MotionConstants {
  uint32_t region_x{};  // Source vector-region origin.
  uint32_t region_y{};  // Source vector-region origin.
  uint32_t region_width{};
  uint32_t region_height{};
  uint32_t image_width{};  // Destination image width before padding.
  uint32_t image_height{};  // Destination image height before padding.
  uint32_t canvas_width{};  // Destination width including mirrored padding.
  uint32_t canvas_height{};  // Destination height including mirrored padding.
  float scale_x{};  // Horizontal vector multiplier into destination pixels.
  float scale_y{};  // Vertical vector multiplier into destination pixels.
  uint32_t flip_y{};  // Whether source and destination have opposite vertical orientation.
  float offset_x{};  // Horizontal jitter compensation after scaling, before flipping.
  float offset_y{};  // Vertical jitter compensation after scaling, before flipping.
  uint32_t reserved3{};
  uint32_t reserved4{};
  uint32_t reserved5{};
};
static_assert(std::is_standard_layout_v<MotionConstants> && std::is_trivially_copyable_v<MotionConstants>);
static_assert(sizeof(MotionConstants) == MOTION_WORDS * WORD_BYTES);
static_assert(offsetof(MotionConstants, region_x) == 0u * WORD_BYTES);
static_assert(offsetof(MotionConstants, region_y) == 1u * WORD_BYTES);
static_assert(offsetof(MotionConstants, region_width) == 2u * WORD_BYTES);
static_assert(offsetof(MotionConstants, region_height) == 3u * WORD_BYTES);
static_assert(offsetof(MotionConstants, image_width) == 4u * WORD_BYTES);
static_assert(offsetof(MotionConstants, image_height) == 5u * WORD_BYTES);
static_assert(offsetof(MotionConstants, canvas_width) == 6u * WORD_BYTES);
static_assert(offsetof(MotionConstants, canvas_height) == 7u * WORD_BYTES);
static_assert(offsetof(MotionConstants, scale_x) == 8u * WORD_BYTES);
static_assert(offsetof(MotionConstants, scale_y) == 9u * WORD_BYTES);
static_assert(offsetof(MotionConstants, flip_y) == 10u * WORD_BYTES);
static_assert(offsetof(MotionConstants, offset_x) == 11u * WORD_BYTES);
static_assert(offsetof(MotionConstants, offset_y) == 12u * WORD_BYTES);
static_assert(offsetof(MotionConstants, reserved3) == 13u * WORD_BYTES);
static_assert(offsetof(MotionConstants, reserved4) == 14u * WORD_BYTES);
static_assert(offsetof(MotionConstants, reserved5) == 15u * WORD_BYTES);

// meter_cs.hlsl: MeterConstants.
struct MeterConstants {
  uint32_t encoding{};  // Resolved color::Encoding value.
  uint32_t primaries{};  // SourcePrimaries selection.
  float input_scale{};  // Linear input multiplier used by the matching encode.
  uint32_t source_x{};  // Metered source-region origin.
  uint32_t source_y{};  // Metered source-region origin.
  uint32_t source_width{};
  uint32_t source_height{};
  uint32_t snap{};  // Start the state at its new target without adaptation.
  uint32_t smooth{};  // Whether the exposure target is adapted over time.
  float brighter_rate{};  // Stops per second toward a darker exposure.
  float darker_rate{};  // Stops per second toward a brighter exposure.
  float frame_seconds{};  // Elapsed frame time in seconds.
  uint32_t probe{};  // Write the game-exposure comparison texel.
  uint32_t has_game_texture{};  // Whether the game exposure texture is present.
  float game_factor{};  // DLSS exposure scale divided by pre-exposure.
  float game_weight{};  // Game contribution to the exposure multiplier, in stops.
  float jump_follow_stops{};  // Anchor jump threshold in stops; 0 = off.
};
static_assert(std::is_standard_layout_v<MeterConstants> && std::is_trivially_copyable_v<MeterConstants>);
static_assert(sizeof(MeterConstants) == METER_WORDS * WORD_BYTES);
static_assert(offsetof(MeterConstants, encoding) == 0u * WORD_BYTES);
static_assert(offsetof(MeterConstants, primaries) == 1u * WORD_BYTES);
static_assert(offsetof(MeterConstants, input_scale) == 2u * WORD_BYTES);
static_assert(offsetof(MeterConstants, source_x) == 3u * WORD_BYTES);
static_assert(offsetof(MeterConstants, source_y) == 4u * WORD_BYTES);
static_assert(offsetof(MeterConstants, source_width) == 5u * WORD_BYTES);
static_assert(offsetof(MeterConstants, source_height) == 6u * WORD_BYTES);
static_assert(offsetof(MeterConstants, snap) == 7u * WORD_BYTES);
static_assert(offsetof(MeterConstants, smooth) == 8u * WORD_BYTES);
static_assert(offsetof(MeterConstants, brighter_rate) == 9u * WORD_BYTES);
static_assert(offsetof(MeterConstants, darker_rate) == 10u * WORD_BYTES);
static_assert(offsetof(MeterConstants, frame_seconds) == 11u * WORD_BYTES);
static_assert(offsetof(MeterConstants, probe) == 12u * WORD_BYTES);
static_assert(offsetof(MeterConstants, has_game_texture) == 13u * WORD_BYTES);
static_assert(offsetof(MeterConstants, game_factor) == 14u * WORD_BYTES);
static_assert(offsetof(MeterConstants, game_weight) == 15u * WORD_BYTES);
static_assert(offsetof(MeterConstants, jump_follow_stops) == 16u * WORD_BYTES);

// look_pyramid_cs.hlsl: PyramidConstants.
struct PyramidConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t level{};  // Level written by this dispatch; the preceding level is read.
  uint32_t reserved0{};  // PyramidFlag bits (0 = write gauss and peaks).
};
static_assert(std::is_standard_layout_v<PyramidConstants> && std::is_trivially_copyable_v<PyramidConstants>);
static_assert(sizeof(PyramidConstants) == PYRAMID_WORDS * WORD_BYTES);
static_assert(offsetof(PyramidConstants, image_width) == 0u * WORD_BYTES);
static_assert(offsetof(PyramidConstants, image_height) == 1u * WORD_BYTES);
static_assert(offsetof(PyramidConstants, level) == 2u * WORD_BYTES);
static_assert(offsetof(PyramidConstants, reserved0) == 3u * WORD_BYTES);

// look_sunlit_cs.hlsl: SunlitConstants.
struct SunlitConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t levels{};
  uint32_t flags{};  // CALIBRA_SUNLIT_FLAG_ bits.
  float frame_seconds{};
  float lift_scale{};     // look::SunlitLiftScale
  uint32_t edge_level{};  // look::SunlitEdgeLevel
};
static_assert(std::is_standard_layout_v<SunlitConstants> && std::is_trivially_copyable_v<SunlitConstants>);
static_assert(sizeof(SunlitConstants) == 7u * WORD_BYTES);

// look_flow_cs.hlsl: FlowConstants.
struct FlowConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t flags{};
  float keep{};
  float gamma{};
  float motion_scale_x{};
  float motion_scale_y{};
  uint32_t motion_x{};
  uint32_t motion_y{};
  uint32_t motion_width{};
  uint32_t motion_height{};
  uint32_t reserved[5]{};
};
static_assert(std::is_standard_layout_v<FlowConstants> && std::is_trivially_copyable_v<FlowConstants>);
static_assert(sizeof(FlowConstants) == FLOW_WORDS * WORD_BYTES);
static_assert(offsetof(FlowConstants, image_width) == 0u * WORD_BYTES);
static_assert(offsetof(FlowConstants, image_height) == 1u * WORD_BYTES);
static_assert(offsetof(FlowConstants, flags) == 2u * WORD_BYTES);
static_assert(offsetof(FlowConstants, keep) == 3u * WORD_BYTES);
static_assert(offsetof(FlowConstants, gamma) == 4u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_scale_x) == 5u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_scale_y) == 6u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_x) == 7u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_y) == 8u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_width) == 9u * WORD_BYTES);
static_assert(offsetof(FlowConstants, motion_height) == 10u * WORD_BYTES);
static_assert(offsetof(FlowConstants, reserved) == 11u * WORD_BYTES);

// look_calm_cs.hlsl: CalmConstants.
struct CalmConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t flags{};  // CALIBRA_CALM_FLAG_ bits.
  float keep{};
  float cap_luma{};
  float cap_chroma{};
  float motion_scale_x{};
  float motion_scale_y{};
  uint32_t motion_x{};
  uint32_t motion_y{};
  uint32_t motion_width{};
  uint32_t motion_height{};
  float pixel_range[2]{};
  float block_range[2]{};
};
static_assert(std::is_standard_layout_v<CalmConstants> && std::is_trivially_copyable_v<CalmConstants>);
static_assert(sizeof(CalmConstants) == CALM_WORDS * WORD_BYTES);
static_assert(offsetof(CalmConstants, image_width) == 0u * WORD_BYTES);
static_assert(offsetof(CalmConstants, image_height) == 1u * WORD_BYTES);
static_assert(offsetof(CalmConstants, flags) == 2u * WORD_BYTES);
static_assert(offsetof(CalmConstants, keep) == 3u * WORD_BYTES);
static_assert(offsetof(CalmConstants, cap_luma) == 4u * WORD_BYTES);
static_assert(offsetof(CalmConstants, cap_chroma) == 5u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_scale_x) == 6u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_scale_y) == 7u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_x) == 8u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_y) == 9u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_width) == 10u * WORD_BYTES);
static_assert(offsetof(CalmConstants, motion_height) == 11u * WORD_BYTES);
static_assert(offsetof(CalmConstants, pixel_range) == 12u * WORD_BYTES);
static_assert(offsetof(CalmConstants, block_range) == 14u * WORD_BYTES);

// look_protect_cs.hlsl: ProtectConstants.
struct ProtectConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t reserved0{};
  uint32_t reserved1{};
};
static_assert(std::is_standard_layout_v<ProtectConstants> && std::is_trivially_copyable_v<ProtectConstants>);
static_assert(sizeof(ProtectConstants) == PROTECT_WORDS * WORD_BYTES);
static_assert(offsetof(ProtectConstants, image_width) == 0u * WORD_BYTES);
static_assert(offsetof(ProtectConstants, image_height) == 1u * WORD_BYTES);
static_assert(offsetof(ProtectConstants, reserved0) == 2u * WORD_BYTES);
static_assert(offsetof(ProtectConstants, reserved1) == 3u * WORD_BYTES);

// look_shape_cs.hlsl: ShapeConstants.
struct ShapeConstants {
  uint32_t image_width{};
  uint32_t image_height{};
  uint32_t levels{};  // Number of levels in the atlas.
  uint32_t flags{};  // ShapeFlag bits.
  float low_level{};  // Fractional low-band pyramid level.
  uint32_t peak_level{};  // Max-pyramid level used for halo suppression.
  float tone{};  // Large-scale tone multiplier.
  float detail{};  // Fine-detail multiplier.
  float halo{};  // Halo-suppression amount.
  float brighten{};  // Brightening multiplier.
  float darken{};  // Darkening multiplier.
  float color{};  // Chroma movement toward or away from grey.
  float hue{};  // Hue-turn multiplier.
  float shadows{};  // Shadow-band multiplier.
  float midtones{};  // Midtone-band multiplier.
  float highlights{};  // Highlight-band multiplier.
  float edit_strength{};  // Overall edit multiplier.
  float max_brighten{};  // Brightening limit in stops; zero disables it.
  float max_darken{};  // Darkening limit in stops; zero disables it.
  float max_color{};  // Normalized chroma limit; zero disables it.
};
static_assert(std::is_standard_layout_v<ShapeConstants> && std::is_trivially_copyable_v<ShapeConstants>);
static_assert(sizeof(ShapeConstants) == SHAPE_WORDS * WORD_BYTES);
static_assert(offsetof(ShapeConstants, image_width) == 0u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, image_height) == 1u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, levels) == 2u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, flags) == 3u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, low_level) == 4u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, peak_level) == 5u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, tone) == 6u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, detail) == 7u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, halo) == 8u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, brighten) == 9u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, darken) == 10u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, color) == 11u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, hue) == 12u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, shadows) == 13u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, midtones) == 14u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, highlights) == 15u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, edit_strength) == 16u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, max_brighten) == 17u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, max_darken) == 18u * WORD_BYTES);
static_assert(offsetof(ShapeConstants, max_color) == 19u * WORD_BYTES);

// resolve_cs.hlsl: ResolveConstants.
struct ResolveConstants {
  uint32_t width{};
  uint32_t height{};
  float transfer_strength{};  // Strength of this pass's luminance change.
  float color_strength{};  // Strength of this pass's chroma change.
};
static_assert(std::is_standard_layout_v<ResolveConstants> && std::is_trivially_copyable_v<ResolveConstants>);
static_assert(sizeof(ResolveConstants) == RESOLVE_WORDS * WORD_BYTES);
static_assert(offsetof(ResolveConstants, width) == 0u * WORD_BYTES);
static_assert(offsetof(ResolveConstants, height) == 1u * WORD_BYTES);
static_assert(offsetof(ResolveConstants, transfer_strength) == 2u * WORD_BYTES);
static_assert(offsetof(ResolveConstants, color_strength) == 3u * WORD_BYTES);

// faces_cs.hlsl: FacesConstants.
struct FacesConstants {
  uint32_t width{};  // Canvas width used by NR.
  uint32_t height{};
  uint32_t levels{};  // Number of levels in the atlas.
  uint32_t mode{};  // FacesMode pass selection.
  uint32_t level{};  // Pyramid level written by LEVEL.
  uint32_t flags{};  // FacesFlag bits.
  float low_level{};  // Fractional pyramid level for the lighting scale.
  float mask_level{};  // Pyramid level used for mask softness.
  float edge_level{};  // Pyramid level used for edge falloff.
  float dead_zone{};  // Change threshold as a fraction of pixel brightness.
  float full_weight{};  // Change fraction at which protection reaches full weight.
  float coverage_gain{};  // Multiplier applied to mask coverage.
  float density{};  // Coverage needed for full lighting add-back.
  uint32_t speck_radius{};  // Despeckle ring's Chebyshev distance in pixels.
  float fill_level{};  // Pyramid level used for skin fill.
  float fill_tolerance{};  // Chroma distance at which fill similarity reaches zero.
};
static_assert(std::is_standard_layout_v<FacesConstants> && std::is_trivially_copyable_v<FacesConstants>);
static_assert(sizeof(FacesConstants) == FACES_WORDS * WORD_BYTES);
static_assert(offsetof(FacesConstants, width) == 0u * WORD_BYTES);
static_assert(offsetof(FacesConstants, height) == 1u * WORD_BYTES);
static_assert(offsetof(FacesConstants, levels) == 2u * WORD_BYTES);
static_assert(offsetof(FacesConstants, mode) == 3u * WORD_BYTES);
static_assert(offsetof(FacesConstants, level) == 4u * WORD_BYTES);
static_assert(offsetof(FacesConstants, flags) == 5u * WORD_BYTES);
static_assert(offsetof(FacesConstants, low_level) == 6u * WORD_BYTES);
static_assert(offsetof(FacesConstants, mask_level) == 7u * WORD_BYTES);
static_assert(offsetof(FacesConstants, edge_level) == 8u * WORD_BYTES);
static_assert(offsetof(FacesConstants, dead_zone) == 9u * WORD_BYTES);
static_assert(offsetof(FacesConstants, full_weight) == 10u * WORD_BYTES);
static_assert(offsetof(FacesConstants, coverage_gain) == 11u * WORD_BYTES);
static_assert(offsetof(FacesConstants, density) == 12u * WORD_BYTES);
static_assert(offsetof(FacesConstants, speck_radius) == 13u * WORD_BYTES);
static_assert(offsetof(FacesConstants, fill_level) == 14u * WORD_BYTES);
static_assert(offsetof(FacesConstants, fill_tolerance) == 15u * WORD_BYTES);

struct PersonConstants {
  uint32_t depth_x{};
  uint32_t depth_y{};
  uint32_t depth_width{};
  uint32_t depth_height{};
  uint32_t tile_size{};
  uint32_t tile_width{};
  uint32_t tile_height{};
  uint32_t canvas_width{};
  uint32_t canvas_height{};
  uint32_t flags{};
  float frame_seconds{};
  float jitter_x{};
  float jitter_y{};
  float detail{};
  float light{};
  float keep_light{};
  float keep_color{};
  uint32_t extra0{};
  uint32_t extra1{};
  float extra2{};
};
static_assert(std::is_standard_layout_v<PersonConstants> && std::is_trivially_copyable_v<PersonConstants>);
static_assert(PERSON_WORDS <= 32u);
static_assert(sizeof(PersonConstants) == PERSON_WORDS * WORD_BYTES);
static_assert(offsetof(PersonConstants, depth_x) == 0u * WORD_BYTES);
static_assert(offsetof(PersonConstants, depth_y) == 1u * WORD_BYTES);
static_assert(offsetof(PersonConstants, depth_width) == 2u * WORD_BYTES);
static_assert(offsetof(PersonConstants, depth_height) == 3u * WORD_BYTES);
static_assert(offsetof(PersonConstants, tile_size) == 4u * WORD_BYTES);
static_assert(offsetof(PersonConstants, tile_width) == 5u * WORD_BYTES);
static_assert(offsetof(PersonConstants, tile_height) == 6u * WORD_BYTES);
static_assert(offsetof(PersonConstants, canvas_width) == 7u * WORD_BYTES);
static_assert(offsetof(PersonConstants, canvas_height) == 8u * WORD_BYTES);
static_assert(offsetof(PersonConstants, flags) == 9u * WORD_BYTES);
static_assert(offsetof(PersonConstants, frame_seconds) == 10u * WORD_BYTES);
static_assert(offsetof(PersonConstants, jitter_x) == 11u * WORD_BYTES);
static_assert(offsetof(PersonConstants, jitter_y) == 12u * WORD_BYTES);
static_assert(offsetof(PersonConstants, detail) == 13u * WORD_BYTES);
static_assert(offsetof(PersonConstants, light) == 14u * WORD_BYTES);
static_assert(offsetof(PersonConstants, keep_light) == 15u * WORD_BYTES);
static_assert(offsetof(PersonConstants, keep_color) == 16u * WORD_BYTES);
static_assert(offsetof(PersonConstants, extra0) == 17u * WORD_BYTES);
static_assert(offsetof(PersonConstants, extra1) == 18u * WORD_BYTES);
static_assert(offsetof(PersonConstants, extra2) == 19u * WORD_BYTES);

// person_cs.hlsl (Pass >= 62): PersonConstants + 256-bit stencil ID bitmask + pick extras.
struct PersonAdaptConstants {
  PersonConstants base{};
  uint32_t id_bits[8]{};
  uint32_t pick_extra[4]{};
};
static_assert(std::is_standard_layout_v<PersonAdaptConstants> && std::is_trivially_copyable_v<PersonAdaptConstants>);
static_assert(PERSON_ADAPT_WORDS <= 32u);
static_assert(sizeof(PersonAdaptConstants) == PERSON_ADAPT_WORDS * WORD_BYTES);
static_assert(offsetof(PersonAdaptConstants, base) == 0u * WORD_BYTES);
static_assert(offsetof(PersonAdaptConstants, id_bits) == 20u * WORD_BYTES);
static_assert(offsetof(PersonAdaptConstants, pick_extra) == 28u * WORD_BYTES);

// Borrow the scalar object representation for a synchronous constant upload.
template<class Constants>
std::span<const std::byte> Bytes(const Constants& constants) {
  return std::as_bytes(std::span{&constants, size_t{1}});
}

}  // namespace calibra::color::shader
