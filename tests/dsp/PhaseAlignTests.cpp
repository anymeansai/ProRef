// The phase module by itself, on made-up material: it is as late as it says, to the sample; it
// leaves alone, bit for bit, pieces that have no polarity fault (sound mixes, wide ones, reverbs,
// single events, time offsets); it turns what is upside down in the right channel (a bass pair, a
// whole channel, hits, a bass line inside a mix) and lets a turn go for what is sound; and it comes
// to rest on two steady pieces that sit on its border. The rows are numbered P1 to P27 as in the
// module's test table; P28 to P30 came with the review of the module; P31 to P41 hold the
// module's behaviour on families of cases, each by a few of its members; P42 to P48 hold what its
// decisions do over time.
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
        std::vector<double> changes;        // when some bin's turn crossed a quarter turn, in blocks: a decision, or a gate

        /** Decisions and gates a second, from `from` to `to`. */
        double changesPerSecond (double from, double to) const
        {
            const auto count = std::count_if (changes.begin(), changes.end(), [from, to] (double t) { return t >= from && t < to; });
            return static_cast<double> (count) / (to - from);
        }
    };

    /** The signal through a new module. The left channel must come out as it went in (P7). */
    Run through (const Stereo& in, float amount = 1.0f, bool keyOn = true, double sampleRate = rate, int block = 512)
    {
        PhaseAlign module;
        module.prepare (sampleRate, block);
        module.setOn (keyOn);
        module.setAmount (amount);

        Run run;
        std::vector<bool> over (module.turns().size(), false);

        run.out = phaselab::play (module, in, block, [&] (int position)
        {
            const auto& turns = module.turns();
            bool crossed = false;

            for (size_t k = 0; k < turns.size(); ++k)
            {
                const auto isOver = std::abs (turns[k]) > 0.5 * phaselab::pi;
                crossed = crossed || isOver != over[k];
                over[k] = isOver;
            }

            if (crossed)
                run.changes.push_back (position / sampleRate);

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

    double songSeconds (const Stereo& s)    { return s.size() / rate; }

    /** Wide parts that have nothing in common, and nothing in their middle. */
    Stereo wideBed (double seconds)
    {
        auto bed = phaselab::reverbOf (phaselab::voice (rate, seconds, 17), rate, 2.0, 77);
        signals::scale (bed, 0.9);
        phaselab::add (bed, phaselab::pad (rate, seconds, 14.0, 23), 1.2);
        phaselab::add (bed, phaselab::hardPanned (rate, seconds), 0.5);
        return bed;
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

// P5. Wide material is left alone: two pads, hard-panned instruments, a song and the small mix
// with their side 6 dB up.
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

    for (float amount : { 1.0f, 0.7f })
    {
        const auto song = phaselab::widened (phaselab::mixOf (songTwo()), 2.0f), mix = phaselab::widened (theMix(), 2.0f);
        checkUntouched ("a song with its side 6 dB up", song, through (song, amount));
        checkUntouched ("the small mix with its side 6 dB up", mix, through (mix, amount));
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

// P10. The whole channel is not taken while a range says the opposite: stick hits that are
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

        std::printf ("    whole fault, %.0f s of silence, the mix sound: the fault turned to %.1f dB; the sound mix's first second %.1f dB from the input\n",
                     gap, faulty, firstSecond);

        CHECK (run.whole);
        CHECK_LESS (faulty, -128.0);

        if (gap > 0.0)
        {
            CHECK_MSG (phaselab::sameBits (run.out, in, start, start + at (1.0)), "after the gap the sound mix's first second is not the input");
        }
        else
        {
            // With no gap the module has to hear that the fault is over, and then the turn goes back
            // at its own pace, half a turn in 0.38 s. Measured: the last sample changed at 0.46 s.
            const auto last = phaselab::lastDifference (run.out.right, in.right);
            std::printf ("        the last sample changed comes %.2f s after the fault ended\n", (last - start) / rate);
            CHECK_MSG (phaselab::sameBits (run.out, in, start + at (0.6), in.size()), "0.6 s after the fault ended the output is not the input");
        }

        const auto softer = through (in, 0.7f);
        CHECK_MSG (phaselab::sameBits (softer.out, in, start + at (0.6), in.size()), "Amount 70 %: 0.6 s after the fault ended the output is not the input");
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
        CHECK_MSG (phaselab::sameBits (run.out, in, start + at (gap > 0.0 ? 0.0 : 0.1), in.size()), "the sound song is not the input");
    }
}

// P23. A sound hit beside a turned part: in a song whose bass is upside down, the kick and the
// snare, which share its ranges, come through with little ahead of their onsets. The kick's onset
// is left alone and its tail is turned with the range. Measured on the parts as passed: each alone,
// given the turns the whole song was given.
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

    CHECK_GREATER (after[1] - before[1], 0.9);          // the bass's ranges are turned
    CHECK_LESS (kickHits.before, -22.0);
    CHECK_LESS (snareHits.before, -27.0);
    CHECK_LESS (kickApart, -10.0);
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
    CHECK_LESS (against, -40.0);
    CHECK_GREATER (level.first, -0.2);
    CHECK_LESS (level.second, 0.13);
}

//==============================================================================
// P26. Channels exactly 120 degrees apart sit on the border of what counts as a fault at Amount
// 100 %: the whole channel's share hovers about it. The module rests: what is taken lies clear of
// the border. At 125 degrees it is a fault, and from 6 s it is turned whole.
PROREF_TEST (phaseAlignRestsOnChannels120DegreesApart)
{
    const auto sound = phaselab::mixOf (phaselab::song (rate, 20.0, 3));

    {
        const auto in = phaselab::rightTurned (sound, 120.0);
        const auto run = through (in);
        checkUntouched ("120 degrees apart", in, run);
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

// P27. A mix with its side 12 dB over its mid loses much in mono, and nothing in it is upside down.
PROREF_TEST (phaseAlignRestsOnAMixWithItsSide12dBUp)
{
    const auto in = phaselab::widened (phaselab::mixOf (songTwo()), 4.0f);

    for (float amount : { 1.0f, 0.7f })
        checkUntouched ("side 12 dB up", in, through (in, amount));
}

//==============================================================================
// P28. A whole channel that is taken stays turned through a song that is all at fault: nothing in
// it makes the whole let go. Of a sparse piece the last second is let go: a tail 20 dB under the
// music, in which the channels share nothing, says no more of a fault than new music as quiet
// would. A known limit, held no worse than it was measured.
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
            if (position >= at (1.0) && position < at (22.0) && ! module.activity().whole)
                letGo = true;
        });

        const auto apart = phaselab::under (out.right, in.right, at (3.0), in.size(), -1.0);
        const auto level = phaselab::levelInWindows (out.right, in.right, rate, 3.0, 23.5);
        std::printf ("    a sparse piece, Amount %.0f %% (a known limit): %.1f dB; right level in 20 ms windows %+.2f to %+.2f dB against the input's\n",
                     100.0 * static_cast<double> (amount), apart, level.first, level.second);

        CHECK (phaselab::sameBits (out.left, in.left, 0, in.size()));
        CHECK_MSG (! letGo, "the whole was let go before the last tail");
        CHECK_LESS (apart, -32.0);
        CHECK_GREATER (level.first, -0.2);
        CHECK_LESS (level.second, 0.12);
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

//==============================================================================
// P31 to P41: what a customer's session holds, a family of cases each.

// P31. Sound songs come out bit for bit, from the first sample: as they are at Amount 100 %, and
// with their side 6 dB up at 70 %.
PROREF_TEST (phaseAlignLeavesSoundSongsAlone)
{
    auto veiled = wideBed (16.0);
    phaselab::add (veiled, phaselab::fromMono (phaselab::voice (rate, 16.0, 17)), 0.35);

    const std::array<Stereo, 4> pieces { phaselab::mixOf (phaselab::song (rate, 16.0, 1)), phaselab::mixOf (phaselab::song (rate, 16.0, 5)),
                                         phaselab::sparsePiece (rate, 16.0), veiled };
    const std::array<const char*, 4> names { "song 1", "song 5", "a sparse piece", "a quiet voice in wide parts" };

    for (size_t i = 0; i < pieces.size(); ++i)
    {
        checkUntouched (names[i], pieces[i], through (pieces[i]));

        const auto wide = phaselab::widened (pieces[i], 2.0f);
        checkUntouched (names[i], wide, through (wide, 0.7f));
    }
}

// P32. Very wide mixes, their side 10 to 14 dB up, or swelling from 6 to 14 dB in a minute, come
// out bit for bit. Where so little is in the middle that the whole channel counts as at fault, it is
// turned once and held, and the mono sum gains.
PROREF_TEST (phaseAlignRestsOnVeryWideMixes)
{
    const auto five = phaselab::mixOf (phaselab::song (rate, 24.0, 5));
    auto swelling = phaselab::mixOf (phaselab::song (rate, 60.0, 2));

    for (int i = 0; i < swelling.size(); ++i)
    {
        const auto k = static_cast<size_t> (i);
        const auto gain = std::pow (10.0, (6.0 + 8.0 * i / swelling.size()) / 20.0);
        const auto mid = 0.5 * (swelling.left[k] + swelling.right[k]), side = gain * 0.5 * (swelling.left[k] - swelling.right[k]);
        swelling.left[k] = static_cast<float> (mid + side);
        swelling.right[k] = static_cast<float> (mid - side);
    }

    for (float amount : { 1.0f, 0.7f })
    {
        for (float side : { 3.1623f, 5.0119f })
        {
            const auto song = phaselab::widened (five, side), mix = phaselab::widened (theMix(), side);
            checkUntouched ("song 5, its side 10 or 14 dB up", song, through (song, amount));
            checkUntouched ("the small mix, its side 10 or 14 dB up", mix, through (mix, amount));
        }

        checkUntouched ("song 2, its side swelling from 6 to 14 dB", swelling, through (swelling, amount));
    }

    auto veiled = wideBed (24.0);
    phaselab::add (veiled, phaselab::fromMono (phaselab::voice (rate, 24.0, 17)), 0.35);
    veiled = phaselab::widened (veiled, 2.0f);

    const auto run = through (veiled);
    const auto level = phaselab::levelInWindows (run.out.right, veiled.right, rate, 6.0, 23.8);
    const auto was = phaselab::monoLossBands (veiled, rate, at (6.0), veiled.size()), is = phaselab::monoLossBands (run.out, rate, at (6.0), veiled.size());
    std::printf ("    a quiet voice in wide parts, side 6 dB up: right level in 20 ms windows %+.4f to %+.4f dB; the mono sum's bands %+.2f, %+.2f, %+.2f, %+.2f dB\n",
                 level.first, level.second, is[0] - was[0], is[1] - was[1], is[2] - was[2], is[3] - was[3]);

    CHECK (run.whole);
    CHECK_LESS (run.changesPerSecond (6.0, 24.0), 0.001);
    CHECK_GREATER (level.first, -0.01);
    CHECK_LESS (level.second, 0.01);

    for (size_t band = 0; band < 4; ++band)
        CHECK_GREATER (is[band] - was[band], 3.5);
}

// P33. Whatever was turned before, sound music is itself again a second later: its voice in the
// mono sum, and its right channel. After half a minute of silence it is so from its first sample.
PROREF_TEST (phaseAlignForgetsAFaultInSoundMusic)
{
    const auto bed = wideBed (12.0);
    const auto voice = phaselab::voice (rate, 12.0, 17);
    const std::array<Stereo, 2> faults { firstSeconds (phaselab::rightInverted (phaselab::mixOf (songTwo())), 12.0), firstSeconds (faultB(), 12.0) };

    struct Case { size_t fault; double centred, gain, gap; };
    const std::array<Case, 4> cases {{ { 0, 0.35, 1.0, 0.0 }, { 0, 0.5, 0.1, 0.0 }, { 1, 0.5, 0.25, 2.0 }, { 0, 0.35, 1.0, 30.0 } }};

    for (const auto& c : cases)
    {
        std::vector<float> centred (voice.size());

        for (size_t i = 0; i < voice.size(); ++i)
            centred[i] = static_cast<float> (c.gain * c.centred) * voice[i];

        auto music = phaselab::scaled (bed, c.gain);
        phaselab::add (music, phaselab::fromMono (centred));

        auto in = faults[c.fault];
        in.append (phaselab::silence (at (c.gap)));
        const auto start = in.size();
        in.append (music);

        std::vector<float> part (static_cast<size_t> (in.size()), 0.0f);
        std::copy (centred.begin(), centred.end(), part.begin() + start);

        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (1.0f);
        const auto passed = phaselab::playWithPart (module, in, part, rate);

        // The voice is the same in both channels: its mono sum is the left's and what the right's became.
        auto inMono = part, outMono = part;

        for (size_t i = 0; i < part.size(); ++i)
        {
            inMono[i] = 2.0f * part[i];
            outMono[i] = part[i] + passed.part[i];
        }

        const auto from = start + at (1.0);
        const auto kept = phaselab::levelChange (outMono, inMono, from, in.size());
        const auto apart = phaselab::under (passed.out.right, in.right, from, in.size());
        const auto level = phaselab::levelInWindows (passed.out.right, in.right, rate, start / rate, start / rate + 1.0);
        const auto last = phaselab::lastDifference (passed.out.right, in.right);

        std::printf ("    %s, %.0f s of silence, then a voice x%.2f in wide parts at %+.0f dB: from 1 s the voice in mono %+.3f dB, the right output %.1f dB from its input; "
                     "the last change at %.2f s; right level in the first second %+.2f to %+.2f dB\n",
                     c.fault == 0 ? "a whole fault" : "a bass fault", c.gap, c.centred, 20.0 * std::log10 (c.gain), kept, apart, (last - start) / rate, level.first, level.second);

        CHECK_NEAR (kept, 0.0, 0.02);
        CHECK_LESS (apart, -40.0);
        CHECK_GREATER (level.first, -3.0);
        CHECK_LESS (level.second, 3.0);
        CHECK_MSG (phaselab::sameBits (passed.out, in, start + at (5.0), in.size()), "5 s into the sound music the output is not the input");

        if (c.gap > 10.0)
            CHECK_MSG (last < start, "after half a minute of silence the sound music was turned");
    }

    // The same mix goes on without its fault and 20 dB quieter: it is heard at once.
    {
        auto in = firstSeconds (faultB(), 12.0);
        const auto start = in.size();
        in.append (phaselab::scaled (firstSeconds (theMix(), 6.0), 0.1));
        const auto run = through (in);
        const auto level = phaselab::levelInWindows (run.out.right, in.right, rate, 12.0, 13.0);
        std::printf ("    a bass fault, then the same mix sound and 20 dB quieter: right level in the first second %+.2f to %+.2f dB\n", level.first, level.second);
        CHECK_GREATER (level.first, -0.4);
        CHECK_LESS (level.second, 0.2);
        CHECK_MSG (phaselab::sameBits (run.out, in, start + at (1.0), in.size()), "1 s into the sound mix the output is not the input");
    }
}

// P34. A whole channel upside down is found at the music's start, turned round within a second of
// it, and held to its end.
PROREF_TEST (phaseAlignHoldsWholeFaults)
{
    const std::array<Stereo, 3> pieces { phaselab::mixOf (phaselab::song (rate, 24.0, 4)), phaselab::mixOf (phaselab::song (rate, 24.0, 7)), phaselab::piano (rate, 24.0) };
    const std::array<const char*, 3> names { "song 4", "song 7", "piano" };

    for (size_t i = 0; i < pieces.size(); ++i)
        for (float amount : { 1.0f, 0.7f })
        {
            const auto in = phaselab::rightInverted (pieces[i]);
            const auto run = through (in, amount);
            const auto apart = phaselab::under (run.out.right, in.right, at (3.0), in.size(), -1.0);
            const auto found = phaselab::under (run.out.right, in.right, at (1.0), at (3.0), -1.0);
            const auto level = phaselab::levelInWindows (run.out.right, in.right, rate, 3.0, 23.8);

            std::printf ("    %s upside down, Amount %.0f %%: from 1 to 3 s %.1f dB from minus the input, from 3 s %.1f dB; right level %+.4f to %+.4f dB\n",
                         names[i], 100.0 * static_cast<double> (amount), found, apart, level.first, level.second);

            CHECK_LESS (found, -120.0);
            CHECK_LESS (apart, -120.0);
            CHECK_LESS (run.changesPerSecond (3.0, 24.0), 0.001);
        }
}

// P35. A steady tone upside down in a bed of unrelated noise is steadily repaired where it stands
// out of its range, and steadily left where it does not. Measured on the tone as passed.
PROREF_TEST (phaseAlignIsSteadyOnMixedPlaces)
{
    constexpr double seconds = 16.0;

    for (double hz : { 61.7, 220.0, 1000.0 })
        for (double bedDb : { -6.0, 6.0, 12.0 })
        {
            const auto tone = phaselab::fromMono (phaselab::tone (rate, seconds, hz, 0.25), 1.0, -1.0);
            auto bed = phaselab::noisePair (rate, seconds, 41, true, 1.0);
            signals::scale (bed, 0.25 / std::sqrt (2.0) * std::pow (10.0, bedDb / 20.0) / std::sqrt (phaselab::power (bed.left, 0, bed.size())));
            auto in = tone;
            phaselab::add (in, bed);

            PhaseAlign module;
            module.prepare (rate, 512);
            module.setOn (true);
            module.setAmount (1.0f);

            const auto passed = phaselab::playWithPart (module, in, tone.right, rate);
            const auto level = phaselab::levelInWindows (passed.part, tone.right, rate, 6.0, 15.5);
            const auto repaired = phaselab::under (passed.part, tone.left, at (6.0), at (15.5));

            std::printf ("    %.0f Hz, the bed %+.0f dB: the tone's level in 20 ms windows %+.3f to %+.3f dB; %.1f dB from a clean repair\n", hz, bedDb, level.first, level.second, repaired);

            CHECK_GREATER (level.first, -0.1);
            CHECK_LESS (level.second, 0.1);
            CHECK_MSG (repaired < -40.0 || repaired > 6.0, "the tone is neither repaired nor left: " << repaired << " dB");
        }
}

// P36. Channels whose angle goes round, two tones a little apart or a song that drifts, are not
// upside down for long: nothing is done, or the mono sum is never lower for it, and no decision
// comes and goes with the beat. A drift of a third of a turn a second is where the start of the
// music tells the two apart.
PROREF_TEST (phaseAlignCostsNothingWhereTheAngleTurns)
{
    const auto check = [] (const char* name, const Stereo& in)
    {
        const auto run = through (in);
        const auto window = at (0.05);
        auto worst = 100.0;

        for (int a = 0; a + window <= in.size(); a += window / 2)
        {
            double was = 0.0, is = 0.0, all = 0.0;

            for (int i = a; i < a + window; ++i)
            {
                const auto k = static_cast<size_t> (i);
                const auto l = static_cast<double> (in.left[k]), r = static_cast<double> (in.right[k]);
                const auto m = static_cast<double> (run.out.left[k]) + static_cast<double> (run.out.right[k]);
                was += (l + r) * (l + r);
                is += m * m;
                all += l * l + r * r;
            }

            if (was > 1.0e-9 * all)
                worst = std::min (worst, 10.0 * std::log10 (is / was));
        }

        const auto often = run.changesPerSecond (0.0, songSeconds (in));
        std::printf ("    %s: the mono sum at worst %+.3f dB, %.2f changes a second%s\n", name, worst, often, run.corrected ? "" : " (the input)");
        CHECK_GREATER (worst, -0.1);
        CHECK_LESS (often, 0.4);
    };

    for (double apart : { 0.1, 0.5, 1.0 })
    {
        Stereo in;
        in.left = phaselab::tone (rate, 24.0, 220.0, 0.2);
        in.right = phaselab::tone (rate, 24.0, 220.0 + apart, 0.2, phaselab::pi);
        check (apart < 0.2 ? "two tones 0.1 Hz apart" : (apart < 0.7 ? "two tones 0.5 Hz apart" : "two tones 1 Hz apart"), in);
    }

    const auto song = phaselab::mixOf (phaselab::song (rate, 40.0, 3));
    const auto quarter = phaselab::rightQuarterTurn (song);

    for (double period : { 20.0, 40.0 })
    {
        auto in = song;

        for (int i = 0; i < in.size(); ++i)
        {
            const auto angle = 2.0 * phaselab::pi * i / rate / period;
            const auto k = static_cast<size_t> (i);
            in.right[k] = static_cast<float> (std::cos (angle) * song.right[k] + std::sin (angle) * quarter.right[k]);
        }

        check (period < 30.0 ? "a song once round in 20 s" : "a song once round in 40 s", in);
    }
}

// P37. At every angle between the channels the module does nothing at rest, or holds one turn: no
// angle makes it change its mind.
PROREF_TEST (phaseAlignKeepsItsMindAtEveryAngle)
{
    const auto song = phaselab::mixOf (songTwo());
    const auto quarter = phaselab::rightQuarterTurn (song);

    for (float amount : { 1.0f, 0.7f })
        for (int degrees = 100; degrees <= 180; degrees += 10)
        {
            auto in = song;
            const auto angle = degrees * phaselab::pi / 180.0;

            for (size_t i = 0; i < in.right.size(); ++i)
                in.right[i] = static_cast<float> (std::cos (angle) * song.right[i] + std::sin (angle) * quarter.right[i]);

            const auto run = through (in, amount);
            const auto apart = phaselab::under (run.out.right, in.right, at (6.0), in.size(), -1.0);
            const auto rests = phaselab::sameBits (run.out, in, at (6.0), in.size());
            std::printf ("    %d degrees, Amount %.0f %%: %s\n", degrees, 100.0 * static_cast<double> (amount), rests ? "the input" : (apart < -120.0 ? "turned whole" : "turned in part"));
            CHECK_MSG (rests || run.changesPerSecond (6.0, 24.0) < 0.001, degrees << " degrees: the decision changes from 6 s on");
            CHECK_MSG (degrees < 170 || apart < -120.0, degrees << " degrees: not turned whole");
        }
}

// P38. A song with 125 to 500 Hz of its right channel upside down: those octaves come back in the
// mono sum, and the others are not touched. Measured against the sound song. The same band 130
// degrees round is no polarity fault, and is left alone.
PROREF_TEST (phaseAlignRepairsTheFaultyRanges)
{
    const auto song = phaselab::mixOf (songTwo());
    int n = 1;

    while (n < song.size())
        n *= 2;

    // The band, as a linear-phase filter with edges of 144 dB an octave cuts it out.
    RealFft fft (n);
    std::vector<float> x (static_cast<size_t> (n), 0.0f), re (static_cast<size_t> (n / 2 + 1)), im (re.size());
    std::copy (song.right.begin(), song.right.end(), x.begin());
    fft.forward (x.data(), re.data(), im.data());

    for (size_t k = 0; k < re.size(); ++k)
    {
        const auto hz = static_cast<double> (k) * rate / n;
        const auto under = [hz] (double corner) { return 1.0 / (1.0 + std::pow (hz / corner, 24.0)); };
        const auto gain = static_cast<float> (under (500.0) * (1.0 - under (125.0)));
        re[k] *= gain;
        im[k] *= gain;
    }

    fft.inverse (re.data(), im.data(), x.data());
    auto in = song;

    for (size_t i = 0; i < in.right.size(); ++i)
        in.right[i] -= 2.0f * x[i];

    {
        Stereo band;
        band.left.assign (song.right.size(), 0.0f);
        band.right.assign (x.begin(), x.begin() + song.size());
        const auto round = phaselab::rightTurned (band, 130.0);
        auto turned = song;

        for (size_t i = 0; i < turned.right.size(); ++i)
            turned.right[i] += round.right[i] - x[i];

        checkUntouched ("125 to 500 Hz 130 degrees round", turned, through (turned));
    }

    const auto octaves = [] (const Stereo& s)
    {
        constexpr int length = 16384;
        RealFft transform (length);
        std::vector<float> mono (length), power (length / 2 + 1);
        std::array<double, 10> sums {};

        for (int a = at (6.0); a + length <= s.size(); a += length / 2)
        {
            for (int i = 0; i < length; ++i)
                mono[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * phaselab::pi * i / length))
                                                 * (s.left[static_cast<size_t> (a + i)] + s.right[static_cast<size_t> (a + i)]);

            transform.power (mono.data(), power.data());

            for (int k = 1; k < length / 2; ++k)
            {
                const auto octave = static_cast<int> (std::floor (std::log2 (k * rate / length / 31.25)));
                sums[static_cast<size_t> (std::min (9, std::max (0, octave)))] += static_cast<double> (power[static_cast<size_t> (k)]);
            }
        }

        return sums;
    };

    const auto sound = octaves (song), faulty = octaves (in);

    for (float amount : { 1.0f, 0.7f })
    {
        const auto run = through (in, amount);
        const auto mended = octaves (run.out);
        std::printf ("    Amount %.0f %%: the mono sum's octaves against the sound song's, in > out:", 100.0 * static_cast<double> (amount));

        for (size_t o = 0; o < sound.size(); ++o)
        {
            const auto was = 10.0 * std::log10 (faulty[o] / sound[o]), is = 10.0 * std::log10 (mended[o] / sound[o]);
            std::printf (" %.2f>%.2f", was, is);

            if (o == 2 || o == 3)
                CHECK_NEAR (is, 0.0, 0.8);
            else
                CHECK_NEAR (is, was, 0.1);
        }

        std::printf (" dB; %.2f changes a second\n", run.changesPerSecond (4.0, 24.0));
        CHECK_LESS (run.changesPerSecond (4.0, 24.0), 0.3);
        CHECK (! run.whole);
    }
}

// P39. At every rate a sound song comes out bit for bit and a whole fault is found and held.
PROREF_TEST (phaseAlignDecidesTheSameAtEveryRate)
{
    for (double sampleRate : { 44100.0, 96000.0, 192000.0 })
    {
        const auto sound = phaselab::mixOf (phaselab::song (sampleRate, 10.0, 2));
        checkUntouched ("song 2", sound, through (sound, 1.0f, true, sampleRate));

        const auto in = phaselab::rightInverted (sound);
        const auto run = through (in, 0.7f, true, sampleRate);
        const auto apart = phaselab::under (run.out.right, in.right, at (0.8, sampleRate), in.size(), -1.0);
        std::printf ("    %.1f kHz: a whole fault, from 0.8 s, %.1f dB from minus the input\n", 0.001 * sampleRate, apart);
        CHECK_LESS (apart, -120.0);
    }
}

// P40. A range that is hit so often that its gate would be shut for most of the time stands down,
// alone: a low tone upside down under five sound thumps a second is let go and stays let go, while
// the high tone upside down beside it stays turned. When the thumps are over it is turned again.
PROREF_TEST (phaseAlignStandsDownUnderConstantHits)
{
    constexpr double seconds = 24.0;
    auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 90.0, 0.2), 1.0, -1.0);
    phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, 3000.0, 0.1), 1.0, -1.0));
    phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, 500.0, 0.1)));

    std::vector<float> thumps (in.left.size(), 0.0f);

    for (double start = 6.0; start < 18.0; start += 0.2)
        for (int i = 0; i < at (0.15); ++i)
        {
            const auto t = i / rate;
            thumps[static_cast<size_t> (at (start) + i)] += static_cast<float> (0.8 * (1.0 - std::exp (-t / 0.003)) * std::exp (-t / 0.03) * std::sin (2.0 * phaselab::pi * 90.0 * t));
        }

    phaselab::add (in, phaselab::fromMono (thumps));

    PhaseAlign module;
    module.prepare (rate, 512);
    module.setOn (true);
    module.setAmount (1.0f);

    // The turn of the bins the two tones lie in, a hop at a time.
    std::vector<float> low, high;
    phaselab::play (module, in, 512, [&] (int)
    {
        low.push_back (std::abs (module.turns()[8]));
        high.push_back (std::abs (module.turns()[256]));
    });

    const auto part = [] (const std::vector<float>& turns, double from, double to)
    {
        const auto a = turns.begin() + at (from) / 512, b = turns.begin() + at (to) / 512;
        return static_cast<double> (std::count_if (a, b, [] (float turn) { return turn > 1.5f; })) / static_cast<double> (b - a);
    };

    std::printf ("    the low tone's range is turned for %.0f %% of 3 to 6 s, %.0f %% of 12 to 18 s, %.0f %% of 22 to 24 s; the high tone's for %.0f %% of 3 to 24 s\n",
                 100.0 * part (low, 3.0, 6.0), 100.0 * part (low, 12.0, 18.0), 100.0 * part (low, 22.0, 24.0), 100.0 * part (high, 3.0, 24.0));

    CHECK_GREATER (part (low, 3.0, 6.0), 0.99);
    CHECK_LESS (part (low, 12.0, 18.0), 0.01);
    CHECK_GREATER (part (low, 22.0, 24.0), 0.99);
    CHECK_GREATER (part (high, 3.0, 24.0), 0.99);
}

