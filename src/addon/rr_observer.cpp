#include "addon/rr_observer.hpp"

#include <Windows.h>
#include <MinHook.h>
#include <reshade_api_resource.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

#include "ngx_hooks/minhook_once.hpp"
#include "nr/log.hpp"

namespace calibra::addon {
namespace {
// Verified directly from Windows SDK 10.0.26100.0 d3d12.h (ID3D12GraphicsCommandListVtbl / ID3D12GraphicsCommandList7Vtbl).
constexpr size_t VTABLE_IDX_RESOURCE_BARRIER = 26u;
constexpr size_t VTABLE_IDX_DISCARD_RESOURCE = 51u;
constexpr size_t VTABLE_IDX_BARRIER = 80u;

using FnResourceBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
using FnDiscardResource = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*, const D3D12_DISCARD_REGION*);
using FnEnhancedBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7*, UINT32, const D3D12_BARRIER_GROUP*);

constexpr size_t MAX_HOOK_SLOTS = 16u;

template <typename Fn>
struct HookSlot {
  std::atomic<void*> target{nullptr};
  std::atomic<Fn> orig{nullptr};
};

std::array<HookSlot<FnResourceBarrier>, MAX_HOOK_SLOTS> g_rb_slots{};
std::array<HookSlot<FnDiscardResource>, MAX_HOOK_SLOTS> g_discard_slots{};
std::array<HookSlot<FnEnhancedBarrier>, MAX_HOOK_SLOTS> g_eb_slots{};

thread_local ID3D12GraphicsCommandList* g_ignore_barrier_list = nullptr;
thread_local uint32_t g_ignore_barrier_depth = 0u;

[[nodiscard]] bool ShouldIgnoreOwnBarrier(ID3D12GraphicsCommandList* list) noexcept {
  return g_ignore_barrier_depth > 0u && list != nullptr && g_ignore_barrier_list == list;
}

template <size_t Slot>
void STDMETHODCALLTYPE DetourResourceBarrier(ID3D12GraphicsCommandList* self, UINT num_barriers,
                                             const D3D12_RESOURCE_BARRIER* barriers) {
  const FnResourceBarrier orig = g_rb_slots[Slot].orig.load(std::memory_order_acquire);
  if (orig != nullptr) {
    orig(self, num_barriers, barriers);
  }
  if (RrObserver::IsObserving() && !ShouldIgnoreOwnBarrier(self)) {
    RrObserver::Instance().OnNativeResourceBarrier(self, num_barriers, barriers);
  }
}

template <size_t Slot>
void STDMETHODCALLTYPE DetourDiscardResource(ID3D12GraphicsCommandList* self, ID3D12Resource* resource,
                                             const D3D12_DISCARD_REGION* region) {
  const FnDiscardResource orig = g_discard_slots[Slot].orig.load(std::memory_order_acquire);
  if (orig != nullptr) {
    orig(self, resource, region);
  }
  if (RrObserver::IsObserving()) {
    RrObserver::Instance().OnNativeDiscardResource(self, resource);
  }
}

template <size_t Slot>
void STDMETHODCALLTYPE DetourEnhancedBarrier(ID3D12GraphicsCommandList7* self, UINT32 num_groups,
                                             const D3D12_BARRIER_GROUP* groups) {
  const FnEnhancedBarrier orig = g_eb_slots[Slot].orig.load(std::memory_order_acquire);
  if (orig != nullptr) {
    orig(self, num_groups, groups);
  }
  if (RrObserver::IsObserving()) {
    RrObserver::Instance().OnNativeEnhancedBarrier(static_cast<ID3D12GraphicsCommandList*>(self), num_groups, groups);
  }
}

constexpr std::array<FnResourceBarrier, MAX_HOOK_SLOTS> kRbDetours = {
    &DetourResourceBarrier<0>,  &DetourResourceBarrier<1>,  &DetourResourceBarrier<2>,  &DetourResourceBarrier<3>,
    &DetourResourceBarrier<4>,  &DetourResourceBarrier<5>,  &DetourResourceBarrier<6>,  &DetourResourceBarrier<7>,
    &DetourResourceBarrier<8>,  &DetourResourceBarrier<9>,  &DetourResourceBarrier<10>, &DetourResourceBarrier<11>,
    &DetourResourceBarrier<12>, &DetourResourceBarrier<13>, &DetourResourceBarrier<14>, &DetourResourceBarrier<15>,
};

constexpr std::array<FnDiscardResource, MAX_HOOK_SLOTS> kDiscardDetours = {
    &DetourDiscardResource<0>,  &DetourDiscardResource<1>,  &DetourDiscardResource<2>,  &DetourDiscardResource<3>,
    &DetourDiscardResource<4>,  &DetourDiscardResource<5>,  &DetourDiscardResource<6>,  &DetourDiscardResource<7>,
    &DetourDiscardResource<8>,  &DetourDiscardResource<9>,  &DetourDiscardResource<10>, &DetourDiscardResource<11>,
    &DetourDiscardResource<12>, &DetourDiscardResource<13>, &DetourDiscardResource<14>, &DetourDiscardResource<15>,
};

constexpr std::array<FnEnhancedBarrier, MAX_HOOK_SLOTS> kEbDetours = {
    &DetourEnhancedBarrier<0>,  &DetourEnhancedBarrier<1>,  &DetourEnhancedBarrier<2>,  &DetourEnhancedBarrier<3>,
    &DetourEnhancedBarrier<4>,  &DetourEnhancedBarrier<5>,  &DetourEnhancedBarrier<6>,  &DetourEnhancedBarrier<7>,
    &DetourEnhancedBarrier<8>,  &DetourEnhancedBarrier<9>,  &DetourEnhancedBarrier<10>, &DetourEnhancedBarrier<11>,
    &DetourEnhancedBarrier<12>, &DetourEnhancedBarrier<13>, &DetourEnhancedBarrier<14>, &DetourEnhancedBarrier<15>,
};

bool IsReadOnlyResourceState(D3D12_RESOURCE_STATES state) noexcept {
  constexpr D3D12_RESOURCE_STATES kReadOnlyMask =
      D3D12_RESOURCE_STATE_GENERIC_READ | D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  return state != D3D12_RESOURCE_STATE_COMMON && (state & ~kReadOnlyMask) == 0;
}

template <typename Fn>
bool InstallSingleHook(void* target, std::array<HookSlot<Fn>, MAX_HOOK_SLOTS>& slots,
                       const std::array<Fn, MAX_HOOK_SLOTS>& detours, std::vector<void*>& installed_targets) {
  if (target == nullptr) return false;
  for (size_t i = 0u; i < MAX_HOOK_SLOTS; ++i) {
    if (slots[i].target.load(std::memory_order_acquire) == target) {
      return slots[i].orig.load(std::memory_order_acquire) != nullptr;
    }
  }
  size_t free_idx = MAX_HOOK_SLOTS;
  for (size_t i = 0u; i < MAX_HOOK_SLOTS; ++i) {
    if (slots[i].target.load(std::memory_order_acquire) == nullptr) {
      free_idx = i;
      break;
    }
  }
  if (free_idx == MAX_HOOK_SLOTS) return false;
  if (hooks::EnsureMinHook() != MH_OK) return false;

  void* trampoline = nullptr;
  const MH_STATUS create_status = MH_CreateHook(target, reinterpret_cast<void*>(detours[free_idx]), &trampoline);
  if (create_status != MH_OK || trampoline == nullptr) return false;

  // Store orig BEFORE enabling the hook so the detour can never see a null orig.
  slots[free_idx].orig.store(reinterpret_cast<Fn>(trampoline), std::memory_order_release);
  slots[free_idx].target.store(target, std::memory_order_release);

  const MH_STATUS enable_status = MH_EnableHook(target);
  if (enable_status != MH_OK) {
    MH_RemoveHook(target);
    slots[free_idx].target.store(nullptr, std::memory_order_release);
    slots[free_idx].orig.store(nullptr, std::memory_order_release);
    return false;
  }
  installed_targets.push_back(target);
  return true;
}

