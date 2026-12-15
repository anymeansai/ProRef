#include "ActivationPanel.h"

#include "licensing/LicenseConfig.h"
#include "licensing/LicenseKey.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    // Layout inside the panels, logical pixels (the panels cover the controls: 420 x 598 at 100 %)
    constexpr float marginX = 28.0f;            // as the window's own
    constexpr float headingCentreY = 28.0f;     // under the header's rule
    constexpr float lineSpacing = 1.45f;        // line height, in ems
    constexpr float narrowestColumn = 0.7f;     // of the full width: as far as wrapped lines are drawn in to even them out
    constexpr int columnWidth = 420;            // the text is set in a column this wide, centred in the window
    constexpr int textInset = 36;               // the text blocks are this much narrower than the column on each side
    constexpr int introTop = 112;
    constexpr int keyBoxWidth = 316;
    constexpr int keyBoxHeight = 46;
    constexpr float keyBoxRadius = 9.0f;
    constexpr TextStyle keyStyle { Face::dmMonoRegular, 17.0f, 0.02f };    // in every look: a key reads best in a monospaced face
    constexpr int fieldGap = 20;                // between the intro and the field, and the field and the button
    constexpr int buttonWidth = 172;
    constexpr int buttonHeight = 38;
    constexpr int buttonGap = 12;               // between Deactivate and Cancel
    constexpr int statusGap = 22;
    constexpr int statusLines = 6;              // room kept for the longest message (the store's text, cut to 200 characters, and the advice after it)
    constexpr int footerBottom = 30;            // from the bottom of the panel to the bottom of the support line
    constexpr int footerGap = 8;                // between the privacy line and the support line
    constexpr float spinnerSize = 11.0f;

    constexpr int spinnerInterval = 40;         // milliseconds between frames of the spinner
    constexpr int pollInterval = 2000;          // milliseconds between looks at the stored licence

    juce::String utf8 (const char* text)        { return juce::String::fromUTF8 (text); }

    /** Of the panel's two inks, the one that reads best on the accent. */
    juce::Colour inkOn (const Theme& theme, juce::Colour background)
    {
        const auto contrast = [background] (juce::Colour c)
        {
            return std::abs (c.getPerceivedBrightness() - background.getPerceivedBrightness());
        };

        return contrast (theme.ink) >= contrast (theme.switchThumb) ? theme.ink : theme.switchThumb;
    }

    /** Messages that went wrong: the look's warm red, towards the ink so that it reads as text. */
    juce::Colour errorColour (const Theme& theme)
    {
        return theme.error.interpolatedWith (theme.ink, 0.3f);
    }

    /** The window's own panel, under the whole panel and on up under the header. */
    void fillWindowPanel (juce::Component& panel, Skin& skin, juce::Graphics& g)
    {
        const auto* parent = panel.getParentComponent();
        const auto window = parent != nullptr ? panel.getLocalArea (parent, parent->getLocalBounds()) : panel.getLocalBounds();

        skin.fillPanel (g, window);
        skin.drawPanelEdge (g, window);
    }

    void announce (const juce::String& text)
    {
        if (text.isNotEmpty())
            juce::AccessibilityHandler::postAnnouncement (text, juce::AccessibilityHandler::AnnouncementPriority::high);
    }
}

//==============================================================================
PanelText::PanelText (Skin& skinToUse, TextRole roleToUse)
    : skin (skinToUse), role (roleToUse), colour (skinToUse.getTheme().ink)
{
    setInterceptsMouseClicks (false, false);
}

void PanelText::setText (const juce::String& newText)
{
    if (newText == text)
        return;

    text = newText;
    setTitle (text);
    laidOut = false;
    repaint();
}

void PanelText::setColour (juce::Colour newColour)
{
    colour = newColour;
    repaint();
}

void PanelText::themeChanged()
{
    laidOut = false;
    repaint();
}

void PanelText::setPointSize (float newSize)
{
    pointSize = newSize;
    laidOut = false;
    repaint();
}

void PanelText::setStyle (const TextStyle& newStyle)
{
    style = newStyle;
    laidOut = false;
    repaint();
}

