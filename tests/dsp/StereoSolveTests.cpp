// The stereo match's sums and its solver: what the series writer keeps of a band's mid and side
// says what the band reads once its side has a gain, and the cross sums say it for the output
// with all four gains at once; the solver finds known side factors again, never widens the lows
// or a mix that is mono, never narrows a band whose side is as loud as its mid, leaves small
// differences alone, and lets no band end past its mono-safe ceiling, on the whole capture or in
// its wide passages (docs/BUILD_PLAN.md, 2.8 and 5.4).
//
// Nothing here needs JUCE: the file is also built by itself with the address sanitiser, which
// the suites are not.

#include "Dynamic.h"
#include "Signals.h"
#include "TestFramework.h"
#include "Width.h"

#include "dsp/BandDynamics.h"
#include "dsp/BandSplit.h"
#include "dsp/DynamicsSolve.h"
#include "dsp/Packed.h"
#include "dsp/StereoSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace proref::dsp;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int numBands = BandLayout::numBands;
    constexpr size_t bandCount = static_cast<size_t> (numBands);

    using width::PerBand;
    using width::Split;

    constexpr std::array<Split, 2> bothSplits { Split::fir, Split::tree };

    size_t indexOf (Split split)        { return split == Split::fir ? size_t { 0 } : size_t { 1 }; }
    const char* nameOf (Split split)    { return split == Split::fir ? "linear-phase" : "tree"; }
    Split otherThan (Split split)       { return split == Split::fir ? Split::tree : Split::fir; }

    double ceilingOf (size_t band)      { return static_cast<double> (StereoLayout::ceilingDb (static_cast<int> (band))); }

    // The room in "holds its ceiling": 0.05 dB. The solver keeps it as the nearest float, which
    // is under a billionth of a decibel over that; a millionth is allowed here for the rounding
    // of the test's own sums, and nothing else.
    constexpr double roomDb = 0.05 + 1.0e-6;

    const char* nameOf (StereoReason reason)
    {
        static constexpr std::array<const char*, 10> names { "matched", "thin", "noSide", "nearMono", "lowBand",
                                                             "ceiling", "limit", "sideOverMid", "oneChannel", "overlap" };
        return names[static_cast<size_t> (reason)];
    }

    StereoSolution solve (const width::Measured& mine, const ReferenceStereo& reference, StereoSolveStats* stats = nullptr)
    {
        return solveStereo (mine.fir, mine.tree, reference, stats);
    }

    /** One split's four side gains of an answer, in dB. */
    PerBand gainsOf (const StereoSolution& solution, Split split)
    {
        PerBand gains {};

        for (size_t b = 0; b < gains.size(); ++b)
            gains[b] = static_cast<double> (solution.bands[indexOf (split)][b].sideDb);

        return gains;
    }

    /** Gains at an Amount: the knob scales them in dB. */
    PerBand atAmount (PerBand gains, double amount)
    {
        for (auto& gain : gains)
            gain *= amount;

        return gains;
    }

    bool isExactlyZero (float value)    { return value >= 0.0f && value <= 0.0f; }

    bool everyGainIsExactlyZero (const StereoSolution& solution)
    {
        for (const auto& split : solution.bands)
            for (const auto& band : split)
                if (! isExactlyZero (band.sideDb))
                    return false;

        return true;
    }

    bool everyNumberIsFinite (const StereoSolution& solution)
    {
        for (const auto& split : solution.bands)
            for (const auto& band : split)
                if (! (std::isfinite (band.sideDb) && std::isfinite (band.askedDb) && std::isfinite (band.mineDb)
                        && std::isfinite (band.referenceDb) && std::isfinite (band.afterDb) && std::isfinite (band.mineRho)))
                    return false;

        return true;
    }

    bool everyReasonIs (const StereoSolution& solution, Split split, StereoReason reason)
    {
        for (const auto& band : solution.bands[indexOf (split)])
            if (band.reason != reason)
                return false;

        return true;
    }

    /** A level as a session keeps it: hundredths of a decibel. */
    float asSaved (double db)
    {
        return static_cast<float> (std::lround (db * 100.0)) / 100.0f;
    }

    /** A reference that asks for exactly this: my own widths, band by band and split by split,
        and `askDb` more. (Its four bands together read as mine do with that much more side.)
    */
    ReferenceStereo referenceAsking (const width::Measured& mine, const PerBand& askDb)
    {
        ReferenceStereo reference;
        reference.valid = true;

        for (const auto split : bothSplits)
        {
            double mid = 0.0, side = 0.0;

            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& sums = mine.of (split).whole[b];
                auto& band = reference.bands[indexOf (split)][b];

                band.widthDb = asSaved (std::clamp (width::widthOf (sums) + askDb[b], -90.0, 40.0));
                band.seconds = 60.0f;
                band.thin = false;

                mid += sums.mid;
                side += sums.side * signals::dbToGain (askDb[b]) * signals::dbToGain (askDb[b]);
            }

            reference.wholeDb[indexOf (split)] = asSaved (std::clamp (width::decibels (side) - width::decibels (mid), -90.0, 40.0));
        }

        return reference;
    }

    void show (const char* what, const StereoSolution& solution, Split split)
    {
        const auto& bands = solution.bands[indexOf (split)];
        std::printf ("    %s, %s: %+.2f %+.2f %+.2f %+.2f dB (%s, %s, %s, %s)\n", what, nameOf (split),
                     static_cast<double> (bands[0].sideDb), static_cast<double> (bands[1].sideDb),
                     static_cast<double> (bands[2].sideDb), static_cast<double> (bands[3].sideDb),
                     nameOf (bands[0].reason), nameOf (bands[1].reason), nameOf (bands[2].reason), nameOf (bands[3].reason));
    }

    //==============================================================================
    // Signals that several tests share.

    signals::Stereo withRightChannel (signals::Stereo signal, double gain)
    {
        for (auto& sample : signal.right)
            sample = static_cast<float> (gain * static_cast<double> (sample));

        return signal;
    }

    signals::Stereo withBothChannelsAlike (signals::Stereo signal)
    {
        signal.right = signal.left;
        return signal;
    }

    /** Noise that is different in each channel, this far under full scale (as its mean power). */
    void addHiss (signals::Stereo& signal, double dbfs, std::uint32_t seed)
    {
        const auto hiss = signals::noise (signal.size(), seed, signals::dbToGain (dbfs) * std::sqrt (3.0));

        for (size_t i = 0; i < signal.left.size(); ++i)
        {
            signal.left[i] += hiss.left[i];
            signal.right[i] += hiss.right[i];
        }
    }

    /** My music, and the same with its band sides scaled by known factors: once by the
        linear-phase split's own band shapes and once by the tree's. No guard has anything to
        say about it: every band is narrow enough to be narrowed, wide enough to be widened and
        ends well under its ceiling.
    */
    struct KnownFactors
    {
        static constexpr PerBand factorsDb { -6.0, 3.0, -4.0, 5.0 };

        signals::Stereo audio;
        width::Measured mine;
        std::array<ReferenceStereo, 2> referenceCutBy;      // [the split whose shapes made the reference]
    };

    KnownFactors knownFactorsAt (double sampleRate, double seconds)
    {
        KnownFactors known;
        known.audio = width::music (seconds, 7, { -12.0, -12.0, -12.0, -12.0 }, sampleRate);
        known.mine = width::measureMine (known.audio, sampleRate);

        for (const auto split : bothSplits)
            known.referenceCutBy[indexOf (split)] = width::measureReference (width::scaleBandSides (known.audio, KnownFactors::factorsDb, split, sampleRate),
                                                                               sampleRate);

        return known;
    }

    const KnownFactors& knownFactors()
    {
        static const KnownFactors known = knownFactorsAt (rate, 20.0);
        return known;
    }

    //==============================================================================
    // Sums that no audio made: for the many cases.

    /** Always the same numbers for one seed, on every machine. */
    class Random
    {
    public:
        explicit Random (std::uint32_t seed) : state (seed * 2654435761u + 12345u) {}

        /** From 0 up to 1. */
        double next()
        {
            state = state * 1664525u + 1013904223u;
            return static_cast<double> (state >> 8) / 16777216.0;
        }

        double between (double low, double high)    { return low + (high - low) * next(); }

    private:
        std::uint32_t state;
    };

    struct MadeUp
    {
        width::Measured mine;
        ReferenceStereo reference;
    };

    /** My mix as sums worked out from a made-up spectrum, through each split's own band shapes,
        so that the cross sums belong together as real ones do: a mid and a side with a width of
        its own in each part of the spectrum, twelve passages in which both move, a lean, and now
        and then a band there is too little of. And a reference that asks each band for up to
        14 dB more or less.
    */
    MadeUp madeUp (std::uint32_t seed)
    {
        static constexpr int points = 48, passages = 12;
        static constexpr int passageBlocks = 122;

        Random random (seed);
        std::array<double, points> hz {}, mid {}, side {};
        std::array<size_t, points> part {};
        PerBand partWidthDb {};

        for (auto& w : partWidthDb)
            w = random.between (-26.0, 1.0);

        for (size_t i = 0; i < hz.size(); ++i)
        {
            hz[i] = 25.0 * std::pow (720.0, static_cast<double> (i) / (points - 1));
            part[i] = hz[i] < 120.0 ? size_t { 0 } : hz[i] < 800.0 ? size_t { 1 } : hz[i] < 5000.0 ? size_t { 2 } : size_t { 3 };
            mid[i] = signals::dbToGain (2.0 * random.between (-6.0, 6.0));
            side[i] = mid[i] * signals::dbToGain (2.0 * (partWidthDb[part[i]] + random.between (-3.0, 3.0)));
        }

        std::array<PerBand, passages> midMoves {}, sideMoves {};

        for (size_t p = 0; p < midMoves.size(); ++p)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                midMoves[p][b] = signals::dbToGain (2.0 * random.between (-2.0, 2.0));
                sideMoves[p][b] = midMoves[p][b] * signals::dbToGain (2.0 * random.between (-4.0, 4.0));
            }
        }

        PerBand leanPart {};

        for (auto& l : leanPart)
            l = random.between (-0.5, 0.5);

        const auto thinBand = random.next() < 1.0 / 6.0 ? static_cast<size_t> (random.between (0.0, 3.999)) : bandCount;

        MadeUp made;

        for (const auto split : bothSplits)
        {
            auto& measure = split == Split::fir ? made.mine.fir : made.mine.tree;

            for (size_t p = 0; p < midMoves.size(); ++p)
            {
                std::array<StereoSums, bandCount> passage;

                for (size_t i = 0; i < hz.size(); ++i)
                {
                    const auto shapes = split == Split::fir ? BandLayout::firBands (hz[i]) : BandLayout::treeBands (hz[i]);
                    const auto midHere = mid[i] * midMoves[p][part[i]];
                    const auto sideHere = side[i] * sideMoves[p][part[i]];

                    for (size_t b = 0; b < bandCount; ++b)
                    {
                        const auto through = shapes[b] * shapes[b];
                        passage[b].mid += midHere * through;
                        passage[b].side += sideHere * through;

                        for (int j = 0; j < numBands; ++j)
                            for (int k = j; k < numBands; ++k)
                                passage[b].cross[static_cast<size_t> (StereoSeries::pairOf (j, k))]
                                    += sideHere * through * shapes[static_cast<size_t> (j)] * shapes[static_cast<size_t> (k)];
                    }
                }

                for (size_t b = 0; b < bandCount; ++b)
                {
                    passage[b].lean = leanPart[b] * std::sqrt (passage[b].mid * passage[b].side);
                    passage[b].blocks = passageBlocks;

                    auto& whole = measure.whole[b];
                    whole.mid += passage[b].mid;
                    whole.side += passage[b].side;
                    whole.lean += passage[b].lean;
                    whole.blocks += passage[b].blocks;

                    for (size_t pair = 0; pair < whole.cross.size(); ++pair)
                        whole.cross[pair] += passage[b].cross[pair];

                    measure.passages[b].push_back (passage[b]);
                }
            }

            for (size_t b = 0; b < bandCount; ++b)
            {
                measure.seconds[b] = 18.0f;
                measure.thin[b] = b == thinBand;
            }
        }

        made.reference.valid = true;
        made.reference.wholeDb = { -10.0f, -10.0f };
        PerBand askDb {};

        for (auto& ask : askDb)
            ask = random.between (-14.0, 14.0);

        for (const auto split : bothSplits)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                auto& band = made.reference.bands[indexOf (split)][b];
                band.widthDb = asSaved (std::clamp (width::widthOf (made.mine.of (split).whole[b]) + askDb[b], -60.0, 3.0));
                band.seconds = 30.0f;
                band.thin = false;
            }
        }

        return made;
    }

    /** Four bands that share nothing: each band's side on the output is its own side and its
        own gain. Twelve passages that are all the same.
    */
    width::Measured bandsAlone (const PerBand& widthsDb)
    {
        StereoMeasure measure;

        for (size_t b = 0; b < bandCount; ++b)
        {
            StereoSums sums;
            sums.mid = 1.0;
            sums.side = signals::dbToGain (2.0 * widthsDb[b]);
            sums.cross[static_cast<size_t> (StereoSeries::pairOf (static_cast<int> (b), static_cast<int> (b)))] = sums.side;
            sums.blocks = 122;

            measure.passages[b].assign (12, sums);
            measure.whole[b] = sums;
            measure.whole[b].blocks = 810;
            measure.seconds[b] = 20.0f;
            measure.thin[b] = false;
        }

        return { measure, measure, {}, {} };
    }

    /** Four bands with a mid of 1 each, in which a band's side is partly its neighbours':
        `shares[b][j]` is how much of band b's side, with every gain at 0, is band j's side (a
        row adds up to 1). No two bands' sides have anything in common. Twelve passages that are
        all the same, and both splits alike.
    */
    width::Measured bandsSharing (const PerBand& widthsDb, const std::array<PerBand, bandCount>& shares)
    {
        auto measured = bandsAlone (widthsDb);

        for (auto* measure : { &measured.fir, &measured.tree })
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                auto& whole = measure->whole[b];
                whole.cross = {};

                for (size_t j = 0; j < bandCount; ++j)
                    whole.cross[static_cast<size_t> (StereoSeries::pairOf (static_cast<int> (j), static_cast<int> (j)))] = shares[b][j] * whole.side;

                for (auto& passage : measure->passages[b])
                    passage.cross = whole.cross;
            }
        }

        return measured;
    }

    /** The side of band b made `times` as strong in some of its passages: in a song, the
        choruses. (The sums over everything are left as they are.)
    */
    void widenPassages (width::Measured& measured, size_t b, std::initializer_list<size_t> which, double times)
    {
        for (auto* measure : { &measured.fir, &measured.tree })
        {
            for (const auto index : which)
            {
                auto& passage = measure->passages[b][index];
                passage.side *= times;

                for (auto& cross : passage.cross)
                    cross *= times;
            }
        }
    }

    /** The ceilings as the plan states them, in dB of side against mid: rho of +0.8, +0.6, +0.4
        and +0.2. Written out here, so that the tests do not take the solver's word for them.
    */
    constexpr PerBand statedCeilingDb { -9.5424, -6.0206, -3.6798, -1.7609 };

    //==============================================================================
    // "No band ends past its mono-safe ceiling", by the solver's own sums and on rendered audio.

    /** How far over `max (ceiling, before)` the bands read at the most: by the sums my mix was
        solved with, and on the output rendered and read again.
    */
    struct Over
    {
        double bySums = -100.0, rendered = -100.0;

        void take (const Over& other)
        {
            bySums = std::max (bySums, other.bySums);
            rendered = std::max (rendered, other.rendered);
        }
    };

    constexpr std::array<double, 4> amounts { 0.25, 0.5, 0.75, 1.0 };

    /** By the sums: every band of mine that is not thin, at each Amount, over all that counts
        and in the wide passages.
    */
    double overBySums (const width::Measured& mine, const StereoSolution& solution)
    {
        const PerBand unity {};
        auto over = -100.0;

        for (const auto split : bothSplits)
        {
            const auto& measure = mine.of (split);
            const auto gains = gainsOf (solution, split);

            for (const auto amount : amounts)
            {
                for (size_t b = 0; b < bandCount; ++b)
                {
                    if (measure.thin[b])
                        continue;

                    const auto now = atAmount (gains, amount);
                    over = std::max (over, width::outputWidthOf (measure.whole[b], now)
                                             - std::max (ceilingOf (b), width::outputWidthOf (measure.whole[b], unity)));

                    if (! measure.passages[b].empty())
                        over = std::max (over, width::widePassageOf (measure.passages[b], now)
                                                 - std::max (ceilingOf (b), width::widePassageOf (measure.passages[b], unity)));
                }
            }
        }

        return over;
    }

    /** What an output reads, band by band, through one split: all that counts, and the passage
        that one in ten is over.
    */
    struct Reading
    {
        explicit Reading (const StereoMeasure& measure)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                thin[b] = measure.thin[b];
                whole[b] = width::widthOf (measure.whole[b]);
                passages[b] = measure.passages[b].size();
                wide[b] = passages[b] > 0 ? width::wideWidthOf (measure.passages[b]) : 0.0;
            }
        }

        PerBand whole {}, wide {};
        std::array<size_t, bandCount> passages {};
        std::array<bool, bandCount> thin {};
    };

    /** Rendered: my audio through one split with the gains at each of `renderedAmounts`, each
        output split again and read, against `before`: the output with every gain at 0, read the
        same way.
    */
    double overRendered (const signals::Stereo& audio, const Reading& before, const StereoSolution& solution, Split split, double sampleRate,
                         const std::vector<double>& renderedAmounts)
    {
        std::vector<PerBand> sets;

        for (const auto amount : renderedAmounts)
            sets.push_back (atAmount (gainsOf (solution, split), amount));

        auto over = -100.0;

        for (const auto& output : width::scaleBandSides (audio, sets, split, sampleRate))
        {
            const Reading after (width::readThrough (output, split, sampleRate));

            for (size_t b = 0; b < bandCount; ++b)
            {
                if (before.thin[b] || after.thin[b])
                    continue;

                over = std::max (over, after.whole[b] - std::max (ceilingOf (b), before.whole[b]));

                if (before.passages[b] > 0 && after.passages[b] > 0)
                    over = std::max (over, after.wide[b] - std::max (ceilingOf (b), before.wide[b]));
            }
        }

        return over;
    }

    /** A narrow low and middle under a top band whose side lies 1 dB over its mid, or 1 dB under
        it: over its ceiling either way. Four layers of noise that keep to their own bands, as
        the design's probe made them: a low layer, two in the middle and a top from 6 kHz up
        (to 24 kHz, or as far as the sample rate goes), each as loud for every hertz of it at
        every sample rate.
    */
    signals::Stereo narrowUnderAWideTop (bool sideOverMid, double seconds = 14.0, double sampleRate = rate)
    {
        using width::Section;
        const auto count = static_cast<int> (std::lround (seconds * sampleRate));
        const auto lp = [sampleRate] (double hz) { return Section::lowPass (sampleRate, hz); };
        const auto hp = [sampleRate] (double hz) { return Section::highPass (sampleRate, hz); };

        signals::Stereo signal;
        signal.left.assign (static_cast<size_t> (count), 0.0f);
        signal.right = signal.left;

        const auto add = [&signal, count, sampleRate] (std::uint32_t seed, std::initializer_list<Section> sections, double levelDb, double widthDb)
        {
            // White noise is as loud as its sample rate is wide: brought to what it is at 48 kHz.
            const auto layer = width::withWidth (width::filtered (width::noise (count, seed), sections),
                                                 width::filtered (width::noise (count, seed + 1000u), sections), widthDb);
            width::addTo (signal, layer, 0.5 * signals::dbToGain (levelDb) * std::sqrt (sampleRate / 48000.0));
        };

        add (41, { lp (100.0) }, 0.0, -22.0);
        add (43, { hp (150.0), lp (700.0), lp (700.0) }, 0.0, -14.0);
        add (45, { hp (900.0), hp (900.0), lp (3500.0), lp (3500.0) }, -3.0, -12.0);

        if (sampleRate > 48001.0)
            add (47, { hp (6000.0), hp (6000.0), lp (24000.0), lp (24000.0) }, -8.0, sideOverMid ? 1.0 : -1.0);
        else
            add (47, { hp (6000.0), hp (6000.0) }, -8.0, sideOverMid ? 1.0 : -1.0);

        return signal;
    }

    constexpr PerBand middleAskedWider { 0.0, 4.0, 4.0, 0.0 };

    /** The sixteen pairs of audio: six mixes of mine against wide, uneven and narrow references. */
    constexpr int numMixes = 6, numReferences = 4;
    constexpr int asksTheMiddleWider = -1;          // in place of a reference: bands 2 and 3 asked 4 dB wider
    constexpr int widePassages = 2, topOverItsMid = 3, topOverItsCeiling = 4;

    struct PairOf { int mine, reference; };

    constexpr std::array<PairOf, 16> pairs {{ { 0, 0 }, { 0, 1 }, { 0, 2 }, { 0, 3 },
                                              { 1, 0 }, { 1, 2 },
                                              { widePassages, 0 }, { widePassages, 1 }, { widePassages, 3 },
                                              { topOverItsMid, asksTheMiddleWider }, { topOverItsMid, 0 },
                                              { topOverItsCeiling, asksTheMiddleWider }, { topOverItsCeiling, 0 },
                                              { 5, 0 }, { 5, 1 }, { 5, 2 } }};

    signals::Stereo mixOf (int which, double seconds, double sampleRate)
    {
        switch (which)
        {
            case 0:  return width::music (seconds, 11, { -12.0, -12.0, -12.0, -12.0 }, sampleRate);
            case 1:  return width::music (seconds, 12, { -9.0, -7.0, -5.0, -3.0 }, sampleRate);                // every band near its ceiling
            case 2:  return width::song (seconds, 13, { -16.0, -14.0, -12.0, -12.0 }, { 0.0, 6.0, 7.0, 7.0 }, 3.0, sampleRate);
            case 3:  return narrowUnderAWideTop (true, seconds, sampleRate);
            case 4:  return narrowUnderAWideTop (false, seconds, sampleRate);
            default: return width::music (seconds, 15, { -3.0, -12.0, -1.0, -12.0 }, sampleRate);              // two bands over their ceilings
        }
    }

    signals::Stereo referenceOf (int which, double seconds, double sampleRate)
    {
        switch (which)
        {
            case 0:  return width::music (seconds, 21, { -5.0, -3.0, -2.0, -1.0 }, sampleRate);
            case 1:  return width::music (seconds, 22, { -12.0, -8.0, -2.0, -8.0 }, sampleRate);
            case 2:  return width::music (seconds, 23, { -20.0, -4.0, -12.0, -1.0 }, sampleRate);
            default: return width::music (seconds, 24, { -2.0, -1.5, -1.0, -1.0 }, sampleRate);
        }
    }

    /** A pair as the solver is given it. */
    struct PairSums
    {
        width::Measured mine;
        ReferenceStereo reference;
    };

    /** The sixteen pairs at 48 kHz, 14 s each, as sums: kept by whichever test makes them first. */
    std::vector<PairSums>& pairSumsKept()
    {
        static std::vector<PairSums> kept;
        return kept;
    }

    constexpr double pairSeconds = 14.0;

    struct Solved
    {
        PairOf pair {};
        StereoSolution solution;
        StereoSolveStats stats;
        Over over;
    };

    /** Some of the sixteen pairs at one sample rate: each solved, checked by its sums at every
        Amount, and (unless `renderedAmounts` is empty) rendered at those Amounts through both
        splits and read again.
    */
    std::vector<Solved> solvePairs (double sampleRate, double seconds, const std::vector<double>& renderedAmounts,
                                    const std::vector<size_t>& which)
    {
        const auto wanted = [&which] (int mine, int reference)
        {
            for (const auto index : which)
                if (pairs[index].mine == mine && (reference == pairs[index].reference || mine < 0))
                    return true;

            return false;
        };

        std::array<ReferenceStereo, numReferences> references;

        for (int r = 0; r < numReferences; ++r)
        {
            auto needed = false;

            for (const auto index : which)
                needed = needed || pairs[index].reference == r;

            if (needed)
                references[static_cast<size_t> (r)] = width::measureReference (referenceOf (r, seconds, sampleRate), sampleRate);
        }

        std::vector<Solved> all;
        std::vector<PairSums> sums;

        for (int m = 0; m < numMixes; ++m)
        {
            auto needed = false;

            for (const auto index : which)
                needed = needed || pairs[index].mine == m;

            if (! needed)
                continue;

            const auto audio = mixOf (m, seconds, sampleRate);
            const auto mine = width::measureMine (audio, sampleRate);
            std::vector<Reading> before;

            if (! renderedAmounts.empty())
                for (const auto split : bothSplits)
                    before.emplace_back (width::readThrough (width::scaleBandSides (audio, PerBand {}, split, sampleRate), split, sampleRate));

            for (const auto& pair : pairs)
            {
                if (pair.mine != m || ! wanted (pair.mine, pair.reference))
                    continue;

                const auto reference = pair.reference == asksTheMiddleWider ? referenceAsking (mine, middleAskedWider)
                                                                            : references[static_cast<size_t> (pair.reference)];
                Solved solved;
                solved.pair = pair;
                solved.solution = solve (mine, reference, &solved.stats);
                solved.over.bySums = overBySums (mine, solved.solution);

                if (! renderedAmounts.empty())
                    for (const auto split : bothSplits)
                        solved.over.rendered = std::max (solved.over.rendered,
                                                         overRendered (audio, before[indexOf (split)], solved.solution, split, sampleRate, renderedAmounts));

                all.push_back (solved);
                sums.push_back ({ mine, reference });
            }
        }

        if (which.size() == pairs.size() && sampleRate > 47999.0 && sampleRate < 48001.0 && seconds > pairSeconds - 0.01 && seconds < pairSeconds + 0.01)
            pairSumsKept() = std::move (sums);

        return all;
    }

    std::vector<size_t> everyPair()
    {
        std::vector<size_t> all (pairs.size());

        for (size_t i = 0; i < all.size(); ++i)
            all[i] = i;

        return all;
    }

    /** The sixteen pairs at 48 kHz as sums, made now if no test has made them yet. */
    const std::vector<PairSums>& pairSums()
    {
        if (pairSumsKept().empty())
            solvePairs (rate, pairSeconds, {}, everyPair());

        return pairSumsKept();
    }

    //==============================================================================

    // A side that lies at a crossover: tests 60 and 63.

    /** A broadband mid in both channels alike, and a side that is only there from 90 to 200 Hz:
        in the overlap of bands 1 and 2, so that either band's gain moves both.
    */
    signals::Stereo sideAtTheLowCrossover (double seconds)
    {
        const auto count = static_cast<int> (std::lround (seconds * rate));
        const auto mid = width::midOf (width::music (seconds, 51, { -200.0, -200.0, -200.0, -200.0 }));
        return width::withWidth (mid, width::bandNoise (count, 52, 90.0, 200.0), -13.0);
    }

    constexpr std::array<PerBand, 3> crossoverAsks {{ { -2.0, 2.0, 0.0, 0.0 }, { 0.0, 3.0, 0.0, 0.0 }, { -3.0, 0.0, 0.0, 0.0 } }};

    //==============================================================================
    // A band that sounds only now and then: test 62.

    /** A passage, and how far the next one starts after it, at 48 kHz, in samples: 122 and 61
        blocks of 37 cells of 32 samples.
    */
    constexpr int passageHopSamples = 61 * 37 * 32;

    /** A bed that never stops and has nothing over 1 kHz in it (bands 1 to 3), and a top from
        6 kHz up (band 4 alone) that sounds for the first 0.3 s of every step from one passage to
        the next: 12 s of it in a minute, enough to match with, and a fifth of every 3 s passage,
        so that none is kept. Where a passage is named in `dense` the top also sounds for 1.5 s
        on end in it, which makes that passage one that is kept (0.6 of it is sound) and neither
        of the two it shares its halves with (0.4); in `widePassage` that stretch's side is
        `wideDb` louder. Dense passages are three or more apart.
    */
    class BedUnderAShortTop
    {
    public:
        BedUnderAShortTop (double seconds, double topWidthDb)
            : count (static_cast<int> (std::lround (seconds * rate))),
              bed (width::withWidth (width::bandNoise (count, 71, 0.0, 1000.0), width::bandNoise (count, 72, 0.0, 1000.0), -12.0)),
              top (width::withWidth (width::bandNoise (count, 73, 6000.0, 0.0), width::bandNoise (count, 74, 6000.0, 0.0), topWidthDb))
        {
            signals::scale (bed, 0.25 / std::sqrt (width::powerOf (bed.left)));
            signals::scale (top, 0.12 / std::sqrt (width::powerOf (top.left)));
        }

        signals::Stereo with (const std::vector<int>& dense = {}, int widePassage = -1, double wideDb = 0.0) const
        {
            static constexpr int shortSound = 14400, denseFrom = 43334, denseLength = 72000;
            static constexpr int fade = 96;             // 2 ms in and out: a burst is not a click

            // How loud the top is at each sample, and how much louder its side: a sound that
            // begins while another still lasts is not added to it.
            std::vector<float> level (static_cast<size_t> (count), 0.0f), sideGain (static_cast<size_t> (count), 1.0f);

            const auto sound = [this, &level, &sideGain] (int from, int length, double side)
            {
                for (int i = 0; i < length && from + i < count; ++i)
                {
                    const auto n = static_cast<size_t> (from + i);
                    level[n] = std::max (level[n], static_cast<float> (std::min (1.0, std::min (i + 1, length - i) / static_cast<double> (fade))));
                    sideGain[n] = std::max (sideGain[n], static_cast<float> (side));
                }
            };

            for (int passage = 0; passage * passageHopSamples < count; ++passage)
            {
                sound (passage * passageHopSamples, shortSound, 1.0);

                if (std::find (dense.begin(), dense.end(), passage) != dense.end())
                    sound (passage * passageHopSamples + denseFrom, denseLength, passage == widePassage ? signals::dbToGain (wideDb) : 1.0);
            }

            auto signal = bed;

            for (size_t n = 0; n < signal.left.size(); ++n)
            {
                const auto m = 0.5f * (top.left[n] + top.right[n]);
                const auto s = 0.5f * (top.left[n] - top.right[n]) * sideGain[n];
                signal.left[n] += level[n] * (m + s);
                signal.right[n] += level[n] * (m - s);
            }

            return signal;
        }

    private:
        const int count;
        signals::Stereo bed, top;
    };

    //==============================================================================
    // A click, and a moment that is loud and wide: test 22 and the test beside test 3.

    /** The loudest 50 ms of a signal, both channels together, as a mean power. */
    double loudestMomentOf (const signals::Stereo& signal)
    {
        static constexpr size_t moment = 2400;
        double loudest = 0.0;

        for (size_t start = 0; start + moment <= signal.left.size(); start += moment / 2)
        {
            double power = 0.0;

            for (size_t i = start; i < start + moment; ++i)
                power += static_cast<double> (signal.left[i]) * static_cast<double> (signal.left[i])
                         + static_cast<double> (signal.right[i]) * static_cast<double> (signal.right[i]);

            loudest = std::max (loudest, power / static_cast<double> (moment));
        }

        return loudest;
    }

    enum class Burst { inTheMiddle, inOneChannel, differentInEachChannel };

    /** The signal with a burst of noise added from sample `at` on: `length` samples of it,
        `overDb` over what is given as the signal's loudest 50 ms.
    */
    signals::Stereo withBurst (signals::Stereo signal, double loudest, size_t at, int length, double overDb, Burst kind, std::uint32_t seed = 56)
    {
        const auto noise = signals::noise (length, seed, 1.0);
        signals::Stereo burst;
        burst.left = noise.left;
        burst.right = kind == Burst::inTheMiddle ? noise.left
                    : kind == Burst::inOneChannel ? std::vector<float> (noise.left.size(), 0.0f)
                                                  : noise.right;
        const auto level = std::sqrt (signals::dbToGain (2.0 * overDb) * loudest / (width::powerOf (burst.left) + width::powerOf (burst.right)));

        for (size_t i = 0; i < burst.left.size() && at + i < signal.left.size(); ++i)
        {
            signal.left[at + i] += static_cast<float> (level * static_cast<double> (burst.left[i]));
            signal.right[at + i] += static_cast<float> (level * static_cast<double> (burst.right[i]));
        }

        return signal;
    }

    /** A band's ten cross sums added up as they are: nothing where they were not written. */
    double crossSumsTogether (const StereoSums& sums)
    {
        double total = 0.0;

        for (const auto cross : sums.cross)
            total += std::abs (cross);

        return total;
    }

    /** How far the two answers' gains are apart at the most, in dB. */
    double mostMoved (const StereoSolution& one, const StereoSolution& other)
    {
        double most = 0.0;

        for (size_t split = 0; split < one.bands.size(); ++split)
            for (size_t b = 0; b < bandCount; ++b)
                most = std::max (most, std::abs (static_cast<double> (one.bands[split][b].sideDb) - static_cast<double> (other.bands[split][b].sideDb)));

        return most;
    }

    /** True when the measure held no block of any band: every block counted with all it has.
        (Under a billionth of a decibel is the last digits of two sums, not a block that was held.)
    */
    bool nothingWasHeld (const width::Measured& measured)
    {
        for (const auto& split : measured.heldDb)
            for (const auto held : split)
                if (held > 1.0e-9)
                    return false;

        return true;
    }

    /** One block of a series that no audio made: its mid's power and its side's. */
    struct MadeUpBlock
    {
        double mid, side;
    };

    /** A block of so much power, its side so many dB against its mid. */
    MadeUpBlock blockAt (double widthDb, double power)
    {
        const auto sideOverMid = signals::dbToGain (2.0 * widthDb);
        return { power / (1.0 + sideOverMid), power * sideOverMid / (1.0 + sideOverMid) };
    }

    /** A made-up series, measured as the stereo match measures one: band 3 is these blocks, the
        other bands a steady, narrow sound, and every cell counts. No band's side reaches into
        another band, so with a side gain a band's side is its own times that gain: `gainsDb`
        makes this the series of the output, and its measure the output read again.
    */
    StereoMeasure measureOfBlocks (const std::vector<MadeUpBlock>& blocksOfBandThree, const PerBand& gainsDb)
    {
        static constexpr int blockCells = 37;
        static constexpr double cellRate = 1500.0;
        const auto blocks = blocksOfBandThree.size();

        StereoSeries series;
        CountedCells cells;
        series.blockCells = blockCells;

        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto gain = signals::dbToGain (2.0 * gainsDb[b]);
            series.mid[b].assign (blocks, 0.9f);
            series.side[b].assign (blocks, static_cast<float> (0.01 * gain));
            series.lean[b].assign (blocks, 0.0f);

            if (b == 2)
            {
                for (size_t n = 0; n < blocks; ++n)
                {
                    series.mid[b][n] = static_cast<float> (blocksOfBandThree[n].mid);
                    series.side[b][n] = static_cast<float> (blocksOfBandThree[n].side * gain);
                }
            }

            for (auto& pair : series.cross[b])
                pair.assign (blocks, 0.0f);

            series.cross[b][static_cast<size_t> (StereoSeries::pairOf (static_cast<int> (b), static_cast<int> (b)))] = series.side[b];

            cells.counted[b].assign (blocks * static_cast<size_t> (blockCells), char { 1 });
            cells.seconds[b] = static_cast<float> (static_cast<double> (blocks) * blockCells / cellRate);
            cells.thin[b] = false;
        }

        return measureStereo (series, cells, cellRate);
    }

    //==============================================================================

    // Saved answers, as rows of whole numbers.

    std::vector<int> numbersOf (const std::vector<std::uint8_t>& bytes)
    {
        PackedReader reader (bytes.data(), bytes.size());
        std::vector<int> numbers (bytes.size() / 2);

        for (auto& number : numbers)
            number = reader.next();

        return numbers;
    }

    std::vector<std::uint8_t> bytesOf (const std::vector<int>& numbers)
    {
        PackedWriter writer (numbers.size());

        for (const auto number : numbers)
            writer.addWhole (number);

        return writer.getBytes();
    }

    std::vector<std::uint8_t> packed (const StereoSolution& solution)
    {
        PackedWriter writer (static_cast<size_t> (packedStereoBytes / 2));
        packStereo (solution, writer);
        return writer.getBytes();
    }

    std::vector<std::uint8_t> packed (const ReferenceStereo& reference)
    {
        PackedWriter writer (static_cast<size_t> (packedReferenceStereoBytes / 2));
        packReferenceStereo (reference, writer);
        return writer.getBytes();
    }

    bool unpacksAsASolution (const std::vector<std::uint8_t>& bytes)
    {
        PackedReader reader (bytes.data(), bytes.size());
        StereoSolution solution;
        return unpackStereo (reader, solution);
    }

    bool unpacksAsAReference (const std::vector<std::uint8_t>& bytes)
    {
        PackedReader reader (bytes.data(), bytes.size());
        ReferenceStereo reference;
        return unpackReferenceStereo (reader, reference);
    }

    /** Where a band's numbers are in a saved answer: seven for each band, split after split. */
    constexpr size_t numbersInABand = 7;
    enum Field : size_t { sideField, askedField, mineField, referenceField, afterField, rhoField, reasonField };
    constexpr size_t noteAt = 56;

    size_t at (size_t split, size_t band, Field field)      { return (split * bandCount + band) * numbersInABand + field; }
}

