#pragma once

#include <juce_core/juce_core.h>

namespace proref::licensing
{

/** A licence key is 20 characters of Crockford's base 32, shown in four groups of five:
    XXXXX-XXXXX-XXXXX-XXXXX. The last five are a checksum of the first fifteen, so a typo
    is caught here, before anything is sent.
*/
inline constexpr int keyLength = 20;
inline constexpr int keyGroupLength = 5;
inline constexpr int keyChecksumLength = 5;
inline constexpr const char* keyAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

/** The key as the store wants it: upper case, every character outside 0-9 and A-Z removed,
    and the look-alikes O, I and L read as 0, 1 and 1. A key pasted with spaces, dashes or a
    line break, or typed in lower case, comes out the same.
*/
juce::String normaliseKey (const juce::String& typed);

/** The key in what was typed or pasted, normalised. If that is longer than a key (a line of the
    purchase email pasted with the key in it, say), the first 20 characters in a row that make a
    valid key (checksum included); failing that, the first 20.
*/
juce::String keyFromText (const juce::String& typedOrPasted);

enum class KeyProblem
{
    none,
    empty,
    wrongLength,
    badCharacter,       // a character outside the alphabet (U, say)
    badChecksum
};

/** Checks a normalised key: its length, its characters and its checksum. */
KeyProblem checkKey (const juce::String& normalisedKey);

/** The checksum the store gives the first fifteen characters of a key: for each of the five,
    keyAlphabet[sha256 (first fifteen)[i] % 32].
*/
juce::String keyChecksum (const juce::String& firstFifteen);

/** A normalised key, or the start of one, in groups of five joined by dashes: "7QX2M-K4P". */
juce::String formatKey (const juce::String& normalisedKey);

} // namespace proref::licensing
