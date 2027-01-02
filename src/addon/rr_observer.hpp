#pragma once

#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "nr/types.hpp"

namespace reshade::api {
struct render_pass_depth_stencil_desc;
}

namespace calibra::addon {
enum class RrRejectReason : uint8_t {
  NONE = 0u,
  DISABLED,
  OBSERVER_UNHEALTHY,
  UNOBSERVED_INTERVAL,
  LIST_UNTRACKED,
  NONZERO_ORIGIN,
  INVALID_RENDER_REGION,
  RENDER_PASS_ACTIVE,
  ENHANCED_BARRIER,
  WILDCARD_ALIASING,
  RECORD_OVERFLOW,
  UNOBSERVED_BARRIER,
  BUNDLE_EXECUTED,
  NO_RESOURCE,
  NO_DSV_EVIDENCE,
  AMBIGUOUS_CANDIDATE,
  DESTROYED_OR_REUSED,
  ALIASING_BARRIER,
  CONTENT_DISCARDED,
  POST_WRITE,
  RESHADE_MISMATCH,
  PLANE0_UNKNOWN,
  PLANE1_UNKNOWN,
  SPLIT_UNCLOSED,
  STATE_CONFLICT,
  DSV_OWNERSHIP_CONFLICT,
  CONTEXT_CHANGED,
  NOT_READABLE,
  PLANE1_STATE_UNSUPPORTED,
  COUNT,
};

[[nodiscard]] std::string_view RrRejectReasonName(RrRejectReason reason) noexcept;
[[nodiscard]] std::string FormatD3D12ResourceStates(D3D12_RESOURCE_STATES states);
[[nodiscard]] bool IsCompatibleComputeReadState(D3D12_RESOURCE_STATES state) noexcept;
[[nodiscard]] bool IsSupportedStencilCopyState(D3D12_RESOURCE_STATES state) noexcept;
[[nodiscard]] bool IsQualifiedStencilDepthDesc(const D3D12_RESOURCE_DESC& desc) noexcept;

// Projection counterexample helper: demonstrates what ReShade's simplified barrier callback preserves
// (resource, state_before, state_after) vs what native D3D12_RESOURCE_BARRIER actually carries.
struct SimplifiedBarrierProjection {
  ID3D12Resource* resource = nullptr;
  D3D12_RESOURCE_STATES before = D3D12_RESOURCE_STATE_COMMON;
  D3D12_RESOURCE_STATES after = D3D12_RESOURCE_STATE_COMMON;
  friend bool operator==(const SimplifiedBarrierProjection&, const SimplifiedBarrierProjection&) = default;
};

[[nodiscard]] SimplifiedBarrierProjection ProjectToSimplifiedBarrier(const D3D12_RESOURCE_BARRIER& barrier) noexcept;

struct RrProofRequest {
  ID3D12Device* native_device = nullptr;
  ID3D12GraphicsCommandList* native_list = nullptr;
  ID3D12Resource* rr_depth = nullptr;
  nr::Rect depth_region{};
  nr::Size render_size{};
  const void* main_handle = nullptr;
  bool dlss_depth_inverted = false;
  bool consume = true;
};

struct RrProofResult {
  bool ok = false;
  RrRejectReason reason = RrRejectReason::NO_RESOURCE;
  std::string_view category = "NO_RESOURCE";  // READABLE_OK, NO_RESOURCE, INSUFFICIENT_STATE_EVIDENCE
  ID3D12Resource* candidate = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  bool inverted = true;
  std::string_view depth_direction_source = "wuwa_native_reversed_z_default";
  bool dlss_depth_inverted = false;
  uint64_t device_gen = 0u;
  uint64_t list_gen = 0u;
  uint64_t reset_gen = 0u;
  uint64_t resource_gen = 0u;
  D3D12_RESOURCE_STATES plane0_state = D3D12_RESOURCE_STATE_COMMON;
  D3D12_RESOURCE_STATES plane1_state = D3D12_RESOURCE_STATE_COMMON;
  bool plane0_known = false;
  bool plane1_known = false;
  bool post_write = false;
  bool dsv_writable_seen = false;
  bool dsv_readonly_seen = false;
  uint32_t matching_format_size_count = 0u;
  uint32_t dsv_candidate_count = 0u;
  uint32_t native_barrier_calls = 0u;
  std::string candidate_desc;
  std::string_view source = "stencil_plane_copy";
};

class RrObserver {
 public:
  static constexpr size_t MAX_TRACKED_RESOURCES_PER_LIST = 256u;

