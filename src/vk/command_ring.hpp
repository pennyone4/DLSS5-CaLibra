#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

#include "vk/nr_functions.hpp"

namespace calibra::vk {
class CommandRing {
 public:
  static constexpr uint32_t SLOTS = 6u;  // a pool, a buffer and a fence each; DXVK and others keep three frames in flight

  // nullptr with `error` when a pool, a buffer or a fence could not be made (nothing is left allocated then).
  static std::unique_ptr<CommandRing> Create(const NrFunctions& functions, VkDevice device, uint32_t family, std::string* error);
  ~CommandRing() = default;
  CommandRing(const CommandRing&) = delete;
  CommandRing& operator=(const CommandRing&) = delete;

  enum class Status : uint8_t {
    READY,  // done
    BUSY,
    TIMEOUT,
    LOST,    // VK_ERROR_DEVICE_LOST
    FAILED,  // any other error
  };
  // The current slot's buffer, its pool reset and the buffer begun (one-time submit), in `*buffer`. A slot begun and never submitted is reset again by
  // the next Begin.
  Status Begin(VkCommandBuffer* buffer);
  // HUD-less (design §4): the slot the next Begin uses; whether a slot's last submission finished; whether the next `count` slots are
  // free. None of them waits.
  [[nodiscard]] uint32_t Current() const { return current_; }
  [[nodiscard]] bool SlotFree(uint32_t index) const;
  [[nodiscard]] bool SlotsFree(uint32_t count) const;
  // Ends the begun buffer and submits it to `queue` (the effect queue, through the game's chain: ReShade's hook flushes its immediate list first) with the
  // slot's fence; the ring moves on. The failing call's VkResult otherwise (the slot stays free).
  VkResult Submit(VkQueue queue, std::span<const VkSemaphore> present_waits = {});
  Status WaitForQueue(const std::function<bool(VkFence)>& flush, std::chrono::milliseconds cap);
  // The game's NGX shutdown: every slot's last submission (and a pending wait) finished within `cap`. False on a timeout or a loss.
  bool WaitIdle(std::chrono::milliseconds cap);
  // The device is idle (the vkDestroyDevice detour): the pools (their buffers with them) and the fences go. Idempotent.
  void Destroy();

 private:
  CommandRing(const NrFunctions& functions, VkDevice device) : functions_(functions), device_(device) {}

  struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    VkSemaphore relay = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;  // created signalled: a slot never submitted is free
  };

  NrFunctions functions_;
  VkDevice device_;
  std::array<Slot, SLOTS> slots_ = {};
  VkFence wait_fence_ = VK_NULL_HANDLE;
  bool wait_pending_ = false;
  uint32_t current_ = 0u;
  bool begun_ = false;
};

}  // namespace calibra::vk
