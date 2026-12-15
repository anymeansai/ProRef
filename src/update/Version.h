#pragma once

#include <juce_core/juce_core.h>

#include <optional>

namespace proref::update
{

/** A release number: major.minor.patch, compared as numbers ("0.10.2" is newer than "0.9.9"). */
struct Version
{
    // (Not "major" and "minor": some systems' headers have macros of those names.)
    int majorPart = 0, minorPart = 0, patchPart = 0;

    friend bool operator== (const Version& a, const Version& b) noexcept
    {
        return a.majorPart == b.majorPart && a.minorPart == b.minorPart && a.patchPart == b.patchPart;
    }

    friend bool operator!= (const Version& a, const Version& b) noexcept     { return ! (a == b); }

    friend bool operator< (const Version& a, const Version& b) noexcept
    {
        if (a.majorPart != b.majorPart) return a.majorPart < b.majorPart;
        if (a.minorPart != b.minorPart) return a.minorPart < b.minorPart;
        return a.patchPart < b.patchPart;
    }

    friend bool operator> (const Version& a, const Version& b) noexcept      { return b < a; }
};

/** "1.2.3" or "1.2" (the patch taken as 0), with nothing else in it but surrounding spaces: each
    part one to six digits. Anything else ("1", "1.2.3.4", "v1.2", "1.2.3-beta", "1..2", "") is not
    a version.
*/
std::optional<Version> parseVersion (const juce::String&);

/** True only if both are versions and the first is the later one. */
bool isNewer (const juce::String& candidate, const juce::String& current);

/** The same release: equal as versions ("1.2" and "1.2.0"), or, if either is not a version, the same text. */
bool isSameRelease (const juce::String&, const juce::String&);

} // namespace proref::update
