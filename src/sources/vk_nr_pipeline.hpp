#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "color/encoding.hpp"
#include "color/vk_color_pipeline.hpp"
#include "look/look_math.hpp"
#include "nr/session.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/auto_exposure.hpp"
#include "sources/look_plan.hpp"
#include "sources/nr_pipeline.hpp"
#include "sources/present_motion_ring.hpp"
#include "vk/nr_functions.hpp"
#include "vk/nr_image.hpp"

namespace calibra::sources {
struct VkDlssTarget {
  const NVSDK_NGX_Resource_VK* resource = nullptr;   // After DLSS: DLSS's Output, a storage view in GENERAL on entry and on return
  nr::Rect region;                                   // all zero means the whole resource (After DLSS only)
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  const NVSDK_NGX_Resource_VK* exposure = nullptr;  // DLSS's ExposureTexture (a sampled view in SHADER_READ_ONLY_OPTIMAL), or null
  float exposure_factor = 1.f;                      // DLSS.Exposure.Scale / DLSS.Pre.Exposure
  bool has_exposure_factor = false;
};

struct VkPresentTarget {
  VkImage image = VK_NULL_HANDLE;
  VkImageLayout layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  nr::Size size;
  VkFormat copy_format = VK_FORMAT_UNDEFINED;
  color::Encoding encoding = color::Encoding::SRGB;  // resolved, never AUTO
  float diffuse_white_nits = 100.f;
  float transfer_strength = 1.f;
  float color_strength = 1.f;
  // DLSS's vectors copied in the game's frame for this present (PresentMotion: SHADER_READ_ONLY_OPTIMAL, in the motion region's own pixels, scaled), bound
  // whole at (1, 1); or null.
  const NVSDK_NGX_Resource_VK* dlss_motion = nullptr;
  nr::Size dlss_motion_gap_size;
  // Otherwise this frame's CALIBRA_MV (a sampled view in SHADER_READ_ONLY_OPTIMAL, back-buffer pixels), converted into the work image's pixels; or none.
  color::VkSampledView launchpad_motion;
  nr::Size launchpad_size;
  VkFormat launchpad_format = VK_FORMAT_UNDEFINED;
  float motion_scale_x = 1.f;  // MotionScaleX/Y for CALIBRA_MV
  float motion_scale_y = 1.f;
};

class VkNrPipeline final : private nr::PassResolver {
 public:
  static constexpr uint32_t STAGE_SETS = nr::SESSION_STAGES;  // split chain: one set per stage group, as NrPipeline's

  VkNrPipeline(const vk::NrFunctions& functions, VkDevice device, const VkPhysicalDeviceMemoryProperties& memory, nr::Session& session,
               nr::Timeline& timeline);
  ~VkNrPipeline();  // frees directly: only after the device is idle for them
  VkNrPipeline(const VkNrPipeline&) = delete;
  VkNrPipeline& operator=(const VkNrPipeline&) = delete;