//==============================================================================
PROREF_TEST (stereoSumsLeaveTheDynamicsCellsAsTheyWere)
{
    // The stereo sums are taken beside the dynamics' cells, from the same bands. The cells are
    // the same numbers, bit for bit, whether the sums are wanted or not (two runs of one binary),
    // and the sums are the same however the audio is handed over.
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        const auto signal = width::song (4.0, 3, { -12.0, -9.0, -6.0, -3.0 }, { 0.0, 3.0, 3.0, 3.0 }, 1.0, sampleRate);

        for (const auto split : bothSplits)
        {
            const auto plain = width::written (signal, split, StereoWanted::none, sampleRate);
            const auto withSums = width::written (signal, split, StereoWanted::sums, sampleRate);
            const auto withCross = width::written (signal, split, StereoWanted::sumsAndCross, sampleRate);
            const auto inPieces = width::written (signal, split, StereoWanted::sumsAndCross, sampleRate, 777);

            CHECK (plain->stereo.mid[0].empty() && plain->stereo.cross[0][0].empty());
            CHECK (! withSums->stereo.mid[0].empty() && withSums->stereo.cross[0][0].empty());

            for (size_t b = 0; b < bandCount; ++b)
            {
                CHECK (! plain->series.up[b].empty());
                CHECK_MSG (plain->series.up[b] == withSums->series.up[b] && plain->series.down[b] == withSums->series.down[b]
                            && plain->series.up[b] == withCross->series.up[b] && plain->series.down[b] == withCross->series.down[b],
                           "band " << b + 1 << " at " << sampleRate << " Hz, " << nameOf (split) << ": the cells changed with the stereo sums");

                // A block is half a window of the dynamics, in whole cells.
                const auto blocks = plain->series.up[b].size() / static_cast<size_t> (withCross->stereo.blockCells);
                CHECK (withCross->stereo.mid[b].size() == blocks && withCross->stereo.side[b].size() == blocks && withCross->stereo.lean[b].size() == blocks);
                CHECK (withSums->stereo.mid[b] == withCross->stereo.mid[b] && withSums->stereo.side[b] == withCross->stereo.side[b]
                        && withSums->stereo.lean[b] == withCross->stereo.lean[b]);
                CHECK (inPieces->stereo.mid[b] == withCross->stereo.mid[b] && inPieces->stereo.side[b] == withCross->stereo.side[b]
                        && inPieces->stereo.lean[b] == withCross->stereo.lean[b]);

                for (size_t pair = 0; pair < withCross->stereo.cross[b].size(); ++pair)
                {
                    CHECK (withCross->stereo.cross[b][pair].size() == blocks);
                    CHECK (inPieces->stereo.cross[b][pair] == withCross->stereo.cross[b][pair]);
                }
            }

            CHECK (inPieces->stereo.input == withCross->stereo.input && withSums->stereo.input == withCross->stereo.input);
        }
    }
}

PROREF_TEST (stereoSumsForetellTheRenderedBand)
{
    // Three sums of a band (mid squared, side squared, mid times side) say what the band is once
    // its side has a gain: how loud, and how alike its two channels are. Against the band itself,
    // rendered with that gain. The third sum is what tells the true correlation from rho: without
    // it a source that is louder in one channel reads as if its channels differed.
    static constexpr double seconds = 6.0;
    const auto count = static_cast<int> (seconds * rate);

    struct Named
    {
        const char* name;
        signals::Stereo signal;
    };

    std::vector<Named> cases;
    cases.push_back ({ "narrow", width::music (seconds, 3, { -18.0, -18.0, -18.0, -18.0 }) });
    cases.push_back ({ "medium", width::music (seconds, 4, { -9.0, -9.0, -9.0, -9.0 }) });
    cases.push_back ({ "wide", width::music (seconds, 5, { -3.0, -3.0, -3.0, -3.0 }) });
    cases.push_back ({ "right channel 6 dB down", withRightChannel (width::music (seconds, 6, { -9.0, -9.0, -9.0, -9.0 }), 0.5) });

    {
        // One source well to the left, in a room.
        auto panned = withRightChannel (withBothChannelsAlike (width::music (seconds, 7, { -9.0, -9.0, -9.0, -9.0 })), 0.3);
        const auto room = signals::noise (count, 8, 0.02);

        for (size_t i = 0; i < panned.left.size(); ++i)
        {
            panned.left[i] += room.left[i];
            panned.right[i] += room.right[i];
        }

        cases.push_back ({ "panned source with ambience", std::move (panned) });
    }

    cases.push_back ({ "left channel only", withRightChannel (width::music (seconds, 9, { -9.0, -9.0, -9.0, -9.0 }), 0.0) });
    cases.push_back ({ "one channel inverted", withRightChannel (width::music (seconds, 10, { -9.0, -9.0, -9.0, -9.0 }), -1.0) });
    cases.push_back ({ "mono", withBothChannelsAlike (width::music (seconds, 11, { -9.0, -9.0, -9.0, -9.0 })) });

    double worstCorrelation = 0.0, worstLevel = 0.0, mostLean = 0.0;

    for (const auto& named : cases)
    {
        for (const auto split : bothSplits)
        {
            const auto writer = width::written (named.signal, split, StereoWanted::sums);
            const auto bands = width::bandsOf (named.signal, split);
            const auto blocks = writer->stereo.mid[0].size();
            const auto samples = blocks * static_cast<size_t> (writer->stereo.blockCells * DynamicsLayout::cellSamples (rate));
            CHECK (blocks > 200 && samples <= named.signal.left.size());

            for (size_t b = 0; b < bandCount; ++b)
            {
                // The writer's sums over every block, and the band itself over the same samples.
                width::Sums sums;

                for (size_t n = 0; n < blocks; ++n)
                {
                    sums.mid += static_cast<double> (writer->stereo.mid[b][n]) / static_cast<double> (blocks);
                    sums.side += static_cast<double> (writer->stereo.side[b][n]) / static_cast<double> (blocks);
                    sums.lean += static_cast<double> (writer->stereo.lean[b][n]) / static_cast<double> (blocks);
                }

                auto band = bands[b];
                band.left.resize (samples);
                band.right.resize (samples);
                const auto before = width::channelsOf (band);
                mostLean = std::max (mostLean, std::abs (sums.lean) / std::max (std::sqrt (sums.mid * sums.side), 1.0e-30));

                for (const auto gainDb : { -12.0, -6.0, 3.0, 6.0 })
                {
                    const auto w = signals::dbToGain (gainDb);
                    const auto rendered = width::channelsOf (band, w);
                    const auto level = width::decibels (rendered.power()) - width::decibels (before.power());

                    worstLevel = std::max (worstLevel, std::abs (sums.levelAfterDb (w) - level));
                    CHECK_MSG (std::abs (sums.levelAfterDb (w) - level) <= 0.001,
                               named.name << ", " << nameOf (split) << ", band " << b + 1 << " at " << gainDb << " dB: level foretold "
                                          << sums.levelAfterDb (w) << " dB, rendered " << level);

                    // (With a channel next to silent there is no correlation to speak of.)
                    if (std::min (rendered.left, rendered.right) < 1.0e-9 * std::max (rendered.left, rendered.right))
                        continue;

                    worstCorrelation = std::max (worstCorrelation, std::abs (sums.correlationAfter (w) - rendered.correlation()));
                    CHECK_MSG (std::abs (sums.correlationAfter (w) - rendered.correlation()) <= 0.0002,
                               named.name << ", " << nameOf (split) << ", band " << b + 1 << " at " << gainDb << " dB: correlation foretold "
                                          << sums.correlationAfter (w) << ", rendered " << rendered.correlation());
                }
            }
        }
    }

    // The cases do lean: the third sum had something to say.
    CHECK_GREATER (mostLean, 0.99);
    std::printf ("    8 signals, 4 gains, 4 bands, both splits: the correlation foretold is within %.6f of the rendered band's, the level within %.5f dB (limits 0.0002 and 0.001)\n",
                 worstCorrelation, worstLevel);
}

PROREF_TEST (crossSumsAddUpToTheBandsSide)
{
    // Each band's side, split once more and added up over every pair of bands (a pair of two
    // different bands counts twice), is the band's side again: with every gain at 0 the cross
    // sums say what the side sums say.
    const std::array<signals::Stereo, 2> signals { width::music (20.0, 5, { -12.0, -8.0, -6.0, -4.0 }),
                                                   width::song (20.0, 6, { -14.0, -12.0, -10.0, -9.0 }, { 3.0, 6.0, 6.0, 6.0 }, 2.0) };
    const PerBand unity {};

    for (const auto& signal : signals)
    {
        for (const auto split : bothSplits)
        {
            const auto writer = width::written (signal, split, StereoWanted::sumsAndCross);
            const auto& stereo = writer->stereo;
            double worstBlock = 0.0, worstWhole = 0.0;

            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto blocks = stereo.side[b].size();
                double side = 0.0, total = 0.0, loudest = 0.0;
                CHECK (blocks > 700);

                for (size_t n = 0; n < blocks; ++n)
                    loudest = std::max (loudest, static_cast<double> (stereo.side[b][n]));

                for (size_t n = 0; n < blocks; ++n)
                {
                    double block = 0.0;

                    for (int j = 0; j < numBands; ++j)
                        for (int k = 0; k < numBands; ++k)
                            block += static_cast<double> (stereo.cross[b][static_cast<size_t> (StereoSeries::pairOf (j, k))][n]);

                    side += static_cast<double> (stereo.side[b][n]);
                    total += block;

                    // Block by block where the bands add up to the input itself. (The tree's add
                    // up to the input with its phase turned, which moves sound from one block
                    // into the next.) Blocks next to silent are left out: there the last digits
                    // of ten numbers are all there is.
                    if (split == Split::fir && static_cast<double> (stereo.side[b][n]) > 1.0e-3 * loudest)
                        worstBlock = std::max (worstBlock, std::abs (width::decibels (block) - width::decibels (static_cast<double> (stereo.side[b][n]))));
                }

                worstWhole = std::max (worstWhole, std::abs (width::decibels (total) - width::decibels (side)));
            }

            CHECK_MSG (worstWhole <= (split == Split::fir ? 0.001 : 0.003), nameOf (split) << ": the cross sums add up to " << worstWhole << " dB off the band's side");
            CHECK_MSG (worstBlock <= 0.002, "a block of the linear-phase split is " << worstBlock << " dB off");

            // As the solver adds them up: over what counts, and passage by passage. (Every block
            // with all it has: this music has no moment that is held.)
            const auto mine = width::measureMine (signal);
            const auto& measure = mine.of (split);
            CHECK (nothingWasHeld (mine));
            double worstCounted = 0.0, worstPassage = 0.0, worstLowPassage = 0.0;

            for (size_t b = 0; b < bandCount; ++b)
            {
                worstCounted = std::max (worstCounted, std::abs (width::outputWidthOf (measure.whole[b], unity) - width::widthOf (measure.whole[b])));
                CHECK (measure.passages[b].size() == 12);

                for (const auto& passage : measure.passages[b])
                {
                    const auto off = std::abs (width::outputWidthOf (passage, unity) - width::widthOf (passage));
                    (b == 0 ? worstLowPassage : worstPassage) = std::max (b == 0 ? worstLowPassage : worstPassage, off);
                }
            }

            CHECK_MSG (worstCounted <= (split == Split::fir ? 0.001 : 0.003), nameOf (split) << ": " << worstCounted << " dB off over what counts");
            CHECK_MSG (worstPassage <= (split == Split::fir ? 0.001 : 0.02), nameOf (split) << ": " << worstPassage << " dB off in a passage of bands 2 to 4");

            // The tree's bands add up to the input with its phase turned, and it is turned the
            // most at the lowest crossover: there some milliseconds of sound at a passage's two
            // ends are in one of its sums and not in the other. Nothing sets the two against
            // each other: what a band read before and what it reads after are both from the
            // cross sums.
            CHECK_MSG (worstLowPassage <= (split == Split::fir ? 0.001 : 0.1), nameOf (split) << ": " << worstLowPassage << " dB off in a passage of the low band");

            // And the solver's own word: with nothing asked it gives nothing, and what it says the
            // bands then read (from the cross sums) is what they read (from the side sums).
            const auto solution = solve (mine, width::measureReference (signal));
            CHECK (solution.valid && everyGainIsExactlyZero (solution));

            for (const auto& band : solution.bands[indexOf (split)])
                CHECK_NEAR (band.afterDb, band.mineDb, 0.0151);

            std::printf ("    %s: cross sums against side sums: %.4f dB over the capture, %.4f dB over what counts, in a passage %.4f dB (low band) and %.4f dB (the others)%s\n",
                         nameOf (split), worstWhole, worstCounted, worstLowPassage, worstPassage,
                         split == Split::fir ? " (limit 0.001)" : " (limits 0.003, 0.003, 0.1, 0.02)");

            if (split == Split::fir)
                std::printf ("    linear-phase, block by block: %.5f dB (limit 0.002)\n", worstBlock);
        }
    }
}

