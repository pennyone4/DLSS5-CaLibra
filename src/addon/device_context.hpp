#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "addon/chain_plan.hpp"
#include "addon/frame_config.hpp"
#include "addon/frame_trigger.hpp"
#include "addon/placement.hpp"
#include "addon/recording_status.hpp"
#include "addon/rr_observer.hpp"
#include "addon/stage_book.hpp"
#include "addon/stage_math.hpp"
#include "color/encoding.hpp"
#include "ngx_hooks/dlss_capture.hpp"
#include "ngx_hooks/frame_generation.hpp"
#include "nr/host.hpp"
#include "nr/real_host.hpp"
#include "nr/session.hpp"
#include "nr/snippet.hpp"
#include "nr/timeline.hpp"
#include "nr/types.hpp"
#include "sources/after_dlss_source.hpp"
#include "sources/pre_sr_source.hpp"
#include "sources/present_source.hpp"
#include "sources/work_size.hpp"
#include "state/compute_shadow.hpp"
#include "ui/settings.hpp"
#include "ui/status_text.hpp"

namespace calibra::addon {
// What the ReShade adapter supplies for one Present-path NR recording.
class FrameHost {
 public:
  virtual ~FrameHost() = default;
  // Submits what ReShade recorded on the immediate list so far, which also empties its binding cache.
  virtual void FlushPending() = 0;
  // The native immediate list; valid after FlushPending.
  virtual ID3D12GraphicsCommandList* NativeList() = 0;
  // Moves the back buffer between states through ReShade's barrier API.
  virtual void TargetBarrier(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) = 0;
};

struct TargetInfo {
  ID3D12Resource* resource = nullptr;  // the primary swap chain's current back buffer
  color::ColorSpace color_space = color::ColorSpace::UNKNOWN;
  std::string_view problem;  // why the back buffer cannot reach NR (the D3D11 bridge); NR stays off and says it
  // The back buffer's size and format while `resource` is null. The D3D11 bridge makes
  // its shared copy only while NR is not OFF, so the Session decides to load from these; NR runs from the next frame.
  nr::Size size;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct ContextStatus {
  nr::SessionStatus session;
  std::string message;                        // why NR is blocked or skipped; empty while it runs
  TriggerPoint trigger = TriggerPoint::NONE;  // where the Present path ran most recently
  bool nr_applied = false;                    // on the most recent frame of the chosen placement
  uint32_t passes_run = 0u;
  nr::Size frame;
  std::optional<color::Encoding> encoding;  // the Present path's, resolved; nullopt when unsupported
  float diffuse_white_nits = 0.f;           // effective value
  uint64_t intermediate_bytes = 0u;         // the live set; excludes sets awaiting the GPU
  bool device_lost = false;
  Placement placement = Placement::NONE;
  std::string placement_line;  // FormatPlacementLine
  ngx_hooks::FrameGenState frame_generation;
  bool dlss_seen = false;           // a main-handle evaluate reached this context
  bool dlss_latch_tripped = false;  // removed within DLSS_LATCH_WINDOW of a game-list recording
  nr::Size work;                    // the settled work image of the chosen placement
  nr::Size canvas;                  // NR's network size: `work`, or the floor canvas it is padded into
  std::string work_line;            // "Working at 1920x1080 of 3840x2160 (Edge-aware)"; empty before a frame
  std::string exposure_line;
  sources::MotionSource motion_source = sources::MotionSource::NONE;  // the latest recording's
  std::string motion_line;  // "Motion vectors: DLSS (the game's own, scale 1 x 1)"; never empty
  std::string ui_correction_note;  // why UI correction does nothing on this placement
  bool keep_faces_supported = true;  // Keep faces: the pipeline can recombine the extra run (ui::KeepFacesFacts::gpu_ready)
  // The pieces of `message`, for the status card.
  std::string blocked;
  bool claimed_elsewhere = false;
  std::string output_problem;
  std::string placement_note;
  nr::SkipReason skip_reason = nr::SkipReason::NONE;
  bool skip_from_session = false;
  // What Setup and the working card need, from every path.
  bool game_passes_motion = true;                                    // the latest main evaluate carried motion vectors (true before any)
  ui::MotionGap dlss_motion_gap = ui::MotionGap::NONE;               // why DLSS's vectors are not what NR used on the latest recording
  ui::MotionGap launchpad_gap = ui::MotionGap::NONE;                 // the same for Launchpad's CALIBRA_MV
  ui::ResolutionMode resolution_applied = ui::ResolutionMode::FULL;  // the stored mode, or Full where it cannot apply
  color::Upsampling upsampling = color::Upsampling::EDGE_AWARE;
  // NR is held off after the game's NGX shutdown until its DLSS starts again (ui::D3D12_NGX_SHUT_DOWN_REASON); empty otherwise, and once abandoned
  // (`abandoned`: the shutdown's wait ran out, so NR stays off for the session; the output problem says so).
  std::string_view held;
  bool abandoned = false;
  std::string after_dlss_problem;        // NoteStageProblem's, for Setup
  std::string before_upscaling_problem;
  std::string chain_line;
  std::string chain_note;
  struct Group {
    Stage stage = Stage::PRESENT;
    uint32_t first = 0u;  // 0-based
    uint32_t count = 0u;
    bool nr_applied = false;
    uint32_t passes_run = 0u;
    nr::SkipReason skip_reason = nr::SkipReason::NONE;
    sources::MotionSource motion_source = sources::MotionSource::NONE;
    nr::Size work;
    nr::Size canvas;
  };
  std::array<Group, STAGE_COUNT> groups = {};
  uint32_t group_count = 0u;
};

// How long the game's Direct3D 12 NGX shutdown waits for NR's submitted work before CaLibra releases NR on the device (else abandons it), as Vulkan's.
inline constexpr std::chrono::milliseconds D3D12_CORE_SHUTDOWN_WAIT{2000};

// The DLSS placements' reason on a bridged context; Source After DLSS shows it on the placement line.
// defined in ui/status_text.hpp, so the 32-bit add-on has it without this header.
inline constexpr std::string_view BRIDGED_DLSS_REASON = ui::BRIDGED_DLSS_REASON;

// What a Direct3D 11 bridge's context wants done at one hooked DLSS evaluate of the main handle, decided before anything is copied.
enum class BridgedDlssWork : uint8_t {
  NONE,              // a passthrough: nothing crosses for this evaluate
  AFTER_DLSS,        // after the original evaluate: the hand-off around NR on DLSS's output
  BEFORE_UPSCALING,  // before the original evaluate: the hand-off around NR on DLSS's colour input
  PRESENT_MOTION,    // after the original evaluate: DLSS's vectors into the Present path's ring
};
struct BridgedDlssDecision {
  BridgedDlssWork work = BridgedDlssWork::NONE;
  // Split chain: pass 1 runs inside the game's frame and a later group at Present, so DLSS's vectors also go into the Present path's ring, before
  // `work` (After DLSS) runs. PRESENT_MOTION (pass 1 at Present) never sets it.
  bool present_motion = false;
  float motion_scale_x = 1.f;
  float motion_scale_y = 1.f;
};

// How a context runs.
struct ContextOptions {
  bool bridged = false;            // on the D3D11 bridge's private device: the DLSS placements are unavailable
  bool dlss_stages = false;
  std::unique_ptr<nr::Host> host;  // tests: an NR stand-in; null runs NVIDIA's runtime (RealHost)
  // The game process's DXGI local budget and usage, for RealHost::QueryMemory to combine with its
  // own (the 32-bit helper); nullopt or a zero budget = not measured. Called on the frame's thread, under the caller's lock.
  std::function<std::optional<nr::MemoryInfo>()> game_memory;
};

class DeviceContext {
 public:
  static std::unique_ptr<DeviceContext> Create(ID3D12Device* device, nr::SnippetConfig snippet_config,
                                               std::string* error, ContextOptions options = {});
  ~DeviceContext();
  DeviceContext(const DeviceContext&) = delete;
  DeviceContext& operator=(const DeviceContext&) = delete;

