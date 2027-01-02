#pragma once

#include "Ember.h"
#include "dsp/StereoMeter.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace proref::ui
{

/** What each band of my mix loses when left and right are added to mono: four bars hanging from
    the top of a glass, the low band on the left. The longer a bar, the more is lost; it is full at
    12 dB. A faint line marks 3 dB, which is what two channels with nothing in common lose.

    With the Phase key on in Mastering a bar shows my mix behind the repair, and a tick beside it
    how far down it reached as it arrived: between the two is what the repair gives back. In
    every other state there is no repair to show, and the bars are my mix as it arrives.

    Its bounds reach ember::keyMargin past the glass on every side, as a key's do past the key,
    for the glass's dark rim: place it with setGlassBounds. Only ever touched on the message
    thread.
*/
class PhaseView final : public juce::Component,
                        public juce::SettableTooltipClient
{
public:
    static constexpr int numBands = 4;
    using Reading = dsp::StereoMeter::Reading;

    /** A bar is as long as its track at this much. */
    static constexpr float fullScaleDb = 12.0f;
    static constexpr int pixelsPerDb = 3;

    /** Where the faint line stands. */
    static constexpr float unrelatedDb = 3.0f;

    /** A change smaller than this is not drawn again. */
    static constexpr float stepDb = 0.1f;

    /** How long the words stand before new figures go into them, in milliseconds. A tooltip comes
        up only once its words have stood for the window's delay (Editor.cpp, 600 ms), and over
        music some figure moves several times a second.
    */
    static constexpr juce::uint32 wordsStandMs = 1500;

    /** How the skin dims a control that has nothing to work on (a knob's is the same). */
    static constexpr float dimmedAlpha = 0.45f;

    PhaseView();

    /** What the mono sum of a band is short of its two channels, in dB, for a side so many dB
        over its mid: 0 with no side, 3 where the two are as loud, and more from there on.
    */
    static float monoLossDb (float widthDb) noexcept;

    /** Why Phase does nothing in Low latency: what the knob, the key and this view say there. */
    static juce::String lowLatencyReason();

    /** What the view says of itself: with nothing to read, in Low latency, and with Phase off and on. */
    static juce::String tooltipFor (const Reading& arriving, const Reading& afterPhase, bool lowLatency, bool phaseOn);

    void setGlassBounds (juce::Rectangle<int> glass)    { setBounds (glass.expanded (ember::keyMargin)); }
    juce::Rectangle<int> getGlassBounds() const         { return getBounds().reduced (ember::keyMargin); }

    /** The part of the glass the bars and their light are drawn in, in the parent's coordinates:
        it is what a bar that moves asks to have drawn again. It stops 2 px short of the glass's
        two ends, as its neighbours' does.
    */
    juce::Rectangle<int> getBarsBounds() const          { return barsArea() + getPosition(); }

    /** My mix as it arrives and as it is behind the repair, in the mode and with the key as they
        are. A band without a width has no bar. The words follow the mode, the key and whether
        there is anything to read at once, and the figures by themselves every wordsStandMs;
        `now` is juce::Time's millisecond counter.
    */
    void update (const Reading& arriving, const Reading& afterPhase, bool lowLatency, bool phaseOn,
                 juce::uint32 now = juce::Time::getMillisecondCounter());

    /** What a band's bar stands for, in dB lost; below nothing for a band with no reading. And
        its tick, where there is one.
    */
    float getLoss (int band) const noexcept;
    float getTickLoss (int band) const noexcept;

    /** Where a band's bar and its tick are drawn, in the glass's own coordinates; empty for one
        that is not there.
    */
    juce::Rectangle<int> getBarInGlass (int band) const noexcept;
    juce::Rectangle<int> getTickInGlass (int band) const noexcept;

    void paint (juce::Graphics&) override;
    bool hitTest (int x, int y) override;

private:
    struct Shown
    {
        std::array<float, numBands> bar {}, tick {};        // dB lost; `none` for what is not there
    };

    static constexpr float none = -1.0f;

    juce::Rectangle<int> glass() const noexcept         { return getLocalBounds().reduced (ember::keyMargin); }
    juce::Rectangle<int> barsArea() const noexcept      { return glass().reduced (2, 0); }

    /** What decides which sentence the words are, the figures in it aside. */
    struct Said
    {
        bool readable = false, lowLatency = false, phaseOn = false;

        bool operator== (const Said& o) const noexcept  { return readable == o.readable && lowLatency == o.lowLatency && phaseOn == o.phaseOn; }
    };

    Shown shown, drawn;                         // as it is now, and as it was when the glass was last painted
    bool dimmed = false;
    Said said;
    juce::uint32 saidAt = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PhaseView)
};

} // namespace proref::ui
