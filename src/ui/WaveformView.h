#pragma once

#include "Widgets.h"
#include "reference/ReferenceLibrary.h"

namespace proref::ui
{

/** The reference's waveform, with the region it is compared by and the place it is playing.

    With the mouse:
      - drag one of the region's edges to move it;
      - drag anywhere else to mark a new region;
      - click to play from there;
      - double-click for the whole file.

    With the keyboard, while it has the focus: left and right move the region by a second (with
    Shift, by a tenth), Alt with left or right moves its end, Home takes the whole file.
*/
class WaveformView final : public juce::Component
{
public:
    explicit WaveformView (Skin&);

    /** The slot shown. */
    void setSlot (const reference::ReferenceLibrary::Slot&);

    /** Where the reference is playing, in seconds; negative for nowhere. */
    void setPlayhead (double seconds);

    /** The user chose a region, or a place to play from (seconds). */
    std::function<void (reference::Region)> onRegionChange;
    std::function<void (double)> onSeek;

    /** The region as shown, with its end always a time (never zero for "to the end"). */
    reference::Region getShownRegion() const noexcept;

    /** Where a time is drawn, in this component's coordinates, and the other way round. */
    float xOfTime (double seconds) const noexcept;
    double timeOfX (float x) const noexcept;

    /** True when the slot shown is one whose file has been read: only then is there a waveform,
        and only then does this take the mouse and the keys. (The tests wait for it.)
    */
    bool hasAudio() const noexcept;

    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;

private:
    enum class Drag { none, start, end, mark };

    juce::Rectangle<float> waveArea() const noexcept;
    Drag edgeAt (float x) const noexcept;
    void choose (reference::Region);

    Skin& skin;
    ScreenFrame frame;

    reference::ReferenceLibrary::Slot slot;
    double playhead = -1.0;

    Drag drag = Drag::none;
    bool dragged = false;
    double dragAnchor = 0.0;
    reference::Region dragRegion;       // what the user is choosing, shown until the library agrees
    bool focusFromKeyboard = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (WaveformView)
};

} // namespace proref::ui
