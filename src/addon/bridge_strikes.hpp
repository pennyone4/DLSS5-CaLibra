#pragma once

#include <cstdint>

namespace calibra::addon {
class BridgeStrikes {
 public:
  static constexpr uint32_t LIMIT = 2u;

  // At every present: whether the current bridge (or helper) has stopped, and whether a retry could replace what stopped. Counts each one's stop once;
  // true when this call counted a new one.
  bool Note(bool stopped, bool retryable) {
    if (!stopped || counted_) return false;
    counted_ = true;
    ++stops_;
    unretryable_ = !retryable;
    return true;
  }
  // Retry now built (or is about to build) a fresh one: its own stop counts again. Refused (false) once the limit is reached, after a stop that cannot be
  // retried, or while nothing stopped.
  bool Retried() {
    if (!RetryAllowed()) return false;
    counted_ = false;
    return true;
  }
  [[nodiscard]] bool Stopped() const { return counted_; }  // the current one stopped and no retry has started
  [[nodiscard]] bool RetryAllowed() const { return counted_ && stops_ < LIMIT && !unretryable_; }
  [[nodiscard]] bool Exhausted() const { return stops_ >= LIMIT; }  // stopped twice
  [[nodiscard]] bool Unretryable() const { return unretryable_; }  // the stop counted cannot be retried: final at once
  [[nodiscard]] uint32_t Stops() const { return stops_; }

 private:
  uint32_t stops_ = 0u;
  bool counted_ = false;      // the current bridge's stop is counted
  bool unretryable_ = false;  // that stop cannot be retried
};

}  // namespace calibra::addon
