#pragma once

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <chrono>
#include <memory>
#include <optional>

#include "nr/host.hpp"
#include "nr/snippet.hpp"
#include "vk/nr_functions.hpp"

namespace calibra::nr {
class VkHost final : public Host {
 public:
  // `adapter`: the DXGI adapter with the device's LUID (QueryMemory). `functions`: the device's own (Transition's barrier); copied.
  VkHost(SnippetConfig config, VulkanBinding binding, Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter, const vk::NrFunctions& functions);
  ~VkHost() override;
  VkHost(const VkHost&) = delete;
  VkHost& operator=(const VkHost&) = delete;

  NVSDK_NGX_Result LoadRuntime() override;                  // snippet_.Load(config_), then BindVulkan; Unload on failure
  void UnloadRuntime() override;                            // snippet_.Unload()
  void AbandonRuntime() override;                           // snippet_.Abandon()
  std::unique_ptr<FeatureInterface> NewFeature() override;  // VkFeature(snippet_)
  MemoryInfo QueryMemory() override;                        // the adapter's LOCAL segment, logged once on failure
  std::optional<uint64_t> QueryRuntimeBytes() override;
  std::chrono::steady_clock::time_point Now() override { return std::chrono::steady_clock::now(); }
  // Every CaLibra image stays in GENERAL: one global memory barrier, ALL_COMMANDS to ALL_COMMANDS, whatever the D3D12 states say.
  void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                  D3D12_RESOURCE_STATES after) override;

  [[nodiscard]] const Snippet& GetSnippet() const { return snippet_; }
  [[nodiscard]] bool LegacyRuntime() const override { return snippet_.LegacyRuntime(); }
  [[nodiscard]] RuntimeLoadProblem LastLoadProblem() const override { return snippet_.LastLoadProblem(); }
  [[nodiscard]] uint32_t LastLoadOsError() const override { return snippet_.LastLoadOsError(); }
  // SnippetConfig::initialize_core_for_device for the next LoadRuntime. The owner decides it at each present (the game created no DLSS on the device
  // yet, so an NGX core already loaded in the process is initialised for it too), not once at creation, which may come before the game's own DLSS.
  void SetInitializeCoreForDevice(bool initialize) { config_.initialize_core_for_device = initialize; }

 private:
  SnippetConfig config_;
  VulkanBinding binding_;
  Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter_;
  vk::NrFunctions functions_;
  Snippet snippet_;
  bool query_memory_failed_logged_ = false;  // log a failed QueryVideoMemoryInfo once, not every frame
};

}  // namespace calibra::nr
