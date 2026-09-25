#pragma once

#include "PluginProcessor.h"

namespace mkc
{
    // START HERE matches the parameter defaults. Broadcast Dialnorm -24
    // is the same setup with the target at −17.
    inline int factoryPresetCount() noexcept { return 2; }

    inline juce::String factoryPresetName (int index)
    {
        switch (index)
        {
            case 0: return "START HERE";
            case 1: return "Broadcast Dialnorm -24";
            default: return {};
        }
    }

    inline void applyFactoryPreset (LivestreamLevelerProcessor& proc, int index)
    {
        struct KV { const char* id; float value; };
        KV values[16];
        int n = 0;
        auto add = [&] (const char* id, float value)
        {
            if (n < 16) values[n++] = { id, value };
        };

        const float target = (index == 1) ? -17.0f : -14.0f;
        if (index != 0 && index != 1)
            return;

        add ("inTrim", 0.0f); add ("target", target); add ("floor", -40.0f);
        add ("voiceBias", 7.0f); add ("truePeak", 0.0f);
        add ("speed", 5.0f); add ("agcRange", 10.0f); add ("pull", 8.0f);
        add ("variComp", 5.0f); add ("variSat", 3.0f);
        add ("variMode", 0.0f); add ("contentMode", 0.0f);

        for (int i = 0; i < n; ++i)
        {
            auto* p = proc.findParameter (values[i].id);
            if (p == nullptr)
                continue;
            const auto range = p->getNormalisableRange();
            const float legal = range.snapToLegalValue (
                juce::jlimit (range.start, range.end, values[i].value));
            p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, range.convertTo0to1 (legal)));
        }
    }
}