juce::Font PanelText::getFont() const
{
    if (style.has_value())
        return fonts->createFont (*style);

    const auto& type = skin.getType (role);
    return pointSize > 0.0f ? type.font.withPointHeight (pointSize) : type.font;
}

void PanelText::layOut()
{
    if (laidOut)
        return;

    laidOut = true;
    glyphs.clear();
    laidOutHeight = 0.0f;

    if (text.isEmpty() || getWidth() <= 0)
        return;

    const auto& type = skin.getType (role);
    const auto font = getFont();
    const auto size = style.has_value() ? style->size : pointSize > 0.0f ? pointSize : type.size;
    auto capHeight = type.capHeight * size / juce::jmax (1.0f, type.size);

    if (style.has_value())
    {
        juce::GlyphArrangement capital;
        capital.addLineOfText (font, "H", 0.0f, 0.0f);
        capHeight = capital.getBoundingBox (0, 1, true).getHeight();
    }

    const auto lineHeight = std::round (size * lineSpacing);
    const auto fullWidth = static_cast<float> (getWidth());

    // Text that takes more than one line is set in a narrower column, as narrow as still gives
    // that many lines, so that they come out more equally long and none ends in a word on its own.
    const auto lines = countLines (font, fullWidth);
    auto width = fullWidth;

    if (lines > 1)
    {
        auto tooNarrow = fullWidth * narrowestColumn;

        while (width - tooNarrow > 0.5f)
        {
            const auto middle = (width + tooNarrow) * 0.5f;
            (countLines (font, middle) > lines ? tooNarrow : width) = middle;
        }
    }

    glyphs.addJustifiedText (font, text, (fullWidth - width) * 0.5f, 0.0f, width,
                             juce::Justification::horizontallyCentred, lineHeight - font.getHeight());

    // Each line's capitals are centred in a line's height; the first line starts at the top.
    glyphs.moveRangeOfGlyphs (0, -1, 0.0f, (lineHeight + capHeight) * 0.5f);
    laidOutHeight = lineHeight * static_cast<float> (lines);
}

int PanelText::countLines (const juce::Font& font, float width) const
{
    juce::GlyphArrangement trial;
    trial.addJustifiedText (font, text, 0.0f, 0.0f, width, juce::Justification::left);

    auto lines = 0;
    auto lastBaseline = -1.0e9f;

    for (const auto& glyph : trial)
    {
        if (glyph.getBaselineY() > lastBaseline + 0.5f)
        {
            lastBaseline = glyph.getBaselineY();
            ++lines;
        }
    }

    return lines;
}

float PanelText::getTextHeight()
{
    layOut();
    return laidOutHeight;
}

void PanelText::resized()
{
    laidOut = false;
}

void PanelText::paint (juce::Graphics& g)
{
    layOut();
    g.setColour (colour);
    glyphs.draw (g);
}

std::unique_ptr<juce::AccessibilityHandler> PanelText::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::staticText);
}

