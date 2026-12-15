#pragma once

#include "Skin.h"
#include "licensing/Activation.h"

#include <memory>
#include <optional>

namespace proref::ui
{

/** A few lines of text on a panel, wrapped and centred, that a screen reader can read. */
class PanelText final : public juce::Component
{
public:
    PanelText (Skin&, TextRole);

    void setText (const juce::String&);
    const juce::String& getText() const noexcept    { return text; }

    void setColour (juce::Colour);
    void setPointSize (float pointSize);            // instead of the role's own size (0: the role's)
    void setStyle (const TextStyle&);               // instead of the role's type altogether

    /** Call after the skin's theme has changed: the type differs. */
    void themeChanged();

    /** The height the text takes at the current width (for laying out what comes under it). */
    float getTextHeight();

    void paint (juce::Graphics&) override;
    void resized() override;

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

private:
    void layOut();
    juce::Font getFont() const;
    int countLines (const juce::Font&, float width) const;

    Skin& skin;
    juce::SharedResourcePointer<FontLibrary> fonts;
    TextRole role;
    float pointSize = 0.0f;
    std::optional<TextStyle> style;
    juce::String text;
    juce::Colour colour;
    juce::GlyphArrangement glyphs;
    float laidOutHeight = 0.0f;
    bool laidOut = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PanelText)
};

//==============================================================================
/** The panel's buttons: a pill in the accent (primary) or an outline (secondary). While busy it
    shows a small spinner and its busy caption, and cannot be pressed.
*/
class PanelButton final : public juce::Button
{
public:
    PanelButton (Skin&, const juce::String& caption, bool isPrimary);

    void setBusy (bool isBusy, const juce::String& busyCaption = {});
    bool isBusy() const noexcept                    { return busy; }

    /** Moves the spinner on; call from a timer while busy. */
    void advanceSpinner();

    void paintButton (juce::Graphics&, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;

private:
    Skin& skin;
    juce::String caption, busyCaption;
    bool primary = true, busy = false, focusFromKeyboard = false;
    float spinnerAngle = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PanelButton)
};

//==============================================================================
/** The licence key field: upper case, the dashes put in as the key is typed or pasted (with or
    without its own dashes or spaces), and the look-alikes O, I and L shown as the 0 and 1 they
    are read as. What is still to be typed shows faintly as XXXXX-XXXXX-XXXXX-XXXXX, so the
    format is there to see even with the caret in the field. Set in a monospaced face, so that a
    whole key sits exactly where its mask was.
*/
class KeyField final : public juce::TextEditor
{
public:
    KeyField();

    /** The key as typed so far, normalised (no dashes): see licensing::keyFromText(). */
    juce::String getKey() const;

    void setKeyFont (const juce::Font&);
    void setMaskColour (juce::Colour);

    /** A whole key, pasted, takes the place of whatever was in the field (the key the store has
        just turned down, say), wherever the caret was: otherwise the key already there would be
        the one found first, and the paste would seem to do nothing.
    */
    void insertTextAtCaret (const juce::String&) override;

    bool keyPressed (const juce::KeyPress&) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;
    void resized() override;
    void paintOverChildren (juce::Graphics&) override;

    static constexpr const char* mask = "XXXXX-XXXXX-XXXXX-XXXXX";

private:
    void reformat();
    void updateIndent();

    juce::Font keyFont { juce::FontOptions() };
    juce::Colour maskColour;
    bool reformatting = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KeyField)
};

//==============================================================================
/** The key panel: shown over the controls while the plug-in waits to be activated. In the style
    of the how-to, on the window's own panel. It cannot be closed: the plug-in does nothing until
    it is activated, but the settings menu stays usable above it.

    While it is showing it looks at the stored licence every couple of seconds, so that a key
    entered in another host is noticed here too.
*/
class ActivationPanel final : public juce::Component,
                              private juce::Timer
{
public:
    ActivationPanel (Skin&, std::shared_ptr<licensing::Activation>);
    ~ActivationPanel() override;

    void themeChanged();

    /** Puts the keyboard focus in the key field, if the panel is on screen. */
    void focusKeyField();

    /** As a click on Activate, or Return in the field. */
    void submit();

    bool isChecking() const noexcept                { return checking; }
    const juce::String& getStatus() const noexcept  { return status.getText(); }

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    static constexpr const char* keyFieldId = "licence-key";
    static constexpr const char* activateButtonId = "licence-activate";

private:
    void timerCallback() override;
    void showResult (const licensing::Result&);
    void setStatus (const juce::String&, bool isError);
    void setChecking (bool);
    void updateTimer();
    void applyTheme();

    Skin& skin;
    juce::SharedResourcePointer<FontLibrary> fonts;
    std::shared_ptr<licensing::Activation> activation;

    PanelText intro, status, privacy, support;
    KeyField keyField;
    PanelButton activateButton;

    bool checking = false, statusIsError = false;
    int ticks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ActivationPanel)
};

//==============================================================================
/** "Deactivate this computer": what it does, the key, and Deactivate or Cancel. Over the controls,
    like the key panel. The licence is deleted here only once the store has freed the key; if it
    cannot be reached, or says no, the reason is shown and the plug-in stays activated.
*/
class DeactivatePanel final : public juce::Component,
                              private juce::Timer
{
public:
    DeactivatePanel (Skin&, std::shared_ptr<licensing::Activation>);
    ~DeactivatePanel() override;

    /** Called when the panel should close: cancelled, or done. */
    std::function<void()> onClose;

    void themeChanged();

    /** Gets the panel ready to be shown: the current key, no message. */
    void reset();

    /** As a click on Deactivate. */
    void submit();

    /** As a click on Cancel (or Escape): does nothing while the request is out. */
    void cancel();

    bool isDeactivating() const noexcept            { return deactivating; }
    const juce::String& getStatus() const noexcept  { return status.getText(); }

    void paint (juce::Graphics&) override;
    void resized() override;

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    static constexpr const char* deactivateButtonId = "licence-deactivate";
    static constexpr const char* cancelButtonId = "licence-cancel";

private:
    void timerCallback() override;
    void setDeactivating (bool);
    void setStatus (const juce::String&, bool isError);
    void applyTheme();

    Skin& skin;
    std::shared_ptr<licensing::Activation> activation;

    PanelText explanation, keyText, status;
    PanelButton deactivateButton, cancelButton;

    bool deactivating = false, statusIsError = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DeactivatePanel)
};

} // namespace proref::ui
