// The phase module by itself, on made-up material: it is as late as it says, to the sample; it
// leaves alone, bit for bit, pieces that have no polarity fault (sound mixes, wide ones, reverbs,
// single events, time offsets); it turns what is upside down in the right channel (a bass pair, a
// whole channel, hits, a bass line inside a mix) and lets a turn go for what is sound; and it comes
// to rest on two steady pieces that sit on its border. The rows are numbered P1 to P27 as in the
// module's test table; P28 to P30 came with the review of the module. Where a row prints "not
// held", the figure is a known limit: seen, not pinned.
//
// Every run made by through() also checks the left channel: it is the input bit for bit (P7).
//
// Nothing here needs JUCE.

#include "Allocations.h"
#include "PhaseLab.h"
#include "Signals.h"
#include "TestFramework.h"

#include "dsp/PhaseAlign.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>
#include <vector>

using namespace proref::dsp;

namespace
{
    using phaselab::Stereo;

    constexpr double rate = 48000.0;
    constexpr std::array<double, 6> allRates { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };

    int at (double seconds, double sampleRate = rate)   { return static_cast<int> (seconds * sampleRate); }

    /** What a signal came out as, with the module's delay taken off again. */
    struct Run
    {
        Stereo out;
        bool corrected = false;     // activity().correcting was seen
        bool whole = false;         // activity().whole was seen
        double wholeLast = -1.0;    // ... and when it was last seen, in seconds of the input
    };

    /** The signal through a new module. The left channel must come out as it went in (P7). */
    Run through (const Stereo& in, float amount = 1.0f, bool keyOn = true, double sampleRate = rate, int block = 512)
    {
        PhaseAlign module;
        module.prepare (sampleRate, block);
        module.setOn (keyOn);
        module.setAmount (amount);

        Run run;
        run.out = phaselab::play (module, in, block, [&] (int position)
        {
            const auto now = module.activity();
            run.corrected = run.corrected || now.correcting;
            run.whole = run.whole || now.whole;

            if (now.whole)
                run.wholeLast = position / sampleRate;
        });

        CHECK_MSG (phaselab::sameBits (run.out.left, in.left, 0, in.size()),
                   "the left channel is not its input: " << phaselab::differing (run.out.left, in.left, 0, in.size()) << " samples differ");
        return run;
    }

    /** Nothing was done: both channels are the input bit for bit, and no correction was reported. */
    void checkUntouched (const char* name, const Stereo& in, const Run& run, int from = 0)
    {
        CHECK_MSG (phaselab::sameBits (run.out, in, from, in.size()),
                   name << ": " << phaselab::differing (run.out.right, in.right, from, in.size()) << " samples of the right channel changed, the last at "
                        << phaselab::lastDifference (run.out.right, in.right) / rate << " s");

        if (from == 0)
            CHECK_MSG (! run.corrected, name << ": a correction was reported");
    }

    Stereo firstSeconds (Stereo s, double seconds, double sampleRate = rate)
    {
        s.left.resize (static_cast<size_t> (at (seconds, sampleRate)));
        s.right.resize (static_cast<size_t> (at (seconds, sampleRate)));
        return s;
    }

    /** The parts of the small mix, 16 s at 48 kHz, made once. */
    const phaselab::Mix& mixParts()
    {
        static const auto parts = phaselab::mixParts (rate, 16.0);
        return parts;
    }

    Stereo theMix()     { return phaselab::mixDown (mixParts()); }
    Stereo faultB()     { return phaselab::mixDown (mixParts(), -1.0, 1.0); }      // its bass line upside down in the right channel
    Stereo faultW()     { return phaselab::rightInverted (theMix()); }             // its whole right channel upside down

    /** The made-up song 2, 24 s at 48 kHz, made once. */
    const phaselab::Song& songTwo()
    {
        static const auto made = phaselab::song (rate, 24.0, 2);
        return made;
    }

    /** A tone upside down in the right channel, alone. */
    Stereo invertedTone (double hz, double seconds, double amp = 0.3)
    {
        return phaselab::fromMono (phaselab::tone (rate, seconds, hz, amp), 1.0, -1.0);
    }

    /** When the correlation over 50 ms is first over `level`, in seconds; -1 for never. */
    double correlationFirstOver (const Stereo& s, double level)
    {
        for (int w = 0; w + 2400 <= s.size(); w += 480)
            if (phaselab::correlation (s, w, w + 2400) > level)
                return (w + 2400) / rate;

        return -1.0;
    }
}

//==============================================================================
// P1. The delay is the layout's, to the sample, at every rate, with the key off and on; and a
// channel that is turned is as late as one that is only delayed.
PROREF_TEST (phaseAlignLatencyIsExact)
{
    PhaseAlign module;      // one object, prepared again at every rate

    for (auto sampleRate : allRates)
        for (int key = 0; key < 2; ++key)
        {
            module.prepare (sampleRate, 512);
            module.setOn (key != 0);
            module.setAmount (1.0f);

            const auto late = module.latency();
            CHECK_MSG (late == PhaseLayout::latency (sampleRate), "latency() " << late << " at " << sampleRate);
            CHECK_MSG (late == 6144 * PhaseLayout::rateScale (sampleRate), "the latency is " << late << " samples at " << sampleRate);
            CHECK (PhaseLayout::frame (sampleRate) == 4096 * PhaseLayout::rateScale (sampleRate));
            CHECK (PhaseLayout::hop (sampleRate) == 512 * PhaseLayout::rateScale (sampleRate));

            std::vector<float> left (static_cast<size_t> (late + 4000), 0.0f), right (left.size(), 0.0f);
            left[100] = 1.0f;
            right[100] = 0.5f;

            const auto count = static_cast<int> (left.size());

            for (int p = 0; p < count; p += 500)
                module.process (left.data() + p, right.data() + p, std::min (500, count - p));

            const auto where = static_cast<size_t> (100 + late);
            int others = 0;

            for (size_t i = 0; i < left.size(); ++i)
                if (i != where && ! (phaselab::exactly (left[i], 0.0f) && phaselab::exactly (right[i], 0.0f)))
                    ++others;

            CHECK_MSG (phaselab::exactly (left[where], 1.0f) && phaselab::exactly (right[where], 0.5f),
                       "the click at " << sampleRate << " Hz, key " << key << ": " << left[where] << ", " << right[where]);
            CHECK_MSG (others == 0, others << " other samples are not 0 at " << sampleRate << " Hz, key " << key);
        }

    // Noise, the right channel upside down: once turned, the right output is the left input of the
    // same moment.
    const auto in = phaselab::fromMono (phaselab::noisePair (rate, 6.0, 7, false).left, 1.0, -1.0);
    const auto run = through (in);
    const auto apart = phaselab::under (run.out.right, in.left, at (3.0), in.size());
    std::printf ("    a turned channel against the left input of the same moment: %.1f dB\n", apart);
    CHECK (run.corrected);
    CHECK_LESS (apart, -128.0);
}

