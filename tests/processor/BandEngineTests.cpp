// The four bands after the EQ and the gains they are given, played by the engine from programs
// made by hand: what leaves is my signal until there is a program, the engine plays a program the
// way the solver played it, it is as late as the Latency Mode says and no later, and nothing it is
// told to do can be heard as a click (docs/BUILD_PLAN.md, 2.7, 5.1, 5.5).
//
// And each band's side gain, the stereo match's half of a program. In the cases below it leaves
// what left and right share alone but for rounding, at rest it leaves every bit alone, and where
// it comes, goes or moves a note steps a few parts in a thousand further than it does at rest at
// the furthest, the engine's own fade in Low latency aside (docs/BUILD_PLAN.md, 2.8). (While a
// stereo match is heard in Mastering the dynamics go and come by another fade than without one:
// what left plus right does in those 30 ms is in sideGainLeavesTheMonoSumAlone.)

#include "Allocations.h"
#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "dsp/Measure.h"
#include "dsp/Signals.h"
#include "dsp/Width.h"
#include "processor/PlugIn.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "engine/BandEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using namespace proref;
using namespace plugin;
using dsp::BandLayout;
using dsp::DynamicsLayout;
using dsp::DynamicsProgram;
using dsp::EngineProgram;
using dsp::StereoProgram;
using engine::BandEngine;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int numBands = BandLayout::numBands;
    constexpr int late = 2047;              // the linear-phase split at 48 kHz
    constexpr int fade = 1440;              // 30 ms
    constexpr int firWarm = 3072;
    constexpr int treeWarm = 4800;

    //==============================================================================
    /** A compressor made by hand, the same in every band: for each decibel a band stands over
        its own level `anchorDb`, `slope` decibels come out, and under it likewise. The curve is
        a straight line as far as the limits let it be that every program keeps to: its ends,
        and nothing lifted near the floor (no more than half a decibel for each decibel over
        40 dB under the anchor, and nothing at all there). Stage 2 has `exponent`.
    */
    DynamicsProgram compressor (float slope, float exponent, float anchorDb)
    {
        DynamicsProgram program;
        program.valid = true;

        for (auto& band : program.bands)
        {
            band.anchorDb = { anchorDb, anchorDb };
            band.exponent = exponent;

            for (size_t i = 0; i < band.curve.size(); ++i)
            {
                const auto level = DynamicsLayout::curveLowDb + DynamicsLayout::curveStepDb * static_cast<float> (i);
                band.curve[i] = std::min (std::clamp ((slope - 1.0f) * level, DynamicsLayout::curveMinDb, DynamicsLayout::curveMaxDb),
                                          0.5f * (level - DynamicsLayout::curveLowDb));
            }
        }

        return program;
    }

    /** A program that only turns each band up or down: by `db` at an Amount of 100 %, and by
        as much less as the Amount is. Whatever the band does, its gain is that.
    */
    DynamicsProgram plainGains (const std::array<float, numBands>& db)
    {
        DynamicsProgram program;
        program.valid = true;

        for (size_t b = 0; b < program.bands.size(); ++b)
            for (auto& table : program.bands[b].makeUp)
                for (size_t k = 0; k < table.size(); ++k)
                    table[k] = db[b] * static_cast<float> (k) / static_cast<float> (table.size() - 1);

        return program;
    }

    //==============================================================================
    /** An engine, and what a host and the plug-in's controls would be telling it. Whatever is
        changed between two calls of play() happens exactly between two samples, whatever the
        block size: play() starts a new block where it starts.
    */
    struct Player
    {
        explicit Player (double sampleRate = rate, int maxBlock = 512)
        {
            engine.prepare (sampleRate, maxBlock);
            controls.dynamicsAmount = 1.0f;
            controls.dynamicsOn = true;
        }

        void give (const DynamicsProgram& program)  { engine.giveDynamics (std::make_unique<DynamicsProgram> (program)); }
        void give (const EngineProgram& program)    { engine.give (std::make_unique<EngineProgram> (program)); }
        void clear()                                { engine.giveDynamics (nullptr); }

        /** Plays the next `count` samples of `input` in blocks of `blockSize`, as the audio
            thread would, and keeps what comes out.
        */
        void play (const signals::Stereo& input, int count, int blockSize = 512)
        {
            const juce::ScopedNoDenormals noDenormals;
            const auto start = static_cast<size_t> (output.size());
            const auto end = start + static_cast<size_t> (count);
            output.left.insert (output.left.end(), input.left.begin() + static_cast<std::ptrdiff_t> (start), input.left.begin() + static_cast<std::ptrdiff_t> (end));
            output.right.insert (output.right.end(), input.right.begin() + static_cast<std::ptrdiff_t> (start), input.right.begin() + static_cast<std::ptrdiff_t> (end));

            for (int done = 0; done < count;)
            {
                const auto length = std::min (blockSize, count - done);
                auto* l = output.left.data() + start + static_cast<size_t> (done);
                auto* r = output.right.data() + start + static_cast<size_t> (done);

                if (locked)
                    engine.processLocked (l, r, length, lowLatency);
                else
                    engine.process (l, r, length, lowLatency, bypass, controls);

                done += length;
            }
        }

        /** Everything that is left of `input`. */
        void playRest (const signals::Stereo& input, int blockSize = 512)
        {
            play (input, input.size() - output.size(), blockSize);
        }

        BandEngine engine;
        engine::BandControls controls;
        bool lowLatency = false, bypass = false, locked = false;
        signals::Stereo output;
    };

    //==============================================================================
    using SideGains = std::array<float, numBands>;

    /** The stereo match's half of a program, made by hand: each band's side gain in dB at an
        Amount of 100 %, for the linear-phase split's bands and for the tree's.
    */
    StereoProgram sideGains (const SideGains& linearPhaseDb, const SideGains& treeDb)
    {
        StereoProgram stereo;
        stereo.valid = true;

        for (size_t b = 0; b < stereo.sideDb.size(); ++b)
            stereo.sideDb[b] = { linearPhaseDb[b], treeDb[b] };

        return stereo;
    }

    StereoProgram sideGains (const SideGains& db)   { return sideGains (db, db); }

    /** One press of MATCH as the engine is given it: both halves, or a stereo half alone. */
    EngineProgram bothHalves (const DynamicsProgram& dynamics, const StereoProgram& stereo)
    {
        EngineProgram program;
        program.dynamics = dynamics;
        program.stereo = stereo;
        return program;
    }

    EngineProgram stereoAlone (const StereoProgram& stereo)     { return bothHalves ({}, stereo); }

    /** A player with the Stereo key on too, at an Amount of 100 %. (A Player as it is made has
        the key off, as the plug-in has it for as long as nothing gives a stereo half.)
    */
    struct StereoPlayer : Player
    {
        explicit StereoPlayer (double sampleRate = rate, int maxBlock = 512) : Player (sampleRate, maxBlock)
        {
            controls.stereoAmount = 1.0f;
            controls.stereoOn = true;
        }
    };

    /** A sine that is all side: the left channel has it, the right has it upside down. */
    signals::Stereo sideSine (double hz, double peakDb, double seconds, double sampleRate = rate)
    {
        auto s = signals::sine (sampleRate, hz, peakDb, seconds);

        for (auto& sample : s.right)
            sample = -sample;

        return s;
    }

    /** Left plus right, and left less right, of a stretch. */
    std::vector<float> monoSumOf (const signals::Stereo& s, int from, int count)
    {
        std::vector<float> sum (static_cast<size_t> (count));

        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] = s.left[static_cast<size_t> (from) + i] + s.right[static_cast<size_t> (from) + i];

        return sum;
    }

    std::vector<float> differenceOf (const signals::Stereo& s, int from, int count)
    {
        std::vector<float> difference (static_cast<size_t> (count));

        for (size_t i = 0; i < difference.size(); ++i)
            difference[i] = s.left[static_cast<size_t> (from) + i] - s.right[static_cast<size_t> (from) + i];

        return difference;
    }

    /** How far `a` is from `b`, as power against the power of `b`, in dB. */
    double apartDb (const std::vector<float>& a, const std::vector<float>& b)
    {
        double apart = 0.0, whole = 0.0;

        for (size_t i = 0; i < a.size() && i < b.size(); ++i)
        {
            const auto d = static_cast<double> (a[i]) - static_cast<double> (b[i]);
            apart += d * d;
            whole += static_cast<double> (b[i]) * static_cast<double> (b[i]);
        }

        return 10.0 * std::log10 (std::max (1.0e-300, apart) / std::max (1.0e-300, whole));
    }

    double powerDb (const std::vector<float>& x)
    {
        double sum = 0.0;

        for (const auto sample : x)
            sum += static_cast<double> (sample) * static_cast<double> (sample);

        return 10.0 * std::log10 (std::max (1.0e-300, sum / static_cast<double> (std::max<size_t> (1, x.size()))));
    }

    /** The furthest `output` is, in `count` samples from `start`, from `old` crossed with
        `next` in a straight line that begins at `start` and takes the fade's 30 ms: what is
        heard while one thing takes over from another, if nothing else moves on the way.
    */
    double offTheCross (const signals::Stereo& output, const signals::Stereo& old, const signals::Stereo& next, int start, int count)
    {
        double worst = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto n = static_cast<size_t> (start + i);
            const auto x = static_cast<float> (i + 1) / static_cast<float> (fade);
            const auto left = old.left[n] + x * (next.left[n] - old.left[n]);
            const auto right = old.right[n] + x * (next.right[n] - old.right[n]);
            worst = std::max ({ worst, static_cast<double> (std::abs (output.left[n] - left)), static_cast<double> (std::abs (output.right[n] - right)) });
        }

        return worst;
    }

    //==============================================================================
    using Told = std::function<void (StereoPlayer&)>;

    /** A note that is all side, played while an engine is told one thing between two samples,
        at eight places in the note's period, one engine for each. Gives the furthest the
        output steps from one sample to the next from there until `longest` samples and a
        tenth of a second later, against the furthest it steps while nothing is told it: in
        the tenth of a second before, or in the one after that, whichever is further. The
        largest of the eight. At 1 the note stepped no further on the way than it does at rest.

        `before` is what the engine is told before any audio, `earlier` what it is told while
        audio runs, two tenths of a second before the thing itself. `longest` is in samples
        at `sampleRate`.
    */
    double stepsAgainstSteady (double hz, bool lowLatency, int longest, const Told& before, const Told& tell, const Told& earlier = {},
                               double sampleRate = rate)
    {
        const auto settle = static_cast<int> (std::lround (0.4 * sampleRate)), window = static_cast<int> (std::lround (0.1 * sampleRate));
        const auto period = sampleRate / hz;
        const auto input = sideSine (hz, -6.0, (settle + period + longest + 2.0 * window) / sampleRate + 0.01, sampleRate);
        double worst = 0.0;

        for (int place = 0; place < 8; ++place)
        {
            StereoPlayer player (sampleRate);
            player.lowLatency = lowLatency;
            before (player);

            const auto at = settle + static_cast<int> (std::lround (period * place / 8.0));

            if (earlier != nullptr)
            {
                player.play (input, settle - 2 * window);
                earlier (player);
            }

            player.play (input, at - player.output.size());
            tell (player);
            player.play (input, longest + 2 * window);

            const auto steady = std::max (largestStep (player.output, at - window, at),
                                          largestStep (player.output, at + longest + window, at + longest + 2 * window));
            const auto moving = largestStep (player.output, at, at + longest + window);
            worst = std::max (worst, static_cast<double> (moving) / static_cast<double> (std::max (steady, 1.0e-9f)));
        }

        return worst;
    }
}

//==============================================================================
PROREF_TEST (bandEngineIsMySignalUntilItHasAProgram)
{
    // No program: whatever the controls say, what leaves is what came in, every bit of it (the
    // numbers that are none included: it is not for an engine with nothing to do to hide them).
    const auto input = awkwardNoise (60000, 3, true);

    for (const auto lowLatency : { false, true })
    {
        const auto expected = lowLatency ? input : delayedBy (input, late);
        CHECK (BandEngine::latencyFor (rate, lowLatency) == (lowLatency ? 0 : late));

        Player player;
        player.lowLatency = lowLatency;
        player.play (input, 12000);
        player.controls.dynamicsAmount = 0.0f;
        player.play (input, 12000, 64);
        player.controls.dynamicsAmount = 0.4f;
        player.controls.dynamicsOn = false;
        player.play (input, 12000, 1);
        player.bypass = true;
        player.play (input, 12000, 333);

        // "None" given where there is none changes nothing either, nor does a program that is
        // not valid.
        player.clear();
        player.play (input, 6000);
        player.give (DynamicsProgram {});
        player.playRest (input);

        CHECK_MSG (sameBits (player.output, expected), (lowLatency ? "Low latency" : "Mastering"));

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);
    }

    // An engine that was never prepared passes what it is given, and is safe to ask anything.
    BandEngine never;
    auto copy = input;
    never.process (copy.left.data(), copy.right.data(), copy.size(), false, false, {});
    never.processLocked (copy.left.data(), copy.right.data(), copy.size(), false);
    never.reset();
    never.collect();
    CHECK (sameBits (copy, input));
}

PROREF_TEST (bandEnginePlaysAProgramAsTheSolverPlayedIt)
{
    // The solver works out a program by playing it: the split, one gain a cell, a straight line
    // across the cell. What the engine plays has to be that, or the match that was found is not
    // the match that is heard.
    const auto input = dynamic::steppedNoise (6.0, 3);
    auto program = compressor (0.5f, 1.6f, -34.0f);

    // A program has two of each band's own level and of its make-up: one as the linear-phase
    // split has the band, one as the tree has it. The solver finds them apart, and here they
    // are apart by far more than it ever finds them, so that an engine which read the wrong
    // split's in either mode would play something else than the solver did.
    auto oneSplitOnly = program;

    for (size_t b = 0; b < program.bands.size(); ++b)
    {
        auto& band = program.bands[b];

        for (size_t k = 0; k < band.makeUp[0].size(); ++k)
        {
            band.makeUp[0][k] = 0.15f * static_cast<float> (k) * (b % 2 == 0 ? 1.0f : -0.6f);
            band.makeUp[1][k] = -0.5f * band.makeUp[0][k] + 0.05f * static_cast<float> (k);
        }

        band.anchorDb[1] += 3.0f;

        // The same program with the tree given the linear-phase split's numbers.
        oneSplitOnly.bands[b].makeUp[0] = band.makeUp[0];
        oneSplitOnly.bands[b].makeUp[1] = band.makeUp[0];
    }

    for (const auto amount : { 1.0f, 0.4f })
    {
        for (const auto lowLatency : { false, true })
        {
            const auto wanted = dynamic::played (input, program, amount, lowLatency);
            const auto shift = lowLatency ? 0 : late;

            Player player;
            player.lowLatency = lowLatency;
            player.controls.dynamicsAmount = amount;
            player.give (program);
            player.playRest (input);

            const auto count = input.size() - shift;
            const auto difference = largestDifference (player.output, shift, wanted, 0, count);

            // (Mastering adds what the gains change to my signal as it came, where the solver
            // added up the bands: the same but for the last bit or two.)
            CHECK_MSG (difference <= 1.0e-6, (lowLatency ? "Low latency" : "Mastering") << " at an Amount of " << amount
                                               << ": the engine is " << difference << " from the solver's playing");
            std::printf ("    %s, Amount %.1f: the engine's output is within %.1e of the solver's own playing (limit 1e-6)\n",
                         lowLatency ? "Low latency" : "Mastering  ", static_cast<double> (amount), difference);

            // And the program is doing something, so that the two being alike says something.
            const auto dry = lowLatency ? input : delayedBy (input, late);
            CHECK_GREATER (largestDifference (player.output, shift, dry, shift, count), 0.02);

            // So are the tree's own numbers: with the other split's in their place, Low latency
            // is played quite differently.
            if (lowLatency)
                CHECK_GREATER (largestDifference (wanted, 0, dynamic::played (input, oneSplitOnly, amount, true), 0, count), 0.02);
        }
    }
}

PROREF_TEST (bandEngineStartsFromItsFirstSample)
{
    // A bounce starts at the first sample: with a program given before any audio, nothing
    // waits for a split to warm or a fade to run. And after reset() the engine is as new.
    const auto input = dynamic::steppedNoise (2.0, 9);
    const auto program = plainGains ({ 6.0f, -6.0f, 4.0f, -3.0f });

    for (const auto lowLatency : { false, true })
    {
        Player player;
        player.lowLatency = lowLatency;
        player.give (program);
        player.playRest (input);
        const auto first = player.output;

        const auto dry = lowLatency ? input : delayedBy (input, late);
        const auto from = lowLatency ? 0 : late;
        CHECK_GREATER (largestDifference (first, from, dry, from, 480), 0.01);

        // The gains are in full from the first cell on: the low band is 6 dB up by then.
        const auto wanted = dynamic::played (input, program, 1.0f, lowLatency);
        CHECK_LESS (largestDifference (first, from, wanted, 0, 4800), 1.0e-6);

        // The audio stops and starts somewhere else: the same again, bit for bit. The program
        // is still the engine's.
        player.engine.reset();
        player.output = {};
        player.playRest (input, 64);
        CHECK (sameBits (player.output, first));

        // Prepared again, the program is given up: whoever gave it gives it again.
        player.engine.prepare (rate, 512);
        player.output = {};
        player.playRest (input);
        CHECK (sameBits (player.output, dry));

        player.engine.prepare (rate, 512);
        player.give (program);
        player.output = {};
        player.playRest (input, 100);
        CHECK (sameBits (player.output, first));
    }
}

PROREF_TEST (bandEngineSoundsTheSameInAnyBlockSize)
{
    // Everything an engine can be told, each at a sample of its own, in both modes and on the
    // way between them. Whatever the block size, the output is the same to the bit.
    const auto input = dynamic::steppedNoise (9.0, 5);
    const auto first = compressor (0.5f, 1.5f, -34.0f);
    const auto second = plainGains ({ 3.0f, -4.0f, 2.0f, -1.5f });
    signals::Stereo reference;

    for (const auto blockSize : { 512, 1, 32, 64, 511, 4096 })
    {
        Player player (rate, blockSize);
        const auto to = [&] (int sample) { player.play (input, sample - player.output.size(), blockSize); };

        to (24000);     player.give (first);
        to (48000);     player.controls.dynamicsAmount = 0.4f;
        to (60000);     player.controls.dynamicsOn = false;
        to (67000);     player.controls.dynamicsOn = true;
        to (80000);     player.give (second);
        to (80700);     player.give (first);                    // while the last one is still taking over
        to (100001);    player.bypass = true;
        to (110003);    player.bypass = false;
        to (130000);    player.lowLatency = true;
        to (131000);    player.controls.dynamicsAmount = 0.8f;  // while the tree warms
        to (180000);    player.controls.dynamicsOn = false;
        to (190000);    player.controls.dynamicsOn = true;
        to (200000);    player.give (second);
        to (230000);    player.lowLatency = false;
        to (233500);    player.lowLatency = true;               // on the way across: turn round
        to (233900);    player.lowLatency = false;              // and again
        to (250000);    player.lowLatency = true;
        to (251000);    player.lowLatency = false;              // before the tree is warm: dropped
        to (270000);    player.clear();
        to (270500);    player.give (first);                    // before the old one has faded out
        to (300000);    player.clear();
        to (330000);    player.give (second);
        to (345000);    player.lowLatency = true;
        to (346000);    player.clear();                         // on the way across
        to (360000);    player.locked = true;
        to (365000);    player.locked = false;
        to (366000);    player.give (first);
        to (380000);    player.locked = true;
        to (381000);    player.lowLatency = false;
        to (383000);    player.locked = false;
        to (400000);    player.engine.reset();
        to (input.size());

        CHECK (allFinite (player.output));

        if (blockSize == 512)
            reference = player.output;
        else
            CHECK_MSG (sameBits (player.output, reference), "blocks of " << blockSize);
    }

    // The script did what it says: the dynamics were heard, in both modes.
    CHECK_GREATER (largestDifference (reference, 40000, delayedBy (input, late), 40000, 8000), 0.01);
    CHECK_GREATER (largestDifference (reference, 210000, input, 210000, 8000), 0.01);
}