//==============================================================================
PanelButton::PanelButton (Skin& skinToUse, const juce::String& captionToUse, bool isPrimary)
    : juce::Button (captionToUse), skin (skinToUse), caption (captionToUse), primary (isPrimary)
{
    setWantsKeyboardFocus (true);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void PanelButton::setBusy (bool isBusy, const juce::String& captionWhileBusy)
{
    busy = isBusy;
    busyCaption = captionWhileBusy;
    spinnerAngle = 0.0f;
    repaint();
}

void PanelButton::advanceSpinner()
{
    spinnerAngle = std::fmod (spinnerAngle + juce::MathConstants<float>::twoPi * 0.06f, juce::MathConstants<float>::twoPi);
    repaint();
}

void PanelButton::paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown)
{
    const auto& theme = skin.getTheme();
    const auto line = Skin::snapToPixels (g, 1.0f);
    const auto bounds = getLocalBounds().toFloat().reduced (3.0f);     // room for the focus ring
    const auto radius = bounds.getHeight() * 0.5f;
    const auto pressable = isEnabled() && ! busy;
    const auto highlighted = pressable && shouldDrawButtonAsHighlighted;
    const auto down = pressable && shouldDrawButtonAsDown;

    juce::Colour ink;

    if (primary)
    {
        const auto accent = skin.getAccent();
        auto fill = accent;

        if (down)
            fill = accent.withMultipliedAlpha (0.8f);
        else if (highlighted)
            fill = accent.interpolatedWith (theme.switchThumb, 0.12f);

        g.setColour (fill);
        g.fillRoundedRectangle (bounds, radius);
        ink = inkOn (theme, accent);
    }
    else
    {
        if (highlighted || down)
        {
            g.setColour (theme.ink.withAlpha (down ? 0.09f : 0.05f));
            g.fillRoundedRectangle (bounds, radius);
        }

        g.setColour (theme.soft.withAlpha (0.7f));
        g.drawRoundedRectangle (bounds.reduced (line * 0.5f), radius - line * 0.5f, line);
        ink = theme.ink;
    }

    if (! isEnabled() && ! busy)
        ink = ink.withMultipliedAlpha (0.5f);

    const auto shown = busy && busyCaption.isNotEmpty() ? busyCaption : caption;
    const auto centre = bounds.getCentre();

    if (busy)
    {
        // A short arc going round, before the caption.
        const auto textWidth = skin.getTextWidth (TextRole::label, shown);
        const auto gap = 8.0f;
        const auto left = centre.x - (spinnerSize + gap + textWidth) * 0.5f;
        const auto spinner = juce::Rectangle<float> (spinnerSize, spinnerSize).withCentre ({ left + spinnerSize * 0.5f, centre.y });

        juce::Path arc;
        arc.addCentredArc (spinner.getCentreX(), spinner.getCentreY(), spinnerSize * 0.5f, spinnerSize * 0.5f,
                           spinnerAngle, 0.0f, juce::MathConstants<float>::pi * 1.4f, true);

        g.setColour (ink.withMultipliedAlpha (0.25f));
        g.drawEllipse (spinner, 1.5f);
        g.setColour (ink);
        g.strokePath (arc, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        skin.drawText (g, TextRole::label, shown, left + spinnerSize + gap, centre.y, juce::Justification::left, ink);
    }
    else
    {
        skin.drawText (g, TextRole::label, shown, centre.x, centre.y, juce::Justification::horizontallyCentred, ink);
    }

    if (focusFromKeyboard && hasKeyboardFocus (false))
    {
        g.setColour (theme.ink.withAlpha (0.45f));
        g.drawRoundedRectangle (bounds.expanded (2.5f), radius + 2.5f, 1.25f);
    }
}

void PanelButton::focusGained (FocusChangeType cause)
{
    focusFromKeyboard = cause != focusChangedByMouseClick;
    juce::Button::focusGained (cause);
}

void PanelButton::focusLost (FocusChangeType cause)
{
    focusFromKeyboard = false;
    juce::Button::focusLost (cause);
}

//==============================================================================
KeyField::KeyField()
{
    setMultiLine (false);
    setReturnKeyStartsNewLine (false);
    setScrollbarsShown (false);
    setCaretVisible (true);
    setPopupMenuEnabled (true);             // paste with the mouse, too
    setJustification (juce::Justification::centredLeft);     // from where a whole key is centred: see updateIndent()
    setIndents (0, 0);
    setBorder ({});
    setSelectAllWhenFocused (false);

    setTitle ("Licence key");
    setDescription ("The key from your purchase email: four groups of five letters and digits.");

    onTextChange = [this] { reformat(); };
}

juce::String KeyField::getKey() const
{
    return licensing::keyFromText (getText());
}

void KeyField::insertTextAtCaret (const juce::String& textToInsert)
{
    if (! isReadOnly())
    {
        if (const auto pasted = licensing::keyFromText (textToInsert); licensing::checkKey (pasted) == licensing::KeyProblem::none)
        {
            setHighlightedRegion ({ 0, getTotalNumChars() });
            juce::TextEditor::insertTextAtCaret (licensing::formatKey (pasted));
            return;
        }
    }

    juce::TextEditor::insertTextAtCaret (textToInsert);
}

bool KeyField::keyPressed (const juce::KeyPress& key)
{
    // A dash is put in and taken out with the characters around it: deleting next to one
    // deletes the character beyond it.
    if (! isReadOnly() && getHighlightedRegion().isEmpty())
    {
        const auto text = getText();
        const auto position = getCaretPosition();

        if (key.isKeyCode (juce::KeyPress::backspaceKey) && position > 0 && text[position - 1] == '-')
            moveCaretLeft (false, false);
        else if (key.isKeyCode (juce::KeyPress::deleteKey) && position < text.length() && text[position] == '-')
            moveCaretRight (false, false);
    }

    return juce::TextEditor::keyPressed (key);
}

void KeyField::reformat()
{
    if (reformatting)
        return;

    const auto raw = getText();
    const auto key = licensing::keyFromText (raw);
    const auto formatted = licensing::formatKey (key);

    if (formatted == raw)
        return;

    // The caret stays after the same character of the key (or goes to the end, if the key was
    // picked out of a longer text that was pasted).
    auto position = formatted.length();

    if (licensing::normaliseKey (raw).startsWith (key))
    {
        const auto before = juce::jmin (licensing::normaliseKey (raw.substring (0, getCaretPosition())).length(), key.length());
        position = before + (before > 0 ? (before - 1) / licensing::keyGroupLength : 0);
    }

    const juce::ScopedValueSetter<bool> guard (reformatting, true);
    setText (formatted, false);
    setCaretPosition (position);
}

void KeyField::setKeyFont (const juce::Font& font)
{
    keyFont = font;
    setFont (font);
    applyFontToAllText (font);
    updateIndent();
    repaint();
}

void KeyField::setMaskColour (juce::Colour colour)
{
    maskColour = colour;
    repaint();
}

void KeyField::updateIndent()
{
    const auto maskWidth = juce::GlyphArrangement::getStringWidth (keyFont, mask) - keyFont.getExtraKerningFactor() * keyFont.getHeight();
    setIndents (juce::jmax (0, juce::roundToInt ((static_cast<float> (getWidth()) - maskWidth) * 0.5f)), 0);
}

void KeyField::resized()
{
    juce::TextEditor::resized();
    updateIndent();
}

void KeyField::paintOverChildren (juce::Graphics& g)
{
    juce::TextEditor::paintOverChildren (g);

    // The rest of the key, still to be typed.
    const auto typed = getTotalNumChars();
    const auto rest = juce::String (mask).substring (typed);

    if (rest.isEmpty() || maskColour.isTransparent())
        return;

    const auto end = getCaretRectangleForCharIndex (typed);

    g.setColour (maskColour);
    g.setFont (keyFont);
    g.drawSingleLineText (rest, end.getX(), juce::roundToInt (static_cast<float> (end.getY()) + keyFont.getAscent()));
}

void KeyField::focusGained (FocusChangeType cause)
{
    juce::TextEditor::focusGained (cause);

    if (auto* parent = getParentComponent())
        parent->repaint();      // its box shows the focus
}

void KeyField::focusLost (FocusChangeType cause)
{
    juce::TextEditor::focusLost (cause);

    if (auto* parent = getParentComponent())
        parent->repaint();
}

//==============================================================================
ActivationPanel::ActivationPanel (Skin& skinToUse, std::shared_ptr<licensing::Activation> activationToUse)
    : skin (skinToUse),
      activation (std::move (activationToUse)),
      intro (skinToUse, TextRole::help),
      status (skinToUse, TextRole::help),
      privacy (skinToUse, TextRole::tooltip),
      support (skinToUse, TextRole::tooltip),
      activateButton (skinToUse, "ACTIVATE", true)
{
    setOpaque (true);
    setTitle (utf8 ("Activate ProRef"));
    setDescription ("Enter the licence key from your purchase email.");

    intro.setText ("Enter the licence key from your purchase email.");
    privacy.setText ("Activating sends your key, an anonymous ID for this computer and the product ID.");
    support.setText (juce::String ("Need help? ") + licensing::config::supportEmail);

    keyField.setComponentID (keyFieldId);
    keyField.onReturnKey = [this] { submit(); };

    activateButton.setComponentID (activateButtonId);
    activateButton.setTitle ("Activate");
    activateButton.setHelpText ("Send the key to the store to activate this computer.");
    activateButton.onClick = [this] { submit(); };

    for (auto* c : std::initializer_list<juce::Component*> { &intro, &keyField, &activateButton, &status, &privacy, &support })
        addAndMakeVisible (c);

    // Tab goes from the field to the button.
    keyField.setExplicitFocusOrder (1);
    activateButton.setExplicitFocusOrder (2);

    applyTheme();
}

ActivationPanel::~ActivationPanel()
{
    stopTimer();
}

void ActivationPanel::applyTheme()
{
    const auto& theme = skin.getTheme();

    intro.setColour (theme.ink);
    privacy.setColour (theme.soft);
    support.setColour (theme.soft);
    status.setColour (statusIsError ? errorColour (theme) : theme.soft);

    keyField.setKeyFont (fonts->createFont (keyStyle));
    keyField.applyColourToAllText (theme.ink);
    keyField.setMaskColour (theme.soft.withAlpha (0.4f));
}

void ActivationPanel::themeChanged()
{
    applyTheme();

    for (auto* text : { &intro, &status, &privacy, &support })
        text->themeChanged();

    resized();
    repaint();
}

void ActivationPanel::focusKeyField()
{
    if (keyField.isShowing() && ! keyField.hasKeyboardFocus (false))
        keyField.grabKeyboardFocus();
}

void ActivationPanel::submit()
{
    if (checking || activation == nullptr)
        return;

    if (keyField.getKey().isEmpty())
    {
        setStatus ("Type or paste your licence key first.", false);
        focusKeyField();
        return;
    }

    const juce::Component::SafePointer<ActivationPanel> safeThis (this);

    const auto immediate = activation->activate (keyField.getKey(), [safeThis] (const licensing::Result& result)
    {
        if (auto* panel = safeThis.getComponent())
            panel->showResult (result);
    });

    if (immediate.has_value())
    {
        showResult (*immediate);
        return;
    }

    setChecking (true);
    setStatus (utf8 ("Checking your key\xe2\x80\xa6"), false);
}

void ActivationPanel::showResult (const licensing::Result& result)
{
    setChecking (false);

    if (result.succeeded())
    {
        // The editor takes the panel away: it is told that the plug-in is activated.
        keyField.clear();
        setStatus ({}, false);
        return;
    }

    setStatus (result.message, true);
    focusKeyField();
}

void ActivationPanel::setStatus (const juce::String& text, bool isError)
{
    statusIsError = isError;
    status.setText (text);
    status.setColour (isError ? errorColour (skin.getTheme()) : skin.getTheme().soft);

    if (isError)
        announce (text);
}

void ActivationPanel::setChecking (bool isChecking)
{
    checking = isChecking;
    activateButton.setBusy (checking, "CHECKING");
    activateButton.setEnabled (! checking);
    activateButton.setTitle (checking ? "Checking" : "Activate");
    keyField.setReadOnly (checking);
    updateTimer();
}

void ActivationPanel::updateTimer()
{
    if (! isVisible())
        stopTimer();
    else
        startTimer (checking ? spinnerInterval : pollInterval);
}

void ActivationPanel::visibilityChanged()
{
    updateTimer();

    if (isVisible())
        focusKeyField();
}

void ActivationPanel::timerCallback()
{
    if (checking)
    {
        activateButton.advanceSpinner();

        if (++ticks % (pollInterval / spinnerInterval) != 0)
            return;
    }

    // Activated in another host? Then the editor is told, and takes this panel away.
    if (activation != nullptr)
        activation->refreshIfChanged();
}

void ActivationPanel::resized()
{
    const auto width = getWidth();
    const auto textWidth = juce::jmin (width, columnWidth) - 2 * textInset;
    const auto textLeft = (width - textWidth) / 2;

    intro.setBounds (textLeft, introTop, textWidth, 1);
    intro.setSize (textWidth, juce::roundToInt (intro.getTextHeight()));

    const auto box = juce::Rectangle<int> (keyBoxWidth, keyBoxHeight)
                         .withCentre ({ width / 2, 0 })
                         .withY (intro.getBottom() + fieldGap);
    keyField.setBounds (box.reduced (12, 2));

    activateButton.setBounds (juce::Rectangle<int> (buttonWidth, buttonHeight)
                                  .withCentre ({ width / 2, 0 })
                                  .withY (box.getBottom() + fieldGap));

    const auto lineHeight = juce::roundToInt (skin.getType (TextRole::help).size * lineSpacing);
    status.setBounds (textLeft, activateButton.getBottom() + statusGap, textWidth, lineHeight * statusLines);

    const auto footerLine = juce::roundToInt (skin.getType (TextRole::tooltip).size * lineSpacing);
    support.setBounds (textLeft, getHeight() - footerBottom - footerLine, textWidth, footerLine);

    privacy.setBounds (textLeft, 0, textWidth, 1);
    const auto privacyHeight = juce::roundToInt (privacy.getTextHeight());
    privacy.setBounds (textLeft, support.getY() - footerGap - privacyHeight, textWidth, privacyHeight);
}

void ActivationPanel::paint (juce::Graphics& g)
{
    const auto& theme = skin.getTheme();

    fillWindowPanel (*this, skin, g);

    skin.drawText (g, TextRole::helpTitle, utf8 ("ACTIVATE PROREF"), marginX, headingCentreY,
                   juce::Justification::left, theme.soft);

    // The key field's box.
    const auto box = keyField.getBounds().expanded (12, 2).toFloat();
    const auto focused = keyField.hasKeyboardFocus (false);
    const auto line = Skin::snapToPixels (g, focused ? 1.5f : 1.0f);

    g.setColour (theme.ink.withAlpha (0.05f));
    g.fillRoundedRectangle (box, keyBoxRadius);
    g.setColour (focused ? skin.getAccent() : theme.soft.withAlpha (0.55f));
    g.drawRoundedRectangle (box.reduced (line * 0.5f), keyBoxRadius - line * 0.5f, line);
}

std::unique_ptr<juce::AccessibilityHandler> ActivationPanel::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::group);
}

