cmake_minimum_required(VERSION 3.22)

project(StreamLeveler VERSION 0.7.5 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "" FORCE)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
endif()

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.4
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(JUCE)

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
)

target_sources(StreamLeveler PRIVATE
    source/PluginProcessor.cpp
    source/PluginEditor.cpp
    source/BetaOverlay.cpp
    source/PresetManager.cpp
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
    JUCE_DISPLAY_SPLASH_SCREEN=0
    _USE_MATH_DEFINES   # MSVC needs this for M_PI in <cmath>
)

target_link_libraries(StreamLeveler PRIVATE
    StreamLevelerAssets
    juce::juce_audio_utils
    juce::juce_cryptography
    juce::juce_dsp
    juce::juce_audio_plugin_client
PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags
)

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
