// The licence key: normalisation, the format and the checksum, as the store has them.

#include "Support.h"

using namespace activationtest;

PROREF_TEST (keyNormalisationMatchesTheStore)
{
    // Upper case, everything outside 0-9 and A-Z removed, O -> 0, I and L -> 1.
    CHECK (normaliseKey ("abcde-fghjk-mnpqr-stvwx") == "ABCDEFGHJKMNPQRSTVWX");
    CHECK (normaliseKey ("  ABCDE FGHJK\tMNPQR\nSTVWX \r\n") == "ABCDEFGHJKMNPQRSTVWX");
    CHECK (normaliseKey ("o0O-iIlL1") == "00011111");
    CHECK (normaliseKey ("A.B,C;D:E/F_G+H=J") == "ABCDEFGHJ");
    CHECK (normaliseKey (juce::String::fromUTF8 ("\xc3\xa9" "A\xe2\x80\x94" "B")) == "AB");   // accents and dashes of other kinds go
    CHECK (normaliseKey ("u") == "U");          // U is not a look-alike: kept, and then rejected
    CHECK (normaliseKey ({}).isEmpty());
}

PROREF_TEST (keyChecksumIsTheStores)
{
    // ALPHABET[sha256(first 15)[i] % 32], worked out independently (Python's hashlib) for these.
    CHECK (keyChecksum ("000000000000000") == "MXDFP");
    CHECK (keyChecksum ("ABCDEFGHJKMNPQR") == "1BA25");

    for (int seed = 0; seed < 200; ++seed)
    {
        const auto key = makeKey (seed);
        CHECK_MSG (checkKey (key) == KeyProblem::none, key);
        CHECK (key.length() == keyLength);
        CHECK (key.containsOnly (keyAlphabet));
    }
}

PROREF_TEST (keyCheckCatchesTypos)
{
    const auto key = makeKey (1);

    CHECK (checkKey ({}) == KeyProblem::empty);
    CHECK (checkKey (key.substring (1)) == KeyProblem::wrongLength);
    CHECK (checkKey (key + "0") == KeyProblem::wrongLength);
    CHECK (checkKey (key.substring (0, 19) + "U") == KeyProblem::badCharacter);

    // Every single-character change to the body or the checksum is caught (or nearly every:
    // the checksum is 25 bits, so a typo slips through about once in 33 million).
    auto caught = 0, tried = 0;

    for (int position = 0; position < keyLength; ++position)
    {
        for (int c = 0; c < 32; ++c)
        {
            const auto replacement = juce::String::charToString (static_cast<juce::juce_wchar> (keyAlphabet[c]));

            if (key.substring (position, position + 1) == replacement)
                continue;

            const auto typo = key.substring (0, position) + replacement + key.substring (position + 1);
            ++tried;

            if (checkKey (typo) == KeyProblem::badChecksum)
                ++caught;
        }
    }

    CHECK (caught == tried);

    // Two characters swapped.
    for (int position = 0; position + 1 < keyLength; ++position)
    {
        const auto a = key.substring (position, position + 1), b = key.substring (position + 1, position + 2);

        if (a != b)
            CHECK (checkKey (key.substring (0, position) + b + a + key.substring (position + 2)) == KeyProblem::badChecksum);
    }
}

PROREF_TEST (keyIsAcceptedHoweverItIsPasted)
{
    const auto key = makeKey (2);
    const auto grouped = formatKey (key);

    CHECK (grouped.length() == 23);
    CHECK (grouped.substring (5, 6) == "-" && grouped.substring (11, 12) == "-" && grouped.substring (17, 18) == "-");

    for (const auto& pasted : { grouped, grouped.toLowerCase(), " " + grouped + " \n", grouped.replace ("-", " "),
                                grouped.replace ("-", ""), grouped.replace ("-", " - ") })
        CHECK_MSG (normaliseKey (pasted) == key && checkKey (normaliseKey (pasted)) == KeyProblem::none, pasted);

    // The look-alikes: a key typed with O for 0 and I or L for 1 is the same key.
    const auto withLookAlikes = key.replace ("0", "O").replace ("1", "l");
    CHECK (normaliseKey (withLookAlikes) == key);

    // Partial keys are grouped as they are typed.
    CHECK (formatKey ("7QX2M") == "7QX2M");
    CHECK (formatKey ("7QX2MK") == "7QX2M-K");
    CHECK (formatKey ({}).isEmpty());
}

PROREF_TEST (keyIsFoundInAPastedLine)
{
    const auto key = makeKey (3);
    const auto grouped = formatKey (key);

    // A key on its own, or the start of one, is just normalised.
    CHECK (keyFromText (grouped.toLowerCase()) == key);
    CHECK (keyFromText (grouped.substring (0, 8)) == key.substring (0, 7));
    CHECK (keyFromText ({}).isEmpty());

    // The key picked out of the words around it, wherever it is in the line.
    for (const auto& pasted : { "Your licence key: " + grouped, "Key:" + grouped + "\nThank you for buying ProRef!",
                                "(" + grouped + ")", "License key " + grouped.toLowerCase() + " - keep it safe" })
        CHECK_MSG (keyFromText (pasted) == key, pasted);

    // Too long, and no valid key in it (a typo): the first 20 characters, which then fail the check.
    const auto typo = key.substring (0, 19) + (key.endsWith ("Z") ? "Y" : "Z");
    CHECK (keyFromText (typo + "X") == typo);
    CHECK (checkKey (keyFromText ("Key: " + formatKey (typo))) != KeyProblem::none);
}
