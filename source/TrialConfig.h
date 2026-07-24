#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>

// Calendar trial for unlicensed installs. First launch stamps a start
// time next to license.key; the full chain runs until that stamp is
// 14 days old, then audio passes through unchanged (same live-safe
// path as beta expiry). Licensed users never consult this.
//
// Wall clock, not a monotonic counter — the trial has to survive
// process restarts and Sunday-service runtimes. A last-seen watermark
// catches large clock rollbacks (set-the-clock-back extension).
namespace mkc::trial
{
    inline constexpr juce::int64 kDurationMs = 14LL * 24 * 60 * 60 * 1000;
    // Tolerate small NTP/RTC corrections; anything larger than an hour
    // of apparent time travel is treated as tampering → trial expires.
    inline constexpr juce::int64 kClockRollbackToleranceMs = 60LL * 60 * 1000;

    struct State
    {
        juce::int64 startMs    { 0 };
        juce::int64 lastSeenMs { 0 };
        bool        tampered   { false };
    };

    // Format on disk: "startMs|lastSeenMs" (decimal, ASCII).
    inline State parse (const juce::String& text) noexcept
    {
        State s;
        const auto trimmed = text.trim();
        const int pipe = trimmed.indexOfChar ('|');
        if (pipe < 1)
            return s;

        const auto start    = trimmed.substring (0, pipe).getLargeIntValue();
        const auto lastSeen = trimmed.substring (pipe + 1).getLargeIntValue();
        if (start <= 0 || lastSeen <= 0)
            return s;

        s.startMs    = start;
        s.lastSeenMs = lastSeen;
        return s;
    }

    inline juce::String serialise (const State& s)
    {
        return juce::String (s.startMs) + "|" + juce::String (s.lastSeenMs);
    }

    // Load existing state or mint a fresh start at `now`. Updates
    // lastSeen (and persists via the returned state's fields — caller
    // writes). Sets tampered when the clock has stepped backwards
    // beyond the tolerance relative to the stored watermark.
    inline State advance (const State& prior, juce::int64 now) noexcept
    {
        State s = prior;

        if (s.startMs <= 0 || s.lastSeenMs <= 0)
        {
            s.startMs    = now;
            s.lastSeenMs = now;
            s.tampered   = false;
            return s;
        }

        if (now + kClockRollbackToleranceMs < s.lastSeenMs)
        {
            s.tampered = true;
            return s;   // leave lastSeen alone — don't launder a rollback
        }

        s.lastSeenMs = now;
        s.tampered   = false;
        return s;
    }

    inline bool isExpired (const State& s, juce::int64 now) noexcept
    {
        if (s.tampered) return true;
        if (s.startMs <= 0) return false;
        return now >= s.startMs + kDurationMs;
    }

    inline juce::int64 remainingMs (const State& s, juce::int64 now) noexcept
    {
        if (isExpired (s, now)) return 0;
        return juce::jmax ((juce::int64) 0, s.startMs + kDurationMs - now);
    }

    // Ceiling of remaining time in whole days (1..14 while active).
    // Used by the header badge: "TRIAL · N DAYS LEFT".
    inline int remainingWholeDays (juce::int64 remaining) noexcept
    {
        if (remaining <= 0) return 0;
        constexpr juce::int64 day = 24LL * 60 * 60 * 1000;
        return (int) ((remaining + day - 1) / day);
    }
}
