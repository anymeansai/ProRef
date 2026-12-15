#include "HeaderControls.h"

namespace proref::ui
{
namespace
{
    constexpr float gearSize = 16.0f;
}

//==============================================================================
SettingsButton::SettingsButton (Skin& skinToUse)
    : juce::Button ("Settings"), skin (skinToUse)
{
    setTitle ("Settings");
    setHelpText ("Window size, licence and updates.");
    setTooltip (getHelpText());     // what a screen reader is given as a button's description
    setWantsKeyboardFocus (true);
}

void SettingsButton::paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown)
{
    const auto& theme = skin.getTheme();
    const auto bounds = getLocalBounds().toFloat();
    const auto colour = shouldDrawButtonAsDown ? theme.ink.withAlpha (0.8f)
                      : shouldDrawButtonAsHighlighted ? theme.ink
                                                      : theme.soft;

    skin.drawGear (g, juce::Rectangle<float> (gearSize, gearSize).withCentre (bounds.getCentre()), colour);

    if (focusFromKeyboard && hasKeyboardFocus (false))
    {
        g.setColour (theme.ink.withAlpha (0.45f));
        g.drawEllipse (juce::Rectangle<float> (gearSize + 7.0f, gearSize + 7.0f).withCentre (bounds.getCentre()), 1.25f);
    }
}

void SettingsButton::focusGained (FocusChangeType cause)
{
    focusFromKeyboard = cause != focusChangedByMouseClick;
    juce::Button::focusGained (cause);
}

void SettingsButton::focusLost (FocusChangeType cause)
{
    focusFromKeyboard = false;
    juce::Button::focusLost (cause);
}

} // namespace proref::ui
