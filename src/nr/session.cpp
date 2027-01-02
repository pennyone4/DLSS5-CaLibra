#include "nr/session.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <utility>

#include "memory_units.hpp"
#include "nr/log.hpp"

namespace calibra::nr {
namespace {
constexpr uint32_t MAX_CONSECUTIVE_FAILURES = 3u;
constexpr double SHRINK_FRACTION = 0.6;
constexpr auto SHRINK_HOLD = std::chrono::seconds(2);
constexpr auto SAMPLE_PERIOD = std::chrono::seconds(1);
constexpr auto TEARDOWN_WAIT = std::chrono::milliseconds(2000);
// The automatic retries after a failure; then none until a change or Retry now.
constexpr std::array<std::chrono::milliseconds, 6> RETRY_DELAYS = {
    std::chrono::seconds(1),
    std::chrono::seconds(2),
    std::chrono::seconds(4),
    std::chrono::seconds(8),
    std::chrono::seconds(16),
    std::chrono::seconds(30),
};
// ACTIVE this long counts as a recovery: the next failure starts the backoff over.
constexpr auto RETRY_RECOVERED = std::chrono::seconds(30);

bool Fits(Size frame, Size capacity) {
  return frame.width <= capacity.width && frame.height <= capacity.height;
}

std::string Gigabytes(uint64_t bytes) {
  return std::format("{:.1f} GB", static_cast<double>(bytes) / BYTES_PER_GIB);
}

SkipReason ReasonFor(SessionState state) {
  switch (state) {
    case SessionState::OFF:      return SkipReason::SESSION_OFF;
    case SessionState::LOADING:  return SkipReason::SESSION_LOADING;
    case SessionState::GRACE:    return SkipReason::SESSION_GRACE;
    case SessionState::DRAINING: return SkipReason::SESSION_DRAINING;
    case SessionState::FAILED:   return SkipReason::SESSION_FAILED;
    case SessionState::ACTIVE:   return SkipReason::NONE;
  }
  return SkipReason::NONE;
}

}  // namespace

Session::Session(Host& host, Timeline& timeline, SessionConfig config)
    : host_(host), timeline_(timeline), config_(config), budget_(config.budget) {}

Session::~Session() {
  if (runtime_loaded_ || LiveFeatureCount() > 0u || !retired_.empty()) {
    Log(LogLevel::ERR, "Session destroyed before OnDeviceDestroyed(); tearing down synchronously");
    OnDeviceDestroyed();
  }
}

void Session::SetEnabled(bool enabled) {
  if (device_lost_) return;         // permanently inert: never load the runtime again
  if (enabled == enabled_) return;  // a repeat must not cancel a suspension or skip the resume hold
  enabled_ = enabled;
  if (enabled) {
    if (state_ == SessionState::OFF) {
      BeginLoading();
    } else if ((state_ == SessionState::GRACE || state_ == SessionState::DRAINING) && runtime_loaded_
               && !draining_from_failure_) {
      // A FAILED session's own DRAINING (below) never gets this shortcut: its
      // features are the ones that failed and must never be resumed silently.
      teardown_pending_ = false;
      suspended_ = false;
      message_.clear();
      ResetAllStages();
      budget_.ResetYield();
      state_ = SessionState::ACTIVE;
    }
    return;
  }
  if (suspended_) {
    suspended_ = false;
    message_.clear();
  }
  switch (state_) {
    case SessionState::LOADING: state_ = SessionState::OFF; break;
    case SessionState::ACTIVE:
      // No grace (an owner hand-over) drains at once, never through a GRACE that ends in the same frame.
      if (config_.grace.count() == 0) {
        BeginTeardown(SessionState::DRAINING);
      } else {
        EnterGrace();
      }
      break;
    case SessionState::FAILED:
      draining_from_failure_ = teardown_pending_;
      state_ = (teardown_pending_ ? SessionState::DRAINING : SessionState::OFF);
      break;
    default: break;
  }
}

void Session::SetPassCount(uint32_t passes) {
  passes = std::clamp(passes, 1u, MAX_PASSES);
  if (passes == pass_count_) return;
  pass_count_ = passes;
  passes_limit_ = MAX_PASSES;
  // No reset: a pass that keeps running keeps its input and its history. A pass that starts running
  // (a new feature, or a kept idle one) restarts alone, through Evaluate's index >= evaluated_end.
  if (state_ == SessionState::FAILED && enabled_ && !teardown_pending_ && load_problem_ == RuntimeLoadProblem::NONE) {
    BeginLoading();
  }
}

void Session::SetCreateOptions(const std::array<uint32_t, MAX_PASSES>& presets, uint32_t performance) {
  const bool network_changed = (presets_ != presets);
  presets_ = presets;
  performance_ = performance;
  if (!network_changed) return;
  budget_.ResetCalibration();  // another network must not inherit a cheaper calibration from the previous configuration
  // All passes and Keep faces share the runtime pool; the existing retired-feature wait prevents old and new networks from overlapping.
  RetireAllFeatures();
  for (StageState& stage : stages_) {
    stage.small_since.reset();
    stage.adapt_failed = false;
  }
  ResetAllStages();
  budget_.ResetYield();
}

void Session::SetChain(std::span<const StageSlice> groups) {
  std::array<StageSlice, SESSION_STAGES> chosen = {};
  uint32_t chosen_count = 0u;
  for (const StageSlice& group : groups) {
    if (chosen_count == SESSION_STAGES) break;
    if (group.stage >= SESSION_STAGES || group.first >= MAX_PASSES) continue;
    chosen[chosen_count] = {.stage = group.stage, .first = group.first, .count = std::min(group.count, MAX_PASSES - group.first)};
    ++chosen_count;
  }
  if (chosen_count == 0u) return;
  const auto uses_stage = [](std::span<const StageSlice> chain, uint8_t stage) {
    return std::ranges::any_of(chain, [stage](const StageSlice& group) { return group.stage == stage; });
  };
  const uint8_t old_first_stage = FirstStage();
  const uint8_t new_first_stage = chosen[0].stage;
  if (new_first_stage != old_first_stage && !uses_stage(std::span(chosen).first(chosen_count), old_first_stage)
      && !uses_stage(std::span(groups_).first(group_count_), new_first_stage)) {
    // Pass 1's group moved to a stage the chain did not use (a placement switch): its state moves with it, its sizes, its history marks, Keep faces'
    // twin and its pause, as the single chain's always did across a switch.
    std::swap(stages_[old_first_stage], stages_[new_first_stage]);
  }
  groups_ = chosen;
  group_count_ = chosen_count;
  for (uint8_t stage = 0u; stage < SESSION_STAGES; ++stage) {
    if (!uses_stage(std::span(groups_).first(group_count_), stage)) {
      RetireAdapt(stages_[stage]);
      stages_[stage].adapt_failed = false;
      RetireFaceFeature(&stages_[stage]);
      stages_[stage].style_c_fresh_last = StyleCFreshMode::UNSET;
      stages_[stage].style_c_switch_dirty = false;
      stages_[stage].style_c_dirty_passes = 0u;
    }
  }
  for (const StageSlice& group : std::span(groups_).first(group_count_)) {
    for (uint32_t index = group.first; index < group.first + group.count; ++index) {
      if (pass_stages_[index] != group.stage) {
        // A pass at another stage starts its history afresh there; its feature stays while it fits that stage's size.
        pass_stages_[index] = group.stage;
        stage_reset_owed_[index] = true;
      }
    }
  }
}

bool Session::SliceRuns(const StageSlice& slice) const {
  uint32_t end = std::min(pass_count_, passes_limit_);
  if (pass_view_limit_ != 0u) {
    end = std::min(end, pass_view_limit_);
  }
  return slice.count > 0u && slice.first < end;
}

void Session::NoteFacesWanted(bool wanted) {
  if (wanted) return;
  for (StageState& stage : stages_) {
    stage.faces_pause = FacesPause::NONE;
    stage.faces_requested = false;
  }
}

void Session::NoteFacesWanted(uint8_t stage, bool wanted) {
  if (wanted || stage >= SESSION_STAGES) return;
  stages_[stage].faces_pause = FacesPause::NONE;
  stages_[stage].faces_requested = false;
}

bool Session::FacesPaused() const {
  return FacesPaused(FirstStage());
}

bool Session::FacesPaused(uint8_t stage) const {
  return stage < SESSION_STAGES && stages_[stage].faces_pause != FacesPause::NONE;
}

void Session::RetryNow() {
  retry_attempts_ = 0u;
  retry_requested_ = (state_ == SessionState::FAILED && enabled_ && !device_lost_ && load_problem_ == RuntimeLoadProblem::NONE);
}

void Session::BeginLoading() {
  suspended_ = false;
  message_.clear();
  load_problem_ = RuntimeLoadProblem::NONE;
  load_os_error_ = 0u;
  passes_limit_ = MAX_PASSES;
  for (StageState& stage : stages_) {
    stage.adapt_failed = false;
    stage.faces_pause = FacesPause::NONE;  // a load from OFF fits (and creates) the twin afresh
  }
  retry_requested_ = false;
  state_ = SessionState::LOADING;
}

void Session::Load() {
  const NVSDK_NGX_Result result = host_.LoadRuntime();
  if (NVSDK_NGX_FAILED(result)) {
    load_problem_ = host_.LastLoadProblem();
    load_os_error_ = host_.LastLoadOsError();
    state_ = SessionState::FAILED;
    if (load_problem_ != RuntimeLoadProblem::NONE) {
      message_ = std::format("NR runtime load blocked (problem {}, os {}): {:#010x}",
                             static_cast<uint32_t>(load_problem_), load_os_error_, static_cast<uint32_t>(result));
      Log(LogLevel::ERR, message_);
      failed_at_.reset();
      return;
    }
    message_ = std::format("NR runtime failed to load: {:#010x}", static_cast<uint32_t>(result));
    Log(LogLevel::ERR, message_);
    failed_at_ = host_.Now();
    return;
  }
  load_problem_ = RuntimeLoadProblem::NONE;
  load_os_error_ = 0u;
  runtime_loaded_ = true;
  create_failed_ = false;  // A load that works ends the creation failure
  consecutive_failures_ = 0u;
  draining_from_failure_ = false;  // a successful reload closes out any failure drain
  ResetAllStages();
  last_sample_.reset();
  budget_.ResetYield();
  state_ = SessionState::ACTIVE;
  Log(LogLevel::INFO, "NR runtime loaded");
}

void Session::EnterGrace() {
  state_ = SessionState::GRACE;
  grace_elapsed_ = std::chrono::steady_clock::duration::zero();
}

void Session::BeginTeardown(SessionState next) {
  state_ = next;
  teardown_pending_ = runtime_loaded_ || LiveFeatureCount() > 0u || !retired_.empty();
  teardown_mark_ = last_use_mark_;
  if (!teardown_pending_ && next == SessionState::DRAINING) {
    state_ = SessionState::OFF;
  }
}

void Session::FinishTeardown() {
  ReleaseAllFeaturesAndUnload();
  runtime_bytes_.reset();
  teardown_pending_ = false;
  if (state_ == SessionState::DRAINING) {
    // A failed teardown that is still wanted retries with a fresh Load; the
    // features that failed are already gone, so this is never a silent resume.
    if (draining_from_failure_ && enabled_) {
      BeginLoading();
    } else {
      state_ = SessionState::OFF;
    }
  }
  draining_from_failure_ = false;
}

void Session::ReleaseAllFeaturesAndUnload() {
  RetireAllFeatures();
  for (StageState& stage : stages_) {
    stage.style_c_fresh_last = StyleCFreshMode::UNSET;
    stage.style_c_switch_dirty = false;
    stage.style_c_dirty_passes = 0u;
  }
  for (auto& retired : retired_) {
    retired.feature->Release();
  }
  retired_.clear();
  if (runtime_loaded_) {
    host_.UnloadRuntime();
    runtime_loaded_ = false;
    // Logged by every path that unloads the runtime (a drain, a device's destruction, a release before the game's NGX shutdown),
    // once per unload, so ReShade.log pairs each "NR runtime loaded" with it. A dropped runtime (device lost, abandoned) stays mapped: never logged so.
    Log(LogLevel::INFO, "NR runtime unloaded; NR memory released");
  }
}

void Session::EnterFailed(std::string message) {
  Log(LogLevel::ERR, message);
  message_ = std::move(message);
  failed_at_ = host_.Now();
  BeginTeardown(SessionState::FAILED);
}

void Session::Tick() {
  timeline_.Poll();
  const auto now = host_.Now();
  const std::chrono::steady_clock::duration elapsed = (last_tick_ ? now - *last_tick_ : std::chrono::steady_clock::duration::zero());
  last_tick_ = now;
  ReleaseDueRetired();
  switch (state_) {
    case SessionState::LOADING:
      Load();
      break;
    case SessionState::GRACE:
      grace_elapsed_ += elapsed;
      if (grace_elapsed_ >= config_.grace) {
        BeginTeardown(SessionState::DRAINING);
      }
      break;
    case SessionState::ACTIVE:
      SampleBudget(now);
      if (!active_since_) {
        active_since_ = now;
      } else if (now - *active_since_ >= RETRY_RECOVERED) {
        retry_attempts_ = 0u;  // recovered: a later failure starts the backoff over
      }
      break;
    case SessionState::FAILED: {
      // Permanent file problems never auto-retry; only a manual re-enable or restart tries again.
      if (load_problem_ != RuntimeLoadProblem::NONE) break;
      // Retry now, or the next automatic retry, once the failed teardown has finished. Always through
      // BeginLoading, so a retry starts exactly like a fresh enable.
      const bool automatic_due = (config_.auto_retry && failed_at_.has_value() && retry_attempts_ < RETRY_DELAYS.size()
                                  && now - *failed_at_ >= RETRY_DELAYS[retry_attempts_]);
      if (enabled_ && !teardown_pending_ && (retry_requested_ || automatic_due)) {
        if (retry_requested_) {
          Log(LogLevel::INFO, "retrying NR (Retry now)");
        } else {
          ++retry_attempts_;
          Logf(LogLevel::INFO, "retrying NR (automatic retry {} of {})", retry_attempts_, RETRY_DELAYS.size());
        }
        BeginLoading();
      }
      break;
    }
    case SessionState::OFF:
      if (enabled_ && suspended_ && config_.auto_resume) {
        TryResume(now);
      }
      break;
    default:
      break;
  }
  if (state_ != SessionState::ACTIVE) {
    active_since_.reset();
  }
  if (teardown_pending_ && timeline_.IsComplete(teardown_mark_)) {
    FinishTeardown();
  }
}

void Session::SampleBudget(std::chrono::steady_clock::time_point now) {
  if (last_sample_ && now - *last_sample_ < SAMPLE_PERIOD) return;
  last_sample_ = now;
  runtime_bytes_ = host_.QueryRuntimeBytes();
  const uint32_t live = LiveFeatureCount();
  // The last stage's twin yields first, then the earlier stages' twins, before any pass.
  StageState* yielding_adapt = nullptr;
  StageState* yielding_faces = nullptr;
  uint32_t faces_live = 0u;
  for (StageState& stage : stages_) {
    if (stage.adapt_feature) {
      yielding_adapt = &stage;
      ++faces_live;
    }
    if (stage.face_feature) {
      yielding_faces = &stage;
      ++faces_live;
    }
  }
  const MemoryInfo memory = host_.QueryMemory();
  const YieldAction action = budget_.Sample(memory, live + faces_live);
  if (action != YieldAction::NONE && yielding_adapt) {
    FailAdapt(*yielding_adapt);
    RetireAllFeatures();
    ResetAllStages();
    budget_.ResetYield();
    return;
  }
  if (action != YieldAction::NONE && yielding_faces != nullptr) {
    // Keep faces yields first, before any pass drops or NR suspends. Pooled memory only returns when the last feature is released, so this too is a full
    // rebuild: the same passes, without the twin.
    yielding_faces->faces_pause = FacesPause::BUDGET;
    RetireAllFeatures();
    ResetAllStages();
    budget_.ResetYield();
    Log(LogLevel::WARN, "Budget: Keep faces paused, the game needs VRAM");
    return;
  }
  switch (action) {
    case YieldAction::DROP_PASS: {
      uint32_t last_live = 0u;
      for (uint32_t index = std::min(passes_limit_, MAX_PASSES); index > 0u; --index) {
        if (features_[index - 1u]) {
          last_live = index - 1u;
          break;
        }
      }
      passes_limit_ = last_live;
      RetireAllFeatures();
      ResetAllStages();
      // Any headroom already held toward restoring a previous drop no longer
      // applies: the target it was measured against just changed.
      budget_.ResetYield();
      message_ = std::format("Budget: dropped to {} pass(es), the game needs VRAM", passes_limit_);
      Log(LogLevel::WARN, message_);
      break;
    }
    case YieldAction::SUSPEND:
      suspended_ = true;
      message_ = "Suspended: game needs VRAM";
      Log(LogLevel::WARN, message_);
      budget_.ResetYield();
      BeginTeardown(SessionState::DRAINING);
      break;
    case YieldAction::NONE:
      if (passes_limit_ < pass_count_) {
        const uint64_t need = budget_.FeatureBytes(stages_[pass_stages_[passes_limit_]].resume_size);
        if (budget_.ResumeReady(memory, need, now)) {
          ++passes_limit_;
          budget_.ResetYield();  // a further increment needs its own fresh 10 s
          Logf(LogLevel::INFO, "VRAM headroom restored; raising to {} of {} pass(es)", passes_limit_, pass_count_);
        }
        break;
      }
      // Keep faces comes back last, after every dropped pass, with the same hold for the cost of its one feature and its surfaces (a
      // twin that did not fit waits for it too, so it never cycles at the budget's edge). Split chain: the first stage's twin first, the yield's reverse.
      for (const StageSlice& group : std::span(groups_).first(group_count_)) {
        StageState& stage = stages_[group.stage];
        if (stage.faces_pause != FacesPause::BUDGET && stage.faces_pause != FacesPause::UNFIT) continue;
        const uint64_t need = budget_.FeatureBytes(stage.resume_size) + stage.faces_surface_bytes + (first_use_paid_ ? 0u : budget_.FirstUseBytes());
        if (budget_.ResumeReady(memory, need, now)) {
          stage.faces_pause = FacesPause::NONE;
          budget_.ResetYield();
          Log(LogLevel::INFO, "VRAM headroom restored; Keep faces resumes");
        }
        break;
      }
      break;
  }
}

void Session::TryResume(std::chrono::steady_clock::time_point now) {
  if (last_sample_ && now - *last_sample_ < SAMPLE_PERIOD) return;
  last_sample_ = now;
  // Split chain: every group's passes at its stage's size, and the surfaces. Each stage notes the caller's whole surfaces (every stage
  // set), so they count once, as the largest any group noted.
  uint64_t need = 0u;
  uint64_t surfaces = 0u;
  for (const StageSlice& group : std::span(groups_).first(group_count_)) {
    const uint32_t end = std::min(group.first + group.count, pass_count_);
    if (end <= group.first) continue;
    const StageState& stage = stages_[group.stage];
    need += static_cast<uint64_t>(end - group.first) * budget_.FeatureBytes(stage.resume_size);
    surfaces = std::max(surfaces, stage.surface_bytes);
  }
  need += surfaces;
  if (!budget_.ResumeReady(host_.QueryMemory(), need, now)) return;
  BeginLoading();
  Log(LogLevel::INFO, "VRAM headroom restored; resuming NR");
}

void Session::RetireFeature(size_t index) {
  if (!features_[index]) return;
  const uint16_t clear_bit = static_cast<uint16_t>(~(1u << index));
  for (StageState& stage : stages_) {
    stage.style_c_dirty_passes &= clear_bit;
    stage.last_layer_size[index].reset();
  }
  retired_.push_back({last_use_mark_, std::move(features_[index])});
}

void Session::RetireAdapt(StageState& stage) {
  if (stage.adapt_feature) retired_.push_back({last_use_mark_, std::move(stage.adapt_feature)});
}

void Session::FailAdapt(StageState& stage) {
  RetireAdapt(stage);
  if (!stage.adapt_failed) Log(LogLevel::WARN, "Style C adapt: extra run unavailable, using fresh every frame");
  stage.adapt_failed = true;
}

void Session::RetireFaceFeature(StageState* stage) {
  if (!stage->face_feature) return;
  retired_.push_back({last_use_mark_, std::move(stage->face_feature)});
  stage->faces_evaluated = false;
}

void Session::RetireAllFeatures() {
  for (StageState& stage : stages_) {
    RetireAdapt(stage);
    RetireFaceFeature(&stage);
  }
  for (size_t index = features_.size(); index > 0u; --index) {
    RetireFeature(index - 1u);
  }
}

void Session::ReleaseDueRetired() {
  std::erase_if(retired_, [this](Retired& retired) {
    if (!timeline_.IsComplete(retired.mark)) return false;
    retired.feature->Release();
    return true;
  });
}

void Session::ResetAllStages() {
  for (StageState& stage : stages_) {
    stage.reset_pending = true;
    stage.style_c_switch_dirty = false;
    stage.style_c_dirty_passes = 0u;
    stage.last_layer_size.fill(std::nullopt);
  }
}

uint32_t Session::LiveFeatureCount() const {
  return static_cast<uint32_t>(std::ranges::count_if(features_, [](const auto& feature) { return feature != nullptr; }));
}

uint64_t Session::LiveFeatureBytes(const StageSlice& slice) const {
  const StageState& stage = stages_[slice.stage];
  uint64_t bytes = stage.adapt_feature ? budget_.FeatureBytes(stage.adapt_feature->Capacity()) : 0u;
  bytes += (stage.face_feature ? budget_.FeatureBytes(stage.face_feature->Capacity()) : 0u);
  for (uint32_t index = slice.first; index < slice.first + slice.count; ++index) {
    if (features_[index]) {
      bytes += budget_.FeatureBytes(features_[index]->Capacity());
    }
  }
  return bytes;
}

bool Session::EnsureFeatures(ID3D12GraphicsCommandList* list, const PassChain& chain, const StageSlice& slice, bool faces_wanted, bool faces_ready,
                             SkipReason* reason) {
  const auto now = host_.Now();
  StageState& stage = stages_[slice.stage];
  const uint32_t desired = std::min(pass_count_, passes_limit_);
  const uint32_t slice_end = slice.first + slice.count;
  const uint32_t wanted_end = std::max(slice.first, std::min(slice_end, desired));
  const auto live_between = [this](uint32_t begin, uint32_t end) {
    uint32_t live = 0u;
    for (uint32_t index = begin; index < end; ++index) {
      if (features_[index]) {
        ++live;
      }
    }
    return live;
  };
  bool rebuild = false;
  const FeatureInterface* first_live = nullptr;
  for (uint32_t index = slice.first; index < slice_end; ++index) {
    if (!features_[index]) continue;
    if (first_live == nullptr) {
      first_live = features_[index].get();
    }
    if (!Fits(chain.size, features_[index]->Capacity())) {
      rebuild = true;
    }
  }
  if (stage.adapt_feature && stage.adapt_feature->Capacity() != chain.size) rebuild = true;
  if (stage.face_feature && (!Fits(chain.size, stage.face_feature->Capacity()) || (faces_wanted && stage.face_preset != presets_[slice.first]))) {
    rebuild = true;
  }
  if (!rebuild && first_live != nullptr) {
    const Size capacity = first_live->Capacity();
    if (static_cast<double>(chain.size.Pixels()) <= SHRINK_FRACTION * static_cast<double>(capacity.Pixels())) {
      if (!stage.small_since) {
        stage.small_since = now;
      }
      rebuild = now - *stage.small_since >= SHRINK_HOLD;
    } else {
      stage.small_since.reset();
    }
  }
  if (rebuild) {
    RetireAllFeatures();
    for (StageState& each : stages_) {
      each.small_since.reset();
    }
    ResetAllStages();
  }
  if (!faces_wanted) {
    if (stage.face_feature) {
      // Keep faces turned off: the twin goes alone, at its last use. Under the pool rule this frees nothing while pass 1 lives, so the passes keep running
      // undisturbed instead of waiting for it.
      RetireFaceFeature(&stage);
      Log(LogLevel::INFO, "Keep faces: its extra NR run stopped");
    }
    // Off also ends a pause and a failure: turned on again, the twin is fitted (and created) afresh.
    stage.faces_pause = FacesPause::NONE;
  }
  // Only a rebuild (every feature retired at once) waits for the pool to empty; the twin retired alone leaves the passes live.
  if (LiveFeatureCount() == 0u && !retired_.empty()) {
    *reason = SkipReason::RESIZING;
    return false;
  }
  // Without its surfaces this frame the twin is only skipped, never retired.
  const bool want_face = (faces_wanted && faces_ready && stage.faces_pause == FacesPause::NONE);
  const bool need_face = (want_face && !stage.face_feature);
  const uint32_t wanted = wanted_end - slice.first;
  const uint32_t live_before = live_between(slice.first, wanted_end);
  if (live_before >= wanted && !need_face) return true;

  // An earlier group whose stage has not run yet (DLSS paused in a menu while a Present group runs) keeps the memory its passes need, at its
  // stage's last known size.
  uint64_t reserve_bytes = 0u;
  for (const StageSlice& group : std::span(groups_).first(group_count_)) {
    if (group.first >= slice.first) break;
    const uint64_t group_pass_bytes = budget_.FeatureBytes(stages_[group.stage].resume_size);
    for (uint32_t index = group.first; index < std::min(group.first + group.count, desired); ++index) {
      if (!features_[index]) {
        reserve_bytes += group_pass_bytes;
      }
    }
  }
  // The twin is fitted beside the passes, and yields first: it is made only when every wanted pass fits beside it.
  const FitResult fit = budget_.Fit(chain.size, wanted + (want_face ? 1u : 0u), chain.surface_bytes, host_.QueryMemory(),
                                    LiveFeatureBytes(slice) + chain.held_intermediate_bytes, !first_use_paid_, reserve_bytes);
  const bool face_fits = (want_face && fit.passes > wanted);
  const uint32_t target = std::max(std::min(fit.passes, wanted), live_before);
  if (target == 0u) {
    message_ = std::format("NR skipped: needs {}, {} free", Gigabytes(fit.need_bytes), Gigabytes(fit.available_bytes));
    *reason = SkipReason::BUDGET;
    return false;
  }
  const auto create = [&](std::unique_ptr<FeatureInterface>* created, uint32_t preset) -> NVSDK_NGX_Result {
    auto feature = host_.NewFeature();
    const auto before = host_.QueryRuntimeBytes();
    last_use_mark_ = timeline_.MarkNow();  // Create is recorded on this frame's list, win or lose
    const NVSDK_NGX_Result result = feature->Create(list, {.capacity = chain.size, .preset = preset, .performance = performance_});
    if (NVSDK_NGX_FAILED(result)) return result;
    first_use_paid_ = true;
    const auto after = host_.QueryRuntimeBytes();
    if (std::ranges::all_of(presets_, [](uint32_t requested) { return requested == 1u; })
        && before && after && *after > *before + budget_.StatsOvercountBytes()) {
      budget_.Calibrate(chain.size,
                        *after - *before - budget_.StatsOvercountBytes() + 8u * chain.size.Pixels());
    }
    *created = std::move(feature);
    return result;
  };
  uint32_t live = live_before;
  for (uint32_t index = slice.first; index < wanted_end && live < target; ++index) {
    if (features_[index]) continue;
    if (const NVSDK_NGX_Result result = create(&features_[index], presets_[index]); NVSDK_NGX_FAILED(result)) {
      create_failed_ = true;
      create_result_ = static_cast<uint32_t>(result);
      EnterFailed(std::format("NR feature creation failed: {:#010x}", static_cast<uint32_t>(result)));
      *reason = SkipReason::CREATE_FAILED;
      return false;
    }
    ++live;
  }
  if (live_before == 0u) {
    stage.reset_pending = true;
  }
  if (need_face && face_fits) {
    // A twin that cannot be created never turns NR off; the passes run on without it until Keep faces is toggled or NR reloads.
    if (const NVSDK_NGX_Result result = create(&stage.face_feature, presets_[slice.first]); NVSDK_NGX_FAILED(result)) {
      stage.faces_pause = FacesPause::FAILED_CREATE;
      Logf(LogLevel::ERR, "Keep faces stopped: its extra NR run could not start ({:#010x}); NR runs on without it", static_cast<uint32_t>(result));
    } else {
      stage.face_preset = presets_[slice.first];
      Logf(LogLevel::INFO, "Keep faces: its extra NR run started (pass {} runs twice)", slice.first + 1u);
    }
  } else if (need_face) {
    stage.faces_pause = FacesPause::UNFIT;  // back after the resume hold (SampleBudget), not at the next frame that fits
    budget_.ResetYield();                   // a fresh hold, never one an earlier pause had been accumulating
    Log(LogLevel::WARN, "Keep faces paused: no video memory for its extra NR run beside the passes");
  }
  // Split chain: the count names every live pass, whichever stage made it; the slice says whether the budget cut it.
  const uint32_t slice_requested = std::max(slice.first, std::min(slice_end, pass_count_)) - slice.first;
  const uint32_t running = live_between(0u, pass_count_);
  message_ = (target < slice_requested ? std::format("Budget: running {} of {} passes", running, pass_count_) : std::string());
  return true;
}

void Session::NoteFrameSize(Size size) {
  NoteFrameSize(FirstStage(), size);
}

void Session::NoteFrameSize(uint8_t stage_index, Size size) {
  if (stage_index >= SESSION_STAGES) return;
  StageState& stage = stages_[stage_index];
  if (!size.Empty()) {
    stage.resume_size = size;
  }
  if (state_ == SessionState::FAILED && enabled_ && !teardown_pending_ && !runtime_loaded_ && !size.Empty()
      && load_problem_ == RuntimeLoadProblem::NONE) {
    // Retry only on a real change from a known size: an empty last_size means
    // no size has been recorded yet, not that the size just "changed".
    if (stage.last_size.Empty()) {
      stage.last_size = size;
    } else if (size != stage.last_size) {
      stage.last_size = size;
      BeginLoading();
    }
  }
}

EvaluateResult Session::Evaluate(ID3D12GraphicsCommandList* list, const PassChain& chain,
                                 const FrameInputs& inputs, const Controls& controls, StageSlice slice) {
  if (slice.stage >= SESSION_STAGES || slice.first >= MAX_PASSES) return {nullptr, 0u, SkipReason::INVALID_INPUT};
  slice.count = std::min(slice.count, MAX_PASSES - slice.first);
  StageState& stage = stages_[slice.stage];
  NoteFrameSize(slice.stage, chain.size);
  stage.surface_bytes = chain.surface_bytes;
  if (state_ != SessionState::ACTIVE) return {nullptr, 0u, ReasonFor(state_)};
  if (list == nullptr || chain.a == nullptr || chain.b == nullptr || chain.size.Empty()) {
    return {nullptr, 0u, SkipReason::INVALID_INPUT};
  }
  if (!MeetsNrFloor(chain.size)) {
    message_ = std::format("NR needs a frame of at least {}x{} (this frame is {}x{})", MIN_NR_LONG_SIDE,
                           MIN_NR_SHORT_SIDE, chain.size.width, chain.size.height);
    return {nullptr, 0u, SkipReason::FRAME_TOO_SMALL};
  }
  stage.last_size = chain.size;
  if (!SliceRuns(slice)) {
    // Split chain: none of this slice's passes runs (the budget cut its group to 0, or the Defaults view shows fewer passes), so its stage skips. Its
    // passes did not run this frame: when they do again, each restarts its history.
    stage.evaluated_end = slice.first;
    const bool budget_cut = (slice.first < pass_count_ && slice.first >= passes_limit_);
    return {nullptr, 0u, (budget_cut ? SkipReason::BUDGET : SkipReason::NONE)};
  }

  // Keep faces needs the resolver, which recombines the twin's output with pass 1's.
  const bool faces_wanted = (inputs.faces.wanted && inputs.resolver != nullptr);
  stage.faces_requested = faces_wanted;
  stage.faces_surface_bytes = (faces_wanted ? inputs.faces.surface_bytes : 0u);
  SkipReason reason = SkipReason::NONE;
  if (!EnsureFeatures(list, chain, slice, faces_wanted, inputs.faces.output != nullptr, &reason)) return {nullptr, 0u, reason};
  const bool faces_run = (faces_wanted && inputs.faces.output != nullptr && stage.face_feature != nullptr && stage.faces_pause == FacesPause::NONE);
  bool faces_ran = false;

  ID3D12Resource* color = chain.a;
  ID3D12Resource* output = chain.b;
  const bool reset = stage.reset_pending || inputs.reset_hint;
  const uint32_t desired = std::min(pass_count_, passes_limit_);
  const uint32_t slice_end = slice.first + slice.count;
  uint32_t run_end = slice.first;
  while (run_end < std::min(slice_end, desired) && features_[run_end]) {
    ++run_end;
  }
  if (pass_view_limit_ != 0u) {
    run_end = std::max(slice.first, std::min(run_end, pass_view_limit_));
  }
  // A slice whose first pass the budget left unmade (a later pass of it is live from an earlier chain) runs nothing.
  if (run_end == slice.first) {
    stage.evaluated_end = slice.first;
    return {nullptr, 0u, SkipReason::BUDGET};
  }
  constexpr uint32_t STYLE_C = 2u;
  const bool track_style_c_mode = inputs.style_c_mode_tracked;
  const RecordedNetwork primary_net = PassNetwork(slice.first);
  const bool adapt_net = (primary_net == RecordedNetwork::SMALL_FP8 || primary_net == RecordedNetwork::LEGACY);
  const bool adaptive = inputs.adapt_wanted && track_style_c_mode && inputs.resolver && !faces_wanted &&
                        std::min(slice_end, pass_count_) == slice.first + 1u && adapt_net;
  AdaptTwin twin;
  if (!adaptive) {
    if (stage.adapt_feature) RetireAdapt(stage);
    stage.adapt_failed = false;
  } else if (!stage.adapt_failed) {
    if (stage.adapt_feature && stage.adapt_feature->Model().network != primary_net) {
      RetireAdapt(stage);
    }
    // The main pass is already live. Failure to fit its optional reference never skips that pass.
    if (!stage.adapt_feature) {
      const auto fit = budget_.Fit(chain.size, 2u, chain.surface_bytes + 16u * chain.size.Pixels() + 65536u,
                                   host_.QueryMemory(), LiveFeatureBytes(slice) + chain.held_intermediate_bytes, !first_use_paid_, 0u);
      if (fit.passes >= 2u) {
        auto feature = host_.NewFeature();
        last_use_mark_ = timeline_.MarkNow();
        if (feature && NVSDK_NGX_SUCCEED(feature->Create(list, {.capacity = chain.size, .preset = presets_[slice.first], .performance = performance_}))) {
          stage.adapt_feature = std::move(feature);
          if (stage.adapt_feature->Model().network != primary_net) FailAdapt(stage);
        }
      }
      if (!stage.adapt_feature) FailAdapt(stage);
    }
    if (stage.adapt_feature) {
      twin = inputs.resolver->PrepareAdapt(reset || stage_reset_owed_[slice.first] || slice.first >= stage.evaluated_end);
      if (!twin.output) FailAdapt(stage);
    }
  }
  // Pass n ≥ 2 runs with its own controls unless it follows pass 1.
  const auto controls_of = [&](uint32_t index) -> const Controls& {
    const std::optional<Controls>* const own =
        (index > 0u && index - 1u < inputs.later_passes.size() ? &inputs.later_passes[index - 1u] : nullptr);
    return (own != nullptr && own->has_value() ? **own : controls);
  };
  const StyleCFreshMode wanted_style_c_mode =
      adaptive ? StyleCFreshMode::ADAPTIVE : (inputs.style_c_fresh ? StyleCFreshMode::FRESH : StyleCFreshMode::CONTINUOUS);
  const bool style_c_mode_differs =
      track_style_c_mode
      && (stage.style_c_switch_dirty
          || (stage.style_c_fresh_last != StyleCFreshMode::UNSET && stage.style_c_fresh_last != wanted_style_c_mode));
  bool last_main_reset = false;
  bool fresh_ran = false;
  bool style_c_ran = false;
  bool style_c_mode_switched = false;
  uint16_t touched_in_switch = 0u;
  uint16_t reset_succeeded = 0u;
  for (uint32_t index = slice.first; index < run_end; ++index) {
    auto& feature = features_[index];
    const uint16_t pass_bit = static_cast<uint16_t>(1u << index);
    LayerEvalTarget layer;
    if (inputs.later_layer_scale && slice.first == 0u && index > 0u && inputs.resolver != nullptr) {
      layer = inputs.resolver->BeginLayer(list, index, color, output, inputs);
    }
    const bool scaled = layer.Active();
    const std::optional<Size> layer_size = (scaled ? std::optional<Size>(layer.size) : std::nullopt);
    const bool layer_size_changed = (index > 0u && stage.last_layer_size[index] != layer_size);
    // Chained history off is a diagnostic: every pass after the first starts fresh each frame.
    const bool pass_reset = reset || (!inputs.chained_history && index > 0u) || index >= stage.evaluated_end
                            || stage_reset_owed_[index] || layer_size_changed;
    const Controls& pass_controls = controls_of(index);
    const bool is_style_c = (pass_controls.style == STYLE_C);
    if (is_style_c) {
      style_c_ran = true;
      if (style_c_mode_differs) {
        style_c_mode_switched = true;
      }
    }
    const bool dirty_reset = ((stage.style_c_dirty_passes & pass_bit) != 0u);
    const bool turn = adaptive && twin.turn && stage.adapt_feature && !pass_reset && !style_c_mode_switched && !dirty_reset;
    const bool fresh = adaptive ? (stage.adapt_failed || twin.reset || twin.turn) : (track_style_c_mode && is_style_c && inputs.style_c_fresh);
    const bool main_reset = (pass_reset || fresh || style_c_mode_switched || dirty_reset);
    const bool layer_history_reset = (pass_reset || style_c_mode_switched || dirty_reset);
    if (style_c_mode_switched) {
      touched_in_switch |= pass_bit;
    }
    ID3D12Resource* const eval_output = (scaled ? layer.output : output);
    EvaluateInputs evaluate_inputs = {
        .color = (scaled ? layer.color : color),
        .output = eval_output,
        .motion = (scaled ? layer.motion : inputs.motion),
        .motion_scale_x = (scaled ? layer.motion_scale_x : inputs.motion_scale_x),
        .motion_scale_y = (scaled ? layer.motion_scale_y : inputs.motion_scale_y),
        .control_mask = (scaled ? layer.control_mask : inputs.control_mask),
        .backbuffer = inputs.backbuffer,
        .ui = inputs.ui,
        .ui_alpha = inputs.ui_alpha,
        .reset = main_reset,
        .bypass = false,
        .ui_correction = inputs.ui_correction,
        .depth_inverted = inputs.depth_inverted,
    };
    if (adaptive && stage.adapt_rested && !main_reset) {
      evaluate_inputs.motion_scale_x *= 2.f;
      evaluate_inputs.motion_scale_y *= 2.f;
    }
    host_.Transition(list, eval_output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    NVSDK_NGX_Result result = (turn ? stage.adapt_feature : feature)->Evaluate(list, evaluate_inputs, pass_controls);
    if (turn && NVSDK_NGX_FAILED(result)) {
      FailAdapt(stage);
      result = feature->Evaluate(list, evaluate_inputs, pass_controls);
    }
    host_.Transition(list, eval_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    last_use_mark_ = timeline_.MarkNow();
    if (adaptive && twin.evaluate && stage.adapt_feature && NVSDK_NGX_SUCCEED(result)) {
      auto reference = evaluate_inputs;
      reference.output = twin.output;
      reference.reset = true;
      host_.Transition(list, twin.output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const auto status = stage.adapt_feature->Evaluate(list, reference, pass_controls);
      host_.Transition(list, twin.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      if (NVSDK_NGX_FAILED(status)) {
        FailAdapt(stage);
        evaluate_inputs.reset = true;
        host_.Transition(list, eval_output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        result = feature->Evaluate(list, evaluate_inputs, pass_controls);
        host_.Transition(list, eval_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        fresh_ran = true;
      }
    }
    if (index == slice.first && faces_run && NVSDK_NGX_SUCCEED(result)) {
      // Keep faces: the slice's first pass's twin on the same input, with the same inputs but its own controls, output and history (a twin that did not run
      // the previous frame starts afresh), then the recombination of the two into that pass's result.
      evaluate_inputs.output = inputs.faces.output;
      evaluate_inputs.reset = (pass_reset || !stage.faces_evaluated);
      host_.Transition(list, inputs.faces.output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const NVSDK_NGX_Result twin_result = stage.face_feature->Evaluate(list, evaluate_inputs, inputs.faces.controls);
      host_.Transition(list, inputs.faces.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      last_use_mark_ = timeline_.MarkNow();
      if (NVSDK_NGX_SUCCEED(twin_result)) {
        inputs.resolver->CombineFaces(list, output, inputs.faces.output);
        faces_ran = true;
      } else {
        // A failed twin never turns NR off. The pass's own result stands (no recombination), the twin goes, and Keep faces stays stopped
        // until it is toggled or NR loads again; NR's failure count is untouched.
        stage.faces_pause = FacesPause::FAILED_EVALUATE;
        RetireFaceFeature(&stage);
        Logf(LogLevel::ERR, "Keep faces stopped: its extra NR run failed ({:#010x}); NR runs on without it", static_cast<uint32_t>(twin_result));
      }
    }
    if (NVSDK_NGX_FAILED(result)) {
      if (touched_in_switch != 0u) {
        stage.style_c_switch_dirty = true;
        stage.style_c_dirty_passes |= touched_in_switch;
      }
      ++consecutive_failures_;
      message_ = std::format("NR evaluate failed: {:#010x}", static_cast<uint32_t>(result));
      Log(LogLevel::WARN, message_);
      if (consecutive_failures_ >= MAX_CONSECUTIVE_FAILURES) {
        EnterFailed(std::format("NR disabled after {} failed frames (last {:#010x})", consecutive_failures_,
                                static_cast<uint32_t>(result)));
      }
      return {nullptr, 0u, SkipReason::EVALUATE_FAILED};
    }
    stage.last_layer_size[index] = layer_size;
    if (index == slice.first) stage.adapt_rested = turn && stage.adapt_feature;
    if (main_reset) {
      reset_succeeded |= pass_bit;
    }
    last_main_reset = pass_reset;
    fresh_ran = fresh_ran || fresh;
    if (scaled && inputs.resolver != nullptr) {
      inputs.resolver->EndLayer(list, index, color, output, layer, layer_history_reset);
    }
    if (index > 0u && inputs.resolver != nullptr) {
      inputs.resolver->ResolvePass(list, index, color, output);
    }
    std::swap(color, output);
  }
  consecutive_failures_ = 0u;
  stage.reset_pending = false;
  stage.evaluated_end = run_end;
  stage.style_c_dirty_passes &= static_cast<uint16_t>(~reset_succeeded);
  if (track_style_c_mode && style_c_ran) {
    if (stage.style_c_fresh_last != wanted_style_c_mode) {
      Logf(LogLevel::INFO, "Style C memory: {} (stage {})",
           wanted_style_c_mode == StyleCFreshMode::ADAPTIVE ? "adaptive" : (wanted_style_c_mode == StyleCFreshMode::FRESH ? "fresh" : "continuous"),
           slice.stage);
    }
    stage.style_c_fresh_last = wanted_style_c_mode;
    stage.style_c_switch_dirty = false;
  }
  std::fill(stage_reset_owed_.begin() + slice.first, stage_reset_owed_.begin() + run_end, false);
  stage.faces_evaluated = faces_ran;
  const uint32_t run = run_end - slice.first;
  uint32_t wanted_end = std::min(slice_end, pass_count_);
  if (pass_view_limit_ != 0u) {
    wanted_end = std::min(wanted_end, pass_view_limit_);
  }
  const uint32_t wanted = wanted_end - slice.first;
  return {color, run, (run < wanted ? SkipReason::BUDGET : SkipReason::NONE), last_main_reset, fresh_ran, style_c_mode_switched};
}

void Session::OnDeviceDestroyed() {
  if (device_lost_) return;  // OnDeviceLost already ran: never Flush or touch a removed device again
  timeline_.Flush(TEARDOWN_WAIT);
  ReleaseAllFeaturesAndUnload();
  teardown_pending_ = false;
  runtime_bytes_.reset();
  state_ = SessionState::OFF;
  enabled_ = false;
  suspended_ = false;
  draining_from_failure_ = false;
}

void Session::OnDeviceLost() {
  Drop("device lost: NR stopped for this device; the runtime stays loaded and is never called again");
}

void Session::Abandon() {
  Drop("NR abandoned at the game's NGX shutdown: the runtime stays loaded and is never called again");
}

void Session::Drop(std::string_view message) {
  if (device_lost_) return;
  device_lost_ = true;
  for (auto& feature : features_) {
    if (feature) {
      feature->Abandon();
      feature.reset();
    }
  }
  for (StageState& stage : stages_) {
    if (stage.adapt_feature) {
      stage.adapt_feature->Abandon();
      stage.adapt_feature.reset();
    }
    if (stage.face_feature) {
      stage.face_feature->Abandon();
      stage.face_feature.reset();
    }
    stage.style_c_fresh_last = StyleCFreshMode::UNSET;
    stage.style_c_switch_dirty = false;
    stage.style_c_dirty_passes = 0u;
  }
  for (auto& retired : retired_) {
    retired.feature->Abandon();
  }
  retired_.clear();
  runtime_loaded_ = false;
  teardown_pending_ = false;
  runtime_bytes_.reset();
  state_ = SessionState::OFF;
  enabled_ = false;
  suspended_ = false;
  draining_from_failure_ = false;
  host_.AbandonRuntime();
  Log(LogLevel::ERR, message);
}

SessionStatus Session::Status() const {
  SessionStatus status;
  status.state = state_;
  status.legacy_runtime = host_.LegacyRuntime();
  status.passes_requested = pass_count_;
  status.passes_live = LiveFeatureCount();
  if (const auto first = std::ranges::find_if(features_, [](const auto& feature) { return feature != nullptr; }); first != features_.end()) {
    status.capacity = (*first)->Capacity();
  }
  for (uint32_t index = 0u; index < pass_count_; ++index) {
    if (!features_[index]) continue;
    status.pass_models[index] = features_[index]->Model();
    const std::string diagnostic = features_[index]->Diagnostic(index + 1u);
    if (diagnostic.empty()) continue;
    if (!status.network_diagnostic.empty()) {
      status.network_diagnostic += '\n';
    }
    status.network_diagnostic += diagnostic;
  }
  status.runtime_bytes = runtime_bytes_;
  status.bytes_per_megapixel = budget_.BytesPerMegapixel();
  status.message = message_;
  status.suspended = suspended_;
  status.create_failed = create_failed_;
  status.create_result = (create_failed_ ? create_result_ : 0u);
  status.load_problem = load_problem_;
  status.load_os_error = load_os_error_;
  status.group_count = group_count_;
  for (uint32_t group_index = 0u; group_index < group_count_; ++group_index) {
    const StageSlice& group = groups_[group_index];
    const uint32_t end = std::max(group.first, std::min(group.first + group.count, pass_count_));
    SessionGroupStatus& entry = status.groups[group_index];
    entry = {.stage = group.stage, .first = group.first, .count = end - group.first};
    for (uint32_t index = group.first; index < end; ++index) {
      if (!features_[index]) continue;
      if (entry.live == 0u) {
        entry.capacity = features_[index]->Capacity();
      }
      ++entry.live;
    }
    // Keep faces: the first stage in chain order whose twin is wanted but does not run.
    const StageState& stage = stages_[group.stage];
    if (!status.faces_note.empty() || !stage.faces_requested) continue;
    switch (stage.faces_pause) {
      case FacesPause::NONE:            break;
      case FacesPause::BUDGET:          status.faces_note = "Keep faces paused: the game needs video memory"; break;
      case FacesPause::UNFIT:           status.faces_note = "Keep faces paused: no video memory for its extra NR run"; break;
      case FacesPause::FAILED_CREATE:   status.faces_note = "Keep faces stopped: its extra NR run could not start"; break;
      case FacesPause::FAILED_EVALUATE: status.faces_note = "Keep faces stopped: its extra NR run failed"; break;
    }
  }
  if (state_ == SessionState::GRACE) {
    status.grace_remaining = std::max(std::chrono::duration_cast<std::chrono::milliseconds>(config_.grace - grace_elapsed_), std::chrono::milliseconds(0));
  }
  if (state_ == SessionState::FAILED && enabled_ && config_.auto_retry && failed_at_ && load_problem_ == RuntimeLoadProblem::NONE) {
    if (retry_attempts_ < RETRY_DELAYS.size()) {
      const auto elapsed = std::max(std::chrono::duration_cast<std::chrono::milliseconds>(host_.Now() - *failed_at_),
                                    std::chrono::milliseconds(0));
      status.retry_in = std::max(RETRY_DELAYS[retry_attempts_] - elapsed, std::chrono::milliseconds(0));
    } else {
      status.retries_exhausted = true;
    }
  }
  return status;
}

}  // namespace calibra::nr
