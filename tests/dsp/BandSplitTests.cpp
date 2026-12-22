// The band split that everything after the EQ shares: the linear-phase bands add up to the
// input exactly, cross where the plan says and are as late as they say; the tree's add up to an
// all-pass that is not late at all and comes to rest in a silence; and neither is thrown by block
// sizes or by samples that are not numbers (docs/BUILD_PLAN.md, 2.6, 5.1 and 5.5).

#include "Allocations.h"
#include "Measure.h"
#include "TestFramework.h"

#include "dsp/BandSplit.h"

#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <complex>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <vector>

using namespace proref::dsp;

namespace
{
    /** What a split gave for a whole signal. */
    struct Split
    {
        explicit Split (int size)
        {
            delayed.left.assign (static_cast<size_t> (size), 0.0f);
            delayed.right = delayed.left;

            for (auto& band : bands)
                band = delayed;
        }

        BandBlock blockAt (int start)
        {
            BandBlock block {};

            for (size_t b = 0; b < bands.size(); ++b)
                block[b] = { bands[b].left.data() + start, bands[b].right.data() + start };

            return block;
        }

        signals::Stereo delayed;
        std::array<signals::Stereo, BandLayout::numBands> bands;
    };

    /** Buffers for a split to write to that hold something else to begin with: whatever is
        silent in them afterwards was written, not left.
    */
    Split filledWith (int size, float value)
    {
        Split split (size);
        split.delayed.left.assign (static_cast<size_t> (size), value);
        split.delayed.right = split.delayed.left;

        for (auto& band : split.bands)
            band = split.delayed;

        return split;
    }

    /** Nothing at all, in both channels. */
    signals::Stereo silence (int size)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (size), 0.0f);
        s.right = s.left;
        return s;
    }

    /** Is every band, in both channels, nothing at all? (Zero and minus zero are both silence.) */
    bool allSilent (const Split& split)
    {
        for (const auto& band : split.bands)
            for (const auto* channel : { &band.left, &band.right })
                if (! std::all_of (channel->begin(), channel->end(), [] (float x) { return ! (x < 0.0f || x > 0.0f); }))
                    return false;

        return true;
    }

    /** Runs the linear-phase split over a signal in blocks of one size. */
    Split run (FirBandSplit& split, const signals::Stereo& input, int blockSize)
    {
        Split result (input.size());

        for (int start = 0; start < input.size(); start += blockSize)
            split.process (input.left.data() + start, input.right.data() + start, std::min (blockSize, input.size() - start),
                           result.delayed.left.data() + start, result.delayed.right.data() + start, result.blockAt (start));

        return result;
    }

    /** Runs the tree over a signal in blocks of one size. (It has no delayed signal to give.) */
    Split run (TreeBandSplit& split, const signals::Stereo& input, int blockSize)
    {
        Split result (input.size());

        for (int start = 0; start < input.size(); start += blockSize)
            split.process (input.left.data() + start, input.right.data() + start, std::min (blockSize, input.size() - start),
                           result.blockAt (start));

        return result;
    }

    /** The same to the last bit: unlike ==, this tells 0 from -0 and takes one NaN for another. */
    bool sameBits (const std::vector<float>& a, const std::vector<float>& b, size_t from = 0)
    {
        return a.size() == b.size() && from <= a.size()
                && std::memcmp (a.data() + from, b.data() + from, sizeof (float) * (a.size() - from)) == 0;
    }

    bool sameBits (float a, float b)
    {
        return std::memcmp (&a, &b, sizeof (float)) == 0;
    }

    bool sameBits (const Split& a, const Split& b, size_t from = 0)
    {
        auto same = sameBits (a.delayed.left, b.delayed.left, from) && sameBits (a.delayed.right, b.delayed.right, from);

        for (size_t band = 0; band < a.bands.size(); ++band)
            same = same && sameBits (a.bands[band].left, b.bands[band].left, from) && sameBits (a.bands[band].right, b.bands[band].right, from);

        return same;
    }

    std::vector<float> delayed (const std::vector<float>& x, int delay)
    {
        std::vector<float> y (x.size(), 0.0f);

        for (size_t n = static_cast<size_t> (delay); n < x.size(); ++n)
            y[n] = x[n - static_cast<size_t> (delay)];

        return y;
    }

    /** The first `count` bands of one channel added up, in double precision: all four are what
        the split says adds up to its input, and fewer are one of its low-passes.
    */
    std::vector<double> sumOfBands (const Split& split, bool right, int count = BandLayout::numBands)
    {
        std::vector<double> sum (split.delayed.left.size(), 0.0);

        for (int b = 0; b < count; ++b)
        {
            const auto& band = right ? split.bands[static_cast<size_t> (b)].right : split.bands[static_cast<size_t> (b)].left;

            for (size_t n = 0; n < sum.size(); ++n)
                sum[n] += static_cast<double> (band[n]);
        }

        return sum;
    }

    double largestDifference (const std::vector<double>& a, const std::vector<float>& b, size_t from = 0)
    {
        double largest = 0.0;

        for (size_t n = from; n < std::min (a.size(), b.size()); ++n)
            largest = std::max (largest, std::abs (a[n] - static_cast<double> (b[n])));

        return largest;
    }

    double largestDifference (const std::vector<float>& a, const std::vector<float>& b, size_t from = 0)
    {
        double largest = 0.0;

        for (size_t n = from; n < std::min (a.size(), b.size()); ++n)
            largest = std::max (largest, std::abs (static_cast<double> (a[n]) - static_cast<double> (b[n])));

        return largest;
    }

    bool allFinite (const Split& split)
    {
        for (const auto& band : split.bands)
            for (const auto* channel : { &band.left, &band.right })
                if (! std::all_of (channel->begin(), channel->end(), [] (float x) { return std::isfinite (x); }))
                    return false;

        return true;
    }

    /** The sine of one frequency in a stretch of a signal, as a complex amplitude: the cosine
        and sine that fit it best. Exact for a steady sine, whole cycles or not, and blind to
        everything else in the signal to the extent that the stretch is long.
    */
    template <typename Value>
    std::complex<double> sineIn (const std::vector<Value>& x, double rate, double frequency, size_t from, size_t to)
    {
        double cc = 0.0, ss = 0.0, cs = 0.0, xc = 0.0, xs = 0.0;

        for (size_t n = from; n < to; ++n)
        {
            const auto angle = 2.0 * signals::pi * frequency * static_cast<double> (n) / rate;
            const auto c = std::cos (angle), s = std::sin (angle), value = static_cast<double> (x[n]);
            cc += c * c;
            ss += s * s;
            cs += c * s;
            xc += value * c;
            xs += value * s;
        }

        const auto determinant = cc * ss - cs * cs;
        return { (xc * ss - xs * cs) / determinant, -(xs * cc - xc * cs) / determinant };
    }

    double decibels (double gain)
    {
        return 20.0 * std::log10 (std::max (std::abs (gain), 1.0e-15));
    }

    double degrees (std::complex<double> ratio)
    {
        return std::arg (ratio) * 180.0 / signals::pi;
    }

    /** What a signal that starts at sample 0 does to a sine of one frequency, summed up directly. */
    template <typename Value>
    std::complex<double> responseOf (const std::vector<Value>& x, double rate, double frequency)
    {
        std::complex<double> sum = 0.0;

        for (size_t n = 0; n < x.size(); ++n)
            sum += static_cast<double> (x[n]) * std::polar (1.0, -2.0 * signals::pi * frequency * static_cast<double> (n) / rate);

        return sum;
    }

    /** What one of the split's low-passes lets through at a frequency, summed up directly from
        its taps about the middle one: positive or negative, never turned.
    */
    double lowPassAt (const std::vector<float>& kernel, double rate, double frequency)
    {
        const auto middle = BandLayout::latency (rate) - BandLayout::block;
        double sum = 0.0;

        for (int n = 0; n < static_cast<int> (kernel.size()); ++n)
            sum += static_cast<double> (kernel[static_cast<size_t> (n)]) * std::cos (2.0 * signals::pi * frequency * (n - middle) / rate);

        return sum;
    }

    /** One of the split's low-passes worked out the slow way, in double precision: the input
        against the low-pass's taps, and the block the split works in.
    */
    std::vector<double> direct (const std::vector<float>& x, const std::vector<float>& kernel)
    {
        std::vector<double> y (x.size(), 0.0);

        for (size_t n = static_cast<size_t> (BandLayout::block); n < x.size(); ++n)
        {
            const auto newest = n - static_cast<size_t> (BandLayout::block);
            const auto reach = std::min (newest + 1, kernel.size());
            double sum = 0.0;

            for (size_t j = 0; j < reach; ++j)
                sum += static_cast<double> (kernel[j]) * static_cast<double> (x[newest - j]);

            y[n] = sum;
        }

        return y;
    }

    /** The plan's figures for a crossover, in dB: the band below and the band above at the
        crossover itself, then the low-pass an octave above it and at two and a half times it.
    */
    struct Crossing
    {
        double below, above, octaveUp, furtherUp;
    };

    /** Is this rate one of 48, 96 and 192 kHz, and not of 44.1 and 88.2 kHz? */
    bool isOfThe48Family (double rate)
    {
        return std::fmod (rate, 48000.0) < 1.0;
    }

    std::array<Crossing, 3> plannedCrossings (double rate)
    {
        // The window is short for the 120 Hz edge, and a little shorter in time at 44.1 and
        // 88.2 kHz than at 48, 96 and 192 kHz: the lowest crossover differs between the two.
        // (The plan gives no stop band figures for the two higher crossovers at 44.1 kHz, and
        // two and a half times those crossovers lies under what single precision can show:
        // minus infinity here means only the limit is checked.)
        const auto none = -std::numeric_limits<double>::infinity();

        if (isOfThe48Family (rate))
            return { Crossing { -5.79, -6.26, -45.5, -117.1 }, Crossing { -6.01, -6.03, -79.4, none }, Crossing { -6.02, -6.02, -111.5, none } };

        return { Crossing { -5.82, -6.23, -47.1, -122.0 }, Crossing { -6.01, -6.03, none, none }, Crossing { -6.02, -6.02, none, none } };
    }

    constexpr std::array<double, 5> everyRate { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
}