// P41. A range that keeps changing its mind is asked less and less often: a low tone that is upside
// down for five seconds and sound for five, again and again, is turned six times in two minutes and
// not twelve, and stays longer as it is each time.
PROREF_TEST (phaseAlignTiresOfAChangingFault)
{
    constexpr double seconds = 120.0;
    auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 90.0, 0.2));

    for (int i = 0; i < in.size(); ++i)
        if ((i / at (5.0)) % 2 == 0)
            in.right[static_cast<size_t> (i)] *= -1.0f;

    phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, 500.0, 0.1)));

    PhaseAlign module;
    module.prepare (rate, 512);
    module.setOn (true);
    module.setAmount (1.0f);

    std::vector<double> taken;
    bool was = false;
    phaselab::play (module, in, 512, [&] (int position)
    {
        const auto is = std::abs (module.turns()[8]) > 1.5f;

        if (is && ! was)
            taken.push_back (position / rate);

        was = is;
    });

    std::printf ("    turned at");

    for (auto t : taken)
        std::printf (" %.1f", t);

    std::printf (" s\n");

    CHECK_GREATER (static_cast<double> (taken.size()), 3.5);
    CHECK_LESS (static_cast<double> (taken.size()), 7.5);

    if (taken.size() > 3)
        CHECK_GREATER (taken.back() - taken[taken.size() - 2], 2.0 * (taken[2] - taken[1]));
}

