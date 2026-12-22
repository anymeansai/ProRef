// The four bands after the EQ and the gains they are given, played by the engine from programs
// made by hand: what leaves is my signal until there is a program, the engine plays a program the
// way the solver played it, it is as late as the Latency Mode says and no later, and nothing it is
// told to do can be heard as a click (docs/BUILD_PLAN.md, 2.7, 5.1, 5.5).

#include "Allocations.h"
#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "dsp/Measure.h"
#include "dsp/Signals.h"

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
#include <initializer_list>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using namespace proref;
using dsp::BandLayout;
using dsp::DynamicsLayout;
using dsp::DynamicsProgram;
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
    bool sameBits (const signals::Stereo& a, const signals::Stereo& b)
    {
        return a.left.size() == b.left.size() && a.right.size() == b.right.size()
            && std::memcmp (a.left.data(), b.left.data(), sizeof (float) * a.left.size()) == 0
            && std::memcmp (a.right.data(), b.right.data(), sizeof (float) * a.right.size()) == 0;
    }

    /** True if `a` from `from` on, `count` samples of it, is `b` from `fromB` on, bit for bit. */
    bool sameBits (const signals::Stereo& a, int from, const signals::Stereo& b, int fromB, int count)
    {
        if (from < 0 || fromB < 0 || count < 0 || from + count > a.size() || fromB + count > b.size())
            return false;

        return std::memcmp (a.left.data() + from, b.left.data() + fromB, sizeof (float) * static_cast<size_t> (count)) == 0
            && std::memcmp (a.right.data() + from, b.right.data() + fromB, sizeof (float) * static_cast<size_t> (count)) == 0;
    }

    /** The signal as something that does nothing but be late puts it out. */
    signals::Stereo delayedBy (const signals::Stereo& input, int samples)
    {
        signals::Stereo s;
        s.left.assign (input.left.size(), 0.0f);
        s.right.assign (input.right.size(), 0.0f);
        const auto kept = std::max (0, input.size() - samples);
        std::copy (input.left.begin(), input.left.begin() + kept, s.left.begin() + samples);
        std::copy (input.right.begin(), input.right.begin() + kept, s.right.begin() + samples);
        return s;
    }

    /** The largest difference between two signals from `from` to `to`, each read from its own place. */
    double largestDifference (const signals::Stereo& a, int fromA, const signals::Stereo& b, int fromB, int count)
    {
        double largest = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto ia = static_cast<size_t> (fromA + i), ib = static_cast<size_t> (fromB + i);
            largest = std::max ({ largest, static_cast<double> (std::abs (a.left[ia] - b.left[ib])),
                                  static_cast<double> (std::abs (a.right[ia] - b.right[ib])) });
        }

        return largest;
    }

    /** The furthest the signal goes from one sample to the next, between `from` and `to`. */
    float largestStep (const signals::Stereo& s, int from, int to)
    {
        float worst = 0.0f;

        for (int i = std::max (1, from); i < to; ++i)
        {
            const auto n = static_cast<size_t> (i);
            worst = std::max ({ worst, std::abs (s.left[n] - s.left[n - 1]), std::abs (s.right[n] - s.right[n - 1]) });
        }

        return worst;
    }

    bool allFinite (const signals::Stereo& s)
    {
        for (size_t n = 0; n < s.left.size(); ++n)
            if (! std::isfinite (s.left[n]) || ! std::isfinite (s.right[n]))
                return false;

        return true;
    }

    double rmsDb (const std::vector<float>& x, int from, int count)
    {
        double sum = 0.0;

        for (int i = 0; i < count; ++i)
            sum += static_cast<double> (x[static_cast<size_t> (from + i)]) * static_cast<double> (x[static_cast<size_t> (from + i)]);

        return 10.0 * std::log10 (std::max (1.0e-30, sum / std::max (1, count)));
    }

    /** The sine at `hz` in a stretch of a channel: how much of it there is in step with a sine
        and with a cosine that start with the stretch. Exact when the stretch holds whole periods.
    */
    struct Partial
    {
        double sine = 0.0, cosine = 0.0;

        double peakDb() const   { return 20.0 * std::log10 (std::max (1.0e-15, std::sqrt (sine * sine + cosine * cosine))); }
    };

    Partial partialAt (const std::vector<float>& x, double hz, int from, int count, double sampleRate = rate)
    {
        Partial p;

        for (int i = 0; i < count; ++i)
        {
            const auto angle = 2.0 * signals::pi * hz * static_cast<double> (i) / sampleRate;
            p.sine += static_cast<double> (x[static_cast<size_t> (from + i)]) * std::sin (angle);
            p.cosine += static_cast<double> (x[static_cast<size_t> (from + i)]) * std::cos (angle);
        }

        p.sine *= 2.0 / count;
        p.cosine *= 2.0 / count;
        return p;
    }

    /** Everything in a stretch that is not the sine at `hz`, against that sine, in dB. */
    double residueDbc (const std::vector<float>& x, double hz, int from, int count)
    {
        const auto p = partialAt (x, hz, from, count);
        double residue = 0.0, fundamental = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto angle = 2.0 * signals::pi * hz * static_cast<double> (i) / rate;
            const auto own = p.sine * std::sin (angle) + p.cosine * std::cos (angle);
            const auto rest = static_cast<double> (x[static_cast<size_t> (from + i)]) - own;
            fundamental += own * own;
            residue += rest * rest;
        }

        return 10.0 * std::log10 (std::max (1.0e-30, residue) / std::max (1.0e-30, fundamental));
    }

    /** Noise shaped like music, with every awkward number a host can send among it: both
        zeros, a number too small to be normal, and (if asked for) numbers that are none.
    */
    signals::Stereo awkwardNoise (int count, std::uint32_t seed, bool withNotNumbers)
    {
        auto s = measure::programNoise (count, seed);

        for (size_t n = 100; n + 40 < s.left.size(); n += 997)
        {
            s.left[n] = -0.0f;
            s.right[n + 1] = 0.0f;
            s.left[n + 2] = std::numeric_limits<float>::denorm_min();
            s.right[n + 3] = -1.0e-41f;

            if (withNotNumbers && n % 5 == 0)
            {
                s.left[n + 10] = std::numeric_limits<float>::quiet_NaN();
                s.right[n + 11] = std::numeric_limits<float>::infinity();
                s.left[n + 12] = -std::numeric_limits<float>::infinity();
            }
        }

        return s;
    }

    juce::AudioBuffer<float> toBuffer (const signals::Stereo& s)
    {
        juce::AudioBuffer<float> buffer (2, s.size());
        buffer.copyFrom (0, 0, s.left.data(), s.size());
        buffer.copyFrom (1, 0, s.right.data(), s.size());
        return buffer;
    }

    signals::Stereo toStereo (const juce::AudioBuffer<float>& buffer)
    {
        signals::Stereo s;
        s.left.assign (buffer.getReadPointer (0), buffer.getReadPointer (0) + buffer.getNumSamples());
        s.right.assign (buffer.getReadPointer (1), buffer.getReadPointer (1) + buffer.getNumSamples());
        return s;
    }

    /** The signal through the plug-in, in blocks of one size, as it comes out. */
    signals::Stereo throughPlugIn (Processor& p, const signals::Stereo& input, int blockSize = 512, bool bypassedCall = false)
    {
        auto buffer = toBuffer (input);
        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (blockSize, buffer.getNumSamples() - start));

            if (bypassedCall)
                p.processBlockBypassed (block, midi);
            else
                p.processBlock (block, midi);
        }

        return toStereo (buffer);
    }

    void setParameter (Processor& p, const char* id, float value)
    {
        auto* parameter = p.getState().getParameter (id);
        CHECK (parameter != nullptr);

        if (parameter != nullptr)
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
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
    constexpr int window = 240;             // 5 ms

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
    // as late as the EQ and the bands together.
    const auto input = dynamic::steppedNoise (3.0, 23);
    const auto program = compressor (0.5f, 1.6f, -34.0f);

    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK (p.getLatencySamples() == 6142);
    CHECK_NEAR (params::range::dynamicsAmountDefault, 40.0, 0.0);
    CHECK (! p.getTone().runsLowLatency());

    // Without one: my signal, 6142 samples late, bit for bit.
    CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, 6142)));

    // With one: what the engine alone makes of my signal as the EQ passes it on (with no EQ
    // match that is my signal 4095 samples late), at an Amount of 40 %.
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    const auto output = throughPlugIn (p, input);

    Player alone;
    alone.controls.dynamicsAmount = params::range::dynamicsAmountDefault * 0.01f;
    alone.give (program);
    alone.playRest (delayedBy (input, 4095));
    CHECK (sameBits (output, alone.output));
    CHECK_GREATER (largestDifference (output, 6142, delayedBy (input, 6142), 6142, input.size() - 6142), 0.01);

    // The window can ask what the bands are getting.
    auto shown = 0.0f;

    for (const auto gain : p.getBands().getGainsDb())
        shown = std::max (shown, std::abs (gain));

    CHECK_GREATER (shown, 0.05f);

    // The host's bypass, by its parameter and by its call: my signal again, bit for bit.
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    CHECK (sameBits (throughPlugIn (p, input, 512, true), delayedBy (input, 6142)));

    setParameter (p, params::id::bypass, 1.0f);
    p.prepareToPlay (rate, 512);
    p.getBands().giveDynamics (std::make_unique<DynamicsProgram> (program));
    CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, 6142)));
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

    for (const auto e : { Expected { 44100.0, 6142 }, Expected { 48000.0, 6142 }, Expected { 88200.0, 12286 },
                          Expected { 96000.0, 12286 }, Expected { 176400.0, 24574 }, Expected { 192000.0, 24574 } })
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
    // at all, and after the way back my signal 6142 samples late again.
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
    CHECK (p.getLatencySamples() == 6142);

    const auto output = toStereo (buffer);
    const auto lateOutput = delayedBy (input, 6142);
    const auto processed = (input.size() / 512) * 512;
    CHECK (sameBits (output, 0, lateOutput, 0, 512 * 40));

    // Low latency once the tree is warm and its fade is over (the EQ's own fade is long over by then).
    const auto there = 512 * 40 + treeWarm + fade - 1;
    CHECK (sameBits (output, there, input, there, 512 * 140 - there));
    CHECK (! sameBits (output, there - 1, input, there - 1, 1));

    // Mastering again once the linear-phase split is warm and its fade is over: by then the
    // EQ's fade is over too, and what the split puts out is from after it.
    const auto back = 512 * 140 + firWarm + fade - 1;
    CHECK (sameBits (output, back, lateOutput, back, processed - back));
    CHECK (! sameBits (output, back - 1, lateOutput, back - 1, 1));
    CHECK (allFinite (output));
}