  bool Initialize(std::string* error);
  // The look stage, the colour fixes (InputExposure included: Auto or Game binds DLSS's exposure texture and scale, Metered the meter's
  // state, Manual none), the mask and passes 2..10's model controls and own strengths for the next recordings, with Δt per recording.
  void SetLookConfig(const LookConfig& config);
  void SetLookStorage(bool supported) { look_storage_ = supported; }
  // Builds the encode, decode and look pipelines of `output_format` now (the caller warms them at enable, outside the hooked
  // evaluate). False when the format has no variant or one could not be built: nothing would be recorded for it.
  bool Prepare(VkFormat output_format) { return color_.Prepare(output_format); }
  // `output_format`'s pipelines are built already, so a recording builds nothing inside the hooked evaluate.
  [[nodiscard]] bool Prepared(VkFormat output_format) const { return color_.Prepared(output_format); }
  PipelineResult RecordAfterDlss(VkCommandBuffer buffer, const VkDlssTarget& target, const nr::FrameInputs& inputs, const nr::Controls& controls,
                                 const WorkLayout& layout = {}, const ChainPart& part = {});
  PipelineResult RecordPreSr(VkCommandBuffer buffer, const VkDlssTarget& color, const nr::FrameInputs& inputs, const nr::Controls& controls,
                             const WorkLayout& layout, const ChainPart& part = {});
  PipelineResult RecordPresent(VkCommandBuffer buffer, const VkPresentTarget& target, const nr::Controls& controls, bool reset_hint,
                               const WorkLayout& layout = {}, const ChainPart& part = {});
  // After RecordPreSr applied NR and until the next recording: what DLSS reads as Color (a pointer to the struct the pipeline owns, valid while the set is).
  // Before upscaling is always pass 1's group: set 0.
  [[nodiscard]] const NVSDK_NGX_Resource_VK* PrivateColor() const {
    const Intermediates& set = sets_[0].intermediates;
    return set.private_color.image != VK_NULL_HANDLE ? &set.private_color.ngx : nullptr;
  }
  // Split chain: the sets of the groups from `first` on, which a chain that has fewer no longer uses, go behind their last use, as a
  // placement switch's set did.
  void RetireSetsFrom(uint32_t first);
  // The formats Before upscaling reads the game's Color in: the five output variants, and BGRA8 (a sampled view needs no storage format).
  [[nodiscard]] static bool PreSrColorFormatSupported(VkFormat format);
  [[nodiscard]] static bool MotionFormatReadable(VkFormat format);
  // The colour pipeline's pre-SR pipelines (the sampled encode, the private-colour decode, the motion copy, the look), built now so the first compile stays
  // out of the hooked evaluate. False when one could not be built.
  bool PreparePreSr() { return color_.PreparePreSr(); }
  VkImage PrepareMaskCopy(VkFormat format, nr::Size size, bool* first);
  void NoteMaskCopied() { mask_.copied = (mask_.image.image != VK_NULL_HANDLE); }
  // The exposure the latest recording's encode read (the Details line), as Direct3D 12's NrPipeline. Split chain: pass 1's group's (set 0).
  [[nodiscard]] ExposureReport LastExposure() const { return sets_[0].exposure_report; }
  // Keep faces: the device loads and stores the formats its recombination needs (the look's).
  [[nodiscard]] bool KeepFacesSupported() const { return look_storage_ && !color_.FacesFailed(); }
  // The mask copy, now when the GPU has passed its last use, else at its mark (Mask off, the effect off, NR off).
  void ReleaseMaskCopy() { RetireMask(); }
  PresentMotionWrite RecordPresentMotion(VkCommandBuffer buffer, const color::VkSampledView& motion, nr::Rect region, float scale_x, float scale_y,
                                         uint64_t frame, bool flip_y = false, float offset_x = 0.f, float offset_y = 0.f);
  // The copy for `frame` (PickPresentMotion: its own, else the newest at most PRESENT_MOTION_MAX_AGE frames older, whose age goes to `age`), or an empty one;
  // stamps its last use with the current mark (NR or the bridge reads it in this frame).
  [[nodiscard]] vk::NrImage PresentMotion(uint64_t frame, uint64_t* age = nullptr);
  [[nodiscard]] bool HasPresentMotion(uint64_t frame) const;  // PresentMotion without the stamp
  // The motion copy's pipeline, built now so its first compile stays out of the hooked evaluate. False when it could not be built.
  bool PreparePresentMotion() { return color_.PrepareMotion(); }
  // The slots, freed now when the GPU has passed them, else at their marks (FreeFinished); the ring returns to PRESENT_MOTION_MIN_SLOTS.
  void ReleasePresentMotion();
  void ReleaseIntermediates();
  // ReleaseIntermediates without the mask copy: A, B, the change field, the look surfaces and the meter's state, which only the game's command buffers use,
  // so their completion tokens cover them (the game's NGX shutdown).
  void ReleaseNrSurfaces();
  size_t FreeFinished();
  // Split chain: every stage set's surfaces count.
  [[nodiscard]] uint64_t HeldBytes() const;

 private:
  struct Intermediates {
    vk::NrImage a;
    vk::NrImage b;
    vk::NrImage zero_motion;    // MotionVectors = None (or Before upscaling's canvas without readable vectors)
    vk::NrImage canvas_motion;  // Before upscaling in a canvas: the game's vectors copied in, mirrored like the image
    vk::NrImage private_color;
    vk::NrImage change;
    SetSizes sizes;             // the canvas is the work image, padded before upscaling below the floor
    bool pre_sr = false;
    uint64_t bytes = 0u;         // what the budget is charged for A, B, the change field and the private colour
    uint64_t motion_bytes = 0u;  // and for each motion image, while it exists
    bool reset_pending = true;   // a new set, or a new encoding: NR's history starts afresh
    color::Encoding encoding = color::Encoding::AUTO;
    float input_scale = 0.f;
    nr::Mark last_use;  // the newest recording on this set: the GPU is done with it once complete
  };