PROREF_TEST (crossSumsForetellTheOutputsWidth)
{
    // The plug-in's own bands, each band's side with a gain of its own, added up, split again and
    // measured: every band reads what the cross sums of the input said it would, though each
    // gain reaches into the bands beside its own.
    const auto mine = width::song (20.0, 9, { -12.0, -9.0, -14.0, -7.0 }, { 2.0, 4.0, 4.0, 4.0 }, 2.5);
    const auto measured = width::measureMine (mine);
    const PerBand gains { -12.0, 6.0, 3.0, 6.0 };

    // No block of this song is held to what a loud block weighs: where one is, the cross sums
    // are no longer exact (the next test).
    CHECK (nothingWasHeld (measured));

    for (const auto split : bothSplits)
    {
        const auto& measure = measured.of (split);
        const auto output = width::scaleBandSides (mine, gains, split);
        const auto read = width::readThrough (output, split);
        double worst = 0.0, worstWide = 0.0, mostMoved = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto foretold = width::outputWidthOf (measure.whole[b], gains);
            worst = std::max (worst, std::abs (width::widthOf (read.whole[b]) - foretold));
            mostMoved = std::max (mostMoved, std::abs (foretold - width::widthOf (measure.whole[b]) - gains[b]));
            CHECK_MSG (std::abs (width::widthOf (read.whole[b]) - foretold) <= 0.01,
                       nameOf (split) << ", band " << b + 1 << ": foretold " << foretold << " dB, rendered " << width::widthOf (read.whole[b]));

            CHECK (read.passages[b].size() == measure.passages[b].size() && ! read.passages[b].empty());

            if (read.passages[b].empty() || measure.passages[b].empty())
                continue;

            const auto foretoldWide = width::widePassageOf (measure.passages[b], gains);
            worstWide = std::max (worstWide, std::abs (width::wideWidthOf (read.passages[b]) - foretoldWide));
            CHECK_MSG (std::abs (width::wideWidthOf (read.passages[b]) - foretoldWide) <= 0.02,
                       nameOf (split) << ", band " << b + 1 << ": wide passage foretold " << foretoldWide << " dB, rendered " << width::wideWidthOf (read.passages[b]));
        }

        // The gains do reach into each other: a band does not simply move by its own gain.
        CHECK_GREATER (mostMoved, 0.5);

        // Block by block, where the bands add up to the input itself.
        if (split == Split::fir)
        {
            const auto in = width::written (mine, split, StereoWanted::sumsAndCross);
            const auto out = width::written (output, split, StereoWanted::sums);
            double worstBlock = 0.0;

            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto blocks = in->stereo.side[b].size();
                CHECK (out->stereo.side[b].size() == blocks);
                const auto loudest = static_cast<double> (*std::max_element (out->stereo.side[b].begin(), out->stereo.side[b].end()));

                for (size_t n = 0; n < blocks && n < out->stereo.side[b].size(); ++n)
                {
                    double foretold = 0.0;

                    for (int j = 0; j < numBands; ++j)
                        for (int k = 0; k < numBands; ++k)
                            foretold += signals::dbToGain (gains[static_cast<size_t> (j)]) * signals::dbToGain (gains[static_cast<size_t> (k)])
                                        * static_cast<double> (in->stereo.cross[b][static_cast<size_t> (StereoSeries::pairOf (j, k))][n]);

                    if (static_cast<double> (out->stereo.side[b][n]) > 1.0e-3 * loudest)
                        worstBlock = std::max (worstBlock, std::abs (width::decibels (foretold) - width::decibels (static_cast<double> (out->stereo.side[b][n]))));
                }
            }

            CHECK_MSG (worstBlock <= 0.005, "a block of the output's side is " << worstBlock << " dB off what the cross sums of that block said");
            std::printf ("    linear-phase, block by block: within %.5f dB (limit 0.005)\n", worstBlock);
        }

        std::printf ("    %s, gains -12 +6 +3 +6: rendered within %.4f dB of the cross sums' word, %.4f dB in the wide passage (limits 0.01 and 0.02); a band moves up to %.2f dB off its own gain\n",
                     nameOf (split), worst, worstWide, mostMoved);
    }

    // The same for gains the solver chose, by its own word of what the bands then read.
    const auto solution = solve (measured, referenceAsking (measured, { -3.0, 3.0, -2.0, 4.0 }));
    CHECK (solution.valid && solution.atWork());

    for (const auto split : bothSplits)
    {
        const auto read = width::readThrough (width::scaleBandSides (mine, gainsOf (solution, split), split), split);
        double worst = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            worst = std::max (worst, std::abs (width::widthOf (read.whole[b]) - static_cast<double> (solution.bands[indexOf (split)][b].afterDb)));
            CHECK_NEAR (width::widthOf (read.whole[b]), solution.bands[indexOf (split)][b].afterDb, 0.02);
        }

        std::printf ("    %s: the solver's \"after\" is within %.4f dB of the rendered output (limit 0.02)\n", nameOf (split), worst);
    }
}

PROREF_TEST (crossSumsForetellTheOutputWhereABlockIsHeld)
{
    // Where the measure holds a block (a moment far louder than the band's loud ones, and
    // short), the cross sums no longer say exactly what the output reads. The block's weight
    // goes by its own mid and side together; a side gain changes those, and so the output,
    // read again, weighs that block differently. A known limit, measured here: one loud, wide
    // moment of 150 ms in twenty seconds, 12 dB over the music's loudest 50 ms.
    //
    // A moment that lasts is no click: half a second of the same is more blocks than are ever
    // held, it counts with all it has, and the cross sums are exact again.
    //
    // Which way the output is off goes by the held block's width. Where it is wider than the
    // band's loud blocks and wider than the rest of the band, or narrower than both, a widened
    // band reads narrower than foretold: the two moments that come first. Where its width lies
    // between the two, a widened band reads wider than foretold: the case after them. And a
    // ceiling that holds by the capture's own sums is then passed by the output read again:
    // the made-up song at the end.
    const auto music = width::music (20.0, 55, { -9.0, -8.0, -8.0, -8.0 });
    const auto loudest = loudestMomentOf (music);
    static constexpr std::array<PerBand, 2> gainSets {{ { -12.0, 6.0, 3.0, 6.0 }, { -6.0, -12.0, -12.0, -12.0 } }};

    struct Moment
    {
        const char* name;
        int samples;
        Burst kind;
        bool held;
        double atLeast, limit;                          // how far off the cross sums' word the output reads
    };

    static constexpr std::array<Moment, 3> moments {{ { "a wide moment of 150 ms", 7200, Burst::differentInEachChannel, true, 0.1, 0.45 },
                                                      { "a moment of 150 ms in the middle", 7200, Burst::inTheMiddle, true, 0.03, 0.12 },
                                                      { "a wide moment of half a second", 24000, Burst::differentInEachChannel, false, 0.0, 0.01 } }};

    for (const auto& moment : moments)
    {
        const auto audio = withBurst (music, loudest, 480000, moment.samples, 12.0, moment.kind);
        const auto mine = width::measureMine (audio);
        double worst = 0.0, heldOfTheTop = 100.0;

        for (const auto split : bothSplits)
        {
            // The top band is where the moment is furthest over the music: 20 dB and more.
            heldOfTheTop = std::min (heldOfTheTop, mine.heldOf (split)[bandCount - 1]);

            const auto& measure = mine.of (split);
            const auto outputs = width::scaleBandSides (audio, std::vector<PerBand> (gainSets.begin(), gainSets.end()), split);

            for (size_t set = 0; set < gainSets.size(); ++set)
            {
                const auto read = width::readThrough (outputs[set], split);

                for (size_t b = 0; b < bandCount; ++b)
                {
                    const auto foretold = width::outputWidthOf (measure.whole[b], gainSets[set]);
                    const auto off = width::widthOf (read.whole[b]) - foretold;
                    worst = std::max (worst, std::abs (off));
                    CHECK_MSG (std::abs (off) <= moment.limit, moment.name << ", " << nameOf (split) << ", gain set " << set << ", band " << b + 1
                                                                           << ": foretold " << foretold << " dB, rendered " << width::widthOf (read.whole[b]));

                    // Both of these moments are of the one kind. The wide moment is wider than
                    // the band's loud blocks and wider than the rest of the band; the moment
                    // in the middle is narrower than both. A band that was widened then reads
                    // narrower than foretold, and one that was narrowed wider. (The other kind
                    // comes after this loop.)
                    if (moment.held && b > 0)
                        CHECK_MSG (set == 0 ? off < 0.011 : off > -0.011, moment.name << ", " << nameOf (split) << ", gain set " << set << ", band " << b + 1
                                                                                      << " reads " << off << " dB off what was foretold");
                }
            }
        }

        if (moment.held)
        {
            CHECK_GREATER (heldOfTheTop, 3.0);
            CHECK_GREATER (worst, moment.atLeast);
        }
        else
        {
            CHECK (nothingWasHeld (mine));
        }

        std::printf ("    %s, 12 dB over the loudest 50 ms of 20 s: %.2f dB of the top band's weight held; rendered within %.4f dB of the cross sums' word (limit %.2f)\n",
                     moment.name, heldOfTheTop, worst, moment.limit);
    }

    // The other kind, on audio. A wide bed (S/M -3 dB). In band 3, half a second of a mono
    // sound 6 dB over the bed: eighteen blocks, more than are ever held, so they are the band's
    // loud blocks. And a click of 150 ms, 26 dB over the bed, at -8 dB S/M: between the two.
    // The click is held. With band 3 widened it weighs less on the output than was foretold
    // (the mono blocks it is held against stay as they are, and the click has grown), and it
    // is narrower than the bed: band 3 reads WIDER than the cross sums said. Narrowed, it
    // reads narrower.
    {
        static constexpr size_t third = 2;
        static constexpr std::array<PerBand, 2> thirdAlone {{ { 0.0, 0.0, 6.0, 0.0 }, { 0.0, 0.0, -6.0, 0.0 } }};

        // A sound's power in band 3, a block: the two sounds are levelled by it.
        const auto inBandThree = [] (const StereoMeasure& measure)
        {
            const auto& sums = measure.whole[third];
            return (sums.mid + sums.side) / static_cast<double> (std::max (1, sums.blocks));
        };

        const auto bed = width::music (20.0, 55, { -3.0, -3.0, -3.0, -3.0 });
        const auto bedMeasured = width::measureMine (bed);
        const auto monoNoise = width::bandNoise (48000, 901, 1000.0, 4000.0);
        const signals::Stereo monoSound { monoNoise, monoNoise };
        const auto clickSound = width::withWidth (width::bandNoise (48000, 902, 1000.0, 4000.0), width::bandNoise (48000, 903, 1000.0, 4000.0), -8.0);
        auto audio = bed;

        const auto add = [&audio, &bedMeasured, &inBandThree] (const signals::Stereo& sound, size_t at, size_t length, double overDb)
        {
            const auto gain = std::sqrt (signals::dbToGain (2.0 * overDb) * inBandThree (bedMeasured.fir) / inBandThree (width::readThrough (sound, Split::fir)));

            for (size_t i = 0; i < length; ++i)
            {
                audio.left[at + i] += static_cast<float> (gain * static_cast<double> (sound.left[i]));
                audio.right[at + i] += static_cast<float> (gain * static_cast<double> (sound.right[i]));
            }
        };

        add (monoSound, 240000, 21600, 6.0);
        add (clickSound, 528311, 7200, 26.0);

        const auto mine = width::measureMine (audio);
        CHECK (nothingWasHeld (bedMeasured));

        for (const auto split : bothSplits)
        {
            const auto outputs = width::scaleBandSides (audio, std::vector<PerBand> (thirdAlone.begin(), thirdAlone.end()), split);
            std::array<double, 2> off {};

            for (size_t set = 0; set < thirdAlone.size(); ++set)
                off[set] = width::widthOf (width::readThrough (outputs[set], split).whole[third])
                           - width::outputWidthOf (mine.of (split).whole[third], thirdAlone[set]);

            // The click is what is held: the bed alone has no such block.
            CHECK_GREATER (mine.heldOf (split)[third], 3.0);

            CHECK_MSG (off[0] > 0.045 && off[0] < 0.08, nameOf (split) << ", band 3 widened by 6 dB reads " << off[0] << " dB off what was foretold");
            CHECK_MSG (off[1] < -0.025 && off[1] > -0.045, nameOf (split) << ", band 3 narrowed by 6 dB reads " << off[1] << " dB off what was foretold");
            std::printf ("    a click between the band's mono loud blocks and its wide bed, %s: %.2f dB of band 3's weight held; widened by 6 dB it reads %+.4f dB against the cross sums' word (wider: from +0.045 to +0.08), narrowed by 6 dB %+.4f dB (from -0.045 to -0.025)\n",
                         nameOf (split), mine.heldOf (split)[third], off[0], off[1]);
        }
    }

    // And what that does to a ceiling, through the solver, on a made-up series (band 3's side
    // is its own): twenty seconds at -13 dB S/M with one chorus at -7 dB, its second quarter.
    // In the chorus a drum, mono and 6 dB over the song, in fifteen blocks: the band's loud
    // blocks. And a click of six blocks, 26 dB over the song, at -11 dB S/M: between the drum
    // and the chorus. Band 3 is asked for all the room. By the capture's own sums the ceiling
    // holds with its 0.05 dB of room; the output read again is over it in the passage the
    // ceiling is held on. The song without the click reads exactly what was foretold.
    {
        static constexpr size_t third = 2, blocks = 810, chorus = blocks / 4;
        static constexpr PerBand asked { 0.0, 0.0, 6.0, 0.0 };
        std::vector<MadeUpBlock> song (blocks);

        for (size_t n = 0; n < blocks; ++n)
            song[n] = blockAt (n >= chorus && n < 2 * chorus ? -7.0 : -13.0, 1.0);

        auto withDrumAndClick = song;

        for (size_t i = 0; i < 15; ++i)
            withDrumAndClick[chorus + 30 + 2 * i] = { 4.0, 0.0 };

        for (size_t i = 0; i < 6; ++i)
            withDrumAndClick[chorus + 100 + i] = blockAt (-11.0, 400.0);

        struct Read
        {
            double gainDb, overBySums, overReadAgain, offForetold;
        };

        const auto solvedAndReadAgain = [] (const std::vector<MadeUpBlock>& series)
        {
            const auto measure = measureOfBlocks (series, {});
            const width::Measured capture { measure, measure, {}, {} };
            const auto solution = solve (capture, referenceAsking (capture, asked));
            const auto gains = gainsOf (solution, Split::fir);
            const auto output = measureOfBlocks (series, gains);
            const auto limit = std::max (ceilingOf (third), width::wideWidthOf (measure.passages[third]));

            return Read { gains[third], overBySums (capture, solution), width::wideWidthOf (output.passages[third]) - limit,
                          width::wideWidthOf (output.passages[third]) - width::widePassageOf (measure.passages[third], gains) };
        };

        const auto plain = solvedAndReadAgain (song), clicked = solvedAndReadAgain (withDrumAndClick);

        // Nothing held: the output reads what was foretold, and the ceiling holds either way.
        CHECK_NEAR (plain.offForetold, 0.0, 1.0e-5);
        CHECK_MSG (plain.overBySums <= roomDb && plain.overReadAgain <= roomDb + 1.0e-5,
                   "the song alone ends " << plain.overBySums << " dB over its ceiling by its sums and " << plain.overReadAgain << " dB read again");

        // The click held: by the capture's own sums the ceiling holds; read again it does not.
        CHECK_MSG (clicked.overBySums <= roomDb, "by the capture's own sums band 3 ends " << clicked.overBySums << " dB over its ceiling");
        CHECK_MSG (clicked.overReadAgain > 0.11 && clicked.overReadAgain < 0.17, "read again band 3 ends " << clicked.overReadAgain << " dB over its ceiling");
        CHECK_GREATER (clicked.offForetold, 0.05);
        std::printf ("    a made-up song, band 3 asked for all the room: alone it is given %+.2f dB and ends %+.3f dB over its ceiling by its own sums, %+.3f dB read again; with a mono drum and a click between the drum and the chorus %+.2f dB, %+.3f dB by the capture's own sums (the room is 0.05) and %+.3f dB read again (from +0.11 to +0.17)\n",
                     plain.gainDb, plain.overBySums, plain.overReadAgain, clicked.gainDb, clicked.overBySums, clicked.overReadAgain);
    }

    // How many blocks may be over the loud level: one in a hundred, and at least twelve. In
    // twenty seconds (810 blocks) that is the twelve: a moment of eleven blocks is held, which
    // one in a hundred alone (eight) would take for the music. In a minute (2432 blocks) it is
    // twenty-four: a moment of seventeen blocks is held, which twelve alone would not.
    {
        const auto elevenBlocks = width::measureMine (withBurst (music, loudest, 480000, 11 * 1184, 12.0, Burst::differentInEachChannel));
        const auto minute = width::music (60.0, 55, { -9.0, -8.0, -8.0, -8.0 });
        const auto seventeenBlocks = width::measureMine (withBurst (minute, loudestMomentOf (minute), 1440000, 17 * 1184, 12.0, Burst::differentInEachChannel));

        for (const auto split : bothSplits)
        {
            CHECK_MSG (elevenBlocks.heldOf (split)[3] > 1.0, nameOf (split) << ": eleven loud blocks in 20 s, " << elevenBlocks.heldOf (split)[3] << " dB of the top band held");
            CHECK_MSG (seventeenBlocks.heldOf (split)[3] > 1.0, nameOf (split) << ": seventeen loud blocks in a minute, " << seventeenBlocks.heldOf (split)[3] << " dB of the top band held");
        }

        std::printf ("    eleven loud blocks in 20 s: %.2f dB of the top band's weight held; seventeen in a minute: %.2f dB\n",
                     elevenBlocks.heldOf (Split::fir)[3], seventeenBlocks.heldOf (Split::fir)[3]);
    }
}

PROREF_TEST (noBlockWeighsMoreThanALoudOne)
{
    // The rule of the loud blocks by its numbers, on a series made up for it: blocks of power 1
    // (side a third of the mid) and among them a few of power 100 that are nearly all side. The
    // few are held to 6 dB over the others, mid, side, lean and cross sums alike, when there
    // are no more of them than a click can be: one block in a hundred, and at least twelve;
    // but never more than one block in thirty-two. One more than that, and they are the music.
    // The hundred is held from both sides: twenty loud blocks in 2000 are a click, which one
    // in a hundred and one would take for the music; twenty in 1980 are the music, which one
    // in ninety-nine would take for a click.
    struct Case
    {
        int blocks, loud;
        bool held;
    };

    static constexpr std::array<Case, 13> cases {{ { 500, 12, true },   { 500, 13, false },     // at least twelve
                                                   { 2000, 20, true },  { 2000, 21, false },    // one in a hundred
                                                   { 1980, 20, false },                         // and not one in ninety-nine
                                                   { 64, 2, true },     { 64, 3, false },       // one in thirty-two
                                                   { 400, 12, true },   { 383, 12, false },
                                                   { 20, 1, false },    { 5, 1, false },
                                                   { 1, 1, false },     { 1, 0, false } }};

    static constexpr int blockCells = 37;
    static constexpr size_t band = 2, own = 7;          // band 3, and where its own cross sum lies
    static constexpr float quietMid = 0.75f, quietSide = 0.25f, loudMid = 25.0f, loudSide = 75.0f;
    const auto mostOver = std::pow (10.0, 0.6);
    CHECK (StereoSeries::pairOf (2, 2) == static_cast<int> (own));

    for (const auto& c : cases)
    {
        StereoSeries series;
        CountedCells cells;
        series.blockCells = blockCells;
        const auto blocks = static_cast<size_t> (c.blocks);
        std::vector<char> isLoud (blocks, 0);

        for (int i = 0; i < c.loud; ++i)
            isLoud[(static_cast<size_t> (i) * blocks) / static_cast<size_t> (c.loud) + (blocks > 40 ? size_t { 3 } : size_t { 0 })] = 1;

        for (size_t b = 0; b < bandCount; ++b)
        {
            series.mid[b].assign (blocks, quietMid);
            series.side[b].assign (blocks, quietSide);
            series.lean[b].assign (blocks, 0.1f);

            for (auto& pair : series.cross[b])
                pair.assign (blocks, 0.0f);

            cells.counted[b].assign (blocks * static_cast<size_t> (blockCells), char { 1 });
            cells.seconds[b] = static_cast<float> (c.blocks) * 37.0f / 1500.0f;
            cells.thin[b] = c.blocks < 400;
        }

        for (size_t n = 0; n < blocks; ++n)
        {
            if (isLoud[n] != 0)
            {
                series.mid[band][n] = loudMid;
                series.side[band][n] = loudSide;
                series.lean[band][n] = 10.0f;
            }

            series.cross[band][own][n] = series.side[band][n];
        }

        const auto measure = measureStereo (series, cells, 1500.0);

        // By the test's own arithmetic, over any run of blocks.
        const auto weight = c.held ? mostOver / 100.0 : 1.0;
        const auto expected = [&isLoud, weight] (size_t from, size_t to)
        {
            StereoSums sums;

            for (size_t n = from; n < to; ++n)
            {
                const auto loud = isLoud[n] != 0;
                sums.mid += loud ? weight * static_cast<double> (loudMid) : static_cast<double> (quietMid);
                sums.side += loud ? weight * static_cast<double> (loudSide) : static_cast<double> (quietSide);
                sums.lean += loud ? weight * 10.0 : static_cast<double> (0.1f);
                ++sums.blocks;
            }

            return sums;
        };

        const auto same = [] (const StereoSums& got, const StereoSums& want)
        {
            const auto alike = [] (double a, double b) { return std::abs (a - b) <= 1.0e-9 * std::abs (b); };
            return got.blocks == want.blocks && alike (got.mid, want.mid) && alike (got.side, want.side) && alike (got.lean, want.lean)
                   && alike (got.cross[own], want.side);
        };

        const auto whole = expected (0, blocks);
        CHECK_MSG (same (measure.whole[band], whole), c.blocks << " blocks, " << c.loud << " loud: mid " << measure.whole[band].mid << " (" << whole.mid
                                                                      << "), side " << measure.whole[band].side << " (" << whole.side << ")");

        // The passages hold their blocks by the same weights: 122 blocks, every 61.
        CHECK (measure.passages[band].size() == (blocks >= 122 ? (blocks - 122) / 61 + 1 : 0));

        for (size_t passage = 0; passage < measure.passages[band].size(); ++passage)
            CHECK_MSG (same (measure.passages[band][passage], expected (passage * 61, passage * 61 + 122)),
                       c.blocks << " blocks, " << c.loud << " loud: passage " << passage);

        // A band without loud blocks is added up as it is, whatever is held beside it.
        CHECK (measure.whole[0].blocks == c.blocks);
        CHECK_NEAR (measure.whole[0].mid, static_cast<double> (c.blocks) * static_cast<double> (quietMid), 1.0e-9 * static_cast<double> (c.blocks));
        CHECK_NEAR (measure.whole[0].side, static_cast<double> (c.blocks) * static_cast<double> (quietSide), 1.0e-9 * static_cast<double> (c.blocks));
    }

    // What that does to a width: twelve such blocks in 500, counted in full, would put the
    // band's side over its mid. Held, it reads a decibel wider than without them.
    std::printf ("    12 loud, wide blocks in 500: counted in full the band would read %+.2f dB S/M; held to 6 dB over the others it reads %+.2f dB (without them %+.2f)\n",
                 10.0 * std::log10 ((488.0 * 0.25 + 12.0 * 75.0) / (488.0 * 0.75 + 12.0 * 25.0)),
                 10.0 * std::log10 ((488.0 * 0.25 + 12.0 * 0.75 * mostOver) / (488.0 * 0.75 + 12.0 * 0.25 * mostOver)),
                 10.0 * std::log10 (1.0 / 3.0));
}

