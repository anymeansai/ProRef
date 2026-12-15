#include "Knob.h"

#include <cmath>
#include <utility>

namespace proref::ui
{
namespace
{
    constexpr double dragPixelsForFullRange = 220.0;
    constexpr double fineDragScale = 0.1;
    constexpr float fineWheelScale = 0.2f;

    bool isFineAdjust (const juce::ModifierKeys& mods) noexcept
    {
        return mods.isShiftDown() || mods.isCommandDown();
    }
}

//==============================================================================
ValueBox::ValueBox (TextRole textRole)
    : juce::Label ({}, {}), role (textRole)
{
    setJustificationType (juce::Justification::centred);
    setKeyboardType (juce::TextInputTarget::decimalKeyboard);
    setMinimumHorizontalScale (1.0f);
    setMouseClickGrabsKeyboardFocus (false);    // a plain click on the value does nothing at all
}

void ValueBox::mouseUp (const juce::MouseEvent&)
{
    // The slider makes this label editable on a single click; here a double-click is wanted instead.
}

void ValueBox::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (isEditable() && isEnabled() && ! e.mods.isPopupMenu())
    {
        openedByMouse = true;
        showEditor();
    }
}

void ValueBox::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    // Scrolling over the value turns the knob, like scrolling over the knob itself.
    if (! isBeingEdited())
        if (auto* parent = getParentComponent())
            parent->mouseWheelMove (e.getEventRelativeTo (parent), wheel);
}

std::unique_ptr<juce::AccessibilityHandler> ValueBox::createAccessibilityHandler()
{
    // The slider already reports its value; announcing the text again would only be noise.
    return createIgnoredAccessibilityHandler (*this);
}

juce::TextEditor* ValueBox::createEditorComponent()
{
    auto* textEditor = juce::Label::createEditorComponent();

    textEditor->setJustification (juce::Justification::centred);
    textEditor->setPopupMenuEnabled (false);      // no desktop-level menu from inside a plug-in window
    textEditor->setScrollbarsShown (false);
    textEditor->setInputRestrictions (16);
    textEditor->setIndents (0, 0);
    textEditor->setBorder ({});

    return textEditor;
}

void ValueBox::editorAboutToBeHidden (juce::TextEditor* textEditor)
{
    juce::Label::editorAboutToBeHidden (textEditor);

    // Once the editor has gone, the focus it held falls to this label, where it is no use.
    // Hand it to the knob instead, so that the arrow keys carry on from the typed value.
    const auto showOutline = ! std::exchange (openedByMouse, false);

    juce::MessageManager::callAsync ([safeThis = juce::Component::SafePointer<ValueBox> (this), showOutline]
    {
        auto* box = safeThis.getComponent();

        if (box == nullptr || box->isBeingEdited() || ! box->hasKeyboardFocus (false))
            return;     // closed for good, reopened, or the focus has already moved elsewhere

        if (auto* knob = dynamic_cast<KnobSlider*> (box->getParentComponent()))
            knob->takeFocusAfterValueEntry (showOutline);
    });
}

//==============================================================================
KnobSlider::KnobSlider (KnobSize size, const juce::String& captionText)
    : juce::Slider (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow),
      knobSize (size),
      caption (captionText)
{
    const auto layout = getLayout();

    setRotaryParameters (juce::MathConstants<float>::pi * 1.25f,
                         juce::MathConstants<float>::pi * 2.75f,
                         true);
    setTextBoxStyle (juce::Slider::TextBoxBelow, false, layout.valueWidth, layout.valueHeight);
    setTextBoxIsEditable (true);
    setScrollWheelEnabled (true);
    setPopupMenuEnabled (false);
    setWantsKeyboardFocus (true);
    setSize (layout.width, layout.height);
}

KnobSlider::~KnobSlider()
{
    // The editor can close while the knob is held. Its attachment is already gone by then,
    // so nothing else would tell the host that the gesture has ended.
    if (gestureActive && gestureParameter != nullptr)
        gestureParameter->endChangeGesture();
}

KnobSlider::Layout KnobSlider::getLayout() const noexcept
{
    // The margins around the ring leave room for the shadow and halo.
    if (knobSize == KnobSize::large)
        return { 228, 230, 36, 20, 198, 150, 32 };

    return { 112, 134, 24, 102, 112, 104, 20 };
}

void KnobSlider::setRingCentre (juce::Point<int> centreInParent)
{
    const auto layout = getLayout();
    const auto radius = juce::roundToInt (metrics::knobDiameter (knobSize) * 0.5f);

    setBounds (centreInParent.x - layout.width / 2,
               centreInParent.y - layout.ringTop - radius,
               layout.width, layout.height);
}

juce::Point<float> KnobSlider::getRingCentre() const noexcept
{
    const auto layout = getLayout();

    return { static_cast<float> (layout.width) * 0.5f,
             static_cast<float> (layout.ringTop) + metrics::knobDiameter (knobSize) * 0.5f };
}

juce::Rectangle<int> KnobSlider::getValueBoxBounds() const noexcept
{
    const auto layout = getLayout();
    return { (layout.width - layout.valueWidth) / 2, layout.valueTop, layout.valueWidth, layout.valueHeight };
}