PROREF_TEST (bandEngineIsExactlyAsLateAsItsLatencyModeSays)
{
    // An impulse, at six sample rates, with a program and without: in Mastering it comes out
    // 2047 samples later (twice and four times that, and one, at the higher rates), in Low
    // latency on the sample it went in on. Nothing else moves it.
    struct Expected { double rate; int latency; };

    for (const auto e : { Expected { 44100.0, 2047 }, Expected { 48000.0, 2047 }, Expected { 88200.0, 4095 },
                          Expected { 96000.0, 4095 }, Expected { 176400.0, 8191 }, Expected { 192000.0, 8191 } })
    {
        CHECK (BandEngine::latencyFor (e.rate, false) == e.latency);
        CHECK (BandEngine::latencyFor (e.rate, true) == 0);

        signals::Stereo impulse;
        impulse.left.assign (static_cast<size_t> (e.latency + 6000), 0.0f);
        impulse.right = impulse.left;
        impulse.left[100] = 0.5f;
        impulse.right[100] = -0.25f;

        for (const auto withProgram : { false, true })
        {
            for (const auto lowLatency : { false, true })
            {
                for (const auto amount : { 1.0f, 0.0f })
                {
                    Player player (e.rate);
                    player.lowLatency = lowLatency;
                    player.controls.dynamicsAmount = amount;

                    if (withProgram)
                        player.give (compressor (0.25f, 2.0f, -60.0f));

                    player.playRest (impulse);

                    // Where the output is largest, and where it first is anything at all.
                    int peak = 0, firstSound = -1;

                    for (int i = 0; i < impulse.size(); ++i)
                    {
                        const auto n = static_cast<size_t> (i);

                        if (std::abs (player.output.left[n]) > std::abs (player.output.left[static_cast<size_t> (peak)]))
                            peak = i;

                        if (firstSound < 0 && (std::abs (player.output.left[n]) > 0.0f || std::abs (player.output.right[n]) > 0.0f))
                            firstSound = i;
                    }

                    const auto heard = withProgram && (lowLatency || amount > 0.0f);

                    if (! heard)
                        CHECK_MSG (sameBits (player.output, lowLatency ? impulse : delayedBy (impulse, e.latency)),
                                   e.rate << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ", Amount " << amount);
                    else if (lowLatency)
                        CHECK_MSG (firstSound == 100, e.rate << " Hz, Low latency: the impulse comes out at " << firstSound);
                    else
                        CHECK_MSG (peak == 100 + e.latency, e.rate << " Hz, Mastering: the impulse comes out at " << peak);
                }
            }
        }
    }
}

PROREF_TEST (dynamicsDoNotDistortTheBass)
{
    // A gain that moved within one cycle of a bass note would bend the note itself. Held low
    // notes through a compressor of 4:1 with the highest exponent, at an Amount of 100 %: what
    // comes out that is not the note stays far under it.
    struct Note { double hz; double limitDbc; };

    for (const auto lowLatency : { false, true })
    {
        for (const auto note : { Note { 20.0, -50.0 }, Note { 30.0, -60.0 }, Note { 50.0, -75.0 } })
        {
            const auto input = signals::sine (rate, note.hz, -12.0, 10.0);

            // The band stands 6 dB over its anchor, in the middle of the compressor's slope.
            Player player;
            player.lowLatency = lowLatency;
            player.give (compressor (0.25f, 2.0f, -18.0f));
            player.playRest (input);

            // Two seconds of it, once everything has settled: a whole number of periods.
            const auto from = 7 * 48000, count = 2 * 48000;
            const auto residue = residueDbc (player.output.left, note.hz, from, count);
            const auto gainDb = partialAt (player.output.left, note.hz, from, count).peakDb() + 12.0;

            CHECK_MSG (residue <= note.limitDbc, note.hz << " Hz in " << (lowLatency ? "Low latency" : "Mastering") << ": everything but the note is at "
                                                   << residue << " dBc, limit " << note.limitDbc);

            // The compressor is at work on it: 6 dB over the anchor at 4:1 is 4.5 dB down. (The
            // little of a 50 Hz note that the next band has is far under that band's anchor,
            // and turned up: the note as a whole comes out a little less far down.)
            const auto bandDb = static_cast<double> (player.engine.getGainsDb()[0]);
            CHECK_MSG (bandDb < -4.2 && bandDb > -4.6, note.hz << " Hz: the low band's gain is " << bandDb << " dB");
            CHECK_MSG (gainDb < -3.0 && gainDb > -5.0, note.hz << " Hz: the note's gain is " << gainDb << " dB");

            std::printf ("    %2.0f Hz, %s: %.1f dBc (limit %.0f), gain %.2f dB\n", note.hz, lowLatency ? "Low latency" : "Mastering  ",
                         residue, note.limitDbc, gainDb);
        }
    }
}

PROREF_TEST (bandEngineLeavesMySignalAloneAtAnAmountOfNothing)
{
    // Mastering: with the Amount at nothing, or the key off, or bypassed, the output is my
    // signal bit for bit, from the first sample, whatever the program.
    const auto program = compressor (0.25f, 2.0f, -30.0f);
    const auto noise = awkwardNoise (40000, 8, false);

    for (int way = 0; way < 3; ++way)
    {
        Player player;
        player.give (program);
        player.controls.dynamicsAmount = way == 0 ? 0.0f : 1.0f;
        player.controls.dynamicsOn = way != 1;
        player.bypass = way == 2;
        player.playRest (noise);
        CHECK_MSG (sameBits (player.output, delayedBy (noise, late)), "way " << way);

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);
    }

    // Low latency: what is left with the key off is the sum of the tree's bands, which is my
    // signal with its phase turned and nothing else. Twenty sines from 30 Hz to 16 kHz, one at
    // a time: each comes out as loud as it went in.
    double worst = 0.0;

    for (int k = 0; k < 20; ++k)
    {
        const auto hz = std::round (30.0 * std::pow (16000.0 / 30.0, k / 19.0));
        const auto input = signals::sine (rate, hz, -12.0, 3.0);

        for (int way = 0; way < 2; ++way)
        {
            Player player;
            player.lowLatency = true;
            player.give (program);
            player.controls.dynamicsAmount = way == 0 ? 0.0f : 1.0f;
            player.controls.dynamicsOn = way != 1;
            player.playRest (input);

            const auto level = partialAt (player.output.left, hz, 96000, 48000).peakDb();
            worst = std::max (worst, std::abs (level + 12.0));
            CHECK_MSG (std::abs (level + 12.0) <= 0.05, hz << " Hz comes out at " << level << " dBFS, way " << way);

            for (const auto gain : player.engine.getGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);
        }
    }

    std::printf ("    Low latency, key off: the worst of 20 sines is %.4f dB from its level in (limit 0.05)\n", worst);

    // And host bypass in Low latency is my signal itself again, bit for bit, once the fade is over.
    const auto music = dynamic::steppedNoise (2.0, 4);
    Player player;
    player.lowLatency = true;
    player.give (program);
    player.play (music, 24000);
    player.bypass = true;
    player.playRest (music);
    CHECK (sameBits (player.output, 24000 + fade - 1, music, 24000 + fade - 1, music.size() - 24000 - fade + 1));
    CHECK (! sameBits (player.output, 24000 + fade - 2, music, 24000 + fade - 2, 1));
}

PROREF_TEST (bandEnginePowerKeyDoesNotHollowTheBassInLowLatency)
{
    // In Low latency the bands add up to my signal with its phase turned, half a turn near each
    // crossover. Crossed with my signal itself, the two cancel there for the middle of the
    // fade. The power key is pressed often, so it must not do that: it takes the gains to
    // nothing and leaves the bands playing.
    static constexpr int window = 240;             // 5 ms

    /** How far the quietest 5 ms of a stretch is under `steadyDb`, in dB. */
    const auto deepestDip = [] (const std::vector<float>& x, int from, int to, double steadyDb)
    {
        double deepest = 0.0;

        for (int start = from; start + window <= to; start += 24)
            deepest = std::max (deepest, steadyDb - rmsDb (x, start, window));

        return deepest;
    };

    for (const auto hz : { 100.0, 790.0 })
    {
        const auto input = signals::sine (rate, hz, -12.0, 4.0);
        const auto steadyDb = -12.0 - 3.0103;

        // A program that changes nothing at this level, so that the level is the same on and off.
        {
            Player player;
            player.lowLatency = true;
            player.give (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }));
            player.play (input, 48000);

            for (int press = 0; press < 10; ++press)
            {
                player.controls.dynamicsOn = ! player.controls.dynamicsOn;
                player.play (input, 9600);
            }

            const auto dip = deepestDip (player.output.left, 24000, player.output.size(), steadyDb);
            CHECK_MSG (dip <= 1.0, hz << " Hz: the level falls " << dip << " dB when the key is pressed (limit 1)");
            std::printf ("    %3.0f Hz, power key ten times: the deepest 5 ms is %.3f dB under the steady level (limit 1)\n", hz, dip);

            // The measure does see a hollow where there is one: the host's bypass crosses my
            // signal with the bands, and that is known and accepted for it.
            player.controls.dynamicsOn = true;
            player.play (input, 9600);
            const auto before = player.output.size();
            player.bypass = true;
            player.play (input, 9600);
            const auto hollow = deepestDip (player.output.left, before, player.output.size(), steadyDb);
            CHECK_MSG (hollow > 3.0, hz << " Hz: the bypass fade dips by " << hollow << " dB");
            std::printf ("    %3.0f Hz, host bypass once: %.1f dB under (the cross that the key avoids)\n", hz, hollow);
        }

        // A program that turns every band up 4 dB: the key is doing something, and on the way
        // between the two levels the sound is never under the lower one.
        {
            Player player;
            player.lowLatency = true;
            player.give (plainGains ({ 4.0f, 4.0f, 4.0f, 4.0f }));
            player.play (input, 48000);
            CHECK_NEAR (rmsDb (player.output.left, 38400, 9600), steadyDb + 4.0, 0.05);

            for (int press = 0; press < 10; ++press)
            {
                player.controls.dynamicsOn = ! player.controls.dynamicsOn;
                player.play (input, 9600);

                // Settled by the end of each 200 ms: off is my level, on is 4 dB over it.
                const auto level = rmsDb (player.output.left, player.output.size() - 2400, 2400);
                CHECK_NEAR (level, steadyDb + (player.controls.dynamicsOn ? 4.0 : 0.0), 0.05);
            }

            const auto dip = deepestDip (player.output.left, 24000, player.output.size(), steadyDb);
            CHECK_MSG (dip <= 1.0, hz << " Hz with 4 dB of gain: the level falls " << dip << " dB under the lower of the two");
        }
    }
}

PROREF_TEST (bandEngineFadeDipsWhereTheReadmeSays)
{
    // The cross that the power key avoids is still made on four rare actions in Low latency (a
    // match arriving, CLEAR MATCH, the host's bypass, a change of latency mode), and the README
    // tells the customer where it can be heard: near 105 Hz, 790 Hz and 5.8 kHz, the three
    // places where the bands' sum is half a turn out of step with my signal. The third is not
    // at the 5 kHz crossover nor under it (the README said 4.5 kHz once): the sum gets there
    // only above the crossing. Held here with the host's bypass, a sine at a time: at each
    // frequency the README names the deepest 5 ms of the fade is a hole, a third of an octave
    // to either side of it there is far less of one, and at 4.5 kHz there is hardly any.
    static constexpr int window = 240;             // 5 ms
    static constexpr double third = 1.2599;        // a third of an octave

    /** How far the quietest 5 ms of the bypass fade is under the steady level at `hz`, in dB. */
    const auto dipAt = [] (double hz)
    {
        const auto input = signals::sine (rate, hz, -12.0, 2.0);
        const auto steadyDb = -12.0 - 3.0103;

        Player player;
        player.lowLatency = true;
        player.give (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }));
        player.play (input, 48000);
        player.bypass = true;
        player.play (input, 9600);

        double deepest = 0.0;

        for (int start = 48000; start + window <= 48000 + fade + window; start += 24)
            deepest = std::max (deepest, steadyDb - rmsDb (player.output.left, start, window));

        return deepest;
    };

    for (const auto named : { 105.0, 790.0, 5800.0 })
    {
        const auto at = dipAt (named), under = dipAt (named / third), over = dipAt (named * third);
        CHECK_MSG (at >= 15.0, named << " Hz: the fade dips by " << at << " dB there (15 at least, for a place the README names)");
        CHECK_MSG (under <= at - 6.0 && over <= at - 6.0, named << " Hz: the fade dips by " << at << " dB there, and by " << under << " and " << over
                                                              << " dB a third of an octave to either side (each 6 dB less at least)");
        std::printf ("    the bypass fade at %4.0f Hz: the deepest 5 ms is %.1f dB under the steady level (%.1f and %.1f dB a third of an octave under and over)\n",
                     named, at, under, over);
    }

    const auto atTheOldFigure = dipAt (4500.0);
    CHECK_MSG (atTheOldFigure <= 10.0, "4500 Hz: the fade dips by " << atTheOldFigure << " dB (10 at the most: the hole is at 5.8 kHz)");
    std::printf ("    and at 4500 Hz: %.1f dB\n", atTheOldFigure);
}

PROREF_TEST (bandEngineShowsTheGainsItGives)
{
    const auto input = dynamic::steppedNoise (4.0, 6);
    const std::array<float, numBands> up { 3.0f, -2.0f, 1.0f, -4.0f };
    const std::array<float, numBands> down { -3.0f, 2.0f, -5.0f, 6.0f };

    const auto shows = [] (const Player& player, const std::array<float, numBands>& db, float share)
    {
        auto right = true;

        for (size_t b = 0; b < db.size(); ++b)
            right = right && std::abs (player.engine.getGainsDb()[b] - share * db[b]) <= 1.0e-4f;

        return right;
    };

    for (const auto lowLatency : { false, true })
    {
        Player player;
        player.lowLatency = lowLatency;
        player.play (input, 9600);
        CHECK (shows (player, up, 0.0f));

        // A program arrives: its gains come in over the fade, and are shown as they are heard.
        player.give (plainGains (up));
        player.play (input, fade / 2, 720);
        CHECK (shows (player, up, 0.5f));
        player.play (input, 4800);
        CHECK (shows (player, up, 1.0f));

        // The Amount scales them.
        player.controls.dynamicsAmount = 0.5f;
        player.play (input, 4800);
        CHECK (shows (player, up, 0.5f));
        player.controls.dynamicsAmount = 1.0f;
        player.play (input, 4800);

        // Key off, and bypassed: nothing is given, and nothing is shown.
        player.controls.dynamicsOn = false;
        player.play (input, 4800);
        CHECK (shows (player, up, 0.0f));
        player.controls.dynamicsOn = true;
        player.play (input, 4800);
        CHECK (shows (player, up, 1.0f));
        player.bypass = true;
        player.play (input, 4800);
        CHECK (shows (player, up, 0.0f));
        player.bypass = false;
        player.play (input, 4800);
        CHECK (shows (player, up, 1.0f));

        // Another program while this one plays: each band goes from the gain it has to the new
        // one in a straight line, in dB, over 45 cells (30 ms), and not at once.
        player.give (plainGains (down));
        const auto cell = DynamicsLayout::cellSamples (rate);
        float largestMove = 0.0f;
        auto before = player.engine.getGainsDb();
        int cellsUntilThere = 0;

        for (int played = 0; played < 60; ++played)
        {
            player.play (input, cell, cell);
            const auto now = player.engine.getGainsDb();

            for (size_t b = 0; b < now.size(); ++b)
                largestMove = std::max (largestMove, std::abs (now[b] - before[b]) / std::abs (down[b] - up[b]));

            if (cellsUntilThere == 0 && shows (player, down, 1.0f))
                cellsUntilThere = played + 1;

            before = now;
        }

        CHECK_MSG (cellsUntilThere >= 45 && cellsUntilThere <= 46, "the new program has taken over after " << cellsUntilThere << " cells");
        CHECK_MSG (largestMove <= 1.01f / 45.0f, "the furthest a gain goes in one cell is " << largestMove << " of the way");

        // Cleared: the gains go out over the fade, and then there is no program.
        player.clear();
        player.play (input, fade / 2, 720);
        CHECK (shows (player, down, 0.5f));
        player.play (input, fade / 2, 720);
        CHECK (shows (player, down, 0.0f));
        const auto position = player.output.size();
        player.play (input, 4800);
        const auto dry = lowLatency ? input : delayedBy (input, late);
        CHECK (sameBits (player.output, position, dry, position, 4800));
    }
}

PROREF_TEST (bandEngineCountsTheBlocksItIsGiven)
{
    // The gains the engine shows are its last block's word, and stay that when the host stops
    // calling. So that the window can tell a host that has stopped from a gain that stands
    // still, the engine counts its blocks: one more for each, whatever its length, locked or
    // not, and the same number for as long as nothing calls it.
    const auto input = dynamic::steppedNoise (2.0, 6);

    for (const auto lowLatency : { false, true })
    {
        Player player;
        player.lowLatency = lowLatency;
        const auto start = player.engine.getBlockCount();

        player.play (input, 512);
        CHECK (player.engine.getBlockCount() - start == 1u);
        player.play (input, 5 * 512);
        CHECK (player.engine.getBlockCount() - start == 6u);
        player.play (input, 96, 32);
        CHECK (player.engine.getBlockCount() - start == 9u);
        player.play (input, 1, 1);
        CHECK (player.engine.getBlockCount() - start == 10u);

        // Nothing but a block moves it: not a program given or taken away, not a look at the gains.
        player.give (plainGains ({ 3.0f, -2.0f, 1.0f, -4.0f }));
        player.engine.collect();
        CHECK (player.engine.getBlockCount() - start == 10u);
        player.play (input, 9600);
        const auto playing = player.engine.getBlockCount();
        const auto gains = player.engine.getGainsDb();
        CHECK (std::abs (gains[0] - 3.0f) <= 1.0e-4f);

        for (int look = 0; look < 100; ++look)
            CHECK (player.engine.getGainsDb() == gains);

        player.clear();
        CHECK (player.engine.getBlockCount() == playing);

        // A locked plug-in's blocks are blocks too.
        player.locked = true;
        player.play (input, 1024);
        CHECK (player.engine.getBlockCount() - playing == 2u);
        player.locked = false;
        player.play (input, 512);
        CHECK (player.engine.getBlockCount() - playing == 3u);

        // The audio stopping and starting somewhere else does not put it back: it is only ever
        // compared with itself.
        const auto before = player.engine.getBlockCount();
        player.engine.reset();
        CHECK (player.engine.getBlockCount() == before);
    }
}

PROREF_TEST (noBandEngineControlEverClicks)
{
    // Sines at 100 Hz and 1 kHz while everything an engine can be told is told it, over and
    // over: nowhere does the output step further than a sine of that level can.
    const std::array<DynamicsProgram, 3> programs { compressor (0.25f, 2.0f, -24.0f), plainGains ({ 6.0f, 6.0f, 6.0f, 6.0f }),
                                                    plainGains ({ -9.0f, -9.0f, -9.0f, -9.0f }) };

    for (const auto frequency : { 100.0, 1000.0 })
    {
        const auto input = signals::sine (rate, frequency, -6.0, 10.0);
        Player player (rate, 256);
        player.give (programs[0]);

        for (int step = 0; player.output.size() < input.size(); ++step)
        {
            // The Amount swept up and down all the time.
            player.controls.dynamicsAmount = 0.5f + 0.5f * std::sin (static_cast<float> (step) * 0.11f);

            if (step % 97 == 40)    player.controls.dynamicsOn = false;
            if (step % 97 == 70)    player.controls.dynamicsOn = true;
            if (step % 211 == 100)  player.bypass = true;
            if (step % 211 == 150)  player.bypass = false;
            if (step % 173 == 80)   player.give (programs[static_cast<size_t> (step / 173) % programs.size()]);
            if (step % 389 == 300)  player.clear();
            if (step % 389 == 340)  player.give (programs[1]);
            if (step % 263 == 200)  player.lowLatency = ! player.lowLatency;
            if (step % 263 == 215)  player.lowLatency = ! player.lowLatency;    // on the way across
            if (step % 263 == 221)  player.lowLatency = ! player.lowLatency;

            player.play (input, std::min (256, input.size() - player.output.size()), 256);
        }

        // No gain goes over 12 dB; a sine of that level steps by 2 pi f / rate.
        const auto limit = static_cast<float> (signals::dbToGain (-6.0 + 12.0) * 2.0 * signals::pi * frequency / rate);
        const auto step = largestStep (player.output, late + 512, player.output.size());
        CHECK_MSG (step <= limit * 1.05f + 0.002f, frequency << " Hz: the largest step is " << step << ", limit " << limit * 1.05f + 0.002f);

        // That much gain is only ever near as the note comes in out of silence, with the highest
        // exponent. From a second in, the programs add 6 dB at the most, and the output never
        // steps further than a sine of that level.
        const auto closer = static_cast<float> (signals::dbToGain (-6.0 + 6.0) * 2.0 * signals::pi * frequency / rate);
        const auto later = largestStep (player.output, 48000, player.output.size());
        CHECK_MSG (later <= closer * 1.05f + 0.002f, frequency << " Hz: from a second in the largest step is " << later << ", limit " << closer * 1.05f + 0.002f);
        std::printf ("    %4.0f Hz: the largest step is %.4f (a sine 12 dB up steps %.4f); from a second in %.4f (6 dB up: %.4f)\n",
                     frequency, static_cast<double> (step), static_cast<double> (limit), static_cast<double> (later), static_cast<double> (closer));
        CHECK (allFinite (player.output));
    }
}

