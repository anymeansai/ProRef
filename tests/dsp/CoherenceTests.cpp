// How the two channels agree, frequency by frequency: +1 for two that are the same, -1 for one
// that is the other upside down, near 0 for two with nothing in common, each where in the spectrum
// it is so; and no reading at all where there is nothing to read.
//
// Nothing here needs JUCE.

#include "Signals.h"
#include "TestFramework.h"
#include "Width.h"

#include "dsp/Coherence.h"
#include "dsp/Spectrum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

using namespace proref::dsp;

namespace
{
    constexpr double rate = 48000.0;

    bool push (CoherenceMeter& meter, const signals::Stereo& signal, int blockSize = 512)
    {
        auto moved = false;

        for (int start = 0; start < signal.size(); start += blockSize)
            moved = meter.push (signal.left.data() + start, signal.right.data() + start, std::min (blockSize, signal.size() - start)) || moved;

        return moved;
    }

    CoherenceReading readingOf (const signals::Stereo& signal, double sampleRate = rate, int blockSize = 512)
    {
        CoherenceMeter meter;
        meter.prepare (sampleRate);
        push (meter, signal, blockSize);
        return meter.read();
    }

    signals::Stereo silence (double seconds)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (std::lround (seconds * rate)), 0.0f);
        s.right = s.left;
        return s;
    }

    signals::Stereo fromChannels (std::vector<float> left, std::vector<float> right)
    {
        signals::Stereo s;
        s.left = std::move (left);
        s.right = std::move (right);
        return s;
    }

    std::vector<float> scaled (std::vector<float> channel, double gain)
    {
        for (auto& sample : channel)
            sample = static_cast<float> (gain * static_cast<double> (sample));

        return channel;
    }

    std::vector<float> whiteNoise (double seconds, std::uint32_t seed, double sampleRate = rate)
    {
        return signals::noise (static_cast<int> (std::lround (seconds * sampleRate)), seed).left;
    }

    struct Range
    {
        float lowest = 2.0f, highest = -2.0f, least = 2.0f;     // of the agreement, and of the weight
        int points = 0;
    };

    /** What the points from one frequency to another say. */
    Range between (const CoherenceReading& reading, double fromHz, double toHz)
    {
        Range r;

        for (int i = 0; i < gridPoints; ++i)
        {
            if (gridFrequency (i) < fromHz || gridFrequency (i) > toHz)
                continue;

            const auto n = static_cast<size_t> (i);
            r.lowest = std::min (r.lowest, reading.agreement[n]);
            r.highest = std::max (r.highest, reading.agreement[n]);
            r.least = std::min (r.least, reading.weight[n]);
            ++r.points;
        }

        return r;
    }

    bool isNothing (const CoherenceReading& reading)
    {
        const auto zero = [] (float x) { return std::abs (x) <= 0.0f; };
        return ! reading.valid
            && std::all_of (reading.agreement.begin(), reading.agreement.end(), zero)
            && std::all_of (reading.weight.begin(), reading.weight.end(), zero);
    }
}

PROREF_TEST (coherenceIsOneForTheSameAndMinusOneForTheOpposite)
{
    // Noise, so that every frequency is there. One channel quieter than the other changes nothing:
    // the two still do the same.
    const auto one = whiteNoise (4.0, 3);

    for (const auto gain : { 1.0, 0.25 })
    {
        const auto same = between (readingOf (fromChannels (one, scaled (one, gain))), 20.0, 20000.0);
        const auto opposite = between (readingOf (fromChannels (one, scaled (one, -gain))), 20.0, 20000.0);
        CHECK (same.points == gridPoints && same.least > 0.0f && opposite.least > 0.0f);
        CHECK_MSG (same.lowest > 0.99999f, "the same at a gain of " << gain << " reads down to " << same.lowest);
        CHECK_MSG (opposite.highest < -0.99999f, "the opposite at a gain of " << gain << " reads up to " << opposite.highest);
    }
}

