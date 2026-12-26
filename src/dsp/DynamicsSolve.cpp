#include "DynamicsSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

namespace proref::dsp
{
namespace
{
    using Layout = DynamicsLayout;

    constexpr int numBands = BandLayout::numBands;
    constexpr int points = Layout::curvePoints;
    constexpr int lastPoint = points - 1;
    constexpr double stepDb = 0.5;                  // DynamicsLayout::curveStepDb
    constexpr double lowestDb = -40.0;              // DynamicsLayout::curveLowDb

    // How a band's levels are taken: windows of 50 ms, half a window apart.
    constexpr double windowSeconds = 0.05;

    // A window counts when it is over the first gate, and then when it is no more than 40 dB
    // under the mean of those that are: pauses, and tails dying away into them, say nothing
    // about how the music moves.
    //
    // The first gate goes with the signal: 50 dB under the mean power of its four bands
    // together. Which windows of the four together make that mean goes with the signal too:
    // those no more than 60 dB under its loud ones, which is the level that one window in a
    // hundred is over, and none at all if the loudest of them is under -70 dBFS (that is
    // nobody's music; the gate is then -70 dBFS, and nothing passes). So nothing here is
    // counted from full scale: the same music at another level, or the same reference bounced
    // lower, keeps the same windows in every band and is given the same match.
    //
    // It was a fixed -70 dBFS once, and a top band's curve moved by 6 dB between a mix and the
    // same 12 dB up. Then the mean was taken over the windows above -70 dBFS: right for music
    // that never stops, but a drum loop's dying tails fell under that one after the other as
    // it was turned down, and its curves still moved by 0.3 dB over 24 dB (1.4 dB for hats
    // alone). Then the 60 dB were counted from the one loudest window, and a single click, 50 ms
    // of a whole song, said which of its quiet passages were part of its level: 10 dB over a
    // song with a passage 45 dB under the rest, it moved the low end of a band's curve by
    // 8.75 dB more than a click had done before. One window in a hundred is half a second of
    // a minute: more than a click or two there (five clicks of 50 ms, or one burst of half a
    // second, move that level by 2 dB at the most), and less than the loud part of any music.
    // Of the shortest capture there is a match from, 10 to 12 s, it is four windows, and a
    // click of 50 ms reaches five: there one click can still move the level (by up to 4.4 dB
    // when it is 20 dB over the music's loudest window), and a second one sets it. For a mix
    // at -20 dBFS that never stops the gate is where it always was.
    constexpr double silenceGate = 1.0e-7;
    constexpr double underTheLoudest = 1.0e-6;
    constexpr size_t windowsForOneLouder = 100;
    constexpr double underAllBands = 1.0e-5;
    constexpr double relativeGate = 1.0e-4;

    // What a gain computer is given to hear before a stretch's first cell: this much of the
    // stretch's own beginning, backwards. Four of the slow follower's half seconds, and eight
    // of the longest release: what is left of having started from nothing is under 2 % of it.
    constexpr double warmUpSeconds = 2.0;

    // Two spreads of levels are compared from the 5th to the 95th hundredth.
    constexpr int firstHundredth = 5, lastHundredth = 95;

    // Under this distance, in dB, two bands move alike: there is nothing to solve.
    constexpr double closeEnoughDb = 0.25;

    // Stage 1's search.
    constexpr double wantedShare = 0.08;            // of the distance at the start: stop there
    constexpr int mostEvaluations = 32, mostSteps = 8;
    constexpr double firstStep = 0.5, smallestStep = 0.0625;
    constexpr double leastGain = 0.02;              // a step that wins less than this is the last
    constexpr int windowsForABin = 3, binsForAStep = 4;

    // Stage 2's search.
    constexpr int mostExponentEvaluations = 8;
    constexpr double exponentCloseEnough = 0.02;    // of the reference's contrast
    constexpr double smallestExponentStep = 1.0e-4;
    constexpr double deadZone = 0.10, deadZoneRamp = 0.10;

    // Stage 2 scales the sudden moves that are there. A band that only stays as it is (noise,
    // a held note) has next to none, and the reference's contrast over next to none is a large
    // number that says nothing: the exponent ran to its limit on it and made the grain of the
    // noise louder. So an exponent is solved only where a band has contrast of its own, on
    // both sides: under the first figure there is none, from the second it counts in full,
    // and in between it comes in by degrees.
    //
    // Where the figures stand, band by band, measured as a reference is (step 2b). Steady
    // noise reads the most when both channels carry the same, as a bass does: pink noise up to
    // 0.49 in the low band, noise that falls 6 dB an octave up to 0.27 in the second (white,
    // pink and brown, 40 seeds each, 10.5 and 30 s, at 48 and 44.1 kHz), and 0.13 and 0.04 in
    // the upper two. Held notes, alone or over noise, read no more than 0.08, and noise with
    // bursts of only 1 dB 0.35, 0.19, 0.13 and 0.11. Each floor stands a tenth or more over
    // the highest of these. Bursts of 6 dB read 0.58 to 0.65, the plan's programme 1.1 to 1.3
    // (0.59 to 0.82 once compressed 3:1), and the song of the listening clips 0.62, 0.47, 0.38
    // and 1.75 at the least. The low band is narrow, so its noise has the most grain of its
    // own and leaves the least room: bursts of 6 dB and the song's low band lie between its
    // two figures, and count in part.
    //
    // What the floor cannot tell from hits is the slow beating of notes that are held
    // together: a pad of detuned voices reads 0.65 in the low band, a held triad 0.36 in the
    // third, as much as music with hits in it does. No measure of the level alone tells the
    // two apart (twelve were tried), so such a band still gets an exponent.
    constexpr std::array<double, numBands> contrastFloor { 0.54, 0.30, 0.16, 0.12 };
    constexpr std::array<double, numBands> contrastInFull { 0.66, 0.46, 0.32, 0.30 };

    // The make-up: how often one tenth of the Amount is played again with its make-up in place.
    constexpr int mostMakeUpTries = 8;

    // What is saved, and so what is solved with: hundredths of a decibel and thousandths.
    constexpr double perDb = 100.0, perExponent = 1000.0;
    constexpr double makeUpLimitDb = static_cast<double> (Layout::makeUpLimitDb);
    constexpr double anchorLowDb = static_cast<double> (Layout::anchorMinDb), anchorHighDb = static_cast<double> (Layout::anchorMaxDb);
    constexpr double distanceLimitDb = 60.0;
    constexpr double quantileLowDb = -80.0, quantileHighDb = 40.0;
    constexpr double contrastLimit = 10.0;
    constexpr double secondsLimit = 3276.7;         // the most a saved reference can say

    constexpr double decibelsPerNeper = 4.342944819032518;      // 10 / ln (10)

    double rounded (double value, double perUnit) noexcept
    {
        return std::round (value * perUnit) / perUnit;
    }

    double decibels (double power) noexcept
    {
        return 10.0 * std::log10 (std::max (power, 1.0e-30));
    }

    double levelAt (int point) noexcept
    {
        return lowestDb + stepDb * point;
    }

    /** The point of a curve that lies nearest to a level. */
    int pointNearest (double levelDb) noexcept
    {
        return std::clamp (static_cast<int> (std::lround ((levelDb - lowestDb) / stepDb)), 0, lastPoint);
    }