PROREF_TEST (bandEngineFollowsTheLatencyMode)
{
    // With no program the two modes are my signal late, and my signal: the way from one to the
    // other is as long as the new split needs to be whole, and one fade.
    {
        const auto input = dynamic::steppedNoise (3.0, 12);
        const auto delayed = delayedBy (input, late);

        Player player;
        player.play (input, 30000);
        player.lowLatency = true;
        player.play (input, 30000, 64);
        player.lowLatency = false;
        player.playRest (input, 100);

        // To Low latency: late while the tree warms, then across in 1440 samples, the last of
        // which is my signal itself already.
        auto across = 30000 + treeWarm;
        CHECK (sameBits (player.output, 0, delayed, 0, across));
        CHECK (! sameBits (player.output, across, delayed, across, 1));
        CHECK (! sameBits (player.output, across + fade - 2, input, across + fade - 2, 1));

        // And back: my signal while the linear-phase split warms, then across.
        const auto there = across + fade - 1;
        across = 60000 + firWarm;
        CHECK (sameBits (player.output, there, input, there, across - there));
        CHECK (! sameBits (player.output, across, input, across, 1));
        CHECK (! sameBits (player.output, across + fade - 2, delayed, across + fade - 2, 1));
        CHECK (sameBits (player.output, across + fade - 1, delayed, across + fade - 1, input.size() - across - fade + 1));
    }

    // With a program: four steady notes, one in each band, each 12 dB over its anchor through a
    // compressor. Once the mode has changed, each is as loud as in an engine that was in the new
    // mode all along.
    signals::Stereo input;
    const std::array<double, numBands> notes { 60.0, 400.0, 2000.0, 8000.0 };

    for (const auto hz : notes)
    {
        const auto note = signals::sine (rate, hz, -18.0, 9.0);

        if (input.left.empty())
        {
            input = note;
            continue;
        }

        for (size_t n = 0; n < input.left.size(); ++n)
        {
            input.left[n] += note.left[n];
            input.right[n] += note.right[n];
        }
    }

    const auto program = compressor (0.5f, 1.5f, -30.0f);

    for (const auto toLowLatency : { true, false })
    {
        Player fresh;
        fresh.lowLatency = toLowLatency;
        fresh.give (program);
        fresh.playRest (input);

        Player player;
        player.lowLatency = ! toLowLatency;
        player.give (program);
        player.play (input, 3 * 48000);
        player.lowLatency = toLowLatency;
        player.playRest (input);

        // From 5 s after the switch, in stretches of 100 ms.
        double worst = 0.0;

        for (int start = 8 * 48000; start + 4800 <= input.size(); start += 4800)
        {
            for (const auto hz : notes)
            {
                const auto level = partialAt (player.output.left, hz, start, 4800).peakDb();
                const auto wanted = partialAt (fresh.output.left, hz, start, 4800).peakDb();
                worst = std::max (worst, std::abs (level - wanted));
            }
        }

        CHECK_MSG (worst <= 0.02, "to " << (toLowLatency ? "Low latency" : "Mastering") << ": a note is " << worst << " dB from a fresh run's");
        std::printf ("    to %s: 5 s after the switch the notes are within %.5f dB of a fresh run's (limit 0.02)\n",
                     toLowLatency ? "Low latency" : "Mastering", worst);

        // And the compressor is at work on them: no note comes out as loud as it went in.
        for (const auto hz : notes)
            CHECK_LESS (partialAt (player.output.left, hz, 8 * 48000, 4800).peakDb(), -19.0);
    }
}

PROREF_TEST (bandEngineKeepsItsLevelsThroughAModeSwitch)
{
    // Music, not steady notes: where each band stands takes a second or two to hear. A mode
    // switch does not start that again. From the sample the new mode is heard alone, its gains
    // are those of an engine that was in that mode all along, within what the two splits differ by.
    const auto input = dynamic::steppedNoise (10.0, 21);
    const auto program = compressor (0.5f, 1.6f, -34.0f);

    for (const auto toLowLatency : { true, false })
    {
        Player fresh;
        fresh.lowLatency = toLowLatency;
        fresh.give (program);

        Player player;
        player.lowLatency = ! toLowLatency;
        player.give (program);

        fresh.play (input, 5 * 48000);
        player.play (input, 5 * 48000);
        player.lowLatency = toLowLatency;

        // The way across.
        const auto across = (toLowLatency ? treeWarm : firWarm) + fade;
        fresh.play (input, across);
        player.play (input, across);

        // The second after it, a cell at a time.
        const auto cell = DynamicsLayout::cellSamples (rate);
        double worst = 0.0, range = 0.0;
        std::array<float, numBands> lowest {}, highest {};
        lowest.fill (100.0f);
        highest.fill (-100.0f);

        for (int played = 0; played < 1500; ++played)
        {
            fresh.play (input, cell, cell);
            player.play (input, cell, cell);
            const auto wanted = fresh.engine.getGainsDb();
            const auto got = player.engine.getGainsDb();

            for (size_t b = 0; b < got.size(); ++b)
            {
                worst = std::max (worst, static_cast<double> (std::abs (got[b] - wanted[b])));
                lowest[b] = std::min (lowest[b], wanted[b]);
                highest[b] = std::max (highest[b], wanted[b]);
            }
        }

        for (size_t b = 0; b < lowest.size(); ++b)
            range = std::max (range, static_cast<double> (highest[b] - lowest[b]));

        CHECK_MSG (worst <= 1.0, "to " << (toLowLatency ? "Low latency" : "Mastering") << ": a gain is " << worst << " dB from an engine's that was there all along");
        CHECK_GREATER (range, 3.0);     // the gains were moving: there was something to get wrong
        std::printf ("    to %s: in the second after the switch the gains are within %.3f dB of an engine's that was there all along (they move over %.1f dB)\n",
                     toLowLatency ? "Low latency" : "Mastering", worst, range);
    }
}

PROREF_TEST (bandEngineHasListenedByTheTimeItsProgramArrives)
{
    // The bands are listened to from the first sample, with a program or without. A program that
    // arrives five seconds in is played, once its gains have faded in, with the gains of an engine
    // that had it from the start: where each band stands is not found out again from nothing.
    const auto input = dynamic::steppedNoise (10.0, 21);
    const auto program = compressor (0.5f, 1.6f, -34.0f);

    for (const auto lowLatency : { false, true })
    {
        Player fresh, player;
        fresh.lowLatency = player.lowLatency = lowLatency;
        fresh.give (program);

        fresh.play (input, 5 * 48000);
        player.play (input, 5 * 48000);
        CHECK (sameBits (player.output, 0, delayedBy (input, lowLatency ? 0 : late), 0, 5 * 48000));    // nothing was heard of it
        player.give (program);

        fresh.play (input, fade);
        player.play (input, fade);

        // The second after it, a cell at a time.
        const auto cell = DynamicsLayout::cellSamples (rate);
        double worst = 0.0, range = 0.0;
        std::array<float, numBands> lowest {}, highest {};
        lowest.fill (100.0f);
        highest.fill (-100.0f);

        for (int played = 0; played < 1500; ++played)
        {
            fresh.play (input, cell, cell);
            player.play (input, cell, cell);
            const auto wanted = fresh.engine.getGainsDb();
            const auto got = player.engine.getGainsDb();

            for (size_t b = 0; b < got.size(); ++b)
            {
                worst = std::max (worst, static_cast<double> (std::abs (got[b] - wanted[b])));
                lowest[b] = std::min (lowest[b], wanted[b]);
                highest[b] = std::max (highest[b], wanted[b]);
            }
        }

        for (size_t b = 0; b < lowest.size(); ++b)
            range = std::max (range, static_cast<double> (highest[b] - lowest[b]));

        CHECK_MSG (worst <= 0.01, (lowLatency ? "Low latency" : "Mastering") << ": a gain is " << worst << " dB from an engine's that had the program all along");
        CHECK_GREATER (range, 3.0);     // the gains were moving: there was something to get wrong
        std::printf ("    %s: in the second after a program arrives the gains are within %.4f dB of an engine's that had it all along (they move over %.1f dB)\n",
                     lowLatency ? "Low latency" : "Mastering  ", worst, range);
    }
}

PROREF_TEST (bandEngineRecoversFromSamplesThatAreNotNumbers)
{
    // A burst of samples that are not numbers while a program plays: nothing that is not a
    // number comes out, and three seconds later the output is what it would have been.
    const auto clean = dynamic::steppedNoise (8.0, 7);
    auto dirty = clean;

    for (size_t n = 96000; n < 96100; ++n)
    {
        dirty.left[n] = n % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
        dirty.right[n] = n % 2 == 0 ? -std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    }

    for (const auto lowLatency : { false, true })
    {
        std::array<signals::Stereo, 2> outputs;

        for (size_t run = 0; run < outputs.size(); ++run)
        {
            Player player;
            player.lowLatency = lowLatency;
            player.give (compressor (0.5f, 1.6f, -34.0f));
            player.playRest (run == 0 ? clean : dirty);
            outputs[run] = player.output;
        }

        CHECK (allFinite (outputs[1]));

        // Three seconds after the burst, to the end.
        const auto from = 96100 + 3 * 48000, count = clean.size() - from;
        double difference = 0.0, signal = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto n = static_cast<size_t> (from + i);
            const auto d = static_cast<double> (outputs[1].left[n]) - static_cast<double> (outputs[0].left[n]);
            difference += d * d;
            signal += static_cast<double> (outputs[0].left[n]) * static_cast<double> (outputs[0].left[n]);
        }

        const auto relative = 10.0 * std::log10 (std::max (1.0e-30, difference) / std::max (1.0e-30, signal));
        CHECK_MSG (relative <= -60.0, (lowLatency ? "Low latency" : "Mastering") << ": 3 s after the burst the output is " << relative << " dB from the clean run's");
        std::printf ("    %s: 3 s after a burst that is not numbers the output is %.1f dB from the clean run's (limit -60)\n",
                     lowLatency ? "Low latency" : "Mastering  ", relative);
    }
}

PROREF_TEST (silenceInIsSilenceOutOfTheBandEngine)
{
    // Music, then five seconds of nothing, with a program that turns quiet passages up.
    auto input = dynamic::steppedNoise (3.0, 13);
    const auto music = input.size();
    input.left.resize (input.left.size() + 5 * 48000, 0.0f);
    input.right.resize (input.right.size() + 5 * 48000, 0.0f);

    for (const auto lowLatency : { false, true })
    {
        Player player;
        player.lowLatency = lowLatency;
        player.give (compressor (0.25f, 2.0f, -30.0f));
        player.playRest (input);

        // Mastering: exactly nothing once the split's latency and its filters' length have passed.
        // Low latency: as good as nothing after two seconds (the tree's filters die away).
        const auto from = lowLatency ? music + 2 * 48000 : music + late + 3072;
        float largest = 0.0f;

        for (int i = from; i < input.size(); ++i)
            largest = std::max ({ largest, std::abs (player.output.left[static_cast<size_t> (i)]), std::abs (player.output.right[static_cast<size_t> (i)]) });

        if (lowLatency)
            CHECK_MSG (largest < 1.0e-10f, "Low latency: " << largest << " is still coming out two seconds into the silence");
        else
            CHECK_MSG (largest <= 0.0f, "Mastering: " << largest << " is still coming out");

        std::printf ("    %s: the largest sample from %d samples into the silence on is %g\n", lowLatency ? "Low latency" : "Mastering  ",
                     from - music, static_cast<double> (largest));

        // And there was sound before it.
        CHECK_GREATER (rmsDb (player.output.left, music - 48000, 48000), -60.0);
    }
}

PROREF_TEST (bandEngineNeverAllocatesOnTheAudioThread)
{
    const auto input = dynamic::steppedNoise (6.0, 15);
    auto work = input;
    int position = 0;

    // What the engine does with a program it has finished with is the new thing here: it hands
    // it back for another thread to free. So what is given back is counted as well as what is
    // asked for. The audio thread does neither, and no program is lost on the way.
    {
        Player player;

        // Whatever the engine is told between two stretches, the stretch itself asks for no
        // memory and gives none back. (Counted before it is checked: the check itself may ask.)
        const auto quiet = [&] (int count, const char* when)
        {
            int asked = 0, givenBack = 0;

            {
                const juce::ScopedNoDenormals noDenormals;
                const test::AllocationCount memory;

                for (int done = 0; done < count; done += 512)
                {
                    auto* l = work.left.data() + position + done;
                    auto* r = work.right.data() + position + done;

                    if (player.locked)
                        player.engine.processLocked (l, r, 512, player.lowLatency);
                    else
                        player.engine.process (l, r, 512, player.lowLatency, player.bypass, player.controls);
                }

                asked = memory.count();
                givenBack = memory.frees();
            }

            position += count;
            CHECK_MSG (asked == 0 && givenBack == 0, when << ": " << asked << " allocations and " << givenBack << " frees on the audio thread");
        };

        quiet (10240, "no program yet");
        player.give (compressor (0.5f, 1.5f, -34.0f));
        quiet (10240, "a program arrives");
        player.give (plainGains ({ 3.0f, -3.0f, 3.0f, -3.0f }));
        quiet (10240, "another takes over");
        player.lowLatency = true;
        quiet (10240, "the other mode");
        player.give (compressor (0.5f, 1.5f, -34.0f));
        player.controls.dynamicsOn = false;
        quiet (10240, "another program, and the key off");
        player.lowLatency = false;
        player.bypass = true;
        quiet (10240, "the mode back, bypassed");
        player.bypass = false;
        player.controls.dynamicsOn = true;
        player.clear();
        quiet (10240, "cleared");
        player.locked = true;
        quiet (10240, "locked");
        player.locked = false;
        player.give (plainGains ({ 3.0f, -3.0f, 3.0f, -3.0f }));
        quiet (10240, "unlocked, with a program");

        int inReset = 0, freedInReset = 0;

        {
            const test::AllocationCount memory;
            player.engine.reset();
            inReset = memory.count();
            freedInReset = memory.frees();
        }

        CHECK (inReset == 0 && freedInReset == 0);
        quiet (10240, "after a reset");
    }

    // Many programs, with nobody collecting in between but the giving itself, on an engine of
    // their own that is made and gone again while everything on this thread is counted. The
    // audio thread still asks for nothing and gives nothing back; and once the engine is gone,
    // all that was asked for has been given back: no program was dropped on the way.
    int made = 0, givenBack = 0, onTheAudioThread = 0;

    {
        const juce::ScopedNoDenormals noDenormals;
        const test::AllocationCount memory;

        {
            Player player;

            for (int i = 0; i < 200; ++i)
            {
                if (i % 3 == 2)
                    player.clear();
                else
                    player.give (plainGains ({ static_cast<float> (i % 5), 0.0f, 0.0f, 0.0f }));

                const auto before = memory.count() + memory.frees();
                player.engine.process (work.left.data() + position, work.right.data() + position, 512, false, false, player.controls);
                onTheAudioThread += memory.count() + memory.frees() - before;
                position += 512;
            }
        }

        made = memory.count();
        givenBack = memory.frees();
    }

    CHECK_MSG (onTheAudioThread == 0, onTheAudioThread << " allocations and frees on the audio thread while programs came and went");
    CHECK_MSG (made >= 200 && made == givenBack, made << " allocations and " << givenBack << " frees from the engine's making to its end");
    CHECK (position <= work.size());
    CHECK (allFinite (work));
}

PROREF_TEST (bandEngineIsGivenProgramsWhileItIsPreparedAndPlays)
{
    // One thread gives programs and takes them away as fast as it can, as the thread that
    // solves a match will, while this one prepares the engine again and again and plays, as a
    // host does. Nothing is freed twice, nothing is lost, and the last program given plays.
    const auto input = dynamic::steppedNoise (1.0, 17);
    auto work = input;
    BandEngine engine;
    engine.prepare (rate, 512);

    std::atomic<bool> stop { false };
    std::atomic<int> given { 0 };

    std::thread giver ([&]
    {
        const auto program = plainGains ({ 2.0f, 2.0f, 2.0f, 2.0f });

        for (int i = 0; ! stop.load(); ++i)
        {
            if (i % 4 == 3)
                engine.giveDynamics (nullptr);
            else
                engine.giveDynamics (std::make_unique<DynamicsProgram> (program));

            engine.collect();
            given.fetch_add (1);
        }
    });

    engine::BandControls controls;
    controls.dynamicsAmount = 1.0f;
    controls.dynamicsOn = true;

    // Until the other thread has given two thousand times, and two hundred rounds at the least:
    // however the two threads fall against each other on this machine, they have met.
    for (int round = 0; round < 200 || given.load() < 2000; ++round)
    {
        engine.prepare (round % 25 == 24 ? 96000.0 : rate, 512);

        for (int block = 0; block < 3; ++block)
        {
            const auto start = static_cast<size_t> (((round * 3 + block) % 90) * 512);
            engine.process (work.left.data() + start, work.right.data() + start, 512, round % 3 == 0, false, controls);
        }

        if (round % 16 == 0)
            std::this_thread::yield();
    }

    stop.store (true);
    giver.join();
    CHECK (given.load() >= 2000);

    // At the end, a program given is the program played.
    engine.prepare (rate, 512);
    engine.giveDynamics (std::make_unique<DynamicsProgram> (plainGains ({ 6.0f, 5.0f, 4.0f, 3.0f })));
    work = input;

    for (int start = 0; start + 512 <= work.size(); start += 512)
        engine.process (work.left.data() + start, work.right.data() + start, 512, false, false, controls);

    const auto gains = engine.getGainsDb();
    CHECK_NEAR (gains[0], 6.0, 1.0e-4);
    CHECK_NEAR (gains[1], 5.0, 1.0e-4);
    CHECK_NEAR (gains[2], 4.0, 1.0e-4);
    CHECK_NEAR (gains[3], 3.0, 1.0e-4);
    CHECK (allFinite (work));
}

PROREF_TEST (lockedBandEngineIsItsInputAndStartsWithoutAClick)
{
    // Locked, the engine is its input, as late as the mode says, whatever it has been given.
    const auto noise = awkwardNoise (40000, 19, true);

    for (const auto lowLatency : { false, true })
    {
        Player player;
        player.lowLatency = lowLatency;
        player.locked = true;
        player.give (compressor (0.25f, 2.0f, -30.0f));
        player.play (noise, 20000);
        player.give (plainGains ({ 6.0f, 6.0f, 6.0f, 6.0f }));
        player.playRest (noise, 100);
        CHECK (sameBits (player.output, lowLatency ? noise : delayedBy (noise, late)));

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);
    }

    // Unlocked while audio runs: my signal goes on without a break while the split warms, then
    // the gains come in over the fade. Locked again: they are gone at once, and my signal goes on.
    for (const auto frequency : { 100.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            const auto input = signals::sine (rate, frequency, -6.0, 3.0);
            const auto dry = lowLatency ? input : delayedBy (input, late);
            const auto warm = lowLatency ? treeWarm : firWarm;

            Player player;
            player.lowLatency = lowLatency;
            player.locked = true;
            player.give (plainGains ({ 6.0f, 6.0f, 6.0f, 6.0f }));
            player.play (input, 48000);
            player.locked = false;
            player.play (input, 48000);

            // My signal, bit for bit, until the split is warm and one sample of the fade has run.
            // (In Mastering one cell more: a gain computer's first gain is none.)
            CHECK (sameBits (player.output, 0, dry, 0, 48000 + warm));
            CHECK (! sameBits (player.output, 48000 + warm, dry, 48000 + warm, 96));

            // Then 6 dB up, and no step on the way that a sine of that level could not make.
            CHECK_NEAR (rmsDb (player.output.left, 96000 - 4800, 4800), -6.0 - 3.0103 + 6.0, 0.05);
            const auto limit = static_cast<float> (signals::dbToGain (0.0) * 2.0 * signals::pi * frequency / rate);
            CHECK_LESS (largestStep (player.output, late + 1, 96000), limit * 1.05f + 0.002f);

            // The window is shown them while they are heard, and nothing from the first locked
            // block on: a plug-in that has gone locked does not go on showing its last gains.
            auto shown = 0.0f;

            for (const auto gain : player.engine.getGainsDb())
                shown = std::max (shown, std::abs (gain));

            CHECK_GREATER (shown, 5.9f);

            player.locked = true;
            player.play (input, 512);

            for (const auto gain : player.engine.getGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);

            player.playRest (input);
            CHECK (sameBits (player.output, 96000, dry, 96000, input.size() - 96000));

            for (const auto gain : player.engine.getGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);
        }
    }
}

//==============================================================================
PROREF_TEST (plugInPlaysABandProgramAfterTheEq)
{
    // The plug-in has no way to make a program yet, and no control for the bands: given one by
    // hand, it plays it after the EQ, at the Amount the control will open with (40 %), and is
    // as late as the phase repair, the EQ and the bands together.
    const auto input = dynamic::steppedNoise (3.0, 23);
    const auto program = compressor (0.5f, 1.6f, -34.0f);

    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK (p.getLatencySamples() == 12286);
    CHECK_NEAR (params::range::dynamicsAmountDefault, 40.0, 0.0);
    CHECK (! p.getTone().runsLowLatency());

    // Without one: my signal, 12286 samples late, bit for bit.
    CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, 12286)));

    // With one: what the engine alone makes of my signal as the EQ passes it on (with no EQ
    // match, and with the Phase key off before it, that is my signal 6144 and 4095 samples late),
    // at an Amount of 40 %.
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    const auto output = throughPlugIn (p, input);

    Player alone;
    alone.controls.dynamicsAmount = params::range::dynamicsAmountDefault * 0.01f;
    alone.give (program);
    alone.playRest (delayedBy (input, 6144 + 4095));
    CHECK (sameBits (output, alone.output));
    CHECK_GREATER (largestDifference (output, 12286, delayedBy (input, 12286), 12286, input.size() - 12286), 0.01);

    // The window can ask what the bands are getting.
    auto shown = 0.0f;

    for (const auto gain : p.getBands().getGainsDb())
        shown = std::max (shown, std::abs (gain));

    CHECK_GREATER (shown, 0.05f);

    // The host's bypass, by its parameter and by its call: my signal again, bit for bit.
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    CHECK (sameBits (throughPlugIn (p, input, 512, true), delayedBy (input, 12286)));

    setParameter (p, params::id::bypass, 1.0f);
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, 12286)));
    setParameter (p, params::id::bypass, 0.0f);

    // reset(), as a host calls it when the audio starts somewhere else: the same again.
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    throughPlugIn (p, input);
    p.reset();
    CHECK (sameBits (throughPlugIn (p, input), output));
}

