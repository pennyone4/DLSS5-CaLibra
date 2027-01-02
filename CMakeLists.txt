cmake_minimum_required(VERSION 3.23)
project(calibra VERSION 1.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# One tree builds both halves: x64 has the add-on, NR support and helper; x86 has the client add-on without NGX, shaders or a D3D12 NR pipeline.
# Both use MinHook for the Vulkan device hook. build.cmd selects tools by preset; one configure produces one architecture.

set(CALIBRA_ARCH "x64" CACHE STRING "x64 or x86: which half of CaLibra this build makes")
if(CALIBRA_ARCH STREQUAL "x86" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "CALIBRA_ARCH=x86 needs the x86 tools: configure release-x86 from build.cmd (vcvars32)")
elseif(CALIBRA_ARCH STREQUAL "x64" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "CALIBRA_ARCH=x64 needs the x64 tools (vcvars64)")
endif()

set(CALIBRA_RESHADE_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/reshade/include" CACHE PATH "ReShade add-on API headers (pinned tag)")
set(CALIBRA_IMGUI_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/imgui" CACHE PATH "Dear ImGui headers matching the pinned ReShade tag")
if(NOT EXISTS "${CALIBRA_RESHADE_INCLUDE}/reshade.hpp" OR NOT EXISTS "${CALIBRA_IMGUI_INCLUDE}/imgui.h")
  message(FATAL_ERROR "ReShade/ImGui headers not found; run tools\\fetch_deps.cmd")
endif()

# The Vulkan SDK's headers, for both halves. No Vulkan import library is linked; exports are resolved at run time and nothing from
# the SDK is copied into the repository.
find_path(CALIBRA_VULKAN_INCLUDE vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include" DOC "the Vulkan SDK's Include folder")
if(NOT CALIBRA_VULKAN_INCLUDE)
  message(FATAL_ERROR "CaLibra needs the Vulkan SDK's headers (install the Vulkan SDK; VULKAN_SDK)")
endif()

add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
set(CALIBRA_NR_MIN_SHORT_SIDE 360 CACHE STRING "NR floor: the smallest shorter side NR runs on")
set(CALIBRA_NR_MIN_LONG_SIDE 640 CACHE STRING "NR floor: the smallest longer side NR runs on")
add_compile_definitions(CALIBRA_NR_MIN_SHORT_SIDE=${CALIBRA_NR_MIN_SHORT_SIDE} CALIBRA_NR_MIN_LONG_SIDE=${CALIBRA_NR_MIN_LONG_SIDE})
# The C++ warning and conformance set; MinHook's C sources below keep their own warning level.
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>" "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/Zc:__cplusplus;/EHsc;/external:W0>")

set(CALIBRA_GENERATED "${CMAKE_BINARY_DIR}/generated")
add_custom_target(calibra_build_id ALL
  COMMAND "${CMAKE_COMMAND}" "-DCALIBRA_SOURCE_DIR=${CMAKE_SOURCE_DIR}" "-DCALIBRA_VERSION=${PROJECT_VERSION}"
          "-DCALIBRA_OUTPUT=${CALIBRA_GENERATED}/build_id.hpp" -P "${CMAKE_SOURCE_DIR}/cmake/build_id.cmake"
  BYPRODUCTS "${CALIBRA_GENERATED}/build_id.hpp"
  COMMENT "calibra build id"
  VERBATIM)

# The version resource. ReShade shows an add-on's version and author from it.
function(calibra_version_info target file_name file_type description)
  set(CALIBRA_FILE_NAME "${file_name}")
  set(CALIBRA_FILE_TYPE "${file_type}")
  set(CALIBRA_FILE_DESCRIPTION "${description}")
  configure_file("${CMAKE_SOURCE_DIR}/cmake/version.rc.in" "${CALIBRA_GENERATED}/${target}.rc" @ONLY)
  target_sources(${target} PRIVATE "${CALIBRA_GENERATED}/${target}.rc")
endfunction()

# MinHook, in both halves: the x86 add-on detours vulkan-1.dll's vkCreateDevice too (the x64 half also hooks NGX with it).
set(CALIBRA_MINHOOK_DIR "${CMAKE_SOURCE_DIR}/third_party/_deps/minhook" CACHE PATH "MinHook at the commit the pinned ReShade tag records")
if(NOT EXISTS "${CALIBRA_MINHOOK_DIR}/include/MinHook.h")
  message(FATAL_ERROR "MinHook not found in ${CALIBRA_MINHOOK_DIR}; run tools\\fetch_deps.cmd")
endif()

add_library(calibra_minhook STATIC
  "${CALIBRA_MINHOOK_DIR}/src/buffer.c"
  "${CALIBRA_MINHOOK_DIR}/src/hook.c"
  "${CALIBRA_MINHOOK_DIR}/src/trampoline.c"
  "${CALIBRA_MINHOOK_DIR}/src/hde/hde32.c"
  "${CALIBRA_MINHOOK_DIR}/src/hde/hde64.c")
target_include_directories(calibra_minhook SYSTEM PUBLIC "${CALIBRA_MINHOOK_DIR}/include")
target_compile_options(calibra_minhook PRIVATE /W1)

# MinHook is initialised once per process (MH_ERROR_ALREADY_INITIALIZED counts as started), shared by the NGX hooks
# (x64) and the Vulkan device hook (both halves).
add_library(calibra_minhook_once STATIC src/ngx_hooks/minhook_once.cpp)
target_include_directories(calibra_minhook_once PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(calibra_minhook_once PUBLIC calibra_minhook)

# The Vulkan game side, ReShade-free and D3D12-free, in both halves: the pure device-adjustment decision, the vkCreateDevice hook, the
# loader's functions, the imports and the formats. It logs and writes its pending marker through the half's base library (linked below).
add_library(calibra_vk STATIC
  src/vk/device_adjustment.cpp
  src/vk/loader.cpp
  src/vk/device_hook.cpp
  src/vk/marker_ledger.cpp
  src/vk/interop.cpp
  src/vk/format.cpp
  src/vk/frame.cpp)
target_include_directories(calibra_vk PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_include_directories(calibra_vk SYSTEM PUBLIC "${CALIBRA_VULKAN_INCLUDE}")
target_compile_definitions(calibra_vk PUBLIC VK_NO_PROTOTYPES VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(calibra_vk PUBLIC calibra_minhook_once)

add_library(calibra_gl STATIC
  src/gl/functions.cpp
  src/gl/format.cpp
  src/gl/state_guard.cpp
  src/gl/interop.cpp)
target_include_directories(calibra_gl PUBLIC "${CMAKE_SOURCE_DIR}/src")

if(CALIBRA_ARCH STREQUAL "x64")

set(CALIBRA_NGX_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/dlss/include" CACHE PATH "NGX SDK include directory")
if(NOT EXISTS "${CALIBRA_NGX_INCLUDE}/nvsdk_ngx.h")
  message(FATAL_ERROR "NGX SDK headers not found in ${CALIBRA_NGX_INCLUDE}; run tools\\fetch_deps.cmd")
endif()

add_library(calibra_nr STATIC
  src/nr/log.cpp
  src/nr/pe_imports.cpp
  src/nr/process_modules.cpp
  src/nr/driver_store.cpp
  src/nr/snippet.cpp
  src/nr/feature.cpp
  src/nr/timeline.cpp
  src/nr/budget.cpp
  src/nr/real_host.cpp
  src/nr/vk_feature.cpp
  src/nr/vk_host.cpp
  src/nr/session.cpp)
target_include_directories(calibra_nr PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_include_directories(calibra_nr SYSTEM PUBLIC "${CALIBRA_NGX_INCLUDE}")
# nr::Snippet's Vulkan binding and VkHost/VkFeature name Vulkan's types. Headers only: nothing links a Vulkan library.
target_include_directories(calibra_nr SYSTEM PUBLIC "${CALIBRA_VULKAN_INCLUDE}")
target_compile_definitions(calibra_nr PUBLIC VK_NO_PROTOTYPES)
target_link_libraries(calibra_nr PUBLIC d3d12 dxgi version)

add_library(calibra_ngx_hooks STATIC
  src/ngx_hooks/hook_installer.cpp
  src/ngx_hooks/ngx_parameters.cpp
  src/ngx_hooks/feature_registry.cpp
  src/ngx_hooks/dlss_capture.cpp
  src/ngx_hooks/dlss_overrides.cpp
  src/ngx_hooks/frame_generation.cpp)
target_link_libraries(calibra_ngx_hooks PUBLIC calibra_nr PRIVATE calibra_minhook calibra_minhook_once)

file(TO_CMAKE_PATH "$ENV{WindowsSdkVerBinPath}" CALIBRA_SDK_BIN)
find_program(CALIBRA_DXC NAMES dxc
  HINTS "${CALIBRA_SDK_BIN}x64" "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64")
if(NOT CALIBRA_DXC)
  message(FATAL_ERROR
    "dxc.exe not found. CaLibra compiles its shaders with the Windows SDK's dxc.exe, normally at "
    "Windows Kits\\10\\bin\\<version>\\x64\\dxc.exe. Run this configure from a Visual Studio "
    "Developer/x64 Native Tools prompt (which sets WindowsSdkVerBinPath), install the Windows SDK "
    "if it is missing, or pass -DCALIBRA_DXC=<full path to dxc.exe>.")
endif()
set(CALIBRA_SHADER_OUTPUT "${CMAKE_BINARY_DIR}/generated/shaders")
file(MAKE_DIRECTORY "${CALIBRA_SHADER_OUTPUT}")
set(CALIBRA_SHADER_HEADERS)
foreach(shader IN ITEMS "encode_cs|cs_6_0" "decode_vs|vs_6_0" "decode_ps|ps_6_0" "decode_cs|cs_6_0" "motion_cs|cs_6_0"
                        "layer_down_cs|cs_6_0" "layer_moments_cs|cs_6_0" "layer_solve_cs|cs_6_0" "layer_steady_cs|cs_6_0" "layer_compose_cs|cs_6_0" "layer_mask_cs|cs_6_0"
                        "look_pyramid_cs|cs_6_0" "look_sunlit_cs|cs_6_0" "look_protect_cs|cs_6_0" "look_shape_cs|cs_6_0" "look_flow_cs|cs_6_0" "resolve_cs|cs_6_0"
                        "meter_cs|cs_6_0" "faces_cs|cs_6_0" "hud_compose_ps|ps_6_0")
  string(REPLACE "|" ";" shader_parts "${shader}")
  list(GET shader_parts 0 shader_name)
  list(GET shader_parts 1 shader_profile)
  set(shader_header "${CALIBRA_SHADER_OUTPUT}/${shader_name}.h")
  add_custom_command(
    OUTPUT "${shader_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T ${shader_profile} -E main -O3 -WX
            -Fh "${shader_header}" -Vn g_${shader_name} "${CMAKE_SOURCE_DIR}/shaders/${shader_name}.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/${shader_name}.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/decode_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli"
            "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${shader_name}.hlsl (${shader_profile})"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${shader_header}")
endforeach()
foreach(tex_shader IN ITEMS "decode_texture_ps|ps_6_0" "decode_texture_cs|cs_6_0")
  string(REPLACE "|" ";" tex_parts "${tex_shader}")
  list(GET tex_parts 0 tex_name)
  list(GET tex_parts 1 tex_profile)
  set(tex_header "${CALIBRA_SHADER_OUTPUT}/${tex_name}.h")
  add_custom_command(
    OUTPUT "${tex_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T ${tex_profile} -E main -O3 -WX
            -Fh "${tex_header}" -Vn g_${tex_name} "${CMAKE_SOURCE_DIR}/shaders/${tex_name}.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/${tex_name}.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/decode_texture.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${tex_name}.hlsl (${tex_profile})"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${tex_header}")
endforeach()
set(encode_shape_header "${CALIBRA_SHADER_OUTPUT}/encode_shape_cs.h")
add_custom_command(
  OUTPUT "${encode_shape_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_CHANGE_POINTWISE_SHAPE=1
          -Fh "${encode_shape_header}" -Vn g_encode_shape_cs "${CMAKE_SOURCE_DIR}/shaders/encode_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/encode_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/decode_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli"
          "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc encode_shape_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${encode_shape_header}")
foreach(shape_variant IN ITEMS "look_shape_fast_cs|1" "look_shape_protect_cs|2")
  string(REPLACE "|" ";" sv_parts "${shape_variant}")
  list(GET sv_parts 0 sv_name)
  list(GET sv_parts 1 sv_id)
  set(sv_header "${CALIBRA_SHADER_OUTPUT}/${sv_name}.h")
  add_custom_command(
    OUTPUT "${sv_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_SHAPE_VARIANT=${sv_id}
            -Fh "${sv_header}" -Vn g_${sv_name} "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${sv_name} (cs_6_0)"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${sv_header}")
endforeach()
set(look_shape_hold_header "${CALIBRA_SHADER_OUTPUT}/look_shape_hold_cs.h")
add_custom_command(
  OUTPUT "${look_shape_hold_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_SHAPE_VARIANT=2 -DCALIBRA_SHAPE_HOLD=1
          -Fh "${look_shape_hold_header}" -Vn g_look_shape_hold_cs "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc look_shape_hold_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${look_shape_hold_header}")
set(look_shape_hold_full_header "${CALIBRA_SHADER_OUTPUT}/look_shape_hold_full_cs.h")
add_custom_command(
  OUTPUT "${look_shape_hold_full_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_SHAPE_VARIANT=2 -DCALIBRA_SHAPE_HOLD=1
          -DCALIBRA_SHAPE_FULL=1 -Fh "${look_shape_hold_full_header}" -Vn g_look_shape_hold_full_cs
          "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc look_shape_hold_full_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${look_shape_hold_full_header}")
set(look_shape_noshadow_header "${CALIBRA_SHADER_OUTPUT}/look_shape_noshadow_cs.h")
add_custom_command(
  OUTPUT "${look_shape_noshadow_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_SHAPE_VARIANT=2 -DCALIBRA_SHAPE_NO_SHADOW=1
          -Fh "${look_shape_noshadow_header}" -Vn g_look_shape_noshadow_cs "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_shape_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
          "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc look_shape_noshadow_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${look_shape_noshadow_header}")
foreach(calm_variant IN ITEMS "look_calm_reduce_cs|0" "look_calm_apply_cs|1")
  string(REPLACE "|" ";" calm_parts "${calm_variant}")
  list(GET calm_parts 0 calm_name)
  list(GET calm_parts 1 calm_apply)
  set(calm_header "${CALIBRA_SHADER_OUTPUT}/${calm_name}.h")
  add_custom_command(
    OUTPUT "${calm_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_CALM_APPLY=${calm_apply}
            -Fh "${calm_header}" -Vn g_${calm_name} "${CMAKE_SOURCE_DIR}/shaders/look_calm_cs.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_calm_cs.hlsl" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${calm_name} (cs_6_0)"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${calm_header}")
endforeach()
set(look_flow_classic_header "${CALIBRA_SHADER_OUTPUT}/look_flow_classic_cs.h")
add_custom_command(
  OUTPUT "${look_flow_classic_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_FLOW_CLASSIC=1
          -Fh "${look_flow_classic_header}" -Vn g_look_flow_classic_cs "${CMAKE_SOURCE_DIR}/shaders/look_flow_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_flow_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli"
          "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc look_flow_classic_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${look_flow_classic_header}")
set(look_calm_reduce_classic_header "${CALIBRA_SHADER_OUTPUT}/look_calm_reduce_classic_cs.h")
add_custom_command(
  OUTPUT "${look_calm_reduce_classic_header}"
  COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_CALM_APPLY=0 -DCALIBRA_CALM_CLASSIC=1
          -Fh "${look_calm_reduce_classic_header}" -Vn g_look_calm_reduce_classic_cs "${CMAKE_SOURCE_DIR}/shaders/look_calm_cs.hlsl"
  DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_calm_cs.hlsl" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
  COMMENT "dxc look_calm_reduce_classic_cs (cs_6_0)"
  VERBATIM)
list(APPEND CALIBRA_SHADER_HEADERS "${look_calm_reduce_classic_header}")

foreach(adapt_variant IN ITEMS "look_adapt_grid_cs|0" "look_adapt_blend_cs|1")
  string(REPLACE "|" ";" adapt_parts "${adapt_variant}")
  list(GET adapt_parts 0 adapt_name)
  list(GET adapt_parts 1 adapt_apply)
  set(adapt_header "${CALIBRA_SHADER_OUTPUT}/${adapt_name}.h")
  add_custom_command(
    OUTPUT "${adapt_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_ADAPT_APPLY=${adapt_apply}
            -Fh "${adapt_header}" -Vn g_${adapt_name} "${CMAKE_SOURCE_DIR}/shaders/look_adapt_cs.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_adapt_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${adapt_name} (cs_6_0)"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${adapt_header}")
endforeach()
foreach(adapt_classic_variant IN ITEMS "look_adapt_classic_grid_cs|0" "look_adapt_classic_decide_cs|1" "look_adapt_classic_apply_cs|2")
  string(REPLACE "|" ";" adapt_classic_parts "${adapt_classic_variant}")
  list(GET adapt_classic_parts 0 adapt_classic_name)
  list(GET adapt_classic_parts 1 adapt_classic_pass)
  set(adapt_classic_header "${CALIBRA_SHADER_OUTPUT}/${adapt_classic_name}.h")
  add_custom_command(
    OUTPUT "${adapt_classic_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_ADAPT_CLASSIC_PASS=${adapt_classic_pass}
            -Fh "${adapt_classic_header}" -Vn g_${adapt_classic_name} "${CMAKE_SOURCE_DIR}/shaders/look_adapt_classic_cs.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/look_adapt_classic_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${adapt_classic_name} (cs_6_0)"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${adapt_classic_header}")
endforeach()
set(CALIBRA_PERSON_SHADER_HEADERS)
foreach(person_variant IN ITEMS
    "person_tiles_cs|0" "person_solve_cs|1" "person_paint_cs|2" "person_resample_cs|3"
    "person_keep_reduce_cs|5" "person_keep_sum_cs|6" "person_keep_apply_cs|7"
    "person_keep_restore_cs|13" "person_amount_cs|14" "person_back_cs|15"
    "person_show_cs|8" "person_stencil_hist_cs|9" "person_stencil_pick_cs|10"
    "person_stencil_apply_cs|11" "person_capture_copy_cs|12"
    "person_steady_cs|16" "person_fit_build_cs|17" "person_fit_solve_cs|18"
    "person_skip_cs|19" "person_sample_cs|20" "person_noise_cs|21"
    "person_carry_cs|22" "person_score_cs|23" "person_blur_cs|24"
    "person_choose_cs|25" "person_core_bins_cs|26" "person_core_cs|27" "person_join_cs|28"
    "person_region_cs|29" "person_decay_cs|30" "person_finish_cs|31"
    "person_level_bins_cs|32" "person_track_state_cs|33"
    "person_stand_solve_cs|34" "person_stand_paint_cs|35"
    "person_table_mask_cs|36" "person_table_pack_cs|37" "person_table_reduce_cs|38"
    "person_table_near_cs|39" "person_table_apply_cs|40"
    "person_many_rows_cs|41"
    "person_many_ground_cs|42"
    "person_many_grid_cs|43"
    "person_many_project_cs|44"
    "person_many_hook_cs|45"
    "person_many_jump_cs|46"
    "person_many_count_cs|47"
    "person_many_decide_cs|48"
    "person_many_paint_cs|49"
    "person_many_merge_cs|50"
    "person_many_near_cs|51"
    "person_many_apply_cs|52"
    "person_near_project_cs|53"
    "person_near_count_cs|54"
    "person_near_decide_cs|55"
    "person_near_paint_cs|56"
    "person_span_noise_cs|57"
    "person_span_det_cs|58"
    "person_span_stage_cs|59"
    "person_span_fill_cs|60"
    "person_span_link_cs|61"
    "person_adapt_pick_cs|62"
    "person_adapt_enclose_cs|63"
    "person_pick_view_cs|64"
    "person_rr_depth_cs|65")
  string(REPLACE "|" ";" person_parts "${person_variant}")
  list(GET person_parts 0 person_name)
  list(GET person_parts 1 person_pass)
  set(person_header "${CALIBRA_SHADER_OUTPUT}/${person_name}.h")
  add_custom_command(
    OUTPUT "${person_header}"
    COMMAND "${CALIBRA_DXC}" -nologo -HV 2021 -T cs_6_0 -E main -O3 -WX -DCALIBRA_PERSON_PASS=${person_pass}
            -Fh "${person_header}" -Vn g_${person_name} "${CMAKE_SOURCE_DIR}/shaders/person_cs.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/person_cs.hlsl" "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${person_name} (cs_6_0)"
    VERBATIM)
  list(APPEND CALIBRA_SHADER_HEADERS "${person_header}")
  list(APPEND CALIBRA_PERSON_SHADER_HEADERS "${person_header}")
endforeach()
add_custom_target(calibra_person_shaders DEPENDS ${CALIBRA_PERSON_SHADER_HEADERS})

# Vulkan's SPIR-V shaders use the same HLSL and the Vulkan SDK's DXC; the Windows SDK's DXC supplies DXIL.
# vk_common.hlsli's Vulkan macros are empty for DXIL when __spirv__ is absent.
find_program(CALIBRA_DXC_SPIRV NAMES dxc HINTS "$ENV{VULKAN_SDK}/Bin" NO_DEFAULT_PATH)
if(NOT CALIBRA_DXC_SPIRV)
  message(FATAL_ERROR "the Vulkan SDK's dxc.exe (VULKAN_SDK/Bin) was not found: it compiles CaLibra's SPIR-V shaders")
endif()
set(CALIBRA_SPIRV_FLAGS -nologo -spirv -HV 2021 -T cs_6_0 -E main -O3 -WX -fspv-target-env=vulkan1.1
    -fvk-t-shift 0 0 -fvk-u-shift 16 0 -fvk-b-shift 32 0)
# One SPIR-V header: g_<name> from shaders/<source>.hlsl with the given -D options (a storage image's format is CALIBRA_VK_TARGET_FORMAT, a string).
function(calibra_add_spirv name source)
  set(header "${CALIBRA_SHADER_OUTPUT}/${name}.h")
  add_custom_command(
    OUTPUT "${header}"
    COMMAND "${CALIBRA_DXC_SPIRV}" ${CALIBRA_SPIRV_FLAGS} ${ARGN} -Fh "${header}" -Vn g_${name} "${CMAKE_SOURCE_DIR}/shaders/${source}.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/${source}.hlsl" "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/decode_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
            "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc (SPIR-V) ${name}"
    VERBATIM)
  set(CALIBRA_SHADER_HEADERS ${CALIBRA_SHADER_HEADERS} "${header}" PARENT_SCOPE)
endfunction()
calibra_add_spirv(encode_vk_sampled encode_cs)
calibra_add_spirv(decode_vk_presr decode_cs "-DCALIBRA_VK_TARGET_FORMAT=\"rgba16f\"")
calibra_add_spirv(motion_vk motion_cs)
# The look stage's three passes, for the Vulkan DLSS placements.
calibra_add_spirv(look_pyramid_vk look_pyramid_cs)
calibra_add_spirv(look_protect_vk look_protect_cs)
calibra_add_spirv(look_flow_vk look_flow_cs)
calibra_add_spirv(look_shape_vk look_shape_cs)
calibra_add_spirv(look_shape_noshadow_vk look_shape_cs -DCALIBRA_SHAPE_NO_SHADOW=1)
# Each later pass's own Transfer/Colour strength, and the exposure meter (sampled for Before upscaling, one per output format for After DLSS).
calibra_add_spirv(resolve_vk resolve_cs)
calibra_add_spirv(meter_vk_sampled meter_cs)
# Keep faces: the twin's recombination and the later passes' protection.
calibra_add_spirv(faces_vk faces_cs)
# HUD-less: the Vulkan composer's pass, one per storage format it writes (BGRA8 back buffers go through rgba8 with the channels swapped).
foreach(format IN ITEMS rgba8 rgb10a2 rgba16f)
  calibra_add_spirv(hud_compose_vk_${format} hud_compose_cs "-DCALIBRA_VK_TARGET_FORMAT=\"${format}\"")
endforeach()
foreach(format IN ITEMS rgba16f r11g11b10f rgba8 rgb10a2 rgba32f)
  calibra_add_spirv(encode_vk_${format} encode_cs -DCALIBRA_VK_SOURCE_STORAGE=1 "-DCALIBRA_VK_TARGET_FORMAT=\"${format}\"")
  calibra_add_spirv(decode_vk_${format} decode_cs -DCALIBRA_VK_SOURCE_STORAGE=1 "-DCALIBRA_VK_TARGET_FORMAT=\"${format}\"")
  calibra_add_spirv(meter_vk_${format} meter_cs -DCALIBRA_VK_SOURCE_STORAGE=1 "-DCALIBRA_VK_TARGET_FORMAT=\"${format}\"")
endforeach()

add_library(calibra_color STATIC
  src/color/encoding.cpp
  src/color/reference.cpp
  src/color/color_pipeline.cpp
  src/color/layer_scale.cpp
  src/color/vk_color_pipeline.cpp
  src/color/hud_composer_d3d12.cpp
  src/look/look_math.cpp
  src/sources/person_depth_clone.cpp
  src/sources/person_mask.cpp
  src/sources/person_pick.cpp
  ${CALIBRA_SHADER_HEADERS})
target_include_directories(calibra_color PRIVATE "${CALIBRA_SHADER_OUTPUT}")
target_link_libraries(calibra_color PUBLIC calibra_nr)

add_library(calibra_sources STATIC
  src/sources/work_size.cpp
  src/sources/frame_capture.cpp
  src/sources/nr_pipeline.cpp
  src/sources/present_source.cpp
  src/sources/after_dlss_source.cpp
  src/sources/pre_sr_source.cpp
  src/sources/vk_nr_pipeline.cpp
  src/sources/look_plan.cpp
  src/sources/auto_exposure.cpp)
target_link_libraries(calibra_sources PUBLIC calibra_color calibra_ngx_hooks calibra_state)

add_library(calibra_state STATIC
  src/state/compute_shadow.cpp)
target_include_directories(calibra_state PUBLIC "${CMAKE_SOURCE_DIR}/src")

add_library(calibra_ui STATIC
  src/ui/localization.cpp
  src/ui/settings.cpp
  src/ui/settings_schema.cpp
  src/ui/controls_coalescer.cpp
  src/ui/status_text.cpp
  src/ui/look_presets.cpp)
target_link_libraries(calibra_ui PUBLIC calibra_color bcrypt)

add_library(calibra_addon_core STATIC
  src/addon/frame_trigger.cpp
  src/addon/device_context.cpp
  src/addon/frame_config.cpp
  src/addon/before_fg_decision.cpp
  src/addon/fg_input.cpp
  src/addon/hud_tags.cpp
  src/addon/hud_frame.cpp
  src/addon/before_fg_report.cpp
  src/addon/hud_present_d3d12.cpp
  src/addon/placement.cpp
  src/addon/vk_route.cpp
  src/addon/chain_plan.cpp
  src/addon/nr_claim.cpp
  src/addon/environment.cpp
  src/addon/swapchain_selector.cpp
  src/addon/dlss_settings.cpp
  src/addon/reshade_version.cpp
  src/addon/ngx_bridge.cpp
  src/addon/d3d11_identity.cpp
  src/addon/dlss_summary.cpp
  src/addon/removal_latch.cpp
  src/addon/launchpad_link.cpp
  src/addon/nr_heartbeat.cpp
  src/addon/rr_observer.cpp
  src/addon/dred.cpp)
target_include_directories(calibra_addon_core SYSTEM PRIVATE "${CALIBRA_RESHADE_INCLUDE}")
target_link_libraries(calibra_addon_core PUBLIC calibra_sources calibra_ui calibra_ngx_hooks calibra_state calibra_minhook_once bcrypt)
# The Vulkan side's log and pending marker (nr::Log, addon::WriteLatchMarker) come from here in the 64-bit half.
target_link_libraries(calibra_vk PUBLIC calibra_addon_core)
target_sources(calibra_vk PRIVATE src/vk/nr_functions.cpp src/vk/nr_timeline.cpp src/vk/command_ring.cpp src/vk/present_relay_host.cpp src/addon/vk_dlss_context.cpp
                                 src/color/hud_composer_vk.cpp)
target_include_directories(calibra_vk PRIVATE "${CALIBRA_SHADER_OUTPUT}")  # the HUD-less composer's SPIR-V headers (made with calibra_color)

add_library(calibra_bridge STATIC
  src/bridge/bridge_sequence.cpp
  src/bridge/d3d12_side.cpp
  src/bridge/record_nr.cpp
  src/bridge/keyed_relay.cpp
  src/bridge/d3d11_bridge.cpp
  src/bridge/d3d11_dlss.cpp
  src/bridge/d3d10_bridge.cpp
  src/bridge/vk_bridge.cpp
  src/bridge/gl_bridge.cpp)
target_link_libraries(calibra_bridge PUBLIC calibra_addon_core calibra_vk calibra_gl d3d11 d3d12 dxgi)

# Clients compile in both halves. The x64 add-on uses the helper for Direct3D 9 and for Vulkan's helper route.
# Direct3D 10, Direct3D 11, OpenGL and Direct3D 12 clients are compiled here but selected only by the x86 front.
add_library(calibra_client STATIC
  src/client/remote_nr.cpp
  src/client/d3d9_client.cpp
  src/client/d3d10_client.cpp
  src/client/d3d11_client.cpp
  src/client/d3d12_client.cpp
  src/client/vk_client.cpp
  src/client/gl_client.cpp)
target_link_libraries(calibra_client PUBLIC calibra_ipc calibra_bridge calibra_vk calibra_gl d3d9 d3d11 dxgi)

add_library(calibra_addon SHARED
  src/addon.cpp
  src/addon/host_common.cpp
  src/addon/before_fg_device.cpp
  src/addon/e2e_harness.cpp
  src/addon/streamline_present.cpp
  src/addon/before_fg_dx12.cpp
  src/addon/before_fg_vk.cpp
  src/addon/helper_front.cpp
  src/addon/live_facts.cpp
  src/addon/log_bridge.cpp
  src/addon/reshade_config_store.cpp
  src/addon/command_list_tracker.cpp
  src/addon/swapchain_usage.cpp
  src/addon/reshade_vk_host.cpp
  src/addon/reshade_gl_host.cpp
  src/addon/reshade_d3d12_host.cpp
  src/ui/overlay.cpp
  src/ui/calibra_widgets.cpp
  src/ui/calibra_pages.cpp
  src/ui/home_console.cpp
  src/ui/stage_picker.cpp)
set_target_properties(calibra_addon PROPERTIES OUTPUT_NAME "calibra" SUFFIX ".addon64")
target_include_directories(calibra_addon SYSTEM PRIVATE "${CALIBRA_RESHADE_INCLUDE}" "${CALIBRA_IMGUI_INCLUDE}")
target_include_directories(calibra_addon PRIVATE "${CALIBRA_GENERATED}")
target_compile_definitions(calibra_addon PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS CALIBRA_VERSION_TEXT="${PROJECT_VERSION}")
target_link_libraries(calibra_addon PRIVATE calibra_addon_core calibra_bridge calibra_client calibra_vk calibra_gl d3d9)
add_dependencies(calibra_addon calibra_build_id)
calibra_version_info(calibra_addon calibra.addon64 VFT_DLL "CaLibra add-on for ReShade")

else()

# The 32-bit add-on's own code. No NGX include path, no shaders, no D3D12 pipeline.
add_library(calibra_ui32 STATIC
  src/sources/work_size.cpp
  src/nr/log.cpp src/nr/process_modules.cpp src/color/encoding.cpp src/look/look_math.cpp
  src/ui/localization.cpp src/ui/settings.cpp src/ui/settings_schema.cpp src/ui/controls_coalescer.cpp src/ui/status_text.cpp src/ui/look_presets.cpp
  src/addon/frame_trigger.cpp src/addon/swapchain_selector.cpp src/addon/launchpad_link.cpp
  src/addon/nr_claim.cpp src/addon/reshade_version.cpp src/addon/environment.cpp src/addon/removal_latch.cpp)
target_include_directories(calibra_ui32 PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(calibra_ui32 PUBLIC dxgi bcrypt version)
# The Vulkan side's log and pending marker come from here in the 32-bit half.
target_link_libraries(calibra_vk PUBLIC calibra_ui32)
add_library(calibra_bridge_sequence STATIC src/bridge/bridge_sequence.cpp)
target_include_directories(calibra_bridge_sequence PUBLIC "${CMAKE_SOURCE_DIR}/src")

endif()

add_library(calibra_ipc STATIC
  src/ipc/control_block.cpp
  src/ipc/settings_text.cpp
  src/ipc/helper_launcher.cpp)
target_include_directories(calibra_ipc PUBLIC "${CMAKE_SOURCE_DIR}/src")
if(CALIBRA_ARCH STREQUAL "x64")
  target_link_libraries(calibra_ipc PUBLIC calibra_ui)
else()
  target_link_libraries(calibra_ipc PUBLIC calibra_ui32)
endif()

if(CALIBRA_ARCH STREQUAL "x86")

add_library(calibra_client STATIC
  src/client/remote_nr.cpp
  src/client/d3d9_client.cpp
  src/client/d3d10_client.cpp
  src/client/d3d11_client.cpp
  src/client/d3d12_client.cpp
  src/client/vk_client.cpp
  src/client/gl_client.cpp
  src/bridge/keyed_relay.cpp)
target_link_libraries(calibra_client PUBLIC calibra_ipc calibra_bridge_sequence calibra_ui32 calibra_vk calibra_gl d3d9 d3d10_1 d3d11 dxgi)

add_library(calibra_addon32 SHARED
  src/addon32.cpp
  src/addon/host_common.cpp
  src/addon/helper_front.cpp
  src/addon/live_facts.cpp
  src/addon/log_bridge.cpp
  src/addon/reshade_config_store.cpp
  src/addon/swapchain_usage.cpp
  src/addon/reshade_vk_host.cpp
  src/addon/reshade_gl_host.cpp
  src/addon/reshade_d3d12_host.cpp
  src/ui/overlay.cpp
  src/ui/calibra_widgets.cpp
  src/ui/calibra_pages.cpp
  src/ui/home_console.cpp
  src/ui/stage_picker.cpp)
set_target_properties(calibra_addon32 PROPERTIES OUTPUT_NAME "calibra" SUFFIX ".addon32")
target_include_directories(calibra_addon32 SYSTEM PRIVATE "${CALIBRA_RESHADE_INCLUDE}" "${CALIBRA_IMGUI_INCLUDE}")
target_include_directories(calibra_addon32 PRIVATE "${CALIBRA_GENERATED}")
target_compile_definitions(calibra_addon32 PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS CALIBRA_VERSION_TEXT="${PROJECT_VERSION}")
target_link_libraries(calibra_addon32 PRIVATE calibra_client calibra_vk calibra_gl delayimp)
# D3D11CreateDevice, the only d3d11.dll import, runs for a Direct3D 10 game's relay alone. Delay-loaded, so a
# Direct3D 9 game never maps d3d11.dll for CaLibra's sake.
target_link_options(calibra_addon32 PRIVATE /DELAYLOAD:d3d11.dll)
add_dependencies(calibra_addon32 calibra_build_id)
calibra_version_info(calibra_addon32 calibra.addon32 VFT_DLL "CaLibra add-on for ReShade (32-bit)")

endif()

if(CALIBRA_ARCH STREQUAL "x64")

set(CALIBRA_HELPER_SOURCES src/helper/main.cpp src/helper/helper.cpp src/helper/transports.cpp)
add_executable(calibra_helper64 WIN32 ${CALIBRA_HELPER_SOURCES})
set_target_properties(calibra_helper64 PROPERTIES OUTPUT_NAME "calibra-helper64")
target_include_directories(calibra_helper64 PRIVATE "${CALIBRA_GENERATED}")
target_link_libraries(calibra_helper64 PRIVATE calibra_bridge calibra_ipc)
add_dependencies(calibra_helper64 calibra_build_id)
calibra_version_info(calibra_helper64 calibra-helper64.exe VFT_APP "CaLibra 64-bit helper")

endif()