// P2. With the key off the output is the input: also where the input holds samples a cleaner
// would change.
PROREF_TEST (phaseAlignKeyOffIsTheInput)
{
    auto in = firstSeconds (theMix(), 10.0);

    const std::array<float, 5> odd { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1.0e12f, -0.0f,
                                     std::numeric_limits<float>::denorm_min() };

    for (size_t i = 0; i < odd.size(); ++i)
    {
        in.left[static_cast<size_t> (at (3.0)) + 97 * i] = odd[i];
        in.right[static_cast<size_t> (at (4.0)) + 89 * i] = odd[odd.size() - 1 - i];
    }

    const auto run = through (in, 1.0f, false);
    checkUntouched ("the mix, key off", in, run);
}

// P3. Nine pieces with no polarity fault come out bit for bit with the key on.
PROREF_TEST (phaseAlignLeavesSoundMaterialAlone)
{
    const auto& m = mixParts();
    const auto mix = theMix();

    checkUntouched ("the mix", mix, through (mix));

    {
        auto s = phaselab::fromMono (m.voiceDry, 0.5, 0.5);
        phaselab::add (s, m.room, 0.6);
        checkUntouched ("voice under reverb", s, through (s));
    }

    checkUntouched ("the reverb alone", m.room, through (m.room));
    checkUntouched ("drum loop", m.drums, through (m.drums));

    {
        const auto s = phaselab::piano (rate, 16.0);
        checkUntouched ("piano", s, through (s));
    }

    {
        auto s = mix;
        s.right = s.left;
        checkUntouched ("mono", s, through (s));
    }

    {
        auto s = mix;
        std::fill (s.right.begin(), s.right.end(), 0.0f);
        checkUntouched ("one channel only", s, through (s));
    }

    {
        auto s = phaselab::silence (at (10.0));
        std::fill (s.left.begin(), s.left.end(), 0.5f);
        std::fill (s.right.begin(), s.right.end(), 0.5f);
        checkUntouched ("DC", s, through (s));
    }

    for (int pink = 0; pink < 2; ++pink)
    {
        const auto s = phaselab::noisePair (rate, 30.0, 7, pink != 0);
        checkUntouched (pink != 0 ? "two unrelated pink noises" : "two unrelated white noises", s, through (s));
    }
}

// P4. One event is not taken for a fault: bursts with nothing in common, an opposite click, an
// opposite burst of 40 ms.
PROREF_TEST (phaseAlignOneEventProvesNothing)
{
    {
        const auto s = phaselab::bursts (rate, 40.0, 0.008);
        checkUntouched ("82 unrelated bursts of 8 ms", s, through (s));
    }

    {
        auto s = phaselab::silence (at (10.0));
        s.left[static_cast<size_t> (at (1.0))] = 1.0f;
        s.right[static_cast<size_t> (at (1.0))] = -1.0f;
        checkUntouched ("one opposite full-scale click", s, through (s));
    }

    {
        // A burst of 40 ms out of silence, the right channel its opposite: every frame that sees it
        // says fault, and it is still one event. (Seen: left alone up to 80 ms, not at 100 ms.)
        auto s = phaselab::silence (at (6.0));
        phaselab::Rng rng (5);

        for (int i = 0; i < at (0.04); ++i)
        {
            const auto x = static_cast<float> (0.3 * rng.gauss());
            s.left[static_cast<size_t> (at (1.0) + i)] = x;
            s.right[static_cast<size_t> (at (1.0) + i)] = -x;
        }

        checkUntouched ("one opposite burst of 40 ms", s, through (s));
    }
}

// P5. Wide material: two pads and hard-panned instruments are left alone; a song with its side
// 6 dB up is, from 2 s on.
PROREF_TEST (phaseAlignLeavesWideMaterialAlone)
{
    {
        const auto s = phaselab::pad (rate, 16.0, 20.0);
        checkUntouched ("pad, 20 cents apart", s, through (s));
    }

    checkUntouched ("pad, 6 cents apart", mixParts().padPart, through (mixParts().padPart));

    {
        const auto s = phaselab::hardPanned (rate, 16.0);
        checkUntouched ("hard-panned instruments", s, through (s));
    }

    {
        // A song with its side 6 dB up. Near its start a part of it is turned for a third of a
        // second (seen: 0.68 to 1.01 s); from 2 s on it is the input.
        const auto s = phaselab::widened (phaselab::mixOf (songTwo()), 2.0f);
        const auto run = through (s);
        const auto last = phaselab::lastDifference (run.out.right, s.right);
        const auto start = phaselab::under (run.out.right, s.right, 0, at (2.0));
        std::printf ("    a song with its side 6 dB up: %d samples changed, the last at %.3f s; its first 2 s %.1f dB from the input\n",
                     phaselab::differing (run.out.right, s.right, 0, s.size()), last < 0 ? -1.0 : last / rate, start);

        CHECK_MSG (phaselab::sameBits (run.out, s, at (2.0), s.size()), "a song with its side 6 dB up: changed after 2 s, the last sample at " << last / rate << " s");
        CHECK_LESS (start, -37.0);
    }

    for (float amount : { 1.0f, 0.7f })
    {
        // Not held: the small mix with its side 6 dB up is turned in places all along, and its
        // right channel's level moves. The figures are printed so that they are seen.
        const auto s = phaselab::widened (theMix(), 2.0f);
        const auto run = through (s, amount);
        const auto level = phaselab::levelInWindows (run.out.right, s.right, rate, 4.0, 15.5);
        std::printf ("    the small mix with its side 6 dB up at Amount %.0f %% (a known limit, not held): %.1f dB from the input, right level in 20 ms windows %+.2f to %+.2f dB\n",
                     100.0 * amount, phaselab::under (run.out.right, s.right, at (4.0), at (15.5)), level.first, level.second);
    }
}

// P6. Amount 0 is off.
PROREF_TEST (phaseAlignAmountZeroIsOff)
{
    const auto in = phaselab::bassPairInverted (rate, 8.0);
    checkUntouched ("inverted bass pair at Amount 0", in, through (in, 0.0f));
}

