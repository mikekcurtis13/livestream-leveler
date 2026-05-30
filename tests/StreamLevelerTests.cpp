#include "LicenseGate.h"
#include "dsp/KWeighting.h"
#include "dsp/LoudnessMeter.h"
#include "dsp/TruePeakLimiter.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace
{
    int gFailures = 0;

    void check (bool condition, const char* expr, const char* file, int line)
    {
        if (condition)
            return;

        ++gFailures;
        std::cerr << file << ":" << line << ": CHECK failed: " << expr << '\n';
    }

    #define CHECK(expr) check ((expr), #expr, __FILE__, __LINE__)

    constexpr double kSampleRate = 48000.0;
    constexpr double kPi = 3.14159265358979323846;

    void testLegacyLicenseRoundTrip()
    {
        const auto key = mkc::license::makeKey ("Michael Curtis");
        CHECK (key.startsWith ("SLVL-MICHAELCURTIS-"));

        const auto slug = mkc::license::validate (key);
        CHECK (slug.has_value());
        CHECK (*slug == "MICHAELCURTIS");

        CHECK (! mkc::license::validate ("SLVL-MICHAELCURTIS-000000000000").has_value());
        CHECK (! mkc::license::validate ("not-a-real-key").has_value());
    }

    void testKWeightingProducesFiniteOutput()
    {
        mkc::dsp::KWeighting kw;
        kw.prepare (kSampleRate, 2);

        double phase = 0.0;
        double sumSq = 0.0;
        constexpr double freq = 1000.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        for (int n = 0; n < 48000; ++n)
        {
            const float x = (float) (0.1 * std::sin (phase));
            phase += phaseInc;

            const float l = kw.processSample (0, x);
            const float r = kw.processSample (1, -x);

            CHECK (std::isfinite (l));
            CHECK (std::isfinite (r));
            sumSq += (double) l * (double) l + (double) r * (double) r;
        }

        CHECK (sumSq > 0.0);
    }

    void testLoudnessMeterSanity()
    {
        mkc::dsp::LoudnessMeter silenceMeter;
        silenceMeter.prepare (kSampleRate, 2, 0.4);

        juce::AudioBuffer<float> buffer (2, 512);
        buffer.clear();
        const float* silencePtrs[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };

        for (int i = 0; i < 100; ++i)
            silenceMeter.process (silencePtrs, buffer.getNumSamples());

        CHECK (silenceMeter.getMomentaryLufs() < -100.0f);

        mkc::dsp::LoudnessMeter sineMeter;
        sineMeter.prepare (kSampleRate, 2, 0.4);

        double phase = 0.0;
        constexpr double freq = 1000.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        for (int block = 0; block < 100; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = (float) (0.1 * std::sin (phase));
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }

            const float* sinePtrs[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
            sineMeter.process (sinePtrs, buffer.getNumSamples());
        }

        const float lufs = sineMeter.getMomentaryLufs();
        CHECK (std::isfinite (lufs));
        CHECK (lufs > -35.0f);
        CHECK (lufs < -10.0f);
    }

    void testTruePeakLimiterCeiling()
    {
        mkc::dsp::TruePeakLimiter limiter;
        constexpr int blockSize = 512;
        limiter.prepare (kSampleRate, 2, blockSize);

        mkc::dsp::TruePeakLimiter::Params params;
        params.ceilingDb = -3.0f;
        params.releaseMs = 20.0f;
        params.lookaheadMs = 1.0f;
        limiter.setParams (params);

        juce::AudioBuffer<float> buffer (2, blockSize);
        double phase = 0.0;
        constexpr double freq = 997.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        float maxPeak = 0.0f;
        float maxGr = 0.0f;

        for (int block = 0; block < 64; ++block)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                const float x = (float) (2.0 * std::sin (phase));
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }

            maxGr = std::max (maxGr, limiter.process (buffer));

            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    maxPeak = std::max (maxPeak, std::abs (buffer.getSample (ch, n)));
        }

        const double ceilingLin = std::pow (10.0, params.ceilingDb / 20.0);
        CHECK (maxGr > 6.0f);
        CHECK (maxPeak <= (float) (ceilingLin * 1.02));
    }

}

int main()
{
    testLegacyLicenseRoundTrip();
    testKWeightingProducesFiniteOutput();
    testLoudnessMeterSanity();
    testTruePeakLimiterCeiling();

    if (gFailures != 0)
    {
        std::cerr << gFailures << " test failure(s)\n";
        return 1;
    }

    std::cout << "All StreamLeveler smoke tests passed.\n";
    return 0;
}
