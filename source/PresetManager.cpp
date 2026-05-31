#include "PresetManager.h"

#include <cmath>

namespace mkc
{
    PresetManager::PresetManager (juce::AudioProcessorValueTreeState& a)
        : apvts (a)
    {
        buildFactory();
        rescanUser();
    }

    juce::File PresetManager::getUserDir()
    {
        // macOS-only at the moment (the plugin targets macOS first). Cross-
        // platform: userApplicationDataDirectory + appropriate subpath.
        auto dir = juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                       .getChildFile ("Library")
                       .getChildFile ("Audio")
                       .getChildFile ("Presets")
                       .getChildFile ("Michael Curtis")
                       .getChildFile ("Livestream Leveler");
        if (! dir.isDirectory())
            dir.createDirectory();
        return dir;
    }

    juce::String PresetManager::sanitizeName (const juce::String& raw)
    {
        // Allow letters, numbers, space, dash, underscore, parens, period.
        // Anything else is dropped. Trim outer whitespace afterward so a
        // name like "  Foo  " saves as "Foo" not "Foo.preset" with awkward
        // padding inside the filename.
        juce::String out;
        for (auto c : raw)
        {
            const bool ok = (c >= 'A' && c <= 'Z')
                         || (c >= 'a' && c <= 'z')
                         || (c >= '0' && c <= '9')
                         || c == ' ' || c == '-' || c == '_'
                         || c == '(' || c == ')' || c == '.';
            if (ok)
                out += c;
        }
        return out.trim();
    }

    juce::String PresetManager::getCurrentName() const
    {
        return apvts.state.getProperty ("currentPreset", juce::String()).toString();
    }

    bool PresetManager::isCurrentFactory() const
    {
        const auto cur = getCurrentName();
        for (auto& f : factory)
            if (f.name.equalsIgnoreCase (cur)) return true;
        return false;
    }

    bool PresetManager::isCurrentUser() const
    {
        const auto cur = getCurrentName();
        for (auto& u : user)
            if (u.name.equalsIgnoreCase (cur)) return true;
        return false;
    }

    void PresetManager::rescanUser()
    {
        user.clearQuick();
        auto files = getUserDir().findChildFiles (juce::File::findFiles, false, "*.preset");
        files.sort();
        for (auto& f : files)
        {
            Entry e;
            e.name = f.getFileNameWithoutExtension();
            e.file = f;
            // Don't pre-read the values; we lazy-read on load so a corrupt
            // file shows up as "load failed" rather than blocking the scan.
            user.add (e);
        }
    }

    bool PresetManager::loadFactory (int idx)
    {
        if (idx < 0 || idx >= factory.size())
            return false;
        applyValues (factory[idx].values, factory[idx].name);
        return true;
    }

    bool PresetManager::loadUser (int idx)
    {
        if (idx < 0 || idx >= user.size())
            return false;
        juce::Array<std::pair<juce::String, float>> values;
        if (! readPreset (user[idx].file, values))
            return false;
        applyValues (values, user[idx].name);
        return true;
    }

    bool PresetManager::saveAs (const juce::String& rawName, juce::String& err)
    {
        const auto name = sanitizeName (rawName);
        if (name.isEmpty())
        {
            err = "Name can't be empty.";
            return false;
        }
        // Block names that collide with a factory preset — they'd be
        // unreachable from the menu (the factory name shadows the user
        // name with the same text) and the user couldn't delete them
        // through the UI.
        for (auto& f : factory)
            if (f.name.equalsIgnoreCase (name))
            {
                err = "\"" + name + "\" is the name of a factory preset.";
                return false;
            }

        auto file = getUserDir().getChildFile (name + ".preset");
        // Record the new name on the state tree first so writePreset's
        // companion property (if we ever add one) sees it. Doesn't affect
        // file contents — writePreset iterates params only.
        apvts.state.setProperty ("currentPreset", name, nullptr);

        if (! writePreset (file))
        {
            err = "Failed to write \"" + file.getFullPathName() + "\".";
            return false;
        }
        rescanUser();
        return true;
    }

