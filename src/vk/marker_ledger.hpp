#pragma once

#include <cstdint>
#include <unordered_set>

namespace calibra::vk {
class MarkerLedger {
 public:
  struct Reservation {
    bool counted = false;  // the creation counts toward the marker until Created or Proven says otherwise
    bool write = false;    // the file must be written now, before the device is created
    bool ngx = false;
  };

  // An adjusted device is about to be created; `ngx`: with NGX's additions. Not counted once the adjustment is proven. The file is written when
  // the count leaves 0, and written again when the first device with NGX's additions joins a file that does not say so yet.
  [[nodiscard]] Reservation Reserve(bool ngx = false);
  // The creation is over. `device` is the new adjusted device and is counted from now on (when the reservation was); null when nothing adjusted
  // exists (the creation failed, or went through without the additions), which releases the reservation. True when the file must be deleted.
  [[nodiscard]] bool Created(Reservation reservation, const void* device);
  // An adjusted device presented twice: the adjustment is proven, for this game. True, once, when the file must be deleted.
  [[nodiscard]] bool Proven();
  // A device is destroyed; only one that still counts matters. True when the file must be deleted.
  [[nodiscard]] bool Destroyed(const void* device);

  [[nodiscard]] bool IsProven() const { return proven_; }

 private:
  uint32_t reserved_ = 0u;                   // creations under way, counted
  std::unordered_set<const void*> devices_;  // adjusted devices that count
  bool proven_ = false;
  bool written_ = false;
  bool written_ngx_ = false;  // and it says NGX's additions
};

}  // namespace calibra::vk
