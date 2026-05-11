#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include <iostream>

// One-shot tool. Generates a fresh RSA-2048 keypair using JUCE's
// algorithm, writes the private key to ~/.streamleveler-keyserver/private.key
// (octets exactly as JUCE serializes — "exponent_hex,modulus_hex"), and
// prints the public components to stdout so they can be pasted into
// RsaPublicKey.h.
//
// Run this ONCE. Re-running generates a new pair and invalidates every
// previously-issued MKCL- key.
//
// Usage:
//     stream-leveler-init-keys           # writes to default path, refuses if file exists
//     stream-leveler-init-keys --force   # overwrites existing private.key
int main (int argc, char** argv)
{
    bool force = false;
    for (int i = 1; i < argc; ++i)
        if (std::string (argv[i]) == "--force")
            force = true;

    auto privateDir = juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                          .getChildFile (".streamleveler-keyserver");
    privateDir.createDirectory();
    auto privateFile = privateDir.getChildFile ("private.key");

    if (privateFile.existsAsFile() && ! force)
    {
        std::cerr << "refusing to overwrite " << privateFile.getFullPathName() << "\n"
                  << "rerun with --force if you really mean to invalidate every existing key.\n";
        return 1;
    }

    std::cerr << "generating 2048-bit RSA keypair (this takes a few seconds)...\n";

    // JUCE seeds its RNG from the system entropy pool by default, but
    // mixing in a few extra values doesn't hurt.
    juce::Random seedRng;
    int seeds[8];
    for (auto& s : seeds) s = seedRng.nextInt();

    juce::RSAKey publicKey, privateKey;
    juce::RSAKey::createKeyPair (publicKey, privateKey, 2048, seeds, 8);

    // JUCE's toString() format is "part1_hex,part2_hex". For a public
    // key, part1=e, part2=N. For a private key, part1=d, part2=N. We
    // pass the file through unchanged to the keyserver / keygen.
    if (! privateFile.replaceWithText (privateKey.toString()))
    {
        std::cerr << "failed to write " << privateFile.getFullPathName() << "\n";
        return 2;
    }
    privateFile.setReadOnly (false, true);

    const auto pubStr = publicKey.toString();
    const auto comma  = pubStr.indexOfChar (',');
    const auto e      = pubStr.substring (0, comma);
    const auto n      = pubStr.substring (comma + 1);

    std::cerr << "\nprivate key written to: " << privateFile.getFullPathName() << "\n"
              << "(keep this safe — also paste into the Railway keyserver env)\n\n";

    std::cout << "// Paste these into source/RsaPublicKey.h:\n";
    std::cout << "inline constexpr const char* kPublicKeyModulus  = \"" << n << "\";\n";
    std::cout << "inline constexpr const char* kPublicKeyExponent = \"" << e << "\";\n";

    return 0;
}