//==============================================================================
// P42 to P48: the decisions over time.

namespace
{
    /** For how long, in seconds, the right channel comes out upside down between two times, in steps of 50 ms. */
    double upsideDownFor (const Stereo& out, const Stereo& in, double from, double to)
    {
        int steps = 0;

        for (int a = at (from); a + at (0.05) <= at (to); a += at (0.05))
        {
            double together = 0.0;

            for (auto i = static_cast<size_t> (a); i < static_cast<size_t> (a + at (0.05)); ++i)
                together += static_cast<double> (out.right[i]) * static_cast<double> (in.right[i]);

            if (together < 0.0)
                ++steps;
        }

        return 0.05 * steps;
    }

    /** The times at which the turn of one bin becomes more than a quarter turn. */
    std::vector<double> timesTurned (const Stereo& in, float amount, size_t bin)
    {
        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (amount);

        std::vector<double> times;
        bool was = false;
        phaselab::play (module, in, 512, [&] (int position)
        {
            const auto is = std::abs (module.turns()[bin]) > 0.5 * phaselab::pi;

            if (is && ! was)
                times.push_back (position / rate);

            was = is;
        });

        return times;
    }

    /** One stretch of `in` with short fades, added into `to`. */
    void addStretch (Stereo& to, const Stereo& in, double from, double to_, double gainLeft, double gainRight)
    {
        const auto a = at (from), b = std::min (at (to_), to.size()), fade = at (0.01);

        for (int i = a; i < b; ++i)
        {
            const auto k = static_cast<size_t> (i);
            const auto edge = std::min (1.0, static_cast<double> (std::min (i - a, b - i)) / fade);
            to.left[k] += static_cast<float> (gainLeft * edge) * in.left[k];
            to.right[k] += static_cast<float> (gainRight * edge) * in.right[k];
        }
    }
}

