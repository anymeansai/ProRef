#pragma once

#include "Skin.h"

namespace proref::ui
{

/** The value under a knob. Double-click it to type a value; the slider that owns it
    turns the text into a parameter change with a proper gesture.
*/
class ValueBox final : public juce::Label
{
public:
    explicit ValueBox (TextRole);

    TextRole getRole() const noexcept       { return role; }

    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

protected:
    juce::TextEditor* createEditorComponent() override;
    void editorAboutToBeHidden (juce::TextEditor*) override;

private:
    TextRole role;
    bool openedByMouse = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ValueBox)
};

//==============================================================================
/** A rotary juce::Slider with its caption and value, drawn by ProRefLookAndFeel.

    Being a real Slider it works with SliderAttachment, host automation gestures,
    the keyboard and screen readers. On top of that:
      - drag up/down or left/right; hold Shift (or Ctrl/Cmd) for fine adjustment
        without the value jumping when the key goes down or up;
      - the mouse wheel honours the same modifiers;
      - double-click (or Alt-click) returns to the default;
      - double-click the value to type one.

    The component is larger than the knob it shows, leaving room for the soft shadow
    and halo; only the knob itself and the value respond to the mouse.
*/
class KnobSlider final : public juce::Slider
{
public:
    KnobSlider (KnobSize, const juce::String& captionText);
    ~KnobSlider() override;

    KnobSize getKnobSize() const noexcept                   { return knobSize; }
    const juce::String& getCaption() const noexcept         { return caption; }

    /** Positions the component so that the centre of its ring lands on this point of the parent. */
    void setRingCentre (juce::Point<int> centreInParent);

    // Geometry in the component's own coordinates
    juce::Point<float> getRingCentre() const noexcept;
    juce::Rectangle<int> getValueBoxBounds() const noexcept;
    float getCaptionCentreY() const noexcept;

    /** The parameter this knob is attached to. Changes that are not mouse drags (the
        keyboard) are wrapped in a gesture on it, so hosts record them properly.
    */
    void setGestureTarget (juce::RangedAudioParameter*, juce::UndoManager*) noexcept;

    /** How far one press of an arrow key moves the value. Page up/down move ten times as
        far and Shift makes it the smallest step the parameter has.
    */
    void setKeyboardStep (double valueStep) noexcept        { keyboardStep = valueStep; }

    /** In looks with a halo, makes it brighten with the value (used by the main knob). */
    void setGlowFollowsValue (bool shouldFollow) noexcept   { glowFollowsValue = shouldFollow; }
    float getGlowLevel();

    /** True while the knob holds keyboard focus that did not come from a mouse click. */
    bool shouldShowFocus() const;

    /** Takes the keyboard focus back after a value has been typed, so that the arrow keys
        keep working on this knob. The focus outline only appears for keyboard users.
    */
    void takeFocusAfterValueEntry (bool showFocusOutline);

    bool hitTest (int x, int y) override;
    bool keyPressed (const juce::KeyPress&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;
    void startedDragging() override;
    void stoppedDragging() override;

private:
    struct Layout
    {
        int width, height;          // of the component
        int ringTop;                // the ring is centred horizontally
        int captionCentreY;
        int valueTop, valueWidth, valueHeight;
    };

    Layout getLayout() const noexcept;

    const KnobSize knobSize;
    const juce::String caption;

    juce::RangedAudioParameter* gestureParameter = nullptr;
    juce::UndoManager* gestureUndoManager = nullptr;
    double keyboardStep = 1.0;

    bool glowFollowsValue = false;
    bool gestureActive = false;
    bool focusFromKeyboard = false;
    bool hideNextFocusOutline = false;
    double dragProportion = 0.0;
    juce::Point<float> lastDragPosition;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KnobSlider)
};

} // namespace proref::ui
