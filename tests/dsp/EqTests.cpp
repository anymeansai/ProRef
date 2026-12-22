// The EQ's FIR and the convolver that applies it: the FIR does what its curve says, the convolver
// is an exact convolution with no delay of its own in any block size, and one FIR fades into
// another without a step (docs/BUILD_PLAN.md, 5.1 and 5.3).

#include "Measure.h"
#include "TestFramework.h"

#include "dsp/Convolver.h"
#include "dsp/EqDesign.h"

#include <complex>
#include <cstring>
#include <numeric>

using namespace proref::dsp;

namespace
{
    /** A FIR like an EQ's: a spike with a decaying tail of noise each side. */
    std::vector<float> testTaps (int length, std::uint32_t seed)
    {
        const auto noise = signals::noise (length, seed, 1.0);
        std::vector<float> taps (static_cast<size_t> (length));
        const auto middle = length / 2 - 1;

        for (int i = 0; i < length; ++i)
            taps[static_cast<size_t> (i)] = static_cast<float> (0.02 * noise.left[static_cast<size_t> (i)] * std::exp (-std::abs (i - middle) / (length / 10.0)));

        taps[static_cast<size_t> (middle)] += 0.8f;
        taps[0] = 0.05f;                                    // something in the very first and last taps
        taps[static_cast<size_t> (length - 1)] = -0.04f;
        return taps;
    }

    /** The convolution worked out the slow way, in double precision. */
    std::vector<float> direct (const std::vector<float>& x, const std::vector<float>& taps)
    {
        std::vector<float> y (x.size());

        for (size_t n = 0; n < x.size(); ++n)
        {
            double sum = 0.0;
            const auto reach = std::min (n + 1, taps.size());

            for (size_t j = 0; j < reach; ++j)
                sum += static_cast<double> (taps[j]) * static_cast<double> (x[n - j]);

            y[n] = static_cast<float> (sum);
        }

        return y;
    }

    std::vector<float> delayed (const std::vector<float>& x, int delay)
    {
        std::vector<float> y (x.size(), 0.0f);

        for (size_t n = static_cast<size_t> (delay); n < x.size(); ++n)
            y[n] = x[n - static_cast<size_t> (delay)];

        return y;
    }

    struct Run
    {
        signals::Stereo wet, dry;
    };

    /** Runs a convolver over a signal in blocks of one size. `between` is called before each block
        with the number of samples done so far.
    */
    template <typename Between>
    Run run (Convolver& convolver, const signals::Stereo& input, int blockSize, Between&& between)
    {
        Run result;
        result.wet = input;
        result.dry = input;

        for (int start = 0; start < input.size(); start += blockSize)
        {
            between (start);
            const auto count = std::min (blockSize, input.size() - start);
            convolver.process (result.wet.left.data() + start, result.wet.right.data() + start,
                               result.dry.left.data() + start, result.dry.right.data() + start, count);
        }

        return result;
    }

    Run run (Convolver& convolver, const signals::Stereo& input, int blockSize)
    {
        return run (convolver, input, blockSize, [] (int) {});
    }

    double largestDifference (const std::vector<float>& a, const std::vector<float>& b, size_t from = 0, size_t to = ~size_t (0))
    {
        double largest = 0.0;

        for (size_t i = from; i < std::min (to, std::min (a.size(), b.size())); ++i)
            largest = std::max (largest, std::abs (static_cast<double> (a[i]) - static_cast<double> (b[i])));

        return largest;
    }

    /** What a FIR does to a sine of one frequency, in dB, by summing it up directly. */
    double responseDb (const std::vector<float>& taps, double rate, double frequency)
    {
        std::complex<double> sum = 0.0;

        for (size_t n = 0; n < taps.size(); ++n)
            sum += static_cast<double> (taps[n]) * std::polar (1.0, -2.0 * signals::pi * frequency * static_cast<double> (n) / rate);

        return 20.0 * std::log10 (std::abs (sum));
    }

    /** A curve like a real match: the known EQ's, on the grid. */
    GridCurve knownCurve (double rate, double scale = 1.0)
    {
        const measure::KnownEq eq (rate);
        GridCurve curve {};

        for (int i = 0; i < gridPoints; ++i)
            curve[static_cast<size_t> (i)] = static_cast<float> (scale * eq.gainDbAt (gridFrequency (i)));

        return curve;
    }
}

