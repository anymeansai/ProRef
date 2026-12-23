// The spectra: the long-term grid is level, the same at every sample rate, and agrees with the
// loudness meter about how loud a spectrum is; the live trace puts a tone where it belongs.

#include "Signals.h"
#include "TestFramework.h"

#include "dsp/Fault.h"
#include "dsp/Loudness.h"
#include "dsp/Resampler.h"
#include "dsp/Spectrum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace proref::dsp;

namespace
{
    /** The mean long-term spectrum of a signal. */
    GridSpectrum longTerm (const signals::Stereo& s, double rate, int blockSize = 4096)
    {
        LongTermFramer framer;
        framer.prepare (rate);
        std::array<double, gridPoints> sum {};
        int frames = 0;

        for (int start = 0; start < s.size(); start += blockSize)
        {
            framer.process (s.left.data() + start, s.right.data() + start, std::min (blockSize, s.size() - start),
                            [&] (const GridSpectrum& frame, bool silent)
                            {
                                if (silent)
                                    return;

                                for (int i = 0; i < gridPoints; ++i)
                                    sum[static_cast<size_t> (i)] += frame[static_cast<size_t> (i)];

                                ++frames;
                            });
        }

        GridSpectrum mean {};

        for (int i = 0; i < gridPoints; ++i)
            mean[static_cast<size_t> (i)] = static_cast<float> (sum[static_cast<size_t> (i)] / std::max (1, frames));

        return mean;
    }

    signals::Stereo resampled (const signals::Stereo& s, double from, double to)
    {
        Resampler r;
        r.prepare (from, to);
        signals::Stereo out;
        const auto length = r.outputLength (s.size());
        out.left.resize (static_cast<size_t> (length));
        out.right.resize (static_cast<size_t> (length));
        r.process (s.left.data(), s.size(), out.left.data(), length);
        r.process (s.right.data(), s.size(), out.right.data(), length);
        return out;
    }

    /** A gentle low-pass, to give a spectrum a shape. */
    signals::Stereo darker (signals::Stereo s, float amount)
    {
        float l = 0.0f, r = 0.0f;

        for (int i = 0; i < s.size(); ++i)
        {
            l += amount * (s.left[static_cast<size_t> (i)] - l);
            r += amount * (s.right[static_cast<size_t> (i)] - r);
            s.left[static_cast<size_t> (i)] = l;
            s.right[static_cast<size_t> (i)] = r;
        }

        return s;
    }

    double meteredLufs (const signals::Stereo& s, double rate)
    {
        KWeightingFilter filter;
        filter.prepare (rate);
        return energyToLufs (filter.sumOfSquares (s.left.data(), s.right.data(), s.size()) / s.size());
    }

    int pointAt (double frequency, int points = gridPoints)
    {
        return static_cast<int> (std::lround (gridPosition (frequency, points)));
    }
}

PROREF_TEST (gridRunsFrom20HzTo20kHz)
{
    CHECK_NEAR (gridFrequency (0), 20.0, 1.0e-9);
    CHECK_NEAR (gridFrequency (gridPoints - 1), 20000.0, 1.0e-6);
    CHECK_NEAR (gridFrequency (0, tracePoints), 20.0, 1.0e-9);
    CHECK_NEAR (gridFrequency (tracePoints - 1, tracePoints), 20000.0, 1.0e-6);
    CHECK_NEAR (gridPosition (gridFrequency (100)), 100.0, 1.0e-9);
    CHECK (rateScale (44100.0) == 1 && rateScale (48000.0) == 1 && rateScale (96000.0) == 2 && rateScale (192000.0) == 4);
}

