cmake_minimum_required(VERSION 3.20)
project(open_framegen VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "open-framegen targets Windows 10/11 Direct3D 11.")
endif()

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

find_program(FXC_EXECUTABLE NAMES fxc fxc.exe
    HINTS
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.19041.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/x64"
)
if(NOT FXC_EXECUTABLE)
    message(FATAL_ERROR "Could not locate fxc.exe from the Windows 10 SDK.")
endif()

set(OFG_SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(OFG_SHADER_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${OFG_SHADER_BIN_DIR}")

set(OFG_SHADER_FILES
    "${OFG_SHADER_SRC_DIR}/common.hlsli"
    "${OFG_SHADER_SRC_DIR}/pyramid_cut.hlsl"
    "${OFG_SHADER_SRC_DIR}/flow_pyramid.hlsl"
    "${OFG_SHADER_SRC_DIR}/disocclusion.hlsl"
    "${OFG_SHADER_SRC_DIR}/hud_mask.hlsl"
    "${OFG_SHADER_SRC_DIR}/warp_composite.hlsl"
    "${OFG_SHADER_SRC_DIR}/nvof_convert.hlsl"
    "${OFG_SHADER_SRC_DIR}/fps_overlay.hlsl"
)

set(OFG_SHADER_COPIES "")
foreach(src_file IN LISTS OFG_SHADER_FILES)
    get_filename_component(fname "${src_file}" NAME)
    set(dst_file "${OFG_SHADER_BIN_DIR}/${fname}")
    add_custom_command(
        OUTPUT "${dst_file}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${src_file}" "${dst_file}"
        DEPENDS "${src_file}"
        COMMENT "Copying shader ${fname}"
    )
    list(APPEND OFG_SHADER_COPIES "${dst_file}")
endforeach()

set(OFG_CSO_OUTPUTS "")
function(ofg_validate_cs hlsl_file entry_point)
    set(out_cso "${OFG_SHADER_BIN_DIR}/${entry_point}.cso")
    add_custom_command(
        OUTPUT "${out_cso}"
        COMMAND "${FXC_EXECUTABLE}" /nologo /T cs_5_0 /E "${entry_point}" /Ges /WX /I "${OFG_SHADER_SRC_DIR}" /Fo "${out_cso}" "${OFG_SHADER_SRC_DIR}/${hlsl_file}"
        DEPENDS "${OFG_SHADER_SRC_DIR}/${hlsl_file}" "${OFG_SHADER_SRC_DIR}/common.hlsli"
        COMMENT "Validating HLSL cs_5_0 ${hlsl_file}:${entry_point}"
    )
    set(OFG_CSO_OUTPUTS "${OFG_CSO_OUTPUTS};${out_cso}" PARENT_SCOPE)
endfunction()

ofg_validate_cs("pyramid_cut.hlsl" "CSLumaHalf")
ofg_validate_cs("pyramid_cut.hlsl" "CSDownsample2x")
ofg_validate_cs("pyramid_cut.hlsl" "CSSceneCut")
ofg_validate_cs("flow_pyramid.hlsl" "CSFlowLevel")
ofg_validate_cs("flow_pyramid.hlsl" "CSFlowMedian")
ofg_validate_cs("disocclusion.hlsl" "CSDisocclusion")
ofg_validate_cs("hud_mask.hlsl" "CSHudMask")
ofg_validate_cs("hud_mask.hlsl" "CSHudDilate")
ofg_validate_cs("warp_composite.hlsl" "CSWarpComposite")
ofg_validate_cs("nvof_convert.hlsl" "CSPackLumaR8")
ofg_validate_cs("nvof_convert.hlsl" "CSConvertNvOfFlow")
ofg_validate_cs("fps_overlay.hlsl" "CSFpsOverlay")

add_custom_target(ofg_validate_shaders ALL
    DEPENDS ${OFG_SHADER_COPIES} ${OFG_CSO_OUTPUTS}
)

add_library(ofg_core STATIC
    src/core/qpc_clock.cpp
    src/gpu/d3d11_context.cpp
    src/gpu/shader_compiler.cpp
    src/gpu/nvof_probe.cpp
    src/gpu/nvof_backend.cpp
    src/gpu/frame_interpolator.cpp
    src/pacing/frame_pacer.cpp
    src/capture/wgc_capture.cpp
    src/capture/dxgi_dup_capture.cpp
    src/overlay/overlay_window.cpp
)
add_dependencies(ofg_core ofg_validate_shaders)
target_include_directories(ofg_core
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nvof"
)
target_compile_options(ofg_core PRIVATE /W4 /permissive- /EHsc)
target_compile_definitions(ofg_core PUBLIC
    OFG_SHADER_DIR_STR="${OFG_SHADER_BIN_DIR}"
)
target_link_libraries(ofg_core PUBLIC
    d3d11
    dxgi
    dcomp
    d3dcompiler
    dwmapi
    user32
    ole32
    windowsapp
)

add_executable(open-framegen
    src/app/main.cpp
    src/app/window_finder.cpp
    src/app/live_session.cpp
    src/app/user_settings.cpp
)
target_compile_options(open-framegen PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(open-framegen PRIVATE ofg_core)

add_executable(OpenFrameGen WIN32
    src/gui/gui_main.cpp
    src/app/window_finder.cpp
    src/app/live_session.cpp
    src/app/user_settings.cpp
    resources/open_framegen.rc
)
target_compile_options(OpenFrameGen PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(OpenFrameGen PRIVATE ofg_core comctl32 shell32)

add_executable(ofg-bench tools/ofg_bench/main.cpp)
target_compile_options(ofg-bench PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(ofg-bench PRIVATE ofg_core windowscodecs)

add_executable(ofg-test-target tools/ofg_test_target/main.cpp)
target_compile_options(ofg-test-target PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(ofg-test-target PRIVATE d3d11 dxgi user32)

enable_testing()

function(ofg_add_gpu_test target_name src_file)
    add_executable("${target_name}" "${src_file}")
    target_compile_options("${target_name}" PRIVATE /W4 /permissive- /EHsc)
    target_link_libraries("${target_name}" PRIVATE ofg_core)
    add_test(NAME "${target_name}" COMMAND "${target_name}")
    add_test(NAME "${target_name}_warp" COMMAND "${target_name}" --warp)
endfunction()

add_executable(test_pacer_math tests/test_pacer_math.cpp)
target_compile_options(test_pacer_math PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(test_pacer_math PRIVATE ofg_core)
add_test(NAME test_pacer_math COMMAND test_pacer_math)

add_executable(test_settings_and_core
    tests/test_settings_and_core.cpp
    src/app/user_settings.cpp
)
target_compile_options(test_settings_and_core PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(test_settings_and_core PRIVATE ofg_core)
add_test(NAME test_settings_and_core COMMAND test_settings_and_core)

ofg_add_gpu_test(test_scene_cut tests/test_scene_cut.cpp)
ofg_add_gpu_test(test_flow_accuracy tests/test_flow_accuracy.cpp)
ofg_add_gpu_test(test_hud_mask tests/test_hud_mask.cpp)
ofg_add_gpu_test(test_disocclusion tests/test_disocclusion.cpp)
ofg_add_gpu_test(test_nvof_backend tests/test_nvof_backend.cpp)

add_test(NAME test_gui_smoke COMMAND OpenFrameGen --self-test-gui)
