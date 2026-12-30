#pragma once

#include "Fft.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

/** Polarity repair between the two channels of a stream: where the right channel, or one part of
    it, is upside down against the left, so that the two cancel in mono, it is turned back.

    The stream is looked at in overlapping frames. For every frequency the module keeps, over
    about three seconds, how much the two channels would lose when added: the fault share
    F = -2 Re (L conj R) / (|L|^2 + |R|^2), which is +1 for the same sound upside down, 0 for
    two sounds that have nothing in common and -1 for the same sound the right way up. A spectral
    peak whose share stays high, and is too steady to be chance, is at fault; so is the whole
    right channel when the whole spectrum says so and no octave says the opposite.

    The only thing done is half a turn of the right channel's frequencies: its polarity. The left
    channel is only delayed: its output is its input `latency()` samples later, the bits as they
    came. So is the right channel's while no frame with a turn in it covers the output.

    A turn comes and goes by five degrees a hop. A frame that is itself sound where the averages
    say fault (a drum hit over an inverted bass) is turned less, or not at all: each frame waits
    three hops before it is turned, so that the gate can close ahead of the hit.

    Two rules bring the module to rest on material where its decisions would not hold still. The
    whole channel is taken only on a rise of its share, not where the share hovers at the border.
    And while the decisions of the peaks, counted together, change faster than they do on any
    part fault this was measured on (a very wide mix), the peaks stand down.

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

    /** Audio thread: the delay line, the statistics and every turn are cleared. */
    void reset() noexcept;

    /** Audio thread, before process(). Off: the turns go back, then the output is the input
        `latency()` later, bit for bit.
    */
    void setOn (bool shouldBeOn) noexcept;

    /** Audio thread, before process(). 0 to 1: how little a sound has to lose in mono before it
        counts as a fault (1: three decibels; 0: nothing counts, as with the key off). Limited to
        that range; a value that is not a number is 0.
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
    static constexpr int numOctaves = 10;

    /** What one hop's decisions go by. */
    struct Terms
    {
        float amount = 0.0f;                // 0 while the key is off
        float onAt = 1.0f, offAt = 0.5f;    // the fault share a fault is taken at, and let go at
        float floor = 0.0f;                 // averaged power under which a peak is not judged
        bool silent = true;                 // nothing to decide on
    };

    void runStage (int stage) noexcept;
    void frameOf (int channel) noexcept;
    void spectrumOf (int channel) noexcept;
    void measure() noexcept;
    void decide() noexcept;
    void decidePeaks (const Terms&) noexcept;
    void settle (int from, int to, int peak, const Terms&) noexcept;
    void turn() noexcept;
    void correction() noexcept;
    void addCorrection() noexcept;
    void forget() noexcept;
    void forgetStatistics() noexcept;

    double rate = 0.0;
    int size = 0, bins = 0, hop = 0, late = 0;
    int low = 1, high = 1, lowestPeak = 3, follower = 1;
    float alpha = 0.0f, floorRatio = 0.0f;
    double wholeLowBlend = 0.0;
    float unrestBlend = 0.0f, unrestScale = 0.0f;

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
    std::vector<float> gates;                                   // [slot * bins + bin]

    // Per bin.
    std::vector<float> powerLeft, powerRight, crossReal, crossImaginary;    // the newest frame, smoothed over bins
    std::vector<float> meanLeft, meanRight, meanReal, meanImaginary;        // their averages over time
    std::vector<double> meanSquares;                            // of the squared power, for the looks
    std::vector<float> targetRight, turnRight, appliedRight, held;
    std::vector<std::int8_t> octaveOf;                          // which of the ten octaves a bin is in
    std::vector<std::int8_t> on, gateSeen;                      // gateSeen: hops for which a waiting gate is under 1
    std::vector<float> correctionReal, correctionImaginary, scratch;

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

    // The whole.
    bool globalOn = false;                      // the whole right channel is taken as upside down
    double globalSquares = 0.0;                 // for the looks of the whole spectrum
    double wholeLow = -1.0;                     // the lowest the whole's share has lately been
    float wholeAgree = 1.0f;                    // the whole's gate for the newest frame
    std::array<bool, numOctaves> notPolarity {};

    // The peaks together.
    bool standing = false;                      // the peaks stand down
    double unrest = 0.0;                        // decisions changed and gates shut, a judged bin and second
    int unrestEvents = 0;                       // ... those of the hop being decided

    PhaseActivity shown;
};

} // namespace proref::dsp
