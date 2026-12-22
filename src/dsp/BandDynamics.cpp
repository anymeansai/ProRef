#include "BandDynamics.h"

#include <algorithm>
#include <cmath>

namespace proref::dsp
{
namespace
{
    using Layout = DynamicsLayout;

    // Each band's times, low band first, in milliseconds. The low band is the slowest: a gain
    // that moved within one cycle of a bass note would bend the note itself.
    constexpr std::array<double, BandLayout::numBands> attackMs { 30.0, 15.0, 8.0, 4.0 };
    constexpr std::array<double, BandLayout::numBands> releaseMs { 250.0, 150.0, 100.0, 60.0 };
    constexpr std::array<double, BandLayout::numBands> contrastSmoothMs { 12.0, 4.0, 1.0, 0.5 };
    constexpr std::array<double, BandLayout::numBands> fastMs { 20.0, 5.0, 5.0, 5.0 };
    constexpr double levelSmoothMs = 12.0;
    constexpr double slowMs = 500.0;

    /** How long the fast follower keeps to the highest it has stood, in milliseconds. Above the
        low band a pitched note arrives as one burst a period (the upper harmonics of a bass, a
        voice, a brass note all do), and a follower of 5 ms reads each burst as a hit: on a note
        at 55 Hz the gain went up and down by as much as 9 dB within every period, which is
        heard as a rasp on the note and on everything else in the band. Kept at its highest for
        26 ms, a little over one period of the lowest string of a bass (41.2 Hz, 24.3 ms), the
        follower stands still through a held note and still meets a drum as quickly as it did:
        it rises as before and comes down 26 ms later than before. Lower notes than that are
        followed again by degrees, not at once. The low band holds nothing: all it has of a
        note is the fundamental, whose power does not move through the period.
    */
    constexpr std::array<double, BandLayout::numBands> holdMs { 0.0, 26.0, 26.0, 26.0 };

    /** What is heard of a cell lies within this of the band's own level, either way. Under it
        the two followers stand on a floor, so that the hiss in a pause is not taken for music
        coming and going. Over it a cell counts as no louder than that: nothing in music stands
        40 dB over the mean of its own band, but a fault before the plug-in can stand 200 dB
        over it, and the slow follower would be half a minute coming back down from there with
        the gain held wrong all the while. From 40 dB over it is back in a few seconds, which is
        no longer than after anything else that loud.
    */
    constexpr double reachAboutAnchorDb = 40.0;

    /** No cell's power is taken to be under this, 300 dB under full scale. There is nothing to
        tell apart down there, and smoothers that are left to die away towards nothing end in
        numbers too small to be normal, which make a processor crawl on every thread that has
        not been told to take them for nothing.
    */
    constexpr double quietestPower = 1.0e-30;

