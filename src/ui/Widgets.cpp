#include "Widgets.h"

#include <cmath>

namespace proref::ui
{

//==============================================================================
juce::Rectangle<float> ScreenFrame::paintBehind (juce::Graphics& g, juce::Rectangle<int> bounds)
{
    const auto glass = glassOf (bounds).toFloat();

    ember::bezel (g, bounds.toFloat());
    ember::glass (g, glass);
    return glass;
}

void ScreenFrame::paintOver (juce::Graphics& g, juce::Rectangle<int> bounds)
{
    const auto glass = glassOf (bounds);
    const auto scale = ember::pixelScale (g);

    if (overlay.isNull() || overlayWidth != glass.getWidth() || overlayHeight != glass.getHeight()
        || std::abs (overlayScale - scale) > 0.001f)
    {
        overlayWidth = glass.getWidth();
        overlayHeight = glass.getHeight();
        overlayScale = scale;
        overlay = ember::glassOverlay (overlayWidth, overlayHeight, scale);
    }

    ember::drawScaled (g, overlay, glass.toFloat());
}

//==============================================================================
FocusButton::FocusButton (const juce::String& name)
    : juce::Button (name)
{
    setTitle (name);
    setWantsKeyboardFocus (true);
}

void FocusButton::focusGained (FocusChangeType cause)
{
    focusFromKeyboard = cause != focusChangedByMouseClick;
    juce::Button::focusGained (cause);
}

void FocusButton::focusLost (FocusChangeType cause)
{
    focusFromKeyboard = false;
    juce::Button::focusLost (cause);
}

void FocusButton::paintFocus (juce::Graphics& g, juce::Rectangle<float> around, float radius) const
{
    if (! showsFocus())
        return;

    g.setColour (ember::col::ink.withAlpha (0.5f));
    g.drawRoundedRectangle (around.expanded (2.0f), radius + 2.0f, 1.25f);
}

//==============================================================================
KeyButton::KeyButton (Skin& skinToUse, const juce::String& captionText)
    : FocusButton (captionText), skin (skinToUse), caption (captionText)
{
}

void KeyButton::setCaption (const juce::String& newCaption)
{
    if (caption != newCaption)
    {
        caption = newCaption;
        repaint();
    }
}

void KeyButton::setMark (Mark newMark)
{
    if (mark != newMark)
    {
        mark = newMark;
        repaint();
    }
}

void KeyButton::setHasLamp (bool shouldHaveLamp)
{
    lamp = shouldHaveLamp;
    repaint();
}

void KeyButton::setDimmed (bool shouldBeDimmed)
{
    if (dimmed != shouldBeDimmed)
    {
        dimmed = shouldBeDimmed;
        repaint();
    }
}

void KeyButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto key = getLocalBounds().reduced (ember::keyMargin).toFloat();
    const ember::KeyState state { getToggleState(), highlighted && isEnabled(), down };

    ember::key (g, key, state);

    auto colour = ember::keyTextColour (state);

    if (dimmed && ! state.on)
        colour = ember::col::tick.interpolatedWith (ember::col::keyText, state.hot ? 0.6f : 0.0f);

    if (! isEnabled())
        colour = colour.withMultipliedAlpha (0.45f);

    const auto pressed = state.on || state.down;
    const auto centre = key.getCentre().translated (0.0f, pressed ? 1.0f : 0.0f);
    auto textCentreX = centre.x;

    if (lamp)
    {
        ember::lamp (g, { key.getX() + 13.0f, centre.y }, state.on);
        textCentreX += 6.0f;
    }

    if (mark != Mark::none)
    {
        const auto markX = caption.isEmpty() ? centre.x : key.getX() + 15.0f;
        juce::Path shape;

        if (mark == Mark::play)
        {
            shape.addTriangle (markX - 4.0f, centre.y - 5.5f, markX - 4.0f, centre.y + 5.5f, markX + 5.5f, centre.y);
        }
        else if (mark == Mark::pause)
        {
            shape.addRectangle (markX - 4.5f, centre.y - 5.0f, 3.2f, 10.0f);
            shape.addRectangle (markX + 1.3f, centre.y - 5.0f, 3.2f, 10.0f);
        }

        g.setColour (colour);

        if (mark == Mark::clear)
            ember::icon (g, ember::Icon::close, juce::Rectangle<float> (14.0f, 14.0f).withCentre ({ markX, centre.y }), 1.6f);
        else
            g.fillPath (shape);

        if (caption.isNotEmpty())
            textCentreX += 8.0f;
    }

    if (caption.isNotEmpty())
        skin.drawText (g, TextRole::label, caption, textCentreX, centre.y, juce::Justification::horizontallyCentred, colour);

    paintFocus (g, key, 6.0f);
}

//==============================================================================
SoftKey::SoftKey (Skin& skinToUse, const juce::String& caption)
    : FocusButton (caption), skin (skinToUse)
{
}

