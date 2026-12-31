#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include "ui/settings.hpp"

namespace calibra::addon {
// Technique identifiers supplied by the external motion effects.
inline constexpr char LAUNCHPAD_TECHNIQUE[] = "MartysMods_Launchpad";
inline constexpr char LUMENITE_TECHNIQUE[] = "Lumenite_Kernel";

inline constexpr bool LAUNCHPAD_ON_D3D9 = true;

inline constexpr bool LUMENITE_ON_D3D9 = false;
inline constexpr std::string_view LUMENITE_D3D9_REASON = "Lumenite's vectors are not used on Direct3D 9";

struct CalibraMvSources {
  bool launchpad = false;
  bool lumenite = false;
};
[[nodiscard]] CalibraMvSources ChooseCalibraMvSources(ui::MotionVectorSource setting, bool launchpad_on, bool lumenite_on);
// MotionVectors can use CALIBRA_MV at all (Auto, Launchpad, Lumenite): only then is it copied for NR (a 32 MiB copy at 4K otherwise). Pure.
[[nodiscard]] bool MotionUsesCalibraMv(ui::MotionVectorSource setting);

// 1.2.1: the source CaLibra.fx is compiled with, which may not be the one wanted. A link never answers its own reload, so after a reload that re-applies a
// preset (auto-save off) a define can stay set while its technique is off: CALIBRA_MV then holds that source's last vectors, frozen.
enum class CalibraMvSource : uint8_t {
  NONE,
  LAUNCHPAD,
  LUMENITE,
};
// From the two defines as they stand (`*_now`: the value a link set this frame, else the definition read, false where unknown) and whether the device can
// use each source; CaLibra.fx's own #if order: LaunchPad's pass wins when both are set. Pure.
[[nodiscard]] CalibraMvSource CompiledCalibraMv(bool launchpad_here, bool launchpad_now, bool lumenite_here, bool lumenite_now);
// CALIBRA_MV holds this frame's vectors only while the technique of the source CaLibra.fx is compiled with is on; otherwise the readers treat it as no
// CALIBRA_MV this frame. `launchpad_on` / `lumenite_on`: MartysMods_Launchpad / Lumenite_Kernel is enabled. Pure.
[[nodiscard]] bool CalibraMvValid(CalibraMvSource compiled, bool launchpad_on, bool lumenite_on);

// What the link reads at a present.
struct LaunchPadLinkFrame {
  // ReShade is not (re)loading effects, and CaLibra.fx is among them: only then may CALIBRA_USE_LAUNCHPAD be set.
  bool ready = false;
  bool wanted = false;  // Motion vectors can use LaunchPad, and LaunchPad's technique is enabled
  // The CALIBRA_USE_LAUNCHPAD CaLibra.fx compiles with now, as far as CaLibra can tell (LaunchPadDefinition): false without any
  // definition (CaLibra.fx's own #ifndef), and nullopt, "unknown", for a value other than exactly 0 or 1, which never vetoes a set.
  std::optional<bool> current;
};

class LaunchPadLink {
 public:
  // At every present: the value to set now, or nullopt.
  [[nodiscard]] std::optional<bool> Update(const LaunchPadLinkFrame& frame);
  // A new runtime, a runtime reinit, or a new preset: the next ready frame decides afresh, once.
  void Reset() { *this = {}; }

 private:
  std::optional<bool> set_;   // the value CaLibra last set on this runtime
  std::optional<bool> seen_;  // `wanted` at the last ready frame
  bool settling_ = false;     // CaLibra set a value, and no ready frame has followed yet
};

[[nodiscard]] std::string LaunchPadLinkLine(bool value);
// The same for CALIBRA_USE_LUMENITE: "Lumenite link: CALIBRA_USE_LUMENITE = 1; ...".
[[nodiscard]] std::string LumeniteLinkLine(bool value);

[[nodiscard]] std::optional<bool> LaunchPadDefinition(std::optional<std::string_view> effect_value, std::optional<std::string_view> outer_value);

class LaunchpadReadiness {
 public:
  static constexpr std::chrono::seconds HOLD{10};
  // At every present with the effects on. `listed`: both techniques are found. `ready`: and both are enabled.
  [[nodiscard]] bool Update(bool listed, bool ready, std::chrono::steady_clock::time_point now);
  // A new runtime or a new preset: nothing is held over.
  void Reset() { *this = {}; }

 private:
  std::optional<std::chrono::steady_clock::time_point> ready_at_;  // the last present that was ready; none while off
};

}  // namespace calibra::addon