    /** A distance as it is saved: in hundredths of a decibel, and no more than a saved one can say. */
    double savedDistance (double distanceDb) noexcept
    {
        return rounded (std::min (distanceDb, distanceLimitDb), perDb);
    }

    //==============================================================================
    /** One band of a series, measured: which of its windows count, and how their levels are spread. */
    struct Measured
    {
        int window = 0, hop = 0;                    // in cells
        std::vector<int> starts;                    // the first cell of each window that counts
        std::vector<char> counted;                  // for each cell: is it in a window that counts?
        size_t tailFrom = 0;                        // the cells from here on sound too (see powerThatSounds)
        std::vector<double> levels;                 // of those windows, in dB against the mean, lowest first
        double mean = 0.0;                          // their mean power
        double anchorDb = anchorLowDb;              // the same in dB, as it is saved
        double seconds = 0.0;
        bool thin = true;
    };

    /** The running total of a band's cell powers: the power of cells a to b is total[b] - total[a]. */
    void runningTotal (const std::vector<float>& up, const std::vector<float>& down, std::vector<double>& total)
    {
        const auto cells = std::min (up.size(), down.size());
        total.resize (cells + 1);
        total[0] = 0.0;

        // A cell's two sums together are its mean power.
        for (size_t k = 0; k < cells; ++k)
            total[k + 1] = total[k] + static_cast<double> (up[k]) + static_cast<double> (down[k]);
    }

    /** The windows of a series, in cells: how long one is, and how far the next begins after it. */
    int windowCells (double cellRate) noexcept
    {
        return std::max (2, static_cast<int> (std::lround (windowSeconds * cellRate)));
    }

    /** The first gate for one side, my mix or a reference: 50 dB under the level of its four
        bands together, which is the mean power of their windows no more than 60 dB under the
        level that one window in a hundred is over (see above). Every band of that side is
        measured with it, through either split.
    */
    double firstGateOf (const LevelSeries& series)
    {
        auto cells = series.up[0].size();

        for (size_t b = 0; b < series.up.size(); ++b)
            cells = std::min (cells, std::min (series.up[b].size(), series.down[b].size()));

        // The running total of all four bands' cell powers.
        std::vector<double> total (cells + 1, 0.0);

        for (size_t k = 0; k < cells; ++k)
        {
            double power = 0.0;

            for (size_t b = 0; b < series.up.size(); ++b)
                power += static_cast<double> (series.up[b][k]) + static_cast<double> (series.down[b][k]);

            total[k + 1] = total[k] + power;
        }

        const auto window = static_cast<size_t> (windowCells (series.cellRate));
        const auto hop = window / 2;

        // Every window's power, and the loudest of them. A cell that is not a number, or one
        // without end, leaves the running total so for all the windows after it: those are
        // nobody's level, and they are not ranked (not a number has no place in an order).
        std::vector<double> powers;
        powers.reserve (cells >= window ? (cells - window) / hop + 1 : 0);
        double loudest = 0.0;

        for (size_t start = 0; start + window <= cells; start += hop)
        {
            const auto power = (total[start + window] - total[start]) / static_cast<double> (window);
            loudest = std::max (loudest, power);

            if (std::isfinite (power))
                powers.push_back (power);
        }

        // The level that one window in a hundred is over: in a minute a click or two are
        // among the hundredth, the music's loud part is not (in ten seconds the hundredth is
        // four windows, and one click can reach past it). With fewer than a hundred windows
        // it is the loudest one. So it is when the hundredth lies at nothing (a file that is
        // digital silence but for a hundredth of it): the floor would be nothing too, and
        // windows of exact zeros would count as the signal's level.
        auto high = loudest;

        if (! powers.empty())
        {
            const auto ranked = powers.begin() + static_cast<std::ptrdiff_t> (powers.size() - 1 - powers.size() / windowsForOneLouder);
            std::nth_element (powers.begin(), ranked, powers.end());

            if (*ranked > 0.0)
                high = *ranked;
        }

        // Which windows make the signal's level goes by the signal too: those no more than
        // 60 dB under that. If even the loudest of all is under -70 dBFS, none does. They are
        // added up as they come in time, not as the ranking has left them: that order is
        // another one with every library, and the last digits of the sum would go with it.
        const auto floor = loudest >= silenceGate ? underTheLoudest * high : std::numeric_limits<double>::infinity();
        double sum = 0.0;
        size_t count = 0;

        for (size_t start = 0; start + window <= cells; start += hop)
        {
            const auto power = (total[start + window] - total[start]) / static_cast<double> (window);

            if (power >= floor)
            {
                sum += power;
                ++count;
            }
        }

        // With nothing over -70 dBFS no band has a window that is: nothing passes.
        return count > 0 ? underAllBands * sum / static_cast<double> (count) : silenceGate;
    }

    Measured measure (const std::vector<float>& up, const std::vector<float>& down, double cellRate, double firstGate)
    {
        Measured m;
        m.window = windowCells (cellRate);
        m.hop = m.window / 2;

        std::vector<double> total;
        runningTotal (up, down, total);
        const auto cells = static_cast<int> (total.size()) - 1;
        m.counted.assign (static_cast<size_t> (cells), 0);
        m.tailFrom = static_cast<size_t> (cells);

        std::vector<int> starts;
        std::vector<double> powers;

        for (int start = 0; start + m.window <= cells; start += m.hop)
        {
            const auto power = (total[static_cast<size_t> (start + m.window)] - total[static_cast<size_t> (start)]) / m.window;

            if (power >= firstGate)
            {
                starts.push_back (start);
                powers.push_back (power);
            }
        }

        if (powers.empty())
            return m;

        // Against the mean of what passed the first gate, and then the mean once more: of what
        // passed both.
        const auto gate = relativeGate * std::accumulate (powers.begin(), powers.end(), 0.0) / static_cast<double> (powers.size());
        double sum = 0.0;

        for (size_t i = 0; i < powers.size(); ++i)
        {
            if (powers[i] >= gate)
            {
                m.starts.push_back (starts[i]);
                m.levels.push_back (powers[i]);
                sum += powers[i];
            }
        }

        if (m.starts.empty())
            return m;

        m.mean = sum / static_cast<double> (m.starts.size());
        m.anchorDb = std::clamp (rounded (decibels (m.mean), perDb), anchorLowDb, anchorHighDb);

        for (auto& level : m.levels)
            level = decibels (level / m.mean);

        std::sort (m.levels.begin(), m.levels.end());

        for (const auto start : m.starts)
            std::fill_n (m.counted.begin() + start, m.window, char { 1 });

        // Past the last window of all there are a few cells left, too few for a window of their
        // own: no window says whether they count. They go with that last window.
        if (m.starts.back() + m.hop + m.window > cells)
            m.tailFrom = static_cast<size_t> (m.starts.back() + m.window);

        m.seconds = static_cast<double> (m.starts.size()) * m.hop / cellRate;

        // Enough to go on is as many windows as ten seconds of unbroken sound hold. (Not ten
        // seconds as counted above: there every window stands for the half of itself that the
        // next one does not cover, the last one too, so ten seconds of sound come to a little
        // under ten and would be turned away.)
        const auto hops = std::floor ((dynamicsMinimumSeconds * cellRate - m.window) / m.hop);
        m.thin = m.starts.size() < static_cast<size_t> (std::max (0.0, hops)) + 1;
        return m;
    }