PROREF_TEST (convolverIsAnExactConvolutionInAnyBlockSize)
{
    const auto length = 8192;
    const auto taps = testTaps (length, 3);
    const auto input = signals::noise (20000, 5);
    const auto expectedLeft = direct (input.left, taps);
    const auto expectedRight = direct (input.right, taps);

    ConvolverKernel::Builder builder;
    const auto kernel = builder.build (taps.data(), length, length / 2 - 1);
    Run first;

    for (const auto block : { 512, 1, 32, 64, 511, 4096 })
    {
        Convolver convolver;
        convolver.prepare (length, length / 2 - 1);
        convolver.setKernel (kernel.get());
        const auto result = run (convolver, input, block);

        // No delay of its own: sample for sample the convolution, from the first sample on.
        CHECK_LESS (largestDifference (result.wet.left, expectedLeft), 2.0e-5);
        CHECK_LESS (largestDifference (result.wet.right, expectedRight), 2.0e-5);

        // Beside it, the input late by the kernel's latency, bit for bit.
        CHECK (result.dry.left == delayed (input.left, length / 2 - 1));
        CHECK (result.dry.right == delayed (input.right, length / 2 - 1));

        if (block == 512)
            first = result;
        else
            CHECK (result.wet.left == first.wet.left && result.wet.right == first.wet.right);     // identical in every block size
    }
}

PROREF_TEST (convolverWorksAtEveryKernelLength)
{
    for (const auto length : { 2048, 16384, 32768 })
    {
        const auto taps = testTaps (length, 9);
        const auto input = signals::noise (length + 5000, 2);
        ConvolverKernel::Builder builder;
        const auto kernel = builder.build (taps.data(), length, 0);

        Convolver convolver;
        convolver.prepare (length, 0);
        convolver.setKernel (kernel.get());
        const auto result = run (convolver, input, 480);
        CHECK_LESS (largestDifference (result.wet.left, direct (input.left, taps)), 5.0e-5);
        CHECK (result.dry.left == input.left);
    }
}

PROREF_TEST (convolverDelayKernelIsAnExactDelayedCopy)
{
    const auto input = signals::noise (12000, 8);
    const auto kernel = ConvolverKernel::delay (8192, 4095);

    Convolver convolver;
    convolver.prepare (8192, 4095);
    convolver.setKernel (kernel.get());
    const auto result = run (convolver, input, 333);

    CHECK (result.wet.left == delayed (input.left, 4095));
    CHECK (result.wet.right == delayed (input.right, 4095));
    CHECK (result.dry.left == result.wet.left);
    CHECK (convolver.getNewestLatency() == 4095);

    // Without any kernel the output is the input, and nothing is late.
    Convolver empty;
    empty.prepare (8192, 4095);
    const auto untouched = run (empty, input, 333);
    CHECK (untouched.wet.left == input.left && untouched.dry.right == input.right);
    CHECK (empty.getNewestLatency() == 0);
}

PROREF_TEST (convolverFadesFromOneKernelToAnother)
{
    // From a plain delay to a FIR, then to another FIR, each change in the middle of everything:
    // during the fade the output is exactly the two convolutions crossed over, and after it the
    // new one alone, as if it had been running all along.
    const auto length = 8192;
    const auto latency = length / 2 - 1;
    const auto tapsA = testTaps (length, 11);
    const auto tapsB = testTaps (length, 12);
    const auto input = signals::noise (30000, 6);

    ConvolverKernel::Builder builder;
    const auto plain = ConvolverKernel::delay (length, latency);
    const auto kernelA = builder.build (tapsA.data(), length, latency);
    const auto kernelB = builder.build (tapsB.data(), length, latency);

    const auto viaPlain = delayed (input.left, latency);
    const auto viaA = direct (input.left, tapsA);
    const auto viaB = direct (input.left, tapsB);

    const auto firstChange = 9000, secondChange = 19000, fade = 1440, block = 500;

    Convolver convolver;
    convolver.prepare (length, latency);
    convolver.setKernel (plain.get());
    std::vector<const ConvolverKernel*> takenBack;

    const auto result = run (convolver, input, block, [&] (int done)
    {
        if (done == firstChange)
            convolver.fadeTo (kernelA.get(), fade);

        if (done == secondChange)
            convolver.fadeTo (kernelB.get(), fade);

        while (const auto* old = convolver.takeRetired())
            takenBack.push_back (old);
    });

    std::vector<float> expected (input.left.size());

    for (size_t n = 0; n < expected.size(); ++n)
    {
        const auto i = static_cast<int> (n);
        const auto g1 = std::clamp ((i - firstChange + 1) / static_cast<float> (fade), 0.0f, 1.0f);
        const auto g2 = std::clamp ((i - secondChange + 1) / static_cast<float> (fade), 0.0f, 1.0f);
        const auto first = viaPlain[n] + g1 * (viaA[n] - viaPlain[n]);
        expected[n] = first + g2 * (viaB[n] - first);
    }

    CHECK_LESS (largestDifference (result.wet.left, expected), 3.0e-5);
    CHECK (! convolver.isFading());
    CHECK (convolver.getKernel() == kernelB.get());
    CHECK (takenBack.size() == 2 && takenBack[0] == plain.get() && takenBack[1] == kernelA.get());

    // The unprocessed signal beside it never changes: the latency is the same throughout.
    CHECK (result.dry.left == viaPlain);
}