PROREF_TEST (coherenceOfUnrelatedNoiseIsNearZero)
{
    // Three seconds are a few dozen frames: two channels that have nothing in common read 0 but
    // for the scatter of that many. It is largest at the bottom, where a point is one bin wide.
    double low = 0.0, high = 0.0;

    for (std::uint32_t seed = 1; seed <= 8; ++seed)
    {
        const auto reading = readingOf (fromChannels (whiteNoise (4.0, seed), whiteNoise (4.0, seed + 100)));
        const auto bottom = between (reading, 20.0, 500.0), rest = between (reading, 500.0, 20000.0);
        CHECK (reading.valid);
        low = std::max ({ low, std::abs (static_cast<double> (bottom.lowest)), std::abs (static_cast<double> (bottom.highest)) });
        high = std::max ({ high, std::abs (static_cast<double> (rest.lowest)), std::abs (static_cast<double> (rest.highest)) });
    }

    CHECK_MSG (low < 0.44, "under 500 Hz up to " << low);
    CHECK_MSG (high < 0.22, "over 500 Hz up to " << high);
    std::printf ("    unrelated noise, eight pairs: up to %.2f under 500 Hz (limit 0.44), up to %.2f over it (0.22)\n", low, high);
}

PROREF_TEST (coherenceIsReadWhereInTheSpectrumItIs)
{
    // A bass that is upside down between the channels under a top that is not: under the one it
    // reads -1, over the other +1. And a middle whose mid is as loud as its side by a known
    // factor reads what the two powers make: (M - S) / (M + S).
    constexpr int count = 5 * 48000;
    auto mix = fromChannels (width::bandNoise (count, 1, 40.0, 150.0), {});
    mix.right = scaled (mix.left, -1.0);
    const auto top = width::bandNoise (count, 2, 4000.0, 12000.0);
    width::addTo (mix, fromChannels (top, top));
    width::addTo (mix, width::withWidth (width::bandNoise (count, 3, 400.0, 1600.0), width::bandNoise (count, 4, 400.0, 1600.0), -6.0));

    const auto reading = readingOf (mix);
    const auto bass = between (reading, 50.0, 130.0), treble = between (reading, 4500.0, 11000.0);
    CHECK_MSG (bass.points > 30 && bass.highest < -0.98f, "the bass reads up to " << bass.highest);
    CHECK_MSG (treble.points > 30 && treble.lowest > 0.98f, "the top reads down to " << treble.lowest);

    double sum = 0.0;
    int points = 0;

    for (int i = 0; i < gridPoints; ++i)
    {
        if (gridFrequency (i) > 500.0 && gridFrequency (i) < 1300.0)
        {
            sum += static_cast<double> (reading.agreement[static_cast<size_t> (i)]);
            ++points;
        }
    }

    // (-6 dB of side against the mid: 0.598.)
    const auto side = std::pow (10.0, -0.6);
    const auto wanted = (1.0 - side) / (1.0 + side), mean = sum / points;
    CHECK_MSG (std::abs (mean - wanted) < 0.025, "the middle reads " << mean << " on average, and should read " << wanted);
    std::printf ("    bass upside down: up to %.3f; top the same: down to %.3f; the middle %.3f for %.3f\n",
                 static_cast<double> (bass.highest), static_cast<double> (treble.lowest), mean, wanted);
}

PROREF_TEST (coherenceHasNoReadingWhereNothingSounds)
{
    CoherenceMeter meter;
    meter.prepare (rate);
    CHECK (isNothing (meter.read()));

    // Silence, and noise under -70 dBFS, which is silence to every meter here.
    push (meter, silence (4.0));
    CHECK (isNothing (meter.read()));
    auto faint = signals::noise (4 * 48000, 5);
    signals::scale (faint, signals::dbToGain (-70.0));
    push (meter, faint);
    CHECK (isNothing (meter.read()));

    // One channel alone agrees with nothing.
    push (meter, fromChannels (whiteNoise (4.0, 6), silence (4.0).left));
    CHECK (isNothing (meter.read()));

    // And what has sounded is gone when it has passed out of the last three seconds.
    push (meter, signals::noise (4 * 48000, 7));
    CHECK (meter.read().valid);
    push (meter, silence (2.5));
    CHECK (meter.read().valid);
    push (meter, silence (0.8));
    CHECK (isNothing (meter.read()));
}

