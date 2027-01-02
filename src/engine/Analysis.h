#pragma once

#include "AudioTap.h"
#include "CaptureBuffer.h"
#include "dsp/Coherence.h"
#include "dsp/Loudness.h"
#include "dsp/Spectrum.h"
#include "dsp/StereoMeter.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace proref::engine
{

/** What the meters show: my signal and, while it plays, the reference. */
struct MeterSnapshot
{
    dsp::LoudnessReadings mine, reference;
    bool referencePlaying = false;

    // How wide my signal is band by band (only while a window is open) and how alike its
    // channels are; of the reference the correlation alone, while it plays.
    dsp::StereoMeter::Reading mineStereo, referenceStereo;

    // My signal on either side of the phase repair: as it arrives, and as the repair leaves it.
    // Of the same samples, so that what differs is the repair. Only while a window is open.
    dsp::StereoMeter::Reading arriving, afterPhase;
};

/** What the analyzer shows. "Mine" is my signal as it leaves the plug-in, "input" as it arrives. */
struct SpectrumSnapshot
{
    dsp::TraceSpectrum mineLive {}, referenceLive {};       // decibels
    bool referencePlaying = false;
    dsp::GridSpectrum mineLongTerm {};                      // power: the mean of my last half minute
    double mineSeconds = 0.0;                               // how much audio that mean is over
    dsp::GridSpectrum inputLongTerm {};                     // the same of the input
    double inputSeconds = 0.0;
    double captureSeconds = 0.0;                            // how much the capture for a match holds

    // How left and right agree, by frequency: my signal behind the phase repair, and the reference
    // as it plays.
    dsp::CoherenceReading mineCoherence, referenceCoherence;
};

/** What a match is made from: the long-term spectrum of my input over the last minute that was
    not silence.
*/
struct Capture
{
    dsp::GridSpectrum mean {};      // power
    double seconds = 0.0;           // how much audio it is the mean of
};

/** The long-term spectrum of the last so many seconds: a sum of frames for each second, the
    oldest second replaced by the newest. Silence is never added, so it holds the last so many
    seconds in which something sounded.
*/
class SpectrumHistory
{
public:
    void prepare (int seconds, int framesPerSecond);
    void clear() noexcept;
    void add (const dsp::GridSpectrum& frame) noexcept;

    /** The mean over the newest `seconds` seconds. Returns how many frames that was. */
    int mean (dsp::GridSpectrum& result, int seconds) const noexcept;

private:
    std::vector<dsp::GridSpectrum> sums;
    std::vector<int> frames;
    int index = 0;
    int framesPerSlot = 23;
};

/** Everything that is measured about the audio, on a thread of its own.

    The audio thread only pushes samples into queues: my signal as it arrives (the input), my
    signal as it leaves (mine, what A sounds like), the reference as it plays, and, while a window
    is open, my signal on either side of the phase repair. This thread drains them, runs the
    loudness meters and the spectra, and publishes what the window draws, what the level match
    needs and what a match is made from: the input's long-term spectrum for the EQ, and the input
    itself, the last minute of it, for the dynamics. It measures nothing the audio thread waits for.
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
    void pushInput (const float* left, const float* right, int numSamples) noexcept { inputTap.push (left, right, numSamples); }
    void pushMine (const float* left, const float* right, int numSamples) noexcept { mineTap.push (left, right, numSamples); }
    void pushReference (const float* left, const float* right, int numSamples) noexcept { referenceTap.push (left, right, numSamples); }

    /** What went into the phase repair and what came out of it, in step with each other. Both are
        queued or neither is, so the two stay in step whatever this thread is kept from. Nothing is
        queued while no window is open.
    */
    void pushPhase (const float* inLeft, const float* inRight, const float* outLeft, const float* outRight, int numSamples) noexcept
    {
        if (! analyzerActive.load (std::memory_order_acquire)
            || phaseInTap.getFreeSpace() < numSamples || phaseOutTap.getFreeSpace() < numSamples)
            return;

        // The reader goes by what is in the second: by then the first has as much.
        phaseInTap.push (inLeft, inRight, numSamples);
        phaseOutTap.push (outLeft, outRight, numSamples);
    }

    /** My loudness over the last half minute that was not silence, LUFS; minus infinity until
        there is enough to say. Any thread.
    */
    float getMineRecentLoudness() const noexcept { return mineRecent.load (std::memory_order_acquire); }

    //==============================================================================
    // The message thread.

    /** The spectra are only worked out while a window is there to show them. */
    void setAnalyzerActive (bool shouldBeActive) noexcept { analyzerActive.store (shouldBeActive, std::memory_order_release); }

    /** The reference is another one now, or another region of it: how its channels agree, which is
        kept while it is stopped, was of what played before.
    */
    void forgetReferenceCoherence();

    /** Starts my integrated loudness, range and peak afresh. */
    void resetMine() noexcept { resetRequested.store (true, std::memory_order_release); }

    MeterSnapshot getMeters() const;
    SpectrumSnapshot getSpectra() const;

    /** My input as a match would take it now. Not from the audio thread. */
    Capture getCapture() const;

    /** The same minute of my input as audio, which is what the dynamics half of a match is made
        from. It has its own lock: any thread but the audio thread may freeze and read it.
    */
    CaptureBuffer& getRawCapture() noexcept { return raw; }

    /** How much audio the queues have had to drop. (Not the pair around the phase repair, which
        only the window looks at.)
    */
    int getDroppedSamples() const noexcept { return inputTap.getDropped() + mineTap.getDropped() + referenceTap.getDropped(); }

    /** Measures whatever is queued, now, on the calling thread (never the audio thread). The
        thread does this by itself every few milliseconds; the tests do not wait for it.
    */
    void drain();

    /** How long the long-term spectrum looks back, in seconds, and how long the capture does. */
    static constexpr int longTermSeconds = 30;
    static constexpr int captureSeconds = 60;

private:
    void run() override;
    void drainPhase (bool analyzer);

    AudioTap inputTap, mineTap, referenceTap;
    AudioTap phaseInTap, phaseOutTap;           // only ever filled as a pair: pushPhase()

    mutable juce::CriticalSection stateLock;    // the meters and spectra: this thread, prepare() and getCapture()
    double sampleRate = 0.0;
    dsp::LoudnessMeter mineMeter, referenceMeter;
    dsp::StereoMeter mineStereo, referenceStereo, arriving, afterPhase;
    dsp::CoherenceMeter mineCoherence, referenceCoherence;
    dsp::LiveTrace mineTrace, referenceTrace;
    dsp::LongTermFramer inputFramer, mineFramer;
    SpectrumHistory inputHistory, mineHistory;
    CaptureBuffer raw;                          // the input as audio; written with stateLock held, read under its own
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
    std::atomic<bool> referenceForgotten { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Analysis)
};

} // namespace proref::engine
