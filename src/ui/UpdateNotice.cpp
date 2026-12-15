#include "UpdateNotice.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    // Layout inside the pill, logical pixels at 100 %.
    constexpr float padLeft = 12.0f;            // from the left end to the light
    constexpr float lightDiameter = 5.0f;       // the small ember light before the text
    constexpr float lightGap = 8.0f;            // from the light to the text
    constexpr float textGap = 10.0f;            // from the text to DOWNLOAD (or to the cross)
    constexpr float chipHeight = 18.0f;         // DOWNLOAD
    constexpr float chipPaddingX = 10.0f;
    constexpr float focusRoom = 3.0f;           // around the chip, for the keyboard-focus outline
    constexpr float buttonGap = 1.0f;           // from DOWNLOAD to the cross
    constexpr int dismissSize = 22;
    constexpr float crossSize = 7.0f;
    constexpr float padRight = 2.0f;

    const char* const downloadCaption = "DOWNLOAD";

    juce::String ellipsis()     { return juce::String::fromUTF8 ("\xe2\x80\xa6"); }
}

//==============================================================================
/** DOWNLOAD: a small chip outlined in the accent, the caption lit. A mouse click on it does not take
    the keyboard focus.
*/
class UpdateNotice::DownloadButton final : public juce::Button
{
public:
    explicit DownloadButton (Skin& skinToUse)
        : juce::Button ("Download"), skin (skinToUse)
    {
        setTitle ("Download");
        setHelpText ("Opens the download of the new version in your browser.");
        setTooltip (getHelpText());     // what a screen reader is given as a button's description
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    float getChipWidth() const
    {
        return skin.getTextWidth (TextRole::label, downloadCaption) + 2.0f * chipPaddingX;
    }

    void paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        const auto& theme = skin.getTheme();
        const auto accent = skin.getAccent();
        const auto line = Skin::snapToPixels (g, 1.0f);
        const auto chip = getLocalBounds().toFloat().reduced (focusRoom);
        const auto radius = chip.getHeight() * 0.5f;

        if (shouldDrawButtonAsDown || shouldDrawButtonAsHighlighted)
        {
            g.setColour (accent.withAlpha (shouldDrawButtonAsDown ? 0.22f : 0.12f));
            g.fillRoundedRectangle (chip, radius);
        }

        g.setColour (accent.withAlpha (shouldDrawButtonAsHighlighted || shouldDrawButtonAsDown ? 0.95f : 0.7f));
        g.drawRoundedRectangle (chip.reduced (line * 0.5f), radius - line * 0.5f, line);

        skin.drawText (g, TextRole::label, downloadCaption, chip.getCentreX(), chip.getCentreY(),
                       juce::Justification::horizontallyCentred, accent);

        if (hasKeyboardFocus (false))    // which only the keyboard gives it
        {
            g.setColour (theme.ink.withAlpha (0.45f));
            g.drawRoundedRectangle (chip.expanded (2.5f), radius + 2.5f, 1.25f);
        }
    }

private:
    Skin& skin;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DownloadButton)
};

//==============================================================================
/** The small cross that dismisses the notice, as the how-to's close button. */
class UpdateNotice::DismissButton final : public juce::Button
{
public:
    explicit DismissButton (Skin& skinToUse)
        : juce::Button ("Dismiss"), skin (skinToUse)
    {
        setTitle ("Dismiss");
        setHelpText ("Hides this notice. It comes back only for a newer version.");
        setTooltip (getHelpText());
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
    }

    void paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        const auto& theme = skin.getTheme();
        const auto centre = getLocalBounds().toFloat().getCentre();
        const auto colour = shouldDrawButtonAsDown ? theme.ink.withAlpha (0.8f)
                          : shouldDrawButtonAsHighlighted ? theme.ink
                                                          : theme.soft;

        skin.drawCross (g, juce::Rectangle<float> (crossSize, crossSize).withCentre (centre), colour);

        if (hasKeyboardFocus (false))
        {
            g.setColour (theme.ink.withAlpha (0.45f));
            g.drawEllipse (juce::Rectangle<float> (crossSize + 10.0f, crossSize + 10.0f).withCentre (centre), 1.25f);
        }
    }

private:
    Skin& skin;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DismissButton)
};

//==============================================================================
UpdateNotice::UpdateNotice (Skin& skinToUse)
    : skin (skinToUse)
{
    setOpaque (false);      // a pill on the window's panel
    setDescription ("Update available");

    downloadButton = std::make_unique<DownloadButton> (skin);
    dismissButton = std::make_unique<DismissButton> (skin);
    downloadButton->setComponentID (downloadButtonId);
    dismissButton->setComponentID (dismissButtonId);

    downloadButton->onClick = [this]
    {
        if (onDownload != nullptr)
            onDownload();
    };

    dismissButton->onClick = [this]
    {
        if (onDismiss != nullptr)
            onDismiss();
    };

    addChildComponent (*downloadButton);
    addAndMakeVisible (*dismissButton);
}

