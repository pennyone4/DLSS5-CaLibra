#include "sources/nr_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <new>
#include <optional>
#include <utility>

#include "color/shader_values.h"
#include "nr/log.hpp"
#include "sources/look_plan.hpp"
#include "sources/pipeline_rules.hpp"
#include "sources/work_size.hpp"

namespace calibra::sources {
namespace {
// The Present decode is a pixel shader; everything else reads through compute-legal states only.
constexpr D3D12_RESOURCE_STATES PIXEL_AND_COMPUTE_READ =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES COMPUTE_READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr uint32_t MODEL_BYTES_PER_PIXEL = 8u;
constexpr uint32_t MOTION_BYTES_PER_PIXEL = 4u;
constexpr nr::Size STATE_SIZE = {METER_STATE_STORAGE_TEXELS, 1u};
// One readback slot per placed footprint of the 2x1 state (512 B apart, a 256 B row).
constexpr uint64_t CHECK_STRIDE = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;

constexpr nr::Size CalmTiles(nr::Size image) { return {(image.width + 7u) / 8u, (image.height + 7u) / 8u}; }
constexpr uint64_t CalmBytes(nr::Size image) {
  const nr::Size tiles = CalmTiles(image);
  return 2u * uint64_t{tiles.width} * tiles.height * MODEL_BYTES_PER_PIXEL;
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE};
  barrier.Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        .StateBefore = before, .StateAfter = after};
  list->ResourceBarrier(1u, &barrier);
}

void UavBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) {
  D3D12_RESOURCE_BARRIER written = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE};
  written.UAV = {.pResource = resource};
  list->ResourceBarrier(1u, &written);
}

// A float SRV format for the game's motion-vector texture, or nullopt when CaLibra cannot read it.
std::optional<DXGI_FORMAT> MotionViewFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:          return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:          return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:    return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:    return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default:                                return std::nullopt;
  }
}

}  // namespace

color::StabilizeMotion StabilizeMotionOf(const nr::BoundResource& motion, float scale_x, float scale_y) {
  if (motion.resource == nullptr) return {};
  const D3D12_RESOURCE_DESC description = motion.resource->GetDesc();
  const std::optional<DXGI_FORMAT> view_format = MotionViewFormat(description.Format);
  const std::optional<nr::Rect> rect = MotionRectOf(motion.rect, {static_cast<uint32_t>(description.Width), description.Height});
  if (!view_format || !rect) return {};
  return {.vectors = {.resource = motion.resource, .rect = *rect}, .view_format = *view_format, .scale_x = scale_x, .scale_y = scale_y};
}

NrPipeline::NrPipeline(ID3D12Device* device, nr::Session& session, nr::Timeline& timeline)
    : device_(device), session_(session), timeline_(timeline), frame_capture_(device, timeline) {}

NrPipeline::~NrPipeline() = default;

bool NrPipeline::Initialize(std::string* error) {
  return color_.Initialize(device_.Get(), error);
}

uint64_t NrPipeline::HeldBytes() const {
  const uint64_t copies =
      (motion_copies_.textures[0]
           ? static_cast<uint64_t>(motion_copies_.slots) * motion_copies_.size.Pixels() * MOTION_BYTES_PER_PIXEL
           : 0u);
  const uint64_t launchpad = (launchpad_motion_.texture ? launchpad_motion_.size.Pixels() * MOTION_BYTES_PER_PIXEL : 0u);
  const uint64_t ring = (dlss_present_motion_.texture ? dlss_present_motion_.size.Pixels() * MOTION_BYTES_PER_PIXEL : 0u);
  // Split chain: every stage set's surfaces count.
  uint64_t sets = 0u;
  for (const StageSet& set : sets_) {
    sets += (set.intermediates.model_a ? set.intermediates.bytes : 0u) + set.look.bytes
            + (set.exposure.state ? METER_STATE_STORAGE_BYTES : 0u) + set.faces.bytes + set.layer.bytes + set.adapt.bytes;
  }
  const uint64_t person_bytes = (person_mask_ ? person_mask_->HeldBytes() : 0u) +
                                (person_pick_ ? person_pick_->HeldBytes() : 0u) +
                                (person_depth_clone_ ? person_depth_clone_->HeldBytes() : 0u);
  return sets + copies + launchpad + ring + mask_.bytes + person_bytes;
}

bool NrPipeline::SupportsUavTarget(DXGI_FORMAT format) const {
  const std::optional<color::UavFormatInfo> info = color::DescribeUavFormat(format);
  return info.has_value() && color_.SupportsTypedUavStore(info->uav_format);
}

void NrPipeline::ReleaseIntermediates() {
  observed_person_depth_ = PersonDepthState::UNKNOWN;
  person_mask_requested_ = false;
  RetireSetsFrom(0u);
  RetireMotionCopies();
  RetireLaunchpadMotion();
  RetireDlssPresentMotion();
  RetireMask();
  if (person_mask_) {
    person_mask_->RetireSurfaces();
  }
  if (person_pick_) {
    person_pick_->Retire();
    person_pick_.reset();
  }
  if (person_depth_clone_) {
    person_depth_clone_->Retire();
  }
}

ID3D12Resource* NrPipeline::RecordRrDepthClone(ID3D12GraphicsCommandList* list, const PersonDepthCloneParams& params) {
  if (!person_depth_clone_) {
    person_depth_clone_ = std::make_unique<PersonDepthClone>(device_.Get(), timeline_);
  }
  return person_depth_clone_->Record(list, params);
}

void NrPipeline::RetireRrDepthClone() {
  if (person_depth_clone_) {
    person_depth_clone_->Retire();
  }
}

PersonPickFeedback NrPipeline::PollPersonPick() {
  if (!person_pick_) return {};
  person_pick_->PollReadbacks();
  return person_pick_->Feedback();
}

void NrPipeline::RetireSetsFrom(uint32_t first) {
  for (uint32_t index = first; index < STAGE_SETS; ++index) {
    StageSet* const set = &sets_[index];
    RetireSet(set);
    RetireLook(set);
    RetireFaces(set);
    RetireLayer(set);
    RetireExposure(set);
  }
}

void NrPipeline::RetireSet(StageSet* set) {
  if (set == &sets_[0]) {
    field_trace_.Retire(timeline_);
    frame_capture_.CloseActiveSegment();
    frame_capture_.CloseActivePersonSegment();
  }
  RetireAdapt(set);
  if (set->adaptive && set->adaptive->IsClassic()) set->adaptive.reset();
  set->exposure_mode_reset.ForgetBlend();
  RetireLayer(set);
  if (!set->intermediates.model_a) return;
  // Every recording takes its mark before its first command, so once the GPU has passed
  // the newest one the set goes at once; otherwise the callback's copy keeps it alive until then.
  if (!timeline_.IsComplete(set->intermediates.last_use)) {
    timeline_.ReleaseAfter(set->intermediates.last_use, [retired = set->intermediates] {});
  }
  set->intermediates = {};
}

bool NrPipeline::MakeMotionCopies(size_t first, size_t end, nr::Size size) {
  bool made = true;
  for (size_t index = first; index < end; ++index) {
    motion_copies_.textures[index] = CreateTexture(size, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ,
                                                   L"CaLibra DLSS motion copy");
    made = made && static_cast<bool>(motion_copies_.textures[index]);
  }
  if (!made) {
    for (size_t index = first; index < end; ++index) {
      motion_copies_.textures[index].Reset();  // never used: none was recorded into yet
    }
  }
  return made;
}

void NrPipeline::RetireMotionCopies() {
  for (size_t index = 0u; index < motion_copies_.textures.size(); ++index) {
    if (motion_copies_.textures[index] && !timeline_.IsComplete(motion_copies_.last_use[index])) {
      timeline_.ReleaseAfter(motion_copies_.last_use[index], [retired = motion_copies_.textures[index]] {});
    }
  }
  motion_copies_ = {};
}

void NrPipeline::RetireLaunchpadMotion() {
  if (launchpad_motion_.texture && !timeline_.IsComplete(launchpad_motion_.last_use)) {
    timeline_.ReleaseAfter(launchpad_motion_.last_use, [retired = launchpad_motion_.texture] {});
  }
  launchpad_motion_ = {};
}

void NrPipeline::RetireDlssPresentMotion() {
  if (dlss_present_motion_.texture && !timeline_.IsComplete(dlss_present_motion_.last_use)) {
    timeline_.ReleaseAfter(dlss_present_motion_.last_use, [retired = dlss_present_motion_.texture] {});
  }
  dlss_present_motion_ = {};
}

void NrPipeline::RetireLook(StageSet* set) {
  if (set->look.plan == LookPlan{}) return;
  if (!timeline_.IsComplete(set->look.last_use)) {
    timeline_.ReleaseAfter(set->look.last_use, [retired = set->look] {});
  }
  set->look = {};
}

void NrPipeline::RetireCalm(StageSet* set) {
  if (!set->look.calm[0]) return;
  if (!timeline_.IsComplete(set->look.last_use)) {
    timeline_.ReleaseAfter(set->look.last_use, [retired = set->look.calm] {});
  }
  set->look.bytes -= CalmBytes(set->look.plan.image);
  set->look.calm = {};
  set->look.calm_valid = false;
}

void NrPipeline::RetireFaces(StageSet* set) {
  if (!set->faces.twin) return;
  if (!timeline_.IsComplete(set->faces.last_use)) {
    timeline_.ReleaseAfter(set->faces.last_use, [retired = set->faces] {});
  }
  set->faces = {};
}

void NrPipeline::RetireLayer(StageSet* set) {
  if (!set->layer.input) return;
  if (!timeline_.IsComplete(set->layer.last_use)) {
    timeline_.ReleaseAfter(set->layer.last_use, [retired = set->layer] {});
  }
  set->layer = {};
}

void NrPipeline::NoteLayerFallback(std::string_view reason) {
  if (set_->layer_fallback_reason != reason) {
    set_->layer_fallback_reason = std::string(reason);
    nr::Logf(nr::LogLevel::INFO, "LaterLayerTier {}: fallback to full canvas ({})", config_.later_layer_tier, reason);
  }
}

bool NrPipeline::EnsureLayerScale() {
  if (layer_scale_) return true;
  if (layer_scale_init_failed_) return false;
  const auto started = std::chrono::steady_clock::now();
  auto scale = std::make_unique<color::LayerScale>();
  std::string error;
  if (!scale->Initialize(device_.Get(), &error)) {
    layer_scale_init_failed_ = true;
    return false;
  }
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  nr::Logf(nr::LogLevel::INFO, "LaterLayerScale: pipelines initialized in {:.2f} ms", elapsed_ms);
  layer_scale_ = std::move(scale);
  return true;
}