//==============================================================================
DeactivatePanel::DeactivatePanel (Skin& skinToUse, std::shared_ptr<licensing::Activation> activationToUse)
    : skin (skinToUse),
      activation (std::move (activationToUse)),
      explanation (skinToUse, TextRole::help),
      keyText (skinToUse, TextRole::readout),
      status (skinToUse, TextRole::help),
      deactivateButton (skinToUse, "DEACTIVATE", true),
      cancelButton (skinToUse, "CANCEL", false)
{
    setOpaque (true);
    setTitle ("Deactivate this computer");

    explanation.setText (utf8 ("Deactivating frees your licence key for another computer, "
                               "and locks ProRef here until it is activated again."));
    setDescription (explanation.getText());

    keyText.setStyle ({ Face::dmMonoRegular, 15.0f, 0.02f });

    deactivateButton.setComponentID (deactivateButtonId);
    deactivateButton.setTitle ("Deactivate");
    deactivateButton.setHelpText ("Free the key from this computer.");
    deactivateButton.onClick = [this] { submit(); };

    cancelButton.setComponentID (cancelButtonId);
    cancelButton.setTitle ("Cancel");
    cancelButton.setHelpText (utf8 ("Keep ProRef activated on this computer."));
    cancelButton.onClick = [this] { cancel(); };

    for (auto* c : std::initializer_list<juce::Component*> { &explanation, &keyText, &deactivateButton, &cancelButton, &status })
        addAndMakeVisible (c);

    deactivateButton.setExplicitFocusOrder (1);
    cancelButton.setExplicitFocusOrder (2);

    applyTheme();
}

