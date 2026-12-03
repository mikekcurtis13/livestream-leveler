#pragma once

#include "DspSafety.h"
#include "KWeighting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkc::dsp
{
// Rectangular-window LUFS meter per BS.1770-4. Window length is configurable
// at prepare() time — pass 0.4 for a "momentary" (M) meter, 3.0 for a
// "short-term" (S) meter. Uses its own K-weighting filter so the meter is
// independent of the AGC loop.
class LoudnessMeter
{
public:
    void prepare (double sampleRate, int numChannels, double windowSeconds = 3.0)
    {
        const double sr = sanitizeSampleRate (sampleRate);
        const double safeWindowSeconds = std::isfinite (windowSeconds)
            ? std::clamp (windowSeconds, 0.001, 30.0)
            : 3.0;

        nch = std::clamp (numChannels, 0, 64);
        kw.prepare (sr, nch);

        const int windowSamples = std::max (1, (int) std::round (sr * safeWindowSeconds));
        buffer.assign ((size_t) windowSamples, 0.0f);
        writeIdx    = 0;
        sumSq       = 0.0;
        samplesSeen = 0;
        currentLufs.store (-100.0f, std::memory_order_relaxed);
    }

    void process (const float* const* in, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (in, nch) || buffer.empty())
            return;

        const int windowSamples = (int) buffer.size();
        for (int n = 0; n < numSamples; ++n)
        {
            float msSample = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, in[ch][n]);
                msSample += k * k;
            }

            sumSq -= buffer[(size_t) writeIdx];
            buffer[(size_t) writeIdx] = msSample;
            sumSq += msSample;
            if (samplesSeen < windowSamples) ++samplesSeen;
            if (++writeIdx >= windowSamples)
            {
                writeIdx = 0;
                sumSq = 0.0;
                for (int k = 0; k < windowSamples; ++k)
                    sumSq += (double) buffer[(size_t) k];
            }
        }

        // Divide by what has actually been written, not the full window, so the
        // reading is correct from the first sample instead of biased quiet until
        // the ring fills (~3 s for the short-term meter after every prepare).
        const double mean = sumSq / (double) std::max (1, std::min (samplesSeen, windowSamples));
        const double lufs = -0.691 + 10.0 * std::log10 (std::max (mean, 1.0e-12));
        currentLufs.store ((float) lufs, std::memory_order_relaxed);
    }

    // Pre-weighted entry point: takes the per-sample K-weighted mean-square
    // (sum over channels of k²) already computed upstream, so several meters
    // measuring the SAME signal share one filter pass instead of each
    // running its own identical K-weighting. Equivalent to process() to the
    // bit — same ring accumulation, just no internal filter.
    void processPreWeighted (const float* msSamples, int numSamples) noexcept
    {
        if (numSamples <= 0 || msSamples == nullptr || buffer.empty())
            return;

        const int windowSamples = (int) buffer.size();
        for (int n = 0; n < numSamples; ++n)
        {
            const float raw = msSamples[n];
            const float msSample = (std::isfinite (raw) && raw >= 0.0f) ? raw : 0.0f;
            sumSq -= buffer[(size_t) writeIdx];
            buffer[(size_t) writeIdx] = msSample;
            sumSq += msSample;
            if (samplesSeen < windowSamples) ++samplesSeen;
            if (++writeIdx >= windowSamples)
            {
                writeIdx = 0;
                sumSq = 0.0;
                for (int k = 0; k < windowSamples; ++k)
                    sumSq += (double) buffer[(size_t) k];
            }
        }

        const double mean = sumSq / (double) std::max (1, std::min (samplesSeen, windowSamples));
        const double lufs = -0.691 + 10.0 * std::log10 (std::max (mean, 1.0e-12));
        currentLufs.store ((float) lufs, std::memory_order_relaxed);
    }

    float getMomentaryLufs() const noexcept
    {
        return currentLufs.load (std::memory_order_relaxed);
    }

private:
    int    nch {2};
    KWeighting kw;
    std::vector<float> buffer;
    int    writeIdx    {0};
    int    samplesSeen {0};   // ramps to windowSamples so a half-filled ring isn't divided by the full window
    double sumSq       {0.0};
    std::atomic<float> currentLufs {-100.0f};
};