float KnobSlider::getCaptionCentreY() const noexcept
{
    return static_cast<float> (getLayout().captionCentreY);
}

float KnobSlider::getGlowLevel()
{
    if (! glowFollowsValue)
        return 0.5f;

    // 1.0 is the look's nominal halo, reached at about two thirds of the way up.
    return 0.12f + 1.4f * static_cast<float> (valueToProportionOfLength (getValue()));
}

bool KnobSlider::shouldShowFocus() const
{
    return focusFromKeyboard && hasKeyboardFocus (false);
}

bool KnobSlider::hitTest (int x, int y)
{
    const auto point = juce::Point<int> (x, y);

    if (getValueBoxBounds().contains (point))
        return true;

    return point.toFloat().getDistanceFrom (getRingCentre()) <= metrics::knobDiameter (knobSize) * 0.5f + 3.0f;
}

void KnobSlider::setGestureTarget (juce::RangedAudioParameter* parameter, juce::UndoManager* undoManager) noexcept
{
    gestureParameter = parameter;
    gestureUndoManager = undoManager;
}

bool KnobSlider::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();

    // Anything with Ctrl, Cmd or Alt is left for the host.
    if (! isEnabled() || mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
        return false;

    auto steps = 0.0;

    if (key.isKeyCode (juce::KeyPress::upKey) || key.isKeyCode (juce::KeyPress::rightKey))          steps = 1.0;
    else if (key.isKeyCode (juce::KeyPress::downKey) || key.isKeyCode (juce::KeyPress::leftKey))    steps = -1.0;
    else if (key.isKeyCode (juce::KeyPress::pageUpKey))                                             steps = 10.0;
    else if (key.isKeyCode (juce::KeyPress::pageDownKey))                                           steps = -10.0;
    else
        return false;

    const auto smallest = juce::jmax (getInterval(), 1.0e-6);
    const auto step = mods.isShiftDown() ? (steps > 0.0 ? smallest : -smallest)
                                         : steps * juce::jmax (keyboardStep, smallest);
    const auto target = juce::jlimit (getMinimum(), getMaximum(), getValue() + step);

    if (gestureActive)
    {
        // A drag is in progress: the change simply becomes part of it.
        setValue (target, juce::sendNotificationSync);
        dragProportion = valueToProportionOfLength (getValue());
        return true;
    }

    if (gestureUndoManager != nullptr)
        gestureUndoManager->beginNewTransaction();

    if (gestureParameter != nullptr)
        gestureParameter->beginChangeGesture();

    setValue (target, juce::sendNotificationSync);

    if (gestureParameter != nullptr)
        gestureParameter->endChangeGesture();

    return true;
}

//==============================================================================
void KnobSlider::mouseDown (const juce::MouseEvent& e)
{
    lastDragPosition = e.position;
    dragProportion = valueToProportionOfLength (getValue());

    // Starts the gesture (or, with Alt held, resets to the default).
    juce::Slider::mouseDown (e);
}

void KnobSlider::mouseDrag (const juce::MouseEvent& e)
{
    if (! gestureActive || ! isEnabled())
        return;

    // Relative movement, so that pressing or releasing the fine-adjust key never makes the value jump.
    const auto travel = static_cast<double> ((e.position.x - lastDragPosition.x) + (lastDragPosition.y - e.position.y));
    lastDragPosition = e.position;

    dragProportion = juce::jlimit (0.0, 1.0,
                                   dragProportion + travel / dragPixelsForFullRange
                                                        * (isFineAdjust (e.mods) ? fineDragScale : 1.0));

    setValue (proportionOfLengthToValue (dragProportion), juce::sendNotificationSync);
}

void KnobSlider::mouseUp (const juce::MouseEvent& e)
{
    juce::Slider::mouseUp (e);   // ends the gesture
}

void KnobSlider::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    auto adjusted = wheel;

   #if JUCE_MAC
    // With Shift held, macOS reports a vertical wheel as a horizontal one. That is turned
    // back, so that Shift + wheel moves the same way as the wheel alone.
    if (e.mods.isShiftDown() && juce::exactlyEqual (adjusted.deltaY, 0.0f))
        std::swap (adjusted.deltaX, adjusted.deltaY);
   #endif

    if (isFineAdjust (e.mods))
    {
        adjusted.deltaX *= fineWheelScale;
        adjusted.deltaY *= fineWheelScale;
    }

    juce::Slider::mouseWheelMove (e, adjusted);
}

void KnobSlider::takeFocusAfterValueEntry (bool showFocusOutline)
{
    hideNextFocusOutline = ! showFocusOutline;
    grabKeyboardFocus();
    hideNextFocusOutline = false;
}

void KnobSlider::focusGained (FocusChangeType cause)
{
    focusFromKeyboard = cause != focusChangedByMouseClick && ! hideNextFocusOutline;
    repaint();
}

void KnobSlider::focusLost (FocusChangeType)
{
    focusFromKeyboard = false;
    repaint();
}

void KnobSlider::startedDragging()      { gestureActive = true; }
void KnobSlider::stoppedDragging()      { gestureActive = false; }

} // namespace proref::ui
