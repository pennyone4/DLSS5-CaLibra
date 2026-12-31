#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>

#include "color/encoding.hpp"
#include "look/look_math.hpp"
#include "nr/types.hpp"

namespace calibra::color {
namespace shader {
struct FlowConstants;
struct CalmConstants;
}  // namespace shader

// The `options` bits the encode and the decodes read (shaders/change_common.hlsli's OPTION_*).
namespace shader_options {
inline constexpr uint32_t PRIMARIES_MASK = 3u;    // bits 0-1: the SourcePrimaries index (Primaries; 0 = automatic)
inline constexpr uint32_t NEAR_BLACK_GUARD = 4u;  // read by the change pass
inline constexpr uint32_t CONSISTENT = 8u;        // read by the compose
inline constexpr uint32_t MASK = 16u;             // set by RecordDecode/RecordComputeDecode when a mask is given
inline constexpr uint32_t SPLIT_WIPE = 32u;       // set by DecodeSplitOptions when split-screen wipe is active
}  // namespace shader_options

struct EncodePass {
  ID3D12Resource* source = nullptr;  // original pixels, readable by compute
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  ID3D12Resource* model = nullptr;
  ID3D12Resource* motion = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  Encoding encoding = Encoding::SRGB;  // resolved, never AUTO
  float input_scale = 1.f;
  ID3D12Resource* exposure = nullptr;  // optional 1x1 exposure texture, NON_PIXEL_SHADER_RESOURCE
  float exposure_factor = 1.f;         // DLSS.Exposure.Scale ÷ DLSS.Pre.Exposure
  nr::Rect region;  // the part of `source` resampled to the image; all zero = width x height at (0, 0)
  nr::Size canvas;  // the model texture: the image plus mirrored padding; empty = the image
  uint32_t options = 0u;  // shader_options (the primaries, the near-black guard)
};

struct DecodePass {
  ID3D12Resource* source = nullptr;     // original pixels, readable by pixel shaders
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  ID3D12Resource* nr_output = nullptr;
  ID3D12Resource* target = nullptr;     // RENDER_TARGET
  DXGI_FORMAT target_view_format = DXGI_FORMAT_UNKNOWN;
  bool target_view_srgb = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  Encoding encoding = Encoding::SRGB;
  float input_scale = 1.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  ID3D12Resource* exposure = nullptr;
  float exposure_factor = 1.f;
  std::optional<Upsampling> upsampling;  // unset: direct change-field reads; set: resample from the work size
  uint32_t options = 0u;                              // shader_options (the primaries, Consistent)
  float chroma_clamp = 0.f;                           // stops; 0 = off
  ID3D12Resource* mask = nullptr;                     // the mask copy, both shader-read states; null = none
  DXGI_FORMAT mask_view_format = DXGI_FORMAT_R8_UNORM;
  float clarity = 0.f;
};

// The After-DLSS decode: compute, into a region of a UAV target.
struct ComputeDecodePass {
  ID3D12Resource* source = nullptr;  // the source copy, NON_PIXEL_SHADER_RESOURCE
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  ID3D12Resource* nr_output = nullptr;
  ID3D12Resource* target = nullptr;     // UNORDERED_ACCESS
  DXGI_FORMAT target_uav_format = DXGI_FORMAT_UNKNOWN;
  uint32_t origin_x = 0u;  // the region's top-left corner in the target
  uint32_t origin_y = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  Encoding encoding = Encoding::SRGB;
  float input_scale = 1.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  ID3D12Resource* exposure = nullptr;
  float exposure_factor = 1.f;
  uint32_t source_x = 0u;  // the region's top-left corner in `source`
  uint32_t source_y = 0u;
  std::optional<Upsampling> upsampling;  // unset: direct change-field reads; set: resample from the work size
  uint32_t options = 0u;                              // shader_options (the primaries, Consistent)
  float chroma_clamp = 0.f;                           // stops; 0 = off
  ID3D12Resource* mask = nullptr;                     // the mask copy, both shader-read states; null = none
  DXGI_FORMAT mask_view_format = DXGI_FORMAT_R8_UNORM;
  float clarity = 0.f;
};

// NR's change field at the work image size, from the model input recomputed exactly
// as `encode` computed it (a later pass may have overwritten A) and NR's output.
struct ChangePass {
  EncodePass encode;                    // the encode that fed NR; its model and motion are not used
  ID3D12Resource* nr_output = nullptr;
  ID3D12Resource* change = nullptr;
  ID3D12Resource* basis = nullptr;
  ID3D12Resource* model_input = nullptr;  // preserved FP16 NR input when one pass ran; otherwise recompute from encode.source
};

// D3D12-only fused change-field extraction + point-wise look shaping (no basis write).
struct ChangeShapePass {
  ChangePass change;
  look::ShapeSettings settings;
};

struct MotionPass {
  ID3D12Resource* source = nullptr;  // the game's motion vectors, NON_PIXEL_SHADER_RESOURCE
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  nr::Rect region;                   // their region in `source`
  ID3D12Resource* target = nullptr;
  nr::Size image;                    // the region resampled to this size, at the target's origin
  nr::Size canvas;                   // the target's size: the image plus mirrored padding
  float scale_x = 1.f;               // multiplies the vectors into target pixels
  float scale_y = 1.f;
  float offset_x = 0.f;  // added in destination pixels, before any vertical flip
  float offset_y = 0.f;
  bool flip_y = false;               // `source` is upside down against `target` (motion_cs.hlsl)
};

// The exposure meter and governor, one thread group, before the encode.
struct MeterPass {
  ID3D12Resource* source = nullptr;  // read as the encode reads it
  DXGI_FORMAT source_view_format = DXGI_FORMAT_UNKNOWN;
  nr::Rect region;                   // the region the encode reads
  Encoding encoding = Encoding::LINEAR_BT709;
  uint32_t primaries = 0u;           // the SourcePrimaries index (Primaries; 0 = automatic)
  float input_scale = 1.f;
  ID3D12Resource* state = nullptr;
  bool snap = false;
  bool smooth = true;
  float brighter_rate = 2.f;
  float darker_rate = 0.7f;
  float frame_seconds = 1.f / 60.f;
  // Input exposure = Auto's check. The meter also writes the game's exposure (as the encode would read it) and its target to texel (1, 0).
  bool probe = false;
  ID3D12Resource* game_exposure = nullptr;  // DLSS's ExposureTexture, NON_PIXEL_SHADER_RESOURCE, or null
  float game_exposure_factor = 1.f;
  // Auto's Blend (with `probe`): the game's share of the state's multiplier, in stops (1 − AutoExposureBlend); 0 is the meter alone.
  float game_weight = 0.f;
  float jump_follow_stops = 0.f;  // anchor jump threshold in stops; 0 = off
};

// The Gaussian pyramid of C and the max pyramid of ℓ_M, levels 1..K, in two atlases.
struct PyramidPass {
  ID3D12Resource* change = nullptr;  // C, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* gauss = nullptr;
  ID3D12Resource* peaks = nullptr;   // R16F atlas, UNORDERED_ACCESS
  look::Atlas atlas;
  bool write_peaks = true;           // false: set PYRAMID_FLAG_NO_PEAKS and skip peak_atlas writes/barriers
  bool sunlit = false;
  ID3D12Resource* basis = nullptr;   // with `sunlit`: κ_M, NON_PIXEL_SHADER_RESOURCE
  uint32_t sunlit_layers = 1u;       // with `sunlit`: how many of the group's passes lift shadows (style B or C)
  look::ClassicLift sunlit_classic;
  bool sunlit_cut = false;           // the state is from before a cut, or before frames that skipped the check
  bool sunlit_reset = false;         // the state in the atlas is not usable
  float frame_seconds = 0.f;
};

// The motion vectors the stabiliser reprojects along (current -> previous); a null resource is none.
struct StabilizeMotion {
  nr::BoundResource vectors;  // NON_PIXEL_SHADER_RESOURCE, with a resolved, non-empty rect
  DXGI_FORMAT view_format = DXGI_FORMAT_UNKNOWN;
  float scale_x = 1.f;        // into the pixels of their rect
  float scale_y = 1.f;
};

// Precomputes the 5x5 neighbourhood guidance Q from C before RecordShape rewrites C in place.
struct ProtectPass {
  ID3D12Resource* change = nullptr;   // C, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* protect = nullptr;
  nr::Size image;
  bool flow = false;  // When flow is active, reuse the reserved inactive descriptor table slot.
};

struct ShapePass {
  ID3D12Resource* change = nullptr;   // C: UNORDERED_ACCESS (normal) or NON_PIXEL_SHADER_RESOURCE (protect_fused)
  ID3D12Resource* basis = nullptr;    // κ_M, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* gauss = nullptr;    // NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* peaks = nullptr;    // NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* history = nullptr;  // this frame's history atlas; null: Stabilize off
  ID3D12Resource* detail = nullptr;   // this frame's detail history; null: Stabilize detail off
  ID3D12Resource* protect = nullptr;
  look::Atlas atlas;
  look::Bands bands;
  look::ShapeSettings settings;
  bool sdr = false;
  bool fast_tent = false;             // true: separable 4x4 tent low-pass (non-static D3D12)
  bool protect_fused = false;         // true: fuse 5x5 Q from change (SRV at t4) and write shaped C into protect (u1)
  bool shadow_hold = false;
  bool shadow_full = false;
  bool skip_shadow_fix = false;
};

// Flow samples the shaped change and both previous textures. Its current textures are UAVs.
struct FlowPass {
  ID3D12Resource* change = nullptr;
  ID3D12Resource* previous = nullptr;
  ID3D12Resource* previous_motion = nullptr;
  ID3D12Resource* current = nullptr;
  ID3D12Resource* current_motion = nullptr;
  nr::Size image;
  StabilizeMotion motion;
  float keep = 0.f;
  bool detail = false;
  bool reset = false;
  bool fresh = false;
  bool classic = false;
};

struct AdaptClassicPass {
  nr::Size size;
  ID3D12Resource* input = nullptr;
  ID3D12Resource* edit = nullptr;
  ID3D12Resource* current_grid = nullptr;
  ID3D12Resource* previous_grid = nullptr;
  ID3D12Resource* corr_grid = nullptr;
  ID3D12Resource* state = nullptr;         // 24x31 R32F: row 0 (alarm, first_hit, dev, hold), then the reference's guide and edit
  ID3D12Resource* output = nullptr;
  float share = 0.f;
  bool turn = false;
  bool clear_latch = false;
};

struct CalmPass {
  ID3D12Resource* current = nullptr;         // this frame's flow result, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* previous = nullptr;        // last frame's flow result, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* previous_tiles = nullptr;  // last frame's tiles, NON_PIXEL_SHADER_RESOURCE; not read with `reset`
  ID3D12Resource* tiles = nullptr;
  ID3D12Resource* output = nullptr;          // the apply's result, UNORDERED_ACCESS
  nr::Size image;
  StabilizeMotion motion;
  float strength = 1.f;                      // total edit strength, the multiplier: it sets the cap
  float frame_seconds = 1.f / 60.f;          // it sets the keep share
  bool reset = false;                        // zero tiles: the apply's output is `current`, bit for bit
  uint32_t mode = 1u;
  bool classic = false;
};

// A pass's own strengths between NR passes.
struct ResolveStrengthsPass {
  ID3D12Resource* given = nullptr;     // the pass's input, NON_PIXEL_SHADER_RESOURCE
  ID3D12Resource* returned = nullptr;  // its raw output, UNORDERED_ACCESS: rewritten
  nr::Size size;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  bool swapped = false;                // B -> A rather than A -> B: its own descriptor table
};

struct FacesPass {
  // Pass 1's raw output (the user's settings), or a later pass's: read by RecordFacesPyramid (NON_PIXEL_SHADER_RESOURCE), rewritten in place by
  // RecordFacesCombine (UNORDERED_ACCESS).
  ID3D12Resource* changed = nullptr;
  // The twin's output (pass 1: NON_PIXEL_SHADER_RESOURCE for the pyramid, UNORDERED_ACCESS for the combine, which rewrites it with the face mask), or a later
  // pass's input (NON_PIXEL_SHADER_RESOURCE).
  ID3D12Resource* reference = nullptr;
  ID3D12Resource* mask = nullptr;
  ID3D12Resource* atlas = nullptr;
  // The despiked difference: UNORDERED_ACCESS for RecordFacesDespike, NON_PIXEL_SHADER_RESOURCE for RecordFacesCombine (with a
  // parameters.speck_radius).
  ID3D12Resource* detail = nullptr;
  // The fill's atlas (pass 1 with parameters.fill): UNORDERED_ACCESS for RecordFacesPyramid, NON_PIXEL_SHADER_RESOURCE for RecordFacesCombine.
  ID3D12Resource* fill = nullptr;
  look::Atlas layout;
  look::FacesParameters parameters;
  bool swapped = false;  // a later pass from B into A: its own descriptor tables (RecordResolve's rule)
};

class ColorPipeline {
 public:
  static constexpr uint32_t RING_SLOTS = 128u;