  // As in Direct3D 12's LookSurfaces, the look stage's surfaces (sources::LookPlan), apart from the main set so that the look never restarts NR's history.
  struct LookSurfaces {
    LookPlan plan;
    look::Atlas atlas;
    vk::NrImage basis;
    vk::NrImage gauss;
    vk::NrImage peaks;                          // the max-pyramid atlas, R16F
    vk::NrImage protect;
    std::array<vk::NrImage, 2> flow;
    std::array<vk::NrImage, 2> flow_motion;
    uint32_t current = 0u;                      // the history this frame writes
    bool history_valid = false;                 // the histories hold a previous frame
    bool carried = false;
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };

  // Keep faces, Direct3D 12's FaceSurfaces: the twin's output (an NGX output, then the face mask the later passes read) and the pyramid of a pass's
  // weighted change, at the canvas. Apart from the main set, made while Keep faces is on, opened each recording like A and B, and freed like the look set.
  struct FaceSurfaces {
    vk::NrImage twin;
    vk::NrImage detail;
    vk::NrImage atlas;
    vk::NrImage fill;
    look::Atlas layout;
    nr::Size size;
    uint64_t bytes = 0u;
    nr::Mark last_use;
  };

  // CaLibra's copy of the effect's CALIBRA_MASK, sampled in SHADER_READ_ONLY_OPTIMAL once copied into.
  struct MaskCopy {
    vk::NrImage image;
    nr::Size size;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint64_t bytes = 0u;
    bool copied = false;
    nr::Mark last_use;
  };

  // After NR: what the decode reads as t1.
  struct AfterNr {
    VkImageView view = VK_NULL_HANDLE;            // the (shaped) change field
    std::optional<color::Upsampling> upsampling;  // unset: direct reads; set: resample the change field
    bool ok = true;                               // false: the change pass could not be recorded
  };

  struct MeterState {
    vk::NrImage state;
    std::optional<MeterBasis> basis;
    bool snap = true;  // first dispatch, metering basis change or pipeline reset
    bool initialized = false;  // at least one meter dispatch recorded on this state
    bool carried = false;  // moved UNDEFINED -> GENERAL (once)
    nr::Mark last_use;
  };
  // What the encode and the decode read as their exposure (InputExposure).
  struct ExposureChoice {
    color::VkSampledView view;
    float factor = 1.f;
    bool metered = false;  // `view` is the meter's state
    bool probe = false;    // the meter runs beside the game's exposure for Auto's check
    // With `probe`: the game's exposure as the meter reads it, and its share of the state's multiplier in stops.
    color::VkSampledView game_view;
    float game_factor = 1.f;
    float game_weight = 0.f;
  };
  // Like Direct3D 12, the first two meter texels are copied into a host-visible ring and read once the GPU has passed them.
  static constexpr uint32_t CHECK_SLOTS = 4u;
  struct ExposureCheck {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const std::byte* mapped = nullptr;  // host-coherent, mapped for the buffer's life
    std::array<nr::Mark, CHECK_SLOTS> marks = {};
    std::array<bool, CHECK_SLOTS> pending = {};
    std::array<bool, CHECK_SLOTS> has_probe = {};
    std::array<bool, CHECK_SLOTS> cut_eligible = {};  // a pipeline reset invalidates only the cut flag in outstanding samples
    uint32_t next = 0u;  // the oldest slot, written next
  };

  // One of the Present motion copies (PRESENT_MOTION_SLOTS): the frame it was made for (0 = none) and the newest recording that wrote or read it.
  struct PresentMotionSlot {
    vk::NrImage image;
    uint64_t frame = 0u;
    nr::Mark last_use;
  };
  static constexpr size_t PRESENT_MOTION_SLOTS = ::calibra::sources::PRESENT_MOTION_SLOTS;  // room for 8; 4 in use until the ring grows
  [[nodiscard]] std::array<uint64_t, PRESENT_MOTION_SLOTS> PresentMotionFrames() const;
  static constexpr size_t MAX_OPENED = 25u;              // the images one recording moves UNDEFINED -> GENERAL at its start (Before upscaling: 21)

