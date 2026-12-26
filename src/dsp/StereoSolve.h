#pragma once

#include "BandSplit.h"
#include "DynamicsSolve.h"
#include "Packed.h"

#include <array>
#include <cstddef>
#include <vector>

/** The stereo match's solver: from a stretch of my mix and what was measured of a reference,
    one side gain for each band, which makes my mix as wide there as the reference is.

    How wide a band is, is told by its side against its mid (S/M, in dB: -6 means the side lies
    6 dB under the mid). The mid is never touched: only the side is turned up or down, so my
    mix in mono stays exactly what it was.

    The four gains are solved together, on the output. The bands overlap by two octaves, so a
    band read again after the bands are added up holds its neighbours' sides too; solved band by
    band, the output misses the reference by up to 3 dB where neighbours are asked different
    ways. Ten cross sums a band (see StereoSeries) say what each band reads once every band has
    its gain, with no audio rendered.

    Then the guards, all of them on what a band reads on the output. The low band is never
    widened. No band ends wider than its mono-safe ceiling unless it began there, and then it
    is not made wider still; that holds over the whole stretch and in nine of ten passages of
    three seconds. A band that is near mono is widened less, and not at all where its side is
    only its mid again (a mono source that is louder in one channel). A band whose side is as
    loud as its mid is not narrowed. A difference smaller than the measure itself scatters asks
    for nothing. And no gain goes further than 3 dB past what its own band asked for.

    The guards hold by the sums of the stretch as measureStereo weighs them. With a click in
    the stretch that is not the same as the output read again, nor as the music without the
    click: either can end a little over a ceiling (see measureStereo).

    Own design; see docs/BUILD_PLAN.md, 2.8. Nothing here is for the audio thread.
*/
namespace proref::dsp
{

/** The limits and rules a stereo match keeps to. */
struct StereoLayout
{
    /** The furthest a side gain goes at an Amount of 100 %, in dB. The widening is for the
        bands above the low one: the low band's own gain is never above 0.
    */
    static constexpr float widenMaxDb = 6.0f;
    static constexpr float narrowMaxDb = -12.0f;

    /** The mono-safe floor of each band, as (mid power - side power) / (mid power + side power):
        the band's correlation when left and right are equally loud. And the same as a ceiling
        on S/M in dB, 10 log10 ((1 - floor) / (1 + floor)): -9.54, -6.02, -3.68, -1.76.
    */
    static constexpr std::array<float, BandLayout::numBands> floorRho { 0.8f, 0.6f, 0.4f, 0.2f };
    static float ceilingDb (int band) noexcept;

    /** Near mono: widening fades in as my free S/M goes from the first to the second. */
    static constexpr float nearMonoFromDb = -24.0f, nearMonoToDb = -18.0f;

    /** Side as loud as mid: narrowing fades out as my S/M goes from the first to the second. */
    static constexpr float sideOverMidFromDb = -3.0f, sideOverMidToDb = 0.0f;

    /** The dead zone: a difference under the first asks for nothing, from the second in full. */
    static constexpr float deadFromDb = 0.3f, deadToDb = 0.6f;

    /** A reference whose four bands together read under the first is mono, over the second out
        of phase: neither is a width to match.
    */
    static constexpr float monoReferenceDb = -40.0f, outOfPhaseReferenceDb = 0.0f;

    /** A band of mine that reads over this (rho under -0.33) is called out of phase. */
    static constexpr float outOfPhaseMixDb = 3.0f;

    /** A gain goes no further than this past its own ask. */
    static constexpr float overlapDb = 3.0f;

    /** The room in "holds its ceiling", in dB. */
    static constexpr float holdRoomDb = 0.05f;

    /** The ceiling is held in passages this long, this far apart, and may be passed in one of
        every so many.
    */
    static constexpr double passageSeconds = 3.0, passageHopSeconds = 1.5;
    static constexpr int passagesPerOneOver = 10;

    /** What a width is held between, in dB: no side at all, and no mid at all. */
    static constexpr float noSideDb = -90.0f, noMidDb = 40.0f;

    /** No block weighs more in a band's sums than `loudBlockOverDb` over the band's loud level:
        the level that all but a few of its counting blocks stay under. A click is not the
        music's width. A few is one block in `blocksPerOneLouder`, and at least
        `loudBlocksAtLeast`: a click of 50 ms is two or three blocks, and in the shortest capture
        there is a match from, one in a hundred is four, so that two clicks would be the loud
        level themselves and be weighed in full. But never more than one block in
        `loudBlocksAtMostOneIn`: a band with a handful of blocks is not held to its quiet ones
        (every band that is not thin has the twelve).

        What is louder for longer than that sets the loud level itself: it is the music, and
        only a block 6 dB over it is held.
    */
    static constexpr int blocksPerOneLouder = 100;
    static constexpr int loudBlocksAtLeast = 12;
    static constexpr int loudBlocksAtMostOneIn = 32;
    static constexpr float loudBlockOverDb = 6.0f;

    /** The solve: how often the four gains are moved together at the most, how often the
        ceilings are gone through, how often it starts again after a gain was lowered, and how
        finely a lowered gain is found.
    */
    static constexpr int passes = 64, rounds = 8, tries = 4, halvings = 30;

    /** The solve stops after a pass in which no gain moved by this, in dB. */
    static constexpr double settledDb = 0.005;

