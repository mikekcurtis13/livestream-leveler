#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <utility>

namespace mkc
{
    // Factory + user preset bank. Persistence lives in this class — the
    // editor owns the UI bar and the popup menu, but every disk read/write
    // and every parameter apply goes through here.
    //
    // Storage:
    //  - Factory presets are baked in at construction (buildFactory()).
    //  - User presets live as XML files at
    //      ~/Library/Audio/Presets/Michael Curtis/Livestream Leveler/<Name>.preset
    //
    // Wire format is a simple <PARAM id="..." value="..."/> list rather
    // than apvts.copyState() so that:
    //  - Adding a new param later doesn't break old preset files (missing
    //    params just keep their current value).
    //  - The bypass param can be excluded from preset load/save without
    //    fighting AudioProcessorValueTreeState::replaceState (which would
    //    blow it away).
    class PresetManager
    {
    public:
        explicit PresetManager (juce::AudioProcessorValueTreeState& apvts);

        struct Entry  // factory + user share this shape; factory has empty file
        {
            juce::String                                       name;
            juce::Array<std::pair<juce::String, float>>        values;
            juce::File                                         file; // empty for factory
        };

        // ── Disk layout ─────────────────────────────────────────────────
        static juce::File   getUserDir();                     // creates if missing
        static juce::String sanitizeName (const juce::String& raw);

        // ── State queries ──────────────────────────────────────────────
        const juce::Array<Entry>& getFactory() const noexcept { return factory; }
        const juce::Array<Entry>& getUser()    const noexcept { return user; }

        juce::String getCurrentName() const;
        bool         isCurrentFactory() const;
        bool         isCurrentUser()    const;

        // ── Mutations ──────────────────────────────────────────────────
        void rescanUser();
        bool loadFactory (int idx);
        bool loadUser    (int idx);
        bool saveAs            (const juce::String& name,    juce::String& err);
        bool renameCurrentUser (const juce::String& newName, juce::String& err);
        bool deleteCurrentUser (juce::String& err);

    private:
        void buildFactory();
        void applyValues (const juce::Array<std::pair<juce::String, float>>& values,
                          const juce::String& presetName);
        bool readPreset  (const juce::File& f,
                          juce::Array<std::pair<juce::String, float>>& out);
        bool writePreset (const juce::File& f) const;

        // Params kept out of preset load/save. Bypass is an operational
        // state (host-level safety toggle), not a tonal choice — saving
        // / loading it would bypass the chain unexpectedly.
        static bool isExcluded (const juce::String& paramId) noexcept
        {
            return paramId == "bypass";
        }

        juce::AudioProcessorValueTreeState& apvts;
        juce::Array<Entry> factory;
        juce::Array<Entry> user;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PresetManager)
    };
}
