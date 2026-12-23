#pragma once

#include "RealtimeHandoff.h"
#include "dsp/BandDynamics.h"
#include "dsp/BandSplit.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace proref::engine
{

/** The controls of the dynamics match, as the parameters have them. */
struct BandControls
{
    float dynamicsAmount = 0.0f;                // 0 to 1: how much of what the match found
    bool dynamicsOn = false;                    // the module's power key
};

/** The band split everything after the EQ shares, and what is done to each band.

    My signal is parted into four bands, each band is given a gain that moves with its own level
    (the dynamics match: dsp::BandDynamics says which gain, a program from the match says how),
    and the bands are added up again. There are two splits, one for each Latency Mode: Mastering
    has the linear-phase one and is late by it, Low latency the tree, which is not late at all.

    Two parties. Whoever makes a match gives a program (or takes it away), on any thread but the
    audio thread. The audio thread plays it: it never allocates, frees or waits, and always has
    my signal as it came beside the bands, equally late, for the bypass and for the fades.

    The bands are listened to whenever audio runs, with a program or without: a gain computer
    needs a second or two of what came before to know where a band stands, and that way it knows
    by the time a program arrives. Until one arrives every gain is exactly nothing, and what
    leaves is what came in, bit for bit.

    How late the output is depends on the latency mode alone: never on whether there is a
    program, on the Amount or on the power key.
*/
class BandEngine final
{
public:
    BandEngine();
    ~BandEngine();

    /** Before audio starts, and whenever the sample rate changes. Never while audio runs. A
        program given before is given up: whoever gave it gives it again.
    */
    void prepare (double sampleRate, int maxBlockSize);

    /** How late the engine's output is at a sample rate, in samples. */
    static int latencyFor (double sampleRate, bool lowLatency) noexcept;

    //==============================================================================
    // Any thread but the audio thread.

    /** What the dynamics are to do from now on. One that is not valid, or none at all, means
        nothing: the bands are left as they are.
    */
    void giveDynamics (std::unique_ptr<dsp::DynamicsProgram>);

    /** Frees what the audio thread has finished with. giveDynamics() does this by itself. */
    void collect();

    /** What the bands are getting now, in dB, low band first: for the window. Nothing while the
        dynamics are not heard. It is the last block's word, and stays that when the host stops
        calling: see getBlockCount().
    */
    std::array<float, dsp::BandLayout::numBands> getGainsDb() const noexcept;

    /** How many blocks the audio thread has been given, counted round and round: one more for
        each, and the same for as long as the host does not call. For the window, which tells
        from it whether anything is playing at all.
    */
    std::uint32_t getBlockCount() const noexcept    { return blockCount.load (std::memory_order_relaxed); }

    //==============================================================================
    // The audio thread.

    /** In place. `lowLatency` says which split plays; when it is not the one before, the other
        is started beside it and the two are crossed. With `bypass` the output is the input, as
        late as the engine is; going in and out of bypass is a short fade.
    */
    void process (float* left, float* right, int numSamples, bool lowLatency, bool bypass, const BandControls&) noexcept;

    /** The input, as late as the engine is, and nothing else: for a plug-in that is locked. */
    void processLocked (float* left, float* right, int numSamples, bool lowLatency) noexcept;

    /** The audio stops and starts again somewhere else. */
    void reset() noexcept;

    static constexpr double fadeSeconds = 0.030;

    /** How much audio a split is given before anything is made of its bands, when it is started
        while audio runs, in samples: what the linear-phase split says it needs, and a tenth of a
        second for the tree.
    */
    static int warmSamplesFor (double sampleRate, bool lowLatency) noexcept;

private:
    using Program = std::unique_ptr<dsp::DynamicsProgram>;
    using Handoff = RealtimeHandoff<Program>;
    static constexpr int numBands = dsp::BandLayout::numBands;

    /** One band of one split: how loud it is, and the gain it is given. */
    struct Band
    {
        void reset() noexcept;

        dsp::CellMeter meter;
        dsp::BandDynamics dynamics;
        float from = 1.0f, goal = 1.0f;         // the gain at the start and at the end of the cell being played
        float goalDb = 0.0f;                    // `goal` in dB
        float heldDb = 0.0f;                    // while a new program takes over: the gain it found the band at
        int crossLeft = 0;                      // cells until the new program has taken over
        int position = 0;                       // samples of the cell that have been played
    };

    /** One split and everything that goes with it. Idle: not given any audio, and reset.
        Warming: given audio, but its bands are not whole yet, so nothing is made of them.
        Running: its bands are listened to, and played if there is a program.
    */
    struct Path
    {
        enum class State { idle, warming, running };

        State state = State::idle;
        bool tree = false;                      // the low-latency split's
        int warmLeft = 0;                       // samples until its bands are whole
        int mix = 0, mixGoal = 0;               // how much of the bands' gains is heard, 0 to fadeSamples
        std::array<Band, numBands> bands;
        std::array<std::array<std::vector<float>, 2>, numBands> buffers;
        dsp::BandBlock block {};
        std::array<std::vector<float>, 2> wet;  // what the gains add to my signal (Mastering), or the bands with their gains (Low latency)
    };

    void takeProgram() noexcept;
    void retire (Handoff::Node*) noexcept;
    void handBackRetired() noexcept;
    void start (int path) noexcept;
    void leave (int path) noexcept;
    void follow (int wanted) noexcept;
    void setGoals (bool bypass, const BandControls&) noexcept;
    void letGoIfUnheard() noexcept;
    int untilSomethingChanges() const noexcept;
    void render (float* left, float* right, int count) noexcept;
    void play (Path&, int count) noexcept;
    void endCell (const Path&, Band&, size_t band, int sample) noexcept;
    void moveOn (int count) noexcept;
    void publish() noexcept;
    float amountAfter (int samples) const noexcept;

    /** True if any of the path's gains reaches the output in the samples that come next. */
    static bool isHeard (const Path& path) noexcept { return path.state == Path::State::running && (path.mix > 0 || path.mixGoal > 0); }

    // Between the two parties.
    juce::CriticalSection giveLock;             // never taken by the audio thread
    Handoff handoff;
    std::array<std::atomic<float>, numBands> shownDb;
    std::atomic<std::uint32_t> blockCount { 0 };

    // The audio thread's own.
    double rate = 0.0;                          // 0 until prepared
    int capacity = 0;                           // the most samples worked on in one go
    int cellSamples = 32;
    int fadeSamples = 1440;
    int swapCells = 45;                         // how long a new program takes to take over from the one before

    dsp::FirBandSplit fir;
    dsp::TreeBandSplit treeSplit;
    std::array<Path, 2> paths;                  // Mastering's, Low latency's
    std::array<std::vector<float>, 2> late;     // my signal as late as the linear-phase split, while both splits run

    int playing = 0;                            // the path that is heard
    int incoming = -1;                          // the path that is to be heard instead, or -1
    int cross = 0, crossGoal = 0;               // how far over to the incoming path the output is, 0 to fadeSamples

    Handoff::Node* held = nullptr;              // the program being played
    bool clearing = false;                      // it is to go: once it is no longer heard
    std::array<Handoff::Node*, 4> retired {};   // nodes on their way back

    float amountFrom = 0.0f, amountTo = 0.0f;   // the Amount moves from one to the other
    int amountPosition = 0;                     // samples of that move that are done, up to fadeSamples

    bool started = false;                       // audio has run since prepare() or reset()
    bool locked = false;                        // the last audio was a locked plug-in's
    bool lockedLowLatency = false;              // and in this mode

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BandEngine)
};

} // namespace proref::engine
