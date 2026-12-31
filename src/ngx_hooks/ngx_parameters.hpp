#pragma once

#include <cstdint>
#include <optional>

#include "nr/ngx.hpp"

namespace calibra::ngx_hooks {
[[nodiscard]] std::optional<uint32_t> ReadUint(const NVSDK_NGX_Parameter& parameters, const char* key);
[[nodiscard]] std::optional<int32_t> ReadInt(const NVSDK_NGX_Parameter& parameters, const char* key);
[[nodiscard]] std::optional<float> ReadFloat(const NVSDK_NGX_Parameter& parameters, const char* key);
[[nodiscard]] ID3D12Resource* ReadResource(const NVSDK_NGX_Parameter& parameters, const char* key);
// ReadResource for a Direct3D 11 block, whose resources NGX_D3D11_EVALUATE_DLSS_EXT sets as ID3D11Resource*: the ID3D11Resource type
// first, then a void* (some engines set that), else null. Never dereferences the pointer.
[[nodiscard]] ID3D11Resource* ReadD3D11Resource(const NVSDK_NGX_Parameter& parameters, const char* key);

}  // namespace calibra::ngx_hooks
