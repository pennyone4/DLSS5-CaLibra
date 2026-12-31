#pragma once

#include <d3d12.h>

#include <chrono>
#include <string_view>

#include "addon/device_context.hpp"
#include "addon/frame_trigger.hpp"
#include "bridge/d3d11_bridge.hpp"
#include "ngx_hooks/dlss_capture.hpp"

namespace calibra::bridge {
// One bridged recording on the private list -- a fresh CALIBRA_MASK into NR's own copy, then DeviceContext::Run
// on `targets.color` (COMMON in and out). True when NR wrote targets.color. The 64-bit bridges and the helper share it.
bool RecordNr(addon::DeviceContext& context, addon::TriggerPoint point, ID3D12GraphicsCommandList* list,
              const BridgeTargets& targets);

DlssHandoff RunDlssStage(D3D11Bridge& bridge, addon::DeviceContext& context, addon::BridgedDlssWork work, const ngx_hooks::DlssFrame& frame,
                         std::chrono::steady_clock::time_point now);

// Why a decided stage's hand-off did not bring NR's result back (for DeviceContext::NoteBridgedSkip), or NONE
// when the recording was submitted and its own result stands (it wrote, or it said why it did not apply NR). `nr_applied`: the recording's own result.
[[nodiscard]] nr::SkipReason HandoffSkipReason(const DlssHandoff& handoff, bool nr_applied);

}  // namespace calibra::bridge