    /** The level that a part `u` of the windows stays under: a straight line between neighbours. */
    double quantile (const std::vector<double>& sorted, double u) noexcept
    {
        const auto position = std::clamp (u, 0.0, 1.0) * static_cast<double> (sorted.size() - 1);
        const auto index = std::min (static_cast<size_t> (position), sorted.size() - 1);
        const auto next = std::min (index + 1, sorted.size() - 1);
        return sorted[index] + (position - static_cast<double> (index)) * (sorted[next] - sorted[index]);
    }

    /** The other way round: the part of the windows that stays at or under a level. What
        quantile() gives for that part is the level again.
    */
    double partAtOrUnder (const std::vector<double>& sorted, double level) noexcept
    {
        if (level <= sorted.front())
            return 0.0;

        if (level >= sorted.back())
            return 1.0;

        // sorted[index] <= level < sorted[index + 1]
        const auto index = static_cast<size_t> (std::upper_bound (sorted.begin(), sorted.end(), level) - sorted.begin()) - 1;
        const auto along = (level - sorted[index]) / (sorted[index + 1] - sorted[index]);
        return (static_cast<double> (index) + along) / static_cast<double> (sorted.size() - 1);
    }

    /** The same of a reference, from its table. */
    double quantile (const ReferenceDynamics::Band& reference, double u) noexcept
    {
        constexpr int last = ReferenceDynamics::quantilePoints - 1;
        const auto position = std::clamp (u, 0.0, 1.0) * last;
        const auto index = std::min (static_cast<int> (position), last - 1);
        const auto below = static_cast<double> (reference.quantile[static_cast<size_t> (index)]);
        const auto above = static_cast<double> (reference.quantile[static_cast<size_t> (index + 1)]);
        return below + (position - index) * (above - below);
    }

    /** How far a spread of levels is from the reference's, in dB: the root of the mean square
        of the differences at every hundredth from the 5th to the 95th.
    */
    double distance (const std::vector<double>& sorted, const ReferenceDynamics::Band& reference) noexcept
    {
        double squares = 0.0;

        for (int h = firstHundredth; h <= lastHundredth; ++h)
        {
            const auto u = h / 100.0;
            const auto difference = quantile (sorted, u) - quantile (reference, u);
            squares += difference * difference;
        }

        return std::sqrt (squares / (lastHundredth - firstHundredth + 1));
    }

    //==============================================================================
    /** What the gain computer makes of a band, cell by cell: the same whatever curve is tried
        on it afterwards, so it is listened to once.
    */
    struct Heard
    {
        std::vector<float> level, contrast;
        std::array<float, 2> levelBefore {}, contrastBefore {};     // of the two cells before the first: the end of the warming
        bool warmed = false;
    };

    /** Listens to a band the way the plug-in does: with a gain computer that has been running
        all along. The plug-in's is never new when a stretch begins, and one that started from
        nothing here would spend the first second or two of every stretch coming to its
        bearings, so that the make-up and the contrast were worked out for a start that is
        never played (on twelve seconds, with the exponent at a limit, a band then played up to
        0.6 dB off the power it was given).

        So before the first cell it is given the stretch's own first two seconds to hear,
        backwards: what came before is taken to have been like what comes first, and to have
        led up to it without a seam. (The stretch's end would do as well for the make-up, but
        a stretch that ends loud and begins quiet would then begin with a drop that is not in
        the music, and that one drop would be read as contrast.) Only the cells that count are
        heard, so that a stretch that begins with a pause is warmed with sound like any other.
        Both sides are listened to this way, and so is everything that is played and listened
        to again. A stretch with nothing in it that counts is started as the gain computer
        starts by itself.
    */
    void listenTo (const std::vector<float>& up, const std::vector<float>& down, const std::vector<char>& counted,
                   double anchorDb, double cellRate, int band, Heard& heard)
    {
        const auto cells = std::min (up.size(), down.size());
        heard.level.resize (cells);
        heard.contrast.resize (cells);
        heard.levelBefore.fill (0.0f);
        heard.contrastBefore.fill (0.0f);

        BandDynamics dynamics;
        dynamics.prepareForCells (cellRate, band);

        // On from the beginning until two seconds of cells that count have been passed, and
        // back from there. A cell heard backwards has its two sums the other way round: what
        // rose through it falls.
        const auto within = std::min (cells, counted.size());
        const auto wanted = static_cast<size_t> (std::lround (warmUpSeconds * cellRate));
        size_t until = 0, found = 0;

        while (until < within && found < wanted)
            found += counted[until++] != 0 ? size_t { 1 } : size_t { 0 };

        for (auto k = until; k-- > 0;)
        {
            if (counted[k] != 0)
            {
                dynamics.listen (down[k], up[k], static_cast<float> (anchorDb));
                heard.levelBefore = { heard.levelBefore[1], dynamics.getLevelDb() };
                heard.contrastBefore = { heard.contrastBefore[1], dynamics.getContrastDb() };
            }
        }

        heard.warmed = found >= 2;

        for (size_t k = 0; k < cells; ++k)
        {
            dynamics.listen (up[k], down[k], static_cast<float> (anchorDb));
            heard.level[k] = dynamics.getLevelDb();
            heard.contrast[k] = dynamics.getContrastDb();
        }
    }

    /** How sudden a band's moves are: how much the fast follower over the slow one varies (the
        standard deviation of its natural logarithm), over the cells of the windows that count.
    */
    double contrastOf (const std::vector<float>& contrastDb, const std::vector<char>& counted) noexcept
    {
        double sum = 0.0, squares = 0.0;
        size_t count = 0;

        for (size_t k = 0; k < std::min (contrastDb.size(), counted.size()); ++k)
        {
            if (counted[k] != 0)
            {
                const auto c = static_cast<double> (contrastDb[k]);
                sum += c;
                squares += c * c;
                ++count;
            }
        }

        if (count == 0)
            return 0.0;

        const auto mean = sum / static_cast<double> (count);
        return std::sqrt (std::max (0.0, squares / static_cast<double> (count) - mean * mean)) / decibelsPerNeper;
    }

    /** How far a contrast counts as a band's own, 0 to 1. */
    double ownContrast (double contrast, int band) noexcept
    {
        const auto b = static_cast<size_t> (std::clamp (band, 0, numBands - 1));
        return std::clamp ((contrast - contrastFloor[b]) / (contrastInFull[b] - contrastFloor[b]), 0.0, 1.0);
    }

    /** What a band's cells are once a program has been played on them. As BandDynamics says:
        the gain from one cell is reached by a straight line across the next, so a cell is
        played at the mean of the two gains before it, near enough. The first two cells have
        theirs from the end of the warming: the program has been playing all along too.
    */
    void play (const std::vector<float>& up, const std::vector<float>& down, const Heard& heard,
               const BandProgram& program, float amount, bool tree,
               std::vector<float>& upOut, std::vector<float>& downOut)
    {
        const auto cells = heard.level.size();
        upOut.resize (cells);
        downOut.resize (cells);

        float before = 1.0f, twoBefore = 1.0f;      // the gains from the last cell and the one before it

        if (heard.warmed)
        {
            twoBefore = gainFromDb (BandDynamics::gainFor (heard.levelBefore[0], heard.contrastBefore[0], program, amount, tree));
            before = gainFromDb (BandDynamics::gainFor (heard.levelBefore[1], heard.contrastBefore[1], program, amount, tree));
        }

        for (size_t k = 0; k < cells; ++k)
        {
            const auto gain = 0.5f * (twoBefore + before);
            upOut[k] = up[k] * gain * gain;
            downOut[k] = down[k] * gain * gain;

            twoBefore = before;
            before = gainFromDb (BandDynamics::gainFor (heard.level[k], heard.contrast[k], program, amount, tree));
        }
    }