PROREF_TEST (whiteNoiseIsLevelOnTheLongTermGrid)
{
    const auto spectrum = longTerm (signals::noise (48000 * 20, 11), 48000.0);
    const auto reference = powerToDb (spectrum[static_cast<size_t> (pointAt (1000.0))]);

    for (int i = pointAt (40.0); i < gridPoints; ++i)
        CHECK_NEAR (powerToDb (spectrum[static_cast<size_t> (i)]), reference, 1.5);

    // Twice the level is 6.02 dB more at every point, exactly.
    auto louder = signals::noise (48000 * 20, 11);
    signals::scale (louder, 2.0);
    const auto louderSpectrum = longTerm (louder, 48000.0);

    for (int i = 0; i < gridPoints; ++i)
        CHECK_NEAR (powerToDb (louderSpectrum[static_cast<size_t> (i)]) - powerToDb (spectrum[static_cast<size_t> (i)]), 6.0206, 0.001);
}

PROREF_TEST (longTermSpectrumIsTheSameAtEverySampleRate)
{
    // The same recording as a 44.1, a 48 and a 96 kHz file: the three spectra lie on each other.
    const auto original = darker (signals::noise (48000 * 20, 23), 0.35f);
    const auto at48 = smoothed (longTerm (original, 48000.0), 6.0);
    const auto at44 = smoothed (longTerm (resampled (original, 48000.0, 44100.0), 44100.0), 6.0);
    const auto at96 = smoothed (longTerm (resampled (original, 48000.0, 96000.0), 96000.0), 6.0);
    const auto at192 = smoothed (longTerm (resampled (original, 48000.0, 192000.0), 192000.0), 6.0);

    for (int i = pointAt (40.0); i <= pointAt (18000.0); ++i)
    {
        const auto db = powerToDb (at48[static_cast<size_t> (i)]);
        CHECK_NEAR (powerToDb (at44[static_cast<size_t> (i)]), db, 0.5);
        CHECK_NEAR (powerToDb (at96[static_cast<size_t> (i)]), db, 0.5);
        CHECK_NEAR (powerToDb (at192[static_cast<size_t> (i)]), db, 0.5);
    }
}

PROREF_TEST (longTermSpectrumIsTheSameInAnyBlockSize)
{
    const auto s = signals::noise (48000 * 3, 5);
    const auto reference = longTerm (s, 48000.0, 48000 * 3);

    for (const auto block : { 1, 511, 4096 })
    {
        const auto spectrum = longTerm (s, 48000.0, block);

        for (int i = 0; i < gridPoints; ++i)
            CHECK_NEAR (spectrum[static_cast<size_t> (i)], reference[static_cast<size_t> (i)], 0.0);
    }
}

PROREF_TEST (aSpectrumsLoudnessAgreesWithTheMeter)
{
    // Three very different tones of noise: the difference in loudness worked out from their
    // spectra is the difference the loudness meter measures. (The noise is made at 32 kHz and
    // converted, so that none of it lies above the grid's 20 kHz, where the meter would count
    // what the grid cannot see. Music has next to nothing up there.)
    const auto bandLimited = [] (std::uint32_t seed) { return resampled (signals::noise (32000 * 20, seed), 32000.0, 48000.0); };
    const auto white = bandLimited (3);
    const auto dark = darker (bandLimited (4), 0.05f);
    auto quiet = darker (bandLimited (5), 0.5f);
    signals::scale (quiet, 0.1);

    const auto fromSpectrum = [] (const signals::Stereo& s) { return 10.0 * std::log10 (weightedPower (longTerm (s, 48000.0))); };
    const auto base = fromSpectrum (white) - meteredLufs (white, 48000.0);

    CHECK_NEAR (fromSpectrum (dark) - meteredLufs (dark, 48000.0), base, 0.3);
    CHECK_NEAR (fromSpectrum (quiet) - meteredLufs (quiet, 48000.0), base, 0.3);
}

