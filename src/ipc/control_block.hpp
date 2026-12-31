#pragma once

// The small pieces around ipc::ControlBlock that both processes use -- bounded text fields, the
// helper's log ring, the header check, and the drag state's wire form.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>

#include "ipc/protocol.hpp"
#include "ui/controls_coalescer.hpp"

namespace calibra::ipc {
// Copies `text` into a fixed field: cut at a UTF-8 character boundary when it does not fit, and always terminated.
void CopyTextBytes(char* out, size_t capacity, std::string_view text);

template <size_t N>
void CopyText(char (&out)[N], std::string_view text) {
  CopyTextBytes(out, N, text);
}

// The field's text: up to its first NUL, never past the array (a corrupt or unterminated field cannot run on).
template <size_t N>
[[nodiscard]] std::string_view TextOf(const char (&in)[N]) {
  const void* const end = std::memchr(in, 0, N);
  return {in, end == nullptr ? N : static_cast<size_t>(static_cast<const char*>(end) - in)};
}

void LogWrite(LogRing* ring, std::string_view line);
// Every complete line written since the last call, oldest first, without its newline.
void LogDrain(LogRing* ring, const std::function<void(std::string_view line)>& sink);

[[nodiscard]] bool HeaderMatches(const ControlBlock& block, std::string_view build_id, std::string* why);

// ui::DragState, bit i = its i-th field in declaration order.
inline constexpr uint32_t DRAG_FIELDS = 8u;
static_assert(sizeof(ui::DragState) == DRAG_FIELDS, "ui::DragState changed: update DragBits and DragFrom");
[[nodiscard]] inline uint32_t DragBits(const ui::DragState& drag) {
  return (drag.local_structure ? 1u : 0u) | (drag.local_tone ? 2u : 0u) | (drag.skin_structure ? 4u : 0u)
         | (drag.resolution_scale ? 8u : 0u) | (drag.pass_slider ? 16u : 0u) | (drag.face_protection ? 32u : 0u)
         | (drag.resolution_scale_after_dlss ? 64u : 0u) | (drag.resolution_scale_present ? 128u : 0u);
}
[[nodiscard]] inline ui::DragState DragFrom(uint32_t bits) {
  return {
      .local_structure = (bits & 1u) != 0u,
      .local_tone = (bits & 2u) != 0u,
      .skin_structure = (bits & 4u) != 0u,
      .resolution_scale = (bits & 8u) != 0u,
      .pass_slider = (bits & 16u) != 0u,
      .face_protection = (bits & 32u) != 0u,
      .resolution_scale_after_dlss = (bits & 64u) != 0u,
      .resolution_scale_present = (bits & 128u) != 0u,
  };
}

}  // namespace calibra::ipc