PROREF_TEST (bandsAddUpToTheDelayedInputExactly)
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        const auto latency = 2048 * rateScale (rate) - 1;
        const auto input = measure::programNoise (static_cast<int> (4.0 * rate), 7);

        FirBandSplit split;
        split.prepare (rate);
        const auto result = run (split, input, 512);

        // Beside the bands, the input itself, late by the latency: bit for bit.
        const auto lateLeft = delayed (input.left, latency);
        const auto lateRight = delayed (input.right, latency);
        CHECK (sameBits (result.delayed.left, lateLeft));
        CHECK (sameBits (result.delayed.right, lateRight));

        // And the four bands add up to it. The plan's limit is -120 dBFS; what is left is three
        // roundings to single precision, far under that.
        const auto left = largestDifference (sumOfBands (result, false), lateLeft);
        const auto right = largestDifference (sumOfBands (result, true), lateRight);
        CHECK_MSG (left <= 1.0e-6 && right <= 1.0e-6, "the bands miss the delayed input by " << std::max (left, right) << " at " << rate << " Hz (limit 1e-6)");

        // Every band has its share: none of this is true of four silences.
        for (const auto& band : result.bands)
            CHECK_GREATER (*std::max_element (band.left.begin(), band.left.end()), 1.0e-3);
    }
}

