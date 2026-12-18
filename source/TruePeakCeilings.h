#pragma once

#include <juce_core/juce_core.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace mkc {

// Discrete ceiling values, half-dB steps so a host / OSC / menu pick is
// always a legal ceiling, never a free knob. Streaming default is −1 dB;
// −6 is the conservative broadcast end. Applied as a sample-peak ceiling in
// Zero Latency mode and as a true-peak brickwall in True Peak mode; the
// unit suffix shown to the operator follows the active mode.
struct TruePeakCeilings
{
    static constexpr float hottestDb = -1.0f;
    static constexpr float coldestDb = -6.0f;
    static constexpr float stepDb    =  0.5f;
    static constexpr int count = 11;   // −1.0 … −6.0 inclusive
    static constexpr int defaultIndex = 0;   // −1 dB

    static constexpr float db[count] {
        -1.0f, -1.5f, -2.0f, -2.5f, -3.0f, -3.5f,
        -4.0f, -4.5f, -5.0f, -5.5f, -6.0f
    };

    static int indexFromDb (float value) noexcept
    {
        int best = defaultIndex;
        float bestDelta = 1.0e9f;
        for (int i = 0; i < count; ++i)
        {
            const float delta = std::abs (value - db[i]);
            if (delta < bestDelta)
            {
                bestDelta = delta;
                best = i;
            }
        }
        return best;
    }

    static float dbFromIndex (int index) noexcept
    {
        return db[juce::jlimit (0, count - 1, index)];
    }

    // Unitless labels for the host-visible choice parameter: the editor shows
    // the active mode's unit (dBFS vs dBTP), and host automation lists stay
    // truthful in both modes.
    static juce::StringArray labels()
    {
        juce::StringArray names;
        for (int i = 0; i < count; ++i)
            names.add (juce::String (db[i], 1) + " dB");
        return names;
    }

    static juce::String formattedDb (float value, bool truePeakMode)
    {
        return juce::String (value, 1) + (truePeakMode ? " dBTP" : " dBFS");
    }

    // Accepts current ("-6.0 dB"), legacy ("-6.0 dBTP"), Zero Latency
    // ("-6.0 dBFS"), unicode-minus, and bare numeric ("-6.0") strings so host
    // automation/text entry from pre-dual-mode sessions never collapses to
    // index 0 (-1.0 dB).
    static int indexFromText (const juce::String& text)
    {
        auto trimmed = text.trim().replace (juce::String::fromUTF8 ("\xe2\x88\x92"), "-");
        const auto lower = trimmed.toLowerCase();
        for (const char* suffix : { "dbtp", "dbfs", "db" })
        {
            if (lower.endsWith (suffix))
            {
                trimmed = trimmed.dropLastCharacters ((int) std::strlen (suffix)).trim();
                break;
            }
        }
        if (trimmed.isEmpty())
            return defaultIndex;

        char* endPtr = nullptr;
        const auto* utf8 = trimmed.toRawUTF8();
        const float parsed = std::strtof (utf8, &endPtr);
        if (endPtr == utf8 || *endPtr != '\0' || ! std::isfinite (parsed))
            return defaultIndex;

        return indexFromDb (parsed);
    }
};

} // namespace mkc
