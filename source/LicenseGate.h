#pragma once

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include "RsaPublicKey.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

// Two license schemes live here. Both validate to a slug on success.
//
//  - **SLVL-** (legacy beta): symmetric. SHA-256(secret || slug) truncated
//    to 12 hex chars. Distributed only to known testers; the embedded
//    secret means anyone with the binary can forge keys, which is
//    acceptable for a closed beta. Subject to a hard expiration date
//    in BetaConfig.h — and because that expiry is the ONLY time gate,
//    builds that compile the expiry out (paid releases) must also refuse
//    SLVL- keys entirely. STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS controls
//    that: when 0, validate() below never falls through to the symmetric
//    scheme. The symmetric namespace itself stays compiled so the keygen
//    CLI and tests can still exercise it.
//
//  - **MKCL-** (paid v1.0+): asymmetric. RSA-2048 over a PKCS#1 v1.5-
//    style padded SHA-256 of the slug. Plugin holds only the public key
//    (modulus + exponent — e=5, see RsaPublicKey.h; do NOT "correct" it
//    to 65537, every issued key is signed against e=5), the server holds
//    the private exponent. Never expires.
//
// validate() tries both; the first that recognises the prefix wins.

// Default ON so targets that don't set the flag (keygen, init-keys CLIs)
// keep legacy behaviour; the plugin/tests/render targets always receive
// an explicit 0/1 from CMake.
#ifndef STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
 #define STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS 1
#endif
namespace mkc::license
{
    // Symmetric secret kept ONLY for SLVL- (beta). Rotated independently
    // of the asymmetric keys. Bumping invalidates every existing beta key.
    inline constexpr std::array<std::uint8_t, 32> kSecret = {
        0x7a, 0x4f, 0xc1, 0x82, 0x53, 0x90, 0xae, 0xb6,
        0xd1, 0x3e, 0x55, 0x07, 0x9c, 0xa2, 0x8b, 0x4d,
        0xf6, 0x21, 0x88, 0x6e, 0x33, 0xfa, 0x47, 0x12,
        0xc5, 0x99, 0x70, 0xe4, 0x2b, 0x16, 0xd8, 0x5c
    };

    // ── Common: slug ──────────────────────────────────────────────────
    //
    // Identical for both schemes — uppercase, ASCII alphanumeric only,
    // max 20 chars. The slug is what both signatures (SLVL- HMAC and
    // MKCL- RSA) are computed over.
    inline juce::String slug (const juce::String& name)
    {
        juce::String out;
        for (auto c : name)
        {
            juce::juce_wchar add = 0;
            if      (c >= 'a' && c <= 'z')                              add = (juce::juce_wchar) (c - 'a' + 'A');
            else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))  add = c;

