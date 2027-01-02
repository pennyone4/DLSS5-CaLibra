#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace calibra::sources {
struct PersonTable {
  uint32_t people_ids;
  uint32_t hero_ids;
  float far_log2;
  float height_scale;
  float near_cm = 10.f;
};

inline constexpr PersonTable WUTHERING_WAVES_PERSON_TABLE{0x4444u, 0x4400u, -13.f, 18.4f, 10.f};

inline constexpr size_t MAX_PERSON_IDS = 16u;
inline constexpr float ADAPT_FAR_LOG2 = -13.f;
inline constexpr float ADAPT_FAR = 1.f / 8192.f;
inline constexpr float ADAPT_HEIGHT_SCALE = 18.4f;

struct PersonIdList {
  std::array<uint8_t, MAX_PERSON_IDS> ids{};
  uint8_t count = 0u;

  [[nodiscard]] constexpr bool Empty() const noexcept { return count == 0u; }
  [[nodiscard]] constexpr bool Full() const noexcept { return count >= MAX_PERSON_IDS; }

  [[nodiscard]] constexpr bool Contains(uint8_t id) const noexcept {
    if (id == 0u) return false;
    for (uint8_t i = 0u; i < count; ++i) {
      if (ids[i] == id) return true;
    }
    return false;
  }

  constexpr bool Add(uint8_t id) noexcept {
    if (id == 0u || Full() || Contains(id)) return false;
    ids[count++] = id;
    return true;
  }

  constexpr bool Remove(uint8_t id) noexcept {
    if (id == 0u) return false;
    for (uint8_t i = 0u; i < count; ++i) {
      if (ids[i] == id) {
        for (uint8_t j = i + 1u; j < count; ++j) ids[j - 1u] = ids[j];
        ids[--count] = 0u;
        return true;
      }
    }
    return false;
  }

  // Returns true if the list changed. 0 is ignored; when full (16) a new ID is not added.
  constexpr bool Toggle(uint8_t id) noexcept {
    if (id == 0u) return false;
    if (Remove(id)) return true;
    return Add(id);
  }

  constexpr void FillBitmask(uint32_t out[8]) const noexcept {
    for (size_t i = 0u; i < 8u; ++i) out[i] = 0u;
    for (uint8_t i = 0u; i < count; ++i) {
      const uint8_t id = ids[i];
      if (id != 0u) out[id >> 5u] |= (1u << (id & 31u));
    }
    out[0] &= ~1u;
  }

  friend constexpr bool operator==(const PersonIdList& a, const PersonIdList& b) noexcept {
    if (a.count != b.count) return false;
    for (uint8_t i = 0u; i < a.count; ++i) {
      if (a.ids[i] != b.ids[i]) return false;
    }
    return true;
  }
};

[[nodiscard]] inline PersonIdList ParsePersonIds(std::string_view text) noexcept {
  PersonIdList list{};
  size_t pos = 0u;
  while (pos < text.size() && !list.Full()) {
    const size_t comma = text.find(',', pos);
    std::string_view token = (comma == std::string_view::npos) ? text.substr(pos) : text.substr(pos, comma - pos);
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.remove_prefix(1u);
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.remove_suffix(1u);
    bool all_digits = !token.empty();
    for (char c : token) {
      if (c < '0' || c > '9') {
        all_digits = false;
        break;
      }
    }
    if (all_digits) {
      uint32_t val = 0u;
      const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), val);
      if (ec == std::errc{} && end == token.data() + token.size() && val >= 1u && val <= 255u) {
        static_cast<void>(list.Add(static_cast<uint8_t>(val)));
      }
    }
    if (comma == std::string_view::npos) break;
    pos = comma + 1u;
  }
  return list;
}

[[nodiscard]] inline std::string FormatPersonIds(const PersonIdList& list) {
  std::string out;
  for (uint8_t i = 0u; i < list.count; ++i) {
    if (i > 0u) out.push_back(',');
    out += std::to_string(list.ids[i]);
  }
  return out;
}

[[nodiscard]] inline std::string SanitizePersonIdsText(std::string_view text) {
  return FormatPersonIds(ParsePersonIds(text));
}

enum class PersonSourceKind : uint8_t {
  NONE = 0u,
  TABLE = 1u,
  USER_IDS = 2u,
};

enum class PersonDepthState : uint8_t { UNKNOWN, HAS_STENCIL, NO_STENCIL, UNAVAILABLE };
enum class PersonBuildStatus : uint8_t { IDLE, BUILDING, READY, FAILED };

[[nodiscard]] constexpr PersonSourceKind ResolvePersonSource(const PersonTable* table, bool table_enabled,
                                                             const PersonIdList& user_ids, bool picking) noexcept {
  if (picking) return PersonSourceKind::NONE;
  if (table_enabled && table != nullptr) return PersonSourceKind::TABLE;
  if (!user_ids.Empty()) return PersonSourceKind::USER_IDS;
  return PersonSourceKind::NONE;
}

