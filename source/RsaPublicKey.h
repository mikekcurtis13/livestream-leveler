#pragma once

// RSA-2048 public key for verifying MKCL- (paid) license keys.
//
// **DO NOT COMMIT A REAL PUBLIC KEY HERE WITHOUT REGENERATING THE PRIVATE.**
//
// Generate a fresh pair locally with:
//
//     ./build/StreamLevelerInitKeys_artefacts/Release/stream-leveler-init-keys
//
// The tool writes the private key to ~/.streamleveler-keyserver/private.key
// (gitignored path) and prints the public key components to stdout. Paste
// the modulus + exponent into the constants below.
//
// Until that's done, MKCL- validation is disabled by isPublicKeyConfigured()
// and only SLVL- beta keys validate.

namespace mkc::rsa
{
    // Generated 2026-05-11 via stream-leveler-init-keys. The matching
    // private key lives at ~/.streamleveler-keyserver/private.key (also
    // mirrored into the Railway keyserver as an env var). Rotating
    // either of these invalidates every issued MKCL- key, so don't
    // regenerate without a plan to reissue customer keys.
    inline constexpr const char* kPublicKeyModulus  =
        "70e328067f10fb2de9f138fb9aa4014399045a74b35ac738511f9486488bafffc00ff87e618502daa8ab67245d166cc47fac4abcc0ba277dda4f3f41e82640221ffe57675ca3f62d2ac27233ba43f846bcb14214f3b13b7d9bc8c6b4eb429060cdc7c5c020de4596ae89c985dae3d51d7d356b9089440f704ecabe694b6b92c0e6ba7bf8ca6c3a7541127ba9d9709919349aec39f151af26d7a535c4b5af016b04a1bb853872a8b7f2c69b851f7e4469d3e266b61d1922c6d3fcaf693e49a127569e13425aa2731263d2192f0144dc676eef2d9c7cc4adeb6a007aa50ddfd9e3d44de4d553a0d7251644755ffd742d977f0a5e946be8d137253699a353a96cdd";
    inline constexpr const char* kPublicKeyExponent = "5";

    inline constexpr bool isPublicKeyConfigured() noexcept
    {
        // constexpr-friendly emptiness check.
        return kPublicKeyModulus[0] != '\0';
    }
}
