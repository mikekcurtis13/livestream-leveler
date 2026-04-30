#pragma once

#include "KWeighting.h"

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// Single broadband AGC loop:
//   K-weighted detector  →  smoothed mean-square  →  dB-domain ballistics  →  gain.
//
// A built-in noise gate freezes the gain integrator when the K-weighted
// loudness falls below `gateLufs` (with a small hysteresis). This stops the
// AGC from "sucking up" room ambience between cues.
class AgcLoop
{
public:
    struct Params
    {
        float targetLufs = -16.0f;
        float attackMs   = 800.0f;
        float releaseMs  = 3000.0f;
        float maxBoostDb = 12.0f;
        float maxCutDb   = 24.0f;
        float gateLufs   = -45.0f;   // freeze below this loudness
        float gateHoldMs = 250.0f;   // once gated, stay gated at least this long
        float depth      = 1.0f;     // 0..1: how much of the loudness error to correct
        float voiceBias  = 5.0f;     // 0..10 LU: max offset applied to AGC target on detected voice
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sampleRate;
        nch = numChannels;
        kw.prepare (sampleRate, numChannels);

        // Slow detector for the AGC's loudness measurement. ~600 ms means the
        // reading averages over musical phrases instead of tracking every bar,
        // so chorus-vs-verse density swings don't make the AGC chase the
        // arrangement — it tracks the section-level arc instead.
        msCoef     = (float) std::exp (-1.0 / (sampleRate * 0.600));   // ~600 ms
        // Fast detector for the gate decision so we freeze between phrases
        // before the AGC has time to push gain back up.
        gateMsCoef = (float) std::exp (-1.0 / (sampleRate * 0.004));   // ~4 ms
        // Peak detector for crest-factor measurement. Instant attack catches
        // every consonant; ~500 ms exponential release lets the peak hold
        // across a phrase so the crest reading reflects the program, not the
        // last sample.
        peakRelCoef = (float) std::exp (-1.0 / (sampleRate * 0.500));  // ~500 ms
        // Voice Bias smoothing — fast attack so VBIAS reaches its working
        // value within the first phrase, moderate release so a syllable gap
        // or short breath doesn't drop the bias and force a re-ramp on the
        // next phrase. Release stays short of 1.5 s so when the band comes
        // back in, the pastor's bias clears in well under a bar.
        biasAttCoef = (float) std::exp (-1.0 / (sampleRate * 1.5));    // ~1.5 s rising — brief mod spikes can't push bias far
        biasRelCoef = (float) std::exp (-1.0 / (sampleRate * 1.2));    // ~1.2 s falling

        // Voice-detection band: 200 Hz – 4 kHz speech band, one-pole HP and LP
        // chained. Crest factor is computed inside this band so kick drums and
        // bass synths don't disguise music as voice, and high-frequency
        // sibilance doesn't dominate either. K-weighting is preserved upstream
        // for the LUFS-spec detector — these filters are crest-path only.
        constexpr float fcHp = 200.0f;
        constexpr float fcLp = 4000.0f;
        hpCoef = (float) std::exp (-2.0 * M_PI * fcHp / sampleRate);
        lpCoef = (float) std::exp (-2.0 * M_PI * fcLp / sampleRate);
        // Modulation-depth detector for the speech band. Voice has strong
        // 2–8 Hz syllabic modulation; sustained music has very little.
        // envFast (~20 ms) tracks the syllabic envelope. modSlow (~250 ms)
        // averages over a few syllables to give a DC reference. The AC
        // component (envFast − modSlow) is the modulation; we square it,
        // average over ~250 ms, take sqrt, and normalize by the DC reference
        // to get a proper modulation index — voice ~0.3–0.5, music ~0.05–0.12.
        envFastCoef = (float) std::exp (-1.0 / (sampleRate * 0.020));   // ~20 ms env
        modSlowCoef = (float) std::exp (-1.0 / (sampleRate * 0.250));   // ~250 ms DC ref
        modVarCoef  = (float) std::exp (-1.0 / (sampleRate * 0.250));   // ~250 ms variance
        modAvgCoef  = (float) std::exp (-1.0 / (sampleRate * 0.300));   // ~300 ms output smoothing

