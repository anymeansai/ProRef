#pragma once

#include "Ember.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace proref::ui
{

/** What the dynamics are doing now: four bars on a glass, one for each band, the low band on the
    left. A bar grows up from the middle line when its band is made louder and down when it is
    made quieter; its full height either way is 9 dB.

    A bar jumps to a larger gain at once and falls back at a steady 20 dB a second, so that a
    gain that came and went between two looks at the engine is still seen. Until there is a match
    the glass is dimmed and nothing on it is lit.

    Only ever touched on the message thread.
*/
class BandGainView final : public juce::Component,
                           public juce::SettableTooltipClient
{
public:
    static constexpr int numBands = 4;

    /** A bar is full at this much gain, either way. */
    static constexpr float fullScaleDb = 9.0f;

    /** Under this a bar is not lit, and a change smaller than this is not drawn again. */
    static constexpr float stepDb = 0.1f;

    /** How fast a bar falls back, in dB a second. */
    static constexpr float fallDbPerSecond = 20.0f;

    BandGainView();

    /** The gain each band is given now, in dB, low band first. Called at the window's refresh
        rate; how far a bar falls is taken from the time since the call before.
    */
    void setGains (const std::array<float, numBands>&);

    /** Whether there is a match for the bars to show. Without one the view is dimmed, as the
        controls beside it are, and nothing is lit whatever setGains is given.
    */
    void setMatched (bool);

    bool isMatched() const noexcept                         { return matched; }

    /** What the bars show, in dB: zero for a bar that is not lit. */
    std::array<float, numBands> getShownGains() const noexcept;

    void paint (juce::Graphics&) override;

private:
    static bool isLit (float gainDb) noexcept;

    std::array<float, numBands> shown {};       // where each bar is
    std::array<float, numBands> drawn {};       // where each bar was when it was last painted
    double lastTime = 0.0;                      // of the last setGains, in ms; 0 before the first
    bool matched = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BandGainView)
};

} // namespace proref::ui
