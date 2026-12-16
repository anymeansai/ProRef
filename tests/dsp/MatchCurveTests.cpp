// The EQ match curve: it finds a known EQ, leaves loudness out, and does not depend on the sample
// rate of the files or on anything the display is set to (docs/BUILD_PLAN.md, 5.3).

#include "Measure.h"
#include "TestFramework.h"

#include "dsp/MatchCurve.h"

using namespace proref::dsp;

namespace
{
    /** The RMS distance between a curve and what it should be, over a range of frequencies. */
    template <typename Expected>
    double rmsError (const GridCurve& curve, Expected&& expected, double fromHz, double toHz)
    {
        double sum = 0.0;
        int count = 0;

        for (int i = measure::pointAt (fromHz); i <= measure::pointAt (toHz); ++i)
        {
            const auto error = static_cast<double> (curve[static_cast<size_t> (i)]) - expected (gridFrequency (i));
            sum += error * error;
            ++count;
        }

        return std::sqrt (sum / count);
    }
}

PROREF_TEST (matchFindsAKnownEq)
{
    // The reference is my own signal through a shelf, a bell and a shelf: the curve is that EQ.
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 20, 3);
    const measure::KnownEq eq (rate);
    const auto reference = eq.apply (mine);

    const auto match = solveMatch (measure::longTerm (mine, rate), measure::longTerm (reference, rate), {});
    CHECK (match.valid);

    const auto error = rmsError (match.db, [&] (double f) { return eq.gainDbAt (f) - match.offsetDb; }, 40.0, 16000.0);
    CHECK_MSG (error <= 0.5, "RMS error " << error << " dB");
}

PROREF_TEST (matchLeavesLoudnessOut)
{
    // The same audio 9 dB louder: nothing to change in tone, and the 9 dB are reported.
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 10, 7);
    auto reference = mine;
    signals::scale (reference, signals::dbToGain (9.0));

    const auto match = solveMatch (measure::longTerm (mine, rate), measure::longTerm (reference, rate), {});
    CHECK (match.valid);
    CHECK_NEAR (match.offsetDb, 9.0, 0.01);

    for (int i = 0; i < gridPoints; ++i)
        CHECK_NEAR (match.db[static_cast<size_t> (i)], 0.0, 0.01);
}

PROREF_TEST (matchOfASignalWithItselfIsNothing)
{
    const auto spectrum = measure::longTerm (measure::programNoise (48000 * 5, 21), 48000.0);
    const auto match = solveMatch (spectrum, spectrum, {});
    CHECK (match.valid);
    CHECK_NEAR (match.offsetDb, 0.0, 1.0e-4);

    for (int i = 0; i < gridPoints; ++i)
        CHECK_NEAR (match.db[static_cast<size_t> (i)], 0.0, 1.0e-4);
}

PROREF_TEST (matchWorksBetweenDifferentRecordings)
{
    // Two different stretches of noise, one equalised and 9.5 dB louder: still that EQ.
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 10, 31);
    const measure::KnownEq eq (rate);
    auto reference = eq.apply (measure::programNoise (48000 * 10, 77));
    signals::scale (reference, signals::dbToGain (9.5));

    const auto match = solveMatch (measure::longTerm (mine, rate), measure::longTerm (reference, rate), {});
    CHECK (match.valid);

    // The loudness taken out is the 9.5 dB and the EQ's own middle.
    const auto error = rmsError (match.db, [&] (double f) { return eq.gainDbAt (f) + 9.5 - match.offsetDb; }, 40.0, 16000.0);
    CHECK_MSG (error <= 0.5, "RMS error " << error << " dB");
}

PROREF_TEST (matchIsTheSameWhateverRateTheReferenceFileHas)
{
    // The same recording as a 44.1 and as a 96 kHz file, each brought to a 48 kHz session.
    const auto session = 48000.0;
    const auto mine = measure::programNoise (48000 * 10, 5);
    const measure::KnownEq eq (session);
    const auto original = eq.apply (measure::programNoise (48000 * 10, 9));

    const auto from44 = measure::resampled (measure::resampled (original, session, 44100.0), 44100.0, session);
    const auto from96 = measure::resampled (measure::resampled (original, session, 96000.0), 96000.0, session);

    const auto mineSpectrum = measure::longTerm (mine, session);
    const auto a = solveMatch (mineSpectrum, measure::longTerm (from44, session), {});
    const auto b = solveMatch (mineSpectrum, measure::longTerm (from96, session), {});
    CHECK (a.valid && b.valid);

    for (int i = measure::pointAt (40.0); i <= measure::pointAt (18000.0); ++i)
        CHECK_NEAR (a.db[static_cast<size_t> (i)], b.db[static_cast<size_t> (i)], 0.5);
}

PROREF_TEST (matchAmountScalesTheDecibels)
{
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 5, 13);
    const auto match = solveMatch (measure::longTerm (mine, rate), measure::longTerm (measure::KnownEq (rate).apply (mine), rate), {});
    const auto half = scaledCurve (match.db, 0.5f);
    const auto none = scaledCurve (match.db, 0.0f);

    for (int i = 0; i < gridPoints; ++i)
    {
        CHECK_NEAR (half[static_cast<size_t> (i)], 0.5 * match.db[static_cast<size_t> (i)], 1.0e-6);
        CHECK_NEAR (none[static_cast<size_t> (i)], 0.0, 0.0);
    }
}

