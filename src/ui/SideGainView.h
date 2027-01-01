#pragma once

#include "Ember.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace proref::ui
{

/** What the stereo match gives each band's side: four bars on a glass, one for each band, the
    low band on the left. A bar grows up from the middle line where a band is made wider and
    down where it is made narrower; down it is full at 12 dB, and a faint line marks +6 dB, the
    most a band is widened by.

    A side gain stands still while the music plays (it follows the knob, not the music), so a
    bar shows what it is given at once. A band whose gain a guard held has a cap a pixel past
    its bar's end, or on the middle line if it was given nothing. Until there is a stereo match
    the glass is dimmed and nothing on it is lit.

    Its bounds reach ember::keyMargin past the glass on every side, as a key's do past the key,
    for the glass's dark rim: place it with setGlassBounds. Only ever touched on the message
    thread.
*/
class SideGainView final : public juce::Component,
                           public juce::SettableTooltipClient
{
public:
    static constexpr int numBands = 4;

    /** A bar reaches the glass's edge at this much gain, either way. */
    static constexpr float fullScaleDb = 12.0f;

    /** Where the faint line stands: the most a band is widened by. */
    static constexpr float widestDb = 6.0f;

    /** Under this a bar is not lit, and a change smaller than this is not drawn again. */
    static constexpr float stepDb = 0.1f;

    /** A cap's height, in pixels. */
    static constexpr int capHeight = 2;

    /** How the skin dims a control that has nothing to work on yet (a knob's is the same). */
    static constexpr float dimmedAlpha = 0.45f;

    SideGainView();

    /** What the view says of itself while there is no match to tell of. */
    static juce::String plainTooltip();

    void setGlassBounds (juce::Rectangle<int> glass)    { setBounds (glass.expanded (ember::keyMargin)); }
    juce::Rectangle<int> getGlassBounds() const         { return getBounds().reduced (ember::keyMargin); }

    /** The part of the glass the bars and their light are drawn in, in the parent's coordinates:
        it is what a bar that moves asks to have drawn again. It stops 2 px short of the glass's
        two ends, because the right one lies over the edge of the knob in the next cell.
    */
    juce::Rectangle<int> getBarsBounds() const          { return barsArea() + getPosition(); }

    /** The side gain each band is given now, in dB, low band first. */
    void setGains (const std::array<float, numBands>&);

    /** Which bands a guard held: each has a cap. */
    void setHeld (const std::array<bool, numBands>&);

    /** Whether there is a stereo match for the bars to show. Without one the view is dimmed, as
        the controls beside it are, and nothing is lit whatever it is given.
    */
    void setMatched (bool);

    bool isMatched() const noexcept                     { return matched; }

    /** What the bars show, in dB: zero for a bar that is not lit. And which bands show a cap. */
    std::array<float, numBands> getShownGains() const noexcept;
    std::array<bool, numBands> getShownHeld() const noexcept;

    /** Where a band's cap is drawn, in the view's own coordinates: a pixel past the end of the
        bar as it is shown now. Empty for a band that shows none.
    */
    juce::Rectangle<int> getCapBounds (int band) const noexcept;

    void paint (juce::Graphics&) override;
    bool hitTest (int x, int y) override;

private:
    static bool isLit (float gainDb) noexcept;
    juce::Rectangle<int> glass() const noexcept         { return getLocalBounds().reduced (ember::keyMargin); }
    juce::Rectangle<int> barsArea() const noexcept      { return glass().reduced (2, 0); }

    std::array<float, numBands> shown {};       // each band's gain as it was given
    std::array<float, numBands> drawn {};       // as it was when the glass was last painted
    std::array<bool, numBands> held {};
    bool matched = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SideGainView)
};

} // namespace proref::ui
