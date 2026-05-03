#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "BetaConfig.h"
#include "LicenseGate.h"
#include "dsp/AgcLoop.h"
#include "dsp/GlueCompressor.h"
#include "dsp/LoudnessMeter.h"
#include "dsp/PopSaturator.h"
#include "dsp/TruePeakLimiter.h"

class StreamLevelerProcessor final : public juce::AudioProcessor
{
public:
    StreamLevelerProcessor();
    ~StreamLevelerProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock         (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override            { return JucePlugin_Name; }
    bool acceptsMidi()  const override                     { return false; }
    bool producesMidi() const override                     { return false; }
    bool isMidiEffect() const override                     { return false; }
    double getTailLengthSeconds() const override           { return 0.0; }

    int getNumPrograms() override                          { return 1; }
    int getCurrentProgram() override                       { return 0; }
    void setCurrentProgram (int) override                  {}
    const juce::String getProgramName (int) override       { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;

    float getMomentaryLufs() const noexcept { return momentaryMeter.getMomentaryLufs(); }   // 400 ms (M)
    float getShortTermLufs() const noexcept { return shortTermMeter.getMomentaryLufs(); }   // 3 s (S)
    float getLevelerGrDb()   const noexcept { return levelerGrDb.load (std::memory_order_relaxed); }
    float getDialogBiasDb()  const noexcept { return dialogBiasDb.load (std::memory_order_relaxed); }
    float getGlueGrDb()      const noexcept { return glueGrDb.load   (std::memory_order_relaxed); }
    float getLimiterGrDb()   const noexcept { return limiterGrDb.load (std::memory_order_relaxed); }
    float getOutputPeakDb()  const noexcept { return outputPeakDb.load(std::memory_order_relaxed); }
    bool  isGateActive()     const noexcept { return gateActive.load (std::memory_order_relaxed); }

    bool  isBetaExpired()    const noexcept { return betaExpired.load (std::memory_order_relaxed); }
    void  refreshBetaExpiration() noexcept  { betaExpired.store (mkc::beta::isExpired(), std::memory_order_relaxed); }

    bool         isLicensed()    const noexcept { return licensed.load (std::memory_order_relaxed); }
    juce::String getTesterName() const;
    bool         tryActivate (const juce::String& enteredKey);  // returns true on accept; persists to disk
    bool         shouldPassthrough() const noexcept { return isBetaExpired() || ! isLicensed(); }

    static juce::File getLicenseFile();

private:
    void processInternal (juce::AudioBuffer<float>&, bool isBypassed);
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    mkc::dsp::AgcLoop         leveler;
    mkc::dsp::GlueCompressor  glue;
    mkc::dsp::PopSaturator    pop;
    mkc::dsp::TruePeakLimiter limiter;
    mkc::dsp::LoudnessMeter   momentaryMeter;   // 400 ms — for the bouncing M readout
    mkc::dsp::LoudnessMeter   shortTermMeter;   // 3 s   — for the smoother S readout (and the LUFS bar fill)

    std::atomic<float> levelerGrDb  {0.0f};
    std::atomic<float> dialogBiasDb {0.0f};
    std::atomic<float> glueGrDb     {0.0f};
    std::atomic<float> limiterGrDb  {0.0f};
    std::atomic<float> outputPeakDb {-100.0f};
    std::atomic<bool>  gateActive   {false};
    std::atomic<bool>  betaExpired  {false};
    std::atomic<bool>  licensed     {false};

    // Read on the audio thread when audio passthrough is needed (rare); read
    // on the message thread by the editor for the header welcome line.
    // Mutated only on the message thread inside tryActivate(). The string is
    // never freed/reassigned during processBlock, so a snapshot read at the
    // top of the editor's timerCallback is safe.
    juce::String       testerName;

    // Slow-decay peak hold for the True Peak readout (audio thread only).
    float heldPeakDb {-100.0f};

    // Delayed-dry passthrough so that during bypass the output is bit-perfect
    // input (matched to the chain's latency), and the DSP detectors keep
    // running in the background. Smoothed bypass ramp prevents pops on toggle.
    juce::AudioBuffer<float> dryDelayBuf;
    int   dryDelayPos    {0};
    int   dryDelayLength {0};
    juce::AudioBuffer<float> dryScratch;
    float bypassRamp {0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StreamLevelerProcessor)
};