    /** The powers of the windows that count in `of`, read off other sums of the same cells. */
    void windowPowers (const std::vector<float>& up, const std::vector<float>& down, const Measured& of,
                       std::vector<double>& total, std::vector<double>& powers)
    {
        runningTotal (up, down, total);
        powers.resize (of.starts.size());

        for (size_t i = 0; i < of.starts.size(); ++i)
        {
            const auto start = static_cast<size_t> (of.starts[i]);
            powers[i] = (total[start + static_cast<size_t> (of.window)] - total[start]) / of.window;
        }
    }

    /** The power of all that sounds in a band, every cell taken once: the cells of the windows
        that count, and the few past the last window when that one counts. (The mean of the
        windows is not this: they overlap by half, so the first and the last 25 ms of every run
        of them weigh half as much as the rest, and what follows the last window nothing.)
    */
    double powerThatSounds (const std::vector<float>& up, const std::vector<float>& down, const Measured& of) noexcept
    {
        const auto cells = std::min (std::min (up.size(), down.size()), of.counted.size());
        double sum = 0.0;

        for (size_t k = 0; k < cells; ++k)
            if (of.counted[k] != 0 || k >= of.tailFrom)
                sum += static_cast<double> (up[k]) + static_cast<double> (down[k]);

        return sum;
    }

    double meanOf (const std::vector<double>& values) noexcept
    {
        return values.empty() ? 0.0 : std::accumulate (values.begin(), values.end(), 0.0) / static_cast<double> (values.size());
    }

    /** A curve smoothed along itself by a bell of that width in points; past its ends it is
        taken to carry on level.
    */
    LevelCurve smoothedAlong (const LevelCurve& values, double sigma, int reach) noexcept
    {
        LevelCurve result {};

        for (int i = 0; i < points; ++i)
        {
            double sum = 0.0, weights = 0.0;

            for (int k = -reach; k <= reach; ++k)
            {
                const auto weight = std::exp (-0.5 * (k / sigma) * (k / sigma));
                sum += weight * values[static_cast<size_t> (std::clamp (i + k, 0, lastPoint))];
                weights += weight;
            }

            result[static_cast<size_t> (i)] = sum / weights;
        }

        return result;
    }

    std::array<float, points> savedCurve (const LevelCurve& curve) noexcept
    {
        std::array<float, points> saved {};

        for (size_t i = 0; i < saved.size(); ++i)
            saved[i] = static_cast<float> (rounded (curve[i], perDb));

        return saved;
    }

    std::array<float, points> unrounded (const LevelCurve& curve) noexcept
    {
        std::array<float, points> values {};

        for (size_t i = 0; i < values.size(); ++i)
            values[i] = static_cast<float> (curve[i]);

        return values;
    }

    bool isLevel (const std::array<float, points>& curve) noexcept
    {
        return std::all_of (curve.begin(), curve.end(), [] (float value) { return ! (value < 0.0f || value > 0.0f); });
    }

    //==============================================================================
    /** Solves one band that has enough to go on, on both sides. */
    class BandSolver
    {
    public:
        BandSolver (const std::vector<float>& upToUse, const std::vector<float>& downToUse, double cellsPerSecond, int bandToSolve,
                    const Measured& measured, const ReferenceDynamics::Band& referenceToMatch, const std::function<bool()>& stop)
            : up (upToUse), down (downToUse), cellRate (cellsPerSecond), band (bandToSolve),
              mine (measured), reference (referenceToMatch), shouldStop (stop)
        {
            listenTo (up, down, mine.counted, mine.anchorDb, cellRate, band, heard);

            // The running total of the level, for its mean over any window.
            levelTotal.resize (heard.level.size() + 1);
            levelTotal[0] = 0.0;

            for (size_t k = 0; k < heard.level.size(); ++k)
                levelTotal[k + 1] = levelTotal[k] + static_cast<double> (heard.level[k]);
        }

        /** False if it was told to stop. */
        bool solve (BandSolution& solution)
        {
            auto& program = solution.program;
            program = BandProgram {};
            program.anchorDb = { static_cast<float> (mine.anchorDb), static_cast<float> (mine.anchorDb) };

            const auto before = distance (mine.levels, reference);
            auto after = before;

            if (! solveCurve (program, before, after))
                return false;

            solution.distanceBefore = static_cast<float> (savedDistance (before));
            solution.distanceAfter = static_cast<float> (savedDistance (after));

            if (! solveExponent (program))
                return false;

            return solveMakeUp (program, up, down, heard, mine, false);
        }

        /** The tree's bands: their own anchor, and their own make-up for the curve and exponent
            that were solved on the linear-phase bands. They are the same mix, so they are
            measured with the same first gate. False if it was told to stop.
        */
        bool solveTree (BandProgram& program, const std::vector<float>& treeUp, const std::vector<float>& treeDown, double firstGate)
        {
            const auto tree = measure (treeUp, treeDown, cellRate, firstGate);

            if (tree.thin)
            {
                // Nothing to go by: the tree's bands are taken to be the other split's.
                program.anchorDb[1] = program.anchorDb[0];
                program.makeUp[1] = program.makeUp[0];
                return true;
            }

            program.anchorDb[1] = static_cast<float> (tree.anchorDb);

            Heard treeHeard;
            listenTo (treeUp, treeDown, tree.counted, tree.anchorDb, cellRate, band, treeHeard);
            return solveMakeUp (program, treeUp, treeDown, treeHeard, tree, true);
        }

    private:
        /** What came out of the band with a program played on it, window by window. */
        struct Outcome
        {
            std::vector<double> levels;             // of each window that counts, in dB against their mean
            std::vector<double> sorted;
            double mean = 0.0;
            double distance = 0.0;
        };

        bool stopped()
        {
            return shouldStop != nullptr && shouldStop();
        }

        void playAndMeasure (const BandProgram& program, Outcome& outcome)
        {
            play (up, down, heard, program, 1.0f, false, upOut, downOut);
            windowPowers (upOut, downOut, mine, total, outcome.levels);
            outcome.mean = meanOf (outcome.levels);

            for (auto& level : outcome.levels)
                level = decibels (level / outcome.mean);

            outcome.sorted = outcome.levels;
            std::sort (outcome.sorted.begin(), outcome.sorted.end());
            outcome.distance = distance (outcome.sorted, reference);
        }

        /** Stage 1 alone with this curve: how the band's levels are spread afterwards. */
        void evaluate (const std::array<float, points>& curve, Outcome& outcome)
        {
            BandProgram program;
            program.curve = curve;
            playAndMeasure (program, outcome);
        }