// Gated integrated-loudness meter per BS.1770-4. K-weighted 400 ms
// blocks at 75 % overlap (100 ms hop) land in a fixed 0.1 LU histogram
// spanning −70..0 LUFS; the two-stage gate (absolute −70 LUFS, relative
// −10 LU) is recomputed from the histogram on every hop. Histogram
// instead of a block list so memory stays fixed for unbounded stream
// durations — a 6-hour service costs the same 11 KB as a 30-second
// soundcheck. Reset is requested from the UI thread via an atomic flag
// and serviced on the audio thread, so the histogram is never cleared
// mid-write.
class IntegratedLoudnessMeter
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        const double newRate = sanitizeSampleRate (sampleRate);

        // Preserve the accumulated integration across a re-prepare (device
        // restart, buffer-size change): the 0.1 LU histogram is sample-rate
        // independent, and the contract is "integrated loudness since
        // instantiation or the last reset" — only requestReset() clears it.
        // prepareToPlay() must not silently zero a 2-hour service reading just
        // because the interface restarted. Rescale the elapsed-sample count by
        // the rate ratio so wall-clock elapsed stays correct across a genuine
        // rate change; rebuild only the rate-dependent window/hop (the in-flight
        // <=400 ms block is dropped, which is negligible). On first prepare the
        // preserved values are already the cleared defaults.
        if (sampleRateHz > 0.0)
            samplesSinceReset = (std::int64_t) std::llround (
                (double) samplesSinceReset * (newRate / sampleRateHz));

        sampleRateHz = newRate;
        nch = std::clamp (numChannels, 0, 64);
        kw.prepare (sampleRateHz, nch);

        const int windowSamples = std::max (1, (int) std::round (sampleRateHz * 0.4));
        window.assign ((size_t) windowSamples, 0.0f);
        writeIdx    = 0;
        sumSq       = 0.0;
        samplesSeen = 0;
        hopSamples  = std::max (1, (int) std::round (sampleRateHz * 0.1));
        hopCounter  = 0;
        // binCount / binPower / integratedLufs preserved — cleared only on reset.
        elapsedSeconds.store ((int) (samplesSinceReset / (std::int64_t) sampleRateHz),
                              std::memory_order_relaxed);
    }

    void process (const float* const* in, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (in, nch) || window.empty())
            return;

        if (resetRequested.exchange (false, std::memory_order_relaxed))
            serviceReset();

        const int windowSamples = (int) window.size();
        for (int n = 0; n < numSamples; ++n)
        {
            float msSample = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, in[ch][n]);
                msSample += k * k;
            }

            sumSq -= window[(size_t) writeIdx];
            window[(size_t) writeIdx] = msSample;
            sumSq += msSample;
            if (samplesSeen < windowSamples) ++samplesSeen;
            if (++writeIdx >= windowSamples)
            {
                writeIdx = 0;
                sumSq = 0.0;
                for (int k = 0; k < windowSamples; ++k)
                    sumSq += (double) window[(size_t) k];
            }

            if (++hopCounter >= hopSamples)
            {
                hopCounter = 0;
                if (samplesSeen >= windowSamples)   // first block needs a full window
                    pushBlock (sumSq / (double) windowSamples);
            }
        }

        samplesSinceReset += (std::int64_t) numSamples;
        elapsedSeconds.store ((int) (samplesSinceReset / (std::int64_t) sampleRateHz),
                              std::memory_order_relaxed);
    }

    // Pre-weighted entry point — see LoudnessMeter::processPreWeighted. Takes
    // the per-sample K-weighted mean-square (sum of k² over channels) so this
    // meter shares one filter pass with the others measuring the same signal.
    // The reset service, window, hop, and histogram logic are unchanged.
    void processPreWeighted (const float* msSamples, int numSamples) noexcept
    {
        if (numSamples <= 0 || msSamples == nullptr || window.empty())
            return;

        if (resetRequested.exchange (false, std::memory_order_relaxed))
            serviceReset();

        const int windowSamples = (int) window.size();
        for (int n = 0; n < numSamples; ++n)
        {
            const float raw = msSamples[n];
            const float msSample = (std::isfinite (raw) && raw >= 0.0f) ? raw : 0.0f;
            sumSq -= window[(size_t) writeIdx];
            window[(size_t) writeIdx] = msSample;
            sumSq += msSample;
            if (samplesSeen < windowSamples) ++samplesSeen;
            if (++writeIdx >= windowSamples)
            {
                writeIdx = 0;
                sumSq = 0.0;
                for (int k = 0; k < windowSamples; ++k)
                    sumSq += (double) window[(size_t) k];
            }

            if (++hopCounter >= hopSamples)
            {
                hopCounter = 0;
                if (samplesSeen >= windowSamples)
                    pushBlock (sumSq / (double) windowSamples);
            }
        }

        samplesSinceReset += (std::int64_t) numSamples;
        elapsedSeconds.store ((int) (samplesSinceReset / (std::int64_t) sampleRateHz),
                              std::memory_order_relaxed);
    }

    float getIntegratedLufs() const noexcept
    {
        return integratedLufs.load (std::memory_order_relaxed);
    }

    int getElapsedSeconds() const noexcept
    {
        return elapsedSeconds.load (std::memory_order_relaxed);
    }

    // Safe from any thread; the audio thread services it at the top of
    // the next process() call.
    void requestReset() noexcept
    {
        resetRequested.store (true, std::memory_order_relaxed);
    }

