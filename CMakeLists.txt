cmake_minimum_required(VERSION 3.20)
project(open_framegen VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    enable_language(RC)
elseif(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)
endif()

option(OFG_STATIC_CRT "Link MSVC static C/C++ runtime (/MT) for standalone binaries" ON)
option(OFG_EMBED_BUILD_SHADER_PATH "Embed build-tree shader directory path for runs outside the build folder" OFF)

add_compile_definitions(
    OFG_VERSION_STRING="${PROJECT_VERSION}"
    OFG_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    OFG_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    OFG_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)

if(WIN32)
    if(OFG_STATIC_CRT AND MSVC)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_compile_definitions(
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

# Community profiles staged into build tree on all platforms
file(GLOB OFG_COMMUNITY_PROFILE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/profiles/community/*.json")
set(OFG_PROFILE_COPIES "")
set(OFG_PROFILE_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/profiles/community")
file(MAKE_DIRECTORY "${OFG_PROFILE_BIN_DIR}")
foreach(prof_file IN LISTS OFG_COMMUNITY_PROFILE_FILES)
    get_filename_component(pfname "${prof_file}" NAME)
    set(pdst "${OFG_PROFILE_BIN_DIR}/${pfname}")
    add_custom_command(
        OUTPUT "${pdst}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${prof_file}" "${pdst}"
        DEPENDS "${prof_file}"
        COMMENT "Copying community profile ${pfname}"
    )
    list(APPEND OFG_PROFILE_COPIES "${pdst}")
endforeach()
add_custom_target(ofg_copy_profiles ALL
    DEPENDS ${OFG_PROFILE_COPIES}
)

enable_testing()

if(WIN32)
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
        "${OFG_SHADER_SRC_DIR}/test_scene.hlsl"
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
    function(ofg_validate_shader hlsl_file entry_point profile)
        set(out_cso "${OFG_SHADER_BIN_DIR}/${entry_point}.cso")
        add_custom_command(
            OUTPUT "${out_cso}"
            COMMAND "${FXC_EXECUTABLE}" /nologo /T "${profile}" /E "${entry_point}" /Ges /WX /I "${OFG_SHADER_SRC_DIR}" /Fo "${out_cso}" "${OFG_SHADER_SRC_DIR}/${hlsl_file}"
            DEPENDS "${OFG_SHADER_SRC_DIR}/${hlsl_file}" "${OFG_SHADER_SRC_DIR}/common.hlsli"
            COMMENT "Validating HLSL ${profile} ${hlsl_file}:${entry_point}"
        )
        set(OFG_CSO_OUTPUTS "${OFG_CSO_OUTPUTS};${out_cso}" PARENT_SCOPE)
    endfunction()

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
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowWide")
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowRescue")
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowRescueFine")
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowLevel")
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowLevelBalanced")
    ofg_validate_cs("flow_pyramid.hlsl" "CSFlowMedian")
    ofg_validate_cs("disocclusion.hlsl" "CSDisocclusion")
    ofg_validate_cs("disocclusion.hlsl" "CSMotionCells")
    ofg_validate_cs("disocclusion.hlsl" "CSMotionRegions")
    ofg_validate_cs("disocclusion.hlsl" "CSFrameScore")
    ofg_validate_cs("hud_mask.hlsl" "CSHudMask")
    ofg_validate_cs("hud_mask.hlsl" "CSHudDilate")
    ofg_validate_cs("warp_composite.hlsl" "CSWarpComposite")
    ofg_validate_cs("warp_composite.hlsl" "CSNeuralDoubt")
    ofg_validate_cs("warp_composite.hlsl" "CSNeuralComposite")
    ofg_validate_cs("nvof_convert.hlsl" "CSPackLumaR8")
    ofg_validate_cs("nvof_convert.hlsl" "CSConvertNvOfFlow")
    ofg_validate_cs("nvof_convert.hlsl" "CSSplatNvOfMidpoint")
    ofg_validate_cs("nvof_convert.hlsl" "CSResolveNvOfMidpoint")
    ofg_validate_cs("fps_overlay.hlsl" "CSFpsOverlay")
    ofg_validate_shader("test_scene.hlsl" "VSTestQuad" "vs_5_0")
    ofg_validate_shader("test_scene.hlsl" "VS3DScene" "vs_5_0")
    ofg_validate_shader("test_scene.hlsl" "PS2DScene" "ps_5_0")
    ofg_validate_shader("test_scene.hlsl" "PS3DScene" "ps_5_0")
    ofg_validate_shader("test_scene.hlsl" "PSHudOverlay" "ps_5_0")

    # The motion network: one file per pass, written by tools/neural/export.py, named after its entry point.
    file(GLOB OFG_NEURAL_FILES CONFIGURE_DEPENDS "${OFG_SHADER_SRC_DIR}/neural/*.hlsl")
    set(OFG_NEURAL_OUTPUTS "")
    file(MAKE_DIRECTORY "${OFG_SHADER_BIN_DIR}/neural")
    foreach(src_file IN LISTS OFG_NEURAL_FILES)
        get_filename_component(entry_point "${src_file}" NAME_WE)
        set(out_cso "${OFG_SHADER_BIN_DIR}/neural/${entry_point}.cso")
        add_custom_command(
            OUTPUT "${out_cso}"
            COMMAND "${FXC_EXECUTABLE}" /nologo /T cs_5_0 /E "${entry_point}" /Ges /WX /Fo "${out_cso}" "${src_file}"
            DEPENDS "${src_file}" "${OFG_SHADER_SRC_DIR}/neural/neural_common.hlsli"
            COMMENT "Validating HLSL cs_5_0 ${entry_point}"
        )
        list(APPEND OFG_NEURAL_OUTPUTS "${out_cso}")
    endforeach()

    add_custom_target(ofg_validate_shaders ALL
        DEPENDS ${OFG_SHADER_COPIES} ${OFG_CSO_OUTPUTS} ${OFG_NEURAL_OUTPUTS}
    )

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/resources")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.manifest.in"
        "${CMAKE_CURRENT_BINARY_DIR}/resources/app.manifest"
        @ONLY
    )

    add_library(ofg_core STATIC
        src/core/qpc_clock.cpp
        src/gpu/d3d11_context.cpp
        src/gpu/shader_compiler.cpp
        src/gpu/nvof_probe.cpp
        src/gpu/nvof_backend.cpp
        src/gpu/neural_flow.cpp
        src/gpu/frame_interpolator.cpp
        src/pacing/frame_pacer.cpp
        src/capture/wgc_capture.cpp
        src/capture/dxgi_dup_capture.cpp
        src/overlay/overlay_window.cpp
        src/app/system_check.cpp
        src/app/test_viewport.cpp
    )
    add_dependencies(ofg_core ofg_validate_shaders)
    target_include_directories(ofg_core
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nvof"
    )
    target_compile_options(ofg_core PRIVATE /W4 /permissive- /EHsc /utf-8)
    if(OFG_EMBED_BUILD_SHADER_PATH)
        target_compile_definitions(ofg_core PUBLIC
            OFG_SHADER_DIR_STR="${OFG_SHADER_BIN_DIR}"
        )
    endif()
    target_link_libraries(ofg_core PUBLIC
        d3d11
        dxgi
        dcomp
        d3dcompiler
        dwmapi
        user32
        ole32
        shell32
        windowsapp
    )

    add_executable(open-framegen
        src/app/main.cpp
        src/app/updater.cpp
        src/app/window_finder.cpp
        src/app/live_session.cpp
        src/app/user_settings.cpp
    )
    add_dependencies(open-framegen ofg_copy_profiles)
    target_compile_options(open-framegen PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(open-framegen PRIVATE ofg_core winhttp bcrypt shell32)

    add_executable(OpenFrameGen WIN32
        src/gui/gui_main.cpp
        src/gui/settings_window.cpp
        src/gui/test_window.cpp
        src/app/updater.cpp
        src/app/window_finder.cpp
        src/app/live_session.cpp
        src/app/user_settings.cpp
        resources/open_framegen.rc
    )
    add_dependencies(OpenFrameGen ofg_copy_profiles)
    target_include_directories(OpenFrameGen PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/resources"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    )
    target_compile_options(OpenFrameGen PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(OpenFrameGen PRIVATE ofg_core comctl32 shell32 gdiplus uxtheme winhttp bcrypt)
    if(MSVC)
        target_link_options(OpenFrameGen PRIVATE /MANIFEST:NO)
    endif()

    add_executable(ofg-bench tools/ofg_bench/main.cpp)
    target_compile_options(ofg-bench PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(ofg-bench PRIVATE ofg_core windowscodecs)

    add_executable(ofg-test-target tools/ofg_test_target/main.cpp)
    target_compile_options(ofg-test-target PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(ofg-test-target PRIVATE d3d11 dxgi user32)

    function(ofg_add_gpu_test target_name src_file)
        add_executable("${target_name}" "${src_file}")
        target_compile_options("${target_name}" PRIVATE /W4 /permissive- /EHsc /utf-8)
        target_link_libraries("${target_name}" PRIVATE ofg_core)
        add_test(NAME "${target_name}" COMMAND "${target_name}")
        add_test(NAME "${target_name}_warp" COMMAND "${target_name}" --warp)
    endfunction()

    add_executable(test_pacer_math tests/test_pacer_math.cpp)
    target_compile_options(test_pacer_math PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(test_pacer_math PRIVATE ofg_core)
    add_test(NAME test_pacer_math COMMAND test_pacer_math)

    add_executable(test_settings_and_core
        tests/test_settings_and_core.cpp
        src/app/updater.cpp
        src/app/user_settings.cpp
        src/app/window_finder.cpp
    )
    add_dependencies(test_settings_and_core ofg_copy_profiles)
    target_compile_options(test_settings_and_core PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(test_settings_and_core PRIVATE ofg_core winhttp bcrypt shell32)
    add_test(NAME test_settings_and_core COMMAND test_settings_and_core)

    add_executable(test_detail_score tests/test_detail_score.cpp)
    target_compile_options(test_detail_score PRIVATE /W4 /permissive- /EHsc /utf-8)
    add_test(NAME test_detail_score COMMAND test_detail_score)

    ofg_add_gpu_test(test_scene_cut tests/test_scene_cut.cpp)
    ofg_add_gpu_test(test_flow_accuracy tests/test_flow_accuracy.cpp)
    ofg_add_gpu_test(test_hud_mask tests/test_hud_mask.cpp)
    ofg_add_gpu_test(test_disocclusion tests/test_disocclusion.cpp)
    ofg_add_gpu_test(test_nvof_backend tests/test_nvof_backend.cpp)

    add_executable(test_diagnostics_and_viewport
        tests/test_diagnostics_and_viewport.cpp
        src/app/live_session.cpp
        src/app/user_settings.cpp
        src/app/window_finder.cpp
    )
    target_compile_options(test_diagnostics_and_viewport PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_libraries(test_diagnostics_and_viewport PRIVATE ofg_core)
    add_test(NAME test_diagnostics_and_viewport COMMAND test_diagnostics_and_viewport)
    add_test(NAME test_diagnostics_and_viewport_warp COMMAND test_diagnostics_and_viewport --warp)

    add_test(NAME test_gui_smoke COMMAND OpenFrameGen --self-test-gui)

    install(TARGETS OpenFrameGen open-framegen ofg-bench RUNTIME DESTINATION .)
    install(FILES ${OFG_SHADER_FILES} ${OFG_CSO_OUTPUTS} DESTINATION shaders)
    install(FILES ${OFG_NEURAL_OUTPUTS} DESTINATION shaders/neural)
    if(OFG_COMMUNITY_PROFILE_FILES)
        install(FILES ${OFG_COMMUNITY_PROFILE_FILES} DESTINATION profiles/community)
    endif()
    file(GLOB OFG_DOC_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.md")
    if(OFG_DOC_FILES)
        install(FILES ${OFG_DOC_FILES} DESTINATION docs)
    endif()
    install(FILES README.md LICENSE DESTINATION .)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md")
        install(FILES CHANGELOG.md DESTINATION .)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/Install.ps1")
        install(FILES packaging/Install.ps1 packaging/Uninstall.ps1 DESTINATION .)
    endif()

    set(CPACK_PACKAGE_NAME "open-framegen")
    set(CPACK_PACKAGE_VENDOR "OpenFrameGen Contributors")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Zero-injection real-time frame generation")
    set(CPACK_PACKAGE_VERSION_MAJOR "${PROJECT_VERSION_MAJOR}")
    set(CPACK_PACKAGE_VERSION_MINOR "${PROJECT_VERSION_MINOR}")
    set(CPACK_PACKAGE_VERSION_PATCH "${PROJECT_VERSION_PATCH}")
    set(CPACK_PACKAGE_FILE_NAME "open-framegen-v${PROJECT_VERSION}-win64")
    set(CPACK_GENERATOR "ZIP")
    include(CPack)

elseif(APPLE)
    set(OFG_METAL_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/metal/open_framegen.metal")
    set(OFG_METAL_SHADER_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders/metal")
    file(MAKE_DIRECTORY "${OFG_METAL_SHADER_BIN_DIR}")
    set(OFG_METAL_SHADER_DST "${OFG_METAL_SHADER_BIN_DIR}/open_framegen.metal")
    add_custom_command(
        OUTPUT "${OFG_METAL_SHADER_DST}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OFG_METAL_SHADER_SRC}" "${OFG_METAL_SHADER_DST}"
        DEPENDS "${OFG_METAL_SHADER_SRC}"
        COMMENT "Copying Metal compute shader open_framegen.metal"
    )
    add_custom_target(ofg_metal_shaders ALL DEPENDS "${OFG_METAL_SHADER_DST}")

    add_library(ofg_core STATIC
        src/core/clock_posix.cpp
        src/pacing/frame_pacer.cpp
        src/app/user_settings.cpp
        src/app/updater.cpp
        src/platform/macos/metal_interpolator.mm
        src/platform/macos/macos_platform.mm
    )
    add_dependencies(ofg_core ofg_metal_shaders ofg_copy_profiles)
    target_include_directories(ofg_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(ofg_core PRIVATE -Wall -Wextra -Wpedantic)
    set_source_files_properties(
        src/platform/macos/metal_interpolator.mm
        src/platform/macos/macos_platform.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc"
    )
    if(OFG_EMBED_BUILD_SHADER_PATH)
        target_compile_definitions(ofg_core PUBLIC OFG_METAL_SHADER_DIR_STR="${OFG_METAL_SHADER_BIN_DIR}")
    endif()
    target_link_libraries(ofg_core PUBLIC
        "-framework Metal"
        "-framework QuartzCore"
        "-framework AppKit"
        "-framework CoreGraphics"
        "-framework CoreVideo"
        "-framework IOSurface"
        "-framework Foundation"
        "-framework ImageIO"
        "-framework ScreenCaptureKit"
        "-framework CoreMedia"
    )

    add_executable(open-framegen src/platform/macos/macos_cli_main.mm)
    target_link_libraries(open-framegen PRIVATE ofg_core)
    set_source_files_properties(src/platform/macos/macos_cli_main.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")

    add_executable(OpenFrameGen src/platform/macos/macos_gui.mm)
    target_link_libraries(OpenFrameGen PRIVATE ofg_core)
    set_source_files_properties(src/platform/macos/macos_gui.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")

    add_executable(ofg-bench src/platform/macos/macos_bench.mm)
    target_link_libraries(ofg-bench PRIVATE ofg_core)
    set_source_files_properties(src/platform/macos/macos_bench.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")

    add_executable(ofg-test-target src/platform/macos/macos_test_target.mm)
    target_link_libraries(ofg-test-target PRIVATE ofg_core)
    set_source_files_properties(src/platform/macos/macos_test_target.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")

    add_executable(test_pacer_math tests/test_pacer_math.cpp)
    target_link_libraries(test_pacer_math PRIVATE ofg_core)
    add_test(NAME test_pacer_math COMMAND test_pacer_math)

    add_executable(test_settings_and_core tests/test_settings_and_core.cpp)
    target_link_libraries(test_settings_and_core PRIVATE ofg_core)
    add_test(NAME test_settings_and_core COMMAND test_settings_and_core)

    add_executable(test_detail_score tests/test_detail_score.cpp)
    add_test(NAME test_detail_score COMMAND test_detail_score)

    foreach(t IN ITEMS test_scene_cut test_flow_accuracy test_hud_mask test_disocclusion)
        add_executable("${t}" "tests/${t}.cpp")
        target_link_libraries("${t}" PRIVATE ofg_core)
        add_test(NAME "${t}" COMMAND "${t}")
    endforeach()

    add_test(NAME test_gui_smoke COMMAND OpenFrameGen --self-test-gui)

else()
    # Linux: Vulkan 1.2 Compute + X11/XWayland capture & overlay
    find_package(Vulkan REQUIRED)
    find_program(GLSLANG_VALIDATOR NAMES glslangValidator REQUIRED)

    set(OFG_VK_SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders/vulkan")
    set(OFG_VK_SHADER_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders/vulkan")
    file(MAKE_DIRECTORY "${OFG_VK_SHADER_BIN_DIR}")

    set(OFG_VK_COMP_NAMES
        luma_half
        downsample_2x
        scene_cut
        flow_level
        flow_level_balanced
        flow_median
        disocclusion
        motion_cells
        motion_regions
        hud_mask
        hud_dilate
        warp_composite
        fps_overlay
    )
    set(OFG_VK_SPV_OUTPUTS "")
    foreach(sname IN LISTS OFG_VK_COMP_NAMES)
        set(src_comp "${OFG_VK_SHADER_SRC_DIR}/${sname}.comp")
        set(dst_spv "${OFG_VK_SHADER_BIN_DIR}/${sname}.spv")
        add_custom_command(
            OUTPUT "${dst_spv}"
            COMMAND "${GLSLANG_VALIDATOR}" -V "${src_comp}" -o "${dst_spv}"
            DEPENDS "${src_comp}"
            COMMENT "Compiling Vulkan SPIR-V shader ${sname}.comp"
        )
        list(APPEND OFG_VK_SPV_OUTPUTS "${dst_spv}")
    endforeach()
    add_custom_target(ofg_vulkan_shaders ALL DEPENDS ${OFG_VK_SPV_OUTPUTS})

    add_library(ofg_core STATIC
        src/core/clock_posix.cpp
        src/pacing/frame_pacer.cpp
        src/app/user_settings.cpp
        src/app/updater.cpp
        src/platform/linux/vulkan_interpolator.cpp
        src/platform/linux/linux_platform.cpp
    )
    add_dependencies(ofg_core ofg_vulkan_shaders ofg_copy_profiles)
    target_include_directories(ofg_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(ofg_core PRIVATE -Wall -Wextra -Wpedantic)
    if(OFG_EMBED_BUILD_SHADER_PATH)
        target_compile_definitions(ofg_core PUBLIC OFG_VULKAN_SHADER_DIR_STR="${OFG_VK_SHADER_BIN_DIR}")
    endif()
    target_link_libraries(ofg_core PUBLIC Vulkan::Vulkan dl pthread)

    add_executable(open-framegen src/platform/linux/linux_cli_main.cpp)
    target_compile_options(open-framegen PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(open-framegen PRIVATE ofg_core)

    add_executable(OpenFrameGen src/platform/linux/linux_gui.cpp)
    target_compile_options(OpenFrameGen PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(OpenFrameGen PRIVATE ofg_core)

    add_executable(ofg-bench src/platform/linux/linux_bench.cpp)
    target_compile_options(ofg-bench PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(ofg-bench PRIVATE ofg_core)

    add_executable(ofg-test-target src/platform/linux/linux_test_target.cpp)
    target_compile_options(ofg-test-target PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(ofg-test-target PRIVATE ofg_core)

    if(OFG_STATIC_CRT AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        foreach(t IN ITEMS open-framegen OpenFrameGen ofg-bench ofg-test-target)
            target_link_options("${t}" PRIVATE -static-libstdc++ -static-libgcc)
        endforeach()
    endif()

    add_executable(test_pacer_math tests/test_pacer_math.cpp)
    target_link_libraries(test_pacer_math PRIVATE ofg_core)
    add_test(NAME test_pacer_math COMMAND test_pacer_math)

    add_executable(test_settings_and_core tests/test_settings_and_core.cpp)
    target_link_libraries(test_settings_and_core PRIVATE ofg_core)
    add_test(NAME test_settings_and_core COMMAND test_settings_and_core)

    add_executable(test_detail_score tests/test_detail_score.cpp)
    add_test(NAME test_detail_score COMMAND test_detail_score)

    foreach(t IN ITEMS test_scene_cut test_flow_accuracy test_hud_mask test_disocclusion)
        add_executable("${t}" "tests/${t}.cpp")
        target_link_libraries("${t}" PRIVATE ofg_core)
        add_test(NAME "${t}" COMMAND "${t}")
    endforeach()

    add_test(NAME test_gui_smoke COMMAND OpenFrameGen --self-test-gui)
endif()

# A hung GPU or window test must fail instead of blocking the whole run.
get_property(ofg_all_tests DIRECTORY PROPERTY TESTS)
if(ofg_all_tests)
    set_tests_properties(${ofg_all_tests} PROPERTIES TIMEOUT 120)
endif()