        /** Where an outcome still misses the reference, as a curve of decibels against level:
            each window should stand where the reference's window of the same rank stands. False
            if there is too little to tell.
        */
        bool correction (const Outcome& outcome, LevelCurve& error)
        {
            const auto count = outcome.levels.size();
            order.resize (count);
            std::iota (order.begin(), order.end(), size_t { 0 });

            // By level, and by place where two levels are the same: one order, on every machine.
            std::sort (order.begin(), order.end(), [&outcome] (size_t a, size_t b)
            {
                return outcome.levels[a] < outcome.levels[b] || (! (outcome.levels[b] < outcome.levels[a]) && a < b);
            });

            std::array<double, points> sums {};
            std::array<int, points> windows {};

            for (size_t rank = 0; rank < count; ++rank)
            {
                const auto window = order[rank];
                const auto wanted = quantile (reference, (static_cast<double> (rank) + 0.5) / static_cast<double> (count));

                // The window belongs to the part of the curve its level was read from, on the whole.
                const auto start = static_cast<size_t> (mine.starts[window]);
                const auto level = (levelTotal[start + static_cast<size_t> (mine.window)] - levelTotal[start]) / mine.window;
                const auto point = static_cast<size_t> (pointNearest (level));

                sums[point] += wanted - outcome.levels[window];
                ++windows[point];
            }

            int first = -1, last = -1, enough = 0;

            for (int i = 0; i < points; ++i)
            {
                if (windows[static_cast<size_t> (i)] >= windowsForABin)
                {
                    first = first < 0 ? i : first;
                    last = i;
                    ++enough;
                }
            }

            if (enough < binsForAStep)
                return false;

            // A straight line between the points that have enough windows, level beyond them.
            LevelCurve raw {};
            int previous = first;

            for (int i = first; i <= last; ++i)
            {
                const auto index = static_cast<size_t> (i);

                if (windows[index] < windowsForABin)
                    continue;

                raw[index] = sums[index] / windows[index];

                for (int between = previous + 1; between < i; ++between)
                {
                    const auto along = static_cast<double> (between - previous) / (i - previous);
                    raw[static_cast<size_t> (between)] = raw[static_cast<size_t> (previous)] + along * (raw[index] - raw[static_cast<size_t> (previous)]);
                }

                previous = i;
            }

            std::fill (raw.begin(), raw.begin() + first, raw[static_cast<size_t> (first)]);
            std::fill (raw.begin() + last + 1, raw.end(), raw[static_cast<size_t> (last)]);

            error = smoothedAlong (raw, 2.0, 6);
            return true;
        }

        /** Stage 1. The curve read straight off the two spreads of levels would be right for a
            gain that followed the level at once. The real one has an attack and a release, so
            the curve is tried on it and corrected by what still misses, a damped step at a
            time, for as long as that brings the outcome closer.
        */
        bool solveCurve (BandProgram& program, double before, double& after)
        {
            if (before < closeEnoughDb)
                return true;                        // they move alike already: the curve stays level

            // Where my levels are: the curve is only solved where there are enough of them.
            const auto windows = static_cast<double> (mine.starts.size());
            const auto referenceWindows = std::round (static_cast<double> (reference.seconds) * cellRate / mine.hop);
            const auto fewer = std::max (1.0, std::min (windows, referenceWindows));
            const auto edge = std::min (0.45, std::max (0.02, 20.0 / fewer));

            LevelRange range;
            range.lowDb = quantile (mine.levels, edge);
            range.centreDb = quantile (mine.levels, 0.5);
            range.highDb = quantile (mine.levels, 1.0 - edge);

            // A level of mine that a part u of my windows stays under should come out as the
            // level that the same part of the reference's stays under.
            LevelCurve straight {};

            for (int i = 0; i < points; ++i)
                straight[static_cast<size_t> (i)] = quantile (reference, partAtOrUnder (mine.levels, levelAt (i))) - levelAt (i);

            // How high the curve stands as a whole is settled at my middle level, which is to
            // come out as the reference's middle level. The curve's own value at the point
            // nearest to my middle level says that only when my levels are spread over many
            // points. When they all but share one value (a held note) that point lies under all
            // of them, or over all of them, and what the curve reads there is the reference's
            // quietest level against it, or its loudest. So the whole curve is moved to where
            // median meets median: its slopes, which are all that the rest is made from, stay.
            const auto shift = quantile (reference, 0.5) - range.centreDb - straight[static_cast<size_t> (pointNearest (range.centreDb))];

            for (auto& value : straight)
                value += shift;

            auto curve = shapedCurve (straight, range, true);
            Outcome outcome, trial;

            if (stopped())
                return false;

            evaluate (unrounded (curve), outcome);
            auto step = firstStep;
            int evaluations = 1, steps = 0;
            auto done = false;

            while (! done && evaluations < mostEvaluations && steps < mostSteps
                   && outcome.distance > std::max (closeEnoughDb, wantedShare * before))
            {
                LevelCurve error {};

                if (! correction (outcome, error))
                    break;

                auto accepted = false;

                while (! accepted && ! done && evaluations < mostEvaluations)
                {
                    // Only what is added is smoothed: the curve that has already been accepted
                    // is not smoothed again, or step by step it would be worn flat.
                    auto moved = curve;

                    for (size_t i = 0; i < moved.size(); ++i)
                        moved[i] += step * error[i];

                    const auto tried = shapedCurve (moved, range, false);

                    if (stopped())
                        return false;

                    evaluate (unrounded (tried), trial);
                    ++evaluations;

                    if (trial.distance < outcome.distance)
                    {
                        const auto gain = (outcome.distance - trial.distance) / outcome.distance;
                        curve = tried;
                        std::swap (outcome, trial);
                        ++steps;
                        accepted = true;
                        done = gain < leastGain || outcome.distance < closeEnoughDb;
                    }
                    else
                    {
                        step *= 0.5;
                        done = step < smallestStep;
                    }
                }

                if (! accepted)
                    break;
            }

            // What is kept is the curve as it is saved, and the distance is measured with that.
            const auto saved = savedCurve (curve);

            if (isLevel (saved))
                return true;

            if (stopped())
                return false;

            evaluate (saved, outcome);

            // Doing nothing is always one of the answers: the match is never further off than
            // my mix was to begin with. And it is the answer unless the curve brings my levels
            // closer by as much as a saved distance can tell: a curve that wins a thousandth of
            // a decibel (as any curve can on a band with one level, by what it does to the first
            // cell or two) has won nothing, and is not worth changing the sound for.
            if (savedDistance (outcome.distance) < savedDistance (before))
            {
                program.curve = saved;
                after = outcome.distance;
            }

            return true;
        }

        /** The contrast of what comes out with both stages played, stage 2 at this exponent. */
        double contrastWith (BandProgram& program, double exponent)
        {
            program.exponent = static_cast<float> (exponent);
            play (up, down, heard, program, 1.0f, false, upOut, downOut);
            windowPowers (upOut, downOut, mine, total, powers);

            // The output is listened to as my mix was: against its own level.
            listenTo (upOut, downOut, mine.counted, decibels (meanOf (powers)), cellRate, band, heardOut);
            return contrastOf (heardOut.contrast, mine.counted);
        }

