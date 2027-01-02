#pragma once

#include "Widgets.h"
#include "dsp/StereoSolve.h"
#include "engine/Analysis.h"
#include "reference/ReferenceAudio.h"

#include <array>

namespace proref::ui
{

/** The meters: my mix (A) beside the reference (B), reading by reading.

    A's readings are of what is playing. B's short-term loudness and peak-to-loudness ratio are of
    the reference as it plays; its integrated loudness, range and true peak are those of its whole
    region, which do not depend on how long it has been listened to. All of B's are of the
    reference as it is in its file, before the level match.

    Under them, how wide each is. WIDTH: four tracks, the low band on the left, each from a side
    24 dB under its mid at its left end to a side as loud as its mid at its right; A's marker
    above the track and B's below it, and a faint line where the band stops being mono-safe.
    A's are of the last three seconds; B's are of its region as a match measured it, whether it
    plays or not. CORRELATION: left and right against each other, from -1 to +1, A's bar over
    B's. B's is of the reference as it plays; stopped, its marker is dim and stands where its
    region as a whole reads. Over A's bar stands, as a notch, and printed after "IN", where my mix
    reads as it arrives: what the phase repair did is from there to A's marker.
*/
class MetersView final : public juce::Component
{
public:
    enum Row { shortTerm = 0, integrated, range, truePeak, peakToLoudness, width, correlation, numRows };

    static constexpr int numBands = dsp::BandLayout::numBands;

    /** A row's height, and where the first begins under the top of the glass. */
    static constexpr int rowHeight = 50;
    static constexpr int rowsTop = 40;

    /** The WIDTH tracks' scale: S/M in dB at the left end and at the right. */
    static constexpr float widthFloorDb = -24.0f, widthTopDb = 0.0f;

    explicit MetersView (Skin&);

    void update (const engine::MeterSnapshot&);

    /** The reference's region as measured, or that there is no reference. */
    void setReference (const reference::Profile&);
    void clearReference();

    /** How wide the reference's region was measured to be, or (one that is not valid) that
        nobody has measured it yet.
    */
    void setReferenceStereo (const dsp::ReferenceStereo&);

    /** The reset key: A's integrated loudness, range and true peak start afresh. */
    std::function<void()> onReset;

    /** What a reading shows, as printed (WIDTH prints nothing). */
    juce::String getReading (Row row, bool ofReference) const   { return readings[static_cast<size_t> (ofReference ? 1 : 0)][static_cast<size_t> (rowIndex (row))]; }

    /** Where a marker stands along its track or bar, 0 at the left end to 1 at the right; -1
        where there is none.
    */
    float getWidthPosition (int band, bool ofReference) const noexcept;
    float getCorrelationPosition (bool ofReference) const noexcept;

    /** The pixels a marker is painted on, in the view's own coordinates; empty where there is none. */
    juce::Rectangle<int> getWidthMarker (int band, bool ofReference) const noexcept;
    juce::Rectangle<int> getCorrelationMarker (bool ofReference) const noexcept;

    /** The correlation of my mix as it arrives: as it is printed ("IN +0.42"), and the pixels of
        its notch over A's bar, empty where there is none.
    */
    juce::String getArrivingReading() const                     { return arrivingReading; }
    juce::Rectangle<int> getArrivingNotch() const noexcept;

    /** The pixels of the line where a band stops being mono-safe: the middle pixel of a marker
        that reads the band's ceiling, through the track and 2 px past it either way.
    */
    juce::Rectangle<int> getCeilingLine (int band) const noexcept;

    /** A row's 50 px, in the view's own coordinates. */
    juce::Rectangle<int> getRowBounds (Row) const noexcept;

    juce::Button& getResetKey()     { return resetKey; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    static int rowIndex (Row row) noexcept      { return static_cast<int> (row); }
    void refresh();
    void paintWidths (juce::Graphics&);
    void paintCorrelations (juce::Graphics&);

    Skin& skin;
    ScreenFrame frame;
    SoftKey resetKey;

    engine::MeterSnapshot meters;
    reference::Profile profile;
    dsp::ReferenceStereo referenceStereo;
    bool hasReference = false;

    std::array<std::array<juce::String, numRows>, 2> readings;
    std::array<float, 2> momentary {};      // 0..1 along the bar

    // The markers, [mine, the reference's]: 0..1 along a track or a bar, -1 for none.
    std::array<std::array<float, numBands>, 2> widths;
    std::array<float, 2> correlations { -1.0f, -1.0f };
    bool referenceCorrelationIsLive = false;

    juce::String arrivingReading;
    float arrivingCorrelation = -1.0f;      // 0..1 along A's bar, -1 for none

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MetersView)
};

} // namespace proref::ui
