#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "color/color_pipeline.hpp"
#include "color/encoding.hpp"
#include "color/layer_scale.hpp"
#include "look/look_math.hpp"
#include "nr/session.hpp"
#include "nr/skip_reason.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/auto_exposure.hpp"
#include "sources/frame_capture.hpp"
#include "sources/field_trace.hpp"
#include "sources/look_plan.hpp"
#include "sources/person_depth_clone.hpp"
#include "sources/person_mask.hpp"
#include "sources/person_pick.hpp"
#include "sources/style_c_adapt.hpp"
#include "sources/style_c_classic.hpp"
#include <vector>
#include "sources/motion_source.hpp"
#include "sources/pipeline_rules.hpp"
#include "sources/present_motion_counts.hpp"
#include "sources/present_motion_ring.hpp"

namespace calibra::sources {
// The Present path's target: the primary swap chain's back buffer.
struct PresentTarget {
  ID3D12Resource* resource = nullptr;                // COPY_SOURCE on entry and on return
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  nr::BoundResource dlss_motion;
  float dlss_motion_scale_x = 1.f;
  float dlss_motion_scale_y = 1.f;
  bool dlss_motion_raw = false;
  bool dlss_motion_flip = false;
  nr::BoundResource launchpad_motion;  // this frame's CALIBRA_MV (back-buffer pixels), or none; converted before NR
  float motion_scale_x = 1.f;          // MotionScaleX/Y for it
  float motion_scale_y = 1.f;
};

struct DepthInput {
  ID3D12Resource* resource = nullptr;  // game depth resource, already shader-readable (never transitioned)
  nr::Rect region;                     // depth subrect, render-sized (all zero = whole resource)
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  bool inverted = false;
};

// The After-DLSS target: the region of DLSS's Output that NR runs on. Also pre-SR's
// input, where `resource` is the game's Color, only read.
struct UavTarget {
  ID3D12Resource* resource = nullptr;                // UNORDERED_ACCESS on entry and on return
  nr::Rect region;                                   // all zero means the whole resource
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  ID3D12Resource* exposure = nullptr;  // DLSS's ExposureTexture, NON_PIXEL_SHADER_RESOURCE, or null
  float exposure_factor = 1.f;         // DLSS.Exposure.Scale ÷ DLSS.Pre.Exposure
  bool has_exposure_factor = false;
  DepthInput depth;
};

struct PipelineResult {
  bool recorded = false;    // commands went onto the list: an After-DLSS caller owes a replay and a token
  bool nr_applied = false;  // the target now holds the decoded NR output
  uint32_t passes_run = 0u;
  nr::SkipReason reason = nr::SkipReason::NONE;  // NONE when every requested pass ran
  bool from_session = false;  // `reason` is Session::Evaluate's own, so its message explains it
  MotionSource motion_source = MotionSource::NONE;
  float motion_scale_x = 1.f;  // valid when motion_source == DIRECT: MV.Scale x MotionScale
  float motion_scale_y = 1.f;
  uint64_t token = 0u;  // split chain: a game-list recording's completion token (RecordOnGameList); 0 otherwise
  bool rr_depth_cloned = false;  // true when PersonDepthClone replaced target.depth this recording
};

// The sizes one recording's set of intermediates is made for, in both pipelines: a set made for other sizes is made again.
struct SetSizes {
  nr::Size output;         // the region NR's result lands on; Before upscaling: the work image
  nr::Size image;          // the work image, resolved: never empty
  nr::Size canvas;         // NR's network size (A and B), resolved: never empty
  nr::Size private_color;
  friend bool operator==(const SetSizes&, const SetSizes&) = default;
};

// Split chain: the part of the NR chain one recording runs. The default is every pass on the first set: the single chain of before the split.
struct ChainPart {
  nr::StageSlice slice;  // the Session's passes and their stage
  // The stage group's index in chain order (0: pass 1's), below NrPipeline::STAGE_SETS: its own surfaces, exposure, look and Keep faces. Keyed by the
  // group, not the stage, so a one-group chain always uses set 0, across placement switches too, exactly as the single set did.
  uint32_t set = 0u;
  const std::atomic<uint64_t>* dropped_tokens = nullptr;  // native context's cancellation counter, read only for eligible samples
  bool native_after_dlss = false;  // granted only for this native DX12 After DLSS call
  uint64_t settings_generation = 0u;