        /** Stage 2. The reference's contrast over mine would be the exponent if stage 2 did
            exactly what its exponent says; it does not quite (it works after stage 1, and it is
            limited), so the exponent is found by trying.
        */
        bool solveExponent (BandProgram& program)
        {
            const auto lowest = static_cast<double> (Layout::exponentMin (band));
            const auto highest = static_cast<double> (Layout::exponentMax (band));
            const auto wanted = static_cast<double> (reference.contrast);
            program.exponent = 1.0f;

            // Only where both sides have sudden moves of their own: mine as I gave it, before
            // the curve, and the reference's, both measured the same way.
            const auto own = ownContrast (contrastOf (heard.contrast, mine.counted), band) * ownContrast (wanted, band);

            if (! (own > 0.0))
                return true;

            if (stopped())
                return false;

            const auto contrastNow = contrastWith (program, 1.0);
            program.exponent = 1.0f;

            if (! (contrastNow > 1.0e-6))
                return true;                        // nothing moves at all: there is nothing to scale

            // Within a tenth the contrasts are taken to be the same, and from there the exponent
            // comes in by degrees: a small difference is as likely to be chance as character.
            const auto ratio = wanted / contrastNow;
            const auto weight = std::clamp ((std::abs (ratio - 1.0) - deadZone) / deadZoneRamp, 0.0, 1.0);
            const auto first = std::clamp (ratio, lowest, highest);

            if (! (weight > 0.0) || ! (first < 1.0 || first > 1.0))
                return true;

            if (stopped())
                return false;

            // More contrast in the reference never ends in an exponent under 1, nor less in one
            // over it, however the tries fall out: the search keeps to its side of 1.
            const auto leastTried = ratio > 1.0 ? 1.0 : lowest;
            const auto mostTried = ratio > 1.0 ? highest : 1.0;

            auto a0 = 1.0, f0 = contrastNow - wanted;
            auto a1 = first, f1 = contrastWith (program, first) - wanted;
            auto best = std::abs (f1) < std::abs (f0) ? a1 : a0;
            auto bestMiss = std::min (std::abs (f0), std::abs (f1));
            int evaluations = 2;

            while (evaluations < mostExponentEvaluations && std::abs (f1) > exponentCloseEnough * wanted)
            {
                const auto slope = f1 - f0;

                if (! (slope < 0.0 || slope > 0.0))
                    break;

                const auto next = std::clamp (a1 - f1 * (a1 - a0) / slope, leastTried, mostTried);

                if (std::abs (next - a1) < smallestExponentStep)
                    break;

                if (stopped())
                    return false;

                a0 = a1;
                f0 = f1;
                a1 = next;
                f1 = contrastWith (program, next) - wanted;
                ++evaluations;

                if (std::abs (f1) < bestMiss)
                {
                    bestMiss = std::abs (f1);
                    best = a1;
                }
            }

            program.exponent = static_cast<float> (std::clamp (rounded (1.0 + weight * own * (best - 1.0), perExponent), lowest, highest));
            return true;
        }

        /** The make-up for every tenth of the Amount: what brings the power of all that sounds
            in the band back to what it was, with the curve and the exponent scaled as that
            Amount scales them.
        */
        bool solveMakeUp (BandProgram& program, const std::vector<float>& bandUp, const std::vector<float>& bandDown,
                          const Heard& bandHeard, const Measured& measured, bool tree)
        {
            auto& table = program.makeUp[tree ? size_t { 1 } : size_t { 0 }];
            table.fill (0.0f);

            // At unity nothing changes the band, at any Amount.
            if (isLevel (program.curve) && ! (program.exponent < 1.0f || program.exponent > 1.0f))
                return true;

            // What is kept is the power of all of the band that sounds, every cell once, as
            // it is played. Not the mean of the windows that the levels are taken from: those
            // overlap by half, so the first and the last 25 ms of a stretch weigh half, and a
            // stretch that began or ended on a hit was left up to 0.18 dB off its power.
            const auto before = powerThatSounds (bandUp, bandDown, measured);

            for (int j = 1; j < Layout::amountPoints; ++j)
            {
                const auto amount = static_cast<float> (j) / static_cast<float> (Layout::amountPoints - 1);
                auto& makeUp = table[static_cast<size_t> (j)];

                // Played with the make-up as far as it is known (none, the first time), and what
                // the band's power still lacks is added to it. Once would do if the two stages
                // and the make-up simply added up. They do not where the gain as a whole stands
                // on one of its limits: a make-up measured without itself in place is measured
                // on a limit that is somewhere else once it is there, and the band's power would
                // be out by what those cells hold. So it is played again with the make-up it
                // got, until there is nothing left that the table can say.
                for (int tries = 0; tries < mostMakeUpTries; ++tries)
                {
                    if (stopped())
                        return false;

                    play (bandUp, bandDown, bandHeard, program, amount, tree, upOut, downOut);

                    const auto lacking = decibels (before) - decibels (powerThatSounds (upOut, downOut, measured));
                    const auto next = static_cast<float> (rounded (std::clamp (static_cast<double> (makeUp) + lacking, -makeUpLimitDb, makeUpLimitDb), perDb));
                    const auto settled = std::abs (next - makeUp) < 0.5f / static_cast<float> (perDb);
                    makeUp = next;

                    if (settled)
                        break;
                }
            }

            return true;
        }

        const std::vector<float>& up;
        const std::vector<float>& down;
        const double cellRate;
        const int band;
        const Measured& mine;
        const ReferenceDynamics::Band& reference;
        const std::function<bool()>& shouldStop;

        Heard heard, heardOut;
        std::vector<double> levelTotal;

