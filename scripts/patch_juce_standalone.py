#!/usr/bin/env python3
"""Patch JUCE's fetched juce_StandaloneFilterWindow.h for Mono-aware Audio Settings.

Called automatically by CMakeLists.txt at configure time against
build/_deps/juce-src/modules/juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h.

This script touches ONLY the Standalone app's Options -> Audio/MIDI Settings
dialog hook (routing it to mkc::launchStandaloneAudioSettings in
source/StandaloneAudioSettings.cpp, and keeping JUCE's stock useStereoPairs=true
flag). It does not modify any DSP, networking, audio-processing, or AU/VST3
plugin code.

Idempotent across repeated CMake reconfigures.
"""

from pathlib import Path
import sys


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path/to/juce_StandaloneFilterWindow.h>")

    path = Path(sys.argv[1])
    text = path.read_text(encoding="utf-8")

    # Undo any earlier unpair-all patch so JUCE's stock selector keeps stereo pairs.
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


if __name__ == "__main__":
    main()