// P42. Sound music that follows upside-down music is itself again after a second and a quarter
// however much quieter it is: 36 to 55 dB, with a short pause or none.
PROREF_TEST (phaseAlignHearsQuieterMusic)
{
    const auto fault = firstSeconds (phaselab::rightInverted (phaselab::mixOf (songTwo())), 8.0);
    const auto next = phaselab::mixOf (phaselab::song (rate, 8.0, 5));

    for (double quieter : { -36.0, -45.0, -55.0 })
        for (double gap : { 0.0, 0.4 })
        {
            auto in = fault;
            in.append (phaselab::silence (at (gap)));
            const auto start = in.size() / rate;
            in.append (phaselab::scaled (next, std::pow (10.0, quieter / 20.0)));

            const auto run = through (in, 0.7f);
            const auto wrong = upsideDownFor (run.out, in, start, in.size() / rate);
            std::printf ("    %.0f dB, after %.1f s: upside down for %.2f s\n", quieter, gap, wrong);
            CHECK_LESS (wrong, 1.3);
            CHECK_MSG (phaselab::sameBits (run.out, in, at (start + 1.8), in.size()), quieter << " dB: 1.8 s into the sound music the output is not the input");
        }
}

// P43. The whole channel stands down when it keeps changing its mind, and the ranges with it: music
// that is upside down and sound by turns, or upside down with a second of noise in every five, is
// turned less and less often. If the ranges did not wait as well, they would take up its flutter
// one by one.
PROREF_TEST (phaseAlignWholeTiresOfChanging)
{
    constexpr double seconds = 60.0;
    const auto song = phaselab::mixOf (phaselab::song (rate, seconds, 2));
    auto noise = phaselab::noisePair (rate, seconds, 31, true, 1.0);
    signals::scale (noise, std::sqrt (phaselab::power (song.left, 0, song.size()) / phaselab::power (noise.left, 0, noise.size())));

    for (const bool isSound : { true, false })
    {
        const auto fault = isSound ? 2.5 : 4.0;
        auto in = phaselab::silence (at (seconds));

        for (double t = 0.0; t < seconds; t += 5.0)
        {
            addStretch (in, song, t, t + fault, 1.0, -1.0);
            addStretch (in, isSound ? song : noise, t + fault, t + 5.0, 1.0, 1.0);
        }

        const auto run = through (in, 0.7f);
        const auto changes = 30.0 * run.changesPerSecond (30.0, 60.0);
        double wrong = 0.0;

        for (double t = 30.0 + fault; t < seconds; t += 5.0)
            wrong += upsideDownFor (run.out, in, t, t + 5.0 - fault);

        std::printf ("    upside down and %s by turns: %.0f changes in the second half minute, the other sound upside down for %.2f s of it\n",
                     isSound ? "sound" : "noise", changes, wrong);
        CHECK (run.whole);
        CHECK_LESS (changes, isSound ? 3.5 : 8.5);
        CHECK_LESS (wrong, isSound ? 0.42 : 0.67);
    }
}

