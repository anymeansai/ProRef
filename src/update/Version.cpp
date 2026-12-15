#include "Version.h"

namespace proref::update
{
namespace
{
    constexpr int maximumDigits = 6;     // per part: no overflow, and no real release needs more
}

std::optional<Version> parseVersion (const juce::String& text)
{
    const auto trimmed = text.trim();
    int parts[3] = { 0, 0, 0 };
    int numParts = 0, digits = 0;

    for (auto c : trimmed)
    {
        if (c >= '0' && c <= '9')
        {
            if (++digits > maximumDigits)
                return std::nullopt;

            parts[numParts] = parts[numParts] * 10 + static_cast<int> (c - '0');
        }
        else if (c == '.' && digits > 0 && numParts < 2)
        {
            ++numParts;
            digits = 0;
        }
        else
        {
            return std::nullopt;
        }
    }

    // Two or three parts, the last one not empty.
    if (digits == 0 || numParts < 1)
        return std::nullopt;

    return Version { parts[0], parts[1], parts[2] };
}

bool isNewer (const juce::String& candidate, const juce::String& current)
{
    const auto a = parseVersion (candidate);
    const auto b = parseVersion (current);
    return a.has_value() && b.has_value() && *a > *b;
}

bool isSameRelease (const juce::String& a, const juce::String& b)
{
    const auto va = parseVersion (a);
    const auto vb = parseVersion (b);

    if (va.has_value() && vb.has_value())
        return *va == *vb;

    return a.trim() == b.trim();
}

} // namespace proref::update
