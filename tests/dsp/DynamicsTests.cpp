// The dynamics match's gain computer and its solver: a band's levels are measured against the
// band's own mean, with silence left out; the solved curve keeps to its limits and never lifts
// tails; the solver gives one answer, leaves alone what it has too little of and what already
// matches, and makes my levels move like the reference's when the reference is my mix through a
// known 3:1 compressor (docs/BUILD_PLAN.md, 2.7, 5.4 and 5.5).

#include "Allocations.h"
#include "Dynamic.h"
#include "Measure.h"
#include "TestFramework.h"

#include "dsp/BandDynamics.h"
#include "dsp/DynamicsSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using namespace proref::dsp;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int numBands = BandLayout::numBands;
    constexpr int curvePoints = DynamicsLayout::curvePoints;

    using Bands = std::array<signals::Stereo, numBands>;

    using dynamic::seriesOf;

    /** A stretch of my mix and a reference, and what the solver makes of the two. */
    struct Match
    {
        Match (const signals::Stereo& mine, const signals::Stereo& reference)
            : mineFir (seriesOf (mine, SeriesWriter::Split::fir)),
              mineTree (seriesOf (mine, SeriesWriter::Split::tree)),
              measured (measureReference (seriesOf (reference, SeriesWriter::Split::fir))),
              solution (solveDynamics (mineFir, mineTree, measured, nullptr))
        {
        }

        LevelSeries mineFir, mineTree;
        ReferenceDynamics measured;
        DynamicsSolution solution;
    };

    /** A compressor twice as slow, in every band, as the plug-in's own gain computers. */
    dynamic::CompressorTimes twiceAsSlow()
    {
        auto times = dynamic::CompressorTimes::perBand();

        for (size_t b = 0; b < times.attackMs.size(); ++b)
        {
            times.attackMs[b] *= 2.0;
            times.releaseMs[b] *= 2.0;
        }

        return times;
    }

    /** The plan's test: 40 s of a mix that moves, and for a reference the same through a known
        3:1 compressor that is as fast, band by band, as the plug-in's own gain computer.
    */
    struct PlanCase
    {
        explicit PlanCase (std::uint32_t seed)
            : mine (dynamic::dynamicProgram (40.0, seed)),
              bands (dynamic::maskBands (mine, rate)),
              reference (dynamic::knownCompressor (bands, 3.0)),
              match (mine, reference)
        {
        }

        signals::Stereo mine;
        Bands bands;
        signals::Stereo reference;
        Match match;
    };

    /** The plan's test for seed 11 is used by many of the tests here: it is made once, and
        forgotten again by the last of them (it is some hundred megabytes).
    */
    std::unique_ptr<PlanCase>& keptPlanCase()
    {
        static std::unique_ptr<PlanCase> kept;
        return kept;
    }

    const PlanCase& planCase()
    {
        auto& kept = keptPlanCase();

        if (kept == nullptr)
            kept = std::make_unique<PlanCase> (11u);

        return *kept;
    }

    /** What is kept of each of the plan's mixes once the case itself is let go (a case is some
        hundred megabytes, this is four): enough to try the same mix against another reference.
    */
    struct PlanMix
    {
        LevelSeries mineFir, mineTree;
        std::array<double, numBands> loudEnd {};            // the level that 95 % of each band's windows stay under
        ReferenceDynamics slowerReference;                  // the mix through a 3:1 compressor twice as slow
    };

    std::map<std::uint32_t, PlanMix>& keptPlanMixes()
    {
        static std::map<std::uint32_t, PlanMix> kept;
        return kept;
    }

    void keepPlanMix (std::uint32_t seed, const PlanCase& plan)
    {
        auto& kept = keptPlanMixes();

        if (kept.find (seed) != kept.end())
            return;

        auto& mix = kept[seed];
        mix.mineFir = plan.match.mineFir;
        mix.mineTree = plan.match.mineTree;
        mix.slowerReference = measureReference (seriesOf (dynamic::knownCompressor (plan.bands, 3.0, twiceAsSlow()), SeriesWriter::Split::fir));

        const auto levels = dynamic::bandLevels (plan.bands, rate);

        for (size_t b = 0; b < levels.size(); ++b)
            mix.loudEnd[b] = dynamic::quantile (levels[b], 0.95);
    }

    /** One of the plan's three mixes: as a test that made the whole case left it, or made here. */
    const PlanMix& planMix (std::uint32_t seed)
    {
        if (keptPlanMixes().find (seed) == keptPlanMixes().end())
        {
            if (seed == 11u)
                keepPlanMix (seed, planCase());
            else
                keepPlanMix (seed, PlanCase (seed));
        }

        return keptPlanMixes().at (seed);
    }

    DynamicsProgram programOf (const DynamicsSolution& solution)
    {
        DynamicsProgram program;
        program.valid = solution.valid;

        for (size_t b = 0; b < program.bands.size(); ++b)
            program.bands[b] = solution.bands[b].program;

        return program;
    }

    bool isAtUnity (const BandProgram& program)
    {
        const auto zero = [] (float value) { return ! (value < 0.0f || value > 0.0f); };

        return std::all_of (program.curve.begin(), program.curve.end(), zero)
                && zero (program.exponent - 1.0f)
                && std::all_of (program.makeUp[0].begin(), program.makeUp[0].end(), zero)
                && std::all_of (program.makeUp[1].begin(), program.makeUp[1].end(), zero);
    }

    /** The slope of a curve between points `span` apart (neighbours, if nothing else is said),
        as level out for level in: the least and the greatest.
    */
    template <typename CurveType>
    std::pair<double, double> slopeRange (const CurveType& curve, size_t span = 1)
    {
        auto least = std::numeric_limits<double>::infinity(), greatest = -least;

        for (size_t i = 0; i + span < curve.size(); ++i)
        {
            const auto slope = 1.0 + (static_cast<double> (curve[i + span]) - static_cast<double> (curve[i])) / (0.5 * static_cast<double> (span));
            least = std::min (least, slope);
            greatest = std::max (greatest, slope);
        }

        return { least, greatest };
    }

    double levelAt (int point)
    {
        return -40.0 + 0.5 * point;
    }

    /** What rounding a curve to hundredths of a decibel can add to a slope: between two points
        half a decibel apart, and between two that are 5 dB apart. A little is added for the
        arithmetic.
    */
    constexpr double roundingOfSlope = 0.02 + 1.0e-4;
    constexpr double roundingOfSlopeOverFiveDb = 0.002 + 1.0e-4;

    //==============================================================================
    /** The gain computer again, written out from the plan's nine steps in the plainest way and
        in double precision, with the plan's table of times: what BandDynamics is held against.
        Step 5 is as it was hardened in step 2b: the fast follower is read at the highest it
        stood within the last 26 ms (found here by looking through them all), let down as fast
        as the follower itself falls, and the slow follower follows that reading.
    */
    struct PlanModel
    {
        PlanModel (double cellRate, int band)
        {
            constexpr std::array<double, 4> attackMs { 30.0, 15.0, 8.0, 4.0 }, releaseMs { 250.0, 150.0, 100.0, 60.0 },
                                            contrastMs { 12.0, 4.0, 1.0, 0.5 }, fastMs { 20.0, 5.0, 5.0, 5.0 };
            const auto step = [cellRate] (double ms) { return 1.0 - std::exp (-1.0 / (0.001 * ms * cellRate)); };
            const auto b = static_cast<size_t> (band);

            kLevel = step (12.0);
            kContrast = step (contrastMs[b]);
            kFast = step (fastMs[b]);
            kSlow = step (500.0);
            kAttack = step (attackMs[b]);
            kRelease = step (releaseMs[b]);

            // 26 ms in cells, to the nearest; the low band holds nothing.
            lately.assign (band == 0 ? size_t { 1 } : static_cast<size_t> (std::lround (0.026 * cellRate)), 0.0);
            kLetDown = band == 0 ? 1.0 : kFast;
        }

        /** `up` and `down` are a cell's two sums already divided by the cell's length. */
        double advance (double up, double down, const BandProgram& program, double amount, bool tree)
        {
            const auto anchor = static_cast<double> (program.anchorDb[tree ? 1 : 0]);
            const auto& table = program.makeUp[tree ? 1 : 0];

            // 1
            const auto tri = first ? up + down : previousUp + down;
            previousUp = up;

            // 2 and 9
            if (first)
                e = { tri, tri, tri };
            else
                for (size_t i = 0; i < e.size(); ++i)
                    e[i] += kLevel * ((i == 0 ? tri : e[i - 1]) - e[i]);

            const auto level = std::clamp (10.0 * std::log10 (std::max (e[2], 1.0e-30)) - anchor, -40.0, 20.0);

            // 3
            slowed = first ? level : slowed + (level > slowed ? kAttack : kRelease) * (level - slowed);

            // 4
            const auto place = (slowed + 40.0) / 0.5;
            const auto point = std::min (static_cast<int> (place), curvePoints - 2);
            const auto below = static_cast<double> (program.curve[static_cast<size_t> (point)]);
            const auto above = static_cast<double> (program.curve[static_cast<size_t> (point + 1)]);
            const auto stage1 = amount * (below + (place - point) * (above - below));

            // 5
            if (first)
            {
                q = { tri, tri, tri };
                fast = slow = held = tri;
                std::fill (lately.begin(), lately.end(), tri);
                cell = 0;
            }
            else
            {
                for (size_t i = 0; i < q.size(); ++i)
                    q[i] += kContrast * ((i == 0 ? tri : q[i - 1]) - q[i]);

                fast += kFast * (q[2] - fast);
                lately[++cell % lately.size()] = fast;

                const auto top = *std::max_element (lately.begin(), lately.end());
                held = top >= held ? top : held + kLetDown * (top - held);
                slow += kSlow * (held - slow);
            }

            const auto floor = std::pow (10.0, (anchor - 40.0) / 10.0);
            contrast = 10.0 * std::log10 ((held + floor) / (slow + floor));

            // 6
            const auto exponentNow = 1.0 + amount * (static_cast<double> (program.exponent) - 1.0);
            const auto stage2 = (exponentNow - 1.0) * 6.0 * std::tanh (contrast / 6.0);

            // 7
            const auto at = amount * 10.0;
            const auto entry = std::min (static_cast<int> (at), 9);
            const auto lower = static_cast<double> (table[static_cast<size_t> (entry)]);
            const auto upper = static_cast<double> (table[static_cast<size_t> (entry + 1)]);
            const auto makeUp = lower + (at - entry) * (upper - lower);

            first = false;

            // 8
            return std::clamp (stage1 + stage2 + makeUp, -18.0, 12.0);
        }

        double kLevel = 1.0, kContrast = 1.0, kFast = 1.0, kSlow = 1.0, kAttack = 1.0, kRelease = 1.0, kLetDown = 1.0;
        std::array<double, 3> e {}, q {};
        std::vector<double> lately;         // the fast follower in each of the last 26 ms of cells
        size_t cell = 0;
        double fast = 0.0, slow = 0.0, held = 0.0, slowed = 0.0, previousUp = 0.0, contrast = 0.0;
        bool first = true;
    };

    /** Which cells of a band are in a window that counts, by the plan's two gates written out
        again in the plainest way: windows of 50 ms half a window apart, those over -70 dBFS,
        and of those the ones no more than 40 dB under their mean.
    */
    std::vector<char> cellsThatCount (const LevelSeries& series, int band)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];
        const auto window = std::max (size_t { 2 }, static_cast<size_t> (std::lround (0.05 * series.cellRate))), hop = window / 2;

        std::vector<size_t> starts;
        std::vector<double> powers;
        double sum = 0.0;

        for (size_t start = 0; start + window <= up.size(); start += hop)
        {
            double power = 0.0;

            for (size_t k = start; k < start + window; ++k)
                power += (static_cast<double> (up[k]) + static_cast<double> (down[k])) / static_cast<double> (window);

            if (power >= 1.0e-7)
            {
                starts.push_back (start);
                powers.push_back (power);
                sum += power;
            }
        }

        std::vector<char> counted (up.size(), 0);

        for (size_t i = 0; i < starts.size(); ++i)
            if (powers[i] >= 1.0e-4 * sum / static_cast<double> (starts.size()))
                std::fill_n (counted.begin() + static_cast<std::ptrdiff_t> (starts[i]), window, char { 1 });

        return counted;
    }

    /** What each cell of a band is played at once a program is played on it, as what its power
        is multiplied by, by the plan's rule for the simulation: a cell is played at the mean of
        the two gains before it. Through advance(), cell by cell, as the audio thread calls it.

        The gain computer has been running all along, in the one way that is laid down for a
        stretch that stands by itself (step 2b): before the first cell it has heard the
        stretch's own first two seconds of cells that count, backwards (a cell heard backwards
        has its two sums the other way round).
    */
    std::vector<double> playedAt (const LevelSeries& series, int band, const BandProgram& program, float amount, bool tree)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];
        std::vector<double> factor (up.size());

        BandDynamics dynamics;
        dynamics.prepareForCells (series.cellRate, band);
        double before = 1.0, twoBefore = 1.0;

        const auto counted = cellsThatCount (series, band);
        const auto wanted = static_cast<size_t> (std::lround (2.0 * series.cellRate));
        size_t until = 0, found = 0;

        while (until < up.size() && found < wanted)
            if (counted[until++] != 0)
                ++found;

        for (auto k = until; k-- > 0;)
        {
            if (counted[k] != 0)
            {
                twoBefore = before;
                before = std::pow (10.0, static_cast<double> (dynamics.advance (down[k], up[k], program, amount, tree)) / 20.0);
            }
        }

        for (size_t k = 0; k < up.size(); ++k)
        {
            const auto gain = 0.5 * (twoBefore + before);
            factor[k] = gain * gain;
            twoBefore = before;
            before = std::pow (10.0, static_cast<double> (dynamics.advance (up[k], down[k], program, amount, tree)) / 20.0);
        }

        return factor;
    }

    /** A gain in dB as the factor it is. */
    double factorOf (float gainDb)
    {
        return std::exp (static_cast<double> (gainDb) * 0.11512925464970228);      // ln 10 / 20
    }

    /** How a gain computer came to a stretch of cells that it is about to play. */
    enum class Past
    {
        ownBeginning,       // warmed for the stretch as such: it has heard the stretch's own first three seconds, backwards
        cellsAhead,         // it has heard the cells of the series that come before the stretch: what really led up to it
        roundAndRound       // it has heard the stretch itself, once round already
    };

    /** What a gain computer that was running before a stretch began makes of the stretch: the
        level and the contrast it reads at each cell of it, and at the two cells it heard last
        before the first. Nothing of the solver's own warming is in this (that is two seconds
        of the cells that count; `ownBeginning` here is three seconds of every cell: the same
        thought, not the same arithmetic).

        advance() is listen() and then gainFor() (gainComputerIsThePlansArithmetic holds the
        two to the same bits), and what is listened to does not hang on the Amount: so a
        stretch is listened to once here, and played at every Amount from that.
    */
    struct Listened
    {
        std::vector<float> level, contrast;
        std::array<float, 2> levelBefore {}, contrastBefore {};
        int heardBefore = 0;
    };

    Listened listenedTo (const LevelSeries& series, size_t first, size_t count, Past past, size_t ahead, int band, float anchorDb)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];

        BandDynamics dynamics;
        dynamics.prepareForCells (series.cellRate, band);

        Listened heard;
        heard.level.resize (count);
        heard.contrast.resize (count);

        // A cell heard backwards has its two sums the other way round.
        const auto hearBefore = [&] (size_t k, bool backwards)
        {
            dynamics.listen (backwards ? down[k] : up[k], backwards ? up[k] : down[k], anchorDb);
            heard.levelBefore = { heard.levelBefore[1], dynamics.getLevelDb() };
            heard.contrastBefore = { heard.contrastBefore[1], dynamics.getContrastDb() };
            ++heard.heardBefore;
        };

        if (past == Past::ownBeginning)
        {
            for (auto k = first + std::min (count, static_cast<size_t> (std::lround (3.0 * series.cellRate))); k-- > first;)
                hearBefore (k, true);
        }
        else if (past == Past::cellsAhead)
        {
            for (auto k = first - std::min (first, ahead); k < first; ++k)
                hearBefore (k, false);
        }
        else
        {
            for (auto k = first; k < first + count; ++k)
                hearBefore (k, false);
        }

        for (size_t k = 0; k < count; ++k)
        {
            dynamics.listen (up[first + k], down[first + k], anchorDb);
            heard.level[k] = dynamics.getLevelDb();
            heard.contrast[k] = dynamics.getContrastDb();
        }

        return heard;
    }

    /** The change, in dB, to the power of a band's cells from `first` on (every one of them,
        each once) when a program is played on them by the gain computer that listened: each
        cell at the mean of the two gains before it, as the plan's rule for the simulation has it.
    */
    double powerChange (const LevelSeries& series, size_t first, const Listened& heard, int band, const BandProgram& program, float amount, bool tree)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];
        const auto gainAt = [&] (float level, float contrast) { return factorOf (BandDynamics::gainFor (level, contrast, program, amount, tree)); };

        auto twoBefore = heard.heardBefore >= 2 ? gainAt (heard.levelBefore[0], heard.contrastBefore[0]) : 1.0;
        auto before = heard.heardBefore >= 1 ? gainAt (heard.levelBefore[1], heard.contrastBefore[1]) : 1.0;
        double in = 0.0, out = 0.0;

        for (size_t k = 0; k < heard.level.size(); ++k)
        {
            const auto gain = 0.5 * (twoBefore + before);
            const auto power = static_cast<double> (up[first + k]) + static_cast<double> (down[first + k]);
            in += power;
            out += power * gain * gain;
            twoBefore = before;
            before = gainAt (heard.level[k], heard.contrast[k]);
        }

        return 10.0 * std::log10 (out / in);
    }

    /** The same through advance(), cell by cell, as the audio thread calls it: what the two
        functions above are held against.
    */
    double powerChangeByAdvance (const LevelSeries& series, size_t first, size_t count, Past past, size_t ahead, int band, const BandProgram& program, float amount, bool tree)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];

        BandDynamics dynamics;
        dynamics.prepareForCells (series.cellRate, band);
        double before = 1.0, twoBefore = 1.0, in = 0.0, out = 0.0;

        const auto hearBefore = [&] (size_t k, bool backwards)
        {
            twoBefore = before;
            before = factorOf (dynamics.advance (backwards ? down[k] : up[k], backwards ? up[k] : down[k], program, amount, tree));
        };

        if (past == Past::ownBeginning)
        {
            for (auto k = first + std::min (count, static_cast<size_t> (std::lround (3.0 * series.cellRate))); k-- > first;)
                hearBefore (k, true);
        }
        else if (past == Past::cellsAhead)
        {
            for (auto k = first - std::min (first, ahead); k < first; ++k)
                hearBefore (k, false);
        }
        else
        {
            for (auto k = first; k < first + count; ++k)
                hearBefore (k, false);
        }

        for (auto k = first; k < first + count; ++k)
        {
            const auto gain = 0.5 * (twoBefore + before);
            const auto power = static_cast<double> (up[k]) + static_cast<double> (down[k]);
            in += power;
            out += power * gain * gain;
            twoBefore = before;
            before = factorOf (dynamics.advance (up[k], down[k], program, amount, tree));
        }

        return 10.0 * std::log10 (out / in);
    }

    /** The cells of a series from `first` on, `count` of them, as a series of their own. */
    LevelSeries stretchOf (const LevelSeries& whole, size_t first, size_t count)
    {
        LevelSeries stretch;
        stretch.cellRate = whole.cellRate;

        for (size_t b = 0; b < stretch.up.size(); ++b)
        {
            const auto from = static_cast<std::ptrdiff_t> (first), to = static_cast<std::ptrdiff_t> (first + count);
            stretch.up[b].assign (whole.up[b].begin() + from, whole.up[b].begin() + to);
            stretch.down[b].assign (whole.down[b].begin() + from, whole.down[b].begin() + to);
        }

        return stretch;
    }

    /** A band's own level over a series, in dBFS: where its anchor would stand. */
    double levelOf (const LevelSeries& series, int band)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        double sum = 0.0;

        for (size_t k = 0; k < up.size(); ++k)
            sum += static_cast<double> (up[k]) + static_cast<double> (series.down[static_cast<size_t> (band)][k]);

        return 10.0 * std::log10 (std::max (sum / static_cast<double> (up.size()), 1.0e-30));
    }

    /** What stage 2 alone does to a band, cell by cell, in dB: no curve, no make-up, that
        exponent, an Amount of 100 %, the band's own level for an anchor. The series is heard
        once round first, so the gain computer is not new to it.
    */
    std::vector<double> stageTwoGain (const LevelSeries& series, int band, float exponent)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];

        BandProgram program;
        program.exponent = exponent;
        program.anchorDb[0] = program.anchorDb[1] = static_cast<float> (levelOf (series, band));

        BandDynamics dynamics;
        dynamics.prepareForCells (series.cellRate, band);
        std::vector<double> gain (up.size());

        for (int round = 0; round < 2; ++round)
            for (size_t k = 0; k < up.size(); ++k)
                gain[k] = static_cast<double> (dynamics.advance (up[k], down[k], program, 1.0f, false));

        return gain;
    }

    /** The most that a match solved from a capture alone changes a band's power over that
        capture, in dB, over the four bands, both splits and the tenths of the Amount that are
        named, with the gain computer come to the capture in each of the three ways. The capture
        is the cells of the two series from `first` on, `count` of them; the solver is given
        those and nothing else.
    */
    struct Kept
    {
        double warmed = 0.0, withThePast = 0.0, roundAndRound = 0.0;
        int atALimit = 0;           // bands whose exponent stands at one of its limits
        bool solved = false;        // every band was given a program
    };

    Kept keptOver (const LevelSeries& wholeFir, const LevelSeries& wholeTree, size_t first, size_t count, size_t ahead,
                   const ReferenceDynamics& reference, const std::vector<int>& tenths)
    {
        Kept kept;
        const auto solution = solveDynamics (stretchOf (wholeFir, first, count), stretchOf (wholeTree, first, count), reference, nullptr);
        kept.solved = solution.valid;

        for (int b = 0; b < numBands; ++b)
        {
            const auto& band = solution.bands[static_cast<size_t> (b)];
            kept.solved = kept.solved && ! band.thin;
            kept.atALimit += band.program.exponent <= DynamicsLayout::exponentMin (b) || band.program.exponent >= DynamicsLayout::exponentMax (b) ? 1 : 0;

            for (const auto tree : { false, true })
            {
                const auto& series = tree ? wholeTree : wholeFir;
                const auto anchor = band.program.anchorDb[tree ? 1 : 0];
                const auto warm = listenedTo (series, first, count, Past::ownBeginning, 0, b, anchor);
                const auto real = listenedTo (series, first, count, Past::cellsAhead, ahead, b, anchor);
                const auto round = listenedTo (series, first, count, Past::roundAndRound, 0, b, anchor);

                for (const auto j : tenths)
                {
                    const auto amount = static_cast<float> (j) / 10.0f;
                    kept.warmed = std::max (kept.warmed, std::abs (powerChange (series, first, warm, b, band.program, amount, tree)));
                    kept.withThePast = std::max (kept.withThePast, std::abs (powerChange (series, first, real, b, band.program, amount, tree)));
                    kept.roundAndRound = std::max (kept.roundAndRound, std::abs (powerChange (series, first, round, b, band.program, amount, tree)));
                }
            }
        }

        return kept;
    }

    /** What one band's cells are after a program has been played on them: each cell's power. */
    std::vector<double> simulated (const LevelSeries& series, int band, const BandProgram& program, float amount, bool tree)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];
        auto power = playedAt (series, band, program, amount, tree);

        for (size_t k = 0; k < power.size(); ++k)
            power[k] *= static_cast<double> (up[k]) + static_cast<double> (down[k]);

        return power;
    }

    /** The same of all four bands, as a series again: what comes out can then be measured the
        way a reference is.
    */
    LevelSeries simulatedSeries (const LevelSeries& series, const DynamicsSolution& solution, float amount, bool tree)
    {
        LevelSeries out;
        out.cellRate = series.cellRate;

        for (size_t b = 0; b < out.up.size(); ++b)
        {
            const auto factor = playedAt (series, static_cast<int> (b), solution.bands[b].program, amount, tree);
            out.up[b].resize (factor.size());
            out.down[b].resize (factor.size());

            for (size_t k = 0; k < factor.size(); ++k)
            {
                out.up[b][k] = static_cast<float> (static_cast<double> (series.up[b][k]) * factor[k]);
                out.down[b][k] = static_cast<float> (static_cast<double> (series.down[b][k]) * factor[k]);
            }
        }

        return out;
    }

    double sumOf (const std::vector<double>& values)
    {
        double sum = 0.0;

        for (const auto v : values)
            sum += v;

        return sum;
    }

    /** The power of each window of 50 ms, half a window apart, of the four bands together: what
        the solver's first gate goes by.
    */
    std::vector<double> windowsOfTheWhole (const LevelSeries& series)
    {
        const auto window = std::max (size_t { 2 }, static_cast<size_t> (std::lround (0.05 * series.cellRate))), hop = window / 2;
        std::vector<double> powers;

        for (size_t start = 0; start + window <= series.up[0].size(); start += hop)
        {
            double sum = 0.0;

            for (size_t b = 0; b < series.up.size(); ++b)
                for (size_t k = 0; k < window; ++k)
                    sum += static_cast<double> (series.up[b][start + k]) + static_cast<double> (series.down[b][start + k]);

            powers.push_back (sum / static_cast<double> (window));
        }

        return powers;
    }

    /** Cells made up to show where the first gate stands: no audio, every figure is put in by
        hand. The three lower bands carry the piece: 12 s of a loud part, with -10 dBFS for the
        four bands together, then 24 s that lie 50 dB under it, and later 120 s that lie 70 dB
        under it. The top band has nothing but two passages of 12 s, each alone in the signal
        while it lasts: one 53.5 dB under the loud part, and after the 120 s one 59.4 dB under
        it. How many seconds the top band counts says where the gate stands.

        With `clickOverDb` over nothing, one window of 50 ms in the middle of the loud part
        stands that many dB over it, in the three lower bands.
    */
    LevelSeries cellsToFindTheFirstGate (double clickOverDb)
    {
        static constexpr size_t aSecond = 1500, window = 75, hop = 37;
        static constexpr double loud = 1.0e-1;

        LevelSeries series;
        series.cellRate = static_cast<double> (aSecond);

        // A band's power is its two sums together, and the three lower bands share theirs.
        const auto add = [&series] (size_t cells, double lower, double top)
        {
            const auto bands = series.up.size();

            for (size_t b = 0; b < bands; ++b)
            {
                const auto each = static_cast<float> (b + 1 < bands ? lower / (2.0 * static_cast<double> (bands - 1)) : top / 2.0);
                series.up[b].insert (series.up[b].end(), cells, each);
                series.down[b].insert (series.down[b].end(), cells, each);
            }
        };

        if (clickOverDb > 0.0)
        {
            // The click is one of the solver's own windows, the 244th, and nothing but that.
            add (243 * hop, loud, 0.0);
            add (window, loud * std::pow (10.0, clickOverDb / 10.0), 0.0);
            add (12 * aSecond - 243 * hop, loud, 0.0);
        }
        else
        {
            add (12 * aSecond, loud, 0.0);
        }

        add (24 * aSecond, loud * 1.0e-5, 0.0);
        add (12 * aSecond, 0.0, loud * std::pow (10.0, -5.35));
        add (120 * aSecond, loud * 1.0e-7, 0.0);
        add (12 * aSecond, 0.0, loud * std::pow (10.0, -5.94));
        return series;
    }

    double cellPower (const LevelSeries& series, int band)
    {
        const auto& up = series.up[static_cast<size_t> (band)];
        const auto& down = series.down[static_cast<size_t> (band)];
        double sum = 0.0;

        for (size_t k = 0; k < up.size(); ++k)
            sum += static_cast<double> (up[k]) + static_cast<double> (down[k]);

        return sum;
    }

    /** The greatest change, in dB, that a solution makes to a band's power, over every tenth of
        the Amount: on the cells of one split, with that split's anchor and make-up.
    */
    double worstPowerChange (const LevelSeries& series, int band, const BandProgram& program, bool tree)
    {
        const auto before = cellPower (series, band);
        double worst = 0.0;

        for (int j = 1; j <= 10; ++j)
            worst = std::max (worst, std::abs (10.0 * std::log10 (sumOf (simulated (series, band, program, static_cast<float> (j) / 10.0f, tree)) / before)));

        return worst;
    }

    using dynamic::played;      // a program played on a signal the way the plug-in's engine plays it

    double meanSquare (const signals::Stereo& s)
    {
        double sum = 0.0;

        for (size_t n = 0; n < s.left.size(); ++n)
            sum += static_cast<double> (s.left[n]) * static_cast<double> (s.left[n]) + static_cast<double> (s.right[n]) * static_cast<double> (s.right[n]);

        return sum / static_cast<double> (std::max<size_t> (1, s.left.size()));
    }

    signals::Stereo part (const signals::Stereo& s, int from, int to)
    {
        signals::Stereo p;
        p.left.assign (s.left.begin() + from, s.left.begin() + to);
        p.right.assign (s.right.begin() + from, s.right.begin() + to);
        return p;
    }

    signals::Stereo silence (int size)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (size), 0.0f);
        s.right = s.left;
        return s;
    }

    /** A steady sine in each of the four bands, all at one peak level, and after that a gain in
        dB that may change with the time in seconds: notes that are held, with no sudden moves
        but the ones that are asked for.
    */
    signals::Stereo sineInEachBand (double seconds, double peakDb, const std::array<double, numBands>& frequencies,
                                    const std::function<double (double)>& gainDbAt = {})
    {
        auto sum = silence (static_cast<int> (seconds * rate));

        for (const auto frequency : frequencies)
        {
            const auto sine = signals::sine (rate, frequency, peakDb, seconds);

            for (size_t n = 0; n < sum.left.size(); ++n)
            {
                sum.left[n] += sine.left[n];
                sum.right[n] += sine.right[n];
            }
        }

        for (size_t n = 0; gainDbAt != nullptr && n < sum.left.size(); ++n)
        {
            const auto gain = static_cast<float> (signals::dbToGain (gainDbAt (static_cast<double> (n) / rate)));
            sum.left[n] *= gain;
            sum.right[n] *= gain;
        }

        return sum;
    }

    template <typename Values>
    bool sameBits (const Values& a, const Values& b)
    {
        return a.size() == b.size() && std::memcmp (a.data(), b.data(), sizeof (a[0]) * a.size()) == 0;
    }

    bool sameBits (float a, float b)
    {
        return std::memcmp (&a, &b, sizeof (float)) == 0;
    }

    /** Field by field: the structs have gaps between their fields that nothing ever sets. */
    bool sameBits (const DynamicsSolution& a, const DynamicsSolution& b)
    {
        auto same = a.valid == b.valid && a.mineThin == b.mineThin;

        for (size_t i = 0; i < a.bands.size(); ++i)
        {
            const auto& x = a.bands[i];
            const auto& y = b.bands[i];

            same = same && x.thin == y.thin
                    && sameBits (x.distanceBefore, y.distanceBefore) && sameBits (x.distanceAfter, y.distanceAfter) && sameBits (x.seconds, y.seconds)
                    && sameBits (x.program.anchorDb, y.program.anchorDb) && sameBits (x.program.curve, y.program.curve)
                    && sameBits (x.program.exponent, y.program.exponent)
                    && sameBits (x.program.makeUp[0], y.program.makeUp[0]) && sameBits (x.program.makeUp[1], y.program.makeUp[1]);
        }

        return same;
    }

    /** How much of the distance to the reference a match took away. */
    double fall (const BandSolution& band)
    {
        return 1.0 - static_cast<double> (band.distanceAfter) / static_cast<double> (band.distanceBefore);
    }

    /** A third, the slope of a 3:1 compressor, and the plan's two tolerances about it. */
    constexpr double wantedSlope = 1.0 / 3.0;

    bool slopeIsWithin (double slope, double tolerance)
    {
        return std::abs (slope - wantedSlope) <= tolerance * wantedSlope;
    }
}