// P7. The left channel comes out as it went in while the right is being turned, also through
// samples that are not numbers. Every other run in this file checks the same, in through().
PROREF_TEST (phaseAlignLeavesTheLeftChannelExact)
{
    struct Case
    {
        const char* name;
        Stereo in;
    };

    std::vector<Case> cases;
    cases.push_back ({ "whole channel", firstSeconds (faultW(), 8.0) });
    cases.push_back ({ "bass line", firstSeconds (faultB(), 8.0) });
    cases.push_back ({ "bass pair", phaselab::bassPairInverted (rate, 8.0) });

    {
        std::vector<double> times;
        cases.push_back ({ "snare hits", phaselab::hitsAt (rate, at (8.0), phaselab::Hit::snare, 0.8, times, -1.0) });
    }

    {
        // Samples that are not numbers, while the right channel is being turned.
        auto s = phaselab::bassPairInverted (rate, 8.0);

        for (int i = at (4.0); i < at (4.1); ++i)
        {
            s.left[static_cast<size_t> (i)] = std::numeric_limits<float>::quiet_NaN();
            s.right[static_cast<size_t> (i)] = (i % 2 == 0) ? std::numeric_limits<float>::infinity() : -1.0e12f;
        }

        cases.push_back ({ "bass pair with bad samples", s });
    }

    for (const auto& c : cases)
        for (float amount : { 1.0f, 0.7f })
        {
            const auto run = through (c.in, amount);
            CHECK_MSG (run.corrected, c.name << " at Amount " << amount << ": nothing was corrected");
            CHECK_MSG (phaselab::differing (run.out.right, c.in.right, 0, c.in.size()) > 0, c.name << ": the right channel is untouched");
        }
}

// P8. A bass pair upside down in the right channel is turned, wholly, at Amount 100 % and 70 %.
PROREF_TEST (phaseAlignTurnsAnInvertedBassPair)
{
    const auto in = phaselab::bassPairInverted (rate, 8.0);

    for (float amount : { 1.0f, 0.7f })
    {
        const auto run = through (in, amount);
        const auto a = at (2.0), b = at (7.5);
        const auto correlation = phaselab::correlation (run.out, a, b);
        const auto level = phaselab::levelChange (run.out.right, in.right, a, b);
        const auto by = correlationFirstOver (run.out, 0.6);

        std::printf ("    Amount %.0f %%: correlation %+.4f (in: %+.3f), right level %+.5f dB, over +0.6 by %.2f s\n",
                     100.0 * amount, correlation, phaselab::correlation (in, a, b), level, by);

        CHECK (run.corrected);
        CHECK_GREATER (correlation, 0.9995);
        CHECK_NEAR (level, 0.0, 0.001);
        CHECK_GREATER (by, 0.0);
        CHECK_LESS (by, 0.5);
    }
}

// P9. A whole channel upside down is turned whole: also what lies over 20 kHz at 192 kHz.
PROREF_TEST (phaseAlignTurnsAWholeChannel)
{
    {
        const auto in = faultW();
        const auto run = through (in);
        const auto apart = phaselab::under (run.out.right, in.right, at (3.0), in.size(), -1.0);
        std::printf ("    48 kHz: the right output against minus the right input, from 3 s: %.1f dB\n", apart);
        CHECK (run.whole);
        CHECK_LESS (apart, -128.0);
    }

    {
        constexpr double high = 192000.0;
        const auto in = phaselab::rightInverted (phaselab::mixDown (phaselab::mixParts (high, 8.0)));
        const auto run = through (in, 1.0f, true, high);
        const auto apart = phaselab::under (run.out.right, in.right, at (3.0, high), in.size(), -1.0);
        std::printf ("    192 kHz: %.1f dB\n", apart);
        CHECK (run.whole);
        CHECK_LESS (apart, -128.0);
    }
}

// P10. The whole channel is not taken while an octave says the opposite: stick hits that are
// sound, over a bass pair that is upside down, stay as they are.
PROREF_TEST (phaseAlignTakesTheWholeOnlyWhenAllAgree)
{
    auto in = phaselab::bassPairInverted (rate, 8.0);
    std::vector<double> times;
    phaselab::add (in, phaselab::hitsAt (rate, in.size(), phaselab::Hit::stick, 0.8, times));

    const auto run = through (in);

    // What the right channel should be: the left one.
    const auto apart = phaselab::under (run.out.right, in.left, at (2.5), in.size() - at (0.1));
    double worst = 0.0;

    for (auto t : times)
    {
        if (t < 2.5)
            continue;

        const auto onset = at (t);
        const auto p = phaselab::peakIn (in.left, onset - 480, onset + 2880), q = phaselab::peakIn (run.out.right, onset - 480, onset + 2880);
        const auto d = 20.0 * std::log10 (q.level / p.level);

        if (std::abs (d) > std::abs (worst))
            worst = d;
    }

    std::printf ("    the right output against the left input, from 2.5 s: %.1f dB; largest sample at a hit %+.3f dB against the left's\n", apart, worst);

    CHECK (run.corrected);
    CHECK_MSG (run.wholeLast < 2.5, "the whole channel was still taken at " << run.wholeLast << " s");
    CHECK_LESS (apart, -39.0);
    CHECK_LESS (std::abs (worst), 0.4);
}

// P11. Hits that are themselves upside down (stick, snare-like, kick) are turned whole at Amount
// 100 % and 70 %, with nothing before the onset.
PROREF_TEST (phaseAlignTurnsInvertedHits)
{
    for (auto kind : { phaselab::Hit::stick, phaselab::Hit::snare, phaselab::Hit::kick })
        for (float amount : { 1.0f, 0.7f })
        {
            std::vector<double> times;
            const auto in = phaselab::hitsAt (rate, at (12.0), kind, 0.8, times, -1.0);
            const auto run = through (in, amount);
            const auto h = phaselab::hitsOf (in.right, run.out.right, times, rate, 4.0, 12.0);
            const auto correlation = phaselab::correlation (run.out, at (4.0), at (11.5)), was = phaselab::correlation (in, at (4.0), at (11.5));

            std::printf ("    %s at Amount %.0f %%: peak %+.4f dB, %+d samples, before the onset %.1f dB, correlation %+.4f -> %+.4f\n",
                         kind == phaselab::Hit::stick ? "stick" : (kind == phaselab::Hit::snare ? "snare" : "kick"), 100.0 * amount, h.peakDb, h.shift, h.before, was, correlation);

            // Turned whole: the correlation is what it was, the other way up (a snare-like hit has a
            // part that differs between the channels, and is not at 1).
            CHECK (run.corrected);
            CHECK_LESS (was, -0.85);
            CHECK_NEAR (correlation, -was, 0.0005);
            CHECK_NEAR (h.peakDb, 0.0, 0.001);
            CHECK (h.shift == 0);
            CHECK_LESS (h.before, -130.0);
        }
}

