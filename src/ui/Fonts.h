#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace proref::ui
{

/** The font files embedded in the plug-in. */
enum class Face
{
    spaceGroteskRegular = 0,
    spaceGroteskMedium,
    spaceGroteskSemiBold,
    dmMonoRegular,
    dmMonoMedium
};

inline constexpr size_t numFaces = 5;

/** A piece of typography described the way the design does it:
    the em size in logical pixels and the letter-spacing in ems.
*/
struct TextStyle
{
    Face face = Face::spaceGroteskRegular;
    float size = 12.0f;
    float tracking = 0.0f;
    bool tabularFigures = false;
};

/** The embedded typefaces, loaded once and shared by every editor in the process
    (hold it through a juce::SharedResourcePointer). Nothing here depends on the
    fonts installed on the machine.
*/
class FontLibrary final
{
public:
    FontLibrary();

    juce::Font createFont (const TextStyle&) const;

private:
    std::array<juce::Typeface::Ptr, numFaces> typefaces;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FontLibrary)
};

} // namespace proref::ui