//==============================================================================
PROREF_TEST (cellsAreTheWeightedSumsThePlanGives)
{
    for (const auto length : { 32, 64, 128 })
    {
        CellMeter meter;
        meter.prepare (length);

        // Three cells of powers that are all different, checked against the sums written out.
        for (int cell = 0; cell < 3; ++cell)
        {
            double up = 0.0, down = 0.0, total = 0.0;

            for (int n = 0; n < length; ++n)
            {
                const auto power = 0.001f * static_cast<float> ((cell * 37 + n * 11) % 23 + 1);
                const auto weight = (n + 0.5) / length;
                up += weight * static_cast<double> (power);
                down += (1.0 - weight) * static_cast<double> (power);
                total += static_cast<double> (power);

                const auto complete = meter.add (power);
                CHECK (complete == (n == length - 1));
            }

            // As mean powers: the two together are the mean power of the cell.
            CHECK_NEAR (meter.up, up / length, 1.0e-6 * total / length);
            CHECK_NEAR (meter.down, down / length, 1.0e-6 * total / length);
            CHECK_NEAR (static_cast<double> (meter.up) + static_cast<double> (meter.down), total / length, 1.0e-6 * total / length);
        }

        // A reset in the middle of a cell starts the cell again.
        meter.add (5.0f);
        meter.reset();
        auto completed = 0;

        for (int n = 0; n < length; ++n)
            completed += meter.add (1.0f) ? 1 : 0;

        CHECK (completed == 1);
        CHECK_NEAR (meter.up, 0.5, 1.0e-6);
        CHECK_NEAR (meter.down, 0.5, 1.0e-6);
    }

    CHECK (DynamicsLayout::cellSamples (44100.0) == 32 && DynamicsLayout::cellSamples (96000.0) == 64 && DynamicsLayout::cellSamples (192000.0) == 128);
    CHECK_NEAR (DynamicsLayout::cellRate (48000.0), 1500.0, 1.0e-9);
    CHECK_NEAR (DynamicsLayout::cellRate (192000.0), 1500.0, 1.0e-9);
    CHECK_NEAR (DynamicsLayout::cellRate (88200.0), 1378.125, 1.0e-9);
}

PROREF_TEST (seriesAreTheBandsCellByCell)
{
    // A burst of noise after a silence and before another, at two rates: the cells of the series
    // against the bands themselves, summed up directly. They are in step with the audio only if
    // exactly the split's latency is left out at the start.
    for (const auto sampleRate : { 48000.0, 96000.0 })
    {
        const auto cell = DynamicsLayout::cellSamples (sampleRate);
        auto input = silence (cell * 100 + 7);
        input.append (measure::programNoise (static_cast<int> (0.5 * sampleRate) + 13, 3));
        input.append (silence (cell * 50));

        for (const auto split : { SeriesWriter::Split::fir, SeriesWriter::Split::tree })
        {
            const auto fir = split == SeriesWriter::Split::fir;
            const auto latency = fir ? BandLayout::latency (sampleRate) : 0;
            const auto series = seriesOf (input, split, sampleRate);
            const auto cells = input.size() / cell;

            // The bands, from a split of the test's own, with silence after to bring the last of them out.
            auto padded = input;
            padded.left.resize (static_cast<size_t> (input.size() + latency), 0.0f);
            padded.right.resize (static_cast<size_t> (input.size() + latency), 0.0f);

            Bands bands;
            BandBlock block {};

            for (size_t b = 0; b < bands.size(); ++b)
            {
                bands[b] = silence (padded.size());
                block[b] = { bands[b].left.data(), bands[b].right.data() };
            }

            FirBandSplit firSplit;
            TreeBandSplit treeSplit;

            if (fir)
            {
                firSplit.prepare (sampleRate);
                firSplit.process (padded.left.data(), padded.right.data(), padded.size(), nullptr, nullptr, block);
            }
            else
            {
                treeSplit.prepare (sampleRate);
                treeSplit.process (padded.left.data(), padded.right.data(), padded.size(), block);
            }

            CHECK_NEAR (series.cellRate, sampleRate / cell, 1.0e-9);

            for (size_t b = 0; b < bands.size(); ++b)
            {
                CHECK (static_cast<int> (series.up[b].size()) == cells && static_cast<int> (series.down[b].size()) == cells);

                if (static_cast<int> (series.up[b].size()) != cells)
                    continue;

                double worst = 0.0, loudest = 0.0;

                for (int k = 0; k < cells; ++k)
                {
                    double up = 0.0, down = 0.0;

                    for (int n = 0; n < cell; ++n)
                    {
                        const auto at = static_cast<size_t> (latency + k * cell + n);
                        const auto power = static_cast<double> (bands[b].left[at]) * static_cast<double> (bands[b].left[at])
                                            + static_cast<double> (bands[b].right[at]) * static_cast<double> (bands[b].right[at]);
                        up += (n + 0.5) / cell * power;
                        down += (1.0 - (n + 0.5) / cell) * power;
                    }

                    worst = std::max ({ worst, std::abs (static_cast<double> (series.up[b][static_cast<size_t> (k)]) - up / cell),
                                        std::abs (static_cast<double> (series.down[b][static_cast<size_t> (k)]) - down / cell) });
                    loudest = std::max (loudest, (up + down) / cell);
                }

                CHECK_MSG (loudest > 1.0e-6 && worst <= 1.0e-5 * loudest,
                           "band " << b + 1 << " of the " << (fir ? "linear-phase" : "tree") << " series at " << sampleRate << " Hz is off the bands by "
                               << worst << " (loudest cell " << loudest << ")");
            }

            // And the same in whatever blocks the audio is pushed.
            for (const auto blockSize : { 1, 37, 4096 })
            {
                const auto again = seriesOf (input, split, sampleRate, blockSize);

                for (size_t b = 0; b < bands.size(); ++b)
                    CHECK (sameBits (again.up[b], series.up[b]) && sameBits (again.down[b], series.down[b]));
            }
        }
    }

    // A writer that was never prepared, and one that has finished, take nothing.
    SeriesWriter writer;
    const auto noise = measure::programNoise (4800, 1);
    writer.push (noise.left.data(), noise.right.data(), noise.size());
    writer.finish();
    CHECK (writer.series.up[0].empty());

    writer.prepare (rate, 0.1, SeriesWriter::Split::tree);
    writer.push (noise.left.data(), noise.right.data(), noise.size());
    writer.finish();
    writer.push (noise.left.data(), noise.right.data(), noise.size());
    writer.finish();
    CHECK (writer.series.up[0].size() == 150);

    // Preparing again starts afresh.
    writer.prepare (rate, 0.1, SeriesWriter::Split::fir);
    CHECK (writer.series.up[0].empty() && writer.series.down[3].empty());
}

PROREF_TEST (gainComputerIsThePlansArithmetic)
{
    // A program with something in every part of it, on the plan's test signal, at two Amounts
    // and for both splits: BandDynamics against the plan's nine steps written out again.
    //
    // And at both families of rates. The plan's times are milliseconds, and a cell is 32
    // samples at 48 kHz and at 44.1 kHz alike: 1500 cells a second and 1378.125, so that the
    // 26 ms a follower holds on for are 39 cells at one and 36 at the other. The same cells
    // are taken as so many a second (a cell is a cell): a hold counted as 39 cells at every
    // rate, where the plan has milliseconds, is up to 0.66 dB off at 44.1 kHz.
    const auto& plan = planCase();

    for (int b = 0; b < numBands; ++b)
    {
        const auto band = static_cast<size_t> (b);
        auto program = plan.match.solution.bands[band].program;
        program.exponent = b == 0 ? 0.75f : 1.6f;

        for (size_t j = 0; j < program.makeUp[0].size(); ++j)
        {
            program.makeUp[0][j] = -0.17f * static_cast<float> (j);
            program.makeUp[1][j] = 0.05f * static_cast<float> (j * j);
        }

        for (const auto tree : { false, true })
        {
            const auto& series = tree ? plan.match.mineTree : plan.match.mineFir;

            for (const auto sampleRate : { rate, 44100.0 })
            {
                for (const auto amount : { 1.0f, 0.37f })
                {
                    BandDynamics dynamics;
                    dynamics.prepare (sampleRate, b);
                    PlanModel model (DynamicsLayout::cellRate (sampleRate), b);
                    double worst = 0.0, worstContrast = 0.0, lowest = 0.0, highest = 0.0;

                    for (size_t k = 0; k < series.up[band].size(); ++k)
                    {
                        const auto gain = static_cast<double> (dynamics.advance (series.up[band][k], series.down[band][k], program, amount, tree));
                        const auto wanted = model.advance (static_cast<double> (series.up[band][k]), static_cast<double> (series.down[band][k]),
                                                           program, static_cast<double> (amount), tree);
                        worst = std::max (worst, std::abs (gain - wanted));
                        worstContrast = std::max (worstContrast, std::abs (static_cast<double> (dynamics.getContrastDb()) - model.contrast));
                        lowest = std::min (lowest, gain);
                        highest = std::max (highest, gain);

                        // advance() is listen() and gainFor(), and nothing else.
                        CHECK (sameBits (static_cast<float> (gain), BandDynamics::gainFor (dynamics.getLevelDb(), dynamics.getContrastDb(), program, amount, tree)));
                    }

                    CHECK_MSG (worst <= 1.0e-3 && worstContrast <= 1.0e-3,
                               "band " << b + 1 << (tree ? " (tree)" : "") << " at an Amount of " << amount << " and " << DynamicsLayout::cellRate (sampleRate) << " cells a second is " << worst
                                   << " dB off the plan's arithmetic (its contrast " << worstContrast << " dB)");

                    // None of which is true of a gain that never moves.
                    CHECK_GREATER (highest - lowest, 3.0);
                }
            }
        }
    }
}

PROREF_TEST (gainComputerReadsTheCurveAtTheBandsLevel)
{
    // Steady cells at a known level against the anchor: once the level has settled the gain is
    // the curve at that level, a straight line between its points, and the curve's end beyond it.
    BandProgram program;
    program.anchorDb = { -20.0f, -26.0f };

    for (int i = 0; i < curvePoints; ++i)
        program.curve[static_cast<size_t> (i)] = static_cast<float> (0.004 * (levelAt (i) + 3.0) * (levelAt (i) - 12.0));

    const auto curveAt = [&program] (double level)
    {
        const auto place = (std::clamp (level, -40.0, 20.0) + 40.0) / 0.5;
        const auto point = std::min (static_cast<int> (place), curvePoints - 2);
        const auto below = static_cast<double> (program.curve[static_cast<size_t> (point)]);
        return below + (place - point) * (static_cast<double> (program.curve[static_cast<size_t> (point + 1)]) - below);
    };

    for (int b = 0; b < numBands; ++b)
    {
        for (const auto tree : { false, true })
        {
            for (const auto level : { -55.0, -40.0, -17.3, -3.25, 0.0, 6.6, 20.0, 31.0 })
            {
                const auto anchor = static_cast<double> (program.anchorDb[tree ? 1 : 0]);
                const auto power = static_cast<float> (0.5 * std::pow (10.0, (anchor + level) / 10.0));

                BandDynamics dynamics;
                dynamics.prepare (rate, b);

                // The first cell is taken as how things have always been: the gain is right at once.
                const auto first = dynamics.advance (power, power, program, 1.0f, tree);
                CHECK_NEAR (first, curveAt (level), 2.0e-3);
                CHECK_NEAR (dynamics.getLevelDb(), std::clamp (level, -40.0, 20.0), 1.0e-3);
                CHECK_NEAR (dynamics.getContrastDb(), 0.0, 1.0e-4);

                // And at 40 % of the Amount it is 40 % of that.
                CHECK_NEAR (BandDynamics::gainFor (dynamics.getLevelDb(), 0.0f, program, 0.4f, tree), 0.4 * curveAt (level), 2.0e-3);
            }

            // A step of 10 dB up, then down again: the level arrives, by the band's attack and release.
            BandDynamics dynamics;
            dynamics.prepare (rate, b);
            const auto anchor = static_cast<double> (program.anchorDb[tree ? 1 : 0]);
            const auto quiet = static_cast<float> (0.5 * std::pow (10.0, (anchor - 5.0) / 10.0));
            const auto loud = static_cast<float> (0.5 * std::pow (10.0, (anchor + 5.0) / 10.0));
            dynamics.advance (quiet, quiet, program, 1.0f, tree);

            const auto cellsToCross = [&] (float power, double crossing, bool rising)
            {
                for (int k = 1; k <= 3000; ++k)
                {
                    dynamics.advance (power, power, program, 1.0f, tree);

                    if (rising ? dynamics.getLevelDb() >= crossing : dynamics.getLevelDb() <= crossing)
                        return k;
                }

                return 3000;
            };

            const auto up = cellsToCross (loud, 4.0, true) / 1.5;
            for (int k = 0; k < 3000; ++k)
                dynamics.advance (loud, loud, program, 1.0f, tree);

            CHECK_NEAR (dynamics.getLevelDb(), 5.0, 1.0e-3);
            const auto down = cellsToCross (quiet, -4.0, false) / 1.5;

            // Nine tenths of the way, in milliseconds. Up: the three smoothers of 12 ms and then
            // the attack. Down: the release, which is far slower than anything before it.
            constexpr std::array<double, 4> attackMs { 30.0, 15.0, 8.0, 4.0 }, releaseMs { 250.0, 150.0, 100.0, 60.0 };
            const auto attack = attackMs[static_cast<size_t> (b)], release = releaseMs[static_cast<size_t> (b)];
            CHECK_MSG (up > 2.3 * attack && up < 2.3 * attack + 80.0, "band " << b + 1 << " takes " << up << " ms to come up 9 of 10 dB (attack " << attack << " ms)");
            CHECK_MSG (down > 2.3 * release && down < 2.3 * release + 80.0, "band " << b + 1 << " takes " << down << " ms to come down 9 of 10 dB (release " << release << " ms)");
        }
    }
}

PROREF_TEST (gainComputerStartsAfreshAfterAReset)
{
    // The engine resets a band's gain computer when the audio stops and starts again. After
    // that nothing of what went before may be left: two seconds 20 dB over the band's own level
    // would otherwise have the first sound after them read as a sudden drop, and played wrong.
    BandProgram program;
    program.exponent = 2.0f;
    program.anchorDb = { -20.0f, -23.0f };

    for (int i = 0; i < curvePoints; ++i)
        program.curve[static_cast<size_t> (i)] = static_cast<float> (-0.5 * levelAt (i));

    const auto cells = seriesOf (dynamic::bursts (2.0, 14, 15.0), SeriesWriter::Split::fir);

    for (int b = 0; b < numBands; ++b)
    {
        for (const auto tree : { false, true })
        {
            const auto anchor = static_cast<double> (program.anchorDb[tree ? 1 : 0]);
            const auto atDb = [anchor] (double db) { return static_cast<float> (0.5 * std::pow (10.0, (anchor + db) / 10.0)); };

            BandDynamics used, unused;
            used.prepare (rate, b);
            unused.prepare (rate, b);

            for (int k = 0; k < 3000; ++k)
                used.advance (atDb (20.0), atDb (20.0), program, 1.0f, tree);

            CHECK_NEAR (used.getLevelDb(), 20.0, 1.0e-3);
            used.reset();

            // One cell 10 dB under the band's own level: it is taken as how things have always
            // been, exactly as a gain computer that has heard nothing yet takes it.
            const auto afterReset = used.advance (atDb (-10.0), atDb (-10.0), program, 1.0f, tree);
            const auto fromNew = unused.advance (atDb (-10.0), atDb (-10.0), program, 1.0f, tree);
            CHECK_MSG (sameBits (afterReset, fromNew), "band " << b + 1 << ": the first gain after a reset is " << afterReset << " dB, and " << fromNew << " dB from one that is new");
            CHECK_NEAR (afterReset, 5.0, 2.0e-3);
            CHECK_NEAR (used.getLevelDb(), -10.0, 1.0e-3);
            CHECK_NEAR (used.getContrastDb(), 0.0, 1.0e-4);

            // And so it goes on: the two are the same from there, bit for bit, on sound that moves.
            auto same = true;

            for (size_t k = 0; k < cells.up[static_cast<size_t> (b)].size(); ++k)
            {
                const auto up = cells.up[static_cast<size_t> (b)][k], down = cells.down[static_cast<size_t> (b)][k];
                same = same && sameBits (used.advance (up, down, program, 1.0f, tree), unused.advance (up, down, program, 1.0f, tree))
                        && sameBits (used.getLevelDb(), unused.getLevelDb()) && sameBits (used.getContrastDb(), unused.getContrastDb());
            }

            CHECK (same);

            // A reset in the middle of that, on both: the cell before the reset is forgotten too
            // (the first cell after it stands for itself, not for the edge between the two).
            used.reset();
            unused.prepare (rate, b);
            CHECK (sameBits (used.advance (atDb (3.0), atDb (-3.0), program, 1.0f, tree), unused.advance (atDb (3.0), atDb (-3.0), program, 1.0f, tree)));
            CHECK_NEAR (used.getLevelDb(), 10.0 * std::log10 (0.5 * (std::pow (10.0, 0.3) + std::pow (10.0, -0.3))), 1.0e-3);
        }
    }
}

PROREF_TEST (gainComputerKeepsItsTimesAtEveryRate)
{
    // A band's times are in milliseconds, whatever the sample rate: at 44.1 kHz and its doubles
    // there are 1378.125 cells in a second and not 1500, and prepare() has to know. The solver
    // prepares its gain computers by cells a second; the engine prepares its own by sample rate.
    // The two must come to the same, or what the solver found is not what plays.
    struct Rate { double sampleRate; int scale; };

    BandProgram program;
    program.exponent = 1.6f;
    program.anchorDb = { -20.0f, -20.0f };

    for (int i = 0; i < curvePoints; ++i)
        program.curve[static_cast<size_t> (i)] = static_cast<float> (-0.3 * levelAt (i));

    const auto loud = static_cast<float> (0.5 * std::pow (10.0, -1.0)), quiet = static_cast<float> (0.5 * std::pow (10.0, -3.0));    // 10 dB over the anchor, 10 dB under
    std::array<double, numBands> fallAt48 {};

    const std::array<Rate, 6> rates { Rate { 48000.0, 1 }, Rate { 44100.0, 1 }, Rate { 88200.0, 2 }, Rate { 96000.0, 2 }, Rate { 176400.0, 4 }, Rate { 192000.0, 4 } };

    for (size_t index = 0; index < rates.size(); ++index)
    {
        // Cells of 32 samples, 64 and 128 at the higher rates: worked out here, not asked for.
        const auto r = rates[index];
        const auto cellsPerSecond = r.sampleRate / (32.0 * r.scale);

        for (int b = 0; b < numBands; ++b)
        {
            BandDynamics byRate, byCells;
            byRate.prepare (r.sampleRate, b);
            byCells.prepareForCells (cellsPerSecond, b);
            auto same = true;
            int cellsToFall = 0;

            for (int k = 0; k < 6000; ++k)
            {
                const auto power = k < 3000 ? loud : quiet;
                same = same && sameBits (byRate.advance (power, power, program, 1.0f, false), byCells.advance (power, power, program, 1.0f, false));

                if (k == 2999)
                    CHECK_NEAR (byRate.getLevelDb(), 10.0, 1.0e-2);

                if (k >= 3000 && cellsToFall == 0 && byRate.getLevelDb() <= -8.0f)
                    cellsToFall = k - 2999;
            }

            CHECK_MSG (same, "band " << b + 1 << " at " << r.sampleRate << " Hz: prepared by sample rate it is not what it is prepared by cells a second");

            // 18 of the 20 dB down, in milliseconds: the same at every rate, within a hundredth.
            const auto fall = 1000.0 * cellsToFall / cellsPerSecond;
            auto& at48 = fallAt48[static_cast<size_t> (b)];
            at48 = index == 0 ? fall : at48;
            CHECK_MSG (cellsToFall > 0 && std::abs (fall / at48 - 1.0) <= 0.01,
                       "band " << b + 1 << " at " << r.sampleRate << " Hz comes down 18 of 20 dB in " << fall << " ms, at 48 kHz in " << at48 << " ms");
        }
    }

    // And those times are the band's own: the low band is the slowest by far.
    CHECK (fallAt48[0] > 1.4 * fallAt48[1] && fallAt48[1] > 1.2 * fallAt48[2] && fallAt48[2] > 1.2 * fallAt48[3]);
    std::printf ("    18 of 20 dB down in %.1f, %.1f, %.1f, %.1f ms (bands 1 to 4, every rate within 1 %% of that)\n", fallAt48[0], fallAt48[1], fallAt48[2], fallAt48[3]);
}

