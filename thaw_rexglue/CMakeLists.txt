# thaw - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
project(thaw LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(generated/rexglue.cmake)

# Ensure rex::rexglue resolves cleanly when the SDK was built as RelWithDebInfo
if(TARGET rex::rexglue)
    find_program(THAW_REXGLUE_BIN
        NAMES rexglue rexgluerd
        HINTS "${CMAKE_PREFIX_PATH}/bin" "${rexglue_DIR}/../../../bin"
        NO_DEFAULT_PATH
    )
    if(THAW_REXGLUE_BIN)
        set_target_properties(rex::rexglue PROPERTIES
            IMPORTED_LOCATION "${THAW_REXGLUE_BIN}"
            IMPORTED_LOCATION_RELEASE "${THAW_REXGLUE_BIN}"
            IMPORTED_LOCATION_RELWITHDEBINFO "${THAW_REXGLUE_BIN}"
            IMPORTED_LOCATION_DEBUG "${THAW_REXGLUE_BIN}"
        )
    endif()
endif()

# Sources
set(THAW_SOURCES
    src/main.cpp
    src/thaw_menu.cpp
    src/thaw_resolution.cpp
    src/thaw_save_safe.cpp
    src/thaw_save_fix.cpp
    src/thaw_d3d_hooks.cpp
    src/thaw_d3d_trace.cpp
    src/thaw_d3d_state.cpp
    src/thaw_music_probe.cpp
    src/thaw_audio_loader.cpp
    src/thaw_highpoly_probe.cpp
    src/thaw_black_frame_detector.cpp
)

# Phase 0 diagnostic build: instrument every recompiled function so
# __cyg_profile_func_enter can count entries into the statically linked D3D9
# library. Off by default; enable only for a short measurement run.
option(THAW_TRACE_D3D_CALLS "Instrument recompiled code to trace D3D9 API calls" OFF)

option(THAW_BUILD_SELFTEST_ONLY
       "Only build the headless save-layer self test (no recompiled guest code)" OFF)

if(THAW_BUILD_SELFTEST_ONLY)
    add_executable(thaw_save_selftest src/thaw_save_selftest.cpp src/thaw_save_safe.cpp)
    target_include_directories(thaw_save_selftest PRIVATE src)
    target_link_directories(thaw_save_selftest PRIVATE ${CMAKE_PREFIX_PATH}/lib)
    target_link_libraries(thaw_save_selftest PRIVATE rexruntime)
    # rexruntime does not export its include dirs for plain executables.
    if(TARGET rex::runtime)
        get_target_property(_rex_includes rex::runtime INTERFACE_INCLUDE_DIRECTORIES)
        if(_rex_includes)
            target_include_directories(thaw_save_selftest PRIVATE ${_rex_includes})
        endif()
    endif()
    target_compile_options(thaw_save_selftest PRIVATE -O2 -Wall -Wextra)
    return()
endif()

if(WIN32)
    add_executable(thaw WIN32 ${THAW_SOURCES})
else()
    add_executable(thaw ${THAW_SOURCES})
endif()

rexglue_setup_target(thaw)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
if(TARGET thaw_codegen)
    add_custom_target(thaw_patch_recomp
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/apply_recomp_patches.py
                ${CMAKE_CURRENT_SOURCE_DIR}/generated/default
        DEPENDS thaw_codegen
        COMMENT "Applying THAW post-codegen patches (idempotent)"
    )
    if(TARGET thaw_recomp)
        add_dependencies(thaw_recomp thaw_patch_recomp)
    endif()
    add_dependencies(thaw thaw_patch_recomp)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswresample libavutil)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
target_link_libraries(thaw PRIVATE PkgConfig::FFMPEG OpenSSL::Crypto ZLIB::ZLIB)

if(THAW_TRACE_D3D_CALLS AND TARGET thaw_recomp)
    target_compile_options(thaw_recomp PRIVATE -finstrument-functions)
    message(STATUS "THAW: D3D9 call tracing enabled (-finstrument-functions)")
endif()

# Zero-visual-loss CPU optimizations for recompiled PPC code & native runtime hooks.
# Because every user compiles `thaw` locally from their own ISO, -march=native safely
# unlocks the host CPU's exact SIMD/FMA/BMI2 instruction set (Intel or AMD).
option(THAW_CPU_ARCH "Enable host CPU native SIMD optimizations (-march=native)" ON)

if(NOT MSVC)
    set(THAW_OPT_FLAGS
        -O3
        -mssse3
        -msse4.1
        -fno-math-errno
        -fno-trapping-math
        -ffp-contract=fast
    )
    if(THAW_CPU_ARCH)
        list(APPEND THAW_OPT_FLAGS -march=native)
        message(STATUS "THAW: Host CPU native optimizations ENABLED (-O3 -march=native)")
    else()
        message(STATUS "THAW: Portable optimizations ENABLED (-O3)")
    endif()
    if(TARGET thaw_recomp)
        target_compile_options(thaw_recomp PRIVATE ${THAW_OPT_FLAGS})
    endif()
    target_compile_options(thaw PRIVATE ${THAW_OPT_FLAGS})
endif()