// P44. An upside-down bass that rests between its notes is not turned anew at each of them for
// good: of the 15 notes in a minute and a half six are, further and further apart.
PROREF_TEST (phaseAlignTiresOfARestingBass)
{
    constexpr double seconds = 90.0;
    auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 500.0, 0.1));
    const auto bass = phaselab::fromMono (phaselab::tone (rate, seconds, 55.0, 0.3));

    for (double t = 0.2; t < seconds; t += 6.1)
        addStretch (in, bass, t, t + 3.5, 1.0, -1.0);

    const auto times = timesTurned (in, 1.0f, 5);
    std::printf ("    turned at");

    for (auto t : times)
        std::printf (" %.1f", t);

    std::printf (" s\n");
    CHECK_GREATER (static_cast<double> (times.size()), 3.5);
    CHECK_LESS (static_cast<double> (times.size()), 7.5);

    if (times.size() > 3)
        CHECK_GREATER (times.back() - times[times.size() - 2], 2.0 * (times[2] - times[1]));
}

// P45. An angle that wanders by a few degrees about the limit of what counts as half a turn does not
// make its range come and go. One that goes on to 130 degrees does end the turn.
PROREF_TEST (phaseAlignHoldsAWanderingAngle)
{
    constexpr double seconds = 30.0;

    for (double middle : { 25.0, 27.0 })
        for (const bool goesOn : { false, true })
        {
            auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 500.0, 0.1));

            for (int i = 0; i < in.size(); ++i)
            {
                const auto t = i / rate;
                const auto further = goesOn ? std::min (1.0, std::max (0.0, (t - 12.0) / 6.0)) * (50.0 - middle) : 0.0;
                const auto off = middle + further + 4.0 * std::sin (2.0 * phaselab::pi * t / 3.0);
                in.left[static_cast<size_t> (i)] += static_cast<float> (0.2 * std::sin (2.0 * phaselab::pi * 90.0 * t));
                in.right[static_cast<size_t> (i)] += static_cast<float> (0.2 * std::sin (2.0 * phaselab::pi * (90.0 * t + 0.5 - off / 360.0)));
            }

            const auto times = timesTurned (in, 1.0f, 8);
            const auto run = through (in);
            const auto same = phaselab::sameBits (run.out, in, at (24.0), in.size());
            std::printf ("    %.0f degrees off, 4 up and down%s: turned %d times, at the end %s\n",
                         middle, goesOn ? ", then to 50" : "", static_cast<int> (times.size()), same ? "the input" : "turned");
            CHECK (times.size() == 1);
            CHECK (same == goesOn);
        }
}

