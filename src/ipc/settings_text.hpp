#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "ui/settings.hpp"

namespace calibra::ipc {
// An in-memory ui::ConfigStore: "key=value" lines, keys sorted. Values hold no newline.
class TextConfigStore final : public ui::ConfigStore {
 public:
  [[nodiscard]] std::optional<std::string> Get(std::string_view key) const override;
  void Set(std::string_view key, std::string_view value) override;

  [[nodiscard]] std::string Serialize() const;
  // Lines without an '=' and blank lines are skipped; a trailing '\r' is dropped; the last of two equal keys wins.
  [[nodiscard]] static TextConfigStore Parse(std::string_view text);

 private:
  std::map<std::string, std::string, std::less<>> values_;
};

}  // namespace calibra::ipc