  ColorPipeline() = default;
  ~ColorPipeline();
  ColorPipeline(const ColorPipeline&) = delete;
  ColorPipeline& operator=(const ColorPipeline&) = delete;

  bool Initialize(ID3D12Device* device, std::string* error);
  // False (logged, nothing recorded) when slot is out of range.
  bool RecordEncode(ID3D12GraphicsCommandList* list, uint32_t slot, const EncodePass& pass);
  // False when slot is out of range, or when no pipeline exists for pass.target_view_format.
  bool RecordDecode(ID3D12GraphicsCommandList* list, uint32_t slot, const DecodePass& pass);
  // False (logged, nothing recorded) when slot is out of range.
  bool RecordComputeDecode(ID3D12GraphicsCommandList* list, uint32_t slot, const ComputeDecodePass& pass);
  // False (logged, nothing recorded) when slot is out of range. Also used for the change field.
  bool RecordChange(ID3D12GraphicsCommandList* list, uint32_t slot, const ChangePass& pass);
  // D3D12-only fused change-field extraction + point-wise look shaping (never writes basis).
  bool RecordChangeShaped(ID3D12GraphicsCommandList* list, uint32_t slot, const ChangeShapePass& pass);
  bool RecordMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const MotionPass& pass);
  // Each: false (logged, nothing recorded) when slot is out of range.
  bool RecordMeter(ID3D12GraphicsCommandList* list, uint32_t slot, const MeterPass& pass);
  // One dispatch per level, with UAV barriers on both atlases between them.
  bool RecordPyramid(ID3D12GraphicsCommandList* list, uint32_t slot, const PyramidPass& pass);
  bool RecordProtect(ID3D12GraphicsCommandList* list, uint32_t slot, const ProtectPass& pass);
  bool RecordShape(ID3D12GraphicsCommandList* list, uint32_t slot, const ShapePass& pass);
  bool RecordFlow(ID3D12GraphicsCommandList* list, uint32_t slot, const FlowPass& pass);
  bool EnsureAdapt();
  void RecordAdapt(ID3D12GraphicsCommandList* list, uint32_t slot, nr::Size size, ID3D12Resource* input,
                   ID3D12Resource* memory, ID3D12Resource* fresh, ID3D12Resource* target, float share, bool grid);
  bool EnsureAdaptClassic();
  bool RecordAdaptClassicGrid(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass);
  bool RecordAdaptClassicDecide(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass);
  bool RecordAdaptClassicApply(ID3D12GraphicsCommandList* list, uint32_t slot, const AdaptClassicPass& pass);
  bool RecordCalmReduce(ID3D12GraphicsCommandList* list, uint32_t slot, const CalmPass& pass);
  bool RecordCalmApply(ID3D12GraphicsCommandList* list, uint32_t slot, const CalmPass& pass);
  bool RecordResolve(ID3D12GraphicsCommandList* list, uint32_t slot, const ResolveStrengthsPass& pass);
  bool RecordFacesPyramid(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass);
  bool RecordFacesCombine(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass);
  // The pass's difference (`changed` and `reference` both NON_PIXEL_SHADER_RESOURCE) despiked into `detail` (UNORDERED_ACCESS).
  bool RecordFacesDespike(ID3D12GraphicsCommandList* list, uint32_t slot, const FacesPass& pass);
  bool RecordFacesShow(ID3D12GraphicsCommandList* list, uint32_t slot, ID3D12Resource* target, ID3D12Resource* mask, nr::Size size);
  // Whether RecordDecode can write `target_view_format`.
  [[nodiscard]] bool HasDecodePipeline(DXGI_FORMAT target_view_format) const;
  // Whether the device can store to `format` through a typed UAV (cached per format).
  [[nodiscard]] bool SupportsTypedUavStore(DXGI_FORMAT format) const;
  [[nodiscard]] bool SupportsUavLoads() const { return uav_loads_; }
  // Whether the Keep faces pipeline was built; Initialize can succeed without it.
  [[nodiscard]] bool FacesReady() const { return faces_pipeline_ != nullptr; }
  // Whether both block calm pipelines were built; Initialize can succeed without them.
  [[nodiscard]] bool CalmReady() const { return calm_reduce_pipeline_ != nullptr && calm_apply_pipeline_ != nullptr; }

