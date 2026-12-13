cmake_minimum_required(VERSION 3.22)

project(StreamLeveler VERSION 1.1.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "" FORCE)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
endif()

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.18-security
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(JUCE)

# Point Options → Audio/MIDI Settings at our Mono-aware panel (inputs
# first; one in / one out when Mono is on). Idempotent across reconfigure
# and undoes a previous unpair-all patch of the stock selector.
set(_sl_standalone_h
    "${juce_SOURCE_DIR}/modules/juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h")
set(_sl_patch_py "${CMAKE_CURRENT_BINARY_DIR}/patch_standalone_audio_settings.py")
file(WRITE "${_sl_patch_py}" [=[
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text(encoding="utf-8")

text = text.replace(
    "(pluginHolder.processor.get() != nullptr && pluginHolder.processor->producesMidi()),\n                              false, false),",
    "(pluginHolder.processor.get() != nullptr && pluginHolder.processor->producesMidi()),\n                              true, false),",
)

if "launchStandaloneAudioSettings" not in text:
    needle = "namespace juce\n{"
    idx = text.find(needle)
    if idx < 0:
        raise SystemExit("standalone header: namespace juce not found")
    fwd = (
        "namespace juce { class StandalonePluginHolder; }\n"
        "namespace mkc { void launchStandaloneAudioSettings (juce::StandalonePluginHolder&); }\n\n"
    )
    text = text[:idx] + fwd + text[idx:]

if "mkc::launchStandaloneAudioSettings" not in text:
    start = text.find("    void showAudioSettingsDialog()")
    if start < 0:
        raise SystemExit("standalone header: showAudioSettingsDialog not found")
    brace = text.find("{", start)
    depth = 0
    end = None
    for i, ch in enumerate(text[brace:], brace):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
    if end is None:
        raise SystemExit("standalone header: unmatched braces in showAudioSettingsDialog")
    replacement = (
        "    void showAudioSettingsDialog()\n"
        "    {\n"
        "        mkc::launchStandaloneAudioSettings (*this);\n"
        "    }"
    )
    text = text[:start] + replacement + text[end:]

path.write_text(text, encoding="utf-8")
print("Standalone Audio Settings: Mono checkbox + input-first layout")
]=])
find_program(_sl_python NAMES python3 python)
if(EXISTS "${_sl_standalone_h}" AND NOT _sl_python)
    message(FATAL_ERROR "python3 is required to patch standalone Audio Settings")
endif()
if(EXISTS "${_sl_standalone_h}" AND _sl_python)
    execute_process(
        COMMAND "${_sl_python}" "${_sl_patch_py}" "${_sl_standalone_h}"
        RESULT_VARIABLE _sl_patch_rv
        OUTPUT_VARIABLE _sl_patch_out
        ERROR_VARIABLE _sl_patch_err
    )
    if(NOT _sl_patch_rv EQUAL 0)
        message(FATAL_ERROR "Failed to patch standalone Audio Settings:\n${_sl_patch_err}")
    endif()
    string(STRIP "${_sl_patch_out}" _sl_patch_out)
    message(STATUS "${_sl_patch_out}")
endif()

# AU is macOS-only; drop it on other platforms so cross-platform builds don't trip.
if(APPLE)
    set(STREAM_LEVELER_FORMATS VST3 AU Standalone)
else()
    set(STREAM_LEVELER_FORMATS VST3 Standalone)
endif()

# Default ON for local dev so the plugin lands in the system folder; CI passes OFF
# to skip the post-build copy (it would either need admin or fail).
if(NOT DEFINED STREAM_LEVELER_COPY_AFTER_BUILD)
    set(STREAM_LEVELER_COPY_AFTER_BUILD TRUE)
endif()

# Open-source / donationware default: trial and license activation gates are
# shelved (OFF) so the plugin runs unlocked out of the box with no disk trial
# writes, no machine-ID reads, and no activation overlay. Pass ON to re-enable.
option(STREAM_LEVELER_ENABLE_LICENSING
    "Enable the 14-day trial and license activation gate"
    OFF)

if(STREAM_LEVELER_ENABLE_LICENSING)
    set(STREAM_LEVELER_ENABLE_LICENSING_VALUE 1)
else()
    set(STREAM_LEVELER_ENABLE_LICENSING_VALUE 0)
endif()

# Paid-config default. A time-gated beta must pass ON explicitly — past
# the date in BetaConfig.h, ON compiles expired passthrough with no
# Activate field. CI and package scripts also pass OFF.
option(STREAM_LEVELER_ENABLE_BETA_EXPIRY
    "Enable the hard beta expiration passthrough gate"
    OFF)

if(STREAM_LEVELER_ENABLE_BETA_EXPIRY)
    set(STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE 1)
else()
    set(STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE 0)
endif()

