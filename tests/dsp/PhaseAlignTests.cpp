// The phase module by itself, on made-up material: it is as late as it says, to the sample; it
// leaves alone, bit for bit, pieces that have no polarity fault (sound mixes, wide ones, reverbs,
// single events, time offsets); it turns what is upside down in the right channel (a bass pair, a
// whole channel, hits, a bass line inside a mix) and lets a turn go for what is sound; and it comes
// to rest on two steady pieces that sit on its border. The rows are numbered P1 to P27 as in the
// module's test table; P28 to P30 came with the review of the module; P31 to P41 hold the
// module's behaviour on families of cases, each by a few of its members; P42 to P48 hold what its
// decisions do over time; P49 to P53 what it remembers through a break; P54 to P58 the low end, which
// is one thing with an angle of its own; P59 what comes before a hit, P60 a voice half at fault; P61
// and P62 a low end's fault that comes back, or ends, under a sound kick.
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
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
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
        std::vector<double> changes;        // when some bin's turn crossed a quarter turn, in blocks: a decision, a gate, or a border that glides
        std::vector<double> decisions;      // ... when three bins or more did at once: a border takes them one by one

        /** Decisions, gates and borders a second, from `from` to `to`. */
        double changesPerSecond (double from, double to) const      { return perSecond (changes, from, to); }

        /** Decisions and gates a second. */
        double decisionsPerSecond (double from, double to) const    { return perSecond (decisions, from, to); }

        static double perSecond (const std::vector<double>& times, double from, double to)
        {
            const auto count = std::count_if (times.begin(), times.end(), [from, to] (double t) { return t >= from && t < to; });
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
            int crossed = 0;

            for (size_t k = 0; k < turns.size(); ++k)
            {
                const auto isOver = std::abs (turns[k]) > 0.5 * phaselab::pi;
                crossed += isOver != over[k] ? 1 : 0;
                over[k] = isOver;
            }

            if (crossed > 0)
                run.changes.push_back (position / sampleRate);

            if (crossed > 2)
                run.decisions.push_back (position / sampleRate);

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

    /** The low end alone was turned, and stands still: from `from` seconds on its mono sum gains
        `gain` dB or more, and no turn changes; all over 600 Hz the right channel is as it came.
    */
    void checkLowEndOnly (const char* name, const Stereo& in, const Run& run, double from, double gain)
    {
        const auto a = at (from), b = in.size();
        const auto before = phaselab::monoLossBands (in, rate, a, b), after = phaselab::monoLossBands (run.out, rate, a, b);
        auto apart = run.out.right;

        for (size_t i = 0; i < apart.size(); ++i)
            apart[i] -= in.right[i];

        const auto over = phaselab::db (phaselab::power (phaselab::highPassed (apart, rate, 600.0), a, b) / phaselab::power (phaselab::highPassed (in.right, rate, 600.0), a, b));
        std::printf ("    %s: mono loss under 120 Hz %.2f -> %.2f dB; over 600 Hz the right channel %.1f dB from its input\n", name, before[0], after[0], over);
        CHECK (run.corrected);
        CHECK_GREATER (after[0] - before[0], gain);
        CHECK_LESS (over, -60.0);
        CHECK_LESS (run.changesPerSecond (from, b / rate), 0.001);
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

// P20. After forgetAll(), and after prepare() at another rate with it, the module does what a new
// one does: seen on a bass pair, bit for bit.
PROREF_TEST (phaseAlignResetAndRate)
{
    // In the middle of a turned signal: from there on the module does what a new one does.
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
        module.forgetAll();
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
                   "after forgetAll(): " << phaselab::differing (first.right, second.right, cut, in.size()) << " samples differ from a new module's");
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

        // Work that leaves the module in the middle of a turn. What it had learned stays with it
        // through prepare() (P51), so it is told to forget.
        module.prepare (sampleRate, 512);
        module.forgetAll();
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

    std::printf ("    the mix replayed against the module's output %.1f dB; mono loss 120 to 800 Hz %.2f -> %.2f dB, under it %.2f -> %.2f dB\n", replay, before[1], after[1], before[0], after[0]);
    std::printf ("    kick as passed: %.1f dB from itself, %.1f dB in the 20 ms before an onset against the hit\n", kickApart, kickHits.before);
    std::printf ("    snare as passed: %.1f dB from itself, %.1f dB in the 20 ms before an onset\n", snareApart, snareHits.before);

    CHECK_GREATER (after[1] - before[1], 0.9);          // the bass's ranges are turned
    CHECK_LESS (kickHits.before, -22.0);
    CHECK_LESS (snareHits.before, -27.0);

    // Under 120 Hz the kick's tail is turned with the bass, and the little the snare has there.
    CHECK_GREATER (after[0] - before[0], 1.0);
    CHECK_LESS (kickApart, -7.5);
    CHECK_LESS (snareApart, -26.0);
}

// P24. A time offset between the channels is not taken for a polarity fault. A quarter turn costs
// the mono sum three decibels: at 70 % it is no fault; at the full Amount the low end is, and is
// turned, and all over it is as it came.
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
        checkUntouched ("the mix with its right channel a quarter turn on, 70 %", in, through (in, 0.7f));
        checkLowEndOnly ("the mix with its right channel a quarter turn on", in, through (in), 6.0, 2.5);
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
// the border, and only the low end, which is turned by any angle, is repaired. At 125 degrees it is
// a fault, and from 6 s it is turned whole.
PROREF_TEST (phaseAlignRestsOnChannels120DegreesApart)
{
    const auto sound = phaselab::mixOf (phaselab::song (rate, 20.0, 3));

    {
        const auto in = phaselab::rightTurned (sound, 120.0);
        const auto run = through (in);
        CHECK (! run.whole);
        checkLowEndOnly ("120 degrees apart", in, run, 6.0, 5.0);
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
        CHECK_GREATER (level.first, -0.65);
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

        std::printf (" dB; %.2f decisions and gates a second\n", run.decisionsPerSecond (4.0, 24.0));
        CHECK_LESS (run.decisionsPerSecond (4.0, 24.0), 0.15);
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
        const auto changes = 30.0 * run.decisionsPerSecond (30.0, 60.0);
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

// P44. An upside-down bass that rests between its notes: found once, and from then on turned from
// the first sample of every note, for as long as the piece lasts.
PROREF_TEST (phaseAlignKeepsARestingBassTurned)
{
    constexpr double seconds = 90.0;

    for (double hz : { 55.0, 180.0 })
    {
        auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 900.0, 0.1));
        const auto bass = phaselab::fromMono (phaselab::tone (rate, seconds, hz, 0.3));
        std::vector<double> notes;

        for (double t = 0.2; t < seconds - 3.5; t += 6.1)
        {
            addStretch (in, bass, t, t + 3.5, 1.0, -1.0);
            notes.push_back (t);
        }

        const auto mono = phaselab::monoOf (through (in).out), whole = phaselab::monoOf (in, -1.0);
        double least = 0.0;

        for (size_t n = 1; n < notes.size(); ++n)
            for (int w = 0; w < 34; ++w)
            {
                const auto a = at (notes[n] + 0.1 * w);
                least = std::min (least, phaselab::levelChange (mono, whole, a, a + at (0.1)));
            }

        std::printf ("    %.0f Hz, %d notes: from the second on, the mono sum at worst %+.2f dB from a perfect repair in 0.1 s\n", hz, static_cast<int> (notes.size()), least);
        CHECK_GREATER (least, -0.3);
    }
}

// P45. An angle that wanders by a few degrees about the limit of what counts as half a turn does not
// make its range come and go. One that goes on to 130 degrees does end the turn. In the low end it
// is followed.
PROREF_TEST (phaseAlignHoldsAWanderingAngle)
{
    static constexpr double seconds = 30.0;

    const auto wandering = [] (double hz, double middle, bool goesOn)
    {
        auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 900.0, 0.1));

        for (int i = 0; i < in.size(); ++i)
        {
            const auto t = i / rate;
            const auto further = goesOn ? std::min (1.0, std::max (0.0, (t - 12.0) / 6.0)) * (50.0 - middle) : 0.0;
            const auto off = middle + further + 4.0 * std::sin (2.0 * phaselab::pi * t / 3.0);
            in.left[static_cast<size_t> (i)] += static_cast<float> (0.2 * std::sin (2.0 * phaselab::pi * hz * t));
            in.right[static_cast<size_t> (i)] += static_cast<float> (0.2 * std::sin (2.0 * phaselab::pi * (hz * t + 0.5 - off / 360.0)));
        }

        return in;
    };

    for (double middle : { 25.0, 27.0 })
        for (const bool goesOn : { false, true })
        {
            const auto in = wandering (180.0, middle, goesOn);
            const auto times = timesTurned (in, 1.0f, 15);
            const auto run = through (in);
            const auto same = phaselab::sameBits (run.out, in, at (24.0), in.size());
            std::printf ("    180 Hz, %.0f degrees off, 4 up and down%s: turned %d times, at the end %s\n",
                         middle, goesOn ? ", then to 50" : "", static_cast<int> (times.size()), same ? "the input" : "turned");
            CHECK (times.size() == 1);
            CHECK (same == goesOn);

            const auto lowIn = wandering (90.0, middle, goesOn);
            const auto low = through (lowIn);
            const auto together = phaselab::correlation (low.out, at (24.0), low.out.size());
            std::printf ("    90 Hz: turned %d times, at the end the channels' correlation %.4f\n", static_cast<int> (timesTurned (lowIn, 1.0f, 8).size()), together);
            CHECK (timesTurned (lowIn, 1.0f, 8).size() == 1);
            CHECK_GREATER (together, 0.985);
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

// P48. In a recording the pauses are not silent: phrases over the recording's own noise, 26 to 60 dB
// down. Sound, each is the input. Upside down, each from the second on is turned from its first
// sample, in the third minute as in the first.
PROREF_TEST (phaseAlignFindsEachPhraseOverNoise)
{
    struct Case { double phrase, rest, noise, seconds; float amount; };
    const std::array<Case, 5> cases {{ { 2.5, 2.5, -26.0, 150.0, 0.7f }, { 2.5, 1.2, -30.0, 60.0, 1.0f }, { 2.0, 3.0, -40.0, 24.0, 0.7f },
                                       { 2.0, 5.0, -55.0, 24.0, 0.7f }, { 5.0, 2.0, -60.0, 60.0, 1.0f } }};
    const auto song = phaselab::mixOf (phaselab::song (rate, 150.0, 4));

    for (const auto& c : cases)
    {
        auto noise = phaselab::noisePair (rate, c.seconds, 66, true, 1.0);
        signals::scale (noise, std::pow (10.0, c.noise / 20.0) * std::sqrt (phaselab::power (song.left, 0, song.size()) / phaselab::power (noise.left, 0, noise.size())));
        auto sound = noise, fault = noise;
        std::vector<double> starts;

        for (double t = 0.3; t + c.phrase < c.seconds; t += c.phrase + c.rest)
        {
            addStretch (sound, song, t, t + c.phrase, 1.0, 1.0);
            addStretch (fault, song, t, t + c.phrase, 1.0, -1.0);
            starts.push_back (t);
        }

        checkUntouched ("sound phrases over noise", sound, through (sound, c.amount));

        const auto mono = phaselab::monoOf (through (fault, c.amount).out), whole = phaselab::monoOf (fault, -1.0);
        const auto usual = phaselab::power (whole, 0, fault.size());
        double worst = 0.0;

        for (size_t p = 1; p < starts.size(); ++p)
            for (int w = 0; w < static_cast<int> (10.0 * c.phrase + 0.5); ++w)
            {
                const auto a = at (starts[p] + 0.1 * w), b = a + at (0.1);

                if (phaselab::power (whole, a, b) > 0.01 * usual)
                    worst = std::min (worst, phaselab::levelChange (mono, whole, a, b));
            }

        std::printf ("    %d phrases of %.1f s, rests of %.1f s, noise at %.0f dB, Amount %.0f %%: from the second on the mono sum at worst %+.2f dB from a perfect repair in 0.1 s\n",
                     static_cast<int> (starts.size()), c.phrase, c.rest, c.noise, 100.0 * static_cast<double> (c.amount), worst);
        CHECK_GREATER (worst, -0.5);
    }
}

//==============================================================================
// P49 to P53: what was decided goes on after a break. Measured against the song without the break:
// the mono sum, whole and under 120 Hz, in every tenth of a second that holds music.

namespace
{
    enum class Fault { whole, lowEnd, band };

    const char* nameOf (Fault fault)    { return fault == Fault::whole ? "whole" : (fault == Fault::lowEnd ? "low end" : "125 to 500 Hz"); }

    /** Song `seed`, 20 s at 48 kHz, made once. */
    const phaselab::Song& songOf (std::uint32_t seed)
    {
        static std::map<std::uint32_t, phaselab::Song> made;
        const auto found = made.find (seed);
        return found != made.end() ? found->second : made.emplace (seed, phaselab::song (rate, 20.0, seed)).first->second;
    }

    /** The song upside down in the right channel: all of it, its bass and kick, or 125 to 500 Hz. */
    Stereo faultySong (std::uint32_t seed, Fault fault)
    {
        const auto& song = songOf (seed);

        if (fault == Fault::whole)
            return phaselab::rightInverted (phaselab::mixOf (song));

        phaselab::Faults f;

        if (fault == Fault::lowEnd)
        {
            f.bass = f.kick = -1.0;
            return phaselab::mixOf (song, f);
        }

        auto in = phaselab::mixOf (song);
        const auto band = phaselab::lowPassed (phaselab::highPassed (in.right, rate, 125.0), rate, 500.0);

        for (size_t i = 0; i < band.size(); ++i)
            in.right[i] -= 2.0f * band[i];

        return in;
    }

    struct Worst { double whole = 0.0, low = 0.0; };

    /** How far the mono sum of `out` from sample `a` on is from that of `steady` from `b` on, at
        worst. A tenth of a second in which it is nearer to the sound song than the other is no fault.
    */
    Worst furthest (const Stereo& out, int a, const Stereo& steady, const Stereo& sound, int b, double seconds)
    {
        const auto cut = [seconds] (const Stereo& s, int from)
        {
            const auto mono = phaselab::monoOf (s);
            return std::vector<float> (mono.begin() + from, mono.begin() + from + at (seconds));
        };

        auto x = cut (out, a), y = cut (steady, b), z = cut (sound, b);
        Worst worst;

        for (auto* w : { &worst.whole, &worst.low })
        {
            const auto mean = phaselab::power (y, 0, static_cast<int> (y.size()));

            for (int from = 0; from + at (0.1) <= static_cast<int> (y.size()); from += at (0.1))
                if (phaselab::power (y, from, from + at (0.1)) > 0.01 * mean)
                {
                    const auto d = phaselab::levelChange (x, y, from, from + at (0.1));
                    const auto nearer = std::abs (phaselab::levelChange (x, z, from, from + at (0.1))) < std::abs (phaselab::levelChange (y, z, from, from + at (0.1)));

                    if (! nearer && std::abs (d) > std::abs (*w))
                        *w = d;
                }

            x = phaselab::lowPassed (x, rate, 120.0);
            y = phaselab::lowPassed (y, rate, 120.0);
            z = phaselab::lowPassed (z, rate, 120.0);
        }

        return worst;
    }

    constexpr int breakAt = 1125 * 512;        // 12 s

    /** The song stops at `breakAt`, and goes on after `gap`. */
    Stereo withBreak (const Stereo& song, const Stereo& gap)
    {
        Stereo in;
        in.left.assign (song.left.begin(), song.left.begin() + breakAt);
        in.right.assign (song.right.begin(), song.right.begin() + breakAt);
        in.append (gap);
        in.left.insert (in.left.end(), song.left.begin() + breakAt, song.left.end());
        in.right.insert (in.right.end(), song.right.begin() + breakAt, song.right.end());
        return in;
    }

    int wholeHops (double seconds)      { return at (seconds) / 512 * 512; }
}

// P49. The song goes on after a break of any length, filled with nothing, with the room's tail,
// with the recording's noise or with a hiss in the middle that swells: it is repaired from its first
// sample.
PROREF_TEST (phaseAlignGoesOnAfterABreak)
{
    enum class Fill { nothing, tail, noise, middle };
    struct Case { std::uint32_t seed; Fault fault; double gap; Fill fill; double noiseDb; float amount; };
    const std::array<Case, 11> cases {{ { 2, Fault::whole, 1.0, Fill::nothing, 0.0, 0.7f }, { 4, Fault::whole, 8.0, Fill::noise, -30.0, 1.0f }, { 3, Fault::whole, 1.5, Fill::noise, -26.0, 0.7f },
                                       { 2, Fault::lowEnd, 30.0, Fill::nothing, 0.0, 0.7f }, { 5, Fault::lowEnd, 2.0, Fill::tail, 0.0, 1.0f }, { 4, Fault::lowEnd, 4.0, Fill::noise, -40.0, 0.7f },
                                       { 2, Fault::band, 4.0, Fill::nothing, 0.0, 0.7f }, { 1, Fault::band, 0.3, Fill::noise, -60.0, 1.0f },
                                       { 2, Fault::whole, 0.5, Fill::middle, -38.0, 0.7f }, { 3, Fault::whole, 6.0, Fill::middle, -30.0, 1.0f }, { 4, Fault::band, 3.0, Fill::middle, -36.0, 0.7f } }};

    for (const auto& c : cases)
    {
        auto song = faultySong (c.seed, c.fault);
        const auto length = wholeHops (c.gap);
        auto gap = phaselab::silence (length);

        if (c.fill == Fill::tail)
        {
            const std::vector<float> last (song.left.begin() + breakAt - at (3.0), song.left.begin() + breakAt);
            const auto room = phaselab::reverbOf (last, rate, 1.6, 31);

            for (int i = 0; i < length && at (3.0) + i < room.size(); ++i)
            {
                gap.left[static_cast<size_t> (i)] = 0.2f * room.left[static_cast<size_t> (at (3.0) + i)];
                gap.right[static_cast<size_t> (i)] = 0.2f * room.right[static_cast<size_t> (at (3.0) + i)];
            }
        }

        if (c.fill == Fill::noise || c.fill == Fill::middle)
        {
            auto noise = phaselab::noisePair (rate, 40.0, 66, true, 1.0);

            if (c.fill == Fill::middle)
                noise.right = noise.left;

            signals::scale (noise, std::pow (10.0, c.noiseDb / 20.0) * std::sqrt (phaselab::power (song.left, 0, song.size()) / phaselab::power (noise.left, 0, noise.size())));

            for (int i = 0; i < length; ++i)
            {
                gap.left[static_cast<size_t> (i)] = noise.left[static_cast<size_t> (at (24.0) + i)];
                gap.right[static_cast<size_t> (i)] = noise.right[static_cast<size_t> (at (24.0) + i)];

                if (c.fill == Fill::middle)
                {
                    const auto swell = static_cast<float> (std::pow (10.0, 1.2 * (static_cast<double> (i) / length - 1.0)));
                    gap.left[static_cast<size_t> (i)] *= swell;
                    gap.right[static_cast<size_t> (i)] *= swell;
                }
            }

            noise.left.resize (song.left.size());
            noise.right.resize (song.right.size());
            phaselab::add (song, noise);
        }

        const auto worst = furthest (through (withBreak (song, gap), c.amount).out, breakAt + length, through (song, c.amount).out, phaselab::mixOf (songOf (c.seed)), breakAt, 7.0);
        std::printf ("    song %d, %s, %.1f s of %s, Amount %.0f %%: the mono sum at worst %+.2f dB from the song's without a break, under 120 Hz %+.2f dB\n",
                     static_cast<int> (c.seed), nameOf (c.fault), c.gap, c.fill == Fill::nothing ? "nothing" : (c.fill == Fill::tail ? "a tail" : (c.fill == Fill::noise ? "noise" : "a hiss that swells")),
                     100.0 * static_cast<double> (c.amount), worst.whole, worst.low);
        CHECK_LESS (std::abs (worst.whole), 0.5);
        CHECK_LESS (std::abs (worst.low), 0.5);
    }
}

// P50. One sound part goes on alone for eight seconds, or the song is turned down for as long: the
// others come back repaired.
PROREF_TEST (phaseAlignGoesOnAfterAThinPart)
{
    struct Case { std::uint32_t seed; Fault fault; double gain; float amount; };       // a gain of 0: the voice alone; under it: the guitar
    const std::array<Case, 8> cases {{ { 2, Fault::whole, 0.1, 1.0f }, { 1, Fault::whole, 0.0, 0.7f }, { 4, Fault::lowEnd, 0.01, 0.7f }, { 10, Fault::lowEnd, 0.01, 1.0f },
                                       { 1, Fault::lowEnd, 0.0, 1.0f }, { 9, Fault::lowEnd, -1.0, 0.7f }, { 4, Fault::band, 0.01, 0.7f }, { 14, Fault::band, 0.01, 0.7f } }};

    for (const auto& c : cases)
    {
        const auto song = faultySong (c.seed, c.fault);
        const auto length = wholeHops (8.0);
        auto gap = phaselab::silence (length);

        for (int i = 0; i < length; ++i)
        {
            const auto& from = c.gain < 0.0 ? songOf (c.seed).guitar : song;
            const auto gain = c.gain < 0.0 ? 1.0f : static_cast<float> (c.gain);
            gap.left[static_cast<size_t> (i)] = gain * from.left[static_cast<size_t> (breakAt - length + i)];
            gap.right[static_cast<size_t> (i)] = gain * from.right[static_cast<size_t> (breakAt - length + i)];
        }

        if (phaselab::exactly (static_cast<float> (c.gain), 0.0f))
        {
            const auto& voice = songOf (c.seed).voice;
            const std::vector<float> stretch (voice.begin() + at (4.0), voice.begin() + at (4.0) + length);
            phaselab::add (gap, phaselab::fromMono (stretch, 0.7, c.fault == Fault::whole ? -0.7 : 0.7));
        }

        const auto run = through (withBreak (song, gap), c.amount);
        const auto worst = furthest (run.out, breakAt + length, through (song, c.amount).out, phaselab::mixOf (songOf (c.seed)), breakAt, 7.0);
        const auto start = static_cast<double> (breakAt) / rate;
        const auto inThePart = run.decisionsPerSecond (start + 1.0, start + 8.0);
        std::printf ("    song %d, %s, 8 s of %s x%.2f, Amount %.0f %%: the mono sum at worst %+.2f dB, under 120 Hz %+.2f dB, %.2f decisions a second in the thin part\n", static_cast<int> (c.seed), nameOf (c.fault),
                     c.gain < 0.0 ? "its guitar" : (c.gain > 0.0 ? "the song" : "its voice"), c.gain > 0.0 ? c.gain : 1.0, 100.0 * static_cast<double> (c.amount), worst.whole, worst.low, inThePart);
        CHECK_LESS (std::abs (worst.whole), 0.5);
        CHECK_LESS (std::abs (worst.low), 0.5);
        CHECK_LESS (inThePart, 0.7);
    }
}

// P51. reset() and prepare() keep what was decided, and a new module that is given it goes on as
// the first would.
PROREF_TEST (phaseAlignRemembers)
{
    // Every number that is handed over comes back.
    PhaseMemory given;
    given.level = 0.25f;
    given.low = 0.9f;
    given.lowAngle = -2.0f;

    for (size_t b = 2; b < given.ranges.size(); ++b)
        given.ranges[b] = 0.5f + 0.03125f * static_cast<float> (b);

    PhaseAlign fresh;
    fresh.prepare (rate, 512);
    fresh.setOn (true);
    fresh.setAmount (0.7f);
    fresh.recall (given);
    const auto returned = fresh.memory();
    CHECK (phaselab::exactly (returned.level, given.level) && phaselab::exactly (returned.low, given.low) && phaselab::exactly (returned.lowAngle, given.lowAngle));

    for (size_t b = 2; b < given.ranges.size(); ++b)
        CHECK_MSG (phaselab::exactly (returned.ranges[b], given.ranges[b]), "range " << b << ": " << returned.ranges[b] << " for " << given.ranges[b]);

    for (const auto fault : { Fault::whole, Fault::lowEnd, Fault::band })
    {
        const auto song = faultySong (4, fault);
        const auto steady = through (song, 0.7f).out;

        for (int way = 0; way < 4; ++way)
        {
            PhaseAlign module, other;
            module.prepare (rate, 512);
            module.setOn (true);
            module.setAmount (0.7f);
            auto first = song;
            module.process (first.left.data(), first.right.data(), breakAt);

            const auto memory = module.memory();
            auto* use = &module;

            if (way == 0)
                module.reset();
            else if (way == 1)
                module.prepare (rate, 64);
            else
            {
                other.prepare (rate, 512);
                other.setOn (true);
                other.setAmount (0.7f);
                other.recall (memory);
                use = &other;
            }

            const auto kept = use->memory();
            CHECK_GREATER (static_cast<double> (memory.level), 0.0);
            CHECK (phaselab::exactly (kept.level, memory.level) && phaselab::exactly (kept.whole, memory.whole) && phaselab::exactly (kept.low, memory.low));
            CHECK (fault != Fault::lowEnd || (memory.low > 0.5f && phaselab::exactly (kept.lowAngle, memory.lowAngle)));
            CHECK (fault != Fault::band || (memory.ranges[2] > 0.5f && phaselab::exactly (kept.ranges[2], memory.ranges[2])));
            CHECK ((memory.whole > 0.5f) == (fault == Fault::whole));

            // The fourth waits for two seconds before the music starts.
            Stereo rest = phaselab::silence (way == 3 ? wholeHops (2.0) : 0);
            const auto before = rest.size();
            Stereo music;
            music.left.assign (song.left.begin() + breakAt, song.left.end());
            music.right.assign (song.right.begin() + breakAt, song.right.end());
            rest.append (music);

            const auto worst = furthest (phaselab::play (*use, rest), before, steady, phaselab::mixOf (songOf (4)), breakAt, 7.0);
            const char* const names[] = { "reset()", "prepare()", "recall()", "recall() and a rest" };
            std::printf ("    %s, %s: the mono sum at worst %+.2f dB from the song's that went on, under 120 Hz %+.2f dB\n", nameOf (fault), names[way], worst.whole, worst.low);
            CHECK_LESS (std::abs (worst.whole), 0.5);
            CHECK_LESS (std::abs (worst.low), 0.5);
        }
    }
}

// P52. An empty memory, and one with a number in it that cannot be, is none: the module does what a
// new one does, bit for bit.
PROREF_TEST (phaseAlignTakesNoImpossibleMemory)
{
    const auto in = firstSeconds (faultySong (4, Fault::lowEnd), 6.0);
    const auto fresh = through (in).out;
    const auto infinite = std::numeric_limits<float>::infinity(), none = std::numeric_limits<float>::quiet_NaN();
    std::vector<PhaseMemory> memories (1);

    for (float wrong : { none, infinite, -infinite, -1.0f, 1.5f })
    {
        PhaseMemory m;
        m.level = 0.1f;
        m.whole = wrong;
        memories.push_back (m);
        m.whole = 0.0f;
        m.low = wrong;
        m.lowAngle = 3.0f;
        memories.push_back (m);
        m.low = 0.0f;
        m.ranges.fill (wrong);
        memories.push_back (m);
    }

    for (float angle : { none, infinite, 7.0f, -7.0f, 0.0f })
    {
        PhaseMemory m;
        m.level = 0.1f;
        m.low = 0.9f;
        m.lowAngle = angle;
        memories.push_back (m);
    }

    for (float level : { none, infinite, -1.0f })
    {
        PhaseMemory m;
        m.level = level;
        m.whole = 0.9f;
        memories.push_back (m);
    }

    for (size_t n = 0; n < memories.size(); ++n)
    {
        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (1.0f);
        module.recall (memories[n]);
        CHECK_MSG (phaselab::exactly (module.memory().level, 0.0f), "memory " << n << ": something was kept");
        CHECK_MSG (phaselab::sameBits (phaselab::play (module, in), fresh, 0, in.size()), "memory " << n << ": not what a new module gives");
    }
}

// P53. What was decided no longer fits: after a rest of a second or more, or given to a new module,
// sound music is the input from 0.1 s after its first sample, after a shorter rest from 0.3 s; no
// 20 ms of it are off by more than 3 dB.
PROREF_TEST (phaseAlignDropsWhatNoLongerFits)
{
    struct Case { Fault fault; double rest, gain; float amount; bool wide; };          // a rest under 0: recalled by a new module
    const std::array<Case, 9> cases {{ { Fault::whole, 1.0, 1.0, 0.7f, false }, { Fault::whole, 8.0, 0.0158, 1.0f, false }, { Fault::whole, -1.0, 1.0, 1.0f, false },
                                       { Fault::whole, 0.4, 0.1, 0.7f, false }, { Fault::lowEnd, 2.0, 1.0, 1.0f, false }, { Fault::lowEnd, -1.0, 1.0, 0.7f, false },
                                       { Fault::band, 1.0, 1.0, 1.0f, false }, { Fault::lowEnd, 2.0, 1.0, 1.0f, true }, { Fault::band, 1.0, 1.0, 0.7f, true } }};
    auto veiled = wideBed (9.0);
    phaselab::add (veiled, phaselab::fromMono (phaselab::voice (rate, 9.0, 17)), 0.5);

    // A song, and a voice in wide parts, both from their fourth second.
    std::array<Stereo, 2> pieces { phaselab::mixOf (songOf (5)), veiled };

    for (auto& piece : pieces)
        piece = { { piece.left.begin() + at (3.3), piece.left.begin() + at (9.0) }, { piece.right.begin() + at (3.3), piece.right.begin() + at (9.0) } };

    for (const auto& c : cases)
    {
        const auto& music = pieces[c.wide ? 1 : 0];
        auto in = firstSeconds (faultySong (2, c.fault), 12.0);
        const auto fault = in.size();
        in.append (phaselab::silence (at (std::max (0.0, c.rest))));
        const auto start = in.size();
        in.append (phaselab::scaled (music, c.gain));
        Stereo out;

        if (c.rest < 0.0)
        {
            PhaseAlign first, second;

            for (auto* module : { &first, &second })
            {
                module->prepare (rate, 512);
                module->setOn (true);
                module->setAmount (c.amount);
            }

            out = phaselab::play (first, firstSeconds (in, fault / rate));
            second.recall (first.memory());
            out.append (phaselab::play (second, music));
        }
        else
            out = through (in, c.amount).out;

        const auto last = (phaselab::lastDifference (out.right, in.right) - start) / rate;
        const auto level = phaselab::levelInWindows (out.right, in.right, rate, start / rate, start / rate + 1.0);
        std::printf ("    %s, %s %.1f s, %s at %.0f dB, Amount %.0f %%: the last sample changed at %.3f s; right level in the first second %+.2f to %+.2f dB\n", nameOf (c.fault),
                     c.rest < 0.0 ? "recalled," : "after", std::max (0.0, c.rest), c.wide ? "a voice in wide parts" : "a sound song", 20.0 * std::log10 (c.gain), 100.0 * static_cast<double> (c.amount), std::max (0.0, last), level.first, level.second);
        CHECK_LESS (last, c.rest > 0.0 && c.rest < 1.0 ? 0.3 : 0.1);
        CHECK_GREATER (level.first, -3.0);
        CHECK_LESS (level.second, 3.0);
    }

    // Nor does it come back later: one low note upside down, four seconds on, is as it came.
    for (float amount : { 0.7f, 1.0f })
    {
        auto in = firstSeconds (faultySong (2, Fault::lowEnd), 12.0);
        in.append (phaselab::silence (at (2.0)));
        const auto start = in.size();
        in.append (pieces[0]);

        for (int i = 0; i < at (0.3); ++i)
        {
            const auto note = static_cast<float> (0.6 * std::sin (2.0 * signals::pi * 60.0 * i / rate) * std::sin (signals::pi * i / at (0.3)));
            in.left[static_cast<size_t> (start + at (4.0) + i)] += note;
            in.right[static_cast<size_t> (start + at (4.0) + i)] -= note;
        }

        const auto last = (phaselab::lastDifference (through (in, amount).out.right, in.right) - start) / rate;
        std::printf ("    low end, and one low note upside down after 4 s, Amount %.0f %%: the last sample changed at %.3f s\n", 100.0 * static_cast<double> (amount), std::max (0.0, last));
        CHECK_LESS (last, 0.1);
    }
}

//==============================================================================
// P54 to P58: the low end is one thing with one angle.

namespace
{
    /** The low end of a song at fault by `degrees`: its bass, its kick, or both. */
    struct LowFault
    {
        Stereo in, sound;
        Stereo kick;                    // as it is in `in`
        std::vector<double> hits;
    };

    LowFault lowFault (std::uint32_t seed, double degrees, bool kickToo, double kickGain = 0.8, double sampleRate = rate)
    {
        auto song = std::abs (sampleRate - rate) < 1.0 ? songOf (seed) : phaselab::song (sampleRate, 20.0, seed);
        const auto bass = phaselab::fromMono (song.bass), kick = phaselab::fromMono (song.kick, kickGain, kickGain);
        std::fill (song.bass.begin(), song.bass.end(), 0.0f);
        std::fill (song.kick.begin(), song.kick.end(), 0.0f);

        LowFault f;
        f.hits = song.kickTimes;
        f.in = f.sound = phaselab::mixOf (song);
        phaselab::add (f.sound, bass);
        phaselab::add (f.sound, kick);
        f.kick = kickToo ? phaselab::rightTurned (kick, degrees) : kick;
        phaselab::add (f.in, phaselab::rightTurned (bass, degrees));
        phaselab::add (f.in, f.kick);
        return f;
    }

    /** The power of a signal's mono sum under 120 Hz from `a` to `b`, in dB. */
    double lowMono (const Stereo& s, double sampleRate, double a, double b)
    {
        return phaselab::db (phaselab::power (phaselab::lowPassed (phaselab::monoOf (s), sampleRate, 120.0), at (a, sampleRate), at (b, sampleRate)));
    }

    /** In third octaves from 63 to 400 Hz: how far the right channel's level is from the input's, and the least the mono sum gains. */
    std::pair<double, double> thirdOctaves (const Stereo& out, const Stereo& in, double sampleRate, double a, double b)
    {
        int n = 1024;

        while (n < at (b - a, sampleRate))
            n *= 2;

        RealFft fft (n);
        const auto spectrum = [&] (const std::vector<float>& v)
        {
            std::vector<float> x (static_cast<size_t> (n), 0.0f), power (static_cast<size_t> (n / 2 + 1));
            std::copy (v.begin() + at (a, sampleRate), v.begin() + at (b, sampleRate), x.begin());
            fft.power (x.data(), power.data());
            return power;
        };

        const std::array<std::vector<float>, 4> spectra { spectrum (out.right), spectrum (in.right), spectrum (phaselab::monoOf (out)), spectrum (phaselab::monoOf (in)) };
        std::pair<double, double> result { 0.0, 100.0 };

        for (double centre = 63.0; centre < 410.0; centre *= 1.25992104989)
        {
            std::array<double, 4> sums {};

            for (size_t s = 0; s < 4; ++s)
                for (auto k = static_cast<size_t> (centre / 1.12246 * n / sampleRate); k < static_cast<size_t> (centre * 1.12246 * n / sampleRate); ++k)
                    sums[s] += static_cast<double> (spectra[s][k]);

            result.first = std::max (result.first, std::abs (phaselab::db (sums[0] / sums[1])));
            result.second = std::min (result.second, phaselab::db (sums[2] / sums[3]));
        }

        return result;
    }
}

// P54. A bass and its kick that stand at any angle are turned back by it: the mono sum under 120 Hz
// is within half a decibel of the sound song's, the hits come through whole, and the seam to what
// lies over it has no notch and no bump.
PROREF_TEST (phaseAlignTurnsALowEndByItsAngle)
{
    struct Case { std::uint32_t seed; double degrees; float amount; double sampleRate; };
    const std::array<Case, 6> cases {{ { 2, 105.0, 0.7f, rate }, { 4, 90.0, 1.0f, rate }, { 5, -150.0, 1.0f, rate }, { 4, 180.0, 0.7f, rate }, { 2, -120.0, 0.7f, 44100.0 }, { 5, 135.0, 1.0f, 96000.0 } }};

    for (const auto& c : cases)
    {
        const auto f = lowFault (c.seed, c.degrees, true, 0.8, c.sampleRate);
        const auto run = through (f.in, c.amount, true, c.sampleRate);
        const auto sound = lowMono (f.sound, c.sampleRate, 6.0, 19.0), before = lowMono (f.in, c.sampleRate, 6.0, 19.0) - sound, after = lowMono (run.out, c.sampleRate, 6.0, 19.0) - sound;
        const auto thirds = thirdOctaves (run.out, f.in, c.sampleRate, 6.0, 19.0);
        std::printf ("    song %d at %.1f kHz, %+.0f degrees, Amount %.0f %%: mono under 120 Hz %.2f -> %.2f dB; third octaves: right level off by %.2f dB, mono at least %+.2f dB\n",
                     static_cast<int> (c.seed), c.sampleRate / 1000.0, c.degrees, 100.0 * static_cast<double> (c.amount), before, after, thirds.first, thirds.second);
        CHECK (! run.whole);
        CHECK_GREATER (after, -0.2);
        CHECK_LESS (thirds.first, 0.5);
        CHECK_GREATER (thirds.second, -0.3);
    }
}

// P55. A sound kick over a bass at fault keeps its punch: it is let through as it came, and the bass
// is turned between the hits. Under a kick as loud as the bass less is won, and nothing is lost.
PROREF_TEST (phaseAlignKeepsTheKickOverATurnedBass)
{
    struct Case { std::uint32_t seed; double degrees, kick; float amount; double least; };
    const std::array<Case, 6> cases {{ { 2, 150.0, 0.32, 0.7f, -1.2 }, { 4, 120.0, 0.32, 1.0f, -1.0 }, { 4, -135.0, 0.32, 0.7f, -1.2 },
                                       { 2, 180.0, 0.8, 1.0f, -1.3 }, { 4, 150.0, 0.8, 0.7f, -0.9 }, { 5, 180.0, 0.8, 0.7f, -1.8 } }};

    for (const auto& c : cases)
    {
        const auto f = lowFault (c.seed, c.degrees, false, c.kick);
        PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (c.amount);
        const auto passed = phaselab::playWithPart (module, f.in, f.kick.right, rate);
        const auto sound = lowMono (f.sound, rate, 6.0, 19.0), before = lowMono (f.in, rate, 6.0, 19.0) - sound, after = lowMono (passed.out, rate, 6.0, 19.0) - sound;

        // The kick by itself, its channels added: its first 50 ms against the sound kick's.
        auto kick = f.kick;
        kick.right = passed.part;
        const auto is = phaselab::lowPassed (phaselab::monoOf (kick), rate, 120.0), was = phaselab::lowPassed (phaselab::monoOf (f.kick), rate, 120.0);
        double own = 0.0, full = 0.0;

        for (double t : f.hits)
            if (t > 6.0 && t < 18.8)
            {
                own += phaselab::power (is, at (t), at (t + 0.05));
                full += phaselab::power (was, at (t), at (t + 0.05));
            }

        std::printf ("    song %d, bass %+.0f degrees, kick x%.2f, Amount %.0f %%: mono under 120 Hz %.2f -> %.2f dB; the kick's own first 50 ms %+.2f dB\n",
                     static_cast<int> (c.seed), c.degrees, c.kick, 100.0 * static_cast<double> (c.amount), before, after, phaselab::db (own / full));
        CHECK_GREATER (after, c.least);
        CHECK_GREATER (after - before, 0.0);
        CHECK_GREATER (phaselab::db (own / full), -0.3);
    }
}

// P56. A low end whose fault begins and ends while the music runs: taken within six seconds, let go
// within two, and its mono sum is never lower than the input's.
PROREF_TEST (phaseAlignFollowsALowEndsFault)
{
    for (double degrees : { 180.0, -120.0 })
        for (float amount : { 1.0f, 0.7f })
        {
            const auto f = lowFault (4, degrees, true);
            auto in = f.sound;

            for (int i = at (4.0); i < at (13.0); ++i)
            {
                const auto edge = static_cast<float> (std::min (1.0, std::min (i - at (4.0), at (13.0) - i) / 480.0));
                in.right[static_cast<size_t> (i)] += edge * (f.in.right[static_cast<size_t> (i)] - f.sound.right[static_cast<size_t> (i)]);
            }

            const auto run = through (in, amount);
            const auto sound = phaselab::lowPassed (phaselab::monoOf (f.sound), rate, 120.0), out = phaselab::lowPassed (phaselab::monoOf (run.out), rate, 120.0), came = phaselab::lowPassed (phaselab::monoOf (in), rate, 120.0);
            double taken = -1.0, least = 0.0;

            for (double t = 4.0; t < 12.0 && taken < 0.0; t += 0.1)
                if (phaselab::levelChange (out, sound, at (t), at (t + 1.0)) > -0.5)
                    taken = t - 4.0;

            for (double t = 4.0; t < 19.0; t += 0.25)
                least = std::min (least, phaselab::levelChange (out, came, at (t), at (t + 0.5)));

            const auto last = phaselab::lastDifference (run.out.right, in.right) / rate - 13.0;
            std::printf ("    %+.0f degrees from 4 to 13 s, Amount %.0f %%: repaired after %.1f s, the last change %.2f s after its end; the mono sum in half seconds at worst %+.2f dB from the input's\n",
                         degrees, 100.0 * static_cast<double> (amount), taken, last, least);
            CHECK_MSG (phaselab::sameBits (run.out, in, 0, at (4.0)), "changed before the fault began");
            CHECK_GREATER (taken, 0.0);
            CHECK_LESS (taken, 4.0);
            CHECK_LESS (last, 1.5);
            CHECK_GREATER (least, -0.5);
        }
}

// P57. Sound low ends of every kind are the input, bit for bit: kicks at three tempi, with and
// without a bass; long gliding kicks; a sub under a middle bass that leans left; a bass spread by
// a chorus; two basses that share nothing.
PROREF_TEST (phaseAlignLeavesASoundLowEndAlone)
{
    static constexpr double seconds = 14.0;
    const auto count = at (seconds);
    const auto line = [] (double pitch, double length, int harmonics) { return phaselab::melody (rate, seconds, { 55.0 * pitch, 49.0 * pitch, 65.4 * pitch, 41.2 * pitch }, length, harmonics, 0.3, 1.1); };

    const auto check = [] (const char* name, const Stereo& in)
    {
        for (float amount : { 1.0f, 0.7f })
            checkUntouched (name, in, through (in, amount));
    };

    for (double beats : { 60.0, 120.0, 180.0 })
    {
        phaselab::Rng rng (9);
        auto kicks = phaselab::silence (count);

        for (double t = 0.1; t < seconds - 0.6; t += 60.0 / beats)
            phaselab::addHit (kicks, rate, t, phaselab::Hit::kick, 0.6, rng);

        check ("kicks", kicks);
        phaselab::add (kicks, phaselab::fromMono (line (1.0, 90.0 / beats, 6)));
        check ("kicks and a bass", kicks);
    }

    {
        std::vector<float> glides (static_cast<size_t> (count), 0.0f);

        for (double t = 0.2; t < seconds - 1.5; t += 1.5)
        {
            double phase = 0.0;

            for (int i = 0; i < at (1.4); ++i)
            {
                const auto u = i / rate;
                phase += 2.0 * phaselab::pi * (41.2 + 68.8 * std::exp (-u / 0.4)) / rate;
                glides[static_cast<size_t> (at (t) + i)] = static_cast<float> (0.5 * std::exp (-u / 0.7) * std::min (1.0, u / 0.002) * std::sin (phase));
            }
        }

        check ("long gliding kicks", phaselab::fromMono (glides));
    }

    {
        auto in = phaselab::fromMono (line (1.0, 0.9, 1));
        phaselab::add (in, phaselab::fromMono (line (2.0, 0.45, 8)), 0.55, 0.35);
        check ("a sub under a middle bass", in);
    }

    for (double sweeps : { 0.3, 0.8 })
    {
        const auto bass = line (1.0, 0.8, 6);
        auto in = phaselab::fromMono (bass, 0.7, 0.7);

        for (int i = 2000; i < count; ++i)
            for (int channel = 0; channel < 2; ++channel)
            {
                const auto delay = 480.0 + 240.0 * std::sin (2.0 * phaselab::pi * sweeps * i / rate + channel * phaselab::pi / 2.0);
                const auto whole = static_cast<int> (delay);
                const auto part = static_cast<float> (delay - whole);
                (channel == 0 ? in.left : in.right)[static_cast<size_t> (i)] += 0.5f * ((1.0f - part) * bass[static_cast<size_t> (i - whole)] + part * bass[static_cast<size_t> (i - whole - 1)]);
            }

        check ("a bass with a chorus", in);
    }

    {
        auto in = phaselab::fromMono (line (1.0, 0.8, 6), 1.0, 0.0);
        phaselab::add (in, phaselab::fromMono (line (1.335, 0.6, 6), 0.0, 1.0));
        check ("two basses", in);
    }
}

// P58. An angle that goes round, once in ten seconds, is not a low end's angle: it is left as it
// came. Once in three minutes it is one: it is followed, and the channels stay together.
PROREF_TEST (phaseAlignFollowsASlowAngleOnly)
{
    constexpr double seconds = 30.0, hz = 55.0;

    for (double round : { 10.0, 180.0 })
    {
        auto in = phaselab::fromMono (phaselab::tone (rate, seconds, 900.0, 0.1));
        phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, hz, 0.3), 1.0, 0.0));
        phaselab::add (in, phaselab::fromMono (phaselab::tone (rate, seconds, hz + 1.0 / round, 0.3, 2.0 * phaselab::pi * 100.0 / 360.0), 0.0, 1.0));
        const auto run = through (in);

        if (round < 60.0)
        {
            checkUntouched ("an angle that goes round once in 10 s", in, run);
            continue;
        }

        double least = 1.0;

        for (double t = 6.0; t < seconds - 1.0; t += 0.5)
            least = std::min (least, phaselab::correlation (run.out, at (t), at (t + 0.5)));

        std::printf ("    from 100 to 160 degrees in 30 s: from 6 s the channels' correlation is %.4f or more\n", least);
        CHECK (run.corrected);
        CHECK_GREATER (least, 0.98);
    }
}

