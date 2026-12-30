cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")
endif()
project(Chrome64 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

# Locate bundled SDL3 VC devel package (or user-provided SDL3_DIR)
if(NOT DEFINED SDL3_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL3-3.2.8/cmake")
    set(SDL3_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL3-3.2.8/cmake")
endif()
find_package(SDL3 REQUIRED CONFIG)

# Locate JNI headers (headers only; jvm.dll is loaded dynamically at runtime via LoadLibraryExA)
find_package(JNI QUIET)
if(NOT JNI_INCLUDE_DIRS)
    file(GLOB _jdk_candidates
        "$ENV{JAVA_HOME}"
        "C:/Program Files/Eclipse Adoptium/jdk-*"
        "C:/Program Files/Java/jdk-*"
        "C:/Program Files/Microsoft/jdk-*"
    )
    foreach(_jdk IN LISTS _jdk_candidates)
        if(EXISTS "${_jdk}/include/jni.h" AND EXISTS "${_jdk}/include/win32/jni_md.h")
            set(JNI_INCLUDE_DIRS "${_jdk}/include" "${_jdk}/include/win32")
            break()
        endif()
    endforeach()
endif()
if(NOT JNI_INCLUDE_DIRS)
    message(FATAL_ERROR "JNI headers (jni.h / win32/jni_md.h) not found. Install a 64-bit JDK 21+ or set JAVA_HOME.")
endif()

# Script parser & configuration
add_library(chrome_script STATIC
    src/script/script_parser.cpp
    src/script/game_config.cpp
    src/script/video_settings.cpp
    src/script/game_settings.cpp
    src/script/mission_script.cpp
)
target_include_directories(chrome_script PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# SDL3 platform window
add_library(chrome_platform STATIC
    src/platform/app_window.cpp
)
target_include_directories(chrome_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_platform PUBLIC chrome_script SDL3::SDL3)

# Input subsystem (SDL3 -> DIK / EMouse)
add_library(chrome_input STATIC
    src/input/runtime_input.cpp
)
target_include_directories(chrome_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_input PUBLIC SDL3::SDL3)

# 2D UI localization
add_library(chrome_ui STATIC
    src/ui/localized_strings.cpp
)
target_include_directories(chrome_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_ui PUBLIC chrome_script)

# Vulkan 3D MRT + 2D HUD renderer & F11 Graphics Studio
add_library(chrome_renderer STATIC
    src/renderer/vulkan_loader.cpp
    src/renderer/material_loader.cpp
    src/renderer/lightmap_atlas.cpp
    src/renderer/scene_geometry.cpp
    src/renderer/vulkan_renderer.cpp
    src/renderer/graphics_debug_overlay.cpp
)
target_include_directories(chrome_renderer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_link_libraries(chrome_renderer PUBLIC chrome_platform chrome_script chrome_assets chrome_level SDL3::SDL3)

# Scene, camera & collision world
add_library(chrome_scene STATIC
    src/scene/runtime_camera.cpp
    src/scene/collision_world.cpp
)
target_include_directories(chrome_scene PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_scene PUBLIC chrome_input chrome_level)

# Open Dynamics Engine (ODE 0.16.6, BSD-3-Clause, dDOUBLE precision)
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ode/CMakeLists.txt")
    message(FATAL_ERROR "ODE 0.16.6 sources not found in third_party/ode/. See README.md for build instructions.")
endif()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ODE_DOUBLE_PRECISION ON CACHE BOOL "" FORCE)
set(ODE_WITH_DEMOS OFF CACHE BOOL "" FORCE)
set(ODE_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(ODE_WITH_OPCODE OFF CACHE BOOL "" FORCE)
set(ODE_WITH_GIMPACT OFF CACHE BOOL "" FORCE)
set(ODE_WITH_LIBCCD OFF CACHE BOOL "" FORCE)
set(ODE_WITH_OU OFF CACHE BOOL "" FORCE)
set(ODE_NO_BUILTIN_THREADING_IMPL ON CACHE BOOL "" FORCE)
set(ODE_NO_THREADING_INTF ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/ode EXCLUDE_FROM_ALL)
if(MSVC)
    target_compile_options(ODE PRIVATE /w)
endif()

# Native x64 ODE rigid-body physics, gravity walk & biped ragdoll
add_library(chrome_ode STATIC
    src/physics/ode_world.cpp
    src/physics/ode_physics.cpp
    src/physics/ode_biped.cpp
)
target_include_directories(chrome_ode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_ode PUBLIC chrome_script chrome_scene ODE)

# Navigation, terrain type map & visibility portals
add_library(chrome_nav STATIC
    src/nav/path_map.cpp
    src/nav/terrain_type_map.cpp
    src/nav/portal_system.cpp
)
target_include_directories(chrome_nav PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_nav PUBLIC chrome_level chrome_script)
if(WIN32)
    target_link_libraries(chrome_nav PRIVATE windowscodecs ole32)
endif()

# FX & particle system
add_library(chrome_fx STATIC
    src/fx/fx_registry.cpp
    src/fx/fx_manager.cpp
)
target_include_directories(chrome_fx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_fx PUBLIC chrome_scene)

# Environment subsystems (dynamic lights, grass, water, broken glass)
add_library(chrome_env STATIC
    src/env/light_manager.cpp
    src/env/grass_system.cpp
    src/env/water_system.cpp
    src/env/broken_glass_manager.cpp
)
target_include_directories(chrome_env PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_env PUBLIC chrome_renderer chrome_fx chrome_level chrome_script)

# 64-bit JVM host, handle table & full JNI bridge
add_library(chrome_jvm STATIC
    src/jvm/code_inf_loader.cpp
    src/jvm/jvm_host.cpp
    src/jvm/handle_table.cpp
    src/jvm/file_chunk.cpp
    src/jvm/jni_bridge.cpp
    src/jvm/jni_game_object.cpp
    src/jvm/jni_module.cpp
    src/jvm/jni_module_loader.cpp
    src/jvm/jni_control_object.cpp
    src/jvm/jni_ode.cpp
    src/jvm/jni_fx.cpp
    src/jvm/jni_lifecycle.cpp
    src/jvm/jni_ui_input.cpp
    src/jvm/jni_world3d.cpp
    src/jvm/jni_collision_audio_movie.cpp
    src/jvm/jni_takeover.cpp
)
target_include_directories(chrome_jvm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(chrome_jvm PRIVATE ${JNI_INCLUDE_DIRS})
target_link_libraries(chrome_jvm PUBLIC chrome_script chrome_level chrome_scene chrome_ode chrome_nav chrome_fx chrome_env chrome_ui chrome_assets chrome_audio chrome_video)

# Asset decoders (.tex / .png / .jpg / .tga / .fnt)
add_library(chrome_assets STATIC
    src/assets/texture_decoder.cpp
    src/assets/font_decoder.cpp
)
target_include_directories(chrome_assets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_assets PUBLIC chrome_script)
if(WIN32)
    target_link_libraries(chrome_assets PRIVATE windowscodecs ole32)
endif()

# Native x64 Audio engine (SDL3 Audio, WAV PCM, stb_vorbis OGG, 3D mixer)
add_library(chrome_audio STATIC
    src/audio/wav_decoder.cpp
    src/audio/ogg_decoder.cpp
    src/audio/music_table.cpp
    src/audio/sound_templates.cpp
    src/audio/audio_engine.cpp
)
target_include_directories(chrome_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(chrome_audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(chrome_audio PUBLIC chrome_script SDL3::SDL3)

# Native x64 AVI video decoder (Windows Media Foundation)
add_library(chrome_video STATIC
    src/video/video_player.cpp
)
target_include_directories(chrome_video PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_video PUBLIC chrome_assets chrome_audio)
if(WIN32)
    target_link_libraries(chrome_video PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()

# Level & 3D geometry parsers (.map, .height, lmaps.zip, .3da, .skn, movies)
add_library(chrome_level STATIC
    src/level/heightmap_loader.cpp
    src/level/mesh_3da_loader.cpp
    src/level/skin_loader.cpp
    src/level/zip_reader.cpp
    src/level/lightmap_loader.cpp
    src/level/movie_loader.cpp
    src/level/level_map_loader.cpp
)
target_include_directories(chrome_level PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Engine API & JVM-Vulkan scene manager
add_library(chrome_engine STATIC
    src/engine/engine_api.cpp
    src/engine/jvm_vulkan_scene.cpp
)
target_include_directories(chrome_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(chrome_engine PUBLIC chrome_script chrome_platform chrome_renderer chrome_scene chrome_level chrome_jvm chrome_fx chrome_env chrome_assets chrome_audio chrome_video chrome_input chrome_ui)
if(WIN32)
    target_link_libraries(chrome_engine PRIVATE ole32)
endif()

# Main Chrome64 x64 executable
add_executable(Chrome64 WIN32
    src/launcher/chrome64_main.cpp
)
target_link_libraries(Chrome64 PRIVATE chrome_engine chrome_script SDL3::SDL3)

# Copy SDL3.dll next to Chrome64.exe
add_custom_command(TARGET Chrome64 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:SDL3::SDL3>
        $<TARGET_FILE_DIR:Chrome64>
)
