// The licence check that runs at activation and at every load, offline.

#include "Support.h"

using namespace activationtest;

namespace
{
    const auto key = makeKey (10);
    const auto machine = testMachineId();

    LicenceProblem check (const juce::String& license, const juce::String& signature,
                          const juce::String& k = key, const juce::String& m = machine)
    {
        return checkLicence (license, signature, k, m, testKeys().terms());
    }
}

PROREF_TEST (licenceGoodOneChecksOut)
{
    const auto license = makeLicence (key, machine);
    CHECK (check (license, testKeys().sign (license)) == LicenceProblem::none);

    // The signing time is not checked: any time, or none at all, as long as it is signed.
    for (const auto* time : { "2026-11-18T04:34:25.000Z", "1970-01-01T00:00:00Z", "2099-12-31T23:59:59.999Z", "" })
    {
        const auto timed = makeLicence (key, machine, config::productId, "AMLIC1", time);
        CHECK_MSG (check (timed, testKeys().sign (timed)) == LicenceProblem::none, time);
    }

    // The same through the stored form.
    CHECK (checkLicence (makeStoredLicence (key, machine), machine, testKeys().terms()) == LicenceProblem::none);
}

PROREF_TEST (licenceBadSignatureIsRejected)
{
    const auto license = makeLicence (key, machine);
    const auto signature = testKeys().sign (license);

    // Signed by another key (as a licence from a different store would be).
    const TestKeyPair otherKeys (0x21);
    CHECK (check (license, otherKeys.sign (license)) == LicenceProblem::badSignature);

    // The signature of a different licence.
    CHECK (check (license, testKeys().sign (makeLicence (makeKey (11), machine))) == LicenceProblem::badSignature);

    // One character of the signature changed (keeping it valid base64), or cut short, or padded wrongly.
    auto altered = signature;
    altered = altered.replaceSection (10, 1, altered.substring (10, 11) == "A" ? "B" : "A");
    CHECK (check (license, altered) == LicenceProblem::badSignature);
    CHECK (check (license, signature.substring (4)) == LicenceProblem::badSignature);
    CHECK (check (license, signature.trimCharactersAtEnd ("=")) == LicenceProblem::badSignature);
    CHECK (check (license, signature + "AAAA") == LicenceProblem::badSignature);
    CHECK (check (license, " " + signature) == LicenceProblem::badSignature);

    // The URL-safe alphabet is not the standard one.
    const auto urlSafe = signature.replaceCharacter ('+', '-').replaceCharacter ('/', '_');

    if (urlSafe != signature)
        CHECK (check (license, urlSafe) == LicenceProblem::badSignature);

    // The licence string changed in any way after it was signed: even white space.
    CHECK (check (license + " ", signature) == LicenceProblem::badSignature);
    CHECK (check (license.toLowerCase(), signature) == LicenceProblem::badSignature);
    CHECK (check (license.replace ("AMLIC1", "AMLIC2"), signature) == LicenceProblem::badSignature);
}

PROREF_TEST (licenceForAnotherKeyMachineOrProductIsRejected)
{
    // Each one properly signed, but made out to something else.
    const auto signedFor = [] (const juce::String& license) { return check (license, testKeys().sign (license)); };

    CHECK (signedFor (makeLicence (makeKey (12), machine)) == LicenceProblem::wrongKey);
    CHECK (signedFor (makeLicence (key, testMachineId ("another computer"))) == LicenceProblem::wrongMachine);
    CHECK (signedFor (makeLicence (key, machine, "prod_SomeOtherPlugin")) == LicenceProblem::wrongProduct);
    CHECK (signedFor (makeLicence (key, machine, juce::String (config::productId).toLowerCase())) == LicenceProblem::wrongProduct);
    CHECK (signedFor (makeLicence (key, machine.toUpperCase())) == LicenceProblem::wrongMachine);
    CHECK (signedFor (makeLicence (formatKey (key), machine)) == LicenceProblem::wrongKey);    // the key with dashes is not the key

    // The stored key and this computer's ID must both be there to compare with.
    const auto license = makeLicence (key, machine);
    CHECK (check (license, testKeys().sign (license), {}, machine) == LicenceProblem::wrongKey);
    CHECK (check (license, testKeys().sign (license), key, {}) == LicenceProblem::wrongMachine);

    // A licence copied to another computer.
    CHECK (checkLicence (makeStoredLicence (key, machine), testMachineId ("another computer"), testKeys().terms())
           == LicenceProblem::wrongMachine);
}

PROREF_TEST (licenceOfAnotherVersionIsRejected)
{
    const auto signedFor = [] (const juce::String& license) { return check (license, testKeys().sign (license)); };

    CHECK (signedFor (makeLicence (key, machine, config::productId, "AMLIC2")) == LicenceProblem::wrongFormat);
    CHECK (signedFor (makeLicence (key, machine, config::productId, "amlic1")) == LicenceProblem::wrongFormat);
    CHECK (signedFor (makeLicence (key, machine, config::productId, "anymeans-license-v1")) == LicenceProblem::wrongFormat);
    CHECK (signedFor (makeLicence (key, machine, config::productId, "")) == LicenceProblem::wrongFormat);
}

PROREF_TEST (licenceGarbageIsRejected)
{
    const auto signedFor = [] (const juce::String& license) { return check (license, testKeys().sign (license)); };

    // Not five fields.
    CHECK (signedFor ("AMLIC1|" + juce::String (config::productId) + "|" + key + "|" + machine) == LicenceProblem::malformed);
    CHECK (signedFor (makeLicence (key, machine) + "|extra") == LicenceProblem::malformed);
    CHECK (signedFor ("AMLIC1") == LicenceProblem::malformed);
    CHECK (signedFor ("||||||") == LicenceProblem::malformed);
    CHECK (signedFor ("{\"license\":\"AMLIC1\"}") == LicenceProblem::malformed);

    // Five empty fields.
    CHECK (signedFor ("||||") == LicenceProblem::wrongFormat);

    // Nothing, or no signature.
    CHECK (check ({}, {}) == LicenceProblem::missing);
    CHECK (check (makeLicence (key, machine), {}) == LicenceProblem::missing);
    CHECK (check ({}, testKeys().sign ({})) == LicenceProblem::missing);

    // Not base64 at all.
    CHECK (check (makeLicence (key, machine), "not a signature") == LicenceProblem::badSignature);
    CHECK (check (makeLicence (key, machine), juce::String::repeatedString ("A", 88)) == LicenceProblem::badSignature);
    CHECK (check (makeLicence (key, machine), juce::String::repeatedString ("A", 86) + "==") == LicenceProblem::badSignature);

    // A licence that is not text (bytes that are not UTF-8 are not what was signed).
    const auto weird = juce::String::fromUTF8 ("AMLIC1|\xe2\x80\x8b" "prod|K|M|T");
    CHECK (signedFor (weird) == LicenceProblem::wrongProduct);
}

PROREF_TEST (licenceFieldsSplitOnBars)
{
    CHECK (splitLicence ("a|b|c|d|e").size() == 5);
    CHECK (splitLicence ("a||c||e").size() == 5);
    CHECK (splitLicence ("a||c||e")[1].isEmpty());
    CHECK (splitLicence ("").size() == 1);
    CHECK (splitLicence ("||||").size() == 5);
    CHECK (splitLicence ("a|b|c|d|e|").size() == 6);
}