    /** How much of the way a smoother of `milliseconds` goes in one cell. */
    double stepFor (double milliseconds, double cellsPerSecond) noexcept
    {
        return 1.0 - std::exp (-1000.0 / (milliseconds * cellsPerSecond));
    }
}

//==============================================================================
void CellMeter::prepare (int cellSamples) noexcept
{
    length = std::max (1, cellSamples);
    perSample = 1.0f / static_cast<float> (length);
    reset();
}

void CellMeter::reset() noexcept
{
    position = 0;
    total = rising = 0.0f;
    up = down = 0.0f;
}

bool CellMeter::add (float power) noexcept
{
    // The weight rises in a straight line through the cell, read at the middle of each sample.
    // What falls is the rest: the two weights of a sample add up to one.
    total += power;
    rising += (static_cast<float> (position) + 0.5f) * perSample * power;

    if (++position < length)
        return false;

    // As mean powers, so that a cell says the same whatever its length.
    up = rising * perSample;
    down = (total - rising) * perSample;
    position = 0;
    total = rising = 0.0f;
    return true;
}

//==============================================================================
void BandDynamics::Highest::prepare (int cells) noexcept
{
    span = static_cast<std::uint32_t> (std::clamp (cells, 1, capacity));
    reset();
}

void BandDynamics::Highest::reset() noexcept
{
    first = count = 0;
    now = 0;
}

double BandDynamics::Highest::process (double x) noexcept
{
    // The oldest leaves once it is `span` cells old. (Never more than one in a cell: no two
    // were heard in the same one.)
    if (count > 0 && now - at[static_cast<size_t> (first)] >= span)
    {
        first = (first + 1) % capacity;
        --count;
    }

    // Whatever is no higher than the newcomer can never be the highest again: it is older, and
    // will be gone first.
    while (count > 0 && value[static_cast<size_t> ((first + count - 1) % capacity)] <= x)
        --count;

    const auto place = static_cast<size_t> ((first + count) % capacity);
    value[place] = x;
    at[place] = now;
    ++count;
    ++now;

    return value[static_cast<size_t> (first)];
}

//==============================================================================
void BandDynamics::prepare (double sampleRate, int band)
{
    prepareForCells (Layout::cellRate (sampleRate), band);
}

void BandDynamics::prepareForCells (double cellsPerSecond, int band)
{
    const auto b = static_cast<size_t> (std::clamp (band, 0, BandLayout::numBands - 1));

    for (auto& smoother : levelSmoothers)
        smoother.step = stepFor (levelSmoothMs, cellsPerSecond);

    for (auto& smoother : contrastSmoothers)
        smoother.step = stepFor (contrastSmoothMs[b], cellsPerSecond);

    fast.step = stepFor (fastMs[b], cellsPerSecond);
    slow.step = stepFor (slowMs, cellsPerSecond);
    highest.prepare (static_cast<int> (std::lround (holdMs[b] * 0.001 * cellsPerSecond)));
    letDown = holdMs[b] > 0.0 ? fast.step : 1.0;
    attack = stepFor (attackMs[b], cellsPerSecond);
    release = stepFor (releaseMs[b], cellsPerSecond);

    reset();
}

void BandDynamics::reset() noexcept
{
    fresh = true;
    previousUp = 0.0f;
    level = levelInDbfs = 0.0;
    levelDb = contrastDb = 0.0f;
}

void BandDynamics::listen (float up, float down, float anchor) noexcept
{
    // An anchor is a level in dBFS that the solver found. Should one ever be anything else, it
    // is read as the nearest that could be one (and as the lowest, if it is not a number), so
    // that nothing here can stop being a number and stay that way.
    const auto anchorDb = anchor > Layout::anchorMinDb ? std::min (anchor, Layout::anchorMaxDb) : Layout::anchorMinDb;

    // Worked out again only when the anchor is another one: it hardly ever is.
    const auto anotherAnchor = ! fresh && (anchorDb < floorAnchorDb || anchorDb > floorAnchorDb);

    if (fresh || anotherAnchor)
    {
        floorAnchorDb = anchorDb;
        floor = std::pow (10.0, 0.1 * (static_cast<double> (anchorDb) - reachAboutAnchorDb));
        ceiling = std::pow (10.0, 0.1 * (static_cast<double> (anchorDb) + reachAboutAnchorDb));
    }

    // The power around the edge between the cell before and this one: the later part of that
    // cell and the earlier part of this. (The very first cell has none before it, and stands
    // for itself.) Written so that something that is not a number counts as silence.
    const auto sum = static_cast<double> (fresh ? up : previousUp) + static_cast<double> (down);
    const auto power = sum > quietestPower ? std::min (sum, ceiling) : quietestPower;
    previousUp = up;

    double smoothed = power, calmed = power;

    if (fresh)
    {
        // Nothing has been heard before: this cell is taken as how things have always been, so
        // that nothing starts with a lurch.
        for (auto& smoother : levelSmoothers)
            smoother.state = power;

        for (auto& smoother : contrastSmoothers)
            smoother.state = power;

        fast.state = slow.state = held = power;
        highest.reset();
        highest.process (power);
    }
    else
    {
        // Smoothed as power first: the level is read off something that no longer follows
        // single cycles, which is what keeps the gain from bending bass notes.
        for (auto& smoother : levelSmoothers)
            smoothed = smoother.process (smoothed);

        for (auto& smoother : contrastSmoothers)
            calmed = smoother.process (calmed);

        // The fast follower rises as it always did. What stage 2 reads of it is the highest it
        // has stood within the last period of the lowest note, let down from there no faster
        // than the follower falls by itself (the highest of a stretch comes down in steps): a
        // note that is held is one level, not a hit for each of its periods. The slow follower
        // follows that same reading, so that a sound that stays as it is has no contrast at
        // all, whatever its shape within the period. (In the low band, which holds nothing,
        // the reading is the fast follower itself.)
        const auto top = highest.process (fast.process (calmed));
        held = top >= held ? top : held + letDown * (top - held);
        slow.process (held);
    }

    // Stage 1 reads the level in dB against the band's own. It is kept to the curve's ends
    // before it is slowed, so that after a silence it has 40 dB to come back from and no more.
    const auto lowEnd = static_cast<double> (Layout::curveLowDb), highEnd = static_cast<double> (Layout::curveHighDb);
    const auto inDbfs = 10.0 * std::log10 (smoothed);
    const auto now = std::clamp (inDbfs - static_cast<double> (anchorDb), lowEnd, highEnd);

    if (fresh)
    {
        level = now;
        levelInDbfs = inDbfs;
    }
    else
    {
        // Another anchor (a program has arrived, or a new match has replaced the old one): the
        // band has not stopped sounding, and its level is where it was. What was kept against
        // the old anchor cannot say where: it was held to that anchor's curve, and a band that
        // stood under its lower end (as a quiet band does against the 0 dBFS of no program at
        // all) would be read 40 dB under an anchor that is gone. So the level is also kept
        // against full scale, slowed the same way and held to nothing, and is read from there.
        if (anotherAnchor)
            level = std::clamp (levelInDbfs - static_cast<double> (anchorDb), lowEnd, highEnd);

        level += (now > level ? attack : release) * (now - level);
        levelInDbfs += (inDbfs > levelInDbfs ? attack : release) * (inDbfs - levelInDbfs);
    }

    levelDb = static_cast<float> (level);

    // Stage 2 reads how far the last few milliseconds stand above (or below) the last half second.
    contrastDb = static_cast<float> (10.0 * std::log10 ((held + floor) / (slow.state + floor)));
    fresh = false;
}

float BandDynamics::gainFor (float levelDb, float contrastDb, const BandProgram& program, float amount, bool tree) noexcept
{
    // The Amount and the level are written so that one that is not a number reads as nothing,
    // and as the curve's low end: whatever comes in, the tables are read inside their ends.
    const auto split = tree ? size_t { 1 } : size_t { 0 };
    const auto share = amount > 0.0f ? std::min (amount, 1.0f) : 0.0f;

    // Stage 1: the curve at this level, a straight line between its points.
    const auto place = levelDb > Layout::curveLowDb ? std::min ((levelDb - Layout::curveLowDb) / Layout::curveStepDb, static_cast<float> (Layout::curvePoints - 1)) : 0.0f;
    const auto point = std::min (static_cast<int> (place), Layout::curvePoints - 2);
    const auto below = program.curve[static_cast<size_t> (point)];
    const auto above = program.curve[static_cast<size_t> (point + 1)];
    const auto stage1 = share * (below + (place - static_cast<float> (point)) * (above - below));

    // Stage 2: the contrast, let through more or less. However large the contrast, this goes no
    // further than the limit for each whole step of the exponent from 1.
    const auto exponentNow = 1.0f + share * (program.exponent - 1.0f);
    const auto stage2 = (exponentNow - 1.0f) * Layout::contrastLimitDb * std::tanh (contrastDb / Layout::contrastLimitDb);

    // The make-up that was worked out for this Amount, or between the two nearest.
    const auto& table = program.makeUp[split];
    const auto step = share * static_cast<float> (Layout::amountPoints - 1);
    const auto entry = std::min (static_cast<int> (step), Layout::amountPoints - 2);
    const auto lower = table[static_cast<size_t> (entry)];
    const auto upper = table[static_cast<size_t> (entry + 1)];
    const auto makeUp = lower + (step - static_cast<float> (entry)) * (upper - lower);

    // Everything together keeps to its limits. (And a program that holds something that is not
    // a number, which no solver gives, plays as no gain at all and never as a gain that is not one.)
    const auto total = stage1 + stage2 + makeUp;

    if (total >= Layout::gainMinDb)
        return std::min (total, Layout::gainMaxDb);

    return total < Layout::gainMinDb ? Layout::gainMinDb : 0.0f;
}

float BandDynamics::advance (float up, float down, const BandProgram& program, float amount, bool tree) noexcept
{
    listen (up, down, program.anchorDb[tree ? size_t { 1 } : size_t { 0 }]);
    return gainFor (levelDb, contrastDb, program, amount, tree);
}

} // namespace proref::dsp