  static RrObserver& Instance();

  // Lock-free, zero-allocation state checks: MUST be called before Instance() on cold paths.
  [[nodiscard]] static bool IsArmed() noexcept { return s_armed_.load(std::memory_order_acquire); }
  [[nodiscard]] static bool IsObserving() noexcept { return s_observing_.load(std::memory_order_acquire); }
  [[nodiscard]] static bool IsEnabled() noexcept { return IsArmed(); }
  [[nodiscard]] static bool IsInstantiatedForTest() noexcept { return s_instantiated_.load(std::memory_order_acquire); }

  // Arms idle-tier tracking (only when ProcessPersonTable() matches). Disarming also stops observing.
  void SetArmed(bool armed);
  // Enters or leaves active observing tier. Leaving observing clears all list windows and observed_from_reset flags.
  void SetObserving(bool observing);
  // Convenience for tests: true arms and enters observing; false disarms completely.
  void SetEnabled(bool enabled);
  [[nodiscard]] bool Enabled() const noexcept { return IsObserving(); }

  // Thread-local RAII guard to suppress native ResourceBarrier hooks for our own commands on `list`.
  class ScopedIgnoreOwnBarriers {
   public:
    explicit ScopedIgnoreOwnBarriers(ID3D12GraphicsCommandList* list) noexcept;
    ~ScopedIgnoreOwnBarriers() noexcept;
    ScopedIgnoreOwnBarriers(const ScopedIgnoreOwnBarriers&) = delete;
    ScopedIgnoreOwnBarriers& operator=(const ScopedIgnoreOwnBarriers&) = delete;

   private:
    ID3D12GraphicsCommandList* prev_list_ = nullptr;
    uint32_t prev_depth_ = 0u;
  };

  // Function-pointer adapter for PersonDepthClone::PersonDepthCloneParams::suppress_barriers.
  static void SuppressOwnBarriers(ID3D12GraphicsCommandList* list, bool enter) noexcept;

  // Pins MinHook permanently in add-on mode once native hooks are first installed.
  void SetPinOnFirstHook(bool pin) noexcept { pin_on_first_hook_.store(pin, std::memory_order_release); }
  void PinForProcess() noexcept;

  // Test-only clean teardown of hooks installed by this observer (never uses MH_ALL_HOOKS).
  void ShutdownForTest();

  // Device, resource, view, and command-list lifecycle notifications (ReShade-free native pointers).
  uint64_t OnInitDevice(ID3D12Device* native_device);
  void OnDestroyDevice(ID3D12Device* native_device);

  // Only tracks resources carrying D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL.
  uint64_t OnInitResource(ID3D12Device* native_device, ID3D12Resource* resource, const D3D12_RESOURCE_DESC& desc);
  void OnDestroyResource(ID3D12Device* native_device, ID3D12Resource* resource);

  void OnInitDsvView(ID3D12Device* native_device, uint64_t view_handle, ID3D12Resource* resource, bool writable);
  void OnDestroyDsvView(ID3D12Device* native_device, uint64_t view_handle);

  // Registers a DIRECT list. Installs native vtable hooks only when IsObserving() is true;
  // in idle tier, registers the list unhooked (hooks install lazily on first observing entry / next Reset).
  bool OnInitCommandList(ID3D12Device* native_device, ID3D12GraphicsCommandList* native_list,
                         D3D12_COMMAND_LIST_TYPE type);
  void OnDestroyCommandList(ID3D12GraphicsCommandList* native_list);
  void OnResetCommandList(ID3D12GraphicsCommandList* native_list);

  // Lazily installs native barrier hooks for `native_list` upon first observing entry (does not mark observed_from_reset).
  bool EnsureHooksForList(ID3D12GraphicsCommandList* native_list);