void SoftKey::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto bounds = getLocalBounds().toFloat().reduced (1.0f);
    const ember::KeyState state { getToggleState(), highlighted && isEnabled(), down };

    ember::softKey (g, bounds, state);
    skin.drawText (g, TextRole::menuHeader, getName(), bounds.getCentreX(), bounds.getCentreY(),
                   juce::Justification::horizontallyCentred,
                   ember::softKeyTextColour (state).withMultipliedAlpha (isEnabled() ? 1.0f : 0.45f));
    paintFocus (g, bounds, 4.0f);
}

//==============================================================================
class Segmented::Segment final : public FocusButton
{
public:
    Segment (Skin& skinToUse, const juce::String& caption)
        : FocusButton (caption), skin (skinToUse)
    {
        setClickingTogglesState (false);
    }

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto bounds = getLocalBounds().toFloat();
        const auto on = getToggleState();

        if (on)
            ember::wellSegment (g, bounds.reduced (0.5f, 0.5f));

        auto colour = on ? ember::col::lit
                         : (highlighted || down) && isEnabled() ? ember::col::ink : ember::col::keyText;

        if (! isEnabled())
            colour = colour.withMultipliedAlpha (0.45f);

        skin.drawText (g, TextRole::label, getName(), bounds.getCentreX(), bounds.getCentreY(),
                       juce::Justification::horizontallyCentred, colour);
        paintFocus (g, bounds.reduced (2.0f), 4.0f);
    }

    float idealWidth() const    { return skin.getTextWidth (TextRole::label, getName()) + 18.0f; }

private:
    Skin& skin;
};

Segmented::Segmented (Skin& skinToUse, const juce::String& title, const juce::StringArray& captions, const juce::StringArray& descriptions)
    : skin (skinToUse)
{
    setTitle (title);
    setFocusContainerType (FocusContainerType::focusContainer);

    for (int i = 0; i < captions.size(); ++i)
    {
        auto* segment = segments.add (new Segment (skin, captions[i]));
        segment->setTitle (title + ": " + captions[i]);

        if (i < descriptions.size())
        {
            segment->setTooltip (descriptions[i]);
            segment->setHelpText (descriptions[i]);
        }

        segment->setToggleState (i == selected, juce::dontSendNotification);
        segment->onClick = [this, i]
        {
            if (i != selected)
            {
                setSelected (i);

                if (onChoose != nullptr)
                    onChoose (i);
            }
        };

        addAndMakeVisible (segment);
    }
}

Segmented::~Segmented() = default;

void Segmented::setSelected (int index)
{
    selected = juce::jlimit (0, juce::jmax (0, segments.size() - 1), index);

    for (int i = 0; i < segments.size(); ++i)
        segments[i]->setToggleState (i == selected, juce::dontSendNotification);
}

juce::Button* Segmented::getSegment (int index) const
{
    return segments[index];
}

void Segmented::paint (juce::Graphics& g)
{
    ember::well (g, getLocalBounds().toFloat());
}

void Segmented::resized()
{
    // Each option as wide as its caption asks, scaled so that together they fill the well.
    const auto inner = getLocalBounds().reduced (3);
    auto total = 0.0f;

    for (auto* segment : segments)
        total += segment->idealWidth();

    auto x = static_cast<float> (inner.getX());

    for (auto* segment : segments)
    {
        const auto width = static_cast<float> (inner.getWidth()) * segment->idealWidth() / juce::jmax (1.0f, total);
        const auto left = juce::roundToInt (x);
        const auto right = juce::roundToInt (x + width);

        segment->setBounds (left, inner.getY(), right - left, inner.getHeight());
        x += width;
    }
}

//==============================================================================
class ABSwitch::Side final : public FocusButton
{
public:
    Side (Skin& skinToUse, const juce::String& letterToShow, const juce::String& captionToShow, bool isReference)
        : FocusButton (letterToShow), skin (skinToUse), letter (letterToShow), caption (captionToShow), reference (isReference)
    {
    }

    void setCaption (const juce::String& newCaption)
    {
        if (caption != newCaption)
        {
            caption = newCaption;
            repaint();
        }
    }

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto bounds = getLocalBounds().toFloat();
        const auto on = getToggleState();

        if (on)
            ember::wellSegment (g, bounds.reduced (0.5f), 6.0f);

        // B is lit in the ember, A in white: the colours the two have on every screen.
        const auto lit = reference ? ember::col::glow : ember::col::hot;
        auto letterColour = on ? lit : (highlighted || down) ? ember::col::keyText : ember::col::tick;
        auto captionColour = on ? ember::col::ink : (highlighted || down) ? ember::col::keyText : ember::col::inkFaint;

        if (! isEnabled())
        {
            letterColour = letterColour.withMultipliedAlpha (0.45f);
            captionColour = captionColour.withMultipliedAlpha (0.45f);
        }

