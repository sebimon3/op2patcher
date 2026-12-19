cmake_minimum_required(VERSION 3.21)
project(op2patcher LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build op2patcher with the Visual Studio x64 C++ toolchain and MASM.")
endif()
enable_language(ASM_MASM RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(OP2_QUICKLOAD_SHADOW "Private stock-authoritative script comparisons" OFF)
option(OP2_QUICKLOAD_SCRIPT_TRIAL "Private accelerated script trial" OFF)
if(OP2_QUICKLOAD_SCRIPT_TRIAL)
    if(OP2_QUICKLOAD_SHADOW)
        message(FATAL_ERROR "Choose either script trial or stock comparisons")
    endif()
    add_compile_definitions(OP2_QUICKLOAD_SCRIPT_TRIAL OP2_QUICKLOAD_SHADOW)
endif()
if(OP2_QUICKLOAD_SHADOW)
    add_compile_definitions(OP2_QUICKLOAD_SHADOW)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(imgui third_party/imgui-1.93.0)
set(crosshair_common
    src/crosshair_geometry.cpp src/crosshair_settings.cpp src/crosshair_texture.cpp src/mini_json.cpp)
set(ui_common src/style.cpp src/hotkeys.cpp src/crosshair_appearance_ui.cpp src/third_person_ui.cpp src/notes_book.cpp)

add_library(op2_armed_reticle SHARED
    src/notes_font.cpp src/notes_panel.cpp src/stash.cpp src/stash_panel.cpp src/stash_icons.cpp
    src/loading_screen_runtime.cpp
    src/quickload_runtime.cpp
    src/crosshair_armed_entry.asm src/crosshair_armed_frame.cpp src/crosshair_armed_payload.cpp
    src/crosshair_fallback_render.cpp ${crosshair_common}
    src/overlay_runtime.cpp src/overlay_graphics.cpp src/overlay_panel.cpp src/wiki_panel.cpp src/artifact_decay.cpp
    src/artifact_decay_boundary.cpp src/artifact_decay_world_draw.cpp src/third_person_runtime.cpp
    src/head_bob_runtime.cpp src/source_movement_runtime.cpp src/source_movement_mesh_entry.asm ${ui_common}
    ${imgui}/imgui.cpp ${imgui}/imgui_draw.cpp ${imgui}/imgui_tables.cpp ${imgui}/imgui_widgets.cpp
    ${imgui}/backends/imgui_impl_dx9.cpp)
set_target_properties(op2_armed_reticle PROPERTIES OUTPUT_NAME op2launcher)
target_include_directories(op2_armed_reticle PRIVATE ${imgui})
target_link_libraries(op2_armed_reticle PRIVATE user32 imm32 bcrypt psapi)
include(scripts/highs.cmake)
target_sources(op2_armed_reticle PRIVATE src/artifact_search.cpp src/recipe_planner.cpp)
target_link_libraries(op2_armed_reticle PRIVATE op2_highs)
option(OP2_SOURCE_HOP_DIAGNOSTICS "Record private Source hop handoff telemetry" OFF)
if(OP2_SOURCE_HOP_DIAGNOSTICS)
    target_compile_definitions(op2_armed_reticle PRIVATE OP2_SOURCE_HOP_DIAGNOSTICS)
endif()

add_custom_target(generate_launcher_payload_hash
    COMMAND ${CMAKE_COMMAND} "-DPAYLOAD=$<TARGET_FILE:op2_armed_reticle>"
        "-DHEADER=$<TARGET_FILE_DIR:op2_armed_reticle>/fallback_payload_hash.h"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_launcher_payload_hash.cmake"
    VERBATIM)
add_dependencies(generate_launcher_payload_hash op2_armed_reticle)

add_executable(op2_launcher WIN32
    src/launcher.rc
    src/notes_store.cpp src/diagnostic_recorder.cpp
    src/main.cpp src/wiki_host.cpp src/game_paths.cpp src/save_state.cpp src/save_browser.cpp src/save_history.cpp
    src/patcher.cpp src/wide_fov_patch.cpp src/third_person_live_session.cpp
    src/keyboard_layout_patch.cpp src/startup_debugger.cpp src/fov_controller.cpp src/fov_settings.cpp
    src/autowalk.cpp src/autowalk_state.cpp ${ui_common}
    src/crosshair_config.cpp src/crosshair_resize_patch.cpp src/crosshair_fallback_loader.cpp
    src/crosshair_live_session.cpp src/overlay_session.cpp src/renderer_image.cpp ${crosshair_common}
    ${imgui}/imgui.cpp ${imgui}/imgui_draw.cpp ${imgui}/imgui_tables.cpp ${imgui}/imgui_widgets.cpp
    ${imgui}/backends/imgui_impl_win32.cpp ${imgui}/backends/imgui_impl_dx9.cpp)
add_dependencies(op2_launcher generate_launcher_payload_hash)
if(OP2_SOURCE_HOP_DIAGNOSTICS)
    target_compile_definitions(op2_launcher PRIVATE OP2_SOURCE_HOP_DIAGNOSTICS)
endif()
target_include_directories(op2_launcher PRIVATE ${imgui} "$<TARGET_FILE_DIR:op2_armed_reticle>")
target_compile_definitions(op2_launcher PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
target_link_libraries(op2_launcher PRIVATE d3d9 dwmapi user32 gdi32 comctl32 ole32 advapi32 bcrypt psapi)

foreach(target op2_launcher op2_armed_reticle)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endforeach()

install(TARGETS op2_launcher op2_armed_reticle RUNTIME DESTINATION .)
install(FILES config.example.json patches.json DESTINATION .)
install(FILES licenses/Dear-ImGui.txt licenses/ProggyClean.txt licenses/ProggyForever.txt DESTINATION licenses)
