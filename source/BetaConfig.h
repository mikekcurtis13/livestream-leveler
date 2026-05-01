#pragma once

#include <juce_core/juce_core.h>

namespace mkc::beta
{
    // Bump this date for each beta drop. After it passes, the plugin enters
    // expired-passthrough mode: chain stops processing, editor shows an
    // overlay, audio passes through unchanged so a live stream feed never
    // goes silent on the tester.
    inline juce::int64 expirationMillis() noexcept
    {
        // juce::Time month is 0-indexed (June = 5).
        return juce::Time (2026, 5, 30, 23, 59, 59, 0, /*useLocalTime*/ false)
                   .toMilliseconds();
    }

    inline bool isExpired() noexcept
    {
        return juce::Time::currentTimeMillis() >= expirationMillis();
    }

    inline juce::String expirationDisplayDate()
    {
        return juce::Time (expirationMillis()).formatted ("%B %d, %Y");
    }
}
