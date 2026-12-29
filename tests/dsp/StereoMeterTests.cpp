// The meter behind the WIDTH and CORRELATION rows: a band's width is the one the stereo match
// measures of the same sound, the correlation is +1, 0 and -1 where it should be, and where
// there is nothing to read the meter says so instead of showing a number.
//
// Nothing here needs JUCE.

#include "Signals.h"
#include "TestFramework.h"
#include "Width.h"

#include "dsp/BandSplit.h"
#include "dsp/StereoMeter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <vector>

using namespace proref::dsp;

namespace
{
    constexpr double rate = 48000.0;
    constexpr size_t bandCount = static_cast<size_t> (BandLayout::numBands);

    void push (StereoMeter& meter, const signals::Stereo& signal, int blockSize, bool bandsToo)
    {
        for (int start = 0; start < signal.size(); start += blockSize)
            meter.push (signal.left.data() + start, signal.right.data() + start, std::min (blockSize, signal.size() - start), bandsToo);
    }

    StereoMeter::Reading readingOf (const signals::Stereo& signal, int blockSize = 480, bool bandsToo = true)
    {
        StereoMeter meter;
        meter.prepare (rate, true);
        push (meter, signal, blockSize, bandsToo);
        return meter.read();
    }

    signals::Stereo repeated (const signals::Stereo& piece, int times)
    {
        signals::Stereo s;

        for (int i = 0; i < times; ++i)
            s.append (piece);

        return s;
    }

    /** A sine in each channel, of pitches of their own. */
    signals::Stereo twoSines (double leftHz, double rightHz, double seconds)
    {
        auto s = signals::sine (rate, leftHz, -12.0, seconds);
        s.right = signals::sine (rate, rightHz, -12.0, seconds).left;
        return s;
    }

    signals::Stereo silence (double seconds)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (std::lround (seconds * rate)), 0.0f);
        s.right = s.left;
        return s;
    }

    signals::Stereo scaled (signals::Stereo s, double leftGain, double rightGain)
    {
        for (auto& sample : s.left)
            sample = static_cast<float> (leftGain * static_cast<double> (sample));

        for (auto& sample : s.right)
            sample = static_cast<float> (rightGain * static_cast<double> (sample));

        return s;
    }
}

//==============================================================================
PROREF_TEST (stereoMeterReadsWhatTheSolverReads)
{
    // Music that comes round every three seconds, so that the meter's last three seconds and
    // the stretch the stereo match measures hold the same sound. (Of music that does not come
    // round, three seconds of the low band read up to 0.6 dB off what twenty seconds read:
    // measured on three seeds. That is the music, not the meter.)
    for (const std::uint32_t seed : { 7u, 11u })
    {
        const auto music = repeated (width::music (3.0, seed, { -12.0, -8.0, -5.0, -3.0 }, rate), 7);
        const auto solver = width::bandWidths (music, width::Split::fir, rate);

        // Measured: 0.0008 dB at the largest, over these three block sizes.
        for (const int blockSize : { 480, 441, 4096 })
        {
            const auto reading = readingOf (music, blockSize);

            for (size_t b = 0; b < bandCount; ++b)
            {
                CHECK_MSG (reading.hasWidth[b], "seed " << seed << ", blocks of " << blockSize << ", band " << b << " has no width");
                CHECK_MSG (std::abs (static_cast<double> (reading.widthDb[b]) - solver[b]) <= 0.002,
                           "seed " << seed << ", blocks of " << blockSize << ", band " << b << ": the meter reads " << reading.widthDb[b]
                               << " dB, the stereo match " << solver[b] << " dB");
            }
        }
    }
}

PROREF_TEST (stereoMeterReadsTheSameAtOtherSampleRates)
{
    // The pieces the meter adds up in are lengths in samples, and its split is another length
    // at every rate. The same checks at 44.1 and at 96 kHz: music that comes round every three
    // seconds against the stereo match's measure of it, and a sine that is turned upside down
    // for its last 0.3 s. Measured: 0.0012 dB at the largest (the low band at 44.1 kHz).
    for (const double otherRate : { 44100.0, 96000.0 })
    {
        const auto music = repeated (width::music (3.0, 7, { -12.0, -8.0, -5.0, -3.0 }, otherRate), 7);
        const auto solver = width::bandWidths (music, width::Split::fir, otherRate);

        StereoMeter meter;
        meter.prepare (otherRate, true);
        push (meter, music, 441, true);
        const auto reading = meter.read();

        auto furthest = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            CHECK_MSG (reading.hasWidth[b], otherRate << " Hz, band " << b << " has no width");
            CHECK_MSG (std::abs (static_cast<double> (reading.widthDb[b]) - solver[b]) <= 0.0016,
                       otherRate << " Hz, band " << b << ": the meter reads " << reading.widthDb[b] << " dB, the stereo match " << solver[b] << " dB");
            furthest = std::max (furthest, std::abs (static_cast<double> (reading.widthDb[b]) - solver[b]));
        }

        std::printf ("    %.0f Hz: the meter is %.4f dB from the stereo match at the most\n", otherRate, furthest);

        auto sine = signals::sine (otherRate, 440.0, -12.0, 1.0);
        sine.append (scaled (signals::sine (otherRate, 440.0, -12.0, 0.3), 1.0, -1.0));

        StereoMeter correlation;
        correlation.prepare (otherRate, false);
        push (correlation, sine, 441, false);
        CHECK (correlation.read().hasCorrelation);
        CHECK_MSG (std::abs (correlation.read().correlation + 1.0f) <= 1.0e-6f, otherRate << " Hz: upside down for 0.3 s reads " << correlation.read().correlation);
    }
}