  // Native NR at Present's own images, used in CaLibra's own command buffers on ReShade's queue alone (their marks are frames: that queue's frame
  // signal follows each submission).
  struct PresentSurfaces {
    vk::NrImage staging;    // `format`: the swap-chain image's bits, copied raw
    vk::NrImage color;
    vk::NrImage launchpad;
    vk::NrImage stand_in;
    nr::Size stand_in_size;
    nr::Size size;
    VkFormat format = VK_FORMAT_UNDEFINED;
    nr::Size launchpad_size;
    uint64_t bytes = 0u;  // the staging image and the intermediate, while they exist
    uint64_t launchpad_bytes = 0u;
    nr::Mark last_use;
    nr::Mark launchpad_last_use;
  };

  // An image ReShade's queue also uses, retired at `mark` (FreeFinished).
  struct RetiredImage {
    vk::NrImage image;
    nr::Mark mark;
  };

  struct StageSet {
    Intermediates intermediates;
    LookSurfaces look;
    FaceSurfaces faces;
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
  };

  // `set`'s surfaces, freed now if the GPU is done with them, else at their mark: the recording's set, or any from ReleaseNrSurfaces and RetireSetsFrom.
  void RetireSet(StageSet* set);
  void RetireLook(StageSet* set);
  void RetireMask();
  void RetirePresent();           // the staging image and the intermediate (and Launchpad's conversion)
  void RetirePresentLaunchpad();  // Launchpad's conversion alone (its vectors stopped coming)
  // CALIBRA_MV into present_.launchpad at `work`'s canvas, in the work image's pixels, filtered as the motion copy filters (non-finite vectors dropped,
  // the rest clamped), then handed to NGX in SHADER_READ_ONLY_OPTIMAL. False when nothing was written (NR then binds no vectors).
  bool ConvertLaunchpadMotion(VkCommandBuffer buffer, const VkPresentTarget& target, const WorkLayout& work);
  // present_.stand_in at `size`, cleared to zero and handed to NGX in SHADER_READ_ONLY_OPTIMAL; null when it cannot be made.
  const NVSDK_NGX_Resource_VK* ZeroStandIn(VkCommandBuffer buffer, nr::Size size);
  void RetireExposure(StageSet* set);
  void RetireExposureCheck(StageSet* set);
  [[nodiscard]] bool SyncPipelineReset(bool reset_hint);
  bool EnsureExposureCheck();  // the readback ring, made on first use
  void PollExposureChecks(double seconds);
  // Frees `image` now when `mark` is complete, else keeps it in `reshade_retired_` (never in the timeline's pending releases).
  void RetireReshadeImage(const vk::NrImage& image, const nr::Mark& mark);
  // The Session's nr::PassResolver: pass `index`'s own Transfer and Colour strength applied to its raw output in place (Direct3D 12's ResolvePass).
  void ResolvePass(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* given, ID3D12Resource* returned) override;
  // Keep faces: pass 1's recombination, after the Session's twin evaluate (Direct3D 12's CombineFaces).
  void CombineFaces(ID3D12GraphicsCommandList* list, ID3D12Resource* lighting, ID3D12Resource* faces) override;
  // Keep faces: the twin and the atlas at `canvas`, made now unless held. False (logged once): Keep faces is skipped this recording.
  bool EnsureFaces(nr::Size canvas);
  void RetireFaces(StageSet* set);
  // Keep faces: one pass's recombination (`pass.changed` rewritten) on the recording's slot: a barrier, the pyramid of its weighted change, the combine.
  void RecordFaces(VkCommandBuffer buffer, color::VkFacesPass pass);
  // Keep faces, before a recording's Session evaluate: the twin's surfaces and `frame_inputs->faces` while it is on (and can run), else its surfaces go.
  // Call before OpenRecording, which opens the surfaces. Split chain: the twin of `slice`'s first pass, at its stage.
  void PrepareFaces(nr::Size canvas, const nr::Controls& controls, const nr::StageSlice& slice, nr::FrameInputs* frame_inputs);
  // The look set for `plan`, made now unless it is the one held. False (logged once): optional shaping is skipped this recording.
  bool EnsureLook(const LookPlan& plan);
  [[nodiscard]] LookPlan LookPlanFor(nr::Size image) const;  // sources::PlanLook for this device and this set
  [[nodiscard]] color::VkSampledView BoundMask(uint32_t slot);             // the mask copy for this recording, or none
  // A global memory dependency: everything written before `source_stage` is visible to everything after (every CaLibra image stays in GENERAL).
  void Barrier(VkCommandBuffer buffer, VkPipelineStageFlags source_stage) const;
  void OpenRecording(VkCommandBuffer buffer, std::span<const vk::NrImage* const> images, bool with_look);
  // An CaLibra image NGX reads as an input (the zero or canvas motion, the private colour) moves GENERAL -> SHADER_READ_ONLY_OPTIMAL, as a game's own inputs
  // are, with the write finished and visible to everything after.
  void HandToNgx(VkCommandBuffer buffer, const vk::NrImage& image) const;
  // The game's exposure texture as a sampled view (SHADER_READ_ONLY_OPTIMAL), or empty when it is not an image view.
  [[nodiscard]] static color::VkSampledView GameExposureView(const NVSDK_NGX_Resource_VK* exposure);
  void NoteMeterBasis(uint8_t stage, color::Encoding encoding, float input_scale);
  // Direct3D 12's ChooseExposure: the game's exposure, the meter's state (made now when it is wanted and the device can), or none. Call before OpenRecording.
  ExposureChoice ChooseExposure(color::Encoding encoding, const NVSDK_NGX_Resource_VK* game_texture, float game_factor,
                                bool has_game_factor = false);
  bool RecordMeter(VkCommandBuffer buffer, uint32_t slot, color::VkMeterPass pass, const ExposureChoice& exposure);
  // The stabiliser's motion vectors (the game's own, current -> previous) with a resolved rect and their scale, or none: absent or unreadable vectors make
  // Motion change-gated static, as Direct3D 12's StabilizeMotionOf.
  [[nodiscard]] static color::VkStabilizeMotion StabilizeMotionOf(const nr::FrameInputs& inputs);
  // The target's input scale, and NR's history restarting when the encoding or the scale changed.
  float NoteEncoding(const VkDlssTarget& target);
  // Generate the required change field, optionally shape it, and make the writes visible to composition.
  AfterNr RecordAfterNr(VkCommandBuffer buffer, uint32_t slot, const color::VkEncodePass& encode, VkImageView nr_output, uint32_t passes_run, bool reduced, bool look_ready,
                        color::Upsampling upsampling, const color::VkStabilizeMotion& motion, bool reset);
  void LogAllocationFailure(nr::Size size);  // once until an allocation works again

