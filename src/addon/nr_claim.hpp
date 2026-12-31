#pragma once

namespace calibra::addon {
class NrClaim {
 public:
  bool Update(const void* device, bool wants_nr, bool dlss_seen, bool nr_loaded);
  // The device is gone.
  void Forget(const void* device);
  [[nodiscard]] const void* Owner() const { return owner_; }

 private:
  const void* owner_ = nullptr;
  const void* dlss_device_ = nullptr;  // the device DLSS was last seen on
};

}  // namespace calibra::addon