PROREF_TEST (stereoMatchRecoversKnownSideFactors)
{
    // The reference is my music with each band's side scaled by a known factor, by the plug-in's
    // own band shapes: the factors are what comes back, though no band's S/M moved by its factor.
    const auto& known = knownFactors();

    for (const auto split : bothSplits)
    {
        StereoSolveStats stats;
        const auto solution = solve (known.mine, known.referenceCutBy[indexOf (split)], &stats);
        const auto& bands = solution.bands[indexOf (split)];
        CHECK (solution.valid && solution.note == StereoNote::none);
        show ("factors -6 +3 -4 +5", solution, split);

        double worst = 0.0, leastAsked = 100.0, mostOffItsAsk = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            // No guard has a say: this is the solve and nothing else.
            leastAsked = std::min (leastAsked, std::abs (static_cast<double> (bands[b].askedDb)));
            CHECK_MSG (bands[b].reason == StereoReason::matched, "band " << b + 1 << " is " << nameOf (bands[b].reason));

            worst = std::max (worst, std::abs (static_cast<double> (bands[b].sideDb) - KnownFactors::factorsDb[b]));
            mostOffItsAsk = std::max (mostOffItsAsk, std::abs (static_cast<double> (bands[b].askedDb) - KnownFactors::factorsDb[b]));
            CHECK_NEAR (bands[b].sideDb, KnownFactors::factorsDb[b], 0.03);
        }

        CHECK_GREATER (leastAsked, 0.6);
        CHECK (! stats.lastResort[indexOf (split)] && stats.lowered[indexOf (split)] == 0);

        // The asks are not the factors: a band's own S/M moved by up to this much less.
        CHECK_GREATER (mostOffItsAsk, 1.0);
        std::printf ("    %s: within %.3f dB of the factors (limit 0.03) in %d passes; the bands' own S/M differ from the factors by up to %.2f dB\n",
                     nameOf (split), worst, stats.passes[indexOf (split)], mostOffItsAsk);
    }
}

PROREF_TEST (stereoMatchMeetsTheReferenceOnTheOutput)
{
    // The reference cut by the other split's band shapes: no four gains of this split make it
    // exactly, and the output still reads as the reference does, band by band.
    const auto& known = knownFactors();

    for (const auto split : bothSplits)
    {
        const auto& reference = known.referenceCutBy[indexOf (otherThan (split))];
        const auto solution = solve (known.mine, reference);
        CHECK (solution.valid);
        show ("cut by the other split", solution, split);

        const auto read = width::bandWidths (width::scaleBandSides (known.audio, gainsOf (solution, split), split), split);
        double worst = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            worst = std::max (worst, std::abs (read[b] - static_cast<double> (reference.bands[indexOf (split)][b].widthDb)));
            CHECK_NEAR (read[b], reference.bands[indexOf (split)][b].widthDb, 0.15);
        }

        std::printf ("    %s: the output reads within %.3f dB of the reference (limit 0.15)\n", nameOf (split), worst);
    }
}

PROREF_TEST (stereoMatchDoesNotGoWithLevel)
{
    // Width is a ratio. The same mix 26 or 46 dB lower is given the same gains: which blocks
    // count goes with the signal, not with full scale. The top of this mix lies 35 dB under the
    // rest of it; turned down by 40 dB it is far under any level that was once fixed.
    const auto mine = width::music (20.0, 17, { -12.0, -10.0, -9.0, -8.0 }, rate, { 0.0, 0.0, -14.0, -35.0 });
    auto reference = width::music (20.0, 18, { -9.0, -6.0, -12.0, -4.0 });
    signals::scale (reference, signals::dbToGain (-30.0));
    const auto measuredReference = width::measureReference (reference);

    std::array<StereoSolution, 3> solutions;
    static constexpr std::array<double, 3> levelsDb { 6.0, -20.0, -40.0 };

    for (size_t i = 0; i < solutions.size(); ++i)
    {
        auto scaled = mine;
        signals::scale (scaled, signals::dbToGain (levelsDb[i]));
        const auto measured = width::measureMine (scaled);
        solutions[i] = solve (measured, measuredReference);
        CHECK (solutions[i].valid && solutions[i].atWork());

        for (const auto split : bothSplits)
            for (size_t b = 0; b < bandCount; ++b)
                CHECK_MSG (! measured.of (split).thin[b], "band " << b + 1 << " is thin at " << levelsDb[i] << " dB");
    }

    show ("at +6 dB", solutions[0], Split::fir);
    double worst = 0.0;

    for (size_t i = 1; i < solutions.size(); ++i)
    {
        for (const auto split : bothSplits)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& band = solutions[i].bands[indexOf (split)][b];
                const auto& first = solutions[0].bands[indexOf (split)][b];
                worst = std::max (worst, std::abs (static_cast<double> (band.sideDb) - static_cast<double> (first.sideDb)));

                // Within 0.01 dB: the same hundredth of a decibel, or the one beside it.
                CHECK_MSG (std::abs (std::lround (100.0 * static_cast<double> (band.sideDb)) - std::lround (100.0 * static_cast<double> (first.sideDb))) <= 1,
                           nameOf (split) << ", band " << b + 1 << ": " << band.sideDb << " dB at " << levelsDb[i] << " dB, " << first.sideDb << " dB at +6 dB");
                CHECK (band.reason == first.reason);
            }
        }
    }

    std::printf ("    mine at +6, -20 and -40 dB: the gains differ by %.3f dB at the most (limit 0.01)\n", worst);
}

PROREF_TEST (monoMixIsNotWidened)
{
    // There is no width in a mono mix to turn up: a side gain would only bring up what differs
    // between the channels by accident. Identical channels; then the same with hiss 90 dB under
    // full scale that is different in each channel, as every converter and every dither makes it.
    const auto reference = width::measureReference (width::music (20.0, 22, { -6.0, -6.0, -6.0, -6.0 }));
    auto mono = withBothChannelsAlike (width::music (20.0, 21, { -12.0, -12.0, -12.0, -12.0 }));

    {
        const auto solution = solve (width::measureMine (mono), reference);
        CHECK (solution.valid && solution.note == StereoNote::mixIsMono);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
            CHECK (everyReasonIs (solution, split, StereoReason::noSide));
    }

    addHiss (mono, -90.0, 23);

    {
        const auto mine = width::measureMine (mono);
        const auto solution = solve (mine, reference);
        CHECK (solution.valid && solution.note == StereoNote::mixIsMono);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            // There is a side now, 60 dB and more under the mid (where it lies further under
            // than a width is held to, it reads -90), and every band is asked for that much more.
            CHECK (everyReasonIs (solution, split, StereoReason::nearMono));

            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& band = solution.bands[indexOf (split)][b];
                CHECK (mine.of (split).whole[b].side > 0.0);
                CHECK (band.mineDb >= -90.0f && band.mineDb < -60.0f && band.askedDb > 50.0f);
            }
        }

        std::printf ("    mono with hiss at -90 dBFS: the bands read %.1f, %.1f, %.1f, %.1f dB S/M; note \"mix is mono\", every gain 0\n",
                     static_cast<double> (solution.bands[0][0].mineDb), static_cast<double> (solution.bands[0][1].mineDb),
                     static_cast<double> (solution.bands[0][2].mineDb), static_cast<double> (solution.bands[0][3].mineDb));
    }

    // And band by band, where the mix as a whole is not mono: a rumble under 40 Hz that differs
    // between the channels gives the low band a side, and the note no longer covers the bands
    // above it. They are still not widened: each one's own free side is next to nothing. (Nor
    // is the low band, which never is.)
    {
        const auto rumble = width::bandNoise (mono.size(), 24, 0.0, 40.0);
        const auto level = 0.03 / std::sqrt (width::powerOf (rumble));

        for (size_t i = 0; i < mono.left.size(); ++i)
        {
            mono.left[i] += static_cast<float> (level * static_cast<double> (rumble[i]));
            mono.right[i] -= static_cast<float> (level * static_cast<double> (rumble[i]));
        }

        const auto mine = width::measureMine (mono);
        const auto solution = solve (mine, reference);
        CHECK (solution.valid && solution.note == StereoNote::none);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK_GREATER (width::freeWidthOf (mine.of (split).whole[0]), -18.0);
            CHECK_MSG (bands[0].mineDb < -8.0f && bands[0].reason == StereoReason::lowBand,
                       nameOf (split) << ": the low band reads " << bands[0].mineDb << " dB, " << nameOf (bands[0].reason));

            for (size_t b = 1; b < bandCount; ++b)
            {
                CHECK_LESS (width::freeWidthOf (mine.of (split).whole[b]), -30.0);
                CHECK_MSG (bands[b].reason == StereoReason::nearMono && bands[b].askedDb > 20.0f,
                           nameOf (split) << ", band " << b + 1 << ": " << nameOf (bands[b].reason) << ", asked " << bands[b].askedDb << " dB");
            }
        }

        show ("mono above a rumble that is not", solution, Split::fir);
    }

    // What "asked wider" means where the reference has too little of a band to say how wide it
    // is: that band asks for nothing, wider or narrower. So a mono mix whose only wider band on
    // the reference is one of those is asked for no widening at all: there is no note, and the
    // bands that are asked narrower are narrowed. (On sums made up for it: four bands with a
    // free side 40 dB under their mid.)
    {
        const auto mine = bandsAlone ({ -40.0, -40.0, -40.0, -40.0 });
        auto asking = referenceAsking (mine, { -6.0, -6.0, -6.0, 6.0 });

        {
            const auto solution = solve (mine, asking);
            CHECK (solution.valid && solution.note == StereoNote::mixIsMono);
            CHECK (everyGainIsExactlyZero (solution));

            for (const auto split : bothSplits)
                CHECK (everyReasonIs (solution, split, StereoReason::nearMono));
        }

        for (auto& bands : asking.bands)
        {
            bands[3].thin = true;
            bands[3].seconds = 2.0f;
        }

        const auto solution = solve (mine, asking);
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK (isExactlyZero (bands[3].sideDb) && bands[3].reason == StereoReason::thin);

            for (size_t b = 0; b < 3; ++b)
                CHECK_MSG (std::abs (static_cast<double> (bands[b].sideDb) + 6.0) < 0.02 && bands[b].reason == StereoReason::matched,
                           nameOf (split) << ", band " << b + 1 << ": " << bands[b].sideDb << " dB, " << nameOf (bands[b].reason));
        }

        show ("near mono, the reference's only wider band too short to say", solution, Split::fir);
    }

    // The note is one answer for both latency modes, and either split's reading gives it. A
    // mix that reads next to mono through one split's band shapes and not through the other's
    // has the note, and no gain in either mode. (On made-up sums: a free side 40 dB under the
    // mid in one split's four bands, 12 dB under in the other's.)
    for (const auto monoIn : bothSplits)
    {
        auto mine = bandsAlone ({ -12.0, -12.0, -12.0, -12.0 });
        (monoIn == Split::fir ? mine.fir : mine.tree) = bandsAlone ({ -40.0, -40.0, -40.0, -40.0 }).fir;

        const auto solution = solve (mine, referenceAsking (mine, { 0.0, 6.0, 6.0, 6.0 }));
        CHECK_MSG (solution.valid && solution.note == StereoNote::mixIsMono, "near mono through the " << nameOf (monoIn) << " split alone: no note");
        CHECK_MSG (everyGainIsExactlyZero (solution), "near mono through the " << nameOf (monoIn) << " split alone: a band is given a gain");

        for (const auto split : bothSplits)
            CHECK (everyReasonIs (solution, split, StereoReason::nearMono));
    }
}

PROREF_TEST (nearMonoBandsFadeIntoWidening)
{
    // Between next to mono and narrow there is no line to stand on either side of: the most a
    // band may be widened grows from nothing at -24 dB of free S/M to all 6 dB at -18 dB. The
    // bands above the lows are made at three widths, against a reference 12 dB wider; what is
    // expected of band 3 is worked out from the free S/M measured here.
    static constexpr std::array<double, 3> madeAt { -30.0, -21.0, -15.0 };
    std::array<double, 3> gain {}, expected {}, free {};

    for (size_t i = 0; i < madeAt.size(); ++i)
    {
        const auto mine = width::measureMine (width::music (20.0, 25, { -12.0, madeAt[i], madeAt[i], madeAt[i] }));
        const auto solution = solve (mine, width::measureReference (width::music (20.0, 25, { -12.0, madeAt[i] + 12.0, madeAt[i] + 12.0, madeAt[i] + 12.0 })));
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& band = solution.bands[indexOf (split)][2];
            free[i] = width::freeWidthOf (mine.of (split).whole[2]);
            expected[i] = 6.0 * std::clamp ((free[i] + 24.0) / 6.0, 0.0, 1.0);
            gain[i] = static_cast<double> (band.sideDb);

            CHECK_GREATER (band.askedDb, 9.0f);
            CHECK_MSG (std::abs (gain[i] - expected[i]) <= 0.02, nameOf (split) << ", free S/M " << free[i] << " dB: band 3 is given " << gain[i]
                                                                               << " dB, the fade allows " << expected[i]);

            // Each case is where it is meant to be: under the fade, in it, over it.
            if (i == 0)
                CHECK (free[i] < -25.0 && isExactlyZero (band.sideDb) && band.reason == StereoReason::nearMono);
            else if (i == 1)
                CHECK (free[i] > -22.5 && free[i] < -19.5 && band.reason == StereoReason::nearMono);
            else
                CHECK (free[i] > -17.0 && band.reason == StereoReason::limit);
        }
    }

    std::printf ("    band 3 at %.2f, %.2f, %.2f dB of free S/M (tree): %+.2f, %+.2f, %+.2f dB, for %.2f, %.2f, %.2f allowed (limit 0.02)\n",
                 free[0], free[1], free[2], gain[0], gain[1], gain[2], expected[0], expected[1], expected[2]);
}

PROREF_TEST (lowBandIsNeverWidened)
{
    // Lows that are wider in the reference: the low band's own gain stays at 0, and says why.
    {
        const auto mine = width::measureMine (width::music (20.0, 27, { -12.0, -12.0, -12.0, -12.0 }));
        const auto solution = solve (mine, width::measureReference (width::music (20.0, 27, { -6.0, -12.0, -12.0, -12.0 })));
        CHECK (solution.valid);
        show ("lows -12 against -6", solution, Split::fir);

        for (const auto split : bothSplits)
        {
            const auto& low = solution.bands[indexOf (split)][0];
            CHECK_GREATER (low.askedDb, 4.0f);
            CHECK (isExactlyZero (low.sideDb));
            CHECK_MSG (low.reason == StereoReason::lowBand, nameOf (split) << ": the low band is " << nameOf (low.reason));
        }
    }

    // Narrowing them is another matter: lows that are 8 dB narrower in the reference.
    {
        const auto audio = width::music (20.0, 28, { -6.0, -12.0, -12.0, -12.0 });
        const auto mine = width::measureMine (audio);

        for (const auto split : bothSplits)
        {
            const auto solution = solve (mine, width::measureReference (width::scaleBandSides (audio, { -8.0, 0.0, 0.0, 0.0 }, split)));
            const auto& low = solution.bands[indexOf (split)][0];
            CHECK (solution.valid);
            CHECK_NEAR (low.mineDb, -6.0, 0.5);
            CHECK_NEAR (low.sideDb, -8.0, 0.03);
            CHECK (low.reason == StereoReason::matched);
            show ("lows 8 dB narrower in the reference", solution, split);
        }
    }
}

PROREF_TEST (noBandEndsPastItsMonoSafeCeiling)
{
    // No band's S/M on the output ends above its ceiling, unless it began above it, and then it
    // is not raised: 0.05 dB of room on both. On the whole capture and in the passage that one
    // in ten is over, at an Amount of 100 % and at every Amount under it.
    //
    // Two hundred pairs of made-up sums.
    int withACeiling = 0, withALowering = 0, withWidening = 0, atWork = 0;
    double mostOver = -100.0;

    for (std::uint32_t seed = 1; seed <= 200; ++seed)
    {
        const auto made = madeUp (seed);
        StereoSolveStats stats;
        const auto solution = solve (made.mine, made.reference, &stats);
        const auto over = overBySums (made.mine, solution);

        CHECK (solution.valid && everyNumberIsFinite (solution));
        CHECK_MSG (over <= roomDb, "made-up pair " << seed << ": a band reads " << over << " dB over its ceiling, or over where it began");
        CHECK_MSG (! stats.lastResort[0] && ! stats.lastResort[1], "made-up pair " << seed << " needed the last resort");
        mostOver = std::max (mostOver, over);

        auto ceiling = false, widening = false;

        for (const auto split : bothSplits)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& band = solution.bands[indexOf (split)][b];
                ceiling = ceiling || band.reason == StereoReason::ceiling;
                widening = widening || band.sideDb > 0.0f;

                // What is true of every answer, whatever was asked.
                CHECK (band.sideDb >= -12.0f && band.sideDb <= 6.0f);
                CHECK (b > 0 || band.sideDb <= 0.0f);
                CHECK (! made.mine.of (split).thin[b] || (isExactlyZero (band.sideDb) && band.reason == StereoReason::thin));
                CHECK (band.sideDb <= 0.0f || band.askedDb > 0.3f);
            }
        }

        withACeiling += ceiling ? 1 : 0;
        withWidening += widening ? 1 : 0;
        withALowering += stats.lowered[0] + stats.lowered[1] > 0 ? 1 : 0;
        atWork += solution.atWork() ? 1 : 0;
    }

    // The cases do what they are there for.
    CHECK (atWork >= 190 && withWidening >= 100 && withACeiling >= 50 && withALowering >= 10);
    std::printf ("    200 made-up pairs: %d at work, %d widen a band, %d with a band held at its ceiling, %d in which a gain was lowered for one; at the most %+.4f dB over (limit +0.05)\n",
                 atWork, withWidening, withACeiling, withALowering, mostOver);

    // "Began" is the output with every gain at 0 as the cross sums read it, not what the side
    // sums say. The tree's two differ by a little (its bands add up to the input with its phase
    // turned), and that little is not a raise. Here they differ by 0.2 dB, in a top band that is
    // over its ceiling and cannot be narrowed: the middle is still given all it is asked for.
    {
        auto mine = bandsAlone ({ -20.0, -14.0, -14.0, 1.0 });
        const auto less = signals::dbToGain (2.0 * -0.2);

        for (auto* measure : { &mine.fir, &mine.tree })
        {
            measure->whole[3].side *= less;

            for (auto& passage : measure->passages[3])
                passage.side *= less;
        }

        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, middleAskedWider), &stats);
        CHECK (solution.valid && overBySums (mine, solution) <= roomDb);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK_MSG (! stats.lastResort[indexOf (split)] && bands[1].sideDb > 3.9f && bands[2].sideDb > 3.9f && isExactlyZero (bands[3].sideDb),
                       nameOf (split) << ": side sums 0.2 dB under the cross sums: " << bands[1].sideDb << ", " << bands[2].sideDb << ", " << bands[3].sideDb
                                      << " dB" << (stats.lastResort[indexOf (split)] ? ", by the last resort" : ""));
        }
    }

    // Sixteen pairs of audio, rendered at four Amounts through both splits and read again.
    const auto all = solvePairs (rate, pairSeconds, { 0.25, 0.5, 0.75, 1.0 }, everyPair());
    Over over;
    CHECK (all.size() == pairs.size());

    for (size_t i = 0; i < all.size(); ++i)
    {
        const auto& solved = all[i];
        over.take (solved.over);

        CHECK (solved.solution.valid && solved.solution.note == StereoNote::none && solved.solution.atWork());
        CHECK_MSG (solved.over.bySums <= roomDb, "pair " << i << ", by its sums: " << solved.over.bySums << " dB over");
        CHECK_MSG (solved.over.rendered <= 0.07, "pair " << i << ", rendered: " << solved.over.rendered << " dB over");
        CHECK_MSG (! solved.stats.lastResort[0] && ! solved.stats.lastResort[1], "pair " << i << " needed the last resort");

        // A top band over its ceiling, its side as loud as its mid: it cannot be narrowed, and
        // nothing may raise it. The bands beside it are still widened, as far as raises it by
        // the room and no further.
        if (solved.pair.mine == topOverItsMid && solved.pair.reference == asksTheMiddleWider)
        {
            for (const auto split : bothSplits)
            {
                const auto& bands = solved.solution.bands[indexOf (split)];
                CHECK_MSG (bands[1].sideDb >= 2.0f && bands[2].sideDb >= 2.0f,
                           nameOf (split) << ": beside a top over its ceiling the middle is given " << bands[1].sideDb << " and " << bands[2].sideDb << " dB");
                CHECK (bands[3].mineDb > 0.5f && isExactlyZero (bands[3].sideDb));
                CHECK (solved.stats.lowered[indexOf (split)] > 0);
            }
        }

        // The same top with its side under its mid can be narrowed, and is, by a little.
        if (solved.pair.mine == topOverItsCeiling && solved.pair.reference == asksTheMiddleWider)
            for (const auto split : bothSplits)
                CHECK (solved.solution.bands[indexOf (split)][3].sideDb < 0.0f && solved.solution.bands[indexOf (split)][3].sideDb > -1.0f);
    }

    std::printf ("    16 pairs of audio at 25, 50, 75, 100 %%: at the most %+.4f dB over by the sums (limit +0.05), %+.4f dB rendered and read again (limit +0.07)\n",
                 over.bySums, over.rendered);
}