        // Broadband music gate filters: LP at 150 Hz, HP at 5 kHz, with
        // mean-square smoothing matched to the speech-band ms (~250 ms) so the
        // ratio is stable.
        constexpr float fcSub = 80.0f;   // below male vocal fundamental band — voice's chest resonance counts as speech-band, not "music sub"
        constexpr float fcHi  = 5000.0f;
        subLpCoef  = (float) std::exp (-2.0 * M_PI * fcSub / sampleRate);
        hiHpCoef   = (float) std::exp (-2.0 * M_PI * fcHi  / sampleRate);
        bandMsCoef = (float) std::exp (-1.0 / (sampleRate * 0.250));
        // Slow smoother on subFrac so brief bass hits don't trip the
        // spectral-collapse freeze; a real lowpass effect lasts seconds.
        subFracSlowCoef = (float) std::exp (-1.0 / (sampleRate * 1.5));

        reset();
        updateBallistics();
        updateHold();
    }

    void reset()
    {
        kw.reset();
        envMs        = 1.0e-12f;
        gateEnvMs    = 1.0e-12f;
        peakKLin     = 1.0e-6f;
        gainDb       = 0.0f;
        gated        = false;
        gatedSamples = 0;
        for (auto& v : hpY)     v = 0.0f;
        for (auto& v : hpX)     v = 0.0f;
        for (auto& v : lpY)     v = 0.0f;
        bpMs         = 1.0e-12f;
        bpPeakLin    = 1.0e-6f;
        envFast      = 0.0f;
        modSlowEnv   = 0.0f;
        modVarAvg    = 0.0f;
        modAvg       = 0.0f;
        for (auto& v : subY)    v = 0.0f;
        for (auto& v : hiY)     v = 0.0f;
        for (auto& v : hiX)     v = 0.0f;
        subMs        = 1.0e-12f;
        hiMs         = 1.0e-12f;
        subFracSlow  = 0.0f;
        spectrallyCollapsed = false;
        MbpMs        = 1.0e-12f;
        SbpMs        = 1.0e-12f;
    }

    void setParams (const Params& p)
    {
        params = p;
        updateBallistics();
        updateHold();
    }

    const Params& getParams() const noexcept { return params; }

    // Magnitude of the active Voice Bias target offset, in dB (positive).
    float getLastBiasDb() const noexcept { return lastBiasDb; }

    // True while the gate is freezing the AGC integrator.
    bool isGated() const noexcept { return gated; }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        constexpr float ln10over20 = 0.11512925465f;
        constexpr float gateHystDb = 3.0f;
        float lastGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            float msInst    = 0.0f;
            float peakInst  = 0.0f;
            float bpMsInst  = 0.0f;
            float bpPeakInst= 0.0f;
            float bpMonoAbs = 0.0f;
            float subMsInst = 0.0f;
            float hiMsInst  = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float xRaw = io[ch][n];
                const float k = kw.processSample (ch, xRaw);
                msInst += k * k;
                const float kAbs = std::abs (k);
                if (kAbs > peakInst) peakInst = kAbs;

                // Speech-band bandpass on the K-weighted signal: one-pole HP
                // at 200 Hz then one-pole LP at 4 kHz. Used only for the
                // voice-detection path.
                const float hp = hpCoef * (hpY[ch] + k - hpX[ch]);
                hpY[ch] = hp;
                hpX[ch] = k;
                lpY[ch] = (1.0f - lpCoef) * hp + lpCoef * lpY[ch];
                const float bp = lpY[ch];

                bpMsInst += bp * bp;
                const float bpAbs = std::abs (bp);
                if (bpAbs > bpPeakInst) bpPeakInst = bpAbs;
                bpMonoAbs += bpAbs;