    bool PresetManager::renameCurrentUser (const juce::String& newRawName, juce::String& err)
    {
        const auto cur = getCurrentName();
        int idx = -1;
        for (int i = 0; i < user.size(); ++i)
            if (user[i].name.equalsIgnoreCase (cur))
            {
                idx = i;
                break;
            }
        if (idx < 0)
        {
            err = "Only user presets can be renamed.";
            return false;
        }

        const auto newName = sanitizeName (newRawName);
        if (newName.isEmpty())
        {
            err = "Name can't be empty.";
            return false;
        }
        if (newName.equalsIgnoreCase (cur))
            return true;  // no-op

        for (auto& f : factory)
            if (f.name.equalsIgnoreCase (newName))
            {
                err = "\"" + newName + "\" is the name of a factory preset.";
                return false;
            }

        auto dst = getUserDir().getChildFile (newName + ".preset");
        if (dst.existsAsFile())
        {
            err = "A preset named \"" + newName + "\" already exists.";
            return false;
        }
        if (! user[idx].file.moveFileTo (dst))
        {
            err = "Rename failed.";
            return false;
        }
        rescanUser();
        apvts.state.setProperty ("currentPreset", newName, nullptr);
        return true;
    }

    bool PresetManager::deleteCurrentUser (juce::String& err)
    {
        const auto cur = getCurrentName();
        int idx = -1;
        for (int i = 0; i < user.size(); ++i)
            if (user[i].name.equalsIgnoreCase (cur))
            {
                idx = i;
                break;
            }
        if (idx < 0)
        {
            err = "Only user presets can be deleted.";
            return false;
        }
        if (! user[idx].file.deleteFile())
        {
            err = "Delete failed.";
            return false;
        }
        rescanUser();
        // After delete, the bar should show no current preset name. Caller
        // (editor popup) will refresh the bar from getCurrentName().
        apvts.state.setProperty ("currentPreset", juce::String(), nullptr);
        return true;
    }

    void PresetManager::applyValues (const juce::Array<std::pair<juce::String, float>>& values,
                                     const juce::String& presetName)
    {
        for (auto& kv : values)
        {
            if (isExcluded (kv.first))
                continue;
            if (auto* p = apvts.getParameter (kv.first))
            {
                if (! std::isfinite (kv.second))
                    continue;

                const auto range = p->getNormalisableRange();
                const auto value = range.snapToLegalValue (
                    juce::jlimit (range.start, range.end, kv.second));
                const auto norm = range.convertTo0to1 (value);
                if (! std::isfinite (norm))
                    continue;

                p->beginChangeGesture();
                p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
                p->endChangeGesture();
            }
        }
        apvts.state.setProperty ("currentPreset", presetName, nullptr);
    }

    bool PresetManager::readPreset (const juce::File& f,
                                    juce::Array<std::pair<juce::String, float>>& out)
    {
        auto xml = juce::XmlDocument::parse (f);
        if (xml == nullptr)
            return false;
        if (! xml->hasTagName ("StreamLevelerPreset"))
            return false;

        for (auto* child : xml->getChildIterator())
        {
            if (! child->hasTagName ("PARAM"))
                continue;
            const auto id  = child->getStringAttribute ("id");
            if (id.isEmpty())
                continue;
            const auto val = (float) child->getDoubleAttribute ("value");
            if (! std::isfinite (val))
                continue;
            out.add ({ id, val });
        }
        return ! out.isEmpty();
    }

    bool PresetManager::writePreset (const juce::File& f) const
    {
        juce::XmlElement root ("StreamLevelerPreset");
        root.setAttribute ("version", "1");

        for (auto* p : apvts.processor.getParameters())
        {
            // RangedAudioParameter is the concrete base used by APVTS
            // (AudioParameterFloat / Bool / Choice all inherit it). It
            // gives us both paramID and the range-aware conversion.
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (p);
            if (ranged == nullptr)
                continue;
            if (isExcluded (ranged->paramID))
                continue;

            auto* child = root.createNewChildElement ("PARAM");
            child->setAttribute ("id", ranged->paramID);
            // Range-mapped value, not the 0..1 normalized — keeps the
            // file human-readable and survives any future range tweak
            // that doesn't change the param ID.
            child->setAttribute ("value", (double) ranged->convertFrom0to1 (ranged->getValue()));
        }

        return root.writeTo (f);
    }

