#pragma once

#include "Widgets.h"
#include "engine/Analysis.h"
#include "reference/ReferenceAudio.h"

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
*/
class AnalyzerView final : public juce::Component
{
public:
    explicit AnalyzerView (Skin&);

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

    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;

    /** How much of my mix must have been heard before its long-term curve is shown, in seconds. */
    static constexpr double secondsBeforeCurve = 1.0;

    static constexpr float tiltDbPerOctave = 4.5f;
    static constexpr float spanDb = 60.0f;

private:
    juce::Rectangle<float> plotArea() const noexcept;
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

    dsp::GridSpectrum mineDb {}, referenceDb {}, referenceLowDb {}, referenceHighDb {}, gapDb {};
    double minePower = 0.0, referencePower = 0.0;       // loudness-weighted, for the equal-loudness shift
    float referenceShift = 0.0f;
    bool mineKnown = false, referenceKnown = false;

    float topDb = -18.0f;       // of the plot, before the slope
    float hoverX = -1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AnalyzerView)
};

} // namespace proref::ui