PROREF_TEST (stereoMeterWidthsAreOfTheLastThreeSeconds)
{
    // Ten seconds that are wide, then three and a quarter that are narrow: only the narrow is
    // read. (A meter that looked back a quarter second further would hold the last of the
    // wide, which the split still gives out 43 ms after it ended.)
    const auto narrow = width::music (3.25, 5, { -14.0, -14.0, -14.0, -14.0 }, rate);
    auto signal = width::music (10.0, 3, { -2.0, -2.0, -2.0, -2.0 }, rate);
    signal.append (narrow);

    const auto reading = readingOf (signal);
    const auto alone = readingOf (narrow);

    // Measured: the same to the last digit printed.
    for (size_t b = 0; b < bandCount; ++b)
    {
        CHECK_MSG (reading.hasWidth[b] && alone.hasWidth[b], "band " << b << " has no width");
        CHECK_MSG (std::abs (reading.widthDb[b] - alone.widthDb[b]) <= 0.001f,
                   "band " << b << " reads " << reading.widthDb[b] << " dB after wide music, " << alone.widthDb[b] << " dB without it");
    }
}

PROREF_TEST (stereoMeterShowsNoWidthWhereThereIsNothingToRead)
{
    // Before any audio, and in silence.
    {
        StereoMeter meter;
        meter.prepare (rate, true);
        CHECK (! meter.read().hasWidth[0] && ! meter.read().hasCorrelation);

        const auto reading = readingOf (silence (4.0));

        for (size_t b = 0; b < bandCount; ++b)
            CHECK_MSG (! reading.hasWidth[b], "band " << b << " has a width in silence");
    }

    // Under -70 dBFS: nothing. Over it: a width.
    {
        const auto music = width::music (4.0, 9, { -6.0, -6.0, -6.0, -6.0 }, rate);
        const auto level = 10.0 * std::log10 (0.5 * (width::powerOf (music.left) + width::powerOf (music.right)));
        const auto quiet = scaled (music, signals::dbToGain (-73.0 - level), signals::dbToGain (-73.0 - level));
        const auto heard = scaled (music, signals::dbToGain (-67.0 - level), signals::dbToGain (-67.0 - level));

        for (size_t b = 0; b < bandCount; ++b)
        {
            CHECK_MSG (! readingOf (quiet).hasWidth[b], "band " << b << " has a width at -73 dBFS");
            CHECK_MSG (readingOf (heard).hasWidth[b], "band " << b << " has no width at -67 dBFS");
        }
    }

    // A band with next to nothing in it has no width: a sine at 1 kHz leaves the low band and
    // the high band empty (both lie more than 60 dB under it), and the two bands it is in read.
    {
        const auto reading = readingOf (twoSines (1000.0, 1000.0, 4.0));
        CHECK (! reading.hasWidth[0]);
        CHECK (reading.hasWidth[1] && reading.hasWidth[2]);
        CHECK (! reading.hasWidth[3]);

        // Both channels the same: no side at all.
        CHECK_MSG (reading.widthDb[2] <= StereoMeter::noSideDb, "a mono band reads " << reading.widthDb[2] << " dB");
    }

    // The floor is 60 dB under the whole signal: with a sine at 50 Hz beside the one at 1 kHz,
    // the low band has a width while it is 55 dB under the whole, and none 65 dB under it.
    {
        const auto withLowSine = [] (double underDb)
        {
            auto s = twoSines (1000.0, 1000.0, 4.0);
            const auto low = signals::sine (rate, 50.0, -12.0 - underDb, 4.0);

            for (size_t i = 0; i < s.left.size(); ++i)
            {
                s.left[i] += low.left[i];
                s.right[i] += low.right[i];
            }

            return s;
        };

        CHECK_MSG (readingOf (withLowSine (55.0)).hasWidth[0], "a band 55 dB under the whole signal has no width");
        CHECK_MSG (! readingOf (withLowSine (65.0)).hasWidth[0], "a band 65 dB under the whole signal has a width");
    }

    // Widths that are not wanted are forgotten, and start again from the audio that comes then.
    {
        const auto wide = width::music (4.0, 3, { -2.0, -2.0, -2.0, -2.0 }, rate);
        const auto narrow = width::music (4.0, 5, { -14.0, -14.0, -14.0, -14.0 }, rate);

        StereoMeter meter;
        meter.prepare (rate, true);
        push (meter, wide, 480, true);
        CHECK (meter.read().hasWidth[1]);

        push (meter, wide, 480, false);
        CHECK (! meter.read().hasWidth[1]);
        CHECK (meter.read().hasCorrelation);

        push (meter, narrow, 480, true);
        const auto alone = readingOf (narrow);

        for (size_t b = 0; b < bandCount; ++b)
            CHECK_MSG (meter.read().hasWidth[b] && std::abs (meter.read().widthDb[b] - alone.widthDb[b]) <= 0.001f,
                       "band " << b << " reads " << meter.read().widthDb[b] << " dB, " << alone.widthDb[b] << " dB from a meter that heard nothing else");
    }

    // A meter that was never asked for bands gives none, whatever it is told later.
    {
        StereoMeter meter;
        meter.prepare (rate, false);
        push (meter, width::music (4.0, 3, { -2.0, -2.0, -2.0, -2.0 }, rate), 480, true);
        CHECK (! meter.read().hasWidth[1]);
        CHECK (meter.read().hasCorrelation);
    }
}

