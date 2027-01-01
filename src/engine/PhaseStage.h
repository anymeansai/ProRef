#pragma once

#include "dsp/PhaseAlign.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>
#include <vector>

namespace proref::engine
{

/** The controls of the phase repair, as the parameters have them. */
struct PhaseControls
{
    float amount = 0.0f;                        // 0 to 1: how little a sound has to lose in mono to be turned
    bool on = false;                            // the module's power key
};

/** The phase repair's place in the chain: the first thing my signal goes through, before the EQ.

    It works in Mastering alone. There my signal goes through dsp::PhaseAlign, which turns back
    what is upside down between the two channels, and is late by it whether its key is on or off.
    In Low latency my signal passes as it is, at once: the repair has to look ahead, and there is
    no version of it that does not.

    With the key off, bypassed, or with nothing at fault, what leaves is what came, bit for bit
    and equally late. The module goes back to that by itself: nothing here is ever a blend of my
    signal with the repaired one, but for the 30 ms in which one latency mode gives way to the
    other, or a plug-in that has just been activated to its module.

    Audio thread only, but for prepare(). Nothing here allocates, locks or waits once prepared.
*/
class PhaseStage final
{
public:
    PhaseStage() = default;

    /** Before audio starts, and whenever the sample rate changes. Never while audio runs. */
    void prepare (double sampleRate, int maxBlockSize);

    /** How late the stage's output is at a sample rate, in samples: by the latency mode alone. */
    static int latencyFor (double sampleRate, bool lowLatency) noexcept;

    /** In place. `lowLatency` is the mode the EQ after it plays in. When it is not the one
        before, the two are crossed; into Mastering only once the module has been given as much
        audio as it is late. With `bypass` the module is told that its key is off.
    */
    void process (float* left, float* right, int numSamples, bool lowLatency, bool bypass, const PhaseControls&) noexcept;

    /** The input, as late as the stage is, and nothing else: for a plug-in that is locked. (The
        delay is fed in either mode, locked or not: whenever the plug-in is locked, and whenever
        its latency mode changes while it is, my signal of just before is there to be heard.)
    */
    void processLocked (float* left, float* right, int numSamples, bool lowLatency) noexcept;

    /** The audio stops and starts again somewhere else. */
    void reset() noexcept;

    /** What came into the stage for the last block given to process(), in step with what the
        stage made of it: as late, in Mastering, and as it came in Low latency. It lasts until
        the next call. nullptr after a block longer than prepare() was told, and after a locked one.
    */
    const float* dryLeft() const noexcept       { return dryHeld ? dry[0].data() : nullptr; }
    const float* dryRight() const noexcept      { return dryHeld ? dry[1].data() : nullptr; }

    /** What the module is doing with what is heard now. Nothing in Low latency. */
    dsp::PhaseActivity activity() const noexcept    { return running && cross > 0 ? module.activity() : dsp::PhaseActivity {}; }

    static constexpr double fadeSeconds = 0.030;

private:
    void start (bool besideTheLateSignal) noexcept;
    void follow (bool lowLatency) noexcept;
    int untilSomethingChanges() const noexcept;
    void render (float* left, float* right, int count, int place) noexcept;
    void moveOn (int count) noexcept;
    void keep (const float* left, const float* right, int count) noexcept;
    void delay (const float* left, const float* right, int count, int place) noexcept;

    double rate = 0.0;                          // 0 until prepared
    int capacity = 0;                           // the most samples worked on in one go
    int late = 0;                               // how late the module is
    int fadeSamples = 1440;

    dsp::PhaseAlign module;
    std::array<std::vector<float>, 2> repaired; // what the module makes, while it is not all that is heard

    // My signal as it came, as late as the module: for a locked plug-in, and for whoever measures
    // what the stage was given. Kept up in every state.
    std::array<std::vector<float>, 2> ring;
    std::uint32_t ringMask = 0, writePosition = 0;
    int fed = 0;                                // how many samples it holds since prepare() or reset(), up to `late`
    std::array<std::vector<float>, 2> dry;
    bool dryHeld = false;

    bool running = false;                       // the module is given audio
    int warmLeft = 0;                           // samples until it can be heard
    int cross = 0, crossGoal = 0;               // how far over to the module the output is, 0 to fadeSamples
    bool besideLate = false;                    // beside it is my signal as late as the module, and not as it comes

    bool started = false;                       // audio has run since prepare() or reset()
    bool locked = false;                        // the last audio was a locked plug-in's
    bool lockedLowLatency = false;              // and in this mode

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PhaseStage)
};

} // namespace proref::engine