bool NrPipeline::EnsureLayerSurfaces(nr::Size size) {
  if (set_->layer.input && set_->layer.size == size) return true;
  RetireLayer(set_);
  if (force_layer_alloc_fail_) return false;
  const auto started = std::chrono::steady_clock::now();
  constexpr D3D12_RESOURCE_FLAGS UAV = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  constexpr uint64_t PREV_CHANGE_BYTES_PER_PIXEL = 2u;  // R16F
  constexpr uint64_t MOMENT_BYTES_PER_PIXEL = 16u;
  const nr::Size coeff_size = {(size.width + 1u) / 2u, (size.height + 1u) / 2u};
  LayerSurfaces created = {
      .input = CreateTexture(size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer input"),
      .output = CreateTexture(size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer output"),
      .prev_change = CreateTexture(size, DXGI_FORMAT_R16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer prev change"),
      .motion = CreateTexture(size, DXGI_FORMAT_R16G16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer motion"),
      .size = size,
      .coeff_size = coeff_size,
      .bytes = size.Pixels() * (2u * MODEL_BYTES_PER_PIXEL + PREV_CHANGE_BYTES_PER_PIXEL + MOTION_BYTES_PER_PIXEL)
               + coeff_size.Pixels() * (4u * MOMENT_BYTES_PER_PIXEL + 3u * MODEL_BYTES_PER_PIXEL),
  };
  bool ok = (created.input && created.output && created.prev_change && created.motion);
  for (size_t i = 0u; i < created.moments.size(); ++i) {
    created.moments[i] =
        CreateTexture(coeff_size, DXGI_FORMAT_R32G32B32A32_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer moment");
    ok = ok && static_cast<bool>(created.moments[i]);
  }
  for (size_t i = 0u; i < created.coeff.size(); ++i) {
    created.coeff[i] =
        CreateTexture(coeff_size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer coeff");
    ok = ok && static_cast<bool>(created.coeff[i]);
  }
  if (!ok) return false;
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  nr::Logf(nr::LogLevel::INFO, "LaterLayerScale: allocated shared surfaces {}x{} (coeff {}x{}, {:.2f} MiB) in {:.2f} ms",
           size.width, size.height, coeff_size.width, coeff_size.height,
           static_cast<double>(created.bytes) / (1024.0 * 1024.0), elapsed_ms);
  set_->layer = std::move(created);
  return true;
}

bool NrPipeline::EnsureLayerMask() {
  auto& layer = set_->layer;
  if (layer.control_mask) return true;
  if (force_layer_mask_alloc_fail_) return false;
  const auto started = std::chrono::steady_clock::now();
  layer.control_mask = CreateTexture(layer.size, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ, L"CaLibra layer control mask");
  if (!layer.control_mask) return false;
  layer.bytes += layer.size.Pixels() * MODEL_BYTES_PER_PIXEL;
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  nr::Logf(nr::LogLevel::INFO, "LaterLayerScale: allocated control mask {}x{} in {:.2f} ms",
           layer.size.width, layer.size.height, elapsed_ms);
  return true;
}

void NrPipeline::RetireLayerMask() {
  auto& layer = set_->layer;
  layer.bytes -= layer.size.Pixels() * MODEL_BYTES_PER_PIXEL;
  if (!timeline_.IsComplete(layer.last_use)) {
    timeline_.ReleaseAfter(layer.last_use, [retired = std::move(layer.control_mask)] {});
  }
  layer.control_mask.Reset();
}

bool NrPipeline::EnsureLayerHistory(uint32_t layer_index) {
  if (layer_index >= LATER_PASSES) return false;
  auto& hist = set_->layer.history[layer_index];
  if (hist.tex[0][0]) return true;
  if (force_layer_alloc_fail_) return false;
  const auto started = std::chrono::steady_clock::now();
  constexpr D3D12_RESOURCE_FLAGS UAV = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  const nr::Size coeff_size = set_->layer.coeff_size;
  LayerCoeffHistory created;
  bool ok = true;
  for (size_t bank = 0u; bank < 2u; ++bank) {
    for (size_t c = 0u; c < 3u; ++c) {
      created.tex[bank][c] =
          CreateTexture(coeff_size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra layer coeff history");
      ok = ok && static_cast<bool>(created.tex[bank][c]);
    }
  }
  if (!ok) return false;
  const uint64_t hist_bytes = coeff_size.Pixels() * (6u * MODEL_BYTES_PER_PIXEL);
  hist = std::move(created);
  set_->layer.bytes += hist_bytes;
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  nr::Logf(nr::LogLevel::INFO, "LaterLayerScale: allocated pass {} history {}x{} ({:.2f} MiB) in {:.2f} ms",
           layer_index + 2u, coeff_size.width, coeff_size.height,
           static_cast<double>(hist_bytes) / (1024.0 * 1024.0), elapsed_ms);
  return true;
}

nr::LayerEvalTarget NrPipeline::BeginLayer(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* color,
                                           ID3D12Resource* prev_input, const nr::FrameInputs& inputs) {
  ++begin_layer_calls_;
  if (layer_failed_this_frame_) return {};
  const auto begin_started = std::chrono::steady_clock::now();
  const auto fallback = [&](std::string_view reason) -> nr::LayerEvalTarget {
    NoteLayerFallback(reason);
    RetireLayer(set_);
    layer_failed_this_frame_ = true;
    return {};
  };
  if (index == 0u || index > LATER_PASSES) return fallback("layer index out of range");
  const uint32_t layer_index = index - 1u;
  if (inputs.backbuffer.resource != nullptr) return fallback("backbuffer present");
  if (inputs.ui.resource != nullptr) return fallback("ui present");
  if (inputs.ui_alpha.resource != nullptr) return fallback("ui_alpha present");
  if (inputs.ui_correction) return fallback("ui_correction active");
  if (!color_.SupportsUavLoads() || force_no_uav_loads_) return fallback("typed UAV loads unavailable");

  const nr::Size canvas = set_->intermediates.plan.sizes.canvas;
  const nr::Size target = LaterLayerSize(canvas, config_.later_layer_tier);
  if (target == canvas) return fallback("canvas below tier shrink threshold");

  ID3D12Resource* const canvas_mask = inputs.control_mask.resource;
  if (canvas_mask != nullptr) {
    const auto desc = canvas_mask->GetDesc();
    const auto rect = inputs.control_mask.rect;
    const bool whole_rect = rect.x == 0u && rect.y == 0u &&
                            ((rect.width == 0u && rect.height == 0u) ||
                             (rect.width == canvas.width && rect.height == canvas.height));
    if (!whole_rect || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || desc.Width != canvas.width || desc.Height != canvas.height || desc.DepthOrArraySize != 1u
        || desc.SampleDesc.Count != 1u || desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
        || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u) {
      return fallback("control_mask unreadable");
    }
  }

  if (inputs.motion.resource == nullptr) return fallback("motion resource missing");
  const D3D12_RESOURCE_DESC motion_desc = inputs.motion.resource->GetDesc();
  const std::optional<DXGI_FORMAT> motion_format = MotionViewFormat(motion_desc.Format);
  const std::optional<nr::Rect> motion_rect =
      MotionRectOf(inputs.motion.rect, {static_cast<uint32_t>(motion_desc.Width), motion_desc.Height});
  if (!motion_format || !motion_rect || motion_rect->width == 0u || motion_rect->height == 0u) {
    return fallback("motion format or rect unreadable");
  }
  if (!EnsureLayerScale()) return fallback("LayerScale initialization failed");
  if (!EnsureLayerSurfaces(target)) return fallback("layer surface allocation failed");
  if (canvas_mask && !EnsureLayerMask()) return fallback("layer control mask allocation failed");
  if (!EnsureLayerHistory(layer_index)) return fallback("layer history allocation failed");

  set_->layer_fallback_reason.clear();
  if (set_->layer_logged_canvas != canvas || set_->layer_logged_tier != config_.later_layer_tier
      || set_->layer_logged_size != target) {
    set_->layer_logged_canvas = canvas;
    set_->layer_logged_tier = config_.later_layer_tier;
    set_->layer_logged_size = target;
    const double setup_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin_started).count();
    nr::Logf(nr::LogLevel::INFO, "LaterLayerTier {}: canvas {}x{} -> layer {}x{}{} (control mask: {}, setup {:.2f} ms)",
             config_.later_layer_tier, canvas.width, canvas.height, target.width, target.height,
             (config_.later_layer_tier == LATER_LAYER_TIER_75 && !IsTestedLaterLayerCanvas(canvas)
                  ? " (untested canvas)"
                  : ""),
             canvas_mask != nullptr, setup_ms);
  }

  set_->layer.last_use = slot_marks_[resolve_slot_];
  ID3D12Resource* const layer_in = set_->layer.input.Get();
  ID3D12Resource* const prev_change = set_->layer.prev_change.Get();
  Transition(list, layer_in, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  Transition(list, prev_change, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const bool down_ok = layer_scale_->RecordDownscale(list, resolve_slot_,
                                                     {
                                                         .source = color,
                                                         .prev_input = prev_input,
                                                         .target = layer_in,
                                                         .prev_change = prev_change,
                                                         .target_size = target,
                                                         .layer_index = layer_index,
                                                     });
  Transition(list, layer_in, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  Transition(list, prev_change, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (!down_ok) return fallback("downscale dispatch failed");

  ID3D12Resource* const layer_motion = set_->layer.motion.Get();
  if (!layer_motion_ready_) {
    const float sx = inputs.motion_scale_x * static_cast<float>(target.width) / static_cast<float>(motion_rect->width);
    const float sy = inputs.motion_scale_y * static_cast<float>(target.height) / static_cast<float>(motion_rect->height);
    Transition(list, layer_motion, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool mv_ok = layer_scale_->RecordMotion(list, resolve_slot_,
                                                  {
                                                      .source = inputs.motion.resource,
                                                      .source_view_format = *motion_format,
                                                      .region = *motion_rect,
                                                      .target = layer_motion,
                                                      .image = target,
                                                      .canvas = target,
                                                      .scale_x = sx,
                                                      .scale_y = sy,
                                                  });
    Transition(list, layer_motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    if (!mv_ok) return fallback("motion dispatch failed");
    layer_motion_ready_ = true;
  }

  nr::BoundResource control_mask;
  if (canvas_mask != nullptr) {
    ID3D12Resource* const layer_mask = set_->layer.control_mask.Get();
    if (!layer_mask_ready_) {
      Transition(list, layer_mask, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const bool mask_ok = layer_scale_->RecordMask(list, resolve_slot_, canvas_mask, layer_mask, target);
      Transition(list, layer_mask, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
      if (!mask_ok) return fallback("control mask dispatch failed");
      layer_mask_ready_ = true;
      ++layer_mask_dispatches_;
    }
    control_mask = {.resource = layer_mask, .rect = {0u, 0u, target.width, target.height}};
  }
  return {
      .color = layer_in,
      .output = set_->layer.output.Get(),
      .motion = {.resource = layer_motion, .rect = {.x = 0u, .y = 0u, .width = target.width, .height = target.height}},
      .control_mask = control_mask,
      .motion_scale_x = 1.f,
      .motion_scale_y = 1.f,
      .size = target,
  };
}

void NrPipeline::EndLayer(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* color,
                          ID3D12Resource* output, const nr::LayerEvalTarget& target, bool reset_history) {
  if (!layer_scale_ || index == 0u || index > LATER_PASSES || !set_->layer.prev_change) return;
  const uint32_t layer_index = index - 1u;
  auto& hist = set_->layer.history[layer_index];
  if (!hist.tex[0][0]) return;
  set_->layer.last_use = slot_marks_[resolve_slot_];
  const nr::Size canvas = set_->intermediates.plan.sizes.canvas;
  const nr::Size coeff_size = set_->layer.coeff_size;

  constexpr float LAYER_REG = 0.03f;
  constexpr float LAYER_TAU_MS = 150.f;
  constexpr float LAYER_CAP_LUMA = 0.05f;
  constexpr float LAYER_CAP_CHROMA = 0.0125f;

  std::array<ID3D12Resource*, 4> moments = {};
  for (size_t i = 0u; i < 4u; ++i) {
    moments[i] = set_->layer.moments[i].Get();
    Transition(list, moments[i], COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  layer_scale_->RecordMoments(list, resolve_slot_,
                              {
                                  .layer_in = target.color,
                                  .layer_out = target.output,
                                  .prev_change = set_->layer.prev_change.Get(),
                                  .moments = moments,
                                  .coeff_size = coeff_size,
                              });
  for (size_t i = 0u; i < 4u; ++i) {
    Transition(list, moments[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }

  std::array<ID3D12Resource*, 3> coeff = {};
  for (size_t i = 0u; i < 3u; ++i) {
    coeff[i] = set_->layer.coeff[i].Get();
    Transition(list, coeff[i], COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  layer_scale_->RecordSolve(list, resolve_slot_,
                            {
                                .moments = moments,
                                .coeff = coeff,
                                .coeff_size = coeff_size,
                                .reg_a = LAYER_REG,
                                .reg_g = LAYER_REG,
                            });
  for (size_t i = 0u; i < 3u; ++i) {
    Transition(list, coeff[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }

  const uint32_t curr = hist.current;
  const uint32_t prev = 1u - curr;
  std::array<ID3D12Resource*, 3> prev_coeff = {};
  std::array<ID3D12Resource*, 3> curr_coeff = {};
  for (size_t i = 0u; i < 3u; ++i) {
    prev_coeff[i] = hist.tex[prev][i].Get();
    curr_coeff[i] = hist.tex[curr][i].Get();
    Transition(list, curr_coeff[i], COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  const bool frame_cut = (!std::isfinite(config_.frame_seconds) || config_.frame_seconds > CALIBRA_FLOW_RESET_SECONDS);
  const bool invalidate = (reset_history || !hist.valid || frame_cut);
  const float dt_ms = std::clamp(config_.frame_seconds * 1000.f, 1.f, 100.f);
  const float keep = std::exp(-dt_ms / LAYER_TAU_MS);
  last_layer_history_reset_[layer_index] = invalidate;
  ++layer_steady_calls_[layer_index];
  layer_scale_->RecordSteady(list, resolve_slot_,
                             {
                                 .current = coeff,
                                 .previous = prev_coeff,
                                 .motion = set_->layer.motion.Get(),
                                 .output = curr_coeff,
                                 .coeff_size = coeff_size,
                                 .keep = keep,
                                 .cap_luma = LAYER_CAP_LUMA,
                                 .cap_chroma = LAYER_CAP_CHROMA,
                                 .invalidate_history = invalidate,
                                 .layer_index = layer_index,
                             });
  for (size_t i = 0u; i < 3u; ++i) {
    Transition(list, curr_coeff[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  hist.current = prev;
  hist.valid = true;

  Transition(list, output, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  layer_scale_->RecordCompose(list, resolve_slot_,
                              {
                                  .base = color,
                                  .coeff = curr_coeff,
                                  .target = output,
                                  .canvas = canvas,
                                  .layer_index = layer_index,
                              });
  Transition(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
}

bool NrPipeline::EnsureFaces(nr::Size canvas) {
  if (set_->faces.twin && set_->faces.size == canvas) return true;
  RetireFaces(set_);
  const look::Atlas layout = look::MakeAtlas(canvas);
  constexpr D3D12_RESOURCE_FLAGS UAV = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  FaceSurfaces created = {
      .twin = CreateTexture(canvas, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra Keep faces twin"),
      .detail = CreateTexture(canvas, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra Keep faces detail"),
      .atlas = CreateTexture(layout.size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra Keep faces pyramid"),
      .fill = CreateTexture(layout.size, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra Keep faces fill pyramid"),
      .layout = layout,
      .size = canvas,
      .bytes = FaceSurfaceBytes(canvas),
  };
  if (!created.twin || !created.detail || !created.atlas || !created.fill) {
    if (!allocation_failure_logged_) {
      nr::Logf(nr::LogLevel::ERR, "could not allocate the {}x{} Keep faces surfaces", canvas.width, canvas.height);
      allocation_failure_logged_ = true;
    }
    return false;  // `created` was never used by the GPU: freed here
  }
  allocation_failure_logged_ = false;
  set_->faces = std::move(created);
  return true;
}

void NrPipeline::RecordFaces(ID3D12GraphicsCommandList* list, color::FacesPass pass) {
  ID3D12Resource* const atlas = set_->faces.atlas.Get();
  pass.atlas = atlas;
  pass.detail = set_->faces.detail.Get();
  pass.fill = set_->faces.fill.Get();
  pass.layout = set_->faces.layout;
  pass.parameters = look::MakeFacesParameters(config_.keep_faces.lighting_scale, config_.keep_faces.tuning, set_->intermediates.plan.sizes.image.height, set_->faces.layout.levels);
  set_->faces.last_use = slot_marks_[resolve_slot_];
  const bool fill = (pass.mask == nullptr && pass.parameters.fill);  // pass 1's pyramid writes the fill's too
  Transition(list, atlas, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (fill) {
    Transition(list, pass.fill, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  color_.RecordFacesPyramid(list, resolve_slot_, pass);
  Transition(list, atlas, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (fill) {
    Transition(list, pass.fill, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  if (pass.parameters.speck_radius != 0u) {
    // The difference despiked before the combine rewrites `changed` (and pass 1's twin) in place.
    Transition(list, pass.detail, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordFacesDespike(list, resolve_slot_, pass);
    Transition(list, pass.detail, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  Transition(list, pass.changed, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (pass.mask == nullptr) {
    Transition(list, pass.reference, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);  // pass 1: the twin's output becomes the face mask
  }
  color_.RecordFacesCombine(list, resolve_slot_, pass);
  Transition(list, pass.changed, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (pass.mask == nullptr) {
    Transition(list, pass.reference, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
}

void NrPipeline::CombineFaces(ID3D12GraphicsCommandList* list, ID3D12Resource* lighting, ID3D12Resource* faces) {
  RecordFaces(list, {.changed = lighting, .reference = faces});
  faces_ran_ = true;
}

void NrPipeline::RetireMask() {
  if (mask_.texture && !timeline_.IsComplete(mask_.last_use)) {
    timeline_.ReleaseAfter(mask_.last_use, [retired = mask_.texture] {});
  }
  mask_ = {};
}

void NrPipeline::RetireExposure(StageSet* set) {
  if (set->exposure.state && !timeline_.IsComplete(set->exposure.last_use)) {
    timeline_.ReleaseAfter(set->exposure.last_use, [retired = set->exposure.state] {});
  }
  set->exposure = {};
  set->last_trace_metered_stops.reset();
  set->last_trace_game_stops.reset();
  RetireExposureCheck(set);
}

void NrPipeline::RetireExposureCheck(StageSet* set) {
  // The samples still in flight are dropped (Auto's run starts again with the next ones); the buffer goes once the GPU has passed its copies.
  for (uint32_t index = 0u; index < CHECK_SLOTS; ++index) {
    if (set->check.readback && set->check.pending[index] && !timeline_.IsComplete(set->check.marks[index])) {
      timeline_.ReleaseAfter(set->check.marks[index], [retired = set->check.readback] {});
    }
  }
  set->check = {};
}

NrPipeline::Texture NrPipeline::CreateTexture(nr::Size size, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                              D3D12_RESOURCE_STATES state, const wchar_t* name) {
  const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC description = {
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Alignment = 0u,
      .Width = size.width,
      .Height = size.height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
      .Flags = flags,
  };
  Texture texture;
  if (SUCCEEDED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, state, nullptr,
                                                 IID_PPV_ARGS(&texture)))) {
    texture->SetName(name);
  }
  return texture;
}

nr::SkipReason NrPipeline::EnsureIntermediates(const SetPlan& plan) {
  if (set_->intermediates.model_a && set_->intermediates.plan == plan) return nr::SkipReason::NONE;
  RetireSet(set_);
  constexpr D3D12_RESOURCE_FLAGS UAV = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  const bool pre_sr = (plan.kind == TargetKind::PRE_SR);
  Intermediates created = {
      .source_copy = (plan.copy_format == DXGI_FORMAT_UNKNOWN
                          ? Texture()
                          : CreateTexture(plan.sizes.output, plan.copy_format, D3D12_RESOURCE_FLAG_NONE,
                                          (plan.kind == TargetKind::PRESENT ? PIXEL_AND_COMPUTE_READ : COMPUTE_READ),
                                          L"CaLibra source copy")),
      .model_a = CreateTexture(plan.sizes.canvas, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra model A"),
      .model_b = CreateTexture(plan.sizes.canvas, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra model B"),
      .zero_motion = CreateTexture(plan.sizes.canvas, DXGI_FORMAT_R16G16_FLOAT, UAV, COMPUTE_READ, L"CaLibra zero motion"),
      .change = CreateTexture(plan.sizes.image, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ, L"CaLibra change field"),
      .canvas_motion = (plan.canvas_motion
                            ? CreateTexture(plan.sizes.canvas, DXGI_FORMAT_R16G16_FLOAT, UAV, COMPUTE_READ, L"CaLibra canvas motion")
                            : Texture()),
      .private_color = (pre_sr ? CreateTexture(plan.sizes.private_color, DXGI_FORMAT_R16G16B16A16_FLOAT, UAV, COMPUTE_READ,
                                               L"CaLibra pre-SR colour")
                               : Texture()),
      .plan = plan,
      .bytes = plan.sizes.output.Pixels() * plan.source_bytes_per_pixel
               + plan.sizes.canvas.Pixels() * (2u * MODEL_BYTES_PER_PIXEL + MOTION_BYTES_PER_PIXEL)
               + plan.sizes.image.Pixels() * MODEL_BYTES_PER_PIXEL
               + (plan.canvas_motion ? plan.sizes.canvas.Pixels() * MOTION_BYTES_PER_PIXEL : 0u)
               + plan.sizes.private_color.Pixels() * MODEL_BYTES_PER_PIXEL,
  };
  const bool complete = created.model_a && created.model_b && created.zero_motion
                        && (plan.copy_format == DXGI_FORMAT_UNKNOWN || created.source_copy) && created.change
                        && (!plan.canvas_motion || created.canvas_motion) && (!pre_sr || created.private_color);
  if (!complete) {
    if (!allocation_failure_logged_) {
      nr::Logf(nr::LogLevel::ERR, "could not allocate the {}x{} NR surfaces", plan.sizes.canvas.width, plan.sizes.canvas.height);
      allocation_failure_logged_ = true;
    }
    return nr::SkipReason::OUT_OF_MEMORY;
  }
  allocation_failure_logged_ = false;
  set_->intermediates = std::move(created);
  return nr::SkipReason::NONE;
}

void NrPipeline::SetLookConfig(const LookConfig& config) {
  if (!config.person_pick.active && person_pick_) {
    person_pick_->Retire();
    person_pick_.reset();
  }
  if (config.person_ids.Empty() && person_mask_) {
    person_mask_->ClearLoggedUserIds();
  }
  if (field_trace_.HasBuffer() && !nr::IsLogEnabled(nr::LogLevel::TRACE)) {
    field_trace_.Retire(timeline_);
  }
  if (config.frame_capture == 0u && frame_capture_.Active()) {
    frame_capture_.CloseActiveSegment();
  }
  if (config.later_layer_tier == LATER_LAYER_TIER_FULL) {
    const bool was_active = (config_.later_layer_tier != LATER_LAYER_TIER_FULL);
    const auto started = std::chrono::steady_clock::now();
    for (StageSet& set : sets_) {
      RetireLayer(&set);
      set.layer_fallback_reason.clear();
      set.layer_logged_tier = 0u;
    }
    if (was_active) {
      const double elapsed_ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
      nr::Logf(nr::LogLevel::INFO, "LaterLayerTier 0: full canvas (retired in {:.2f} ms)", elapsed_ms);
    }
  }
  if (config.style_c_calm == 0u) {
    for (StageSet& set : sets_) {
      RetireCalm(&set);
    }
  }
  // Other groups temporarily disable the look within the same frame.
  const bool restart_flow = config.look != config_.look && UpdateFlowSettings(config, flow_settings_);
  for (StageSet& set : sets_) {
    if (set.look.plan.flow && restart_flow) {
      set.look.history_valid = false;
    }
  }
  if (!last_person_capture_nonce_.has_value()) {
    last_person_capture_nonce_ = config.person_capture_nonce;
  }
  config_ = config;
}

LookPlan NrPipeline::LookPlanFor(nr::Size image) const {
  return PlanLook(config_, image, color_.SupportsUavLoads());
}

bool NrPipeline::EnsureLook(const LookPlan& plan) {
  if (plan == set_->look.plan) return true;
  // Crossing 100% (or toggling ExcessProtect) only adds or removes Q; keep stabilize/flow surfaces and history intact.
  if (plan.shape && LookPlanCoreEqual(plan, set_->look.plan)) {
    const uint64_t q_bytes = ProtectSurfaceBytes(plan.image);
    if (!plan.protect) {
      if (set_->look.protect && !timeline_.IsComplete(set_->look.last_use)) {
        timeline_.ReleaseAfter(set_->look.last_use, [retired = set_->look.protect] {});
      }
      if (set_->look.protect) {
        set_->look.protect.Reset();
        set_->look.bytes -= q_bytes;
      }
      set_->look.plan.protect = false;
      return true;
    }
    Texture protect = CreateTexture(plan.image, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ,
                                    L"CaLibra look protect");
    if (!protect) {
      if (!allocation_failure_logged_) {
        nr::Logf(nr::LogLevel::ERR, "could not allocate the {}x{} look protect surface", plan.image.width, plan.image.height);
        allocation_failure_logged_ = true;
      }
      return false;
    }
    allocation_failure_logged_ = false;
    set_->look.protect = std::move(protect);
    set_->look.bytes += q_bytes;
    set_->look.plan.protect = true;
    return true;
  }
  const bool same_image = (plan.shape && set_->look.plan.shape && set_->look.plan.image == plan.image);
  const Texture kept_gauss = (same_image && set_->look.sunlit_valid ? set_->look.gauss : Texture());
  RetireLook(set_);
  if (plan == LookPlan{}) return true;
  LookSurfaces created = {.plan = plan, .atlas = (plan.shape ? look::MakeAtlas(plan.image) : look::Atlas{})};
  const auto make = [this, &created](bool wanted, nr::Size size, DXGI_FORMAT format, uint32_t bytes_per_pixel, const wchar_t* name) {
    if (!wanted) return Texture();
    created.bytes += size.Pixels() * bytes_per_pixel;
    return CreateTexture(size, format, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ, name);
  };
  created.basis = make(plan.shape, plan.image, DXGI_FORMAT_R16G16_FLOAT, 4u, L"CaLibra look basis");
  created.gauss = make(plan.shape && !kept_gauss, created.atlas.size, DXGI_FORMAT_R16G16B16A16_FLOAT, 8u, L"CaLibra look pyramid");
  if (kept_gauss) {
    created.gauss = kept_gauss;
    created.bytes += created.atlas.size.Pixels() * 8u;
    created.sunlit_valid = true;
  }
  created.peaks = make(plan.shape, created.atlas.size, DXGI_FORMAT_R16_FLOAT, 2u, L"CaLibra look peaks");
  created.protect = make(plan.protect, plan.image, DXGI_FORMAT_R16G16B16A16_FLOAT, 8u, L"CaLibra look protect");
  for (size_t i = 0; i < created.flow.size(); ++i) {
    created.flow[i] = make(plan.flow, plan.image, DXGI_FORMAT_R16G16B16A16_FLOAT, 8u, L"CaLibra look flow");
    created.flow_motion[i] = make(plan.flow, plan.image, DXGI_FORMAT_R16G16_FLOAT, 4u, L"CaLibra look flow motion");
  }
  const bool complete = (!plan.shape || (created.basis && created.gauss && created.peaks))
                        && (!plan.protect || created.protect)
                        && (!plan.flow || (created.flow[0] && created.flow[1] && created.flow_motion[0] && created.flow_motion[1]));
  if (!complete) {
    if (!allocation_failure_logged_) {
      nr::Logf(nr::LogLevel::ERR, "could not allocate the {}x{} look surfaces", plan.image.width, plan.image.height);
      allocation_failure_logged_ = true;
    }
    return false;  // `created` was never used by the GPU: freed here
  }
  allocation_failure_logged_ = false;
  set_->look = std::move(created);
  return true;
}

void NrPipeline::NoteMeterBasis(uint8_t stage, color::Encoding encoding, float input_scale) {
  const MeterBasis basis = {.stage = stage, .encoding = encoding, .primaries = color::ResolvePrimaries(config_.fixes.primaries, encoding), .input_scale = input_scale};
  if (set_->exposure.basis == basis) return;
  if (set_->exposure.basis && set_->exposure.basis->stage != stage) set_->exposure_mode_reset.ForgetBlend();
  set_->exposure.basis = basis;
  set_->exposure.snap = true;
  RetireExposureCheck(set_);
}

NrPipeline::ExposureChoice NrPipeline::ChooseExposure(color::Encoding encoding, ID3D12Resource* game_texture,
                                                      float game_factor, bool has_game_factor) {
  const bool has_texture = (game_texture != nullptr);
  const bool game_exposure = set_->exposure_presence.Observe(has_texture, has_game_factor, game_factor);
  if (nr::IsLogEnabled(nr::LogLevel::TRACE) &&
      (!set_->last_trace_game_exposure || *set_->last_trace_game_exposure != game_exposure)) {
    set_->last_trace_game_exposure = game_exposure;
    nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: game exposure {} (texture {}, factor_param {}, factor {:.4g}, dynamic_seen {})",
             (game_exposure ? "present" : "absent"), has_texture, has_game_factor, game_factor,
             set_->exposure_presence.SeenDynamic());
  }
  const bool time_needed = static_cast<bool>(set_->check.readback) || set_->exposure_return.NeedsTimestamp(game_exposure);
  const double seconds = time_needed
      ? std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count()
      : 0.;
  PollExposureChecks(seconds);
  if (set_->exposure_return.Observe(game_exposure, seconds)) {
    set_->intermediates.reset_pending = true;
    nr::Log(nr::LogLevel::TRACE, "Direct3D 12: game exposure returned after absence; armed pipeline reset");
  }
  // Only relative scene-linear images are metered, and the meter needs typed UAV loads.
  const bool can_meter = (color::Meterable(encoding) && color_.SupportsUavLoads());
  const ExposureDecision decision = DecideExposure(config_.fixes, game_exposure, can_meter, set_->auto_exposure.Latched());
  if (!decision.WantsState() && set_->exposure.state) {
    RetireExposure(set_);  // InputExposure left Metered/auto-metered; the state is no longer read
  }
  if (decision.WantsState() && !set_->exposure.state) {
    set_->exposure.state = CreateTexture(STATE_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, PIXEL_AND_COMPUTE_READ,
                                    L"CaLibra exposure state");
    set_->exposure.snap = true;  // undefined until the meter's first snap
  }
  const ExposureOutcome outcome = PickExposure(decision, config_.fixes, game_exposure, static_cast<bool>(set_->exposure.state), set_->auto_exposure);
  if (set_->exposure_mode_reset.Observe(outcome.report.use, outcome.game_weight)) {
    set_->intermediates.reset_pending = true;
    if (nr::IsLogEnabled(nr::LogLevel::TRACE)) {
      nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: exposure mode changed (use {}); armed pipeline reset",
               static_cast<uint32_t>(outcome.report.use));
    }
  }
  set_->exposure_report = outcome.report;
  ExposureChoice choice = {.metered = outcome.metered, .probe = outcome.probe, .game_weight = outcome.game_weight};
  switch (outcome.source) {
    case ExposureSource::STATE: choice.texture = set_->exposure.state.Get(); break;
    case ExposureSource::GAME:
      choice.texture = game_texture;
      choice.factor = game_factor;
      break;
    case ExposureSource::NONE: break;
  }
  if (outcome.with_game) {
    choice.game_texture = game_texture;
    choice.game_factor = game_factor;
  }
  return choice;
}

void NrPipeline::PollExposureChecks(double seconds) {
  if (!set_->check.readback) return;
  const bool trace = nr::IsLogEnabled(nr::LogLevel::TRACE);
  for (uint32_t step = 0u; step < CHECK_SLOTS; ++step) {
    const uint32_t index = (set_->check.next + step) % CHECK_SLOTS;  // the oldest first
    if (!set_->check.pending[index] || !timeline_.IsComplete(set_->check.marks[index])) continue;
    set_->check.pending[index] = false;
    std::array<float, METER_SAMPLE_FLOATS> texels = {};
    const D3D12_RANGE read = {.Begin = index * CHECK_STRIDE, .End = index * CHECK_STRIDE + sizeof(texels)};
    void* mapped = nullptr;
    if (FAILED(set_->check.readback->Map(0u, &read, &mapped))) continue;
    std::memcpy(texels.data(), static_cast<const std::byte*>(mapped) + read.Begin, sizeof(texels));
    const D3D12_RANGE written = {.Begin = 0u, .End = 0u};
    set_->check.readback->Unmap(0u, &written);
    if (set_->check.cut_eligible[index] && set_->silent_cut_gate.ObserveMeterCut(MeterSampleFlaggedCut(texels))) {
      set_->intermediates.reset_pending = true;
      if (trace) {
        nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: meter detected silent scene cut (anchor {:+.2f}); armed next-frame NR reset",
                 texels[ANCHOR_STOPS_COMPONENT]);
      }
    }
    if (!set_->check.has_probe[index]) continue;
    const ExposureSample sample = ExposureSampleFromTexels(texels);
    const AutoObserveEvent event = set_->auto_exposure.Observe(sample, seconds, trace);
    if (event == AutoObserveEvent::LATCHED) {
      nr::Log(nr::LogLevel::INFO, AutoLatchMessage(sample, set_->auto_exposure));
    } else if (event == AutoObserveEvent::RECOVERED) {
      nr::Log(nr::LogLevel::INFO, AutoRecoverMessage(sample));
    }
    if (!trace || !std::isfinite(sample.anchor_stops) || sample.anchor_stops < AutoExposure::NEAR_BLACK_ANCHOR_STOPS ||
        !std::isfinite(AutoExposure::OutsideSpan(sample))) continue;

    const float game_stops = std::log2(sample.game);
    if (set_->last_trace_metered_stops && set_->last_trace_game_stops &&
        (std::abs(sample.metered_stops - *set_->last_trace_metered_stops) > 1.f ||
         std::abs(game_stops - *set_->last_trace_game_stops) > 1.f)) {
      nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: exposure jump in stops: metered {:+.2f}, target {:+.2f}, anchor {:+.2f}, game {:+.2f}, latched {}",
               sample.metered_stops, sample.target_stops, sample.anchor_stops, game_stops, set_->auto_exposure.Latched());
    }
    set_->last_trace_metered_stops = sample.metered_stops;
    set_->last_trace_game_stops = game_stops;
    if (event == AutoObserveEvent::NONE && !set_->auto_exposure.Latched() && set_->auto_exposure.DebugDue(seconds)) {
      nr::Log(nr::LogLevel::TRACE, AutoDebugMessage(sample, config_.fixes.auto_mode, config_.fixes.auto_blend, set_->auto_exposure.HeldThroughMove()));
    }
  }
}

bool NrPipeline::SyncPipelineReset(bool reset_hint) {
  const bool pipeline_reset = (reset_hint || set_->intermediates.reset_pending);
  set_->silent_cut_gate.OnFrame(pipeline_reset);
  if (pipeline_reset) {
    set_->check.cut_eligible.fill(false);
    set_->exposure.snap = true;
    set_->look.history_valid = false;
    if (nr::IsLogEnabled(nr::LogLevel::TRACE)) {
      nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: pipeline reset (reset_hint {}, intermediates_reset {}, exposure.snap true)",
               reset_hint, set_->intermediates.reset_pending);
    }
  }
  return pipeline_reset;
}

void NrPipeline::RecordMeter(ID3D12GraphicsCommandList* list, uint32_t slot, color::MeterPass pass, const ExposureChoice& exposure) {
  ID3D12Resource* const state = set_->exposure.state.Get();
  pass.state = state;
  pass.snap = set_->exposure.snap;
  pass.smooth = config_.fixes.smooth_adapt;
  pass.brighter_rate = config_.fixes.adapt_brighter;
  pass.darker_rate = config_.fixes.adapt_darker;
  pass.frame_seconds = set_->exposure.initialized ? config_.frame_seconds : METER_FIRST_FRAME_SECONDS;
  pass.probe = exposure.probe;
  pass.game_exposure = (exposure.probe ? exposure.game_texture : nullptr);
  pass.game_exposure_factor = (exposure.probe ? exposure.game_factor : 1.f);
  pass.game_weight = (exposure.probe ? exposure.game_weight : 0.f);
  Transition(list, state, PIXEL_AND_COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  // Never a failed dispatch here: ColorPipeline::RecordMeter fails only for a slot outside the ring, which next_slot_ never is, and its one meter pipeline
  // exists once Initialize succeeded. Vulkan's meter pipelines are per source format and may be missing, so only there does a Metered recording abort.
  color_.RecordMeter(list, slot, pass);
  Transition(list, state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, PIXEL_AND_COMPUTE_READ);
  set_->exposure.snap = false;
  set_->exposure.initialized = true;
  set_->exposure.last_use = slot_marks_[slot];
  if (!exposure.probe && !exposure.metered) return;
  // Copy the first two texels. Skip when the next ring slot is still in flight.
  const uint32_t index = set_->check.next;
  if (set_->check.pending[index]) return;
  if (!set_->check.readback) {
    const D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC description = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment = 0u,
        .Width = CHECK_SLOTS * CHECK_STRIDE,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&set_->check.readback)))) {
      return;
    }
    set_->check.readback->SetName(L"CaLibra exposure check readback");
  }
  D3D12_TEXTURE_COPY_LOCATION destination = {.pResource = set_->check.readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  destination.PlacedFootprint = {
      .Offset = index * CHECK_STRIDE,
      .Footprint = {.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .Width = METER_STATE_TEXELS, .Height = 1u, .Depth = 1u,
                    .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT},
  };
  const D3D12_TEXTURE_COPY_LOCATION origin = {.pResource = state, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
  const D3D12_BOX src_box = {.left = 0u, .top = 0u, .front = 0u, .right = METER_STATE_TEXELS, .bottom = 1u, .back = 1u};
  Transition(list, state, PIXEL_AND_COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyTextureRegion(&destination, 0u, 0u, 0u, &origin, &src_box);
  Transition(list, state, D3D12_RESOURCE_STATE_COPY_SOURCE, PIXEL_AND_COMPUTE_READ);
  set_->check.marks[index] = slot_marks_[slot];
  set_->check.has_probe[index] = exposure.probe;
  set_->check.cut_eligible[index] = true;
  set_->check.pending[index] = true;
  set_->check.next = (index + 1u) % CHECK_SLOTS;
}

ID3D12Resource* NrPipeline::BoundMask(uint32_t slot) {
  if (!config_.mask || !mask_.copied) return nullptr;
  mask_.last_use = slot_marks_[slot];
  return mask_.texture.Get();
}

ID3D12Resource* NrPipeline::PrepareMaskCopy(const D3D12_RESOURCE_DESC* mask) {
  const std::optional<color::MaskFormatInfo> format = (mask != nullptr ? color::DescribeMaskFormat(mask->Format) : std::nullopt);
  if (!format || mask->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || mask->SampleDesc.Count != 1u) {
    RetireMask();
    return nullptr;
  }
  const nr::Size size = {static_cast<uint32_t>(mask->Width), mask->Height};
  if (!mask_.texture || mask_.size != size || mask_.format != mask->Format) {
    RetireMask();
    Texture texture = CreateTexture(size, mask->Format, D3D12_RESOURCE_FLAG_NONE, PIXEL_AND_COMPUTE_READ, L"CaLibra mask copy");
    if (!texture) return nullptr;
    mask_ = {.texture = std::move(texture), .size = size, .format = mask->Format, .view_format = format->view_format,
             .bytes = size.Pixels() * format->bytes_per_pixel};
  }
  mask_.last_use = timeline_.MarkNow();  // the add-on copies into it on this frame's present-queue list
  return mask_.texture.Get();
}

void NrPipeline::ResolvePass(ID3D12GraphicsCommandList* list, uint32_t index, ID3D12Resource* given, ID3D12Resource* returned) {
  if (index == 0u || index > LATER_PASSES || !color_.SupportsUavLoads()) return;
  const bool swapped = (given != set_->intermediates.model_a.Get());
  if (const PassStrengths& strengths = config_.later_strengths[index - 1u]; strengths != PassStrengths{}) {
    Transition(list, returned, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordResolve(list, resolve_slot_,
                         {.given = given, .returned = returned, .size = set_->intermediates.plan.sizes.canvas,
                          .transfer_strength = strengths.transfer, .color_strength = strengths.color,
                          .swapped = swapped});
    Transition(list, returned, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  if (faces_ran_ && index != faces_first_) {
    // Keep faces: inside pass 1's face mask only this pass's broad change is kept. Split chain: a later group's own mask,
    // from its first pass's twin, whose recombination already made that pass's result.
    RecordFaces(list, {.changed = returned, .reference = given, .mask = set_->faces.twin.Get(), .swapped = swapped});
  }
}

float NrPipeline::FlowKeep(float frame_seconds, float stabilize_ms, bool fresh) {
  return 1.f - look::StabilizeRate(frame_seconds, fresh ? (stabilize_ms * CALIBRA_FLOW_TAU_SCALE_FRESH) : stabilize_ms);
}

bool NrPipeline::ClassicStyleCGroup(const nr::StageSlice& slice, uint32_t passes_run, const nr::Controls& controls) const {
  bool any_style_c = false;
  const uint32_t end = slice.first + passes_run;
  for (uint32_t index = slice.first; index < end; ++index) {
    const uint32_t style =
        (index > 0u && index - 1u < config_.later_controls.size() && config_.later_controls[index - 1u].has_value())
            ? config_.later_controls[index - 1u]->style
            : controls.style;
    if (style != 2u) continue;
    any_style_c = true;
    if (session_.PassNetwork(index) != nr::RecordedNetwork::LEGACY) return false;
  }
  return any_style_c;
}

look::ClassicLift NrPipeline::ClassicLiftOf(const nr::StageSlice& slice, uint32_t passes_run, const nr::Controls& controls) const {
  look::ClassicLift out;
  if (config_.shadow_layers == 0u) return out;
  for (uint32_t index = slice.first; index < slice.first + passes_run; ++index) {
    const bool own = (index > 0u && index - 1u < config_.later_controls.size() && config_.later_controls[index - 1u].has_value());
    const uint32_t style = (own ? config_.later_controls[index - 1u]->style : controls.style);
    if (style == 0u || session_.PassNetwork(index) != nr::RecordedNetwork::LEGACY) continue;
    ++out.layers;
    out.style_c = out.style_c || style == 2u;
  }
  return out;
}

NrPipeline::AfterNr NrPipeline::RecordAfterNr(ID3D12GraphicsCommandList* list, uint32_t slot, const color::EncodePass& encode,
                                              ID3D12Resource* nr_output, uint32_t passes_run, bool reduced, bool look_ready,
                                              color::Upsampling upsampling, const color::StabilizeMotion& motion, bool reset, bool fresh,
                                              bool classic, const look::ClassicLift& classic_lift, const std::optional<field_trace::Settings>& field,
                                              ID3D12Resource* person_control_mask) {
  if (set_->look.plan != LookPlan{}) {
    set_->look.last_use = slot_marks_[slot];
  }
  ID3D12Resource* const change = set_->intermediates.change.Get();
  const bool sunlit_ran = std::exchange(set_->look.sunlit_ran, false);
  const bool shape = (look_ready && set_->look.plan.shape);
  const bool bypass_shape = BypassLookShapeForFlow(config_, set_->look.plan, look_ready);
  const bool pointwise_shape = !field.has_value() && PointwiseLookShape(config_, set_->look.plan, look_ready);
  const bool skip_shape_passes = (bypass_shape || pointwise_shape);
  ID3D12Resource* const basis = ((shape && !skip_shape_passes) ? set_->look.basis.Get() : nullptr);
  // 1. NR's change field and, for the look, NR's input chroma κ_M.
  Transition(list, change, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (basis != nullptr) {
    Transition(list, basis, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  // A still holds the original FP16 input after one pass; later passes overwrite it through ping-pong.
  const color::ChangePass change_pass = {.encode = encode, .nr_output = nr_output, .change = change, .basis = basis,
                                         .model_input = (passes_run == 1u ? set_->intermediates.model_a.Get() : nullptr)};
  const bool changed = pointwise_shape
                           ? color_.RecordChangeShaped(list, slot, {.change = change_pass, .settings = config_.look.shape})
                           : color_.RecordChange(list, slot, change_pass);
  Transition(list, change, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (basis != nullptr) {
    Transition(list, basis, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  if (!changed) {
    if (field) {
      field_trace_.Discard();
    }
    return {.ok = false};
  }
  if (field) {
    const auto now = field_trace::Clock::now();
    static_cast<void>(field_trace_.Step(device_.Get(), list, change, timeline_, field, slot_marks_[slot], now));
  }
  AfterNr after = {.texture = change, .upsampling = (reduced ? std::optional{upsampling} : std::nullopt)};
  bool is_flow_history = false;
  if (shape) {
  const look::Atlas& atlas = set_->look.atlas;
  ID3D12Resource* shaped_change = change;
  if (!skip_shape_passes) {
    // 2. The pyramids. (Keep write_peaks = true so frozen t024_flow_shape_bypass sentinel remains valid;
    //    look_pyramid_cs reuses level-1 shared memory for peaks at minimal cost.)
    const look::Bands bands = look::MakeBands(config_.look.detail_radius, atlas.image.height, atlas.levels);
    ID3D12Resource* const gauss = set_->look.gauss.Get();
    ID3D12Resource* const peaks = set_->look.peaks.Get();
    Transition(list, gauss, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Transition(list, peaks, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool sunlit = (config_.shadow_hold && config_.shadow_full && !config_.skip_shadow_fix && set_->look.plan.protect
                         && look::HasExcessGain(config_.look.shape) && config_.look.shape.edit_strength > 1.f);
    color_.RecordPyramid(list, slot, {.change = change, .gauss = gauss, .peaks = peaks, .atlas = atlas, .sunlit = sunlit, .basis = basis,
                                      .sunlit_layers = config_.shadow_layers, .sunlit_classic = classic_lift,
                                      .sunlit_cut = (reset || !sunlit_ran), .sunlit_reset = !set_->look.sunlit_valid,
                                      .frame_seconds = config_.frame_seconds});
    set_->look.sunlit_valid = (set_->look.sunlit_valid || sunlit);
    set_->look.sunlit_ran = sunlit;
    Transition(list, gauss, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    Transition(list, peaks, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    // 3 & 4. Shape pass (with fused 5x5 excess protection into protect surface,
    //        avoiding both RecordProtect and read-write hazard on C).
    constexpr bool fast_tent = true;
    const bool protect_fused = set_->look.plan.protect;
    if (protect_fused) {
      ID3D12Resource* const protect = set_->look.protect.Get();
      Transition(list, protect, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const bool recorded = color_.RecordShape(list, slot,
                         {.change = change, .basis = basis, .gauss = gauss, .peaks = peaks, .history = nullptr, .detail = nullptr,
                          .protect = protect, .atlas = atlas, .bands = bands, .settings = config_.look.shape,
                          .sdr = color::IsSdr(encode.encoding), .fast_tent = fast_tent, .protect_fused = true,
                          .shadow_hold = config_.shadow_hold, .shadow_full = config_.shadow_full,
                          .skip_shadow_fix = config_.skip_shadow_fix});
      Transition(list, protect, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
      if (recorded) {
        shaped_change = protect;
        after.texture = protect;
      }
    } else {
      Transition(list, change, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      color_.RecordShape(list, slot,
                         {.change = change, .basis = basis, .gauss = gauss, .peaks = peaks, .history = nullptr, .detail = nullptr,
                          .protect = nullptr, .atlas = atlas, .bands = bands, .settings = config_.look.shape,
                          .sdr = color::IsSdr(encode.encoding), .fast_tent = fast_tent, .protect_fused = false});
      Transition(list, change, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    }
  }
  if (set_->look.plan.flow) {
    const uint32_t current = set_->look.current;
    const uint32_t previous = 1u - current;
    const color::FlowPass flow{
        .change = shaped_change, .previous = set_->look.flow[previous].Get(), .previous_motion = set_->look.flow_motion[previous].Get(),
        .current = set_->look.flow[current].Get(), .current_motion = set_->look.flow_motion[current].Get(),
        .image = atlas.image, .motion = motion,
        .keep = FlowKeep(config_.frame_seconds, config_.look.stabilize_ms, fresh),
        .detail = config_.look.stabilize_detail,
        .reset = (reset || !set_->look.history_valid || config_.frame_seconds > CALIBRA_FLOW_RESET_SECONDS),
        .fresh = fresh,
        .classic = classic,
    };
    Transition(list, flow.current, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Transition(list, flow.current_motion, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool recorded = color_.RecordFlow(list, slot, flow);
    Transition(list, flow.current, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    Transition(list, flow.current_motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    set_->look.history_valid = recorded;
    const bool calmed = (recorded && fresh && config_.style_c_calm != 0u && RecordCalm(list, slot, flow, change));
    set_->look.calm_valid = calmed;
    if (recorded) {
      after.texture = (calmed ? change : flow.current);
      is_flow_history = !calmed;
      set_->look.current = previous;
    }
  }
  }
  if (person_control_mask != nullptr && person_mask_ != nullptr &&
      (config_.person_keep_light > 0u || config_.person_keep_color > 0u ||
       config_.person_amount != 100u || config_.person_bright != 0.f)) {
    const nr::Size keep_size = {encode.width, encode.height};
    if (person_mask_->RecordKeep(
            list, slot,
            {.change = after.texture,
             .control_mask = person_control_mask,
             .size = keep_size,
             .keep_light = config_.person_keep_light,
             .keep_color = config_.person_keep_color,
             .amount = config_.person_amount,
             .bright = config_.person_bright,
             .mark = slot_marks_[slot]})) {
      after.restore_person_keep = is_flow_history;
      after.person_keep_size = keep_size;
    }
  }
  return after;
}

bool NrPipeline::EnsureCalm(nr::Size image) {
  if (!color_.CalmReady()) return false;
  if (set_->look.calm[0]) return true;
  std::array<Texture, 2> made;
  for (Texture& texture : made) {
    texture = CreateTexture(CalmTiles(image), DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ,
                            L"CaLibra look calm");
  }
  if (!made[0] || !made[1]) {
    if (!allocation_failure_logged_) {
      nr::Logf(nr::LogLevel::ERR, "could not allocate the {}x{} style C calm surfaces", CalmTiles(image).width, CalmTiles(image).height);
      allocation_failure_logged_ = true;
    }
    return false;
  }
  set_->look.calm = std::move(made);
  set_->look.calm_valid = false;
  set_->look.bytes += CalmBytes(image);
  return true;
}

bool NrPipeline::RecordCalm(ID3D12GraphicsCommandList* list, uint32_t slot, const color::FlowPass& flow, ID3D12Resource* output) {
  if (!EnsureCalm(flow.image)) return false;
  const uint32_t current = set_->look.current;  // flow's: the caller advances it after this
  ID3D12Resource* const tiles = set_->look.calm[current].Get();
  const color::CalmPass calm{
      .current = flow.current, .previous = flow.previous, .previous_tiles = set_->look.calm[1u - current].Get(),
      .tiles = tiles, .output = output, .image = flow.image, .motion = flow.motion,
      .strength = config_.look.shape.edit_strength, .frame_seconds = config_.frame_seconds,
      .reset = (flow.reset || !set_->look.calm_valid),
      .mode = (flow.classic ? 1u : config_.style_c_calm),
      .classic = flow.classic,
  };
  Transition(list, tiles, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const bool reduced = color_.RecordCalmReduce(list, slot, calm);
  Transition(list, tiles, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (!reduced) return false;
  Transition(list, output, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const bool applied = color_.RecordCalmApply(list, slot, calm);
  Transition(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  return applied;
}

void NrPipeline::RetireAdapt(StageSet* set) {
  auto& gpu = set->adapt;
  if (!gpu.blend) return;
  if (!timeline_.IsComplete(gpu.last_use)) timeline_.ReleaseAfter(gpu.last_use, [held = gpu] {});
  gpu = {};
  if (set->adaptive && !set->adaptive->IsClassic()) set->adaptive->control.pending = false;
}

nr::AdaptTwin NrPipeline::PrepareAdaptClassic(bool reset) {
  auto& gpu = set_->adapt;
  if (!gpu.classic_state) {
    if (force_adapt_classic_fail_ || !color_.EnsureAdaptClassic()) return {};
    const auto size = set_->intermediates.plan.sizes.canvas;
    const auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    AdaptSurfaces created;
    created.blend = CreateTexture(size, DXGI_FORMAT_R16G16B16A16_FLOAT, flags, COMPUTE_READ, L"CaLibra classic guard");
    for (Texture& grid : created.classic_grid) {
      grid = CreateTexture({24, 15}, DXGI_FORMAT_R32G32_FLOAT, flags, COMPUTE_READ, L"CaLibra classic grid");
    }
    created.classic_corr = CreateTexture({24, 15}, DXGI_FORMAT_R32G32_FLOAT, flags, COMPUTE_READ, L"CaLibra classic corr");
    created.classic_state = CreateTexture({24, 31}, DXGI_FORMAT_R32_FLOAT, flags, COMPUTE_READ, L"CaLibra classic state");
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                   .Width = uint64_t{CLASSIC_READBACK_SLOTS} * CLASSIC_READBACK_STRIDE,
                                   .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1},
                                   .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (!created.blend || !created.classic_grid[0] || !created.classic_grid[1] ||
        !created.classic_corr || !created.classic_state ||
        FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&created.classic_readback)))) {
      return {};
    }
    created.bytes = size.Pixels() * 8u + 65536u;
    gpu = std::move(created);
  }
  const bool first = !set_->adaptive;
  if (first) {
    set_->adaptive = std::make_unique<AdaptState>(AdaptState{.network = nr::RecordedNetwork::LEGACY});
  }
  auto& state = *set_->adaptive;
  auto& c = state.classic;

  // 1. Reclaim any previously discarded readback slots whose GPU copy has now completed.
  for (auto& slot : gpu.classic_slots) {
    if (slot.in_use && slot.consumed && timeline_.IsComplete(slot.mark)) {
      slot.in_use = false;
      slot.consumed = false;
    }
  }

  // 2. Consume completed readback reports strictly in issue order. Stale generations are discarded without
  //    overwriting any in-flight GPU memory.
  while (gpu.classic_order_size > 0u) {
    const uint32_t sidx = gpu.classic_order[gpu.classic_order_head];
    auto& slot = gpu.classic_slots[sidx];
    if (slot.generation != c.generation) {
      gpu.classic_order_head = (gpu.classic_order_head + 1u) % CLASSIC_READBACK_SLOTS;
      --gpu.classic_order_size;
      ++state.classic_ready_dropped;
      if (timeline_.IsComplete(slot.mark)) {
        slot.in_use = false;
        slot.consumed = false;
      } else {
        slot.consumed = true;
      }
      continue;
    }
    if (!timeline_.IsComplete(slot.mark)) break;
    void* mapped = nullptr;
    const SIZE_T offset = static_cast<SIZE_T>(sidx) * CLASSIC_READBACK_STRIDE;
    const D3D12_RANGE range{offset, offset + 4u * sizeof(float)};
    const D3D12_RANGE written{0, 0};
    if (FAILED(gpu.classic_readback->Map(0, &range, &mapped))) return {};
    float vals[4]{};
    std::memcpy(vals, static_cast<const std::byte*>(mapped) + offset, sizeof(vals));
    gpu.classic_readback->Unmap(0, &written);
    gpu.classic_order_head = (gpu.classic_order_head + 1u) % CLASSIC_READBACK_SLOTS;
    --gpu.classic_order_size;
    slot.in_use = false;
    slot.consumed = false;
    const bool is_alarm = std::isfinite(vals[0]) && vals[0] > 0.5f;
    const float hit_val = (std::isfinite(vals[1]) && vals[1] >= StyleCClassic::LINE) ? vals[1] : StyleCClassic::LINE;
    const float dev_val = std::isfinite(vals[2]) ? vals[2] : 0.f;
    state.classic_ready.push_back({
        .report = {.origin = slot.origin, .alarm = is_alarm ? std::optional<float>(hit_val) : std::nullopt, .dev = dev_val},
        .dev = dev_val,
    });
  }

  // 3. Advance the classic controller transactionally (rolled back if main evaluation fails to record).
  state.prev_classic = c;
  std::vector<StyleCClassic::Report> step_reports;
  step_reports.reserve(state.classic_ready.size());
  for (const auto& r : state.classic_ready) step_reports.push_back(r.report);
  const double dt = config_.frame_seconds > 0 ? config_.frame_seconds : 1. / 60.;
  const bool cut = reset && !state.classic_first_frame;
  state.classic_plan = c.Step(dt, cut, step_reports);

  // 4. Verify a free readback slot exists when a turn is due; never overwrite in-flight GPU memory
  //    and never let unguarded memory reach the screen.
  if (state.classic_plan.turn) {
    bool has_free = false;
    for (const auto& slot : gpu.classic_slots) {
      if (!slot.in_use) {
        has_free = true;
        break;
      }
    }
    if (!has_free) {
      c = state.prev_classic;
      const auto before_fb = c.mode;
      const uint64_t frame_fb = c.frame;
      c.Hold(std::nullopt);
      c.now += dt;
      ++c.frame;
      state.classic_plan = {
          .mode = StyleCClassic::Fresh,
          .before = before_fb,
          .reset = true,
          .turn = false,
          .new_generation = true,
          .recovered = false,
          .share = 1.f,
          .generation = c.generation,
          .frame = frame_fb,
          .fallback = StyleCClassic::FallbackReason::READBACK_FULL,
          .bad_alarm = std::nullopt,
          .dropped_reports = 0u,
      };
    }
  }
  state.classic_step_pending = true;
  gpu.last_use = slot_marks_[resolve_slot_];
  // One network a frame: the session never runs the twin besides the main pass here, it lets it take a turn.
  return {.reset = state.classic_plan.reset, .output = gpu.blend.Get(), .turn = state.classic_plan.turn};
}

nr::AdaptTwin NrPipeline::PrepareAdapt(bool reset) {
  const nr::RecordedNetwork network = session_.PassNetwork(adapt_first_);
  if (set_->adaptive && set_->adaptive->network != network) {
    RetireAdapt(set_);
    set_->adaptive.reset();
  }
  if (network == nr::RecordedNetwork::LEGACY) {
    return PrepareAdaptClassic(reset);
  }
  auto& gpu = set_->adapt;
  if (!gpu.twin) {
    if (!color_.EnsureAdapt()) return {};
    const auto size = set_->intermediates.plan.sizes.canvas;
    const auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    AdaptSurfaces created;
    created.twin = CreateTexture(size, DXGI_FORMAT_R16G16B16A16_FLOAT, flags, COMPUTE_READ, L"CaLibra fresh");
    created.blend = CreateTexture(size, DXGI_FORMAT_R16G16B16A16_FLOAT, flags, COMPUTE_READ, L"CaLibra blend");
    created.grid = CreateTexture({24, 15}, DXGI_FORMAT_R32_FLOAT, flags, COMPUTE_READ, L"CaLibra deviation");
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 15 * 256,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (!created.twin || !created.blend || !created.grid ||
        FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&created.readback)))) return {};
    created.bytes = size.Pixels() * 16u + 65536u;
    gpu = std::move(created);
  }
  const bool first = !set_->adaptive;
  if (first) {
    set_->adaptive = std::make_unique<AdaptState>(AdaptState{.network = network, .control = StyleCAdapt(StyleCAdapt::LightRule())});
  }
  auto& state = *set_->adaptive;
  auto& c = state.control;
  std::optional<float> value;
  if (gpu.busy && timeline_.IsComplete(gpu.sample)) {
    gpu.busy = false;
    if (!reset && c.pending) {
      void* mapped = nullptr;
      const D3D12_RANGE range{0, 15 * 256}, written{0, 0};
      if (FAILED(gpu.readback->Map(0, &range, &mapped))) return {};
      double sum = 0;
      for (unsigned y = 0; y < 15; ++y) {
        const auto* row = static_cast<const float*>(mapped) + y * 64;
        for (unsigned x = 0; x < 24; ++x) sum += row[x] * row[x];
      }
      gpu.readback->Unmap(0, &written);
      value = static_cast<float>(std::sqrt(sum / 360.));
      state.samples.push_back(*value);
    }
  }
  const auto before = c.mode;
  const double dt = config_.frame_seconds > 0 ? config_.frame_seconds : 1. / 60.;
  if (reset && !first) ++state.cuts;
  state.plan = c.Step(dt, reset && !first, value);
  if (gpu.busy && state.plan.sample) state.plan.sample = c.pending = false;
  if (first || (before != c.mode && c.mode == StyleCAdapt::Trial))
    nr::Logf(nr::LogLevel::INFO, "Style C adapt: hidden trial {} s", c.trial);
  if (before != c.mode && c.mode == StyleCAdapt::Memory) nr::Log(nr::LogLevel::INFO, "Style C adapt: memory shown");
  if (value && before != c.mode && (c.mode == StyleCAdapt::Fresh || c.mode == StyleCAdapt::FadeOut))
    nr::Logf(nr::LogLevel::INFO, "Style C adapt: surge {:.2f} ({}), fresh for {:.0f} s", *value,
             before == StyleCAdapt::Trial ? "hidden" : "visible", c.until - c.since);
  state.spent[c.mode] += dt;
  state.elapsed += dt;
  if (state.elapsed >= 10.) {
    auto& v = state.samples;
    std::ranges::sort(v);
    for (double& t : state.spent) t *= 100. / state.elapsed;
    const float median = v.empty() ? 0.f : .5f * (v[(v.size() - 1) / 2] + v[v.size() / 2]);
    nr::Logf(nr::LogLevel::INFO, "Style C adapt: median {:.3f} max {:.3f} trial {:.1f}% in {:.1f}% memory {:.1f}% out {:.1f}% fresh {:.1f}% samples {} visible {} cuts {}",
             median, v.empty() ? 0.f : v.back(), state.spent[0], state.spent[1], state.spent[2],
             state.spent[3], state.spent[4], v.size(), c.total_seen, state.cuts);
    v.clear();
    for (double& t : state.spent) t = 0;
    state.elapsed = 0;
    state.cuts = 0;
  }
  gpu.last_use = slot_marks_[resolve_slot_];
  return {state.plan.twin, state.plan.reset, gpu.twin.Get()};
}

void NrPipeline::RecordAdaptClassic(ID3D12GraphicsCommandList* list, uint32_t slot, nr::EvaluateResult& result) {
  auto& state = *set_->adaptive;
  const auto plan = state.classic_plan;
  auto& gpu = set_->adapt;
  const bool was_first = state.classic_first_frame;
  state.classic_first_frame = false;
  state.classic_step_pending = false;

  for (const auto& ready : state.classic_ready) state.samples.push_back(ready.dev);
  state.classic_ready.clear();
  state.dropped_reports += state.classic_ready_dropped + plan.dropped_reports;
  state.classic_ready_dropped = 0u;

  // Every mode takes the classic from-zero anti-flicker: the turns among the memory frames need it, and it only calms the rest further.
  result.fresh_ran = true;

  // F (Fresh) runs single-pass reset only; the three guard passes run only on T, I, M.
  if (plan.mode != StyleCClassic::Fresh) {
    ID3D12Resource* const previous = gpu.classic_grid[gpu.classic_current].Get();
    gpu.classic_current = 1u - gpu.classic_current;
    ID3D12Resource* const grid = gpu.classic_grid[gpu.classic_current].Get();
    const color::AdaptClassicPass pass{
        .size = set_->intermediates.plan.sizes.canvas,
        .input = set_->intermediates.model_a.Get(),
        .edit = result.output,
        .current_grid = grid,
        .previous_grid = previous,
        .corr_grid = gpu.classic_corr.Get(),
        .state = gpu.classic_state.Get(),
        .output = gpu.blend.Get(),
        .share = plan.share,
        .turn = plan.turn,
        .clear_latch = plan.new_generation,
    };

    // Pass 0: 24x15 grid reduction.
    Transition(list, grid, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordAdaptClassicGrid(list, slot, pass);
    Transition(list, grid, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);

    // Pass 1: single-group decide + correction + state latch.
    Transition(list, gpu.classic_corr.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Transition(list, gpu.classic_state.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordAdaptClassicDecide(list, slot, pass);
    Transition(list, gpu.classic_corr.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    Transition(list, gpu.classic_state.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    if (plan.turn) {
      Transition(list, gpu.classic_state.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
      // Issue readback into a free slot (guaranteed free by PrepareAdaptClassic).
      uint32_t rb_slot = CLASSIC_READBACK_SLOTS;
      for (uint32_t probe = 0u; probe < CLASSIC_READBACK_SLOTS; ++probe) {
        const uint32_t candidate = (gpu.classic_next_slot + probe) % CLASSIC_READBACK_SLOTS;
        if (!gpu.classic_slots[candidate].in_use) {
          rb_slot = candidate;
          gpu.classic_next_slot = (candidate + 1u) % CLASSIC_READBACK_SLOTS;
          break;
        }
      }
      if (rb_slot < CLASSIC_READBACK_SLOTS) {
        D3D12_TEXTURE_COPY_LOCATION dest{.pResource = gpu.classic_readback.Get(),
                                         .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        dest.PlacedFootprint.Offset = uint64_t{rb_slot} * CLASSIC_READBACK_STRIDE;
        dest.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 4u, 1u, 1u, 256u};
        const D3D12_TEXTURE_COPY_LOCATION src{.pResource = gpu.classic_state.Get(),
                                              .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_BOX row{0u, 0u, 0u, 4u, 1u, 1u};
        list->CopyTextureRegion(&dest, 0u, 0u, 0u, &src, &row);
        gpu.classic_slots[rb_slot] = {
            .mark = slot_marks_[slot],
            .generation = plan.generation,
            .origin = plan.frame,
            .in_use = true,
            .consumed = false,
        };
        if (gpu.classic_order_size < CLASSIC_READBACK_SLOTS) {
          gpu.classic_order[(gpu.classic_order_head + gpu.classic_order_size) % CLASSIC_READBACK_SLOTS] = rb_slot;
          ++gpu.classic_order_size;
        }
      }
      Transition(list, gpu.classic_state.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, COMPUTE_READ);
    }

    // Pass 2: pixel apply (cell-center bilinear correction in linear light).
    Transition(list, gpu.blend.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordAdaptClassicApply(list, slot, pass);
    Transition(list, gpu.blend.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    result.output = gpu.blend.Get();
  }

  // Event & periodic summary logging (never per-frame).
  const double dt = config_.frame_seconds > 0 ? config_.frame_seconds : 1. / 60.;
  auto& c = state.classic;
  ++state.total_frames;
  if (plan.turn) ++state.turn_frames;
  if (plan.recovered) ++state.recoveries;
  const char* fb_name = nullptr;
  switch (plan.fallback) {
    case StyleCClassic::FallbackReason::SURGE_HEAVY: ++state.heavy_hits; fb_name = "surge_heavy"; break;
    case StyleCClassic::FallbackReason::SURGE_MILD: ++state.mild_hits; fb_name = "surge_mild"; break;
    case StyleCClassic::FallbackReason::TIMEOUT: ++state.timeouts; fb_name = "timeout"; break;
    case StyleCClassic::FallbackReason::CUT: ++state.cuts; fb_name = "cut"; break;
    case StyleCClassic::FallbackReason::INSUFFICIENT_GOOD: ++state.insufficient_goods; fb_name = "insufficient_good"; break;
    case StyleCClassic::FallbackReason::READBACK_FULL: ++state.readback_fulls; fb_name = "readback_full"; break;
    case StyleCClassic::FallbackReason::NONE: break;
  }
  if (was_first || plan.recovered) {
    nr::Logf(nr::LogLevel::INFO, "Style C adapt [classic]: trial start (reason={}, recoveries={})",
             was_first ? "init" : "recovery", state.recoveries);
  }
  if (plan.before != StyleCClassic::Memory && plan.mode == StyleCClassic::Memory) {
    nr::Logf(nr::LogLevel::INFO, "Style C adapt [classic]: memory shown (recoveries={})", state.recoveries);
  }
  if (fb_name != nullptr) {
    nr::Logf(nr::LogLevel::INFO,
             "Style C adapt [classic]: fallback to fresh (reason={}, dev={:.3f}, hold={:.0f}s, strikes={})",
             fb_name, plan.bad_alarm.value_or(0.f), std::max(0.0, c.until - c.begin), c.strikes);
  }

  state.spent[plan.mode] += dt;
  state.elapsed += dt;
  if (state.elapsed >= 10.0) {
    auto& v = state.samples;
    std::ranges::sort(v);
    for (uint32_t m = 0u; m < 4u; ++m) state.spent[m] *= 100. / state.elapsed;
    const float median = v.empty() ? 0.f : .5f * (v[(v.size() - 1) / 2] + v[v.size() / 2]);
    nr::Logf(nr::LogLevel::INFO,
             "Style C adapt [classic]: median {:.3f} max {:.3f} trial {:.1f}% in {:.1f}% memory {:.1f}% fresh {:.1f}% "
             "turns {}/{} heavy {} mild {} cuts {} timeouts {} insuf {} rbfull {} recoveries {} dropped {}",
             median, v.empty() ? 0.f : v.back(), state.spent[0], state.spent[1], state.spent[2], state.spent[3],
             state.turn_frames, state.total_frames,
             state.heavy_hits, state.mild_hits, state.cuts, state.timeouts, state.insufficient_goods,
             state.readback_fulls, state.recoveries, state.dropped_reports);
    v.clear();
    for (double& t : state.spent) t = 0.0;
    state.elapsed = 0.0;
    state.turn_frames = 0u;
    state.total_frames = 0u;
    state.heavy_hits = 0u;
    state.mild_hits = 0u;
    state.cuts = 0u;
    state.timeouts = 0u;
    state.insufficient_goods = 0u;
    state.readback_fulls = 0u;
    state.dropped_reports = 0u;
  }
}

void NrPipeline::RecordAdapt(ID3D12GraphicsCommandList* list, uint32_t slot, nr::EvaluateResult& result) {
  if (set_->adaptive->IsClassic()) {
    RecordAdaptClassic(list, slot, result);
    return;
  }
  const auto plan = set_->adaptive->plan;
  auto& gpu = set_->adapt;
  result.fresh_ran = plan.fresh;
  const auto record = [&](ID3D12Resource* target, bool grid) {
    Transition(list, target, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordAdapt(list, slot, set_->intermediates.plan.sizes.canvas, set_->intermediates.model_a.Get(),
                       result.output, gpu.twin.Get(), target, plan.share, grid);
    Transition(list, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  };
  if (plan.sample) {
    record(gpu.grid.Get(), true);
    Transition(list, gpu.grid.Get(), COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dest{.pResource = gpu.readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dest.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 24, 15, 1, 256};
    const D3D12_TEXTURE_COPY_LOCATION src{.pResource = gpu.grid.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
    Transition(list, gpu.grid.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, COMPUTE_READ);
    gpu.busy = true;
    gpu.sample = gpu.last_use;
  }
  if (plan.twin && plan.share == 1.f) result.output = gpu.twin.Get();
  else if (plan.share > 0.f && plan.share < 1.f) {
    record(gpu.blend.Get(), false);
    result.output = gpu.blend.Get();
  }
}

nr::EvaluateResult NrPipeline::Evaluate(ID3D12GraphicsCommandList* list, uint32_t slot, nr::FrameInputs inputs,
                                        const nr::Controls& controls, const nr::StageSlice& slice, bool pipeline_reset, bool* blend_hint, bool dlss) {
  if (inputs.motion.resource == nullptr) {
    inputs.motion = {.resource = set_->intermediates.zero_motion.Get()};
    inputs.motion_scale_x = 1.f;
    inputs.motion_scale_y = 1.f;
  }
  inputs.reset_hint = set_->exposure_mode_reset.NrResetHint(pipeline_reset);
  // Passes 2..10's own controls, and their own strengths between passes.
  inputs.later_passes = config_.later_controls;
  inputs.resolver = this;
  resolve_slot_ = slot;
  layer_motion_ready_ = false;
  layer_mask_ready_ = false;
  layer_failed_this_frame_ = false;
  const bool want_layer_scale =
      (config_.later_layer_tier != LATER_LAYER_TIER_FULL && slice.first == 0u && slice.count > 1u);
  if (!want_layer_scale) {
    RetireLayer(set_);
    if (config_.later_layer_tier == LATER_LAYER_TIER_FULL) {
      set_->layer_fallback_reason.clear();
      set_->layer_logged_tier = 0u;
    }
  }
  if (set_->layer.control_mask && config_.person_mask == 0u && inputs.control_mask.resource == nullptr) {
    RetireLayerMask();
  }
  inputs.later_layer_scale = want_layer_scale;
  faces_ran_ = false;
  faces_first_ = slice.first;
  adapt_first_ = slice.first;
  if (config_.keep_faces.enabled && KeepFacesSupported()) {
    inputs.faces = {.wanted = true, .controls = FaceTwinControls(controls, config_.keep_faces.protection),
                    .surface_bytes = FaceSurfaceBytes(set_->intermediates.plan.sizes.canvas)};
    if (session_.FacesPaused(slice.stage)) {
      RetireFaces(set_);
    } else if (EnsureFaces(set_->intermediates.plan.sizes.canvas)) {
      inputs.faces.output = set_->faces.twin.Get();
      set_->faces.last_use = slot_marks_[slot];  // the Session may evaluate the twin into it even when no recombination follows
    }
  } else {
    RetireFaces(set_);
  }
  const uint64_t held = HeldBytes();  // allocated before the fit: charged as the chain's surfaces and credited as held
  inputs.adapt_wanted = dlss && config_.style_c_adapt && slice.first < nr::MAX_PASSES && !config_.keep_faces.enabled && inputs.style_c_mode_tracked &&
                        set_->look.plan.flow && config_.look.enabled && config_.look.stabilize == look::StabilizeMode::MOTION &&
                        (slice.first && config_.later_controls[slice.first - 1] ? *config_.later_controls[slice.first - 1] : controls).style == 2u;
  nr::EvaluateResult evaluated = session_.Evaluate(
      list,
      {.a = set_->intermediates.model_a.Get(), .b = set_->intermediates.model_b.Get(), .size = set_->intermediates.plan.sizes.canvas,
       .surface_bytes = held, .held_intermediate_bytes = held},
      inputs, controls, slice);
  if (!evaluated.output) {
    for (auto& hist : set_->layer.history) hist.valid = false;
    if (set_->adaptive) {
      if (set_->adaptive->IsClassic()) {
        if (set_->adaptive->classic_step_pending) {
          set_->adaptive->classic = set_->adaptive->prev_classic;
          set_->adaptive->classic_step_pending = false;
        }
      } else if (set_->adaptive->plan.sample && !set_->adapt.busy) {
        // An unsuccessful main evaluation never records the scheduled readback.
        set_->adaptive->control.pending = false;
      }
    }
  }
  if (evaluated.output != nullptr) {
    if (inputs.adapt_wanted && session_.Adaptive(slice.stage)) {
      RecordAdapt(list, slot, evaluated);
    } else if (set_->adaptive) {
      RetireAdapt(set_);
      set_->adaptive.reset();
    }
    set_->intermediates.reset_pending = false;  // only a frame that ran NR pays off the owed reset
    if (evaluated.style_c_mode_switched) {
      set_->look.history_valid = false;
    }
    const bool sent = set_->exposure_mode_reset.OnNrOutput(pipeline_reset);
    if (sent && blend_hint) *blend_hint = true;
    if (sent && nr::IsLogEnabled(nr::LogLevel::TRACE)) {
      nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: Blend NR reset hint sent (group {}, blend {}, passes {})",
               set_ - sets_.data(), set_->exposure_mode_reset.Blend(), evaluated.passes_run);
    }
  }
  if (evaluated.output != nullptr && faces_ran_ && config_.keep_faces.show_mask) {
    // Show the face mask: the mask tinted into NR's result, which the change field and the decode then carry to the image.
    Transition(list, evaluated.output, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordFacesShow(list, slot, evaluated.output, set_->faces.twin.Get(), set_->intermediates.plan.sizes.canvas);
    Transition(list, evaluated.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  }
  return evaluated;
}

void NrPipeline::NoteEncoding(color::Encoding encoding, float input_scale) {
  // NR's history belongs to one encoding and input scale; a change starts it afresh.
  if (encoding != set_->intermediates.encoding || input_scale != set_->intermediates.input_scale) {
    set_->intermediates.encoding = encoding;
    set_->intermediates.input_scale = input_scale;
    set_->intermediates.reset_pending = true;
  }
}

void NrPipeline::CommitSlot(uint32_t slot) {
  // The GPU reads this slot's descriptors, and the intermediates, until this recording completes: the
  // current frame, and the token an After-DLSS caller issued before recording.
  slot_marks_[slot] = timeline_.MarkNow();
  set_->intermediates.last_use = slot_marks_[slot];
  next_slot_ = (slot + 1u) % color::ColorPipeline::RING_SLOTS;
}

bool NrPipeline::Encode(ID3D12GraphicsCommandList* list, uint32_t slot, color::EncodePass pass) {
  ID3D12Resource* const model_a = set_->intermediates.model_a.Get();
  ID3D12Resource* const zero_motion = set_->intermediates.zero_motion.Get();
  const bool clear_motion = set_->intermediates.motion_needs_clear;
  Transition(list, model_a, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (clear_motion) {
    Transition(list, zero_motion, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  pass.model = model_a;
  pass.motion = (clear_motion ? zero_motion : nullptr);
  const bool encoded = color_.RecordEncode(list, slot, pass);
  Transition(list, model_a, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (clear_motion) {
    Transition(list, zero_motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    if (encoded) {
      set_->intermediates.motion_needs_clear = false;
    }
  }
  return encoded;
}

PipelineResult NrPipeline::RecordPresent(ID3D12GraphicsCommandList* list, const PresentTarget& target,
                                         const nr::Controls& controls, bool reset_hint, const WorkLayout& layout, const ChainPart& part) {
  if (session_.State() != nr::SessionState::ACTIVE) return {.reason = nr::SkipReason::INACTIVE};
  if (list == nullptr || target.resource == nullptr || part.set >= STAGE_SETS) return {.reason = nr::SkipReason::INVALID_INPUT};
  set_ = &sets_[part.set];
  const D3D12_RESOURCE_DESC description = target.resource->GetDesc();
  const std::optional<color::FormatInfo> format = color::DescribeFormat(description.Format);
  if (!format) return {.reason = nr::SkipReason::UNSUPPORTED_FORMAT};
  // Never run NR on a frame whose result could not be written back.
  if (!color_.HasDecodePipeline(format->target_view_format)) return {.reason = nr::SkipReason::NO_TARGET_PIPELINE};
  const uint64_t frame = timeline_.CurrentFrame();
  if (frame == last_present_frame_) return {.reason = nr::SkipReason::ALREADY_RAN};
  const uint32_t slot = next_slot_;
  if (!timeline_.IsComplete(slot_marks_[slot])) return {.reason = nr::SkipReason::DESCRIPTORS_BUSY};
  const nr::Size size = {static_cast<uint32_t>(description.Width), description.Height};
  const WorkLayout work = ResolveLayout(layout, size);
  if (const nr::SkipReason problem = EnsureIntermediates({
          .sizes = {.output = size, .image = work.image, .canvas = work.canvas},
          .copy_format = format->copy_format,
          .source_bytes_per_pixel = format->bytes_per_pixel,
          .kind = TargetKind::PRESENT,
      });
      problem != nr::SkipReason::NONE) {
    return {.reason = problem};
  }
  last_present_frame_ = frame;
  const bool reduced = (work.image != size);
  const bool look_ready = EnsureLook(LookPlanFor(work.image));  // before the fit, like the set
  CommitSlot(slot);
  const float input_scale = color::InputScale(target.encoding, target.diffuse_white_nits, config_.fixes.linear_unit_nits);
  NoteEncoding(target.encoding, input_scale);
  const uint32_t options = ShaderOptions(config_.fixes);
  // The Present path never has the game's own exposure.
  NoteMeterBasis(part.slice.stage, target.encoding, input_scale);
  const ExposureChoice exposure = ChooseExposure(target.encoding, nullptr, 1.f, false);
  ID3D12Resource* const source_copy = set_->intermediates.source_copy.Get();
  // The copy of the game's motion vectors made for this very frame, when
  // there is one, from the slot the frame it was made for selects (PresentMotionSlotOf).
  nr::FrameInputs inputs = {.ui_correction = config_.present_ui_correction, .reset_hint = reset_hint,
                            .style_c_mode_tracked = false};
  MotionSource motion_source = MotionSource::NONE;
  std::array<uint64_t, MOTION_COPY_SLOTS> copy_frames = {};
  for (size_t index = 0u; index < MOTION_COPY_SLOTS; ++index) {
    copy_frames[index] = (motion_copies_.textures[index] ? motion_copies_.frames[index] : 0u);
  }
  const PresentMotionPick pick = PickPresentMotion(copy_frames, frame);
  if (pick.slot) {
    // This frame's copy, else the newest at most PRESENT_MOTION_MAX_AGE frames older: still DLSS's vectors, so no provider switch.
    const size_t copy = *pick.slot;
    inputs.motion = {.resource = motion_copies_.textures[copy].Get()};  // full subrect, scale (1, 1)
    motion_copies_.last_use[copy] = slot_marks_[slot];
    motion_source = MotionSource::PRESENT_COPY;
  } else if (target.dlss_motion.resource != nullptr && target.dlss_motion_raw) {
    // Direct3D 11's ring slot holds DLSS's raw vectors (its rect the evaluate's region, at (0, 0)). They go through the motion
    // copy here, at the region's size with MV.Scale x MotionScale applied, as the Direct3D 12 copy above was made, so every Present source is filtered.
    if (const nr::BoundResource converted =
            ConvertDlssMotion(list, slot, target.dlss_motion, target.dlss_motion_scale_x, target.dlss_motion_scale_y, target.dlss_motion_flip);
        converted.resource != nullptr) {
      inputs.motion = converted;  // full subrect, scale (1, 1)
      motion_source = MotionSource::PRESENT_COPY;
    }
  } else if (target.dlss_motion.resource != nullptr) {
    // The Vulkan bridge's copy of DLSS's vectors, in the motion region's own pixels (the scale was applied by the copy): the full subrect and a
    // scale of (1, 1), as the copy of the Direct3D 12 path above.
    inputs.motion = target.dlss_motion;
    motion_source = MotionSource::PRESENT_COPY;
  } else if (target.launchpad_motion.resource != nullptr) {
    if (const nr::BoundResource converted =
            ConvertLaunchpadMotion(list, slot, target.launchpad_motion, target.motion_scale_x, target.motion_scale_y, work);
        converted.resource != nullptr) {
      inputs.motion = converted;
      motion_source = MotionSource::LAUNCHPAD;
    }
  }
  if (motion_source != MotionSource::LAUNCHPAD && launchpad_motion_.texture) {
    RetireLaunchpadMotion();  // Launchpad's vectors stopped coming: its copy goes, behind the recordings that used it
  }
  if (motion_copies_.textures[0] || present_motion_counters_.evaluates != 0u) {
    PresentMotionCounters& counters = present_motion_counters_;
    ++counters.presents;
    if (!pick.slot) {
      ++counters.missed;
    } else if (pick.age == 0u) {
      ++counters.own;
    } else {
      ++counters.older;
    }
    counters.age_max = std::max(counters.age_max, pick.age);
    counters.resets += (inputs.reset_hint || motion_source != set_->present_motion ? 1u : 0u);
    const auto now = std::chrono::steady_clock::now();
    if (counters.since == std::chrono::steady_clock::time_point{}) {
      counters.since = now;
    } else if (now - counters.since >= std::chrono::seconds(1)) {
      nr::Logf(nr::LogLevel::TRACE, "Direct3D 12: Present motion: {} copy attempts for {} presents; {} copies, skipped {} (input) {} (ring slot) {} (slot's last use); presents bound {} own, {} older, {} none; max copy age {}, max GPU lag {}; {} pipeline reset hints; latest jitter correction {} x {} px",
               counters.evaluates, counters.presents, counters.copies, counters.skipped_input, counters.skipped_ring, counters.skipped_slot,
               counters.own, counters.older, counters.missed, counters.age_max, counters.lag_max, counters.resets, counters.offset_x, counters.offset_y);
      counters = {.since = now};
    }
  }
  inputs.reset_hint = (inputs.reset_hint || motion_source != set_->present_motion);  // a provider switch
  const bool pipeline_reset = SyncPipelineReset(inputs.reset_hint);
  set_->present_motion = motion_source;
  // 1. Source copy ← target.
  Transition(list, source_copy, PIXEL_AND_COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyResource(source_copy, target.resource);
  Transition(list, source_copy, D3D12_RESOURCE_STATE_COPY_DEST, PIXEL_AND_COMPUTE_READ);
  const nr::Rect copied = {.x = 0u, .y = 0u, .width = size.width, .height = size.height};
  if (exposure.metered || exposure.probe) {
    RecordMeter(list, slot,
                {.source = source_copy, .source_view_format = format->source_view_format, .region = copied, .encoding = target.encoding,
                 .primaries = (options & color::shader_options::PRIMARIES_MASK), .input_scale = input_scale},
                exposure);
  }
  // 2. Encode into A, resampled to the work image.
  const color::EncodePass encode = {
      .source = source_copy,
      .source_view_format = format->source_view_format,
      .width = work.image.width,
      .height = work.image.height,
      .encoding = target.encoding,
      .input_scale = input_scale,
      .exposure = exposure.texture,
      .exposure_factor = exposure.factor,
      .region = copied,
      .canvas = work.canvas,
      .options = options,
  };
  if (!Encode(list, slot, encode)) return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED, .motion_source = motion_source};
  // 3. NR.
  const nr::EvaluateResult evaluated = Evaluate(list, slot, inputs, controls, part.slice, pipeline_reset);
  if (evaluated.output == nullptr) {
    return {.recorded = true, .reason = evaluated.reason, .from_session = nr::SessionWroteMessage(evaluated.reason),
            .motion_source = motion_source};
  }
  // 4. The change field and optional look stage. The Present
  //    copy is in its own pixels with the full rect: scale (1, 1).
  const bool classic_c = evaluated.fresh_ran && ClassicStyleCGroup(part.slice, evaluated.passes_run, controls);
  const AfterNr after = RecordAfterNr(list, slot, encode, evaluated.output, evaluated.passes_run, reduced, look_ready, work.upsampling,
                                      StabilizeMotionOf(inputs.motion, inputs.motion_scale_x, inputs.motion_scale_y), pipeline_reset,
                                      evaluated.fresh_ran, classic_c, ClassicLiftOf(part.slice, evaluated.passes_run, controls));
  if (!after.ok) {
    return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED, .motion_source = motion_source};
  }
  // 5. The decode or compose through an RTV.
  Transition(list, after.texture, COMPUTE_READ, PIXEL_AND_COMPUTE_READ);
  Transition(list, target.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
  const bool decoded = color_.RecordDecode(
      list, slot,
      {.source = source_copy, .source_view_format = format->source_view_format, .nr_output = after.texture,
       .target = target.resource, .target_view_format = format->target_view_format,
       .target_view_srgb = format->target_view_srgb, .width = size.width, .height = size.height,
       .encoding = target.encoding, .input_scale = input_scale, .transfer_strength = target.transfer_strength,
       .color_strength = target.color_strength, .exposure = exposure.texture, .exposure_factor = exposure.factor,
       .upsampling = after.upsampling, .options = options | DecodeSplitOptions(config_.fixes, size.width), .chroma_clamp = config_.fixes.chroma_clamp,
       .mask = BoundMask(slot), .mask_view_format = mask_.view_format,
       .clarity = static_cast<float>(config_.clarity) / 100.f});
  Transition(list, target.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(list, after.texture, PIXEL_AND_COMPUTE_READ, COMPUTE_READ);
  if (!decoded) return {.recorded = true, .reason = nr::SkipReason::NO_TARGET_PIPELINE, .motion_source = motion_source};
  return {.recorded = true, .nr_applied = true, .passes_run = evaluated.passes_run, .reason = evaluated.reason,
          .from_session = nr::SessionWroteMessage(evaluated.reason), .motion_source = motion_source};
}

PipelineResult NrPipeline::RecordUav(ID3D12GraphicsCommandList* list, const UavTarget& target,
                                     const nr::FrameInputs& inputs, const nr::Controls& controls, const WorkLayout& layout,
                                     const ChainPart& part) {
  if (part.native_after_dlss) {
    observed_person_depth_ = ObservePersonDepth(target.depth.resource, target.depth.region);
  }
  if (session_.State() != nr::SessionState::ACTIVE) return {.reason = nr::SkipReason::INACTIVE};
  if (list == nullptr || target.resource == nullptr || part.set >= STAGE_SETS) return {.reason = nr::SkipReason::INVALID_INPUT};
  set_ = &sets_[part.set];
  const D3D12_RESOURCE_DESC description = target.resource->GetDesc();
  const std::optional<color::UavFormatInfo> format = color::DescribeUavFormat(description.Format);
  // For UAV targets: without typed UAV stores the decode could not write NR's result back.
  if (!format || !color_.SupportsTypedUavStore(format->uav_format)) return {.reason = nr::SkipReason::UNSUPPORTED_FORMAT};
  nr::Rect region = target.region;
  if (region.width == 0u && region.height == 0u) {
    region = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(description.Width), .height = description.Height};
  }
  const nr::Size size = {region.width, region.height};
  if (size.Empty() || uint64_t{region.x} + region.width > description.Width
      || uint64_t{region.y} + region.height > description.Height) {
    return {.reason = nr::SkipReason::INVALID_INPUT};
  }
  const uint32_t slot = next_slot_;
  if (!timeline_.IsComplete(slot_marks_[slot])) return {.reason = nr::SkipReason::DESCRIPTORS_BUSY};
  const WorkLayout work = ResolveLayout(layout, size);
  if (const nr::SkipReason problem = EnsureIntermediates({
          .sizes = {.output = size, .image = work.image, .canvas = work.canvas},
          .copy_format = format->copy_format,
          .source_bytes_per_pixel = format->bytes_per_pixel,
          .kind = TargetKind::UAV,
      });
      problem != nr::SkipReason::NONE) {
    return {.reason = problem};
  }
  const bool reduced = (work.image != size);
  const bool look_ready = EnsureLook(LookPlanFor(work.image));  // before the fit, like the set
  CommitSlot(slot);
  const float input_scale = color::InputScale(target.encoding, target.diffuse_white_nits, config_.fixes.linear_unit_nits);
  NoteEncoding(target.encoding, input_scale);
  const uint32_t options = ShaderOptions(config_.fixes);
  NoteMeterBasis(part.slice.stage, target.encoding, input_scale);
  const ExposureChoice exposure = ChooseExposure(target.encoding, target.exposure, target.exposure_factor, target.has_exposure_factor);
  ID3D12Resource* const source_copy = set_->intermediates.source_copy.Get();
  const MotionSource motion_source = (inputs.motion.resource != nullptr ? MotionSource::DIRECT : MotionSource::NONE);

  // 1. Source copy ← the region. DLSS leaves its Output in UNORDERED_ACCESS, and so does CaLibra.
  Transition(list, target.resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(list, source_copy, COMPUTE_READ, D3D12_RESOURCE_STATE_COPY_DEST);
  const D3D12_TEXTURE_COPY_LOCATION destination = {
      .pResource = source_copy, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
  const D3D12_TEXTURE_COPY_LOCATION origin = {
      .pResource = target.resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0u};
  const D3D12_BOX box = {.left = region.x, .top = region.y, .front = 0u, .right = region.x + region.width,
                         .bottom = region.y + region.height, .back = 1u};
  list->CopyTextureRegion(&destination, 0u, 0u, 0u, &origin, &box);
  Transition(list, source_copy, D3D12_RESOURCE_STATE_COPY_DEST, COMPUTE_READ);
  Transition(list, target.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const nr::Rect copied = {.x = 0u, .y = 0u, .width = size.width, .height = size.height};
  const bool pipeline_reset = SyncPipelineReset(inputs.reset_hint);
  if (exposure.metered || exposure.probe) {
    RecordMeter(list, slot,
                {.source = source_copy, .source_view_format = format->source_view_format, .region = copied, .encoding = target.encoding,
                 .primaries = (options & color::shader_options::PRIMARIES_MASK), .input_scale = input_scale},
                exposure);
  }
  // 2. Encode into A with the game's exposure, resampled to the work image.
  const color::EncodePass encode = {
      .source = source_copy,
      .source_view_format = format->source_view_format,
      .width = work.image.width,
      .height = work.image.height,
      .encoding = target.encoding,
      .input_scale = input_scale,
      .exposure = exposure.texture,
      .exposure_factor = exposure.factor,
      .region = copied,
      .canvas = work.canvas,
      .options = options,
  };
  if (!Encode(list, slot, encode)) return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED, .motion_source = motion_source};
  // 3. The NR passes, with the game's motion vectors bound in place.
  if (part.set == 0u && set_->exposure_mode_reset.NrResetHint(pipeline_reset)) {
    if (field_trace_.HasBuffer()) {
      field_trace_.Discard();  // includes the local blend reset, before Evaluate pays it off
    }
  }
  ID3D12Resource* person_control_mask = nullptr;
  nr::FrameInputs eval_inputs = inputs;
  const PersonTable* const active_proc_table =
      person_table_override_for_test_ ? person_table_override_for_test_ : ProcessPersonTable();
  const PersonTable* const proc_table = config_.person_mask != 0u && config_.person_table ? active_proc_table : nullptr;
  const PersonSourceKind person_source =
      ResolvePersonSource(proc_table, config_.person_table, config_.person_ids, config_.person_pick.active);
  const bool run_person_mask = (config_.person_mask != 0u) &&
                               (person_source != PersonSourceKind::NONE || force_legacy_person_for_test_);
  if (part.native_after_dlss) {
    if (run_person_mask && !person_mask_requested_ && person_mask_) person_mask_->ResetFailedBuild();
    person_mask_requested_ = run_person_mask;
    person_mask_core_only_ = person_source == PersonSourceKind::USER_IDS ||
                             (person_source == PersonSourceKind::TABLE && config_.person_mask == 2u);
  }
  if (!run_person_mask) {
    person_blocked_by_faces_logged_ = false;
    if (person_mask_) {
      person_mask_->RetireSurfaces();
    }
  } else if (config_.keep_faces.enabled) {
    if (person_mask_) {
      person_mask_->RetireSurfaces();
    }
    if (!person_blocked_by_faces_logged_) {
      person_blocked_by_faces_logged_ = true;
      nr::Log(nr::LogLevel::INFO, "PersonMask: skipped while KeepFaces is enabled");
    }
  } else if (part.native_after_dlss) {
    person_blocked_by_faces_logged_ = false;
    const PersonTable* const active_table = (person_source == PersonSourceKind::TABLE) ? proc_table : nullptr;
    const PersonIdList active_user_ids = (person_source == PersonSourceKind::USER_IDS) ? config_.person_ids : PersonIdList{};
    if (!person_mask_) {
      person_mask_ = std::make_unique<PersonMask>(device_.Get(), timeline_);
    }
    ID3D12Resource* const person_motion =
        (inputs.motion.resource != nullptr && inputs.motion.resource != set_->intermediates.zero_motion.Get())
            ? inputs.motion.resource
            : nullptr;
    person_control_mask = person_mask_->RecordMask(
        list, slot,
        {.depth = target.depth.resource,
         .depth_region = target.depth.region,
         .motion = person_motion,
         .motion_region = inputs.motion.rect,
         .motion_scale_x = inputs.motion_scale_x,
         .motion_scale_y = inputs.motion_scale_y,
         .canvas = work.canvas,
         .jitter_x = target.depth.jitter_x,
         .jitter_y = target.depth.jitter_y,
         .depth_inverted = target.depth.inverted,
         .reset = pipeline_reset,
         .frame_seconds = config_.frame_seconds,
         .mode = config_.person_mask,
         .table = active_table,
         .user_ids = active_user_ids,
         .detail = config_.person_detail,
         .light = config_.person_light,
         .mark = slot_marks_[slot]});
    if (person_control_mask != nullptr) {
      eval_inputs.control_mask = {.resource = person_control_mask, .rect = {0u, 0u, work.canvas.width, work.canvas.height}};
    }
  } else if (person_mask_) {
    person_mask_->NoteSkipped();
  }
  bool blend_hint = false;
  const nr::EvaluateResult evaluated = Evaluate(list, slot, eval_inputs, controls, part.slice, pipeline_reset, &blend_hint, part.native_after_dlss);
  std::optional<field_trace::Settings> field;
  const bool trace_on = part.native_after_dlss && nr::IsLogEnabled(nr::LogLevel::TRACE);
  if (evaluated.output != nullptr && CanSampleField(part, evaluated.passes_run, config_.keep_faces.enabled,
                                                 set_->exposure_report.use, trace_on) && field_trace::ValidSize(work.image)) {
    // Native evaluate and DropTokens share the add-on lock. Any intervening drop makes the pending copy uncertain.
    field = part.FieldSettings(work.image, controls.style, set_->exposure_mode_reset.Blend());
    // Evaluate substitutes zero motion in its private copy only. Keep the original game parameters here.
    const auto event = field_trace_.Observe(*field, evaluated.last_main_reset, pipeline_reset, blend_hint,
        field_trace::GameFactor(target.has_exposure_factor, target.exposure != nullptr, target.exposure_factor),
        field_trace::MotionOf(inputs.motion, inputs.motion_scale_x, inputs.motion_scale_y));
    if (event && trace_on) {
      try {
        nr::Log(nr::LogLevel::TRACE, field_trace::Format(*event));
      } catch (const std::bad_alloc&) {
        // The aggregate count survives even if the individual event could not be logged.
      }
    }
  } else if (part.set == 0u) {
    field_trace_.Retire(timeline_);
  }
  if (evaluated.output == nullptr) {
    return {.recorded = true, .reason = evaluated.reason, .from_session = nr::SessionWroteMessage(evaluated.reason),
            .motion_source = motion_source, .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  if (config_.frame_capture != 0u || frame_capture_.Active()) {
    const bool meter_ran = (exposure.metered || exposure.probe) && set_->exposure.state != nullptr;
    frame_capture_.ObserveAndRecord(
        list,
        {
            .capture_frames = config_.frame_capture,
            .state_dir = config_.frame_capture_dir,
            .native_after_dlss = part.native_after_dlss,
            .set = part.set,
            .slice_first = part.slice.first,
            .passes_run = evaluated.passes_run,
            .pipeline_reset = pipeline_reset,
            .last_main_reset = evaluated.last_main_reset,
            .blend_hint = blend_hint,
            .mark = slot_marks_[slot],
            .source_copy = source_copy,
            .source_view_format = format->source_view_format,
            .source_raw_format = description.Format,
            .source_size = size,
            .source_region = region,
            .motion = inputs.motion,
            .motion_scale_x = inputs.motion_scale_x,
            .motion_scale_y = inputs.motion_scale_y,
            .depth_inverted = (inputs.depth_inverted != 0),
            .meter_state = (meter_ran ? set_->exposure.state.Get() : nullptr),
            .model_a = set_->intermediates.model_a.Get(),
            .nr_output = evaluated.output,
            .work_size = work.image,
            .canvas_size = work.canvas,
            .encoding = target.encoding,
            .primaries = color::ResolvePrimaries(config_.fixes.primaries, target.encoding),
            .input_scale = input_scale,
            .diffuse_white_nits = target.diffuse_white_nits,
            .linear_unit_nits = config_.fixes.linear_unit_nits,
            .shader_options = options,
            .exposure_factor = target.exposure_factor,
            .has_exposure_factor = target.has_exposure_factor,
            .has_exposure_texture = (target.exposure != nullptr),
            .effective_exposure_factor = exposure.factor,
            .exposure_metered = exposure.metered,
            .exposure_probe = exposure.probe,
            .game_weight = exposure.game_weight,
            .input_exposure_mode = config_.fixes.input_exposure,
            .auto_exposure_mode = config_.fixes.auto_mode,
            .auto_exposure_blend = config_.fixes.auto_blend,
            .exposure_use = set_->exposure_report.use,
            .smooth_adapt = config_.fixes.smooth_adapt,
            .adapt_brighter = config_.fixes.adapt_brighter,
            .adapt_darker = config_.fixes.adapt_darker,
            .frame_seconds = config_.frame_seconds,
            .controls = controls,
            .session = &session_,
            .edit_strength = config_.look.shape.edit_strength,
            .look_enabled = config_.look.enabled,
            .transfer_strength = target.transfer_strength,
            .color_strength = target.color_strength,
            .stabilize_mode = config_.look.stabilize,
            .stabilize_ms = config_.look.stabilize_ms,
            .stabilize_detail = config_.look.stabilize_detail,
        });
  }
  if (part.native_after_dlss && part.set == 0u && part.slice.first == 0u &&
      (config_.person_capture_nonce != last_person_capture_nonce_.value_or(config_.person_capture_nonce) ||
       frame_capture_.PersonActive())) {
    if (!person_mask_) {
      person_mask_ = std::make_unique<PersonMask>(device_.Get(), timeline_);
    }
    if (person_mask_->EnsureReady({}, {}, true)) {
      const PersonCaptureCopyResult cap = person_mask_->RecordCaptureCopy(
          list, slot, target.depth.resource, target.depth.region, slot_marks_[slot]);
      ID3D12Resource* const mask_r8 = (person_control_mask != nullptr) ? person_mask_->MaskR8Tex() : nullptr;
      frame_capture_.ObserveAndRecordPerson(
          list,
          {
              .trigger_nonce = config_.person_capture_nonce,
              .state_dir = config_.frame_capture_dir,
              .native_after_dlss = part.native_after_dlss,
              .set = part.set,
              .slice_first = part.slice.first,
              .mark = slot_marks_[slot],
              .source_copy = source_copy,
              .source_view_format = format->source_view_format,
              .source_raw_format = description.Format,
              .source_size = size,
              .source_region = region,
              .motion = inputs.motion,
              .motion_scale_x = inputs.motion_scale_x,
              .motion_scale_y = inputs.motion_scale_y,
              .depth_r32f = cap.depth_r32f,
              .stencil_r8 = cap.stencil_r8,
              .depth_size = cap.depth_size,
              .depth_region = cap.depth_region,
              .depth_raw_format = cap.raw_format,
              .depth_view_format = cap.depth_view_format,
              .stencil_view_format = cap.stencil_view_format,
              .depth_inverted = target.depth.inverted,
              .jitter_x = target.depth.jitter_x,
              .jitter_y = target.depth.jitter_y,
              .mask_r8 = mask_r8,
              .mask_size = (mask_r8 != nullptr ? work.canvas : nr::Size{}),
              .work_size = work.image,
              .canvas_size = work.canvas,
              .encoding = target.encoding,
              .primaries = color::ResolvePrimaries(config_.fixes.primaries, target.encoding),
              .input_scale = input_scale,
              .frame_seconds = config_.frame_seconds,
              .pipeline_reset = pipeline_reset,
              .controls = controls,
              .session = &session_,
              .person_mask = config_.person_mask,
              .person_detail = config_.person_detail,
              .person_light = config_.person_light,
              .person_keep_light = config_.person_keep_light,
              .person_keep_color = config_.person_keep_color,
              .person_show = config_.person_show,
              .keep_faces_enabled = config_.keep_faces.enabled,
          });
      last_person_capture_nonce_ = config_.person_capture_nonce;
      if (!frame_capture_.PersonActive()) {
        person_mask_->RetireCaptureSurfaces();
      }
    }
  }
  // 4. The change field and optional look stage.
  const bool classic_c = evaluated.fresh_ran && ClassicStyleCGroup(part.slice, evaluated.passes_run, controls);
  const AfterNr after = RecordAfterNr(list, slot, encode, evaluated.output, evaluated.passes_run, reduced, look_ready, work.upsampling,
                                      StabilizeMotionOf(inputs.motion, inputs.motion_scale_x, inputs.motion_scale_y), pipeline_reset,
                                      evaluated.fresh_ran, classic_c, ClassicLiftOf(part.slice, evaluated.passes_run, controls), field,
                                      person_control_mask);
  if (!after.ok) {
    return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED, .motion_source = motion_source,
            .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  ID3D12Resource* decode_mask = BoundMask(slot);
  DXGI_FORMAT decode_mask_format = mask_.view_format;
  if (person_control_mask != nullptr) {
    if (auto* combined = person_mask_->RecordBackground(list, slot, config_.person_back_amount, decode_mask, decode_mask_format)) {
      decode_mask = combined;
      decode_mask_format = DXGI_FORMAT_R8_UNORM;
    }
  }
  // 5. The compute decode into the region, then a UAV barrier so the game's next reads see NR's result.
  const bool decoded = color_.RecordComputeDecode(
      list, slot,
      {.source = source_copy, .source_view_format = format->source_view_format, .nr_output = after.texture,
       .target = target.resource, .target_uav_format = format->uav_format, .origin_x = region.x, .origin_y = region.y,
       .width = size.width, .height = size.height, .encoding = target.encoding, .input_scale = input_scale,
       .transfer_strength = target.transfer_strength, .color_strength = target.color_strength,
       .exposure = exposure.texture, .exposure_factor = exposure.factor, .source_x = 0u, .source_y = 0u,
       .upsampling = after.upsampling, .options = options | DecodeSplitOptions(config_.fixes, size.width), .chroma_clamp = config_.fixes.chroma_clamp,
       .mask = decode_mask, .mask_view_format = decode_mask_format,
       .clarity = static_cast<float>(config_.clarity) / 100.f});
  if (after.restore_person_keep && person_mask_ != nullptr) {
    person_mask_->RecordKeepRestore(
        list, slot,
        {.change = after.texture, .size = after.person_keep_size, .mark = slot_marks_[slot]});
  }
  UavBarrier(list, target.resource);
  if (decoded && config_.person_pick.active && part.native_after_dlss) {
    if (!person_pick_) {
      person_pick_ = std::make_unique<PersonPick>(device_.Get(), timeline_);
    }
    person_pick_->Record(
        list, slot,
        {.target = target.resource,
         .source_copy = source_copy,
         .depth = target.depth.resource,
         .depth_region = target.depth.region,
         .depth_inverted = target.depth.inverted,
         .source_srv_format = format->source_view_format,
         .target_uav_format = format->uav_format,
         .region = region,
         .encoding = target.encoding,
         .primaries = (options & color::shader_options::PRIMARIES_MASK),
         .input_scale = input_scale,
         .request = config_.person_pick,
         .mark = slot_marks_[slot]});
  } else if (decoded && person_control_mask != nullptr && person_mask_ != nullptr && config_.person_show != 0u) {
    person_mask_->RecordShow(
        list, slot,
        {.target = target.resource,
         .scratch = source_copy,
         .control_mask = person_control_mask,
         .scratch_srv_format = format->source_view_format,
         .target_uav_format = format->uav_format,
         .region = region,
         .canvas = work.canvas,
         .encoding = target.encoding,
         .primaries = (options & color::shader_options::PRIMARIES_MASK),
         .input_scale = input_scale,
         .mark = slot_marks_[slot]});
  }
  if (!decoded) {
    return {.recorded = true, .reason = nr::SkipReason::DECODE_FAILED, .motion_source = motion_source,
            .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  return {.recorded = true, .nr_applied = true, .passes_run = evaluated.passes_run, .reason = evaluated.reason,
          .from_session = nr::SessionWroteMessage(evaluated.reason), .motion_source = motion_source,
          .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
}

PipelineResult NrPipeline::RecordPreSr(ID3D12GraphicsCommandList* list, const UavTarget& color, const nr::FrameInputs& inputs,
                                       const nr::Controls& controls, const WorkLayout& layout, const ChainPart& part) {
  if (session_.State() != nr::SessionState::ACTIVE) return {.reason = nr::SkipReason::INACTIVE};
  if (list == nullptr || color.resource == nullptr || part.set >= STAGE_SETS) return {.reason = nr::SkipReason::INVALID_INPUT};
  set_ = &sets_[part.set];
  const D3D12_RESOURCE_DESC description = color.resource->GetDesc();
  const std::optional<color::UavFormatInfo> format = color::DescribeUavFormat(description.Format);
  // A 2D, single-sample texture CaLibra reads through a typed, non-sRGB view.
  if (!format || description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.DepthOrArraySize != 1u
      || description.SampleDesc.Count != 1u) {
    return {.reason = nr::SkipReason::UNSUPPORTED_FORMAT};
  }
  const nr::Rect region = color.region;
  const nr::Size size = {region.width, region.height};
  if (size.Empty() || uint64_t{region.x} + region.width > description.Width
      || uint64_t{region.y} + region.height > description.Height) {
    return {.reason = nr::SkipReason::INVALID_INPUT};
  }
  const uint32_t slot = next_slot_;
  if (!timeline_.IsComplete(slot_marks_[slot])) return {.reason = nr::SkipReason::DESCRIPTORS_BUSY};
  const WorkLayout work = ResolveLayout(layout, size);
  const std::optional<DXGI_FORMAT> motion_format =
      ((work.canvas != work.image && inputs.motion.resource != nullptr) ? MotionViewFormat(inputs.motion.resource->GetDesc().Format)
                                                                        : std::nullopt);
  if (const nr::SkipReason problem = EnsureIntermediates({
          .sizes = {.output = work.image, .image = work.image, .canvas = work.canvas,
                    .private_color = {static_cast<uint32_t>(description.Width), description.Height}},
          .kind = TargetKind::PRE_SR,
          .canvas_motion = motion_format.has_value(),
      });
      problem != nr::SkipReason::NONE) {
    return {.reason = problem};
  }
  const bool reduced = (work.image != size);
  const bool look_ready = EnsureLook(LookPlanFor(work.image));  // before the fit, like the set; C stays main-set
  CommitSlot(slot);
  const float input_scale = color::InputScale(color.encoding, color.diffuse_white_nits, config_.fixes.linear_unit_nits);
  NoteEncoding(color.encoding, input_scale);
  const uint32_t options = ShaderOptions(config_.fixes);
  NoteMeterBasis(part.slice.stage, color.encoding, input_scale);
  const ExposureChoice exposure = ChooseExposure(color.encoding, color.exposure, color.exposure_factor, color.has_exposure_factor);
  const bool pipeline_reset = SyncPipelineReset(inputs.reset_hint);
  if (exposure.metered || exposure.probe) {
    RecordMeter(list, slot,
                {.source = color.resource, .source_view_format = format->source_view_format, .region = region, .encoding = color.encoding,
                 .primaries = (options & color::shader_options::PRIMARIES_MASK), .input_scale = input_scale},
                exposure);
  }
  // 1. Encode the region straight from the game's Color: it is only read, never copied or transitioned.
  const color::EncodePass encode = {
      .source = color.resource,
      .source_view_format = format->source_view_format,
      .width = work.image.width,
      .height = work.image.height,
      .encoding = color.encoding,
      .input_scale = input_scale,
      .exposure = exposure.texture,
      .exposure_factor = exposure.factor,
      .region = region,
      .canvas = work.canvas,
      .options = options,
  };
  if (!Encode(list, slot, encode)) return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED};
  // 2. In a canvas the motion vectors move into canvas pixels, mirrored like the
  //    image, bound with the canvas as their subrect and a scale of (1, 1).
  nr::FrameInputs nr_inputs = inputs;
  if (motion_format) {
    nr::Rect motion_region = inputs.motion.rect;
    if (motion_region.width == 0u || motion_region.height == 0u) {
      const D3D12_RESOURCE_DESC motion = inputs.motion.resource->GetDesc();
      motion_region = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(motion.Width), .height = motion.Height};
    }
    ID3D12Resource* const canvas_motion = set_->intermediates.canvas_motion.Get();
    Transition(list, canvas_motion, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color_.RecordMotion(list, slot,
                        {
                            .source = inputs.motion.resource,
                            .source_view_format = *motion_format,
                            .region = motion_region,
                            .target = canvas_motion,
                            .image = work.image,
                            .canvas = work.canvas,
                            .scale_x = inputs.motion_scale_x * static_cast<float>(work.image.width) / static_cast<float>(motion_region.width),
                            .scale_y = inputs.motion_scale_y * static_cast<float>(work.image.height) / static_cast<float>(motion_region.height),
                        });
    Transition(list, canvas_motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
    nr_inputs.motion = {.resource = canvas_motion};
    nr_inputs.motion_scale_x = 1.f;
    nr_inputs.motion_scale_y = 1.f;
  } else if (work.canvas != work.image) {
    nr_inputs.motion = {};  // an unreadable format in a canvas: the zero texture
  }
  // Reported as bound in place either way: a canvas copy still carries the game's own motion vectors,
  // scaled by what the caller asked for (inputs.motion_scale_x/y), not nr_inputs' own post-copy (1, 1).
  const MotionSource motion_source = (nr_inputs.motion.resource != nullptr ? MotionSource::DIRECT : MotionSource::NONE);
  // 3. NR on the canvas (or the image).
  const nr::EvaluateResult evaluated = Evaluate(list, slot, nr_inputs, controls, part.slice, pipeline_reset, nullptr, true);
  if (evaluated.output == nullptr) {
    return {.recorded = true, .reason = evaluated.reason, .from_session = nr::SessionWroteMessage(evaluated.reason),
            .motion_source = motion_source, .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  // 4. The change field and optional look stage. The stabiliser
  // runs on the game's own vectors (`inputs`, not `nr_inputs`), since it acts on the image, not the canvas.
  const bool classic_c = evaluated.fresh_ran && ClassicStyleCGroup(part.slice, evaluated.passes_run, controls);
  const AfterNr after = RecordAfterNr(list, slot, encode, evaluated.output, evaluated.passes_run, reduced, look_ready, work.upsampling,
                                      StabilizeMotionOf(inputs.motion, inputs.motion_scale_x, inputs.motion_scale_y), pipeline_reset,
                                      evaluated.fresh_ran, classic_c, ClassicLiftOf(part.slice, evaluated.passes_run, controls));
  if (!after.ok) {
    return {.recorded = true, .reason = nr::SkipReason::ENCODE_FAILED, .motion_source = motion_source,
            .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  // 5. The compose into the private colour's region.
  ID3D12Resource* const private_color = set_->intermediates.private_color.Get();
  Transition(list, private_color, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (config_.clarity > 0u && !clarity_presr_unsupported_logged_) {
    clarity_presr_unsupported_logged_ = true;
    nr::Log(nr::LogLevel::INFO, "Clarity: unsupported on Before upscaling (Pre-SR); ignored on this path");
  }
  const bool composed = color_.RecordComputeDecode(
      list, slot,
      {
          .source = color.resource,
          .source_view_format = format->source_view_format,
          .nr_output = after.texture,
          .target = private_color,
          .target_uav_format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .origin_x = region.x,
          .origin_y = region.y,
          .width = size.width,
          .height = size.height,
          .encoding = color.encoding,
          .input_scale = input_scale,
          .transfer_strength = color.transfer_strength,
          .color_strength = color.color_strength,
          .exposure = exposure.texture,
          .exposure_factor = exposure.factor,
          .source_x = region.x,
          .source_y = region.y,
          .upsampling = after.upsampling,
          .options = options | DecodeSplitOptions(config_.fixes, size.width),
          .chroma_clamp = config_.fixes.chroma_clamp,
          .mask = BoundMask(slot),
          .mask_view_format = mask_.view_format,
      });
  // DLSS reads it next, in NON_PIXEL_SHADER_RESOURCE; leaving UNORDERED_ACCESS also finishes the writes.
  Transition(list, private_color, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  if (!composed) {
    return {.recorded = true, .reason = nr::SkipReason::DECODE_FAILED, .motion_source = motion_source,
            .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
  }
  return {.recorded = true, .nr_applied = true, .passes_run = evaluated.passes_run, .reason = evaluated.reason,
          .from_session = nr::SessionWroteMessage(evaluated.reason), .motion_source = motion_source,
          .motion_scale_x = inputs.motion_scale_x, .motion_scale_y = inputs.motion_scale_y};
}

bool NrPipeline::RecordMotionCopy(ID3D12GraphicsCommandList* list, const nr::BoundResource& motion, float scale_x, float scale_y, bool flip_y, float offset_x, float offset_y) {
  PresentMotionCounters& counters = present_motion_counters_;
  ++counters.evaluates;
  counters.offset_x = offset_x;
  counters.offset_y = offset_y;
  const uint64_t current = timeline_.CurrentFrame();
  const uint64_t completed = timeline_.CompletedFrame();
  counters.lag_max = std::max(counters.lag_max, current > completed ? current - completed : 0u);
  if (session_.State() != nr::SessionState::ACTIVE || list == nullptr || motion.resource == nullptr) {
    ++counters.skipped_input;
    return false;
  }
  const D3D12_RESOURCE_DESC description = motion.resource->GetDesc();
  const std::optional<DXGI_FORMAT> view_format = MotionViewFormat(description.Format);
  nr::Rect region = motion.rect;
  if (region.width == 0u || region.height == 0u) {
    region = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(description.Width), .height = description.Height};
  }
  if (!view_format || uint64_t{region.x} + region.width > description.Width
      || uint64_t{region.y} + region.height > description.Height) {
    ++counters.skipped_input;
    return false;
  }
  // The present that closes the current frame binds the copy made for it (RecordPresent).
  const uint64_t frame = timeline_.CurrentFrame() + 1u;
  const uint32_t slot = next_slot_;
  if (!timeline_.IsComplete(slot_marks_[slot])) {
    ++counters.skipped_ring;
    return false;
  }
  const nr::Size size = {region.width, region.height};
  if (motion_copies_.size != size || !motion_copies_.textures[0]) {
    RetireMotionCopies();
    if (!MakeMotionCopies(0u, PRESENT_MOTION_MIN_SLOTS, size)) {
      motion_copies_ = {};
      ++counters.skipped_input;
      return false;
    }
    motion_copies_.size = size;
  }
  const size_t index = PresentMotionSlotOf(frame, motion_copies_.slots);
  if (!timeline_.IsComplete(motion_copies_.last_use[index])) {
    ++counters.skipped_slot;
    // The GPU runs too far behind for the minimum motion ring: the ring grows once, its new copies made beside the first ones (none of those is freed or
    // moved). This frame goes without its copy; its present binds an older one.
    if (PresentMotionGrows(motion_copies_.slots, PresentMotionWrite::SLOT_BUSY) && MakeMotionCopies(motion_copies_.slots, MOTION_COPY_SLOTS, size)) {
      nr::Logf(nr::LogLevel::INFO, "Direct3D 12: the GPU runs too far behind for four slots: DLSS's motion copies for Present grow from {} to {} slots",
               motion_copies_.slots, MOTION_COPY_SLOTS);
      motion_copies_.slots = MOTION_COPY_SLOTS;
    }
    return false;
  }
  CommitSlot(slot);
  ID3D12Resource* const target = motion_copies_.textures[index].Get();
  Transition(list, target, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  color_.RecordMotion(list, slot,
                      {
                          .source = motion.resource,
                          .source_view_format = *view_format,
                          .region = region,
                          .target = target,
                          .image = size,
                          .canvas = size,
                          .scale_x = scale_x,
                          .scale_y = scale_y,
                          .offset_x = offset_x,
                          .offset_y = offset_y,
                          .flip_y = flip_y,
                      });
  Transition(list, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  ++counters.copies;
  motion_copies_.frames[index] = frame;
  motion_copies_.last_use[index] = slot_marks_[slot];
  return true;
}

nr::BoundResource NrPipeline::ConvertDlssMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x,
                                                float scale_y, bool flip_y) {
  const D3D12_RESOURCE_DESC description = motion.resource->GetDesc();
  const std::optional<DXGI_FORMAT> view_format = MotionViewFormat(description.Format);
  nr::Rect region = motion.rect;
  if (region.width == 0u || region.height == 0u) {
    region = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(description.Width), .height = description.Height};
  }
  if (!view_format || uint64_t{region.x} + region.width > description.Width || uint64_t{region.y} + region.height > description.Height) return {};
  const nr::Size size = {region.width, region.height};
  if (dlss_present_motion_.size != size || !dlss_present_motion_.texture) {
    RetireDlssPresentMotion();
    dlss_present_motion_.texture = CreateTexture(size, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ,
                                                 L"CaLibra DLSS motion for Present");
    if (!dlss_present_motion_.texture) {
      dlss_present_motion_ = {};
      return {};
    }
    dlss_present_motion_.size = size;
  }
  ID3D12Resource* const target = dlss_present_motion_.texture.Get();
  Transition(list, target, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  const bool recorded = color_.RecordMotion(list, slot,
                                            {
                                                .source = motion.resource,
                                                .source_view_format = *view_format,
                                                .region = region,
                                                .target = target,
                                                .image = size,
                                                .canvas = size,
                                                .scale_x = scale_x,
                                                .scale_y = scale_y,
                                                .flip_y = flip_y,
                                            });
  Transition(list, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  dlss_present_motion_.last_use = slot_marks_[slot];
  if (!recorded) return {};
  return {.resource = target};
}

nr::BoundResource NrPipeline::ConvertLaunchpadMotion(ID3D12GraphicsCommandList* list, uint32_t slot, const nr::BoundResource& motion, float scale_x,
                                                     float scale_y, const WorkLayout& work) {
  const D3D12_RESOURCE_DESC description = motion.resource->GetDesc();
  const std::optional<DXGI_FORMAT> view_format = MotionViewFormat(description.Format);
  nr::Rect region = motion.rect;
  if (region.width == 0u || region.height == 0u) {
    region = {.x = 0u, .y = 0u, .width = static_cast<uint32_t>(description.Width), .height = description.Height};
  }
  if (!view_format || region.width == 0u || region.height == 0u || uint64_t{region.x} + region.width > description.Width
      || uint64_t{region.y} + region.height > description.Height || work.image.Empty() || work.canvas.Empty()) {
    return {};
  }
  if (launchpad_motion_.size != work.canvas || !launchpad_motion_.texture) {
    RetireLaunchpadMotion();
    launchpad_motion_.texture = CreateTexture(work.canvas, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, COMPUTE_READ,
                                              L"CaLibra Launchpad motion");
    if (!launchpad_motion_.texture) {
      launchpad_motion_ = {};
      return {};
    }
    launchpad_motion_.size = work.canvas;
  }
  ID3D12Resource* const target = launchpad_motion_.texture.Get();
  Transition(list, target, COMPUTE_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  // CALIBRA_MV holds back-buffer (region) pixels: times MotionScale, and times image / region into the work image's pixels (Resolution below Full).
  const bool recorded = color_.RecordMotion(list, slot,
                                            {
                                                .source = motion.resource,
                                                .source_view_format = *view_format,
                                                .region = region,
                                                .target = target,
                                                .image = work.image,
                                                .canvas = work.canvas,
                                                .scale_x = scale_x * static_cast<float>(work.image.width) / static_cast<float>(region.width),
                                                .scale_y = scale_y * static_cast<float>(work.image.height) / static_cast<float>(region.height),
                                            });
  Transition(list, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, COMPUTE_READ);
  launchpad_motion_.last_use = slot_marks_[slot];
  // Nothing was written (a slot out of range): NR runs with the zero motion, never with this texture's old or undefined contents.
  if (!recorded) return {};
  return {.resource = target};
}

}  // namespace calibra::sources
