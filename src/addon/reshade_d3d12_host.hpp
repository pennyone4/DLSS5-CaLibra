#pragma once

#include "addon/reshade_api.hpp"
#include "client/d3d12_client.hpp"

namespace calibra::addon {
class ReshadeD3D12Host final : public client::D3D12Host {
 public:
  explicit ReshadeD3D12Host(reshade::api::command_queue* queue)
      : queue_(queue), list_(queue != nullptr ? queue->get_immediate_command_list() : nullptr) {}

  [[nodiscard]] bool Valid() const override { return list_ != nullptr; }
  void Barrier(ID3D12Resource* resource, client::D3D12Usage before, client::D3D12Usage after) override;
  void Copy(ID3D12Resource* source, ID3D12Resource* destination) override;
  bool Signal(ID3D12Fence* fence, uint64_t value) override;
  bool Wait(ID3D12Fence* fence, uint64_t value) override;

 private:
  reshade::api::command_queue* queue_;
  reshade::api::command_list* list_;
};

}  // namespace calibra::addon