PROREF_TEST (matchStaysInsideItsLimitsAndItsRegion)
{
    // A reference with far more of everything at the ends than is safe to add.
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 5, 17);
    auto reference = mine;
    const auto low = measure::Biquad::shelf (rate, 200.0, 24.0, false);
    const auto high = measure::Biquad::shelf (rate, 4000.0, 24.0, true);

    for (auto* channel : { &reference.left, &reference.right })
    {
        low.process (*channel);
        high.process (*channel);
    }

    const auto mineSpectrum = measure::longTerm (mine, rate);
    const auto referenceSpectrum = measure::longTerm (reference, rate);
    const auto match = solveMatch (mineSpectrum, referenceSpectrum, {});
    CHECK (match.valid);

    for (int i = 0; i < gridPoints; ++i)
    {
        CHECK (std::abs (match.db[static_cast<size_t> (i)]) <= matchCurveLimitDb + 1.0e-4f);

        // Boosts fade away towards 20 Hz and 20 kHz.
        if (gridFrequency (i) <= 20.5 || gridFrequency (i) >= 19900.0)
            CHECK (match.db[static_cast<size_t> (i)] <= 0.2f);
    }

    CHECK (match.db[static_cast<size_t> (measure::pointAt (60.0))] > 6.0f);
    CHECK (match.db[static_cast<size_t> (measure::pointAt (12000.0))] > 6.0f);

    // With the action region set to 200 Hz to 2 kHz, nothing happens an octave outside it.
    MatchSettings region;
    region.lowHz = 200.0;
    region.highHz = 2000.0;
    const auto limited = solveMatch (mineSpectrum, referenceSpectrum, region);

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto f = gridFrequency (i);

        if (f < 100.0 || f > 4000.0)
            CHECK_NEAR (limited.db[static_cast<size_t> (i)], 0.0, 0.0);
        else if (f > 220.0 && f < 1800.0)
            CHECK_NEAR (limited.db[static_cast<size_t> (i)], match.db[static_cast<size_t> (i)], 1.0e-4);
    }
}

PROREF_TEST (matchDoesNotBoostWhatIsNotThere)
{
    // My signal has nothing above 6 kHz (a steep low-pass); the reference has. Raising my noise
    // floor by 12 dB would not give me the reference's top end.
    const auto rate = 48000.0;
    const auto reference = measure::programNoise (48000 * 5, 19);
    auto mine = reference;

    for (int pass = 0; pass < 8; ++pass)
    {
        const measure::Biquad lowPass = [&]
        {
            const auto w = 2.0 * signals::pi * 6000.0 / rate;
            const auto alpha = std::sin (w) / (2.0 * 0.7071);
            const auto a0 = 1.0 + alpha;
            const auto c = std::cos (w);
            return measure::Biquad { (1.0 - c) / 2.0 / a0, (1.0 - c) / a0, (1.0 - c) / 2.0 / a0, -2.0 * c / a0, (1.0 - alpha) / a0 };
        }();

        lowPass.process (mine.left);
        lowPass.process (mine.right);
    }

    const auto match = solveMatch (measure::longTerm (mine, rate), measure::longTerm (reference, rate), {});
    CHECK (match.valid);
    CHECK_NEAR (match.db[static_cast<size_t> (measure::pointAt (1000.0))], 0.0, 0.5);

    // 16 poles at 6 kHz are more than 90 dB down by 15 kHz.
    for (int i = measure::pointAt (15000.0); i < gridPoints; ++i)
        CHECK (match.db[static_cast<size_t> (i)] <= 0.01f);
}

PROREF_TEST (matchOfSilenceIsNoMatch)
{
    const GridSpectrum nothing {};
    const auto something = measure::longTerm (measure::programNoise (48000 * 2, 1), 48000.0);
    CHECK (! solveMatch (nothing, something, {}).valid);
    CHECK (! solveMatch (something, nothing, {}).valid);
}

PROREF_TEST (matchSmoothControlWidensTheBands)
{
    // A narrow bell is found at 1/12 octave and spread out at one octave.
    const auto rate = 48000.0;
    const auto mine = measure::programNoise (48000 * 20, 41);
    auto reference = mine;
    const auto bell = measure::Biquad::bell (rate, 1000.0, 6.0, 6.0);
    bell.process (reference.left);
    bell.process (reference.right);

    const auto mineSpectrum = measure::longTerm (mine, rate);
    const auto referenceSpectrum = measure::longTerm (reference, rate);
    float previous = 100.0f;

    for (const auto width : smoothWidths)
    {
        MatchSettings settings;
        settings.smoothOctaves = width;
        const auto match = solveMatch (mineSpectrum, referenceSpectrum, settings);
        const auto peak = match.db[static_cast<size_t> (measure::pointAt (1000.0))] + match.offsetDb;
        CHECK (peak < previous);
        previous = peak;
    }

    MatchSettings fine;
    fine.smoothOctaves = smoothWidths.front();
    const auto match = solveMatch (mineSpectrum, referenceSpectrum, fine);
    CHECK (match.db[static_cast<size_t> (measure::pointAt (1000.0))] + match.offsetDb > 4.5f);
    CHECK_MSG (previous < 3.0f, "at one octave " << previous << " dB");
}

PROREF_TEST (curveAtFollowsThePointsAndHoldsBeyondThem)
{
    GridCurve curve {};

    for (int i = 0; i < gridPoints; ++i)
        curve[static_cast<size_t> (i)] = static_cast<float> (i) * 0.01f;

    CHECK_NEAR (curveAt (curve, 5.0), 0.0, 1.0e-6);
    CHECK_NEAR (curveAt (curve, 30000.0), curve.back(), 1.0e-6);
    CHECK_NEAR (curveAt (curve, gridFrequency (100)), 1.0, 1.0e-5);
    CHECK_NEAR (curveAt (curve, std::sqrt (gridFrequency (100) * gridFrequency (101))), 1.005, 1.0e-4);
}
