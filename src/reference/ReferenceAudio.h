#pragma once

#include "dsp/Loudness.h"
#include "dsp/Spectrum.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>
#include <functional>
#include <vector>

namespace proref::reference
{

/** A stretch of a reference, in seconds from its start. An end of zero means to the end. */
struct Region
{
    double start = 0.0;
    double end = 0.0;

    bool operator== (const Region& other) const noexcept { return juce::exactlyEqual (start, other.start) && juce::exactlyEqual (end, other.end); }
    bool operator!= (const Region& other) const noexcept { return ! (*this == other); }
};

/** True if two regions are the same stretch to within a thousandth of a second at both ends:
    what was measured for one then holds for the other.
*/
inline bool sameRegion (Region a, Region b) noexcept
{
    return std::abs (a.start - b.start) <= 0.001 && std::abs (a.end - b.end) <= 0.001;
}

/** The shortest region that can be chosen, in seconds. */
inline constexpr double minimumRegionSeconds = 0.5;

/** How a stretch of audio measures: what the reference is compared by. It is saved with the
    session, so that a reference whose file has gone missing can still be compared against.
*/
struct Profile
{
    bool valid = false;
    double seconds = 0.0;                       // how much audio it was measured over
    double integrated = dsp::minusInfinity;     // LUFS
    double range = 0.0;                         // LU
    double truePeak = dsp::minusInfinity;       // dBTP
    dsp::GridSpectrum mean {};                  // the long-term spectrum, as power
    dsp::GridSpectrum low {}, high {};          // its 5th and 95th percentiles over time
};

/** The waveform as it is drawn: the lowest and highest sample in each of `columns` equal slices. */
struct Overview
{
    static constexpr int columns = 1000;
    std::vector<float> minimum, maximum;

    bool isEmpty() const noexcept { return minimum.empty(); }
};

/** One reference in memory at the session's sample rate, with everything measured about it that
    a region's profile is made from. Never changed once made, so any thread may read it.
*/
class ReferenceAudio final : public juce::ReferenceCountedObject
{
public:
    using Ptr = juce::ReferenceCountedObjectPtr<ReferenceAudio>;

    /** Measures the audio (two channels) and keeps it. Returns nullptr if `shouldStop` said yes. */
    static Ptr create (juce::AudioBuffer<float> audio, double sampleRate, const std::function<bool()>& shouldStop = nullptr);

    double getSampleRate() const noexcept { return sampleRate; }
    int getNumSamples() const noexcept { return audio.getNumSamples(); }
    double getDuration() const noexcept { return audio.getNumSamples() / sampleRate; }
    const float* getChannel (int channel) const noexcept { return audio.getReadPointer (channel); }
    const Overview& getOverview() const noexcept { return overview; }

    /** The region made valid for this audio: inside it, in order, and no shorter than the minimum
        (or the whole of a shorter file).
    */
    Region clamp (Region) const noexcept;

    /** The first and one past the last sample of a region. */
    std::pair<int, int> samplesOf (Region) const noexcept;

    /** How a region measures. */
    Profile profile (Region) const;

    /** The loudest stretch of this many seconds, by mean K-weighted level. */
    Region loudest (double seconds) const noexcept;

private:
    ReferenceAudio() = default;

    static constexpr double segmentSeconds = 0.25;

    juce::AudioBuffer<float> audio;
    double sampleRate = 48000.0;
    std::vector<double> subEnergies;            // per thirtieth of a second
    std::vector<float> subPeaks;                // true peak, linear, per thirtieth of a second
    std::vector<float> segmentSums;             // per quarter second: the sum of its frames on the grid
    std::vector<int> segmentFrames;             // and how many frames that was
    Overview overview;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReferenceAudio)
};

} // namespace proref::reference
