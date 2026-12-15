#pragma once

#include "Signature.h"

namespace proref::licensing
{

/** What is kept on this computer once it is activated (in the per-user settings, never in a
    DAW project). Only the signed licence is trusted, and only after checkLicence(); the token is
    the store's own business.
*/
struct StoredLicence
{
    juce::String key;           // normalised, exactly as it was sent
    juce::String token;         // the store's activationToken
    juce::String license;       // "AMLIC1|<productId>|<KEY>|<machineId>|<ISO signing time>"
    juce::String signature;     // standard base64 of the Ed25519 signature over the UTF-8 bytes of license

    bool operator== (const StoredLicence& other) const noexcept
    {
        return key == other.key && token == other.token && license == other.license && signature == other.signature;
    }

    bool operator!= (const StoredLicence& other) const noexcept     { return ! operator== (other); }
};

/** What a licence must be signed with and made out to. */
struct LicenceTerms
{
    PublicKey publicKey {};
    juce::String productId;
};

inline constexpr const char* licenceFormat = "AMLIC1";

enum class LicenceProblem
{
    none,
    missing,            // no licence or no signature
    badSignature,       // not 64 bytes of strict base64, or not a valid signature over the licence
    malformed,          // signed, but not five fields separated by "|"
    wrongFormat,        // the first field is not "AMLIC1"
    wrongProduct,
    wrongKey,
    wrongMachine
};

/** Checks a licence offline, in this order: the signature over the UTF-8 bytes of the licence
    string exactly as it is, then its five fields: "AMLIC1", the product ID, the key (which must
    equal the given, normalised one) and the machine ID (which must equal this computer's, worked
    out again by the caller). The fifth field, the signing time, is not checked.
*/
LicenceProblem checkLicence (const juce::String& license, const juce::String& signatureBase64,
                             const juce::String& key, const juce::String& machineId,
                             const LicenceTerms&);

/** The same for a stored licence. */
LicenceProblem checkLicence (const StoredLicence&, const juce::String& machineId, const LicenceTerms&);

/** The licence's fields, split on "|" (empty fields are kept). */
juce::StringArray splitLicence (const juce::String& license);

} // namespace proref::licensing
