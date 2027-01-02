#pragma once

#include "Widgets.h"
#include "engine/Analysis.h"
#include "engine/ToneMatch.h"
#include "reference/ReferenceAudio.h"

#include <functional>
#include <memory>

namespace proref::ui
{

/** The analyzer: my mix and the reference over each other, and the gap between them.

    Drawn on it:
      - my mix as it plays (the moving trace), and the reference as it plays, when it does;
      - my mix's long-term curve: the average of the last half minute;
      - the reference's long-term curve: the average of its region, with the band its spectrum
        stayed inside for nine tenths of the time;
      - the gap between the two long-term curves, shaded.

    The two long-term curves are compared at equal loudness: the reference's is moved up or down
    until the two would measure the same, so the gap shows a difference in tone, not in level.
    Everything is drawn with a slope of 4.5 dB per octave around 1 kHz, which makes a balanced mix
    lie roughly level.

    Once there is a match, the EQ it makes is drawn over all of that on a scale of its own (18 dB
    either way of the middle of the plot): what it does now, and faintly what it would do at an
    Amount of 100 %. My mix is then drawn twice, as it arrives and as it leaves. Two handles mark
    the action region, outside which the EQ does nothing; they are dragged, or moved with the
    arrow keys.

    Along its foot, on the same frequency axis, lies the coherence lane: how left and right agree
    at each frequency (dsp/Coherence.h), of my mix behind the phase repair and of the reference as
    it plays; stopped, the reference's line is dim and stays as it last was. What of my mix lies
    under the middle line, which the mono sum loses, is filled in the colour that warns.
*/
class AnalyzerView final : public juce::Component
{
public:
    explicit AnalyzerView (Skin&);
    ~AnalyzerView() override;

    /** The reference's region as measured, or nothing to compare against. */
    void setReference (const reference::Profile&);
    void clearReference();

    /** What the measuring thread has now. Repaints. */
    void update (const engine::SpectrumSnapshot&);

    /** The gap at a frequency (reference over my mix, at equal loudness), in dB; false while
        there is nothing to compare.
    */
    bool getGapAt (double frequency, float& gapDb) const noexcept;
    bool hasGap() const noexcept                { return mineKnown && referenceKnown; }

    //==============================================================================
    /** The EQ match as it is now. */
    void setTone (const engine::ToneView&);
    bool showsEq() const noexcept               { return tone.matched; }

    /** What the EQ does at a frequency, in dB; false while there is no match. */
    bool getEqAt (double frequency, float& eqDb) const noexcept;

    /** The action region's ends, in Hz. */
    void setRegion (float lowHz, float highHz);
    float getRegionLow() const noexcept         { return regionLow; }
    float getRegionHigh() const noexcept        { return regionHigh; }

    /** A handle is being moved: which (true for the low end), and where to. The owner sets the
        parameter, which comes back through setRegion(). A drag is one gesture.
    */
    std::function<void (bool lowEnd)> onRegionDragStart, onRegionDragEnd;
    std::function<void (bool lowEnd, float hertz, bool dragging)> onRegionChange;

    juce::Component& getRegionHandle (bool lowEnd);

    //==============================================================================
    /** The coherence lane: the component that says what it is (it has the tooltip), over the whole
        of the lane.
    */
    juce::Component& getCoherenceLane();

    /** How far left and right agree at a frequency, -1 to +1, and how far that counts (0 to 1, as
        its line is faded); false where there is no line.
    */
    bool getCoherenceAt (double frequency, bool ofReference, float& agreement, float& weight) const noexcept;

    /** Where an agreement is drawn in the lane, in this component's coordinates. */
    float yOfCoherence (float agreement) const noexcept;

    /** Where a frequency is drawn, in this component's coordinates, and the other way round. */
    float xOfFrequency (double frequency) const noexcept    { return xOf (frequency); }
    double frequencyOfX (float x) const noexcept;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;

    /** How much of my mix must have been heard before its long-term curve is shown, in seconds. */
    static constexpr double secondsBeforeCurve = 1.0;

    static constexpr float tiltDbPerOctave = 4.5f;
    static constexpr float spanDb = 60.0f;
    static constexpr float eqSpanDb = 18.0f;

private:
    class Handle;
    class Lane;

    void layOutHandles();
    void moveHandle (bool lowEnd, double hertz, bool dragging);
    juce::Rectangle<float> plotArea() const noexcept;
    juce::Rectangle<int> laneArea() const noexcept;
    void paintCoherence (juce::Graphics&);
    float xOf (double frequency) const noexcept;
    float yOf (float decibels, double frequency) const noexcept;
    void refreshGap();
    void chooseRange();

    Skin& skin;
    ScreenFrame frame;

    dsp::TraceSpectrum mineLive {}, referenceLive {};
    bool referencePlaying = false;

    dsp::GridSpectrum mineLongTerm {};      // as last given, to tell when there is something new
    double mineSeconds = 0.0;

    dsp::GridSpectrum inputLongTerm {};
    dsp::GridSpectrum inputDb {};
    bool inputKnown = false;

    engine::ToneView tone;
    float regionLow = 20.0f, regionHigh = 20000.0f;
    std::unique_ptr<Handle> lowHandle, highHandle;

    dsp::CoherenceReading mineCoherence, referenceCoherence;
    std::unique_ptr<Lane> lane;

    dsp::GridSpectrum mineDb {}, referenceDb {}, referenceLowDb {}, referenceHighDb {}, gapDb {};
    double minePower = 0.0, referencePower = 0.0;       // loudness-weighted, for the equal-loudness shift
    float referenceShift = 0.0f;
    bool mineKnown = false, referenceKnown = false;

    float topDb = -18.0f;       // of the plot, before the slope
    float hoverX = -1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AnalyzerView)
};

} // namespace proref::ui