PROREF_TEST (gainComputerDoesNothingAtAnAmountOfNothing)
{
    // Every part of a program at its furthest: at an Amount of 0 the gain is still exactly 0 dB,
    // whatever is heard. (A program's make-up is always 0 at an Amount of 0.)
    BandProgram program;
    program.anchorDb = { -24.0f, -25.0f };
    program.curve.fill (9.0f);
    program.exponent = 2.0f;

    for (size_t j = 1; j < program.makeUp[0].size(); ++j)
        program.makeUp[0][j] = program.makeUp[1][j] = 12.0f;

    const auto noise = seriesOf (dynamic::bursts (2.0, 9, 18.0), SeriesWriter::Split::fir);

    for (int b = 0; b < numBands; ++b)
    {
        for (const auto tree : { false, true })
        {
            BandDynamics dynamics;
            dynamics.prepare (rate, b);
            auto allZero = true;
            float most = 0.0f;

            for (size_t k = 0; k < noise.up[static_cast<size_t> (b)].size(); ++k)
            {
                const auto up = noise.up[static_cast<size_t> (b)][k], down = noise.down[static_cast<size_t> (b)][k];
                const auto gain = dynamics.advance (up, down, program, 0.0f, tree);
                allZero = allZero && ! (gain < 0.0f || gain > 0.0f);
                allZero = allZero && sameBits (gainFromDb (gain), 1.0f);

                // The same cells at an Amount of 100 %: everything together stays inside -18 to +12 dB.
                most = std::max (most, BandDynamics::gainFor (dynamics.getLevelDb(), dynamics.getContrastDb(), program, 1.0f, tree));
            }

            CHECK (allZero);
            CHECK (sameBits (most, 12.0f));
        }
    }

    // The other end, and Amounts outside 0 to 1, which count as 0 and 1.
    program.curve.fill (-12.0f);
    program.exponent = 0.5f;
    program.makeUp[0].fill (-12.0f);
    CHECK (sameBits (BandDynamics::gainFor (0.0f, 40.0f, program, 1.0f, false), -18.0f));
    CHECK (sameBits (BandDynamics::gainFor (0.0f, 40.0f, program, 7.0f, false), -18.0f));
    program.makeUp[0][0] = 0.0f;
    CHECK (sameBits (BandDynamics::gainFor (0.0f, 40.0f, program, -3.0f, false), BandDynamics::gainFor (0.0f, 40.0f, program, 0.0f, false)));
    CHECK_NEAR (BandDynamics::gainFor (0.0f, 40.0f, program, -3.0f, false), 0.0, 0.0);

    // Stage 2 alone goes no further than 6 dB for a whole step of its exponent, however large the contrast.
    BandProgram contrast;
    contrast.exponent = 2.0f;
    CHECK_LESS (BandDynamics::gainFor (0.0f, 200.0f, contrast, 1.0f, false), 6.0 + 1.0e-6);
    CHECK_GREATER (BandDynamics::gainFor (0.0f, 200.0f, contrast, 1.0f, false), 5.99);
    CHECK_NEAR (BandDynamics::gainFor (0.0f, 200.0f, contrast, 0.4f, false), 2.4, 1.0e-3);
    CHECK_NEAR (BandDynamics::gainFor (0.0f, -200.0f, contrast, 1.0f, false), -6.0, 1.0e-3);
    CHECK_NEAR (BandDynamics::gainFor (0.0f, 3.0f, contrast, 1.0f, false), 6.0 * std::tanh (0.5), 1.0e-4);
}

PROREF_TEST (gainComputerRecoversFromCellsThatAreNotNumbers)
{
    const auto& plan = planCase();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();

    for (int b = 0; b < numBands; ++b)
    {
        const auto band = static_cast<size_t> (b);
        auto program = plan.match.solution.bands[band].program;
        program.exponent = 1.7f;

        const auto& up = plan.match.mineFir.up[band];
        const auto& down = plan.match.mineFir.down[band];
        BandDynamics clean, dirty;
        clean.prepare (rate, b);
        dirty.prepare (rate, b);
        auto finite = true;
        double worstLater = 0.0;

        for (size_t k = 0; k < 18000; ++k)
        {
            // A quarter of a second of everything a cell should never be, one second in.
            auto u = up[k], d = down[k];

            if (k >= 1500 && k < 1875)
            {
                constexpr std::array<int, 5> kinds { 0, 1, 2, 3, 4 };
                const auto kind = kinds[k % kinds.size()];
                u = kind == 0 ? nan : (kind == 1 ? infinity : (kind == 2 ? -1.0f : (kind == 3 ? 3.0e38f : u)));
                d = kind == 4 ? nan : (kind == 3 ? 3.0e38f : d);
            }

            const auto gain = dirty.advance (u, d, program, 1.0f, false);
            const auto wanted = clean.advance (up[k], down[k], program, 1.0f, false);
            finite = finite && std::isfinite (gain) && gain >= -18.0f && gain <= 12.0f
                      && std::isfinite (dirty.getLevelDb()) && std::isfinite (dirty.getContrastDb());

            // A cell counts as no more than 40 dB over the band's own level, so the slow
            // follower of half a second has that far to come back down and no further: eight
            // seconds later it is as if nothing had happened.
            if (k >= 1875 + 12000)
                worstLater = std::max (worstLater, std::abs (static_cast<double> (gain) - static_cast<double> (wanted)));
        }

        CHECK (finite);
        CHECK_MSG (worstLater <= 0.01, "band " << b + 1 << " is still " << worstLater << " dB off 8 s after cells that were not numbers");
    }

    // That limit itself: ten cells 100 dB over the band's own level are heard exactly as ten
    // cells 44 dB over it are, and four seconds later the contrast is within 1 dB of none again.
    // (Heard as loud as they were, it would be within 1 dB ten seconds later.)
    for (int b = 0; b < numBands; ++b)
    {
        const auto anchorDb = -30.0f;
        const auto atDb = [] (double db) { return static_cast<float> (0.5 * std::pow (10.0, (-30.0 + db) / 10.0)); };

        BandDynamics farOver, justOver;
        farOver.prepare (rate, b);
        justOver.prepare (rate, b);
        auto same = true;
        float mostContrast = 0.0f, contrastLater = 0.0f;

        for (int k = 0; k < 9000; ++k)
        {
            const auto loud = k >= 1500 && k < 1510;
            const auto far = loud ? atDb (100.0) : atDb (0.0), just = loud ? atDb (44.0) : atDb (0.0);

            farOver.listen (far, far, anchorDb);
            justOver.listen (just, just, anchorDb);

            same = same && sameBits (farOver.getLevelDb(), justOver.getLevelDb()) && sameBits (farOver.getContrastDb(), justOver.getContrastDb());
            mostContrast = std::max (mostContrast, farOver.getContrastDb());

            if (k >= 1510 + 6000)
                contrastLater = std::max (contrastLater, std::abs (farOver.getContrastDb()));
        }

        CHECK (same);
        CHECK_GREATER (mostContrast, 10.0);
        CHECK_MSG (contrastLater <= 1.0f, "band " << b + 1 << ": 4 s after ten cells 100 dB over the anchor the contrast still reads " << contrastLater << " dB");
    }
}

PROREF_TEST (gainComputerNeverAllocates)
{
    // Everything the audio thread calls for a band: the meter for each sample, the gain computer
    // and the gain as a multiplier for each cell, and a reset now and then. (That the count
    // would see an allocation is shown where the band split is counted.)
    const auto noise = measure::programNoise (48000, 2);

    BandProgram program;
    program.anchorDb = { -30.0f, -31.0f };
    program.exponent = 1.5f;

    for (int i = 0; i < curvePoints; ++i)
        program.curve[static_cast<size_t> (i)] = static_cast<float> (-0.3 * levelAt (i));

    std::array<CellMeter, numBands> meters;
    std::array<BandDynamics, numBands> dynamics;

    for (size_t b = 0; b < meters.size(); ++b)
    {
        meters[b].prepare (DynamicsLayout::cellSamples (rate));
        dynamics[b].prepare (rate, static_cast<int> (b));
    }

    int counted = 0;
    float sum = 0.0f;

    {
        const test::AllocationCount allocations;

        for (size_t n = 0; n < noise.left.size(); ++n)
        {
            const auto power = noise.left[n] * noise.left[n] + noise.right[n] * noise.right[n];

            for (size_t b = 0; b < meters.size(); ++b)
            {
                if (meters[b].add (power))
                    sum += gainFromDb (dynamics[b].advance (meters[b].up, meters[b].down, program, 0.7f, b % 2 == 1));

                if (n == 20000)
                {
                    meters[b].reset();
                    dynamics[b].reset();
                }
            }
        }

        counted = allocations.count();
    }

    CHECK (counted == 0);
    CHECK (std::isfinite (sum) && sum > 0.0f);
}

PROREF_TEST (gainComputerIsSafeWithAProgramThatIsNotOne)
{
    // No solver gives a program like these, and a saved one is checked before it is played. All
    // the same: whatever a program holds, and whatever Amount, level or contrast comes with it,
    // the gain is a number from -18 to +12 dB, and nothing is read outside a table (the
    // sanitisers of the test builds would say so).
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();
    const std::array<float, 9> wild { nan, infinity, -infinity, 3.0e38f, -3.0e38f, 1.0e6f, -1.0e6f, 0.0f, 1.0f };

    BandProgram good;
    good.anchorDb = { -30.0f, -30.0f };
    good.exponent = 1.6f;

    for (int i = 0; i < curvePoints; ++i)
        good.curve[static_cast<size_t> (i)] = static_cast<float> (-0.4 * levelAt (i));

    const auto isAGain = [] (float gain) { return gain >= -18.0f && gain <= 12.0f; };
    auto allGains = true;

    for (const auto level : wild)
        for (const auto contrast : wild)
            for (const auto amount : wild)
                for (const auto tree : { false, true })
                    allGains = allGains && isAGain (BandDynamics::gainFor (level, contrast, good, amount, tree));

    CHECK (allGains);

    // An Amount that is not a number is no Amount: exactly 0 dB.
    CHECK (sameBits (BandDynamics::gainFor (3.0f, 2.0f, good, nan, false), 0.0f));

    for (int b = 0; b < numBands; ++b)
    {
        for (const auto value : wild)
        {
            // One program for each part that the wild value is put in.
            std::array<BandProgram, 4> bad { good, good, good, good };
            bad[0].anchorDb = { value, value };
            bad[1].curve.fill (value);
            bad[2].exponent = value;
            bad[3].makeUp[0].fill (value);
            bad[3].makeUp[1].fill (value);

            for (const auto& program : bad)
            {
                BandDynamics dynamics, clean;
                dynamics.prepare (rate, b);
                clean.prepare (rate, b);
                auto gains = true;
                double worstLater = 0.0;

                // Two seconds with the program that is not one, then the good one: eight seconds
                // on, it plays as if the other had never been there.
                for (int k = 0; k < 3000 + 13500; ++k)
                {
                    const auto power = 0.0005f * (k % 400 < 100 ? 8.0f : 1.0f);
                    const auto gain = dynamics.advance (power, power, k < 3000 ? program : good, 1.0f, k % 2 == 0);
                    const auto wanted = clean.advance (power, power, good, 1.0f, k % 2 == 0);
                    gains = gains && isAGain (gain) && std::isfinite (dynamics.getLevelDb()) && std::isfinite (dynamics.getContrastDb());

                    if (k >= 3000 + 12000)
                        worstLater = std::max (worstLater, std::abs (static_cast<double> (gain) - static_cast<double> (wanted)));
                }

                CHECK (gains);
                CHECK_MSG (worstLater <= 0.01, "band " << b + 1 << " is still " << worstLater << " dB off 8 s after a program that held " << value);
            }
        }
    }
}

//==============================================================================
PROREF_TEST (levelsAreMeasuredAgainstTheBandsOwnMean)
{
    // The same 30 s at two gains 12 dB apart: each band's levels are spread exactly alike, and
    // only the anchors tell the two apart.
    const auto quiet = dynamic::steppedNoise (30.0, 3);
    auto loud = quiet;
    signals::scale (loud, signals::dbToGain (12.0));

    const Match quietToItself (quiet, quiet), loudToQuiet (loud, quiet);
    CHECK (quietToItself.solution.valid && loudToQuiet.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& q = quietToItself.solution.bands[b];
        const auto& l = loudToQuiet.solution.bands[b];
        CHECK (! q.thin && ! l.thin);
        CHECK_MSG (l.distanceBefore <= 0.05f, "band " << b + 1 << ": the same audio 12 dB up is " << l.distanceBefore << " dB from itself (limit 0.05)");
        CHECK_NEAR (l.program.anchorDb[0] - q.program.anchorDb[0], 12.0, 0.05);
        CHECK_NEAR (l.program.anchorDb[1] - q.program.anchorDb[1], 12.0, 0.05);

        // The anchor is the band's own level: the mean power of its windows that count.
        CHECK_NEAR (q.program.anchorDb[0], 10.0 * std::log10 (cellPower (quietToItself.mineFir, static_cast<int> (b)) / static_cast<double> (quietToItself.mineFir.up[b].size())), 0.1);
    }

    // The measure the plug-in uses and the test's own (bands cut from the whole spectrum, windows
    // counted in samples) agree on how the levels are spread.
    const auto own = dynamic::bandLevels (quiet, rate);

    for (size_t b = 0; b < numBands; ++b)
    {
        double squares = 0.0;

        for (int h = 5; h <= 95; ++h)
        {
            const auto difference = dynamic::quantile (own[b], h / 100.0) - static_cast<double> (quietToItself.measured.bands[b].quantile[static_cast<size_t> (2 * h)]);
            squares += difference * difference;
        }

        CHECK_MSG (std::sqrt (squares / 91.0) <= 0.25, "band " << b + 1 << ": the two measures are " << std::sqrt (squares / 91.0) << " dB apart");
        CHECK_NEAR (quietToItself.measured.bands[b].seconds, own[b].seconds, 0.2);
    }
}

PROREF_TEST (theMatchIsTheSameAtEveryLevel)
{
    // Which windows count must not depend on how loud the mix comes into the plug-in, nor on
    // how loud the reference's file was bounced. The stepped noise of the test above cannot
    // tell: at neither of its gains does a band come near a gate. This mix can: its top band
    // lies near -38 dBFS and dies away by 60 dB four times a second, so its windows lie on
    // both sides of any gate there is. (With a gate fixed at -70 dBFS the top band's curve
    // came out 9 dB apart between this mix and the same 12 dB up, and 2.9 dB from a copy of
    // itself 6 dB down.)
    const auto mix = dynamic::bedWithHats (30.0, 21);
    const auto reference = dynamic::knownCompressor (mix, 3.0);
    const auto at = [] (signals::Stereo signal, double gainDb)
    {
        signals::scale (signal, signals::dbToGain (gainDb));
        return signal;
    };

    const Match base (mix, reference);
    CHECK (base.solution.valid);
    CHECK_NEAR (base.solution.bands[3].program.anchorDb[0], -38.0, 1.5);

    for (size_t b = 0; b < numBands; ++b)
    {
        // There is a match to compare: every band is solved, and none is left as it was.
        const auto& band = base.solution.bands[b];
        CHECK (! band.thin);
        CHECK_GREATER (band.distanceBefore, 1.0);
        CHECK (! isAtUnity (band.program));
    }

    struct Other
    {
        const char* name;
        double mixDb, fileDb;
    };

    for (const auto& other : { Other { "my mix 12 dB up", 12.0, 0.0 }, Other { "my mix 34 dB down", -34.0, 0.0 },
                               Other { "the reference's file 6 dB down", 0.0, -6.0 } })
    {
        const Match match (at (mix, other.mixDb), at (reference, other.fileDb));
        CHECK (match.solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& wanted = base.solution.bands[b];
            const auto& band = match.solution.bands[b];
            double curveOff = 0.0, makeUpOff = 0.0;

            for (size_t i = 0; i < band.program.curve.size(); ++i)
                curveOff = std::max (curveOff, std::abs (static_cast<double> (band.program.curve[i]) - static_cast<double> (wanted.program.curve[i])));

            for (size_t split = 0; split < band.program.makeUp.size(); ++split)
                for (size_t j = 0; j < band.program.makeUp[split].size(); ++j)
                    makeUpOff = std::max (makeUpOff, std::abs (static_cast<double> (band.program.makeUp[split][j]) - static_cast<double> (wanted.program.makeUp[split][j])));

            CHECK (! band.thin);
            CHECK_MSG (curveOff <= 0.05, other.name << ", band " << b + 1 << ": the curve is " << curveOff << " dB from the one at the first level (limit 0.05)");
            CHECK_MSG (makeUpOff <= 0.05, other.name << ", band " << b + 1 << ": the make-up is " << makeUpOff << " dB from the one at the first level (limit 0.05)");
            CHECK_NEAR (band.program.exponent, wanted.program.exponent, 0.01);
            CHECK_NEAR (band.program.anchorDb[0] - wanted.program.anchorDb[0], other.mixDb, 0.05);
            CHECK_NEAR (band.program.anchorDb[1] - wanted.program.anchorDb[1], other.mixDb, 0.05);
            CHECK_NEAR (band.distanceBefore, wanted.distanceBefore, 0.05);
            CHECK_NEAR (band.distanceAfter, wanted.distanceAfter, 0.05);
            CHECK_NEAR (band.seconds, wanted.seconds, 0.1);
        }
    }

    // And my mix against a copy of itself 6 dB down is my mix against itself: nothing to do.
    const Match toItself (mix, at (mix, -6.0));
    CHECK (toItself.solution.valid && ! toItself.solution.mineThin);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = toItself.solution.bands[b];
        CHECK (! band.thin);
        CHECK (isAtUnity (band.program));
        CHECK_MSG (band.distanceBefore <= 0.05f, "band " << b + 1 << ": the same audio 6 dB down is " << band.distanceBefore << " dB from itself (limit 0.05)");
    }
}

PROREF_TEST (musicWithGapsIsGivenTheSameMatchAtEveryLevel)
{
    // What the test above shows for music that never stops holds for music with nothing
    // between its notes too: a drum loop, a stem of hats alone, hits with digital silence
    // between them. Their windows lie anywhere from the hits down to nothing, so which of them
    // make the level of the whole signal, which the first gate stands 50 dB under, has to go
    // by the signal and not by full scale: those no more than 60 dB under its loud level, the
    // level that one window in a hundred is over.
    // (While it was the windows above -70 dBFS, a loop's dying tails fell under that one after
    // the other as the loop was turned down, the gate rose against the music, and the curves
    // of the same loop 24 dB lower came out 0.3 dB apart, and those of the hats 1.4 dB.)
    struct Material
    {
        const char* name;
        signals::Stereo signal;
        std::vector<double> gainsDb;
        double silent;              // of its windows, the share that is nothing at all, at the least
        int solved;                 // the bands that are given something to do, at the least
    };

    const auto loop = dynamic::drumLoop (60.0, 5);
    const std::vector<Material> materials { { "a drum loop", loop, { -12.0, -24.0 }, 0.0, 2 },
                                            { "hats alone", dynamic::hatLoop (60.0, 7), { 12.0, -12.0, -24.0 }, 0.0, 1 },
                                            { "hits with digital silence between", dynamic::withGaps (loop, 1.2, 0.6), { -12.0, -24.0 }, 0.2, 2 } };

    const auto dense = dynamic::steppedNoise (40.0, 31);
    const auto master = dynamic::knownCompressor (dense, 3.0);
    const auto at = [] (signals::Stereo signal, double gainDb)
    {
        signals::scale (signal, signals::dbToGain (gainDb));
        return signal;
    };

    struct Side
    {
        const char* name;
        bool isMine;
    };

    // Each as my mix against the master, and as the reference for the dense mix: at the gain
    // given. (What does not change with it is measured once.)
    const auto denseFir = seriesOf (dense, SeriesWriter::Split::fir);
    const auto denseTree = seriesOf (dense, SeriesWriter::Split::tree);
    const auto masterMeasured = measureReference (seriesOf (master, SeriesWriter::Split::fir));

    const auto solve = [&denseFir, &denseTree, &masterMeasured, &at] (const signals::Stereo& signal, bool isMine, double gainDb)
    {
        const auto turned = at (signal, gainDb);

        if (isMine)
            return solveDynamics (seriesOf (turned, SeriesWriter::Split::fir), seriesOf (turned, SeriesWriter::Split::tree), masterMeasured, nullptr);

        return solveDynamics (denseFir, denseTree, measureReference (seriesOf (turned, SeriesWriter::Split::fir)), nullptr);
    };

    for (const auto& material : materials)
    {
        // It is what it is said to be: a part of its windows lie more than 50 dB under the
        // loudest, where a gate can stand between them, and the gaps are digital silence.
        {
            const auto powers = windowsOfTheWhole (seriesOf (material.signal, SeriesWriter::Split::fir));
            const auto loudest = *std::max_element (powers.begin(), powers.end());
            const auto low = std::count_if (powers.begin(), powers.end(), [loudest] (double p) { return p < 1.0e-5 * loudest; });
            const auto nothing = std::count_if (powers.begin(), powers.end(), [] (double p) { return ! (p > 0.0); });
            const auto share = static_cast<double> (low) / static_cast<double> (powers.size());
            CHECK_MSG (share > 0.05 && share < 0.6, material.name << ": " << 100.0 * share << " % of the windows lie more than 50 dB under the loudest");
            CHECK_MSG (static_cast<double> (nothing) >= material.silent * static_cast<double> (powers.size()),
                       material.name << ": " << nothing << " of " << powers.size() << " windows are digital silence");
        }

        for (const auto& side : { Side { "my mix", true }, Side { "the reference's file", false } })
        {
            const auto base = solve (material.signal, side.isMine, 0.0);
            CHECK (base.valid);
            auto solved = 0;

            for (size_t b = 0; b < numBands; ++b)
                solved += base.bands[b].thin || isAtUnity (base.bands[b].program) ? 0 : 1;

            CHECK_MSG (solved >= material.solved, material.name << " as " << side.name << ": " << solved << " bands are given something to do");

            for (const auto gainDb : material.gainsDb)
            {
                const auto match = solve (material.signal, side.isMine, gainDb);
                CHECK (match.valid);
                double worstCurve = 0.0, worstMakeUp = 0.0;

                for (size_t b = 0; b < numBands; ++b)
                {
                    const auto& wanted = base.bands[b];
                    const auto& band = match.bands[b];
                    double curveOff = 0.0, makeUpOff = 0.0;

                    for (size_t i = 0; i < band.program.curve.size(); ++i)
                        curveOff = std::max (curveOff, std::abs (static_cast<double> (band.program.curve[i]) - static_cast<double> (wanted.program.curve[i])));

                    for (size_t split = 0; split < band.program.makeUp.size(); ++split)
                        for (size_t j = 0; j < band.program.makeUp[split].size(); ++j)
                            makeUpOff = std::max (makeUpOff, std::abs (static_cast<double> (band.program.makeUp[split][j]) - static_cast<double> (wanted.program.makeUp[split][j])));

                    CHECK_MSG (band.thin == wanted.thin, material.name << " as " << side.name << " at " << gainDb << " dB, band " << b + 1 << " is " << (band.thin ? "left alone" : "matched") << " where it was not");
                    CHECK_MSG (curveOff <= 0.05, material.name << " as " << side.name << " at " << gainDb << " dB, band " << b + 1 << ": the curve is " << curveOff << " dB from the one at the first level (limit 0.05)");
                    CHECK_MSG (makeUpOff <= 0.05, material.name << " as " << side.name << " at " << gainDb << " dB, band " << b + 1 << ": the make-up is " << makeUpOff << " dB from the one at the first level (limit 0.05)");
                    CHECK_NEAR (band.program.exponent, wanted.program.exponent, 0.01);
                    CHECK_NEAR (band.distanceBefore, wanted.distanceBefore, 0.05);
                    CHECK_NEAR (band.distanceAfter, wanted.distanceAfter, 0.05);
                    CHECK_NEAR (band.seconds, wanted.seconds, 0.1);

                    // A band of my mix that is matched has its own level, and that goes with the gain.
                    if (side.isMine && ! wanted.thin)
                    {
                        CHECK_NEAR (band.program.anchorDb[0] - wanted.program.anchorDb[0], gainDb, 0.05);
                        CHECK_NEAR (band.program.anchorDb[1] - wanted.program.anchorDb[1], gainDb, 0.05);
                    }

                    worstCurve = std::max (worstCurve, curveOff);
                    worstMakeUp = std::max (worstMakeUp, makeUpOff);
                }

                std::printf ("    %s as %s, %+.0f dB: the curves move by up to %.2f dB and the make-up by up to %.2f dB (limit 0.05)\n",
                             material.name, side.name, gainDb, worstCurve, worstMakeUp);
            }
        }
    }
}

PROREF_TEST (musicThatNeverComesOverMinus70IsNotMatched)
{
    // The one figure of the first gate that is still counted from full scale. A signal whose
    // loudest window of 50 ms, the four bands together, lies under -70 dBFS is nobody's music:
    // none of its windows count, on either side, and nothing is solved, as it always was. With
    // its loudest window over -70 dBFS it is music like any other, and is given the match it
    // gets at full level.
    const auto dense = dynamic::steppedNoise (40.0, 31);
    const auto master = dynamic::knownCompressor (dense, 3.0);
    const auto loudestDbOf = [] (const signals::Stereo& signal)
    {
        const auto powers = windowsOfTheWhole (seriesOf (signal, SeriesWriter::Split::fir));
        return 10.0 * std::log10 (*std::max_element (powers.begin(), powers.end()));
    };
    const auto at = [] (signals::Stereo signal, double gainDb)
    {
        signals::scale (signal, signals::dbToGain (gainDb));
        return signal;
    };

    const auto loudestDb = loudestDbOf (dense);
    const Match full (dense, master);
    CHECK (full.solution.valid && ! full.solution.mineThin);

    // The loudest window 1 dB under -70 dBFS.
    {
        const auto under = at (dense, -71.0 - loudestDb);
        CHECK_NEAR (loudestDbOf (under), -71.0, 0.05);

        const Match asMine (under, master);
        CHECK (! asMine.solution.valid);
        CHECK (asMine.solution.mineThin);

        const Match asReference (dense, under);
        CHECK (! asReference.solution.valid);
        CHECK (! asReference.solution.mineThin);

        for (size_t b = 0; b < numBands; ++b)
        {
            CHECK (asMine.solution.bands[b].thin && isAtUnity (asMine.solution.bands[b].program));
            CHECK_NEAR (asMine.solution.bands[b].seconds, 0.0, 0.05);
            CHECK (asReference.measured.bands[b].thin);
            CHECK_NEAR (asReference.measured.bands[b].seconds, 0.0, 0.05);
            CHECK (asReference.solution.bands[b].thin && isAtUnity (asReference.solution.bands[b].program));
        }
    }

    // The loudest window 1 dB over it.
    {
        const auto over = at (dense, -69.0 - loudestDb);
        CHECK_NEAR (loudestDbOf (over), -69.0, 0.05);

        const Match asMine (over, master);
        CHECK (asMine.solution.valid && ! asMine.solution.mineThin);

        const Match asReference (dense, over);
        CHECK (asReference.solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& wanted = full.solution.bands[b];
            const auto& band = asMine.solution.bands[b];
            double curveOff = 0.0, makeUpOff = 0.0;

            for (size_t i = 0; i < band.program.curve.size(); ++i)
                curveOff = std::max (curveOff, std::abs (static_cast<double> (band.program.curve[i]) - static_cast<double> (wanted.program.curve[i])));

            for (size_t split = 0; split < band.program.makeUp.size(); ++split)
                for (size_t j = 0; j < band.program.makeUp[split].size(); ++j)
                    makeUpOff = std::max (makeUpOff, std::abs (static_cast<double> (band.program.makeUp[split][j]) - static_cast<double> (wanted.program.makeUp[split][j])));

            CHECK (! wanted.thin && ! isAtUnity (wanted.program));
            CHECK (! band.thin);
            CHECK_MSG (curveOff <= 0.05, "band " << b + 1 << ", the loudest window at -69 dBFS: the curve is " << curveOff << " dB from the one at full level (limit 0.05)");
            CHECK_MSG (makeUpOff <= 0.05, "band " << b + 1 << ", the loudest window at -69 dBFS: the make-up is " << makeUpOff << " dB from the one at full level (limit 0.05)");
            CHECK_NEAR (band.program.exponent, wanted.program.exponent, 0.01);
            CHECK_NEAR (band.seconds, wanted.seconds, 0.1);

            // And as the reference it is the mix itself, far lower: nothing to do.
            CHECK (! asReference.solution.bands[b].thin);
            CHECK (isAtUnity (asReference.solution.bands[b].program));
            CHECK_MSG (asReference.solution.bands[b].distanceBefore <= 0.05f,
                       "band " << b + 1 << ": the same audio with its loudest window at -69 dBFS is " << asReference.solution.bands[b].distanceBefore << " dB from itself (limit 0.05)");
        }
    }
}

