#pragma once

#include <juce_core/juce_core.h>

#include <cmath>

namespace mkc {

// Discrete true-peak brickwalls. Streaming default is −1 dBTP; −6 is
// the conservative broadcast end. Half-dB steps so a host / OSC / menu
// pick is always a legal ceiling, never a free knob.
struct TruePeakCeilings
{
    static constexpr float hottestDb = -1.0f;
    static constexpr float coldestDb = -6.0f;
    static constexpr float stepDb    =  0.5f;
    static constexpr int count = 11;   // −1.0 … −6.0 inclusive
    static constexpr int defaultIndex = 0;   // −1 dBTP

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

    static juce::StringArray labels()
    {
        juce::StringArray names;
        for (int i = 0; i < count; ++i)
            names.add (juce::String (db[i], 1) + " dBTP");
        return names;
    }
};

} // namespace mkc