# Legacy SLVL- beta keys are symmetric — anyone with the binary can forge
# one — and their only time gate is the beta expiry above. A paid build
# (expiry OFF) must therefore refuse them entirely, or a beta key becomes
# a permanent license. Defaults to the expiry setting so "beta build"
# stays a single switch; CI release builds also pass OFF explicitly.
if(NOT DEFINED STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS)
    set(STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS ${STREAM_LEVELER_ENABLE_BETA_EXPIRY})
endif()
if(STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS)
    set(STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE 1)
else()
    set(STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE 0)
endif()

juce_add_plugin(StreamLeveler
    COMPANY_NAME            "Michael Curtis"
    COMPANY_WEBSITE         "https://producedbymkc.com"
    BUNDLE_ID               com.michaelcurtis.streamleveler
    PLUGIN_MANUFACTURER_CODE MiCu
    PLUGIN_CODE             Slvl
    FORMATS                 ${STREAM_LEVELER_FORMATS}
    PRODUCT_NAME            "Livestream Leveler"
    IS_SYNTH                FALSE
    NEEDS_MIDI_INPUT        FALSE
    NEEDS_MIDI_OUTPUT       FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD ${STREAM_LEVELER_COPY_AFTER_BUILD}
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Livestream Leveler needs microphone access to process live audio input."
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/resources/app_icon.png"
)

target_sources(StreamLeveler PRIVATE
    source/PluginProcessor.cpp
    source/PluginEditor.cpp
    source/BetaOverlay.cpp
    source/OscBridge.cpp
    source/StandaloneAudioSettings.cpp
)

juce_add_binary_data(StreamLevelerAssets SOURCES
    resources/mkc_logo.png
    resources/fonts/DMSansRegular.ttf
    resources/fonts/DMSansMedium.ttf
    resources/fonts/DMSansBold.ttf
    resources/fonts/DMMonoRegular.ttf
    resources/fonts/DMMonoMedium.ttf
    resources/fonts/CormorantGaramond.ttf
)

target_include_directories(StreamLeveler PRIVATE source)

target_compile_definitions(StreamLeveler PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    STREAM_LEVELER_ENABLE_LICENSING=${STREAM_LEVELER_ENABLE_LICENSING_VALUE}
    STREAM_LEVELER_ENABLE_BETA_EXPIRY=${STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE}
    STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE}
    _USE_MATH_DEFINES   # MSVC needs this for M_PI in <cmath>
)

target_link_libraries(StreamLeveler PRIVATE
    StreamLevelerAssets
    juce::juce_audio_utils
    juce::juce_cryptography
    juce::juce_dsp
    juce::juce_osc
    juce::juce_audio_plugin_client
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags
)

# Override JUCE's generated Icon.icns with our hand-baked multi-resolution
# version. JUCE downsamples ICON_BIG from a single PNG; the .icns in
# resources/ is rendered directly from app_icon.svg at every Apple-standard
# size (16/32/64/128/256/512/1024) for sharper Dock rendering at small
# sizes. CFBundleIconFile is still set to "Icon" by JUCE, so dropping our
# file in as Icon.icns is all that's needed.
#
# After the icon swap, re-sign the bundle ad-hoc with --force --deep so the
# new Icon.icns is part of the signature. Without this, the linker's
# default ad-hoc signature leaves Info.plist=not bound and Sealed
# Resources=none, which means TCC (the macOS privacy daemon) can't persist
# the microphone-permission grant — every relaunch re-prompts for mic
# access. A properly sealed ad-hoc signature lets TCC associate the grant
# with the bundle by Bundle ID + path.
if(APPLE)
    set(STREAM_LEVELER_ICNS "${CMAKE_CURRENT_SOURCE_DIR}/resources/app_icon.icns")
    set(STREAM_LEVELER_BLUETOOTH_PERMISSION_TEXT
        "Livestream Leveler uses Bluetooth only when you open Bluetooth MIDI pairing in Audio/MIDI Settings.")
    foreach(FORMAT IN ITEMS Standalone AU VST3)
        set(TARGET_NAME StreamLeveler_${FORMAT})
        if(TARGET ${TARGET_NAME})
            if(FORMAT STREQUAL "Standalone")
                add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${STREAM_LEVELER_ICNS}"
                        "$<TARGET_BUNDLE_CONTENT_DIR:${TARGET_NAME}>/Resources/Icon.icns"
                    COMMAND plutil -replace NSBluetoothAlwaysUsageDescription -string
                        "${STREAM_LEVELER_BLUETOOTH_PERMISSION_TEXT}"
                        "$<TARGET_BUNDLE_CONTENT_DIR:${TARGET_NAME}>/Info.plist"
                    COMMAND codesign --force --deep --sign -
                        --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/resources/installer/entitlements/standalone.entitlements"
                        "$<TARGET_BUNDLE_DIR:${TARGET_NAME}>"
                    VERBATIM)
            else()
                add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${STREAM_LEVELER_ICNS}"
                        "$<TARGET_BUNDLE_CONTENT_DIR:${TARGET_NAME}>/Resources/Icon.icns"
                    COMMAND codesign --force --deep --sign -
                        "$<TARGET_BUNDLE_DIR:${TARGET_NAME}>"
                    VERBATIM)
            endif()
        endif()
    endforeach()

    add_custom_target(StreamLeveler_InstallLocalMac
        COMMAND ${CMAKE_COMMAND} -E env
            BUILD_DIR=${CMAKE_BINARY_DIR}
            CONFIG=$<CONFIG>
            SKIP_CONFIGURE=1
            SKIP_BUILD=1
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/install-local-mac.sh"
        DEPENDS StreamLeveler_All
        USES_TERMINAL
        VERBATIM
        COMMENT "Installing local AU/VST3 bundles for DAW testing")