PROREF_TEST (whatMakesTheLevelOfTheWholeLiesWithin60DbOfItsLoudPart)
{
    // The first gate's one figure that the tests above do not hold: they show that the match
    // does not go with the level, and any floor counted from the signal's own loud part does
    // that. Here the figure itself is held, on cells made up for it (see
    // cellsToFindTheFirstGate). The floor is 60 dB under the loud part, so the 24 s that lie
    // 50 dB under it are part of the signal's level, and so are the top band's two passages;
    // the 120 s that lie 70 dB under it are not. That is 60 s, with the loud part for 12 of
    // them: the level is 7.0 dB under the loud part and the gate 57.0 dB under it. The top
    // band's first passage (53.5 dB under) counts, its second (59.4 dB under) does not: 12 s.
    //
    // With the floor at 40 dB the loud part alone would be the level and the gate 50 dB under
    // it: neither passage, 0 s. At 80 dB all 180 s would be, the level 11.8 dB under the loud
    // part and the gate 61.8 dB under it: both passages, 24 s.
    const auto measured = measureReference (cellsToFindTheFirstGate (0.0));
    const auto& top = measured.bands[numBands - 1];

    CHECK (measured.valid);
    CHECK_MSG (! top.thin, "the top band's passage 53.5 dB under the loud part is not counted");
    CHECK_NEAR (top.seconds, 12.0, 0.1);
    std::printf ("    the top band counts %.1f s: its passage 53.5 dB under the loud part, and not the one 59.4 dB under\n", static_cast<double> (top.seconds));
}

PROREF_TEST (oneClickDoesNotSayWhichQuietPassagesCount)
{
    // The same cells with one click: a single window of 50 ms, 20 dB over the loud part. The
    // floor does not hang on the one loudest window but on the level that one window in a
    // hundred is over, and that is still the loud part (486 of the 7300 windows): the same
    // 60 s make the signal's level, and the top band counts the same 12 s.
    //
    // (While the floor hung on the loudest window, the click moved it up by 20 dB: the 24 s
    // that lie 50 dB under the loud part, and both of the top band's passages, were no part
    // of the level any more, the gate stood 48.5 dB under the loud part where it had stood
    // 57.0 dB under, and the top band had nothing left: one click, and a band was no longer
    // matched.)
    //
    // The click is still sound to the solver, and its power is in the level of the whole like
    // anybody's: 50 ms at 20 dB over are as much as 5 s of the loud part, and the gate goes up
    // by 1.5 dB, to 55.5 dB under the loud part. That is no part of what is held here; it is
    // why the click is not higher than it is.
    const auto clean = measureReference (cellsToFindTheFirstGate (0.0));
    const auto clicked = measureReference (cellsToFindTheFirstGate (20.0));
    const auto& top = clicked.bands[numBands - 1];

    // It is what it is said to be: one window is the click and nothing but the click, the two
    // beside it hold half of it each, and five windows in all hold any of it.
    {
        auto powers = windowsOfTheWhole (cellsToFindTheFirstGate (20.0));
        std::sort (powers.begin(), powers.end());
        const auto last = powers.size() - 1;
        const auto overTheLoudPart = [&powers] (size_t index) { return 10.0 * std::log10 (powers[index] / 1.0e-1); };
        CHECK_NEAR (overTheLoudPart (last), 20.0, 0.01);
        CHECK_MSG (overTheLoudPart (last - 1) < 17.5, "more than one window is the click: the next stands " << overTheLoudPart (last - 1) << " dB over the loud part");
        CHECK_NEAR (overTheLoudPart (last - 5), 0.0, 0.01);
    }

    CHECK (clicked.valid);
    CHECK_MSG (! top.thin, "with one click in the loud part the top band's passage 53.5 dB under it is not counted");
    CHECK_NEAR (top.seconds, 12.0, 0.1);
    CHECK_NEAR (top.seconds, clean.bands[numBands - 1].seconds, 0.05);
    std::printf ("    with one click 20 dB over the loud part the top band counts %.1f s (%.1f s without it)\n",
                 static_cast<double> (top.seconds), static_cast<double> (clean.bands[numBands - 1].seconds));
}

PROREF_TEST (silenceIsLeftOutOfTheLevels)
{
    // 40 s of which half is silence, with hiss at -90 dBFS all the way through.
    const auto sound = dynamic::steppedNoise (20.0, 4);
    const auto half = sound.size() / 2;
    const auto gap = silence (static_cast<int> (10.0 * rate));

    signals::Stereo broken;
    broken.append (part (sound, 0, half));
    broken.append (gap);
    broken.append (part (sound, half, sound.size()));
    broken.append (gap);

    const auto hissPeak = signals::dbToGain (-90.0) * std::sqrt (3.0);      // uniform noise: its RMS is its peak over the root of 3
    const auto hiss = signals::noise (broken.size(), 77, hissPeak);
    auto unbroken = sound;

    for (size_t n = 0; n < broken.left.size(); ++n)
    {
        broken.left[n] += hiss.left[n];
        broken.right[n] += hiss.right[n];
    }

    for (size_t n = 0; n < unbroken.left.size(); ++n)
    {
        unbroken.left[n] += hiss.left[n];
        unbroken.right[n] += hiss.right[n];
    }

    const auto measured = measureReference (seriesOf (broken, SeriesWriter::Split::fir));
    const Match match (broken, unbroken);
    CHECK (measured.valid && match.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        CHECK_MSG (std::abs (measured.bands[b].seconds - 20.0f) <= 0.2f, "band " << b + 1 << " counts " << measured.bands[b].seconds << " s of 20 s of sound in 40 s");
        CHECK (! measured.bands[b].thin);
        CHECK_MSG (match.solution.bands[b].distanceBefore <= 0.25f,
                   "band " << b + 1 << " with the silences is " << match.solution.bands[b].distanceBefore << " dB from the same without (limit 0.25)");

        // Nothing under the gate is among the levels: 40 dB under the mean is as low as they go.
        CHECK_GREATER (measured.bands[b].quantile[0], -40.01);

        // Nor are the silences in the contrast: it is as it is without them, within the tenth
        // that the solver takes for the same, and so there is nothing at all to solve.
        const auto withSilences = static_cast<double> (measured.bands[b].contrast), without = static_cast<double> (match.measured.bands[b].contrast);
        CHECK_MSG (std::abs (withSilences / without - 1.0) <= 0.10, "band " << b + 1 << ": contrast " << withSilences << " with the silences, " << without << " without");
        CHECK (isAtUnity (match.solution.bands[b].program));
    }

    // A part that is far under the rest. 20 s of sound and then 10 s of the same 56 dB lower.
    // The sound is turned up first (36 dB: its bands then stand near +10 dBFS), so that all of
    // the low part is still over -70 dBFS: no figure counted from full scale leaves it out. It
    // is more than 50 dB under the four bands together, though, or more than 40 dB under the
    // band's own mean: those 10 s do not count, by the one gate or the other. And the band's
    // own level is the mean of what does count, or every level would stand too high by the
    // weight of what was left out (10 s in 30: 1.8 dB).
    auto loud = dynamic::steppedNoise (20.0, 4);
    signals::scale (loud, signals::dbToGain (36.0));
    auto low = part (loud, 0, loud.size() / 2);
    signals::scale (low, signals::dbToGain (-56.0));
    auto withLow = loud;
    withLow.append (low);

    const auto loudCells = seriesOf (loud, SeriesWriter::Split::fir);
    const auto lowBands = dynamic::maskBands (low, rate);
    const auto lowLeftOut = measureReference (seriesOf (withLow, SeriesWriter::Split::fir));
    const Match toTheLoudAlone (withLow, loud);
    CHECK (toTheLoudAlone.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        // No window of the low part is silence: its quietest is over -70 dBFS.
        const auto lowLevels = dynamic::levelsOf (lowBands[b], rate);
        CHECK_GREATER (10.0 * std::log10 (lowLevels.mean) + lowLevels.sorted.front(), -68.0);
        CHECK_NEAR (lowLevels.seconds, 10.0, 0.1);

        CHECK_MSG (std::abs (lowLeftOut.bands[b].seconds - 20.0f) <= 0.2f,
                   "band " << b + 1 << " counts " << lowLeftOut.bands[b].seconds << " s of 20 s of sound and 10 s that are 56 dB lower");
        CHECK_MSG (toTheLoudAlone.solution.bands[b].distanceBefore <= 0.25f,
                   "band " << b + 1 << " with the low part after it is " << toTheLoudAlone.solution.bands[b].distanceBefore << " dB from the same without (limit 0.25)");
        CHECK_NEAR (toTheLoudAlone.solution.bands[b].program.anchorDb[0],
                    10.0 * std::log10 (cellPower (loudCells, static_cast<int> (b)) / static_cast<double> (loudCells.up[b].size())), 0.1);
    }

    // The second gate on its own. The first lies 50 dB under the four bands together, so the
    // second (40 dB under the band's own mean) is the one at work only in a band that carries
    // most of the signal. Each band has its turn at that: steady noise that lies in that band
    // alone, 20 s of it and then 10 s of the same 47 dB lower. The low part is over the first
    // gate and under the second, and those 10 s do not count. The band's own level is the mean
    // of what does count, worked out once more after the gate: without that it would stand
    // 1.8 dB too low. (With the second gate taken out of the solver, every other test passed.)
    const auto steadyBands = dynamic::maskBands (signals::noise (static_cast<int> (20.0 * rate), 5), rate);

    for (size_t b = 0; b < numBands; ++b)
    {
        auto steady = steadyBands[b];
        signals::scale (steady, std::sqrt (0.125 / meanSquare (steady)));       // both channels at -12 dBFS
        auto lower = part (steady, 0, steady.size() / 2);
        signals::scale (lower, signals::dbToGain (-47.0));
        auto withLower = steady;
        withLower.append (lower);

        const auto steadyCells = seriesOf (steady, SeriesWriter::Split::fir);
        const Match toTheSteadyAlone (withLower, steady);
        const auto& cells = toTheSteadyAlone.mineFir;
        const auto leftOut = measureReference (cells);

        // Where the low part lies, from the cells themselves: its own power in this band (from
        // half a second into it), the four bands together over all 30 s, and this band over all
        // 30 s. It is over the first gate by 2 dB at least and under the second by 4 dB at least.
        const auto count = cells.up[b].size();
        const auto lowFrom = static_cast<size_t> (20.5 * cells.cellRate);
        double lowPower = 0.0, wholePower = 0.0;

        for (size_t k = lowFrom; k < count; ++k)
            lowPower += static_cast<double> (cells.up[b][k]) + static_cast<double> (cells.down[b][k]);

        for (int other = 0; other < numBands; ++other)
            wholePower += cellPower (cells, other);

        const auto lowDb = 10.0 * std::log10 (lowPower / static_cast<double> (count - lowFrom));
        const auto wholeDb = 10.0 * std::log10 (wholePower / static_cast<double> (count));
        const auto bandDb = 10.0 * std::log10 (cellPower (cells, static_cast<int> (b)) / static_cast<double> (count));
        CHECK_MSG (lowDb >= wholeDb - 50.0 + 2.0, "band " << b + 1 << ": the low part is " << wholeDb - lowDb << " dB under the four bands together (48 at the most: over the first gate)");
        CHECK_MSG (lowDb <= bandDb - 40.0 - 4.0, "band " << b + 1 << ": the low part is " << bandDb - lowDb << " dB under the band's mean (44 at the least: under the second gate)");

        CHECK_MSG (! leftOut.bands[b].thin && std::abs (leftOut.bands[b].seconds - 20.0f) <= 0.2f,
                   "band " << b + 1 << " counts " << leftOut.bands[b].seconds << " s of 20 s of noise and 10 s that are 47 dB lower");
        CHECK_MSG (! toTheSteadyAlone.solution.bands[b].thin && toTheSteadyAlone.solution.bands[b].distanceBefore <= 0.25f,
                   "band " << b + 1 << " with the lower part after it is " << toTheSteadyAlone.solution.bands[b].distanceBefore << " dB from the same without (limit 0.25)");
        CHECK_NEAR (toTheSteadyAlone.solution.bands[b].program.anchorDb[0],
                    10.0 * std::log10 (cellPower (steadyCells, static_cast<int> (b)) / static_cast<double> (steadyCells.up[b].size())), 0.1);

        std::printf ("    band %d alone, its last 10 s 47 dB lower: the low part is %.1f dB under the four bands together and %.1f dB under the band's mean; %.2f s count; the band's level is %.2f dBFS (%.2f without the low part)\n",
                     static_cast<int> (b) + 1, wholeDb - lowDb, bandDb - lowDb, static_cast<double> (leftOut.bands[b].seconds),
                     static_cast<double> (toTheSteadyAlone.solution.bands[b].program.anchorDb[0]),
                     10.0 * std::log10 (cellPower (steadyCells, static_cast<int> (b)) / static_cast<double> (steadyCells.up[b].size())));
    }

    // Nothing but the hiss: nothing counts, in any band.
    const auto onlyHiss = measureReference (seriesOf (hiss, SeriesWriter::Split::fir));
    CHECK (onlyHiss.valid);

    for (const auto& band : onlyHiss.bands)
        CHECK (band.thin && ! (band.seconds > 0.0f));
}

PROREF_TEST (shapedCurvesKeepToTheirLimits)
{
    // Curves that break every rule, through the function that every curve the solver tries
    // passes through: before any rounding the slope is within 0.25 to 1.5, the gain within
    // -12 to +9 dB, and nothing is over half a decibel for each decibel above the lowest level.
    std::uint32_t state = 12345u;
    const auto next = [&state]
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<double> (state >> 8) / 8388608.0 - 1.0;
    };

    for (int trial = 0; trial < 400; ++trial)
    {
        LevelCurve raw {};
        const auto kind = trial % 5;
        const auto size = 2.0 + 30.0 * std::abs (next());
        const auto offset = 20.0 * next();

        for (int i = 0; i < curvePoints; ++i)
        {
            const auto x = levelAt (i);
            auto& value = raw[static_cast<size_t> (i)];

            value = kind == 0 ? size * next()                               // nothing but noise
                  : kind == 1 ? -0.9 * x + offset                           // a 10:1 compressor everywhere
                  : kind == 2 ? 2.0 * x + offset                            // a 1:3 expander everywhere
                  : kind == 3 ? (x > offset ? size : -size)                 // a wall
                              : size * std::sin (0.4 * x + offset);         // waves
        }

        LevelRange range;
        range.centreDb = 8.0 * next();
        range.lowDb = range.centreDb - 1.0 - 35.0 * std::abs (next());
        range.highDb = range.centreDb + 1.0 + 12.0 * std::abs (next());

        for (const auto smoothSlope : { true, false })
        {
            const auto shaped = shapedCurve (raw, range, smoothSlope);
            const auto slopes = slopeRange (shaped);
            auto inside = true, underTheLine = true;

            for (int i = 0; i < curvePoints; ++i)
            {
                const auto value = shaped[static_cast<size_t> (i)];
                inside = inside && value >= -12.0 && value <= 9.0;
                underTheLine = underTheLine && value <= 0.5 * (levelAt (i) + 40.0) + 1.0e-12;
            }

            CHECK_MSG (slopes.first >= 0.25 - 0.001 && slopes.second <= 1.5 + 0.001,
                       "curve " << trial << " comes out with slopes from " << slopes.first << " to " << slopes.second);
            CHECK (inside);
            CHECK (underTheLine);
            CHECK (shaped[0] <= 0.0);
        }
    }

    // A curve that is level stays exactly so, and a gentle one inside its range is not touched
    // where my levels are.
    LevelRange range;
    range.lowDb = -16.0;
    range.centreDb = 0.0;
    range.highDb = 8.0;
    const auto level = shapedCurve (LevelCurve {}, range, true);
    CHECK (std::all_of (level.begin(), level.end(), [] (double v) { return ! (v < 0.0 || v > 0.0); }));

    LevelCurve gentle {};

    for (int i = 0; i < curvePoints; ++i)
        gentle[static_cast<size_t> (i)] = -0.5 * levelAt (i);                // 2:1 everywhere

    const auto kept = shapedCurve (gentle, range, false);

    for (int i = 48; i <= 96; ++i)                                           // -16 to +8 dB
        CHECK_NEAR (kept[static_cast<size_t> (i)], gentle[static_cast<size_t> (i)], 1.0e-9);

    // Above my loudest levels it carries on level. Below my quietest the boost, 8 dB there, is
    // taken away again in a straight line over 16 dB: half a decibel for each decibel is the
    // steepest that may be.
    CHECK_NEAR (kept[120], -4.0, 1.0e-9);
    CHECK_NEAR (kept[32], 4.0, 1.0e-9);                                      // -24 dB
    CHECK_NEAR (kept[20], 1.0, 1.0e-9);                                      // -30 dB
    CHECK_NEAR (kept[16], 0.0, 1.0e-9);                                      // -32 dB
    CHECK_NEAR (kept[0], 0.0, 1.0e-9);

    // A smaller boost, 4 dB, is not taken away faster than that: it has 12 dB to go in.
    LevelCurve gentler {};

    for (int i = 0; i < curvePoints; ++i)
        gentler[static_cast<size_t> (i)] = -0.25 * levelAt (i);              // 4:3 everywhere

    const auto faded = shapedCurve (gentler, range, false);
    CHECK_NEAR (faded[48], 4.0, 1.0e-9);                                     // -16 dB, my quietest
    CHECK_NEAR (faded[36], 2.0, 1.0e-9);                                     // -22 dB: half of it left half way
    CHECK_NEAR (faded[26], 1.0 / 3.0, 1.0e-9);                               // -27 dB
    CHECK_NEAR (faded[24], 0.0, 1.0e-9);                                     // -28 dB
    CHECK_NEAR (faded[0], 0.0, 1.0e-9);

    // A curve that asks for more than the deepest cut even at my middle level starts from that
    // cut there: above the middle it still has its slope, and is not level at the limit all the way.
    LevelCurve deep {};

    for (int i = 0; i < curvePoints; ++i)
        deep[static_cast<size_t> (i)] = -19.0 + 0.5 * levelAt (i);          // 1:1.5 everywhere, 19 dB down

    const auto started = shapedCurve (deep, range, false);
    CHECK_NEAR (started[80], -12.0, 1.0e-9);                                 // 0 dB, the centre
    CHECK_NEAR (started[96], -8.0, 1.0e-9);                                  // +8 dB: half a decibel up for each decibel
    CHECK_NEAR (started[48], -12.0, 1.0e-9);                                 // below the middle there is no deeper to go

    // A cut at my quietest levels is not taken away: it carries on level, down to the floor.
    LevelCurve expanding {};

    for (int i = 0; i < curvePoints; ++i)
        expanding[static_cast<size_t> (i)] = 0.25 * levelAt (i);            // 1:1.25 everywhere

    const auto cut = shapedCurve (expanding, range, false);
    CHECK_NEAR (cut[48], -4.0, 1.0e-9);
    CHECK_NEAR (cut[8], -4.0, 1.0e-9);
    CHECK_NEAR (cut[0], -4.0, 1.0e-9);
    CHECK_NEAR (cut[120], 2.0, 1.0e-9);
}

PROREF_TEST (curveKeepsToTheSlopeLimits)
{
    // References that ask for more than a curve may give: my mix through a 10:1 compressor, and
    // through an expander of 1:3. The curve goes to its limits and stops there.
    const auto& plan = planCase();

    struct Asked { double ratio; bool compressor; };

    const auto mineLevels = dynamic::bandLevels (plan.bands, rate);

    for (const auto asked : { Asked { 10.0, true }, Asked { 1.0 / 3.0, false } })
    {
        const Match match (plan.mine, dynamic::knownCompressor (plan.bands, asked.ratio));
        CHECK (match.solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = match.solution.bands[b];
            const auto& curve = band.program.curve;
            const auto slopes = slopeRange (curve);
            CHECK (! band.thin);

            // The curve here is as it is saved, in hundredths of a decibel: the limits hold to
            // 0.001 before that rounding (shapedCurvesKeepToTheirLimits), and the rounding can
            // add 0.02 to a slope between two points.
            CHECK_MSG (slopes.first >= 0.25 - roundingOfSlope && slopes.second <= 1.5 + roundingOfSlope,
                       "band " << b + 1 << " at a ratio of " << asked.ratio << ": slopes from " << slopes.first << " to " << slopes.second);

            // Across 5 dB the rounding is worth a tenth of that, and the plan's own 0.001 can
            // all but be seen on the saved curve itself.
            const auto overFiveDb = slopeRange (curve, 10);
            CHECK_MSG (overFiveDb.first >= 0.25 - 0.001 - roundingOfSlopeOverFiveDb && overFiveDb.second <= 1.5 + 0.001 + roundingOfSlopeOverFiveDb,
                       "band " << b + 1 << " at a ratio of " << asked.ratio << ": slopes across 5 dB from " << overFiveDb.first << " to " << overFiveDb.second);
            CHECK (*std::min_element (curve.begin(), curve.end()) >= -12.0f && *std::max_element (curve.begin(), curve.end()) <= 9.0f);

            // And it did go as far as it may: the limit is what stopped it. From 4 dB under the
            // band's own level up to its loud end, the curve is the limit's own straight line.
            const auto fitted = dynamic::fittedSlope (curve, dynamic::quantile (mineLevels[b], 0.95));

            if (asked.compressor)
                CHECK_MSG (fitted >= 0.25 - 0.003 && fitted <= 0.26, "band " << b + 1 << " against 10:1: the curve's slope is " << fitted << " (the limit is 0.25)");
            else
                CHECK_MSG (fitted >= 1.49 && fitted <= 1.5 + 0.003, "band " << b + 1 << " against 1:3: the curve's slope is " << fitted << " (the limit is 1.5)");

            CHECK_MSG (band.distanceAfter < band.distanceBefore, "band " << b + 1 << ": " << band.distanceBefore << " dB before, " << band.distanceAfter << " after");

            std::printf ("    ratio %.2f band %d: slope %.3f; slopes %.3f to %.3f between points, %.3f to %.3f across 5 dB; curve %.2f to %.2f dB; distance %.2f -> %.2f dB\n",
                         asked.ratio, static_cast<int> (b) + 1, fitted, slopes.first, slopes.second, overFiveDb.first, overFiveDb.second,
                         static_cast<double> (*std::min_element (curve.begin(), curve.end())), static_cast<double> (*std::max_element (curve.begin(), curve.end())),
                         static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter));
        }
    }
}

