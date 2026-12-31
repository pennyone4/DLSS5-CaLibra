#pragma once

#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "nr/timeline.hpp"
#include "vk/nr_functions.hpp"

namespace calibra::vk {
// `signal`: signals `semaphore` to `value` on `queue` (an opaque present-queue identity the Timeline keeps): ReShade's command_queue::signal in
// the add-on (present event, ReShade holds the queue's lock), a native submit in the smokes. False when it could not be submitted.
using QueueSignal = std::function<bool(void* queue, VkSemaphore semaphore, uint64_t value)>;

class NrCompletion {
 public:
  // An unsubmitted recording can be dropped only after both its elapsed time and frame age reach these limits.
  static constexpr std::chrono::seconds STALE_AGE{2};
  static constexpr uint64_t STALE_FRAMES = 8u;

  static std::unique_ptr<NrCompletion> Create(const NrFunctions& functions, VkDevice device, QueueSignal signal, std::string* error);
  ~NrCompletion();  // FreeAll when the owner did not (the device must still be alive and idle)
  NrCompletion(const NrCompletion&) = delete;
  NrCompletion& operator=(const NrCompletion&) = delete;

  [[nodiscard]] nr::Timeline& Timeline() { return *timeline_; }  // generic ctor: Completed = counter, Signal = signal_, Wait = vkWaitSemaphores
  VkEvent EventFor(uint64_t token, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  // The list holding `tokens` was submitted (execute_command_list, before the native submit): DropStale leaves them alone. A token DropStale
  // already dropped after STALE_AGE and STALE_FRAMES may execute after its protected resources were released; logged once.
  void Executed(std::span<const uint64_t> tokens);
  void Reexecuted(std::span<const uint64_t> tokens, uint64_t first_token, void* queue);
  void Recycle(std::span<const uint64_t> tokens);
  // Drop never-executed recordings once both STALE_AGE and STALE_FRAMES are reached. Log the first such drop.
  void DropStale(std::chrono::steady_clock::time_point now, uint64_t frame);
  // The game idled the device (the vkDestroyDevice detour): nothing is in flight, so every token and every frame is complete, and the frame
  // signal is no longer submitted (no queue is touched during the device's destruction). Teardown only.
  void DeviceIdle();
  bool WaitSubmitted(std::chrono::milliseconds cap);
  [[nodiscard]] bool DeviceLost() const { return lost_.load(std::memory_order_acquire); }  // a query returned VK_ERROR_DEVICE_LOST
  // Asks the device directly (the frame semaphore's counter): true once it is lost. The present's check, before anything else runs.
  [[nodiscard]] bool PollDeviceLost();
  // Device idle (the vkDestroyDevice detour): destroy the semaphore and every event. After it every query says complete.
  void FreeAll();
  void Abandon();

 private:
  NrCompletion(const NrFunctions& functions, VkDevice device, QueueSignal signal);

  struct Entry {
    VkEvent event = VK_NULL_HANDLE;
    std::chrono::steady_clock::time_point issued;
    uint64_t issue_frame = 0u;
    bool executed = false;
    bool dropped = false;
  };

  // The Timeline's probe.
  bool EventSet(uint64_t token);

  NrFunctions functions_;
  VkDevice device_;
  QueueSignal signal_;
  VkSemaphore semaphore_ = VK_NULL_HANDLE;
  std::atomic<uint64_t> submitted_{0u};  // the highest value whose signal was submitted: Wait never waits past it
  std::atomic<bool> lost_{false};
  std::atomic<bool> freed_{false};
  std::atomic<bool> signal_failed_logged_{false};
  std::unique_ptr<nr::Timeline> timeline_;

  std::mutex mutex_;
  std::map<uint64_t, Entry> entries_;  // by token
  std::vector<VkEvent> pool_;          // reset, unused
  std::atomic<bool> idle_{false};      // DeviceIdle: read by the frame functions without the mutex too
  bool stale_logged_ = false;
  bool late_submit_logged_ = false;
};

}  // namespace calibra::vk
