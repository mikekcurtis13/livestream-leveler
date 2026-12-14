#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include <iostream>

#include "LicenseGate.h"

// Usage:
//   stream-leveler-keygen "Tester Name"
//       Issues a legacy SLVL- beta key (symmetric, expires per BetaConfig).
//
//   stream-leveler-keygen --paid "Customer Name"
//       Issues a MKCL- paid key (asymmetric, no expiration). Reads the
//       private key from ~/.streamleveler-keyserver/private.key by default,
//       or from --private-key=<path>.
int main (int argc, char** argv)
{
    bool paid = false;
    bool verifyAfter = false;
    juce::String name;
    juce::String nonce = "01";   // default first-purchase nonce
    juce::File   privateFile;

    auto defaultPrivate = juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                              .getChildFile (".streamleveler-keyserver")
                              .getChildFile ("private.key");

    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg (argv[i]);
        if (arg == "--paid")
        {
            paid = true;
        }
        else if (arg == "--verify")
        {
            verifyAfter = true;
        }
        else if (arg.startsWith ("--private-key="))
        {
            privateFile = juce::File (arg.fromFirstOccurrenceOf ("=", false, false));
        }
        else if (arg.startsWith ("--nonce="))
        {
            nonce = arg.fromFirstOccurrenceOf ("=", false, false).toUpperCase();
        }
        else if (name.isEmpty())
        {
            name = arg;
        }
        else
        {
            std::cerr << "unexpected extra argument: " << arg << "\n";
            return 2;
        }
    }

    if (name.isEmpty())
    {
        std::cerr << "usage:\n"
                     "  stream-leveler-keygen \"Tester Name\"                  # legacy SLVL- beta key\n"
                     "  stream-leveler-keygen --paid \"Customer Name\"         # MKCL- paid key\n"
                     "  stream-leveler-keygen --paid --private-key=<path> ...  # custom private key path\n";
        return 2;
    }

    if (! paid)
    {
        const auto key = mkc::license::makeKey (name);
        if (key.isEmpty())
        {
            std::cerr << "error: name slugged to empty (need at least one alphanumeric character)\n";
            return 1;
        }
        std::cout << key << '\n';
        return 0;
    }

    // --paid path

    // MKCL-<SLUG>-<NONCE>-<SIG> is split on dashes at validation time, so a
    // nonce carrying any character outside A–Z0–9 (e.g. a date-style "2024-01")
    // shifts the field boundaries: the plugin parses a truncated nonce and a
    // dash-prefixed signature, and verification always fails. Reject it here
    // rather than print a well-formed-looking key that can never activate.
    if (nonce.isEmpty() || ! nonce.containsOnly ("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
    {
        std::cerr << "error: --nonce must be non-empty and contain only A-Z and 0-9 (got \""
                  << nonce << "\")\n";
        return 2;
    }

    if (privateFile == juce::File())
        privateFile = defaultPrivate;

    if (! privateFile.existsAsFile())
    {
        std::cerr << "error: private key not found at " << privateFile.getFullPathName() << "\n"
                  << "run stream-leveler-init-keys first to generate a keypair.\n";
        return 3;
    }

    juce::RSAKey privateKey (privateFile.loadFileAsString().trim());
    if (! privateKey.isValid())
    {
        std::cerr << "error: private key at " << privateFile.getFullPathName() << " is malformed.\n";
        return 3;
    }

    const auto key = mkc::license::asymmetric::makeKey (name, nonce, privateKey);
    if (key.isEmpty())
    {
        std::cerr << "error: signing failed.\n";
        return 1;
    }
    std::cout << key << '\n';

    if (verifyAfter)
    {
        // Round-trip self-check — sign with private key, then verify
        // through the same code path the plugin uses (asymmetric public
        // key from RsaPublicKey.h). Exits non-zero if the keypair is
        // out of sync.
        auto v = mkc::license::validate (key);
        if (! v)
        {
            std::cerr << "VERIFY FAILED — public key in RsaPublicKey.h "
                         "does not match the private key at " << privateFile.getFullPathName() << "\n";
            return 4;
        }
        std::cerr << "verify ok: slug=" << *v << "\n";
    }
    return 0;
}