DeactivatePanel::~DeactivatePanel()
{
    stopTimer();
}

void DeactivatePanel::applyTheme()
{
    const auto& theme = skin.getTheme();

    explanation.setColour (theme.ink);
    keyText.setColour (theme.soft);
    status.setColour (statusIsError ? errorColour (theme) : theme.soft);
}

void DeactivatePanel::themeChanged()
{
    applyTheme();

    for (auto* text : { &explanation, &keyText, &status })
        text->themeChanged();

    resized();
    repaint();
}

void DeactivatePanel::reset()
{
    if (! deactivating)
        setStatus ({}, false);

    keyText.setText (activation != nullptr ? licensing::formatKey (activation->getKey()) : juce::String());
}

void DeactivatePanel::submit()
{
    if (deactivating || activation == nullptr)
        return;

    const juce::Component::SafePointer<DeactivatePanel> safeThis (this);

    const auto finished = [safeThis] (const licensing::Result& result)
    {
        if (auto* panel = safeThis.getComponent())
        {
            panel->setDeactivating (false);

            if (result.succeeded())
            {
                panel->setStatus ({}, false);

                if (panel->onClose != nullptr)
                    panel->onClose();
            }
            else
            {
                panel->setStatus (result.message, true);
            }
        }
    };

    if (const auto immediate = activation->deactivate (finished); immediate.has_value())
    {
        finished (*immediate);
        return;
    }

    setStatus ({}, false);
    setDeactivating (true);
}