PROREF_TEST (plugInIsAsLateWithABandProgramAsWithout)
{
    // An impulse through the plug-in at six sample rates: it comes out as late as the latency
    // mode says and the host was told, with a program in the bands or without.
    struct Expected { double rate; int latency; };

    for (const auto e : { Expected { 44100.0, 12286 }, Expected { 48000.0, 12286 }, Expected { 88200.0, 24574 },
                          Expected { 96000.0, 24574 }, Expected { 176400.0, 49150 }, Expected { 192000.0, 49150 } })
    {
        for (const auto lowLatency : { false, true })
        {
            Processor p;
            setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            p.setPlayConfigDetails (2, 2, e.rate, 512);
            p.prepareToPlay (e.rate, 512);

            const auto latency = lowLatency ? 0 : e.latency;
            CHECK_MSG (p.getLatencySamples() == latency, e.rate << " Hz: the host is told " << p.getLatencySamples());

            signals::Stereo impulse;
            impulse.left.assign (static_cast<size_t> (latency + 4096), 0.0f);
            impulse.right = impulse.left;
            impulse.left[100] = 0.5f;
            impulse.right[100] = -0.25f;

            // Without a program the impulse is all that comes out.
            CHECK (sameBits (throughPlugIn (p, impulse), delayedBy (impulse, latency)));
            CHECK (p.getTone().runsLowLatency() == lowLatency);

            // With one, it is where the output is largest (Mastering), or where it begins (Low latency).
            p.prepareToPlay (e.rate, 512);
            p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (compressor (0.25f, 2.0f, -60.0f)));
            const auto output = throughPlugIn (p, impulse);
            CHECK (p.getLatencySamples() == latency);
            int peak = 0, firstSound = -1;

            for (int i = 0; i < output.size(); ++i)
            {
                const auto n = static_cast<size_t> (i);

                if (std::abs (output.left[n]) > std::abs (output.left[static_cast<size_t> (peak)]))
                    peak = i;

                if (firstSound < 0 && std::abs (output.left[n]) > 0.0f)
                    firstSound = i;
            }

            CHECK (! sameBits (output, delayedBy (impulse, latency)));

            if (lowLatency)
                CHECK_MSG (firstSound == 100, e.rate << " Hz, Low latency: the impulse comes out at " << firstSound);
            else
                CHECK_MSG (peak == 100 + latency, e.rate << " Hz, Mastering: the impulse comes out at " << peak << ", not " << 100 + latency);
        }
    }
}

PROREF_TEST (plugInBandsFollowTheLatencyModeOfTheEq)
{
    // The latency mode is changed while audio runs. The bands go the way the EQ really goes,
    // on the sample it starts to: when everything has faded, the plug-in is my signal, not late
    // at all, and after the way back my signal 12286 samples late again.
    const auto input = dynamic::steppedNoise (3.0, 29);

    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);

    auto buffer = toBuffer (input);
    juce::MidiBuffer midi;
    int lowLatencyFrom = -1, masteringFrom = -1;

    for (int start = 0; start + 512 <= buffer.getNumSamples(); start += 512)
    {
        if (start == 512 * 40)
        {
            setParameter (p, params::id::latencyMode, 1.0f);
            p.getTone().update();
            p.updateLatency();
            CHECK (! p.getTone().runsLowLatency());         // not until the audio thread has the new FIR
        }

        if (start == 512 * 140)
        {
            setParameter (p, params::id::latencyMode, 0.0f);
            p.getTone().update();
            p.updateLatency();
            CHECK (p.getTone().runsLowLatency());
        }

        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, 512);
        p.processBlock (block, midi);

        if (lowLatencyFrom < 0 && p.getTone().runsLowLatency())
            lowLatencyFrom = start;

        if (lowLatencyFrom >= 0 && masteringFrom < 0 && ! p.getTone().runsLowLatency())
            masteringFrom = start;
    }

    // The EQ changes its mode in the block after it was made for the new one.
    CHECK (lowLatencyFrom == 512 * 40);
    CHECK (masteringFrom == 512 * 140);
    CHECK (p.getLatencySamples() == 12286);

    const auto output = toStereo (buffer);
    const auto lateOutput = delayedBy (input, 12286);
    const auto processed = (input.size() / 512) * 512;
    CHECK (sameBits (output, 0, lateOutput, 0, 512 * 40));

    // Low latency once the tree is warm and its fade is over (the EQ's own fade is long over by then).
    const auto there = 512 * 40 + treeWarm + fade - 1;
    CHECK (sameBits (output, there, input, there, 512 * 140 - there));
    CHECK (! sameBits (output, there - 1, input, there - 1, 1));

    // Mastering again once the last of it is through: the phase repair has been given as much
    // audio as it is late (6144 samples) and has faded in, and that has come through the EQ and
    // the bands (6142 more). Their own fades are over long before.
    const auto back = 512 * 140 + 6144 + fade - 1 + 6142;
    CHECK (sameBits (output, back, lateOutput, back, processed - back));
    CHECK (! sameBits (output, back - 1, lateOutput, back - 1, 1));
    CHECK (allFinite (output));
}

//==============================================================================
// The stereo match's half of a program: each band's side gain.

PROREF_TEST (sideGainLeavesTheMonoSumAlone)
{
    // A side gain turns what differs between left and right up or down, and is meant to do
    // nothing else. In the runs here left plus right, which is what a mono speaker plays, is
    // what it is without a stereo match to 135 dB or better (measured: 141.8), which is what a
    // sum of two 32-bit numbers rounds away: with side gains at both ends of what one may be,
    // with the dynamics' gains moving under them, and while the Stereo Amount and its key are
    // moved all the time.
    //
    // A third run moves the Dynamics key and the Dynamics Amount under a stereo match that is
    // heard. In Low latency left plus right is what it is without the stereo match through all
    // of that run. In Mastering it is so outside the 30 ms, and two cells, after the dynamics go
    // to nothing or come back from it, and not within them. The engine's rule is the reason:
    // while a stereo match is heard the bands stay heard for it, so the dynamics leave and come
    // back over their Amount's own 30 ms alone, as they do in Low latency; without a stereo
    // match the bands are faded against my signal at the same time. Within those stretches the
    // two runs are 14 dB apart, all of them taken together. What differs there is the way the
    // dynamics go and come, with the same side gain as everywhere else.
    const auto input = width::music (6.0, 3, { -9.0, -8.0, -6.0, -5.0 });
    const auto dynamics = compressor (0.5f, 1.6f, -34.0f);
    const auto stereo = sideGains ({ -12.0f, 6.0f, 3.0f, 6.0f });
    static constexpr double limitDb = -135.0;

    // What the Dynamics key and Amount are told, and when: off and on again after a long while,
    // after exactly the fade, and before the fade is over; the Amount to nothing and back; and
    // the Amount between two values of which neither is nothing, which is no such move.
    struct Move { int at; bool on; float amount; };
    static constexpr std::array<Move, 12> moves { { { 60000, false, 1.0f }, { 66000, true, 1.0f }, { 80000, true, 0.0f }, { 83000, true, 1.0f },
                                                    { 100000, true, 0.4f }, { 106000, true, 1.0f }, { 120000, false, 1.0f }, { 121440, true, 1.0f },
                                                    { 140000, false, 1.0f }, { 140700, true, 1.0f }, { 160000, true, 0.0f }, { 169000, true, 0.7f } } };
    const auto tail = fade + 2 * DynamicsLayout::cellSamples (rate);

    for (const auto lowLatency : { false, true })
    {
        Player without;
        without.lowLatency = lowLatency;
        without.give (dynamics);
        without.playRest (input);

        StereoPlayer with;
        with.lowLatency = lowLatency;
        with.give (bothHalves (dynamics, stereo));
        with.playRest (input);

        StereoPlayer swept (rate, 256);
        swept.lowLatency = lowLatency;
        swept.give (bothHalves (dynamics, stereo));

        for (int step = 0; swept.output.size() < input.size(); ++step)
        {
            swept.controls.stereoAmount = 0.5f + 0.5f * std::sin (static_cast<float> (step) * 0.11f);

            if (step % 97 == 40)    swept.controls.stereoOn = false;
            if (step % 97 == 70)    swept.controls.stereoOn = true;

            swept.play (input, std::min (256, input.size() - swept.output.size()), 256);
        }

        // The Dynamics key and Amount moved, with the stereo match and without it.
        Player keyedWithout;
        StereoPlayer keyedWith;
        keyedWithout.give (dynamics);
        keyedWith.give (bothHalves (dynamics, stereo));

        for (auto* player : { &keyedWithout, static_cast<Player*> (&keyedWith) })
        {
            player->lowLatency = lowLatency;

            for (const auto& move : moves)
            {
                player->play (input, move.at - player->output.size());
                player->controls.dynamicsOn = move.on;
                player->controls.dynamicsAmount = move.amount;
            }

            player->playRest (input);
        }

        const auto from = lowLatency ? 0 : late, count = input.size() - from;
        const auto name = lowLatency ? "Low latency" : "Mastering  ";

        // Left plus right of the two, in the stretches that follow a move of the dynamics to
        // nothing or back from it, and everywhere else.
        std::array<std::vector<float>, 2> after, elsewhere;
        auto heard = true;
        size_t next = 0;
        int until = 0;

        for (int n = from; n < input.size(); ++n)
        {
            while (next < moves.size() && moves[next].at == n)
            {
                const auto now = moves[next].on && moves[next].amount > 0.0f;

                if (now != heard)
                    until = n + tail;

                heard = now;
                ++next;
            }

            const auto i = static_cast<size_t> (n);
            auto& into = n < until ? after : elsewhere;
            into[0].push_back (keyedWith.output.left[i] + keyedWith.output.right[i]);
            into[1].push_back (keyedWithout.output.left[i] + keyedWithout.output.right[i]);
        }

        const auto keyedElsewhere = apartDb (elsewhere[0], elsewhere[1]);
        const auto keyedAfter = apartDb (after[0], after[1]);
        CHECK (next == moves.size() && after[0].size() == static_cast<size_t> (8 * tail + fade + 700));
        CHECK_MSG (keyedElsewhere <= limitDb, name << ": while the Dynamics key and Amount are moved, away from the moves, the mono sum is " << keyedElsewhere
                                                   << " dB from the same without (limit " << limitDb << ")");

        if (lowLatency)
        {
            CHECK_MSG (keyedAfter <= limitDb, name << ": in the 30 ms after the dynamics go or come back the mono sum is " << keyedAfter
                                                   << " dB from the same without (limit " << limitDb << ")");
        }
        else
        {
            // (That the stretches are left out in Mastering for a reason: there the two differ.)
            CHECK_MSG (keyedAfter >= -17.0 && keyedAfter <= -11.0, name << ": in the 30 ms after the dynamics go or come back the mono sum is " << keyedAfter
                                                                        << " dB from the same without (from -17 to -11)");
        }

        // (The moves were heard: without the stereo match too, what leaves is not what leaves
        // when the dynamics are left alone. And the side gains were at work through them: what
        // differs between left and right is something else with the stereo match than without.)
        CHECK (! sameBits (keyedWithout.output, without.output));
        const auto keyedSide = apartDb (differenceOf (keyedWith.output, from, count), differenceOf (keyedWithout.output, from, count));
        CHECK_GREATER (keyedSide, -4.2);

        const auto mono = monoSumOf (without.output, from, count);
        const auto steady = apartDb (monoSumOf (with.output, from, count), mono);
        const auto moving = apartDb (monoSumOf (swept.output, from, count), mono);
        CHECK_MSG (steady <= limitDb, name << ": with side gains the mono sum is " << steady << " dB from the same without (limit " << limitDb << ")");
        CHECK_MSG (moving <= limitDb, name << ": while the Stereo Amount moves the mono sum is " << moving << " dB from the same without (limit " << limitDb << ")");

        // The side gains were at work both times: what differs between left and right is
        // something else than without them.
        const auto side = differenceOf (without.output, from, count);
        const auto sideSteady = apartDb (differenceOf (with.output, from, count), side);
        const auto sideMoving = apartDb (differenceOf (swept.output, from, count), side);
        CHECK_GREATER (sideSteady, -12.0);
        CHECK_GREATER (sideMoving, -20.0);

        std::printf ("    %s: left plus right is %.1f dB from the same without side gains, %.1f dB while the Amount moves (limit %.0f); left less right %.1f and %.1f dB\n",
                     name, steady, moving, limitDb, sideSteady, sideMoving);
        std::printf ("    %s: while the Dynamics key and Amount are moved it is %.1f dB from the same without side gains (limit %.0f); in the 30 ms after the dynamics go or come back %.1f dB%s; left less right %.1f dB\n",
                     name, keyedElsewhere, limitDb, keyedAfter, lowLatency ? "" : " (the dynamics' fade: from -17 to -11)", keyedSide);
    }
}

PROREF_TEST (stereoAtRestIsBitForBitTheDynamicsAlone)
{
    // A stereo half that is at rest changes no bit. At rest: its key is off, or its Amount is
    // nothing, or it has no gain for the bands of the mode that plays. Every bit that leaves is
    // then the bit that leaves an engine given the dynamics alone, with the dynamics' gains
    // moving, and with numbers among the audio that are none.
    const auto dynamics = compressor (0.5f, 1.6f, -34.0f);
    const SideGains gains { -12.0f, 6.0f, 3.0f, 6.0f }, none {};

    for (const auto& input : { dynamic::steppedNoise (6.0, 3), awkwardNoise (60000, 5, true) })
    {
        for (const auto lowLatency : { false, true })
        {
            Player alone;
            alone.lowLatency = lowLatency;
            alone.give (dynamics);
            alone.playRest (input);

            for (int way = 0; way < 4; ++way)
            {
                StereoPlayer player;
                player.lowLatency = lowLatency;
                player.controls.stereoAmount = way == 1 ? 0.0f : 1.0f;
                player.controls.stereoOn = way != 2;

                // (Way 0: gains of nothing are no stereo half at all. Way 3: the other mode's
                // bands have gains, so the half is held and is read for every cell.)
                player.give (bothHalves (dynamics, way == 0 ? sideGains (none)
                                                 : way == 3 ? sideGains (lowLatency ? gains : none, lowLatency ? none : gains)
                                                            : sideGains (gains)));
                player.playRest (input);
                CHECK_MSG (sameBits (player.output, alone.output), (lowLatency ? "Low latency" : "Mastering") << ", way " << way);

                for (const auto gain : player.engine.getSideGainsDb())
                    CHECK_NEAR (gain, 0.0, 0.0);
            }

            // And not at rest it is not the dynamics alone, so that the four above say something.
            StereoPlayer atWork;
            atWork.lowLatency = lowLatency;
            atWork.give (bothHalves (dynamics, sideGains (gains)));
            atWork.playRest (input);
            CHECK (! sameBits (atWork.output, alone.output));

            // (The second of the two inputs has numbers in it that are none. With the bands
            // heard from the first sample, none of them leaves.)
            CHECK (allFinite (atWork.output));
        }
    }

    // The engines above all run the same lines, so they cannot tell how those lines are
    // written. This can. With the dynamics' gains at exactly nothing, what the loop adds up is
    // known without the loop: in Mastering nothing, so that my signal leaves as it came, bit
    // for bit; in Low latency the tree's four bands, low band first. A side term that is exactly
    // nothing at a side gain of 1 leaves both so. Mid and side made of a band and put together
    // again would not: half the sum plus half the difference of two numbers is not always the
    // first of them to the last bit.
    auto music = dynamic::steppedNoise (4.0, 8);
    const auto still = plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f });

    // (One sample is made a minus zero. A plain zero comes out for it where Mastering's bands
    // are heard, since a sum that is nothing is a plain zero: the witness that they were.)
    static constexpr int witness = 30000;
    music.left[static_cast<size_t> (witness)] = -0.0f;

    for (int way = 1; way < 3; ++way)
    {
        StereoPlayer mastering;
        mastering.controls.stereoAmount = way == 1 ? 0.0f : 1.0f;
        mastering.controls.stereoOn = way != 2;
        mastering.give (bothHalves (still, sideGains (gains)));
        mastering.playRest (music);

        auto expected = delayedBy (music, late);
        CHECK (std::signbit (expected.left[static_cast<size_t> (witness + late)]));
        CHECK (! std::signbit (mastering.output.left[static_cast<size_t> (witness + late)]));
        expected.left[static_cast<size_t> (witness + late)] = 0.0f;
        CHECK_MSG (sameBits (mastering.output, expected), "Mastering, way " << way);

        StereoPlayer lowLatency;
        lowLatency.lowLatency = true;
        lowLatency.controls.stereoAmount = way == 1 ? 0.0f : 1.0f;
        lowLatency.controls.stereoOn = way != 2;
        lowLatency.give (bothHalves (still, sideGains (gains)));
        lowLatency.playRest (music);

        const auto bands = width::bandsOf (music, width::Split::tree);
        signals::Stereo sum;
        sum.left.assign (music.left.size(), 0.0f);
        sum.right = sum.left;

        for (const auto& band : bands)
        {
            for (size_t i = 0; i < sum.left.size(); ++i)
            {
                sum.left[i] += band.left[i];
                sum.right[i] += band.right[i];
            }
        }

        CHECK_MSG (sameBits (lowLatency.output, sum), "Low latency, way " << way);
    }
}

PROREF_TEST (dynamicsSumKeepsItsBits)
{
    // With no stereo match at work, what the engine adds up for the dynamics is meant to stay
    // the sum it was before there was a side gain: each band times its gain, low band first.
    // Here that sum is written out as the engine has it, in Mastering what the gains add to my
    // signal and in Low latency the bands themselves, with gains that are not 1 and stand
    // still. In these four runs it is the engine's output bit for bit: in each mode with no
    // stereo half, and with one whose key is off.
    //
    // The engines of stereoAtRestIsBitForBitTheDynamicsAlone all run the engine's own lines, so
    // they cannot tell how those lines are written. This test is here for the builds in which
    // the compiler makes one step of a multiply and the add after it. Tried with one such build
    // and the side term written into the dynamics' two statements: 13 % of the samples in
    // Mastering and 37 % in Low latency were other bits and this test failed, while the other
    // 44 engine tests of this file passed (the three that need the whole plug-in were not in
    // that build). (In a build that keeps the two steps apart the bits were the same either
    // way, and this test passed with the side term written in.)
    const auto input = width::music (3.0, 11, { -10.0, -8.0, -7.0, -6.0 });
    const std::array<float, numBands> gainsDb { 3.0f, -3.0f, 2.0f, -2.0f };
    static constexpr int from = 48000;

    for (const auto lowLatency : { false, true })
    {
        const auto bands = width::bandsOf (input, lowLatency ? width::Split::tree : width::Split::fir);
        const auto delay = lowLatency ? 0 : late;
        const auto own = lowLatency ? 0.0f : 1.0f;
        const auto count = input.size() - delay - from;

        for (const auto withStereo : { false, true })
        {
            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.controls.stereoOn = false;

            if (withStereo)
                player.give (bothHalves (plainGains (gainsDb), sideGains ({ -12.0f, 6.0f, 3.0f, 6.0f })));
            else
                player.give (plainGains (gainsDb));

            player.playRest (input);

            // The gains the engine says it gives, as the factors it makes of them.
            const auto shown = player.engine.getGainsDb();
            std::array<float, numBands> gain {};

            for (size_t b = 0; b < gain.size(); ++b)
            {
                CHECK_NEAR (shown[b], gainsDb[b], 1.0e-4);
                gain[b] = dsp::gainFromDb (shown[b]);
            }

            int differ = 0;

            for (int n = from; n < from + count; ++n)
            {
                const auto i = static_cast<size_t> (n), o = static_cast<size_t> (n + delay);
                float left = 0.0f, right = 0.0f;

                for (size_t b = 0; b < gain.size(); ++b)
                {
                    left += (gain[b] - own) * bands[b].left[i];
                    right += (gain[b] - own) * bands[b].right[i];
                }

                if (! lowLatency)
                {
                    left = input.left[i] + left;
                    right = input.right[i] + right;
                }

                differ += std::memcmp (&left, &player.output.left[o], sizeof (float)) != 0 ? 1 : 0;
                differ += std::memcmp (&right, &player.output.right[o], sizeof (float)) != 0 ? 1 : 0;
            }

            const auto name = lowLatency ? "Low latency" : "Mastering  ";
            CHECK_MSG (differ == 0, name << (withStereo ? ", a stereo half with its key off: " : ", no stereo half: ") << differ << " of " << 2 * count
                                         << " samples are not the bits of the dynamics' sum as written here");
            std::printf ("    %s, %s: %d of %d samples are other bits than the dynamics' own sum written out in the test\n",
                         name, withStereo ? "a stereo half with its key off" : "no stereo half                ", differ, 2 * count);
        }
    }
}

