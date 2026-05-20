#pragma once

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// Master EQ — 3-band console-style tone shaping. Low · parametric mid · high.
// Inserted after the AGC, before Vari Comp, so it shapes what the comp/sat/
// limiter react to (classic EQ-into-dynamics order) while staying clear of
// the loudness detector.
//
// Each band has ±6 dB of gain and a continuous, log-swept frequency. The low
// and high bands are shelves by default but can flip to peaking bells; the
// mid is always a bell with a switchable wide/narrow Q. (INDEQ-style mode
// selectors.)
//
// RBJ cookbook biquads (Direct Form I), per-channel state, zero latency — so
// the dry/wet bypass alignment upstream needs no extra compensation. At 0 dB
// every band's coefficients reduce to unity, so a flat EQ is a true
// passthrough and there's no click when a band returns from flat.
class EqMaster
{
public:
    // Bell Q for the low/high bands in peak mode, and the mid's two settings.
    static constexpr float kPeakQ      = 0.7f;
    static constexpr float kMidQWide   = 0.7f;
    static constexpr float kMidQNarrow = 2.0f;

    struct Params
    {
        float lowGainDb  = 0.0f;   // ±6
        float midGainDb  = 0.0f;
        float highGainDb = 0.0f;
        float lowFreqHz  = 80.0f;
        float midFreqHz  = 400.0f;
        float highFreqHz = 8000.0f;
        bool  lowPeak    = false;  // false = low shelf, true = peaking bell
        bool  highPeak   = false;  // false = high shelf, true = peaking bell
        bool  midNarrow  = false;  // false = wide Q, true = narrow Q
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sampleRate;
        nch = numChannels;
        // ~20 ms one-pole glide for coefficient changes — well below the
        // threshold of audible zipper, fast enough to feel immediate when
        // dialing a knob live.
        smoothCoef = (float) (1.0 - std::exp (-1.0 / (sampleRate * 0.020)));
        coeffsDirty = true;
        snapCoeffs  = true;     // jump to the initial curve, don't glide from flat
        reset();
    }

    void reset()
    {
        for (auto& band : bands)
            for (int ch = 0; ch < 2; ++ch)
                band.x1[ch] = band.x2[ch] = band.y1[ch] = band.y2[ch] = 0.0f;
    }

    void setParams (const Params& p)
    {
        auto changedF = [] (float a, float b) { return std::abs (a - b) > 1.0e-4f; };

        const bool changed =
               changedF (p.lowGainDb,  params.lowGainDb)
            || changedF (p.midGainDb,  params.midGainDb)
            || changedF (p.highGainDb, params.highGainDb)
            || changedF (p.lowFreqHz,  params.lowFreqHz)
            || changedF (p.midFreqHz,  params.midFreqHz)
            || changedF (p.highFreqHz, params.highFreqHz)
            || p.lowPeak   != params.lowPeak
            || p.highPeak  != params.highPeak
            || p.midNarrow != params.midNarrow;

        if (changed)
        {
            params = p;
            coeffsDirty = true;
        }
    }

    void process (float* const* io, int numSamples) noexcept
    {
        if (numSamples == 0 || nch < 1) return;

        if (coeffsDirty)
        {
            updateCoefficients (snapCoeffs);
            coeffsDirty = false;
            snapCoeffs  = false;
        }

        // Only run the coefficient glide while a band is actually moving; once
        // every band has settled this whole branch is skipped and it's just
        // the plain biquad — no steady-state overhead.
        bool settling = bands[kLow].settling || bands[kMid].settling || bands[kHigh].settling;

        for (int n = 0; n < numSamples; ++n)
        {
            if (settling)
            {
                settling = false;
                for (auto& band : bands)
                    settling |= band.smoothStep (smoothCoef);
            }

            for (int ch = 0; ch < nch; ++ch)
            {
                float s = io[ch][n];
                for (auto& band : bands)
                    s = band.processSample (s, ch);
                io[ch][n] = s;
            }
        }
    }

private:
    struct Biquad
    {
        // Live coefficients (used per sample) and their smoothing targets.
        float b0 {1.0f}, b1 {0.0f}, b2 {0.0f}, a1 {0.0f}, a2 {0.0f};
        float tb0 {1.0f}, tb1 {0.0f}, tb2 {0.0f}, ta1 {0.0f}, ta2 {0.0f};
        bool  settling {false};
        float x1[2] {0.0f, 0.0f}, x2[2] {0.0f, 0.0f};
        float y1[2] {0.0f, 0.0f}, y2[2] {0.0f, 0.0f};

        // Point the band at a new coefficient set. snap = jump immediately
        // (load / prepare); otherwise glide there via smoothStep so a live
        // tweak doesn't zipper.
        void setTarget (float nb0, float nb1, float nb2, float na1, float na2,
                        bool snap) noexcept
        {
            tb0 = nb0; tb1 = nb1; tb2 = nb2; ta1 = na1; ta2 = na2;
            if (snap)
            {
                b0 = nb0; b1 = nb1; b2 = nb2; a1 = na1; a2 = na2;
                settling = false;
            }
            else
            {
                settling = true;
            }
        }