PROREF_TEST (bandsCrossWhereThePlanSays)
{
    for (const auto rate : everyRate)
    {
        const auto planned = plannedCrossings (rate);
        std::array<std::vector<float>, 3> kernels;
        designBandKernels (rate, kernels);

        FirBandSplit split;
        split.prepare (rate);

        for (size_t k = 0; k < 3; ++k)
        {
            const auto crossover = BandLayout::crossovers[k];

            // The low-passes as designed, summed up from their taps.
            const auto lowPass = [&] (size_t index, double frequency)
            {
                return index == 0 ? 0.0 : (index == 4 ? 1.0 : lowPassAt (kernels[index - 1], rate, frequency));
            };

            const auto below = decibels (lowPass (k + 1, crossover) - lowPass (k, crossover));
            const auto above = decibels (lowPass (k + 2, crossover) - lowPass (k + 1, crossover));
            CHECK_MSG (std::abs (below - planned[k].below) <= 0.02 && std::abs (above - planned[k].above) <= 0.02,
                       "as designed, the bands cross at " << crossover << " Hz at " << below << " and " << above << " dB at " << rate
                           << " Hz (plan: " << planned[k].below << " and " << planned[k].above << ")");

            const auto designedAt2 = decibels (lowPassAt (kernels[k], rate, 2.0 * crossover));
            const auto designedAt2_5 = decibels (lowPassAt (kernels[k], rate, 2.5 * crossover));
            CHECK_MSG (designedAt2 <= -40.0 && designedAt2_5 <= -100.0,
                       "as designed, the " << crossover << " Hz low-pass is at " << designedAt2 << " dB an octave up and " << designedAt2_5
                           << " dB at 2.5 times, at " << rate << " Hz (limits -40 and -100)");

            // Where the plan worked the stop band out, it is the plan's to a fifth of a decibel:
            // these are the low-passes of the plan's recipe and no others.
            if (std::isfinite (planned[k].octaveUp))
                CHECK_NEAR (designedAt2, planned[k].octaveUp, 0.2);

            if (std::isfinite (planned[k].furtherUp))
                CHECK_NEAR (designedAt2_5, planned[k].furtherUp, 0.2);

            // The same from the running split, with sines: what comes out is what was designed.
            const auto measured = [&] (double frequency, int firstBand, int numBands)
            {
                split.reset();
                const auto tone = signals::sine (rate, frequency, -6.0, 1.0);
                const auto result = run (split, tone, 512);
                CHECK (sameBits (result.bands[0].left, result.bands[0].right));

                auto wanted = sumOfBands (result, false, firstBand + numBands);
                const auto lower = sumOfBands (result, false, firstBand);

                for (size_t n = 0; n < wanted.size(); ++n)
                    wanted[n] -= lower[n];

                // Over the second half, once the low-passes are full.
                const auto from = tone.left.size() / 2, to = tone.left.size();
                return sineIn (wanted, rate, frequency, from, to) / sineIn (result.delayed.left, rate, frequency, from, to);
            };

            const auto bandBelow = measured (crossover, static_cast<int> (k), 1);
            const auto bandAbove = measured (crossover, static_cast<int> (k) + 1, 1);
            CHECK_MSG (std::abs (decibels (std::abs (bandBelow)) - planned[k].below) <= 0.1 && std::abs (decibels (std::abs (bandAbove)) - planned[k].above) <= 0.1,
                       "a " << crossover << " Hz sine comes out of the two bands at " << decibels (std::abs (bandBelow)) << " and " << decibels (std::abs (bandAbove))
                           << " dB at " << rate << " Hz (plan: " << planned[k].below << " and " << planned[k].above << ", +/- 0.1)");

            // Both in step with the delayed input: a note on a crossover is shared, never cancelled.
            CHECK_MSG (std::abs (degrees (bandBelow)) <= 0.01 && std::abs (degrees (bandAbove)) <= 0.01,
                       "the bands at " << crossover << " Hz are turned by " << degrees (bandBelow) << " and " << degrees (bandAbove) << " degrees at " << rate << " Hz");

            const auto at2 = decibels (std::abs (measured (2.0 * crossover, 0, static_cast<int> (k) + 1)));
            const auto at2_5 = decibels (std::abs (measured (2.5 * crossover, 0, static_cast<int> (k) + 1)));
            CHECK_MSG (at2 <= -40.0 && at2_5 <= -100.0,
                       "the " << crossover << " Hz low-pass lets a sine through at " << at2 << " dB an octave up and " << at2_5
                           << " dB at 2.5 times, at " << rate << " Hz (limits -40 and -100)");
        }
    }
}

