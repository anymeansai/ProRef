cmake_minimum_required(VERSION 3.22)

# Must be set before project(): the oldest macOS the plug-in will load on.
set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum macOS version")

project(ProRef VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Link the MSVC runtime statically so the plug-in has no redistributable dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(MSVC)
    add_compile_options(/utf-8)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PROREF_BUILD_TESTS "Build the test runner and the CPU benchmark" ON)
option(PROREF_BUILD_TOOLS "Build the headless UI snapshot tool" ON)
option(PROREF_COPY_PLUGIN_AFTER_BUILD "Copy the built plug-in into the user's plug-in folders" OFF)
option(PROREF_ENABLE_LTO "Enable link-time optimisation in Release builds" ON)
# On (the default, and what ships): the plug-in passes the audio through untouched and shows the key
# panel until this computer is activated (see docs/ACTIVATION.md). Off: it works without a licence
# key, for development only.
option(PROREF_REQUIRE_ACTIVATION "Lock the plug-in until this computer is activated with a licence key" ON)

# ---------------------------------------------------------------------------
# JUCE (pinned). Point FETCHCONTENT_SOURCE_DIR_JUCE at a local checkout to
# skip the download. Keep it at 8.0.11 or later: from there JUCE bundles the
# VST3 SDK 3.8.0, which is MIT-licensed (see THIRD_PARTY_NOTICES.md); earlier
# JUCE bundles VST3 SDK 3.7.x, under Steinberg's withdrawn proprietary licence
# or the GPLv3.
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.18-security
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(JUCE)

# The pin above is not enough on its own: FETCHCONTENT_SOURCE_DIR_JUCE can point a build at any JUCE
# checkout. Refuse one whose VST3 SDK is older than 3.8.0 (not MIT-licensed).
file(GLOB PROREF_VST3_TYPES_H "${juce_SOURCE_DIR}/modules/*/format_types/VST3_SDK/pluginterfaces/vst/vsttypes.h")
set(PROREF_VST3_SDK_VERSION "")
if(PROREF_VST3_TYPES_H)
    list(GET PROREF_VST3_TYPES_H 0 PROREF_VST3_TYPES_H)
    file(STRINGS "${PROREF_VST3_TYPES_H}" PROREF_VST3_VERSION_LINE REGEX "define[ \t]+kVstVersionString")
    if(PROREF_VST3_VERSION_LINE MATCHES "VST ([0-9]+\\.[0-9]+(\\.[0-9]+)?)")
        set(PROREF_VST3_SDK_VERSION "${CMAKE_MATCH_1}")
    endif()
endif()
if(NOT PROREF_VST3_SDK_VERSION OR PROREF_VST3_SDK_VERSION VERSION_LESS 3.8.0)
    message(FATAL_ERROR "The JUCE in ${juce_SOURCE_DIR} bundles VST3 SDK '${PROREF_VST3_SDK_VERSION}'. "
        "ProRef must be built with VST3 SDK 3.8.0 or later (MIT License): use JUCE 8.0.11 or later.")