// P12. Fault B: a bass line upside down inside a mix is turned, and the rest keeps its level.
PROREF_TEST (phaseAlignTurnsAnInvertedBassLine)
{
    const auto in = faultB();
    const auto run = through (in);
    const auto a = at (3.0), b = in.size() - at (0.5);
    const auto before = phaselab::monoLossBands (in, rate, a, b), after = phaselab::monoLossBands (run.out, rate, a, b);
    const auto level = phaselab::levelChange (run.out.right, in.right, a, b);

    std::printf ("    mono loss under 120 Hz %.2f -> %.2f dB (better by %.2f); right level %+.3f dB\n", before[0], after[0], after[0] - before[0], level);

    CHECK (run.corrected);
    CHECK (! run.whole);
    CHECK_GREATER (after[0] - before[0], 4.9);
    CHECK_NEAR (level, 0.0, 0.3);
}

// P13. The same music at another level is treated the same, down to a millionth of a millionth.
PROREF_TEST (phaseAlignDoesTheSameAtAnyLevel)
{
    const auto in = firstSeconds (faultB(), 12.0);
    const auto full = through (in);
    CHECK (full.corrected);

    {
        const auto run = through (phaselab::scaled (in, 0.125));
        const auto expected = phaselab::scaled (full.out, 0.125);
        CHECK_MSG (phaselab::sameBits (run.out, expected, 0, in.size()),
                   "at one eighth: " << phaselab::differing (run.out.right, expected.right, 0, in.size()) << " samples differ");
    }

    // A millionth, and a millionth of a millionth: there a product of two averages in float has
    // run out, and in double it has not.
    for (double level : { 1.0e-6, 1.0e-12 })
    {
        const auto run = through (phaselab::scaled (in, level));
        const auto expected = phaselab::scaled (full.out, level);
        const auto apart = phaselab::differenceDb (run.out, expected, 0, in.size());
        std::printf ("    at %g of the level: %.1f dB from the first output at that level\n", level, apart);
        CHECK (run.corrected);
        CHECK_LESS (apart, -134.0);
    }
}

// P14. The output is the same in nine block sizes, and the audio thread's calls take no memory.
PROREF_TEST (phaseAlignIsTheSameInAnyBlockSize)
{
    const auto in = firstSeconds (faultB(), 8.0);
    const auto first = through (in);
    CHECK (first.corrected);
    CHECK (phaselab::differing (first.out.right, in.right, 0, in.size()) > 0);

    for (int block : { 1, 7, 32, 64, 441, 511, 4096, 16384 })
    {
        const auto run = through (in, 1.0f, true, rate, block);
        CHECK_MSG (phaselab::sameBits (run.out, first.out, 0, in.size()),
                   "blocks of " << block << ": " << phaselab::differing (run.out.right, first.out.right, 0, in.size()) << " samples differ from blocks of 512");
    }

    // And none of it asks for memory or gives any back: the key, the knob, the audio, reset().
    {
        PhaseAlign module;
        module.prepare (rate, 512);
        auto work = in;
        int asked = 0, freed = 0;
        bool corrected = false;

        {
            const test::AllocationCount memory;

            for (int position = 0; position + 441 <= work.size(); position += 441)
            {
                module.setOn (position < at (5.0) || position > at (5.5));
                module.setAmount (position < at (6.0) ? 1.0f : 0.7f);

                if (position / 441 == 700)
                    module.reset();

                module.process (work.left.data() + position, work.right.data() + position, 441);
                corrected = corrected || module.activity().correcting;
            }

            asked = memory.count();
            freed = memory.frees();
        }

        CHECK (corrected);
        CHECK_MSG (asked == 0 && freed == 0, asked << " allocations, " << freed << " frees on the audio thread's calls");
    }
}

// P15. Neither the key nor the knob clicks, and neither takes the level down on the way, in the
// three ways they are moved here.
PROREF_TEST (phaseAlignDoesNotClick)
{
    for (double hz : { 100.0, 1000.0, 7919.0 })
    {
        const auto in = invertedTone (hz, 12.0);
        const auto atRest = phaselab::largestStep (in, 0, in.size());

        for (int what = 0; what < 3; ++what)
        {
            PhaseAlign module;
            module.prepare (rate, 64);
            module.setOn (true);
            module.setAmount (1.0f);

            phaselab::Rng rng (3);
            bool corrected = false;

            const auto out = phaselab::play (module, in, 64, [&] (int position)
            {
                corrected = corrected || module.activity().correcting;
                const auto t = position / rate;

                if (t < 2.0)
                    return;

                if (what == 0)
                    module.setOn (std::fmod (t, 1.0) < 0.5);                            // the key, twice a second

                if (what == 1)
                    module.setAmount (std::fmod (t, 0.6) < 0.3 ? 1.0f : 0.0f);          // the knob from end to end

                if (what == 2)
                    module.setAmount (static_cast<float> (rng.unit()));                 // the knob anywhere, every block
            });

            const auto moved = phaselab::largestStep (out, 0, out.size());
            const auto level = phaselab::levelInWindows (out.right, in.right, rate, 0.5, 11.5);
            std::printf ("    %6.0f Hz, %s: furthest step %.4f times the input's; right level in 20 ms windows %+.3f to %+.3f dB\n", hz,
                         what == 0 ? "key twice a second" : (what == 1 ? "Amount 0 <-> 100 % every 0.3 s" : "Amount anywhere every block"), moved / atRest, level.first, level.second);

            CHECK (corrected);
            CHECK (phaselab::sameBits (out.left, in.left, 0, in.size()));
            CHECK_LESS (moved / atRest, 1.06);

            // Overlapping frames cross-fade a change of turn, so a turn that jumped would not step
            // either (seen: 1.0000 with the slew taken out). It would take the level down by 9 dB
            // on its way, and that is what is held here.
            CHECK_GREATER (level.first, -0.2);
            CHECK_LESS (level.second, 0.03);
        }
    }
}