PROREF_TEST (stereoIsHeardWithTheDynamicsOff)
{
    // Mastering, the Dynamics key off, the Stereo key on. The bands are heard for the side
    // gains alone: the side that leaves is my side times the gain, and the mid is my mid.
    const auto input = width::music (4.0, 7, { -10.0, -8.0, -7.0, -6.0 });
    const auto count = input.size() - late;

    // The same gain in every band: the bands add up to my signal, so the whole side is turned
    // up by just that.
    for (const auto withDynamics : { true, false })
    {
        StereoPlayer player;
        player.controls.dynamicsOn = false;
        const auto stereo = sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f });

        if (withDynamics)
            player.give (bothHalves (compressor (0.5f, 1.6f, -34.0f), stereo));
        else
            player.give (stereoAlone (stereo));

        player.playRest (input);

        const auto dry = delayedBy (input, late);
        const auto sideDb = powerDb (differenceOf (player.output, late, count)) - powerDb (differenceOf (dry, late, count));
        const auto midApart = apartDb (monoSumOf (player.output, late, count), monoSumOf (dry, late, count));
        CHECK_MSG (std::abs (sideDb - 6.0) <= 0.001, "the side leaves " << sideDb << " dB up, for a side gain of 6 dB");
        CHECK_MSG (midApart <= -143.0, "the mid is " << midApart << " dB from my mid");

        // Sample for sample: what leaves is the plug-in's own bands of my signal, each with
        // its side 6 dB up. (That it is so from the first sample of a bounce is held in
        // stereoStartsFromItsFirstSample.)
        const auto expected = width::scaleBandSides (input, { 6.0, 6.0, 6.0, 6.0 }, width::Split::fir);
        const auto apart = largestDifference (player.output, late, expected, 0, count);
        CHECK_MSG (apart <= 5.0e-7, "the output is " << apart << " from my signal with its side 6 dB up");

        // What is shown is what is given: the side gains, and no gain of the dynamics.
        for (const auto gain : player.engine.getSideGainsDb())
            CHECK_NEAR (gain, 6.0, 1.0e-4);

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        std::printf ("    %s: with the Dynamics key off the side leaves %.5f dB up for 6 dB (limit 0.001 off), the mid %.1f dB from my mid (limit -143), the output %.1e from my signal with its side scaled (limit 5e-7)\n",
                     withDynamics ? "both halves     " : "a stereo half alone", sideDb, midApart, apart);

        // The audio stops and starts somewhere else: the same again, bit for bit. The program
        // is still the engine's.
        const auto first = player.output;
        player.engine.reset();
        player.output = {};
        player.playRest (input, 64);
        CHECK (sameBits (player.output, first));
    }

    // A gain of its own in every band: what leaves is the plug-in's own bands of my signal,
    // each band's side times its factor, added up again.
    {
        StereoPlayer player;
        player.controls.dynamicsOn = false;
        player.give (bothHalves (compressor (0.5f, 1.6f, -34.0f), sideGains ({ -12.0f, 6.0f, 3.0f, -6.0f })));
        player.playRest (input);

        const auto expected = width::scaleBandSides (input, { -12.0, 6.0, 3.0, -6.0 }, width::Split::fir);
        const auto apart = largestDifference (player.output, late, expected, 0, count);
        CHECK_MSG (apart <= 5.0e-7, "the output is " << apart << " from my signal with each band's side scaled");
        CHECK_GREATER (largestDifference (player.output, late, input, 0, count), 0.01);
        std::printf ("    a gain of its own in every band: the output is %.1e from my bands with their sides scaled (limit 5e-7)\n", apart);
    }
}

PROREF_TEST (sideGainComesAfterTheDynamicsGain)
{
    // Both halves at work at once, as one press of MATCH gives them. A band's side gain comes
    // after its dynamics gain: what the band's left and right differ by leaves times both
    // gains, what they share times the dynamics' gain alone.
    const auto input = width::music (4.0, 7, { -10.0, -8.0, -7.0, -6.0 });
    const std::array<float, numBands> gainsDb { 3.0f, -6.0f, 2.0f, -4.0f };
    const SideGains sidesDb { -12.0f, 6.0f, 3.0f, -6.0f };
    static constexpr int from = 48000;
    static constexpr double limitApart = 5.0e-7, limitLevelDb = 0.005, limitSide = 1.2e-6;

    for (const auto lowLatency : { false, true })
    {
        const auto name = lowLatency ? "Low latency" : "Mastering  ";
        const auto delay = lowLatency ? 0 : late;
        const auto count = input.size() - late - from;

        // A gain of its own in every band, which stands still, and a side gain of its own in
        // every band. Sample for sample, what leaves is the plug-in's own bands of my signal,
        // each times its gain and its side times its side gain as well, added up again.
        double apart = 0.0;

        {
            StereoPlayer player, dynamicsAlone, stereoOnly;

            for (auto* each : { &player, &dynamicsAlone, &stereoOnly })
                each->lowLatency = lowLatency;

            player.give (bothHalves (plainGains (gainsDb), sideGains (sidesDb)));
            dynamicsAlone.give (plainGains (gainsDb));
            stereoOnly.give (stereoAlone (sideGains (sidesDb)));

            for (auto* each : { &player, &dynamicsAlone, &stereoOnly })
                each->playRest (input);

            const auto shown = player.engine.getGainsDb();
            const auto shownSide = player.engine.getSideGainsDb();
            const auto bands = width::bandsOf (input, lowLatency ? width::Split::tree : width::Split::fir);
            signals::Stereo expected;
            expected.left.assign (input.left.size(), 0.0f);
            expected.right = expected.left;

            for (size_t b = 0; b < bands.size(); ++b)
            {
                CHECK_NEAR (shown[b], gainsDb[b], 1.0e-4);
                CHECK_NEAR (shownSide[b], sidesDb[b], 1.0e-4);

                const auto gain = dsp::gainFromDb (shown[b]);
                const auto more = gain * (dsp::gainFromDb (shownSide[b]) - 1.0f);

                for (size_t i = 0; i < expected.left.size(); ++i)
                {
                    const auto side = 0.5f * (bands[b].left[i] - bands[b].right[i]);
                    expected.left[i] += gain * bands[b].left[i] + more * side;
                    expected.right[i] += gain * bands[b].right[i] - more * side;
                }
            }

            apart = largestDifference (player.output, from + delay, expected, from, count);
            CHECK_MSG (apart <= limitApart, name << ": the output is " << apart << " from my bands, each times its gain and its side times its side gain (limit " << limitApart << ")");

            // (Each half was at work: what leaves is neither what the dynamics alone give nor
            // what the side gains alone give.)
            CHECK_GREATER (largestDifference (player.output, from, dynamicsAlone.output, from, count), 0.01);
            CHECK_GREATER (largestDifference (player.output, from, stereoOnly.output, from, count), 0.01);
        }

        // Every band 6 dB down by the dynamics and its side 6 dB up: the side that leaves is as
        // loud as my side, and the mid is 6 dB under my mid.
        double sideDb = 0.0, midDb = 0.0;

        {
            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.give (bothHalves (plainGains ({ -6.0f, -6.0f, -6.0f, -6.0f }), sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f })));
            player.playRest (input);

            sideDb = powerDb (differenceOf (player.output, from + delay, count)) - powerDb (differenceOf (input, from, count));
            midDb = powerDb (monoSumOf (player.output, from + delay, count)) - powerDb (monoSumOf (input, from, count));
            CHECK_MSG (std::abs (sideDb) <= limitLevelDb, name << ": the side leaves " << sideDb << " dB from my side (limit " << limitLevelDb << ")");
            CHECK_MSG (std::abs (midDb + 6.0) <= limitLevelDb, name << ": the mid leaves " << midDb << " dB from my mid, for -6 dB (limit " << limitLevelDb << " off)");
        }

        // The dynamics' gains moving with the music, and the same side gain in every band: what
        // left and right differ by is what they differ by with the dynamics alone, times the
        // side gain, sample for sample.
        float sideApart = 0.0f, largest = 0.0f;

        {
            const auto dynamics = compressor (0.5f, 1.6f, -34.0f);
            const auto factor = dsp::gainFromDb (6.0f);

            Player alone;
            alone.lowLatency = lowLatency;
            alone.give (dynamics);
            alone.playRest (input);

            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.give (bothHalves (dynamics, sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f })));
            player.playRest (input);

            const auto side = differenceOf (alone.output, 0, input.size());
            const auto wider = differenceOf (player.output, 0, input.size());

            for (size_t n = 0; n < side.size(); ++n)
            {
                sideApart = std::max (sideApart, std::abs (wider[n] - factor * side[n]));
                largest = std::max (largest, std::abs (wider[n]));
            }

            CHECK_MSG (sideApart <= limitSide, name << ": with the dynamics' gains moving the side is " << sideApart << " from the side with the dynamics alone times the side gain (limit " << limitSide << ")");

            // (The dynamics' gains were at work, and not at one value: what leaves with them
            // alone is neither my signal nor my signal at another level.)
            const auto level = powerDb (monoSumOf (alone.output, from + delay, count)) - powerDb (monoSumOf (input, from, count));
            auto levelled = input;

            for (auto* channel : { &levelled.left, &levelled.right })
                for (auto& sample : *channel)
                    sample *= static_cast<float> (signals::dbToGain (0.5 * level));

            CHECK_GREATER (largestDifference (alone.output, from + delay, levelled, from, count), 0.01);
        }

        std::printf ("    %s: the output is %.1e from my bands, each times its gain and its side times its side gain (limit %.0e); 6 dB down and sides 6 dB up: the side %+.4f dB, the mid %+.4f dB (limit %.3f off); with moving gains the side is %.1e from the dynamics' alone times the gain (limit %.1e; the largest sample is %.2f)\n",
                     name, apart, limitApart, sideDb, midDb, limitLevelDb, static_cast<double> (sideApart), limitSide, static_cast<double> (largest));
    }
}

PROREF_TEST (masteringWithNothingAtWorkIsMySignalBitForBit)
{
    // A stereo half in which every gain is 0 is no stereo half, whatever it says of itself: with
    // no dynamics beside it, it is no program. What leaves is my signal, every bit of it, the
    // numbers that are none included. In Low latency too: there a program that is held has the
    // bands added up in my signal's place, and they are my signal with its phase turned.
    const auto input = awkwardNoise (60000, 3, true);
    const SideGains none {}, gains { -6.0f, 4.0f, 3.0f, 6.0f };

    for (const auto lowLatency : { false, true })
    {
        StereoPlayer player;
        player.lowLatency = lowLatency;
        player.give (stereoAlone (sideGains (none)));
        player.playRest (input);
        CHECK_MSG (sameBits (player.output, lowLatency ? input : delayedBy (input, late)), (lowLatency ? "Low latency" : "Mastering"));

        for (const auto gain : player.engine.getSideGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);
    }

    // Mastering, with dynamics beside it and their key off: neither half is at work.
    {
        StereoPlayer player;
        player.controls.dynamicsOn = false;
        player.give (bothHalves (compressor (0.25f, 2.0f, -30.0f), sideGains (none)));
        player.playRest (input);
        CHECK (sameBits (player.output, delayedBy (input, late)));
    }

    // Mastering, the dynamics with their key off beside a stereo half that holds gains and does
    // not say it is valid: neither half is at work.
    {
        auto stereo = sideGains (gains);
        stereo.valid = false;

        StereoPlayer player;
        player.controls.dynamicsOn = false;
        player.give (bothHalves (compressor (0.25f, 2.0f, -30.0f), stereo));
        player.playRest (input);
        CHECK (sameBits (player.output, delayedBy (input, late)));
    }

    // Mastering, a stereo half alone with its key off, or at an Amount of nothing: the Dynamics
    // key is on and has nothing to play, so nothing is at work.
    for (const auto keyOff : { true, false })
    {
        StereoPlayer player;
        player.controls.stereoOn = ! keyOff;
        player.controls.stereoAmount = keyOff ? 1.0f : 0.0f;
        player.give (stereoAlone (sideGains (gains)));
        player.playRest (input);
        CHECK_MSG (sameBits (player.output, delayedBy (input, late)), (keyOff ? "the Stereo key off" : "a Stereo Amount of nothing"));
    }

    // Mastering, a stereo half that has gains for the tree's bands only: nothing of it is at
    // work in this mode, and my signal leaves bit for bit. In Low latency the same half plays.
    {
        StereoPlayer player;
        player.give (stereoAlone (sideGains (none, gains)));
        player.playRest (input);
        CHECK (sameBits (player.output, delayedBy (input, late)));

        for (const auto gain : player.engine.getSideGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        StereoPlayer other;
        other.lowLatency = true;
        other.give (stereoAlone (sideGains (none, gains)));
        other.playRest (input);
        CHECK (! sameBits (other.output, input));
        CHECK_NEAR (other.engine.getSideGainsDb()[1], 4.0, 1.0e-4);
    }

    // And the least of a gain in one band of Mastering's is something at work: the bits are
    // then no longer mine, so the checks above can tell.
    {
        StereoPlayer player;
        player.give (stereoAlone (sideGains ({ 0.0f, 0.0f, 0.01f, 0.0f }, none)));
        player.playRest (input);
        CHECK (! sameBits (player.output, delayedBy (input, late)));

        // (And with the bands heard, nothing that leaves is anything but a number, though my
        // signal here has some that are none.)
        CHECK (! allFinite (input));
        CHECK (allFinite (player.output));
    }
}

PROREF_TEST (sideGainMovesWithoutClicks)
{
    // Notes that are all side, at 50 Hz, 100 Hz and 1 kHz, while the stereo match is told what
    // it can be told: its key off and on, its Amount from nothing to all in one step, a first
    // match (each of a pair), another match, CLEAR MATCH. Each at eight places in the note's
    // period, in both modes, with the dynamics at work under it and without, for two pairs of
    // matches whose gains are as far as a side gain goes. In these cases the output steps on
    // the way, from one sample to the next, no more than five parts in a thousand further than
    // it does at rest (measured: 3.0 at the furthest, where a first match comes in over the
    // fade with sides that are 12 dB down).
    //
    // CLEAR MATCH in Low latency is given 7 in a hundred (measured: 3.3). There the tree's
    // bands are crossed with my signal, which is the same note at another phase. That fade is
    // the engine's own, with a stereo match or without: what it steps with no side gain at all
    // is held in sideGainsAddNothingToTheFadeOfTheBandsInLowLatency, below.
    //
    // The low notes are the ones that tell: a note of 50 Hz steps so little at rest that a side
    // gain moved in one go, or once a cell, steps further at once.
    struct Thing { const char* name; int which; };
    static constexpr std::array<Thing, 7> things { { { "the key off", 0 }, { "the key on", 1 }, { "the Amount from 0 to 100 % in one step", 2 },
                                                     { "a first match", 3 }, { "the other match first", 6 }, { "another match", 4 },
                                                     { "CLEAR MATCH", 5 } } };
    static constexpr double limit = 1.005, limitCleared = 1.07;
    const auto dynamics = plainGains ({ 3.0f, -2.0f, 4.0f, 1.0f });

    // Two pairs of matches: every band the same way, as far as a side gain goes; and each band
    // the other way from its neighbours.
    const std::array<std::array<StereoProgram, 2>, 2> pairs { { { sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f }), sideGains ({ -12.0f, -12.0f, -12.0f, -12.0f }) },
                                                              { sideGains ({ 6.0f, -12.0f, 6.0f, -12.0f }), sideGains ({ -12.0f, 6.0f, -12.0f, 6.0f }) } } };

    for (const auto hz : { 50.0, 100.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            double worst = 0.0, worstCleared = 0.0;
            const char* worstName = "";

            for (const auto& pair : pairs)
            {
                for (const auto withDynamics : { false, true })
                {
                    const auto first = withDynamics ? bothHalves (dynamics, pair[0]) : stereoAlone (pair[0]);
                    const auto second = withDynamics ? bothHalves (dynamics, pair[1]) : stereoAlone (pair[1]);

                    for (const auto& thing : things)
                    {
                        const auto which = thing.which;

                        const auto ratio = stepsAgainstSteady (hz, lowLatency, 2 * fade,
                            [&] (StereoPlayer& player)
                            {
                                if (which == 1)                 player.controls.stereoOn = false;
                                if (which == 2)                 player.controls.stereoAmount = 0.0f;
                                if (which != 3 && which != 6)   player.give (first);
                            },
                            [&] (StereoPlayer& player)
                            {
                                if (which == 0)                 player.controls.stereoOn = false;
                                if (which == 1)                 player.controls.stereoOn = true;
                                if (which == 2)                 player.controls.stereoAmount = 1.0f;
                                if (which == 3)                 player.give (first);
                                if (which == 4 || which == 6)   player.give (second);
                                if (which == 5)                 player.clear();
                            });

                        const auto cleared = lowLatency && which == 5;
                        const auto allowed = cleared ? limitCleared : limit;
                        CHECK_MSG (ratio <= allowed, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << (withDynamics ? ", with dynamics, " : ", ")
                                                        << thing.name << ": the output steps " << ratio << " times as far as at rest (limit " << allowed << ")");

                        if (cleared)
                        {
                            worstCleared = std::max (worstCleared, ratio);
                        }
                        else if (ratio > worst)
                        {
                            worst = ratio;
                            worstName = thing.name;
                        }
                    }
                }
            }

            std::printf ("    %4.0f Hz, %s: the furthest step on the way is %.4f times the furthest at rest (limit %.3f), for %s",
                         hz, lowLatency ? "Low latency" : "Mastering  ", worst, limit, worstName);

            if (lowLatency)
                std::printf ("; for CLEAR MATCH %.4f (limit %.2f)", worstCleared, limitCleared);

            std::printf ("\n");
        }
    }
}

PROREF_TEST (sideGainsAddNothingToTheFadeOfTheBandsInLowLatency)
{
    // In Low latency CLEAR MATCH, and the host's bypass, cross the tree's bands with my signal
    // over 30 ms. The bands add up to my signal with its phase turned, so on the way a low note
    // steps further from one sample to the next than it does at rest: that is the engine's own
    // fade, as it is with no stereo match at all. A note of 50 Hz that is all side, the measure
    // of sideGainMovesWithoutClicks:
    //   - with a program whose gains are all nothing it steps 1.104 times as far as at rest;
    //   - with a side gain in every band it steps less than that, for each gain tried, from 12 dB
    //     down to 6 dB up; the nearest to it is the smallest gain tried, 1 dB down (1.093).
    // So the side gains tried add nothing to that fade. (The fade itself is not this test's to
    // judge: with no side gain it steps further than the stereo match's own moves are let.)
    static constexpr double hz = 50.0;
    static constexpr double ownFrom = 1.07, ownTo = 1.14, limitFar = 1.07;

    const auto cleared = [] (const EngineProgram& program)
    {
        return stepsAgainstSteady (hz, true, 2 * fade,
            [&program] (StereoPlayer& player) { player.give (program); },
            [] (StereoPlayer& player) { player.clear(); });
    };

    const auto own = cleared (bothHalves (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }), {}));
    CHECK_MSG (own >= ownFrom && own <= ownTo, "with no side gain the fade steps " << own << " times as far as the note at rest (from " << ownFrom << " to " << ownTo << ")");
    std::printf ("    50 Hz, Low latency, CLEAR MATCH with no side gain: the furthest step is %.4f times the furthest at rest (from %.2f to %.2f)\n", own, ownFrom, ownTo);

    double nearest = 0.0;

    for (const auto db : { -12.0f, -6.0f, -3.0f, -1.0f, 1.0f, 3.0f, 6.0f })
    {
        const auto ratio = cleared (stereoAlone (sideGains ({ db, db, db, db })));
        nearest = std::max (nearest, ratio);
        CHECK_MSG (ratio <= own, "with a side gain of " << db << " dB the fade steps " << ratio << " times as far as at rest, and " << own << " with none");

        // As far as a side gain goes, it is well under it: sideGainMovesWithoutClicks's limit.
        if (db <= -12.0f || db >= 6.0f)
            CHECK_MSG (ratio <= limitFar, "with a side gain of " << db << " dB the fade steps " << ratio << " times as far as at rest (limit " << limitFar << ")");

        std::printf ("    with a side gain of %+3.0f dB in every band: %.4f\n", static_cast<double> (db), ratio);
    }

    // (The gains tried were not all far from none: the nearest is within 3 in a hundred of it.)
    CHECK_GREATER (nearest, own - 0.03);
}