PROREF_TEST (bandSplitIsExactlyAsLateAsItSays)
{
    struct Expected { double rate; int latency; int kernelLength; };

    for (const auto e : { Expected { 44100.0, 2047, 2048 }, Expected { 48000.0, 2047, 2048 }, Expected { 88200.0, 4095, 5120 },
                          Expected { 96000.0, 4095, 5120 }, Expected { 192000.0, 8191, 11264 } })
    {
        CHECK (BandLayout::latency (e.rate) == e.latency);
        CHECK (BandLayout::taps (e.rate) == e.latency);
        CHECK (BandLayout::kernelLength (e.rate) == e.kernelLength);
        CHECK (BandLayout::warmSamples (e.rate) == e.kernelLength + BandLayout::block);

        // Each low-pass is the same read backwards about its middle tap, which is the largest:
        // it turns no phase, and is late by where that tap sits and nothing else.
        std::array<std::vector<float>, 3> kernels;
        designBandKernels (e.rate, kernels);
        const auto middle = e.latency - BandLayout::block;
        const auto reach = (e.latency - 1) / 2;

        for (const auto& kernel : kernels)
        {
            CHECK (static_cast<int> (kernel.size()) == e.kernelLength);
            CHECK (static_cast<int> (std::max_element (kernel.begin(), kernel.end()) - kernel.begin()) == middle);

            auto symmetrical = true;
            double sum = 0.0;

            for (int n = 0; n < e.kernelLength; ++n)
            {
                const auto tap = kernel[static_cast<size_t> (n)];
                const auto mirror = 2 * middle - n;
                sum += static_cast<double> (tap);

                // Outside the taps there are only the zeros that make up the latency and the length.
                if (std::abs (n - middle) > reach)
                    symmetrical = symmetrical && ! (tap < 0.0f || tap > 0.0f);
                else
                    symmetrical = symmetrical && sameBits (tap, kernel[static_cast<size_t> (mirror)]);
            }

            CHECK (symmetrical);
            CHECK_NEAR (sum, 1.0, 1.0e-7);      // 0 Hz goes through as it is
        }

        // An impulse, somewhere that is not the start of a block, in blocks that are not the split's.
        const auto at = 700;
        signals::Stereo impulse;
        impulse.left.assign (static_cast<size_t> (at + e.kernelLength + 3 * BandLayout::block), 0.0f);
        impulse.right = impulse.left;
        impulse.left[static_cast<size_t> (at)] = 1.0f;
        impulse.right[static_cast<size_t> (at)] = -0.5f;

        FirBandSplit split;
        split.prepare (e.rate);
        const auto result = run (split, impulse, 480);

        // The bands add up to the impulse, at the latency and nowhere else.
        const auto sum = sumOfBands (result, false);
        const auto sumRight = sumOfBands (result, true);

        for (size_t n = 0; n < sum.size(); ++n)
        {
            const auto expected = static_cast<int> (n) == at + e.latency ? 1.0 : 0.0;
            CHECK_NEAR (sum[n], expected, 1.0e-6);
            CHECK_NEAR (sumRight[n], -0.5 * expected, 1.0e-6);
        }

        // And each low-pass comes out as its own taps, a block later: the running split is the
        // convolution it says it is, so its middle tap is at the latency too.
        for (int k = 0; k < 3; ++k)
        {
            const auto lowPass = sumOfBands (result, false, k + 1);
            const auto lowPassRight = sumOfBands (result, true, k + 1);
            const auto& kernel = kernels[static_cast<size_t> (k)];
            double largest = 0.0;

            for (int n = 0; n < static_cast<int> (lowPass.size()); ++n)
            {
                const auto tap = n - at - BandLayout::block;
                const auto expected = tap >= 0 && tap < e.kernelLength ? static_cast<double> (kernel[static_cast<size_t> (tap)]) : 0.0;
                largest = std::max (largest, std::abs (lowPass[static_cast<size_t> (n)] - expected));
                largest = std::max (largest, std::abs (lowPassRight[static_cast<size_t> (n)] + 0.5 * expected));
            }

            CHECK_MSG (largest <= 1.0e-6, "low-pass " << k + 1 << " misses its taps by " << largest << " at " << e.rate << " Hz");
            CHECK_NEAR (lowPass[static_cast<size_t> (at + e.latency)], kernel[static_cast<size_t> (middle)], 1.0e-6);
        }
    }

    // The same with noise, where every sample of every block counts: each low-pass is the input
    // against its taps, worked out here the slow way. (At 96 kHz the taps do not start at the
    // start of the kernel.)
    for (const auto rate : { 48000.0, 96000.0 })
    {
        std::array<std::vector<float>, 3> kernels;
        designBandKernels (rate, kernels);
        const auto input = signals::noise (BandLayout::kernelLength (rate) + 5000, 17);

        FirBandSplit split;
        split.prepare (rate);
        const auto result = run (split, input, 333);

        for (int k = 0; k < 3; ++k)
        {
            const auto expected = direct (input.left, kernels[static_cast<size_t> (k)]);
            const auto lowPass = sumOfBands (result, false, k + 1);
            double largest = 0.0;

            for (size_t n = 0; n < expected.size(); ++n)
                largest = std::max (largest, std::abs (lowPass[n] - expected[n]));

            CHECK_MSG (largest <= 1.0e-6, "low-pass " << k + 1 << " is " << largest << " from the convolution it should be, at " << rate << " Hz");
        }
    }

    // A split that was never prepared is not late at all, and harmless: the input straight
    // through, the bands silent. The buffers it is given are full of something else, so the
    // silence in them is silence the split wrote: an engine adds up whatever its bands hold.
    const auto input = signals::noise (1000, 3);
    FirBandSplit unprepared;
    auto nothing = filledWith (1000, 1.0f);
    CHECK (! allSilent (nothing));
    unprepared.process (input.left.data(), input.right.data(), 1000, nothing.delayed.left.data(), nothing.delayed.right.data(), nothing.blockAt (0));
    CHECK (sameBits (nothing.delayed.left, input.left) && sameBits (nothing.delayed.right, input.right));
    CHECK (allSilent (nothing));
    unprepared.processDelayOnly (input.right.data(), input.left.data(), 1000, nothing.delayed.left.data(), nothing.delayed.right.data());
    CHECK (sameBits (nothing.delayed.left, input.right) && sameBits (nothing.delayed.right, input.left));

    TreeBandSplit unpreparedTree;
    auto silent = filledWith (1000, 1.0f);
    unpreparedTree.process (input.left.data(), input.right.data(), 1000, silent.blockAt (0));
    CHECK (allSilent (silent));
    CHECK (unpreparedTree.isAtRest());
}

