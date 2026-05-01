#include <juce_core/juce_core.h>

#include <iostream>

#include "LicenseGate.h"

// Usage:
//   stream-leveler-keygen "Tester Name"
// Prints the beta key on stdout, or a usage line + non-zero exit on error.
int main (int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: stream-leveler-keygen \"Tester Name\"\n";
        return 2;
    }

    const juce::String name (argv[1]);
    const auto key = mkc::license::makeKey (name);

    if (key.isEmpty())
    {
        std::cerr << "error: name slugged to empty (need at least one alphanumeric character)\n";
        return 1;
    }

    std::cout << key << '\n';
    return 0;
}