UpdateNotice::~UpdateNotice() = default;

void UpdateNotice::setNotice (const juce::String& newProduct, const juce::String& newVersion,
                              const juce::String& newMessage, bool canDownload)
{
    product = newProduct;
    version = newVersion;
    message = newMessage;
    text = message.isNotEmpty() ? message : product + " " + version + " is available";
    setTitle (text);
    downloadButton->setVisible (canDownload);
    resized();
    repaint();
}

void UpdateNotice::themeChanged()
{
    resized();
    repaint();
}

int UpdateNotice::getIdealWidth() const
{
    return juce::roundToInt (std::ceil (getTextLeft() + skin.getTextWidth (TextRole::tooltip, text)
                                        + static_cast<float> (getWidth()) - getTextRight()));
}

float UpdateNotice::getTextLeft() const noexcept
{
    return padLeft + lightDiameter + lightGap;
}

float UpdateNotice::getTextRight() const
{
    // What is to the right of the text does not depend on the width: measured from the right-hand end.
    auto right = static_cast<float> (getWidth()) - padRight - static_cast<float> (dismissSize) - textGap;

    // DOWNLOAD's chip, and what lies between it and the cross: the gap and the room for its focus outline.
    if (downloadButton->isVisible())
        right -= downloadButton->getChipWidth() + focusRoom + buttonGap;

    return right;
}

void UpdateNotice::resized()
{
    const auto height = getHeight();
    const auto dismissX = getWidth() - juce::roundToInt (padRight) - dismissSize;

    dismissButton->setBounds (dismissX, (height - dismissSize) / 2, dismissSize, dismissSize);

    const auto buttonWidth = juce::roundToInt (downloadButton->getChipWidth() + 2.0f * focusRoom);
    const auto buttonHeight = juce::roundToInt (chipHeight + 2.0f * focusRoom);
    downloadButton->setBounds (dismissX - juce::roundToInt (buttonGap) - buttonWidth, (height - buttonHeight) / 2,
                               buttonWidth, buttonHeight);

    updateShownText();
}

void UpdateNotice::updateShownText()
{
    const auto room = getTextRight() - getTextLeft();
    const auto fits = [this, room] (const juce::String& candidate)
    {
        return skin.getTextWidth (TextRole::tooltip, candidate) <= room;
    };

    // The longest start of `whole` that fits with an ellipsis and `after` behind it: found by halving.
    const auto cutShort = [&fits] (const juce::String& whole, const juce::String& after)
    {
        int fitting = 0, tooMany = whole.length();

        while (tooMany - fitting > 1)
        {
            const auto middle = (fitting + tooMany) / 2;
            (fits (whole.substring (0, middle).trimEnd() + ellipsis() + after) ? fitting : tooMany) = middle;
        }

        return whole.substring (0, fitting).trimEnd() + ellipsis() + after;
    };

    const auto withoutName = " " + version + " is available";

    if (fits (text))
        shownText = text;
    else if (message.isEmpty() && fits (ellipsis() + withoutName))
        shownText = cutShort (product, withoutName);    // the name gives way, the version stays
    else
        shownText = cutShort (text, {});

    // The whole text, where it is not all shown.
    setTooltip (shownText == text ? juce::String() : text);
}

void UpdateNotice::paint (juce::Graphics& g)
{
    const auto& theme = skin.getTheme();
    const auto line = Skin::snapToPixels (g, 1.0f);
    const auto pill = getLocalBounds().toFloat();
    const auto radius = pill.getHeight() * 0.5f;
    const auto centreY = pill.getCentreY();

    // A card in the settings menu's colours, raised a little off the dark foot of the panel.
    g.setColour (theme.menuBackground);
    g.fillRoundedRectangle (pill, radius);
    g.setColour (theme.menuEdge);
    g.drawRoundedRectangle (pill.reduced (line * 0.5f), radius - line * 0.5f, line);

    // A small ember light: something new.
    const auto accent = skin.getAccent();
    const auto light = juce::Rectangle<float> (lightDiameter, lightDiameter).withCentre ({ padLeft + lightDiameter * 0.5f, centreY });

    g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.35f), light.getCentre(),
                                             accent.withAlpha (0.0f), light.getCentre().translated (lightDiameter * 1.6f, 0.0f), true));
    g.fillEllipse (light.expanded (lightDiameter * 1.1f));
    g.setColour (accent);
    g.fillEllipse (light);

    skin.drawText (g, TextRole::tooltip, shownText, getTextLeft(), centreY, juce::Justification::left, theme.ink);
}

std::unique_ptr<juce::AccessibilityHandler> UpdateNotice::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::group);
}

} // namespace proref::ui