// P16. Key off ends it: the output is the input again within 0.6 s, and what was learned is
// dropped, so that the module starts again as a new one does.
PROREF_TEST (phaseAlignKeyOffEnds)
{
    const auto in = phaselab::bassPairInverted (rate, 10.0);
    const auto keyOff = at (4.0), keyOn = at (6.0);

    PhaseAlign module;
    module.prepare (rate, 64);
    module.setOn (true);
    module.setAmount (1.0f);

    const auto out = phaselab::play (module, in, 64, [&] (int position)
    {
        module.setOn (position < keyOff || position >= keyOn);
    });

    CHECK (phaselab::sameBits (out.left, in.left, 0, in.size()));
    CHECK_GREATER (phaselab::correlation (out, at (2.5), at (3.8)), 0.999);

    // The last sample that is not the input comes out this long after the key (the delay counted).
    int last = keyOff - 1;

    for (int i = keyOff; i < keyOn; ++i)
        if (std::memcmp (&out.right[static_cast<size_t> (i)], &in.right[static_cast<size_t> (i)], sizeof (float)) != 0)
            last = i;

    const auto after = (last + module.latency()) / rate - 4.0;
    std::printf ("    the last sample that is not the input comes out %.3f s after the key\n", after);
    CHECK_GREATER (after, 0.2);
    CHECK_LESS (after, 0.5);

    // A module whose key was off all along and goes on at 6 s: the first must do the same from there.
    PhaseAlign fresh;
    fresh.prepare (rate, 64);
    fresh.setOn (false);
    fresh.setAmount (1.0f);

    const auto other = phaselab::play (fresh, in, 64, [&] (int position)
    {
        fresh.setOn (position >= keyOn);
    });

    CHECK_GREATER (phaselab::correlation (other, at (8.0), at (9.5)), 0.999);
    CHECK_MSG (phaselab::sameBits (out, other, keyOn, in.size()),
               "after the key was off for 2 s: " << phaselab::differing (out.right, other.right, keyOn, in.size()) << " samples differ from a module that starts new");
}

// P17. A turned tone is clean: nothing beside it that was not in the input, and a steady level.
PROREF_TEST (phaseAlignTurnsAToneCleanly)
{
    // 1000.3 Hz upside down in the right channel, beside a sound tone 20 dB under it: with that one
    // there the whole channel is not taken, only the first tone's bins.
    constexpr double hz = 1000.3, second = hz * 4.7619;
    auto in = invertedTone (hz, 12.0);
    phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, 12.0, second, 0.03)));

    const auto run = through (in);
    const auto other = phaselab::loudestOther (run.out.right, rate, hz, at (5.0), 6.0, second);
    const auto own = phaselab::loudestOther (in.right, rate, hz, at (5.0), 6.0, second);
    const auto levels = phaselab::toneLevels (run.out.right, rate, hz, 1024, 64, at (5.0), at (11.0));
    const auto ripple = *std::max_element (levels.begin(), levels.end()) - *std::min_element (levels.begin(), levels.end());
    const auto correlation = phaselab::correlation (run.out, at (5.0), at (11.0));

    std::printf ("    loudest other component %.1f dB (the input's own: %.1f); ripple of the level %.5f dB; correlation %+.4f\n", other, own, ripple, correlation);

    CHECK (run.corrected);
    CHECK (! run.whole);
    CHECK_GREATER (correlation, 0.999);
    CHECK_LESS (other, -76.0);
    CHECK_LESS (ripple, 0.0005);
}

// P18. Two partials 1 Hz apart, one in each channel, are left alone: the phase between them goes
// round.
PROREF_TEST (phaseAlignLeavesBeatsAlone)
{
    for (double hz : { 220.0, 2000.0 })
    {
        Stereo s;
        s.left = phaselab::tone (rate, 30.0, hz, 0.2);
        s.right = phaselab::tone (rate, 30.0, hz + 1.0, 0.2, 2.0);
        checkUntouched (hz < 1000.0 ? "220 and 221 Hz" : "2000 and 2001 Hz", s, through (s));
    }
}

// P19. Samples that are not numbers, or far too large, do not stay in the module: 0.1 s of each,
// in a bass pair that is being turned.
PROREF_TEST (phaseAlignSurvivesBadSamples)
{
    const auto clean = phaselab::bassPairInverted (rate, 10.0);
    const auto inputPeak = phaselab::peakOf (clean);

    for (int what = 0; what < 3; ++what)
    {
        auto in = clean;
        const auto bad = what == 0 ? std::numeric_limits<float>::quiet_NaN() : (what == 1 ? std::numeric_limits<float>::infinity() : 1.0e9f);

        for (int i = at (2.0); i < at (2.1); ++i)
        {
            in.left[static_cast<size_t> (i)] = bad;
            in.right[static_cast<size_t> (i)] = (i % 2 == 0) ? bad : -bad;
        }

        const auto run = through (in);
        const auto from = at (2.1), to = in.size();
        const auto peakAfter = phaselab::peakOf (Stereo { std::vector<float> (run.out.left.begin() + from, run.out.left.end()),
                                                          std::vector<float> (run.out.right.begin() + from, run.out.right.end()) });
        const auto correlation = phaselab::correlation (run.out, at (7.0), at (9.5));

        std::printf ("    0.1 s of %s: afterwards largest sample %.4f (the input's %.4f), correlation five seconds later %+.4f\n",
                     what == 0 ? "NaN" : (what == 1 ? "infinity" : "+-1e9"), peakAfter, inputPeak, correlation);

        CHECK (run.corrected);
        CHECK_MSG (phaselab::allFinite (run.out, from, to), "a sample that is not a number came out after the burst");
        CHECK_LESS (peakAfter, inputPeak * 1.0001);
        CHECK_GREATER (correlation, 0.999);
    }
}