inline constexpr std::wstring_view WUTHERING_WAVES_EXECUTABLE = L"Client-Win64-Shipping.exe";

[[nodiscard]] constexpr bool PersonPathCharEqual(wchar_t a, wchar_t b) noexcept {
  const auto lower = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? c + (L'a' - L'A') : c; };
  return lower(a) == lower(b);
}

[[nodiscard]] constexpr bool PersonPathEqual(std::wstring_view a, std::wstring_view b) noexcept {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), PersonPathCharEqual);
}

[[nodiscard]] constexpr const PersonTable* FindPersonTable(std::wstring_view path) noexcept {
  const size_t separator = path.find_last_of(L"/\\");
  if (separator == path.npos || !PersonPathEqual(path.substr(separator + 1u), WUTHERING_WAVES_EXECUTABLE)) return nullptr;
  const auto directory = path.substr(0u, separator);
  for (const std::wstring_view name : {L"Wuthering Waves", L"WutheringWaves", L"\u9e23\u6f6e"}) {
    if (std::search(directory.begin(), directory.end(), name.begin(), name.end(), PersonPathCharEqual) != directory.end()) {
      return &WUTHERING_WAVES_PERSON_TABLE;
    }
  }
  return nullptr;
}

template <typename DirExists>
[[nodiscard]] const PersonTable* FindPersonTableWithDirCheck(std::wstring_view path, DirExists&& dir_exists) {
  if (const auto* table = FindPersonTable(path)) return table;
  const size_t exe_sep = path.find_last_of(L"/\\");
  if (exe_sep == path.npos || !PersonPathEqual(path.substr(exe_sep + 1u), WUTHERING_WAVES_EXECUTABLE)) return nullptr;
  const auto win64 = path.substr(0u, exe_sep);
  const size_t win64_sep = win64.find_last_of(L"/\\");
  if (win64_sep == path.npos || !PersonPathEqual(win64.substr(win64_sep + 1u), L"Win64")) return nullptr;
  const auto binaries = win64.substr(0u, win64_sep);
  const size_t binaries_sep = binaries.find_last_of(L"/\\");
  if (binaries_sep == path.npos || !PersonPathEqual(binaries.substr(binaries_sep + 1u), L"Binaries")) return nullptr;
  const auto client = binaries.substr(0u, binaries_sep + 1u);
  const auto exists = [&](std::wstring_view parent, std::wstring_view leaf) {
    std::wstring dir(client);
    dir.append(parent);
    dir.push_back(client.back());
    dir.append(leaf);
    return dir_exists(dir);
  };
  return exists(L"Content", L"Aki") && (exists(L"Plugins", L"Kuro") || exists(L"Config", L"Kuro"))
      ? &WUTHERING_WAVES_PERSON_TABLE : nullptr;
}

struct PersonPickRequest {
  bool active = false;
  PersonIdList selected{};
  bool hover_valid = false;
  uint64_t hover_seq = 0u;
  float hover_u = 0.f;
  float hover_v = 0.f;
  uint64_t click_seq = 0u;
  float click_u = 0.f;
  float click_v = 0.f;
  friend constexpr bool operator==(const PersonPickRequest&, const PersonPickRequest&) = default;
};

struct PersonPickFeedback {
  uint8_t hover_id = 0u;
  float hover_ratio = 0.f;
  uint64_t resolved_hover_seq = 0u;
  uint64_t resolved_click_seq = 0u;
  uint8_t resolved_click_id = 0u;
  friend constexpr bool operator==(const PersonPickFeedback&, const PersonPickFeedback&) = default;
};

struct PersonPickUiState {
  bool active = false;
  bool re_adapt = false;
  PersonIdList draft_ids{};
  bool hover_valid = false;
  bool hover_ready = false;
  uint64_t hover_seq = 0u;
  float hover_u = 0.f;
  float hover_v = 0.f;
  uint64_t click_seq = 0u;
  float click_u = 0.f;
  float click_v = 0.f;
  uint64_t applied_click_seq = 0u;
  bool press_active = false;
  bool press_dragged = false;
  float press_x = 0.f;
  float press_y = 0.f;
  uint8_t hover_id = 0u;
  float hover_ratio = 0.f;
  friend constexpr bool operator==(const PersonPickUiState&, const PersonPickUiState&) = default;
};

struct PersonPickPointerInput {
  float mouse_x = 0.f;
  float mouse_y = 0.f;
  float display_w = 0.f;
  float display_h = 0.f;
  float panel_x0 = 0.f;
  float panel_y0 = 0.f;
  float panel_x1 = 0.f;
  float panel_y1 = 0.f;
  bool left_down = false;
  bool left_clicked = false;
  bool left_released = false;
  bool popup_or_modal_open = false;
};

inline constexpr float PERSON_PICK_DRAG_THRESHOLD_PX = 6.f;