template <typename Fn>
void ClearSlots(std::array<HookSlot<Fn>, MAX_HOOK_SLOTS>& slots) {
  for (auto& slot : slots) {
    slot.target.store(nullptr, std::memory_order_release);
    slot.orig.store(nullptr, std::memory_order_release);
  }
}

std::string FormatResourceDesc(const D3D12_RESOURCE_DESC& d) {
  return std::format("fmt={} {}x{} dim={} mips={} array={} samples={} flags=0x{:x}",
                     static_cast<uint32_t>(d.Format), static_cast<uint64_t>(d.Width), d.Height,
                     static_cast<uint32_t>(d.Dimension), d.MipLevels, d.DepthOrArraySize, d.SampleDesc.Count,
                     static_cast<uint32_t>(d.Flags));
}

}  // namespace

std::string_view RrRejectReasonName(RrRejectReason reason) noexcept {
  switch (reason) {
    case RrRejectReason::NONE:                     return "none";
    case RrRejectReason::DISABLED:                 return "disabled";
    case RrRejectReason::OBSERVER_UNHEALTHY:       return "observer_unhealthy";
    case RrRejectReason::UNOBSERVED_INTERVAL:      return "unobserved_interval";
    case RrRejectReason::LIST_UNTRACKED:           return "list_untracked";
    case RrRejectReason::NONZERO_ORIGIN:           return "nonzero_origin";
    case RrRejectReason::INVALID_RENDER_REGION:    return "invalid_render_region";
    case RrRejectReason::RENDER_PASS_ACTIVE:       return "render_pass_active";
    case RrRejectReason::ENHANCED_BARRIER:         return "enhanced_barrier";
    case RrRejectReason::WILDCARD_ALIASING:        return "wildcard_aliasing";
    case RrRejectReason::RECORD_OVERFLOW:          return "record_overflow";
    case RrRejectReason::UNOBSERVED_BARRIER:       return "unobserved_barrier";
    case RrRejectReason::BUNDLE_EXECUTED:          return "bundle_executed";
    case RrRejectReason::NO_RESOURCE:              return "no_resource";
    case RrRejectReason::NO_DSV_EVIDENCE:          return "no_dsv_evidence";
    case RrRejectReason::AMBIGUOUS_CANDIDATE:      return "ambiguous_candidate";
    case RrRejectReason::DESTROYED_OR_REUSED:      return "destroyed_or_reused";
    case RrRejectReason::ALIASING_BARRIER:         return "aliasing_barrier";
    case RrRejectReason::CONTENT_DISCARDED:        return "content_discarded";
    case RrRejectReason::POST_WRITE:               return "post_write";
    case RrRejectReason::RESHADE_MISMATCH:         return "reshade_mismatch";
    case RrRejectReason::PLANE0_UNKNOWN:           return "plane0_unknown";
    case RrRejectReason::PLANE1_UNKNOWN:           return "plane1_unknown";
    case RrRejectReason::SPLIT_UNCLOSED:           return "split_unclosed";
    case RrRejectReason::STATE_CONFLICT:           return "state_conflict";
    case RrRejectReason::DSV_OWNERSHIP_CONFLICT:   return "dsv_ownership_conflict";
    case RrRejectReason::CONTEXT_CHANGED:          return "context_changed";
    case RrRejectReason::NOT_READABLE:             return "not_readable";
    case RrRejectReason::PLANE1_STATE_UNSUPPORTED: return "plane1_state_unsupported";
    case RrRejectReason::COUNT:                    return "unknown";
  }
  return "unknown";
}

std::string FormatD3D12ResourceStates(D3D12_RESOURCE_STATES states) {
  if (states == D3D12_RESOURCE_STATE_COMMON) return "COMMON";
  std::string out;
  auto add = [&](D3D12_RESOURCE_STATES bit, std::string_view name) {
    if ((states & bit) == bit) {
      if (!out.empty()) out.push_back('|');
      out.append(name);
    }
  };
  add(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, "VERTEX_CB");
  add(D3D12_RESOURCE_STATE_INDEX_BUFFER, "INDEX_BUFFER");
  add(D3D12_RESOURCE_STATE_RENDER_TARGET, "RENDER_TARGET");
  add(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "UAV");
  add(D3D12_RESOURCE_STATE_DEPTH_WRITE, "DEPTH_WRITE");
  add(D3D12_RESOURCE_STATE_DEPTH_READ, "DEPTH_READ");
  add(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "NON_PIXEL_SRV");
  add(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, "PIXEL_SRV");
  add(D3D12_RESOURCE_STATE_STREAM_OUT, "STREAM_OUT");
  add(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, "INDIRECT");
  add(D3D12_RESOURCE_STATE_COPY_DEST, "COPY_DEST");
  add(D3D12_RESOURCE_STATE_COPY_SOURCE, "COPY_SOURCE");
  add(D3D12_RESOURCE_STATE_RESOLVE_DEST, "RESOLVE_DEST");
  add(D3D12_RESOURCE_STATE_RESOLVE_SOURCE, "RESOLVE_SOURCE");
  if (out.empty()) {
    return std::format("0x{:x}", static_cast<uint32_t>(states));
  }
  return out;
}