  [[nodiscard]] field_trace::Settings FieldSettings(nr::Size image, uint32_t style, float blend) const {
    return {image, style, blend, dropped_tokens ? dropped_tokens->load(std::memory_order_relaxed) : 0u, settings_generation};
  }
};

[[nodiscard]] constexpr ChainPart AfterDlssPart(ChainPart part, bool bridged, const std::atomic<uint64_t>* dropped_tokens = nullptr,
                                              uint64_t settings_generation = 0u) {
  part.dropped_tokens = bridged ? nullptr : dropped_tokens;
  part.settings_generation = bridged ? 0u : settings_generation;
  part.native_after_dlss = !bridged;
  return part;
}

[[nodiscard]] constexpr bool CanSampleField(const ChainPart& part, uint32_t passes_run, bool keep_faces,
                                            ExposureUse exposure_use, bool trace) {
  return part.native_after_dlss && part.set == 0u && part.slice.first == 0u && passes_run == 1u &&
         !keep_faces && exposure_use == ExposureUse::BLEND && trace;
}

// LookConfig and LookPlan are shared with the Vulkan pipeline in sources/look_plan.hpp.

// The stabiliser's motion vectors (current -> previous) with a resolved rect and their scale, or none: absent or unreadable vectors, or a rect reaching
// outside their texture (MotionRectOf), make Motion change-gated static.
[[nodiscard]] color::StabilizeMotion StabilizeMotionOf(const nr::BoundResource& motion, float scale_x, float scale_y);

enum class TargetKind : uint8_t {
  PRESENT,  // the source copy rests in both shader-read states, for the pixel-shader decode
  UAV,      // only NON_PIXEL_SHADER_RESOURCE, legal on compute queues too
  PRE_SR,
};

class NrPipeline final : private nr::PassResolver {
 public:
  static constexpr uint32_t STAGE_SETS = nr::SESSION_STAGES;  // split chain: one set per stage group

  NrPipeline(ID3D12Device* device, nr::Session& session, nr::Timeline& timeline);
  ~NrPipeline();  // releases the intermediates directly: only after the GPU is idle for them
  NrPipeline(const NrPipeline&) = delete;
  NrPipeline& operator=(const NrPipeline&) = delete;

