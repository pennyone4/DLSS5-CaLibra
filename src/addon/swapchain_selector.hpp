#pragma once

#include <chrono>

namespace calibra::addon {
class SwapchainSelector {
 public:
  explicit SwapchainSelector(std::chrono::milliseconds handover = std::chrono::seconds(1)) : handover_(handover) {}

  bool OnPresent(const void* swapchain, std::chrono::steady_clock::time_point now);
  [[nodiscard]] const void* Primary() const { return primary_; }

 private:
  std::chrono::milliseconds handover_;
  const void* primary_ = nullptr;
  std::chrono::steady_clock::time_point last_present_;
};

}  // namespace calibra::addon
