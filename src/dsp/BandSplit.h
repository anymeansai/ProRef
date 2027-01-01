#pragma once

#include "Fft.h"
#include "Loudness.h"
#include "Spectrum.h"

#include <array>
#include <cmath>
#include <vector>

/** The four bands that everything after the EQ works on: lows, low mids, high mids and highs,
    crossing at 120 Hz, 800 Hz and 5 kHz.

    Two splits, one for each Latency Mode. Mastering: three linear-phase low-passes, 2047 taps at
    44.1 and 48 kHz (twice and four times that at the higher rates), and the bands made by taking
    one low-pass from the next, so that they add up to the input exactly, late by the length of
    one low-pass. Low latency: a Linkwitz-Riley tree, 24 dB an octave, which is not late at all;
    its bands add up to the input with its phase turned (an all-pass), not to the input itself.

    Own design. Each crossing of the linear-phase split is two octaves wide: an edge that gentle
    suits gains that move, and a note that sits on a crossing is shared by two bands that stay in
    step with each other, in both splits.
*/
namespace proref::dsp
{

/** Where the bands are, and how long the linear-phase split is at each sample rate. */
struct BandLayout
{
    static constexpr int numBands = 4;
    static constexpr std::array<double, 3> crossovers { 120.0, 800.0, 5000.0 };

    /** The linear-phase split works in blocks of this many samples, at every rate. */
    static constexpr int block = 1024;

    /** Taps of one low-pass: an odd number, so that its middle is a sample. */
    static int taps (double rate) noexcept         { return 2048 * rateScale (rate) - 1; }

    /** How late the linear-phase split is: half a low-pass and the block it is worked out in
        (at the higher rates zeros before the taps make up the rest, so that it is as long in
        time at 96 and 192 kHz as at 48 kHz: about 43 ms).
    */
    static int latency (double rate) noexcept      { return 2048 * rateScale (rate) - 1; }

    /** A low-pass as the split holds it: zeros that make up the latency, the taps, one zero. */
    static int kernelLength (double rate) noexcept { return 1024 * (3 * rateScale (rate) - 1); }

    /** How much audio the linear-phase split has to be given before its bands are those of a
        split that has been running all along.
    */
    static int warmSamples (double rate) noexcept  { return 3072 * rateScale (rate); }

    /** What a low-pass at `crossover` should let through at `hz`, 0 to 1: everything an octave
        below the crossover, nothing an octave above, and half at the crossover itself.
    */
    static double edge (double hz, double crossover) noexcept;

    /** The four bands' wanted gains at `hz`, low band first: for weighting spectra. The
        linear-phase split's, and the tree's.
    */
    static std::array<double, numBands> firBands (double hz) noexcept;
    static std::array<double, numBands> treeBands (double hz) noexcept;
};

/** Where a split writes its bands: [band][channel], low band first. */
using BandBlock = std::array<std::array<float*, 2>, BandLayout::numBands>;

/** A sample as the splits' filters are given it: silence in place of anything that is not a
    number, or is too large to be sound (two hundred decibels over full scale). One such sample
    would otherwise be in everything a filter puts out for as long as it remembers, and the bands
    could stop being numbers; this way they never do.
*/
inline float cleanSample (float sample) noexcept
{
    return std::abs (sample) <= 1.0e10f ? sample : 0.0f;
}

/** The three low-passes of the linear-phase split for a sample rate, each kernelLength() long:
    the first at 120 Hz, the last at 5 kHz. Each is the same read backwards about its middle tap,
    and its taps add up to one. Not for the audio thread.
*/
void designBandKernels (double rate, std::array<std::vector<float>, 3>& kernels);

//==============================================================================
/** Mastering: linear phase. The bands add up to the input, 2048 * rateScale - 1 samples late.

    The three low-passes share one record of the input: each block of 1024 samples is turned
    into a spectrum once, and each low-pass is that spectrum and the ones before it against its
    own parts. prepare() never while audio runs; process(), processDelayOnly() and reset() on
    one thread: nothing is allocated, nothing waits. Whoever needs a split on another thread
    has its own.
*/
class FirBandSplit
{
public:
    FirBandSplit();

    /** Designs the low-passes of this rate (unless it is the rate they were last designed for)
        and forgets the audio that has passed. Allocates. Until it has been called the bands are
        silent and nothing is late.
    */
    void prepare (double sampleRate);

    /** Forgets the audio that has passed. */
    void reset() noexcept;

