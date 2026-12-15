#include "Skin.h"

#include "ProRefAssets.h"

#include <cmath>
#include <vector>

// Ember's two typefaces, from the fonts embedded in the plug-in. (Nothing here is set in the
// light weight of DM Mono, which is not embedded: the regular stands in for it.)
ember::FontSources ember::fontSources()
{
    namespace assets = ProRefAssets;

    FontSources sources;
    sources.labelRegular  = { assets::SpaceGroteskRegular_ttf,  static_cast<size_t> (assets::SpaceGroteskRegular_ttfSize) };
    sources.labelMedium   = { assets::SpaceGroteskMedium_ttf,   static_cast<size_t> (assets::SpaceGroteskMedium_ttfSize) };
    sources.labelSemibold = { assets::SpaceGroteskSemiBold_ttf, static_cast<size_t> (assets::SpaceGroteskSemiBold_ttfSize) };
    sources.monoLight     = { assets::DMMonoRegular_ttf,        static_cast<size_t> (assets::DMMonoRegular_ttfSize) };
    sources.monoRegular   = { assets::DMMonoRegular_ttf,        static_cast<size_t> (assets::DMMonoRegular_ttfSize) };
    sources.monoMedium    = { assets::DMMonoMedium_ttf,         static_cast<size_t> (assets::DMMonoMedium_ttfSize) };
    return sources;
}

namespace proref::ui
{
namespace
{
    float measureCapHeight (const juce::Font& font, float fallback)
    {
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText (font, "H", 0.0f, 0.0f);

        juce::Path outline;
        glyphs.createPath (outline);

        const auto height = -outline.getBounds().getY();
        return height > 0.5f ? height : fallback;
    }