PROREF_TEST (curveIsOnlySolvedWhereBothSidesHaveLevels)
{
    // The curve is read off two spreads of levels, and at the ends of a spread there is little
    // to read. The plan solves it only between the levels that 20 windows of the shorter side
    // lie beyond (and never further out than 2 % of my windows), and carries it on level from
    // there. So with a long stretch of my mix and a reference that is only just long enough,
    // the curve stops moving sooner than it does with a long reference.
    //
    // Noise that falls 20 dB over its first tenth and 10 dB more over the rest: its loudest
    // levels are spread far apart, so that the two places are many points of the curve from
    // each other. The references fall a third as far, as through a 3:1 compressor.
    const auto falling = [] (double seconds, std::uint32_t seed, double fastDb, double slowDb)
    {
        auto noise = measure::programNoise (static_cast<int> (seconds * rate), seed);
        const auto length = static_cast<double> (noise.size());

        for (int n = 0; n < noise.size(); ++n)
        {
            const auto x = static_cast<double> (n) / length;
            const auto gain = static_cast<float> (signals::dbToGain (x < 0.1 ? -fastDb * x / 0.1 : -fastDb - slowDb * (x - 0.1) / 0.9));
            noise.left[static_cast<size_t> (n)] *= gain;
            noise.right[static_cast<size_t> (n)] *= gain;
        }

        return noise;
    };

    const auto mine = falling (60.0, 5, 20.0, 10.0);
    const auto mineFir = seriesOf (mine, SeriesWriter::Split::fir);
    const auto mineTree = seriesOf (mine, SeriesWriter::Split::tree);
    const auto mineMeasured = measureReference (mineFir);            // my own levels, measured the way the solver measures them
    const auto cellRate = mineFir.cellRate;
    const auto hop = static_cast<double> (static_cast<int> (std::lround (0.05 * cellRate)) / 2);     // windows of 50 ms, half a window apart

    // The level that a part u of my windows stays under, from the 201 that a measurement keeps.
    const auto levelUnder = [&mineMeasured] (size_t band, double u)
    {
        const auto& kept = mineMeasured.bands[band].quantile;
        const auto place = u * static_cast<double> (kept.size() - 1);
        const auto under = std::min (static_cast<size_t> (place), kept.size() - 2);
        return static_cast<double> (kept[under]) + (place - static_cast<double> (under)) * (static_cast<double> (kept[under + 1]) - static_cast<double> (kept[under]));
    };

    const auto pointAt = [] (double levelDb) { return static_cast<int> (std::lround ((levelDb + 40.0) / 0.5)); };
    std::array<int, numBands> levelFromWithTheShortOne {};

    for (const auto referenceSeconds : { 10.4, 60.0 })
    {
        const auto reference = measureReference (seriesOf (falling (referenceSeconds, 6, 20.0 / 3.0, 10.0 / 3.0), SeriesWriter::Split::fir));
        const auto solution = solveDynamics (mineFir, mineTree, reference, nullptr);
        const auto shortOne = referenceSeconds < 30.0;
        CHECK (solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = solution.bands[b];
            const auto& curve = band.program.curve;
            CHECK (! band.thin);

            // Where the curve is to stop: 20 of the shorter side's windows from my loud end.
            const auto shorter = std::min (static_cast<double> (mineMeasured.bands[b].seconds), static_cast<double> (reference.bands[b].seconds));
            const auto windows = std::round (shorter * cellRate / hop);
            const auto beyond = std::max (0.02, 20.0 / windows);
            const auto stopsAt = pointAt (levelUnder (b, 1.0 - beyond));

            // Where it does: the first point from which it is level all the way up.
            auto levelFrom = curvePoints - 1;

            while (levelFrom > 0 && sameBits (curve[static_cast<size_t> (levelFrom - 1)], curve.back()))
                --levelFrom;

            // (A point either way: my levels are read here off the 201 that are kept.)
            CHECK_MSG (std::abs (levelFrom - stopsAt) <= 1,
                       "band " << b + 1 << ", a reference of " << referenceSeconds << " s: the curve is level from " << levelAt (levelFrom) << " dB, and "
                               << 100.0 * beyond << " % of my windows are louder than " << levelAt (stopsAt) << " dB");
            CHECK_MSG (shortOne ? beyond > 0.045 && beyond < 0.05 : beyond > 0.02 - 1.0e-12 && beyond < 0.02 + 1.0e-12,
                       "band " << b + 1 << ", a reference of " << referenceSeconds << " s: 20 of " << windows << " windows are " << 100.0 * beyond << " %");

            // The curve was still moving where it stopped: it is the stop that made it level.
            CHECK (levelFrom > 0 && std::abs (curve[static_cast<size_t> (levelFrom)] - curve[static_cast<size_t> (levelFrom - 1)]) >= 0.1f);

            if (shortOne)
                levelFromWithTheShortOne[b] = levelFrom;
            else
                CHECK_MSG (levelFrom >= levelFromWithTheShortOne[b] + 6,
                           "band " << b + 1 << ": level from " << levelAt (levelFromWithTheShortOne[b]) << " dB with a reference of 10.4 s and from "
                                   << levelAt (levelFrom) << " dB with one of 60 s (the two should lie 3 dB apart or more)");

            std::printf ("    reference of %.1f s, band %d: the curve is level from %+.1f dB against the band's own level, where %.1f %% of my windows are louder (worked out here: %+.1f dB); distance %.2f -> %.2f dB\n",
                         referenceSeconds, static_cast<int> (b) + 1, levelAt (levelFrom), 100.0 * beyond, levelAt (stopsAt),
                         static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter));
        }
    }
}

PROREF_TEST (tailsAndTheNoiseFloorAreNotLifted)
{
    // My mix with a fade-out of 40 dB over its last ten seconds, and for a reference the same
    // through a 4:1 compressor: the quiet end would be lifted a long way if the curve were let.
    const auto& plan = planCase();
    auto mine = plan.mine;
    const auto fadeFrom = static_cast<int> (30.0 * rate);

    for (int n = fadeFrom; n < mine.size(); ++n)
    {
        const auto gain = signals::dbToGain (-40.0 * (n - fadeFrom) / static_cast<double> (mine.size() - fadeFrom));
        mine.left[static_cast<size_t> (n)] = static_cast<float> (mine.left[static_cast<size_t> (n)] * gain);
        mine.right[static_cast<size_t> (n)] = static_cast<float> (mine.right[static_cast<size_t> (n)] * gain);
    }

    const Match match (mine, dynamic::knownCompressor (mine, 4.0));
    CHECK (match.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = match.solution.bands[b];
        const auto& curve = band.program.curve;
        CHECK (! band.thin);
        CHECK (! (curve[0] < 0.0f || curve[0] > 0.0f));

        auto underTheLine = true;

        for (int i = 0; i < curvePoints; ++i)
            underTheLine = underTheLine && static_cast<double> (curve[static_cast<size_t> (i)]) <= 0.5 * (levelAt (i) + 40.0) + 1.0e-6;

        CHECK (underTheLine);

        // The quiet end is lifted where there is music (that is what a compressor does), which
        // is what the line holds back further down.
        CHECK_MSG (*std::max_element (curve.begin(), curve.begin() + 80) >= 3.0f,
                   "band " << b + 1 << " lifts its quiet end by " << *std::max_element (curve.begin(), curve.begin() + 80) << " dB at the most");
        CHECK_MSG (band.distanceAfter < 0.5f * band.distanceBefore, "band " << b + 1 << ": " << band.distanceBefore << " dB before, " << band.distanceAfter << " after");
    }
}

PROREF_TEST (solverGivesTheSameAnswerEveryTime)
{
    const auto& plan = planCase();
    const auto& match = plan.match;

    // Again on this thread, and on two others at once.
    const auto again = solveDynamics (match.mineFir, match.mineTree, match.measured, nullptr);
    DynamicsSolution first, second;

    std::thread one ([&] { first = solveDynamics (match.mineFir, match.mineTree, match.measured, nullptr); });
    std::thread two ([&] { second = solveDynamics (match.mineFir, match.mineTree, match.measured, [] { return false; }); });
    one.join();
    two.join();

    CHECK (match.solution.valid);
    CHECK (sameBits (again, match.solution));
    CHECK (sameBits (first, match.solution));
    CHECK (sameBits (second, match.solution));

    // The series themselves come out the same every time too.
    const auto series = seriesOf (plan.mine, SeriesWriter::Split::fir);

    for (size_t b = 0; b < numBands; ++b)
        CHECK (sameBits (series.up[b], match.mineFir.up[b]) && sameBits (series.down[b], match.mineFir.down[b]));

    // And it is not the answer of a solver that does nothing.
    for (const auto& band : match.solution.bands)
        CHECK (! band.thin && ! isAtUnity (band.program));
}

PROREF_TEST (solverStopsWhenItIsTold)
{
    const auto& match = planCase().match;

    // Told to stop at the first asking, and at every asking after that in turn: the answer is
    // never one that is half made.
    int asked = 0;
    const auto full = solveDynamics (match.mineFir, match.mineTree, match.measured, [&asked] { ++asked; return false; });
    CHECK (sameBits (full, match.solution));
    CHECK_GREATER (asked, 4 * 12);

    for (const auto stopAt : { 1, 2, 3, 7, asked / 3, asked / 2, asked - 1, asked })
    {
        int count = 0;
        const auto stopped = solveDynamics (match.mineFir, match.mineTree, match.measured, [&count, stopAt] { return ++count >= stopAt; });
        CHECK (! stopped.valid);
        CHECK (count == stopAt);

        for (const auto& band : stopped.bands)
            CHECK (band.thin && isAtUnity (band.program));
    }
}

PROREF_TEST (matchingASeriesToItselfIsUnity)
{
    const auto& plan = planCase();
    const auto& mine = plan.match;
    const auto itself = measureReference (mine.mineFir);
    const auto solution = solveDynamics (mine.mineFir, mine.mineTree, itself, nullptr);
    CHECK (solution.valid && ! solution.mineThin);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = solution.bands[b];
        CHECK (! band.thin);
        CHECK (isAtUnity (band.program));
        CHECK_LESS (band.distanceBefore, 0.011);
        CHECK (sameBits (band.distanceAfter, band.distanceBefore));

        // Unity plays as nothing at all: 0 dB for every cell, at any Amount, on both splits.
        for (const auto tree : { false, true })
        {
            const auto& series = tree ? mine.mineTree : mine.mineFir;
            BandDynamics dynamics;
            dynamics.prepare (rate, static_cast<int> (b));
            auto nothing = true;

            for (size_t k = 0; k < series.up[b].size(); ++k)
            {
                const auto gain = dynamics.advance (series.up[b][k], series.down[b][k], band.program, k % 2 == 0 ? 1.0f : 0.4f, tree);
                nothing = nothing && ! (gain < 0.0f || gain > 0.0f);
            }

            CHECK (nothing);
        }
    }
}

PROREF_TEST (steadyBandsAreLeftAlone)
{
    // A band that holds one steady note has one level: every 50 ms of it is as loud as every
    // other. There is nothing in it for a curve of gain against level to work on, whatever the
    // reference does, so the answer is no curve. (Read off the two spreads of levels without
    // care, the answer is the reference's quietest level against my only one: the deepest cut a
    // curve can hold, all the way along, with the make-up at its limit undoing it.)
    const auto& reference = planCase().match.measured;

    struct Steady
    {
        const char* name;
        signals::Stereo signal;
    };

    std::vector<Steady> cases;

    // One sine in each band, twice: at other frequencies and another level.
    cases.push_back ({ "a sine in each band", sineInEachBand (14.0, -12.0, { 50.0, 350.0, 3000.0, 10000.0 }) });
    cases.push_back ({ "other sines, lower", sineInEachBand (14.0, -20.11, { 70.0, 440.0, 1900.0, 7300.0 }) });

    // And one held note with overtones in every band: a square wave at 100 Hz.
    auto square = silence (static_cast<int> (14.0 * rate));

    for (size_t n = 0; n < square.left.size(); ++n)
        square.left[n] = square.right[n] = (n / 240) % 2 == 1 ? 0.5f : -0.5f;

    cases.push_back ({ "a square wave", square });

    for (const auto& c : cases)
    {
        const auto fir = seriesOf (c.signal, SeriesWriter::Split::fir);
        const auto tree = seriesOf (c.signal, SeriesWriter::Split::tree);
        const auto solution = solveDynamics (fir, tree, reference, nullptr);
        CHECK (solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = solution.bands[b];
            const auto& program = band.program;
            const auto level = std::all_of (program.curve.begin(), program.curve.end(), [] (float value) { return ! (value < 0.0f || value > 0.0f); });
            const auto firChange = worstPowerChange (fir, static_cast<int> (b), program, false);
            const auto treeChange = worstPowerChange (tree, static_cast<int> (b), program, true);

            CHECK (! band.thin);
            CHECK_MSG (level, c.name << ", band " << b + 1 << ": a curve from " << *std::min_element (program.curve.begin(), program.curve.end()) << " to "
                                  << *std::max_element (program.curve.begin(), program.curve.end()) << " dB for a band with one level (make-up " << program.makeUp[0][10] << " dB)");

            // Nothing was gained, and it says so: the distance afterwards is the distance before.
            CHECK (band.distanceBefore > 1.0f && sameBits (band.distanceAfter, band.distanceBefore));

            // The reference has sudden moves and a held note has none of its own for an exponent
            // to scale: the exponent is exactly 1. (Before step 2b it ran to its limit here,
            // 1.4 and 2: the reference's contrast over next to none.)
            CHECK_MSG (sameBits (program.exponent, 1.0f), c.name << ", band " << b + 1 << ": exponent " << program.exponent << " for a band that only holds a note");

            CHECK_MSG (firChange <= 0.05 && treeChange <= 0.05, c.name << ", band " << b + 1 << ": the band's power changes by up to " << firChange
                                                                    << " dB, and " << treeChange << " dB through the tree (limit 0.05)");

            std::printf ("    %s, band %d: curve %.2f to %.2f dB, exponent %.3f, make-up %.2f dB, distance %.2f -> %.2f dB; power changes by %.3f dB at the most (tree %.3f)\n",
                         c.name, static_cast<int> (b) + 1, static_cast<double> (*std::min_element (program.curve.begin(), program.curve.end())),
                         static_cast<double> (*std::max_element (program.curve.begin(), program.curve.end())), static_cast<double> (program.exponent),
                         static_cast<double> (program.makeUp[0][10]), static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter), firChange, treeChange);
        }
    }
}

PROREF_TEST (aNoteAtTwoLevelsIsNotTurnedDownAndUpAgain)
{
    // A held note in each band that is one decibel louder for the last two fifths of the time.
    // Its levels are two values and nothing between them, and the middle one of them (the lower)
    // lies between two points of the curve. How high the curve stands is settled at my middle
    // level, which is to come out as the reference's middle level: here that is next to nothing.
    // (Settled at the curve's point next to my middle level instead, which lies under every
    // level there is, it was the reference's quietest level against it: 12 dB down all the way
    // along, and 11.75 dB of make-up to undo it.)
    const auto& reference = planCase().match.measured;
    const auto mine = sineInEachBand (15.0, -18.0, { 50.0, 350.0, 3000.0, 10000.0 }, [] (double seconds) { return seconds < 9.0 ? 0.0 : 1.0; });
    const auto fir = seriesOf (mine, SeriesWriter::Split::fir);
    const auto solution = solveDynamics (fir, seriesOf (mine, SeriesWriter::Split::tree), reference, nullptr);
    CHECK (solution.valid);

    // Three fifths of the time at one power and two fifths a decibel over it: where the lower
    // level stands against the mean of the two.
    const auto myMiddle = -10.0 * std::log10 (0.6 + 0.4 * std::pow (10.0, 0.1));
    const auto point = static_cast<size_t> (std::lround ((myMiddle + 40.0) / 0.5));

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = solution.bands[b];
        const auto& curve = band.program.curve;
        const auto lowest = static_cast<double> (*std::min_element (curve.begin(), curve.end()));
        const auto highest = static_cast<double> (*std::max_element (curve.begin(), curve.end()));
        const auto wanted = static_cast<double> (reference.bands[b].quantile[100]) - myMiddle;      // the reference's middle level against mine
        const auto makeUp = static_cast<double> (band.program.makeUp[0][10]);

        std::printf ("    band %d: curve %.2f to %.2f dB, %.2f dB at my middle level (middle to middle: %.2f); make-up %.2f dB; distance %.2f -> %.2f dB\n", static_cast<int> (b) + 1,
                     lowest, highest, static_cast<double> (curve[point]), wanted, makeUp, static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter));

        CHECK (! band.thin);
        CHECK_MSG (std::abs (static_cast<double> (curve[point]) - wanted) <= 0.1, "band " << b + 1 << ": the curve is at " << curve[point] << " dB at my middle level; middle to middle is " << wanted << " dB");
        CHECK_MSG (lowest >= -2.0 && highest <= 2.0, "band " << b + 1 << ": a curve from " << lowest << " to " << highest << " dB for a note that moves by one decibel");
        CHECK_MSG (std::abs (makeUp) <= 2.0, "band " << b + 1 << ": " << makeUp << " dB of make-up for a note that moves by one decibel");

        // The curve is there for something: the two levels are moved apart, towards a reference that moves far more.
        CHECK_MSG (band.distanceAfter < band.distanceBefore && highest - lowest >= 0.3, "band " << b + 1 << ": distance " << band.distanceBefore << " -> " << band.distanceAfter
                                                                                           << " dB with a curve from " << lowest << " to " << highest << " dB");
        CHECK_LESS (worstPowerChange (fir, static_cast<int> (b), band.program, false), 0.05);
    }
}

PROREF_TEST (thinBandsAreLeftAlone)
{
    const auto& plan = planCase();

    // 8 s of my mix: too little in every band, and it is my side that is short.
    {
        const Match match (part (plan.mine, 0, static_cast<int> (8.0 * rate)), plan.reference);
        CHECK (! match.solution.valid);
        CHECK (match.solution.mineThin);

        for (const auto& band : match.solution.bands)
        {
            CHECK (band.thin && isAtUnity (band.program));
            CHECK_NEAR (band.seconds, 8.0, 0.2);
        }
    }

    // 8 s of reference against 40 s of mine: too little again, and this time not on my side.
    {
        const Match match (plan.mine, part (plan.reference, 0, static_cast<int> (8.0 * rate)));
        CHECK (! match.solution.valid);
        CHECK (! match.solution.mineThin);

        // What a band is said to have is what the shorter side has of it.
        for (const auto& band : match.solution.bands)
        {
            CHECK (band.thin && isAtUnity (band.program));
            CHECK_NEAR (band.seconds, 8.0, 0.2);
        }
    }

    // Where the line is: ten seconds, on either side. 9.6 s of the plan's signal are too little
    // as my mix and as a reference, and 10.4 s are enough as both.
    for (const auto seconds : { 9.6, 10.4 })
    {
        const auto enough = seconds > 10.0;
        const auto cut = part (plan.mine, 0, static_cast<int> (seconds * rate));
        const auto cutCells = seriesOf (cut, SeriesWriter::Split::fir);
        const auto asMine = solveDynamics (cutCells, seriesOf (cut, SeriesWriter::Split::tree), plan.match.measured, nullptr);
        const auto asReference = measureReference (cutCells);
        const auto againstIt = solveDynamics (plan.match.mineFir, plan.match.mineTree, asReference, nullptr);

        CHECK (asMine.valid == enough && againstIt.valid == enough);
        CHECK (asMine.mineThin == ! enough && ! againstIt.mineThin);

        for (size_t b = 0; b < numBands; ++b)
        {
            CHECK_MSG (asMine.bands[b].thin == ! enough, "band " << b + 1 << ": " << seconds << " s of my mix " << (enough ? "are" : "are not") << " taken for enough");
            CHECK_MSG (asReference.bands[b].thin == ! enough && againstIt.bands[b].thin == ! enough,
                       "band " << b + 1 << ": " << seconds << " s of reference " << (enough ? "are" : "are not") << " taken for enough");
            CHECK_NEAR (asMine.bands[b].seconds, seconds, 0.1);
            CHECK_NEAR (asReference.bands[b].seconds, seconds, 0.1);
        }
    }

    // And ten seconds of unbroken sound are ten seconds, to the sample: enough, where a tenth
    // of a second less is not. At 44.1 kHz too, where a second holds other numbers of cells.
    for (const auto sampleRate : { 48000.0, 44100.0 })
    {
        for (const auto seconds : { 9.9, 10.0 })
        {
            const auto enough = seconds > 9.95;
            const auto noise = measure::programNoise (static_cast<int> (std::lround (seconds * sampleRate)), 5);
            const auto cells = seriesOf (noise, SeriesWriter::Split::fir, sampleRate);
            const auto asReference = measureReference (cells);
            const auto asMine = solveDynamics (cells, seriesOf (noise, SeriesWriter::Split::tree, sampleRate), plan.match.measured, nullptr);
            CHECK (asMine.valid == enough);

            for (size_t b = 0; b < numBands; ++b)
            {
                CHECK_MSG (asReference.bands[b].thin == ! enough && asMine.bands[b].thin == ! enough,
                           "band " << b + 1 << ": " << seconds << " s of unbroken sound at " << sampleRate << " Hz " << (enough ? "are" : "are not") << " taken for enough ("
                               << asMine.bands[b].seconds << " s counted)");
            }
        }
    }

    // A reference that was never measured.
    {
        const auto solution = solveDynamics (plan.match.mineFir, plan.match.mineTree, ReferenceDynamics {}, nullptr);
        CHECK (! solution.valid && ! solution.mineThin);
    }

    // Nothing at all of mine.
    {
        const auto solution = solveDynamics (LevelSeries {}, LevelSeries {}, plan.match.measured, nullptr);
        CHECK (! solution.valid && solution.mineThin);
    }

    // 40 s with nothing above 2 kHz: the top band has nothing to go on and is left exactly as
    // it is; the other three are solved.
    {
        const auto mine = dynamic::WholeSpectrum (plan.mine, rate).filtered ([] (double hz) { return hz < 2000.0 ? 1.0 : 0.0; });
        const Match match (mine, dynamic::knownCompressor (mine, 3.0));
        CHECK (match.solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = match.solution.bands[b];

            if (b == 3)
            {
                CHECK (band.thin && isAtUnity (band.program));
                continue;
            }

            CHECK (! band.thin && ! isAtUnity (band.program));
            CHECK_MSG (fall (band) >= 0.8, "band " << b + 1 << " of the mix with no top: the distance falls by " << 100.0 * fall (band) << " %");
        }
    }

    // A reference that says of itself that it is not one is not gone by, whatever its bands hold.
    {
        auto notOne = plan.match.measured;
        notOne.valid = false;
        const auto solution = solveDynamics (plan.match.mineFir, plan.match.mineTree, notOne, nullptr);
        CHECK (! solution.valid && ! solution.mineThin);

        for (const auto& band : solution.bands)
            CHECK (band.thin && isAtUnity (band.program) && ! (band.seconds > 0.0f));
    }

    // No tree series (or one too short to go by): the tree's anchors and make-up are the
    // linear-phase split's.
    {
        const auto solution = solveDynamics (plan.match.mineFir, LevelSeries {}, plan.match.measured, nullptr);
        CHECK (solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& program = solution.bands[b].program;
            CHECK (sameBits (program.anchorDb[1], program.anchorDb[0]) && sameBits (program.makeUp[1], program.makeUp[0]));
            CHECK (sameBits (program.curve, plan.match.solution.bands[b].program.curve));
        }
    }
}

PROREF_TEST (solverMakesMyLevelsMoveLikeTheReference)
{
    // Plan 5.4 (a). Three seeds of the plan's signal. The distance is measured twice: by the
    // solver itself, on the cells, and by the test's own measure on audio that the program has
    // been played on the way the plug-in's engine will play it.
    std::array<double, numBands> slopeSum {};
    std::array<std::array<double, 3>, numBands> slopeOf {};
    int seedIndex = 0;

    for (const auto seed : { 11u, 12u, 13u })
    {
        std::unique_ptr<PlanCase> own;

        if (seed != 11u)
            own = std::make_unique<PlanCase> (seed);

        const auto& plan = own != nullptr ? *own : planCase();
        const auto& solution = plan.match.solution;
        CHECK (solution.valid && ! solution.mineThin);

        // For the test that tries a slower compressor on these same three mixes.
        keepPlanMix (seed, plan);

        const auto mineLevels = dynamic::bandLevels (plan.bands, rate);
        const auto referenceLevels = dynamic::bandLevels (plan.reference, rate);
        const auto outBands = dynamic::maskBands (played (plan.mine, programOf (solution), 1.0f, false), rate);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = solution.bands[b];
            CHECK (! band.thin);

            // By the solver's own account.
            CHECK_MSG (fall (band) >= 0.80, "seed " << seed << " band " << b + 1 << ": by the solver's account the distance falls from " << band.distanceBefore
                                                << " to " << band.distanceAfter << " dB, " << 100.0 * fall (band) << " % (limit 80)");

            // As it sounds.
            const auto before = dynamic::distance (mineLevels[b], referenceLevels[b]);
            const auto after = dynamic::distance (dynamic::levelsOf (outBands[b], rate), referenceLevels[b]);
            CHECK_MSG (after <= 0.20 * before, "seed " << seed << " band " << b + 1 << ": as played the distance falls from " << before << " to " << after
                                                   << " dB, " << 100.0 * (1.0 - after / before) << " % (limit 80)");

            // The curve is a 3:1 compressor's.
            const auto slope = dynamic::fittedSlope (band.program.curve, dynamic::quantile (mineLevels[b], 0.95));
            slopeSum[b] += slope / 3.0;
            slopeOf[b][static_cast<size_t> (seedIndex)] = slope;
            CHECK_MSG (slopeIsWithin (slope, 0.15), "seed " << seed << " band " << b + 1 << ": the curve's slope is " << slope << " (a third within 15 % is 0.283 to 0.383)");

            // And the band is as loud as it was (plan 5.4 b, at the solver's level).
            const auto change = 10.0 * std::log10 (meanSquare (outBands[b]) / meanSquare (plan.bands[b]));
            CHECK_MSG (std::abs (change) <= 0.2, "seed " << seed << " band " << b + 1 << " comes out " << change << " dB louder (limit 0.2)");

            std::printf ("    seed %u band %d: distance %.2f -> %.2f dB by the solver (%.1f %%), %.2f -> %.2f dB as played (%.1f %%); slope %.3f; loudness %+.3f dB\n",
                  seed, static_cast<int> (b) + 1, static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter), 100.0 * fall (band),
                  before, after, 100.0 * (1.0 - after / before), slope, change);
        }

        ++seedIndex;
    }

    for (size_t b = 0; b < numBands; ++b)
    {
        CHECK_MSG (slopeIsWithin (slopeSum[b], 0.15), "band " << b + 1 << ": the mean slope of the three seeds is " << slopeSum[b] << " (a third within 15 % is 0.283 to 0.383)");
        std::printf ("    band %d: slopes %.3f %.3f %.3f, mean %.3f (the plan: a third within 15 %%, 0.283 to 0.383)\n",
              static_cast<int> (b) + 1, slopeOf[b][0], slopeOf[b][1], slopeOf[b][2], slopeSum[b]);
    }
}

PROREF_TEST (lowLatencyBandsGetTheirOwnAnchorsAndMakeUp)
{
    // The tree cuts the bands a little differently, so a band is not quite as loud in it. The
    // same curve and exponent, played on the tree's bands with the tree's anchors and make-up,
    // do the same job: as played, the distance falls as far and the band stays as loud.
    const auto& plan = planCase();
    const auto& solution = plan.match.solution;
    const auto mineLevels = dynamic::bandLevels (plan.bands, rate);
    const auto referenceLevels = dynamic::bandLevels (plan.reference, rate);
    const auto outBands = dynamic::maskBands (played (plan.mine, programOf (solution), 1.0f, true), rate);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& program = solution.bands[b].program;

        // The tree's own anchor: the mean power of the tree's band, not the other split's.
        const auto treeLevel = 10.0 * std::log10 (cellPower (plan.match.mineTree, static_cast<int> (b)) / static_cast<double> (plan.match.mineTree.up[b].size()));
        CHECK_NEAR (program.anchorDb[1], treeLevel, 0.1);
        CHECK_NEAR (program.anchorDb[1], program.anchorDb[0], 1.0);

        const auto before = dynamic::distance (mineLevels[b], referenceLevels[b]);
        const auto after = dynamic::distance (dynamic::levelsOf (outBands[b], rate), referenceLevels[b]);
        CHECK_MSG (after <= 0.20 * before, "band " << b + 1 << " through the tree: as played the distance falls from " << before << " to " << after
                                               << " dB, " << 100.0 * (1.0 - after / before) << " % (limit 80)");

        const auto change = 10.0 * std::log10 (meanSquare (outBands[b]) / meanSquare (plan.bands[b]));
        CHECK_MSG (std::abs (change) <= 0.2, "band " << b + 1 << " through the tree comes out " << change << " dB louder (limit 0.2)");

        std::printf ("    band %d through the tree: %.2f -> %.2f dB as played (%.1f %%); loudness %+.3f dB\n",
              static_cast<int> (b) + 1, before, after, 100.0 * (1.0 - after / before), change);
    }
}

