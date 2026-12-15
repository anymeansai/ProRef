#pragma once

#include "Ember.h"
#include "Fonts.h"
#include "Theme.h"

namespace proref::ui
{

/** The pieces of text the interface is made of. */
enum class TextRole
{
    logo = 0,
    label,          // small uppercase captions
    switchLabel,    // "ACTIVE"
    valueLarge,     // the main knob's value
    value,          // the small knobs' values
    tick,           // frequency scale under the range slider
    readout,        // "5.0 kHz - 16 kHz"
    menuItem,
    menuHeader,
    helpTitle,      // the how-to: "HOW TO USE",
    help,           // its text
    helpStrong,     // and the lead-in of each step
    tooltip
};

inline constexpr size_t numTextRoles = 13;

/** A ready-to-draw font with the measurements needed to place it precisely. */
struct Type
{
    juce::Font font { juce::FontOptions() };
    float size = 12.0f;         // em size, logical pixels
    float capHeight = 8.4f;     // logical pixels
    float tracking = 0.0f;      // logical pixels added after each glyph
};

enum class KnobSize { large, small };

/** Fixed measurements of the controls, in logical pixels at 100 %. */
namespace metrics
{
    inline constexpr float largeKnobDiameter = 156.0f;   // outer diameter of the value ring
    inline constexpr float smallKnobDiameter = 64.0f;
    inline constexpr float largeRingWidth = 5.0f;
    inline constexpr float smallRingWidth = 3.0f;
    inline constexpr float capRatio = 0.72f;             // cap diameter / ring diameter
    inline constexpr float thumbDiameter = 18.0f;        // range slider handles
    inline constexpr float switchWidth = 34.0f;          // the "Active" switch in the header
    inline constexpr float switchHeight = 18.0f;
    inline constexpr float largeSwitchWidth = 38.0f;     // the "Smooth" switch between the small knobs
    inline constexpr float largeSwitchHeight = 20.0f;

    inline constexpr int menuMargin = 20;                // room around the menu panel for its shadow, which fades out 19 below it
    inline constexpr int menuPadding = 5;                // inside the panel, above and below the items

    constexpr float knobDiameter (KnobSize size) noexcept   { return size == KnobSize::large ? largeKnobDiameter : smallKnobDiameter; }
    constexpr float ringWidth (KnobSize size) noexcept      { return size == KnobSize::large ? largeRingWidth : smallRingWidth; }
}

/** Draws everything in the current look.

    One Skin belongs to one editor. It owns the theme, the fonts made for it and the
    cached bitmaps of the soft, expensive parts (shadows and glow), which are rebuilt only when the theme or the pixel scale changes.
    Hard edges are always drawn as vectors so they stay crisp at any size.
*/
class Skin final
{
public:
    Skin();
    ~Skin();

    void setTheme (ThemeId);
    const Theme& getTheme() const noexcept          { return theme; }
    const Type& getType (TextRole role) const noexcept;

    /** The accent: the ember. */
    juce::Colour getAccent() const noexcept            { return theme.accent; }

    /** The settings menu's highlight, which is a tint of the accent. */
    juce::Colour getMenuHighlight() const noexcept     { return theme.menuHighlight; }

    /** Physical pixels per logical unit for this context: window scale times display scale. */
    static float getPixelScale (const juce::Graphics&) noexcept;

    /** The nearest length that is a whole number of physical pixels, and at least one. */
    static float snapToPixels (const juce::Graphics&, float length) noexcept;

    //==============================================================================
    float getTextWidth (TextRole, const juce::String&) const;

    /** Draws one line of text. x is the left edge, centre or right edge according to the
        justification; the text's capital height is centred on centreY.
    */
    void drawText (juce::Graphics&, TextRole, const juce::String&, float x, float centreY,
                   juce::Justification horizontal, juce::Colour) const;

    //==============================================================================
    void fillPanel (juce::Graphics&, juce::Rectangle<int> area);
    void drawPanelEdge (juce::Graphics&, juce::Rectangle<int> area) const;

    /** The groove under the header, across the panel at y. */
    void drawHeaderRule (juce::Graphics&, juce::Rectangle<int> panel, int y) const;

    /** A complete knob: Ember's cap in its collar, the ring of LEDs lit up to the value, and
        the pointer. lit makes the ring brighter (while the knob is in use). While Smooth is
        on the large knob has a glow as well.
    */
    void drawKnob (juce::Graphics&, juce::Point<float> centre, KnobSize, float proportion, bool lit, bool showFocus);

    void drawGear (juce::Graphics&, juce::Rectangle<float> area, juce::Colour) const;

    /** A diagonal cross that fills the area. */
    void drawCross (juce::Graphics&, juce::Rectangle<float> area, juce::Colour) const;

    void drawCheckMark (juce::Graphics&, juce::Rectangle<float> area, juce::Colour) const;
    void drawMenuBackground (juce::Graphics&, juce::Rectangle<float> window) const;
    void drawResizeGrip (juce::Graphics&, juce::Rectangle<float> area, bool emphasised) const;

private:
    void rebuildType();

    juce::SharedResourcePointer<FontLibrary> fonts;
    juce::SharedResourcePointer<ember::Typefaces> emberResources;   // keeps Ember's knob images while a window is open
    Theme theme;
    std::array<Type, numTextRoles> type;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Skin)
};

} // namespace proref::ui