            if (add != 0)
            {
                out += add;
                if (out.length() >= 20) break;
            }
        }
        return out;
    }

    // ── SLVL- (legacy beta, symmetric) ───────────────────────────────
    namespace symmetric
    {
        // 12-hex-char SHA-256(secret || slug)[0:6 bytes].
        inline juce::String sign (const juce::String& slugStr)
        {
            juce::MemoryBlock buf;
            buf.append (kSecret.data(), kSecret.size());
            const auto utf8 = slugStr.toRawUTF8();
            buf.append (utf8, std::strlen (utf8));

            const auto hex = juce::SHA256 (buf.getData(), buf.getSize()).toHexString();
            return hex.substring (0, 12).toUpperCase();
        }

        inline juce::String makeKey (const juce::String& name)
        {
            const auto s = slug (name);
            if (s.isEmpty()) return {};
            return "SLVL-" + s + "-" + sign (s);
        }

        // Parse + validate; returns the slug on success.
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

            if (sigPart.length() != 12)     return {};
            if (sigPart != sign (slugPart)) return {};

            return slugPart;
        }
    }

    // ── MKCL- (paid v1.0+, asymmetric RSA-2048) ──────────────────────
    //
    // Format: MKCL-<SLUG>-<NONCE>-<BASE64_SIGNATURE>
    //
    // The nonce makes each issued key a distinct string even when the
    // same customer buys multiple licenses. Server assigns sequential
    // nonces per (email, offer) — "01", "02", ... — so an audit query
    // can reconstruct which purchase produced which key.
    //
    // The plugin displays only the slug ("LICENSED / MIKECURTIS"), not
    // the nonce. Keys are interchangeable across the same customer's
    // machines (no install lock), so the nonce is bookkeeping rather
    // than enforcement.
    namespace asymmetric
    {
        constexpr int kModulusBytes = 256;   // RSA-2048

        // PKCS#1 v1.5-style padding wrapped around SHA-256(arbitrary
        // message bytes). Used by both license-key verification
        // (message = slug|nonce) and activation-token verification
        // (message = slug|nonce|machineId).
        inline juce::MemoryBlock padHashOfMessage (const juce::MemoryBlock& message)
        {
            const auto hash = juce::SHA256 (message.getData(), message.getSize()).getRawData();
            jassert (hash.getSize() == 32);

            juce::MemoryBlock m;
            m.ensureSize (kModulusBytes, true);
            auto* p = static_cast<std::uint8_t*> (m.getData());

            const int psLen = kModulusBytes - 32 - 3;
            p[0] = 0x00;
            p[1] = 0x01;
            for (int i = 0; i < psLen; ++i) p[2 + i] = 0xFF;
            p[2 + psLen] = 0x00;
            std::memcpy (p + 3 + psLen, hash.getData(), 32);
            return m;
        }

        inline juce::MemoryBlock padHash (const juce::String& slugStr,
                                          const juce::String& nonce)
        {
            juce::MemoryBlock msg;
            const auto slugUtf8  = slugStr.toRawUTF8();
            const auto nonceUtf8 = nonce.toRawUTF8();
            msg.append (slugUtf8,  std::strlen (slugUtf8));
            msg.append ("|", 1);
            msg.append (nonceUtf8, std::strlen (nonceUtf8));
            return padHashOfMessage (msg);
        }

        inline juce::MemoryBlock padHashWithMachine (const juce::String& slugStr,
                                                     const juce::String& nonce,
                                                     const juce::String& machineId)
        {
            juce::MemoryBlock msg;
            const auto slugUtf8    = slugStr.toRawUTF8();
            const auto nonceUtf8   = nonce.toRawUTF8();
            const auto machineUtf8 = machineId.toRawUTF8();
            msg.append (slugUtf8,    std::strlen (slugUtf8));
            msg.append ("|", 1);
            msg.append (nonceUtf8,   std::strlen (nonceUtf8));
            msg.append ("|", 1);
            msg.append (machineUtf8, std::strlen (machineUtf8));
            return padHashOfMessage (msg);
        }

        // JUCE BigInteger uses little-endian byte order. RSA convention
        // is big-endian, and the Node keyserver agrees on big-endian, so
        // we swap at the boundary.
        inline juce::BigInteger fromBigEndian (const juce::MemoryBlock& be)
        {
            const auto n = be.getSize();
            juce::MemoryBlock le (n);
            auto* src = static_cast<const std::uint8_t*> (be.getData());
            auto* dst = static_cast<std::uint8_t*> (le.getData());
            for (size_t i = 0; i < n; ++i) dst[i] = src[n - 1 - i];
            juce::BigInteger bi;
            bi.loadFromMemoryBlock (le);
            return bi;
        }

        inline juce::MemoryBlock toBigEndian (const juce::BigInteger& bi, size_t targetSize)
        {
            auto le = bi.toMemoryBlock();
            juce::MemoryBlock be (targetSize);
            be.fillWith (0);
            auto* src = static_cast<const std::uint8_t*> (le.getData());
            auto* dst = static_cast<std::uint8_t*> (be.getData());
            const auto n = juce::jmin (le.getSize(), targetSize);
            for (size_t i = 0; i < n; ++i) dst[targetSize - 1 - i] = src[i];
            return be;
        }

        // Verify a base64-encoded signature against (slug, nonce) using
        // the baked-in public key.
        inline bool verify (const juce::String& slugStr,
                            const juce::String& nonce,
                            const juce::String& sigBase64)
        {
            if (! mkc::rsa::isPublicKeyConfigured())
                return false;

            // Decode signature.
            juce::MemoryOutputStream sigStream;
            if (! juce::Base64::convertFromBase64 (sigStream, sigBase64))
                return false;
            const auto sigBlock = sigStream.getMemoryBlock();
            if (sigBlock.getSize() != (size_t) kModulusBytes)
                return false;

            // s^e mod N.
            auto sigBi = fromBigEndian (sigBlock);
            juce::RSAKey pub (juce::String (mkc::rsa::kPublicKeyExponent) + "," +
                              juce::String (mkc::rsa::kPublicKeyModulus));
            if (! pub.applyToValue (sigBi))
                return false;

            // Expected = padHash(slug, nonce). Compare big-endian bytes.
            const auto expected = padHash (slugStr, nonce);
            const auto recovered = toBigEndian (sigBi, (size_t) kModulusBytes);
            return expected.matches (recovered.getData(), recovered.getSize());
        }

        // Used only by the keygen CLI + keyserver. Caller holds the
        // private key (the (d, N) pair from JUCE's createKeyPair).
        inline juce::String sign (const juce::String& slugStr,
                                  const juce::String& nonce,
                                  const juce::RSAKey& privateKey)
        {
            auto padded = padHash (slugStr, nonce);
            auto bi = fromBigEndian (padded);
            if (! privateKey.applyToValue (bi))
                return {};
            const auto be = toBigEndian (bi, (size_t) kModulusBytes);
            return juce::Base64::toBase64 (be.getData(), be.getSize());
        }

        inline juce::String makeKey (const juce::String& name,
                                     const juce::String& nonce,
                                     const juce::RSAKey& privateKey)
        {
            const auto s = slug (name);
            if (s.isEmpty() || nonce.isEmpty()) return {};
            const auto sig = sign (s, nonce, privateKey);
            if (sig.isEmpty()) return {};
            return "MKCL-" + s + "-" + nonce + "-" + sig;
        }

        // Result holds slug + nonce so the caller can both display the
        // license-holder's name and audit which purchase the key came
        // from. The plugin only shows the slug.
        struct ValidatedKey
        {
            juce::String slug;
            juce::String nonce;
        };

        // Activation tokens — issued by the keyserver after a successful
        // /activate call. Format:
        //   ACTV-<SLUG>-<NONCE>-<MACHINE_ID>-<base64sig>
        // Signed by the same RSA private key as the license key; the
        // plugin uses its embedded public key to verify both. The
        // machine ID baked into the token must match the machine the
        // plugin is currently running on, or the token is rejected.
        inline bool verifyActivation (const juce::String& slugStr,
                                      const juce::String& nonce,
                                      const juce::String& machineId,
                                      const juce::String& sigBase64)
        {
            if (! mkc::rsa::isPublicKeyConfigured()) return false;

            juce::MemoryOutputStream sigStream;
            if (! juce::Base64::convertFromBase64 (sigStream, sigBase64))
                return false;
            const auto sigBlock = sigStream.getMemoryBlock();
            if (sigBlock.getSize() != (size_t) kModulusBytes) return false;

            auto sigBi = fromBigEndian (sigBlock);
            juce::RSAKey pub (juce::String (mkc::rsa::kPublicKeyExponent) + "," +
                              juce::String (mkc::rsa::kPublicKeyModulus));
            if (! pub.applyToValue (sigBi)) return false;

            const auto expected  = padHashWithMachine (slugStr, nonce, machineId);
            const auto recovered = toBigEndian (sigBi, (size_t) kModulusBytes);
            return expected.matches (recovered.getData(), recovered.getSize());
        }

        struct ValidatedActivation
        {
            juce::String slug;
            juce::String nonce;
            juce::String machineId;
        };

        inline std::optional<ValidatedActivation> validateActivationToken (const juce::String& tokenText)
        {
            juce::String compact;
            for (auto c : tokenText)
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
                    compact += c;
            const auto trimmed = compact.trim();
            if (! trimmed.toUpperCase().startsWith ("ACTV-")) return {};

            const auto rest = trimmed.substring (5);
            const auto d1   = rest.indexOfChar ('-');
            if (d1 < 1) return {};
            const auto slugPart  = rest.substring (0, d1).toUpperCase();

            const auto afterSlug = rest.substring (d1 + 1);
            const auto d2        = afterSlug.indexOfChar ('-');
            if (d2 < 1) return {};
            const auto noncePart = afterSlug.substring (0, d2).toUpperCase();

            const auto afterNonce = afterSlug.substring (d2 + 1);
            const auto d3         = afterNonce.indexOfChar ('-');
            if (d3 < 1) return {};
            const auto machinePart = afterNonce.substring (0, d3).toUpperCase();

            const auto sigPart    = afterNonce.substring (d3 + 1);

            if (! verifyActivation (slugPart, noncePart, machinePart, sigPart))
                return {};
            return ValidatedActivation { slugPart, noncePart, machinePart };
        }

        inline std::optional<ValidatedKey> validate (const juce::String& keyText)
        {
            // Tolerate whitespace inside the pasted key — the email may
            // wrap the base64 signature across lines. Strip all spaces
            // and newlines before parsing.
            juce::String compact;
            for (auto c : keyText)
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
                    compact += c;

            const auto trimmed = compact.trim();

            // Probe prefix case-insensitively; the rest of the key is
            // case-sensitive (slug uppercase A-Z0-9, base64 mixed-case).
            if (! trimmed.toUpperCase().startsWith ("MKCL-"))
                return {};

            // Layout: MKCL-<SLUG>-<NONCE>-<BASE64SIG>
            // Slug and nonce are A-Z0-9 only (no dashes); base64 has no
            // dashes either, so find the first two dashes after the
            // prefix to split.
            const auto rest = trimmed.substring (5);
            const auto d1   = rest.indexOfChar ('-');
            if (d1 < 1) return {};

            const auto slugPart  = rest.substring (0, d1).toUpperCase();
            const auto afterSlug = rest.substring (d1 + 1);
            const auto d2        = afterSlug.indexOfChar ('-');
            if (d2 < 1) return {};

            const auto noncePart = afterSlug.substring (0, d2).toUpperCase();
            const auto sigPart   = afterSlug.substring (d2 + 1);

            if (! verify (slugPart, noncePart, sigPart))
                return {};

            return ValidatedKey { slugPart, noncePart };
        }
    }

    // ── Unified entry points ─────────────────────────────────────────

    // Validate against either scheme. Returns the slug on success.
    // Callers that need the nonce (e.g. for auditing which purchase a
    // key came from) can use asymmetric::validate directly.
    inline std::optional<juce::String> validate (const juce::String& keyText)
    {
        if (auto r = asymmetric::validate (keyText))  return r->slug;
       #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
        if (auto s = symmetric ::validate (keyText))  return s;
       #endif
        return {};
    }

    // Legacy beta key generator — used only by the existing keygen CLI
    // for tester invites until v1.0 ships.
    inline juce::String makeKey (const juce::String& name)
    {
        return symmetric::makeKey (name);
    }
}