endif()
message(STATUS "VST3 SDK ${PROREF_VST3_SDK_VERSION} (from ${juce_SOURCE_DIR})")

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
file(GLOB_RECURSE PROREF_DSP_SOURCES  CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/dsp/*.cpp")
file(GLOB_RECURSE PROREF_UI_SOURCES   CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cpp")
file(GLOB         PROREF_FONT_ASSETS  CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/*.ttf")
file(GLOB         PROREF_LICENSING_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/licensing/*.cpp")
file(GLOB         PROREF_UPDATE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/update/*.cpp")
file(GLOB         PROREF_REFERENCE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/reference/*.cpp")
file(GLOB         PROREF_ENGINE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/*.cpp")

set(PROREF_COMMON_DEFINITIONS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_REPORT_APP_USAGE=0
    PROREF_VERSION_STRING="${PROJECT_VERSION}")

# Monocypher 4.0.3 (BSD-2-Clause or CC0; third_party/monocypher/LICENCE.md): Ed25519 with SHA-512,
# used only to check the signature on a licence. Built as it comes, without the project's warnings.
add_library(ProRefMonocypher STATIC
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)
target_include_directories(ProRefMonocypher SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher")
set_target_properties(ProRefMonocypher PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

# PFFFT (FFTPACK's licence; third_party/pffft/LICENCE.md): every FFT. Built as it comes, without the
# project's warnings. It picks SSE or NEON by itself, per architecture of a universal build.
add_library(ProRefPffft STATIC third_party/pffft/pffft.c)
target_include_directories(ProRefPffft SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pffft")
set_target_properties(ProRefPffft PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
    target_compile_options(ProRefPffft PRIVATE -w)
endif()

juce_add_binary_data(ProRefAssets
    HEADER_NAME ProRefAssets.h
    NAMESPACE   ProRefAssets
    SOURCES     ${PROREF_FONT_ASSETS})

add_library(ProRefBuildFlags INTERFACE)
target_link_libraries(ProRefBuildFlags INTERFACE
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
if(PROREF_ENABLE_LTO)
    target_link_libraries(ProRefBuildFlags INTERFACE juce::juce_recommended_lto_flags)
endif()

# ---------------------------------------------------------------------------
# The plug-in
# ---------------------------------------------------------------------------
# VST3 everywhere; on Apple platforms also an Audio Unit (Logic Pro, GarageBand and other AU hosts).
set(PROREF_FORMATS VST3)
if(APPLE)
    list(APPEND PROREF_FORMATS AU)
endif()

juce_add_plugin(ProRef
    VERSION                     ${PROJECT_VERSION}
    COMPANY_NAME                "AnyMeans Audio"
    BUNDLE_ID                   "com.anymeans.proref"
    PLUGIN_MANUFACTURER_CODE    Anym
    PLUGIN_CODE                 PrRf
    FORMATS                     ${PROREF_FORMATS}
    PRODUCT_NAME                "ProRef"
    DESCRIPTION                 "Reference matching and mastering"
    IS_SYNTH                    FALSE
    NEEDS_MIDI_INPUT            FALSE
    NEEDS_MIDI_OUTPUT           FALSE
    IS_MIDI_EFFECT              FALSE
    # The key panel needs the keyboard: on a Mac, JUCE puts a plug-in view that does not ask for it in
    # the host's window as one that ignores key presses, so a key could only be pasted from the field's
    # menu, never typed. A build that needs no activation leaves the keyboard to the host (the space
    # bar starts and stops the transport there).
    EDITOR_WANTS_KEYBOARD_FOCUS ${PROREF_REQUIRE_ACTIVATION}
    VST3_CATEGORIES             Fx Mastering Analyzer
    COPY_PLUGIN_AFTER_BUILD     ${PROREF_COPY_PLUGIN_AFTER_BUILD})

target_sources(ProRef PRIVATE
    src/PluginProcessor.cpp
    src/Parameters.cpp
    ${PROREF_DSP_SOURCES}
    ${PROREF_REFERENCE_SOURCES}
    ${PROREF_ENGINE_SOURCES}
    ${PROREF_UI_SOURCES}
    ${PROREF_LICENSING_SOURCES}
    ${PROREF_UPDATE_SOURCES})

target_include_directories(ProRef PRIVATE src)
target_compile_definitions(ProRef PUBLIC ${PROREF_COMMON_DEFINITIONS} JUCE_MODAL_LOOPS_PERMITTED=0
    PROREF_REQUIRE_ACTIVATION=$<IF:$<BOOL:${PROREF_REQUIRE_ACTIVATION}>,1,0>)

target_link_libraries(ProRef
    PRIVATE
        ProRefAssets
        ProRefMonocypher
        ProRefPffft
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_cryptography
        juce::juce_dsp
        juce::juce_gui_basics
    PUBLIC
        ProRefBuildFlags)

# ---------------------------------------------------------------------------
# Tests: the processor driven as a host drives it (null, block sizes, no allocation on the audio
# thread, state), licence activation (the key, the licence check, the store's replies through a
# fake transport, the stored licence), the update check, and the editor. Nothing here reaches the
# network or the user's own settings. And the CPU benchmark (tools/Bench.cpp).
# ---------------------------------------------------------------------------
set(PROREF_PLUGIN_SOURCES
    src/PluginProcessor.cpp
    src/Parameters.cpp
    ${PROREF_DSP_SOURCES}
    ${PROREF_REFERENCE_SOURCES}
    ${PROREF_ENGINE_SOURCES}
    ${PROREF_UI_SOURCES}
    ${PROREF_LICENSING_SOURCES}
    ${PROREF_UPDATE_SOURCES})

function(proref_add_console_app target)
    juce_add_console_app(${target} PRODUCT_NAME "${target}")
    target_sources(${target} PRIVATE ${PROREF_PLUGIN_SOURCES})
    target_include_directories(${target} PRIVATE src)
    # These pump the message loop by hand, which the plug-in itself never does.
    target_compile_definitions(${target} PRIVATE
        ${PROREF_COMMON_DEFINITIONS}
        JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="ProRef"
        PROREF_REQUIRE_ACTIVATION=$<IF:$<BOOL:${PROREF_REQUIRE_ACTIVATION}>,1,0>)
    target_link_libraries(${target}
        PRIVATE
            ProRefAssets
            ProRefMonocypher
            ProRefPffft
            juce::juce_audio_formats
            juce::juce_audio_processors
            juce::juce_cryptography
            juce::juce_dsp
            juce::juce_gui_basics
        PUBLIC
            ProRefBuildFlags)
endfunction()

if(PROREF_BUILD_TESTS)
    file(GLOB PROREF_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/processor/*.cpp"
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dsp/*.cpp"
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference/*.cpp"
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/activation/*.cpp"
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/update/*.cpp")

    proref_add_console_app(ProRefTests)
    target_sources(ProRefTests PRIVATE ${PROREF_TEST_SOURCES})
    target_include_directories(ProRefTests PRIVATE tests)

    enable_testing()
    add_test(NAME ProRefTests COMMAND ProRefTests)

    # The CPU benchmark: run by hand or by the build workflow, not by ctest (it takes a while and
    # its numbers depend on the machine).
    proref_add_console_app(ProRefBench)
    target_sources(ProRefBench PRIVATE tools/Bench.cpp)
    target_include_directories(ProRefBench PRIVATE tests)
endif()

# ---------------------------------------------------------------------------
# UI snapshot tool: renders the editor and its parts to PNG files
# ---------------------------------------------------------------------------
if(PROREF_BUILD_TOOLS)
    proref_add_console_app(ProRefSnapshot)
    target_sources(ProRefSnapshot PRIVATE tools/Snapshot.cpp)
    target_include_directories(ProRefSnapshot PRIVATE tests)

    # Listening tool: renders before/after clips through the plug-in
    proref_add_console_app(ProRefClips)
    target_sources(ProRefClips PRIVATE tools/Clips.cpp)
    target_include_directories(ProRefClips PRIVATE tests)
endif()