void DeactivatePanel::cancel()
{
    if (! deactivating && onClose != nullptr)
        onClose();
}

void DeactivatePanel::setDeactivating (bool isDeactivating)
{
    deactivating = isDeactivating;
    deactivateButton.setBusy (deactivating, "DEACTIVATING");
    deactivateButton.setEnabled (! deactivating);
    deactivateButton.setTitle (deactivating ? "Deactivating" : "Deactivate");
    cancelButton.setEnabled (! deactivating);

    if (deactivating)
        startTimer (spinnerInterval);
    else
        stopTimer();
}

void DeactivatePanel::setStatus (const juce::String& text, bool isError)
{
    statusIsError = isError;
    status.setText (text);
    status.setColour (isError ? errorColour (skin.getTheme()) : skin.getTheme().soft);

    if (isError)
        announce (text);
}

void DeactivatePanel::timerCallback()
{
    deactivateButton.advanceSpinner();
}

void DeactivatePanel::resized()
{
    const auto width = getWidth();
    const auto textWidth = juce::jmin (width, columnWidth) - 2 * textInset;
    const auto textLeft = (width - textWidth) / 2;

    explanation.setBounds (textLeft, introTop, textWidth, 1);
    explanation.setSize (textWidth, juce::roundToInt (explanation.getTextHeight()));

    const auto keyLine = juce::roundToInt (15.0f * lineSpacing);
    keyText.setBounds (textLeft, explanation.getBottom() + 14, textWidth, keyLine);

    const auto buttonsWidth = 2 * buttonWidth - 24 + buttonGap;     // two slightly narrower buttons side by side
    const auto left = (width - buttonsWidth) / 2;
    const auto top = keyText.getBottom() + fieldGap + 4;

    deactivateButton.setBounds (left, top, buttonWidth - 12, buttonHeight);
    cancelButton.setBounds (deactivateButton.getRight() + buttonGap, top, buttonWidth - 12, buttonHeight);

    const auto lineHeight = juce::roundToInt (skin.getType (TextRole::help).size * lineSpacing);
    status.setBounds (textLeft, deactivateButton.getBottom() + statusGap, textWidth, lineHeight * statusLines);
}

void DeactivatePanel::paint (juce::Graphics& g)
{
    fillWindowPanel (*this, skin, g);

    skin.drawText (g, TextRole::helpTitle, "DEACTIVATE THIS COMPUTER", marginX, headingCentreY,
                   juce::Justification::left, skin.getTheme().soft);
}

std::unique_ptr<juce::AccessibilityHandler> DeactivatePanel::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::group);
}

} // namespace proref::ui