PROREF_TEST (aOneSpeedCompressorIsMatchedToo)
{
    // The same mix; the compressor is 10 ms and 120 ms in every band, not as fast as each band's
    // own gain computer.
    const auto& plan = planCase();
    const Match match (plan.mine, dynamic::knownCompressor (plan.bands, 3.0, dynamic::CompressorTimes::same (10.0, 120.0)));
    const auto mineLevels = dynamic::bandLevels (plan.bands, rate);
    CHECK (match.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = match.solution.bands[b];
        const auto slope = dynamic::fittedSlope (band.program.curve, dynamic::quantile (mineLevels[b], 0.95));
        CHECK (! band.thin);
        CHECK_MSG (fall (band) >= 0.80, "band " << b + 1 << ": the distance falls from " << band.distanceBefore << " to " << band.distanceAfter << " dB, "
                                            << 100.0 * fall (band) << " % (limit 80)");
        CHECK_MSG (slopeIsWithin (slope, 0.25), "band " << b + 1 << ": the curve's slope is " << slope << " (a third within 25 % is 0.25 to 0.417)");
        std::printf ("    band %d: distance %.2f -> %.2f dB (%.1f %%); slope %.3f\n", static_cast<int> (b) + 1,
              static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter), 100.0 * fall (band), slope);
    }
}

PROREF_TEST (aSlowerCompressorIsMatchedToo)
{
    // The plan's three mixes again; the compressor is twice as slow in every band as the gain
    // computer that has to copy it. The curve that is read straight off the two spreads of
    // levels is then not the answer, and the steps that correct it have the most to do. They
    // must not wear the curve flat on the way: a step smooths only what it adds. (Smoothing the
    // whole curve again at every step puts the low band's slope at 0.39 to 0.41 here.)
    for (const auto seed : { 11u, 12u, 13u })
    {
        const auto& mix = planMix (seed);
        const auto solution = solveDynamics (mix.mineFir, mix.mineTree, mix.slowerReference, nullptr);
        CHECK (solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            const auto& band = solution.bands[b];
            const auto slope = dynamic::fittedSlope (band.program.curve, mix.loudEnd[b]);
            CHECK (! band.thin);
            CHECK_MSG (fall (band) >= 0.80, "seed " << seed << " band " << b + 1 << ": the distance falls from " << band.distanceBefore << " to " << band.distanceAfter
                                                << " dB, " << 100.0 * fall (band) << " % (limit 80)");
            CHECK_MSG (slopeIsWithin (slope, 0.15), "seed " << seed << " band " << b + 1 << ": the curve's slope is " << slope << " (a third within 15 % is 0.283 to 0.383)");
            std::printf ("    seed %u band %d: distance %.2f -> %.2f dB (%.1f %%); slope %.3f\n", seed, static_cast<int> (b) + 1,
                         static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter), 100.0 * fall (band), slope);
        }
    }
}

PROREF_TEST (plainNoiseIsMatchedToo)
{
    // No bass line and nothing taken out: noise whose level steps, through the 3:1 compressor.
    const auto mine = dynamic::steppedNoise (40.0, 11);
    const auto bands = dynamic::maskBands (mine, rate);
    const Match match (mine, dynamic::knownCompressor (bands, 3.0));
    const auto mineLevels = dynamic::bandLevels (bands, rate);
    CHECK (match.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto& band = match.solution.bands[b];
        const auto slope = dynamic::fittedSlope (band.program.curve, dynamic::quantile (mineLevels[b], 0.95));
        CHECK (! band.thin);
        CHECK_MSG (fall (band) >= 0.80, "band " << b + 1 << ": the distance falls from " << band.distanceBefore << " to " << band.distanceAfter << " dB, "
                                            << 100.0 * fall (band) << " % (limit 80)");
        CHECK_MSG (slopeIsWithin (slope, 0.25), "band " << b + 1 << ": the curve's slope is " << slope << " (a third within 25 % is 0.25 to 0.417)");
        std::printf ("    band %d: distance %.2f -> %.2f dB (%.1f %%); slope %.3f\n", static_cast<int> (b) + 1,
              static_cast<double> (band.distanceBefore), static_cast<double> (band.distanceAfter), 100.0 * fall (band), slope);
    }
}

PROREF_TEST (contrastExponentFollowsTheReference)
{
    // Steady noise with a burst four times a second. Mine has bursts of 12 dB; the reference's
    // are taller, lower, a little taller, and all but the same. ("A little taller" is the
    // height at which the reference reads 15 % more contrast than mine, the middle of what the
    // exponent comes in over: 14.5 dB, and 14.2 dB before step 2b, when the fast follower did
    // not yet hold on to its highest and read the same bursts a little apart.)
    const auto mine = dynamic::bursts (30.0, 5, 12.0);
    const auto mineFir = seriesOf (mine, SeriesWriter::Split::fir);
    const auto mineTree = seriesOf (mine, SeriesWriter::Split::tree);

    struct Solved
    {
        ReferenceDynamics reference;
        DynamicsSolution solution;
        ReferenceDynamics out, outOfStageOne;       // what comes out of my bursts, measured as a reference is
    };

    const auto solvedFor = [&] (double upDb)
    {
        Solved s;
        s.reference = measureReference (seriesOf (dynamic::bursts (30.0, 5, upDb), SeriesWriter::Split::fir));
        s.solution = solveDynamics (mineFir, mineTree, s.reference, nullptr);
        s.out = measureReference (simulatedSeries (mineFir, s.solution, 1.0f, false));

        // The same with stage 2 doing nothing: where the contrast stood before the exponent.
        auto stageOne = s.solution;

        for (auto& band : stageOne.bands)
            band.program.exponent = 1.0f;

        s.outOfStageOne = measureReference (simulatedSeries (mineFir, stageOne, 1.0f, false));
        return s;
    };

    const auto taller = solvedFor (18.0), lower = solvedFor (6.0), aLittleTaller = solvedFor (14.5), same = solvedFor (12.5);
    CHECK (taller.solution.valid && lower.solution.valid && aLittleTaller.solution.valid && same.solution.valid);

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto up = taller.solution.bands[b].program.exponent, down = lower.solution.bands[b].program.exponent;
        const auto alittle = aLittleTaller.solution.bands[b].program.exponent, level = same.solution.bands[b].program.exponent;

        // The plan's limits, as numbers: 0.5 to 2, and the low band held to 0.7 to 1.4. Every
        // band keeps inside its own, and all but the same is exactly 1.
        const auto lowest = b == 0 ? 0.7f : 0.5f, highest = b == 0 ? 1.4f : 2.0f;
        CHECK (sameBits (DynamicsLayout::exponentMin (static_cast<int> (b)), lowest) && sameBits (DynamicsLayout::exponentMax (static_cast<int> (b)), highest));
        CHECK (up >= 1.0f && up <= highest);
        CHECK (down <= 1.0f && down >= lowest);
        CHECK (alittle >= 1.0f && alittle <= up);
        CHECK (sameBits (level, 1.0f));

        // What the exponent is for: with it, the contrast of what comes out is the reference's.
        // Read off the two contrasts alone (the reference's over mine) it would stop well
        // short: stage 2 is limited, and works on what stage 1 has already changed.
        const auto wanted = static_cast<double> (taller.reference.bands[b].contrast);
        const auto reached = static_cast<double> (taller.out.bands[b].contrast) / wanted;
        const auto before = static_cast<double> (taller.outOfStageOne.bands[b].contrast) / wanted;

        // Half way between "the same" and "another": a reference whose contrast is 15 % over
        // mine moves mine about half of the way to it, not all of it and not a tenth.
        const auto from = static_cast<double> (aLittleTaller.outOfStageOne.bands[b].contrast);
        const auto to = static_cast<double> (aLittleTaller.reference.bands[b].contrast);
        const auto moved = (static_cast<double> (aLittleTaller.out.bands[b].contrast) - from) / (to - from);

        std::printf ("    band %d: exponent %.3f for taller bursts (contrast %.3f of the reference's before, %.3f with it), %.3f for lower, %.3f for all but the same; "
                     "%.3f for a little taller (contrast %.3f of the reference's before, %.0f %% of the way with it)\n", static_cast<int> (b) + 1,
                     static_cast<double> (up), before, reached, static_cast<double> (down), static_cast<double> (level), static_cast<double> (alittle), from / to, 100.0 * moved);

        if (up < highest)
            CHECK_MSG (std::abs (reached - 1.0) <= 0.03, "band " << b + 1 << ": with an exponent of " << up << " the contrast is " << reached << " of the reference's (before it " << before << ")");
        else
            // At its limit: nearer the reference's than it was, and no further past it than an
            // exponent that was found may land (the limit can be the very exponent that does it).
            CHECK_MSG (reached > before && reached <= 1.03, "band " << b + 1 << ": at its limit of " << up << " the contrast is " << reached << " of the reference's (before it " << before << ")");

        // The plan's figures are for the two upper bands.
        if (b >= 2)
        {
            CHECK_MSG (up > 1.2f && up < highest, "band " << b + 1 << ": exponent " << up << " for taller bursts (must be over 1.2, and it is not the limit that gives it)");
            CHECK_MSG (down < 0.85f, "band " << b + 1 << ": exponent " << down << " for lower bursts (must be under 0.85)");
            CHECK_MSG (from / to > 0.83 && from / to < 0.90, "band " << b + 1 << ": bursts of 14.5 dB should stand in the middle of the 10 to 20 % that the exponent comes in over; mine is " << from / to << " of the reference's");
            CHECK_MSG (moved >= 0.35 && moved <= 0.70, "band " << b + 1 << ": a reference with 15 % more contrast moves mine " << 100.0 * moved << " % of the way (about half is meant)");
        }

        // An exponent is saved in thousandths.
        for (const auto exponent : { up, down, alittle })
            CHECK_NEAR (static_cast<double> (exponent) * 1000.0, std::round (static_cast<double> (exponent) * 1000.0), 1.0e-3);
    }

    // Held notes that swell by 10 dB in 14 s, against a reference that is full of sudden moves.
    // There is nothing sudden in them for an exponent to work on, and in the upper bands a
    // larger exponent even leaves a little less contrast than there was (it works against what
    // the curve does to the swell). A search that followed that backwards ended at the other
    // limit, 0.5, for a reference that has many times my contrast.
    //
    // Since step 2b it is the floor that answers here, and no search is made: a band with a
    // contrast of 0.03 has none of its own, and its exponent is exactly 1. (The search is
    // still kept to its own side of 1 in the solver. No case that passes the floors is known
    // in which it would go the other way, so no test here reaches that: 55 pairs of
    // programmes were tried in the review of step 2b.)
    const auto swell = sineInEachBand (14.0, -24.0, { 50.0, 350.0, 3000.0, 10000.0 }, [] (double seconds) { return 10.0 * seconds / 14.0; });
    const auto swellFir = seriesOf (swell, SeriesWriter::Split::fir);
    const auto& full = planCase().match.measured;
    const auto swelling = solveDynamics (swellFir, seriesOf (swell, SeriesWriter::Split::tree), full, nullptr);
    CHECK (swelling.valid);

    auto swellAtOne = swelling;

    for (auto& band : swellAtOne.bands)
        band.program.exponent = 1.0f;

    const auto swellOut = measureReference (simulatedSeries (swellFir, swellAtOne, 1.0f, false));

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto exponent = swelling.bands[b].program.exponent;
        const auto mineNow = static_cast<double> (swellOut.bands[b].contrast), wanted = static_cast<double> (full.bands[b].contrast);
        std::printf ("    band %d, a swell: exponent %.3f (contrast %.3f after the curve, the reference's %.3f)\n", static_cast<int> (b) + 1, static_cast<double> (exponent), mineNow, wanted);

        CHECK (! swelling.bands[b].thin && ! isAtUnity (swelling.bands[b].program));
        CHECK_GREATER (wanted, 5.0 * mineNow);
        CHECK_MSG (sameBits (exponent, 1.0f), "band " << b + 1 << ": exponent " << exponent << " for a swell with no sudden moves in it, against a reference with " << wanted / mineNow << " times its contrast");
    }

    // The low band is held closer to 1 than the others.
    CHECK (DynamicsLayout::exponentMin (0) > DynamicsLayout::exponentMin (1) && DynamicsLayout::exponentMax (0) < DynamicsLayout::exponentMax (1));
    CHECK (taller.solution.bands[0].program.exponent <= 1.4f && lower.solution.bands[0].program.exponent >= 0.7f);
}

PROREF_TEST (entryAfterSilenceIsBounded)
{
    // Two seconds of silence, then steady sound at the band's own level, with stage 2 alone at
    // its furthest: exponent 2, Amount 100 %. After the silence the slow follower is low, so
    // the first sound looks like one large sudden move.
    //
    // Two things are held. The gain is never above +6.0 dB, as the plan has it. And it comes
    // back as the plan's slow follower of half a second lets it, with the plan's limit of 6 dB
    // on what stage 2 may add. Since step 2b the slow follower follows the fast one (5 ms in
    // the top band), so t seconds in it has made up
    // 1 - (0.5 exp (-t / 0.5) - 0.005 exp (-t / 0.005)) / (0.5 - 0.005) of the way while the
    // fast one is there already, which at an exponent of 2 reads 6 tanh (10 log10 (fast / slow) / 6):
    // 5.12 dB at 0.1 s, 3.57 at 0.25 s, 1.94 at 0.5 s and 0.88 at 0.85 s. (A slow follower
    // that heard the cells themselves, as it did before step 2b, gave 5.07, 3.53, 1.92 and
    // 0.87. The plan's first "within 1 dB at 500 ms" was a slip in its arithmetic and is
    // withdrawn: with its own follower the gain is 1.92 dB there, and under 1 dB from about
    // 0.8 s.) The lower bands stand a little higher, because what their followers hear is
    // smoothed for longer first.
    //
    // The figures are held closely from both sides, so that a follower of another length or
    // another limit fails here: a follower 2 % slower or faster moves the gain at half a second
    // by 0.045 dB, and a limit of 5.9 or 6.1 dB moves the gain at 0.1 s by 0.05 dB.
    constexpr double followerSeconds = 0.5, fastSeconds = 0.005, limitDb = 6.0, exact = 0.02;
    constexpr size_t numMoments = 4;
    constexpr std::array<double, numMoments> moments { 0.1, 0.25, 0.5, 0.85 };

    // As built, on cells that are exactly steady: a row for each moment, a figure for each band.
    constexpr std::array<std::array<double, numBands>, numMoments> asBuilt { { { 5.608, 5.239, 5.139, 5.123 },
                                                                               { 4.046, 3.667, 3.587, 3.574 },
                                                                               { 2.191, 1.993, 1.951, 1.945 },
                                                                               { 0.982, 0.900, 0.882, 0.880 } } };
    constexpr std::array<double, numBands> highestAsBuilt { 5.982, 5.994, 5.997, 5.998 };

    // The same with noise, over what the gain is when the noise has been playing all along.
    constexpr std::array<double, numBands> halfSecondWithNoise { 2.93, 1.73, 1.98, 1.93 };

    const auto cellRate = DynamicsLayout::cellRate (rate);
    const auto cellsIn = [cellRate] (double seconds) { return static_cast<int> (std::lround (seconds * cellRate)); };
    const auto entryCell = cellsIn (2.0);

    std::array<std::array<double, numBands>, numMoments> steadyCells {};
    std::array<double, numBands> underOneDbFrom {};

    for (int b = 0; b < numBands; ++b)
    {
        const auto band = static_cast<size_t> (b);
        BandProgram program;
        program.exponent = 2.0f;
        program.anchorDb = { -20.0f, -20.0f };
        BandDynamics dynamics;
        dynamics.prepare (rate, b);
        float highest = 0.0f, highestInSilence = 0.0f, highestLater = 0.0f;
        int lastCellOverOneDb = 0;

        for (int k = 0; k < entryCell + cellsIn (3.0); ++k)
        {
            // Cells at the anchor exactly: steady is then a gain of 0 dB.
            const auto power = k < entryCell ? 0.0f : 0.005f;
            const auto gain = dynamics.advance (power, power, program, 1.0f, false);
            highest = std::max (highest, gain);

            if (k < entryCell)
                highestInSilence = std::max (highestInSilence, std::abs (gain));

            for (size_t m = 0; m < numMoments; ++m)
                if (k == entryCell + cellsIn (moments[m]))
                    steadyCells[m][band] = static_cast<double> (gain);

            if (k >= entryCell && std::abs (gain) > 1.0f)
                lastCellOverOneDb = k - entryCell;

            if (k >= entryCell + cellsIn (0.85))
                highestLater = std::max (highestLater, std::abs (gain));
        }

        underOneDbFrom[band] = static_cast<double> (lastCellOverOneDb + 1) / cellRate;

        CHECK_MSG (highest <= 6.0f, "band " << b + 1 << ": the gain reaches " << highest << " dB after the silence (limit +6.0)");
        CHECK_MSG (std::abs (static_cast<double> (highest) - highestAsBuilt[band]) <= exact,
                   "band " << b + 1 << ": the gain reaches " << highest << " dB after the silence (as built " << highestAsBuilt[band] << ", held within " << exact << ")");
        CHECK_NEAR (highestInSilence, 0.0, 0.0);

        for (size_t m = 0; m < numMoments; ++m)
            CHECK_MSG (std::abs (steadyCells[m][band] - asBuilt[m][band]) <= exact,
                       "band " << b + 1 << ": " << moments[m] << " s after the entry the gain is " << steadyCells[m][band]
                               << " dB (as built " << asBuilt[m][band] << ", held within " << exact << ")");

        CHECK_MSG (highestLater <= 1.0f, "band " << b + 1 << ": from 0.85 s after the entry the gain is still " << highestLater << " dB (limit 1.0)");
        CHECK_MSG (underOneDbFrom[band] >= 0.77 && underOneDbFrom[band] <= 0.85,
                   "band " << b + 1 << ": the gain is under 1 dB from " << underOneDbFrom[band] << " s after the entry (as built 0.79 to 0.84 s)");
    }

    // The top band's followers hear the cells almost as they are, so it stands where the plan's
    // arithmetic puts it: worked out here from the plan's numbers (the two followers' times and
    // the limit) and nothing of the code's.
    for (size_t m = 0; m < numMoments; ++m)
    {
        const auto fastMadeUp = 1.0 - std::exp (-moments[m] / fastSeconds);
        const auto slowMadeUp = 1.0 - (followerSeconds * std::exp (-moments[m] / followerSeconds) - fastSeconds * std::exp (-moments[m] / fastSeconds)) / (followerSeconds - fastSeconds);
        const auto byThePlan = limitDb * std::tanh (10.0 * std::log10 (fastMadeUp / slowMadeUp) / limitDb);
        const auto topBand = steadyCells[m][static_cast<size_t> (numBands - 1)];

        CHECK_MSG (std::abs (topBand - byThePlan) <= 0.01,
                   moments[m] << " s after the entry the top band's gain is " << topBand << " dB, and a follower of " << followerSeconds
                              << " s after one of " << fastSeconds << " s, with a limit of " << limitDb << " dB, gives " << byThePlan);
    }

    // The same with noise. With noise the gain never stands still, so "steady" is the same
    // noise with other noise before it in place of the silence, and the two are compared cell
    // for cell.
    const auto noise = measure::programNoise (static_cast<int> (4.0 * rate), 21);
    auto paused = silence (static_cast<int> (2.0 * rate));
    auto playing = measure::programNoise (static_cast<int> (2.0 * rate), 121);
    paused.append (noise);
    playing.append (noise);

    const auto afterSilence = seriesOf (paused, SeriesWriter::Split::fir);
    const auto allAlong = seriesOf (playing, SeriesWriter::Split::fir);
    CHECK_NEAR (afterSilence.cellRate, cellRate, 0.0);

    const auto entry = static_cast<size_t> (entryCell);
    const auto cells = [&cellsIn] (double seconds) { return static_cast<size_t> (cellsIn (seconds)); };

    for (int b = 0; b < numBands; ++b)
    {
        const auto band = static_cast<size_t> (b);
        const auto& up = afterSilence.up[band];
        const auto& down = afterSilence.down[band];

        // The anchor is the noise's own level in this band.
        double sum = 0.0;

        for (size_t k = entry; k < up.size(); ++k)
            sum += static_cast<double> (up[k]) + static_cast<double> (down[k]);

        BandProgram program;
        program.exponent = 2.0f;
        program.anchorDb[0] = program.anchorDb[1] = static_cast<float> (10.0 * std::log10 (sum / static_cast<double> (up.size() - entry)));

        BandDynamics dynamics, steady;
        dynamics.prepare (rate, b);
        steady.prepare (rate, b);
        float highest = -100.0f, highestInSilence = 0.0f;
        std::array<double, numMoments> withNoise {};
        double worstFromOneSecond = 0.0;

        for (size_t k = 0; k < up.size(); ++k)
        {
            const auto gain = dynamics.advance (up[k], down[k], program, 1.0f, false);
            const auto steadyGain = steady.advance (allAlong.up[band][k], allAlong.down[band][k], program, 1.0f, false);
            const auto excess = static_cast<double> (gain) - static_cast<double> (steadyGain);
            highest = std::max (highest, gain);

            // (The linear-phase bands begin to sound a little before the sound itself does.)
            if (k + cells (0.1) < entry)
                highestInSilence = std::max (highestInSilence, std::abs (gain));

            for (size_t m = 0; m < numMoments; ++m)
                if (k == entry + cells (moments[m]))
                    withNoise[m] = excess;

            if (k >= entry + cells (1.0))
                worstFromOneSecond = std::max (worstFromOneSecond, std::abs (excess));
        }

        CHECK_MSG (highest <= 6.0f, "band " << b + 1 << ": the gain reaches " << highest << " dB after the silence (limit +6.0)");
        CHECK_MSG (std::abs (static_cast<double> (highest) - highestAsBuilt[band]) <= exact,
                   "band " << b + 1 << ": with noise the gain reaches " << highest << " dB after the silence (as built " << highestAsBuilt[band] << " on steady cells, held within " << exact << ")");
        CHECK_NEAR (highestInSilence, 0.0, 1.0e-3);

        // Half a second in, where this noise puts it: the gain moves with the noise in the low
        // bands, so each band has its own figure. And from one second on it is within 1 dB of
        // steady, but not yet steady: the half second is still being made up.
        CHECK_MSG (std::abs (withNoise[2] - halfSecondWithNoise[band]) <= 0.1,
                   "band " << b + 1 << ": 500 ms after the entry the gain is " << withNoise[2] << " dB over steady (as built " << halfSecondWithNoise[band] << ", held within 0.1)");
        CHECK_MSG (worstFromOneSecond <= 1.0, "band " << b + 1 << ": from 1 s after the entry the gain is still up to " << worstFromOneSecond << " dB off steady (limit 1.0)");
        CHECK_MSG (worstFromOneSecond >= 0.5, "band " << b + 1 << ": from 1 s after the entry the gain is already within " << worstFromOneSecond << " dB of steady (as built 0.62 to 0.78)");

        std::printf ("    band %d: +%.2f dB at the most. 0.1, 0.25, 0.5 and 0.85 s after the entry: %.2f, %.2f, %.2f, %.2f dB on steady cells (followers of 5 and 500 ms with a limit of 6 dB: 5.12, 3.57, 1.94, 0.88), under 1 dB from %.2f s; "
                     "%.2f, %.2f, %.2f, %.2f dB over steady with noise, from 1 s on %.2f dB at the most\n",
                     b + 1, static_cast<double> (highest), steadyCells[0][band], steadyCells[1][band], steadyCells[2][band], steadyCells[3][band], underOneDbFrom[band],
                     withNoise[0], withNoise[1], withNoise[2], withNoise[3], worstFromOneSecond);
    }
}

PROREF_TEST (makeUpKeepsEachBandsLoudness)
{
    // At every tenth of the Amount, on the series of each split with that split's table: the
    // band's power after the two stages and the make-up is what it was.
    const auto& plan = planCase();
    const auto bursts = dynamic::bursts (30.0, 5, 12.0);
    const Match burstMatch (bursts, dynamic::bursts (30.0, 5, 18.0));

    // A reference that sends everything to its limits: noise that is there for 200 ms and all
    // but gone for the next 200. The curve rises to +8 dB and more and the exponent to 2, and
    // the two together reach the +12 dB that the gain as a whole never passes. The make-up,
    // which is some decibels down, then takes the gain off that limit again: a make-up measured
    // without itself in place would be measured on a limit that is not there when the band plays.
    auto comesAndGoes = signals::noise (static_cast<int> (60.0 * rate), 4, 0.2);

    for (size_t n = 0; n < comesAndGoes.left.size(); ++n)
    {
        if ((n / 9600) % 2 == 1)
        {
            comesAndGoes.left[n] *= 0.002f;
            comesAndGoes.right[n] *= 0.002f;
        }
    }

    const auto toTheLimits = solveDynamics (plan.match.mineFir, plan.match.mineTree, measureReference (seriesOf (comesAndGoes, SeriesWriter::Split::fir)), nullptr);

    // And the other way round: my mix rising by 60 dB from its beginning to its end, against
    // the plan's reference. The curve lifts the quiet beginning as far as it may and the make-up
    // is some decibels up, so the limit is reached only once the make-up is in place.
    auto rising = plan.mine;

    for (size_t n = 0; n < rising.left.size(); ++n)
    {
        const auto gain = static_cast<float> (signals::dbToGain (-60.0 * (1.0 - static_cast<double> (n) / static_cast<double> (rising.left.size()))));
        rising.left[n] *= gain;
        rising.right[n] *= gain;
    }

    const Match risingMatch (rising, plan.reference);

    struct Case
    {
        const char* name;
        const LevelSeries* fir;
        const LevelSeries* tree;
        const DynamicsSolution* solution;
        bool reachesTheLimit;
    };

    for (const auto c : { Case { "the plan's signal", &plan.match.mineFir, &plan.match.mineTree, &plan.match.solution, false },
                          Case { "bursts", &burstMatch.mineFir, &burstMatch.mineTree, &burstMatch.solution, false },
                          Case { "the plan's signal against noise that comes and goes", &plan.match.mineFir, &plan.match.mineTree, &toTheLimits, true },
                          Case { "the plan's signal rising by 60 dB", &risingMatch.mineFir, &risingMatch.mineTree, &risingMatch.solution, true } })
    {
        CHECK (c.solution->valid);
        double worst = 0.0;

        for (int b = 0; b < numBands; ++b)
        {
            const auto& program = c.solution->bands[static_cast<size_t> (b)].program;
            CHECK (! isAtUnity (program));

            for (const auto tree : { false, true })
            {
                const auto& series = tree ? *c.tree : *c.fir;
                const auto& table = program.makeUp[tree ? 1 : 0];
                const auto before = cellPower (series, b);

                // The table is saved in hundredths of a decibel, within its limits, and does nothing at an Amount of 0.
                CHECK (! (table[0] < 0.0f || table[0] > 0.0f));

                for (const auto value : table)
                {
                    CHECK (value >= -12.0f && value <= 12.0f);
                    CHECK_NEAR (static_cast<double> (value) * 100.0, std::round (static_cast<double> (value) * 100.0), 1.0e-3);
                }

                for (int j = 1; j <= 10; ++j)
                {
                    const auto amount = static_cast<float> (j) / 10.0f;
                    const auto change = 10.0 * std::log10 (sumOf (simulated (series, b, program, amount, tree)) / before);
                    worst = std::max (worst, std::abs (change));
                    CHECK_MSG (std::abs (change) <= 0.05, c.name << ", band " << b + 1 << (tree ? " (tree)" : "") << " at " << 10 * j << " %: the band's power changes by "
                                                              << change << " dB (limit 0.05)");
                }
            }
        }

        // That a case said to reach the limit does: in some band the gain stands at +12 dB for
        // some cell, either with the make-up in place or without it.
        auto atTheLimit = false;

        for (int b = 0; b < numBands && c.reachesTheLimit; ++b)
        {
            auto withMakeUp = c.solution->bands[static_cast<size_t> (b)].program, without = withMakeUp;
            without.makeUp[0].fill (0.0f);

            for (const auto* program : { &withMakeUp, &without })
            {
                BandDynamics dynamics;
                dynamics.prepareForCells (c.fir->cellRate, b);

                for (size_t k = 0; k < c.fir->up[static_cast<size_t> (b)].size(); ++k)
                    atTheLimit = atTheLimit || dynamics.advance (c.fir->up[static_cast<size_t> (b)][k], c.fir->down[static_cast<size_t> (b)][k], *program, 1.0f, false) >= 12.0f;
            }
        }

        CHECK (atTheLimit == c.reachesTheLimit);
        std::printf ("    %s: a band's power changes by %.3f dB at the most\n", c.name, worst);
    }

    // With no make-up the bursts' bands would be several decibels off: the tables are doing something.
    const auto& program = burstMatch.solution.bands[3].program;
    CHECK_GREATER (std::abs (program.makeUp[0][10]), 1.0);
}

