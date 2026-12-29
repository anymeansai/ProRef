#pragma once

#include "BandSplit.h"

#include <array>
#include <cmath>
#include <cstdint>

/** The gain computer of the dynamics match: for each of the four bands, the gain that makes its
    level move the way the reference's does.

    Two stages, added up in decibels. Stage 1 reads a curve of gain against the band's level (how
    loud the band is against its own usual level, the anchor): that is what makes quiet and loud
    passages as far apart as the reference's. Stage 2 looks at how suddenly the level has just
    moved (a fast follower against a slow one) and lets sudden moves through more, or less: that
    is what makes the hits stand out as the reference's do. A make-up gain then keeps the band as
    loud as it was, on the whole.

    A held note is not a row of hits. In the upper bands a low note arrives as one burst for each
    of its periods, and a follower quick enough for a drum would go up and down with every one of
    them, and the gain with it. So the fast follower keeps to the highest it has stood within the
    last period of the lowest bass note, and the slow one follows that: a hit is met as quickly
    as ever, and a note that is held leaves the gain standing still.

    Nothing here works on single samples. A band's power is summed up over cells of 32 samples
    (64 and 128 at the higher rates), and there is one gain for each cell. The solver, which works
    out the curve, and the audio thread, which plays it, run this same code on the same cells: what
    the solver found is what is heard. Own design; see docs/BUILD_PLAN.md, 2.7.
*/
namespace proref::dsp
{

/** The sizes and limits that a band's instruction keeps to. */
struct DynamicsLayout
{
    /** The stage 1 curve: gain at every half decibel of level, from 40 dB under the band's own
        level to 20 dB over it.
    */
    static constexpr int curvePoints = 121;
    static constexpr float curveLowDb = -40.0f, curveHighDb = 20.0f, curveStepDb = 0.5f;

    /** The make-up is worked out for Amounts of 0, 10 ... 100 %. */
    static constexpr int amountPoints = 11;

    /** The furthest the curve goes, and the furthest everything together goes, in dB. */
    static constexpr float curveMinDb = -12.0f, curveMaxDb = 9.0f;
    static constexpr float gainMinDb = -18.0f, gainMaxDb = 12.0f;

    /** How level may answer level along the curve: for each decibel in, between a quarter of a
        decibel out (a ratio of 4:1) and one and a half (an expander's 1:1.5).
    */
    static constexpr float slopeMin = 0.25f, slopeMax = 1.5f;

    /** Stage 2 never moves the gain by more than this for each whole step of its exponent from 1. */
    static constexpr float contrastLimitDb = 6.0f;

    /** Where a band's own level, its anchor, may lie in dBFS, and the furthest a make-up goes in dB. */
    static constexpr float anchorMinDb = -120.0f, anchorMaxDb = 20.0f;
    static constexpr float makeUpLimitDb = 12.0f;

    /** The furthest stage 2's exponent goes. The low band is held closer to 1: down there one
        cycle of a note already looks like a sudden move.
    */
    static float exponentMin (int band) noexcept   { return band == 0 ? 0.7f : 0.5f; }
    static float exponentMax (int band) noexcept   { return band == 0 ? 1.4f : 2.0f; }

    /** Samples in a cell, and cells in a second: 1500 at 48, 96 and 192 kHz. */
    static int cellSamples (double rate) noexcept   { return 32 * rateScale (rate); }
    static double cellRate (double rate) noexcept   { return rate / cellSamples (rate); }
};

/** One band's instruction, at an Amount of 100 %. Where there are two of a thing, the first is
    for the bands of the linear-phase split and the second for the tree's: the two splits cut the
    bands a little differently, so a band is not quite as loud in one as in the other.

    The solver only ever gives numbers inside DynamicsLayout's limits, and whoever reads a
    program from a saved session sees to it that it holds such numbers before the audio thread is
    given it. The gain computer does not depend on that for its own safety: whatever a program
    holds, the gain is a number within its limits and nothing is read outside a table.
*/
struct BandProgram
{
    std::array<float, 2> anchorDb {};                           // the band's own level: where 0 dB on the curve is
    std::array<float, DynamicsLayout::curvePoints> curve {};    // stage 1: gain in dB against level
    float exponent = 1.0f;                                      // stage 2: over 1, sudden moves are let through more
    std::array<std::array<float, DynamicsLayout::amountPoints>, 2> makeUp {};   // dB; always 0 at an Amount of 0
};

struct DynamicsProgram
{
    bool valid = false;
    std::array<BandProgram, BandLayout::numBands> bands {};
};

/** The stereo match's instruction: each band's side gain in dB at an Amount of 100 %, first for
    the linear-phase split's bands and then for the tree's. It holds nothing for the mid: a side
    gain turns what differs between left and right up or down.
*/
struct StereoProgram
{
    bool valid = false;                                              // some gain is not 0
    std::array<std::array<float, 2>, BandLayout::numBands> sideDb {};
};

/** Everything the band engine is given by one press of MATCH: one program, so that the two
    halves of one press arrive together and take over together.
*/
struct EngineProgram
{
    DynamicsProgram dynamics;
    StereoProgram stereo;