  bool Initialize(std::string* error);
  PipelineResult RecordPresent(ID3D12GraphicsCommandList* list, const PresentTarget& target, const nr::Controls& controls,
                               bool reset_hint, const WorkLayout& layout = {}, const ChainPart& part = {});
  PipelineResult RecordUav(ID3D12GraphicsCommandList* list, const UavTarget& target, const nr::FrameInputs& inputs,
                           const nr::Controls& controls, const WorkLayout& layout = {}, const ChainPart& part = {});
  PipelineResult RecordPreSr(ID3D12GraphicsCommandList* list, const UavTarget& color, const nr::FrameInputs& inputs,
                             const nr::Controls& controls, const WorkLayout& layout, const ChainPart& part = {});
  // After RecordPreSr applied NR and until the next recording: what DLSS reads as Color. Before upscaling is always pass 1's group: set 0.
  [[nodiscard]] ID3D12Resource* PrivateColor() const { return sets_[0].intermediates.private_color.Get(); }
  // Split chain: the sets of the groups from `first` on, a chain that has fewer, go behind their last use, as a placement switch's set did.
  void RetireSetsFrom(uint32_t first);
  bool RecordMotionCopy(ID3D12GraphicsCommandList* list, const nr::BoundResource& motion, float scale_x, float scale_y, bool flip_y = false,
                        float offset_x = 0.f, float offset_y = 0.f);
  void ReleaseIntermediates();
  void ReleaseMotionCopies() {
    RetireMotionCopies();
    RetireDlssPresentMotion();
  }
  void ReleaseLaunchpadMotion() { RetireLaunchpadMotion(); }
  [[nodiscard]] uint64_t HeldBytes() const;
  // A DLSS Output format RecordUav can write: DescribeUavFormat knows it and the device stores to it.
  [[nodiscard]] bool SupportsUavTarget(DXGI_FORMAT format) const;
  // The look stage, the colour fixes, the mask and passes 2..10 for the next recordings.
  void SetLookConfig(const LookConfig& config);
  ID3D12Resource* PrepareMaskCopy(const D3D12_RESOURCE_DESC* mask);
  void NoteMaskCopied() { mask_.copied = (mask_.texture != nullptr); }
  // The exposure the latest recording's encode read (the Details line). Split chain: pass 1's group's (set 0).
  [[nodiscard]] ExposureReport LastExposure() const { return sets_[0].exposure_report; }
  // Keep faces: the device loads the formats its recombination reads back (typed UAV loads, as the look stage needs).
  [[nodiscard]] bool KeepFacesSupported() const { return color_.SupportsUavLoads() && color_.FacesReady(); }
  [[nodiscard]] PersonPickFeedback PollPersonPick();
  [[nodiscard]] PersonDepthState ObservedPersonDepth() const noexcept { return observed_person_depth_; }
  [[nodiscard]] sources::PersonBuildStatus PersonBuildStatus() const noexcept {
    return person_mask_requested_ && person_mask_ ? person_mask_->BuildStatus(person_mask_core_only_)
                                                 : sources::PersonBuildStatus::IDLE;
  }
  [[nodiscard]] PersonPickFeedback LastPersonPick() const noexcept {
    return person_pick_ ? person_pick_->Feedback() : PersonPickFeedback{};
  }
  ID3D12Resource* RecordRrDepthClone(ID3D12GraphicsCommandList* list, const PersonDepthCloneParams& params);
  void RetireRrDepthClone();
  // Unit-test hook: overrides ProcessPersonTable() without modifying person_pick.cpp.
  void SetPersonTableOverrideForTest(const PersonTable* table) noexcept { person_table_override_for_test_ = table; }
  [[nodiscard]] PersonMask* PersonMaskForTest() noexcept { return person_mask_.get(); }
  [[nodiscard]] PersonDepthClone* PersonDepthCloneForTest() noexcept { return person_depth_clone_.get(); }

 private:
  friend struct NrPipelineTestAccessor;
  using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
  // The look stage's surfaces (sources::LookPlan), apart from the main set so that the look never restarts
  // NR's history. Freed like the main set: at once when the GPU is done with them, else at their mark.
  struct LookSurfaces {
    LookPlan plan;
    look::Atlas atlas;
    Texture basis;
    Texture gauss;
    bool sunlit_valid = false;
    bool sunlit_ran = false;                // the previous frame ran the check
    Texture peaks;                          // the max-pyramid atlas, R16F
    Texture protect;
    std::array<Texture, 2> flow;
    std::array<Texture, 2> flow_motion;
    std::array<Texture, 2> calm;
    uint32_t current = 0u;                  // the history this frame writes
    bool history_valid = false;             // the histories hold a previous frame
    bool calm_valid = false;                // the previous flow frame ran the block calm: its tiles belong to that history
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };
  // CaLibra's copy of the effect's CALIBRA_MASK, in both shader-read states.
  struct MaskCopy {
    Texture texture;
    nr::Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT view_format = DXGI_FORMAT_R8_UNORM;
    uint64_t bytes = 0u;
    bool copied = false;  // the add-on has copied into it: recordings may bind it
    nr::Mark last_use;
  };
  struct MeterState {
    Texture state;
    std::optional<MeterBasis> basis;
    bool snap = true;  // first dispatch, metering basis change or pipeline reset
    bool initialized = false;  // at least one meter dispatch recorded on this state
    nr::Mark last_use;
  };
  // What the encode and the decode read as their exposure (InputExposure).
  struct ExposureChoice {
    ID3D12Resource* texture = nullptr;
    float factor = 1.f;
    bool metered = false;  // `texture` is the meter's state
    bool probe = false;    // the meter runs beside the game's exposure for Auto's check
    // With `probe`: the game's exposure as the meter reads it, and its share of the state's multiplier in stops.
    ID3D12Resource* game_texture = nullptr;
    float game_factor = 1.f;
    float game_weight = 0.f;
  };
  // The first two meter texels are copied into a readback ring and read once the GPU has passed them: a few frames
  // late, never a wait. A busy ring skips the sample.
  static constexpr uint32_t CHECK_SLOTS = 4u;
  struct ExposureCheck {
    Texture readback;
    std::array<nr::Mark, CHECK_SLOTS> marks = {};
    std::array<bool, CHECK_SLOTS> pending = {};
    std::array<bool, CHECK_SLOTS> has_probe = {};
    std::array<bool, CHECK_SLOTS> cut_eligible = {};  // a pipeline reset invalidates only the cut flag in outstanding samples
    uint32_t next = 0u;  // the oldest slot, written next
  };
  // Keep faces: the twin's output, which pass 1's recombination rewrites with the face mask the later passes read, and the pyramid of a pass's
  // weighted change, both at the canvas. Apart from the main set, made while Keep faces is on and freed like the look set.
  struct FaceSurfaces {
    Texture twin;
    Texture detail;
    Texture atlas;
    Texture fill;
    look::Atlas layout;
    nr::Size size;
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };

