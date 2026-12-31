#pragma once

namespace calibra::text {
// Must match the shipped fx/CaLibra.fx filename.
inline constexpr char CALIBRA_FX_EFFECT[] = "CaLibra.fx";
// Must match the motion texture declared by fx/CaLibra.fx.
inline constexpr char CALIBRA_MOTION_TEXTURE[] = "CALIBRA_MV";
// Matches the mask name declared by fx/CaLibraMask.fx; custom effects may declare it too.
inline constexpr char CALIBRA_MASK_TEXTURE[] = "CALIBRA_MASK";

}  // namespace calibra::text