PROREF_TEST (monoSafeCeilingsAreHeldAsStated)
{
    // The ceilings themselves, and how they are held, on sums made up so that every gain can be
    // worked out by hand: which band gives way, to how much, and in which order.
    //
    // The four ceilings as numbers: side at least 9.5, 6.0, 3.7 and 1.8 dB under mid.
    for (size_t b = 0; b < bandCount; ++b)
        CHECK_NEAR (StereoLayout::ceilingDb (static_cast<int> (b)), statedCeilingDb[b], 0.001);

    static constexpr double room = 0.05;
    static constexpr std::array<PerBand, bandCount> ownOnly {{ { 1.0, 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0, 0.0 }, { 0.0, 0.0, 1.0, 0.0 }, { 0.0, 0.0, 0.0, 1.0 } }};
    const auto power = [] (double db) { return signals::dbToGain (2.0 * db); };

    // A band alone, asked for more than its ceiling allows, is aimed at its ceiling and ends on
    // it: the room is for what its neighbours spill into it, not a place to aim at. Nothing has
    // to be lowered afterwards.
    {
        const auto mine = bandsAlone ({ -14.0, -10.0, -14.0, -14.0 });
        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, { 0.0, 6.0, 0.0, 0.0 }), &stats);
        CHECK (solution.valid);

        for (const auto split : bothSplits)
        {
            const auto& band = solution.bands[indexOf (split)][1];
            CHECK_NEAR (band.sideDb, statedCeilingDb[1] + 10.0, 0.02);
            CHECK_NEAR (band.afterDb, statedCeilingDb[1], 0.02);
            CHECK_MSG (band.reason == StereoReason::ceiling && stats.lowered[indexOf (split)] == 0 && stats.tries[indexOf (split)] == 1,
                       nameOf (split) << ": " << nameOf (band.reason) << ", " << stats.lowered[indexOf (split)] << " gains lowered in "
                                      << stats.tries[indexOf (split)] << " tries");
        }

        show ("a band alone, asked 6 dB wider at 4 dB under its ceiling", solution, Split::fir);
    }

    // The low band's ceiling is there to stop band 2 raising it through the overlap. Lows that
    // read -10 dB, four tenths of their side being band 2's, and band 2 asked 6 dB wider: the low
    // band gives way as far as it may (3 dB past its ask of nothing), and band 2 is then
    // widened only as far as leaves the lows at their ceiling and the room.
    {
        auto shares = ownOnly;
        shares[0] = { 0.6, 0.4, 0.0, 0.0 };
        const auto mine = bandsSharing ({ -10.0, -12.0, -20.0, -20.0 }, shares);
        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, { 0.0, 6.0, 0.0, 0.0 }), &stats);
        const auto expected = 10.0 * std::log10 ((power (statedCeilingDb[0] + room) / power (-10.0) - 0.6 * power (-3.0)) / 0.4);
        CHECK (solution.valid && expected > 2.5 && expected < 3.5);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            const auto reads = width::outputWidthOf (mine.of (split).whole[0], gainsOf (solution, split));
            CHECK_NEAR (bands[0].sideDb, -3.0, 0.0001);
            CHECK_NEAR (bands[1].sideDb, expected, 0.02);
            CHECK_MSG (bands[1].reason == StereoReason::ceiling && bands[0].reason == StereoReason::overlap,
                       nameOf (split) << ": band 1 is " << nameOf (bands[0].reason) << ", band 2 " << nameOf (bands[1].reason));
            CHECK_MSG (reads <= ceilingOf (0) + roomDb && reads > statedCeilingDb[0], nameOf (split) << ": the low band reads " << reads << " dB");
            CHECK (stats.lowered[indexOf (split)] == 1 && ! stats.lastResort[indexOf (split)]);
        }

        show ("lows at -10 dB that hold band 2's side, band 2 asked 6 dB wider", solution, Split::fir);
        std::printf ("    band 2 is given %+.2f dB of the %+.2f its own ceiling allows (worked out: %+.3f), and the lows read %.2f dB (ceiling %.2f)\n",
                     static_cast<double> (solution.bands[0][1].sideDb), statedCeilingDb[1] + 12.0, expected,
                     width::outputWidthOf (mine.fir.whole[0], gainsOf (solution, Split::fir)), statedCeilingDb[0]);
    }

    // Two bands whose choruses pass their ceilings at once, and the order they are seen to: the
    // top band first. A quarter of band 3's side is the top band's, so what the top band gives
    // up is room for band 3; taken the other way round, band 3 would give up far more than it
    // has to, and the top band everything. And when the ceilings have lowered a gain, the four
    // are solved again: band 2, three tenths of whose side is band 3's, makes up with its own
    // gain for what band 3 no longer brings.
    {
        auto shares = ownOnly;
        shares[1] = { 0.0, 0.7, 0.3, 0.0 };
        shares[2] = { 0.0, 0.0, 0.75, 0.25 };
        auto mine = bandsSharing ({ -20.0, -12.0, -8.0, -8.0 }, shares);

        // Three passages of the twelve are choruses: twice the side in bands 3 and 4.
        widenPassages (mine, 2, { 2, 6, 10 }, 2.0);
        widenPassages (mine, 3, { 2, 6, 10 }, 2.0);

        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, { 0.0, 2.0, 6.0, 6.0 }), &stats);
        CHECK (solution.valid && overBySums (mine, solution) <= roomDb);

        // The top band: its chorus on its ceiling and the room. Band 3: its chorus the same,
        // with the top band where it now is. Band 2: on its reference, with band 3 where it is.
        const auto top = statedCeilingDb[3] + room - (-8.0 + 10.0 * std::log10 (2.0));
        const auto third = 10.0 * std::log10 ((power (statedCeilingDb[2] + room) / (2.0 * power (-8.0)) - 0.25 * power (top)) / 0.75);
        const auto second = 10.0 * std::log10 ((power (-10.0) / power (-12.0) - 0.3 * power (third)) / 0.7);
        CHECK (top > 3.0 && top < 3.5 && third > 0.3 && third < 0.6 && second > 2.3 && second < 2.7);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK_NEAR (bands[3].sideDb, top, 0.02);
            CHECK_NEAR (bands[2].sideDb, third, 0.02);
            CHECK_NEAR (bands[1].sideDb, second, 0.03);
            CHECK_NEAR (bands[1].afterDb, -10.0, 0.03);
            CHECK (isExactlyZero (bands[0].sideDb));
            CHECK_MSG (bands[3].reason == StereoReason::ceiling && bands[2].reason == StereoReason::ceiling && bands[1].reason == StereoReason::matched,
                       nameOf (split) << ": " << nameOf (bands[1].reason) << ", " << nameOf (bands[2].reason) << ", " << nameOf (bands[3].reason));
            CHECK_MSG (stats.tries[indexOf (split)] == 2 && stats.lowered[indexOf (split)] == 2 && ! stats.lastResort[indexOf (split)],
                       nameOf (split) << ": " << stats.tries[indexOf (split)] << " tries, " << stats.lowered[indexOf (split)] << " gains lowered");
        }

        show ("choruses of bands 3 and 4 past their ceilings", solution, Split::fir);
        std::printf ("    worked out by hand: %+.3f, %+.3f, %+.3f dB for bands 2, 3, 4\n", second, third, top);
    }

    // A band of mine there is too little of is not asked to hold anything: a few blocks cannot
    // say what it reads. A top band with two seconds of sound that reads over its ceiling, a
    // tenth of its side being band 3's: band 3 is still given all it is asked for.
    {
        auto shares = ownOnly;
        shares[3] = { 0.0, 0.0, 0.1, 0.9 };
        auto mine = bandsSharing ({ -14.0, -14.0, -14.0, 1.0 }, shares);
        mine.fir.thin[3] = mine.tree.thin[3] = true;
        mine.fir.seconds[3] = mine.tree.seconds[3] = 2.0f;

        const auto reference = referenceAsking (mine, { 0.0, 0.0, 4.0, 0.0 });
        const auto solution = solve (mine, reference);
        CHECK (solution.valid);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK_NEAR (bands[2].sideDb, 4.0, 0.02);
            CHECK (bands[2].reason == StereoReason::matched);
            CHECK (isExactlyZero (bands[3].sideDb) && bands[3].reason == StereoReason::thin);

            // It does raise what the top band reads, by more than the room: were the top band
            // asked, band 3 would be held to half a decibel.
            CHECK_GREATER (width::outputWidthOf (mine.of (split).whole[3], gainsOf (solution, split)) - width::outputWidthOf (mine.of (split).whole[3], PerBand {}), 0.5);
        }

        // The same top band with enough of it does hold band 3 back.
        auto enough = mine;
        enough.fir.thin[3] = enough.tree.thin[3] = false;
        const auto held = solve (enough, reference);
        CHECK (held.valid && held.bands[0][2].sideDb < 1.0f && held.bands[1][2].sideDb < 1.0f && held.bands[0][2].reason == StereoReason::ceiling);
        show ("beside a top band over its ceiling that is thin", solution, Split::fir);
        show ("beside the same with enough of it", held, Split::fir);
    }
}

PROREF_TEST (lastResortLeavesEverythingAsItWas)
{
    // Through the plug-in's splits no two bands' sides lie against each other: every cross sum
    // read from audio is positive, lowering a gain lowers every band, and the ceilings can
    // always be held. Should a cross sum be negative all the same, narrowing one band raises
    // another. Here band 3's side lies against the top band's own in the top band, the top band
    // is over its ceiling with its side as loud as its mid (it may not be raised and cannot be
    // narrowed), and band 3 is asked 6 dB narrower. Nothing is widened that could be taken
    // back. So nothing is done at all, and every band reads what it read.
    auto mine = bandsAlone ({ -10.0, -10.0, -10.0, 0.0 });

    for (auto* measure : { &mine.fir, &mine.tree })
    {
        auto& top = measure->whole[3];
        top.mid = 0.7;
        top.side = 0.74;
        top.cross = {};
        top.cross[static_cast<size_t> (StereoSeries::pairOf (3, 3))] = 1.0;
        top.cross[static_cast<size_t> (StereoSeries::pairOf (2, 2))] = 0.04;
        top.cross[static_cast<size_t> (StereoSeries::pairOf (2, 3))] = -0.15;

        for (auto& passage : measure->passages[3])
        {
            passage.mid = top.mid;
            passage.side = top.side;
            passage.cross = top.cross;
        }
    }

    static constexpr std::array<PerBand, 2> askSets {{ { 0.0, 0.0, -6.0, 0.0 }, { 0.0, 4.0, -6.0, 0.0 } }};

    for (const auto& asks : askSets)
    {
        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, asks), &stats);
        CHECK (solution.valid && solution.note == StereoNote::none && everyNumberIsFinite (solution));
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            CHECK (stats.lastResort[indexOf (split)]);

            // Every band reads what it read, the top band too: by the same cross sums.
            for (size_t b = 0; b < bandCount; ++b)
                CHECK_NEAR (bands[b].afterDb, width::outputWidthOf (mine.of (split).whole[b], PerBand {}), 0.006);

            CHECK_NEAR (bands[3].afterDb, 0.24, 0.006);

            // Why: a ceiling, for each band that was asked for something, whichever way. The
            // bands that were asked for nothing got what they were asked for.
            for (size_t b = 0; b < bandCount; ++b)
                CHECK_MSG (bands[b].reason == (asks[b] > 0.0 || asks[b] < 0.0 ? StereoReason::ceiling : StereoReason::matched),
                           nameOf (split) << ", band " << b + 1 << " (asked " << asks[b] << " dB) is " << nameOf (bands[b].reason));
        }

        show (asks[1] > 0.0 ? "a cross sum under zero, asks 0 +4 -6 0" : "a cross sum under zero, asks 0 0 -6 0", solution, Split::fir);
    }

    // The same sums with that one cross sum positive: band 3 is narrowed as asked.
    for (auto* measure : { &mine.fir, &mine.tree })
    {
        measure->whole[3].cross[static_cast<size_t> (StereoSeries::pairOf (2, 3))] = 0.0;

        for (auto& passage : measure->passages[3])
            passage.cross = measure->whole[3].cross;
    }

    StereoSolveStats stats;
    const auto solution = solve (mine, referenceAsking (mine, askSets[0]), &stats);
    CHECK (solution.valid && ! stats.lastResort[0] && ! stats.lastResort[1]);
    CHECK_NEAR (solution.bands[0][2].sideDb, -6.0, 0.02);
}

PROREF_TEST (ceilingHoldsInTheWidePassages)
{
    // A narrow verse and a wide chorus: over the whole song a band lies well under its ceiling,
    // and a gain that is right for the whole takes every chorus past it. The ceiling is held in
    // the passage that one in ten is over.
    const auto audio = width::song (36.0, 31, { -14.0, -14.0, -14.0, -14.0 }, { 0.0, 6.0, 8.0, 9.0 }, 6.0);
    const auto mine = width::measureMine (audio);
    const auto reference = referenceAsking (mine, { 0.0, 5.0, 5.0, 5.0 });
    const auto solution = solve (mine, reference);

    // The same with no word of the passages: the answer for the whole capture alone.
    auto wholeOnly = mine;

    for (size_t b = 0; b < bandCount; ++b)
    {
        wholeOnly.fir.passages[b].clear();
        wholeOnly.tree.passages[b].clear();
    }

    const auto wholeSolution = solve (wholeOnly, reference);
    CHECK (solution.valid && wholeSolution.valid);

    for (const auto split : bothSplits)
    {
        show ("with the passages", solution, split);
        show ("the whole capture alone", wholeSolution, split);

        // The top two bands are the ones a chorus takes past the ceiling.
        for (size_t b = 2; b < bandCount; ++b)
        {
            const auto& band = solution.bands[indexOf (split)][b];
            const auto& whole = wholeSolution.bands[indexOf (split)][b];
            CHECK_MSG (band.sideDb < whole.sideDb - 0.8f, nameOf (split) << ", band " << b + 1 << ": " << band.sideDb << " dB with the passages, "
                                                                           << whole.sideDb << " dB without");
            CHECK (band.reason == StereoReason::ceiling && band.sideDb > 0.5f);
        }

        // On the output: at most one passage in ten is past the ceiling.
        const auto read = width::readThrough (width::scaleBandSides (audio, gainsOf (solution, split), split), split);
        const auto readWhole = width::readThrough (width::scaleBandSides (audio, gainsOf (wholeSolution, split), split), split);

        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto count = [b] (const StereoMeasure& measure)
            {
                size_t past = 0;

                for (const auto& passage : measure.passages[b])
                    past += width::widthOf (passage) > ceilingOf (b) + 0.07 ? size_t { 1 } : size_t { 0 };

                return past;
            };

            CHECK (read.passages[b].size() == 22);

            if (read.passages[b].empty())
                continue;

            CHECK_MSG (count (read) <= read.passages[b].size() / 10, nameOf (split) << ", band " << b + 1 << ": " << count (read) << " of "
                                                                              << read.passages[b].size() << " passages are past the ceiling");

            if (b == bandCount - 1)
            {
                // Without the rule the choruses are past it, every one.
                CHECK_GREATER (count (readWhole), read.passages[b].size() / 4);
                std::printf ("    %s, top band: %d of %d passages past the ceiling on the output (%d with the whole-capture answer); the wide passage reads %.2f dB, ceiling %.2f\n",
                             nameOf (split), static_cast<int> (count (read)), static_cast<int> (read.passages[b].size()),
                             static_cast<int> (count (readWhole)), width::wideWidthOf (read.passages[b]), ceilingOf (b));
            }
        }
    }
}

PROREF_TEST (bandsWithSideAsLoudAsMidAreLeftAlone)
{
    // A mix with one channel inverted is all side. Narrowing it would not make it mono, it would
    // turn it down by 12 dB. And a mix in one channel only is half side by nature: narrowing it
    // would put it in both. Neither is touched, and each says what it is.
    const auto music = width::music (20.0, 33, { -10.0, -10.0, -10.0, -10.0 });
    const auto reference = width::measureReference (width::music (20.0, 34, { -14.0, -14.0, -14.0, -14.0 }));

    {
        const auto solution = solve (width::measureMine (withRightChannel (music, -1.0)), reference);
        CHECK (solution.valid && solution.note == StereoNote::none);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            CHECK (everyReasonIs (solution, split, StereoReason::sideOverMid));

            for (const auto& band : solution.bands[indexOf (split)])
                CHECK (band.mineDb > 9.0f && band.askedDb < -20.0f && band.mineRho < -0.7f && readsOutOfPhase (band));
        }

        show ("one channel inverted", solution, Split::fir);
    }

    {
        const auto solution = solve (width::measureMine (withRightChannel (music, 0.0)), reference);
        CHECK (solution.valid && solution.note == StereoNote::none);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            CHECK (everyReasonIs (solution, split, StereoReason::oneChannel));

            for (const auto& band : solution.bands[indexOf (split)])
                CHECK (isExactlyZero (band.mineDb) && isExactlyZero (band.mineRho) && band.askedDb < -10.0f && ! readsOutOfPhase (band));
        }

        show ("left channel only", solution, Split::fir);
    }

    // "Out of phase" is said of a band that reads more than 3 dB of side over mid, and only
    // where there is enough of the band to say so.
    {
        StereoBand band;
        band.reason = StereoReason::sideOverMid;
        band.mineDb = 3.0f;
        CHECK (! readsOutOfPhase (band));
        band.mineDb = 3.01f;
        CHECK (readsOutOfPhase (band));
        band.mineDb = 9.0f;
        CHECK (readsOutOfPhase (band));
        band.reason = StereoReason::thin;
        CHECK (! readsOutOfPhase (band));
    }
}

PROREF_TEST (narrowingFadesAsSideNearsMid)
{
    // How far a band may be narrowed shrinks from all 12 dB at -3 dB of S/M to nothing at 0 dB:
    // four times its S/M in between. The bands above the lows at three widths, against a
    // reference 13 dB narrower; what is expected of band 3 is worked out from the S/M measured
    // here.
    static constexpr std::array<double, 3> madeAt { -6.0, -1.4, 0.6 };
    std::array<double, 3> gain {}, expected {}, mineDb {};

    for (size_t i = 0; i < madeAt.size(); ++i)
    {
        const auto mine = width::measureMine (width::music (12.0, 35, { -12.0, madeAt[i], madeAt[i], madeAt[i] }));
        const auto solution = solve (mine, width::measureReference (width::music (12.0, 35, { -12.0, madeAt[i] - 13.0, madeAt[i] - 13.0, madeAt[i] - 13.0 })));
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& band = solution.bands[indexOf (split)][2];
            mineDb[i] = width::widthOf (mine.of (split).whole[2]);
            expected[i] = -12.0 * std::clamp ((0.0 - mineDb[i]) / 3.0, 0.0, 1.0);
            gain[i] = static_cast<double> (band.sideDb);

            CHECK_LESS (band.askedDb, -9.0f);
            CHECK_MSG (std::abs (gain[i] - expected[i]) <= 0.02, nameOf (split) << ", S/M " << mineDb[i] << " dB: band 3 is given " << gain[i]
                                                                               << " dB, the fade allows " << expected[i]);

            if (i == 0)
                CHECK (mineDb[i] < -3.5 && band.reason == StereoReason::limit);
            else if (i == 1)
                CHECK (mineDb[i] > -2.5 && mineDb[i] < -0.5 && band.reason == StereoReason::sideOverMid);
            else
                CHECK (mineDb[i] > 0.0 && isExactlyZero (band.sideDb) && band.reason == StereoReason::sideOverMid);
        }
    }

    std::printf ("    band 3 at %.2f, %.2f, %.2f dB S/M (tree): %+.2f, %+.2f, %+.2f dB, for %.2f, %.2f, %.2f allowed (limit 0.02)\n",
                 mineDb[0], mineDb[1], mineDb[2], gain[0], gain[1], gain[2], expected[0], expected[1], expected[2]);
}

PROREF_TEST (bandLevelMovesNoFurtherThanStated)
{
    // A side gain moves a band's level, because the mid stays. How far at the most is a matter
    // of the guards: widening stops at the ceiling and at 6 dB, narrowing fades out as the side
    // nears the mid. A sweep of my S/M through all of it, in steps of 0.02 dB, asked for
    // everything either way. (Under -24 dB the mix is near mono, and nothing is widened.)
    PerBand mostUp {}, mostDown {};

    const auto visit = [&mostUp, &mostDown] (double mineDb)
    {
        const auto mine = bandsAlone ({ mineDb, mineDb, mineDb, mineDb });

        for (const auto askDb : { 30.0, -30.0 })
        {
            auto reference = referenceAsking (mine, { askDb, askDb, askDb, askDb });
            reference.wholeDb = { -10.0f, -10.0f };
            const auto solution = solve (mine, reference);

            // (At -24 dB itself either answer is right: the solver's reading of that width is
            // the last digit of a power and a logarithm away from the number written here.)
            CHECK (solution.valid && (solution.note == StereoNote::none
                                       || (askDb > 0.0 && mineDb < -24.0 + 1.0e-9 && solution.note == StereoNote::mixIsMono)));

            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto w = signals::dbToGain (static_cast<double> (solution.bands[0][b].sideDb));
                const auto level = width::sumsOf (mine.fir.whole[b]).levelAfterDb (w);
                mostUp[b] = std::max (mostUp[b], level);
                mostDown[b] = std::min (mostDown[b], level);
            }
        }
    };

    for (int step = 0; step <= 2500; ++step)
        visit (-42.0 + 0.02 * step);

    // The most a band can rise is at one point, which the sweep steps over: 6 dB under its
    // ceiling, where all 6 dB are given and end at the ceiling. Each band's is gone through in
    // steps of 0.001 dB, and what is found is the figure worked out by hand: with c the ceiling
    // as side power over mid power and g the 6 dB as a ratio of powers, (1 + c) over (1 + c / g).
    for (size_t b = 1; b < bandCount; ++b)
        for (int step = -10; step <= 10; ++step)
            visit (ceilingOf (b) - 6.0 + 0.001 * step);

    std::printf ("    a band's level moves by at most %+.4f, %+.4f, %+.4f, %+.4f dB up (stated: 0, +0.70, +1.10, +1.55) and %+.3f dB down (stated: -1.72)\n",
                 mostUp[0], mostUp[1], mostUp[2], mostUp[3], *std::min_element (mostDown.begin(), mostDown.end()));

    // The low band is never widened, so it is never louder.
    CHECK (mostUp[0] <= 0.0);
    CHECK (mostUp[1] > 0.69 && mostUp[1] <= 0.72);
    CHECK (mostUp[2] > 1.09 && mostUp[2] <= 1.12);
    CHECK (mostUp[3] > 1.53 && mostUp[3] <= 1.57);

    for (size_t b = 1; b < bandCount; ++b)
    {
        const auto ceiling = std::pow (10.0, 0.1 * ceilingOf (b));
        const auto byHand = 10.0 * std::log10 ((1.0 + ceiling) / (1.0 + ceiling / std::pow (10.0, 0.6)));
        CHECK_MSG (std::abs (mostUp[b] - byHand) <= 0.002, "band " << b + 1 << " rises by " << mostUp[b] << " dB at the most, and by hand it is " << byHand);
    }

    for (const auto down : mostDown)
        CHECK (down < -1.70 && down >= -1.73);
}

PROREF_TEST (smallDifferencesAreLeftAlone)
{
    // Two readings of the same music differ by a few hundredths of a decibel, and two masters of
    // one song by a few tenths. Neither is a reason to touch the side: under 0.3 dB nothing is
    // asked, and from there the ask grows to its full size at 0.6 dB.
    const auto audio = width::music (20.0, 41, { -10.0, -8.0, -9.0, -7.0 });
    const auto mine = width::measureMine (audio);

    {
        const auto solution = solve (mine, width::measureReference (audio));
        CHECK (solution.valid && everyGainIsExactlyZero (solution));

        auto lower = audio;
        signals::scale (lower, 0.5);
        const auto lowerSolution = solve (mine, width::measureReference (lower));
        CHECK (lowerSolution.valid && everyGainIsExactlyZero (lowerSolution));

        for (const auto split : bothSplits)
            CHECK (everyReasonIs (solution, split, StereoReason::matched) && everyReasonIs (lowerSolution, split, StereoReason::matched));
    }

    double worst = 0.0;

    for (const auto narrowerBy : { 0.2, 0.45, 0.9 })
    {
        const auto reference = width::measureReference (width::withSideScaled (audio, -narrowerBy));
        const auto solution = solve (mine, reference);
        CHECK (solution.valid);
        show (narrowerBy < 0.3 ? "0.2 dB narrower" : narrowerBy < 0.6 ? "0.45 dB narrower" : "0.9 dB narrower", solution, Split::fir);

        for (const auto split : bothSplits)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& band = solution.bands[indexOf (split)][b];

                // The ask as measured here, and through the dead zone as the rule has it.
                const auto asked = static_cast<double> (reference.bands[indexOf (split)][b].widthDb) - width::widthOf (mine.of (split).whole[b]);
                const auto size = std::abs (asked);
                const auto expected = size < 0.3 ? 0.0 : size < 0.6 ? asked * (size - 0.3) / 0.3 : asked;
                CHECK_NEAR (asked, -narrowerBy, 0.006);

                if (narrowerBy < 0.3)
                {
                    CHECK (isExactlyZero (band.sideDb));
                }
                else
                {
                    worst = std::max (worst, std::abs (static_cast<double> (band.sideDb) - expected));
                    CHECK_NEAR (band.sideDb, expected, 0.02);
                }

                CHECK (band.reason == StereoReason::matched);
            }
        }
    }

    std::printf ("    0.45 dB narrower gives about -0.23 dB and 0.9 dB narrower -0.90 dB: within %.3f dB of the ask through the dead zone (limit 0.02)\n", worst);
}