PROREF_TEST (bandSplitSoundsTheSameInAnyBlockSize)
{
    const auto input = measure::programNoise (30000, 21);
    FirBandSplit fir;
    TreeBandSplit tree;

    // At 96 kHz as well: there the low-passes begin with a block of zeros that is passed over.
    for (const auto rate : { 48000.0, 96000.0 })
    {
        fir.prepare (rate);
        tree.prepare (rate);
        const auto firFirst = run (fir, input, 512);
        const auto treeFirst = run (tree, input, 512);

        for (const auto block : { 1, 32, 64, 511, 4096 })
        {
            // Started afresh either way: by a reset, or by being prepared again.
            if (block == 64)
            {
                fir.prepare (rate);
                tree.prepare (rate);
            }
            else
            {
                fir.reset();
                tree.reset();
            }

            CHECK_MSG (sameBits (run (fir, input, block), firFirst), "the linear-phase bands differ in blocks of " << block << " at " << rate << " Hz");
            CHECK_MSG (sameBits (run (tree, input, block), treeFirst), "the tree's bands differ in blocks of " << block << " at " << rate << " Hz");
        }

        // A split that has been at another rate before is the same as one that has not.
        FirBandSplit freshFir;
        freshFir.prepare (rate);
        TreeBandSplit freshTree;
        freshTree.prepare (rate);
        CHECK (sameBits (run (freshFir, input, 512), firFirst));
        CHECK (sameBits (run (freshTree, input, 512), treeFirst));

        // And the bands do not depend on whether the delayed input was asked for.
        Split bandsOnly (input.size());
        fir.reset();
        fir.process (input.left.data(), input.right.data(), input.size(), nullptr, nullptr, bandsOnly.blockAt (0));

        for (size_t band = 0; band < firFirst.bands.size(); ++band)
            CHECK (sameBits (bandsOnly.bands[band].left, firFirst.bands[band].left) && sameBits (bandsOnly.bands[band].right, firFirst.bands[band].right));

        // Nor does a silence make the blocks matter: the tree comes to rest in one, and when it
        // does is counted in samples, not in calls. (The last "block" is the whole signal.)
        auto broken = measure::programNoise (static_cast<int> (0.2 * rate), 22);
        broken.append (silence (static_cast<int> (0.3 * rate)));

        tree.reset();
        run (tree, broken, 512);
        CHECK (tree.isAtRest());            // the silence is long enough to show it

        broken.append (measure::programNoise (static_cast<int> (0.1 * rate), 23));

        fir.reset();
        tree.reset();
        const auto firBroken = run (fir, broken, 512);
        const auto treeBroken = run (tree, broken, 512);

        for (const auto block : { 1, 32, 64, 511, 4096, broken.size() })
        {
            fir.reset();
            tree.reset();
            CHECK_MSG (sameBits (run (fir, broken, block), firBroken), "through a silence, the linear-phase bands differ in blocks of " << block << " at " << rate << " Hz");
            CHECK_MSG (sameBits (run (tree, broken, block), treeBroken), "through a silence, the tree's bands differ in blocks of " << block << " at " << rate << " Hz");
        }
    }
}

PROREF_TEST (bandSplitDesignsAgainForEveryRate)
{
    // 44.1 and 48 kHz have low-passes of one length and not of one shape, and so have 88.2 and
    // 96 kHz, and 176.4 and 192 kHz. A split that is prepared again at the rate it has designs
    // nothing; one that is moved to the other rate of its length must, and is then the same as
    // a split that was never anywhere else.
    const auto input = measure::programNoise (20000, 9);

    struct Move { double from, to; };

    for (const auto move : { Move { 48000.0, 44100.0 }, Move { 44100.0, 48000.0 }, Move { 96000.0, 88200.0 }, Move { 192000.0, 176400.0 } })
    {
        CHECK (BandLayout::kernelLength (move.from) == BandLayout::kernelLength (move.to));

        FirBandSplit moved;
        moved.prepare (move.from);
        const auto before = run (moved, input, 512);
        moved.prepare (move.to);
        const auto after = run (moved, input, 512);

        FirBandSplit fresh;
        fresh.prepare (move.to);
        CHECK_MSG (sameBits (after, run (fresh, input, 512)), "a split moved from " << move.from << " to " << move.to << " Hz is not that of " << move.to << " Hz");
        CHECK_MSG (! sameBits (after, before), "the bands of " << move.from << " and " << move.to << " Hz are the same: this test shows nothing");

        TreeBandSplit movedTree;
        movedTree.prepare (move.from);
        const auto treeBefore = run (movedTree, input, 512);
        movedTree.prepare (move.to);
        const auto treeAfter = run (movedTree, input, 512);

        TreeBandSplit freshTree;
        freshTree.prepare (move.to);
        CHECK_MSG (sameBits (treeAfter, run (freshTree, input, 512)), "a tree moved from " << move.from << " to " << move.to << " Hz is not that of " << move.to << " Hz");
        CHECK (! sameBits (treeAfter, treeBefore));
    }
}

PROREF_TEST (bandSplitStartsFromSilenceAfterOnlyDelaying)
{
    const auto rate = 48000.0;
    const auto latency = BandLayout::latency (rate);
    const auto input = measure::programNoise (24000, 33);
    const auto stop = 3000, change = 7000;                      // neither a whole number of the split's blocks

    FirBandSplit running;
    running.prepare (rate);
    const auto allAlong = run (running, input, 512);

    // What a split gives that is handed only the audio from the change on.
    signals::Stereo rest;
    rest.left.assign (input.left.begin() + change, input.left.end());
    rest.right.assign (input.right.begin() + change, input.right.end());
    FirBandSplit fresh;
    fresh.prepare (rate);
    const auto fromSilence = run (fresh, rest, 512);

    Split first (0);

    for (const auto block : { 512, 1, 333, 4096 })
    {
        // The bands for the first 3000 samples, then only the delay up to sample 7000, then the
        // bands again; the delayed input written, every time, into the buffers the input came in.
        FirBandSplit split;
        split.prepare (rate);
        Split result (input.size());
        result.delayed = input;

        const auto stretch = [&] (int from, int to, bool bands)
        {
            for (int start = from; start < to; start += block)
            {
                auto* left = result.delayed.left.data() + start;
                auto* right = result.delayed.right.data() + start;
                const auto count = std::min (block, to - start);

                if (bands)
                    split.process (left, right, count, left, right, result.blockAt (start));
                else
                    split.processDelayOnly (left, right, count, left, right);
            }
        };

        stretch (0, stop, true);
        stretch (stop, change, false);
        stretch (change, input.size(), true);

        // The delayed input carries on unbroken across both changes, bit for bit.
        CHECK (sameBits (result.delayed.left, delayed (input.left, latency)));
        CHECK (sameBits (result.delayed.right, delayed (input.right, latency)));

        // Up to the first change the bands are those of a split that never stopped.
        for (size_t band = 0; band < result.bands.size(); ++band)
            CHECK (std::memcmp (result.bands[band].left.data(), allAlong.bands[band].left.data(), sizeof (float) * static_cast<size_t> (stop)) == 0);

        // The low-passes start from silence at the second: the three bands they make are those
        // of a split that never saw the audio before it, to the last bit.
        for (size_t band = 0; band < 3; ++band)
        {
            const std::vector<float> after (result.bands[band].left.begin() + change, result.bands[band].left.end());
            CHECK_MSG (sameBits (after, fromSilence.bands[band].left), "band " << band + 1 << " did not start from silence, in blocks of " << block);
        }

        // The bands add up to the delayed input all the same: the top band has what the others lack.
        CHECK_LESS (largestDifference (sumOfBands (result, false), result.delayed.left, static_cast<size_t> (change)), 1.0e-6);
        CHECK_LESS (largestDifference (sumOfBands (result, true), result.delayed.right, static_cast<size_t> (change)), 1.0e-6);

        // And once the low-passes are full again, every band is that of a split that has been
        // running all along (up to rounding: its blocks begin elsewhere).
        const auto whole = static_cast<size_t> (change + BandLayout::warmSamples (rate));

        for (size_t band = 0; band < result.bands.size(); ++band)
        {
            const auto difference = largestDifference (result.bands[band].left, allAlong.bands[band].left, whole);
            CHECK_MSG (difference <= 1.0e-6, "band " << band + 1 << " is " << difference << " from a split that never stopped, in blocks of " << block);
        }

        if (block == 512)
            first = result;
        else
            CHECK_MSG (sameBits (result, first), "the bands differ in blocks of " << block);
    }
}