//==============================================================================
// P59. A turn that is not the same at every frequency spreads a hit over time, and what comes before
// it is heard. In the 20 ms before a hit the right channel is no more than 3 dB louder than it came,
// or at least 24 dB under the hit: on drums upside down in one range, and as a whole, and on hits
// over a bass at fault.
PROREF_TEST (phaseAlignHidesWhatComesBeforeAHit)
{
    struct Case { const char* name; Stereo in; std::vector<double> hits; };
    std::vector<Case> cases;

    for (std::uint32_t seed : { 2u, 5u })
    {
        const auto& song = songOf (seed);
        auto drums = phaselab::fromMono (song.kick, 0.8, 0.8);
        phaselab::add (drums, song.snare);
        phaselab::add (drums, song.hats);
        auto hits = song.kickTimes;
        hits.insert (hits.end(), song.snareTimes.begin(), song.snareTimes.end());
        cases.push_back ({ "drums upside down", phaselab::rightInverted (drums), hits });

        for (double from : { 125.0, 500.0 })
        {
            auto in = drums;
            const auto band = phaselab::lowPassed (phaselab::highPassed (in.right, rate, from), rate, 4.0 * from);

            for (size_t i = 0; i < band.size(); ++i)
                in.right[i] -= 2.0f * band[i];

            cases.push_back ({ from < 200.0 ? "drums, 125 to 500 Hz upside down" : "drums, 500 to 2000 Hz upside down", in, hits });
        }
    }

    const auto mix = phaselab::mixParts (rate, 16.0);
    cases.push_back ({ "a mix whose bass is upside down", phaselab::mixDown (mix, -1.0), mix.hits });

    // The loudest 5 ms.
    const auto loudest = [] (const std::vector<float>& v, double from, double to)
    {
        double most = 1.0e-20;

        for (int i = at (from); i + 240 <= at (to); i += 48)
            most = std::max (most, phaselab::power (v, i, i + 240) / 240.0);

        return phaselab::db (most);
    };

    for (const auto& c : cases)
        for (float amount : { 1.0f, 0.7f })
        {
            const auto run = through (c.in, amount);
            double worst = -100.0;
            int hits = 0;

            for (double t : c.hits)
                if (t > 5.0 && t < c.in.size() / rate - 0.5)
                {
                    const auto after = loudest (run.out.right, t - 0.0205, t - 0.0005);
                    worst = std::max (worst, std::min (after - loudest (c.in.right, t - 0.0205, t - 0.0005) - 3.0, after - loudest (c.in.right, t, t + 0.03) + 24.0));
                    ++hits;
                }

            std::printf ("    %s, Amount %.0f %%: %d hits, at worst %.1f dB inside the pass\n", c.name, 100.0 * static_cast<double> (amount), hits, -worst);
            CHECK (run.corrected);
            CHECK_GREATER (hits, 15);
            CHECK_LESS (worst, -1.2);
        }
}

