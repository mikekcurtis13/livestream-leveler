#pragma once

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include <cstring>

// Cross-cutting bits for the machine-binding activation flow. The
// plugin POSTs the user's license key + a stable machine ID to the
// keyserver; the server records the (key, machine) pair in Postgres,
// signs an activation token bound to the machine, and the plugin
// stores + re-verifies that token on every launch.
//
// One file because there's not enough state to justify a class — just
// constants and a tiny machine-ID helper that has no other natural
// home in the codebase.
namespace mkc::activation
{
    // Hosted at Mike's Railway project. Versioned implicitly via the
    // service-level config (offer ids, RSA private key, seat limit)
    // rather than baked into the URL.
    inline constexpr const char* kBaseUrl    = "https://mkc-plugin-keyserver-production.up.railway.app";

    // URL slug for this plugin in the keyserver's per-plugin config
    // (matches PLUGIN_<KEY>_* env var prefix on the server, lowercased).
    inline constexpr const char* kProductKey = "leveler";

    // How long the plugin waits for the activation server before
    // giving up. Real Railway round-trips are sub-second; this is the
    // ceiling for genuinely-broken-network cases so the user isn't
    // staring at a spinner forever.
    inline constexpr int kActivationTimeoutMs = 10000;

    inline juce::String hashMachineIdSeed (const juce::String& seed)
    {
        if (seed.isEmpty()) return {};

        const auto utf8 = seed.toRawUTF8();
        const auto hex  = juce::SHA256 (utf8, std::strlen (utf8)).toHexString();
        return hex.substring (0, 16).toUpperCase();
    }

    // v0.8.x activations used JUCE's deprecated getDeviceIdentifiers() path:
    // filesystem ID first, then MAC addresses. Keep the same hash available
    // so existing paid activation tokens survive the JUCE 8 compatibility pass.
    inline juce::String getLegacyMachineId()
    {
        for (const auto flag : { juce::SystemStats::MachineIdFlags::fileSystemId,
                                 juce::SystemStats::MachineIdFlags::macAddresses })
        {
            const auto ids = juce::SystemStats::getMachineIdentifiers (flag);
            if (ids.isEmpty()) continue;

            juce::String concat;
            for (const auto& s : ids)
                concat += s;

            if (const auto hashed = hashMachineIdSeed (concat); hashed.isNotEmpty())
                return hashed;
        }

        return {};
    }

    // Stable per-machine identifier — hash of JUCE's current unique device
    // ID, truncated to 16 hex chars (64 bits — collision probability across
    // millions of customers is still vanishingly small). Uppercased so it
    // survives the plugin's A-Z0-9 token parser without quoting. Falls back
    // to the legacy hash only if the OS won't hand us a unique ID.
    inline juce::String getMachineId()
    {
        if (const auto uniqueId = hashMachineIdSeed (juce::SystemStats::getUniqueDeviceID());
            uniqueId.isNotEmpty())
            return uniqueId;

        return getLegacyMachineId();
    }

    inline bool matchesThisMachine (const juce::String& activationMachineId)
    {
        const auto currentId = getMachineId();
        if (currentId.isNotEmpty() && activationMachineId == currentId)
            return true;

        const auto legacyId = getLegacyMachineId();
        return legacyId.isNotEmpty() && activationMachineId == legacyId;
    }
}