PROREF_TEST (stereoSoundsTheSameInAnyBlockSize)
{
    // What the stereo match can be told (a match, another, CLEAR MATCH, its Amount, its key, the
    // host's bypass, the other mode, a locked plug-in, reset), each at a sample of its own, in
    // both modes and on the way between them, with the dynamics at work beside it and without.
    // In blocks of 1, 32, 480, 512 and 4096 samples the output is the same to the bit.
    const auto input = width::music (7.0, 5, { -9.0, -8.0, -6.0, -5.0 });
    const auto dynamics = compressor (0.5f, 1.5f, -34.0f);
    const auto first = bothHalves (dynamics, sideGains ({ 6.0f, -12.0f, 3.0f, -4.0f }, { -3.0f, 6.0f, -12.0f, 2.0f }));
    const auto second = stereoAlone (sideGains ({ -12.0f, 6.0f, -6.0f, 6.0f }, { 5.0f, -8.0f, 6.0f, -12.0f }));
    signals::Stereo reference;

    for (const auto blockSize : { 512, 1, 32, 480, 4096 })
    {
        StereoPlayer player (rate, blockSize);
        const auto to = [&] (int sample) { player.play (input, sample - player.output.size(), blockSize); };

        to (20000);     player.give (first);
        to (40000);     player.controls.stereoAmount = 0.4f;
        to (40700);     player.controls.stereoAmount = 0.9f;    // while the Amount is on its way
        to (50000);     player.controls.stereoOn = false;
        to (57001);     player.controls.stereoOn = true;
        to (70000);     player.give (second);
        to (70700);     player.give (first);                    // while the last one is still taking over
        to (90001);     player.bypass = true;
        to (100003);    player.bypass = false;
        to (110000);    player.controls.dynamicsOn = false;
        to (120000);    player.give (second);
        to (130000);    player.lowLatency = true;
        to (131000);    player.controls.stereoAmount = 0.6f;    // while the tree warms
        to (150000);    player.controls.stereoOn = false;
        to (160000);    player.controls.stereoOn = true;
        to (170000);    player.give (first);
        to (190000);    player.lowLatency = false;
        to (193500);    player.lowLatency = true;               // on the way across: turn round
        to (193900);    player.lowLatency = false;              // and again
        to (210000);    player.controls.dynamicsOn = true;
        to (220000);    player.clear();
        to (220500);    player.give (second);                   // before the old one has faded out
        to (240000);    player.lowLatency = true;
        to (245500);    player.controls.stereoAmount = 1.0f;    // on the way across
        to (260000);    player.locked = true;
        to (265000);    player.locked = false;
        to (266000);    player.give (first);
        to (290000);    player.clear();
        to (300000);    player.give (second);
        to (310000);    player.engine.reset();
        to (input.size());

        CHECK (allFinite (player.output));

        if (blockSize == 512)
            reference = player.output;
        else
            CHECK_MSG (sameBits (player.output, reference), "blocks of " << blockSize);
    }

    // The script did what it says: the side gains were heard, in both modes, and on a stretch
    // where the Stereo Amount was on its way.
    const auto delayed = delayedBy (input, late);
    const auto sideApart = [&] (const signals::Stereo& dry, int from, int count)
    {
        return apartDb (differenceOf (reference, from, count), differenceOf (dry, from, count));
    };

    CHECK_GREATER (sideApart (delayed, 30000, 8000), -20.0);
    CHECK_GREATER (sideApart (delayed, 40000, 1400), -20.0);
    CHECK_GREATER (sideApart (delayed, 122000, 6000), -20.0);
    CHECK_GREATER (sideApart (input, 175000, 8000), -20.0);
    CHECK_GREATER (sideApart (input, 250000, 8000), -20.0);
}

PROREF_TEST (stereoAddsNoLatency)
{
    // The side gain is a number each sample is multiplied by, and nothing that holds a sample
    // back. An impulse that is in the left channel alone comes out of both channels on the
    // sample it comes out on without a stereo match: in Mastering 2047 samples after it went
    // in, in Low latency on the sample it went in on.
    CHECK (BandEngine::latencyFor (rate, false) == late);
    CHECK (BandEngine::latencyFor (rate, true) == 0);

    signals::Stereo impulse;
    impulse.left.assign (static_cast<size_t> (late + 6000), 0.0f);
    impulse.right = impulse.left;
    impulse.left[100] = 0.5f;

    // The side of every band 6 dB up, which is twice as large, nearly: the left channel has
    // the impulse and nearly half as much again, the right has nearly half of it upside down,
    // where it had nothing.
    const auto wide = sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f });
    const auto factor = static_cast<float> (signals::dbToGain (6.0));

    for (const auto lowLatency : { false, true })
    {
        // (Low latency without a stereo match is the sum of the tree's bands only if a program
        // is held: one whose gains are nothing.)
        Player without;
        without.lowLatency = lowLatency;
        without.give (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }));
        without.playRest (impulse);

        StereoPlayer with;
        with.lowLatency = lowLatency;
        with.give (bothHalves (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }), wide));
        with.playRest (impulse);

        const auto largestAt = [] (const std::vector<float>& x)
        {
            size_t at = 0;

            for (size_t n = 0; n < x.size(); ++n)
                if (std::abs (x[n]) > std::abs (x[at]))
                    at = n;

            return static_cast<int> (at);
        };

        const auto firstSoundAt = [] (const std::vector<float>& x)
        {
            for (size_t n = 0; n < x.size(); ++n)
                if (std::abs (x[n]) > 0.0f)
                    return static_cast<int> (n);

            return -1;
        };

        const auto name = lowLatency ? "Low latency" : "Mastering";

        if (lowLatency)
        {
            CHECK_MSG (firstSoundAt (without.output.left) == 100, name << ": without a stereo match the impulse comes out at " << firstSoundAt (without.output.left));
            CHECK_MSG (firstSoundAt (with.output.left) == 100, name << ": the left channel's first sound is at " << firstSoundAt (with.output.left));
            CHECK_MSG (firstSoundAt (with.output.right) == 100, name << ": the right channel's first sound is at " << firstSoundAt (with.output.right));
        }
        else
        {
            CHECK_MSG (largestAt (without.output.left) == 100 + late, name << ": without a stereo match the impulse comes out at " << largestAt (without.output.left));
            CHECK_MSG (largestAt (with.output.left) == 100 + late, name << ": the left channel's impulse comes out at " << largestAt (with.output.left));
            CHECK_MSG (largestAt (with.output.right) == 100 + late, name << ": the right channel's impulse comes out at " << largestAt (with.output.right));
        }

        // And sample for sample: what left and right differ by is what they differ by without
        // the stereo match, times the gain, on the same sample.
        const auto side = differenceOf (without.output, 0, impulse.size());
        const auto wider = differenceOf (with.output, 0, impulse.size());
        float apart = 0.0f, largest = 0.0f;

        for (size_t n = 0; n < side.size(); ++n)
        {
            apart = std::max (apart, std::abs (wider[n] - factor * side[n]));
            largest = std::max (largest, std::abs (side[n]));
        }

        CHECK_GREATER (largest, 0.05f);
        CHECK_MSG (apart <= 2.0e-7f, name << ": the side is " << apart << " from the side without a stereo match times the gain, sample for sample");
        std::printf ("    %s: left less right is within %.1e of the same without a stereo match times the gain, sample for sample (limit 2e-7; the largest sample is %.2f)\n",
                     lowLatency ? "Low latency" : "Mastering  ", static_cast<double> (apart), static_cast<double> (largest));
    }
}

PROREF_TEST (stereoProgramComesAndGoesWithoutAllocating)
{
    // A program with a stereo half arrives, another takes over, it is cleared, in both modes:
    // the audio thread asks for no memory and gives none back. What it has finished with it
    // hands back for another thread to free.
    const auto input = width::music (6.0, 15, { -9.0, -8.0, -6.0, -5.0 });
    const auto dynamics = compressor (0.5f, 1.5f, -34.0f);
    const auto first = bothHalves (dynamics, sideGains ({ 6.0f, -12.0f, 3.0f, -4.0f }, { -3.0f, 6.0f, -12.0f, 2.0f }));
    const auto second = stereoAlone (sideGains ({ -12.0f, 6.0f, -6.0f, 6.0f }, { 5.0f, -8.0f, 6.0f, -12.0f }));
    auto work = input;
    int position = 0;

    {
        StereoPlayer player;

        // (Counted before it is checked: the check itself may ask.)
        const auto quiet = [&] (int count, const char* when)
        {
            int asked = 0, givenBack = 0;

            {
                const juce::ScopedNoDenormals noDenormals;
                const test::AllocationCount memory;

                for (int done = 0; done < count; done += 512)
                {
                    auto* l = work.left.data() + position + done;
                    auto* r = work.right.data() + position + done;

                    if (player.locked)
                        player.engine.processLocked (l, r, 512, player.lowLatency);
                    else
                        player.engine.process (l, r, 512, player.lowLatency, player.bypass, player.controls);
                }

                asked = memory.count();
                givenBack = memory.frees();
            }

            position += count;
            CHECK_MSG (asked == 0 && givenBack == 0, when << ": " << asked << " allocations and " << givenBack << " frees on the audio thread");
        };

        quiet (10240, "no program yet");
        player.give (first);
        quiet (10240, "a program with both halves arrives");
        player.give (second);
        quiet (10240, "a stereo half alone takes over");
        player.controls.stereoOn = false;
        quiet (10240, "the Stereo key off");
        player.controls.stereoOn = true;
        player.lowLatency = true;
        quiet (10240, "the other mode");
        player.give (first);
        player.controls.stereoAmount = 0.5f;
        quiet (10240, "another program, and another Amount");
        player.lowLatency = false;
        player.bypass = true;
        quiet (10240, "the mode back, bypassed");
        player.bypass = false;
        player.clear();
        quiet (10240, "cleared");
        player.give (second);
        quiet (10240, "a program again");
        player.locked = true;
        quiet (10240, "locked");
        player.locked = false;
        player.give (stereoAlone (sideGains ({ 0.0f, 0.0f, 0.0f, 0.0f })));
        quiet (10240, "unlocked, and given a stereo half of nothing");
        player.give (first);
        quiet (10240, "a program after that");
    }

    // Many programs, each with a stereo half, with nobody collecting in between but the giving
    // itself, on an engine that is made and gone again while everything on this thread is
    // counted. The audio thread asks for nothing and gives nothing back; and once the engine
    // is gone, all that was asked for has been given back: no program was dropped on the way.
    int made = 0, givenBack = 0, onTheAudioThread = 0;

    {
        const juce::ScopedNoDenormals noDenormals;
        const test::AllocationCount memory;

        {
            StereoPlayer player;

            for (int i = 0; i < 200; ++i)
            {
                if (i % 3 == 2)
                    player.clear();
                else
                    player.give (i % 2 == 0 ? first : second);

                const auto before = memory.count() + memory.frees();
                player.engine.process (work.left.data() + position, work.right.data() + position, 512, i % 40 >= 20, false, player.controls);
                onTheAudioThread += memory.count() + memory.frees() - before;
                position += 512;
            }
        }

        made = memory.count();
        givenBack = memory.frees();
    }

    CHECK_MSG (onTheAudioThread == 0, onTheAudioThread << " allocations and frees on the audio thread while programs came and went");
    CHECK_MSG (made >= 200 && made == givenBack, made << " allocations and " << givenBack << " frees from the engine's making to its end");
    CHECK (position <= work.size());
    CHECK (allFinite (work));
}

PROREF_TEST (aNewStereoMatchCrossesOverInThirtyMilliseconds)
{
    // Another program while one plays. Each band's side gain goes from the gain it has to the
    // one the new program gives it in a straight line, in dB, over 45 cells (30 ms), and not at
    // once: as the dynamics' gains do, and in the same cells.
    const auto input = width::music (4.0, 6, { -9.0, -8.0, -6.0, -5.0 });
    const SideGains up { 6.0f, -3.0f, 4.0f, -12.0f }, down { -12.0f, 5.0f, -6.0f, 6.0f };
    const SideGains upTree { -2.0f, 6.0f, -12.0f, 3.0f }, downTree { 6.0f, -9.0f, 5.0f, -4.0f };
    const auto cell = DynamicsLayout::cellSamples (rate);

    const auto shows = [] (const Player& player, const SideGains& db, float share)
    {
        auto right = true;

        for (size_t b = 0; b < db.size(); ++b)
            right = right && std::abs (player.engine.getSideGainsDb()[b] - share * db[b]) <= 1.0e-4f;

        return right;
    };

    for (const auto lowLatency : { false, true })
    {
        const auto& from = lowLatency ? upTree : up;
        const auto& to = lowLatency ? downTree : down;

        // The first program arrives while audio runs, and the Amount has been moved since:
        // the gain a band has when the second arrives is not the one it started with.
        StereoPlayer player;
        player.lowLatency = lowLatency;
        player.controls.stereoAmount = 0.5f;
        player.play (input, 9600);
        player.give (stereoAlone (sideGains (up, upTree)));
        player.play (input, 9600);
        CHECK (shows (player, from, 0.5f));
        player.controls.stereoAmount = 1.0f;
        player.play (input, 9600);
        CHECK (shows (player, from, 1.0f));

        player.give (stereoAlone (sideGains (down, downTree)));
        float largestMove = 0.0f, offTheLine = 0.0f;
        auto before = player.engine.getSideGainsDb();
        int cellsUntilThere = 0;

        for (int played = 0; played < 60; ++played)
        {
            player.play (input, cell, cell);
            const auto now = player.engine.getSideGainsDb();

            for (size_t b = 0; b < now.size(); ++b)
            {
                // Where the straight line from one program's gain to the other's stands after
                // this many cells.
                const auto line = from[b] + (to[b] - from[b]) * static_cast<float> (std::min (played + 1, 45)) / 45.0f;
                largestMove = std::max (largestMove, std::abs (now[b] - before[b]) / std::abs (to[b] - from[b]));
                offTheLine = std::max (offTheLine, std::abs (now[b] - line));
            }

            if (cellsUntilThere == 0 && shows (player, to, 1.0f))
                cellsUntilThere = played + 1;

            before = now;
        }

        const auto name = lowLatency ? "Low latency" : "Mastering  ";
        CHECK_MSG (cellsUntilThere == 45, name << ": the new program has taken over after " << cellsUntilThere << " cells");
        CHECK_MSG (largestMove <= 1.01f / 45.0f, name << ": the furthest a side gain goes in one cell is " << largestMove << " of the way");
        CHECK_MSG (offTheLine <= 1.0e-4f, name << ": a side gain is " << offTheLine << " dB off the straight line");
        std::printf ("    %s: the new program's side gains are there after %d cells (45), the furthest they go in one cell is %.4f of the way (1/45 = 0.0222), %.1e dB off the line (limit 1e-4)\n",
                     name, cellsUntilThere, static_cast<double> (largestMove), static_cast<double> (offTheLine));
    }

    // Low latency: the bands go on being all that is heard while the new program takes over.
    // Were they crossed with my signal a second time, as they are when a first program arrives,
    // a signal that is the same left and right would show it: a side gain does nothing to
    // such a signal, so with the same dynamics in both programs, and those a gain that stands
    // still, every bit of it is the bit that leaves when no second program arrives at all.
    {
        auto mono = dynamic::steppedNoise (3.0, 21);
        mono.right = mono.left;
        const auto dynamics = plainGains ({ 3.0f, -2.0f, 4.0f, 1.0f });

        for (const auto lowLatency : { false, true })
        {
            std::array<signals::Stereo, 2> outputs;

            for (size_t run = 0; run < outputs.size(); ++run)
            {
                StereoPlayer player;
                player.lowLatency = lowLatency;
                player.give (bothHalves (dynamics, sideGains (up, upTree)));
                player.play (mono, 48000);

                if (run == 1)
                    player.give (bothHalves (dynamics, sideGains (down, downTree)));

                player.playRest (mono);
                outputs[run] = player.output;
            }

            CHECK_MSG (sameBits (outputs[1], outputs[0]), (lowLatency ? "Low latency" : "Mastering"));

            // (And what leaves is not my signal: the bands were heard.)
            CHECK (! sameBits (outputs[0], 60000, lowLatency ? mono : delayedBy (mono, late), 60000, 4800));
        }
    }

    // And nothing of it is heard as a click: notes that are all side step no further on the way
    // than they do at rest. (The Amount has been moved since the first program arrived, as
    // above: a band is not at the gain it started with.)
    static constexpr double limit = 1.001;

    for (const auto hz : { 50.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            const auto ratio = stepsAgainstSteady (hz, lowLatency, 2 * fade,
                [&] (StereoPlayer& player)
                {
                    player.controls.stereoAmount = 0.5f;
                    player.give (stereoAlone (sideGains (up, upTree)));
                },
                [&] (StereoPlayer& player) { player.give (stereoAlone (sideGains (down, downTree))); },
                [] (StereoPlayer& player) { player.controls.stereoAmount = 1.0f; });

            CHECK_MSG (ratio <= limit, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ": the output steps " << ratio << " times as far as at rest");
            std::printf ("    %4.0f Hz, %s: on the way from one program to the next the furthest step is %.4f times the furthest at rest (limit %.3f)\n",
                         hz, lowLatency ? "Low latency" : "Mastering  ", ratio, limit);
        }
    }
}

PROREF_TEST (sideGainsShownAreThoseGiven)
{
    // What the window is shown of the side gains: the program's gain for each band in the mode
    // that plays, times the Stereo Amount, while the bands are heard. And nothing while they
    // are not.
    const auto input = width::music (9.0, 11, { -9.0, -8.0, -6.0, -5.0 });
    const SideGains linear { 3.0f, -2.0f, 6.0f, -12.0f }, tree { -4.0f, 5.0f, -1.5f, 2.5f };
    const auto program = stereoAlone (sideGains (linear, tree));

    const auto shows = [] (const Player& player, const SideGains& db, float share)
    {
        auto right = true;

        for (size_t b = 0; b < db.size(); ++b)
            right = right && std::abs (player.engine.getSideGainsDb()[b] - share * db[b]) <= 1.0e-4f;

        return right;
    };

    for (const auto lowLatency : { false, true })
    {
        const auto& own = lowLatency ? tree : linear;
        const auto& other = lowLatency ? linear : tree;

        StereoPlayer player;
        player.lowLatency = lowLatency;
        player.play (input, 9600);
        CHECK (shows (player, own, 0.0f));

        player.give (program);
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));

        // The Amount scales the decibels, and is 30 ms on its way.
        player.controls.stereoAmount = 0.25f;
        player.play (input, fade / 2, 720);
        const auto half = player.engine.getSideGainsDb();

        for (size_t b = 0; b < half.size(); ++b)
            CHECK_NEAR (half[b], 0.625f * own[b], 0.02 * std::abs (own[b]));

        player.play (input, 4800);
        CHECK (shows (player, own, 0.25f));
        player.controls.stereoAmount = 1.0f;
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));

        // An Amount over 100 % is 100 %.
        player.controls.stereoAmount = 3.0f;
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));
        player.controls.stereoAmount = 1.0f;

        // Its key off, and bypassed: nothing is given, and nothing is shown.
        player.controls.stereoOn = false;
        player.play (input, 4800);
        CHECK (shows (player, own, 0.0f));
        player.controls.stereoOn = true;
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));
        player.bypass = true;
        player.play (input, 4800);
        CHECK (shows (player, own, 0.0f));
        player.bypass = false;
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));

        // While the bands go out over the fade, and while they come in, what is shown is the
        // side gain itself, whole, for as long as anything of the bands is heard: half way out,
        // on the last sample of the way out, and half way in. Then, with nothing heard, exactly
        // nothing. (The dynamics' gain shown beside it is scaled by the fade; a side gain shown
        // at half its decibels would be a gain that no band is given.)
        player.bypass = true;
        player.play (input, fade / 2, 720);
        CHECK (shows (player, own, 1.0f));
        player.play (input, fade / 2 - 1, 719);
        CHECK (shows (player, own, 1.0f));
        player.play (input, 1);

        for (const auto gain : player.engine.getSideGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        player.bypass = false;
        player.play (input, fade / 2, 720);
        CHECK (shows (player, own, 1.0f));
        player.play (input, 4800);

        // The Dynamics key is not the stereo match's.
        player.controls.dynamicsOn = false;
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));
        player.controls.dynamicsOn = true;

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        // The other mode: the gains shown are the other split's once that mode plays.
        player.lowLatency = ! lowLatency;
        player.play (input, std::max (firWarm, treeWarm) + 2 * fade);
        CHECK (shows (player, other, 1.0f));
        player.lowLatency = lowLatency;
        player.play (input, std::max (firWarm, treeWarm) + 2 * fade);
        CHECK (shows (player, own, 1.0f));

        // Locked: nothing from the first locked block on. Unlocked: the gains again, once the
        // split is warm and they are heard.
        player.locked = true;
        player.play (input, 512);
        CHECK (shows (player, own, 0.0f));
        player.locked = false;
        player.play (input, std::max (firWarm, treeWarm) + 2 * fade);
        CHECK (shows (player, own, 1.0f));

        // Cleared: nothing, once the fade is over.
        player.clear();
        player.play (input, 2 * fade);
        CHECK (shows (player, own, 0.0f));

        // A program that has no stereo half: nothing.
        player.give (plainGains ({ 3.0f, 3.0f, 3.0f, 3.0f }));
        player.play (input, 4800);
        CHECK (shows (player, own, 0.0f));
        CHECK_NEAR (player.engine.getGainsDb()[0], 3.0, 1.0e-4);

        // And after reset(), before any audio: nothing.
        player.give (program);
        player.play (input, 4800);
        CHECK (shows (player, own, 1.0f));
        player.engine.reset();
        CHECK (shows (player, own, 0.0f));
    }
}