PROREF_TEST (silentFramesAreMarked)
{
    LongTermFramer framer;
    framer.prepare (48000.0);
    std::vector<float> silence (48000, 0.0f);
    int frames = 0, silent = 0;
    framer.process (silence.data(), silence.data(), 48000, [&] (const GridSpectrum&, bool isSilent) { ++frames; silent += isSilent ? 1 : 0; });
    CHECK (frames > 10);
    CHECK (silent == frames);

    // Not audio at all: marked silent too, and the framer carries on afterwards.
    std::vector<float> bad (48000, std::numeric_limits<float>::quiet_NaN());
    frames = silent = 0;
    framer.process (bad.data(), bad.data(), 48000, [&] (const GridSpectrum&, bool isSilent) { ++frames; silent += isSilent ? 1 : 0; });
    CHECK (silent == frames);

    const auto noise = signals::noise (48000, 9);
    frames = silent = 0;
    framer.process (noise.left.data(), noise.right.data(), 48000, [&] (const GridSpectrum& frame, bool isSilent)
    {
        ++frames;
        silent += isSilent ? 1 : 0;

        if (! isSilent)
            for (const auto value : frame)
                CHECK (std::isfinite (value));
    });
    CHECK (silent < frames);
}

PROREF_TEST (framesThatHoldWhatCannotBeSoundAreLeftOut)
{
    // One sample that cannot be sound (not a number, or over +40 dBFS) takes the frames it lies
    // in out of every average, and no others: the four of them, a sixth of a second each and a
    // quarter of that apart. A sample of exactly +40 dBFS is the loudest that is still sound.
    static constexpr int length = 96000;
    static constexpr int frameLength = 8192, hop = 2048;
    const auto clean = signals::noise (length, 21, 0.25);

    const auto marks = [] (const signals::Stereo& s)
    {
        LongTermFramer framer;
        framer.prepare (48000.0);
        std::vector<bool> silent;

        for (int start = 0; start < s.size(); start += 1000)
            framer.process (s.left.data() + start, s.right.data() + start, std::min (1000, s.size() - start),
                            [&silent] (const GridSpectrum&, bool isSilent) { silent.push_back (isSilent); });

        return silent;
    };

    const auto cleanMarks = marks (clean);
    CHECK (cleanMarks.size() == static_cast<size_t> ((length - frameLength) / hop + 1));
    CHECK (std::count (cleanMarks.begin(), cleanMarks.end(), true) == 0);

    const auto justOver = std::nextafter (faultPeak, 2.0f * faultPeak);
    CHECK (justOver > faultPeak);

    struct Fault { const char* what; float sample; bool left; int at; };

    const Fault faults[] = {
        { "not a number", std::numeric_limits<float>::quiet_NaN(), true, 30000 },
        { "infinity", std::numeric_limits<float>::infinity(), false, 30000 },
        { "minus 1e12", -1.0e12f, true, 30000 },
        { "the first number over +40 dBFS", justOver, true, 30000 },
        { "the same the other way up, in the right channel", -justOver, false, 30000 },
        { "at a frame's first sample", justOver, true, 12 * hop },
        { "at a frame's last sample", justOver, false, 12 * hop + frameLength - 1 },
    };

    for (const auto& fault : faults)
    {
        auto faulty = clean;
        (fault.left ? faulty.left : faulty.right)[static_cast<size_t> (fault.at)] = fault.sample;
        const auto got = marks (faulty);
        CHECK (got.size() == cleanMarks.size());

        // Frame k holds the samples from k hops on, a frame's length of them.
        for (size_t k = 0; k < got.size(); ++k)
        {
            const auto first = static_cast<int> (k) * hop;
            const auto holdsIt = first <= fault.at && fault.at < first + frameLength;
            CHECK_MSG (got[k] == holdsIt, fault.what << ": frame " << k << (holdsIt ? " holds the sample and is counted" : " does not hold the sample and is left out"));
        }

        CHECK_MSG (std::count (got.begin(), got.end(), true) == 4, fault.what << ": " << std::count (got.begin(), got.end(), true) << " frames are left out");
    }

    // Exactly +40 dBFS, either way up: sound, and counted.
    for (const auto sample : { faultPeak, -faultPeak })
    {
        auto loud = clean;
        loud.right[30000] = sample;
        const auto got = marks (loud);
        CHECK (std::count (got.begin(), got.end(), true) == 0);
    }

    // Every frame beside those four is what it is without the fault, to the bit: nothing of the
    // sample is carried from one frame into the next.
    {
        const auto framesOf = [] (const signals::Stereo& s)
        {
            LongTermFramer framer;
            framer.prepare (48000.0);
            std::vector<GridSpectrum> frames;
            framer.process (s.left.data(), s.right.data(), s.size(), [&frames] (const GridSpectrum& frame, bool) { frames.push_back (frame); });
            return frames;
        };

        auto faulty = clean;
        faulty.left[30000] = 1.0e12f;
        const auto with = framesOf (faulty);
        const auto without = framesOf (clean);
        CHECK (with.size() == without.size());

        for (size_t k = 0; k < std::min (with.size(), without.size()); ++k)
        {
            const auto first = static_cast<int> (k) * hop;

            if (first <= 30000 && 30000 < first + frameLength)
                CHECK_MSG (with[k] == GridSpectrum {}, "frame " << k << " is left out, and holds something");
            else
                CHECK_MSG (with[k] == without[k], "frame " << k << " does not hold the fault, and is another frame for it");
        }
    }
}