        // One-pole step of every coefficient toward its target. Returns
        // whether the band is still moving. Snaps + clears once within
        // epsilon so steady state costs nothing.
        bool smoothStep (float c) noexcept
        {
            if (! settling) return false;
            b0 += c * (tb0 - b0); b1 += c * (tb1 - b1); b2 += c * (tb2 - b2);
            a1 += c * (ta1 - a1); a2 += c * (ta2 - a2);
            const float err = std::abs (tb0 - b0) + std::abs (tb1 - b1) + std::abs (tb2 - b2)
                            + std::abs (ta1 - a1) + std::abs (ta2 - a2);
            if (err < 1.0e-7f)
            {
                b0 = tb0; b1 = tb1; b2 = tb2; a1 = ta1; a2 = ta2;
                settling = false;
                return false;
            }
            return true;
        }

        float processSample (float x, int ch) noexcept
        {
            float y = b0 * x + b1 * x1[ch] + b2 * x2[ch] - a1 * y1[ch] - a2 * y2[ch];
            // Flush subnormals so the recursive path doesn't grind on silence.
            if (std::abs (y) < 1.0e-15f) y = 0.0f;
            x2[ch] = x1[ch]; x1[ch] = x;
            y2[ch] = y1[ch]; y1[ch] = y;
            return y;
        }
    };

    enum { kLow = 0, kMid, kHigh, kNumBands };

    // Keep the corner clear of Nyquist so the bilinear warp stays well-behaved.
    float clampFreq (float f) const noexcept
    {
        return std::clamp (f, 10.0f, (float) (sr * 0.45));
    }

    void updateCoefficients (bool snap) noexcept
    {
        const float lowF  = clampFreq (params.lowFreqHz);
        const float midF  = clampFreq (params.midFreqHz);
        const float highF = clampFreq (params.highFreqHz);

        if (params.lowPeak) setPeak     (bands[kLow], lowF, params.lowGainDb, kPeakQ, snap);
        else                setLowShelf (bands[kLow], lowF, params.lowGainDb, snap);

        setPeak (bands[kMid], midF, params.midGainDb,
                 params.midNarrow ? kMidQNarrow : kMidQWide, snap);

        if (params.highPeak) setPeak      (bands[kHigh], highF, params.highGainDb, kPeakQ, snap);
        else                 setHighShelf (bands[kHigh], highF, params.highGainDb, snap);
    }

    static void normalize (Biquad& f, double b0, double b1, double b2,
                                      double a0, double a1, double a2, bool snap) noexcept
    {
        const double inv = 1.0 / a0;
        f.setTarget ((float) (b0 * inv), (float) (b1 * inv), (float) (b2 * inv),
                     (float) (a1 * inv), (float) (a2 * inv), snap);
    }

    void setPeak (Biquad& f, float freq, float gainDb, float q, bool snap) const noexcept
    {
        const double A     = std::pow (10.0, gainDb / 40.0);
        const double w0    = 2.0 * M_PI * freq / sr;
        const double cosw  = std::cos (w0);
        const double alpha = std::sin (w0) / (2.0 * q);

        normalize (f,
                   1.0 + alpha * A,      // b0
                   -2.0 * cosw,          // b1
                   1.0 - alpha * A,      // b2
                   1.0 + alpha / A,      // a0
                   -2.0 * cosw,          // a1
                   1.0 - alpha / A,      // a2
                   snap);
    }

    // RBJ shelves with slope S = 1 (no response overshoot — gentle, musical).
    void setLowShelf (Biquad& f, float freq, float gainDb, bool snap) const noexcept
    {
        const double A    = std::pow (10.0, gainDb / 40.0);
        const double w0   = 2.0 * M_PI * freq / sr;
        const double cosw = std::cos (w0);
        const double alpha = std::sin (w0) * 0.5 * std::sqrt (2.0);   // S = 1
        const double twoSqrtAalpha = 2.0 * std::sqrt (A) * alpha;

        normalize (f,
            A * ((A + 1.0) - (A - 1.0) * cosw + twoSqrtAalpha),        // b0
            2.0 * A * ((A - 1.0) - (A + 1.0) * cosw),                  // b1
            A * ((A + 1.0) - (A - 1.0) * cosw - twoSqrtAalpha),        // b2
            (A + 1.0) + (A - 1.0) * cosw + twoSqrtAalpha,              // a0
            -2.0 * ((A - 1.0) + (A + 1.0) * cosw),                     // a1
            (A + 1.0) + (A - 1.0) * cosw - twoSqrtAalpha,              // a2
            snap);
    }

    void setHighShelf (Biquad& f, float freq, float gainDb, bool snap) const noexcept
    {
        const double A    = std::pow (10.0, gainDb / 40.0);
        const double w0   = 2.0 * M_PI * freq / sr;
        const double cosw = std::cos (w0);
        const double alpha = std::sin (w0) * 0.5 * std::sqrt (2.0);   // S = 1
        const double twoSqrtAalpha = 2.0 * std::sqrt (A) * alpha;

        normalize (f,
            A * ((A + 1.0) + (A - 1.0) * cosw + twoSqrtAalpha),        // b0
            -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw),                 // b1
            A * ((A + 1.0) + (A - 1.0) * cosw - twoSqrtAalpha),        // b2
            (A + 1.0) - (A - 1.0) * cosw + twoSqrtAalpha,              // a0
            2.0 * ((A - 1.0) - (A + 1.0) * cosw),                      // a1
            (A + 1.0) - (A - 1.0) * cosw - twoSqrtAalpha,              // a2
            snap);
    }

    Params params;
    Biquad bands[kNumBands];
    double sr  {48000.0};
    int    nch {2};
    float  smoothCoef  {0.0f};
    bool   coeffsDirty {true};
    bool   snapCoeffs  {true};
};
} // namespace mkc::dsp