  // Command-list DSV / render-pass / clear / copy / bundle / ReShade barrier cross-check notifications.
  // All return immediately after one atomic load while !IsObserving().
  void OnBindDsv(ID3D12GraphicsCommandList* native_list, uint64_t dsv_view_handle,
                 ID3D12Resource* current_resource = nullptr, bool current_authoritative = false);
  void OnBeginRenderPass(ID3D12GraphicsCommandList* native_list,
                         const reshade::api::render_pass_depth_stencil_desc* ds,
                         ID3D12Resource* current_resource, bool current_authoritative = false);
  void OnEndRenderPass(ID3D12GraphicsCommandList* native_list);
  void OnClearDsv(ID3D12GraphicsCommandList* native_list, uint64_t dsv_view_handle,
                  ID3D12Resource* current_resource, bool clear_depth_flag, float clear_depth,
                  bool clear_stencil_flag, bool current_authoritative = false);
  void OnWriteDestination(ID3D12GraphicsCommandList* native_list, ID3D12Resource* dest_resource);
  void OnExecuteBundle(ID3D12GraphicsCommandList* native_list);
  void OnReShadeBarrier(ID3D12GraphicsCommandList* native_list, std::span<ID3D12Resource* const> resources);

  void OnNativeResourceBarrier(ID3D12GraphicsCommandList* native_list, UINT count,
                               const D3D12_RESOURCE_BARRIER* barriers);
  void OnNativeEnhancedBarrier(ID3D12GraphicsCommandList* native_list, UINT32 num_groups,
                               const D3D12_BARRIER_GROUP* groups);
  void OnNativeDiscardResource(ID3D12GraphicsCommandList* native_list, ID3D12Resource* resource);

  // Evaluates whether a unique, live, same-frame R32G8X24_TYPELESS depth-stencil resource on `native_list`
  // is proven readable on plane 1. Consumes and clears the device's observation windows when `consume` is true.
  [[nodiscard]] RrProofResult EvaluateAndConsume(const RrProofRequest& request);

  // Clears every list's current evaluate window on this device without reading (used on ineligible/early-return paths).
  void ConsumeDiscard(ID3D12GraphicsCommandList* native_list, ID3D12Device* native_device = nullptr);

  // Diagnostic counters for tests.
  [[nodiscard]] uint64_t TotalNativeBarriersObserved() const noexcept {
    return total_native_barriers_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] uint64_t TotalEnhancedBarriersObserved() const noexcept {
    return total_enhanced_barriers_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] uint64_t TotalDiscardsObserved() const noexcept {
    return total_discards_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] size_t InstalledHookCountForTest() const;
  [[nodiscard]] bool HooksHealthyForList(ID3D12GraphicsCommandList* native_list) const;

  // Test hook-failure injection: forces the next AttachHooks call to fail.
  void SetForceHookFailureForTest(bool fail) noexcept { force_hook_failure_for_test_.store(fail, std::memory_order_release); }
  // Test helper: skips native vtable hook install so a test can verify "no observer -> never allow".
  void SetSkipHookInstallForTest(bool skip) noexcept { skip_hook_install_for_test_.store(skip, std::memory_order_release); }

 private:
  struct DeviceRecord {
    uint64_t device_gen = 0u;
    uint64_t eval_epoch = 0u;
    const void* last_main_handle = nullptr;
    uint32_t last_width = 0u;
    uint32_t last_height = 0u;
  };

  struct ResourceRecord {
    uint64_t device_gen = 0u;
    uint64_t resource_gen = 0u;
    D3D12_RESOURCE_DESC desc{};
    bool qualified_format = false;
  };

  struct DsvViewKey {
    uint64_t device_gen = 0u;
    uint64_t view_handle = 0u;
    bool operator==(const DsvViewKey&) const = default;
  };

  struct DsvViewKeyHash {
    size_t operator()(const DsvViewKey& k) const noexcept {
      return std::hash<uint64_t>{}(k.device_gen) ^ (std::hash<uint64_t>{}(k.view_handle) * 0x9e3779b97f4a7c15ull);
    }
  };

  struct DsvViewRecord {
    ID3D12Resource* resource = nullptr;
    uint64_t resource_gen = 0u;
    bool writable = true;
    bool conflicted = false;
  };

  struct VtableHookKey {
    void* rb_fn = nullptr;
    void* discard_fn = nullptr;
    bool has_list7 = false;
    void* eb_fn = nullptr;
    bool operator==(const VtableHookKey&) const = default;
  };