PROREF_TEST (coherenceFadesWhatIsQuiet)
{
    // Loud under 300 Hz; from 1 to 3 kHz 67 dB less in each hertz, from 6 kHz on 100 dB less. The
    // slope the analyzer is drawn with gives the second some 14 dB back and the third some 24: 53
    // and 76 dB under the bass, which is about half way out, and out.
    static constexpr int count = 4 * 48000;
    const auto made = [] (double levelDb)
    {
        signals::Stereo s;

        for (const auto& [seed, from, to, db] : { std::array<double, 4> { 1.0, 60.0, 300.0, 0.0 }, std::array<double, 4> { 3.0, 1000.0, 3000.0, -67.0 },
                                                  std::array<double, 4> { 5.0, 6000.0, 12000.0, -100.0 } })
        {
            const auto layer = width::bandNoise (count, static_cast<std::uint32_t> (seed), from, to);
            const auto gain = signals::dbToGain (db + levelDb) / std::sqrt (width::powerOf (layer) / (to - from) * 240.0);

            if (s.left.empty())
                s.left.assign (layer.size(), 0.0f);

            for (size_t n = 0; n < layer.size(); ++n)
                s.left[n] += static_cast<float> (gain * static_cast<double> (layer[n]));
        }

        s.right = s.left;
        return s;
    };

    const auto loud = readingOf (made (-10.0)), quiet = readingOf (made (-40.0));
    const auto bass = between (loud, 80.0, 250.0), middle = between (loud, 1200.0, 2500.0);
    CHECK_MSG (bass.least >= 1.0f, "the bass counts down to " << bass.least);
    double most = 0.0, apart = 0.0;

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto n = static_cast<size_t> (i);

        if (gridFrequency (i) > 1200.0 && gridFrequency (i) < 2500.0)
            most = std::max (most, static_cast<double> (loud.weight[n]));

        if (gridFrequency (i) > 7000.0 && gridFrequency (i) < 11000.0)
            CHECK_MSG (std::abs (loud.weight[n]) <= 0.0f && std::abs (loud.agreement[n]) <= 0.0f, gridFrequency (i) << " Hz counts for " << loud.weight[n]);

        // The same music 30 dB down reads the same.
        apart = std::max (apart, static_cast<double> (std::abs (loud.weight[n] - quiet.weight[n])));
    }

    CHECK_MSG (middle.least > 0.1f && most < 0.8, "the middle counts for " << middle.least << " to " << most);
    CHECK_MSG (apart < 0.01, "30 dB down, a point counts for " << apart << " more or less");
    std::printf ("    53 dB under the bass: counts for %.2f to %.2f\n", static_cast<double> (middle.least), most);
}

PROREF_TEST (coherenceIsTheSameInAnyBlocksAndAtAnyRate)
{
    const auto sound = width::music (4.0, 11, { -3.0, -12.0, -6.0, 2.0 }, rate);
    const auto whole = readingOf (sound, rate, sound.size());

    for (const auto blockSize : { 1, 37, 512, 4096, 8192 })
    {
        const auto cut = readingOf (sound, rate, blockSize);
        CHECK_MSG (std::memcmp (cut.agreement.data(), whole.agreement.data(), sizeof (GridSpectrum)) == 0
                       && std::memcmp (cut.weight.data(), whole.weight.data(), sizeof (GridSpectrum)) == 0, "blocks of " << blockSize);
    }

    // A bass that is upside down, and an octave over it everything in order, at the rates a host may
    // run at: a frame is as long in seconds at every one, and tells the two apart at every one.
    for (const auto other : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        const auto count = static_cast<int> (4.0 * other);
        auto mix = fromChannels (width::bandNoise (count, 1, 40.0, 80.0, other), {});
        mix.right = scaled (mix.left, -1.0);
        const auto top = width::bandNoise (count, 2, 160.0, 8000.0, other);
        width::addTo (mix, fromChannels (top, top));
        const auto reading = readingOf (mix, other);
        const auto bass = between (reading, 45.0, 75.0), rest = between (reading, 190.0, 7000.0);
        CHECK_MSG (bass.highest < -0.98f && rest.lowest > 0.98f, other << " Hz: the bass up to " << bass.highest << ", the rest down to " << rest.lowest);
    }
}

PROREF_TEST (coherenceIsNotSpoiltByWhatIsNoSound)
{
    // A sample that is no number, or far too large to be sound, takes the frames it is in with it
    // and no more.
    const auto one = whiteNoise (4.0, 9);

    for (const auto bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1.0e30f })
    {
        auto input = fromChannels (one, one);
        input.right[3 * 48000] = bad;
        const auto reading = between (readingOf (input), 20.0, 20000.0);
        CHECK_MSG (reading.points == gridPoints && reading.lowest > 0.99999f && reading.least > 0.0f, "with a sample of " << bad << " it reads down to " << reading.lowest);

        // Nothing but such samples is no reading.
        CHECK (isNothing (readingOf (fromChannels (std::vector<float> (4 * 48000, bad), std::vector<float> (4 * 48000, bad)))));
    }
}
