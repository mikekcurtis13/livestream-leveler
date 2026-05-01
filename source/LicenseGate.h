#pragma once

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

namespace mkc::license
{
    // 32 bytes of secret. Anyone with this can forge keys, so keep the
    // repo private until release. Bumping this invalidates every existing
    // key — testers must re-activate. Rotated independently of the beta
    // expiration date.
    inline constexpr std::array<std::uint8_t, 32> kSecret = {
        0x7a, 0x4f, 0xc1, 0x82, 0x53, 0x90, 0xae, 0xb6,
        0xd1, 0x3e, 0x55, 0x07, 0x9c, 0xa2, 0x8b, 0x4d,
        0xf6, 0x21, 0x88, 0x6e, 0x33, 0xfa, 0x47, 0x12,
        0xc5, 0x99, 0x70, 0xe4, 0x2b, 0x16, 0xd8, 0x5c
    };

    // Slug a human name into the keyable form: uppercase, ASCII
    // alphanumeric only, max 20 chars. "Mike Curtis" -> "MIKECURTIS",
    // "Mike (RCF)" -> "MIKERCF". Empty slug = invalid input.
    //
    // Length cap exists so the in-plugin "BETA / NAME" header tag stays a
    // reasonable width. Any existing keys whose slug is shorter than the
    // cap continue to validate untouched after raising the cap — only
    // names that previously got truncated need new keys.
    inline juce::String slug (const juce::String& name)
    {
        juce::String out;
        for (auto c : name)
        {
            juce::juce_wchar add = 0;
            if      (c >= 'a' && c <= 'z')                          add = (juce::juce_wchar) (c - 'a' + 'A');
            else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) add = c;

            if (add != 0)
            {
                out += add;
                if (out.length() >= 20) break;
            }
        }
        return out;
    }

    // 12-hex-char signature for a slug. SHA-256 over secret || slug, take
    // the first 6 bytes, hex-encode uppercase. Not formal HMAC but the
    // threat model is leak-attribution among friendly testers, not a
    // financial signing key.
    inline juce::String sign (const juce::String& slugStr)
    {
        juce::MemoryBlock buf;
        buf.append (kSecret.data(), kSecret.size());
        const auto utf8 = slugStr.toRawUTF8();
        buf.append (utf8, std::strlen (utf8));

        const auto hex = juce::SHA256 (buf.getData(), buf.getSize()).toHexString();
        return hex.substring (0, 12).toUpperCase();
    }

    // Canonical key for a tester name. Used by the keygen tool.
    inline juce::String makeKey (const juce::String& name)
    {
        const auto s = slug (name);
        if (s.isEmpty()) return {};
        return "SLVL-" + s + "-" + sign (s);
    }

    // Parse + validate a user-entered key. Returns the tester slug on
    // success. Tolerates surrounding whitespace and case differences.
    inline std::optional<juce::String> validate (const juce::String& keyText)
    {
        const auto trimmed = keyText.trim().toUpperCase();
        if (! trimmed.startsWith ("SLVL-"))
            return {};

        const auto rest = trimmed.substring (5);
        const auto dash = rest.lastIndexOfChar ('-');
        if (dash < 1)
            return {};

        const auto slugPart = rest.substring (0, dash);
        const auto sigPart  = rest.substring (dash + 1);

        if (sigPart.length() != 12)        return {};
        if (sigPart != sign (slugPart))    return {};

        return slugPart;
    }
}