    bool valid() const noexcept     { return dynamics.valid || stereo.valid; }
};

/** A gain in decibels as what a sample is multiplied by. */
inline float gainFromDb (float db) noexcept
{
    return std::exp (db * 0.11512925464970229f);    // ln (10) / 20
}

//==============================================================================
/** Turns a band's samples into the two weighted sums of each cell's power.

    Two sums and not one, so that the gain computer can look at the audio through a window that
    is centred on the edge between two cells: the later part of one cell (`up`: the weight rises
    through the cell) and the earlier part of the next (`down`: it falls). The two together are
    the cell's mean power.
*/
struct CellMeter
{
    void prepare (int cellSamples) noexcept;
    void reset() noexcept;

    /** One sample's power, the squares of the left and right samples added up. True when it
        was the last of a cell: `up` and `down` are then that cell's.
    */
    bool add (float power) noexcept;

    float up = 0.0f, down = 0.0f;                   // of the cell just completed

private:
    int length = 32, position = 0;
    float perSample = 1.0f / 32.0f;
    float total = 0.0f, rising = 0.0f;
};

//==============================================================================
/** One band's gain computer, one call a cell. The solver and the audio thread run this same code.

    prepare() never while the band is being worked on; everything else on one thread. Nothing is
    allocated and nothing waits.
*/
class BandDynamics
{
public:
    /** Sets the band's times: `band` 0 is the low band, which is given the slowest. */
    void prepare (double sampleRate, int band);

    /** The same for whoever knows only how many cells there are in a second. */
    void prepareForCells (double cellsPerSecond, int band);

    /** Forgets the audio that has passed: the next cell is taken as how things have always been. */
    void reset() noexcept;

    /** The gain for the next cell, in dB, from the two sums of the cell just completed. `amount`
        is the Amount, 0 to 1. `tree`: the band comes from the low-latency split. The gain is to
        be reached by a straight line across the next cell. At an Amount of 0 it is exactly 0 dB.
    */
    float advance (float up, float down, const BandProgram&, float amount, bool tree) noexcept;

    //==============================================================================
    // advance() is these two, one after the other. They are apart for the solver, which listens
    // to a stretch of audio once and then tries many curves on what it heard.

    /** Takes in a cell: where the band's level now stands against `anchorDb`, and how suddenly
        it has moved. A cell that is not a number counts as silence, and one that stands more
        than 40 dB over the anchor as 40 dB over it: whatever comes in, the band is itself
        again a few seconds later.

        The anchor may be another one from one cell to the next, as it is when a program
        arrives or a new match replaces the old: the band goes on from where it stands, read
        against the new anchor, and does not start again. A band that has no program yet is
        listened to with an anchor of 0 dBFS (a BandProgram as it is made), so that it has
        been running when its program arrives; an anchor far under the band would not do,
        since nothing counts as louder than 40 dB over the anchor.
    */
    void listen (float up, float down, float anchorDb) noexcept;

    /** What listen() last found. The level is in dB against the anchor, slowed by the band's
        attack and release and kept within the curve's ends; the contrast is the fast follower
        (held at the highest it stood in the last 26 ms, in all bands but the low one) over the
        slow one, which follows it, in dB.
    */
    float getLevelDb() const noexcept       { return levelDb; }
    float getContrastDb() const noexcept    { return contrastDb; }

    /** The gain, in dB, for a band standing at that level with that contrast: always a number
        from -18 to +12, whatever it is given.
    */
    static float gainFor (float levelDb, float contrastDb, const BandProgram&, float amount, bool tree) noexcept;

private:
    /** The simplest smoother there is: each cell it goes a fixed part of the way to its input. */
    struct OnePole
    {
        double process (double x) noexcept
        {
            state += step * (x - state);
            return state;
        }

        double step = 1.0, state = 0.0;
    };

    /** The highest a reading has stood over the last so-many cells. Only the cells that could
        still become the highest are kept, the oldest first and each lower than the one before
        it: a cell is put in once and taken out once, so nothing is ever looked through, however
        long the stretch.
    */
    struct Highest
    {
        static constexpr int capacity = 64;         // cells: 26 ms are 39 of them at the most

        void prepare (int cells) noexcept;
        void reset() noexcept;
        double process (double x) noexcept;

    private:
        std::array<double, capacity> value {};
        std::array<std::uint32_t, capacity> at {};  // the cell each was heard in
        std::uint32_t span = 1, now = 0;            // (counted round and round: only differences are read)
        int first = 0, count = 0;
    };

    std::array<OnePole, 3> levelSmoothers;          // before the level is read
    std::array<OnePole, 3> contrastSmoothers;       // before the followers
    OnePole fast, slow;                             // the two followers stage 2 compares
    Highest highest;                                // of the fast follower, over one period of the lowest note
    double held = 0.0;                              // the fast follower as stage 2 reads it: kept up, then let down
    double letDown = 1.0;                           // how much of the way down it goes in a cell
    double attack = 1.0, release = 1.0;             // of the level, in dB
    double level = 0.0;                             // the level after its attack and release, in dB against the anchor
    double levelInDbfs = 0.0;                       // the same against full scale and kept to no curve's ends: for another anchor
    float previousUp = 0.0f;
    float floorAnchorDb = 0.0f;                     // the anchor that `floor` was worked out for
    double floor = 1.0e-4;                          // what both followers stand on: 40 dB under the anchor
    double ceiling = 1.0e4;                         // the loudest a cell counts as: 40 dB over the anchor
    float levelDb = 0.0f, contrastDb = 0.0f;
    bool fresh = true;                              // nothing has been heard since the last reset
};

} // namespace proref::dsp