    juce::Rectangle<float> squareAround (juce::Point<float> centre, float radius) noexcept
    {
        return { centre.x - radius, centre.y - radius, radius * 2.0f, radius * 2.0f };
    }
}

//==============================================================================
Skin::Skin()
{
    setTheme (defaultTheme);
}

Skin::~Skin() = default;

void Skin::setTheme (ThemeId id)
{
    theme = makeTheme (id);
    rebuildType();
}

void Skin::rebuildType()
{
    const auto make = [this] (TextRole role, const TextStyle& style)
    {
        auto& t = type[static_cast<size_t> (role)];
        t.font = fonts->createFont (style);
        t.size = style.size;
        t.tracking = style.tracking * style.size;
        t.capHeight = measureCapHeight (t.font, style.size * 0.7f);
    };

    make (TextRole::logo,        theme.type.logo);
    make (TextRole::label,       theme.type.label);
    make (TextRole::switchLabel, theme.type.switchLabel);
    make (TextRole::valueLarge,  theme.type.valueLarge);
    make (TextRole::value,       theme.type.value);
    make (TextRole::tick,        theme.type.tick);
    make (TextRole::readout,     theme.type.readout);
    make (TextRole::menuItem,    theme.type.menuItem);
    make (TextRole::menuHeader,  theme.type.menuHeader);
    make (TextRole::helpTitle,   theme.type.helpTitle);
    make (TextRole::help,        theme.type.help);
    make (TextRole::helpStrong,  theme.type.helpStrong);
    make (TextRole::tooltip,     theme.type.tooltip);
}

const Type& Skin::getType (TextRole role) const noexcept
{
    return type[juce::jmin (static_cast<size_t> (role), numTextRoles - 1)];
}

float Skin::getPixelScale (const juce::Graphics& g) noexcept
{
    const auto scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    return std::isfinite (scale) ? juce::jlimit (0.25f, 16.0f, scale) : 1.0f;
}

float Skin::snapToPixels (const juce::Graphics& g, float length) noexcept
{
    const auto scale = getPixelScale (g);
    return juce::jmax (1.0f, std::round (length * scale)) / scale;
}

//==============================================================================
float Skin::getTextWidth (TextRole role, const juce::String& text) const
{
    if (text.isEmpty())
        return 0.0f;

    const auto& t = getType (role);
    return juce::jmax (0.0f, juce::GlyphArrangement::getStringWidth (t.font, text) - t.tracking);
}

void Skin::drawText (juce::Graphics& g, TextRole role, const juce::String& text, float x, float centreY,
                     juce::Justification horizontal, juce::Colour colour) const
{
    if (text.isEmpty() || colour.isTransparent())
        return;

    const auto& t = getType (role);

    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (t.font, text, 0.0f, 0.0f);

    const auto numGlyphs = glyphs.getNumGlyphs();

    if (numGlyphs == 0)
        return;

    // Tracking is added after every glyph; the space after the last one is not part of the word.
    const auto bounds = glyphs.getBoundingBox (0, numGlyphs, true);
    const auto width = juce::jmax (0.0f, bounds.getWidth() - t.tracking);

    auto left = x - bounds.getX();

    if (horizontal.testFlags (juce::Justification::horizontallyCentred))
        left -= width * 0.5f;
    else if (horizontal.testFlags (juce::Justification::right))
        left -= width;

    glyphs.moveRangeOfGlyphs (0, numGlyphs, left, centreY + t.capHeight * 0.5f);

    g.setColour (colour);
    glyphs.draw (g);
}

//==============================================================================
void Skin::fillPanel (juce::Graphics& g, juce::Rectangle<int> area)
{
    if (area.isEmpty())
        return;

    ember::chassis (g, area.toFloat());
}

void Skin::drawPanelEdge (juce::Graphics& g, juce::Rectangle<int> area) const
{
    const auto line = snapToPixels (g, 1.0f);
    const auto r = area.toFloat();

    g.setColour (theme.edge);
    g.fillRect (r.withHeight (line));
    g.fillRect (r.withTop (r.getBottom() - line));
    g.fillRect (r.withWidth (line));
    g.fillRect (r.withLeft (r.getRight() - line));

    // The chassis catches the light along its top edge, just inside the dark one.
    g.setColour (juce::Colours::white.withAlpha (0.07f));
    g.fillRect (r.reduced (line, 0.0f).withY (r.getY() + line).withHeight (line));
}

void Skin::drawHeaderRule (juce::Graphics& g, juce::Rectangle<int> panel, int y) const
{
    ember::grooveH (g, static_cast<float> (panel.getX() + 1), static_cast<float> (y), static_cast<float> (panel.getWidth() - 2));
}

void Skin::drawKnob (juce::Graphics& g, juce::Point<float> centre, KnobSize size, float proportion, bool lit, bool showFocus)
{
    const auto large = size == KnobSize::large;
    const auto diameter = metrics::knobDiameter (size);
    const auto position = juce::jlimit (0.0f, 1.0f, proportion);

    // Ember's knob: a dark cap in a metal collar (knurled on the large one), a ring of LEDs
    // lit up to the value along the heat ramp, and a lit pointer.
    ember::drawKnobBody (g, centre, juce::roundToInt (diameter), large);
    ember::ledRing (g, centre, diameter, position, large ? 31 : 13, large ? 4.2f : 2.8f, lit);
    ember::knobPointer (g, centre, diameter, position, large);

    if (showFocus)
    {
        g.setColour (theme.ink.withAlpha (0.45f));
        g.drawEllipse (squareAround (centre, diameter * 0.5f + 5.0f), 1.25f);
    }
}

//==============================================================================
void Skin::drawGear (juce::Graphics& g, juce::Rectangle<float> area, juce::Colour colour) const
{
    const auto size = juce::jmin (area.getWidth(), area.getHeight());
    const auto centre = area.getCentre();
    const auto tip = size * 0.5f;
    const auto root = tip * 0.72f;

    constexpr int teeth = 8;
    const auto pitch = juce::MathConstants<float>::twoPi / teeth;

    juce::Path gear;

    for (int i = 0; i < teeth; ++i)
    {
        const auto a = pitch * static_cast<float> (i);

        const auto rootStart = centre.getPointOnCircumference (root, a - pitch * 0.31f);
        const auto tipStart  = centre.getPointOnCircumference (tip,  a - pitch * 0.19f);
        const auto tipEnd    = centre.getPointOnCircumference (tip,  a + pitch * 0.19f);
        const auto rootEnd   = centre.getPointOnCircumference (root, a + pitch * 0.31f);

        if (i == 0)
            gear.startNewSubPath (rootStart);
        else
            gear.lineTo (rootStart);

        gear.lineTo (tipStart);
        gear.lineTo (tipEnd);
        gear.lineTo (rootEnd);
    }

    gear.closeSubPath();
    gear = gear.createPathWithRoundedCorners (size * 0.05f);
    gear.addEllipse (squareAround (centre, tip * 0.33f));
    gear.setUsingNonZeroWinding (false);

    g.setColour (colour);
    g.fillPath (gear);
}

void Skin::drawCross (juce::Graphics& g, juce::Rectangle<float> area, juce::Colour colour) const
{
    const auto size = juce::jmin (area.getWidth(), area.getHeight());
    const auto lineWidth = size * 0.14f;
    const auto arm = (size - lineWidth) * 0.5f;
    const auto centre = area.getCentre();

    juce::Path cross;
    cross.startNewSubPath (centre.x - arm, centre.y - arm);
    cross.lineTo (centre.x + arm, centre.y + arm);
    cross.startNewSubPath (centre.x + arm, centre.y - arm);
    cross.lineTo (centre.x - arm, centre.y + arm);

    g.setColour (colour);
    g.strokePath (cross, juce::PathStrokeType (lineWidth, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void Skin::drawCheckMark (juce::Graphics& g, juce::Rectangle<float> area, juce::Colour colour) const
{
    juce::Path tick;
    tick.startNewSubPath (area.getX() + area.getWidth() * 0.16f, area.getY() + area.getHeight() * 0.54f);
    tick.lineTo (area.getX() + area.getWidth() * 0.41f, area.getY() + area.getHeight() * 0.78f);
    tick.lineTo (area.getX() + area.getWidth() * 0.86f, area.getY() + area.getHeight() * 0.24f);

    g.setColour (colour);
    g.strokePath (tick, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void Skin::drawMenuBackground (juce::Graphics& g, juce::Rectangle<float> window) const
{
    const auto panel = window.reduced (static_cast<float> (metrics::menuMargin));

    juce::Path shape;
    shape.addRoundedRectangle (panel, theme.menuRadius);

    if (theme.menuShadow.enabled)
        juce::DropShadow (theme.menuShadow.colour,
                          juce::jmax (1, juce::roundToInt (theme.menuShadow.blur * 0.5f)),
                          { 0, juce::roundToInt (theme.menuShadow.offsetY) })
            .drawForPath (g, shape);

    g.setColour (theme.menuBackground);
    g.fillPath (shape);

    const auto line = snapToPixels (g, 1.0f);
    g.setColour (theme.menuEdge);
    g.drawRoundedRectangle (panel.reduced (line * 0.5f), theme.menuRadius - line * 0.5f, line);
}

void Skin::drawResizeGrip (juce::Graphics& g, juce::Rectangle<float> area, bool emphasised) const
{
    const auto right = area.getRight() - 3.0f;
    const auto bottom = area.getBottom() - 3.0f;

    g.setColour (theme.soft.withAlpha (emphasised ? 0.9f : 0.5f));

    for (const auto length : { 4.0f, 8.0f })
        g.drawLine (right - length, bottom, right, bottom - length, 1.0f);
}

} // namespace proref::ui
