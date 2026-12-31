#pragma once

#include <d3d12.h>

namespace calibra::addon {
// Device Removed Extended Data on CaLibra's PRIVATE Direct3D 12 devices (the bridges' and the 64-bit helper's), never on a Direct3D
// 12 game's own device, through the retail runtime's DRED settings, without the debug layer.
enum class DredMode { OFF, PAGE_FAULTS, BREADCRUMBS_AND_PAGE_FAULTS };
// The mode for this process's private devices. The first call decides (and logs it) and later ones change nothing: D3D12Side::Create decides before its
// first device, and the DRED cost case's control decides OFF before any. Writes no setting: the two below do, each where the device is made.
void DecideDred(DredMode mode);
// The decided mode on the device factory's own configuration, which its independent devices read (OFF set explicitly). Nothing before a decision.
void ApplyDred(ID3D12DeviceFactory* factory);
void ApplyDredGlobal();
void LogDred(ID3D12Device* device);

}  // namespace calibra::addon
