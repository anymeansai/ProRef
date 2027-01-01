#pragma once

#include "Fft.h"
#include "PhaseJudge.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

/** Phase repair between the two channels of a stream: where the right channel, or a range of it, is
    upside down against the left, so that the two cancel in mono, it is turned back; and so is its
    low end, whatever the angle.

    The stream is looked at in overlapping frames. Every frame is summed up in ten ranges, about an
    octave each, and in one more for all that lies under 120 Hz. PhaseJudge decides from that which
    ranges, or whether the whole right channel, are at fault, and by what angle the low end is. A
    range is turned as one: no part of the music is split but where a turned range meets one that
    is not, and that border is laid where it costs least.

    The only thing done is a turn of the right channel's frequencies: half a turn, its polarity, and
    in the low end the angle found. No level is changed. The left channel is only delayed: its output
    is its input `latency()` samples later, the bits as they came. So is the right channel's while no
    frame with a turn in it covers the output.

    A turn comes and goes by five degrees a hop, on the side that takes the two channels through
    agreement and not through opposition. A hit that is itself sound (a drum over an upside-down
    bass) is left alone: each frame waits three hops before it is turned, so that the gate can
    close ahead of the hit.

    Everything is allocated in prepare(). Nothing else here allocates, and nothing locks or waits.
*/
namespace proref::dsp
{

/** The sizes of the module at a sample rate. */
struct PhaseLayout
{
    static int rateScale (double rate) noexcept;    // dsp::rateScale: 1, 2 or 4
    static int frame (double rate) noexcept;        // 4096 * rateScale
    static int hop (double rate) noexcept;          // frame / 8
    static int latency (double rate) noexcept;      // frame + 4 * hop = 6144 * rateScale
};

/** What the module is doing, for whoever shows it. */
struct PhaseActivity
{
    bool correcting = false;    // a frame with a turn in it covers the output: it is not the delayed input
    bool whole = false;         // the whole right channel is taken as upside down
};

class PhaseAlign
{
public:
    PhaseAlign();
    ~PhaseAlign();

    /** Allocates everything; not for the audio thread. The block size sizes nothing: a block of
        any length is cut at the module's own steps.
    */
    void prepare (double sampleRate, int maxBlock);

    /** Audio thread: the delay line, the statistics and every turn are cleared. What was decided is
        kept, and is on trial when the music starts.
    */
    void reset() noexcept;

    /** What is decided, and what the module was given and is still waiting to try. Audio thread, or
        while nothing plays.
    */
    PhaseMemory memory() const noexcept         { return judge.memory(); }

    /** As reset(), with this for what was decided: it is applied from the music's first sample, and
        dropped where the first frames say the opposite. A memory with nothing in it, or with
        numbers that cannot be, is none. While nothing plays.
    */
    void recall (const PhaseMemory&) noexcept;

    /** As reset(), and nothing is remembered: for a new session. */
    void forgetAll() noexcept;

    /** Audio thread, before process(). Off: the turns go back, then the output is the input
        `latency()` later, bit for bit.
    */
    void setOn (bool shouldBeOn) noexcept;

    /** Audio thread, before process(). 0 to 1: how little a sound has to lose in mono before it
        counts as a fault (1: three decibels, two in the low end; 0: nothing counts, as with the
        key off). Limited to that range; a value that is not a number is 0.
    */
    void setAmount (float zeroToOne) noexcept;

    /** In place. The output is the input `latency()` samples later, with the right channel's
        faults turned.
    */
    void process (float* left, float* right, int numSamples) noexcept;

    int latency() const noexcept                { return late; }

    /** Audio thread. */
    PhaseActivity activity() const noexcept     { return shown; }

    /** For measuring, not for the plug-in: the turn, in radians, that each bin of the right
        channel was given in the last hop's frame (frame / 2 + 1 values). With it a test can give
        one part of a mix the turns the whole mix was given, and see what became of that part.
        Audio thread, between two calls of process().
    */
    const std::vector<float>& turns() const noexcept    { return appliedRight; }

private:
    static constexpr int numStages = 10;
    static constexpr int numSlots = 4;          // the frames that wait, and the one turned now
    static constexpr int numRanges = PhaseJudge::numRanges;

    // What is turned as one: the low end, each range over it, and the bins judged by nothing (DC and
    // what nobody hears), which go with the whole.
    static constexpr int numParts = numRanges - PhaseJudge::numLow + 2;
    static constexpr int rest = numParts - 1;
    static constexpr int rangeOf (int part) noexcept    { return part + PhaseJudge::numLow - 1; }

    void runStage (int stage) noexcept;
    void frameOf (int channel) noexcept;
    void spectrumOf (int channel) noexcept;
    void layBorder (int range) noexcept;
    void layLowEnd() noexcept;
    float gainOfPlace (int step) const noexcept;
    void measure() noexcept;
    void decide() noexcept;
    void turn() noexcept;
    void correction() noexcept;
    float borderOf (int part) const noexcept;
    void addCorrection() noexcept;
    void forget() noexcept;

    double rate = 0.0;
    int size = 0, bins = 0, hop = 0, late = 0;
    int low = 1, high = 1, lowEnd = 1;          // bins: the first and the last judged, the low end's last
    float usualBlend = 0.0f, leanBlend = 0.0f;
    double powerScale = 1.0;

    std::unique_ptr<RealFft> fft;
    std::vector<float> window;
    AlignedFloats time;

    // The input as it came, for the delay and for the frames.
    std::array<std::vector<float>, 2> ring;
    std::uint32_t ringMask = 0, writePosition = 0;

    // What the turns add to the delayed right channel.
    std::vector<float> added;
    std::uint32_t addedMask = 0;

    // The spectra and the gates of the frames that wait to be turned.
    std::array<std::vector<float>, 2> real, imaginary;          // [channel][slot * bins + bin]
    std::array<std::array<float, numParts>, numSlots> gates {};

    std::vector<float> appliedRight, correctionReal, correctionImaginary;

    PhaseJudge judge;
    std::array<PhaseReading, numRanges> readings {};
    PhaseReading lowReading;
    std::array<float, numParts> turned {}, held {};             // each part's turn, and how much of it it is given
    std::array<float, numParts> borders {};                     // where each part's turn passes into the next one's: a bin

    // The first bin of each range, and one past the last range's last: an octave's, and as laid.
    std::array<int, numRanges + 1> octave {}, firstBin {};
    std::vector<float> usual;                                   // near the borders: the power, averaged,
    std::vector<float> lean;                                    // and Re (L conj R), of that of the bins beside it

    bool lowWasOn = false;                                      // in the last hop

    // Where the low end's turn passes into the next range's: bins over the low end's last, the place
    // tried last, and Re and Im (L conj R) of the bins there, of the power of all of them.
    int place = 0, tried = 0;
    float placeAll = 0.0f;
    std::array<float, 11> placeReal {}, placeImaginary {};

    // The clock.
    int hopPosition = 0;
    std::int64_t hopIndex = 0;                  // hops finished
    std::int64_t lastLiveHop = -1000;           // the last hop in which a frame with a turn in it was added
    std::array<int, numStages> stageAt {};
    bool toAdd = false;                         // a correction waits in `time` to be added
    bool running = false;                       // frames are being looked at
    bool anyTurn = false;                       // some bin's turn is not nothing
    bool outputLive = false;                    // the hop being put out is covered by a frame with a turn in it
    bool wantOn = false;
    float amount = 0.7f;

    PhaseActivity shown;
};

} // namespace proref::dsp
