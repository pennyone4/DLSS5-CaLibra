#pragma once

#include <d3d11.h>
#include <guiddef.h>

namespace calibra::addon {
inline constexpr GUID CALIBRA_RESHADE_DEVICE_GUID = {0x1f89431f, 0xedc0, 0x42d0, {0xaa, 0xd3, 0x71, 0x4c, 0x70, 0x8a, 0x0e, 0x44}};

// Marks `device` (a game's Direct3D 11 device, native or ReShade's proxy) as `owner`'s: its ReShade device. A null `owner` removes the mark.
void MarkD3D11Device(ID3D11Device* device, const void* owner);
// The owner marked on `device`, or null (unmarked, or no device).
[[nodiscard]] const void* D3D11DeviceMark(ID3D11Device* device);
// The owner marked on the device `context` belongs to, or null: an unmarked device (another device's DLSS, a mod's own), a null context, or a deferred
// context (`*deferred` says which: NGX's Direct3D 11 backend refuses deferred contexts, so the call passes through untouched). Lock-free.
[[nodiscard]] const void* D3D11ContextOwner(ID3D11DeviceContext* context, bool* deferred);

}  // namespace calibra::addon