PROREF_TEST (sideStaysInStepWithMidAcrossCrossovers)
{
    // Neighbouring bands with side gains as far apart as 12 dB, and notes on the crossovers
    // and between them, in the left channel alone: such a note is as much side as mid. What
    // comes out has its side at another level, and exactly in step with its mid. The side
    // goes through the same split as the mid and through no filter of its own.
    static constexpr double limitDegrees = 0.00002;     // (what is measured is the rounding of the measure itself)
    static constexpr int from = 48000, count = 96000;

    for (const auto lowLatency : { false, true })
    {
        double worst = 0.0;

        for (const auto& gains : { SideGains { 6.0f, -6.0f, 6.0f, -6.0f }, SideGains { -6.0f, 6.0f, -6.0f, 6.0f } })
        {
            for (const auto hz : { 60.0, 120.0, 240.0, 800.0, 5000.0 })
            {
                auto input = signals::sine (rate, hz, -6.0, 3.1);
                std::fill (input.right.begin(), input.right.end(), 0.0f);

                StereoPlayer player;
                player.lowLatency = lowLatency;
                player.give (stereoAlone (sideGains (gains)));
                player.playRest (input);

                const auto mid = partialAt (monoSumOf (player.output, 0, player.output.size()), hz, from, count);
                const auto side = partialAt (differenceOf (player.output, 0, player.output.size()), hz, from, count);
                auto degrees = (std::atan2 (side.cosine, side.sine) - std::atan2 (mid.cosine, mid.sine)) * 180.0 / signals::pi;
                degrees = std::abs (std::remainder (degrees, 360.0));
                worst = std::max (worst, degrees);

                CHECK_MSG (degrees <= limitDegrees, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ": the side is " << degrees
                                                       << " degrees out of step with the mid (limit " << limitDegrees << ")");

                // The gains were at work: the side is not at the mid's level.
                CHECK_GREATER (std::abs (side.peakDb() - mid.peakDb()), 1.0);
            }
        }

        std::printf ("    %s: with neighbouring bands 12 dB apart, at the notes tried, the side is %.7f degrees out of step with the mid at the furthest (limit %.5f)\n",
                     lowLatency ? "Low latency" : "Mastering  ", worst, limitDegrees);
    }
}

PROREF_TEST (latencyModeChangeWithAStereoMatchDoesNotClick)
{
    // A stereo match at 100 % that gives the third band's side 6 dB in the linear-phase split
    // and 4 dB in the tree, and notes of 1 kHz and 2 kHz that are all side. From Mastering to
    // Low latency and back, at eight places in the note's period.
    const SideGains linear { 0.0f, 0.0f, 6.0f, 0.0f }, tree { 0.0f, 0.0f, 4.0f, 0.0f };
    const auto program = stereoAlone (sideGains (linear, tree));
    static constexpr double limit = 1.002, limitApart = 6.0e-7;

    for (const auto hz : { 1000.0, 2000.0 })
    {
        for (const auto toLowLatency : { true, false })
        {
            const auto name = toLowLatency ? "Mastering to Low latency" : "Low latency to Mastering";
            const auto warm = toLowLatency ? treeWarm : firWarm;

            // Nowhere on the way, while the new mode's split warms and while the two are
            // crossed, does the output step further than it does at rest in one mode or the other.
            const auto ratio = stepsAgainstSteady (hz, ! toLowLatency, warm + fade,
                [&] (StereoPlayer& player) { player.give (program); },
                [&] (StereoPlayer& player) { player.lowLatency = toLowLatency; });

            CHECK_MSG (ratio <= limit, hz << " Hz, " << name << ": the output steps " << ratio << " times as far as at rest (limit " << limit << ")");

            // The path that comes in has its side gains where they belong from its first
            // sample. So what is heard on the way across is the one mode's sound crossed
            // with the other's in a straight line, and nothing else: an engine that stays in
            // the old mode, and one that was in the new mode all along, say what the two are.
            const auto input = sideSine (hz, -6.0, 1.0);
            double apart = 0.0, firstCells = 0.0;

            for (int place = 0; place < 8; ++place)
            {
                const auto at = 19200 + static_cast<int> (std::lround (rate / hz * place / 8.0));

                StereoPlayer stays, fresh, switching;
                stays.lowLatency = switching.lowLatency = ! toLowLatency;
                fresh.lowLatency = toLowLatency;

                for (auto* player : { &stays, &fresh, &switching })
                    player->give (program);

                stays.playRest (input);
                fresh.playRest (input);
                switching.play (input, at);
                switching.lowLatency = toLowLatency;

                // The side gains shown are those of the mode that plays. One sample before the
                // way over ends that is still the old one; at its end, and 30 ms after it, they
                // are the other split's.
                const auto& old = toLowLatency ? linear : tree;
                const auto& wanted = toLowLatency ? tree : linear;
                const auto shows = [&switching] (const SideGains& gains)
                {
                    const auto shown = switching.engine.getSideGainsDb();
                    auto same = true;

                    for (size_t b = 0; b < shown.size(); ++b)
                        same = same && std::abs (shown[b] - gains[b]) <= 1.0e-4f;

                    return same;
                };

                switching.play (input, warm + fade - 1);
                CHECK (shows (old));
                switching.play (input, 1);
                CHECK (shows (wanted));
                switching.play (input, fade);
                CHECK (shows (wanted));
                switching.play (input, fade);

                // Until the new split is warm, nothing but the old mode is heard.
                CHECK (sameBits (switching.output, 0, stays.output, 0, at + warm));

                apart = std::max (apart, offTheCross (switching.output, stays.output, fresh.output, at + warm, fade));
                firstCells = std::max (firstCells, offTheCross (switching.output, stays.output, fresh.output, at + warm, 3 * DynamicsLayout::cellSamples (rate)));

                // And after the way over, the new mode alone.
                CHECK_LESS (largestDifference (switching.output, at + warm + fade, fresh.output, at + warm + fade, 2 * fade), limitApart);
            }

            CHECK_MSG (apart <= limitApart, hz << " Hz, " << name << ": on the way across the output is " << apart
                                               << " from the two modes crossed in a straight line (limit " << limitApart << ")");
            std::printf ("    %4.0f Hz, %s: the furthest step is %.4f times the furthest at rest (limit %.3f); the output is within %.1e of the two modes crossed in a straight line (limit %.0e), %.1e in the first three cells\n",
                         hz, name, ratio, limit, apart, limitApart, firstCells);
        }
    }
}

PROREF_TEST (hostBypassFadesAStereoMatchOut)
{
    // The host's bypass with a stereo match at work and the Dynamics key off: the side gains
    // go out over the fade, and then what leaves is my signal, every bit of it, the numbers
    // that are none included. In Mastering as late as ever.
    const auto input = awkwardNoise (72000, 9, true);
    const auto stereo = sideGains ({ -12.0f, 6.0f, 3.0f, 6.0f }, { 6.0f, -12.0f, 6.0f, -5.0f });

    for (const auto lowLatency : { false, true })
    {
        for (const auto alone : { true, false })
        {
            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.controls.dynamicsOn = false;
            player.give (alone ? stereoAlone (stereo) : bothHalves (compressor (0.5f, 1.6f, -34.0f), stereo));
            player.play (input, 24000);
            player.bypass = true;
            player.playRest (input);

            const auto dry = lowLatency ? input : delayedBy (input, late);
            const auto name = lowLatency ? "Low latency" : "Mastering";

            // The side gains were heard until then, and what leaves from the fade's last
            // sample on is my signal. (The fade took its time: it is not my signal before.)
            CHECK_MSG (! sameBits (player.output, 20000, dry, 20000, 4000), name);
            CHECK_MSG (! sameBits (player.output, 24000 + fade - 200, dry, 24000 + fade - 200, 199), name);
            CHECK_MSG (sameBits (player.output, 24000 + fade - 1, dry, 24000 + fade - 1, input.size() - 24000 - fade + 1), name);

            for (const auto gain : player.engine.getSideGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);

            // Out of bypass they are back.
            player.bypass = false;
            player.output.left.resize (48000);
            player.output.right.resize (48000);
            player.playRest (input);
            CHECK_MSG (! sameBits (player.output, 60000, dry, 60000, 4000), name);
            CHECK_NEAR (player.engine.getSideGainsDb()[1], lowLatency ? -12.0 : 6.0, 1.0e-4);
        }
    }

    // And neither way is heard as a click: notes that are all side step no further on the way
    // than they do at rest. (Into bypass in Low latency the tree's bands are crossed with my
    // signal, as for CLEAR MATCH in sideGainMovesWithoutClicks, and are given what that is.)
    static constexpr double limit = 1.004, limitCrossed = 1.07;

    for (const auto hz : { 50.0, 100.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            const auto into = stepsAgainstSteady (hz, lowLatency, 2 * fade,
                [&] (StereoPlayer& player)
                {
                    player.controls.dynamicsOn = false;
                    player.give (stereoAlone (stereo));
                },
                [] (StereoPlayer& player) { player.bypass = true; });

            const auto outOf = stepsAgainstSteady (hz, lowLatency, 2 * fade,
                [&] (StereoPlayer& player)
                {
                    player.controls.dynamicsOn = false;
                    player.bypass = true;
                    player.give (stereoAlone (stereo));
                },
                [] (StereoPlayer& player) { player.bypass = false; });

            const auto allowed = lowLatency ? limitCrossed : limit;
            const auto name = lowLatency ? "Low latency" : "Mastering  ";
            CHECK_MSG (into <= allowed, hz << " Hz, " << name << ": into bypass the output steps " << into << " times as far as at rest (limit " << allowed << ")");
            CHECK_MSG (outOf <= allowed, hz << " Hz, " << name << ": out of bypass the output steps " << outOf << " times as far as at rest (limit " << allowed << ")");
            std::printf ("    %4.0f Hz, %s: into bypass the furthest step is %.4f times the furthest at rest, out of it %.4f (limit %.3f)\n",
                         hz, name, into, outOf, allowed);
        }
    }
}

PROREF_TEST (stereoAmountThatIsNotANumberIsNothing)
{
    // A Stereo Amount that is not a number, or is without end, or is less than nothing, is an
    // Amount of nothing: every bit that leaves is the bit that leaves an engine given no stereo
    // half at all, and nothing that leaves is anything but a number.
    const auto input = width::music (3.0, 13, { -9.0, -8.0, -6.0, -5.0 });
    const auto dynamics = compressor (0.5f, 1.6f, -34.0f);
    const auto stereo = sideGains ({ -12.0f, 6.0f, 3.0f, 6.0f });
    static constexpr float notANumber = std::numeric_limits<float>::quiet_NaN();
    static constexpr float endless = std::numeric_limits<float>::infinity();

    for (const auto lowLatency : { false, true })
    {
        Player absent;
        absent.lowLatency = lowLatency;
        absent.give (dynamics);
        absent.playRest (input);

        for (const auto amount : { notANumber, endless, -endless, -1.0f })
        {
            const auto name = lowLatency ? "Low latency" : "Mastering";

            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.controls.stereoAmount = amount;
            player.give (bothHalves (dynamics, stereo));
            player.playRest (input);
            CHECK_MSG (allFinite (player.output), name << ", an Amount of " << amount);
            CHECK_MSG (sameBits (player.output, absent.output), name << ", an Amount of " << amount);

            for (const auto gain : player.engine.getSideGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);

            // While a stereo match plays: it goes out as for an Amount of nothing, and once it
            // is out the bits are those of no stereo half again.
            StereoPlayer later;
            later.lowLatency = lowLatency;
            later.give (bothHalves (dynamics, stereo));
            later.play (input, 48000);
            CHECK (! sameBits (later.output, 40000, absent.output, 40000, 8000));
            later.controls.stereoAmount = amount;
            later.playRest (input);
            CHECK_MSG (allFinite (later.output), name << ", an Amount of " << amount << " while a match plays");

            const auto from = 48000 + fade + 3 * DynamicsLayout::cellSamples (rate);
            CHECK_MSG (sameBits (later.output, from, absent.output, from, input.size() - from), name << ", an Amount of " << amount << " while a match plays");

            // And back to a number: the match plays again.
            later.controls.stereoAmount = 1.0f;
            later.output.left.resize (96000);
            later.output.right.resize (96000);
            later.playRest (input);
            CHECK (allFinite (later.output));
            CHECK (! sameBits (later.output, 110000, absent.output, 110000, 8000));
        }
    }
}

PROREF_TEST (stereoHalfThatCannotBePlayedIsNoStereoHalf)
{
    // A stereo half is played only if every gain in it is a number that a side gain may be,
    // from 12 dB down to 6 dB up, and it says it is one. Any other is no stereo half: the
    // dynamics beside it play as if it were not there, bit for bit, and nothing that leaves is
    // anything but a number. (The audio thread makes a factor of each gain without looking at
    // it again.)
    const auto input = width::music (2.0, 17, { -9.0, -8.0, -6.0, -5.0 });
    const auto dynamics = compressor (0.5f, 1.6f, -34.0f);
    const SideGains good { -6.0f, 4.0f, 3.0f, 5.0f };

    for (const auto lowLatency : { false, true })
    {
        const auto name = lowLatency ? "Low latency" : "Mastering";

        Player absent;
        absent.lowLatency = lowLatency;
        absent.give (dynamics);
        absent.playRest (input);

        for (const auto bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                                6.01f, -12.01f, 1.0e30f })
        {
            // The bad gain in the split that plays, and in the one that does not.
            for (size_t split = 0; split < 2; ++split)
            {
                auto stereo = sideGains (good);
                stereo.sideDb[2][split] = bad;

                StereoPlayer player;
                player.lowLatency = lowLatency;
                player.give (bothHalves (dynamics, stereo));
                player.playRest (input);
                CHECK_MSG (allFinite (player.output), name << ", a side gain of " << bad << " dB in split " << split);
                CHECK_MSG (sameBits (player.output, absent.output), name << ", a side gain of " << bad << " dB in split " << split);

                for (const auto gain : player.engine.getSideGainsDb())
                    CHECK_NEAR (gain, 0.0, 0.0);

                // Alone, it is no program at all: my signal, bit for bit.
                StereoPlayer other;
                other.lowLatency = lowLatency;
                other.give (stereoAlone (stereo));
                other.playRest (input);
                CHECK_MSG (sameBits (other.output, lowLatency ? input : delayedBy (input, late)), name << ", a side gain of " << bad << " dB alone");
            }
        }

        // One that does not say it is valid, with gains in it that could be played.
        {
            auto stereo = sideGains (good);
            stereo.valid = false;

            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.give (bothHalves (dynamics, stereo));
            player.playRest (input);
            CHECK_MSG (sameBits (player.output, absent.output), name << ", a stereo half that is not valid");
        }

        // And the limits themselves are side gains: such a half is played.
        {
            const SideGains limits { dsp::StereoLayout::narrowMaxDb, dsp::StereoLayout::widenMaxDb, dsp::StereoLayout::narrowMaxDb, dsp::StereoLayout::widenMaxDb };

            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.give (bothHalves (dynamics, sideGains (limits)));
            player.playRest (input);
            CHECK (allFinite (player.output));
            CHECK (! sameBits (player.output, absent.output));

            for (size_t b = 0; b < limits.size(); ++b)
                CHECK_NEAR (player.engine.getSideGainsDb()[b], limits[b], 1.0e-4);
        }
    }
}

PROREF_TEST (stereoStartsFromItsFirstSample)
{
    // A bounce starts at the first sample: with a stereo match given before any audio, the
    // side gains are in full on the first sample that leaves, and no cell is spent getting
    // there. What leaves is the plug-in's own bands of my signal, each band's side times its
    // factor, added up again.
    const auto input = width::music (2.0, 19, { -9.0, -8.0, -6.0, -5.0 });
    const SideGains linear { -12.0f, 6.0f, 3.0f, -6.0f }, tree { 6.0f, -12.0f, 6.0f, -5.0f };
    const auto program = stereoAlone (sideGains (linear, tree));
    static constexpr double limitApart = 5.0e-7;
    const auto cell = DynamicsLayout::cellSamples (rate);

    for (const auto lowLatency : { false, true })
    {
        const auto name = lowLatency ? "Low latency" : "Mastering  ";
        const auto from = lowLatency ? 0 : late;
        const auto& own = lowLatency ? tree : linear;

        // (Mastering is late: what leaves first is what the split gives before my first sample
        // is through it. That is compared too, against the same bands of my signal with as
        // much silence in front of it.)
        const auto dry = lowLatency ? input : delayedBy (input, late);
        const auto expected = width::scaleBandSides (dry, { static_cast<double> (own[0]), static_cast<double> (own[1]), static_cast<double> (own[2]), static_cast<double> (own[3]) },
                                                     lowLatency ? width::Split::tree : width::Split::fir);

        StereoPlayer player;
        player.lowLatency = lowLatency;
        player.give (program);
        player.playRest (input);

        // In the first two cells, where a side gain that started from nothing would still be
        // on its way; and in all of it, from the first sample that leaves. (Mastering's last
        // 2047 samples are left out: the silence in front pushed that much of my signal out of
        // what they are compared with.)
        const auto atOnce = largestDifference (player.output, from, expected, from, 2 * cell);
        const auto whole = largestDifference (player.output, 0, expected, 0, input.size() - from);
        CHECK_GREATER (largestDifference (player.output, from, dry, from, 2 * cell), 0.01);
        CHECK_MSG (atOnce <= limitApart, name << ": in the first two cells the output is " << atOnce << " from my bands with their sides scaled");
        CHECK_MSG (whole <= limitApart, name << ": the output is " << whole << " from my bands with their sides scaled");
        std::printf ("    %s: from its first sample the output is within %.1e of my bands with their sides scaled, %.1e in the first two cells (limit %.0e)\n",
                     name, whole, atOnce, limitApart);

        // A plug-in that was locked and is not any more, while audio runs: the split warms, then
        // the bands come in over the fade with their side gains in full from the first sample
        // of it. So what is heard on the way is my signal crossed in a straight line with what
        // an engine gives that had the match all along.
        static constexpr int unlockedAt = 24000;
        const auto warm = lowLatency ? treeWarm : firWarm;

        StereoPlayer unlocked;
        unlocked.lowLatency = lowLatency;
        unlocked.locked = true;
        unlocked.give (program);
        unlocked.play (input, unlockedAt);
        unlocked.locked = false;
        unlocked.playRest (input);
        CHECK (sameBits (unlocked.output, 0, dry, 0, unlockedAt + warm));

        const auto apart = offTheCross (unlocked.output, dry, player.output, unlockedAt + warm, fade);
        CHECK_MSG (apart <= limitApart, name << ": coming in after a locked plug-in the output is " << apart << " from my signal crossed with the match");
        CHECK_LESS (largestDifference (unlocked.output, unlockedAt + warm + fade, player.output, unlockedAt + warm + fade, 9600), limitApart);
        std::printf ("    %s: coming in after a locked plug-in the output is within %.1e of my signal crossed with the match in a straight line (limit %.0e)\n",
                     name, apart, limitApart);
    }
}