endif()

# ── Keygen CLI ────────────────────────────────────────────────────────────
# Tiny standalone tool that prints a beta key for a given tester name.
# Shares LicenseGate.h with the plugin so the algorithm is single-source.
juce_add_console_app(StreamLevelerKeygen
    PRODUCT_NAME "stream-leveler-keygen"
)

target_sources(StreamLevelerKeygen PRIVATE
    source/StreamLevelerKeygen.cpp
)

target_include_directories(StreamLevelerKeygen PRIVATE source)

target_compile_definitions(StreamLevelerKeygen PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
)

target_link_libraries(StreamLevelerKeygen PRIVATE
    juce::juce_core
    juce::juce_cryptography
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

# ── InitKeys CLI ──────────────────────────────────────────────────────────
# One-shot RSA-2048 keypair generator. Writes the private key to
# ~/.streamleveler-keyserver/private.key and prints the public key
# components to stdout for pasting into source/RsaPublicKey.h.
juce_add_console_app(StreamLevelerInitKeys
    PRODUCT_NAME "stream-leveler-init-keys"
)

target_sources(StreamLevelerInitKeys PRIVATE
    source/StreamLevelerInitKeys.cpp
)

target_include_directories(StreamLevelerInitKeys PRIVATE source)

target_compile_definitions(StreamLevelerInitKeys PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
)

target_link_libraries(StreamLevelerInitKeys PRIVATE
    juce::juce_core
    juce::juce_cryptography
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

# ── Smoke tests ──────────────────────────────────────────────────────────
# Tiny no-framework executable for DSP/license sanity checks. Golden-audio
# regression coverage can grow here without adding a third-party test dependency.
juce_add_console_app(StreamLevelerTests
    PRODUCT_NAME "stream-leveler-tests"
)

target_sources(StreamLevelerTests PRIVATE
    tests/StreamLevelerTests.cpp
    source/PluginProcessor.cpp
    source/OscBridge.cpp
)

target_include_directories(StreamLevelerTests PRIVATE source)

target_compile_definitions(StreamLevelerTests PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    STREAM_LEVELER_ENABLE_LICENSING=1
    STREAM_LEVELER_ENABLE_BETA_EXPIRY=${STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE}
    STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE}
    STREAM_LEVELER_PROCESSOR_TEST=1
    JucePlugin_Name="Livestream Leveler"
    _USE_MATH_DEFINES
)

target_link_libraries(StreamLevelerTests PRIVATE
    juce::juce_core
    juce::juce_cryptography
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_dsp
    juce::juce_osc
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

add_test(NAME StreamLevelerTests COMMAND StreamLevelerTests)

# ── Offline render helper ─────────────────────────────────────────────────
# Manual fixture renderer for long-form stress audio. This is intentionally
# not a CTest target; it writes processed WAVs through the full processor path.
juce_add_console_app(StreamLevelerRender
    PRODUCT_NAME "stream-leveler-render"
)

target_sources(StreamLevelerRender PRIVATE
    tests/StreamLevelerRender.cpp
    source/PluginProcessor.cpp
    source/OscBridge.cpp
)

target_include_directories(StreamLevelerRender PRIVATE source)

target_compile_definitions(StreamLevelerRender PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    STREAM_LEVELER_ENABLE_LICENSING=1
    STREAM_LEVELER_ENABLE_BETA_EXPIRY=${STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE}
    STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE}
    STREAM_LEVELER_PROCESSOR_TEST=1
    JucePlugin_Name="Livestream Leveler"
    _USE_MATH_DEFINES
)

target_link_libraries(StreamLevelerRender PRIVATE
    juce::juce_core
    juce::juce_cryptography
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_dsp
    juce::juce_osc
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

# ── Local performance benchmark ──────────────────────────────────────────────
# Not a CTest target: run manually when checking DSP cost, e.g.
#   cmake --build build --target StreamLevelerBench --parallel
#   build/StreamLevelerBench_artefacts/Release/StreamLevelerBench
juce_add_console_app(StreamLevelerBench
    PRODUCT_NAME "stream-leveler-bench"
)

target_sources(StreamLevelerBench PRIVATE
    tests/StreamLevelerBench.cpp
    source/PluginProcessor.cpp
    source/OscBridge.cpp
)

target_include_directories(StreamLevelerBench PRIVATE source)

target_compile_definitions(StreamLevelerBench PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    STREAM_LEVELER_ENABLE_LICENSING=1
    STREAM_LEVELER_ENABLE_BETA_EXPIRY=${STREAM_LEVELER_ENABLE_BETA_EXPIRY_VALUE}
    STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS_VALUE}
    STREAM_LEVELER_PROCESSOR_TEST=1
    JucePlugin_Name="Livestream Leveler"
    _USE_MATH_DEFINES
)

target_link_libraries(StreamLevelerBench PRIVATE
    juce::juce_core
    juce::juce_cryptography
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_dsp
    juce::juce_osc
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

# ── Hosted plugin parity harness ────────────────────────────────────────────
# Loads the compiled VST3 (and AU on macOS) bundles through JUCE's host
# format wrappers, exercises editor open/close + audio processing, and
# verifies sample-accurate VST3 vs. AU parity and cross-format state loading.
juce_add_console_app(StreamLevelerHostParity
    PRODUCT_NAME "stream-leveler-host-parity"
)

target_sources(StreamLevelerHostParity PRIVATE
    tests/StreamLevelerHostParity.cpp
)

if(APPLE)
    set(_sl_host_au_flag JUCE_PLUGINHOST_AU=1)
else()
    set(_sl_host_au_flag JUCE_PLUGINHOST_AU=0)
endif()

target_compile_definitions(StreamLevelerHostParity PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    JUCE_PLUGINHOST_VST3=1
    ${_sl_host_au_flag}
    _USE_MATH_DEFINES
)

target_link_libraries(StreamLevelerHostParity PRIVATE
    juce::juce_core
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_gui_basics
    $<$<PLATFORM_ID:Darwin>:-framework\ CoreAudioKit>
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

set(STREAM_LEVELER_MOSAIC_PRE_WAV "" CACHE FILEPATH
    "Optional Mosaic Church PRE WAV used by the golden audio window tests")
set(STREAM_LEVELER_MOSAIC_BOARD_WAV "" CACHE FILEPATH
    "Optional Mosaic Church board-mix WAV used by the golden audio window tests")
set(STREAM_LEVELER_DRUM_STEM_WAV "" CACHE FILEPATH
    "Optional drum-only stem used by the AGC false-positive regression test")
set(STREAM_LEVELER_CORPORATE_RAW_WAV "" CACHE FILEPATH
    "Optional raw corporate-event WAV used by the AGC stuck-state regression test")
set(STREAM_LEVELER_CORPORATE_NAT_MICS_WAV "" CACHE FILEPATH
    "Optional raw corporate-event WAV with nat mics used by the AGC stuck-state regression test")
set(STREAM_LEVELER_VOLVO_RAW_WAV "" CACHE FILEPATH
    "Optional raw Volvo corporate-event WAV used by the AGC stuck-state regression test")

set(STREAM_LEVELER_TEST_ENV "")
if(STREAM_LEVELER_MOSAIC_PRE_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_MOSAIC_PRE_WAV=${STREAM_LEVELER_MOSAIC_PRE_WAV}")
endif()
if(STREAM_LEVELER_MOSAIC_BOARD_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_MOSAIC_BOARD_WAV=${STREAM_LEVELER_MOSAIC_BOARD_WAV}")
endif()
if(STREAM_LEVELER_DRUM_STEM_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_DRUM_STEM_WAV=${STREAM_LEVELER_DRUM_STEM_WAV}")
endif()
if(STREAM_LEVELER_CORPORATE_RAW_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_CORPORATE_RAW_WAV=${STREAM_LEVELER_CORPORATE_RAW_WAV}")
endif()
if(STREAM_LEVELER_CORPORATE_NAT_MICS_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_CORPORATE_NAT_MICS_WAV=${STREAM_LEVELER_CORPORATE_NAT_MICS_WAV}")
endif()
if(STREAM_LEVELER_VOLVO_RAW_WAV)
    list(APPEND STREAM_LEVELER_TEST_ENV
        "STREAM_LEVELER_VOLVO_RAW_WAV=${STREAM_LEVELER_VOLVO_RAW_WAV}")
endif()
if(STREAM_LEVELER_TEST_ENV)
    set_tests_properties(StreamLevelerTests PROPERTIES
        ENVIRONMENT "${STREAM_LEVELER_TEST_ENV}")
endif()