  vk::NrFunctions functions_;
  VkDevice device_;
  nr::Session& session_;
  nr::Timeline& timeline_;
  color::VkColorPipeline color_;
  VkPhysicalDeviceMemoryProperties memory_;
  LookConfig config_;
  look::LookSettings flow_settings_;  // the last enabled look, without the groups' temporary bypass
  bool look_storage_ = true;
  std::array<StageSet, STAGE_SETS> sets_;
  StageSet* set_ = &sets_[0];  // the recording's (ChainPart::set)
  // Keep faces: this recording's first pass ran its twin, so the later passes keep only their broad change inside the face mask. Split chain: the
  // recording's slice's first pass (`faces_first_`), whose own result the recombination already made.
  bool faces_ran_ = false;
  uint32_t faces_first_ = 0u;
  MaskCopy mask_;
  uint32_t resolve_slot_ = 0u;  // the recording's ring slot, for ResolvePass
  std::array<PresentMotionSlot, PRESENT_MOTION_SLOTS> present_motion_;
  nr::Size present_motion_size_;        // the slots' size: the motion region
  uint64_t present_motion_bytes_ = 0u;  // the slots in use, while they exist
  size_t present_motion_slots_ = PRESENT_MOTION_MIN_SLOTS;  // grows from PRESENT_MOTION_MIN_SLOTS after a copy skips a slot still being read
  // Makes present_motion_[first, end) at `size`; on a failure none of them stays (logged) and false.
  bool MakePresentMotionSlots(size_t first, size_t end, nr::Size size);
  PresentSurfaces present_;
  MotionSource present_motion_source_ = MotionSource::NONE;         // the latest Present recording's provider (a switch restarts NR's history)
  std::vector<RetiredImage> reshade_retired_;  // retired slots and mask copies whose mark is not complete yet
  std::array<nr::Mark, color::VkColorPipeline::RING_SLOTS> slot_marks_ = {};
  uint32_t next_slot_ = 0u;
  bool allocation_failure_logged_ = false;
};

}  // namespace calibra::sources