PROREF_TEST (treeBandsAddUpToAnAllPass)
{
    for (const auto rate : { 44100.0, 96000.0 })
    {
        TreeBandSplit split;
        split.prepare (rate);

        // An impulse, and long enough for everything it starts to die away (the slowest part
        // is 120 Hz, which is gone in under a tenth of a second).
        signals::Stereo impulse;
        impulse.left.assign (static_cast<size_t> (0.25 * rate), 0.0f);
        impulse.left[0] = 1.0f;
        impulse.right = impulse.left;
        const auto result = run (split, impulse, 512);
        const auto sum = sumOfBands (result, false);
        CHECK (sameBits (result.bands[2].left, result.bands[2].right));

        // Not late at all: the first sample out is the first sample in, through three all-passes
        // (worked out here from the crossovers, as the cookbook gives an all-pass's first tap).
        auto firstTap = 1.0;

        for (const auto crossover : BandLayout::crossovers)
        {
            const auto alpha = std::sin (2.0 * signals::pi * crossover / rate) / std::sqrt (2.0);
            firstTap *= (1.0 - alpha) / (1.0 + alpha);
        }

        CHECK_GREATER (firstTap, 0.25);
        CHECK_NEAR (sum[0], firstTap, 1.0e-6);

        // The bands add up to the input with nothing changed but its phase.
        double lowest = 0.0, highest = 0.0;

        for (int i = 0; i <= 120; ++i)
        {
            const auto level = decibels (std::abs (responseOf (sum, rate, 20.0 * std::pow (1000.0, i / 120.0))));
            lowest = std::min (lowest, level);
            highest = std::max (highest, level);
        }

        CHECK_MSG (lowest >= -0.01 && highest <= 0.01, "the tree's bands add up to " << lowest << " .. " << highest << " dB between 20 Hz and 20 kHz at " << rate << " Hz");

        // Each crossover is 6 dB down in both its bands, and the two are in step there.
        for (size_t k = 0; k < 3; ++k)
        {
            const auto crossover = BandLayout::crossovers[k];
            const auto below = responseOf (result.bands[k].left, rate, crossover);
            const auto above = responseOf (result.bands[k + 1].left, rate, crossover);
            CHECK_NEAR (decibels (std::abs (below)), -6.02, 0.05);
            CHECK_NEAR (decibels (std::abs (above)), -6.02, 0.05);
            CHECK_MSG (std::abs (degrees (below / above)) <= 0.01, "the tree's bands are " << degrees (below / above) << " degrees apart at " << crossover << " Hz");
        }
    }

    // At a rate too low for the top crossover (no host should ask, but one might) the crossover
    // is brought under half the rate and the bands still add up to an all-pass.
    TreeBandSplit split;
    split.prepare (8000.0);
    signals::Stereo impulse;
    impulse.left.assign (4000, 0.0f);
    impulse.left[0] = 1.0f;
    impulse.right = impulse.left;
    const auto sum = sumOfBands (run (split, impulse, 512), false);

    for (const auto frequency : { 20.0, 120.0, 800.0, 2000.0, 3600.0, 3900.0 })
        CHECK_NEAR (decibels (std::abs (responseOf (sum, 8000.0, frequency))), 0.0, 0.01);
}