  // Non-empty keeps NR off with this message (a conflicting host, a missing runtime file).
  void SetBlockedReason(std::string reason);
  // Why the DLSS placements cannot run this session (hooks off or failed, ReShade older than 6.1,
  // the latch); empty when they can. The add-on decides it at start.
  void SetDlssUnavailableReason(std::string reason);
  // First thing in the present event of the primary swap chain.
  [[nodiscard]] bool HasFrameGenerationCadence() const { return frame_generation_.HasCadence(); }
  void NoteDisplayedPresent(std::chrono::steady_clock::time_point now, uint32_t ngx_live) {
    frame_generation_.OnPresent(now);
    frame_generation_.Update(now, ngx_live);
  }
  TriggerPoint BeginFrame(ID3D12CommandQueue* queue, const FrameSettings& settings, const FrameFacts& facts, const TargetInfo& target,
                          bool marker_expected, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  TriggerPoint OnBeginEffects(bool usable) { return trigger_.OnBeginEffects(usable); }  // 1.1.6
  TriggerPoint OnTechnique(bool is_marker) { return trigger_.OnTechnique(is_marker); }
  void EndFrame() { trigger_.EndFrame(); }
  sources::PresentResult Run(FrameHost* host, D3D12_RESOURCE_STATES entry_state, TriggerPoint point,
                             ID3D12Resource* motion = nullptr, bool motion_is_dlss = false, float dlss_scale_x = 1.f,
                             float dlss_scale_y = 1.f, nr::Rect dlss_motion_region = {});
  // After the hooked evaluate of this device's main handle returned, under the
  // add-on's lock. Records NR after DLSS when that is the chosen placement; otherwise notes the evaluate.
  sources::PipelineResult OnDlssEvaluate(const ngx_hooks::DlssFrame& frame, sources::DlssFrameHost& host,
                                         std::chrono::steady_clock::time_point now);
  ID3D12Resource* BeforeDlssEvaluate(const ngx_hooks::DlssFrame& frame, sources::DlssFrameHost& host,
                                     std::chrono::steady_clock::time_point now);
  void OnColorSwapRejected();
  BridgedDlssDecision DecideBeforeEvaluate(const ngx_hooks::DlssFrame& frame, nr::Size render_region, std::chrono::steady_clock::time_point now);
  BridgedDlssDecision DecideAfterEvaluate(const ngx_hooks::DlssFrame& frame, nr::Size output_region, std::chrono::steady_clock::time_point now);
  sources::PipelineResult RecordBridgedStage(BridgedDlssWork work, const ngx_hooks::DlssFrame& frame, sources::DlssFrameHost& host,
                                             std::chrono::steady_clock::time_point now);
  // Split chain: the current chain has a group at `stage` (BeginFrame's). The Direct3D 11 bridge keeps both DLSS stages' shares while both run,
  // and makes its back-buffer copy for a later group at Present.
  [[nodiscard]] bool RunsAt(Stage stage) const { return GroupAt(chain_, stage).has_value(); }
  // Split chain: the Direct3D 11 bridge's ring of DLSS's vectors for the Present path is wanted: pass 1 at Present with
  // FrameFacts::present_motion_copy, or a later group at Present while Motion vectors is not None. The add-on also drops it while NR is OFF.
  [[nodiscard]] bool PresentRingWanted() const;
  [[nodiscard]] ID3D12Resource* PrivateColor() const { return present_source_->Pipeline().PrivateColor(); }
  // The bridge cannot share this stage's image: the stage is greyed with `problem` (Setup) and Auto runs at Present from the next
  // present (Before upscaling: NR runs after DLSS). Logged once per stage.
  void NoteStageProblem(BridgedDlssWork stage, std::string problem);
  void NoteBridgedSkip(BridgedDlssWork stage, nr::SkipReason reason);
  // Whether the stage's next recording starts NR's history afresh. For the tests.
  [[nodiscard]] bool StageResetOwed(BridgedDlssWork stage) const;
  // The game's own Direct3D 11 device was removed (`reason`): within DLSS_LATCH_WINDOW of NR running inside its frame the DLSS placements latch off
  // (LatchTripped), as a Direct3D 12 game's removal does. A bridged context's own private device never latches them: its removal gets Retry now.
  void NoteGameDeviceRemoved(HRESULT reason, std::chrono::steady_clock::time_point now);
  // A main-handle evaluate reached this context (the add-on's foreign-device reason gives way to it), and the placement BeginFrame chose.
  [[nodiscard]] bool DlssSeen() const { return dlss_seen_; }
  // The observed main feature, including SR after RR; empty until an evaluate reached this context.
  [[nodiscard]] std::optional<NVSDK_NGX_Feature> ObservedDlssFeature() const { return dlss_seen_ ? std::optional{main_feature_} : std::nullopt; }
  [[nodiscard]] Placement CurrentPlacement() const { return placement_.placement; }
  // Completion tokens: ReShade's execute_command_list submits; a reset or destroyed
  // list completes at once through DropTokens. Thread-safe.
  void SubmitTokens(std::span<const uint64_t> tokens, ID3D12CommandQueue* queue, uint32_t thread_id,
                    std::chrono::steady_clock::time_point now);
  // A closed list whose CaLibra work was first recorded with `first_token` was submitted again
  // without a Reset. Thread-safe, like SubmitTokens.
  void ResubmitTokens(uint64_t first_token, ID3D12CommandQueue* queue, uint32_t thread_id,
                      std::chrono::steady_clock::time_point now);
  void DropTokens(std::span<const uint64_t> tokens);
  void StampThread(uint32_t thread_id, bool later_call = false);
  // The game destroyed a queue other than the present queue (Timeline::ForgetQueue).
  void ForgetQueue(ID3D12CommandQueue* queue) { timeline_->ForgetQueue(queue); }
  // Device or present-queue destruction: synchronous unload, the only blocking call (capped at Session's TEARDOWN_WAIT).
  // After a device removal it leaves the runtime allocated instead. Idempotent.
  void Teardown();
  void OnCoreShutdown(std::chrono::milliseconds cap, uint64_t upscaler_creates, uint64_t serial);
  [[nodiscard]] bool CoreHeld() const { return core_hold_.Held(); }
  [[nodiscard]] const CoreShutdownHold& CoreHold() const { return core_hold_; }
  void SeedCoreHold(const CoreShutdownHold& hold) { core_hold_ = hold; }
  // The texture the add-on copies the effect's CALIBRA_MASK into at the end
  // of ReShade's effects. Null, with the copy released, unless NR is running with Mask = Auto and `mask` is readable.
  ID3D12Resource* PrepareMaskCopy(const D3D12_RESOURCE_DESC* mask);
  void NoteMaskCopied() { present_source_->Pipeline().NoteMaskCopied(); }
  [[nodiscard]] sources::PersonPickFeedback PollPersonPick() {
    return present_source_->Pipeline().PollPersonPick();
  }
  [[nodiscard]] sources::PersonDepthState ObservedPersonDepth() const noexcept {
    if (rr_panel_override_) return rr_panel_state_;
    return present_source_->Pipeline().ObservedPersonDepth();
  }
  [[nodiscard]] sources::PersonBuildStatus PersonBuildStatus() const noexcept {
    return present_source_->Pipeline().PersonBuildStatus();
  }
  [[nodiscard]] sources::PersonPickFeedback LastPersonPick() const noexcept {
    return present_source_->Pipeline().LastPersonPick();
  }
  // "Retry now". Never after a removal or a teardown.
  // The device was found removed (a bridged context's is the private device): Retry now's cue.
  [[nodiscard]] bool DeviceLost() const { return device_lost_; }
  void RetryNow() {
    if (torn_down_ || device_lost_) return;  // never back into the snippet after a removal
    session_->RetryNow();
  }

  [[nodiscard]] ContextStatus Status() const;
  [[nodiscard]] std::string CreateFailure() const;
  [[nodiscard]] ID3D12CommandQueue* PresentQueue() const { return present_queue_; }
  // The one bool NoteLatchIfTripped needs on every present, evaluate and
  // teardown, without building a full Status() (string formatting included) just to read it.
  [[nodiscard]] bool LatchTripped() const { return dlss_latch_tripped_; }
  // BeginFrame readied a Present-path recording that Run has not made yet. The D3D11 bridge starts its fence
  // hand-off only then.
  [[nodiscard]] bool FrameReady() const { return frame_ready_; }
  // HUD-less (design §5): a frame BeginFrame armed and the same call did not record. Nothing stays armed for a later point
  // (begin-effects, a technique) to record into its target.
  void CancelFrame() noexcept {
    frame_ready_ = false;
    frame_target_ = {};
  }
  // HUD-less (design §3): NR's target changed between the game's frame and N; the next Present recording starts its history afresh.
  void OwePresentReset() noexcept { present_reset_owed_ = true; }
  // The Session's state (OFF once torn down after a removal), for the bridge's surfaces and its mask copy.
  [[nodiscard]] nr::SessionState NrState() const { return (session_ ? session_->State() : nr::SessionState::OFF); }
  // The recordings that applied NR so far, at every placement (each Present-path run, each DLSS evaluate's), and the latest recording's
  // motion source. NR's heartbeat counts NR frames from these, never from presents: a DLSS placement keeps its status while the game's DLSS idles.
  [[nodiscard]] uint64_t NrRecordings() const { return nr_recordings_; }
  [[nodiscard]] sources::MotionSource LatestMotionSource() const { return status_.motion_source; }
  // Test hooks for offline RR person-mask integration tests.
  void SetPersonTableOverrideForTest(const sources::PersonTable* table) noexcept {
    person_table_override_for_test_ = table;
    if (present_source_) present_source_->Pipeline().SetPersonTableOverrideForTest(table);
  }
  [[nodiscard]] sources::NrPipeline& PipelineForTest() noexcept { return present_source_->Pipeline(); }

 private:
  DeviceContext(ID3D12Device* device, nr::SnippetConfig snippet_config, std::unique_ptr<nr::Timeline> timeline,
               ContextOptions options);
  // True, with the context latched off, when the device was removed. BeginFrame and
  // OnDlssEvaluate both check, so no evaluate between a removal and the next present reaches the snippet.
  bool NoteDeviceRemoved(std::chrono::steady_clock::time_point now);
  void UpdateSession(std::chrono::steady_clock::time_point now);
  void UpdateChain();
  // The settled work layout for an output region of `output` at `stage`. Noted to the Session in every state, so a FAILED
  // session retries when it changes. Split chain: pass 1's group's stage at Setup's Resolution, a later group's at its stage's own.
  sources::WorkLayout SettleLayout(nr::Size output, Stage stage, std::chrono::steady_clock::time_point now);
  void NotePlacementChange();
  // The per-evaluate settings both DLSS placements run with, for stage group `group`'s recording.
  [[nodiscard]] sources::AfterDlssConfig DlssConfig(const sources::WorkLayout& layout, uint32_t group) const;
  // OnDlssEvaluate's opening, shared with DecideAfterEvaluate: the removal check (false, with the status reset, after a removal), the core hold's
  // resume, DLSS seen, the cadence and the present-starvation catch-up.
  bool NoteMainEvaluate(const ngx_hooks::DlssFrame& frame, std::chrono::steady_clock::time_point now);
  void NoteDlssFeature(uint64_t serial);
  sources::PipelineResult RecordAfterDlss(const ngx_hooks::DlssFrame& frame, sources::DlssFrameHost& host, const sources::WorkLayout& layout,
                                          std::chrono::steady_clock::time_point now, uint32_t group, std::optional<bool> before_reset);
  sources::PipelineResult RecordBeforeUpscaling(const ngx_hooks::DlssFrame& frame, sources::DlssFrameHost& host, const sources::WorkLayout& layout,
                                                std::chrono::steady_clock::time_point now);
  // PreUpscale is on and the main handle is DLSS-SR, or Ray Reconstruction on this native Direct3D 12 device (PreSrFeatureAllowed; the Direct3D 11 bridge
  // keeps DLSS-SR only).
  [[nodiscard]] bool BeforeUpscaling() const;
  // A stage group's recording: its StageState, and for pass 1's group the status and NR's heartbeat.
  void NoteResult(Stage stage, uint32_t group, const sources::PipelineResult& result);
  void ApplyLookConfig(std::chrono::steady_clock::time_point now, uint32_t group);
  [[nodiscard]] const sources::PersonTable* ActivePersonTable() const noexcept;
  void SetRrObserving(bool observing);
  void SyncRrNonObserving(bool is_wuwa_rr, ID3D12GraphicsCommandList* native_list);
  void LogRrPersistentFailure(const RrProofResult& proof, bool depth_invalid, bool clone_failed,
                              ID3D12Resource* rr_depth, nr::Rect depth_region, nr::Size render_size);
  std::array<std::optional<std::chrono::steady_clock::time_point>, STAGE_COUNT> last_look_recordings_;  // by stage group

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  std::unique_ptr<nr::Host> host_;
  std::unique_ptr<nr::Timeline> timeline_;
  std::unique_ptr<nr::Session> session_;
  std::unique_ptr<sources::PresentSource> present_source_;
  std::unique_ptr<sources::AfterDlssSource> after_dlss_;  // shares present_source_'s NrPipeline
  std::unique_ptr<sources::PreSrSource> pre_sr_;          // after after_dlss_; shares present_source_'s NrPipeline
  // Split chain: what each stage (Stage order) keeps of its own: its settled work size, and its latest recording's result (Status's groups).
  using StageState = StageEntry<>;
  StageBook<> stages_;
  sources::WorkLayout present_layout_;
  nr::Size work_size_;  // pass 1's group's, as SettleLayout last settled it
  nr::Size canvas_size_;
  NVSDK_NGX_Feature main_feature_ = NVSDK_NGX_Feature_Reserved_Unknown;
  uint64_t dlss_feature_serial_ = 0u;
  FrameTrigger trigger_;
  ngx_hooks::FrameGenDetector frame_generation_;
  ngx_hooks::ResetMerger reset_merger_;
  ngx_hooks::MotionJitterTracker present_jitter_;
  ID3D12CommandQueue* present_queue_ = nullptr;
  FrameSettings settings_;
  FrameFacts facts_;
  PlacementChoice placement_;
  // Split chain: UpdateChain's; groups[0] is pass 1's, at `placement_`. `slices_` are the Session's, per group: the last runs to the end of
  // the passes, so a one-group chain is exactly the single chain of before (every pass, every surplus idle feature too).
  ChainPlan chain_;
  std::array<nr::StageSlice, STAGE_COUNT> slices_ = {};
  std::string present_cannot_;
  uint64_t dlss_stage_token_ = 0u;
  uint64_t last_dlss_token_ = 0u;
  // A queue other than the current presents' that the game's DLSS-stage NR went to; while set, a later group never runs at Present.
  ID3D12CommandQueue* other_dlss_queue_ = nullptr;
  bool present_reset_owed_ = false;   // a later Present group skipped a frame: its next recording restarts its history
  std::optional<bool> before_reset_;
  std::string blocked_reason_;
  std::string dlss_unavailable_reason_;
  std::string output_message_;  // device removal, unsupported format or colour space
  sources::PresentTarget frame_target_;
  nr::Controls controls_;
  std::optional<color::Encoding> encoding_;
  std::optional<ngx_hooks::CreateSnapshot> main_snapshot_;
  std::optional<std::chrono::steady_clock::time_point> last_present_;
  std::optional<std::chrono::steady_clock::time_point> last_main_evaluate_;
  std::optional<std::chrono::steady_clock::time_point> last_dlss_diagnostic_;
  uint64_t main_evaluates_ = 0u;
  std::optional<std::chrono::steady_clock::time_point> last_game_list_recording_;
  nr::Size frame_size_;
  float diffuse_white_nits_ = 0.f;
  TriggerPoint trigger_used_ = TriggerPoint::NONE;
  TriggerPoint logged_trigger_ = TriggerPoint::NONE;
  std::optional<Placement> logged_placement_;  // nullopt logs the first placement, NONE included
  nr::SessionState logged_state_ = nr::SessionState::OFF;
  uint32_t trace_frames_ = 0u;
  RecordingStatus status_;  // pass 1's group's latest recording; each group's own is in stages_
  uint64_t nr_recordings_ = 0u;  // recordings that applied NR, for NrRecordings
  bool last_motion_vectors_missing_ = false;
  bool frame_ready_ = false;
  // 1.2.4: a Present-path Run since the last BeginFrame. NR can run before the present itself, when an add-on renders ReShade's effects mid-frame
  // (S.T.A.L.K.E.R. Anomaly's, before the HUD): BeginFrame then keeps that frame's result for the card instead of clearing it.
  bool ran_since_present_ = false;
  std::atomic<bool> device_lost_{false};  // also read by StampThread on game threads
  std::atomic<uint64_t> later_call_stamps_{0u};  // tokens StampThread stamped for a later ExecuteCommandLists call
  std::atomic<uint64_t> dropped_tokens_{0u};     // tokens DropTokens completed: recorded on a list, never seen submitted
  bool torn_down_ = false;
  bool dlss_seen_ = false;
  DlssOffLatch dlss_off_;
  bool dlss_off_logged_ = false;
  bool dlss_idle_ = false;
  bool dlss_paused_ = false;  // no evaluate for DLSS_IDLE_MINIMUM, at any placement (Status's DLSS_PAUSED)
  bool dlss_latch_tripped_ = false;
  bool logged_after_dlss_ = false;  // "NR trigger: after DLSS" was logged in this activation
  std::optional<std::chrono::steady_clock::time_point> descriptors_busy_since_;
  bool warned_descriptors_busy_ = false;
  uint64_t settings_generation_ = 0u;  // the last FrameSettings::settings_generation seen
  bool bridged_ = false;               // ContextOptions::bridged
  CoreShutdownHold core_hold_;         // the game shut NGX down on this device; NR waits for its DLSS (OnCoreShutdown)
  bool dlss_stages_ = false;           // ContextOptions::dlss_stages
  std::string after_dlss_problem_;     // NoteStageProblem's; empty while the stage can run
  std::string before_upscaling_problem_;
  // The layout the latest Decide*Evaluate settled, for RecordBridgedStage. Split chain: per DLSS stage ([0] Before upscaling, [1] After
  // DLSS), as both hand-offs run in one evaluate.
  std::array<sources::WorkLayout, 2> bridged_layouts_;
  // NoteGameDeviceRemoved's text, kept apart from output_message_ (which every BeginFrame rebuilds), so the card and the latch
  // marker keep it. Status prefers it as the output problem.
  std::string game_device_removed_;
  static constexpr uint32_t RR_FAIL_THRESHOLD = 30u;
  const sources::PersonTable* person_table_override_for_test_ = nullptr;
  bool rr_observing_ = false;
  bool rr_panel_override_ = false;
  sources::PersonDepthState rr_panel_state_ = sources::PersonDepthState::UNKNOWN;
  uint32_t rr_consecutive_failures_ = 0u;
  bool rr_first_success_logged_ = false;
  std::array<bool, static_cast<size_t>(RrRejectReason::COUNT)> rr_reject_logged_{};
  bool rr_depth_invalid_logged_ = false;
  bool rr_clone_failed_logged_ = false;
};

}  // namespace calibra::addon
