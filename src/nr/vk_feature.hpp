#pragma once

#include "nr/feature.hpp"
#include "nr/snippet.hpp"

namespace calibra::nr {
class VkFeature final : public FeatureInterface {
 public:
  explicit VkFeature(const Snippet& snippet);
  ~VkFeature() override;
  VkFeature(const VkFeature&) = delete;
  VkFeature& operator=(const VkFeature&) = delete;

  NVSDK_NGX_Result Create(ID3D12GraphicsCommandList* list, const CreateInfo& info) override;
  NVSDK_NGX_Result Evaluate(ID3D12GraphicsCommandList* list, const EvaluateInputs& inputs, const Controls& controls) override;
  NVSDK_NGX_Result Release() override;
  void Abandon() override;
  [[nodiscard]] bool Created() const override { return handle_ != nullptr; }
  [[nodiscard]] Size Capacity() const override { return capacity_; }
  [[nodiscard]] RecordedModel Model() const override { return DescribeModel(network_, has_evaluation_, last_style_); }
  [[nodiscard]] std::string Diagnostic(uint32_t pass) const override;

 private:
  const Snippet& snippet_;
  NVSDK_NGX_Parameter* parameters_ = nullptr;
  NVSDK_NGX_Handle* handle_ = nullptr;
  Size capacity_;
  std::string network_;
  uint64_t enabled_evaluations_ = 0u;
  uint32_t last_style_ = 0u;
  uint32_t last_mask_mode_ = 0u;
  bool last_enabled_ = false;
  bool has_evaluation_ = false;
};

}  // namespace calibra::nr