bool IsCompatibleComputeReadState(D3D12_RESOURCE_STATES state) noexcept {
  if ((state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0) return false;
  constexpr D3D12_RESOURCE_STATES kAllowedReadMask =
      D3D12_RESOURCE_STATE_GENERIC_READ | D3D12_RESOURCE_STATE_DEPTH_READ;
  return (state & ~kAllowedReadMask) == 0;
}

bool IsSupportedStencilCopyState(D3D12_RESOURCE_STATES state) noexcept {
  if (state == D3D12_RESOURCE_STATE_DEPTH_WRITE || state == D3D12_RESOURCE_STATE_COPY_DEST) {
    return true;
  }
  return IsReadOnlyResourceState(state);
}

bool IsQualifiedStencilDepthDesc(const D3D12_RESOURCE_DESC& desc) noexcept {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
         desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS &&
         desc.SampleDesc.Count == 1u &&
         desc.DepthOrArraySize == 1u &&
         desc.MipLevels == 1u &&
         (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0u &&
         (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0u;
}

SimplifiedBarrierProjection ProjectToSimplifiedBarrier(const D3D12_RESOURCE_BARRIER& barrier) noexcept {
  if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
    return {barrier.Transition.pResource, barrier.Transition.StateBefore, barrier.Transition.StateAfter};
  }
  if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
    return {barrier.Aliasing.pResourceAfter, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON};
  }
  return {barrier.UAV.pResource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
}

std::atomic<bool> RrObserver::s_armed_{false};
std::atomic<bool> RrObserver::s_observing_{false};
std::atomic<bool> RrObserver::s_instantiated_{false};

RrObserver& RrObserver::Instance() {
  static RrObserver* const instance = [] {
    s_instantiated_.store(true, std::memory_order_release);
    return new RrObserver();
  }();
  return *instance;
}

void RrObserver::SetArmed(bool armed) {
  if (!armed) {
    SetObserving(false);
    s_armed_.store(false, std::memory_order_release);
    return;
  }
  s_armed_.store(true, std::memory_order_release);
}

void RrObserver::SetObserving(bool observing) {
  if (observing) {
    if (!s_armed_.load(std::memory_order_acquire)) return;
    s_observing_.store(true, std::memory_order_release);
    return;
  }
  const bool was = s_observing_.exchange(false, std::memory_order_acq_rel);
  if (!was) return;
  const std::unique_lock lock(mutex_);
  for (auto& [_, rec] : lists_) {
    rec.observed_from_reset = false;
    ClearListWindowLocked(rec, true);
  }
  for (auto& [_, dev] : devices_) {
    ++dev.eval_epoch;
    dev.last_main_handle = nullptr;
    dev.last_width = 0u;
    dev.last_height = 0u;
  }
}

void RrObserver::SetEnabled(bool enabled) {
  if (enabled) {
    SetArmed(true);
    SetObserving(true);
  } else {
    SetArmed(false);
  }
}

void RrObserver::PinForProcess() noexcept {
  hooks::HoldMinHook();
}

RrObserver::ScopedIgnoreOwnBarriers::ScopedIgnoreOwnBarriers(ID3D12GraphicsCommandList* list) noexcept
    : prev_list_(g_ignore_barrier_list), prev_depth_(g_ignore_barrier_depth) {
  g_ignore_barrier_list = list;
  g_ignore_barrier_depth = prev_depth_ + 1u;
}

RrObserver::ScopedIgnoreOwnBarriers::~ScopedIgnoreOwnBarriers() noexcept {
  g_ignore_barrier_list = prev_list_;
  g_ignore_barrier_depth = prev_depth_;
}

void RrObserver::SuppressOwnBarriers(ID3D12GraphicsCommandList* list, bool enter) noexcept {
  if (list == nullptr) return;
  if (enter) {
    g_ignore_barrier_list = list;
    ++g_ignore_barrier_depth;
  } else if (g_ignore_barrier_depth > 0u) {
    --g_ignore_barrier_depth;
    if (g_ignore_barrier_depth == 0u) {
      g_ignore_barrier_list = nullptr;
    }
  }
}

size_t RrObserver::InstalledHookCountForTest() const {
  const std::scoped_lock lock(hook_mutex_);
  return installed_targets_.size();
}

void RrObserver::ShutdownForTest() {
  s_observing_.store(false, std::memory_order_release);
  s_armed_.store(false, std::memory_order_release);
  pin_on_first_hook_.store(false, std::memory_order_release);
  {
    const std::scoped_lock hook_lock(hook_mutex_);
    for (void* target : installed_targets_) {
      MH_DisableHook(target);
      MH_RemoveHook(target);
    }
    installed_targets_.clear();
    vtable_hook_status_.clear();
    ClearSlots(g_rb_slots);
    ClearSlots(g_discard_slots);
    ClearSlots(g_eb_slots);
  }
  {
    const std::unique_lock lock(mutex_);
    devices_.clear();
    live_resources_.clear();
    dsv_views_.clear();
    lists_.clear();
  }
  total_native_barriers_.store(0u, std::memory_order_relaxed);
  total_enhanced_barriers_.store(0u, std::memory_order_relaxed);
  total_discards_.store(0u, std::memory_order_relaxed);
  force_hook_failure_for_test_.store(false, std::memory_order_release);
  skip_hook_install_for_test_.store(false, std::memory_order_release);
}

uint64_t RrObserver::OnInitDevice(ID3D12Device* native_device) {
  if (!IsArmed() || native_device == nullptr) return 0u;
  const std::unique_lock lock(mutex_);
  const uint64_t gen = ++next_device_gen_;
  // Invalidate any stale state left under this device address.
  if (const auto old = devices_.find(native_device); old != devices_.end()) {
    const uint64_t old_gen = old->second.device_gen;
    std::erase_if(live_resources_, [old_gen](const auto& e) { return e.second.device_gen == old_gen; });
    std::erase_if(dsv_views_, [old_gen](const auto& e) { return e.first.device_gen == old_gen; });
    std::erase_if(lists_, [old_gen](const auto& e) { return e.second.device_gen == old_gen; });
  }
  devices_[native_device] = {.device_gen = gen};
  return gen;
}

void RrObserver::OnDestroyDevice(ID3D12Device* native_device) {
  if (!IsArmed() || native_device == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto found = devices_.find(native_device);
  if (found == devices_.end()) return;
  const uint64_t gen = found->second.device_gen;
  devices_.erase(found);
  std::erase_if(live_resources_, [gen](const auto& e) { return e.second.device_gen == gen; });
  std::erase_if(dsv_views_, [gen](const auto& e) { return e.first.device_gen == gen; });
  std::erase_if(lists_, [gen](const auto& e) { return e.second.device_gen == gen; });
}

uint64_t RrObserver::OnInitResource(ID3D12Device* native_device, ID3D12Resource* resource,
                                    const D3D12_RESOURCE_DESC& desc) {
  if (!IsArmed() || native_device == nullptr || resource == nullptr) return 0u;
  // Idle & observing tiers only need resources that can hold depth/stencil (ALLOW_DEPTH_STENCIL).
  if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0u) return 0u;
  const std::unique_lock lock(mutex_);
  auto dev_it = devices_.find(native_device);
  if (dev_it == devices_.end()) {
    const uint64_t dev_gen = ++next_device_gen_;
    dev_it = devices_.emplace(native_device, DeviceRecord{.device_gen = dev_gen}).first;
  }
  const uint64_t dev_gen = dev_it->second.device_gen;
  const uint64_t res_gen = ++next_resource_gen_;

  // Any open command list holding an entry for this reused pointer address must mark it invalid.
  for (auto& [_, list] : lists_) {
    if (const auto it = list.resources.find(resource); it != list.resources.end()) {
      it->second.destroyed_or_reused = true;
    }
    if (list.current_bound_dsv == resource) list.current_bound_dsv = nullptr;
    if (list.active_render_pass_dsv == resource) list.active_render_pass_dsv = nullptr;
  }
  std::erase_if(dsv_views_, [resource](const auto& e) { return e.second.resource == resource; });

  live_resources_[resource] = {
      .device_gen = dev_gen,
      .resource_gen = res_gen,
      .desc = desc,
      .qualified_format = IsQualifiedStencilDepthDesc(desc),
  };
  return res_gen;
}

void RrObserver::OnDestroyResource(ID3D12Device* /*native_device*/, ID3D12Resource* resource) {
  if (!IsArmed() || resource == nullptr) return;
  {
    const std::shared_lock shared(mutex_);
    if (!live_resources_.contains(resource)) return;
  }
  const std::unique_lock lock(mutex_);
  if (live_resources_.erase(resource) == 0u) return;
  std::erase_if(dsv_views_, [resource](const auto& e) { return e.second.resource == resource; });
  for (auto& [_, list] : lists_) {
    if (const auto it = list.resources.find(resource); it != list.resources.end()) {
      it->second.destroyed_or_reused = true;
    }
    if (list.current_bound_dsv == resource) list.current_bound_dsv = nullptr;
    if (list.active_render_pass_dsv == resource) list.active_render_pass_dsv = nullptr;
  }
}

void RrObserver::OnInitDsvView(ID3D12Device* native_device, uint64_t view_handle, ID3D12Resource* resource,
                               bool writable) {
  if (!IsArmed() || native_device == nullptr || view_handle == 0u) return;
  const std::unique_lock lock(mutex_);
  const auto dev_it = devices_.find(native_device);
  if (dev_it == devices_.end()) return;
  const DsvViewKey key{dev_it->second.device_gen, view_handle};
  if (resource == nullptr) {
    dsv_views_.erase(key);
    return;
  }
  const auto res_it = live_resources_.find(resource);
  if (res_it == live_resources_.end() || res_it->second.device_gen != dev_it->second.device_gen) {
    dsv_views_.erase(key);
    return;
  }
  dsv_views_[key] = {
      .resource = resource,
      .resource_gen = res_it->second.resource_gen,
      .writable = writable,
      .conflicted = false,
  };
}

void RrObserver::OnDestroyDsvView(ID3D12Device* native_device, uint64_t view_handle) {
  if (!IsArmed() || native_device == nullptr || view_handle == 0u) return;
  const std::unique_lock lock(mutex_);
  const auto dev_it = devices_.find(native_device);
  if (dev_it == devices_.end()) return;
  dsv_views_.erase(DsvViewKey{dev_it->second.device_gen, view_handle});
}

bool RrObserver::EnsureVtableHooks(ID3D12GraphicsCommandList* native_list) {
  if (native_list == nullptr) return false;
  if (force_hook_failure_for_test_.load(std::memory_order_acquire)) return false;
  if (skip_hook_install_for_test_.load(std::memory_order_acquire)) return false;

  void** const vtable = *reinterpret_cast<void***>(native_list);
  if (vtable == nullptr) return false;
  void* const rb_fn = vtable[VTABLE_IDX_RESOURCE_BARRIER];
  void* const discard_fn = vtable[VTABLE_IDX_DISCARD_RESOURCE];

  void* eb_fn = nullptr;
  bool has_list7 = false;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> list7;
  if (SUCCEEDED(native_list->QueryInterface(IID_PPV_ARGS(&list7))) && list7 != nullptr) {
    has_list7 = true;
    void** const vtable7 = *reinterpret_cast<void***>(list7.Get());
    if (vtable7 != nullptr) {
      eb_fn = vtable7[VTABLE_IDX_BARRIER];
    }
  }

  const VtableHookKey key{rb_fn, discard_fn, has_list7, eb_fn};
  const std::scoped_lock lock(hook_mutex_);
  if (const auto it = vtable_hook_status_.find(key); it != vtable_hook_status_.end()) {
    return it->second;
  }

  if (pin_on_first_hook_.load(std::memory_order_acquire)) {
    PinForProcess();
  }

  bool ok = (rb_fn != nullptr && discard_fn != nullptr) &&
            InstallSingleHook(rb_fn, g_rb_slots, kRbDetours, installed_targets_);
  if (ok) {
    ok = InstallSingleHook(discard_fn, g_discard_slots, kDiscardDetours, installed_targets_);
  }
  if (ok && has_list7) {
    ok = (eb_fn != nullptr) && InstallSingleHook(eb_fn, g_eb_slots, kEbDetours, installed_targets_);
  }
  vtable_hook_status_[key] = ok;
  if (!ok) {
    nr::Log(nr::LogLevel::WARN, "RR observer: failed to attach native D3D12 barrier hooks; reads stay blocked");
  }
  return ok;
}

bool RrObserver::OnInitCommandList(ID3D12Device* native_device, ID3D12GraphicsCommandList* native_list,
                                   D3D12_COMMAND_LIST_TYPE type) {
  if (!IsArmed() || native_device == nullptr || native_list == nullptr) return false;
  if (type != D3D12_COMMAND_LIST_TYPE_DIRECT) return false;

  const bool observing = IsObserving();
  const bool healthy = observing ? EnsureVtableHooks(native_list) : false;

  const std::unique_lock lock(mutex_);
  auto dev_it = devices_.find(native_device);
  if (dev_it == devices_.end()) {
    const uint64_t dev_gen = ++next_device_gen_;
    dev_it = devices_.emplace(native_device, DeviceRecord{.device_gen = dev_gen}).first;
  }
  ListRecord rec{};
  rec.native_device = native_device;
  rec.device_gen = dev_it->second.device_gen;
  rec.list_gen = ++next_list_gen_;
  rec.reset_gen = 1u;
  rec.hooks_healthy = healthy;
  rec.observed_from_reset = healthy;
  lists_[native_list] = std::move(rec);
  return healthy;
}

void RrObserver::OnDestroyCommandList(ID3D12GraphicsCommandList* native_list) {
  if (!IsArmed() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  lists_.erase(native_list);
}

bool RrObserver::EnsureHooksForList(ID3D12GraphicsCommandList* native_list) {
  if (!IsObserving() || native_list == nullptr) return false;
  {
    const std::shared_lock shared(mutex_);
    const auto it = lists_.find(native_list);
    if (it == lists_.end()) return false;
    if (it->second.hooks_healthy) return true;
  }
  const bool healthy = EnsureVtableHooks(native_list);
  const std::unique_lock lock(mutex_);
  const auto it = lists_.find(native_list);
  if (it == lists_.end()) return false;
  it->second.hooks_healthy = healthy;
  // Do NOT set observed_from_reset here: an existing list starts counting only from its next Reset.
  return healthy;
}

void RrObserver::ClearListWindowLocked(ListRecord& list, bool reset_render_pass) {
  list.current_bound_dsv = nullptr;
  list.native_barrier_calls = 0u;
  list.reshade_barrier_acks = 0u;
  if (!reset_render_pass) {
    // Another list's evaluate or ConsumeDiscard expires positive evidence, but cannot restore
    // discarded content or close gaps in this recording. Keep only rejection evidence.
    for (auto it = list.resources.begin(); it != list.resources.end();) {
      auto& st = it->second;
      const bool depth_conflict = st.planes[0].conflict || st.planes[0].split_open;
      const bool stencil_conflict = st.planes[1].conflict || st.planes[1].split_open;
      if (!st.destroyed_or_reused && !st.aliased && !st.content_discarded &&
          !st.reshade_mismatch && !depth_conflict && !stencil_conflict) {
        it = list.resources.erase(it);
        continue;
      }
      st = ListResourceState{.resource_gen = st.resource_gen,
                             .destroyed_or_reused = st.destroyed_or_reused,
                             .aliased = st.aliased,
                             .content_discarded = st.content_discarded,
                             .reshade_mismatch = st.reshade_mismatch};
      st.planes[0].conflict = depth_conflict;
      st.planes[1].conflict = stencil_conflict;
      ++it;
    }
    return;
  }
  list.resources.clear();
  list.enhanced_barrier_seen = false;
  list.wildcard_aliasing_seen = false;
  list.unobserved_barrier_seen = false;
  list.dsv_ownership_conflict = false;
  list.record_overflow = false;
  list.bundle_executed = false;
  list.in_render_pass = false;
  list.active_render_pass_discards = false;
  list.active_render_pass_dsv = nullptr;
}

void RrObserver::ClearDeviceWindowsLocked(uint64_t device_gen, bool reset_render_pass) {
  for (auto& [_, rec] : lists_) {
    if (rec.device_gen == device_gen) {
      ++rec.eval_epoch;
      ClearListWindowLocked(rec, reset_render_pass);
    }
  }
}

void RrObserver::OnResetCommandList(ID3D12GraphicsCommandList* native_list) {
  if (!IsObserving() || native_list == nullptr) return;
  bool need_hooks = false;
  {
    const std::shared_lock shared(mutex_);
    const auto it = lists_.find(native_list);
    if (it == lists_.end()) return;
    need_hooks = !it->second.hooks_healthy;
  }
  bool attached = false;
  if (need_hooks) {
    attached = EnsureVtableHooks(native_list);
  }
  const std::unique_lock lock(mutex_);
  const auto it = lists_.find(native_list);
  if (it == lists_.end()) return;
  ListRecord& list = it->second;
  if (need_hooks) {
    list.hooks_healthy = attached;
  }
  ++list.reset_gen;
  ClearListWindowLocked(list, true);
  list.observed_from_reset = IsObserving() && list.hooks_healthy;
}

RrObserver::ListResourceState* RrObserver::FindOrAddResourceLocked(ListRecord& list, ID3D12Resource* resource,
                                                                   const ResourceRecord& info) {
  if (const auto it = list.resources.find(resource); it != list.resources.end()) {
    if (it->second.resource_gen != info.resource_gen) {
      it->second.destroyed_or_reused = true;
    }
    return &it->second;
  }
  if (list.resources.size() >= MAX_TRACKED_RESOURCES_PER_LIST) {
    list.record_overflow = true;
    return nullptr;
  }
  auto [it, _] = list.resources.emplace(resource, ListResourceState{.resource_gen = info.resource_gen});
  return &it->second;
}

RrObserver::DsvResolveStatus RrObserver::ResolveDsvLocked(
    const ListRecord& list, uint64_t view_handle, ID3D12Resource* current_resource, bool current_authoritative,
    ID3D12Resource*& out_resource, const ResourceRecord*& out_info, bool& out_writable) {
  out_resource = nullptr;
  out_info = nullptr;
  out_writable = true;

  if (view_handle == 0u && current_resource == nullptr) {
    return DsvResolveStatus::UNBOUND;
  }
  if (current_authoritative && view_handle != 0u && current_resource == nullptr) {
    return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
  }

  if (current_resource != nullptr) {
    const auto cur_live = live_resources_.find(current_resource);
    if (cur_live == live_resources_.end() || cur_live->second.device_gen != list.device_gen) {
      return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
    }
    if (view_handle != 0u) {
      const auto vit = dsv_views_.find(DsvViewKey{list.device_gen, view_handle});
      if (vit != dsv_views_.end()) {
        const auto old_live = live_resources_.find(vit->second.resource);
        const bool old_matches =
            !vit->second.conflicted && old_live != live_resources_.end() &&
            old_live->second.device_gen == list.device_gen &&
            old_live->second.resource_gen == vit->second.resource_gen &&
            vit->second.resource == current_resource;
        if (old_matches) {
          out_resource = current_resource;
          out_info = &cur_live->second;
          out_writable = vit->second.writable;
          return DsvResolveStatus::RESOLVED;
        }
        // Unrelated non-qualified DSV descriptor copy (e.g. shadow maps): update safely without poisoning qualified candidates.
        if (!vit->second.conflicted && old_live != live_resources_.end() &&
            old_live->second.device_gen == list.device_gen &&
            !old_live->second.qualified_format && !cur_live->second.qualified_format) {
          vit->second.resource = current_resource;
          vit->second.resource_gen = cur_live->second.resource_gen;
          vit->second.writable = true;
          out_resource = current_resource;
          out_info = &cur_live->second;
          out_writable = true;
          return DsvResolveStatus::RESOLVED;
        }
        // Cached view disagrees with live resolution (e.g. CopyDescriptorsSimple overwrote V) -> reject!
        vit->second.conflicted = true;
        return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
      }
      // Handle never seen by init_resource_view: non-qualified resources are harmless, qualified ownership is unverified.
      if (cur_live->second.qualified_format) {
        return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
      }
      out_resource = current_resource;
      out_info = &cur_live->second;
      out_writable = true;
      return DsvResolveStatus::RESOLVED;
    }
    out_resource = current_resource;
    out_info = &cur_live->second;
    out_writable = true;
    return DsvResolveStatus::RESOLVED;
  }

  // current_resource == nullptr && !current_authoritative (view-handle-only caller)
  const auto vit = dsv_views_.find(DsvViewKey{list.device_gen, view_handle});
  if (vit == dsv_views_.end() || vit->second.conflicted) {
    return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
  }
  const auto rit = live_resources_.find(vit->second.resource);
  if (rit == live_resources_.end() || rit->second.device_gen != list.device_gen ||
      rit->second.resource_gen != vit->second.resource_gen) {
    return DsvResolveStatus::CONFLICT_OR_UNKNOWN;
  }
  out_resource = vit->second.resource;
  out_info = &rit->second;
  out_writable = vit->second.writable;
  return DsvResolveStatus::RESOLVED;
}

void RrObserver::OnBindDsv(ID3D12GraphicsCommandList* native_list, uint64_t dsv_view_handle,
                           ID3D12Resource* current_resource, bool current_authoritative) {
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;

  ID3D12Resource* res = nullptr;
  const ResourceRecord* info = nullptr;
  bool writable = true;
  const DsvResolveStatus status =
      ResolveDsvLocked(list, dsv_view_handle, current_resource, current_authoritative, res, info, writable);
  if (status == DsvResolveStatus::UNBOUND) {
    list.current_bound_dsv = nullptr;
    return;
  }
  if (status == DsvResolveStatus::CONFLICT_OR_UNKNOWN) {
    list.current_bound_dsv = nullptr;
    list.dsv_ownership_conflict = true;
    return;
  }
  list.current_bound_dsv = res;
  if (!info->qualified_format) return;

  ListResourceState* const st = FindOrAddResourceLocked(list, res, *info);
  if (st == nullptr) return;
  st->dsv_bound = true;
  if (writable) {
    if (st->readable_seen ||
        (st->planes[0].known && IsCompatibleComputeReadState(st->planes[0].state)) ||
        (st->planes[1].known && IsCompatibleComputeReadState(st->planes[1].state))) {
      st->post_write = true;
    } else {
      st->dsv_writable_seen = true;
    }
  } else {
    st->dsv_readonly_seen = true;
  }
}

void RrObserver::OnBeginRenderPass(ID3D12GraphicsCommandList* native_list,
                                   const reshade::api::render_pass_depth_stencil_desc* ds,
                                   ID3D12Resource* current_resource, bool current_authoritative) {
  using reshade::api::render_pass_load_op;
  using reshade::api::render_pass_store_op;
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;
  list.in_render_pass = true;
  list.active_render_pass_dsv = nullptr;
  list.active_render_pass_discards = false;
  if (ds == nullptr || ds->view.handle == 0u) return;

  ID3D12Resource* res = nullptr;
  const ResourceRecord* info = nullptr;
  bool writable = true;
  const DsvResolveStatus status =
      ResolveDsvLocked(list, ds->view.handle, current_resource, current_authoritative, res, info, writable);
  if (status == DsvResolveStatus::CONFLICT_OR_UNKNOWN) {
    list.dsv_ownership_conflict = true;
    return;
  }
  if (status != DsvResolveStatus::RESOLVED || !info->qualified_format) return;

  ListResourceState* const st = FindOrAddResourceLocked(list, res, *info);
  if (st == nullptr) return;
  list.active_render_pass_dsv = res;
  list.active_render_pass_discards = ds->depth_store_op == render_pass_store_op::discard ||
                                     ds->stencil_store_op == render_pass_store_op::discard;
  if (ds->depth_load_op == render_pass_load_op::discard || ds->stencil_load_op == render_pass_load_op::discard) {
    st->content_discarded = true;
  }
  st->dsv_bound = true;
  if (writable) {
    if (st->readable_seen ||
        (st->planes[0].known && IsCompatibleComputeReadState(st->planes[0].state)) ||
        (st->planes[1].known && IsCompatibleComputeReadState(st->planes[1].state))) {
      st->post_write = true;
    } else {
      st->dsv_writable_seen = true;
    }
  } else {
    st->dsv_readonly_seen = true;
  }
  if (ds->depth_load_op == render_pass_load_op::clear && std::isfinite(ds->clear_depth)) {
    st->clear_depth = ds->clear_depth;
  }
}

void RrObserver::OnEndRenderPass(ID3D12GraphicsCommandList* native_list) {
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;
  list.in_render_pass = false;
  if (list.active_render_pass_dsv != nullptr) {
    ListResourceState* st = nullptr;
    if (const auto rit = list.resources.find(list.active_render_pass_dsv); rit != list.resources.end()) {
      st = &rit->second;
    } else if (const auto live = live_resources_.find(list.active_render_pass_dsv);
               live != live_resources_.end() && live->second.device_gen == list.device_gen &&
               live->second.qualified_format) {
      st = FindOrAddResourceLocked(list, list.active_render_pass_dsv, live->second);
    }
    if (st != nullptr && list.active_render_pass_discards) {
      st->content_discarded = true;
    }
  }
  list.active_render_pass_dsv = nullptr;
  list.active_render_pass_discards = false;
}

void RrObserver::OnClearDsv(ID3D12GraphicsCommandList* native_list, uint64_t dsv_view_handle,
                            ID3D12Resource* current_resource, bool clear_depth_flag, float clear_depth,
                            bool /*clear_stencil_flag*/, bool current_authoritative) {
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;

  ID3D12Resource* res = nullptr;
  const ResourceRecord* info = nullptr;
  bool writable = true;
  const DsvResolveStatus status =
      ResolveDsvLocked(list, dsv_view_handle, current_resource, current_authoritative, res, info, writable);
  if (status == DsvResolveStatus::CONFLICT_OR_UNKNOWN) {
    list.dsv_ownership_conflict = true;
    return;
  }
  if (status != DsvResolveStatus::RESOLVED || !info->qualified_format) return;

  ListResourceState* const st = FindOrAddResourceLocked(list, res, *info);
  if (st == nullptr) return;
  if (st->readable_seen ||
      (st->planes[0].known && IsCompatibleComputeReadState(st->planes[0].state)) ||
      (st->planes[1].known && IsCompatibleComputeReadState(st->planes[1].state))) {
    st->post_write = true;
  }
  if (clear_depth_flag && std::isfinite(clear_depth)) {
    st->clear_depth = clear_depth;
  }
}

void RrObserver::OnWriteDestination(ID3D12GraphicsCommandList* native_list, ID3D12Resource* dest_resource) {
  if (!IsObserving() || native_list == nullptr || dest_resource == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;
  if (const auto it = list.resources.find(dest_resource); it != list.resources.end()) {
    it->second.post_write = true;
  }
}

void RrObserver::OnExecuteBundle(ID3D12GraphicsCommandList* native_list) {
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  lit->second.bundle_executed = true;
}

void RrObserver::OnReShadeBarrier(ID3D12GraphicsCommandList* native_list, std::span<ID3D12Resource* const> resources) {
  if (!IsObserving() || native_list == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;

  if (list.native_barrier_calls <= list.reshade_barrier_acks) {
    list.unobserved_barrier_seen = true;
    for (ID3D12Resource* res : resources) {
      if (res == nullptr) continue;
      if (const auto it = list.resources.find(res); it != list.resources.end()) {
        it->second.reshade_mismatch = true;
      } else if (const auto live = live_resources_.find(res);
                 live != live_resources_.end() && live->second.device_gen == list.device_gen &&
                 live->second.qualified_format) {
        if (ListResourceState* const st = FindOrAddResourceLocked(list, res, live->second)) {
          st->reshade_mismatch = true;
        }
      }
    }
    return;
  }

  list.reshade_barrier_acks = list.native_barrier_calls;
  for (ID3D12Resource* res : resources) {
    if (res == nullptr) continue;
    const auto live = live_resources_.find(res);
    if (live == live_resources_.end() || live->second.device_gen != list.device_gen || !live->second.qualified_format) {
      continue;
    }
    const auto it = list.resources.find(res);
    if (it == list.resources.end() || !it->second.native_barrier_seen) {
      if (ListResourceState* const st = FindOrAddResourceLocked(list, res, live->second)) {
        st->reshade_mismatch = true;
      }
    }
  }
}

void RrObserver::ApplyTransitionToPlane(PlaneState& plane, D3D12_RESOURCE_BARRIER_FLAGS flags,
                                        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  if (plane.conflict) return;
  if (flags == D3D12_RESOURCE_BARRIER_FLAG_NONE) {
    if (plane.split_open) {
      plane.conflict = true;
      plane.known = false;
      return;
    }
    if (plane.known && plane.state != before) {
      plane.conflict = true;
      plane.known = false;
      return;
    }
    plane.known = true;
    plane.state = after;
    return;
  }
  if (flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) {
    if (plane.split_open || (plane.known && plane.state != before)) {
      plane.conflict = true;
      plane.known = false;
      return;
    }
    plane.split_open = true;
    plane.split_before = before;
    plane.split_after = after;
    plane.known = false;
    return;
  }
  if (flags == D3D12_RESOURCE_BARRIER_FLAG_END_ONLY) {
    if (!plane.split_open || plane.split_before != before || plane.split_after != after) {
      plane.conflict = true;
      plane.known = false;
      return;
    }
    plane.split_open = false;
    plane.known = true;
    plane.state = after;
    return;
  }
  plane.conflict = true;
  plane.known = false;
}

void RrObserver::OnNativeResourceBarrier(ID3D12GraphicsCommandList* native_list, UINT count,
                                         const D3D12_RESOURCE_BARRIER* barriers) {
  if (!IsObserving() || native_list == nullptr || count == 0u || barriers == nullptr) return;
  if (ShouldIgnoreOwnBarrier(native_list)) return;
  {
    // Fast path for unregistered lists (private lists, compute/copy lists): shared lock lookup only.
    const std::shared_lock shared(mutex_);
    if (!lists_.contains(native_list)) return;
  }
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;
  ++list.native_barrier_calls;
  total_native_barriers_.fetch_add(count, std::memory_order_relaxed);

  for (UINT i = 0u; i < count; ++i) {
    const D3D12_RESOURCE_BARRIER& b = barriers[i];
    if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
      ID3D12Resource* const res = b.Transition.pResource;
      if (res == nullptr) continue;
      // Never dereference unknown bare pointers; only look up tracked live resources on this device.
      const auto rit = live_resources_.find(res);
      if (rit == live_resources_.end() || rit->second.device_gen != list.device_gen) {
        if (const auto existing = list.resources.find(res); existing != list.resources.end()) {
          existing->second.destroyed_or_reused = true;
        }
        continue;
      }
      if (!rit->second.qualified_format) continue;

      ListResourceState* const st = FindOrAddResourceLocked(list, res, rit->second);
      if (st == nullptr) continue;
      st->native_barrier_seen = true;
      const UINT sub = b.Transition.Subresource;
      if (sub == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        ApplyTransitionToPlane(st->planes[0], b.Flags, b.Transition.StateBefore, b.Transition.StateAfter);
        ApplyTransitionToPlane(st->planes[1], b.Flags, b.Transition.StateBefore, b.Transition.StateAfter);
      } else if (sub == 0u) {
        ApplyTransitionToPlane(st->planes[0], b.Flags, b.Transition.StateBefore, b.Transition.StateAfter);
      } else if (sub == 1u) {
        ApplyTransitionToPlane(st->planes[1], b.Flags, b.Transition.StateBefore, b.Transition.StateAfter);
      } else {
        st->planes[0].conflict = true;
        st->planes[1].conflict = true;
        st->planes[0].known = false;
        st->planes[1].known = false;
      }
      if (st->readable_seen && !IsReadOnlyResourceState(b.Transition.StateAfter)) {
        st->post_write = true;
      }
      if ((b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE || b.Flags == D3D12_RESOURCE_BARRIER_FLAG_END_ONLY) &&
          IsCompatibleComputeReadState(b.Transition.StateAfter)) {
        st->readable_seen = true;
      }
    } else if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
      // Either null end of an aliasing barrier is a wildcard (can alias any heap-sharing resource).
      if (b.Aliasing.pResourceBefore == nullptr || b.Aliasing.pResourceAfter == nullptr) {
        list.wildcard_aliasing_seen = true;
      }
      auto mark_aliased = [&](ID3D12Resource* res) {
        if (res == nullptr) return;
        if (const auto it = list.resources.find(res); it != list.resources.end()) {
          it->second.aliased = true;
          it->second.planes[0].known = false;
          it->second.planes[1].known = false;
          return;
        }
        const auto live = live_resources_.find(res);
        if (live != live_resources_.end() && live->second.device_gen == list.device_gen && live->second.qualified_format) {
          if (ListResourceState* const st = FindOrAddResourceLocked(list, res, live->second)) {
            st->aliased = true;
            st->native_barrier_seen = true;
          }
        }
      };
      mark_aliased(b.Aliasing.pResourceBefore);
      mark_aliased(b.Aliasing.pResourceAfter);
    } else if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV) {
      if (b.UAV.pResource != nullptr) {
        if (const auto it = list.resources.find(b.UAV.pResource); it != list.resources.end()) {
          it->second.planes[0].conflict = true;
          it->second.planes[1].conflict = true;
          it->second.planes[0].known = false;
          it->second.planes[1].known = false;
        }
      }
    }
  }
}

void RrObserver::OnNativeEnhancedBarrier(ID3D12GraphicsCommandList* native_list, UINT32 num_groups,
                                         const D3D12_BARRIER_GROUP* /*groups*/) {
  if (!IsObserving() || native_list == nullptr || num_groups == 0u) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  lit->second.enhanced_barrier_seen = true;
  total_enhanced_barriers_.fetch_add(num_groups, std::memory_order_relaxed);
}

void RrObserver::OnNativeDiscardResource(ID3D12GraphicsCommandList* native_list, ID3D12Resource* resource) {
  if (!IsObserving() || native_list == nullptr || resource == nullptr) return;
  const std::unique_lock lock(mutex_);
  const auto lit = lists_.find(native_list);
  if (lit == lists_.end()) return;
  ListRecord& list = lit->second;
  total_discards_.fetch_add(1u, std::memory_order_relaxed);

  const auto rit = live_resources_.find(resource);
  if (rit == live_resources_.end() || rit->second.device_gen != list.device_gen || !rit->second.qualified_format) {
    if (const auto it = list.resources.find(resource); it != list.resources.end()) {
      it->second.content_discarded = true;
    }
    return;
  }
  if (ListResourceState* const st = FindOrAddResourceLocked(list, resource, rit->second)) {
    st->content_discarded = true;
  }
}

bool RrObserver::HooksHealthyForList(ID3D12GraphicsCommandList* native_list) const {
  if (native_list == nullptr) return false;
  const std::shared_lock lock(mutex_);
  const auto it = lists_.find(native_list);
  return it != lists_.end() && it->second.hooks_healthy;
}

void RrObserver::ConsumeDiscard(ID3D12GraphicsCommandList* native_list, ID3D12Device* native_device) {
  if (!IsArmed()) return;
  const std::unique_lock lock(mutex_);
  uint64_t dev_gen = 0u;
  DeviceRecord* dev_rec = nullptr;
  if (native_device != nullptr) {
    if (const auto dit = devices_.find(native_device); dit != devices_.end()) {
      dev_gen = dit->second.device_gen;
      dev_rec = &dit->second;
    }
  }
  if (dev_gen == 0u && native_list != nullptr) {
    if (const auto lit = lists_.find(native_list); lit != lists_.end()) {
      dev_gen = lit->second.device_gen;
      if (const auto dit = devices_.find(lit->second.native_device); dit != devices_.end()) {
        dev_rec = &dit->second;
      }
    }
  }
  if (dev_gen == 0u) return;
  if (dev_rec != nullptr) {
    ++dev_rec->eval_epoch;
    dev_rec->last_main_handle = nullptr;
    dev_rec->last_width = 0u;
    dev_rec->last_height = 0u;
  }
  ClearDeviceWindowsLocked(dev_gen, false);
}

RrProofResult RrObserver::EvaluateAndConsume(const RrProofRequest& request) {
  RrProofResult out{};
  out.dlss_depth_inverted = request.dlss_depth_inverted;
  if (!IsObserving()) {
    out.reason = RrRejectReason::DISABLED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (request.native_device == nullptr || request.native_list == nullptr) {
    out.reason = RrRejectReason::LIST_UNTRACKED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  const std::unique_lock lock(mutex_);
  const auto dev_it = devices_.find(request.native_device);
  const auto lit = lists_.find(request.native_list);
  if (lit == lists_.end()) {
    if (request.consume && dev_it != devices_.end()) {
      ++dev_it->second.eval_epoch;
      ClearDeviceWindowsLocked(dev_it->second.device_gen, false);
    }
    out.reason = RrRejectReason::LIST_UNTRACKED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  ListRecord& list = lit->second;
  out.device_gen = list.device_gen;
  out.list_gen = list.list_gen;
  out.reset_gen = list.reset_gen;
  out.native_barrier_calls = list.native_barrier_calls;

  if (dev_it == devices_.end() || dev_it->second.device_gen != list.device_gen) {
    if (request.consume) {
      ClearDeviceWindowsLocked(list.device_gen, false);
    }
    out.reason = RrRejectReason::LIST_UNTRACKED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  DeviceRecord& dev = dev_it->second;

  struct ConsumeGuard {
    RrObserver* self;
    DeviceRecord* dev;
    bool active;
    ~ConsumeGuard() {
      if (active) {
        ++dev->eval_epoch;
        self->ClearDeviceWindowsLocked(dev->device_gen, false);
      }
    }
  } guard{this, &dev, request.consume};

  if (!list.hooks_healthy) {
    out.reason = RrRejectReason::OBSERVER_UNHEALTHY;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (!list.observed_from_reset) {
    out.reason = RrRejectReason::UNOBSERVED_INTERVAL;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  if (request.depth_region.x != 0u || request.depth_region.y != 0u) {
    out.reason = RrRejectReason::NONZERO_ORIGIN;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  const uint32_t target_w = request.depth_region.width != 0u ? request.depth_region.width : request.render_size.width;
  const uint32_t target_h = request.depth_region.height != 0u ? request.depth_region.height : request.render_size.height;
  if (target_w < 16u || target_h < 16u || target_w > 4096u || target_h > 4096u) {
    out.reason = RrRejectReason::INVALID_RENDER_REGION;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (!request.render_size.Empty() && (request.render_size.width != target_w || request.render_size.height != target_h)) {
    out.reason = RrRejectReason::INVALID_RENDER_REGION;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  out.width = target_w;
  out.height = target_h;

  const bool handle_switched =
      (dev.last_main_handle != nullptr && request.main_handle != nullptr && request.main_handle != dev.last_main_handle);
  const bool size_switched =
      (dev.last_width != 0u && dev.last_height != 0u && (target_w != dev.last_width || target_h != dev.last_height));
  if (request.consume) {
    if (request.main_handle != nullptr) dev.last_main_handle = request.main_handle;
    dev.last_width = target_w;
    dev.last_height = target_h;
  }
  if (handle_switched || size_switched) {
    out.reason = RrRejectReason::CONTEXT_CHANGED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  if (list.in_render_pass) {
    out.reason = RrRejectReason::RENDER_PASS_ACTIVE;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.enhanced_barrier_seen) {
    out.reason = RrRejectReason::ENHANCED_BARRIER;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.wildcard_aliasing_seen) {
    out.reason = RrRejectReason::WILDCARD_ALIASING;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.unobserved_barrier_seen) {
    out.reason = RrRejectReason::UNOBSERVED_BARRIER;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.dsv_ownership_conflict) {
    out.reason = RrRejectReason::DSV_OWNERSHIP_CONFLICT;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.record_overflow) {
    out.reason = RrRejectReason::RECORD_OVERFLOW;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (list.bundle_executed) {
    out.reason = RrRejectReason::BUNDLE_EXECUTED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  struct Match {
    ID3D12Resource* resource = nullptr;
    const ResourceRecord* info = nullptr;
    const ListResourceState* state = nullptr;
  };

  std::vector<Match> dsv_matches;
  std::vector<Match> non_dsv_matches;
  bool destroyed_dsv_seen = false;

  for (const auto& [res, st] : list.resources) {
    if (res == request.rr_depth) continue;
    const auto live = live_resources_.find(res);
    if (live == live_resources_.end() || live->second.device_gen != list.device_gen ||
        live->second.resource_gen != st.resource_gen || st.destroyed_or_reused) {
      if (st.dsv_bound) destroyed_dsv_seen = true;
      continue;
    }
    const ResourceRecord& info = live->second;
    if (!info.qualified_format) continue;
    if (info.desc.Width != target_w || info.desc.Height != target_h) continue;

    ++out.matching_format_size_count;
    if (st.dsv_bound) {
      dsv_matches.push_back({res, &info, &st});
    } else {
      non_dsv_matches.push_back({res, &info, &st});
    }
  }

  out.dsv_candidate_count = static_cast<uint32_t>(dsv_matches.size());

  if (dsv_matches.empty()) {
    if (destroyed_dsv_seen) {
      out.reason = RrRejectReason::DESTROYED_OR_REUSED;
      out.category = "INSUFFICIENT_STATE_EVIDENCE";
    } else if (!non_dsv_matches.empty()) {
      const ListResourceState& nst = *non_dsv_matches.front().state;
      out.candidate_desc = FormatResourceDesc(non_dsv_matches.front().info->desc);
      out.plane0_known = nst.planes[0].known;
      out.plane1_known = nst.planes[1].known;
      out.plane0_state = nst.planes[0].state;
      out.plane1_state = nst.planes[1].state;
      out.post_write = nst.post_write;
      out.dsv_writable_seen = nst.dsv_writable_seen;
      out.dsv_readonly_seen = nst.dsv_readonly_seen;
      out.reason = RrRejectReason::NO_DSV_EVIDENCE;
      out.category = "INSUFFICIENT_STATE_EVIDENCE";
    } else {
      out.reason = RrRejectReason::NO_RESOURCE;
      out.category = "NO_RESOURCE";
    }
    return out;
  }

  if (dsv_matches.size() > 1u) {
    const ListResourceState& fst = *dsv_matches.front().state;
    out.candidate_desc = FormatResourceDesc(dsv_matches.front().info->desc);
    out.plane0_known = fst.planes[0].known;
    out.plane1_known = fst.planes[1].known;
    out.plane0_state = fst.planes[0].state;
    out.plane1_state = fst.planes[1].state;
    out.post_write = fst.post_write;
    out.dsv_writable_seen = fst.dsv_writable_seen;
    out.dsv_readonly_seen = fst.dsv_readonly_seen;
    out.reason = RrRejectReason::AMBIGUOUS_CANDIDATE;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  const Match& m = dsv_matches.front();
  const ListResourceState& st = *m.state;
  out.resource_gen = m.info->resource_gen;
  out.candidate_desc = FormatResourceDesc(m.info->desc);
  out.plane0_known = st.planes[0].known;
  out.plane1_known = st.planes[1].known;
  out.plane0_state = st.planes[0].state;
  out.plane1_state = st.planes[1].state;
  out.post_write = st.post_write;
  out.dsv_writable_seen = st.dsv_writable_seen;
  out.dsv_readonly_seen = st.dsv_readonly_seen;

  if (st.destroyed_or_reused) {
    out.reason = RrRejectReason::DESTROYED_OR_REUSED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (st.aliased) {
    out.reason = RrRejectReason::ALIASING_BARRIER;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (st.content_discarded) {
    out.reason = RrRejectReason::CONTENT_DISCARDED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (st.reshade_mismatch) {
    out.reason = RrRejectReason::RESHADE_MISMATCH;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (st.planes[0].conflict || st.planes[1].conflict) {
    out.reason = RrRejectReason::STATE_CONFLICT;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (st.planes[0].split_open || st.planes[1].split_open) {
    out.reason = RrRejectReason::SPLIT_UNCLOSED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (!st.planes[1].known) {
    out.reason = RrRejectReason::PLANE1_UNKNOWN;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }
  if (!IsSupportedStencilCopyState(st.planes[1].state)) {
    out.reason = RrRejectReason::PLANE1_STATE_UNSUPPORTED;
    out.category = "INSUFFICIENT_STATE_EVIDENCE";
    return out;
  }

  // Native depth direction: determined from DSV clear value on this list, never from RR's linearized depth flag.
  if (st.clear_depth.has_value()) {
    if (*st.clear_depth <= 0.001f) {
      out.inverted = true;
      out.depth_direction_source = "dsv_clear_0";
    } else if (*st.clear_depth >= 0.999f) {
      out.inverted = false;
      out.depth_direction_source = "dsv_clear_1";
    } else {
      out.inverted = true;
      out.depth_direction_source = "wuwa_native_reversed_z_default";
    }
  } else {
    out.inverted = true;
    out.depth_direction_source = "wuwa_native_reversed_z_default";
  }

  out.ok = true;
  out.reason = RrRejectReason::NONE;
  out.category = "READABLE_OK";
  out.candidate = m.resource;
  return out;
}

}  // namespace calibra::addon
