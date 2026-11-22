#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>

// Calendar trial for unlicensed installs. The clock does NOT start on
// first open — the operator must click "Start 14-day trial" in the
// overlay. Until then audio passes through unchanged (same live-safe
// path as expiry). After they start, the full chain runs until the
// stamp is 14 days old. Licensed users never consult this.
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

    inline bool hasStarted (const State& s) noexcept
    {
        return s.startMs > 0 && s.lastSeenMs > 0;
    }

    // Format on disk: "startMs|lastSeenMs" (decimal, ASCII).
    // Missing / empty file → not started (first install).
    // Non-empty but malformed → tampered (do not mint a fresh trial).
    inline State parse (const juce::String& text) noexcept
    {
        State s;
        const auto trimmed = text.trim();
        if (trimmed.isEmpty())
            return s;

        const int pipe = trimmed.indexOfChar ('|');
        if (pipe < 1)
        {
            s.tampered = true;
            return s;
        }

        const auto start    = trimmed.substring (0, pipe).getLargeIntValue();
        const auto lastSeen = trimmed.substring (pipe + 1).getLargeIntValue();
        if (start <= 0 || lastSeen <= 0)
        {
            s.tampered = true;
            return s;
        }

        s.startMs    = start;
        s.lastSeenMs = lastSeen;
        return s;
    }

    inline juce::String serialise (const State& s)
    {
        return juce::String (s.startMs) + "|" + juce::String (s.lastSeenMs);
    }

    // Mint a fresh trial beginning at `now`.
    inline State begin (juce::int64 now) noexcept
    {
        State s;
        s.startMs    = now;
        s.lastSeenMs = now;
        s.tampered   = false;
        return s;
    }

    // Refresh lastSeen for an already-started trial. Leaves a not-started
    // State untouched (does NOT auto-mint — that only happens via begin()).
    // Sets tampered when the clock has stepped backwards beyond tolerance.
    inline State touch (const State& prior, juce::int64 now) noexcept
    {
        State s = prior;
        if (! hasStarted (s))
            return s;

        if (now + kClockRollbackToleranceMs < s.lastSeenMs)
        {
            s.tampered = true;
            return s;   // leave lastSeen alone — don't launder a rollback
        }

        // Never move the watermark backwards: a tolerated small rollback
        // must not lower it, or repeated sub-tolerance rollbacks walk it
        // back an hour at a time without ever tripping the tamper check.
        s.lastSeenMs = juce::jmax (s.lastSeenMs, now);
        s.tampered   = false;
        return s;
    }

    // If `prior` is already started, touch it into `out` and return true
    // (caller must not mint). Used by startTrial() so a second instance
    // adopts an existing clock instead of overwriting it.
    inline bool tryAdoptStarted (const State& prior, juce::int64 now, State& out) noexcept
    {
        if (prior.tampered)
        {
            out = prior;
            return true;   // refuse to mint over a corrupt stamp
        }
        if (! hasStarted (prior))
            return false;
        out = touch (prior, now);
        return true;
    }

    inline bool isExpired (const State& s, juce::int64 now) noexcept
    {
        if (s.tampered) return true;
        if (! hasStarted (s)) return false;
        return now >= s.startMs + kDurationMs;
    }

    // True while the trial is running (started, not expired).
    inline bool isActive (const State& s, juce::int64 now) noexcept
    {
        return hasStarted (s) && ! isExpired (s, now);
    }

    inline juce::int64 remainingMs (const State& s, juce::int64 now) noexcept
    {
        if (! isActive (s, now)) return 0;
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