  struct LayerCoeffHistory {
    std::array<std::array<Texture, 3>, 2> tex;
    uint32_t current = 0u;
    bool valid = false;
  };

  struct LayerSurfaces {
    Texture input;
    Texture output;
    Texture prev_change;                                  // R16F at layer size (a1)
    Texture motion;
    Texture control_mask;
    std::array<Texture, 4> moments;
    std::array<Texture, 3> coeff;
    std::array<LayerCoeffHistory, LATER_PASSES> history;  // per later layer (index - 1)
    nr::Size size;
    nr::Size coeff_size;
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };

  // After NR: what the decode reads as t1.
  struct AfterNr {
    ID3D12Resource* texture = nullptr;            // the (shaped) change field
    std::optional<color::Upsampling> upsampling;  // unset: direct reads; set: resample the change field
    bool ok = true;                               // false: the change pass could not be recorded
    bool restore_person_keep = false;             // true: texture is flow history modified in-place by PersonMask::RecordKeep
    nr::Size person_keep_size;                    // work size for RecordKeepRestore
  };

  void ResolvePass(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* given, ID3D12Resource* returned) override;
  // Keep faces: pass 1's recombination (FacesPass with no mask), after the Session's twin evaluate.
  void CombineFaces(ID3D12GraphicsCommandList* list, ID3D12Resource* lighting, ID3D12Resource* faces) override;
  nr::LayerEvalTarget BeginLayer(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* color,
                                 ID3D12Resource* prev_input, const nr::FrameInputs& inputs) override;
  void EndLayer(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* color, ID3D12Resource* output,
                const nr::LayerEvalTarget& target, bool reset_history) override;
  bool EnsureLayerScale();
  bool EnsureLayerSurfaces(nr::Size size);
  bool EnsureLayerMask();
  void RetireLayerMask();
  bool EnsureLayerHistory(uint32_t layer_index);
  void NoteLayerFallback(std::string_view reason);
  // Keep faces: the twin and the atlas at `canvas`, made now unless held. False (logged once): Keep faces is skipped this recording.
  bool EnsureFaces(nr::Size canvas);
  // Keep faces: the recombination of one pass (`pass.changed` rewritten), on the recording's slot: the pyramid of its weighted change, then the combine.
  void RecordFaces(ID3D12GraphicsCommandList* list, color::FacesPass pass);
  [[nodiscard]] LookPlan LookPlanFor(nr::Size image) const;  // sources::PlanLook for this device and this set
  bool EnsureLook(const LookPlan& plan);       // false: optional shaping is skipped this recording
  bool EnsureCalm(nr::Size image);
  bool RecordCalm(ID3D12GraphicsCommandList* list, uint32_t slot, const color::FlowPass& flow, ID3D12Resource* output);
  void RetireMask();
  void NoteMeterBasis(uint8_t stage, color::Encoding encoding, float input_scale);
  ExposureChoice ChooseExposure(color::Encoding encoding, ID3D12Resource* game_texture, float game_factor,
                                bool has_game_factor = false);
  // The meter (and, for Auto's check, the copy of its state into the readback ring) before the encode.
  void RecordMeter(ID3D12GraphicsCommandList* list, uint32_t slot, color::MeterPass pass, const ExposureChoice& exposure);
  void PollExposureChecks(double seconds);
  ID3D12Resource* BoundMask(uint32_t slot);  // the mask copy for this recording, or null
  [[nodiscard]] static float FlowKeep(float frame_seconds, float stabilize_ms, bool fresh);
  [[nodiscard]] bool ClassicStyleCGroup(const nr::StageSlice& slice, uint32_t passes_run, const nr::Controls& controls) const;
  [[nodiscard]] look::ClassicLift ClassicLiftOf(const nr::StageSlice& slice, uint32_t passes_run, const nr::Controls& controls) const;
  AfterNr RecordAfterNr(ID3D12GraphicsCommandList* list, uint32_t slot, const color::EncodePass& encode,
                        ID3D12Resource* nr_output, uint32_t passes_run, bool reduced, bool look_ready, color::Upsampling upsampling,
                        const color::StabilizeMotion& motion, bool reset, bool fresh = false, bool classic = false,
                        const look::ClassicLift& classic_lift = {}, const std::optional<field_trace::Settings>& field = std::nullopt,
                        ID3D12Resource* person_control_mask = nullptr);

