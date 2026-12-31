#pragma once

#include "RealtimeHandoff.h"
#include "dsp/Convolver.h"
#include "dsp/EqDesign.h"
#include "dsp/MatchCurve.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace proref::engine
{

/** What a press of MATCH keeps: my spectrum as it was captured and the reference's as it was
    then. Everything the EQ does is worked out from these two, so the Amount, the Smooth control
    and the action region can be changed afterwards without matching again. Saved with the session.
*/
struct MatchData
{
    bool valid = false;
    dsp::GridSpectrum mine {}, reference {};    // long-term spectra, as power
    double mineSeconds = 0.0;                   // how much of my audio the capture was
    juce::String referenceName;                 // what it was matched to, to show
};

/** The controls of the EQ match, as the parameters have them. */
struct ToneSettings
{
    float amount = 0.5f;            // 0 to 1: how much of the curve, in dB
    int smooth = dsp::defaultSmoothIndex;   // which of dsp::smoothWidths
    float lowHz = 20.0f;            // the action region
    float highHz = 20000.0f;
    bool on = true;                 // the module's power button
    bool lowLatency = false;        // minimum phase instead of linear

    bool operator== (const ToneSettings& o) const noexcept
    {
        return juce::exactlyEqual (amount, o.amount) && smooth == o.smooth && juce::exactlyEqual (lowHz, o.lowHz)
            && juce::exactlyEqual (highHz, o.highHz) && on == o.on && lowLatency == o.lowLatency;
    }

    bool operator!= (const ToneSettings& o) const noexcept { return ! (*this == o); }
};

/** The FIR of a match for the controls as they are: the designer's length of `taps`, and into
    `responseDb` what it really does at each point of the grid. False if there is nothing for it
    to do (no match, the module off, an Amount of nothing): `taps` are then left as they are and
    the response is flat. The EQ itself is made with this, and so is the EQ that the dynamics
    match hears my mix through while it solves.
*/
bool makeToneTaps (const MatchData&, const ToneSettings&, dsp::EqPhase, dsp::EqDesigner&,
                   std::vector<float>& taps, dsp::GridCurve& responseDb);

/** What the window shows of the EQ match. */
struct ToneView
{
    bool matched = false;           // there is a match to scale
    bool active = false;            // the EQ is changing the sound
    dsp::GridCurve target {};       // the whole curve, at an Amount of 100 %, in dB
    dsp::GridCurve applied {};      // what the EQ really does now, in dB
    float offsetDb = 0.0f;          // how much louder the reference was than me
    juce::String referenceName;
    int revision = 0;               // goes up whenever anything above changes
};

/** The EQ match: the module that makes my tone the reference's.

    Three parties. The message thread gives it a match (or takes it away) and the processor's
    parameters. Its own thread turns those into a FIR whenever any of them changes, off the audio
    thread. The audio thread runs the FIR, fading from each one to the next, and always has the
    unprocessed signal beside it, equally late, for the bypass.

    How late that is depends on the latency mode alone: never on whether there is a match, on the
    Amount or on the power button.
*/
class ToneMatch final : private juce::Thread
{
public:
    /** `readSettings` is asked for the controls whenever the FIR might need making again; it is
        called on this object's thread and on whichever thread calls update().
    */
    explicit ToneMatch (std::function<ToneSettings()> readSettings);
    ~ToneMatch() override;

    /** Stops the module's thread: nothing is made any more, and neither onLatencyModeChange
        nor onLook is called by it again. For its owner's destructor.
    */
    void shutdown();

    /** Called, on whichever thread makes the FIR, when the latency mode it is made for is not
        the one before: the module is as late as the new mode says from then on.
    */
    std::function<void()> onLatencyModeChange;

    /** Called at the end of every update(), on whichever thread that is, when the FIR is the
        one for the settings as they are. The module's own thread comes by here every 15 ms
        or so: for what its owner has to look at that often, and that a change of the settings
        does not bring up by itself. It must not call back into the module.
    */
    std::function<void()> onLook;

    /** Before audio starts, and whenever the sample rate changes. Never while audio runs. The
        FIR for the settings as they are is ready when this returns.
    */
    void prepare (double sampleRate, int maxBlockSize);

    /** How late the module's output is at a sample rate, in samples. */
    static int latencyFor (double sampleRate, bool lowLatency) noexcept;

    //==============================================================================
    // Any thread but the audio thread.
    void setMatch (const MatchData&);
    void clearMatch();
    MatchData getMatch() const;
    ToneView getView() const;

    /** Makes the FIR for the settings as they are now, on the calling thread, if it is not made
        already. The module's own thread does this by itself within a few milliseconds; the
        tests, a restored session and an offline bounce do not wait for it.
    */
    void update();

    //==============================================================================
    // The audio thread.

    /** Takes the FIR that is waiting, if there is one: what process() does first by itself. For
        whatever comes before the EQ in the chain and has to know, for this very block, which
        latency mode the EQ is in. Once a block, before process() or processLocked().
    */
    void beginBlock() noexcept;

    /** In place. With `bypass` the output is the input, as late as the module is; going in and
        out of bypass is a short fade.
    */
    void process (float* left, float* right, int numSamples, bool bypass) noexcept;

    /** The input, as late as the module is, and nothing else: for a plug-in that is locked. */
    void processLocked (float* left, float* right, int numSamples) noexcept;

    /** True when the FIR that plays, or the one being faded to, is Low latency's. What comes
        after the EQ in the chain follows this, and not the parameter: it changes with the
        audio, on the sample where the EQ itself starts to change.
    */
    bool runsLowLatency() const noexcept;

    /** The audio stops and starts again somewhere else. */
    void reset() noexcept;

    static constexpr double fadeSeconds = 0.030;

private:
    using Kernel = std::unique_ptr<dsp::ConvolverKernel>;
    using Handoff = RealtimeHandoff<Kernel>;

    void run() override;
    void design (const ToneSettings&, bool direct);         // with designLock held
    void takeKernel() noexcept;
    void handBackRetired() noexcept;

    std::function<ToneSettings()> readSettings;

    // The designing side.
    juce::CriticalSection designLock;
    double sampleRate = 0.0;
    std::unique_ptr<dsp::EqDesigner> designer;
    dsp::ConvolverKernel::Builder builder;
    std::vector<float> taps;
    MatchData match;
    dsp::MatchCurve target;
    ToneSettings designed;
    bool anythingDesigned = false;
    std::atomic<bool> dirty { false };

    mutable juce::CriticalSection viewLock;
    ToneView view;

    // Between the two.
    Handoff handoff;

    // The audio thread's own.
    dsp::Convolver convolver;
    std::array<Handoff::Node*, 4> held {};      // the nodes whose kernels the convolver has
    std::array<bool, 4> returning {};           // those it has finished with, on their way back
    std::array<std::vector<float>, 2> dry;
    int fadeSamples = 1440;
    float bypassMix = 0.0f;                     // 0: the EQ; 1: the unprocessed signal
    bool started = false;                       // audio has run since prepare() or reset()
    bool begun = false;                         // beginBlock() has been called for the block to come
    bool locked = false;                        // the last audio was a locked plug-in's
    int unheard = 0;                            // after that: samples until the FIR has heard its own length

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ToneMatch)
};

} // namespace proref::engine
