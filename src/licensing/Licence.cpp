#include "Licence.h"

namespace proref::licensing
{

juce::StringArray splitLicence (const juce::String& license)
{
    juce::StringArray fields;
    auto rest = license;

    for (;;)
    {
        const auto bar = rest.indexOfChar ('|');

        if (bar < 0)
        {
            fields.add (rest);
            return fields;
        }

        fields.add (rest.substring (0, bar));
        rest = rest.substring (bar + 1);
    }
}

LicenceProblem checkLicence (const juce::String& license, const juce::String& signatureBase64,
                             const juce::String& key, const juce::String& machineId,
                             const LicenceTerms& terms)
{
    if (license.isEmpty() || signatureBase64.isEmpty())
        return LicenceProblem::missing;

    const auto decoded = decodeBase64 (signatureBase64);
    SignatureBytes signature {};

    if (! decoded.has_value() || decoded->size() != signature.size())
        return LicenceProblem::badSignature;

    std::copy (decoded->begin(), decoded->end(), signature.begin());

    if (! verifyEd25519 (signature, terms.publicKey, license.toRawUTF8(), license.getNumBytesAsUTF8()))
        return LicenceProblem::badSignature;

    const auto fields = splitLicence (license);

    if (fields.size() != 5)
        return LicenceProblem::malformed;

    if (fields[0] != licenceFormat)
        return LicenceProblem::wrongFormat;

    if (terms.productId.isEmpty() || fields[1] != terms.productId)
        return LicenceProblem::wrongProduct;

    if (key.isEmpty() || fields[2] != key)
        return LicenceProblem::wrongKey;

    if (machineId.isEmpty() || fields[3] != machineId)
        return LicenceProblem::wrongMachine;

    return LicenceProblem::none;
}

LicenceProblem checkLicence (const StoredLicence& stored, const juce::String& machineId, const LicenceTerms& terms)
{
    return checkLicence (stored.license, stored.signature, stored.key, machineId, terms);
}

} // namespace proref::licensing
