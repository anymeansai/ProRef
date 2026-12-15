#pragma once

#include "Skin.h"

namespace proref::ui
{

//==============================================================================
/** The small gear that opens the settings menu. */
class SettingsButton final : public juce::Button
{
public:
    explicit SettingsButton (Skin&);

    void paintButton (juce::Graphics&, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;

private:
    Skin& skin;
    bool focusFromKeyboard = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SettingsButton)
};

} // namespace proref::ui