  LookConfig config_;
  look::LookSettings flow_settings_;  // the last enabled look, without the groups' temporary bypass
  // Keep faces: this recording's first pass ran its twin, so the later passes keep only their broad change inside the face mask. Split chain: the
  // recording's slice's first pass (`faces_first_`), whose own result the recombination already made.
  bool faces_ran_ = false;
  bool clarity_presr_unsupported_logged_ = false;
  uint32_t faces_first_ = 0u;
  uint32_t adapt_first_ = 0u;
  MaskCopy mask_;
  uint32_t resolve_slot_ = 0u;  // the recording's descriptor slot, for ResolvePass

  // What one recording needs allocated. A different plan reallocates the set.
  struct SetPlan {
    SetSizes sizes;
    DXGI_FORMAT copy_format = DXGI_FORMAT_UNKNOWN;  // the source copy's; UNKNOWN: none (pre-SR reads Color in place)
    uint32_t source_bytes_per_pixel = 0u;
    TargetKind kind = TargetKind::PRESENT;
    bool canvas_motion = false;                     // pre-SR in a canvas, with motion vectors to copy into it
    friend bool operator==(const SetPlan&, const SetPlan&) = default;
  };
  struct Intermediates {
    Texture source_copy;
    Texture model_a;
    Texture model_b;
    Texture zero_motion;
    Texture change;
    Texture canvas_motion;  // the canvas size: only with SetPlan::canvas_motion
    Texture private_color;  // pre-SR only
    SetPlan plan;
    uint64_t bytes = 0u;    // every texture above, as the budget charges them
    bool motion_needs_clear = true;
    bool reset_pending = true;  // only a frame that ran NR pays off the owed reset
    color::Encoding encoding = color::Encoding::AUTO;
    float input_scale = 0.f;
    nr::Mark last_use;  // the newest recording on this set (CommitSlot): the GPU is done with it once complete
  };
  // Split chain: what one stage group records on, apart from every other group's, so a group's encoding, size, exposure and look never
  // restart another's. With every pass at one stage only sets_[0] is ever made: the single set of before the split.
  struct StageSet;
  static constexpr uint32_t CLASSIC_READBACK_SLOTS = 16u;
  static constexpr uint32_t CLASSIC_READBACK_STRIDE = 512u;  // D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT
  struct ClassicReadbackSlot {
    nr::Mark mark{};
    uint64_t generation = 0u;
    uint64_t origin = 0u;
    bool in_use = false;
    bool consumed = false;
  };
  struct AdaptSurfaces {
    Texture twin, blend, grid, readback;
    std::array<Texture, 2> classic_grid;
    uint32_t classic_current = 0u;
    Texture classic_corr;
    Texture classic_state;     // 24x31 R32F
    Texture classic_readback;  // CLASSIC_READBACK_SLOTS * CLASSIC_READBACK_STRIDE READBACK buffer
    std::array<ClassicReadbackSlot, CLASSIC_READBACK_SLOTS> classic_slots{};
    std::array<uint32_t, CLASSIC_READBACK_SLOTS> classic_order{};
    uint32_t classic_order_head = 0u;
    uint32_t classic_order_size = 0u;
    uint32_t classic_next_slot = 0u;
    nr::Mark last_use{}, sample{};
    bool busy = false;
    uint64_t bytes = 0;
  };
  struct AdaptState {
    nr::RecordedNetwork network = nr::RecordedNetwork::UNKNOWN;
    StyleCAdapt control;
    StyleCAdapt::Plan plan{};
    StyleCClassic classic;
    StyleCClassic prev_classic;
    StyleCClassic::Plan classic_plan{};
    bool classic_step_pending = false;
    bool classic_first_frame = true;
    struct ReadyClassicReport {
      StyleCClassic::Report report;
      float dev = 0.f;
    };
    std::vector<ReadyClassicReport> classic_ready;
    uint32_t classic_ready_dropped = 0u;
    std::vector<float> samples;
    double elapsed = 0, spent[5]{};
    unsigned cuts = 0;
    uint64_t turn_frames = 0u;
    uint64_t total_frames = 0u;
    uint32_t recoveries = 0u;
    uint32_t heavy_hits = 0u;
    uint32_t mild_hits = 0u;
    uint32_t timeouts = 0u;
    uint32_t insufficient_goods = 0u;
    uint32_t readback_fulls = 0u;
    uint32_t dropped_reports = 0u;
    [[nodiscard]] bool IsClassic() const { return network == nr::RecordedNetwork::LEGACY; }
  };
  nr::AdaptTwin PrepareAdapt(bool reset) override;
  nr::AdaptTwin PrepareAdaptClassic(bool reset);
  void RetireAdapt(StageSet* set);
  void RecordAdapt(ID3D12GraphicsCommandList* list, uint32_t slot, nr::EvaluateResult& result);
  void RecordAdaptClassic(ID3D12GraphicsCommandList* list, uint32_t slot, nr::EvaluateResult& result);
  struct StageSet {
    AdaptSurfaces adapt;
    std::unique_ptr<AdaptState> adaptive;
    Intermediates intermediates;
    LookSurfaces look;
    FaceSurfaces faces;
    LayerSurfaces layer;
    std::string layer_fallback_reason;
    nr::Size layer_logged_canvas;
    nr::Size layer_logged_size;
    uint32_t layer_logged_tier = 0u;
    MeterState exposure;
    ExposureCheck check;
    AutoExposure auto_exposure;  // kept across surface recreation
    GameExposureReturnDetector exposure_return;
    GameExposurePresenceTracker exposure_presence;
    ExposureModeResetTracker exposure_mode_reset;
    SilentCutResetGate silent_cut_gate;
    std::optional<bool> last_trace_game_exposure;
    std::optional<float> last_trace_metered_stops;
    std::optional<float> last_trace_game_stops;
    ExposureReport exposure_report;
    MotionSource present_motion = MotionSource::NONE;  // the last present's provider
  };
  struct PresentMotionCounters : PresentMotionCounts {
    uint64_t age_max = 0u;
    uint64_t resets = 0u;
    std::chrono::steady_clock::time_point since;
  };