PROREF_TEST (monoReferenceGivesNoStereoMatch)
{
    // A mono reference has no width to match: "as narrow as that" would be 12 dB off every band.
    const auto mine = width::measureMine (width::music (20.0, 43, { -10.0, -10.0, -10.0, -10.0 }));
    const auto reference = width::measureReference (withBothChannelsAlike (width::music (20.0, 44, { -10.0, -10.0, -10.0, -10.0 })));
    CHECK (reference.valid && reference.wholeDb[0] <= -90.0f && reference.wholeDb[1] <= -90.0f);
    CHECK (reference.hasCorrelation && reference.correlation >= 1.0f);

    const auto solution = solve (mine, reference);
    CHECK (! solution.valid && solution.note == StereoNote::referenceIsMono);
    CHECK (everyGainIsExactlyZero (solution) && everyNumberIsFinite (solution));

    // What the bands read is still said.
    for (const auto& band : solution.bands[0])
        CHECK (band.mineDb > -11.0f && band.mineDb < -9.0f && band.referenceDb <= -90.0f);

    // The line is at -40 dB for the four bands together.
    auto asked = referenceAsking (mine, { -3.0, -3.0, -3.0, -3.0 });
    asked.wholeDb = { -40.01f, -39.0f };
    CHECK (solve (mine, asked).note == StereoNote::referenceIsMono);
    asked.wholeDb = { -39.0f, -40.01f };
    CHECK_MSG (solve (mine, asked).note == StereoNote::referenceIsMono, "the tree's reading alone does not make a reference mono");
    asked.wholeDb = { -39.99f, -39.99f };
    CHECK (solve (mine, asked).valid && solve (mine, asked).note == StereoNote::none && solve (mine, asked).atWork());
}

PROREF_TEST (outOfPhaseReferenceGivesNoStereoMatch)
{
    // Nor is a reference with more side than mid a width to match: a channel was inverted on
    // the way, and matching it would widen every band as far as it goes.
    const auto mine = width::measureMine (width::music (20.0, 45, { -10.0, -10.0, -10.0, -10.0 }));
    const auto reference = width::measureReference (withRightChannel (width::music (20.0, 46, { -10.0, -10.0, -10.0, -10.0 }), -1.0));
    CHECK (reference.valid && reference.wholeDb[0] > 9.0f && reference.wholeDb[1] > 9.0f);
    CHECK (reference.hasCorrelation && reference.correlation < -0.7f);

    const auto solution = solve (mine, reference);
    CHECK (! solution.valid && solution.note == StereoNote::referenceOutOfPhase);
    CHECK (everyGainIsExactlyZero (solution) && everyNumberIsFinite (solution));

    // The line is at 0 dB for the four bands together.
    auto asked = referenceAsking (mine, { 3.0, 3.0, 3.0, 3.0 });
    asked.wholeDb = { -5.0f, 0.01f };
    CHECK (solve (mine, asked).note == StereoNote::referenceOutOfPhase);
    asked.wholeDb = { 0.01f, -5.0f };
    CHECK_MSG (solve (mine, asked).note == StereoNote::referenceOutOfPhase, "the linear-phase reading alone does not make a reference out of phase");
    asked.wholeDb = { 0.0f, 0.0f };
    CHECK (solve (mine, asked).valid && solve (mine, asked).note == StereoNote::none && solve (mine, asked).atWork());
}

PROREF_TEST (referenceCorrelationIsOfItsTwoChannels)
{
    // The correlation a reference keeps (the meter shows it while the reference is not heard)
    // is that of its left and right channels as they were pushed: the sum of left times right
    // over the root of the two channels' own sums, worked out here sample by sample. One
    // channel being quieter than the other does not change it. A figure that took one channel's
    // level for both would read half of it with the right channel 6 dB down, and +1 with it
    // 6 dB up.
    const auto music = width::music (20.0, 47, { -8.0, -8.0, -8.0, -8.0 });
    const auto equallyLoud = width::channelsOf (music).correlation();
    CHECK (equallyLoud > 0.6 && equallyLoud < 0.85);

    for (const auto rightDb : { 0.0, -6.0, -12.0, 6.0 })
    {
        const auto signal = withRightChannel (music, signals::dbToGain (rightDb));
        const auto byHand = width::channelsOf (signal).correlation();
        const auto reference = width::measureReference (signal);
        CHECK (reference.valid && reference.hasCorrelation);
        CHECK_NEAR (byHand, equallyLoud, 0.001);
        CHECK_NEAR (reference.correlation, byHand, 0.002);
        std::printf ("    right channel at %+.0f dB: the reference keeps %+.3f, by hand %+.3f (limit 0.002)\n", rightDb,
                     static_cast<double> (reference.correlation), byHand);
    }
}

PROREF_TEST (referenceWithAMonoBandNarrowsThatBand)
{
    // A stereo reference whose lows are mono, as most are. Its low band has no side at all: its
    // width is minus infinity, which is held at -90 dB, and my low band is narrowed as far as a
    // band is ever narrowed. The bands above are matched as they are.
    //
    // The reference: music with nothing at all in its side under 600 Hz, cut from its spectrum
    // (the linear-phase low band hears nothing from 240 Hz up). Mine: the same with a rumble
    // under 40 Hz in its side, which the low band alone hears.
    const auto music = width::music (12.0, 47, { -8.0, -8.0, -8.0, -8.0 });

    signals::Stereo side;
    side.left = width::sideOf (music);
    side.right.assign (side.left.size(), 0.0f);
    const auto cut = dynamic::WholeSpectrum (side, rate).filtered ([] (double hz) { return hz < 600.0 ? 0.0 : 1.0; });
    const auto referenceAudio = width::fromMidSide (width::midOf (music), cut.left);

    auto audio = referenceAudio;
    const auto rumble = width::bandNoise (audio.size(), 48, 0.0, 40.0);
    const auto level = 0.03 / std::sqrt (width::powerOf (rumble));

    for (size_t i = 0; i < audio.left.size(); ++i)
    {
        audio.left[i] += static_cast<float> (level * static_cast<double> (rumble[i]));
        audio.right[i] -= static_cast<float> (level * static_cast<double> (rumble[i]));
    }

    const auto mine = width::measureMine (audio);
    const auto reference = width::measureReference (referenceAudio);

    CHECK (reference.valid);
    CHECK_MSG (reference.bands[0][0].widthDb >= -90.0f && reference.bands[0][0].widthDb <= -89.99f,
               "the reference's low band reads " << reference.bands[0][0].widthDb << " dB");
    CHECK (! reference.bands[0][0].thin && reference.wholeDb[0] > -20.0f);

    const auto solution = solve (mine, reference);
    CHECK (solution.valid && solution.note == StereoNote::none && everyNumberIsFinite (solution));

    for (const auto split : bothSplits)
    {
        const auto& bands = solution.bands[indexOf (split)];
        show ("a reference with mono lows", solution, split);

        CHECK_NEAR (bands[0].sideDb, -12.0, 0.0001);
        CHECK (bands[0].reason == StereoReason::limit);
        CHECK (bands[0].askedDb >= -60.0f && bands[0].askedDb < -25.0f && bands[0].referenceDb >= -90.0f);
        CHECK (bands[0].mineDb > -18.0f && bands[0].mineDb < -6.0f);

        for (size_t b = 1; b < bandCount; ++b)
            CHECK_MSG (bands[b].reason == StereoReason::matched, nameOf (split) << ", band " << b + 1 << " is " << nameOf (bands[b].reason));

        // They have nothing to do with it.
        CHECK (std::abs (bands[1].sideDb) <= 0.05f && std::abs (bands[2].sideDb) <= 0.05f && std::abs (bands[3].sideDb) <= 0.05f);
    }

    // An ask is kept no larger than 60 dB either way.
    CHECK (isExactlyZero (solution.bands[0][0].askedDb + 60.0f));

    // No side at all, as a sum that is exactly nothing: the width it gives is held, and so is a
    // width that comes in as minus infinity.
    {
        StereoMeasure measure;

        for (size_t b = 0; b < bandCount; ++b)
        {
            measure.whole[b].mid = 1.0;
            measure.whole[b].side = b == 0 ? 0.0 : 0.1;
            measure.whole[b].blocks = 800;
            measure.seconds[b] = 20.0f;
            measure.thin[b] = false;
        }

        auto made = measureReferenceStereo (measure, measure, { 1.0, 1.0, 0.8 });
        CHECK (made.valid && isExactlyZero (made.bands[0][0].widthDb + 90.0f) && isExactlyZero (made.bands[1][0].widthDb + 90.0f));
        CHECK_NEAR (made.bands[0][1].widthDb, -10.0, 0.001);

        made.bands[0][0].widthDb = made.bands[1][0].widthDb = -std::numeric_limits<float>::infinity();
        const auto held = solve (mine, made);
        CHECK (held.valid && everyNumberIsFinite (held));

        for (const auto split : bothSplits)
        {
            const auto& low = held.bands[indexOf (split)][0];
            CHECK_NEAR (low.sideDb, -12.0, 0.0001);
            CHECK (isExactlyZero (low.referenceDb + 90.0f) && isExactlyZero (low.askedDb + 60.0f));
        }
    }
}

PROREF_TEST (thinBandGetsNoStereoInstruction)
{
    // Two seconds of sound in the top band of a mix of 20 s: too little to say how wide the band
    // is. It is left exactly as it is, and the other three are matched as if it were not there.
    // (The top lies from 10 kHz up, where only the top band hears it.)
    const auto count = static_cast<int> (20.0 * rate);
    auto bed = width::withWidth (width::bandNoise (count, 48, 0.0, 1000.0), width::bandNoise (count, 49, 0.0, 1000.0), -12.0);
    signals::scale (bed, 0.25 / std::sqrt (width::powerOf (bed.left)));

    auto top = width::withWidth (width::bandNoise (count, 50, 10000.0, 0.0), width::bandNoise (count, 51, 10000.0, 0.0), -12.0);
    signals::scale (top, 0.1 / std::sqrt (width::powerOf (top.left)));

    // Mine: the top sounds from 9 to 11 s. The reference: all the time, and 8 dB wider.
    auto audio = bed;

    for (auto i = static_cast<size_t> (9.0 * rate); i < static_cast<size_t> (11.0 * rate); ++i)
    {
        audio.left[i] += top.left[i];
        audio.right[i] += top.right[i];
    }

    const auto mine = width::measureMine (audio);
    static constexpr PerBand factorsDb { -3.0, 3.0, 2.0, 0.0 };
    double worst = 0.0;

    for (const auto split : bothSplits)
    {
        auto referenceAudio = width::scaleBandSides (bed, factorsDb, split);
        width::addTo (referenceAudio, width::withSideScaled (top, 8.0));
        const auto reference = width::measureReference (referenceAudio);
        const auto solution = solve (mine, reference);
        CHECK (solution.valid && solution.note == StereoNote::none);
        show ("2 s of sound in the top band", solution, split);

        for (const auto reading : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (reading)];
            CHECK_MSG (mine.of (reading).thin[3] && mine.of (reading).seconds[3] > 1.5f && mine.of (reading).seconds[3] < 3.0f,
                       nameOf (reading) << ": the top band counts " << mine.of (reading).seconds[3] << " s");
            CHECK (! reference.bands[indexOf (reading)][3].thin);

            // The top band: there is a difference to see, and nothing is done about it.
            CHECK (isExactlyZero (bands[3].sideDb) && bands[3].reason == StereoReason::thin);
            CHECK_GREATER (bands[3].askedDb, 6.0f);

            for (size_t b = 0; b < 3; ++b)
                CHECK_MSG (bands[b].reason == StereoReason::matched, nameOf (reading) << ", band " << b + 1 << " is " << nameOf (bands[b].reason));
        }

        // The split whose shapes made the reference finds the factors of the other three.
        for (size_t b = 0; b < 3; ++b)
        {
            worst = std::max (worst, std::abs (static_cast<double> (solution.bands[indexOf (split)][b].sideDb) - factorsDb[b]));
            CHECK_NEAR (solution.bands[indexOf (split)][b].sideDb, factorsDb[b], 0.03);
        }
    }

    std::printf ("    the top band counts %.1f s and is left alone; the other three are within %.3f dB of their factors (limit 0.03)\n",
                 static_cast<double> (mine.fir.seconds[3]), worst);

    // What a reference has too little of is kept for each split by itself: the two splits count
    // their own cells. On made-up measures, the reference's top band too short through one split
    // only: its profile says so of that split and not of the other, and the match leaves the
    // top band alone in that split's answer and matches it in the other's (3 dB narrower here).
    for (const auto thinIn : bothSplits)
    {
        const auto mix = bandsAlone ({ -12.0, -12.0, -12.0, -12.0 });
        auto theirs = bandsAlone ({ -15.0, -15.0, -15.0, -15.0 });
        auto& shortOne = thinIn == Split::fir ? theirs.fir : theirs.tree;
        shortOne.thin[3] = true;
        shortOne.seconds[3] = 2.0f;

        const auto profile = measureReferenceStereo (theirs.fir, theirs.tree, { 1.0, 1.0, 0.5 });
        const auto solution = solve (mix, profile);
        CHECK (profile.valid && solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& kept = profile.bands[indexOf (split)][3];
            const auto& given = solution.bands[indexOf (split)][3];
            const auto tooShort = split == thinIn;

            CHECK_MSG (kept.thin == tooShort, "too short through the " << nameOf (thinIn) << " split: the profile's " << nameOf (split) << " top band says " << kept.thin);
            CHECK_NEAR (kept.seconds, tooShort ? 2.0 : 20.0, 0.05);

            if (tooShort)
                CHECK_MSG (isExactlyZero (given.sideDb) && given.reason == StereoReason::thin,
                           nameOf (split) << ": the top band is given " << given.sideDb << " dB, " << nameOf (given.reason));
            else
                CHECK_MSG (std::abs (static_cast<double> (given.sideDb) + 3.0) < 0.02 && given.reason == StereoReason::matched,
                           nameOf (split) << ": the top band is given " << given.sideDb << " dB, " << nameOf (given.reason));
        }
    }
}

PROREF_TEST (stereoSolutionSurvivesPacking)
{
    // An answer is kept as 57 whole numbers and a reference's widths as 28: what comes back is
    // what went in, and a row of numbers that no solve could have written is refused whole.
    const auto& known = knownFactors();
    const auto solution = solve (known.mine, known.referenceCutBy[1]);
    const auto bytes = packed (solution);
    CHECK (bytes.size() == static_cast<size_t> (packedStereoBytes));

    {
        PackedReader reader (bytes.data(), bytes.size());
        StereoSolution back;
        CHECK (unpackStereo (reader, back));
        CHECK (back.valid == solution.valid && back.note == solution.note && back.atWork());
        CHECK (packed (back) == bytes);

        // Rounded as it is saved before it is given: nothing moves on the way.
        for (size_t split = 0; split < 2; ++split)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                const auto& a = solution.bands[split][b];
                const auto& z = back.bands[split][b];
                CHECK (isExactlyZero (a.sideDb - z.sideDb) && isExactlyZero (a.askedDb - z.askedDb) && isExactlyZero (a.mineDb - z.mineDb)
                        && isExactlyZero (a.referenceDb - z.referenceDb) && isExactlyZero (a.afterDb - z.afterDb)
                        && isExactlyZero (a.mineRho - z.mineRho) && a.reason == z.reason);
            }
        }
    }

    // Each refusal. A good row first, with a gain in every band and the two ends of what a gain
    // may be.
    auto good = numbersOf (bytes);
    CHECK (good.size() == 57 && unpacksAsASolution (bytesOf (good)));
    good[at (0, 0, sideField)] = -1200;
    good[at (1, 3, sideField)] = 600;
    good[at (0, 0, mineField)] = -9000;
    good[at (0, 1, referenceField)] = 4000;
    good[at (1, 2, rhoField)] = -1000;
    good[at (1, 1, rhoField)] = 1000;
    good[at (1, 0, reasonField)] = static_cast<int> (StereoReason::overlap);
    CHECK (unpacksAsASolution (bytesOf (good)));

    const auto refusedWith = [&good] (size_t where, int number)
    {
        auto numbers = good;
        numbers[where] = number;
        return ! unpacksAsASolution (bytesOf (numbers));
    };

    // Any size but its own.
    {
        auto shorter = good, longer = good;
        shorter.pop_back();
        longer.push_back (0);
        CHECK (! unpacksAsASolution (bytesOf (shorter)) && ! unpacksAsASolution (bytesOf (longer)) && ! unpacksAsASolution ({}));
    }

    for (size_t split = 0; split < 2; ++split)
    {
        for (size_t b = 0; b < bandCount; ++b)
        {
            // A gain outside -12 to +6 dB, and any widening of the low band.
            CHECK (refusedWith (at (split, b, sideField), -1201) && refusedWith (at (split, b, sideField), 601));
            CHECK (refusedWith (at (split, b, sideField), 32767) && refusedWith (at (split, b, sideField), -32768));

            if (b == 0)
                CHECK (refusedWith (at (split, b, sideField), 1) && ! refusedWith (at (split, b, sideField), 0));
            else
                CHECK (! refusedWith (at (split, b, sideField), 1));

            // A width outside -90 to +40 dB, a rho outside -1 to +1, an ask outside +-60 dB.
            for (const auto field : { mineField, referenceField, afterField })
                CHECK (refusedWith (at (split, b, field), -9001) && refusedWith (at (split, b, field), 4001)
                        && ! refusedWith (at (split, b, field), -9000) && ! refusedWith (at (split, b, field), 4000));

            CHECK (refusedWith (at (split, b, rhoField), -1001) && refusedWith (at (split, b, rhoField), 1001));
            CHECK (refusedWith (at (split, b, askedField), -6001) && refusedWith (at (split, b, askedField), 6001)
                    && ! refusedWith (at (split, b, askedField), 6000));

            // A reason that does not exist.
            CHECK (refusedWith (at (split, b, reasonField), -1) && refusedWith (at (split, b, reasonField), 10));
            CHECK (! refusedWith (at (split, b, reasonField), 9));

            // A band there is too little of, or with no side, and a gain all the same.
            CHECK (refusedWith (at (split, b, reasonField), static_cast<int> (StereoReason::thin)));
            CHECK (refusedWith (at (split, b, reasonField), static_cast<int> (StereoReason::noSide)));

            auto resting = good;
            resting[at (split, b, sideField)] = 0;
            resting[at (split, b, reasonField)] = static_cast<int> (StereoReason::thin);
            CHECK (unpacksAsASolution (bytesOf (resting)));
        }
    }

    // A note that does not exist; and any gain beside a note, "mix is mono" above all.
    CHECK (refusedWith (noteAt, -1) && refusedWith (noteAt, 5));

    for (const auto note : { StereoNote::referenceIsMono, StereoNote::referenceOutOfPhase, StereoNote::mixIsMono, StereoNote::needsTheFile })
    {
        CHECK (refusedWith (noteAt, static_cast<int> (note)));

        auto resting = good;

        for (size_t split = 0; split < 2; ++split)
            for (size_t b = 0; b < bandCount; ++b)
                resting[at (split, b, sideField)] = 0;

        resting[noteAt] = static_cast<int> (note);
        const auto restingBytes = bytesOf (resting);
        PackedReader reader (restingBytes.data(), restingBytes.size());
        StereoSolution back;
        CHECK (unpackStereo (reader, back) && back.note == note && ! back.atWork());
        CHECK (back.valid == (note == StereoNote::mixIsMono));

        // One gain of a hundredth of a decibel is enough.
        resting[at (1, 2, sideField)] = -1;
        CHECK (! unpacksAsASolution (bytesOf (resting)));
    }

    // What is refused leaves what was there alone.
    {
        auto bad = good;
        bad[at (1, 3, sideField)] = 601;
        const auto badBytes = bytesOf (bad);
        PackedReader reader (badBytes.data(), badBytes.size());
        auto kept = solution;
        CHECK (! unpackStereo (reader, kept));
        CHECK (packed (kept) == bytes);
    }

    // A reference's widths.
    const auto& reference = known.referenceCutBy[0];
    const auto referenceBytes = packed (reference);
    CHECK (referenceBytes.size() == static_cast<size_t> (packedReferenceStereoBytes));

    {
        PackedReader reader (referenceBytes.data(), referenceBytes.size());
        ReferenceStereo back;
        CHECK (unpackReferenceStereo (reader, back));
        CHECK (back.valid && packed (back) == referenceBytes);
        CHECK (back.hasCorrelation && isExactlyZero (back.correlation - reference.correlation) && back.correlation > 0.5f && back.correlation < 1.0f);

        for (size_t split = 0; split < 2; ++split)
        {
            CHECK (isExactlyZero (back.wholeDb[split] - reference.wholeDb[split]));

            for (size_t b = 0; b < bandCount; ++b)
                CHECK (isExactlyZero (back.bands[split][b].widthDb - reference.bands[split][b].widthDb)
                        && isExactlyZero (back.bands[split][b].seconds - reference.bands[split][b].seconds)
                        && back.bands[split][b].thin == reference.bands[split][b].thin && ! back.bands[split][b].thin
                        && back.bands[split][b].seconds > 19.0f);
        }
    }

    const auto goodReference = numbersOf (referenceBytes);
    CHECK (goodReference.size() == 28);

    const auto referenceRefusedWith = [&goodReference] (size_t where, int number)
    {
        auto numbers = goodReference;
        numbers[where] = number;
        return ! unpacksAsAReference (bytesOf (numbers));
    };

    {
        auto shorter = goodReference, longer = goodReference;
        shorter.pop_back();
        longer.push_back (0);
        CHECK (! unpacksAsAReference (bytesOf (shorter)) && ! unpacksAsAReference (bytesOf (longer)) && ! unpacksAsAReference ({}));
        CHECK (! unpacksAsAReference (bytes) && ! unpacksAsASolution (referenceBytes));
    }

    for (size_t band = 0; band < 8; ++band)
    {
        CHECK (referenceRefusedWith (3 * band, -9001) && referenceRefusedWith (3 * band, 4001)
                && ! referenceRefusedWith (3 * band, -9000) && ! referenceRefusedWith (3 * band, 4000));
        CHECK (referenceRefusedWith (3 * band + 1, -1) && ! referenceRefusedWith (3 * band + 1, 0));
        CHECK (referenceRefusedWith (3 * band + 2, 2) && referenceRefusedWith (3 * band + 2, -1) && ! referenceRefusedWith (3 * band + 2, 1));
    }

    CHECK (referenceRefusedWith (24, -9001) && referenceRefusedWith (25, 4001));
    CHECK (referenceRefusedWith (26, -1001) && referenceRefusedWith (26, 1001) && ! referenceRefusedWith (26, -1000));
    CHECK (referenceRefusedWith (27, 2) && referenceRefusedWith (27, -1));

    // Without a reading there is no number in its place.
    CHECK (referenceRefusedWith (27, 0));

    {
        auto none = goodReference;
        none[26] = 0;
        none[27] = 0;
        const auto noneBytes = bytesOf (none);
        PackedReader reader (noneBytes.data(), noneBytes.size());
        ReferenceStereo back;
        CHECK (unpackReferenceStereo (reader, back) && back.valid && ! back.hasCorrelation);
    }
}