PROREF_TEST (bandSplitsComeToRestInASilence)
{
    // What the tree remembers of a sound dies away for ever, and a processor that has not been
    // told otherwise (only the audio thread's has) is over a hundred times slower with numbers
    // that small. The tree makes them nothing itself, so a silence costs no more than sound on any
    // thread: the solver's, which splits a capture with pauses in it, and this one.
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        const auto sound = measure::programNoise (static_cast<int> (0.5 * rate), 61);
        const auto gap = silence (static_cast<int> (0.25 * rate));

        TreeBandSplit split;
        split.prepare (rate);
        CHECK (split.isAtRest());

        const auto first = run (split, sound, 512);
        CHECK (! split.isAtRest());

        // A quarter of a second after the sound stops (the 120 Hz sections, the slowest, take
        // about a seventh) nothing is left in the tree at all.
        const auto dyingAway = run (split, gap, 512);
        CHECK_MSG (split.isAtRest(), "the tree is not at rest a quarter of a second into a silence at " << rate << " Hz");
        CHECK (! allSilent (dyingAway));

        // From here on a silence is worked out with zeros and nothing else: the bands are
        // silent, and no sum came out too small to be a normal number, which is what the
        // processor is slow with (and what it reports here, where a clock would prove nothing).
        std::feclearexcept (FE_ALL_EXCEPT);
        auto still = filledWith (gap.size(), 1.0f);
        split.process (gap.left.data(), gap.right.data(), gap.size(), still.blockAt (0));
        CHECK_MSG (std::fetestexcept (FE_UNDERFLOW) == 0, "the tree still works with numbers too small to be normal, long into a silence at " << rate << " Hz");
        CHECK (allSilent (still));
        CHECK (split.isAtRest());

        // A tree at rest is a tree that was reset: the same sound again gives the same bands, to
        // the last bit.
        const auto again = run (split, sound, 512);
        CHECK (! split.isAtRest());
        CHECK_MSG (sameBits (again, first), "after a silence the tree's bands are not those of a tree that was reset, at " << rate << " Hz");

        split.reset();
        CHECK (split.isAtRest());
    }

    // The linear-phase split has nothing that dies away: a low-pass forgets all it was given
    // within its own length. Once the last sound has left the blocks it works in, its bands are
    // silence and it too works with zeros alone.
    for (const auto rate : { 44100.0, 96000.0 })
    {
        const auto sound = measure::programNoise (static_cast<int> (0.25 * rate), 62);
        const auto gap = silence (BandLayout::kernelLength (rate) + 2 * BandLayout::block);

        FirBandSplit split;
        split.prepare (rate);
        run (split, sound, 512);
        CHECK (! allSilent (run (split, gap, 512)));

        std::feclearexcept (FE_ALL_EXCEPT);
        auto still = filledWith (gap.size(), 1.0f);
        split.process (gap.left.data(), gap.right.data(), gap.size(), still.delayed.left.data(), still.delayed.right.data(), still.blockAt (0));
        CHECK_MSG (std::fetestexcept (FE_UNDERFLOW) == 0, "the linear-phase split works with numbers too small to be normal in a silence at " << rate << " Hz");
        CHECK_MSG (allSilent (still), "the linear-phase bands are not silent a low-pass and two blocks into a silence at " << rate << " Hz");
    }

    // What is made nothing is six hundred decibels down, far under anything that could matter:
    // an impulse three hundred and sixty decibels down (the quietest thing here by a long way)
    // is split as exactly as one at full scale, the whole of its dying away included.
    for (const auto rate : { 48000.0, 192000.0 })
    {
        const auto quiet = 1.0e-18f;
        auto impulse = silence (static_cast<int> (0.25 * rate));
        impulse.left[0] = 1.0f;
        impulse.right[0] = -1.0f;
        auto quietImpulse = impulse;
        signals::scale (quietImpulse, static_cast<double> (quiet));

        TreeBandSplit split;
        split.prepare (rate);
        const auto loud = run (split, impulse, 512);
        CHECK (split.isAtRest());
        const auto soft = run (split, quietImpulse, 512);
        CHECK (split.isAtRest());

        for (size_t band = 0; band < loud.bands.size(); ++band)
        {
            double largest = 0.0;

            for (size_t n = 0; n < loud.bands[band].left.size(); ++n)
            {
                largest = std::max (largest, std::abs (static_cast<double> (soft.bands[band].left[n]) - static_cast<double> (quiet) * static_cast<double> (loud.bands[band].left[n])));
                largest = std::max (largest, std::abs (static_cast<double> (soft.bands[band].right[n]) - static_cast<double> (quiet) * static_cast<double> (loud.bands[band].right[n])));
            }

            CHECK_MSG (largest <= 1.0e-6 * static_cast<double> (quiet), "band " << band + 1 << " of a very quiet impulse is " << largest / static_cast<double> (quiet)
                                                                              << " of its size from that of a loud one, at " << rate << " Hz (limit 1e-6)");
        }
    }
}

PROREF_TEST (treeBandsAreCloseToTheFirBands)
{
    // The wanted gains of the two splits, as they are used to weight spectra: the same bands,
    // with edges of different shapes.
    double largest = 0.0, largestAt = 0.0;

    for (int i = 0; i <= 3000; ++i)
    {
        const auto frequency = 20.0 * std::pow (1000.0, i / 3000.0);
        const auto fir = BandLayout::firBands (frequency);
        const auto tree = BandLayout::treeBands (frequency);
        double firSum = 0.0, treeSum = 0.0;

        for (size_t band = 0; band < fir.size(); ++band)
        {
            CHECK (fir[band] >= 0.0 && fir[band] <= 1.0 && tree[band] >= 0.0 && tree[band] <= 1.0);
            firSum += fir[band];
            treeSum += tree[band];

            if (std::abs (fir[band] - tree[band]) > largest)
            {
                largest = std::abs (fir[band] - tree[band]);
                largestAt = frequency;
            }
        }

        CHECK_NEAR (firSum, 1.0, 1.0e-12);
        CHECK_NEAR (treeSum, 1.0, 1.0e-12);
    }

    CHECK_MSG (largest <= 0.08, "the two splits' wanted gains differ by " << largest << " at " << largestAt << " Hz (limit 0.08)");

    // An edge is everything an octave below its crossover, half at it and nothing an octave above.
    for (const auto crossover : BandLayout::crossovers)
    {
        CHECK_NEAR (BandLayout::edge (0.0, crossover), 1.0, 0.0);
        CHECK_NEAR (BandLayout::edge (0.5 * crossover, crossover), 1.0, 0.0);
        CHECK_NEAR (BandLayout::edge (crossover, crossover), 0.5, 1.0e-12);
        CHECK_NEAR (BandLayout::edge (2.0 * crossover, crossover), 0.0, 0.0);
        CHECK_NEAR (BandLayout::edge (0.51 * crossover, crossover), 1.0, 1.0e-3);     // and it has no step at either end
        CHECK_NEAR (BandLayout::edge (1.99 * crossover, crossover), 0.0, 1.0e-3);
    }

    // And the wanted gains are what the splits really do, as closely as the two agree with each
    // other: the 120 Hz edge is the furthest off, its low-pass being short for it.
    for (const auto rate : { 44100.0, 48000.0 })
    {
        std::array<std::vector<float>, 3> kernels;
        designBandKernels (rate, kernels);

        TreeBandSplit split;
        split.prepare (rate);
        signals::Stereo impulse;
        impulse.left.assign (static_cast<size_t> (0.1 * rate), 0.0f);
        impulse.left[0] = 1.0f;
        impulse.right = impulse.left;
        const auto result = run (split, impulse, 512);

        double firOff = 0.0, treeOff = 0.0;

        for (int i = 0; i <= 120; ++i)
        {
            const auto frequency = 20.0 * std::pow (1000.0, i / 120.0);
            const auto fir = BandLayout::firBands (frequency);
            const auto tree = BandLayout::treeBands (frequency);

            for (size_t band = 0; band < fir.size(); ++band)
            {
                const auto upper = band == 3 ? 1.0 : lowPassAt (kernels[band], rate, frequency);
                const auto lower = band == 0 ? 0.0 : lowPassAt (kernels[band - 1], rate, frequency);
                firOff = std::max (firOff, std::abs (upper - lower - fir[band]));
                treeOff = std::max (treeOff, std::abs (std::abs (responseOf (result.bands[band].left, rate, frequency)) - tree[band]));
            }
        }

        CHECK_MSG (firOff <= 0.08, "the linear-phase bands are " << firOff << " from their wanted gains at " << rate << " Hz");
        CHECK_MSG (treeOff <= 0.08, "the tree's bands are " << treeOff << " from their wanted gains at " << rate << " Hz");
    }
}

