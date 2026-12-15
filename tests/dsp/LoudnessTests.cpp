// Loudness and true peak against the documents that define them: the published K weighting, the
// EBU Tech 3341 and 3342 test signals (made here from their definitions), and true peak between
// the samples.

#include "Signals.h"
#include "TestFramework.h"

#include "dsp/Loudness.h"

using namespace proref::dsp;

namespace
{
    /** The sub-block energies of a signal, as the offline measurements take them. */
    std::vector<double> subBlocks (const signals::Stereo& s, double sampleRate)
    {
        KWeightingFilter filter;
        filter.prepare (sampleRate);
        const auto length = subBlockLength (sampleRate);
        std::vector<double> energies;

        for (int start = 0; start + length <= s.size(); start += length)
            energies.push_back (filter.sumOfSquares (s.left.data() + start, s.right.data() + start, length) / length);

        return energies;
    }

    LoudnessReadings metered (const signals::Stereo& s, double sampleRate, int blockSize = 1024)
    {
        LoudnessMeter meter;
        meter.prepare (sampleRate);

        for (int start = 0; start < s.size(); start += blockSize)
            meter.process (s.left.data() + start, s.right.data() + start, std::min (blockSize, s.size() - start));

        return meter.read();
    }

    signals::Stereo steps (double sampleRate, std::initializer_list<std::pair<double, double>> levelsAndSeconds)
    {
        signals::Stereo s;

        for (const auto& step : levelsAndSeconds)
            s.append (signals::sine (sampleRate, 1000.0, step.first, step.second));

        return s;
    }
}

PROREF_TEST (kWeightingIsThePublishedFilterAt48k)
{
    const auto k = designKWeighting (48000.0);

    // ITU-R BS.1770-4, tables 1 and 2. The filter here is the analogue prototype those tables were
    // made from, carried to the sample rate: it lands on them to eight decimal places.
    CHECK_NEAR (k.shelf.b0, 1.53512485958697, 1.0e-8);
    CHECK_NEAR (k.shelf.b1, -2.69169618940638, 1.0e-8);
    CHECK_NEAR (k.shelf.b2, 1.19839281085285, 1.0e-8);
    CHECK_NEAR (k.shelf.a1, -1.69065929318241, 1.0e-8);
    CHECK_NEAR (k.shelf.a2, 0.73248077421585, 1.0e-8);
    CHECK_NEAR (k.highPass.b0, 1.0, 0.0);
    CHECK_NEAR (k.highPass.b1, -2.0, 0.0);
    CHECK_NEAR (k.highPass.b2, 1.0, 0.0);
    CHECK_NEAR (k.highPass.a1, -1.99004745483398, 1.0e-8);
    CHECK_NEAR (k.highPass.a2, 0.99007225036621, 1.0e-8);
}