    /** The four bands of the input, and beside them the input itself, both late by the latency:
        `delayedLeft` and `delayedRight` receive it exactly as it came, bit for bit (they may be
        nullptr if it is not wanted, or the input's own buffers). The bands add up to it, except
        that they hold silence where a sample was not fit to be filtered (see cleanSample).
    */
    void process (const float* left, const float* right, int numSamples,
                  float* delayedLeft, float* delayedRight, const BandBlock& bands) noexcept;

    /** Only the delayed input: for when the bands are not wanted at all. The filters' own
        record of the input is not kept up meanwhile, so the next process() starts them from
        silence, and the bands are whole again warmSamples() later.
    */
    void processDelayOnly (const float* left, const float* right, int numSamples,
                           float* delayedLeft, float* delayedRight) noexcept;

    /** Forgets what the filters have heard, and not what the delay holds: for when the bands are
        no longer wanted and the delay still is.
    */
    void forgetBands() noexcept         { forgetFilters(); }

private:
    struct Channel
    {
        std::vector<float> ring;                    // the input as it came, for the delay
        AlignedFloats window;                       // the block before, then the one being filled
        AlignedFloats line;                         // the spectra of the last `parts` windows
        std::array<AlignedFloats, 3> pending;       // per low-pass: the output due while this block fills
    };

    void complete (Channel&) noexcept;
    void forgetFilters() noexcept;

    double preparedRate = 0.0;
    int latency = 0;
    int parts = 0;                                  // blocks in a low-pass; 0 until prepared
    int firstPart = 0;                              // the parts before this one are all zeros
    int ringMask = 0, writePosition = 0;
    int fill = 0;                                   // samples in the block being filled
    int newest = 0;                                 // where in the line the latest spectrum is
    bool blank = true;                              // the filters have heard nothing since they were made to forget
    bool stale = false;                             // they have, and only the delay has been kept up since
    std::array<AlignedFloats, 3> spectra;           // per low-pass: its parts that are not zeros, scaled for the way back
    std::array<Channel, 2> channels;
    RealFft fft;
    AlignedFloats sum, time;
};

//==============================================================================
/** Low latency: Linkwitz-Riley, 24 dB an octave. The bands add up to an all-pass of the input.

    A tree: the input is parted at 800 Hz, and each half again, at 120 Hz and at 5 kHz. Each
    half also goes through the phase turn of the other half's crossover, which is what keeps all
    four bands in step, so that they add up to the input with nothing changed but its phase.
    Fourteen second-order sections a channel, in double precision: in single precision the
    120 Hz sections would be off their frequency and noisy at 192 kHz.

    What the sections remember of a sound that has stopped is made nothing once it has died away
    (see process()), so the tree stays fast through a silence on any thread, with no help from
    whoever calls it. Threads as FirBandSplit.
*/
class TreeBandSplit
{
public:
    /** Designs the sections of this rate and forgets the audio that has passed. Until it has
        been called the bands are silent.
    */
    void prepare (double sampleRate);

    /** Forgets the audio that has passed. */
    void reset() noexcept;

    /** The four bands of the input, not late at all. Anything not fit to be filtered goes in as
        silence (see cleanSample).
    */
    void process (const float* left, const float* right, int numSamples, const BandBlock& bands) noexcept;

    /** True when the sections remember nothing of the audio that has passed: after prepare()
        and reset(), and from about a seventh of a second after the input has gone silent. The
        bands are then silent too, and stay so until there is sound again.
    */
    bool isAtRest() const noexcept;

private:
    /** A second-order section and what it remembers. */
    struct Section
    {
        double process (double x) noexcept
        {
            const auto y = coefficients.b0 * x + s1;
            s1 = coefficients.b1 * x - coefficients.a1 * y + s2;
            s2 = coefficients.b2 * x - coefficients.a2 * y;
            return y;
        }

        BiquadCoefficients coefficients { 0.0, 0.0, 0.0, 0.0, 0.0 };    // nothing through, until designed
        double s1 = 0.0, s2 = 0.0;
    };

    /** A Linkwitz-Riley filter of 24 dB an octave is the same Butterworth section twice. */
    using Pair = std::array<Section, 2>;

    struct Channel
    {
        Pair middleLow, middleHigh;                 // the first parting, at the middle crossover
        Section turnOfTop, turnOfBottom;            // on each half, the phase turn of the other half's crossover
        Pair bottomLow, bottomHigh;                 // the lower half parted at the bottom crossover
        Pair topLow, topHigh;                       // the upper half parted at the top crossover
    };

    /** How often, in samples, the sections are looked over for what has died away. */
    static constexpr int settleEvery = 256;

    void settle() noexcept;

    std::array<Channel, 2> channels;
    int untilSettled = settleEvery;                 // samples to the next look
};

} // namespace proref::dsp
