#pragma once

#include "Skin.h"

namespace proref::ui
{

/** The notice that a newer ProRef is out: a slim pill at the foot of the window, under the controls
    and clear of all of them. "ProRef 0.10.2 is available", a small DOWNLOAD chip (when there is a
    link to open) and a cross that dismisses it.

    A text too long for the width it is given is cut short with an ellipsis (never the version); the
    whole of it is then the tooltip, and it is always the title a screen reader is given. Both buttons
    take the keyboard focus (Tab), and Return presses them.

    Showing and hiding it, and what the buttons do, is up to the owner.
*/
class UpdateNotice final : public juce::Component,
                           public juce::SettableTooltipClient
{
public:
    explicit UpdateNotice (Skin&);
    ~UpdateNotice() override;

    /** The store's message, if it gave one; otherwise "<product> <version> is available" is shown. */
    void setNotice (const juce::String& product, const juce::String& version, const juce::String& message, bool canDownload);

    /** The whole text. */
    const juce::String& getText() const noexcept    { return text; }

    /** The text as it is drawn at the current width: the whole of it or, where it does not fit, the
        store's message cut short with an ellipsis, or the product's name cut short so that the version
        is always seen ("ProRef Professional Mast… 12.0.1 is available").
    */
    const juce::String& getShownText() const noexcept   { return shownText; }

    std::function<void()> onDownload, onDismiss;

    /** The width the whole text and the buttons need, and the height. */
    int getIdealWidth() const;
    static constexpr int preferredHeight = 26;

    /** Call after the skin's theme has changed: the type, and so the widths, differ. */
    void themeChanged();

    void paint (juce::Graphics&) override;
    void resized() override;

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    static constexpr const char* downloadButtonId = "update-download";
    static constexpr const char* dismissButtonId = "update-dismiss";

private:
    class DownloadButton;
    class DismissButton;

    float getTextLeft() const noexcept;
    float getTextRight() const;
    void updateShownText();

    Skin& skin;
    std::unique_ptr<DownloadButton> downloadButton;
    std::unique_ptr<DismissButton> dismissButton;
    juce::String product, version, message;
    juce::String text, shownText;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UpdateNotice)
};

} // namespace proref::ui
