#include "StereoSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace proref::dsp
{
namespace
{
    using Layout = StereoLayout;

    constexpr int numBands = BandLayout::numBands;
    constexpr size_t numSplits = 2;

    /** Four side gains in dB, low band first, while they are being solved. */
    using Gains = std::array<double, numBands>;

    // What is saved, and so what an answer is rounded to: hundredths of a decibel, thousandths
    // of rho and of a correlation, tenths of a second.
    constexpr double perDb = 100.0, perRho = 1000.0, perSecond = 10.0;
    constexpr double askedLimitDb = 60.0;
    constexpr double secondsLimit = 3276.7;         // the most a saved profile can say

    constexpr double noSideDb = static_cast<double> (Layout::noSideDb), noMidDb = static_cast<double> (Layout::noMidDb);
    constexpr double widenMaxDb = static_cast<double> (Layout::widenMaxDb), narrowMaxDb = static_cast<double> (Layout::narrowMaxDb);
    constexpr double nearMonoFromDb = static_cast<double> (Layout::nearMonoFromDb), nearMonoToDb = static_cast<double> (Layout::nearMonoToDb);
    constexpr double sideOverMidFromDb = static_cast<double> (Layout::sideOverMidFromDb), sideOverMidToDb = static_cast<double> (Layout::sideOverMidToDb);
    constexpr double deadFromDb = static_cast<double> (Layout::deadFromDb), deadToDb = static_cast<double> (Layout::deadToDb);
    constexpr double overlapDb = static_cast<double> (Layout::overlapDb);
    constexpr double holdRoomDb = static_cast<double> (Layout::holdRoomDb);

    // A band of mine with one channel's power under this part of the other's is one channel only.
    constexpr double oneChannelPart = 0.01;

    // Why a gain stands where it does is read off the solve as it ended: a gain rests on a bound
    // when it is within the first of it, and a bound holds a band back when the band then reads
    // further than the second from where it was aimed: the room that "holds its ceiling" has,
    // under which no difference is spoken of. (A solve that has settled leaves a band that
    // nothing holds within 0.008 dB of its aim.)
    constexpr double restsWithinDb = 1.0e-6;
    constexpr double offTargetDb = 0.05;

    constexpr double decibelsPerNeper20 = 0.11512925464970229;      // ln (10) / 20

    /** A value as a session keeps it and gives it back: the whole number of `perUnit`ths
        nearest to it (PackedWriter::add), over `perUnit` (PackedReader::next).
    */
    float asSaved (double value, double perUnit) noexcept
    {
        const auto whole = std::isfinite (value) ? std::lround (std::clamp (value * perUnit, -32768.0, 32767.0)) : 0L;
        return static_cast<float> (whole) / static_cast<float> (perUnit);
    }

    /** Side against mid, in dB, held between "no side at all" and "no mid at all". A band with
        nothing in it has no side.
    */
    double widthOf (double mid, double side) noexcept
    {
        if (! (side > 0.0))
            return noSideDb;

        if (! (mid > 0.0))
            return noMidDb;

        return std::clamp (10.0 * std::log10 (side / mid), noSideDb, noMidDb);
    }

    /** The side less what is only the mid again. A mono source that is louder in one channel
        has a side, and all of it is its mid times a number: none of it is free.
    */
    double freeSideOf (const StereoSums& sums) noexcept
    {
        return sums.mid > 0.0 ? std::max (0.0, sums.side - sums.lean * sums.lean / sums.mid) : sums.side;
    }

    /** The cross sums added up with every band's side at unity: the band's side over again. */
    double crossTotal (const StereoSums& sums) noexcept
    {
        double total = 0.0;

        for (int j = 0; j < numBands; ++j)
            for (int k = j; k < numBands; ++k)
                total += (j == k ? 1.0 : 2.0) * sums.cross[static_cast<size_t> (StereoSeries::pairOf (j, k))];

        return total;
    }

    /** A band's side power on the output, once every band's side has its own factor and the
        bands are added up again: every pair of bands, and each pair of two different ones twice.
    */
    double sideOnTheOutput (const StereoSums& sums, const Gains& factors) noexcept
    {
        double side = 0.0;

        for (int j = 0; j < numBands; ++j)
            for (int k = j; k < numBands; ++k)
                side += (j == k ? 1.0 : 2.0) * factors[static_cast<size_t> (j)] * factors[static_cast<size_t> (k)]
                        * sums.cross[static_cast<size_t> (StereoSeries::pairOf (j, k))];

        return std::max (0.0, side);
    }

    Gains factorsOf (const Gains& gainsDb) noexcept
    {
        Gains factors {};

        for (size_t b = 0; b < factors.size(); ++b)
            factors[b] = std::exp (gainsDb[b] * decibelsPerNeper20);

        return factors;
    }

    /** What a band reads on the output with these gains: its S/M, the mid as it was. */
    double readsWith (const StereoSums& sums, const Gains& gainsDb) noexcept
    {
        return widthOf (sums.mid, sideOnTheOutput (sums, factorsOf (gainsDb)));
    }

    /** An ask through the dead zone: the two readings scatter by a few tenths of a decibel, and
        a difference no larger than that asks for nothing.
    */
    double throughDeadZone (double askedDb) noexcept
    {
        const auto size = std::abs (askedDb);

        if (size < deadFromDb)
            return 0.0;

        if (size < deadToDb)
            return askedDb * (size - deadFromDb) / (deadToDb - deadFromDb);

        return askedDb;
    }

    //==============================================================================
    /** One split's four gains: my mix through it, and the reference's widths through the same. */
    class SplitSolver
    {
    public:
        SplitSolver (const StereoMeasure& mineToSolve, const std::array<ReferenceStereo::Band, numBands>& referenceBands)
            : mine (mineToSolve)
        {
            const Gains unity {};

            for (int b = 0; b < numBands; ++b)
            {
                const auto index = static_cast<size_t> (b);
                const auto& sums = mine.whole[index];

                mineThin[index] = mine.thin[index];
                thin[index] = mine.thin[index] || referenceBands[index].thin;
                noSide[index] = ! (sums.side > 0.0);

                // Without cross sums there is nothing to say what a gain does on the output.
                if (! noSide[index] && ! (crossTotal (sums) > 0.0))
                    solvable = false;

                width[index] = widthOf (sums.mid, sums.side);
                freeWidth[index] = widthOf (sums.mid, freeSideOf (sums));
                before[index] = readsWith (sums, unity);
                wanted[index] = std::clamp (static_cast<double> (referenceBands[index].widthDb), noSideDb, noMidDb);
                asked[index] = wanted[index] - width[index];

                // Left and right, from mid and side: one of them next to silent beside the other.
                const auto left = sums.mid + sums.side + 2.0 * sums.lean;
                const auto right = sums.mid + sums.side - 2.0 * sums.lean;
                oneChannel[index] = std::min (left, right) < oneChannelPart * std::max (left, right);

                hasWide[index] = wideReads (b, unity, wideBefore[index]);
            }
        }

        /** False when my mix was measured without its cross sums. */
        bool canBeSolved() const noexcept               { return solvable; }

        /** True when every band of mine that is not thin has next to no free side, and one of
            them is asked wider: a mono mix, a mono source that leans to one channel, or a mono
            mix with hiss that differs between the channels. There is no width in it to turn up.
        */
        bool mixIsMono() const noexcept
        {
            auto askedWider = false;

            for (size_t b = 0; b < mineThin.size(); ++b)
            {
                if (mineThin[b])
                    continue;

                if (! (freeWidth[b] < nearMonoFromDb))
                    return false;

                askedWider = askedWider || (! thin[b] && asked[b] >= deadFromDb);
            }

            return askedWider;
        }

        /** Steps 2 to 8 of the solve: the asks, each band's bounds and target, the four gains
            together, and then the ceilings. The gains are left as they were solved, not rounded.
        */
        void solve()
        {
            auto anythingAsked = false;

            for (int b = 0; b < numBands; ++b)
            {
                const auto index = static_cast<size_t> (b);
                ask[index] = thin[index] || noSide[index] ? 0.0 : throughDeadZone (asked[index]);
                anythingAsked = anythingAsked || ask[index] > 0.0 || ask[index] < 0.0;

                // How far down: all the way while the side lies well under the mid, and not at
                // all once it is as loud. (Narrowing a band whose channels are out of phase, or
                // that has one channel only, would only turn it down.)
                narrowFloor[index] = narrowMaxDb * std::clamp ((sideOverMidToDb - width[index]) / (sideOverMidToDb - sideOverMidFromDb), 0.0, 1.0);

                // How far up: the low band never, the others all the way once my free side is
                // more than next to nothing.
                widenRoof[index] = b == 0 ? 0.0
                                          : widenMaxDb * std::clamp ((freeWidth[index] - nearMonoFromDb) / (nearMonoToDb - nearMonoFromDb), 0.0, 1.0);

                // And no further than 3 dB past the band's own ask, either way: where a band's
                // side lies in the overlap, the gains that make the output exact run to several
                // times the ask. A band that is not asked wider is never widened at all.
                overlapFloor[index] = std::min (0.0, ask[index]) - overlapDb;
                overlapRoof[index] = ask[index] > 0.0 ? ask[index] + overlapDb : 0.0;

                lo[index] = std::max (narrowFloor[index], overlapFloor[index]);
                hi[index] = std::min (widenRoof[index], overlapRoof[index]);

                if (thin[index] || noSide[index])
                    lo[index] = hi[index] = 0.0;

                // Never aimed above its ceiling; a band that began above it is aimed no higher
                // than where it was. A band that is asked nothing is aimed at where it was: its
                // own gain answers what its neighbours spill into it.
                const auto roof = std::max (static_cast<double> (Layout::ceilingDb (b)), before[index]);
                target[index] = std::min (before[index] + ask[index], roof);
                capped[index] = ask[index] > 0.0 && before[index] + ask[index] > roof;
            }

            // Nothing asked: nothing done, exactly.
            if (! anythingAsked)
                return;

            for (tries = 1;; ++tries)
            {
                run();

                if (! holdCeilings() || tries == Layout::tries)
                    break;
            }

            if (everyBandHolds())
                return;

            // The last resort: nothing is widened, and so no counterweight of a widening is
            // left either. And if that does not hold, nothing is done at all: with every gain
            // at 0 every band reads what it read before.
            lastResort = true;

            for (size_t b = 0; b < hi.size(); ++b)
            {
                if (hi[b] > 0.0)
                {
                    hi[b] = 0.0;
                    lowered[b] = true;
                }
            }

            run();

            if (everyBandHolds())
                return;

            gains = {};
            nothingDone = true;
        }

        /** Step 10: why band b has the gain it has, read off the solve as it ended. */
        StereoReason reasonOf (int b) const noexcept
        {
            const auto index = static_cast<size_t> (b);

            if (thin[index])
                return StereoReason::thin;

            if (noSide[index])
                return StereoReason::noSide;

            const auto reading = readsWith (mine.whole[index], gains);
            const auto atFloor = gains[index] <= lo[index] + restsWithinDb;
            const auto atRoof = gains[index] >= hi[index] - restsWithinDb;
            const auto heldUp = atFloor && reading > target[index] + offTargetDb;       // it would go lower
            const auto heldDown = atRoof && reading < target[index] - offTargetDb;      // it would go higher
            const auto askedWider = ask[index] > 0.0;

            if (heldUp && narrowFloor[index] >= overlapFloor[index] && narrowFloor[index] > narrowMaxDb)
                return oneChannel[index] ? StereoReason::oneChannel : StereoReason::sideOverMid;

            // The low band, asked wider and short of it: whatever else is true of it, it is
            // never widened.
            if (b == 0 && askedWider && atRoof && reading < before[index] + ask[index] - offTargetDb)
                return StereoReason::lowBand;

            if (heldDown && askedWider && ! lowered[index] && widenRoof[index] <= overlapRoof[index] && widenRoof[index] < widenMaxDb)
                return StereoReason::nearMono;

            // Held mono-safe: a gain the ceilings lowered, or a band that was aimed at its
            // ceiling and not past it, and got there. (One that another bound stopped short of
            // even that is that bound's.) And where the ceilings could only be held by doing
            // nothing at all: every band that was asked for something, whichever way.
            if (lowered[index] || (capped[index] && ! heldDown) || (nothingDone && (askedWider || ask[index] < 0.0)))
                return StereoReason::ceiling;

            if ((heldUp && overlapFloor[index] > narrowFloor[index]) || (heldDown && (! askedWider || overlapRoof[index] < widenRoof[index])))
                return StereoReason::overlap;

            if (gains[index] <= narrowMaxDb + restsWithinDb || gains[index] >= widenMaxDb - restsWithinDb)
                return StereoReason::limit;

            return StereoReason::matched;
        }

        /** What band b reads on the output with these gains, over everything of it that counts. */
        double reads (int b, const Gains& gainsDb) const noexcept
        {
            return readsWith (mine.whole[static_cast<size_t> (b)], gainsDb);
        }

        const StereoMeasure& mine;
        std::array<bool, numBands> mineThin {}, thin {}, noSide {}, oneChannel {};
        Gains width {}, freeWidth {}, before {}, wanted {}, asked {};

        Gains gains {};                                 // as solved, in dB
        int mostPasses = 0, tries = 0, gainsLowered = 0;
        bool lastResort = false;

    private:
        /** The S/M that one of band b's kept passages in ten is over, with these gains. False
            if no passage of it was kept: there is then nothing to read.
        */
        bool wideReads (int b, const Gains& gainsDb, double& wide) const
        {
            const auto& passages = mine.passages[static_cast<size_t> (b)];

            if (passages.empty())
                return false;

            const auto factors = factorsOf (gainsDb);
            readings.clear();

            for (const auto& passage : passages)
                readings.push_back (widthOf (passage.mid, sideOnTheOutput (passage, factors)));

            // Lowest first, the one that a tenth of them are over. With fewer than ten that is
            // the widest of all.
            const auto count = readings.size();
            const auto ranked = readings.begin() + static_cast<std::ptrdiff_t> (count - 1 - count / static_cast<size_t> (Layout::passagesPerOneOver));
            std::nth_element (readings.begin(), ranked, readings.end());
            wide = *ranked;
            return true;
        }

        /** True when band b is no further over its ceiling than the room allows, or no further
            over where it began if it began over it: on everything of it that counts, and in
            its wide passages. A band of mine that is thin is not asked: its sums are too few
            to say.
        */
        bool holds (int b, const Gains& gainsDb) const
        {
            const auto index = static_cast<size_t> (b);

            if (mineThin[index])
                return true;

            const auto ceiling = static_cast<double> (Layout::ceilingDb (b));

            if (reads (b, gainsDb) > std::max (ceiling, before[index]) + holdRoomDb)
                return false;

            auto wide = 0.0;
            return ! hasWide[index] || ! wideReads (b, gainsDb, wide) || wide <= std::max (ceiling, wideBefore[index]) + holdRoomDb;
        }

        bool everyBandHolds() const
        {
            for (int b = 0; b < numBands; ++b)
                if (! holds (b, gains))
                    return false;

            return true;
        }

        /** Step 5: all four gains together, each moved by most of what its band still reads
            off its target, until none of them moves any more.
        */
        void run()
        {
            gains = {};
            auto pass = 0;

            while (pass < Layout::passes)
            {
                ++pass;
                auto next = gains;
                auto moved = 0.0;

                for (int b = 0; b < numBands; ++b)
                {
                    const auto index = static_cast<size_t> (b);
                    next[index] = std::clamp (gains[index] + Layout::damping * (target[index] - reads (b, gains)), lo[index], hi[index]);
                    moved = std::max (moved, std::abs (next[index] - gains[index]));
                }

                gains = next;

                if (moved < Layout::settledDb)
                    break;
            }

            mostPasses = std::max (mostPasses, pass);
        }

        /** Lowers the gain of band `who` to the largest value, from `floor` up to where it
            stands, at which band b holds. That is then the highest it may go. False, with
            nothing changed, if band b does not hold even with it at `floor`.
        */
        bool lowerUntilHolds (int who, int b, double floor)
        {
            const auto index = static_cast<size_t> (who);
            auto trial = gains;
            trial[index] = floor;

            if (! holds (b, trial))
                return false;

            auto low = floor, high = gains[index];

            for (int i = 0; i < Layout::halvings; ++i)
            {
                const auto middle = 0.5 * (low + high);
                trial[index] = middle;

                if (holds (b, trial))
                    low = middle;
                else
                    high = middle;
            }

            gains[index] = hi[index] = low;
            lowered[index] = true;
            ++gainsLowered;
            return true;
        }

        /** Step 6: the ceilings, top band first. A band that does not hold is lowered itself,
            under 0 if need be; if that cannot make it hold (its side is as loud as its mid, and
            it may not be narrowed), the bands that spill into it are lowered, the one with the
            largest share of it first. True if any gain was lowered.
        */
        bool holdCeilings()
        {
            auto any = false;

            for (int round = 0; round < Layout::rounds; ++round)
            {
                auto anyThisRound = false;

                for (int b = numBands - 1; b >= 0; --b)
                {
                    const auto index = static_cast<size_t> (b);

                    if (holds (b, gains))
                        continue;

                    if (gains[index] > lo[index] && lowerUntilHolds (b, b, lo[index]))
                    {
                        anyThisRound = true;
                        continue;
                    }

                    // The other bands, the largest share of band b's side first.
                    std::array<int, numBands - 1> others {};
                    size_t count = 0;

                    for (int j = 0; j < numBands; ++j)
                    {
                        if (j == b)
                            continue;

                        auto place = count++;

                        for (; place > 0 && shareOf (b, others[place - 1]) < shareOf (b, j); --place)
                            others[place] = others[place - 1];

                        others[place] = j;
                    }

                    for (const auto j : others)
                    {
                        const auto other = static_cast<size_t> (j);

                        if (! (gains[other] > 0.0))
                            continue;

                        if (! lowerUntilHolds (j, b, 0.0))
                        {
                            gains[other] = hi[other] = 0.0;
                            lowered[other] = true;
                            ++gainsLowered;
                        }

                        anyThisRound = true;

                        if (holds (b, gains))
                            break;
                    }
                }

                if (! anyThisRound)
                    break;

                any = true;
            }

            return any;
        }

        /** How much of band b's side is band j's side, at unity. */
        double shareOf (int b, int j) const noexcept
        {
            return mine.whole[static_cast<size_t> (b)].cross[static_cast<size_t> (StereoSeries::pairOf (j, j))];
        }

        bool solvable = true;
        bool nothingDone = false;                       // the last resort ended with every gain at 0
        std::array<bool, numBands> hasWide {}, capped {}, lowered {};
        Gains wideBefore {};                            // what one kept passage in ten is over, with every gain at 0
        Gains ask {}, target {}, lo {}, hi {};
        Gains narrowFloor {}, widenRoof {}, overlapFloor {}, overlapRoof {};
        mutable std::vector<double> readings;           // kept between calls, so that each one does not allocate afresh
    };

    /** A solved gain as it is given: rounded down to a hundredth of a decibel, towards more
        narrowing, so that the side never ends louder than solved.
    */
    double roundedDown (double gainDb) noexcept
    {
        return std::floor (gainDb * perDb + 1.0e-9) / perDb;
    }
}

//==============================================================================
float StereoLayout::ceilingDb (int band) noexcept
{
    const auto floor = static_cast<double> (floorRho[static_cast<size_t> (std::clamp (band, 0, numBands - 1))]);
    return static_cast<float> (10.0 * std::log10 ((1.0 - floor) / (1.0 + floor)));
}

bool StereoSolution::atWork() const noexcept
{
    for (const auto& split : bands)
        for (const auto& band : split)
            if (band.sideDb > 0.0f || band.sideDb < 0.0f)
                return true;

    return false;
}

bool readsOutOfPhase (const StereoBand& band) noexcept
{
    return band.reason != StereoReason::thin && band.mineDb > Layout::outOfPhaseMixDb;
}

//==============================================================================
StereoMeasure measureStereo (const StereoSeries& series, const CountedCells& cells, double cellRate)
{
    StereoMeasure result;
    const auto blockCells = static_cast<size_t> (std::max (1, series.blockCells));

    // A passage and the step to the next one, in blocks: 122 and 61 at every rate.
    const auto blocksIn = [cellRate, blockCells] (double seconds)
    {
        return static_cast<size_t> (std::max (1L, std::lround (seconds * cellRate / static_cast<double> (blockCells))));
    };

    const auto passageBlocks = blocksIn (Layout::passageSeconds);
    const auto hopBlocks = blocksIn (Layout::passageHopSeconds);
    const auto blocksToKeep = (passageBlocks + 1) / 2;
    const auto loudBlockOver = std::pow (10.0, static_cast<double> (Layout::loudBlockOverDb) / 10.0);
    std::vector<char> counts;
    std::vector<double> powers;

    for (size_t b = 0; b < result.whole.size(); ++b)
    {
        result.seconds[b] = cells.seconds[b];
        result.thin[b] = cells.thin[b];

        const auto& counted = cells.counted[b];
        const auto& cross = series.cross[b];
        const auto withCross = ! cross[0].empty();
        auto blocks = std::min ({ series.mid[b].size(), series.side[b].size(), series.lean[b].size(), counted.size() / blockCells });

        if (withCross)
            for (const auto& pair : cross)
                blocks = std::min (blocks, pair.size());

        // A block counts when every cell of it lies in a window that counts for the dynamics.
        counts.assign (blocks, 0);

        for (size_t n = 0; n < blocks; ++n)
        {
            const auto first = counted.begin() + static_cast<std::ptrdiff_t> (n * blockCells);
            counts[n] = std::all_of (first, first + static_cast<std::ptrdiff_t> (blockCells), [] (char cell) { return cell != 0; }) ? 1 : 0;
        }

        // The most a block may weigh: so far over the band's loud level, which all but a few of
        // its counting blocks stay under. A click counts with its own energy otherwise, and its
        // energy is not small: 50 ms of noise 10 dB over the music's loudest moment is 20 dB
        // over the top band's, two blocks that weigh like eight seconds of music, and half of it
        // side if the click is in one channel (the top band's gain moved by 2.9 dB, measured).
        // Held to this it weighs like eight loud blocks.
        //
        // A few: one block in a hundred, and at least twelve. With one in a hundred alone the
        // shortest capture allows four, two clicks are four to six, and the loud level is then
        // a click's own: nothing was held, and the gains moved by 6 dB (measured). Sound that is
        // louder for longer than a few blocks sets the loud level itself: it is the music.
        //
        // Music itself has no block that far over its own loud ones: every block then counts
        // with all it has, and the sums of an output are exactly what the cross sums of its
        // input said. Where a block is held that is no longer so. Its weight goes by its own
        // mid and side together, a side gain changes those, and so the output read again weighs
        // the block differently from what was foretold: wider or narrower, by the click's own
        // width against the band's. By the capture's own sums, weighed as they are here, every
        // ceiling holds with its 0.05 dB of room; the output read again can end over one.
        //
        // The rule takes the worst out of one short pop. It does not make damaged audio whole.
        // A held click still counts for what it is: as width where it is in one channel or out
        // of phase (in a mix that is nearly mono it is then most of the side there is), as mid
        // where it is in the middle. The music without the click is not what was measured. The
        // figures are with the tests (aClickMovesTheStereoMatchByLittle,
        // crossSumsForetellTheOutputWhereABlockIsHeld) and in the known limits.
        powers.clear();

        for (size_t n = 0; n < blocks; ++n)
            if (counts[n] != 0)
                powers.push_back (static_cast<double> (series.mid[b][n]) + static_cast<double> (series.side[b][n]));

        auto most = std::numeric_limits<double>::infinity();

        if (! powers.empty())
        {
            const auto louder = std::max (powers.size() / static_cast<size_t> (Layout::blocksPerOneLouder),
                                          std::min (static_cast<size_t> (Layout::loudBlocksAtLeast),
                                                    powers.size() / static_cast<size_t> (Layout::loudBlocksAtMostOneIn)));
            const auto ranked = powers.begin() + static_cast<std::ptrdiff_t> (powers.size() - 1 - louder);
            std::nth_element (powers.begin(), ranked, powers.end());

            if (*ranked > 0.0)
                most = loudBlockOver * *ranked;
        }

        const auto add = [&series, &cross, withCross, b, most] (StereoSums& sums, size_t n)
        {
            const auto mid = static_cast<double> (series.mid[b][n]), side = static_cast<double> (series.side[b][n]);
            const auto weight = mid + side > most ? most / (mid + side) : 1.0;

            sums.mid += weight * mid;
            sums.side += weight * side;
            sums.lean += weight * static_cast<double> (series.lean[b][n]);

            if (withCross)
                for (size_t pair = 0; pair < cross.size(); ++pair)
                    sums.cross[pair] += weight * static_cast<double> (cross[pair][n]);

            ++sums.blocks;
        };

        for (size_t n = 0; n < blocks; ++n)
            if (counts[n] != 0)
                add (result.whole[b], n);

        for (size_t start = 0; start + passageBlocks <= blocks; start += hopBlocks)
        {
            StereoSums passage;

            for (size_t n = start; n < start + passageBlocks; ++n)
                if (counts[n] != 0)
                    add (passage, n);

            if (static_cast<size_t> (passage.blocks) >= blocksToKeep)
                result.passages[b].push_back (passage);
        }
    }

    return result;
}

ReferenceStereo measureReferenceStereo (const StereoMeasure& fir, const StereoMeasure& tree, const std::array<double, 3>& input)
{
    ReferenceStereo result;
    result.valid = true;
    const std::array<const StereoMeasure*, numSplits> measures { &fir, &tree };

    for (size_t split = 0; split < numSplits; ++split)
    {
        auto mid = 0.0, side = 0.0;

        for (size_t b = 0; b < result.bands[split].size(); ++b)
        {
            const auto& sums = measures[split]->whole[b];
            auto& band = result.bands[split][b];

            band.widthDb = asSaved (widthOf (sums.mid, sums.side), perDb);
            band.seconds = asSaved (std::clamp (static_cast<double> (measures[split]->seconds[b]), 0.0, secondsLimit), perSecond);
            band.thin = measures[split]->thin[b];

            mid += sums.mid;
            side += sums.side;
        }

        result.wholeDb[split] = asSaved (widthOf (mid, side), perDb);
    }

    // What the two channels have in common, of the audio as it was pushed. Nothing to say
    // where either channel is silent. (Each root by itself: the product of two sums of an
    // hour of loud audio need not fit a number.)
    const auto left = std::sqrt (input[0]), right = std::sqrt (input[1]);
    const auto correlation = left > 0.0 && right > 0.0 ? input[2] / left / right : 0.0;

    if (left > 0.0 && right > 0.0 && std::isfinite (correlation))
    {
        result.hasCorrelation = true;
        result.correlation = asSaved (std::clamp (correlation, -1.0, 1.0), perRho);
    }

    return result;
}

//==============================================================================
StereoSolution solveStereo (const StereoMeasure& mineFir, const StereoMeasure& mineTree, const ReferenceStereo& reference,
                            StereoSolveStats* stats)
{
    if (stats != nullptr)
        *stats = {};

    if (! reference.valid)
        return {};

    std::array<SplitSolver, numSplits> solvers { SplitSolver (mineFir, reference.bands[0]), SplitSolver (mineTree, reference.bands[1]) };

    if (! solvers[0].canBeSolved() || ! solvers[1].canBeSolved())
        return {};

    // Step 1: the notes. A reference is mono, or out of phase, by its four bands together, and
    // only if there is enough of it to say (a band of it that is not thin); either split's
    // word is taken, so that there is one answer for both.
    auto referenceIsMono = false, referenceOutOfPhase = false, mixIsMono = false;

    for (size_t split = 0; split < numSplits; ++split)
    {
        const auto& bands = reference.bands[split];
        const auto enough = std::any_of (bands.begin(), bands.end(), [] (const ReferenceStereo::Band& band) { return ! band.thin; });

        referenceIsMono = referenceIsMono || (enough && reference.wholeDb[split] < Layout::monoReferenceDb);
        referenceOutOfPhase = referenceOutOfPhase || (enough && reference.wholeDb[split] > Layout::outOfPhaseReferenceDb);
        mixIsMono = mixIsMono || solvers[split].mixIsMono();
    }

    StereoSolution solution;
    solution.note = referenceIsMono ? StereoNote::referenceIsMono
                  : referenceOutOfPhase ? StereoNote::referenceOutOfPhase
                  : mixIsMono ? StereoNote::mixIsMono
                              : StereoNote::none;
    solution.valid = ! referenceIsMono && ! referenceOutOfPhase;

    const auto solved = solution.note == StereoNote::none;

    for (size_t split = 0; split < numSplits; ++split)
    {
        auto& solver = solvers[split];

        if (solved)
            solver.solve();

        // Step 9: every gain rounded down, and what the bands then read worked out with those.
        Gains given {};

        for (size_t b = 0; b < given.size(); ++b)
            given[b] = roundedDown (solver.gains[b]);

        for (int b = 0; b < numBands; ++b)
        {
            const auto index = static_cast<size_t> (b);
            const auto& sums = solver.mine.whole[index];
            auto& band = solution.bands[split][index];

            band.sideDb = asSaved (given[index], perDb);
            band.askedDb = asSaved (std::clamp (solver.asked[index], -askedLimitDb, askedLimitDb), perDb);
            band.mineDb = asSaved (solver.width[index], perDb);
            band.referenceDb = asSaved (solver.wanted[index], perDb);
            band.afterDb = asSaved (solver.reads (b, given), perDb);
            band.mineRho = sums.mid + sums.side > 0.0 ? asSaved ((sums.mid - sums.side) / (sums.mid + sums.side), perRho) : 1.0f;

            // A mix that is next to mono is left alone because it is next to mono; a reference
            // that is no width to match leaves every band as it is.
            band.reason = solver.thin[index] ? StereoReason::thin
                        : solver.noSide[index] ? StereoReason::noSide
                        : solution.note == StereoNote::mixIsMono ? StereoReason::nearMono
                        : solved ? solver.reasonOf (b)
                                 : StereoReason::matched;
        }

        if (stats != nullptr)
        {
            stats->passes[split] = solver.mostPasses;
            stats->tries[split] = solver.tries;
            stats->lowered[split] = solver.gainsLowered;
            stats->lastResort[split] = solver.lastResort;
        }
    }

    return solution;
}

//==============================================================================
void packStereo (const StereoSolution& solution, PackedWriter& writer)
{
    for (const auto& split : solution.bands)
    {
        for (const auto& band : split)
        {
            writer.add (static_cast<double> (band.sideDb), perDb);
            writer.add (static_cast<double> (band.askedDb), perDb);
            writer.add (static_cast<double> (band.mineDb), perDb);
            writer.add (static_cast<double> (band.referenceDb), perDb);
            writer.add (static_cast<double> (band.afterDb), perDb);
            writer.add (static_cast<double> (band.mineRho), perRho);
            writer.addWhole (static_cast<int> (band.reason));
        }
    }

    writer.addWhole (static_cast<int> (solution.note));
}

bool unpackStereo (PackedReader& reader, StereoSolution& solution)
{
    if (reader.remaining() != static_cast<size_t> (packedStereoBytes))
        return false;

    static constexpr int gainLow = -1200, gainHigh = 600;           // hundredths: narrowMaxDb and widenMaxDb
    static constexpr int askedLimit = 6000;
    static constexpr int widthLow = -9000, widthHigh = 4000;        // noSideDb and noMidDb
    static constexpr int rhoLimit = 1000;
    static constexpr int lastReason = static_cast<int> (StereoReason::overlap);
    static constexpr int lastNote = static_cast<int> (StereoNote::needsTheFile);

    const auto isWidth = [] (int whole) { return whole >= widthLow && whole <= widthHigh; };

    // What is read here ends as side gains on the audio thread: every number has to be one
    // that the solver could have put there, or none of it is used.
    StereoSolution unpacked;
    auto atWork = false;

    for (auto& split : unpacked.bands)
    {
        for (size_t b = 0; b < split.size(); ++b)
        {
            const auto side = reader.next();
            const auto asked = reader.next();
            const auto mine = reader.next();
            const auto reference = reader.next();
            const auto after = reader.next();
            const auto rho = reader.next();
            const auto reason = reader.next();

            // The low band is never widened.
            if (side < gainLow || side > gainHigh || (b == 0 && side > 0))
                return false;

            if (asked < -askedLimit || asked > askedLimit || ! isWidth (mine) || ! isWidth (reference) || ! isWidth (after))
                return false;

            if (rho < -rhoLimit || rho > rhoLimit || reason < 0 || reason > lastReason)
                return false;

            // A band there was too little of, or with no side at all, is left exactly as it is.
            if ((reason == static_cast<int> (StereoReason::thin) || reason == static_cast<int> (StereoReason::noSide)) && side != 0)
                return false;

            auto& band = split[b];
            band.sideDb = static_cast<float> (side) / static_cast<float> (perDb);
            band.askedDb = static_cast<float> (asked) / static_cast<float> (perDb);
            band.mineDb = static_cast<float> (mine) / static_cast<float> (perDb);
            band.referenceDb = static_cast<float> (reference) / static_cast<float> (perDb);
            band.afterDb = static_cast<float> (after) / static_cast<float> (perDb);
            band.mineRho = static_cast<float> (rho) / static_cast<float> (perRho);
            band.reason = static_cast<StereoReason> (reason);
            atWork = atWork || side != 0;
        }
    }

    const auto note = reader.next();

    // Whatever the note, it comes with every gain at 0: a mix that is next to mono is left
    // alone, and the others stopped the solve.
    if (note < 0 || note > lastNote || (note != static_cast<int> (StereoNote::none) && atWork))
        return false;

    unpacked.note = static_cast<StereoNote> (note);
    unpacked.valid = unpacked.note == StereoNote::none || unpacked.note == StereoNote::mixIsMono;
    solution = unpacked;
    return true;
}

void packReferenceStereo (const ReferenceStereo& reference, PackedWriter& writer)
{
    for (const auto& split : reference.bands)
    {
        for (const auto& band : split)
        {
            writer.add (static_cast<double> (band.widthDb), perDb);
            writer.add (static_cast<double> (band.seconds), perSecond);
            writer.addWhole (band.thin ? 1 : 0);
        }
    }

    for (const auto whole : reference.wholeDb)
        writer.add (static_cast<double> (whole), perDb);

    writer.add (static_cast<double> (reference.correlation), perRho);
    writer.addWhole (reference.hasCorrelation ? 1 : 0);
}

bool unpackReferenceStereo (PackedReader& reader, ReferenceStereo& reference)
{
    if (reader.remaining() != static_cast<size_t> (packedReferenceStereoBytes))
        return false;

    static constexpr int widthLow = -9000, widthHigh = 4000;        // hundredths: noSideDb and noMidDb
    static constexpr int correlationLimit = 1000;

    const auto isWidth = [] (int whole) { return whole >= widthLow && whole <= widthHigh; };

    ReferenceStereo unpacked;

    for (auto& split : unpacked.bands)
    {
        for (auto& band : split)
        {
            const auto width = reader.next();
            const auto seconds = reader.next();
            const auto thin = reader.next();

            if (! isWidth (width) || seconds < 0 || (thin != 0 && thin != 1))
                return false;

            band.widthDb = static_cast<float> (width) / static_cast<float> (perDb);
            band.seconds = static_cast<float> (seconds) / static_cast<float> (perSecond);
            band.thin = thin == 1;
        }
    }

    for (auto& whole : unpacked.wholeDb)
    {
        const auto width = reader.next();

        if (! isWidth (width))
            return false;

        whole = static_cast<float> (width) / static_cast<float> (perDb);
    }

    const auto correlation = reader.next();
    const auto hasCorrelation = reader.next();

    // Without a reading there is nothing in its place.
    if (correlation < -correlationLimit || correlation > correlationLimit || (hasCorrelation != 0 && hasCorrelation != 1)
         || (hasCorrelation == 0 && correlation != 0))
        return false;

    unpacked.correlation = static_cast<float> (correlation) / static_cast<float> (perRho);
    unpacked.hasCorrelation = hasCorrelation == 1;
    unpacked.valid = true;
    reference = unpacked;
    return true;
}

} // namespace proref::dsp