// P60. A voice over a wide bed, upside down: some of its ranges are only half at fault, and a hit in
// them comes more than once a second. They are left alone, not turned and let go at every hit.
PROREF_TEST (phaseAlignDoesNotWaverUnderAVoice)
{
    auto in = wideBed (24.0);
    phaselab::add (in, phaselab::fromMono (phaselab::voice (rate, 24.0, 17)), 1.4);
    const auto run = through (phaselab::rightInverted (in));
    const auto often = run.decisionsPerSecond (4.0, 24.0);
    std::printf ("    %.2f decisions a second\n", often);
    CHECK (run.corrected);
    CHECK_LESS (often, 1.6);
}

// P61. Two seconds of a song, played again and again, after a break with a hiss in the middle, and
// given to a new module: each pass begins with a sound kick, and a bass at an angle is still turned
// back in it, to 1.4 dB of the song that runs on.
PROREF_TEST (phaseAlignRemembersABassUnderAKick)
{
    struct Case { std::uint32_t seed; double degrees, kick; float amount; };
    const std::array<Case, 4> cases {{ { 2, 135.0, 0.4, 1.0f }, { 4, -130.0, 0.4, 0.7f }, { 5, 125.0, 0.4, 0.7f }, { 5, -150.0, 0.8, 1.0f } }};

    for (const auto& c : cases)
    {
        const auto f = lowFault (c.seed, c.degrees, false, c.kick);
        const auto steady = through (f.in, c.amount).out;
        const auto from = at (*std::find_if (f.hits.begin(), f.hits.end(), [] (double t) { return t > 13.0; }));
        Stereo loop;
        loop.left.assign (f.in.left.begin() + from, f.in.left.begin() + from + at (2.0));
        loop.right.assign (f.in.right.begin() + from, f.in.right.begin() + from + at (2.0));

        PhaseAlign module, other;

        for (auto* m : { &module, &other })
        {
            m->prepare (rate, 512);
            m->setOn (true);
            m->setAmount (c.amount);
        }

        auto first = f.in;
        module.process (first.left.data(), first.right.data(), from);
        double worst = 0.0;

        for (int pass = 0; pass < 6; ++pass)
        {
            auto in = phaselab::silence (pass == 3 ? wholeHops (3.0) : 0);
            const auto start = in.size();

            if (pass == 3)
            {
                auto hiss = phaselab::noisePair (rate, 3.0, 66, true, 0.004);
                hiss.left.resize (in.left.size());
                phaselab::add (in, phaselab::fromMono (hiss.left));
            }
            else if (pass == 5)
                other.recall (module.memory());
            else
                module.reset();

            in.append (loop);
            worst = std::min (worst, furthest (phaselab::play (pass == 5 ? other : module, in), start, steady, f.sound, from, 2.0).low);
        }

        std::printf ("    song %d, bass %+.0f degrees, kick x%.1f, Amount %.0f %%: the mono sum under 120 Hz in a tenth of a second at worst %+.2f dB from the song's that runs on\n",
                     static_cast<int> (c.seed), c.degrees, c.kick, 100.0 * static_cast<double> (c.amount), worst);
        CHECK_GREATER (worst, -1.4);
    }
}