PROREF_TEST (bandSplitRecoversFromSamplesThatAreNotNumbers)
{
    const auto rate = 48000.0;
    const auto notANumber = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();

    // What is silence to the filters: anything that is not a number, or too large to be sound.
    for (const auto unfit : { notANumber, infinity, -infinity, 3.0e38f, -3.0e38f, 1.1e10f })
        CHECK (sameBits (cleanSample (unfit), 0.0f));

    // Everything else goes in as it is.
    for (const auto fit : { 0.25f, -1.0f, 0.0f, -0.0f, 1.0e-30f, 1.0e10f, -9.0e9f })
        CHECK (sameBits (cleanSample (fit), fit));

    const auto clean = measure::programNoise (static_cast<int> (1.5 * rate), 41);
    auto bad = clean;
    bad.left[5000] = notANumber;
    bad.right[5001] = infinity;

    for (size_t n = 5200; n < 5216; ++n)
        bad.left[n] = bad.right[n] = notANumber;

    bad.left[6000] = -infinity;
    bad.left[6100] = 3.0e38f;           // finite, and far too large: one after the other they
    bad.left[6101] = -3.0e38f;          // would take any filter past what a float can hold
    bad.right[6150] = 1.0e30f;
    bad.right[6200] = -9.0e9f;          // the largest that is still let through
    const size_t lastBad = 6200;

    {
        FirBandSplit split;
        split.prepare (rate);
        const auto expected = run (split, clean, 512);
        split.reset();
        const auto result = run (split, bad, 512);

        CHECK (allFinite (result));

        // The delayed input keeps everything, as it keeps everything else.
        CHECK (sameBits (result.delayed.left, delayed (bad.left, BandLayout::latency (rate))));
        CHECK (sameBits (result.delayed.right, delayed (bad.right, BandLayout::latency (rate))));

        // A low-pass forgets all it was given within its own length: a fifth of a second later
        // the bands are those of the clean signal, to the last bit.
        CHECK (sameBits (result, expected, lastBad + static_cast<size_t> (0.2 * rate)));
        CHECK (! sameBits (result, expected, lastBad));
    }

    {
        TreeBandSplit split;
        split.prepare (rate);
        const auto expected = run (split, clean, 512);
        split.reset();
        const auto result = run (split, bad, 512);

        CHECK (allFinite (result));

        // The tree never forgets entirely, but what is left dies away: a second later it is
        // far below anything that could be heard.
        for (size_t band = 0; band < result.bands.size(); ++band)
        {
            CHECK_LESS (largestDifference (result.bands[band].left, expected.bands[band].left, lastBad + static_cast<size_t> (rate)), 1.0e-4);
            CHECK_LESS (largestDifference (result.bands[band].right, expected.bands[band].right, lastBad + static_cast<size_t> (rate)), 1.0e-4);
        }
    }
}

PROREF_TEST (bandSplitNeverAllocates)
{
    const auto rate = 96000.0;
    const auto input = measure::programNoise (40000, 5);

    FirBandSplit fir;
    fir.prepare (rate);
    TreeBandSplit tree;
    tree.prepare (rate);
    Split result (input.size());
    const auto blocks = result.blockAt (0);
    int counted = 0;

    {
        const test::AllocationCount allocations;

        // Everything the audio thread ever calls: both splits in small and large blocks, the
        // delay alone and back again, and a reset in the middle of it all.
        fir.process (input.left.data(), input.right.data(), 1, result.delayed.left.data(), result.delayed.right.data(), blocks);
        fir.process (input.left.data(), input.right.data(), 64, result.delayed.left.data(), result.delayed.right.data(), blocks);
        fir.process (input.left.data(), input.right.data(), 30000, result.delayed.left.data(), result.delayed.right.data(), blocks);
        fir.processDelayOnly (input.left.data(), input.right.data(), 5000, result.delayed.left.data(), result.delayed.right.data());
        fir.process (input.left.data(), input.right.data(), 40000, nullptr, nullptr, blocks);
        fir.reset();
        fir.process (input.left.data(), input.right.data(), 4096, result.delayed.left.data(), result.delayed.right.data(), blocks);

        tree.process (input.left.data(), input.right.data(), 1, blocks);
        tree.process (input.left.data(), input.right.data(), 40000, blocks);
        tree.reset();
        tree.process (input.left.data(), input.right.data(), 4096, blocks);

        counted = allocations.count();
    }

    CHECK (counted == 0);

    // And the count is one that would have seen it. The linear-phase split is made of the FFT's
    // buffers, which are not made by a plain new: one of those is counted like anything else.
    {
        const test::AllocationCount allocations;
        const AlignedFloats buffer (64);
        counted = allocations.count();
    }

    CHECK (counted == 1);
}
