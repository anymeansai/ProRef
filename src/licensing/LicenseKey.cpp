#include "LicenseKey.h"

#include <juce_cryptography/juce_cryptography.h>

namespace proref::licensing
{

juce::String normaliseKey (const juce::String& typed)
{
    juce::String key;
    key.preallocateBytes (static_cast<size_t> (keyLength) + 1);

    for (auto c : typed.toUpperCase())
    {
        if (c == 'O')
            c = '0';
        else if (c == 'I' || c == 'L')
            c = '1';

        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))
            key += juce::String::charToString (c);
    }

    return key;
}

juce::String keyFromText (const juce::String& text)
{
    const auto normalised = normaliseKey (text);

    // Words around the key ("Your licence key:") are normalised too; the key is where the checksum holds.
    if (normalised.length() > keyLength)
        for (int start = 0; start + keyLength <= normalised.length(); ++start)
            if (const auto candidate = normalised.substring (start, start + keyLength); checkKey (candidate) == KeyProblem::none)
                return candidate;

    return normalised.substring (0, keyLength);
}

juce::String keyChecksum (const juce::String& firstFifteen)
{
    const auto digest = juce::SHA256 (firstFifteen.toRawUTF8(), firstFifteen.getNumBytesAsUTF8()).getRawData();
    juce::String checksum;

    for (int i = 0; i < keyChecksumLength; ++i)
        checksum += juce::String::charToString (static_cast<juce::juce_wchar> (keyAlphabet[static_cast<juce::uint8> (digest[i]) % 32]));

    return checksum;
}

KeyProblem checkKey (const juce::String& key)
{
    if (key.isEmpty())
        return KeyProblem::empty;

    if (key.length() != keyLength)
        return KeyProblem::wrongLength;

    if (! key.containsOnly (keyAlphabet))
        return KeyProblem::badCharacter;

    const auto body = key.substring (0, keyLength - keyChecksumLength);

    if (key.substring (keyLength - keyChecksumLength) != keyChecksum (body))
        return KeyProblem::badChecksum;

    return KeyProblem::none;
}

juce::String formatKey (const juce::String& key)
{
    juce::String formatted;

    for (int i = 0; i < key.length(); i += keyGroupLength)
    {
        if (i > 0)
            formatted << "-";

        formatted << key.substring (i, i + keyGroupLength);
    }

    return formatted;
}

} // namespace proref::licensing