PROREF_TEST (stereoMatchWorksAtEveryRate)
{
    // A block is half a window of the dynamics at every rate (37 cells at 48, 96 and 192 kHz, 34
    // at 44.1, 88.2 and 176.4), a passage is three seconds, and the second split is brought back
    // in step by its own lateness. The known factors come back at every rate, and pairs of audio
    // keep under their ceilings, rendered and read again: all sixteen, at every rate.
    for (const auto sampleRate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })
    {
        const auto known = knownFactorsAt (sampleRate, 12.0);
        const auto cellRate = DynamicsLayout::cellRate (sampleRate);
        const auto window = static_cast<int> (std::lround (0.05 * cellRate));
        double worst = 0.0;
        int mostPasses = 0;

        {
            const auto writer = width::written (known.audio, Split::fir, StereoWanted::sums, sampleRate);
            const auto family48 = std::fmod (sampleRate, 48000.0) < 1.0;
            CHECK (2 * writer->stereo.blockCells + 1 == window);
            CHECK (writer->stereo.blockCells == (family48 ? 37 : 34));

            // Twelve seconds: 486 blocks, and six passages of 122 that start 61 apart.
            CHECK (writer->stereo.mid[0].size() == 486);

            for (const auto split : bothSplits)
                for (size_t b = 0; b < bandCount; ++b)
                    CHECK_MSG (known.mine.of (split).passages[b].size() == 6 && known.mine.of (split).passages[b][0].blocks == 122
                                && ! known.mine.of (split).thin[b],
                               sampleRate << " Hz, " << nameOf (split) << ", band " << b + 1 << ": " << known.mine.of (split).passages[b].size() << " passages");
        }

        for (const auto split : bothSplits)
        {
            StereoSolveStats stats;
            const auto solution = solve (known.mine, known.referenceCutBy[indexOf (split)], &stats);
            CHECK (solution.valid && everyReasonIs (solution, split, StereoReason::matched));
            mostPasses = std::max (mostPasses, stats.passes[indexOf (split)]);

            for (size_t b = 0; b < bandCount; ++b)
            {
                worst = std::max (worst, std::abs (static_cast<double> (solution.bands[indexOf (split)][b].sideDb) - KnownFactors::factorsDb[b]));
                CHECK_NEAR (solution.bands[indexOf (split)][b].sideDb, KnownFactors::factorsDb[b], 0.03);
            }
        }

        const auto which = everyPair();
        const auto all = solvePairs (sampleRate, 11.0, { 1.0 }, which);
        Over over;
        CHECK (all.size() == which.size());

        for (size_t i = 0; i < all.size(); ++i)
        {
            over.take (all[i].over);
            mostPasses = std::max ({ mostPasses, all[i].stats.passes[0], all[i].stats.passes[1] });

            CHECK (all[i].solution.valid && all[i].solution.atWork());
            CHECK_MSG (all[i].over.bySums <= roomDb, sampleRate << " Hz, pair " << which[i] << ", by its sums: " << all[i].over.bySums << " dB over");
            CHECK_MSG (all[i].over.rendered <= 0.07, sampleRate << " Hz, pair " << which[i] << ", rendered: " << all[i].over.rendered << " dB over");
            CHECK_MSG (! all[i].stats.lastResort[0] && ! all[i].stats.lastResort[1], sampleRate << " Hz, pair " << which[i] << " needed the last resort");
        }

        CHECK_LESS (mostPasses, 40);

        std::printf ("    %6.0f Hz: factors within %.3f dB (limit 0.03); %d pairs at the most %+.4f dB over by the sums and %+.4f dB rendered (limits +0.05 and +0.07); %d passes at the most\n",
                     sampleRate, worst, static_cast<int> (all.size()), over.bySums, over.rendered, mostPasses);
    }
}

PROREF_TEST (stereoSolveNeedsCrossSumsAndAMeasuredReference)
{
    // Without cross sums nothing says what a gain does on the output: every band would read as
    // if it had no side whatever its gain, every band asked wider would go straight to +6 dB,
    // and no ceiling could stop it. A capture written the way a reference is (sums only) gets
    // no answer. Nor does a reference that was never measured.
    const auto audio = width::music (12.0, 57, { -12.0, -12.0, -12.0, -12.0 });
    const auto mine = width::measureMine (audio);
    const auto sumsOnly = width::measured (audio, StereoWanted::sums);
    const auto reference = referenceAsking (mine, { 0.0, 6.0, 6.0, 6.0 });

    // The reference does ask for something, and with the cross sums it is given.
    CHECK (solve (mine, reference).valid && solve (mine, reference).atWork());

    // The same capture's own sums are the same without the cross sums; only they are missing.
    for (const auto split : bothSplits)
        for (size_t b = 0; b < bandCount; ++b)
            CHECK (sumsOnly.of (split).whole[b].side > 0.0 && ! sumsOnly.of (split).thin[b]
                   && crossSumsTogether (mine.of (split).whole[b]) > 0.0 && ! (crossSumsTogether (sumsOnly.of (split).whole[b]) > 0.0));

    auto firOnly = mine, treeOnly = mine;
    firOnly.tree = sumsOnly.tree;
    treeOnly.fir = sumsOnly.fir;

    const std::array<const width::Measured*, 3> withoutThem { &sumsOnly, &firOnly, &treeOnly };

    for (const auto* measured : withoutThem)
    {
        StereoSolveStats stats;
        stats.tries = { 7, 7 };
        const auto solution = solve (*measured, reference, &stats);
        CHECK (! solution.valid && solution.note == StereoNote::none && ! solution.atWork());
        CHECK (everyGainIsExactlyZero (solution) && everyNumberIsFinite (solution));
        CHECK (stats.tries[0] == 0 && stats.tries[1] == 0);
    }

    {
        StereoSolveStats stats;
        stats.tries = { 7, 7 };
        const ReferenceStereo neverMeasured {};
        const auto solution = solve (mine, neverMeasured, &stats);
        CHECK (! neverMeasured.valid);
        CHECK (! solution.valid && solution.note == StereoNote::none && ! solution.atWork());
        CHECK (everyGainIsExactlyZero (solution) && everyNumberIsFinite (solution));
        CHECK (stats.tries[0] == 0 && stats.tries[1] == 0);

        // A reference that was measured, and is only said not to be valid: the same.
        auto notValid = reference;
        notValid.valid = false;
        CHECK (! solve (mine, notValid).valid && everyGainIsExactlyZero (solve (mine, notValid)));
    }
}

PROREF_TEST (stereoSolveLeavesOutWhatCannotBeSound)
{
    // A sample that is not a number, or one a million times full scale, is not sound: the splits
    // leave it out (the dynamics' own rule), and the sums of the audio as it was pushed do the
    // same. So the bands stay numbers, and the match is the one the clean capture gets.
    const auto clean = width::music (20.0, 53, { -12.0, -10.0, -9.0, -8.0 });
    const auto referenceAudio = width::music (20.0, 54, { -8.0, -6.0, -12.0, -5.0 });
    const auto reference = width::measureReference (referenceAudio);

    auto broken = clean;
    static constexpr float notANumber = std::numeric_limits<float>::quiet_NaN(), endless = std::numeric_limits<float>::infinity();
    broken.left[100000] = notANumber;
    broken.right[100001] = 1.0e12f;
    broken.left[400000] = -1.0e12f;
    broken.right[400000] = notANumber;
    broken.left[700000] = endless;
    broken.right[800000] = -endless;

    const auto cleanSolution = solve (width::measureMine (clean), reference);
    const auto brokenMine = width::measureMine (broken);
    const auto solution = solve (brokenMine, reference);
    CHECK (cleanSolution.valid && cleanSolution.atWork());
    CHECK (solution.valid && everyNumberIsFinite (solution));
    double worst = 0.0;

    for (const auto split : bothSplits)
    {
        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto& sums = brokenMine.of (split).whole[b];
            CHECK (std::isfinite (sums.mid) && std::isfinite (sums.side) && std::isfinite (sums.lean) && sums.blocks > 700);

            for (const auto cross : sums.cross)
                CHECK (std::isfinite (cross));

            worst = std::max (worst, std::abs (static_cast<double> (solution.bands[indexOf (split)][b].sideDb)
                                               - static_cast<double> (cleanSolution.bands[indexOf (split)][b].sideDb)));
            CHECK_NEAR (solution.bands[indexOf (split)][b].sideDb, cleanSolution.bands[indexOf (split)][b].sideDb, 0.02);
        }
    }

    for (const auto sum : brokenMine.input)
        CHECK (std::isfinite (sum) && sum > 0.0);

    // A reference with the same in it: its widths and its correlation are the clean one's.
    auto brokenReference = referenceAudio;
    brokenReference.left[5000] = notANumber;
    brokenReference.right[300000] = 1.0e12f;
    brokenReference.right[300001] = endless;
    const auto measured = width::measureReference (brokenReference);
    CHECK (measured.valid && measured.hasCorrelation && std::isfinite (measured.correlation));
    CHECK_NEAR (measured.correlation, reference.correlation, 0.001);

    for (size_t split = 0; split < 2; ++split)
        for (size_t b = 0; b < bandCount; ++b)
            CHECK_NEAR (measured.bands[split][b].widthDb, reference.bands[split][b].widthDb, 0.02);

    std::printf ("    six samples that cannot be sound in 20 s: the gains move by %.3f dB at the most (limit 0.02); the reference's correlation reads %.3f (clean %.3f)\n",
                 worst, static_cast<double> (measured.correlation), static_cast<double> (reference.correlation));

    // Silence, on my side or the reference's: every band is thin, and there is nothing to match.
    signals::Stereo silence;
    silence.left.assign (clean.left.size(), 0.0f);
    silence.right = silence.left;

    const auto silentReference = width::measureReference (silence);
    CHECK (silentReference.valid && ! silentReference.hasCorrelation && isExactlyZero (silentReference.correlation));

    for (const auto& answer : { solve (width::measureMine (silence), reference), solve (width::measureMine (clean), silentReference),
                                solve (width::measureMine (silence), silentReference) })
    {
        CHECK (everyGainIsExactlyZero (answer) && everyNumberIsFinite (answer) && answer.note == StereoNote::none);

        for (const auto split : bothSplits)
            CHECK (everyReasonIs (answer, split, StereoReason::thin));
    }
}

PROREF_TEST (aClickMovesTheStereoMatchByLittle)
{
    // One burst of 50 ms, 10 dB over the loudest 50 ms of a minute of music, in three kinds: in
    // the middle (both channels alike), in one channel only, and different in each channel. The
    // first is the click of a kick or a snare; the other two have as much side as mid, and
    // move the gains most. It is 20 dB and more over the top band's own loudest moment, and counted with all of
    // that it would weigh like eight seconds of the music. No block weighs more than 6 dB over
    // the band's loud level, and so the click moves the match by little. The figures are a
    // known limit, measured here, and they are these cases' own: a click that is louder, longer,
    // out of phase or in another place does more. Which way a click moves the match goes by its
    // kind and by the mix. In this music one in one channel costs widening and one in the
    // middle gives some, and the music without it can then end over a ceiling (further down).
    // That is no law: in a mix that is nearly mono one click in one channel is most of the side
    // there is, and the mix is then widened where without the click it is left alone.
    static constexpr int burst = 2400;
    static constexpr double overDb = 10.0;
    static constexpr PerBand asks { -3.0, 3.0, -2.0, 3.0 }, asksAllTheRoom { -3.0, 6.0, 6.0, 6.0 };

    const auto clean = width::music (60.0, 55, { -9.0, -8.0, -8.0, -8.0 });
    const auto mine = width::measureMine (clean);
    const auto reference = referenceAsking (mine, asks);
    const auto cleanSolution = solve (mine, reference);
    const auto loudest = loudestMomentOf (clean);
    CHECK (cleanSolution.valid && cleanSolution.atWork());

    // The music has no block that is held: it is measured with all it has.
    CHECK (nothingWasHeld (mine));

    std::array<double, 3> moved {};
    static constexpr std::array<const char*, 3> kinds { "in the middle", "in one channel", "different in each channel" };
    static constexpr std::array<Burst, 3> bursts { Burst::inTheMiddle, Burst::inOneChannel, Burst::differentInEachChannel };

    for (size_t kind = 0; kind < kinds.size(); ++kind)
    {
        const auto clicked = width::measureMine (withBurst (clean, loudest, 1440000, burst, overDb, bursts[kind]));
        const auto solution = solve (clicked, reference);
        CHECK (solution.valid && ! nothingWasHeld (clicked));
        moved[kind] = mostMoved (solution, cleanSolution);
        std::printf ("    a click %s: the gains move by %.2f dB at the most (limit %.1f)\n", kinds[kind], moved[kind], kind == 0 ? 0.1 : 0.3);
    }

    CHECK_LESS (moved[0], 0.1);
    CHECK_LESS (moved[1], 0.3);
    CHECK_LESS (moved[2], 0.3);

    // What the rule cannot do, measured and held to what was measured: `count` clicks of one
    // kind, spread evenly over a capture of so many seconds.
    struct Clicked
    {
        double moved = 0.0;                 // the gains, against those without the clicks: at the most
        double raised = -100.0;             // the music by its own sums: how much wider than with the gains it gets without the clicks
        double musicOver = -100.0;          // the music by its own sums: how far past max (ceiling, before)
        double captureOver = -100.0;        // the capture, clicks and all, by its own sums: the same
    };

    const auto clicksIn = [] (double seconds, int count, Burst kind, const PerBand& asked, bool& anythingThin)
    {
        const auto music = width::music (seconds, 55, { -9.0, -8.0, -8.0, -8.0 });
        const auto measured = width::measureMine (music);
        const auto asking = referenceAsking (measured, asked);
        const auto level = loudestMomentOf (music);
        auto clicked = music;

        for (int c = 0; c < count; ++c)
            clicked = withBurst (std::move (clicked), level, music.left.size() * static_cast<size_t> (c + 1) / static_cast<size_t> (count + 1) + 311,
                                 burst, overDb, kind, 56u + static_cast<std::uint32_t> (c));

        const auto measuredClicked = width::measureMine (clicked);

        for (const auto split : bothSplits)
            for (size_t b = 0; b < bandCount; ++b)
                anythingThin = anythingThin || measured.of (split).thin[b] || measuredClicked.of (split).thin[b];

        // Music alone is still measured with all it has, however short the capture.
        anythingThin = anythingThin || ! nothingWasHeld (measured);
        const auto withClicks = solve (measuredClicked, asking), without = solve (measured, asking);

        Clicked result;
        result.moved = mostMoved (withClicks, without);

        // What the music itself then reads, by its own sums, against what it reads with the
        // gains it gets without the clicks.
        for (const auto split : bothSplits)
            for (size_t b = 0; b < bandCount; ++b)
                result.raised = std::max (result.raised, width::outputWidthOf (measured.of (split).whole[b], gainsOf (withClicks, split))
                                                           - width::outputWidthOf (measured.of (split).whole[b], gainsOf (without, split)));

        // And against its ceilings: the music alone, and the capture the gains were solved on.
        result.musicOver = overBySums (measured, withClicks);
        result.captureOver = overBySums (measuredClicked, withClicks);
        return result;
    };

    auto anythingThin = false;

    // The shortest capture there is a match from. A click weighs more in it, and it has few
    // blocks: one in a hundred is four of them, two clicks are four to six. They would then be
    // the band's loud level themselves and be weighed in full (the gains moved by 6 dB before
    // the loud level was taken over at least twelve blocks).
    const auto oneInAShortCapture = clicksIn (10.5, 1, Burst::inOneChannel, asks, anythingThin);
    const auto twoInAShortCapture = clicksIn (10.5, 2, Burst::inOneChannel, asks, anythingThin);
    const auto fourInAShortCapture = clicksIn (10.5, 4, Burst::inOneChannel, asks, anythingThin);
    std::printf ("    in 10.5 s: one click in one channel moves the gains by %.2f dB, two by %.2f dB, four by %.2f dB (limits 0.85, 1.5, 2.7)\n",
                 oneInAShortCapture.moved, twoInAShortCapture.moved, fourInAShortCapture.moved);
    CHECK_LESS (oneInAShortCapture.moved, 0.85);
    CHECK_LESS (twoInAShortCapture.moved, 1.5);
    CHECK_LESS (fourInAShortCapture.moved, 2.7);

    // A click that is held still decides where the ceiling is, in a capture of under half a
    // minute: it makes the passages it lies in wider, there are two of them, and with fewer
    // than twenty passages the one the ceiling is held on is then the click's. Two clicks do
    // the same in a minute. Asked for all the room there is, the bands are then widened less.
    // In these three cases the click in one channel costs widening, and the music itself does
    // not end wider than it does without the click.
    const auto oneWithAllTheRoom = clicksIn (20.0, 1, Burst::inOneChannel, asksAllTheRoom, anythingThin);
    const auto twoWithAllTheRoom = clicksIn (60.0, 2, Burst::inOneChannel, asksAllTheRoom, anythingThin);
    const auto oneInAMinuteWithAllTheRoom = clicksIn (60.0, 1, Burst::inOneChannel, asksAllTheRoom, anythingThin);
    const auto mostRaised = std::max ({ oneWithAllTheRoom.raised, twoWithAllTheRoom.raised, oneInAMinuteWithAllTheRoom.raised });
    std::printf ("    asked for all the room: one click in one channel in 20 s takes %.2f dB off a gain, two in a minute %.2f dB, one in a minute %.2f dB (limits 1.5, 1.45, 0.15); in these three cases the music, by its own sums, does not end wider than without the clicks (%+.3f dB at the most, limit +0.011)\n",
                 oneWithAllTheRoom.moved, twoWithAllTheRoom.moved, oneInAMinuteWithAllTheRoom.moved, mostRaised);
    CHECK_LESS (oneWithAllTheRoom.moved, 1.5);
    CHECK_LESS (twoWithAllTheRoom.moved, 1.45);
    CHECK_LESS (oneInAMinuteWithAllTheRoom.moved, 0.15);
    CHECK_MSG (mostRaised < 0.011, "with the clicks in one channel of these three cases the music ends " << mostRaised << " dB wider than without them");

    // A click in the middle does the opposite. It is mono, so the passages it lies in read
    // narrower than their music is; the solver has more room there and gives more, and the
    // music without the click then ends over its ceiling. Asked for all the room, in the
    // shortest capture: one click, and four (as many as are held). With one click the figure
    // is band 2's, where the click is not loud enough to be held: the rule has no part in it
    // (the same figure with no block held at all, tried). With four it is band 3's, where
    // the clicks are held, and the rule keeps the figure where it is: 0.85 dB without it.
    const auto oneInTheMiddle = clicksIn (10.5, 1, Burst::inTheMiddle, asksAllTheRoom, anythingThin);
    const auto fourInTheMiddle = clicksIn (10.5, 4, Burst::inTheMiddle, asksAllTheRoom, anythingThin);
    std::printf ("    asked for all the room, clicks in the middle in 10.5 s: with one the music, by its own sums, ends %+.3f dB over its ceiling (from +0.15 to +0.21), with four %+.3f dB (from +0.40 to +0.68)\n",
                 oneInTheMiddle.musicOver, fourInTheMiddle.musicOver);
    CHECK_MSG (oneInTheMiddle.musicOver > 0.15 && oneInTheMiddle.musicOver < 0.21,
               "one click in the middle: the music ends " << oneInTheMiddle.musicOver << " dB over its ceiling");
    CHECK_MSG (fourInTheMiddle.musicOver > 0.4 && fourInTheMiddle.musicOver < 0.68,
               "four clicks in the middle: the music ends " << fourInTheMiddle.musicOver << " dB over its ceiling");

    // What does hold with a click of any kind: by the capture's own sums, as the measure
    // weighs them, no band ends more than the room past its ceiling.
    const auto captureOver = std::max ({ oneInAShortCapture.captureOver, twoInAShortCapture.captureOver, fourInAShortCapture.captureOver,
                                         oneWithAllTheRoom.captureOver, twoWithAllTheRoom.captureOver, oneInAMinuteWithAllTheRoom.captureOver,
                                         oneInTheMiddle.captureOver, fourInTheMiddle.captureOver });
    std::printf ("    by the capture's own sums, clicks and all: %+.4f dB over a ceiling at the most (the room is 0.05)\n", captureOver);
    CHECK_MSG (captureOver <= roomDb, "a capture with clicks ends " << captureOver << " dB over a ceiling by its own sums");
    CHECK (! anythingThin);
}

PROREF_TEST (monoSourceLouderInOneChannelIsNotWidened)
{
    // One mono source that is louder in the left channel has a side: all of it is its mid times
    // a number. Turning that side up does not widen anything, it slides the source further left.
    // The free side, which is the side less what is only the mid again, is nothing, and so is
    // every gain: the balance between the channels stays the input's.
    const auto source = withBothChannelsAlike (width::music (20.0, 57, { -12.0, -12.0, -12.0, -12.0 }));
    const auto reference = width::measureReference (width::music (20.0, 58, { -8.0, -8.0, -8.0, -8.0 }));

    for (const auto rightDb : { -1.0, -3.0, -6.0 })
    {
        const auto audio = withRightChannel (source, signals::dbToGain (rightDb));
        const auto mine = width::measureMine (audio);
        const auto solution = solve (mine, reference);
        CHECK (solution.valid && solution.note == StereoNote::mixIsMono);
        CHECK (everyGainIsExactlyZero (solution));

        for (const auto split : bothSplits)
        {
            for (size_t b = 0; b < bandCount; ++b)
            {
                // It reads as a width, and at 3 and 6 dB as one that would be widened.
                const auto& band = solution.bands[indexOf (split)][b];
                CHECK (band.mineDb > -26.0f && band.mineDb < -8.0f && band.askedDb > 1.0f);
                CHECK (rightDb > -2.0 || band.mineDb > -18.0f);
                CHECK_LESS (width::freeWidthOf (mine.of (split).whole[b]), -60.0);
                CHECK (band.reason == StereoReason::nearMono);
            }

            // Rendered with what was solved: left against right as it came.
            const auto output = width::scaleBandSides (audio, gainsOf (solution, split), split);
            const auto out = width::channelsOf (output), in = width::channelsOf (audio);
            CHECK_NEAR (width::decibels (out.left) - width::decibels (out.right), -rightDb, 0.01);
            CHECK_NEAR (width::decibels (out.left) - width::decibels (out.right), width::decibels (in.left) - width::decibels (in.right), 0.01);
        }

        std::printf ("    right channel %.0f dB down: the bands read %.1f dB S/M and %.0f dB free; every gain 0\n", -rightDb,
                     static_cast<double> (solution.bands[0][1].mineDb), std::max (-200.0, width::freeWidthOf (mine.fir.whole[1])));
    }
}

PROREF_TEST (sideAtACrossoverDoesNotSetNeighboursAgainstEachOther)
{
    // A side that lies in the overlap of two bands is moved by either band's gain, and nearly as
    // much. Asked to narrow the one and widen the other, the gains that make the output exact are
    // several times the asks, one against the other. No gain goes further than 3 dB past its own
    // ask, and a band that is not asked wider is never widened.
    const auto audio = sideAtTheLowCrossover (20.0);
    const auto mine = width::measureMine (audio);

    for (const auto split : bothSplits)
        std::printf ("    %s: bands 1 and 2 read %.2f and %.2f dB S/M; of band 2's side at unity, %.0f %% is band 1's own\n", nameOf (split),
                     width::widthOf (mine.of (split).whole[0]), width::widthOf (mine.of (split).whole[1]),
                     100.0 * mine.of (split).whole[1].cross[0] / mine.of (split).whole[1].side);

    for (size_t i = 0; i < crossoverAsks.size(); ++i)
    {
        const auto& asks = crossoverAsks[i];
        const auto reference = referenceAsking (mine, asks);
        StereoSolveStats stats;
        const auto solution = solve (mine, reference, &stats);
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            show (i == 0 ? "asked -2 and +2" : i == 1 ? "asked 0 and +3" : "asked -3 and 0", solution, split);
            CHECK (! stats.lastResort[indexOf (split)]);

            for (size_t b = 0; b < bandCount; ++b)
            {
                CHECK_NEAR (bands[b].askedDb, asks[b], 0.006);
                CHECK_MSG (bands[b].sideDb >= static_cast<float> (std::min (0.0, asks[b]) - 3.01) && bands[b].sideDb <= static_cast<float> (std::max (0.0, asks[b]) + 3.01),
                           nameOf (split) << ", band " << b + 1 << ": " << bands[b].sideDb << " dB for an ask of " << asks[b]);
                CHECK_MSG (asks[b] > 0.0 || bands[b].sideDb <= 0.0f, nameOf (split) << ", band " << b + 1 << " is widened by " << bands[b].sideDb << " dB with nothing asked");
            }

            // The two bands do pull at each other: the low band rests on its bound.
            if (i == 0)
            {
                CHECK (bands[0].sideDb < -4.5f && bands[0].reason == StereoReason::overlap && bands[1].sideDb > 2.0f);

                // On the output band 2 is where the reference is.
                const auto read = width::bandWidths (width::scaleBandSides (audio, gainsOf (solution, split), split), split);
                CHECK_NEAR (read[1], reference.bands[indexOf (split)][1].widthDb, 0.03);
                std::printf ("    %s: on the output band 2 reads %.2f dB for %.2f asked of it, band 1 %.2f dB short of its ask\n", nameOf (split),
                             read[1], static_cast<double> (reference.bands[indexOf (split)][1].widthDb),
                             read[0] - static_cast<double> (reference.bands[indexOf (split)][0].widthDb));
            }

            if (i == 2)
                CHECK (isExactlyZero (bands[1].sideDb) && bands[1].reason == StereoReason::overlap);
        }
    }
}

