#include "Theme.h"

namespace proref::ui
{
namespace
{
    juce::Colour rgb (juce::uint32 hex) noexcept
    {
        return juce::Colour (0xff000000u | hex);
    }

    juce::Colour rgba (juce::uint8 r, juce::uint8 g, juce::uint8 b, float alpha) noexcept
    {
        return juce::Colour (r, g, b).withAlpha (alpha);
    }

    Shadow shadow (float offsetY, float blur, juce::Colour colour) noexcept
    {
        return { offsetY, blur, colour, true };
    }

    TextStyle text (Face face, float size, float tracking = 0.0f, bool tabular = false) noexcept
    {
        return { face, size, tracking, tabular };
    }

    /** The look the AnyMeans plug-ins share (Ember.h): a near-black chassis, knobs with a metal
        collar and a ring of LEDs, and colour only as light. The knobs are drawn by Ember; the
        colours here are for everything else.
    */
    Theme makeEmber()
    {
        Theme t;
        t.id = ThemeId::ember;
        t.name = "Ember";
        t.logoText = "PROREF";
        t.byline = "ANYMEANS";

        t.panelTop = rgb (0x1d2029);
        t.panelBottom = rgb (0x0c0d11);
        t.edge = rgb (0x050608);
        t.ink = rgb (0xe8ebf2);
        t.soft = rgb (0x98a0b2);
        t.accent = rgb (0xf9a13a);          // the ember
        t.track = rgb (0x272b35);
        t.switchThumb = rgb (0x17120a);     // what is printed on the accent

        t.error = rgb (0xff5a4a);
        t.tooltipRadius = 6.0f;

        t.menuBackground = rgb (0x171a20);
        t.menuEdge = rgb (0x2b2f39);
        t.menuHighlight = rgb (0xf9a13a).withAlpha (0.16f);
        t.menuShadow = shadow (8.0f, 22.0f, rgba (0, 0, 0, 0.65f));
        t.menuRadius = 8.0f;

        t.type.logo        = text (Face::spaceGroteskSemiBold, 18.0f, 0.167f);
        t.type.label       = text (Face::spaceGroteskSemiBold, 10.0f, 0.16f);
        t.type.switchLabel = text (Face::spaceGroteskSemiBold, 10.0f, 0.14f);
        t.type.valueLarge  = text (Face::dmMonoRegular, 20.0f);
        t.type.value       = text (Face::dmMonoRegular, 13.0f);
        t.type.tick        = text (Face::spaceGroteskRegular, 9.5f, 0.06f);
        t.type.readout     = text (Face::dmMonoRegular, 13.0f);
        t.type.menuItem    = text (Face::spaceGroteskRegular, 13.0f, 0.01f);
        t.type.menuHeader  = text (Face::spaceGroteskSemiBold, 9.5f, 0.16f);
        t.type.helpTitle   = text (Face::spaceGroteskSemiBold, 10.0f, 0.16f);
        t.type.help        = text (Face::spaceGroteskRegular, 13.0f, 0.01f);
        t.type.helpStrong  = text (Face::spaceGroteskSemiBold, 13.0f, 0.01f);
        t.type.tooltip     = text (Face::spaceGroteskRegular, 11.5f, 0.01f);
        return t;
    }
}

Theme makeTheme (ThemeId)
{
    return makeEmber();
}

} // namespace proref::ui