// P20. After reset(), and after prepare() at another rate, the module does what a new one does:
// seen on a bass pair, bit for bit.
PROREF_TEST (phaseAlignResetAndRate)
{
    // reset() in the middle of a turned signal: from there on the module does what a new one does.
    {
        const auto in = phaselab::bassPairInverted (rate, 10.0);
        const auto cut = at (5.0);

        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (1.0f);

        auto first = in;

        for (int p = 0; p < cut; p += 512)
            module.process (first.left.data() + p, first.right.data() + p, std::min (512, cut - p));

        CHECK (module.activity().correcting);
        module.reset();
        CHECK (! module.activity().correcting);

        for (int p = cut; p < in.size(); p += 512)
            module.process (first.left.data() + p, first.right.data() + p, std::min (512, in.size() - p));

        PhaseAlign fresh;
        fresh.prepare (rate, 512);
        fresh.setOn (true);
        fresh.setAmount (1.0f);

        auto second = in;

        for (int p = cut; p < in.size(); p += 512)
            fresh.process (second.left.data() + p, second.right.data() + p, std::min (512, in.size() - p));

        const auto late = module.latency();
        CHECK (phaselab::allFinite (first, 0, in.size()));
        CHECK_LESS (phaselab::peakOf (first), phaselab::peakOf (in) * 1.0001);
        CHECK_GREATER (phaselab::correlation (first, at (4.0) + late, cut), 0.999);
        CHECK_GREATER (phaselab::correlation (first, at (8.0), in.size()), 0.999);
        CHECK_MSG (phaselab::sameBits (first, second, cut, in.size()),
                   "after reset(): " << phaselab::differing (first.right, second.right, cut, in.size()) << " samples differ from a new module's");
    }

    // One object, prepared at each rate after work at the rate before: the click is exact, and a
    // fault is then turned as a new module turns it.
    PhaseAlign module;

    for (auto sampleRate : allRates)
    {
        module.prepare (sampleRate, 512);
        module.setOn (true);
        module.setAmount (1.0f);

        const auto late = module.latency();
        std::vector<float> left (static_cast<size_t> (late + 4000), 0.0f), right (left.size(), 0.0f);
        left[100] = 1.0f;
        right[100] = 0.5f;
        module.process (left.data(), right.data(), static_cast<int> (left.size()));

        const auto where = static_cast<size_t> (100 + late);
        int others = 0;

        for (size_t i = 0; i < left.size(); ++i)
            if (i != where && ! (phaselab::exactly (left[i], 0.0f) && phaselab::exactly (right[i], 0.0f)))
                ++others;

        CHECK_MSG (phaselab::exactly (left[where], 1.0f) && phaselab::exactly (right[where], 0.5f) && others == 0, "the click after prepare() at " << sampleRate << " Hz");

        // Work that leaves the module in the middle of a turn.
        module.prepare (sampleRate, 512);
        const auto in = phaselab::bassPairInverted (sampleRate, 2.0);
        auto dirty = in;
        module.process (dirty.left.data(), dirty.right.data(), in.size());

        PhaseAlign fresh;
        fresh.prepare (sampleRate, 512);
        fresh.setOn (true);
        fresh.setAmount (1.0f);
        auto clean = in;
        fresh.process (clean.left.data(), clean.right.data(), in.size());

        CHECK (module.activity().correcting);
        CHECK (phaselab::allFinite (dirty, 0, in.size()));
        CHECK_MSG (phaselab::sameBits (dirty, clean, 0, in.size()), "prepared again at " << sampleRate << " Hz: not what a new module gives");
    }
}

// P21. When the input stops dead, so does the output a frame later: nothing is added from what is
// no longer there. Seen on a whole channel being turned.
PROREF_TEST (phaseAlignStopsDead)
{
    auto in = firstSeconds (faultW(), 6.0);
    const auto end = in.size(), more = at (2.0);
    in.left.resize (static_cast<size_t> (end + more), 0.0f);
    in.right.resize (static_cast<size_t> (end + more), 0.0f);

    PhaseAlign module;
    module.prepare (rate, 512);
    module.setOn (true);
    module.setAmount (1.0f);

    auto out = in;
    bool whole = false;

    for (int p = 0; p < out.size(); p += 512)
    {
        module.process (out.left.data() + p, out.right.data() + p, std::min (512, out.size() - p));
        whole = whole || module.activity().whole;
    }

    int last = -1;

    for (int i = 0; i < out.size(); ++i)
        if (! (phaselab::exactly (out.left[static_cast<size_t> (i)], 0.0f) && phaselab::exactly (out.right[static_cast<size_t> (i)], 0.0f)))
            last = i;

    // The input's last sample comes out `latency` later; what follows it is the turned frames' tail.
    const auto tail = last - (end - 1) - module.latency();
    std::printf ("    the last sample that is not 0 comes %d samples (%.1f ms) after the input's last\n", tail, 1000.0 * tail / rate);

    CHECK (whole);
    CHECK (phaselab::allFinite (out, 0, out.size()));
    CHECK_MSG (tail <= PhaseLayout::frame (rate), "the output goes on for " << tail << " samples");
}

// P22. The module lets go of music that is sound, after a whole-channel fault and after a part's.
PROREF_TEST (phaseAlignWholeLetsGoOfSoundMusic)
{
    const auto joined = [] (const Stereo& first, const Stereo& second, double gapSeconds)
    {
        auto in = first;
        in.append (phaselab::silence (at (gapSeconds)));
        in.append (second);
        return in;
    };

    // Six seconds of the mix with its right channel upside down, then the same six seconds sound.
    const auto sound = firstSeconds (theMix(), 6.0);

    for (double gap : { 0.0, 2.0 })
    {
        const auto in = joined (phaselab::rightInverted (sound), sound, gap);
        const auto start = at (6.0 + gap);
        const auto run = through (in);
        const auto faulty = phaselab::under (run.out.right, in.right, at (3.0), at (5.9), -1.0);
        const auto firstSecond = phaselab::under (run.out.right, in.right, start, start + at (1.0));

        std::printf ("    whole fault, %.0f s of silence, the mix sound: the fault turned to %.1f dB; the sound mix's first second %.1f dB from the input, 1 to 4 s (not held) %.1f dB\n",
                     gap, faulty, firstSecond, phaselab::under (run.out.right, in.right, start + at (1.0), start + at (4.0)));

        CHECK (run.whole);
        CHECK_LESS (faulty, -128.0);

        if (gap > 0.0)
        {
            CHECK_MSG (phaselab::sameBits (run.out, in, start, start + at (1.0)), "after the gap the sound mix's first second is not the input");
        }
        else
        {
            // With no gap some frames hold both the fault and the sound music, and a frame is turned
            // or left as one: what is changed in the first second lies in its first 0.1 s.
            CHECK_LESS (firstSecond, -32.5);
            CHECK_MSG (phaselab::sameBits (run.out, in, start + at (0.1), start + at (1.0)), "0.1 s after the fault ended the output is not the input");
        }

        // Not held: Amount 70 % lets more through. Printed so that it is seen.
        const auto softer = through (in, 0.7f);
        std::printf ("        at Amount 70 %% (a known limit, not held): first second %.1f dB, 1 to 4 s %.1f dB\n",
                     phaselab::under (softer.out.right, in.right, start, start + at (1.0)), phaselab::under (softer.out.right, in.right, start + at (1.0), start + at (4.0)));
    }

    // A song with its bass upside down, then the same song sound.
    const auto song = phaselab::song (rate, 12.0, 1);
    phaselab::Faults faults;
    faults.bass = -1.0;
    const auto bassTurned = phaselab::mixOf (song, faults), songSound = phaselab::mixOf (song);

    for (double gap : { 0.0, 2.0 })
    {
        const auto in = joined (bassTurned, songSound, gap);
        const auto start = at (12.0 + gap);
        const auto run = through (in);
        const auto before = phaselab::monoLossBands (in, rate, at (4.0), at (11.5)), after = phaselab::monoLossBands (run.out, rate, at (4.0), at (11.5));
        const auto firstSecond = phaselab::differenceDb (run.out, in, start, start + at (1.0));

        std::printf ("    a part's fault, %.0f s of silence, the song sound: mono loss 120 to 800 Hz %.2f -> %.2f dB; the sound song's first second %.1f dB from the input\n",
                     gap, before[1], after[1], firstSecond);

        CHECK (run.corrected);
        CHECK_GREATER (after[1] - before[1], 0.8);
        CHECK_LESS (firstSecond, gap > 0.0 ? -66.0 : -56.0);
    }
}