inline void BeginPersonPick(PersonPickUiState* st, const PersonIdList& initial_ids, bool re_adapt) noexcept {
  if (st == nullptr) return;
  const uint64_t next_base = st->click_seq;
  const uint64_t next_hover = st->hover_seq;
  *st = {};
  st->active = true;
  st->re_adapt = re_adapt;
  st->draft_ids = initial_ids;
  st->hover_seq = next_hover;
  st->click_seq = next_base;
  st->applied_click_seq = next_base;
}

inline void CancelPersonPick(PersonPickUiState* st) noexcept {
  if (st == nullptr) return;
  const uint64_t seq = st->click_seq;
  const uint64_t hseq = st->hover_seq;
  *st = {};
  st->hover_seq = hseq;
  st->click_seq = seq;
  st->applied_click_seq = seq;
}

// Updates hover coordinates and click-vs-drag discrimination for interactive stencil picking.
// Returns true if a new click request was emitted this frame.
inline bool StepPersonPickPointer(PersonPickUiState* st, const PersonPickPointerInput& in) noexcept {
  if (st == nullptr || !st->active) return false;
  const bool valid_disp = in.display_w > 1.f && in.display_h > 1.f;
  const bool in_display = valid_disp && in.mouse_x >= 0.f && in.mouse_x < in.display_w &&
                          in.mouse_y >= 0.f && in.mouse_y < in.display_h;
  const bool in_panel = in.mouse_x >= in.panel_x0 && in.mouse_x <= in.panel_x1 &&
                        in.mouse_y >= in.panel_y0 && in.mouse_y <= in.panel_y1;
  const bool outside = in_display && !in_panel && !in.popup_or_modal_open;

  const bool was_hover_valid = st->hover_valid;
  st->hover_valid = outside;
  if (outside) {
    if (!was_hover_valid) {
      st->hover_seq += 1u;
      st->hover_ready = false;
      st->hover_id = 0u;
      st->hover_ratio = 0.f;
    }
    st->hover_u = std::clamp(in.mouse_x / in.display_w, 0.f, 1.f);
    st->hover_v = std::clamp(in.mouse_y / in.display_h, 0.f, 1.f);
  } else {
    st->hover_ready = false;
    st->hover_u = 0.f;
    st->hover_v = 0.f;
  }

  bool emitted_click = false;
  if (in.left_clicked && outside) {
    st->press_active = true;
    st->press_dragged = false;
    st->press_x = in.mouse_x;
    st->press_y = in.mouse_y;
  }
  if (st->press_active) {
    const float dx = in.mouse_x - st->press_x;
    const float dy = in.mouse_y - st->press_y;
    if (!outside || (dx * dx + dy * dy) > (PERSON_PICK_DRAG_THRESHOLD_PX * PERSON_PICK_DRAG_THRESHOLD_PX)) {
      st->press_dragged = true;
    }
    if (in.left_released || !in.left_down) {
      if (!st->press_dragged && outside && valid_disp) {
        st->click_seq += 1u;
        st->click_u = std::clamp(st->press_x / in.display_w, 0.f, 1.f);
        st->click_v = std::clamp(st->press_y / in.display_h, 0.f, 1.f);
        emitted_click = true;
      }
      st->press_active = false;
      st->press_dragged = false;
    }
  }
  return emitted_click;
}

// Consumes async GPU readback feedback into the UI state. Returns true if draft_ids changed.
inline bool ApplyPersonPickFeedback(PersonPickUiState* st, const PersonPickFeedback& fb) noexcept {
  if (st == nullptr || !st->active) return false;
  if (st->hover_valid && st->hover_seq != 0u && fb.resolved_hover_seq == st->hover_seq) {
    st->hover_id = fb.hover_id;
    st->hover_ratio = fb.hover_ratio;
    st->hover_ready = true;
  }
  if (fb.resolved_click_seq > st->applied_click_seq && fb.resolved_click_seq <= st->click_seq) {
    st->applied_click_seq = fb.resolved_click_seq;
    return st->draft_ids.Toggle(fb.resolved_click_id);
  }
  return false;
}

[[nodiscard]] constexpr PersonPickRequest BuildPersonPickRequest(const PersonPickUiState& st) noexcept {
  if (!st.active) return {};
  return {
      .active = true,
      .selected = st.draft_ids,
      .hover_valid = st.hover_valid,
      .hover_seq = st.hover_valid ? st.hover_seq : 0u,
      .hover_u = st.hover_u,
      .hover_v = st.hover_v,
      .click_seq = st.click_seq,
      .click_u = st.click_u,
      .click_v = st.click_v,
  };
}

struct PersonPickCancelInputs {
  bool cancel_clicked = false;
  bool panel_open = true;
  bool pinned = false;
  uint32_t active_tab = 2u;
  bool stage_available = true;
  bool nr_enabled = true;
};

[[nodiscard]] constexpr bool ShouldCancelPersonPick(const PersonPickCancelInputs& in) noexcept {
  return in.cancel_clicked || !in.panel_open || in.pinned || in.active_tab != 2u || !in.stage_available || !in.nr_enabled;
}

}  // namespace calibra::sources