PROREF_TEST (convolverFadesBetweenLatencies)
{
    // From a linear-phase kernel to a plain undelayed one: the unprocessed signal crosses over
    // between the two delays with the same fade.
    const auto length = 8192;
    const auto input = signals::noise (12000, 4);
    const auto late = ConvolverKernel::delay (length, 4095);
    const auto prompt = ConvolverKernel::delay (length, 0);

    Convolver convolver;
    convolver.prepare (length, 4095);
    convolver.setKernel (late.get());
    CHECK (convolver.getNewestLatency() == 4095);

    const auto result = run (convolver, input, 256, [&] (int done)
    {
        if (done == 6144)
        {
            convolver.fadeTo (prompt.get(), 1000);

            // What comes after the convolver is told where the latency is going at once, while
            // the kernel in use is still the late one.
            CHECK (convolver.isFading() && convolver.getKernel() == late.get());
            CHECK (convolver.getNewestLatency() == 0);
        }
    });

    CHECK (! convolver.isFading() && convolver.getNewestLatency() == 0);

    const auto viaLate = delayed (input.left, 4095);

    for (size_t n = 0; n < input.left.size(); ++n)
    {
        const auto g = std::clamp ((static_cast<int> (n) - 6144 + 1) / 1000.0f, 0.0f, 1.0f);
        CHECK_NEAR (result.dry.left[n], viaLate[n] + g * (input.left[n] - viaLate[n]), 1.0e-6);
    }

    CHECK (result.wet.left == result.dry.left);
}

PROREF_TEST (convolverStartsFromSilenceAfterOnlyDelaying)
{
    const auto length = 8192;
    const auto taps = testTaps (length, 21);
    const auto input = signals::noise (20000, 14);

    ConvolverKernel::Builder builder;
    const auto kernel = builder.build (taps.data(), length, length / 2 - 1);

    Convolver convolver;
    convolver.prepare (length, length / 2 - 1);
    convolver.setKernel (kernel.get());

    // The first 7000 samples: only delayed.
    auto left = input.left, right = input.right;
    convolver.processDelayOnly (left.data(), right.data(), 7000);
    const auto all = delayed (input.left, length / 2 - 1);
    CHECK (std::vector<float> (left.begin(), left.begin() + 7000) == std::vector<float> (all.begin(), all.begin() + 7000));

    // From there on, the convolution of what arrives from there on.
    std::vector<float> dryLeft (13000), dryRight (13000);
    convolver.process (left.data() + 7000, right.data() + 7000, dryLeft.data(), dryRight.data(), 13000);

    const std::vector<float> rest (input.left.begin() + 7000, input.left.end());
    const auto expected = direct (rest, taps);
    CHECK_LESS (largestDifference (std::vector<float> (left.begin() + 7000, left.end()), expected), 2.0e-5);

    // The delayed signal carries on unbroken across the change.
    CHECK (dryLeft == std::vector<float> (all.begin() + 7000, all.end()));
}

//==============================================================================
PROREF_TEST (eqFirHasTheLengthAndLatencyOfItsRate)
{
    struct Expected { double rate; int length; int latency; };

    for (const auto e : { Expected { 44100.0, 8192, 4095 }, Expected { 48000.0, 8192, 4095 }, Expected { 88200.0, 16384, 8191 },
                          Expected { 96000.0, 16384, 8191 }, Expected { 192000.0, 32768, 16383 } })
    {
        EqDesigner designer (e.rate);
        CHECK (designer.getLength() == e.length);
        CHECK (designer.getLatency (EqPhase::linear) == e.latency);
        CHECK (designer.getLatency (EqPhase::minimum) == 0);

        // A linear-phase FIR is the same read backwards about its middle tap, which is the
        // largest: an impulse comes out at the latency.
        std::vector<float> taps (static_cast<size_t> (e.length));
        GridCurve response {};
        designer.design (knownCurve (e.rate), EqPhase::linear, taps.data(), response);

        const auto peak = static_cast<int> (std::max_element (taps.begin(), taps.end()) - taps.begin());
        CHECK (peak == e.latency);

        for (int i = 1; i <= e.latency; i += 7)
            CHECK_NEAR (taps[static_cast<size_t> (e.latency - i)], taps[static_cast<size_t> (e.latency + i)], 1.0e-7);
    }
}