PROREF_TEST (smoothingKeepsALevelSpectrumLevel)
{
    GridSpectrum flat;
    flat.fill (0.25f);

    for (const auto value : smoothed (flat, 6.0))
        CHECK_NEAR (value, 0.25, 1.0e-6);

    // A single spike is spread over a sixth of an octave and lowered, not moved.
    GridSpectrum spike {};
    spike[128] = 1.0f;
    const auto spread = smoothed (spike, 6.0);
    CHECK (spread[128] < 0.5f && spread[128] > 0.1f);
    CHECK (spread[127] > 0.0f && spread[129] > 0.0f);
    CHECK_NEAR (spread[127], spread[129], 1.0e-6);
    CHECK_NEAR (spread[120], 0.0, 0.0);
    CHECK_NEAR (spread[136], 0.0, 0.0);
}

PROREF_TEST (liveTraceShowsAToneWhereItIs)
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        for (const auto frequency : { 31.0, 100.0, 1000.0, 10000.0 })
        {
            LiveTrace trace;
            trace.prepare (rate);
            const auto s = signals::sine (rate, frequency, 0.0, 0.5);
            CHECK (trace.process (s.left.data(), s.right.data(), s.size()));

            const auto& shown = trace.trace();
            int best = 0;

            for (int i = 1; i < tracePoints; ++i)
                if (shown[static_cast<size_t> (i)] > shown[static_cast<size_t> (best)])
                    best = i;

            // At the right frequency (within the width of an FFT bin or 2 %), near full scale (a tone
            // between two bins reads up to 1.5 dB low), and never above it.
            const auto binHz = rate / (4096.0 * rateScale (rate));
            CHECK_NEAR (gridFrequency (best, tracePoints), frequency, std::max (binHz, frequency * 0.02));
            CHECK (shown[static_cast<size_t> (best)] <= 0.05f);
            CHECK (shown[static_cast<size_t> (best)] >= -1.6f);
        }
    }
}

PROREF_TEST (liveTraceFallsAtASteadyRate)
{
    LiveTrace trace;
    trace.prepare (48000.0);
    const auto s = signals::sine (48000.0, 1000.0, 0.0, 0.5);
    trace.process (s.left.data(), s.right.data(), s.size());
    const auto point = static_cast<size_t> (pointAt (1000.0, tracePoints));
    const auto before = trace.trace()[point];

    std::vector<float> silence (48000, 0.0f);
    trace.process (silence.data(), silence.data(), 48000);
    CHECK_NEAR (trace.trace()[point], before - LiveTrace::fallDbPerSecond, 1.0);

    trace.decay (1.0);
    CHECK_NEAR (trace.trace()[point], before - 2.0f * LiveTrace::fallDbPerSecond, 1.0);

    trace.decay (60.0);
    CHECK_NEAR (trace.trace()[point], LiveTrace::floorDb, 0.0);
}