PROREF_TEST (stereoMeterCorrelationIsPlusOneNoughtAndMinusOne)
{
    const auto mono = signals::sine (rate, 440.0, -12.0, 1.0);

    {
        const auto reading = readingOf (mono, 480, false);
        CHECK (reading.hasCorrelation);
        CHECK_NEAR (reading.correlation, 1.0, 1.0e-6);
    }

    {
        const auto reading = readingOf (scaled (mono, 1.0, -0.5), 480, false);
        CHECK (reading.hasCorrelation);
        CHECK_NEAR (reading.correlation, -1.0, 1.0e-6);
    }

    // Two sines of different pitch have nothing in common. Measured: 0.0004 and 0.0000 for the
    // first two pairs. Two low sines close in pitch read further from nought, because 0.3 s
    // holds only ten of the beats between them: 0.0135 for 97 Hz against 131 Hz.
    struct Pair { double leftHz, rightHz; float limit; };

    for (const auto& pair : { Pair { 440.0, 587.33, 0.001f }, Pair { 1000.0, 3210.0, 0.001f }, Pair { 97.0, 131.0, 0.02f } })
        for (const int blockSize : { 480, 441 })
        {
            const auto reading = readingOf (twoSines (pair.leftHz, pair.rightHz, 1.0), blockSize, false);
            CHECK (reading.hasCorrelation);
            CHECK_MSG (std::abs (reading.correlation) <= pair.limit, pair.leftHz << " Hz against " << pair.rightHz << " Hz reads " << reading.correlation);
        }

    // Half the side of the mid: (1 - 0.25) / (1 + 0.25) = 0.6, by the arithmetic of two noises
    // that have nothing in common. Measured: 0.5995.
    {
        const auto count = static_cast<int> (rate);
        const auto reading = readingOf (width::withWidth (width::noise (count, 1), width::noise (count, 2), -6.0206), 480, false);
        CHECK (reading.hasCorrelation);
        CHECK_NEAR (reading.correlation, 0.6, 0.001);
    }
}

PROREF_TEST (stereoMeterCorrelationIsOfTheLastThirdOfASecond)
{
    const auto mono = signals::sine (rate, 440.0, -12.0, 1.0);

    // In phase for a second, then upside down for 0.3 s: the reading is -1, not in between.
    {
        auto signal = mono;
        auto tail = scaled (signals::sine (rate, 440.0, -12.0, 0.3), 1.0, -1.0);
        signal.append (tail);
        CHECK_NEAR (readingOf (signal, 480, false).correlation, -1.0, 1.0e-6);
    }

    // No reading in silence, with one channel only, or with one channel under -70 dBFS; a
    // reading with both over it.
    CHECK (! readingOf (silence (1.0), 480, false).hasCorrelation);
    CHECK (! readingOf (scaled (mono, 1.0, 0.0), 480, false).hasCorrelation);
    CHECK (! readingOf (scaled (mono, 0.0, 1.0), 480, false).hasCorrelation);

    // The sine's mean power is -15 dBFS: 58 dB down it is at -73 dBFS, 52 dB down at -67.
    CHECK (! readingOf (scaled (mono, 1.0, signals::dbToGain (-58.0)), 480, false).hasCorrelation);
    CHECK (readingOf (scaled (mono, 1.0, signals::dbToGain (-52.0)), 480, false).hasCorrelation);

    // After music, 0.3 s of silence: nothing to read any more. And reset() forgets at once.
    {
        StereoMeter meter;
        meter.prepare (rate, false);
        push (meter, mono, 480, false);
        CHECK (meter.read().hasCorrelation);
        push (meter, silence (0.3), 480, false);
        CHECK (! meter.read().hasCorrelation);

        push (meter, mono, 480, false);
        CHECK (meter.read().hasCorrelation);
        meter.reset();
        CHECK (! meter.read().hasCorrelation);
    }

    // What is not a number is silence to the meter: the reading stays one.
    {
        auto signal = mono;
        signal.left[signal.left.size() - 100] = std::numeric_limits<float>::quiet_NaN();
        signal.right[signal.right.size() - 50] = std::numeric_limits<float>::infinity();
        const auto reading = readingOf (signal);
        CHECK (reading.hasCorrelation && std::isfinite (reading.correlation));
        CHECK (reading.correlation > 0.99f);
    }
}
