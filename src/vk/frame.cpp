#include "vk/frame.hpp"

#include <atomic>
#include <format>

#include "color/encoding.hpp"
#include "vk/format.hpp"

namespace calibra::vk {
namespace {
constexpr Usage FRAME_WRITES = Usage::RENDER_TARGET | Usage::UNORDERED_ACCESS | Usage::COPY_DEST;
constexpr Usage FRAME_ACCESSES =
    Usage::RENDER_TARGET | Usage::SHADER_RESOURCE | Usage::UNORDERED_ACCESS | Usage::COPY_SOURCE | Usage::COPY_DEST;

std::atomic<bool> g_exclusive_fullscreen_swapchain{false};

}  // namespace

void NoteExclusiveFullscreenSwapchain() {
  g_exclusive_fullscreen_swapchain.store(true, std::memory_order_relaxed);
}

bool ExclusiveFullscreenSwapchainSeen() {
  return g_exclusive_fullscreen_swapchain.load(std::memory_order_relaxed);
}

std::string BackBufferProblem(const ImageInfo& back_buffer, bool memory_win32) {
  if (!back_buffer.copy_dest) return (ExclusiveFullscreenSwapchainSeen() ? EXCLUSIVE_FULLSCREEN_PROBLEM : COPY_ACCESS_PROBLEM);
  if (back_buffer.samples != 1u) return "Multisampled back buffers are not supported on Vulkan";
  if (!color::DescribeFormat(back_buffer.format) || VkFormatOf(SharedFormatOf(back_buffer.format)) == VK_FORMAT_UNDEFINED) {
    return std::format("Unsupported back-buffer format (DXGI_FORMAT {})", static_cast<int>(back_buffer.format));
  }
  if (!memory_win32) return "This Vulkan device cannot import CaLibra's textures (VK_KHR_external_memory_win32 is not enabled)";
  return {};
}

void RecordOpeningBarrier(GameHost& host) {
  host.Barrier(VK_NULL_HANDLE, FRAME_WRITES, FRAME_ACCESSES);
}

void RecordCopyIn(GameHost& host, VkImage back_buffer, Usage entry_state, VkImage shared_color, VkImage motion, VkImage shared_motion) {
  host.BarrierWithGlobal(back_buffer, entry_state, Usage::COPY_SOURCE, FRAME_WRITES, Usage::COPY_SOURCE);
  host.Barrier(shared_color, Usage::UNDEFINED, Usage::COPY_DEST);
  host.Copy(back_buffer, shared_color);
  host.Barrier(shared_color, Usage::COPY_DEST, Usage::GENERAL);
  host.Barrier(back_buffer, Usage::COPY_SOURCE, entry_state);
  if (motion != VK_NULL_HANDLE) {
    // CALIBRA_MV: a texture ReShade keeps in shader_resource between techniques.
    host.Barrier(motion, Usage::SHADER_RESOURCE, Usage::COPY_SOURCE);
    host.Barrier(shared_motion, Usage::UNDEFINED, Usage::COPY_DEST);
    host.Copy(motion, shared_motion);
    host.Barrier(shared_motion, Usage::COPY_DEST, Usage::GENERAL);
    host.Barrier(motion, Usage::COPY_SOURCE, Usage::SHADER_RESOURCE);
  }
}

void RecordCopyOut(GameHost& host, VkImage back_buffer, Usage entry_state, VkImage shared_color) {
  host.Barrier(shared_color, Usage::GENERAL, Usage::COPY_SOURCE);
  host.Barrier(back_buffer, entry_state, Usage::COPY_DEST);
  host.Copy(shared_color, back_buffer);
  host.Barrier(shared_color, Usage::COPY_SOURCE, Usage::GENERAL);
  host.BarrierWithGlobal(back_buffer, Usage::COPY_DEST, entry_state, Usage::COPY_DEST, FRAME_ACCESSES);
}

void RecordMaskCopy(GameHost& host, VkImage mask, VkImage shared_mask) {
  // ReShade keeps an effect texture in shader_resource between techniques. The next Run's Signal orders this copy before the next recording.
  host.Barrier(mask, Usage::SHADER_RESOURCE, Usage::COPY_SOURCE);
  host.Barrier(shared_mask, Usage::UNDEFINED, Usage::COPY_DEST);
  host.Copy(mask, shared_mask);
  host.Barrier(shared_mask, Usage::COPY_DEST, Usage::GENERAL);
  host.Barrier(mask, Usage::COPY_SOURCE, Usage::SHADER_RESOURCE);
}

}  // namespace calibra::vk