    // ── Factory presets ────────────────────────────────────────────────
    //
    // Filled in from user-provided screenshots once they arrive. Each
    // entry is a list of (paramID, value) pairs in range space — same
    // units the knobs display (-14 LUFS, 5.0 on the 0..10 knobs, etc).
    //
    // Missing entries fall back to the createLayout defaults from
    // PluginProcessor.cpp.
    void PresetManager::buildFactory()
    {
        factory.clearQuick();

        // Build via lambda so each preset reads as a flat list of
        // (id, value) pairs — juce::Array doesn't have an init-list
        // constructor so we can't brace-initialize the Entry directly.
        auto add = [this] (juce::String name,
                           std::initializer_list<std::pair<juce::String, float>> kvs)
        {
            Entry e;
            e.name = std::move (name);
            for (auto& kv : kvs)
                e.values.add (kv);
            factory.add (std::move (e));
        };

        // "Start Here" — neutral default. Mirrors PluginProcessor::createLayout
        // so a user who's drifted can snap back without reloading the
        // plugin. The shipped "introduction" preset for new users.
        add ("Start Here",
        {
            { "inTrim",      0.0f  },
            { "target",     -14.0f },
            { "speed",       5.0f  },
            { "floor",     -55.0f  },
            { "agcRange",   10.0f  },
            { "pull",        7.0f  },
            { "dialogBias",  7.0f  },
            { "truePeak",   -1.0f  },
            { "variComp",    5.0f  },
            { "variSat",     3.0f  },
            { "variMode",    0.0f  },  // 0=Auto
            { "vocalRider",  0.0f  },
        });

        // "Broadcast -24 Dialnorm" — content lands at -17 LUFS, paired
        // downstream with a -24 dialnorm metadata declaration so the
        // receiver attenuates to a -24 LKFS reproduction level. Speed
        // is bumped to 7 and Pull to 8 — more aggressive than Start
        // Here because broadcast feeds expect tighter loudness control.
        add ("Broadcast -24 Dialnorm",
        {
            { "inTrim",      0.0f  },
            { "target",    -17.0f  },
            { "speed",       7.0f  },
            { "floor",     -55.0f  },
            { "agcRange",   10.0f  },
            { "pull",        8.0f  },
            { "dialogBias",  7.0f  },
            { "truePeak",   -1.0f  },
            { "variComp",    5.0f  },
            { "variSat",     3.0f  },
            { "variMode",    0.0f  },  // 0=Auto
            { "vocalRider",  0.0f  },
        });

        // "Safe Corporate Records" — conservative archival capture for
        // corporate shows. Range and Pull are pulled back to 5 so the AGC
        // stays gentle and doesn't pump on a recording nobody's riding
        // live. Target -17 LUFS, light Vari Comp at 3, no saturation, and
        // a -2 dBTP ceiling for extra headroom on the file.
        add ("Safe Corporate Records",
        {
            { "inTrim",      0.0f  },
            { "target",    -17.0f  },
            { "speed",       7.0f  },
            { "floor",     -55.0f  },
            { "agcRange",    5.0f  },
            { "pull",        5.0f  },
            { "dialogBias",  7.0f  },
            { "truePeak",   -2.0f  },
            { "variComp",    3.0f  },
            { "variSat",     0.0f  },
            { "variMode",    0.0f  },  // 0=Auto
            { "vocalRider",  0.0f  },
        });

        // "LOUD AND PROUD" — hot target for streaming-only feeds where
        // the platform is going to normalize anyway. -11 LUFS with
        // Pull 9 and Vari Comp 7 keeps the density up; True Peak stays
        // at -1 so the limiter still has 1 dB of safety.
        add ("LOUD AND PROUD",
        {
            { "inTrim",      0.0f  },
            { "target",    -11.0f  },
            { "speed",       5.0f  },
            { "floor",     -55.0f  },
            { "agcRange",   10.0f  },
            { "pull",        9.0f  },
            { "dialogBias",  7.0f  },
            { "truePeak",   -1.0f  },
            { "variComp",    7.0f  },
            { "variSat",     3.0f  },
            { "variMode",    0.0f  },  // 0=Auto
            { "vocalRider",  0.0f  },
        });

        // "Andy's Dialog Bus" — dedicated dialog-bus preset. Dialog Bias
        // is 0 because the bus is assumed dialog-only; the AGC should
        // park the voice at the literal target instead of biasing it
        // down by the usual offset. Rider is on (fixed fast attack /
        // release for phrase-by-phrase tracking) and Vari Mode is
        // forced to Dialog so the comp configuration doesn't drift
        // when applause or music slips into the bus.
        add ("Andy's Dialog Bus",
        {
            { "inTrim",      0.0f  },
            { "target",    -16.0f  },
            { "speed",       5.0f  },
            { "floor",     -55.0f  },
            { "agcRange",   10.0f  },
            { "pull",        8.5f  },
            { "dialogBias",  0.0f  },
            { "truePeak",   -2.0f  },
            { "variComp",    6.0f  },
            { "variSat",     3.0f  },
            { "variMode",    1.0f  },  // 1=Dialog
            { "vocalRider",  1.0f  },
        });
    }
}
