#pragma once

#include "Editor.h"
#include "Fonts.h"

namespace proref::ui
{

/** A CSS-style box shadow of a round shape: vertical offset, blur radius and colour. */
struct Shadow
{
    float offsetY = 0.0f;
    float blur = 0.0f;
    juce::Colour colour;
    bool enabled = false;
};

/** The typography of one look. */
struct Typography
{
    TextStyle logo, label, switchLabel, valueLarge, value, tick, readout, menuItem, menuHeader;
    TextStyle helpTitle, help, helpStrong;      // the how-to: its heading, its text and the lead-ins
    TextStyle tooltip;
};

/** The colours, finishes and type of the look. */
struct Theme
{
    ThemeId id = ThemeId::ember;

    juce::String name;
    juce::String logoText;      // "PROREF"
    juce::String byline;        // the company beside the logo, in the menu header's type

    // Panel
    juce::Colour panelTop, panelBottom, edge;

    // Ink
    juce::Colour ink, soft;

    // Controls
    juce::Colour accent, track, switchThumb;
    juce::Colour error;             // messages that went wrong: a warm red

    // Tooltips: their panel is the settings menu's
    float tooltipRadius = 6.0f;

    // Settings menu
    juce::Colour menuBackground, menuEdge, menuHighlight;
    Shadow menuShadow;
    float menuRadius = 8.0f;

    Typography type;
};

Theme makeTheme (ThemeId);

} // namespace proref::ui
