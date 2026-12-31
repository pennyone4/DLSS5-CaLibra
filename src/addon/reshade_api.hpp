#pragma once

#include <imgui.h>
#include <reshade.hpp>

static_assert(RESHADE_API_VERSION == 20, "CaLibra requires ReShade 6.8+ add-on API v20 headers (run tools\\fetch_deps.cmd).");
static_assert(IMGUI_VERSION_NUM == 19250, "CaLibra requires Dear ImGui 1.92.5 (19250) matching ReShade 6.8 (run tools\\fetch_deps.cmd).");