  static constexpr size_t MOTION_COPY_SLOTS = PRESENT_MOTION_SLOTS;  // room for the grown ring
  struct MotionCopies {
    std::array<Texture, MOTION_COPY_SLOTS> textures;
    std::array<uint64_t, MOTION_COPY_SLOTS> frames = {};    // the frame each copy was made for; 0 = none
    size_t slots = PRESENT_MOTION_MIN_SLOTS;                 // the slots in use, starting at PRESENT_MOTION_MIN_SLOTS
    std::array<nr::Mark, MOTION_COPY_SLOTS> last_use = {};  // the newest recording that wrote or read it
    nr::Size size;
  };

  struct LaunchpadMotion {
    Texture texture;
    nr::Size size;
    nr::Mark last_use;  // the newest recording that wrote and read it
  };
  struct DlssPresentMotion {
    Texture texture;
    nr::Size size;
    nr::Mark last_use;  // the newest recording that wrote and read it
  };

  Texture CreateTexture(nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                        const wchar_t* name);
  nr::SkipReason EnsureIntermediates(const SetPlan& plan);  // NONE on success, else OUT_OF_MEMORY
  // `set`'s intermediates only: freed now if the GPU is done with them, else at their mark. The Retire*(StageSet*) free one set's surfaces: the recording's,
  // or any from ReleaseIntermediates and RetireSetsFrom.
  void RetireSet(StageSet* set);
  void RetireLook(StageSet* set);
  void RetireCalm(StageSet* set);
  void RetireFaces(StageSet* set);
  void RetireLayer(StageSet* set);
  void RetireExposure(StageSet* set);
  void RetireExposureCheck(StageSet* set);
  [[nodiscard]] bool SyncPipelineReset(bool reset_hint);
  void RetireMotionCopies();   // likewise for the motion copies
  void RetireLaunchpadMotion();  // likewise for Launchpad's converted motion
  void RetireDlssPresentMotion();  // likewise for Direct3D 11's converted ring vectors
  bool MakeMotionCopies(size_t first, size_t end, nr::Size size);  // motion_copies_.textures[first, end); none kept on a failure
  nr::BoundResource ConvertDlssMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x, float scale_y,
                                      bool flip_y);
  nr::BoundResource ConvertLaunchpadMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x, float scale_y,
                                           const WorkLayout& work);
  void NoteEncoding(color::Encoding encoding, float input_scale);
  void CommitSlot(uint32_t slot);
  bool Encode(ID3D12GraphicsCommandList* list, uint32_t slot, color::EncodePass pass);
  nr::EvaluateResult Evaluate(ID3D12GraphicsCommandList* list, uint32_t slot, nr::FrameInputs inputs, const nr::Controls& controls,
                              const nr::StageSlice& slice, bool pipeline_reset, bool* blend_hint = nullptr, bool dlss = false);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  nr::Session& session_;
  nr::Timeline& timeline_;
  color::ColorPipeline color_;
  std::unique_ptr<color::LayerScale> layer_scale_;
  std::unique_ptr<PersonMask> person_mask_;
  std::unique_ptr<PersonPick> person_pick_;
  std::unique_ptr<PersonDepthClone> person_depth_clone_;
  const PersonTable* person_table_override_for_test_ = nullptr;
  PersonDepthState observed_person_depth_ = PersonDepthState::UNKNOWN;
  bool person_mask_requested_ = false;
  bool person_mask_core_only_ = false;
  bool force_legacy_person_for_test_ = false;
  bool person_blocked_by_faces_logged_ = false;
  std::optional<uint64_t> last_person_capture_nonce_;
  bool layer_scale_init_failed_ = false;
  bool layer_motion_ready_ = false;
  bool layer_mask_ready_ = false;
  bool force_layer_mask_alloc_fail_ = false;
  uint32_t layer_mask_dispatches_ = 0u;
  bool layer_failed_this_frame_ = false;
  bool force_layer_alloc_fail_ = false;
  bool force_no_uav_loads_ = false;
  bool force_adapt_classic_fail_ = false;
  uint64_t begin_layer_calls_ = 0u;
  std::array<bool, LATER_PASSES> last_layer_history_reset_ = {};
  std::array<uint64_t, LATER_PASSES> layer_steady_calls_ = {};
  field_trace::Readback field_trace_;
  frame_capture::Recorder frame_capture_;
  std::array<StageSet, STAGE_SETS> sets_;
  StageSet* set_ = &sets_[0];  // the recording's (ChainPart::set)
  std::array<nr::Mark, color::ColorPipeline::RING_SLOTS> slot_marks_ = {};
  uint32_t next_slot_ = 0u;
  uint64_t last_present_frame_ = 0u;
  bool allocation_failure_logged_ = false;
  MotionCopies motion_copies_;
  PresentMotionCounters present_motion_counters_;
  LaunchpadMotion launchpad_motion_;
  DlssPresentMotion dlss_present_motion_;
};

}  // namespace calibra::sources