PROREF_TEST (sineAtMinus23ReadsMinus23AtEveryRate)
{
    for (const auto rate : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
    {
        const auto s = signals::sine (rate, 1000.0, -23.0, 20.0);
        const auto r = metered (s, rate);
        CHECK_NEAR (r.momentary, -23.0, 0.1);
        CHECK_NEAR (r.shortTerm, -23.0, 0.1);
        CHECK_NEAR (r.integrated, -23.0, 0.1);
        CHECK_NEAR (r.recent, -23.0, 0.1);
        CHECK_NEAR (integratedLoudness (subBlocks (s, rate).data(), static_cast<int> (subBlocks (s, rate).size())), -23.0, 0.1);

        // A sine's true peak is its amplitude, and its loudness at 1 kHz is that level too.
        CHECK_NEAR (r.truePeak, -23.0, 0.1);
        CHECK_NEAR (r.peakToShortTerm, 0.0, 0.2);
    }
}

PROREF_TEST (ebu3341IntegratedLoudness)
{
    const auto rate = 48000.0;

    struct Case { const char* name; signals::Stereo signal; double expected; };

    const Case cases[] = {
        { "2: -33 dBFS", steps (rate, { { -33.0, 20.0 } }), -33.0 },
        { "3: relative gate", steps (rate, { { -36.0, 10.0 }, { -23.0, 60.0 }, { -36.0, 10.0 } }), -23.0 },
        { "4: both gates", steps (rate, { { -72.0, 10.0 }, { -36.0, 10.0 }, { -23.0, 60.0 }, { -36.0, 10.0 }, { -72.0, 10.0 } }), -23.0 },
        { "5: three levels", steps (rate, { { -26.0, 20.0 }, { -20.0, 20.1 }, { -26.0, 20.0 } }), -23.0 },
    };

    for (const auto& c : cases)
    {
        const auto e = subBlocks (c.signal, rate);
        CHECK_NEAR (integratedLoudness (e.data(), static_cast<int> (e.size())), c.expected, 0.1);
    }

    // The running meter agrees with the offline measurement.
    CHECK_NEAR (metered (cases[1].signal, rate).integrated, -23.0, 0.1);
    CHECK_NEAR (metered (cases[3].signal, rate, 333).integrated, -23.0, 0.1);
}

PROREF_TEST (ebu3342LoudnessRange)
{
    const auto rate = 48000.0;

    struct Case { signals::Stereo signal; double expected; };

    const Case cases[] = {
        { steps (rate, { { -20.0, 20.0 }, { -30.0, 20.0 } }), 10.0 },
        { steps (rate, { { -20.0, 20.0 }, { -15.0, 20.0 } }), 5.0 },
        { steps (rate, { { -40.0, 20.0 }, { -20.0, 20.0 } }), 20.0 },
        { steps (rate, { { -50.0, 20.0 }, { -35.0, 20.0 }, { -20.0, 20.0 }, { -35.0, 20.0 }, { -50.0, 20.0 } }), 15.0 },
    };

    for (const auto& c : cases)
    {
        const auto e = subBlocks (c.signal, rate);
        CHECK_NEAR (loudnessRange (e.data(), static_cast<int> (e.size())), c.expected, 1.0);
    }

    CHECK_NEAR (metered (cases[0].signal, rate).range, 10.0, 1.0);
    CHECK_NEAR (metered (cases[3].signal, rate, 4096).range, 15.0, 1.0);
}

PROREF_TEST (truePeakIsFoundBetweenTheSamples)
{
    // A sine at a quarter of the sample rate, 45 degrees on: every sample is 3 dB under the peak.
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
    {
        const auto s = signals::sine (rate, rate / 4.0, 0.0, 1.0, signals::pi / 4.0);

        float samplePeak = 0.0f;

        for (const auto x : s.left)
            samplePeak = std::max (samplePeak, std::abs (x));

        CHECK_NEAR (gainToDb (samplePeak), -3.01, 0.01);

        TruePeakDetector detector;
        detector.prepare (rate);
        const auto truePeak = gainToDb (detector.process (s.left.data(), s.right.data(), s.size()));
        CHECK (truePeak <= 0.2);
        CHECK (truePeak >= -0.4);
    }

    // From 176.4 kHz up the samples themselves are close enough.
    TruePeakDetector detector;
    detector.prepare (192000.0);
    CHECK (detector.oversampling() == 1);

    // A lone full-scale sample is its own peak, at every rate.
    for (const auto rate : { 48000.0, 96000.0, 192000.0 })
    {
        signals::Stereo s;
        s.left.assign (256, 0.0f);
        s.right.assign (256, 0.0f);
        s.right[100] = -1.0f;
        detector.prepare (rate);
        CHECK_NEAR (detector.process (s.left.data(), s.right.data(), s.size()), 1.0, 1.0e-6);
    }
}

PROREF_TEST (meterReadsTheSameInAnyBlockSize)
{
    const auto s = signals::noise (48000 * 8, 7);
    const auto reference = metered (s, 48000.0, 480000);

    for (const auto block : { 1, 32, 511, 4096 })
    {
        const auto r = metered (s, 48000.0, block);
        CHECK_NEAR (r.integrated, reference.integrated, 1.0e-9);
        CHECK_NEAR (r.shortTerm, reference.shortTerm, 1.0e-9);
        CHECK_NEAR (r.truePeak, reference.truePeak, 1.0e-6);
    }
}

PROREF_TEST (meterIsSilentOnSilenceAndRecoversFromBadInput)
{
    LoudnessMeter meter;
    meter.prepare (48000.0);

    std::vector<float> silence (48000 * 4, 0.0f);
    meter.process (silence.data(), silence.data(), static_cast<int> (silence.size()));
    auto r = meter.read();
    CHECK (! (r.integrated > minusInfinity));
    CHECK (! (r.shortTerm > minusInfinity));
    CHECK (! (r.truePeak > minusInfinity));
    CHECK (! (r.recent > minusInfinity));

    // A NaN and an infinity go in; afterwards the meter reads a sine correctly again.
    std::vector<float> bad (1000, 0.25f);
    bad[10] = std::numeric_limits<float>::quiet_NaN();
    bad[500] = std::numeric_limits<float>::infinity();
    meter.process (bad.data(), bad.data(), static_cast<int> (bad.size()));

    // (The integrated loudness is started afresh once the bad input has left the 400 ms window.)
    const auto s = signals::sine (48000.0, 1000.0, -18.0, 6.0);
    meter.process (s.left.data(), s.right.data(), 48000);
    meter.resetIntegrated();
    meter.process (s.left.data() + 48000, s.right.data() + 48000, s.size() - 48000);
    r = meter.read();
    CHECK_NEAR (r.shortTerm, -18.0, 0.1);
    CHECK_NEAR (r.integrated, -18.0, 0.1);
    CHECK_NEAR (r.truePeak, -18.0, 0.1);
}

PROREF_TEST (recentLoudnessFollowsTheLastHalfMinuteAndIgnoresSilence)
{
    LoudnessMeter meter;
    meter.prepare (48000.0);

    auto s = signals::sine (48000.0, 1000.0, -30.0, 40.0);
    s.append (signals::sine (48000.0, 1000.0, -14.0, 35.0));
    meter.process (s.left.data(), s.right.data(), s.size());
    CHECK_NEAR (meter.read().recent, -14.0, 0.1);

    // A minute of silence afterwards changes nothing: it is not counted.
    std::vector<float> silence (48000 * 60, 0.0f);
    meter.process (silence.data(), silence.data(), static_cast<int> (silence.size()));
    CHECK_NEAR (meter.read().recent, -14.0, 0.1);
}
