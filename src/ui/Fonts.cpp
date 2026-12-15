#include "Fonts.h"

#include "ProRefAssets.h"

#include <cmath>

namespace proref::ui
{

FontLibrary::FontLibrary()
{
    const auto load = [this] (Face face, const char* data, int size)
    {
        typefaces[static_cast<size_t> (face)] = juce::Typeface::createSystemTypefaceFor (data, static_cast<size_t> (size));
        jassert (typefaces[static_cast<size_t> (face)] != nullptr);
    };

    load (Face::spaceGroteskRegular,  ProRefAssets::SpaceGroteskRegular_ttf,  ProRefAssets::SpaceGroteskRegular_ttfSize);
    load (Face::spaceGroteskMedium,   ProRefAssets::SpaceGroteskMedium_ttf,   ProRefAssets::SpaceGroteskMedium_ttfSize);
    load (Face::spaceGroteskSemiBold, ProRefAssets::SpaceGroteskSemiBold_ttf, ProRefAssets::SpaceGroteskSemiBold_ttfSize);
    load (Face::dmMonoRegular,        ProRefAssets::DMMonoRegular_ttf,        ProRefAssets::DMMonoRegular_ttfSize);
    load (Face::dmMonoMedium,         ProRefAssets::DMMonoMedium_ttf,         ProRefAssets::DMMonoMedium_ttfSize);
}

juce::Font FontLibrary::createFont (const TextStyle& style) const
{
    const auto index = juce::jmin (static_cast<size_t> (style.face), numFaces - 1);
    const auto size = juce::jmax (1.0f, style.size);

    // If a typeface could not be created the default sans-serif stands in, so text never disappears.
    auto options = typefaces[index] != nullptr ? juce::FontOptions (typefaces[index])
                                               : juce::FontOptions();

    options = options.withPointHeight (size);

    if (style.tabularFigures)
        options = options.withFeatureEnabled (juce::FontFeatureTag ("tnum"));

    juce::Font font (options);

    // JUCE expresses tracking as a proportion of the font's height (ascent + descent), the design in ems.
    if (std::abs (style.tracking) > 1.0e-4f && font.getHeight() > 0.0f)
        font.setExtraKerningFactor (style.tracking * size / font.getHeight());

    return font;
}

} // namespace proref::ui