// P62. A bass late in one channel has another angle at each note. Where a turn is let go, the kick and
// the next note are not turned on its way back: under 120 Hz no hit's mono sum is half a decibel under
// the input's.
PROREF_TEST (phaseAlignLetsGoUnderAKick)
{
    struct Case { std::uint32_t seed; double milliseconds, noteSeconds; float amount; };
    const std::array<Case, 4> cases {{ { 2, 6.0, 2.5, 1.0f }, { 2, 7.0, 2.5, 0.7f }, { 2, 6.0, 2.0, 1.0f }, { 5, 6.0, 2.5, 1.0f } }};

    for (const auto& c : cases)
    {
        auto song = songOf (c.seed);
        const auto bass = phaselab::melody (rate, 20.0, { 41.2, 65.41, 49.0, 36.71, 61.74, 73.42, 46.25, 55.0 }, c.noteSeconds, 5, 0.3, 1.3);
        std::fill (song.bass.begin(), song.bass.end(), 0.0f);
        auto in = phaselab::mixOf (song);
        const auto late = static_cast<size_t> (at (0.001 * c.milliseconds));

        for (size_t i = 0; i < bass.size(); ++i)
        {
            in.left[i] += bass[i];
            in.right[i] += i >= late ? bass[i - late] : 0.0f;
        }

        const auto run = through (in, c.amount);
        const auto out = phaselab::lowPassed (phaselab::monoOf (run.out), rate, 120.0), came = phaselab::lowPassed (phaselab::monoOf (in), rate, 120.0);
        double hit = 0.0, second = 0.0;

        for (double t : song.kickTimes)
            if (t < 18.9)
            {
                hit = std::min (hit, phaselab::levelChange (out, came, at (t), at (t + 0.05)));
                second = std::min (second, phaselab::levelChange (out, came, at (t), at (t + 1.0)));
            }

        std::printf ("    song %d, a bass %.0f ms late, notes of %.1f s, Amount %.0f %%: a hit's first 50 ms at worst %+.2f dB, the second from it %+.2f dB\n",
                     static_cast<int> (c.seed), c.milliseconds, c.noteSeconds, 100.0 * static_cast<double> (c.amount), hit, second);
        CHECK_GREATER (hit, -0.5);
        CHECK_GREATER (second, -0.2);
    }
}