                // Out-of-band measurement on the RAW input (not K-weighted),
                // so the comparison to speech-band power isn't biased by the
                // K-weight curve. LP at 150 Hz and HP at 5 kHz, summed across
                // channels; their ms-smoothed sum is compared to bpMs to form
                // the music gate.
                subY[ch] = (1.0f - subLpCoef) * xRaw + subLpCoef * subY[ch];
                subMsInst += subY[ch] * subY[ch];
                const float hi = hiHpCoef * (hiY[ch] + xRaw - hiX[ch]);
                hiY[ch] = hi;
                hiX[ch] = xRaw;
                hiMsInst += hi * hi;
            }
            envMs     = msCoef     * envMs     + (1.0f - msCoef)     * msInst;
            gateEnvMs = gateMsCoef * gateEnvMs + (1.0f - gateMsCoef) * msInst;
            bpMs      = msCoef     * bpMs      + (1.0f - msCoef)     * bpMsInst;
            subMs     = bandMsCoef * subMs     + (1.0f - bandMsCoef) * subMsInst;
            hiMs      = bandMsCoef * hiMs      + (1.0f - bandMsCoef) * hiMsInst;

            // M/S in the speech band, derived from the per-channel bp outputs
            // we already computed (linear filter → M=(L+R)/2, S=(L-R)/2 are
            // valid post-filter). Mono input → S=0 → centerDom=1.0, gate
            // becomes a no-op which is the right behavior for mono plugin
            // instances.
            const float Lbp = lpY[0];
            const float Rbp = (nch >= 2) ? lpY[1] : Lbp;
            const float Mbp = 0.5f * (Lbp + Rbp);
            const float Sbp = 0.5f * (Lbp - Rbp);
            MbpMs = bandMsCoef * MbpMs + (1.0f - bandMsCoef) * (Mbp * Mbp);
            SbpMs = bandMsCoef * SbpMs + (1.0f - bandMsCoef) * (Sbp * Sbp);

            // Spectral-collapse detection: when the spectrum collapses to LF
            // (lowpass effect / outro pad / kick-only breakdown), LUFS
            // underreads perceptual loudness by 4–8 dB and the AGC would
            // otherwise apply a large boost — then slam down when the full
            // band returns. We freeze the AGC integrator the same way the
            // silence gate does so the section plays at whatever gain we had
            // entering it. The instantaneous subFrac swings on every kick
            // hit, so we threshold off a 1.5 s smoothed version — a real
            // lowpass effect sustains, a kick does not. Threshold sits well
            // above any tested non-effect music (Storm Tamer p95 ≈ 0.68);
            // a true lowpass-to-pad section reads 0.85+.
            constexpr float collapseEnter = 0.75f;
            constexpr float collapseExit  = 0.55f;
            const float subFracInst = subMs / std::max (subMs + bpMs + hiMs, 1.0e-12f);
            subFracSlow = subFracSlowCoef * subFracSlow + (1.0f - subFracSlowCoef) * subFracInst;
            if (spectrallyCollapsed) { if (subFracSlow < collapseExit)  spectrallyCollapsed = false; }
            else                     { if (subFracSlow > collapseEnter) spectrallyCollapsed = true;  }

            // K-weighted peak: instant attack, exponential release.
            if (peakInst > peakKLin) peakKLin = peakInst;
            else                     peakKLin = peakRelCoef * peakKLin;
            // Speech-band peak (parallel detector for the crest reading).
            if (bpPeakInst > bpPeakLin) bpPeakLin = bpPeakInst;
            else                        bpPeakLin = peakRelCoef * bpPeakLin;

            // Speech-band envelope follower → syllabic-modulation tracking.
            // envFast chases the syllabic rate (~20 ms TC clean to ~8 Hz).
            // modSlowEnv smooths over ~250 ms — averages out a few syllables
            // for a DC reference. ac is the AC component of the envelope at
            // 2–8 Hz syllabic rates. We square, average over ~250 ms, sqrt,
            // and normalize by the DC reference: a proper RMS modulation
            // index. Voice scores ~0.3–0.5; sustained music ~0.05–0.12.
            envFast    = envFastCoef * envFast    + (1.0f - envFastCoef) * bpMonoAbs;
            modSlowEnv = modSlowCoef * modSlowEnv + (1.0f - modSlowCoef) * envFast;
            const float ac = envFast - modSlowEnv;
            modVarAvg = modVarCoef * modVarAvg + (1.0f - modVarCoef) * (ac * ac);
            const float modRms   = std::sqrt (std::max (modVarAvg, 0.0f));
            const float modIndex = modRms / std::max (modSlowEnv, 1.0e-9f);
            modAvg = modAvgCoef * modAvg + (1.0f - modAvgCoef) * modIndex;

            const float lufs     = -0.691f + 10.0f * std::log10 (std::max (envMs,     1.0e-12f));
            const float gateLufs = -0.691f + 10.0f * std::log10 (std::max (gateEnvMs, 1.0e-12f));

            // Gate decision uses the FAST detector so we freeze within a few ms
            // of a phrase ending — before the slow AGC ballistics pull gain up.
            // Once gated, hold for at least gateHoldMs so a stray mouth click or
            // breath spike can't bounce the gate open mid-pause and let the AGC
            // creep up before the next phrase lands.
            if (gated)
            {
                if (gatedSamples < holdSamples) ++gatedSamples;
                else if (gateLufs > params.gateLufs + gateHystDb) gated = false;
            }
            else
            {
                if (gateLufs < params.gateLufs) { gated = true; gatedSamples = 0; }
            }

            if (! gated && ! spectrallyCollapsed)
            {
                // Voice Bias: lower the effective target when the program is
                // voice-dominant so a soloed pastor doesn't punch perceptually
                // above the band at the same LUFS reading. Two features:
                //   1. Speech-band crest factor (peak vs RMS, 200–4000 Hz):
                //      voice runs ~7–14 dB; sparse music can also reach ~9 dB,
                //      so crest alone is weak.
                //   2. Modulation depth at syllabic rates (~2–8 Hz): voice
                //      sits 0.30–0.50; music + sustained accompaniment caps
                //      at ~0.18. Mod is the strong discriminator.
                //
                // Combiner: crest acts as a soft gate (clamp(cN * 3, 0, 1)),
                // mod drives the strength once the gate is open. This matches
                // the rationale "lean on mod as the gate" — once the gate is
                // open (crest qualifies as voice-like), score = modNorm
                // directly, which lets a typical voice file saturate the
                // score. Music with high crest but low mod still scores 0.
                //
                // The Voice Bias knob is a literal LU offset (0..10): knob 5
                // means "voice should sit 5 LU under target". Score = 1.0 on
                // sustained dialog so the bias actually reaches the knob
                // value rather than hanging halfway.
                //
                // Saturation thresholds calibrated to median voice features
                // measured against a real reference: voice crest p25 ≈ 8 dB,
                // mod p10 ≈ 0.37. The mod floor 0.18 sits exactly at the
                // music ceiling — sustained accompaniment scores 0.
                // Vocal-in-music is the false-positive we care about. Real
                // measurement on a vocal-forward worship mix: speech-band crest
                // median 10 dB (voice-class — crest cannot discriminate), mod
                // median 0.27, p75 0.34. So mod is the only lever, and the
                // floor must sit above music p75. Dry voice mod p25 ≈ 0.40,
                // median ≈ 0.50, so we still saturate on real dialog.
                constexpr float crestLowDb   = 6.0f;    // voice-permissive: voice p25 ≈ 8 dB
                constexpr float crestHighDb  = 7.5f;    // gate opens around music+voice overlap
                constexpr float modLow       = 0.35f;   // above music p95 on tested mixes (TMM 0.33, JHTW 0.29)
                constexpr float modHigh      = 0.45f;   // saturate just below voice p25 (0.44) so quieter dialog moments still hit 1.0
                float biasTargetDb = 0.0f;
                if (params.voiceBias > 0.0f)
                {
                    const float peakDb    = 20.0f * std::log10 (std::max (bpPeakLin, 1.0e-6f));
                    const float rmsDb     = 10.0f * std::log10 (std::max (bpMs,     1.0e-12f));
                    const float crestDb   = peakDb - rmsDb;
                    const float crestNorm = std::clamp ((crestDb - crestLowDb)
                                                          / (crestHighDb - crestLowDb), 0.0f, 1.0f);
                    const float modNorm   = std::clamp ((modAvg - modLow)
                                                          / (modHigh - modLow), 0.0f, 1.0f);
                    const float gate       = std::clamp (crestNorm * 3.0f, 0.0f, 1.0f);

                    // Broadband music gate: fraction of in-band energy that
                    // sits in the speech band vs. sub-bass + cymbal regions.
                    // Voice typically runs 0.85+; vocal-forward music caps
                    // around 0.70–0.75 even on chorus peaks where mod alone
                    // mistakenly clears. Multiplicative gate so a powerful
                    // vocal in music can't drive bias high regardless of mod.
                    // speechFrac thresholds loosened (was 0.70/0.85): with
                    // centerWeight providing additional discrimination on
                    // stereo material, musicGate can be a softer floor that
                    // doesn't choke real voice with room ambience.
                    constexpr float speechFracLow  = 0.55f;
                    constexpr float speechFracHigh = 0.75f;
                    const float speechFrac = bpMs / std::max (bpMs + subMs + hiMs, 1.0e-12f);
                    const float musicGate  = std::clamp ((speechFrac - speechFracLow)
                                                          / (speechFracHigh - speechFracLow), 0.0f, 1.0f);

                    // Soft side-energy penalty (stereo only; mono → 1.0).
                    // Music typically reads centerDom 0.75–0.88 in the speech
                    // band; voice 0.95+. Soft thresholds + 0.5 floor so a
                    // center-panned BGV layer or stereo voice with ambience
                    // is not weaponized — at most 0.5x reduction.
                    constexpr float centerDomLow  = 0.85f;
                    constexpr float centerDomHigh = 0.95f;
                    const float centerDom = MbpMs / std::max (MbpMs + SbpMs, 1.0e-12f);
                    const float centerGate = std::clamp ((centerDom - centerDomLow)
                                                          / (centerDomHigh - centerDomLow), 0.0f, 1.0f);
                    const float centerWeight = 0.5f + 0.5f * centerGate;

                    const float voiceScore = modNorm * gate * musicGate * centerWeight;
                    biasTargetDb = params.voiceBias * voiceScore;
                }

                // VBIAS = 0 short-circuits to a hard zero offset — no smoothing
                // tail, no detector influence on the AGC target. Pull the knob
                // to 0 and the perceptual layer is fully out of the chain.
                if (params.voiceBias <= 0.0f) lastBiasDb = 0.0f;
                else
                {
                    const float biasC = (biasTargetDb > lastBiasDb) ? biasAttCoef : biasRelCoef;
                    lastBiasDb        = biasC * lastBiasDb + (1.0f - biasC) * biasTargetDb;
                }
                const float effTarget = params.targetLufs - lastBiasDb;

                // Depth scales how much of the loudness error we correct.
                // depth=1.0 → full leveling (output snaps to target).
                // depth=0.7 → 70% correction (preserves some original arc).
                // depth=0.0 → AGC does nothing.
                const float gainTarget  = (effTarget - lufs) * params.depth;
                const float gainClamped = std::clamp (gainTarget, -params.maxCutDb, params.maxBoostDb);
                const bool  reducing    = gainClamped < gainDb;
                const float c           = reducing ? attCoef : relCoef;
                gainDb = c * gainDb + (1.0f - c) * gainClamped;
            }

            const float gainLin = std::exp (ln10over20 * gainDb);
            for (int ch = 0; ch < nch; ++ch)
                io[ch][n] *= gainLin;

            lastGrDb = -gainDb;
        }
        return lastGrDb;
    }