// P46. Five parts that are nearly all side start alone, and a third of a second later a sound bass
// comes in under them: a wide mix, no fault. What the start of the music was taken for is not
// handed on to the ranges.
PROREF_TEST (phaseAlignHandsNothingOnUnproven)
{
    constexpr double seconds = 12.0;
    auto in = phaselab::silence (at (seconds));

    for (double hz : { 180.0, 370.0, 740.0, 1500.0, 3000.0 })
        phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, hz, 0.1), 1.0, -0.6));

    addStretch (in, phaselab::fromMono (phaselab::tone (rate, seconds, 55.0, 0.2)), 0.33, seconds, 1.0, 1.0);

    for (float amount : { 1.0f, 0.7f })
    {
        const auto run = through (in, amount);
        const auto last = phaselab::lastDifference (run.out.right, in.right) / rate;
        std::printf ("    Amount %.0f %%: the whole %s, the last change at %.2f s\n", 100.0 * static_cast<double> (amount), run.whole ? "was turned" : "was never turned", last);
        CHECK (run.whole);
        CHECK_LESS (last, 1.3);
    }
}

// P47. A low tone upside down stays turned while other sounds that share its range come and go and
// take its share from 1 down to 0.5.
PROREF_TEST (phaseAlignHoldsAFaultThroughOtherSounds)
{
    constexpr double seconds = 30.0;

    for (double share : { 0.5, 0.6 })
    {
        auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 500.0, 0.1));
        phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, 90.0, 0.2), 1.0, -1.0));

        // One low tone in the left channel and another in the right.
        const auto amp = 0.2 * std::sqrt (1.0 / share - 1.0);
        Stereo passing;
        passing.left = phaselab::tone (rate, seconds, 70.0, amp);
        passing.right = phaselab::tone (rate, seconds, 116.0, amp);

        for (double t = 4.0; t < seconds; t += 3.0)
            addStretch (in, passing, t, t + 0.8, 1.0, 1.0);

        const auto times = timesTurned (in, 1.0f, 8);
        std::printf ("    down to %.1f: turned %d times\n", share, static_cast<int> (times.size()));
        CHECK (times.size() == 1);
    }
}