private:
    static constexpr int kNumBins = 701;   // −70.0 .. 0.0 LUFS in 0.1 LU steps

    void serviceReset() noexcept
    {
        clearHistogram();
        integratedLufs.store (-100.0f, std::memory_order_relaxed);
        elapsedSeconds.store (0, std::memory_order_relaxed);
        samplesSinceReset = 0;
        hopCounter        = 0;
        samplesSeen       = 0;
        writeIdx          = 0;
        sumSq             = 0.0;
        std::fill (window.begin(), window.end(), 0.0f);
        kw.reset();   // process() path; processPreWeighted uses the caller's filter
    }

    void clearHistogram() noexcept
    {
        binCount.fill (0.0);
        binPower.fill (0.0);
    }

    void pushBlock (double meanSq) noexcept
    {
        if (! std::isfinite (meanSq) || meanSq <= 0.0)
            return;
        const double lufs = -0.691 + 10.0 * std::log10 (std::max (meanSq, 1.0e-12));
        if (! std::isfinite (lufs) || lufs <= -70.0) return;   // absolute gate
        const int bin = std::clamp ((int) ((lufs + 70.0) * 10.0), 0, kNumBins - 1);
        binCount[(size_t) bin] += 1.0;
        binPower[(size_t) bin] += meanSq;
        recomputeIntegrated();
    }

    void recomputeIntegrated() noexcept
    {
        // Pass 1 — mean power of every absolute-gated block sets the
        // relative threshold 10 LU below the ungated loudness.
        double cnt = 0.0, pwr = 0.0;
        for (int i = 0; i < kNumBins; ++i) { cnt += binCount[(size_t) i]; pwr += binPower[(size_t) i]; }
        if (cnt < 1.0) return;
        const double absMeanLufs = -0.691 + 10.0 * std::log10 (std::max (pwr / cnt, 1.0e-12));
        const double relThresh   = absMeanLufs - 10.0;

        // Pass 2 — mean power of the blocks at/above that threshold.
        // Binning quantizes the gate to 0.1 LU, well inside the ±0.5 LU
        // tolerance EBU R128 compliance tests allow.
        const int firstBin = std::clamp ((int) std::ceil ((relThresh + 70.0) * 10.0), 0, kNumBins - 1);
        double gcnt = 0.0, gpwr = 0.0;
        for (int i = firstBin; i < kNumBins; ++i) { gcnt += binCount[(size_t) i]; gpwr += binPower[(size_t) i]; }
        if (gcnt < 1.0) return;
        integratedLufs.store ((float) (-0.691 + 10.0 * std::log10 (std::max (gpwr / gcnt, 1.0e-12))),
                              std::memory_order_relaxed);
    }

    int    nch {2};
    double sampleRateHz {48000.0};
    KWeighting kw;
    std::vector<float> window;
    int    writeIdx    {0};
    double sumSq       {0.0};
    int    samplesSeen {0};
    int    hopSamples  {4800};
    int    hopCounter  {0};
    std::int64_t samplesSinceReset {0};
    std::array<double, kNumBins> binCount {};
    std::array<double, kNumBins> binPower {};
    std::atomic<float> integratedLufs {-100.0f};
    std::atomic<int>   elapsedSeconds {0};
    std::atomic<bool>  resetRequested {false};
};
} // namespace mkc::dsp