PROREF_TEST (referenceDynamicsAreAlreadyInSavedUnits)
{
    // What is measured of a reference is rounded as it is saved, so that the solver works from
    // the very numbers a session brings back.
    const auto& measured = planCase().match.measured;
    CHECK (measured.valid);

    const auto whole = [] (double value) { return std::abs (value - std::round (value)) <= 1.0e-3; };

    for (const auto& band : measured.bands)
    {
        auto wholeHundredths = true, rising = true;

        for (size_t j = 0; j < band.quantile.size(); ++j)
        {
            wholeHundredths = wholeHundredths && whole (static_cast<double> (band.quantile[j]) * 100.0);
            rising = rising && (j == 0 || band.quantile[j] >= band.quantile[j - 1]);
        }

        CHECK (wholeHundredths);
        CHECK (rising);
        CHECK (whole (static_cast<double> (band.contrast) * 1000.0));
        CHECK (whole (static_cast<double> (band.seconds) * 10.0));

        // And inside what a saved reference may hold.
        CHECK (band.quantile.front() >= -80.0f && band.quantile.back() <= 40.0f);
        CHECK (band.contrast > 0.0f && band.contrast <= 10.0f);
        CHECK_NEAR (band.seconds, 40.0, 0.2);
        CHECK (! band.thin);

        // The levels are against the band's own mean: some windows under it and some over.
        CHECK (band.quantile.front() < -3.0f && band.quantile.back() > 1.0f);
    }

    // The same of a solution: decibels in hundredths, the exponent in thousandths.
    for (const auto& band : planCase().match.solution.bands)
    {
        auto hundredths = whole (static_cast<double> (band.program.anchorDb[0]) * 100.0) && whole (static_cast<double> (band.program.anchorDb[1]) * 100.0)
                           && whole (static_cast<double> (band.distanceBefore) * 100.0) && whole (static_cast<double> (band.distanceAfter) * 100.0);

        for (const auto value : band.program.curve)
            hundredths = hundredths && whole (static_cast<double> (value) * 100.0);

        for (const auto& table : band.program.makeUp)
            for (const auto value : table)
                hundredths = hundredths && whole (static_cast<double> (value) * 100.0);

        CHECK (hundredths);
        CHECK (whole (static_cast<double> (band.program.exponent) * 1000.0));
    }
}

//==============================================================================
// Step 2b: stage 2 hardened.

PROREF_TEST (heldNotesLeaveTheGainStandingStill)
{
    // A low note that is held: a sawtooth, a train of narrow pulses, and something like a sung
    // vowel. In the bands above its fundamental such a note is one burst for each period, and
    // before step 2b stage 2 followed every one of them (by 3.9, 9.4 and 10.1 dB in bands 2 to
    // 4 on these notes under 80 Hz, by 5.3 and 6.9 dB in bands 3 and 4 from 80 Hz up).
    //
    // Wanted: a second into the note, with the exponent at either of its limits and the Amount
    // at 100 %, stage 2 moves the gain by no more than 1.0 dB from the highest to the lowest
    // in any band for a note from 80 Hz up, and no more than 2.0 dB from 41 Hz to 80 Hz.
    constexpr size_t numSources = 3;
    constexpr std::array<const char*, numSources> sourceNames { "a sawtooth", "pulses", "a voice" };
    constexpr std::array<double, 12> notes { 41.2, 46.25, 55.0, 65.41, 77.78, 80.0, 82.41, 98.0, 110.0, 146.83, 220.0, 440.0 };
    constexpr double noteSeconds = 4.0, from = 0.5, heard = 3.0;

    struct Moves
    {
        double whole = 0.0;             // from the highest to the lowest, from one second in
        double withTheNote = 0.0;       // the same of the gain's mean at each of 16 places in the note's period
        double sidebands = -200.0;      // what that puts on a steady tone in the band, in dB against the tone
    };

    const auto movesOf = [] (const std::vector<double>& gain, double cellRate, double hz)
    {
        Moves m;
        const auto first = static_cast<size_t> (std::lround (cellRate));
        const auto [lowest, highest] = std::minmax_element (gain.begin() + static_cast<std::ptrdiff_t> (first), gain.end());
        m.whole = *highest - *lowest;

        std::array<double, 16> sum {}, factor {};
        std::array<int, 16> count {};

        for (size_t k = first; k < gain.size(); ++k)
        {
            const auto place = std::min (size_t { 15 }, static_cast<size_t> (std::fmod (static_cast<double> (k) * hz / cellRate, 1.0) * 16.0));
            sum[place] += gain[k];
            factor[place] += std::pow (10.0, gain[k] / 20.0);
            ++count[place];
        }

        double low = 1.0e9, high = -1.0e9, mean = 0.0, squares = 0.0;
        int places = 0;

        for (size_t i = 0; i < sum.size(); ++i)
        {
            if (count[i] > 0)
            {
                low = std::min (low, sum[i] / count[i]);
                high = std::max (high, sum[i] / count[i]);
                factor[i] /= count[i];
                mean += factor[i];
                ++places;
            }
        }

        mean /= places;

        for (size_t i = 0; i < sum.size(); ++i)
            if (count[i] > 0)
                squares += (factor[i] - mean) * (factor[i] - mean) / places;

        // A gain that moves with the note is that note's rhythm put on everything else in the
        // band: on a steady tone it is sidebands, whose power against the tone's is the
        // variance of the gain (as a factor) over the square of its mean.
        m.withTheNote = high - low;
        m.sidebands = 10.0 * std::log10 (squares / (mean * mean) + 1.0e-20);
        return m;
    };

    // The worst of each: [under 80 Hz or not][band].
    std::array<std::array<double, numBands>, 2> alone {}, aloneTree {}, underNoiseWhole {}, underNoiseWithTheNote {};
    std::array<std::array<double, numBands>, 2> sidebands { { { -200.0, -200.0, -200.0, -200.0 }, { -200.0, -200.0, -200.0, -200.0 } } };

    for (size_t source = 0; source < numSources; ++source)
    {
        for (const auto hz : notes)
        {
            const auto range = hz < 80.0 ? size_t { 0 } : size_t { 1 };
            const auto limit = hz < 80.0 ? 2.0 : 1.0;
            const auto note = source == 0 ? dynamic::sawtooth (hz, noteSeconds) : source == 1 ? dynamic::pulseTrain (hz, noteSeconds) : dynamic::voice (hz, noteSeconds);
            auto noisy = note;
            dynamic::addNoiseUnder (noisy, 12.0, 77);

            // The note once it stands: neither its beginning nor its end.
            const auto whole = seriesOf (note, SeriesWriter::Split::fir);
            const auto first = static_cast<size_t> (std::lround (from * whole.cellRate)), count = static_cast<size_t> (std::lround (heard * whole.cellRate));
            const auto fir = stretchOf (whole, first, count);
            const auto tree = stretchOf (seriesOf (note, SeriesWriter::Split::tree), first, count);
            const auto firNoisy = stretchOf (seriesOf (noisy, SeriesWriter::Split::fir), first, count);

            for (int b = 0; b < numBands; ++b)
            {
                const auto band = static_cast<size_t> (b);

                // Where the note has nothing (a voice in the top band, a high note in the low
                // one), there is no note to hold: under what the solver takes for sound at all.
                if (levelOf (fir, b) < -70.0)
                    continue;

                for (const auto exponent : { DynamicsLayout::exponentMin (b), DynamicsLayout::exponentMax (b) })
                {
                    const auto moves = movesOf (stageTwoGain (fir, b, exponent), fir.cellRate, hz);
                    const auto movesInTree = movesOf (stageTwoGain (tree, b, exponent), tree.cellRate, hz);
                    const auto movesUnderNoise = movesOf (stageTwoGain (firNoisy, b, exponent), firNoisy.cellRate, hz);

                    CHECK_MSG (moves.whole <= limit, sourceNames[source] << " at " << hz << " Hz, band " << b + 1 << ", exponent " << exponent << ": the gain moves by "
                                                       << moves.whole << " dB while the note is held (limit " << limit << ")");
                    CHECK_MSG (movesInTree.whole <= limit, sourceNames[source] << " at " << hz << " Hz, band " << b + 1 << " of the tree, exponent " << exponent << ": the gain moves by "
                                                             << movesInTree.whole << " dB while the note is held (limit " << limit << ")");

                    // Under noise the gain also moves as the noise does, which is stage 2 at
                    // its work and nothing to do with the note. What the note may not do is
                    // put its own period on the gain: that part is held to the same limit.
                    CHECK_MSG (movesUnderNoise.withTheNote <= limit, sourceNames[source] << " at " << hz << " Hz under noise, band " << b + 1 << ", exponent " << exponent
                                                                       << ": the gain moves by " << movesUnderNoise.withTheNote << " dB in time with the note (limit " << limit << ")");

                    alone[range][band] = std::max (alone[range][band], moves.whole);
                    aloneTree[range][band] = std::max (aloneTree[range][band], movesInTree.whole);
                    sidebands[range][band] = std::max (sidebands[range][band], moves.sidebands);
                    underNoiseWhole[range][band] = std::max (underNoiseWhole[range][band], movesUnderNoise.whole);
                    underNoiseWithTheNote[range][band] = std::max (underNoiseWithTheNote[range][band], movesUnderNoise.withTheNote);
                }
            }
        }
    }

    // Steady noise with no note in it at all: what its own grain does to the gain.
    std::array<double, numBands> noiseAlone {};

    for (std::uint32_t seed = 77; seed < 81; ++seed)
    {
        const auto whole = seriesOf (measure::programNoise (static_cast<int> (noteSeconds * rate), seed), SeriesWriter::Split::fir);
        const auto noise = stretchOf (whole, static_cast<size_t> (std::lround (from * whole.cellRate)), static_cast<size_t> (std::lround (heard * whole.cellRate)));

        for (int b = 0; b < numBands; ++b)
            for (const auto exponent : { DynamicsLayout::exponentMin (b), DynamicsLayout::exponentMax (b) })
                noiseAlone[static_cast<size_t> (b)] = std::max (noiseAlone[static_cast<size_t> (b)], movesOf (stageTwoGain (noise, b, exponent), noise.cellRate, 100.0).whole);
    }

    for (size_t range = 0; range < 2; ++range)
    {
        const auto limit = range == 0 ? 2.0 : 1.0;

        // What a gain moving by that much, as a sine, puts on a steady tone: -21.8 dBc for
        // 2 dB from the highest to the lowest, -27.8 dBc for 1 dB.
        const auto index = (std::pow (10.0, limit / 40.0) - std::pow (10.0, -limit / 40.0)) / (std::pow (10.0, limit / 40.0) + std::pow (10.0, -limit / 40.0));
        const auto sidebandLimit = 10.0 * std::log10 (0.5 * index * index);

        for (size_t b = 0; b < numBands; ++b)
        {
            CHECK_MSG (sidebands[range][b] <= sidebandLimit, "band " << b + 1 << ": a held note puts sidebands of " << sidebands[range][b] << " dBc on a steady tone in the band (limit " << sidebandLimit << ")");

            // The whole of what the gain does under noise 12 dB lower was wanted within the
            // same 1.0 and 2.0 dB. That is met in the upper two bands for a note under 80 Hz
            // and in the top band from 80 Hz up, and held there. In the others it is not: the
            // noise's own grain moves the gain by more than that with no note there at all, as
            // it did before step 2b (by up to 5.5 dB then). Those are held at what was built
            // (2.62 and 3.35 dB in the lower two bands under 80 Hz; 2.61, 3.38 and 1.46 dB in
            // the lower three from 80 Hz up) and a tenth, each band at its own, so that none
            // can get worse unseen.
            constexpr std::array<std::array<double, numBands>, 2> underNoiseLimit { { { 2.7, 3.5, 2.0, 2.0 }, { 2.7, 3.5, 1.6, 1.0 } } };
            CHECK_MSG (underNoiseWhole[range][b] <= underNoiseLimit[range][b], "band " << b + 1 << ": under noise 12 dB lower the gain moves by " << underNoiseWhole[range][b]
                                                                                 << " dB in all (held at " << underNoiseLimit[range][b] << "; wanted " << limit
                                                                                 << ", and the noise alone moves it by " << noiseAlone[b] << " dB)");
        }

        std::printf ("    %s, bands 1 to 4: the gain moves by %.2f, %.2f, %.2f, %.2f dB while a note is held (the tree %.2f, %.2f, %.2f, %.2f; limit %.1f), sidebands on a steady tone %.0f, %.0f, %.0f, %.0f dBc; "
                     "under noise 12 dB lower %.2f, %.2f, %.2f, %.2f dB in time with the note and %.2f, %.2f, %.2f, %.2f dB in all\n",
                     range == 0 ? "41 to 80 Hz" : "80 Hz and up", alone[range][0], alone[range][1], alone[range][2], alone[range][3],
                     aloneTree[range][0], aloneTree[range][1], aloneTree[range][2], aloneTree[range][3], limit,
                     sidebands[range][0], sidebands[range][1], sidebands[range][2], sidebands[range][3],
                     underNoiseWithTheNote[range][0], underNoiseWithTheNote[range][1], underNoiseWithTheNote[range][2], underNoiseWithTheNote[range][3],
                     underNoiseWhole[range][0], underNoiseWhole[range][1], underNoiseWhole[range][2], underNoiseWhole[range][3]);
    }

    std::printf ("    steady noise alone moves the gain by %.2f, %.2f, %.2f, %.2f dB\n", noiseAlone[0], noiseAlone[1], noiseAlone[2], noiseAlone[3]);

    // Two or three notes held together. What the follower holds on to is one period of one
    // note. Notes that sound together beat against each other, far more slowly than that
    // (a major third on the bass's low E 21 times a second, a fourth above its A 18 times),
    // and that is a level that really comes and goes: stage 2 follows it as it follows a
    // tremolo. No number of the plan is for this; what a single note is held to (1.0 and
    // 2.0 dB) is not met by it. Held at what was built, so that it cannot get worse unseen.
    struct Chord
    {
        const char* name;
        signals::Stereo signal;
        double lowestHz;
        std::array<double, numBands> asBuilt;       // the most the gain moves, in dB, from the highest to the lowest
    };

    const std::array<Chord, 3> chords { {
        { "a major third of sawtooths on 82.41 Hz", dynamic::together ({ dynamic::sawtooth (82.41, noteSeconds, 0.125), dynamic::sawtooth (103.83, noteSeconds, 0.125) }), 82.41, { 0.17, 1.86, 3.27, 2.27 } },
        { "a fourth of sawtooths on 55 Hz", dynamic::together ({ dynamic::sawtooth (55.0, noteSeconds, 0.125), dynamic::sawtooth (73.42, noteSeconds, 0.125) }), 55.0, { 0.27, 2.22, 1.60, 1.60 } },
        { "a triad of voices on 130.81 Hz", dynamic::together ({ dynamic::voice (130.81, noteSeconds, 0.25 / 3.0), dynamic::voice (164.81, noteSeconds, 0.25 / 3.0), dynamic::voice (196.0, noteSeconds, 0.25 / 3.0) }), 130.81, { 0.04, 4.60, 5.39, 0.0 } } } };

    for (const auto& chord : chords)
    {
        const auto whole = seriesOf (chord.signal, SeriesWriter::Split::fir);
        const auto fir = stretchOf (whole, static_cast<size_t> (std::lround (from * whole.cellRate)), static_cast<size_t> (std::lround (heard * whole.cellRate)));
        std::array<double, numBands> moved {};

        for (int b = 0; b < numBands; ++b)
        {
            if (levelOf (fir, b) < -70.0)
                continue;

            for (const auto exponent : { DynamicsLayout::exponentMin (b), DynamicsLayout::exponentMax (b) })
                moved[static_cast<size_t> (b)] = std::max (moved[static_cast<size_t> (b)], movesOf (stageTwoGain (fir, b, exponent), fir.cellRate, chord.lowestHz).whole);

            CHECK_MSG (moved[static_cast<size_t> (b)] <= chord.asBuilt[static_cast<size_t> (b)] + 0.1, chord.name << ", band " << b + 1 << ": the gain moves by " << moved[static_cast<size_t> (b)]
                                                                                                         << " dB while the notes are held (as built " << chord.asBuilt[static_cast<size_t> (b)]
                                                                                                         << "; a single note is held to " << (chord.lowestHz < 80.0 ? 2.0 : 1.0) << ")");
        }

        std::printf ("    %s, bands 1 to 4: the gain moves by %.2f, %.2f, %.2f, %.2f dB while the notes are held (a single note is held to %.1f)\n",
                     chord.name, moved[0], moved[1], moved[2], moved[3], chord.lowestHz < 80.0 ? 2.0 : 1.0);
    }

    // The same on cells made by hand, at both families of rates (1500 cells a second, and
    // 1378.125 at 44.1 kHz): one cell in each period of the bass's lowest string is 30 dB
    // louder than the rest. And that the measure is a live one: the same hit every 100 ms is a
    // rhythm, far longer than the follower holds on for, and is followed as it always was.
    // (Between the two the hold gives way by degrees: 0.2 to 1.6 dB at 30 Hz, 1.0 to 4.4 dB
    // at 25 Hz.)
    for (const auto cellRate : { DynamicsLayout::cellRate (48000.0), DynamicsLayout::cellRate (44100.0) })
    {
        for (int b = 1; b < numBands; ++b)
        {
            const auto moved = [cellRate, b, &movesOf] (double hz)
            {
                LevelSeries cells;
                cells.cellRate = cellRate;
                auto& up = cells.up[static_cast<size_t> (b)];
                auto& down = cells.down[static_cast<size_t> (b)];
                up.assign (static_cast<size_t> (std::lround (3.0 * cellRate)), 0.0005f);
                down = up;

                for (int period = 0; static_cast<size_t> (period * cellRate / hz) < up.size(); ++period)
                    up[static_cast<size_t> (period * cellRate / hz)] = down[static_cast<size_t> (period * cellRate / hz)] = 0.5f;

                return movesOf (stageTwoGain (cells, b, DynamicsLayout::exponentMax (b)), cellRate, hz).whole;
            };

            const auto held = moved (41.2), followed = moved (10.0);
            CHECK_MSG (held <= 2.0, "band " << b + 1 << " at " << cellRate << " cells a second: the gain moves by " << held << " dB on a pulse every 24.3 ms (limit 2.0)");
            CHECK_MSG (followed > 2.0, "band " << b + 1 << " at " << cellRate << " cells a second: the gain moves by only " << followed << " dB on a hit every 100 ms, which is a rhythm and no note");
            std::printf ("    band %d at %.1f cells a second, cells made by hand: the gain moves by %.2f dB on a pulse every 24.3 ms and by %.2f dB on a hit every 100 ms\n", b + 1, cellRate, held, followed);
        }
    }
}

PROREF_TEST (aDrumIsMetAsQuicklyAsBefore)
{
    // What stage 2 is for: noise that rises by 15 dB in 1 ms and dies away over 80 ms, every
    // 400 ms, over a steady bed. The gain over a hit's first 30 ms, against the 30 ms before
    // it, as it is played (each cell at the mean of the two gains before it), with the
    // exponent at each of its limits.
    //
    // Held against what the gain computer gave before step 2b, when the fast follower did not
    // yet hold on to its highest: at least 70 % of it is wanted. (It is more than all of it:
    // the reading now stays at the hit's top for 26 ms, where it came down with the hit.)
    constexpr std::array<std::array<double, numBands>, 2> before { { { -0.510, -2.490, -2.822, -2.848 },      // at the lowest exponent
                                                                     { 0.681, 4.981, 5.649, 5.703 } } };      // at the highest
    std::vector<int> hits;
    const auto series = seriesOf (dynamic::drumHits (14.0, 31, hits), SeriesWriter::Split::fir);
    const auto span = static_cast<size_t> (std::lround (0.03 * series.cellRate));
    const auto cell = static_cast<size_t> (DynamicsLayout::cellSamples (rate));
    CHECK (hits.size() > 20);

    for (int b = 0; b < numBands; ++b)
    {
        std::array<double, 2> now {};

        for (size_t side = 0; side < 2; ++side)
        {
            const auto gain = stageTwoGain (series, b, side == 0 ? DynamicsLayout::exponentMin (b) : DynamicsLayout::exponentMax (b));
            std::vector<double> played (gain.size(), 0.0);

            for (size_t k = 2; k < gain.size(); ++k)
                played[k] = 20.0 * std::log10 (0.5 * (std::pow (10.0, gain[k - 2] / 20.0) + std::pow (10.0, gain[k - 1] / 20.0)));

            double sum = 0.0;
            int counted = 0;

            for (const auto hit : hits)
            {
                const auto at = static_cast<size_t> (hit) / cell;

                if (hit < static_cast<int> (2.0 * rate) || at + 6 * span >= gain.size())
                    continue;

                double during = 0.0, ahead = 0.0;

                for (size_t k = at - span; k < at; ++k)
                    ahead += played[k] / static_cast<double> (span);

                for (size_t k = at; k < at + span; ++k)
                    during += played[k] / static_cast<double> (span);

                sum += during - ahead;
                ++counted;
            }

            now[side] = sum / counted;
            const auto was = before[side][static_cast<size_t> (b)];

            CHECK_MSG (now[side] / was >= 0.7, "band " << b + 1 << ", exponent " << (side == 0 ? DynamicsLayout::exponentMin (b) : DynamicsLayout::exponentMax (b))
                                                 << ": a hit's first 30 ms are given " << now[side] << " dB (before step 2b " << was << "; at least 70 % of that is wanted)");
        }

        std::printf ("    band %d: a hit's first 30 ms are given %+.2f dB at the highest exponent and %+.2f dB at the lowest (before step 2b %+.2f and %+.2f: %.0f and %.0f %%)\n",
                     b + 1, now[1], now[0], before[1][static_cast<size_t> (b)], before[0][static_cast<size_t> (b)],
                     100.0 * now[1] / before[1][static_cast<size_t> (b)], 100.0 * now[0] / before[0][static_cast<size_t> (b)]);
    }
}

PROREF_TEST (aBandGoesOnWhenItsProgramArrives)
{
    // Before there is a match the plug-in's gain computers listen all the same, so that they
    // are warm when one arrives: with the anchor of a program as it is made, 0 dBFS. And a
    // new match replaces an old one while the music plays. Either way the anchor is another
    // from one cell to the next, and the band has not stopped sounding. The level was kept in
    // dB against the anchor and went on from the old number: a band 30 dB under full scale
    // was read 30 dB too low when its program arrived and played at the gain for something
    // that quiet, up to 9.6 dB wrong, until the level had found its way again: more than
    // 0.5 dB wrong for 0.4 s in the low band (15 ms in the top one), and for 0.6 s where a
    // higher match replaced a lower.
    //
    // Wanted: from the very cell at which the anchor changes, the gain computer reads the
    // level and the contrast, and so gives the gain, of one that had that anchor all along.
    const auto& plan = planCase();

    struct Arrival
    {
        const char* name;
        float before;           // the anchor until then, in dB against the one that arrives
        bool againstFullScale;  // or the 0 dBFS of a program as it is made
        float lowerBy;          // the whole programme this much lower, in dB
    };

    // The second is the band that stands more than 40 dB under full scale, under the low end
    // of the curve against 0 dBFS: what was kept against the old anchor does not say where.
    const std::array<Arrival, 4> arrivals { { { "a program arrives", 0.0f, true, 0.0f },
                                              { "a program arrives for a quiet mix", 0.0f, true, 40.0f },
                                              { "a new match 9 dB lower replaces the old", 9.0f, false, 0.0f },
                                              { "a new match 9 dB higher replaces the old", -9.0f, false, 0.0f } } };

    for (const auto& arrival : arrivals)
    {
        double worstLevel = 0.0, worstContrast = 0.0, worstGain = 0.0, least = 0.0;

        for (int b = 0; b < numBands; ++b)
        {
            const auto band = static_cast<size_t> (b);

            for (const auto tree : { false, true })
            {
                const auto& series = tree ? plan.match.mineTree : plan.match.mineFir;
                const auto split = tree ? size_t { 1 } : size_t { 0 };
                auto program = plan.match.solution.bands[band].program;
                program.anchorDb[split] -= arrival.lowerBy;
                const auto scale = static_cast<float> (std::pow (10.0, -0.1 * static_cast<double> (arrival.lowerBy)));
                const auto before = arrival.againstFullScale ? BandProgram().anchorDb[split] : program.anchorDb[split] + arrival.before;
                const auto arrives = static_cast<size_t> (std::lround (10.3 * series.cellRate));

                BandDynamics late, allAlong;
                late.prepareForCells (series.cellRate, b);
                allAlong.prepareForCells (series.cellRate, b);
                least = std::min (least, static_cast<double> (program.anchorDb[split]));

                for (size_t k = 0; k < series.up[band].size(); ++k)
                {
                    const auto up = scale * series.up[band][k], down = scale * series.down[band][k];
                    late.listen (up, down, k < arrives ? before : program.anchorDb[split]);
                    allAlong.listen (up, down, program.anchorDb[split]);

                    if (k >= arrives)
                    {
                        worstLevel = std::max (worstLevel, std::abs (static_cast<double> (late.getLevelDb()) - static_cast<double> (allAlong.getLevelDb())));
                        worstContrast = std::max (worstContrast, std::abs (static_cast<double> (late.getContrastDb()) - static_cast<double> (allAlong.getContrastDb())));
                        worstGain = std::max (worstGain, std::abs (static_cast<double> (BandDynamics::gainFor (late.getLevelDb(), late.getContrastDb(), program, 1.0f, tree))
                                                                   - static_cast<double> (BandDynamics::gainFor (allAlong.getLevelDb(), allAlong.getContrastDb(), program, 1.0f, tree))));
                    }
                }
            }
        }

        std::printf ("    %s (the lowest anchor %.1f dBFS): from that cell on the level is %.6f dB off one that had the anchor all along, the contrast %.6f dB, the gain %.6f dB\n",
                     arrival.name, least, worstLevel, worstContrast, worstGain);
        CHECK_MSG (worstLevel <= 1.0e-3 && worstContrast <= 1.0e-3 && worstGain <= 1.0e-3,
                   arrival.name << ": the level is " << worstLevel << " dB off one that had the anchor all along, the contrast " << worstContrast << " dB and the gain " << worstGain << " dB");
    }
}

