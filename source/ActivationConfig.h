#pragma once

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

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

    // Stable per-machine identifier — hash of macOS-provided device
    // identifiers, truncated to 16 hex chars (64 bits — collision
    // probability across millions of customers is still vanishingly
    // small). Uppercased so it survives the plugin's A-Z0-9 token
    // parser without quoting. Returns empty string if the OS won't
    // hand us any identifiers (extremely rare; would mean some
    // sandboxing environment we don't support).
    inline juce::String getMachineId()
    {
        const auto ids = juce::SystemStats::getDeviceIdentifiers();
        if (ids.isEmpty()) return {};

        juce::String concat;
        for (const auto& s : ids)
            concat += s;

        const auto utf8 = concat.toRawUTF8();
        const auto hex  = juce::SHA256 (utf8, std::strlen (utf8)).toHexString();
        return hex.substring (0, 16).toUpperCase();
    }
}
