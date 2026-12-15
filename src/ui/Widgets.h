#pragma once

#include "Skin.h"

#include <functional>

namespace proref::ui
{

//==============================================================================
/** A glass screen in its bezel: draws the frame and unlit glass behind a view's content, and the
    pixel grid and sheen over it. The overlay is an image, made once per size and zoom.
*/
class ScreenFrame final
{
public:
    /** The frame and the glass. `bounds` is the bezel; returns the glass inside it. */
    juce::Rectangle<float> paintBehind (juce::Graphics&, juce::Rectangle<int> bounds);

    /** The grid and sheen, over whatever was drawn on the glass. */
    void paintOver (juce::Graphics&, juce::Rectangle<int> bounds);

    static juce::Rectangle<int> glassOf (juce::Rectangle<int> bounds) noexcept
    {
        return bounds.reduced (juce::roundToInt (ember::bezelInset));
    }

private:
    juce::Image overlay;
    int overlayWidth = 0, overlayHeight = 0;
    float overlayScale = 0.0f;
};

//==============================================================================
/** A button that knows whether its keyboard focus came from the keyboard, and shows it then. */
class FocusButton : public juce::Button
{
public:
    explicit FocusButton (const juce::String& name);

    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;

protected:
    bool showsFocus() const     { return focusFromKeyboard && hasKeyboardFocus (false); }
    void paintFocus (juce::Graphics&, juce::Rectangle<float> around, float radius) const;

private:
    bool focusFromKeyboard = false;
};

//==============================================================================
/** A raised key with a caption, an icon or both. Its bounds reach ember::keyMargin past the key
    on every side, for the key's shadow: place it with setKeyBounds.
*/
class KeyButton final : public FocusButton
{
public:
    enum class Mark { none, play, pause, clear };

    KeyButton (Skin&, const juce::String& caption);

    void setCaption (const juce::String&);
    void setMark (Mark);
    void setHasLamp (bool shouldHaveLamp);      // a small light, lit while the key is on
    void setDimmed (bool shouldBeDimmed);       // a key that has nothing behind it yet (an empty slot)

    void setKeyBounds (juce::Rectangle<int> key)    { setBounds (key.expanded (ember::keyMargin)); }
    juce::Rectangle<int> getKeyBounds() const       { return getBounds().reduced (ember::keyMargin); }

    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    Skin& skin;
    juce::String caption;
    Mark mark = Mark::none;
    bool lamp = false, dimmed = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KeyButton)
};

//==============================================================================
/** A flat key on a screen. */
class SoftKey final : public FocusButton
{
public:
    SoftKey (Skin&, const juce::String& caption);

    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    Skin& skin;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SoftKey)
};

//==============================================================================
/** A selector: a recessed well with one raised segment, the chosen option. Each option is a real
    button, so the keyboard and a screen reader reach them.
*/
class Segmented final : public juce::Component
{
public:
    Segmented (Skin&, const juce::String& title, const juce::StringArray& captions, const juce::StringArray& descriptions);
    ~Segmented() override;

    void setSelected (int index);
    int getSelected() const noexcept        { return selected; }

    /** Called when the user chooses an option. */
    std::function<void (int)> onChoose;

    void paint (juce::Graphics&) override;
    void resized() override;

    juce::Button* getSegment (int index) const;

private:
    class Segment;

    Skin& skin;
    juce::OwnedArray<Segment> segments;
    int selected = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Segmented)
};

//==============================================================================
/** The A/B switch: two large segments, A (my mix) and B (the reference). */
class ABSwitch final : public juce::Component
{
public:
    explicit ABSwitch (Skin&);
    ~ABSwitch() override;

    void setListeningToB (bool);
    bool isListeningToB() const noexcept    { return listeningToB; }

    /** What is printed under "B": the reference's name, or that there is none. */
    void setReferenceName (const juce::String&);

    std::function<void (bool listenToB)> onChoose;

    void paint (juce::Graphics&) override;
    void resized() override;

    juce::Button& getA();
    juce::Button& getB();

private:
    class Side;

    Skin& skin;
    std::unique_ptr<Side> a, b;
    bool listeningToB = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ABSwitch)
};

//==============================================================================
/** Numbers as the screens print them. */
juce::String formatLevel (double value, int decimals = 1);      // "-14.2" with a real minus; "--" for none
juce::String formatSigned (double value, int decimals = 1);     // "+3.2", "-0.5"
juce::String formatTime (double seconds, bool tenths = false);  // "1:02", "1:02.5"
juce::String formatFrequency (double hertz);                    // "250 Hz", "1.25 kHz"

} // namespace proref::ui
