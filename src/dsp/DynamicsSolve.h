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

/** What a series writer keeps for the stereo match. Per band and per block of `blockCells` cells
    (half a window of the dynamics): the mean power of the band's mid and of its side, and the
    mean of mid times side. Mid is half of left plus right, side half of left minus right.

    With cross sums: for each pair of bands j <= k, the mean of (band b of side j) times
    (band b of side k), where "band b of side j" is band j's side split once more by the same
    kind of split. They say what band b's side is once every band has its own gain and the
    bands are added up again: the sum over j and k of w[j] * w[k] * cross (j, k), every pair
    with j != k counted twice. Block n of the cross sums is the same audio as block n of the
    three sums.
*/
struct StereoSeries
{
    static constexpr int pairs = 10;                         // 11 12 13 14 22 23 24 33 34 44

    /** Where the pair of bands j and k (0 to 3, in either order) lies in `cross`. */
    static int pairOf (int j, int k) noexcept
    {
        const auto low = j < k ? j : k;
        const auto high = j < k ? k : j;
        return low * (2 * BandLayout::numBands - 1 - low) / 2 + high;
    }

    int blockCells = 37;                                     // half a window of the dynamics, at the writer's rate
    std::array<std::vector<float>, BandLayout::numBands> mid, side, lean;
    std::array<std::array<std::vector<float>, pairs>, BandLayout::numBands> cross;    // empty unless asked for
    std::array<double, 3> input {};                          // of everything pushed: left squared, right squared, left times right
};

/** What a series writer keeps beside the dynamics' cells. */
enum class StereoWanted
{
    none,                                                    // the cells alone, as the dynamics match needs them
    sums,                                                    // and each band's three sums: a reference
    sumsAndCross                                             // and the ten cross sums: my mix, which is given gains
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

    /** Allocates. `seconds` is how much audio to expect: more is taken too. The cells are the
        same, bit for bit, whatever is wanted for the stereo match beside them.
    */
    void prepare (double sampleRate, double seconds, Split, StereoWanted = StereoWanted::none);

    void push (const float* left, const float* right, int numSamples);

    /** After the last push: what the linear-phase split still holds back is brought out, so that
        the series is as long as the audio and in step with it. The tree holds nothing back.
    */
    void finish();

    LevelSeries series;
    StereoSeries stereo;                                     // nothing in it unless prepare() was asked for it

private:
    void take (const float* left, const float* right, int numSamples);
    void takeSides (int numSamples);

    static constexpr int chunk = 4096;

    /** A band's three sums while a block fills. */
    struct BlockSums
    {
        double mid = 0.0, side = 0.0, lean = 0.0;
        int samples = 0;
    };

    FirBandSplit fir;
    TreeBandSplit tree;
    Split kind = Split::fir;
    bool prepared = false, finished = false;
    int heldBack = 0;                                        // the linear-phase split's latency
    int toDiscard = 0;                                       // of its output: what came before the audio
    std::array<CellMeter, BandLayout::numBands> meters;
    std::array<std::array<std::vector<float>, 2>, BandLayout::numBands> bands;

    // For the stereo match. The four bands' sides go through two more splits of the same kind,
    // two sides each as the left and right of one: that gives every band of every side.
    StereoWanted wanted = StereoWanted::none;
    int blockSamples = 0;                                    // samples in a block
    std::array<BlockSums, BandLayout::numBands> sums;
    std::array<std::vector<float>, BandLayout::numBands> sides;
    std::array<FirBandSplit, 2> firAgain;
    std::array<TreeBandSplit, 2> treeAgain;
    std::array<std::array<std::array<std::vector<float>, 2>, BandLayout::numBands>, 2> bandsAgain;
    std::array<std::array<double, StereoSeries::pairs>, BandLayout::numBands> crossSums {};
    int crossToDiscard = 0;                                  // of the second splits' output: they are late once more
    int crossFilled = 0;                                     // samples in the block of cross sums being filled
};

//==============================================================================
/** For each band of a series: which of its cells lie in a window that counts for the dynamics,
    and the band's seconds and `thin`, by the gates the solver measures with. The stereo match
    counts what the dynamics count: it has no gate of its own.

    `firSeries` is the same audio through the linear-phase split. The first gate is one for one
    side, my mix or a reference, and it is found there, as the dynamics solver finds it; the
    tree's bands are then measured with it too.
*/
struct CountedCells
{
    std::array<std::vector<char>, BandLayout::numBands> counted;
    std::array<float, BandLayout::numBands> seconds {};
    std::array<bool, BandLayout::numBands> thin { true, true, true, true };
};

CountedCells countedCells (const LevelSeries& series, const LevelSeries& firSeries);

inline CountedCells countedCells (const LevelSeries& firSeries)
{
    return countedCells (firSeries, firSeries);
}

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
