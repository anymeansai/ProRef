#pragma once

#include "BandDynamics.h"
#include "BandSplit.h"

#include <array>
#include <functional>
#include <vector>

/** The dynamics match's solver: from a stretch of my mix and what was measured of a reference,
    the instruction that makes each band of mine move in level the way the reference's does.

    How a band moves is told by two things. The first is how its level is spread: its loudness in
    windows of 50 ms, each against the band's own mean, put in order. Two mixes whose bands are
    spread alike are as compressed as each other, however loud either is. The second is how sudden
    its moves are: the contrast between a fast follower and a slow one. Stage 1's curve is solved
    for the first and stage 2's exponent for the second, both by trying them on the gain computer
    the audio thread runs (BandDynamics) and measuring what comes out.

    The plug-in's gain computers have been running long before a stretch begins. So everything
    here is measured and tried with one that is warm, my mix and the reference alike: before a
    stretch's first cell it is given the stretch's own first two seconds to hear, backwards. And
    an exponent is solved only where a band has sudden moves of its own, on both sides: for a
    band that only stays as it is (noise, a held note), mine or the reference's, it is exactly 1.

    Own design; see docs/BUILD_PLAN.md, 2.7. Nothing here is for the audio thread.
*/
namespace proref::dsp
{

/** A piece of audio as the gain computers see it: each band's cells (see CellMeter). */
struct LevelSeries
{
    double cellRate = 1500.0;                                // cells a second
    std::array<std::vector<float>, BandLayout::numBands> up, down;
};

/** Makes a LevelSeries from audio: a split, then the cell meters. Not for the audio thread. */
class SeriesWriter
{
public:
    enum class Split
    {
        fir,                                                 // the linear-phase bands (Mastering)
        tree                                                 // the low-latency bands
    };

    /** Allocates. `seconds` is how much audio to expect: more is taken too. */
    void prepare (double sampleRate, double seconds, Split);

    void push (const float* left, const float* right, int numSamples);

    /** After the last push: what the linear-phase split still holds back is brought out, so that
        the series is as long as the audio and in step with it. The tree holds nothing back.
    */
    void finish();

    LevelSeries series;

private:
    void take (const float* left, const float* right, int numSamples);

    static constexpr int chunk = 4096;

    FirBandSplit fir;
    TreeBandSplit tree;
    Split kind = Split::fir;
    bool prepared = false, finished = false;
    int heldBack = 0;                                        // the linear-phase split's latency
    int toDiscard = 0;                                       // of its output: what came before the audio
    std::array<CellMeter, BandLayout::numBands> meters;
    std::array<std::array<std::vector<float>, 2>, BandLayout::numBands> bands;
};

//==============================================================================
/** How a reference's levels move, per band: all the solver needs of it. Kept with its slot. */
struct ReferenceDynamics
{
    static constexpr int quantilePoints = 201;               // the levels a part u of the windows stays under: u = 0, 0.005 ... 1

    struct Band
    {
        std::array<float, quantilePoints> quantile {};       // dB against the band's own mean
        float contrast = 0.0f;                               // how sudden its moves are
        float seconds = 0.0f;                                // of windows that counted
        bool thin = true;                                    // fewer windows than 10 s of sound hold: too little to go on
    };

    bool valid = false;                                      // it has been measured
    std::array<Band, BandLayout::numBands> bands {};
};

/** The least a band needs on each side: as many windows that counted as this many seconds of
    unbroken sound hold. (Ten seconds of sound read as 9.97 in `seconds`, where each window
    stands for the half of itself that the next one does not cover: go by `thin`, not by that.)
*/
inline constexpr double dynamicsMinimumSeconds = 10.0;

/** Measures a reference, from its series through the linear-phase split. Rounded as it is saved
    (levels to 0.01 dB, the contrast to 0.001, the seconds to 0.1), so that a reference solves the
    same from a saved session as it did when it was measured.
*/
ReferenceDynamics measureReference (const LevelSeries& firSeries);

//==============================================================================
struct BandSolution
{
    bool thin = true;                                        // too little to go on: left at unity
    BandProgram program {};
    float distanceBefore = 0.0f, distanceAfter = 0.0f;       // from the reference's spread of levels, in dB
    float seconds = 0.0f;                                    // the smaller side's
};

struct DynamicsSolution
{
    bool valid = false;                                      // at least one band is not thin
    bool mineThin = false;                                   // every thin band was thin on my side
    std::array<BandSolution, BandLayout::numBands> bands {};
};

/** Solves all four bands. `mineFir` and `mineTree` are the same stretch of my mix through the two
    splits: the curve and the exponent are solved on the first, and the second gives the tree's
    bands their own anchors and make-up, so that the Low latency mode plays the same match.

    Everything in the answer is rounded as it is saved (decibels to 0.01, the exponent to 0.001)
    before the last measurements are made with it: what is saved is exactly what plays. The same
    series give the same answer, bit for bit, on any thread. `shouldStop` is asked now and then
    (it may be empty); once it says yes the answer is not valid.
*/
DynamicsSolution solveDynamics (const LevelSeries& mineFir, const LevelSeries& mineTree,
                                const ReferenceDynamics& reference,
                                const std::function<bool()>& shouldStop);

//==============================================================================
/** A stage 1 curve while it is being worked on: gain in dB at each point of a BandProgram's curve. */
using LevelCurve = std::array<double, DynamicsLayout::curvePoints>;

/** The part of the level axis that a band's own levels cover, in dB against its mean. */
struct LevelRange
{
    double lowDb = -10.0, centreDb = 0.0, highDb = 5.0;
};

/** Brings a curve inside what every stage 1 curve keeps to. The solver passes each curve it
    tries through this; it is here for the tests to hold it to its word.

    The slope (decibels out for each decibel in) is held between DynamicsLayout's limits, and
    the curve put together again from its slopes outwards from the centre of the range, where
    it keeps its own value (or the nearest to it inside -12 to +9 dB). Outside
    the range, where there were too few levels to go by, it carries on level, except that a boost
    at the low end is taken away again further down. Nothing leaves -12 to +9 dB. And the gain is
    never above half a decibel for each decibel over the curve's lowest level: what lies 40 dB
    under the band (a tail dying away, the noise floor) is never lifted.

    `smoothSlope`: the slope is smoothed first, as for a curve read straight off the levels.
*/
LevelCurve shapedCurve (const LevelCurve& curve, const LevelRange& range, bool smoothSlope);

} // namespace proref::dsp