        // Kept between evaluations, so that each one does not allocate afresh.
        std::vector<float> upOut, downOut;
        std::vector<double> total, powers;
        std::vector<size_t> order;
    };
}

//==============================================================================
void SeriesWriter::prepare (double sampleRate, double seconds, Split split, StereoWanted stereoWanted)
{
    kind = split;
    wanted = stereoWanted;
    series.cellRate = Layout::cellRate (sampleRate);

    // Room for what is expected (an hour at the most: beyond that the vectors grow by themselves).
    const auto cells = static_cast<size_t> (std::clamp (seconds, 0.0, 3600.0) * series.cellRate) + 2;

    for (size_t b = 0; b < meters.size(); ++b)
    {
        meters[b].prepare (Layout::cellSamples (sampleRate));

        series.up[b].clear();
        series.down[b].clear();
        series.up[b].reserve (cells);
        series.down[b].reserve (cells);

        for (auto& channel : bands[b])
            channel.assign (static_cast<size_t> (chunk), 0.0f);
    }

    if (kind == Split::fir)
    {
        fir.prepare (sampleRate);
        heldBack = BandLayout::latency (sampleRate);
    }
    else
    {
        tree.prepare (sampleRate);
        heldBack = 0;
    }

    toDiscard = heldBack;

    // For the stereo match: a block is half a window of the dynamics, so that every window that
    // counts holds two whole blocks, at every rate.
    stereo = {};
    stereo.blockCells = windowCells (series.cellRate) / 2;
    blockSamples = stereo.blockCells * Layout::cellSamples (sampleRate);
    sums = {};
    crossSums = {};
    crossToDiscard = heldBack;
    crossFilled = 0;

    if (wanted != StereoWanted::none)
    {
        const auto blocks = cells / static_cast<size_t> (stereo.blockCells) + 2;

        for (size_t b = 0; b < sides.size(); ++b)
        {
            stereo.mid[b].reserve (blocks);
            stereo.side[b].reserve (blocks);
            stereo.lean[b].reserve (blocks);
            sides[b].assign (static_cast<size_t> (chunk), 0.0f);
        }
    }

    if (wanted == StereoWanted::sumsAndCross)
    {
        const auto blocks = cells / static_cast<size_t> (stereo.blockCells) + 2;

        for (auto& band : stereo.cross)
            for (auto& pair : band)
                pair.reserve (blocks);

        for (size_t half = 0; half < bandsAgain.size(); ++half)
        {
            if (kind == Split::fir)
                firAgain[half].prepare (sampleRate);
            else
                treeAgain[half].prepare (sampleRate);

            for (auto& band : bandsAgain[half])
                for (auto& channel : band)
                    channel.assign (static_cast<size_t> (chunk), 0.0f);
        }
    }

    prepared = true;
    finished = false;
}

void SeriesWriter::push (const float* left, const float* right, int numSamples)
{
    if (! prepared || finished)
        return;

    // The audio as it is pushed, before any split: what its two channels have in common.
    if (wanted != StereoWanted::none)
    {
        // (Carried on from where the last push left them: the sums are then the same numbers
        // however the audio is cut into pushes.)
        auto leftSquared = stereo.input[0], rightSquared = stereo.input[1], leftTimesRight = stereo.input[2];

        for (int i = 0; i < numSamples; ++i)
        {
            const auto l = static_cast<double> (cleanSample (left[i]));
            const auto r = static_cast<double> (cleanSample (right[i]));
            leftSquared += l * l;
            rightSquared += r * r;
            leftTimesRight += l * r;
        }

        stereo.input = { leftSquared, rightSquared, leftTimesRight };
    }

    take (left, right, numSamples);
}

void SeriesWriter::finish()
{
    if (! prepared || finished)
        return;

    // Silence pushes out what the linear-phase split still holds of the audio.
    const std::vector<float> silence (static_cast<size_t> (std::min (chunk, heldBack)), 0.0f);

    for (int remaining = heldBack; remaining > 0;)
    {
        const auto count = std::min (chunk, remaining);
        take (silence.data(), silence.data(), count);
        remaining -= count;
    }

    // And once more for the sides' own splits, which are late by as much again: silence in
    // place of the four sides brings out what they still hold.
    if (wanted == StereoWanted::sumsAndCross)
    {
        for (int remaining = heldBack; remaining > 0;)
        {
            const auto count = std::min (chunk, remaining);

            for (auto& side : sides)
                std::fill_n (side.begin(), count, 0.0f);

            takeSides (count);
            remaining -= count;
        }
    }

    finished = true;
}

void SeriesWriter::take (const float* left, const float* right, int numSamples)
{
    BandBlock block {};

    for (size_t b = 0; b < bands.size(); ++b)
        block[b] = { bands[b][0].data(), bands[b][1].data() };

    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (chunk, numSamples - done);

        if (kind == Split::fir)
            fir.process (left + done, right + done, count, nullptr, nullptr, block);
        else
            tree.process (left + done, right + done, count, block);

        // The linear-phase split is late: what it gives first is from before the audio began.
        const auto skip = std::min (count, toDiscard);
        toDiscard -= skip;

        for (size_t b = 0; b < bands.size(); ++b)
        {
            const auto* l = bands[b][0].data();
            const auto* r = bands[b][1].data();
            auto& meter = meters[b];

            for (int i = skip; i < count; ++i)
            {
                if (meter.add (l[i] * l[i] + r[i] * r[i]))
                {
                    series.up[b].push_back (meter.up);
                    series.down[b].push_back (meter.down);
                }
            }

            if (wanted == StereoWanted::none)
                continue;

            // For the stereo match, in a pass of its own, so that the cells above are written by
            // the same code whatever else is wanted: the band's mid and side, their powers and
            // what they have in common, added up over a block of cells. (A block is counted in
            // samples here; the cells began with the same sample, so it ends where its last
            // cell ends.) The side itself is kept for its own splits.
            auto& sum = sums[b];
            auto* sideOut = sides[b].data();
            const auto perBlock = 1.0 / static_cast<double> (blockSamples);

            for (int i = skip; i < count; ++i)
            {
                const auto m = 0.5f * (l[i] + r[i]);
                const auto s = 0.5f * (l[i] - r[i]);

                sum.mid += static_cast<double> (m) * static_cast<double> (m);
                sum.side += static_cast<double> (s) * static_cast<double> (s);
                sum.lean += static_cast<double> (m) * static_cast<double> (s);
                sideOut[i - skip] = s;

                if (++sum.samples == blockSamples)
                {
                    stereo.mid[b].push_back (static_cast<float> (sum.mid * perBlock));
                    stereo.side[b].push_back (static_cast<float> (sum.side * perBlock));
                    stereo.lean[b].push_back (static_cast<float> (sum.lean * perBlock));
                    sum = {};
                }
            }
        }

        if (wanted == StereoWanted::sumsAndCross && count > skip)
            takeSides (count - skip);

        done += count;
    }
}

/** The four sides of the last piece, `numSamples` of each from the start of `sides`, through
    their own splits, and what each band of one side has in common with the same band of
    another, added up over the same blocks as the three sums.
*/
void SeriesWriter::takeSides (int numSamples)
{
    for (size_t half = 0; half < bandsAgain.size(); ++half)
    {
        BandBlock block {};

        for (size_t b = 0; b < block.size(); ++b)
            block[b] = { bandsAgain[half][b][0].data(), bandsAgain[half][b][1].data() };

        const auto* first = sides[2 * half].data();
        const auto* second = sides[2 * half + 1].data();

        if (kind == Split::fir)
            firAgain[half].process (first, second, numSamples, nullptr, nullptr, block);
        else
            treeAgain[half].process (first, second, numSamples, block);
    }

    // The linear-phase split is late once more: what the second one gives first is from before
    // the audio began. Once that is left out, its block n is the audio of the sums' block n.
    const auto skip = std::min (numSamples, crossToDiscard);
    crossToDiscard -= skip;

    const auto perBlock = 1.0 / static_cast<double> (blockSamples);

    for (int start = skip; start < numSamples;)
    {
        const auto run = std::min (numSamples - start, blockSamples - crossFilled);

        for (size_t b = 0; b < crossSums.size(); ++b)
        {
            // Band b of each of the four sides.
            const std::array<const float*, BandLayout::numBands> of { bandsAgain[0][b][0].data() + start, bandsAgain[0][b][1].data() + start,
                                                                      bandsAgain[1][b][0].data() + start, bandsAgain[1][b][1].data() + start };
            auto sum = crossSums[b];

            for (int i = 0; i < run; ++i)
            {
                const std::array<double, BandLayout::numBands> y { static_cast<double> (of[0][i]), static_cast<double> (of[1][i]),
                                                                   static_cast<double> (of[2][i]), static_cast<double> (of[3][i]) };
                sum[0] += y[0] * y[0];
                sum[1] += y[0] * y[1];
                sum[2] += y[0] * y[2];
                sum[3] += y[0] * y[3];
                sum[4] += y[1] * y[1];
                sum[5] += y[1] * y[2];
                sum[6] += y[1] * y[3];
                sum[7] += y[2] * y[2];
                sum[8] += y[2] * y[3];
                sum[9] += y[3] * y[3];
            }

            crossSums[b] = sum;
        }

        crossFilled += run;
        start += run;

        if (crossFilled == blockSamples)
        {
            for (size_t b = 0; b < crossSums.size(); ++b)
            {
                for (size_t pair = 0; pair < crossSums[b].size(); ++pair)
                    stereo.cross[b][pair].push_back (static_cast<float> (crossSums[b][pair] * perBlock));

                crossSums[b] = {};
            }

            crossFilled = 0;
        }
    }
}