  struct VtableHookKeyHash {
    size_t operator()(const VtableHookKey& k) const noexcept {
      size_t h = std::hash<void*>{}(k.rb_fn);
      h ^= std::hash<void*>{}(k.discard_fn) * 0x9e3779b97f4a7c15ull;
      h ^= std::hash<bool>{}(k.has_list7) * 0xbf58476d1ce4e5b9ull;
      h ^= std::hash<void*>{}(k.eb_fn) * 0x94d049bb133111ebull;
      return h;
    }
  };

  enum class DsvResolveStatus : uint8_t { UNBOUND, RESOLVED, CONFLICT_OR_UNKNOWN };

  struct PlaneState {
    bool known = false;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    bool split_open = false;
    D3D12_RESOURCE_STATES split_before = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES split_after = D3D12_RESOURCE_STATE_COMMON;
    bool conflict = false;
  };

  struct ListResourceState {
    uint64_t resource_gen = 0u;
    PlaneState planes[2]{};
    bool dsv_bound = false;
    bool dsv_writable_seen = false;
    bool dsv_readonly_seen = false;
    bool native_barrier_seen = false;
    bool readable_seen = false;
    bool destroyed_or_reused = false;
    bool aliased = false;
    bool content_discarded = false;
    bool post_write = false;
    bool reshade_mismatch = false;
    std::optional<float> clear_depth;
  };

  struct ListRecord {
    ID3D12Device* native_device = nullptr;
    uint64_t device_gen = 0u;
    uint64_t list_gen = 0u;
    uint64_t reset_gen = 1u;
    uint64_t eval_epoch = 0u;
    bool hooks_healthy = false;
    bool observed_from_reset = false;
    bool in_render_pass = false;
    bool active_render_pass_discards = false;
    ID3D12Resource* active_render_pass_dsv = nullptr;
    ID3D12Resource* current_bound_dsv = nullptr;
    bool enhanced_barrier_seen = false;
    bool wildcard_aliasing_seen = false;
    bool unobserved_barrier_seen = false;
    bool dsv_ownership_conflict = false;
    bool record_overflow = false;
    bool bundle_executed = false;
    uint32_t native_barrier_calls = 0u;
    uint32_t reshade_barrier_acks = 0u;
    std::unordered_map<ID3D12Resource*, ListResourceState> resources;
  };

  RrObserver() = default;

  bool EnsureVtableHooks(ID3D12GraphicsCommandList* native_list);
  void ClearListWindowLocked(ListRecord& list, bool reset_render_pass);
  void ClearDeviceWindowsLocked(uint64_t device_gen, bool reset_render_pass);
  ListResourceState* FindOrAddResourceLocked(ListRecord& list, ID3D12Resource* resource,
                                             const ResourceRecord& info);
  DsvResolveStatus ResolveDsvLocked(const ListRecord& list, uint64_t view_handle, ID3D12Resource* current_resource,
                                    bool current_authoritative, ID3D12Resource*& out_resource,
                                    const ResourceRecord*& out_info, bool& out_writable);
  static void ApplyTransitionToPlane(PlaneState& plane, D3D12_RESOURCE_BARRIER_FLAGS flags,
                                     D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept;

  static std::atomic<bool> s_armed_;
  static std::atomic<bool> s_observing_;
  static std::atomic<bool> s_instantiated_;
  std::atomic<bool> pin_on_first_hook_{false};
  std::atomic<bool> force_hook_failure_for_test_{false};
  std::atomic<bool> skip_hook_install_for_test_{false};
  std::atomic<uint64_t> total_native_barriers_{0u};
  std::atomic<uint64_t> total_enhanced_barriers_{0u};
  std::atomic<uint64_t> total_discards_{0u};

  mutable std::shared_mutex mutex_;
  uint64_t next_device_gen_ = 0u;
  uint64_t next_resource_gen_ = 0u;
  uint64_t next_list_gen_ = 0u;

  std::unordered_map<ID3D12Device*, DeviceRecord> devices_;
  std::unordered_map<ID3D12Resource*, ResourceRecord> live_resources_;
  std::unordered_map<DsvViewKey, DsvViewRecord, DsvViewKeyHash> dsv_views_;
  std::unordered_map<ID3D12GraphicsCommandList*, ListRecord> lists_;

  mutable std::mutex hook_mutex_;
  std::unordered_map<VtableHookKey, bool, VtableHookKeyHash> vtable_hook_status_;
  std::vector<void*> installed_targets_;
};

}  // namespace calibra::addon