        const auto letterX = bounds.getX() + 22.0f;
        const auto centreY = bounds.getCentreY();

        if (on && isEnabled())
            ember::glowText (g, skin.getType (TextRole::valueLarge).font, letter, letterX,
                             centreY + skin.getType (TextRole::valueLarge).capHeight * 0.5f, ember::Align::centre,
                             letterColour, lit.withAlpha (0.55f), 6);
        else
            skin.drawText (g, TextRole::valueLarge, letter, letterX, centreY, juce::Justification::horizontallyCentred, letterColour);

        // The caption, shortened to fit.
        const auto room = bounds.getRight() - 10.0f - (letterX + 16.0f);
        auto shown = caption;

        if (skin.getTextWidth (TextRole::label, shown) > room)
        {
            while (shown.length() > 1 && skin.getTextWidth (TextRole::label, shown + "...") > room)
                shown = shown.dropLastCharacters (1);

            shown = shown.trimEnd() + "...";
        }

        skin.drawText (g, TextRole::label, shown, letterX + 16.0f, centreY, juce::Justification::left, captionColour);
        paintFocus (g, bounds.reduced (2.0f), 5.0f);
    }

private:
    Skin& skin;
    juce::String letter, caption;
    bool reference;
};

ABSwitch::ABSwitch (Skin& skinToUse)
    : skin (skinToUse)
{
    setTitle ("A/B");
    setFocusContainerType (FocusContainerType::focusContainer);

    a = std::make_unique<Side> (skin, "A", "MY MIX", false);
    b = std::make_unique<Side> (skin, "B", "NO REFERENCE", true);

    a->setTitle ("A: my mix");
    b->setTitle ("B: the reference");
    a->setTooltip ("Hear your mix. Key: A");
    b->setTooltip ("Hear the reference at your mix's loudness. Key: B");
    a->setHelpText (a->getTooltip());
    b->setHelpText (b->getTooltip());

    a->setToggleState (true, juce::dontSendNotification);

    a->onClick = [this] { if (listeningToB) { setListeningToB (false); if (onChoose != nullptr) onChoose (false); } };
    b->onClick = [this] { if (! listeningToB) { setListeningToB (true); if (onChoose != nullptr) onChoose (true); } };

    addAndMakeVisible (*a);
    addAndMakeVisible (*b);
}

ABSwitch::~ABSwitch() = default;

void ABSwitch::setListeningToB (bool shouldListenToB)
{
    listeningToB = shouldListenToB;
    a->setToggleState (! listeningToB, juce::dontSendNotification);
    b->setToggleState (listeningToB, juce::dontSendNotification);
}

void ABSwitch::setReferenceName (const juce::String& name)
{
    b->setCaption (name.isEmpty() ? juce::String ("NO REFERENCE") : name.toUpperCase());
}

juce::Button& ABSwitch::getA()    { return *a; }
juce::Button& ABSwitch::getB()    { return *b; }

void ABSwitch::paint (juce::Graphics& g)
{
    ember::well (g, getLocalBounds().toFloat(), 9.0f);
}

void ABSwitch::resized()
{
    const auto inner = getLocalBounds().reduced (4);
    const auto aWidth = juce::roundToInt (static_cast<float> (inner.getWidth()) * 0.4f);

    a->setBounds (inner.withWidth (aWidth));
    b->setBounds (inner.withTrimmedLeft (aWidth));
}

//==============================================================================
juce::String formatLevel (double value, int decimals)
{
    if (! std::isfinite (value) || value < -200.0)
        return "--";

    return ember::withMinus (juce::String (value, decimals));
}

juce::String formatSigned (double value, int decimals)
{
    if (! std::isfinite (value))
        return "--";

    const auto text = juce::String (value, decimals);
    const auto isZero = std::abs (value) < 0.5 * std::pow (10.0, -decimals);

    if (isZero)
        return juce::String (0.0, decimals);

    return value > 0.0 ? "+" + text : ember::withMinus (text);
}

juce::String formatTime (double seconds, bool tenths)
{
    seconds = juce::jmax (0.0, seconds);

    if (tenths)
    {
        const auto total = juce::roundToInt (seconds * 10.0);
        return juce::String (total / 600) + ":" + juce::String ((total / 10) % 60).paddedLeft ('0', 2) + "." + juce::String (total % 10);
    }

    const auto total = juce::roundToInt (std::floor (seconds));
    return juce::String (total / 60) + ":" + juce::String (total % 60).paddedLeft ('0', 2);
}

juce::String formatFrequency (double hertz)
{
    if (hertz < 1000.0)
        return juce::String (juce::roundToInt (hertz)) + " Hz";

    return juce::String (hertz / 1000.0, hertz < 10000.0 ? 2 : 1) + " kHz";
}

} // namespace proref::ui