// P48. In a recording the pauses are not silent: phrases of two seconds over the recording's own
// noise, 40 or 55 dB down, with rests of two to five seconds. Upside down, each is found within
// three quarters of a second; sound, each is the input.
PROREF_TEST (phaseAlignFindsEachPhraseOverNoise)
{
    constexpr double seconds = 24.0;
    const auto song = phaselab::mixOf (songTwo());

    for (double rest : { 2.0, 3.0, 5.0 })
        for (double noiseDb : { -40.0, -55.0 })
        {
            auto noise = phaselab::noisePair (rate, seconds, 66, true, 1.0);
            signals::scale (noise, std::pow (10.0, noiseDb / 20.0) * std::sqrt (phaselab::power (song.left, 0, song.size()) / phaselab::power (noise.left, 0, noise.size())));
            auto sound = noise, fault = noise;

            for (double t = 0.1; t < seconds; t += 2.0 + rest)
            {
                addStretch (sound, song, t, t + 2.0, 1.0, 1.0);
                addStretch (fault, song, t, t + 2.0, 1.0, -1.0);
            }

            checkUntouched ("sound phrases over noise", sound, through (sound, 0.7f));

            const auto run = through (fault, 0.7f);
            double most = 0.0;

            for (double t = 0.1; t + 2.0 < seconds; t += 2.0 + rest)
                most = std::max (most, 1.2 - upsideDownFor (run.out, fault, t + 0.75, t + 1.95));

            std::printf ("    rests of %.0f s, noise at %.0f dB: from 0.75 s into each phrase at most %.2f s not turned\n", rest, noiseDb, most);
            CHECK_LESS (most, 0.12);
        }
}