PROREF_TEST (aBandKeepsItsPowerWhenTheProgramHasAlwaysBeenPlaying)
{
    // The solver is given a capture and nothing else, and the plug-in's gain computers have
    // been running long before it. A solver that started its own from nothing balanced the
    // make-up for a start that is never played: played warm, a band then stood up to 0.57 dB
    // off its power on 12 s, 0.46 on 20 s and 0.11 on 60 s (42 solves; the plan allows 0.2).
    //
    // Here the capture is 10.5, 12, 20 or 60 s out of 80 s of programme, and the solver is
    // given those alone. Not at one place: a capture is taken wherever the MATCH key happens
    // to be pressed, so one is taken every 3.4 s along the programme, and at its very end. At
    // each, the band's power over the capture is measured in both splits and at every tenth
    // of the Amount, with the gain computer come to the capture in three ways.
    //
    // Warmed for the capture as such (its own beginning, heard backwards). This is what a
    // solver can answer for, and the plan's number stands: 0.1 dB, at every place.
    //
    // And two ways that no solver can know from the capture alone: with the 20 s that really
    // came before it heard as well, and with the capture played round and round. What the
    // capture's first second is played at then hangs on the level before it began, by up to
    // the 6 dB that stage 2 can give; on a programme whose level steps by up to 24 dB every
    // 0.3 to 1.2 s that is up to 0.9 dB of a band's power over 10.5 s with the exponent at
    // its limit, and less the longer the capture is. Wanted there too: 0.1 dB. It is not met,
    // and no limit below says it is: each is the most that was measured at these places (and
    // over 12 programmes, a capture every 1.7 s: see the notes of step 2b), so that it cannot
    // get worse unseen. What is measured is printed, with the number of places over 0.1 dB.
    struct Case
    {
        const char* name;
        int kind;
        std::uint32_t seed;
        std::array<double, 4> withThePast, roundAndRound;       // the most, in dB, for each length of capture
    };

    constexpr std::array<double, 4> lengths { 10.5, 12.0, 20.0, 60.0 };
    constexpr double all = 80.0, heardAhead = 20.0, firstPlace = 25.1, betweenPlaces = 6.8, wanted = 0.1;

    // As built, the most at these places (0.1 where that is met). The two programmes of bursts
    // meet it everywhere. The plan's programme against its own compressor misses it on 10.5
    // and 12 s (0.118 and 0.239 dB with the 20 s before; 0.181 and 0.237 round and round) and
    // meets it from 20 s. Against bursts of 18 dB, where every exponent stands at its limit,
    // it misses it up to 20 s: 0.910, 0.864 and 0.346 dB with the 20 s before, and 1.228,
    // 0.967 and 0.200 dB round and round. On 60 s every case meets it.
    const std::array<Case, 4> cases { {
        { "bursts of 6 dB against bursts of 18 dB", 0, 1, { 0.1, 0.1, 0.1, 0.1 }, { 0.1, 0.1, 0.1, 0.1 } },
        { "bursts of 18 dB against bursts of 6 dB", 1, 1, { 0.1, 0.1, 0.1, 0.1 }, { 0.1, 0.1, 0.1, 0.1 } },
        { "the plan's programme against its compressor", 2, 11, { 0.13, 0.26, 0.1, 0.1 }, { 0.20, 0.26, 0.1, 0.1 } },
        { "the plan's programme against bursts of 18 dB", 3, 11, { 1.0, 0.95, 0.38, 0.1 }, { 1.35, 1.06, 0.22, 0.1 } } } };

    // Every tenth of the Amount where the capture is the programme's end, half and all of it elsewhere.
    const std::vector<int> everyTenth { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 }, halfAndAll { 5, 10 };

    for (const auto& c : cases)
    {
        const auto reference = measureReference (seriesOf (c.kind == 0 || c.kind == 3 ? dynamic::bursts (30.0, 41, 18.0)
                                                           : c.kind == 1 ? dynamic::bursts (30.0, 41, 6.0)
                                                                         : dynamic::knownCompressor (dynamic::dynamicProgram (40.0, 11), 3.0), SeriesWriter::Split::fir));
        const auto mine = c.kind == 0 ? dynamic::bursts (all, c.seed, 6.0) : c.kind == 1 ? dynamic::bursts (all, c.seed, 18.0) : dynamic::dynamicProgram (all, c.seed);
        const auto wholeFir = seriesOf (mine, SeriesWriter::Split::fir), wholeTree = seriesOf (mine, SeriesWriter::Split::tree);
        const auto ahead = static_cast<size_t> (std::lround (heardAhead * wholeFir.cellRate));

        for (size_t l = 0; l < lengths.size(); ++l)
        {
            const auto seconds = lengths[l];
            const auto count = static_cast<size_t> (std::lround (seconds * wholeFir.cellRate)), last = wholeFir.up[0].size() - count;

            std::vector<size_t> places;

            for (auto from = firstPlace; from + seconds <= all; from += betweenPlaces)
                places.push_back (std::min (last, static_cast<size_t> (std::lround (from * wholeFir.cellRate))));

            if (places.empty() || places.back() != last)
                places.push_back (last);

            Kept worst;
            int pastOver = 0, roundOver = 0;

            for (const auto first : places)
            {
                const auto kept = keptOver (wholeFir, wholeTree, first, count, ahead, reference, first == last ? everyTenth : halfAndAll);
                const auto from = static_cast<double> (first) / wholeFir.cellRate;

                // The cases are what they say: all but the third have exponents at a limit.
                CHECK (kept.solved);
                CHECK (c.kind == 2 || kept.atALimit >= 2);

                CHECK_MSG (kept.warmed <= wanted, c.name << ", " << seconds << " s from " << from << " s: played warm, a band's power changes by " << kept.warmed << " dB (limit " << wanted << ")");
                CHECK_MSG (kept.withThePast <= c.withThePast[l], c.name << ", " << seconds << " s from " << from << " s: a band's power changes by " << kept.withThePast
                                                                        << " dB when the 20 s before were heard too (held at " << c.withThePast[l] << "; wanted " << wanted << ")");
                CHECK_MSG (kept.roundAndRound <= c.roundAndRound[l], c.name << ", " << seconds << " s from " << from << " s: a band's power changes by " << kept.roundAndRound
                                                                            << " dB when the capture is played round and round (held at " << c.roundAndRound[l] << "; wanted " << wanted << ")");

                worst.warmed = std::max (worst.warmed, kept.warmed);
                worst.withThePast = std::max (worst.withThePast, kept.withThePast);
                worst.roundAndRound = std::max (worst.roundAndRound, kept.roundAndRound);
                pastOver += kept.withThePast > wanted ? 1 : 0;
                roundOver += kept.roundAndRound > wanted ? 1 : 0;
            }

            std::printf ("    %s, %.1f s, %d captures: a band's power changes by %.3f dB at the most played warm (limit %.1f), by %.3f dB with the 20 s before heard too (over %.1f at %d of them; held at %.2f) and by %.3f dB played round and round (over %.1f at %d; held at %.2f)\n",
                         c.name, seconds, static_cast<int> (places.size()), worst.warmed, wanted, worst.withThePast, wanted, pastOver, c.withThePast[l], worst.roundAndRound, wanted, roundOver, c.roundAndRound[l]);
        }

        // The three ways are measured from one hearing of the capture each, for all the tenths
        // of the Amount. Held here against advance() itself, cell by cell, as the audio thread
        // calls it: the same to the last bit, since advance() is listen() and then gainFor().
        if (c.kind >= 2)
        {
            const auto count = static_cast<size_t> (std::lround (lengths[0] * wholeFir.cellRate)), first = wholeFir.up[0].size() - count;
            const auto solution = solveDynamics (stretchOf (wholeFir, first, count), stretchOf (wholeTree, first, count), reference, nullptr);

            for (int b = 0; b < numBands; ++b)
                for (const auto past : { Past::ownBeginning, Past::cellsAhead, Past::roundAndRound })
                {
                    const auto& program = solution.bands[static_cast<size_t> (b)].program;
                    const auto tree = b % 2 == 1;
                    const auto& series = tree ? wholeTree : wholeFir;
                    const auto heard = listenedTo (series, first, count, past, ahead, b, program.anchorDb[tree ? 1 : 0]);
                    CHECK_NEAR (powerChange (series, first, heard, b, program, 0.7f, tree), powerChangeByAdvance (series, first, count, past, ahead, b, program, 0.7f, tree), 1.0e-12);
                }
        }
    }
}

PROREF_TEST (onlyBandsWithContrastOfTheirOwnGetAnExponent)
{
    // An exponent scales the sudden moves a band has. One that only stays as it is has next
    // to none, and the reference's contrast over next to none was a large number that sent
    // the exponent to its limit (1.4 and 2), where it made the grain of noise louder. Now an
    // exponent is solved only where a band has contrast of its own, on both sides, and under
    // that it is exactly 1.
    struct Mine
    {
        LevelSeries fir, tree;
    };

    const auto heard = [] (const signals::Stereo& signal, double sampleRate = rate)
    {
        return Mine { seriesOf (signal, SeriesWriter::Split::fir, sampleRate), seriesOf (signal, SeriesWriter::Split::tree, sampleRate) };
    };

    const auto asReference = [] (const signals::Stereo& signal)
    {
        return measureReference (seriesOf (signal, SeriesWriter::Split::fir));
    };

    const auto exponents = [] (const DynamicsSolution& solution)
    {
        std::array<float, numBands> all {};

        for (size_t b = 0; b < numBands; ++b)
            all[b] = solution.bands[b].program.exponent;

        return all;
    };

    const auto print = [] (const char* name, const std::array<float, numBands>& e)
    {
        std::printf ("    %s: exponents %.3f, %.3f, %.3f, %.3f\n", name, static_cast<double> (e[0]), static_cast<double> (e[1]), static_cast<double> (e[2]), static_cast<double> (e[3]));
    };

    const auto hits = asReference (dynamic::bursts (30.0, 41, 18.0));           // a reference with contrast in plenty
    const auto steadyNoise = measure::programNoise (static_cast<int> (30.0 * rate), 9);

    // Under the floor on my side: steady noise, the same with bursts of only 1 dB, and a held
    // note over noise. Each against a reference full of hits: no exponent at all.
    auto note = dynamic::sawtooth (55.0, 14.0);
    dynamic::addNoiseUnder (note, 12.0, 5);

    const std::array<std::pair<const char*, signals::Stereo>, 3> steady { { { "steady noise against hits", steadyNoise },
                                                                            { "bursts of 1 dB against hits", dynamic::bursts (30.0, 5, 1.0) },
                                                                            { "a held note over noise against hits", note } } };

    for (const auto& [name, signal] : steady)
    {
        const auto mine = heard (signal);
        const auto solution = solveDynamics (mine.fir, mine.tree, hits, nullptr);
        CHECK (solution.valid);
        const auto e = exponents (solution);
        print (name, e);

        for (size_t b = 0; b < numBands; ++b)
        {
            CHECK (! solution.bands[b].thin);
            CHECK_MSG (sameBits (e[b], 1.0f), name << ", band " << b + 1 << ": exponent " << e[b] << " for a band with no contrast of its own");
        }
    }

    // Steady noise reads the most contrast when both channels carry the same, as everything
    // low in a mix does, and the more the narrower the band and the shorter the capture: one
    // channel's worth of noise has the most grain. Pink noise reads up to 0.49 in the low
    // band and noise that falls 6 dB an octave up to 0.27 in the second, where the floors
    // stood at 0.42 and 0.24 before the review of step 2b: such noise was given an exponent.
    // These are the seeds that read the most of 40 for each colour, on the shortest capture
    // that is solved at all and at both families of rates.
    struct Same
    {
        const char* name;
        int dbAnOctave;
        std::uint32_t seed;
        double sampleRate;
    };

    const std::array<Same, 7> sames { { { "pink noise", 3, 505, 48000.0 }, { "pink noise at 44.1 kHz", 3, 505, 44100.0 }, { "pink noise", 3, 522, 48000.0 },
                                        { "brown noise", 6, 505, 48000.0 }, { "brown noise", 6, 536, 48000.0 }, { "brown noise at 44.1 kHz", 6, 522, 44100.0 },
                                        { "white noise", 0, 519, 48000.0 } } };
    std::array<double, numBands> mostContrast {};

    for (const auto& same : sames)
    {
        const auto mine = heard (dynamic::noiseInBothChannels (same.dbAnOctave, 10.5, same.seed, same.sampleRate), same.sampleRate);
        const auto contrasts = measureReference (mine.fir);
        const auto solution = solveDynamics (mine.fir, mine.tree, hits, nullptr);
        CHECK (solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            mostContrast[b] = std::max (mostContrast[b], static_cast<double> (contrasts.bands[b].contrast));
            CHECK (! solution.bands[b].thin);
            CHECK_MSG (sameBits (solution.bands[b].program.exponent, 1.0f), same.name << " in both channels alike (seed " << same.seed << "), band " << b + 1 << ": exponent "
                                                                              << solution.bands[b].program.exponent << " for steady noise, whose contrast reads " << contrasts.bands[b].contrast);
        }
    }

    std::printf ("    steady noise, both channels alike (7 of them): contrast up to %.3f, %.3f, %.3f, %.3f, and every exponent exactly 1\n", mostContrast[0], mostContrast[1], mostContrast[2], mostContrast[3]);

    // And they are the noise that is meant: over where the two lower floors stood.
    CHECK_GREATER (mostContrast[0], 0.45);
    CHECK_GREATER (mostContrast[1], 0.25);

    // Over the floor: bursts of 8 dB against the same reference are given all the exponent
    // there is to give, in every band. Between the two it comes in by degrees and not at one
    // step, and each band is held at a place of its own in between: bursts of 6 dB in the low
    // band, of 3 dB in the second, of 2 dB in the upper two. (The low band is narrow, so its
    // noise reads the most and its floor stands the highest: bursts of 6 dB, which had all of
    // the exponent in every band before the review of step 2b, now have a third of it there.)
    const std::array<double, 4> heights { 2.0, 3.0, 6.0, 8.0 };
    std::array<std::array<float, numBands>, 4> forBursts {};

    for (size_t i = 0; i < heights.size(); ++i)
    {
        const auto mine = heard (dynamic::bursts (30.0, 5, heights[i]));
        forBursts[i] = exponents (solveDynamics (mine.fir, mine.tree, hits, nullptr));
        std::printf ("    bursts of %.0f dB against hits: exponents %.3f, %.3f, %.3f, %.3f\n", heights[i], static_cast<double> (forBursts[i][0]), static_cast<double> (forBursts[i][1]),
                     static_cast<double> (forBursts[i][2]), static_cast<double> (forBursts[i][3]));
    }

    constexpr std::array<size_t, numBands> partWayAt { 2, 1, 0, 0 };                    // which height stands part of the way in, for each band
    constexpr std::array<float, numBands> partWay { 1.125f, 1.268f, 1.393f, 1.523f };   // as built

    for (size_t b = 0; b < numBands; ++b)
    {
        const auto full = forBursts[3][b], some = forBursts[partWayAt[b]][b];
        CHECK_MSG (full >= DynamicsLayout::exponentMax (static_cast<int> (b)) - 0.05f, "band " << b + 1 << ": exponent " << full << " for bursts of 8 dB against bursts of 18 dB");
        CHECK_MSG (std::abs (some - partWay[b]) <= 0.05f, "band " << b + 1 << ": exponent " << some << " for bursts of " << heights[partWayAt[b]] << " dB (as built " << partWay[b]
                                                             << ": part of the way from 1 to " << full << ")");

        // A reference with more contrast than mine never gives an exponent under 1.
        for (size_t i = 0; i < heights.size(); ++i)
            CHECK (forBursts[i][b] >= 1.0f);
    }

    // The same rule for the reference. Mine has bursts of 12 dB; a reference that only stays
    // as it is says nothing about how hits should stand, and mine are left as they are (they
    // were pressed flat before, to an exponent of 0.5). A reference with lower bursts still
    // gets its exponent under 1: all the way for bursts of 8 dB, and part of the way where
    // the reference stands between its own floor and what counts in full.
    const auto mine = heard (dynamic::bursts (30.0, 5, 12.0));
    const auto against = [&] (const signals::Stereo& reference) { return exponents (solveDynamics (mine.fir, mine.tree, asReference (reference), nullptr)); };
    const auto againstNoise = against (steadyNoise);
    const auto againstSame = against (dynamic::noiseInBothChannels (3, 10.5, 505));
    std::array<std::array<float, numBands>, 5> againstBursts {};
    const std::array<double, 5> referenceHeights { 1.0, 2.0, 3.0, 6.0, 8.0 };
    print ("bursts of 12 dB against steady noise", againstNoise);
    print ("bursts of 12 dB against pink noise in both channels alike", againstSame);

    for (size_t i = 0; i < referenceHeights.size(); ++i)
    {
        againstBursts[i] = against (dynamic::bursts (30.0, 41, referenceHeights[i]));
        std::printf ("    bursts of 12 dB against bursts of %.0f dB: exponents %.3f, %.3f, %.3f, %.3f\n", referenceHeights[i], static_cast<double> (againstBursts[i][0]),
                     static_cast<double> (againstBursts[i][1]), static_cast<double> (againstBursts[i][2]), static_cast<double> (againstBursts[i][3]));
    }

    constexpr std::array<size_t, numBands> referencePartWayAt { 3, 2, 1, 1 };
    constexpr std::array<float, numBands> referencePartWay { 0.812f, 0.856f, 0.797f, 0.736f };      // as built

    for (size_t b = 0; b < numBands; ++b)
    {
        CHECK_MSG (sameBits (againstNoise[b], 1.0f), "band " << b + 1 << ": exponent " << againstNoise[b] << " against a reference of steady noise");
        CHECK_MSG (sameBits (againstSame[b], 1.0f), "band " << b + 1 << ": exponent " << againstSame[b] << " against a reference of steady noise in both channels alike");
        CHECK_MSG (sameBits (againstBursts[0][b], 1.0f), "band " << b + 1 << ": exponent " << againstBursts[0][b] << " against a reference with bursts of 1 dB");

        const auto full = againstBursts[4][b], some = againstBursts[referencePartWayAt[b]][b];
        CHECK_MSG (full <= DynamicsLayout::exponentMin (static_cast<int> (b)) + 0.05f, "band " << b + 1 << ": exponent " << full << " against a reference with bursts of 8 dB");
        CHECK_MSG (std::abs (some - referencePartWay[b]) <= 0.05f, "band " << b + 1 << ": exponent " << some << " against a reference with bursts of " << referenceHeights[referencePartWayAt[b]]
                                                                      << " dB (as built " << referencePartWay[b] << ": part of the way from 1 to " << full << ")");

        // Nor one with less an exponent over 1.
        for (size_t i = 0; i < referenceHeights.size(); ++i)
            CHECK (againstBursts[i][b] <= 1.0f);
    }

    // What the floor cannot tell from hits: notes that are held together. Their beating is a
    // level that comes and goes, and reads as much contrast as soft hits do: a pad of nine
    // detuned sawtooths 0.65 in the low band, a triad of three sung notes 0.36 in the third.
    // Wanted: an exponent of exactly 1 for both, as for all that only stays as it is. That is
    // not met, and cannot be by a floor: the song of the listening clips reads 0.62 and 0.38
    // in those bands, and twelve other measures of a band's level told the two apart no
    // better (the notes of step 2b). Held at what was built, so that it cannot get worse
    // unseen; the pad's low band and the triad's third stand at or near their band's limit.
    const auto pad = dynamic::together ({ dynamic::sawtooth (110.0 * std::pow (2.0, -7.0 / 1200.0), 14.0, 0.25 / 9.0), dynamic::sawtooth (110.0, 14.0, 0.25 / 9.0),
                                          dynamic::sawtooth (110.0 * std::pow (2.0, 6.0 / 1200.0), 14.0, 0.25 / 9.0),
                                          dynamic::sawtooth (130.81 * std::pow (2.0, -7.0 / 1200.0), 14.0, 0.25 / 9.0), dynamic::sawtooth (130.81, 14.0, 0.25 / 9.0),
                                          dynamic::sawtooth (130.81 * std::pow (2.0, 6.0 / 1200.0), 14.0, 0.25 / 9.0),
                                          dynamic::sawtooth (164.81 * std::pow (2.0, -7.0 / 1200.0), 14.0, 0.25 / 9.0), dynamic::sawtooth (164.81, 14.0, 0.25 / 9.0),
                                          dynamic::sawtooth (164.81 * std::pow (2.0, 6.0 / 1200.0), 14.0, 0.25 / 9.0) });
    const auto triad = dynamic::together ({ dynamic::voice (130.81, 14.0, 0.25 / 3.0), dynamic::voice (164.81, 14.0, 0.25 / 3.0), dynamic::voice (196.0, 14.0, 0.25 / 3.0) });

    struct Together
    {
        const char* name;
        const signals::Stereo* signal;
        std::array<float, numBands> asBuilt;
    };

    const std::array<Together, 2> held { { { "a pad of nine sawtooths", &pad, { 1.354f, 1.106f, 1.138f, 1.017f } },
                                           { "a triad of three voices", &triad, { 1.0f, 1.0f, 2.0f, 1.0f } } } };

    for (const auto& h : held)
    {
        const auto together = heard (*h.signal);
        const auto contrasts = measureReference (together.fir);
        const auto solution = solveDynamics (together.fir, together.tree, hits, nullptr);
        const auto e = exponents (solution);
        std::printf ("    %s against hits: exponents %.3f, %.3f, %.3f, %.3f (wanted 1 in every band; its contrast reads %.3f, %.3f, %.3f, %.3f)\n", h.name,
                     static_cast<double> (e[0]), static_cast<double> (e[1]), static_cast<double> (e[2]), static_cast<double> (e[3]),
                     static_cast<double> (contrasts.bands[0].contrast), static_cast<double> (contrasts.bands[1].contrast),
                     static_cast<double> (contrasts.bands[2].contrast), static_cast<double> (contrasts.bands[3].contrast));

        for (size_t b = 0; b < numBands; ++b)
            CHECK_MSG (e[b] >= 1.0f && e[b] <= std::min (h.asBuilt[b] + 0.05f, DynamicsLayout::exponentMax (static_cast<int> (b))),
                       h.name << ", band " << b + 1 << ": exponent " << e[b] << " for notes that are only held (as built " << h.asBuilt[b] << "; wanted 1)");
    }
}

PROREF_TEST (dynamicsAreMeasuredAlikeAtEveryRate)
{
    // The same 15 s at 96, 48 and 44.1 kHz. Times are in milliseconds and levels in decibels, so
    // a reference measured at one rate is the reference at another, and a match solved at one
    // rate is the match at another.
    const auto at96 = dynamic::steppedNoise (15.0, 6, 96000.0);
    const auto reference96 = measureReference (seriesOf (at96, SeriesWriter::Split::fir, 96000.0));
    CHECK (reference96.valid);

    for (const auto sampleRate : { 48000.0, 44100.0 })
    {
        const auto resampled = measure::resampled (at96, 96000.0, sampleRate);
        const auto fir = seriesOf (resampled, SeriesWriter::Split::fir, sampleRate);
        const auto reference = measureReference (fir);
        const auto solution = solveDynamics (fir, seriesOf (resampled, SeriesWriter::Split::tree, sampleRate), reference96, nullptr);
        CHECK (reference.valid && solution.valid);

        for (size_t b = 0; b < numBands; ++b)
        {
            // The same reference, whichever rate it was measured at.
            CHECK_NEAR (reference.bands[b].seconds, reference96.bands[b].seconds, 0.2);
            CHECK_MSG (std::abs (reference.bands[b].contrast - reference96.bands[b].contrast) <= 0.05f * reference96.bands[b].contrast,
                       "band " << b + 1 << ": contrast " << reference.bands[b].contrast << " at " << sampleRate << " Hz, " << reference96.bands[b].contrast << " at 96 kHz");

            // And nothing to solve between the two.
            const auto& band = solution.bands[b];
            CHECK_MSG (band.distanceBefore <= 0.25f, "band " << b + 1 << " at " << sampleRate << " Hz is " << band.distanceBefore << " dB from the same audio at 96 kHz");
            CHECK (! band.thin && isAtUnity (band.program));
            std::printf ("    %.0f Hz band %d: contrast %.3f (%.3f at 96 kHz), %.2f dB from the same audio at 96 kHz\n", sampleRate, static_cast<int> (b) + 1,
                  static_cast<double> (reference.bands[b].contrast), static_cast<double> (reference96.bands[b].contrast), static_cast<double> (band.distanceBefore));
        }
    }

    // That was the last test to use the plan's signal for seed 11.
    keptPlanCase().reset();
    keptPlanMixes().clear();
}