// P23. A sound hit beside a turned part: in a song whose bass is upside down, the kick and the
// snare, which share bins with it, come through with little ahead of their onsets. Measured on the
// parts as passed: each alone, given the turns the whole song was given.
PROREF_TEST (phaseAlignKeepsASoundHitBesideATurnedPart)
{
    const auto s = phaselab::song (rate, 24.0, 1);
    phaselab::Faults faults;
    faults.bass = -1.0;
    const auto in = phaselab::mixOf (s, faults);

    std::vector<float> kick (s.kick.size());

    for (size_t i = 0; i < kick.size(); ++i)
        kick[i] = 0.8f * s.kick[i];

    const auto passedAs = [&] (const std::vector<float>& partRight)
    {
        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (1.0f);
        return phaselab::playWithPart (module, in, partRight, rate);
    };

    const auto whole = passedAs (in.right), asKick = passedAs (kick), asSnare = passedAs (s.snare.right);

    // The test's own frames do what the module's do: the whole mix, given its own turns, is the
    // module's output.
    const auto replay = phaselab::under (whole.part, whole.out.right, 0, in.size());
    CHECK (phaselab::sameBits (whole.out.left, in.left, 0, in.size()));
    CHECK_LESS (replay, -120.0);

    const auto a = at (4.0), b = at (23.0);
    const auto before = phaselab::monoLossBands (in, rate, a, b), after = phaselab::monoLossBands (whole.out, rate, a, b);
    const auto kickHits = phaselab::hitsOf (kick, asKick.part, s.kickTimes, rate, 4.0, 22.5);
    const auto snareHits = phaselab::hitsOf (s.snare.right, asSnare.part, s.snareTimes, rate, 4.0, 22.5);
    const auto kickApart = phaselab::under (asKick.part, kick, a, b), snareApart = phaselab::under (asSnare.part, s.snare.right, a, b);

    std::printf ("    the mix replayed against the module's output %.1f dB; mono loss 120 to 800 Hz %.2f -> %.2f dB\n", replay, before[1], after[1]);
    std::printf ("    kick as passed: %.1f dB from itself, %.1f dB in the 20 ms before an onset against the hit\n", kickApart, kickHits.before);
    std::printf ("    snare as passed: %.1f dB from itself, %.1f dB in the 20 ms before an onset\n", snareApart, snareHits.before);

    CHECK_GREATER (after[1] - before[1], 0.9);          // the bass's partials are turned
    CHECK_LESS (kickHits.before, -15.5);
    CHECK_LESS (snareHits.before, -25.9);
    CHECK_LESS (kickApart, -28.2);
    CHECK_LESS (snareApart, -34.0);
}

// P24. A time offset between the channels is not taken for a polarity fault: three cases.
PROREF_TEST (phaseAlignLeavesATimeOffsetAlone)
{
    {
        // The drums of a song through a spaced pair: the right channel 0.3 ms late; the rest as it is.
        const auto& s = songTwo();
        const auto delay = static_cast<size_t> (0.3 * 0.001 * rate);
        std::vector<float> drums (s.kick.size()), late (s.kick.size(), 0.0f);

        for (size_t i = 0; i < drums.size(); ++i)
            drums[i] = 0.8f * s.kick[i] + 0.5f * (s.snare.left[i] + s.snare.right[i]) + s.hats.left[i];

        for (size_t i = delay; i < drums.size(); ++i)
            late[i] = drums[i - delay];

        Stereo in;
        in.left = drums;
        in.right = late;
        phaselab::add (in, phaselab::fromMono (s.bass));
        phaselab::add (in, phaselab::fromMono (s.voice, 0.7, 0.7));
        phaselab::add (in, s.keys);
        phaselab::add (in, s.room, 0.5);
        phaselab::add (in, s.shaker);
        phaselab::add (in, s.guitar);

        checkUntouched ("drums as a spaced pair 0.3 ms apart", in, through (in));
    }

    const auto mix = theMix();

    {
        const auto in = phaselab::rightLate (mix, 24);
        checkUntouched ("the mix with its right channel 0.5 ms late", in, through (in));
    }

    {
        const auto in = phaselab::rightQuarterTurn (mix);
        checkUntouched ("the mix with its right channel a quarter turn on", in, through (in));
    }
}

// P25. A steady tone that is upside down, in a bed of unrelated noise as loud as itself, is held
// turned: its level does not waver. Measured on the tone as passed.
PROREF_TEST (phaseAlignHoldsASteadyToneInABed)
{
    constexpr double seconds = 16.0, hz = 61.7;
    const auto tone = phaselab::fromMono (phaselab::tone (rate, seconds, hz, 0.25), 1.0, -1.0);

    auto bed = phaselab::noisePair (rate, seconds, 41, true, 1.0);
    signals::scale (bed, 0.25 / std::sqrt (2.0) / std::sqrt (phaselab::power (bed.left, 0, bed.size())));

    auto in = tone;
    phaselab::add (in, bed);

    PhaseAlign module;
    module.prepare (rate, 512);
    module.setOn (true);
    module.setAmount (1.0f);

    const auto passed = phaselab::playWithPart (module, in, tone.right, rate);
    const auto level = phaselab::levelInWindows (passed.part, tone.right, rate, 4.0, 15.0);
    const auto against = phaselab::under (passed.part, tone.left, at (4.0), at (15.0));

    std::printf ("    the tone as passed: its level in 20 ms windows %+.3f to %+.3f dB; %.1f dB from a clean repair\n", level.first, level.second, against);

    CHECK (phaselab::sameBits (passed.out.left, in.left, 0, in.size()));
    CHECK (module.activity().correcting);
    CHECK (! module.activity().whole);
    CHECK_LESS (against, -48.0);
    CHECK_GREATER (level.first, -0.2);
    CHECK_LESS (level.second, 0.13);
}