 private:
  friend struct ColorPipelineTestAccessor;
  [[nodiscard]] static shader::FlowConstants BuildFlowConstants(const FlowPass& pass);
  [[nodiscard]] static shader::CalmConstants BuildCalmConstants(const CalmPass& pass);
  [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(uint32_t index) const;
  [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(uint32_t index) const;
  void WriteShaderResource(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteUnorderedAccess(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format);
  struct View {
    ID3D12Resource* resource = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT;  // also a null view's
  };
  // The exposure SRV: the texture's own float format (typeless read as float), or a null R32_FLOAT view.
  [[nodiscard]] static View ExposureView(ID3D12Resource* exposure);
  // One pass's table: `shader_resources` into t0.., `unordered` into u0..; every other slot gets a null view.
  void WriteTable(uint32_t base, std::initializer_list<View> shader_resources, std::initializer_list<View> unordered);
  [[nodiscard]] bool SlotInRange(uint32_t slot, const char* pass) const;
  ID3D12PipelineState* ShapeNoShadowPipeline();
  ID3D12PipelineState* FlowClassicPipeline();
  ID3D12PipelineState* CalmReduceClassicPipeline();
  struct AsyncPipeline {
    enum class State : uint8_t { UNSTARTED, BUILDING, READY, FAILED };
    std::atomic<State> state{State::UNSTARTED};
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
    std::thread worker;
    bool active_logged = false;  // render-thread only: logged once when the ready pipeline is first bound
  };
  ID3D12PipelineState* ComputeDecodeClarityPipeline();
  ID3D12PipelineState* DecodeClarityPipeline(DXGI_FORMAT format);
  // `constants` into the root constants, then `pipeline` over width x height in 8x8 groups.
  void DispatchCompute(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, std::span<const std::byte> constants,
                       uint32_t base, uint32_t width, uint32_t height);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> encode_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> encode_shape_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> compute_decode_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> motion_pipeline_;
  // The look, meter and resolve pipelines.
  Microsoft::WRL::ComPtr<ID3D12PipelineState> meter_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pyramid_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> sunlit_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> protect_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> flow_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> flow_classic_pipeline_;
  bool flow_classic_failed_ = false;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_grid_, adapt_blend_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_classic_grid_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_classic_decide_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> adapt_classic_apply_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> calm_reduce_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> calm_reduce_classic_pipeline_;
  bool calm_reduce_classic_failed_ = false;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> calm_apply_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_fast_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_protect_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_hold_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_hold_full_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shape_noshadow_pipeline_;
  bool shape_noshadow_failed_ = false;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> resolve_pipeline_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> faces_pipeline_;  // Keep faces
  // A null entry records a format whose pipeline could not be built, so it is not retried every frame.
  std::unordered_map<DXGI_FORMAT, Microsoft::WRL::ComPtr<ID3D12PipelineState>> decode_pipelines_;
  AsyncPipeline compute_decode_clarity_pipeline_;
  std::unordered_map<DXGI_FORMAT, std::unique_ptr<AsyncPipeline>> decode_clarity_pipelines_;
  bool force_clarity_decode_fail_ = false;  // unit/WARP test hook only (ColorPipelineTestAccessor)
  mutable std::unordered_map<DXGI_FORMAT, bool> typed_uav_store_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> shader_heap_;  // shader-visible CBV/SRV/UAV ring
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> target_heap_;  // one CPU RTV, rewritten per decode
  uint32_t descriptor_size_ = 0u;
  bool uav_loads_ = false;  // TypedUAVLoadAdditionalFormats
};

}  // namespace calibra::color