//==============================================================================
CountedCells countedCells (const LevelSeries& series, const LevelSeries& firSeries)
{
    CountedCells result;
    const auto firstGate = firstGateOf (firSeries);

    for (size_t b = 0; b < result.counted.size(); ++b)
    {
        auto measured = measure (series.up[b], series.down[b], series.cellRate, firstGate);

        result.counted[b] = std::move (measured.counted);
        result.seconds[b] = static_cast<float> (measured.seconds);
        result.thin[b] = measured.thin;
    }

    return result;
}

//==============================================================================
ReferenceDynamics measureReference (const LevelSeries& firSeries)
{
    ReferenceDynamics result;
    result.valid = true;
    const auto firstGate = firstGateOf (firSeries);

    for (int b = 0; b < numBands; ++b)
    {
        const auto index = static_cast<size_t> (b);
        const auto& up = firSeries.up[index];
        const auto& down = firSeries.down[index];
        const auto measured = measure (up, down, firSeries.cellRate, firstGate);
        auto& band = result.bands[index];

        if (measured.levels.empty())
            continue;                               // nothing sounded in this band: it stays thin, with nothing in it

        for (int j = 0; j < ReferenceDynamics::quantilePoints; ++j)
        {
            const auto level = quantile (measured.levels, j / static_cast<double> (ReferenceDynamics::quantilePoints - 1));
            band.quantile[static_cast<size_t> (j)] = static_cast<float> (std::clamp (rounded (level, perDb), quantileLowDb, quantileHighDb));
        }

        Heard heard;
        listenTo (up, down, measured.counted, measured.anchorDb, firSeries.cellRate, b, heard);

        band.contrast = static_cast<float> (std::min (rounded (contrastOf (heard.contrast, measured.counted), perExponent), contrastLimit));
        band.seconds = static_cast<float> (std::min (rounded (measured.seconds, 10.0), secondsLimit));
        band.thin = measured.thin;
    }

    return result;
}

DynamicsSolution solveDynamics (const LevelSeries& mineFir, const LevelSeries& mineTree,
                                const ReferenceDynamics& reference,
                                const std::function<bool()>& shouldStop)
{
    DynamicsSolution solution;
    int thin = 0, thinOnMySide = 0;
    const auto firstGate = firstGateOf (mineFir);

    for (int b = 0; b < numBands; ++b)
    {
        const auto index = static_cast<size_t> (b);
        const auto& referenceBand = reference.bands[index];
        const auto referenceThin = ! reference.valid || referenceBand.thin;
        const auto mine = measure (mineFir.up[index], mineFir.down[index], mineFir.cellRate, firstGate);

        auto& band = solution.bands[index];
        band.program.anchorDb = { static_cast<float> (mine.anchorDb), static_cast<float> (mine.anchorDb) };
        band.seconds = static_cast<float> (std::min (mine.seconds, reference.valid ? static_cast<double> (referenceBand.seconds) : 0.0));

        // Too little on either side to say how the band moves: it is left exactly as it is.
        if (mine.thin || referenceThin)
        {
            ++thin;
            thinOnMySide += mine.thin ? 1 : 0;
            continue;
        }

        BandSolver solver (mineFir.up[index], mineFir.down[index], mineFir.cellRate, b, mine, referenceBand, shouldStop);

        if (! solver.solve (band) || ! solver.solveTree (band.program, mineTree.up[index], mineTree.down[index], firstGate))
            return {};

        band.thin = false;
    }

    solution.valid = thin < numBands;
    solution.mineThin = thin > 0 && thinOnMySide == thin;
    return solution;
}

//==============================================================================
LevelCurve shapedCurve (const LevelCurve& curve, const LevelRange& range, bool smoothSlope)
{
    const auto centre = pointNearest (range.centreDb);
    const auto low = std::min (pointNearest (range.lowDb), centre);
    const auto high = std::max (pointNearest (range.highDb), centre);
    const auto at = [&curve] (int point) { return curve[static_cast<size_t> (point)]; };

    // The slope at each point: decibels out for each decibel in, read across its two neighbours.
    LevelCurve slope {};

    for (int i = 1; i < lastPoint; ++i)
        slope[static_cast<size_t> (i)] = 1.0 + (at (i + 1) - at (i - 1)) / (2.0 * stepDb);

    slope.front() = 1.0 + (at (1) - at (0)) / stepDb;
    slope.back() = 1.0 + (at (lastPoint) - at (lastPoint - 1)) / stepDb;

    if (smoothSlope)
        slope = smoothedAlong (slope, 3.0, 9);

    for (auto& s : slope)
        s = std::clamp (s, static_cast<double> (Layout::slopeMin), static_cast<double> (Layout::slopeMax));

    // Put together again from the slopes, outwards from the centre, as far as my levels go.
    LevelCurve shaped {};
    const auto rise = [&slope] (int a, int b)
    {
        return (0.5 * (slope[static_cast<size_t> (a)] + slope[static_cast<size_t> (b)]) - 1.0) * stepDb;
    };

    // It starts from the curve's own value at the centre, or the nearest to it that a curve may
    // hold. (A reference that moves far more than mine asks for more than the deepest cut even
    // at my middle level. Started from there, all of the curve would lie under the limit and
    // come out level at it, a curve that does nothing; started from the limit, the levels above
    // the middle still get their slope.)
    shaped[static_cast<size_t> (centre)] = std::clamp (at (centre), static_cast<double> (Layout::curveMinDb), static_cast<double> (Layout::curveMaxDb));

    for (int i = centre; i < high; ++i)
        shaped[static_cast<size_t> (i + 1)] = shaped[static_cast<size_t> (i)] + rise (i, i + 1);

    for (int i = centre; i > low; --i)
        shaped[static_cast<size_t> (i - 1)] = shaped[static_cast<size_t> (i)] - rise (i, i - 1);

    // Above my loudest levels: level.
    std::fill (shaped.begin() + high + 1, shaped.end(), shaped[static_cast<size_t> (high)]);

    // Under my quietest: level if it is a cut. A boost is taken away again further down, in a
    // straight line that is never steeper than half a decibel for each decibel.
    const auto atLow = shaped[static_cast<size_t> (low)];
    const auto fadeDb = std::max (12.0, 2.0 * atLow);

    for (int i = 0; i < low; ++i)
        shaped[static_cast<size_t> (i)] = atLow > 0.0 ? atLow * std::max (0.0, 1.0 - (low - i) * stepDb / fadeDb) : atLow;

    for (int i = 0; i < points; ++i)
    {
        auto& value = shaped[static_cast<size_t> (i)];
        value = std::clamp (value, static_cast<double> (Layout::curveMinDb), static_cast<double> (Layout::curveMaxDb));

        // The floor line: nothing 40 dB under the band is lifted, and little just above that.
        value = std::min (value, 0.5 * stepDb * i);
    }

    return shaped;
}

} // namespace proref::dsp
