#pragma once
#include <d3d11.h>
#include <d3d12.h>

namespace calibra::nr {
[[nodiscard]] inline ID3D12GraphicsCommandList* AsList(ID3D11DeviceContext* context) { return reinterpret_cast<ID3D12GraphicsCommandList*>(context); }
[[nodiscard]] inline ID3D11DeviceContext* D3D11ContextOf(ID3D12GraphicsCommandList* list) { return reinterpret_cast<ID3D11DeviceContext*>(list); }
[[nodiscard]] inline ID3D12Resource* AsResource(ID3D11Resource* resource) { return reinterpret_cast<ID3D12Resource*>(resource); }
[[nodiscard]] inline ID3D11Resource* D3D11ResourceOf(ID3D12Resource* resource) { return reinterpret_cast<ID3D11Resource*>(resource); }

}  // namespace calibra::nr
