#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
    constexpr auto pInTrim   = "inTrim";
    constexpr auto pTarget   = "target";
    constexpr auto pSpeed    = "speed";
    constexpr auto pGate     = "gate";
    constexpr auto pSqueeze  = "squeeze";
    constexpr auto pClip     = "clip";
    constexpr auto pCeiling  = "ceiling";
    constexpr auto pOutTrim  = "outTrim";
    constexpr auto pBypass   = "bypass";
}

StreamLevellerProcessor::StreamLevellerProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "params", createLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout
StreamLevellerProcessor::createLayout()
{
    using FParam = juce::AudioParameterFloat;
    using BParam = juce::AudioParameterBool;

    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pInTrim, 1 }, "Input Trim",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pTarget, 1 }, "Target LUFS",
        juce::NormalisableRange<float>(-24.0f, -8.0f, 0.1f), -16.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pSpeed, 1 }, "Speed",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 5.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pGate, 1 }, "Gate",
        juce::NormalisableRange<float>(-70.0f, 0.0f, 0.5f), -55.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pSqueeze, 1 }, "Squeeze",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.5f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pClip, 1 }, "Clip",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.3f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pCeiling, 1 }, "True Peak",
        juce::NormalisableRange<float>(-6.0f, 0.0f, 0.05f), -1.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pOutTrim, 1 }, "Output Trim",
        juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pBypass, 1 }, "Bypass", false));

    return layout;
}

void StreamLevellerProcessor::prepareToPlay (double sampleRate, int blockSize)
{
    leveller.prepare (sampleRate, 2);
    clipper .prepare (sampleRate, 2);
    curve   .prepare (2);
    limiter .prepare (sampleRate, 2, blockSize);
    meter   .prepare (sampleRate, 2);
    setLatencySamples (limiter.getLatencySamples());
}

bool StreamLevellerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet()  == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void StreamLevellerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (numSamples == 0 || buffer.getNumChannels() < 2)
        return;

    if (apvts.getRawParameterValue (pBypass)->load() > 0.5f)
        return;

    const float inTrim    = apvts.getRawParameterValue (pInTrim )->load();
    const float target    = apvts.getRawParameterValue (pTarget )->load();
    const float speed     = apvts.getRawParameterValue (pSpeed  )->load();
    const float gateLufs  = apvts.getRawParameterValue (pGate   )->load();
    const float squeeze   = apvts.getRawParameterValue (pSqueeze)->load();
    const float clipDrive = apvts.getRawParameterValue (pClip   )->load();
    const float ceiling   = apvts.getRawParameterValue (pCeiling)->load();
    const float outTrim   = apvts.getRawParameterValue (pOutTrim)->load();

    constexpr float ln10over20 = 0.11512925465f;

    // Input trim — a static gain to land the program in target's neighbourhood
    // before the AGC takes over fine-tuning.
    if (std::abs (inTrim) > 1.0e-6f)
        buffer.applyGain (std::exp (ln10over20 * inTrim));

    // Speed 0..10 → exponential map of slow-loop attack/release.
    //   0  : program-brick    (5 s attack / 12 s release)
    //   10 : responsive       (200 ms attack / 1 s release)
    const float spd   = juce::jlimit (0.0f, 1.0f, speed * 0.1f);
    const float attMs = std::pow (10.0f, juce::jmap (spd, std::log10 (5000.0f),  std::log10 (200.0f)));
    const float relMs = std::pow (10.0f, juce::jmap (spd, std::log10 (12000.0f), std::log10 (1000.0f)));

    mkc::dsp::AgcLoop::Params lp;
    lp.targetLufs = target;
    lp.attackMs   = attMs;
    lp.releaseMs  = relMs;
    lp.maxBoostDb = 12.0f;
    lp.maxCutDb   = 24.0f;
    lp.gateLufs   = gateLufs;
    leveller.setParams (lp);

    clipper.setDrive (clipDrive);
    curve  .setDepth (squeeze);

    mkc::dsp::TruePeakLimiter::Params tpl;
    tpl.ceilingDb   = ceiling;
    tpl.releaseMs   = 60.0f;
    tpl.lookaheadMs = 1.0f;
    limiter.setParams (tpl);

    float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };

    // Slow loop: K-weighted AGC drives long-term loudness toward target.
    const float lvlGr = leveller.process (io, numSamples);
    levellerGrDb.store (lvlGr, std::memory_order_relaxed);

    // Soft-clip safety net: catches AGC overshoots before Curve sees them.
    clipper.process (io, numSamples);

    // Fast loop: per-sample nonlinear shaper, smooth and edge-free.
    const float crvGr = curve.process (io, numSamples);
    curveGrDb.store (crvGr, std::memory_order_relaxed);

    // Output trim before the brickwall so the user can pull headroom.
    if (std::abs (outTrim) > 1.0e-6f)
        buffer.applyGain (std::exp (ln10over20 * outTrim));

    // True-peak brickwall.
    const float limGr = limiter.process (buffer);
    limiterGrDb.store (limGr, std::memory_order_relaxed);

    const float* metIn[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
    meter.process (metIn, numSamples);
}

void StreamLevellerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = std::unique_ptr<juce::XmlElement> (state.createXml()))
        copyXmlToBinary (*xml, destData);
}

void StreamLevellerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = std::unique_ptr<juce::XmlElement> (getXmlFromBinary (data, sizeInBytes)))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessorEditor* StreamLevellerProcessor::createEditor()
{
    return new StreamLevellerEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new StreamLevellerProcessor();
}