private:
    void updateBallistics()
    {
        attCoef = (float) std::exp (-1.0 / (sr * params.attackMs  * 0.001));
        relCoef = (float) std::exp (-1.0 / (sr * params.releaseMs * 0.001));
    }

    void updateHold()
    {
        holdSamples = (int) std::max (0.0, sr * params.gateHoldMs * 0.001);
    }

    double sr {48000.0};
    int    nch {2};

    Params params;
    KWeighting kw;

    float msCoef     {0};
    float envMs      {1.0e-12f};
    float gateMsCoef {0};
    float gateEnvMs  {1.0e-12f};
    float peakRelCoef{0};
    float peakKLin   {1.0e-6f};
    float biasAttCoef{0};
    float biasRelCoef{0};

    // Voice detector: speech-band bandpass + modulation tracking.
    float hpCoef       {0};
    float lpCoef       {0};
    float hpY[2]       {0, 0};
    float hpX[2]       {0, 0};
    float lpY[2]       {0, 0};
    float bpMs         {1.0e-12f};
    float bpPeakLin    {1.0e-6f};
    float envFastCoef  {0};
    float envFast      {0};
    float modSlowCoef  {0};
    float modVarCoef   {0};
    float modAvgCoef   {0};
    float modSlowEnv   {0};
    float modVarAvg    {0};
    float modAvg       {0};

    // Broadband music gate: measure energy below 200 Hz (kick/bass) and above
    // 5 kHz (cymbals/air) on the raw input. Voice is concentrated in the
    // speech band (~85%+); music almost always has substantial out-of-band
    // content. Used as a multiplicative gate on voiceScore so a powerful
    // vocal-in-music chorus — where mod alone looks voice-like — is still
    // suppressed by the bass+cymbals around it.
    float subLpCoef    {0};
    float hiHpCoef     {0};
    float subY[2]      {0, 0};
    float hiY[2]       {0, 0};
    float hiX[2]       {0, 0};
    float bandMsCoef   {0};
    float subMs        {1.0e-12f};
    float hiMs         {1.0e-12f};
    float subFracSlowCoef {0};
    float subFracSlow  {0};
    bool  spectrallyCollapsed {false};

    // M/S center-dominance for the speech band. Voice is mono and centered
    // (centerDom ~1.0); keys, pads, cymbals carry side energy. Used as a
    // soft penalty (centerWeight = 0.5 + 0.5*gate), not a hard gate, so
    // center-panned BGVs and stereo room ambience aren't fully zeroed and
    // a mono plugin instance (S=0 → centerDom=1.0) is unaffected.
    float MbpMs        {1.0e-12f};
    float SbpMs        {1.0e-12f};

    float attCoef    {0};
    float relCoef    {0};
    float gainDb     {0};
    float lastBiasDb {0};

    bool gated        {false};
    int  holdSamples  {0};
    int  gatedSamples {0};
};
} // namespace mkc::dsp
