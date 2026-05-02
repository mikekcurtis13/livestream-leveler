cmake_minimum_required(VERSION 3.22)

project(StreamLeveler VERSION 0.1.1 LANGUAGES C CXX)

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

juce_add_plugin(StreamLeveler
    COMPANY_NAME            "Michael Curtis"
    COMPANY_WEBSITE         "https://producedbymkc.com"
    BUNDLE_ID               com.michaelcurtis.streamleveler
    PLUGIN_MANUFACTURER_CODE MiCu
    PLUGIN_CODE             Slvl
    FORMATS                 VST3 AU Standalone
    PRODUCT_NAME            "Stream Leveler"
    IS_SYNTH                FALSE
    NEEDS_MIDI_INPUT        FALSE
    NEEDS_MIDI_OUTPUT       FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD TRUE
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Stream Leveler needs microphone access to process live audio input."
)

target_sources(StreamLeveler PRIVATE
    source/PluginProcessor.cpp
    source/PluginEditor.cpp
    source/BetaOverlay.cpp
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