PROREF_TEST (eqFirDoesWhatItsCurveSays)
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
    {
        EqDesigner designer (rate);
        const auto curve = knownCurve (rate);
        std::vector<float> taps (static_cast<size_t> (designer.getLength()));
        GridCurve response {};

        for (const auto phase : { EqPhase::linear, EqPhase::minimum })
        {
            designer.design (curve, phase, taps.data(), response);

            // The response it reports is the response it has, measured the slow way.
            for (const auto frequency : { 25.0, 63.0, 120.0, 400.0, 1500.0, 5000.0, 7000.0, 12000.0, 0.9 * rate / 2.0 })
            {
                if (frequency > 20000.0)
                    continue;

                CHECK_NEAR (curveAt (response, frequency), responseDb (taps, rate, frequency), 0.02);
            }

            // And that is the curve asked for: within a tenth of a decibel from 60 Hz up, and
            // within half of one below, where 8191 taps are few.
            for (int i = 0; i < gridPoints; ++i)
                CHECK_NEAR (response[static_cast<size_t> (i)], curve[static_cast<size_t> (i)], gridFrequency (i) >= 60.0 ? 0.1 : 0.5);
        }
    }
}

PROREF_TEST (eqMinimumPhaseFirIsNotLate)
{
    EqDesigner designer (48000.0);
    std::vector<float> linear (static_cast<size_t> (designer.getLength())), minimum (linear.size());
    GridCurve linearResponse {}, minimumResponse {};
    designer.design (knownCurve (48000.0, 2.0), EqPhase::linear, linear.data(), linearResponse);
    designer.design (knownCurve (48000.0, 2.0), EqPhase::minimum, minimum.data(), minimumResponse);

    // The same tone.
    for (int i = 0; i < gridPoints; ++i)
        CHECK_NEAR (minimumResponse[static_cast<size_t> (i)], linearResponse[static_cast<size_t> (i)], 0.05);

    // All of it at the start: the largest tap is the first, and nine tenths of the energy is in
    // the first millisecond.
    const auto peak = static_cast<int> (std::max_element (minimum.begin(), minimum.end(), [] (float a, float b) { return std::abs (a) < std::abs (b); }) - minimum.begin());
    CHECK (peak == 0);

    const auto energy = [] (const std::vector<float>& taps, size_t count)
    {
        return std::inner_product (taps.begin(), taps.begin() + static_cast<std::ptrdiff_t> (count), taps.begin(), 0.0);
    };

    CHECK_GREATER (energy (minimum, 48) / energy (minimum, minimum.size()), 0.9);
}

PROREF_TEST (eqFlatCurveIsNothingAtAll)
{
    GridCurve flat {};
    CHECK (EqDesigner::isFlat (flat));

    auto nearly = flat;
    nearly[100] = 0.01f;
    CHECK (! EqDesigner::isFlat (nearly));

    // Even built as a FIR, a flat curve is a single tap.
    EqDesigner designer (48000.0);
    std::vector<float> taps (static_cast<size_t> (designer.getLength()));
    GridCurve response {};
    designer.design (flat, EqPhase::linear, taps.data(), response);

    for (int i = 0; i < designer.getLength(); ++i)
        CHECK_NEAR (taps[static_cast<size_t> (i)], i == 4095 ? 1.0 : 0.0, 2.0e-6);
}

PROREF_TEST (eqThroughTheConvolverMatchesItsResponse)
{
    // An impulse through the convolver gives the FIR back; sines come out at the gain the
    // response says.
    const auto rate = 48000.0;
    EqDesigner designer (rate);
    std::vector<float> taps (static_cast<size_t> (designer.getLength()));
    GridCurve response {};
    designer.design (knownCurve (rate), EqPhase::linear, taps.data(), response);

    ConvolverKernel::Builder builder;
    const auto kernel = builder.build (taps.data(), designer.getLength(), designer.getLatency (EqPhase::linear));

    Convolver convolver;
    convolver.prepare (designer.getLength(), designer.getLatency (EqPhase::linear));
    convolver.setKernel (kernel.get());

    for (const auto frequency : { 50.0, 120.0, 1000.0, 1500.0, 7000.0, 15000.0, 21600.0 })
    {
        convolver.reset();
        const auto tone = signals::sine (rate, frequency, -12.0, 1.0);
        const auto result = run (convolver, tone, 512);

        // The level over the second half, once the FIR is full.
        double in = 0.0, out = 0.0;

        for (size_t n = tone.left.size() / 2; n < tone.left.size(); ++n)
        {
            in += static_cast<double> (tone.left[n]) * tone.left[n];
            out += static_cast<double> (result.wet.left[n]) * result.wet.left[n];
        }

        const auto expected = frequency <= 20000.0 ? static_cast<double> (curveAt (response, frequency)) : responseDb (taps, rate, frequency);
        CHECK_NEAR (10.0 * std::log10 (out / in), expected, 0.1);
    }
}