PROREF_TEST (stereoMatchAloneLeavesTheDynamicsOut)
{
    // A program may hold a stereo half alone. Its dynamics half then says it is not valid, and
    // the numbers that stand in it are not played. The case tried: with a compressor's numbers
    // left in such a half, every bit that leaves is the bit that leaves with nothing in it, and
    // the gains shown are nothing. (The same numbers in a half that says it is valid are heard.)
    const auto input = width::music (2.0, 23, { -9.0, -8.0, -6.0, -5.0 });
    const auto stereo = sideGains ({ -6.0f, 4.0f, 3.0f, 5.0f }, { 5.0f, -7.0f, 2.0f, -3.0f });
    const auto valid = compressor (0.5f, 1.6f, -34.0f);
    auto leftOver = valid;
    leftOver.valid = false;

    for (const auto lowLatency : { false, true })
    {
        const auto name = lowLatency ? "Low latency" : "Mastering";

        StereoPlayer plain, player, heard;

        for (auto* each : { &plain, &player, &heard })
            each->lowLatency = lowLatency;

        plain.give (stereoAlone (stereo));
        player.give (bothHalves (leftOver, stereo));
        heard.give (bothHalves (valid, stereo));

        for (auto* each : { &plain, &player, &heard })
            each->playRest (input);

        CHECK_MSG (sameBits (player.output, plain.output), name);
        CHECK_MSG (! sameBits (heard.output, plain.output), name);

        for (const auto gain : player.engine.getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        CHECK_NEAR (player.engine.getSideGainsDb()[1], lowLatency ? -7.0 : 4.0, 1.0e-4);
    }

    // Mastering, such a program with the Stereo key off and the Dynamics key on at 100 %: the
    // one half is not to be played and the other is off, so my signal leaves bit for bit, the
    // numbers in it that are none included. (Were the bands heard, those would not leave.)
    {
        const auto awkward = awkwardNoise (40000, 31, true);

        StereoPlayer player;
        player.controls.stereoOn = false;
        player.give (bothHalves (leftOver, stereo));
        player.playRest (awkward);
        CHECK (! allFinite (awkward));
        CHECK (sameBits (player.output, delayedBy (awkward, late)));
    }
}

PROREF_TEST (sideGainsPlayAtEverySampleRate)
{
    // The cells and the fade are as many samples long as the rate makes them. At 44.1, 88.2, 96
    // and 192 kHz, in both modes, a stereo match alone gives, from its first sample, the
    // plug-in's own bands at that rate with their sides scaled; the gains shown are the
    // program's; and a note of 100 Hz that is all side steps no further while another match
    // takes over, or while the Amount goes from nothing to all in one step, than it does at rest.
    const SideGains linear { -12.0f, 6.0f, 3.0f, -6.0f }, tree { 6.0f, -12.0f, 6.0f, -5.0f };
    const auto program = stereoAlone (sideGains (linear, tree));
    const auto other = stereoAlone (sideGains (tree, linear));
    static constexpr double limitApart = 5.0e-7, limit = 1.001;

    for (const auto sampleRate : { 44100.0, 88200.0, 96000.0, 192000.0 })
    {
        const auto input = width::music (0.75, 29, { -9.0, -8.0, -6.0, -5.0 }, sampleRate);
        const auto longest = 2 * static_cast<int> (std::lround (0.03 * sampleRate));

        for (const auto lowLatency : { false, true })
        {
            const auto from = BandEngine::latencyFor (sampleRate, lowLatency);
            const auto& own = lowLatency ? tree : linear;
            const auto expected = width::scaleBandSides (input, { static_cast<double> (own[0]), static_cast<double> (own[1]), static_cast<double> (own[2]), static_cast<double> (own[3]) },
                                                         lowLatency ? width::Split::tree : width::Split::fir, sampleRate);

            StereoPlayer player (sampleRate);
            player.lowLatency = lowLatency;
            player.give (program);
            player.playRest (input);

            const auto apart = largestDifference (player.output, from, expected, 0, input.size() - from);
            CHECK_MSG (apart <= limitApart, sampleRate << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ": the output is " << apart << " from my bands with their sides scaled");

            for (size_t b = 0; b < own.size(); ++b)
                CHECK_NEAR (player.engine.getSideGainsDb()[b], own[b], 1.0e-4);

            const auto swapped = stepsAgainstSteady (100.0, lowLatency, longest,
                [&] (StereoPlayer& told) { told.give (program); },
                [&] (StereoPlayer& told) { told.give (other); }, {}, sampleRate);

            const auto turnedUp = stepsAgainstSteady (100.0, lowLatency, longest,
                [&] (StereoPlayer& told) { told.controls.stereoAmount = 0.0f; told.give (program); },
                [] (StereoPlayer& told) { told.controls.stereoAmount = 1.0f; }, {}, sampleRate);

            CHECK_MSG (swapped <= limit, sampleRate << " Hz: another match steps " << swapped << " times as far as at rest (limit " << limit << ")");
            CHECK_MSG (turnedUp <= limit, sampleRate << " Hz: the Amount steps " << turnedUp << " times as far as at rest (limit " << limit << ")");
            std::printf ("    %6.0f Hz, %s: within %.1e of my bands with their sides scaled (limit %.0e); another match steps %.4f times as far as at rest, the Amount %.4f (limit %.3f)\n",
                         sampleRate, lowLatency ? "Low latency" : "Mastering  ", apart, limitApart, swapped, turnedUp, limit);
        }
    }
}

PROREF_TEST (stereoMatchGivenWhileTheModeChangesComesInWhole)
{
    // Another match arrives while the new mode's split is still warming, 20 cells before it is
    // warm: the new match is still taking over in the mode that plays when the new mode starts
    // to come in. The new mode's bands have the new match's side gains from their first sample.
    // (There is nothing to cross them from: the gains the match before had for that split went
    // with it.) So what is heard on the way across is the old mode, in which the new match is
    // taking over, crossed in a straight line with the new mode playing the new match; and the
    // notes, which are all side, step no further on the way than they do at rest.
    const SideGains linear { 0.0f, 0.0f, 6.0f, 0.0f }, tree { 0.0f, 0.0f, 4.0f, 0.0f };
    const SideGains nextLinear { 0.0f, 0.0f, -12.0f, 0.0f }, nextTree { 0.0f, 0.0f, -9.0f, 0.0f };
    const auto program = stereoAlone (sideGains (linear, tree));
    const auto next = stereoAlone (sideGains (nextLinear, nextTree));
    static constexpr double limit = 1.001, limitApart = 5.0e-7;
    static constexpr int window = 4800;
    const auto before = 20 * DynamicsLayout::cellSamples (rate);

    for (const auto hz : { 1000.0, 2000.0 })
    {
        for (const auto toLowLatency : { true, false })
        {
            const auto name = toLowLatency ? "Mastering to Low latency" : "Low latency to Mastering";
            const auto warm = toLowLatency ? treeWarm : firWarm;
            const auto input = sideSine (hz, -6.0, 1.0);
            double apart = 0.0, ratio = 0.0;

            for (int place = 0; place < 8; ++place)
            {
                const auto at = 19200 + static_cast<int> (std::lround (rate / hz * place / 8.0));

                // The old mode with the new match taking over at the same sample, and the new
                // mode with the new match all along, say what the two are.
                StereoPlayer stays, fresh, switching;
                stays.lowLatency = switching.lowLatency = ! toLowLatency;
                fresh.lowLatency = toLowLatency;
                stays.give (program);
                switching.give (program);
                fresh.give (next);

                fresh.playRest (input);
                stays.play (input, at + warm - before);
                stays.give (next);
                stays.playRest (input);

                switching.play (input, at);
                switching.lowLatency = toLowLatency;
                switching.play (input, warm - before);
                switching.give (next);
                switching.play (input, before + fade + 2 * fade + window);

                CHECK (sameBits (switching.output, 0, stays.output, 0, at + warm));
                apart = std::max (apart, offTheCross (switching.output, stays.output, fresh.output, at + warm, fade));
                CHECK_LESS (largestDifference (switching.output, at + warm + fade, fresh.output, at + warm + fade, 2 * fade), limitApart);

                const auto shown = switching.engine.getSideGainsDb();
                const auto& wanted = toLowLatency ? nextTree : nextLinear;

                for (size_t b = 0; b < shown.size(); ++b)
                    CHECK_NEAR (shown[b], wanted[b], 1.0e-4);

                const auto end = at + warm + 3 * fade;
                const auto steady = std::max (largestStep (switching.output, at - window, at), largestStep (switching.output, end, end + window));
                ratio = std::max (ratio, static_cast<double> (largestStep (switching.output, at, end)) / static_cast<double> (steady));
            }

            CHECK_MSG (apart <= limitApart, hz << " Hz, " << name << ": on the way across the output is " << apart
                                               << " from the two modes crossed in a straight line (limit " << limitApart << ")");
            CHECK_MSG (ratio <= limit, hz << " Hz, " << name << ": the output steps " << ratio << " times as far as at rest (limit " << limit << ")");
            std::printf ("    %4.0f Hz, %s: the output is within %.1e of the two modes crossed in a straight line (limit %.0e); the furthest step is %.4f times the furthest at rest (limit %.3f)\n",
                         hz, name, apart, limitApart, ratio, limit);
        }
    }
}

PROREF_TEST (stereoMatchGivenWhileBypassedComesInWithoutAClick)
{
    // The stereo match is told something while the host bypasses: another match, another
    // Amount, its key off. The bands are not heard then, and are listened to all the same, and
    // each band's side gain is kept where it belongs meanwhile. Told as here, two tenths of a
    // second before the bypass ends, the bands come in over the fade with side gains that stand
    // still. Left where they stood when the bypass began, each would go to its new place in one
    // cell with the fade under way.
    //
    // This test does not tell the match in the last hundredth of a second before the bypass
    // ends. There the side gains are still on their way while the bands fade in (measured by a
    // probe, on the same sample: 1.08 times in Mastering, 1.02 in Low latency; told 480 samples
    // or more before: 1.0024).
    //
    // Notes that are all side, at eight places in the note's period. A match with every side
    // 6 dB up plays, the host bypasses, a tenth of a second later the stereo match is told, and
    // two tenths after that the bypass ends. On the way back the output steps, from one sample
    // to the next, no more than five parts in a thousand further than it does at rest, before
    // or after (measured: 2.4 at the furthest, for another match at 50 Hz in Mastering).
    struct Thing { const char* name; int which; };
    static constexpr std::array<Thing, 3> things { { { "another match", 0 }, { "the Amount from 100 to 25 %", 1 }, { "the key off", 2 } } };
    static constexpr double limit = 1.005;
    static constexpr int settle = 19200, window = 4800;

    for (const auto hz : { 50.0, 100.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            const auto period = rate / hz;
            const auto input = sideSine (hz, -6.0, (settle + period + fade + 2.0 * window) / rate + 0.01);
            double worst = 0.0;
            const char* worstName = "";

            for (const auto& thing : things)
            {
                double ratio = 0.0;

                for (int place = 0; place < 8; ++place)
                {
                    StereoPlayer player;
                    player.lowLatency = lowLatency;
                    player.give (stereoAlone (sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f })));

                    const auto at = settle + static_cast<int> (std::lround (period * place / 8.0));
                    player.play (input, settle - 3 * window);
                    player.bypass = true;
                    player.play (input, window);

                    if (thing.which == 0)   player.give (stereoAlone (sideGains ({ -12.0f, -12.0f, -12.0f, -12.0f })));
                    if (thing.which == 1)   player.controls.stereoAmount = 0.25f;
                    if (thing.which == 2)   player.controls.stereoOn = false;

                    player.play (input, at - player.output.size());

                    // (Bypassed, what leaves is my signal, and no side gain is shown.)
                    CHECK (sameBits (player.output, at - window, lowLatency ? input : delayedBy (input, late), at - window, window));

                    for (const auto gain : player.engine.getSideGainsDb())
                        CHECK_NEAR (gain, 0.0, 0.0);

                    player.bypass = false;
                    player.play (input, fade + 2 * window);

                    const auto steady = std::max (largestStep (player.output, at - window, at),
                                                  largestStep (player.output, at + fade + window, at + fade + 2 * window));
                    const auto moving = largestStep (player.output, at, at + fade + window);
                    ratio = std::max (ratio, static_cast<double> (moving) / static_cast<double> (std::max (steady, 1.0e-9f)));

                    // What was told is what plays once the bypass is over.
                    const auto wanted = thing.which == 0 ? -12.0f : thing.which == 1 ? 1.5f : 0.0f;

                    for (const auto gain : player.engine.getSideGainsDb())
                        CHECK_NEAR (gain, wanted, 1.0e-4);
                }

                CHECK_MSG (ratio <= limit, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ", " << thing.name
                                              << " while bypassed: out of bypass the output steps " << ratio << " times as far as at rest (limit " << limit << ")");

                if (ratio > worst)
                {
                    worst = ratio;
                    worstName = thing.name;
                }
            }

            std::printf ("    %4.0f Hz, %s: out of a bypass in which the stereo match was told something, the furthest step is %.4f times the furthest at rest (limit %.3f), for %s\n",
                         hz, lowLatency ? "Low latency" : "Mastering  ", worst, limit, worstName);
        }
    }
}

PROREF_TEST (pathStartsWhereTheStereoAmountStands)
{
    // The Stereo Amount is on its way, half way from nothing to all, at the sample a path starts
    // to run. The path's side gains start from where the Amount stands at that sample: half of
    // each gain's decibels. Not from where the Amount is going, from which each would have to
    // come back in the path's first cell.
    const SideGains linear { -12.0f, 6.0f, 3.0f, -6.0f }, tree { 6.0f, -12.0f, 6.0f, -5.0f };
    const auto program = stereoAlone (sideGains (linear, tree));

    // After a locked plug-in the path that plays starts when its split is warm. The Amount is
    // told 15 ms before that; one sample after it the path is heard, and its side gains are
    // shown: half the program's. (No cell of the path has ended yet. A cell later they are on
    // their way with the Amount.)
    {
        const auto input = width::music (1.0, 37, { -9.0, -8.0, -6.0, -5.0 });

        for (const auto lowLatency : { false, true })
        {
            const auto& own = lowLatency ? tree : linear;
            const auto warm = lowLatency ? treeWarm : firWarm;

            StereoPlayer player;
            player.lowLatency = lowLatency;
            player.locked = true;
            player.give (program);
            player.play (input, 4800);
            player.locked = false;
            player.controls.stereoAmount = 0.0f;
            player.play (input, warm - fade / 2);
            player.controls.stereoAmount = 1.0f;
            player.play (input, fade / 2);

            for (const auto gain : player.engine.getSideGainsDb())
                CHECK_NEAR (gain, 0.0, 0.0);

            player.play (input, 1);
            const auto first = player.engine.getSideGainsDb();
            player.play (input, 2 * DynamicsLayout::cellSamples (rate));
            const auto later = player.engine.getSideGainsDb();
            player.play (input, fade);
            const auto there = player.engine.getSideGainsDb();

            for (size_t b = 0; b < own.size(); ++b)
            {
                CHECK_MSG (std::abs (first[b] - 0.5f * own[b]) <= 1.0e-4f, (lowLatency ? "Low latency" : "Mastering") << ", band " << b << ": the path starts at a side gain of "
                                                                             << first[b] << " dB, for " << own[b] << " dB with the Amount half way");
                CHECK_GREATER (std::abs (later[b]), std::abs (first[b]));
                CHECK_LESS (std::abs (later[b]), 0.6f * std::abs (own[b]));
                CHECK_NEAR (there[b], own[b], 1.0e-4);
            }

            std::printf ("    %s, after a locked plug-in, the Amount half way: the path starts at %.4f %.4f %.4f %.4f dB, for %.0f %.0f %.0f %.0f dB at 100 %%\n",
                         lowLatency ? "Low latency" : "Mastering  ", static_cast<double> (first[0]), static_cast<double> (first[1]), static_cast<double> (first[2]),
                         static_cast<double> (first[3]), static_cast<double> (own[0]), static_cast<double> (own[1]), static_cast<double> (own[2]), static_cast<double> (own[3]));
        }
    }

    // From one mode to the other: the Amount is told 15 ms before the new mode's split is warm.
    // What is heard on the way across is then the old mode crossed in a straight line with the
    // new one, each told the Amount at that same sample, to within 1.2e-4 (measured: 5.9e-05 at
    // the furthest). They are that close and no closer because the new mode's path starts where
    // the Amount stands, and an engine that was in that mode all along is a cell behind the
    // Amount there. Started from where the Amount is going, the path was 5.8e-03 off. (The
    // program has a dynamics half of gains that are nothing, with its key on: so Mastering's
    // bands are heard in full before the Amount is told, as the path that comes in has them,
    // and the side gains alone are on their way.)
    static constexpr double limitApart = 1.2e-4;
    static constexpr int at = 24000;
    const auto both = bothHalves (plainGains ({ 0.0f, 0.0f, 0.0f, 0.0f }), sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f }));

    for (const auto hz : { 1000.0, 2000.0 })
    {
        for (const auto toLowLatency : { true, false })
        {
            const auto name = toLowLatency ? "Mastering to Low latency" : "Low latency to Mastering";
            const auto warm = toLowLatency ? treeWarm : firWarm;
            const auto input = sideSine (hz, -6.0, 1.0);

            StereoPlayer stays, fresh, switching;
            stays.lowLatency = switching.lowLatency = ! toLowLatency;
            fresh.lowLatency = toLowLatency;

            for (auto* player : { &stays, &fresh, &switching })
            {
                player->controls.stereoAmount = 0.0f;
                player->give (both);
            }

            for (auto* player : { &stays, &fresh })
            {
                player->play (input, at + warm - fade / 2);
                player->controls.stereoAmount = 1.0f;
                player->playRest (input);
            }

            switching.play (input, at);
            switching.lowLatency = toLowLatency;
            switching.play (input, warm - fade / 2);
            switching.controls.stereoAmount = 1.0f;
            switching.playRest (input);

            CHECK (sameBits (switching.output, 0, stays.output, 0, at + warm));
            const auto apart = offTheCross (switching.output, stays.output, fresh.output, at + warm, fade);
            const auto after = largestDifference (switching.output, at + warm + fade, fresh.output, at + warm + fade, 2 * fade);
            CHECK_MSG (apart <= limitApart, hz << " Hz, " << name << ": on the way across the output is " << apart
                                               << " from the two modes crossed in a straight line (limit " << limitApart << ")");
            CHECK_LESS (after, 5.0e-7);
            std::printf ("    %4.0f Hz, %s, the Amount half way when the new mode comes in: the output is within %.1e of the two modes crossed in a straight line (limit %.1e), %.1e after the way over\n",
                         hz, name, apart, limitApart, after);
        }
    }
}

PROREF_TEST (dynamicsKeyUnderAStereoMatchDoesNotClick)
{
    // While a stereo match is heard the bands stay heard for it. So the Dynamics key, and a
    // Dynamics Amount that goes to nothing or comes back from it, take the dynamics out and in
    // over the Amount's own 30 ms alone, in Mastering as in Low latency. (Without a stereo
    // match Mastering's bands are faded against my signal at the same time: that is held in
    // noBandEngineControlEverClicks, and what left plus right does meanwhile in
    // sideGainLeavesTheMonoSumAlone.)
    //
    // Notes that are all side, at eight places in the note's period, with a gain of its own in
    // every band from the dynamics and two stereo matches whose gains are as far as a side gain
    // goes. On the way the output steps, from one sample to the next, no more than one part in
    // a thousand further than it does at rest, before or after (measured: 1.0000 times as far
    // in every case here; with the dynamics dropped at once under a stereo match, 2.45 times as
    // far at 50 Hz in Mastering).
    struct Thing { const char* name; int which; };
    static constexpr std::array<Thing, 4> things { { { "the Dynamics key off", 0 }, { "the Dynamics key on", 1 },
                                                     { "the Dynamics Amount from 100 % to 0 in one step", 2 }, { "the Dynamics Amount from 0 to 100 % in one step", 3 } } };
    static constexpr double limit = 1.001;
    const auto dynamics = plainGains ({ 6.0f, -9.0f, 4.0f, -6.0f });

    for (const auto hz : { 50.0, 100.0, 1000.0 })
    {
        for (const auto lowLatency : { false, true })
        {
            double worst = 0.0;
            const char* worstName = "";

            for (const auto& stereo : { sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f }), sideGains ({ -12.0f, 6.0f, -12.0f, 6.0f }) })
            {
                const auto program = bothHalves (dynamics, stereo);

                for (const auto& thing : things)
                {
                    const auto which = thing.which;

                    const auto ratio = stepsAgainstSteady (hz, lowLatency, 2 * fade,
                        [&] (StereoPlayer& player)
                        {
                            if (which == 1)     player.controls.dynamicsOn = false;
                            if (which == 3)     player.controls.dynamicsAmount = 0.0f;

                            player.give (program);
                        },
                        [&] (StereoPlayer& player)
                        {
                            if (which == 0)     player.controls.dynamicsOn = false;
                            if (which == 1)     player.controls.dynamicsOn = true;
                            if (which == 2)     player.controls.dynamicsAmount = 0.0f;
                            if (which == 3)     player.controls.dynamicsAmount = 1.0f;
                        });

                    CHECK_MSG (ratio <= limit, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ", " << thing.name
                                                  << ": the output steps " << ratio << " times as far as at rest (limit " << limit << ")");

                    if (ratio > worst)
                    {
                        worst = ratio;
                        worstName = thing.name;
                    }
                }
            }

            std::printf ("    %4.0f Hz, %s: under a stereo match the furthest step on the way is %.4f times the furthest at rest (limit %.3f), for %s\n",
                         hz, lowLatency ? "Low latency" : "Mastering  ", worst, limit, worstName);
        }
    }

    // The dynamics were at work under the side gains, and gone with their key: in Mastering the
    // gains shown are the program's with the key on and nothing with it off, while the side
    // gains shown stay what they are.
    {
        const auto input = sideSine (100.0, -6.0, 1.0);
        StereoPlayer player;
        player.give (bothHalves (dynamics, sideGains ({ 6.0f, 6.0f, 6.0f, 6.0f })));
        player.play (input, 19200);
        CHECK_NEAR (player.engine.getGainsDb()[1], -9.0, 1.0e-4);
        CHECK_NEAR (player.engine.getSideGainsDb()[1], 6.0, 1.0e-4);
        player.controls.dynamicsOn = false;
        player.play (input, 4800);
        CHECK_NEAR (player.engine.getGainsDb()[1], 0.0, 1.0e-4);
        CHECK_NEAR (player.engine.getSideGainsDb()[1], 6.0, 1.0e-4);
    }
}