//==============================================================================
// P26. Channels exactly 120 degrees apart sit on the border of what counts as a fault at Amount
// 100 %: the whole channel's share hovers about it. The module rests: the whole is taken on a
// rise, not on a hover. At 125 degrees it is a fault, and from 6 s it is turned whole.
PROREF_TEST (phaseAlignRestsOnChannels120DegreesApart)
{
    const auto sound = phaselab::mixOf (phaselab::song (rate, 20.0, 3));

    {
        const auto in = phaselab::rightTurned (sound, 120.0);
        const auto run = through (in);
        const auto last = phaselab::lastDifference (run.out.right, in.right);
        std::printf ("    120 degrees: the last sample that is not the input: %.3f s (-1: none); whole taken: %s\n", last < 0 ? -1.0 : last / rate, run.whole ? "yes" : "no");
        checkUntouched ("120 degrees apart, from 6 s", in, run, at (6.0));
    }

    {
        const auto in = phaselab::rightTurned (sound, 125.0);
        const auto run = through (in);
        const auto apart = phaselab::under (run.out.right, in.right, at (6.0), in.size(), -1.0);
        std::printf ("    125 degrees: the right output against minus the right input, from 6 s: %.1f dB\n", apart);
        CHECK (run.whole);
        CHECK_LESS (apart, -128.0);
    }
}

// P27. A mix with its side 12 dB over its mid has peaks at fault all over, and none of them
// steady. The module rests: the peaks stand down while their decisions are unsettled.
PROREF_TEST (phaseAlignRestsOnAMixWithItsSide12dBUp)
{
    const auto in = phaselab::widened (phaselab::mixOf (songTwo()), 4.0f);

    {
        const auto run = through (in);
        const auto last = phaselab::lastDifference (run.out.right, in.right);
        std::printf ("    Amount 100 %%: the last sample that is not the input: %.3f s\n", last < 0 ? -1.0 : last / rate);
        CHECK_MSG (run.corrected, "the peaks were never turned: the test does not reach the rule");
        checkUntouched ("side 12 dB up, from 6 s", in, run, at (6.0));
    }

    {
        // Not held: at Amount 70 % the count of unsettled decisions stays under what makes the
        // peaks stand down. The figure is printed so that it is seen.
        const auto run = through (in, 0.7f);
        const auto level = phaselab::levelInWindows (run.out.right, in.right, rate, 6.0, 23.0);
        std::printf ("    Amount 70 %% (a known limit, not held): right level in 20 ms windows %+.2f to %+.2f dB against the input's, from 6 s\n", level.first, level.second);
    }
}

//==============================================================================
// P28. A whole channel that is taken stays turned through a song that is all at fault: no frame of
// it makes the whole let go. On a sparse piece some frames do (a tail in one channel against an
// echo in the other leans either way by chance): a known limit, held no worse than it was measured.
PROREF_TEST (phaseAlignHoldsAWholeChannelTurned)
{
    for (float amount : { 1.0f, 0.7f })
    {
        const auto in = phaselab::rightInverted (phaselab::mixOf (songTwo()));
        const auto run = through (in, amount);
        const auto apart = phaselab::under (run.out.right, in.right, at (3.0), in.size(), -1.0);
        std::printf ("    a song, Amount %.0f %%: the right output against minus the right input, from 3 s: %.1f dB\n", 100.0 * static_cast<double> (amount), apart);
        CHECK (run.whole);
        CHECK_LESS (apart, -128.0);
    }

    const auto in = phaselab::rightInverted (phaselab::sparsePiece (rate, 24.0));

    for (float amount : { 1.0f, 0.7f })
    {
        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (amount);

        bool letGo = false;
        const auto out = phaselab::play (module, in, 512, [&] (int position)
        {
            if (position >= at (1.0) && position < in.size() && ! module.activity().whole)
                letGo = true;
        });

        const auto apart = phaselab::under (out.right, in.right, at (3.0), in.size(), -1.0);
        const auto level = phaselab::levelInWindows (out.right, in.right, rate, 3.0, 23.5);
        std::printf ("    a sparse piece, Amount %.0f %% (a known limit): %.1f dB; right level in 20 ms windows %+.2f to %+.2f dB against the input's\n",
                     100.0 * static_cast<double> (amount), apart, level.first, level.second);

        CHECK (phaselab::sameBits (out.left, in.left, 0, in.size()));
        CHECK_MSG (! letGo, "the whole was let go after it was taken");
        CHECK_LESS (apart, amount > 0.9f ? -34.4 : -40.8);
    }
}

// P29. A fault that begins in running music is found: a song plays sound for 8 s, then its right
// channel is upside down, or 130 degrees round. What came before is not touched.
PROREF_TEST (phaseAlignFindsAFaultThatBeginsInRunningMusic)
{
    const auto sound = phaselab::mixOf (songTwo());
    const auto begins = at (8.0);

    struct Case { double degrees; float amount; double within; };

    for (const auto& c : { Case { 180.0, 1.0f, 5.0 }, Case { 180.0, 0.7f, 6.6 }, Case { 130.0, 1.0f, 9.3 } })
    {
        const auto faulty = phaselab::rightTurned (sound, c.degrees);
        auto in = sound;
        std::copy (faulty.right.begin() + begins, faulty.right.end(), in.right.begin() + begins);

        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (c.amount);

        double taken = -1.0;
        const auto out = phaselab::play (module, in, 512, [&] (int position)
        {
            if (taken < 0.0 && module.activity().whole)
                taken = position / rate - 8.0;
        });

        const auto apart = phaselab::under (out.right, in.right, at (18.0), in.size(), -1.0);
        std::printf ("    right channel %.0f degrees round from 8 s, Amount %.0f %%: the whole is taken %.3f s later; from 18 s %.1f dB from minus the input\n",
                     c.degrees, 100.0 * static_cast<double> (c.amount), taken, apart);

        CHECK (phaselab::sameBits (out.left, in.left, 0, in.size()));
        CHECK_MSG (phaselab::sameBits (out, in, 0, begins), "the sound music before the fault was changed");
        CHECK_MSG (taken > 0.0 && taken < c.within, "the whole was taken " << taken << " s after the fault began (-1: never)");
        CHECK_LESS (apart, -128.0);
    }
}

// P30. A module that was never prepared does nothing and says it is not late.
PROREF_TEST (phaseAlignDoesNothingUnprepared)
{
    const auto in = firstSeconds (faultW(), 0.25);
    auto work = in;

    PhaseAlign module;
    module.setOn (true);
    module.setAmount (1.0f);
    module.reset();
    module.process (work.left.data(), work.right.data(), work.size());

    CHECK (phaselab::sameBits (work, in, 0, in.size()));
    CHECK (module.latency() == 0);
    CHECK (! module.activity().correcting && ! module.activity().whole);
}
