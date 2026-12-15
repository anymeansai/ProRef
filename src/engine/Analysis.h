#pragma once

#include "AudioTap.h"
#include "dsp/Loudness.h"
#include "dsp/Spectrum.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>

namespace proref::engine
{

/** What the meters show: my signal and, while it plays, the reference. */
struct MeterSnapshot
{
    dsp::LoudnessReadings mine, reference;
    bool referencePlaying = false;
};

/** What the analyzer shows. */
struct SpectrumSnapshot
{
    dsp::TraceSpectrum mineLive {}, referenceLive {};       // decibels
    bool referencePlaying = false;
    dsp::GridSpectrum mineLongTerm {};                      // power: the mean of my last half minute
    double mineSeconds = 0.0;                               // how much audio that mean is over
};

/** Everything that is measured about the audio, on a thread of its own.

    The audio thread only pushes samples into two queues (mine, and the reference as it plays).
    This thread drains them, runs the loudness meters and the spectra, and publishes what the
    window draws and what the level match needs. It measures nothing the audio thread waits for.
*/
class Analysis final : private juce::Thread
{
public:
    Analysis();
    ~Analysis() override;

    /** Before audio starts, and whenever the sample rate changes. Not from the audio thread. */
    void prepare (double sampleRate);

    //==============================================================================
    // The audio thread.
    void pushMine (const float* left, const float* right, int numSamples) noexcept { mineTap.push (left, right, numSamples); }
    void pushReference (const float* left, const float* right, int numSamples) noexcept { referenceTap.push (left, right, numSamples); }

    /** My loudness over the last half minute that was not silence, LUFS; minus infinity until
        there is enough to say. Any thread.
    */
    float getMineRecentLoudness() const noexcept { return mineRecent.load (std::memory_order_acquire); }

    //==============================================================================
    // The message thread.

    /** The spectra are only worked out while a window is there to show them. */
    void setAnalyzerActive (bool shouldBeActive) noexcept { analyzerActive.store (shouldBeActive, std::memory_order_release); }

    /** Starts my integrated loudness, range and peak afresh. */
    void resetMine() noexcept { resetRequested.store (true, std::memory_order_release); }

    MeterSnapshot getMeters() const;
    SpectrumSnapshot getSpectra() const;

    /** How much audio the two queues have had to drop. */
    int getDroppedSamples() const noexcept { return mineTap.getDropped() + referenceTap.getDropped(); }

    /** Measures whatever is queued, now, on the calling thread (never the audio thread). The
        thread does this by itself every few milliseconds; the tests do not wait for it.
    */
    void drain();

    /** How long the long-term spectrum looks back, in seconds. */
    static constexpr int longTermSeconds = 30;

private:
    void run() override;

    AudioTap mineTap, referenceTap;

    juce::CriticalSection stateLock;        // the meters and spectra: this thread, and prepare()
    double sampleRate = 0.0;
    dsp::LoudnessMeter mineMeter, referenceMeter;
    dsp::LiveTrace mineTrace, referenceTrace;
    dsp::LongTermFramer mineFramer;
    std::array<dsp::GridSpectrum, longTermSeconds> slotSums {};     // a second of frames each
    std::array<int, longTermSeconds> slotFrames {};
    int slotIndex = 0;
    int framesPerSlot = 23;
    std::vector<float> scratchLeft, scratchRight;
    juce::uint32 lastReferenceAudio = 0, lastDrain = 0;
    bool referencePlaying = false;
    bool analyzerWasActive = false;

    mutable juce::CriticalSection snapshotLock;
    MeterSnapshot meters;
    SpectrumSnapshot spectra;

    std::atomic<float> mineRecent { -std::numeric_limits<float>::infinity() };
    std::atomic<bool> analyzerActive { false };
    std::atomic<bool> resetRequested { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Analysis)
};

} // namespace proref::engine