    /** How much of what a band is off its target its gain is moved by in one pass. */
    static constexpr double damping = 0.7;
};

//==============================================================================
/** What was added up of one band over some of its blocks: its mid's power, its side's, mid times
    side, and the ten cross sums (nothing in them unless the series was written with them).
*/
struct StereoSums
{
    double mid = 0.0, side = 0.0, lean = 0.0;
    std::array<double, StereoSeries::pairs> cross {};
    int blocks = 0;
};

/** One side (my mix or a reference) through one split. */
struct StereoMeasure
{
    std::array<StereoSums, BandLayout::numBands> whole;                     // every block that counts (a click held to what a loud block weighs)
    std::array<std::vector<StereoSums>, BandLayout::numBands> passages;     // 3 s long, 1.5 s apart: those with at least half their blocks counting. May be empty
    std::array<float, BandLayout::numBands> seconds {};
    std::array<bool, BandLayout::numBands> thin { true, true, true, true }; // the dynamics' own word
};

/** Adds up a series' blocks. A block counts when every cell of it is in a window that counts
    for the dynamics; a passage is kept when at least half of its blocks count, and holds the
    sums of those. A band can be not thin and still have no passage that is kept (twelve seconds
    of short sounds spread over a minute): its list is then empty.

    A block that is louder than the band's loud level by more than loudBlockOverDb is added
    with all its sums scaled down to that: its width counts, its weight is held. Where no block
    is held (music without a click), what an output reads is exactly what the cross sums of its
    input said. Where one is, it is not: the block's weight goes by its own mid and side
    together, and a side gain changes that. The output read again is then wider or narrower
    than foretold, whichever the held block's width makes it (see the note in measureStereo).
*/
StereoMeasure measureStereo (const StereoSeries&, const CountedCells&, double cellRate);

//==============================================================================
/** A reference's width, per split and band. Kept with its slot. Rounded as it is saved. */
struct ReferenceStereo
{
    struct Band
    {
        float widthDb = StereoLayout::noSideDb;             // S/M over the blocks that count
        float seconds = 0.0f;
        bool thin = true;
    };

    bool valid = false;                                     // it has been measured
    std::array<std::array<Band, BandLayout::numBands>, 2> bands {};     // [split][band]: linear-phase, then the tree
    std::array<float, 2> wholeDb { StereoLayout::noSideDb, StereoLayout::noSideDb };    // the four bands' sums together
    bool hasCorrelation = false;
    float correlation = 0.0f;                               // of the region as it was pushed: for the meter while the reference is stopped
};

/** A reference's profile from its two measures and the writer's sums of the audio as pushed.
    Valid whenever it was measured at all: for silence, for a mono file, for a region with
    every band thin. So a slot is measured once, and not again and again for ever.
*/
ReferenceStereo measureReferenceStereo (const StereoMeasure& fir, const StereoMeasure& tree, const std::array<double, 3>& input);

//==============================================================================
/** Why a band was given the gain it has: the first of these that applies. */
enum class StereoReason
{
    matched,                                                // nothing held it
    thin,                                                   // too little sound, on either side
    noSide,                                                 // my band has no side at all
    nearMono,                                               // widened less: my free side is small
    lowBand,                                                // the low band is never widened
    ceiling,                                                // held mono-safe
    limit,                                                  // rests on -12 or +6 dB
    sideOverMid,                                            // side as loud as mid: not narrowed
    oneChannel,                                             // the same, with one channel next to silent
    overlap                                                 // held near what its own band asked
};

enum class StereoNote
{
    none,
    referenceIsMono,
    referenceOutOfPhase,
    mixIsMono,
    needsTheFile                                            // set by whoever has no profile of the reference to solve with
};

struct StereoBand
{
    float sideDb = 0.0f;                                    // at an Amount of 100 %
    float askedDb = 0.0f;                                   // the reference's width less mine, before any guard
    float mineDb = 0.0f, referenceDb = 0.0f, afterDb = 0.0f;    // S/M: mine, the reference's, mine on the output at 100 %
    float mineRho = 1.0f;
    StereoReason reason = StereoReason::thin;
};

struct StereoSolution
{
    bool valid = false;                                     // the solve ran and no note stopped it
    StereoNote note = StereoNote::none;
    std::array<std::array<StereoBand, BandLayout::numBands>, 2> bands {};   // [split][band]

    /** True when any side gain is not 0. */
    bool atWork() const noexcept;
};

/** True when this band of mine reads side over mid by more than outOfPhaseMixDb and is not thin. */
bool readsOutOfPhase (const StereoBand&) noexcept;

/** What a solve did, for the tests: nothing here is kept or shown. Per split: the most passes
    one run of the four gains took, how often the solve was run before the ceilings held, how
    many gains the ceilings lowered, and whether the last resort was needed.
*/
struct StereoSolveStats
{
    std::array<int, 2> passes {}, tries {}, lowered {};
    std::array<bool, 2> lastResort {};
};

/** Solves both splits. `mineFir` and `mineTree` are the same stretch of my mix through the two
    splits, measured with cross sums; without them there is nothing to solve on, and the answer
    is not valid.

    Everything in the answer is rounded as it is saved (decibels to 0.01, rho to 0.001), and
    every gain is rounded down, so that the side never ends louder than solved. The same
    measures give the same answer, bit for bit, on any thread.
*/
StereoSolution solveStereo (const StereoMeasure& mineFir, const StereoMeasure& mineTree, const ReferenceStereo&,
                            StereoSolveStats* = nullptr);

//==============================================================================
/** As a session keeps them: whole numbers of 16 bits. A match is 57 of them, a profile 28. */
inline constexpr int packedStereoBytes = 114, packedReferenceStereoBytes = 56;

void packStereo (const StereoSolution&, PackedWriter&);
void packReferenceStereo (const ReferenceStereo&, PackedWriter&);

/** False, with nothing changed, unless the reader holds exactly a match (or a profile) and
    every number in it is one that the solver (or the measure) could have put there.
*/
bool unpackStereo (PackedReader&, StereoSolution&);
bool unpackReferenceStereo (PackedReader&, ReferenceStereo&);

} // namespace proref::dsp