PROREF_TEST (bandOverItsCeilingDoesNotStopItsNeighbours)
{
    // A top band that is over its ceiling may not be raised, and widening the band under it does
    // raise it a little. That is no reason to widen nothing. The bands beside it are widened as
    // far as leaves it where it was: by its own gain if it can be narrowed, and if it cannot (its
    // side is as loud as its mid), as far as raises it by 0.05 dB.
    for (const auto sideOverMid : { true, false })
    {
        const auto topDb = sideOverMid ? 1.0 : -1.0;
        const auto audio = narrowUnderAWideTop (sideOverMid);
        const auto mine = width::measureMine (audio);
        const auto reference = referenceAsking (mine, middleAskedWider);
        StereoSolveStats stats;
        const auto solution = solve (mine, reference, &stats);
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            show (sideOverMid ? "top at +1 dB" : "top at -1 dB", solution, split);
            CHECK (! stats.lastResort[indexOf (split)]);
            CHECK_MSG (std::abs (static_cast<double> (bands[3].mineDb) - topDb) <= 0.25, nameOf (split) << ": the top band reads " << bands[3].mineDb << " dB");
            CHECK (bands[3].mineDb > StereoLayout::ceilingDb (3));

            // Rendered: with every gain at 0, and with the gains.
            const auto outputs = width::scaleBandSides (audio, std::vector<PerBand> { PerBand {}, gainsOf (solution, split) }, split);
            const auto before = width::bandWidths (outputs[0], split), after = width::bandWidths (outputs[1], split);
            CHECK (bands[0].sideDb <= 0.0f);

            if (sideOverMid)
            {
                // It cannot be narrowed: its neighbours are held to what raises it by the room.
                CHECK_MSG (bands[1].sideDb >= 2.0f && bands[2].sideDb >= 2.0f, nameOf (split) << ": the middle is given " << bands[1].sideDb << " and " << bands[2].sideDb << " dB");
                CHECK (isExactlyZero (bands[3].sideDb) && stats.lowered[indexOf (split)] > 0);
                CHECK_MSG (after[3] - before[3] <= 0.07, nameOf (split) << ": the top band reads " << after[3] - before[3] << " dB more than it did");
                CHECK_GREATER (after[3] - before[3], 0.02);
                std::printf ("    %s: the top reads %+.3f dB more than before (room 0.05, limit 0.07); band 3 ends %.2f dB short of the reference\n", nameOf (split),
                             after[3] - before[3], static_cast<double> (reference.bands[indexOf (split)][2].widthDb) - after[2]);
            }
            else
            {
                // It can: it gives way by a little, and everything ends where the reference is.
                double worst = 0.0;

                for (size_t b = 0; b < bandCount; ++b)
                {
                    worst = std::max (worst, std::abs (after[b] - static_cast<double> (reference.bands[indexOf (split)][b].widthDb)));
                    CHECK_NEAR (after[b], reference.bands[indexOf (split)][b].widthDb, 0.03);
                }

                CHECK (bands[3].sideDb < 0.0f && bands[3].sideDb > -0.5f);
                CHECK_NEAR (after[3], before[3], 0.03);
                std::printf ("    %s: every band on the output within %.3f dB of the reference (limit 0.03); the top reads %+.3f dB against before\n",
                             nameOf (split), worst, after[3] - before[3]);
            }
        }
    }

    // Which neighbour gives way, where two are widened beside a band that is over its ceiling
    // and cannot be narrowed: the one whose side is the larger share of that band's side. On
    // made-up sums: band 3 at +1 dB S/M, bands 2 and 4 asked 4 dB wider. A fifth of band 3's
    // side is band 4's and a five-hundredth is band 2's, so band 4 is the one that raises it.
    // (The other way round it is band 2 that has more of band 3 in it, a tenth of its side
    // against a thousandth of band 4's: that is not what is asked here.) Band 4 is held to what
    // raises band 3 by the room, and band 2 keeps all it was asked.
    {
        static constexpr PerBand widthsDb { -20.0, -14.0, 1.0, -10.0 };
        static constexpr std::array<PerBand, bandCount> shares {{ { 1.0, 0.0, 0.0, 0.0 },
                                                                  { 0.0, 0.9, 0.1, 0.0 },
                                                                  { 0.0, 0.002, 0.798, 0.2 },
                                                                  { 0.0, 0.0, 0.001, 0.999 } }};
        const auto mine = bandsSharing (widthsDb, shares);
        StereoSolveStats stats;
        const auto solution = solve (mine, referenceAsking (mine, { 0.0, 4.0, 0.0, 4.0 }), &stats);
        CHECK (solution.valid && solution.note == StereoNote::none);

        for (const auto split : bothSplits)
        {
            const auto& bands = solution.bands[indexOf (split)];
            const auto& third = mine.of (split).whole[2];
            const auto raised = width::outputWidthOf (third, gainsOf (solution, split)) - width::widthOf (third);
            show ("band 3 over its ceiling between two widened bands", solution, split);

            CHECK (! stats.lastResort[indexOf (split)] && stats.lowered[indexOf (split)] > 0);
            CHECK (isExactlyZero (bands[0].sideDb) && isExactlyZero (bands[2].sideDb));
            CHECK_MSG (bands[3].sideDb < bands[1].sideDb, nameOf (split) << ": band 2 is given " << bands[1].sideDb << " dB and band 4 " << bands[3].sideDb << " dB");
            CHECK_MSG (bands[1].sideDb >= 4.0f && bands[1].reason == StereoReason::matched,
                       nameOf (split) << ": band 2 is given " << bands[1].sideDb << " dB, " << nameOf (bands[1].reason));
            CHECK_MSG (bands[3].sideDb > 0.0f && bands[3].sideDb < 0.5f && bands[3].reason == StereoReason::ceiling,
                       nameOf (split) << ": band 4 is given " << bands[3].sideDb << " dB, " << nameOf (bands[3].reason));
            CHECK_MSG (raised <= roomDb && raised > 0.02, nameOf (split) << ": band 3 reads " << raised << " dB more than it did");

            if (split == Split::fir)
                std::printf ("    band 2 keeps %+.2f dB, band 4 is held at %+.2f dB; band 3 reads %+.3f dB more than before (room 0.05)\n",
                             static_cast<double> (bands[1].sideDb), static_cast<double> (bands[3].sideDb), raised);
        }
    }
}

PROREF_TEST (aBlockCountsOnlyWhenEveryCellOfItCounts)
{
    // A block of 25 ms goes into a band's sums when every one of its cells lies in a window the
    // dynamics count, and not when only some do: at the edges of a sound, half a block is sound
    // and half is what the gate left out, and a width read of that is not the sound's. Here the
    // top band sounds for 0.3 s every 1.5 s, and in one passage for 1.5 s on end: each sound
    // has a block at either end that is partly counted. The test counts for itself.
    const BedUnderAShortTop capture (60.0, -5.0);
    const auto audio = capture.with ({ 4 });
    static constexpr size_t top = bandCount - 1;
    static constexpr size_t passageBlocks = 122, hopBlocks = 61;

    for (const auto split : bothSplits)
    {
        const auto fir = width::written (audio, Split::fir, StereoWanted::sumsAndCross);
        const auto writer = split == Split::fir ? nullptr : width::written (audio, Split::tree, StereoWanted::sumsAndCross);
        const auto& own = split == Split::fir ? *fir : *writer;
        const auto cells = countedCells (own.series, fir->series);
        const auto measure = measureStereo (own.stereo, cells, own.series.cellRate);

        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto counted = width::countedSumsOf (own.stereo, cells, b);
            CHECK_MSG (measure.whole[b].blocks == counted.blocks, nameOf (split) << ", band " << b + 1 << ": " << measure.whole[b].blocks
                                                                                 << " blocks in the sums, " << counted.blocks << " with every cell counted");

            // Nothing here is far over the band's loud level: every block with all it has.
            CHECK_NEAR (measure.whole[b].mid, counted.mid, 1.0e-9 * counted.mid);
            CHECK_NEAR (measure.whole[b].side, counted.side, 1.0e-9 * counted.side);

            // The bed never stops: every block of it counts wholly, and "some cells" is the same.
            if (b < 2)
                CHECK (counted.touched == counted.blocks && counted.blocks > 2400);
        }

        // The top band: forty sounds and one long one. Counting the blocks that only some
        // cells count of would be one more at either end of each.
        const auto counted = width::countedSumsOf (own.stereo, cells, top);
        CHECK_MSG (counted.touched >= counted.blocks + 40 && counted.blocks > 300, nameOf (split) << ": " << counted.blocks << " blocks with every cell counted, "
                                                                                                << counted.touched << " with some");

        // And the one passage that is kept, of the 122 blocks from the fourth step on: the
        // same count. (61 or more make a passage one that is kept.)
        size_t inThePassage = 0;
        const auto blockCells = static_cast<size_t> (own.stereo.blockCells);

        for (size_t n = 4 * hopBlocks; n < 4 * hopBlocks + passageBlocks; ++n)
        {
            const auto first = cells.counted[top].begin() + static_cast<std::ptrdiff_t> (n * blockCells);
            inThePassage += std::all_of (first, first + static_cast<std::ptrdiff_t> (blockCells), [] (char cell) { return cell != 0; }) ? size_t { 1 } : size_t { 0 };
        }

        CHECK (measure.passages[top].size() == 1);

        if (! measure.passages[top].empty())
            CHECK_MSG (static_cast<size_t> (measure.passages[top].front().blocks) == inThePassage && inThePassage >= 61 && inThePassage < 90,
                       nameOf (split) << ": the kept passage has " << measure.passages[top].front().blocks << " blocks, " << inThePassage << " counted here");

        std::printf ("    %s: the top band has %d blocks with every cell counted (%d with some), %d of 122 in the one passage kept\n",
                     nameOf (split), counted.blocks, counted.touched, static_cast<int> (inThePassage));
    }
}

PROREF_TEST (treeCellsCountByTheLinearPhaseSplitsGate)
{
    // What counts as sound is decided once for a mix: 50 dB under the level of its four bands
    // together, as the linear-phase split hears them. The tree's bands are measured with that
    // same gate, so that the two splits count the same stretches. On series made up for it:
    // steady bands, and the same audio through "the other split" 60 dB quieter.
    static constexpr size_t cells = 30000;              // 20 s
    LevelSeries loud, quiet;

    for (size_t b = 0; b < bandCount; ++b)
    {
        loud.up[b].assign (cells, 1.0f);
        loud.down[b].assign (cells, 1.0f);
        quiet.up[b].assign (cells, 1.0e-6f);
        quiet.down[b].assign (cells, 1.0e-6f);
    }

    // By its own gate every cell of the quiet series counts (its four bands together are at
    // -51 dBFS, far over what is taken for silence): all but the few past the last window,
    // which no window speaks for.
    static constexpr size_t window = 75;
    const auto alone = countedCells (quiet);
    // By the gate of the loud one, none does. And the other way round, all do.
    const auto gated = countedCells (quiet, loud);
    const auto other = countedCells (loud, quiet);

    for (size_t b = 0; b < bandCount; ++b)
    {
        const auto countOf = [b] (const CountedCells& counted)
        {
            return static_cast<size_t> (std::count_if (counted.counted[b].begin(), counted.counted[b].end(), [] (char cell) { return cell != 0; }));
        };

        CHECK (countOf (alone) + window > cells && ! alone.thin[b] && alone.seconds[b] > 19.0f);
        CHECK_MSG (countOf (gated) == 0 && gated.thin[b] && isExactlyZero (gated.seconds[b]) && gated.counted[b].size() == cells,
                   "band " << b + 1 << ": " << countOf (gated) << " cells count, " << gated.seconds[b] << " s");
        CHECK (countOf (other) == countOf (alone) && ! other.thin[b]);
    }

    // And on audio: the two splits of one capture count the same seconds, band by band, to
    // within the windows at the edges of its sounds.
    const BedUnderAShortTop capture (30.0, -5.0);
    const auto audio = capture.with();
    const auto fir = width::written (audio, Split::fir, StereoWanted::sums);
    const auto tree = width::written (audio, Split::tree, StereoWanted::sums);
    const auto firCells = countedCells (fir->series), treeCells = countedCells (tree->series, fir->series);

    for (size_t b = 0; b < bandCount; ++b)
        CHECK_MSG (std::abs (static_cast<double> (firCells.seconds[b]) - static_cast<double> (treeCells.seconds[b])) < 0.5 && firCells.thin[b] == treeCells.thin[b],
                   "band " << b + 1 << ": " << firCells.seconds[b] << " s through the linear-phase split, " << treeCells.seconds[b] << " s through the tree");

    std::printf ("    the top band's short sounds: %.2f s counted through the linear-phase split, %.2f s through the tree\n",
                 static_cast<double> (firCells.seconds[3]), static_cast<double> (treeCells.seconds[3]));
}

PROREF_TEST (bandWithNoKeptPassageIsHeldOnTheWholeCapture)
{
    // Twelve seconds of short sounds in the top band, spread evenly over a minute: enough to
    // match with, and in no passage of three seconds is half of it sound. There is then no
    // passage to hold the ceiling in. The band is held on the whole capture, and that is all.
    static constexpr double topDb = -5.0, wideDb = 2.0;
    static constexpr PerBand asks { 0.0, 0.0, 0.0, 6.0 };
    static constexpr size_t top = bandCount - 1;
    const PerBand unity {};
    const BedUnderAShortTop capture (60.0, topDb);

    const auto sparse = width::measureMine (capture.with());
    const auto reference = referenceAsking (sparse, asks);

    {
        StereoSolveStats stats;
        const auto solution = solve (sparse, reference, &stats);
        CHECK (solution.valid && solution.note == StereoNote::none && everyNumberIsFinite (solution));

        for (const auto split : bothSplits)
        {
            const auto& measure = sparse.of (split);
            const auto& band = solution.bands[indexOf (split)][top];
            show ("no passage kept", solution, split);

            CHECK_MSG (! measure.thin[top] && measure.passages[top].empty(),
                       nameOf (split) << ": the top band counts " << measure.seconds[top] << " s and keeps " << measure.passages[top].size() << " passages");
            CHECK (measure.seconds[top] > 10.0f && measure.seconds[top] < 24.0f && ! measure.passages[0].empty());
            CHECK (! stats.lastResort[indexOf (split)]);

            // Widened as far as the ceiling over the whole capture, and held there.
            CHECK_MSG (band.sideDb > 2.0f && band.sideDb < 5.0f && band.reason == StereoReason::ceiling,
                       nameOf (split) << ": the top band is given " << band.sideDb << " dB, " << nameOf (band.reason));
            const auto reads = width::outputWidthOf (measure.whole[top], gainsOf (solution, split));
            CHECK_MSG (reads <= ceilingOf (top) + roomDb && reads > ceilingOf (top) - 0.03, nameOf (split) << ": on the whole capture the top band reads " << reads << " dB");
        }

        std::printf ("    12 s of short sounds in a minute: the top band counts %.1f s, keeps no passage, and is given %+.2f dB (linear-phase) to read %.2f dB (ceiling %.2f)\n",
                     static_cast<double> (sparse.fir.seconds[top]), static_cast<double> (solution.bands[0][top].sideDb),
                     width::outputWidthOf (sparse.fir.whole[top], gainsOf (solution, Split::fir)), ceilingOf (top));
    }

    // With one to nine passages kept there is no "one in ten": the widest of them decides. A
    // capture whose one wide passage would pass the ceiling gets less gain than the same
    // capture without it.
    const std::array<std::vector<int>, 3> kept {{ { 20 }, { 4, 11, 18, 25, 32 }, { 2, 6, 10, 14, 18, 22, 26, 30, 34 } }};

    for (const auto& dense : kept)
    {
        const auto plain = width::measureMine (capture.with (dense));
        const auto withAWideOne = width::measureMine (capture.with (dense, dense[dense.size() / 2], wideDb));
        const auto plainSolution = solve (plain, reference);
        const auto solution = solve (withAWideOne, reference);

        // The whole-capture answer for the capture with the wide passage: the passages unsaid.
        auto unsaid = withAWideOne;
        unsaid.fir.passages[top].clear();
        unsaid.tree.passages[top].clear();
        const auto wholeSolution = solve (unsaid, reference);
        CHECK (plainSolution.valid && solution.valid && wholeSolution.valid && everyNumberIsFinite (solution));

        for (const auto split : bothSplits)
        {
            const auto& measure = withAWideOne.of (split);
            const auto gains = gainsOf (solution, split);
            const auto gain = solution.bands[indexOf (split)][top].sideDb;

            CHECK_MSG (plain.of (split).passages[top].size() == dense.size() && measure.passages[top].size() == dense.size(),
                       nameOf (split) << ": " << measure.passages[top].size() << " passages kept, " << dense.size() << " meant");
            CHECK (! measure.thin[top]);

            // Before any gain the wide passage is under the ceiling, and the whole capture's
            // answer would take it past.
            double widestBefore = -100.0, widest = -100.0, widestUnsaid = -100.0;

            for (const auto& passage : measure.passages[top])
            {
                widestBefore = std::max (widestBefore, width::outputWidthOf (passage, unity));
                widest = std::max (widest, width::outputWidthOf (passage, gains));
                widestUnsaid = std::max (widestUnsaid, width::outputWidthOf (passage, gainsOf (wholeSolution, split)));
            }

            CHECK (widestBefore < ceilingOf (top) - 1.0 && widestUnsaid > ceilingOf (top) + 1.0);

            // Less than without the wide passage, and less than the whole capture alone asks for.
            CHECK_MSG (gain < plainSolution.bands[indexOf (split)][top].sideDb - 1.0f && gain < wholeSolution.bands[indexOf (split)][top].sideDb - 1.0f && gain > 0.5f,
                       nameOf (split) << ", " << dense.size() << " kept: " << gain << " dB with a wide passage, "
                                      << plainSolution.bands[indexOf (split)][top].sideDb << " dB without, " << wholeSolution.bands[indexOf (split)][top].sideDb
                                      << " dB for the whole capture alone");

            // It is the widest passage that is held at the ceiling, and it is held there.
            CHECK_MSG (widest <= ceilingOf (top) + roomDb && widest > ceilingOf (top) - 0.03,
                       nameOf (split) << ", " << dense.size() << " kept: the widest passage reads " << widest << " dB on the output");
            CHECK (width::outputWidthOf (measure.whole[top], gains) <= std::max (ceilingOf (top), width::outputWidthOf (measure.whole[top], unity)) + roomDb);
            CHECK (solution.bands[indexOf (split)][top].reason == StereoReason::ceiling);

            if (split == Split::fir)
                std::printf ("    %d passages kept, one of them wide (%.2f dB before): %+.2f dB (%+.2f without it, %+.2f for the whole capture alone); the widest reads %.2f dB\n",
                             static_cast<int> (dense.size()), widestBefore, static_cast<double> (gain), static_cast<double> (plainSolution.bands[0][top].sideDb),
                             static_cast<double> (wholeSolution.bands[0][top].sideDb), widest);
        }

        // With ten kept, one passage may be over: the second widest decides. The nine and one
        // more that is like the others (the sums of one of them again): the wide one alone now
        // costs nothing.
        if (dense.size() == 9)
        {
            auto ten = withAWideOne;

            for (auto* measure : { &ten.fir, &ten.tree })
            {
                const auto& passages = measure->passages[top];

                if (passages.empty())
                    continue;                           // (the checks above have said so)

                const auto narrowest = std::min_element (passages.begin(), passages.end(), [] (const StereoSums& a, const StereoSums& b)
                {
                    return width::widthOf (a) < width::widthOf (b);
                });

                const auto again = *narrowest;
                measure->passages[top].push_back (again);
            }

            const auto tenSolution = solve (ten, reference);

            for (const auto split : bothSplits)
            {
                CHECK (ten.of (split).passages[top].size() == 10);
                CHECK_MSG (tenSolution.bands[indexOf (split)][top].sideDb > solution.bands[indexOf (split)][top].sideDb + 1.0f,
                           nameOf (split) << ": " << tenSolution.bands[indexOf (split)][top].sideDb << " dB with ten kept, "
                                          << solution.bands[indexOf (split)][top].sideDb << " dB with nine");
                CHECK_NEAR (tenSolution.bands[indexOf (split)][top].sideDb, wholeSolution.bands[indexOf (split)][top].sideDb, 0.011);
            }

            std::printf ("    ten kept, one of them wide: %+.2f dB (one passage in ten may be over)\n", static_cast<double> (tenSolution.bands[0][top].sideDb));
        }
    }
}

PROREF_TEST (solveStopsWhenItHasSettled)
{
    // The four gains are found together, pass after pass, and the solve stops after the first
    // pass in which none of them moved by 0.005 dB. That is long before the 64 it may take; and
    // where no guard is at work it has then put the output on the reference.
    int mostPasses = 0, cases = 0, unguarded = 0;
    double worst = 0.0;

    const auto take = [&mostPasses, &cases, &unguarded, &worst] (const char* name, const width::Measured& mine, const ReferenceStereo& reference)
    {
        StereoSolveStats stats;
        const auto solution = solve (mine, reference, &stats);
        ++cases;

        for (const auto split : bothSplits)
        {
            const auto passes = stats.passes[indexOf (split)];
            mostPasses = std::max (mostPasses, passes);
            CHECK_MSG (passes < 40, name << ", " << nameOf (split) << ": " << passes << " passes");

            if (! solution.valid || ! everyReasonIs (solution, split, StereoReason::matched))
                continue;

            // No guard at work. Where a band is asked for more than the dead zone, the output
            // is where the reference is.
            auto asked = false;

            for (const auto& band : solution.bands[indexOf (split)])
            {
                if (std::abs (band.askedDb) < 0.6f)
                    continue;

                asked = true;
                worst = std::max (worst, std::abs (static_cast<double> (band.afterDb) - static_cast<double> (band.referenceDb)));
                CHECK_MSG (std::abs (band.afterDb - band.referenceDb) <= 0.03f, name << ", " << nameOf (split) << ": the output reads " << band.afterDb
                                                                                    << " dB, the reference " << band.referenceDb);
            }

            unguarded += asked ? 1 : 0;
        }
    };

    // The known factors, each split's own and the other's.
    const auto& known = knownFactors();
    take ("known factors, linear-phase", known.mine, known.referenceCutBy[0]);
    take ("known factors, tree", known.mine, known.referenceCutBy[1]);

    // The made-up pairs, and the pairs of audio: two of those are the top over its ceiling with
    // the middle asked wider.
    for (std::uint32_t seed = 1; seed <= 200; ++seed)
    {
        const auto made = madeUp (seed);
        take ("a made-up pair", made.mine, made.reference);
    }

    for (const auto& pair : pairSums())
        take ("a pair of audio", pair.mine, pair.reference);

    // The side at a crossover.
    {
        const auto mine = width::measureMine (sideAtTheLowCrossover (12.0));

        for (const auto& asks : crossoverAsks)
            take ("side at a crossover", mine, referenceAsking (mine, asks));
    }

    CHECK (cases == 2 + 200 + 16 + 3 && unguarded >= 4);
    CHECK_GREATER (mostPasses, 8);
    std::printf ("    %d cases: %d passes at the most (limit 40, and 64 allowed); in the %d solves with no guard at work the output is within %.3f dB of the reference (limit 0.03)\n",
                 cases, mostPasses, unguarded, worst);
}
