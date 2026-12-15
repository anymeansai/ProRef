#pragma once

#include "Widgets.h"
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
*/
class MetersView final : public juce::Component
{
public:
    enum Row { shortTerm = 0, integrated, range, truePeak, peakToLoudness, numRows };

    explicit MetersView (Skin&);

    void update (const engine::MeterSnapshot&);

    /** The reference's region as measured, or that there is no reference. */
    void setReference (const reference::Profile&);
    void clearReference();

    /** The reset key: A's integrated loudness, range and true peak start afresh. */
    std::function<void()> onReset;

    /** What a reading shows, as printed. */
    juce::String getReading (Row row, bool ofReference) const   { return readings[static_cast<size_t> (ofReference ? 1 : 0)][static_cast<size_t> (rowIndex (row))]; }

    juce::Button& getResetKey()     { return resetKey; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    static int rowIndex (Row row) noexcept      { return static_cast<int> (row); }
    void refresh();

    Skin& skin;
    ScreenFrame frame;
    SoftKey resetKey;

    engine::MeterSnapshot meters;
    reference::Profile profile;
    bool hasReference = false;

    std::array<std::array<juce::String, numRows>, 2> readings;
    std::array<float, 2> momentary {};      // 0..1 along the bar

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MetersView)
};

} // namespace proref::ui
