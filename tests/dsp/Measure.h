#pragma once

// Measurements and filters shared by the matching tests.

#include "Signals.h"

#include "dsp/Resampler.h"
#include "dsp/Spectrum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

namespace measure
{

/** The mean long-term spectrum of a signal, as the plug-in measures it. */
inline proref::dsp::GridSpectrum longTerm (const signals::Stereo& s, double rate, int blockSize = 4096)
{
    using namespace proref::dsp;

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

inline signals::Stereo resampled (const signals::Stereo& s, double from, double to)
{
    proref::dsp::Resampler r;
    r.prepare (from, to);
    signals::Stereo out;
    const auto length = r.outputLength (s.size());
    out.left.resize (static_cast<size_t> (length));
    out.right.resize (static_cast<size_t> (length));
    r.process (s.left.data(), s.size(), out.left.data(), length);
    r.process (s.right.data(), s.size(), out.right.data(), length);
    return out;
}

inline int pointAt (double frequency)
{
    return static_cast<int> (std::lround (proref::dsp::gridPosition (frequency)));
}

//==============================================================================
/** One second-order filter section, in double precision (the well-known cookbook forms). */
struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;

    static Biquad bell (double rate, double frequency, double q, double gainDb)
    {
        const auto a = std::pow (10.0, gainDb / 40.0);
        const auto w = 2.0 * signals::pi * frequency / rate;
        const auto alpha = std::sin (w) / (2.0 * q);
        const auto a0 = 1.0 + alpha / a;
        return { (1.0 + alpha * a) / a0, -2.0 * std::cos (w) / a0, (1.0 - alpha * a) / a0, -2.0 * std::cos (w) / a0, (1.0 - alpha / a) / a0 };
    }

    static Biquad shelf (double rate, double frequency, double gainDb, bool high)
    {
        const auto a = std::pow (10.0, gainDb / 40.0);
        const auto w = 2.0 * signals::pi * frequency / rate;
        const auto c = std::cos (w);
        const auto beta = 2.0 * std::sqrt (a) * std::sin (w) / (2.0 * 0.7071);
        const auto s = high ? -1.0 : 1.0;       // the high shelf is the low one mirrored
        const auto a0 = (a + 1.0) + s * (a - 1.0) * c + beta;

        return { a * ((a + 1.0) - s * (a - 1.0) * c + beta) / a0,
                 s * 2.0 * a * ((a - 1.0) - s * (a + 1.0) * c) / a0,
                 a * ((a + 1.0) - s * (a - 1.0) * c - beta) / a0,
                 -s * 2.0 * ((a - 1.0) + s * (a + 1.0) * c) / a0,
                 ((a + 1.0) + s * (a - 1.0) * c - beta) / a0 };
    }

    double gainDbAt (double rate, double frequency) const
    {
        const auto z = std::polar (1.0, -2.0 * signals::pi * frequency / rate);
        return 20.0 * std::log10 (std::abs ((b0 + b1 * z + b2 * z * z) / (1.0 + a1 * z + a2 * z * z)));
    }

    void process (std::vector<float>& x) const
    {
        double s1 = 0.0, s2 = 0.0;

        for (auto& sample : x)
        {
            const auto in = static_cast<double> (sample);
            const auto out = b0 * in + s1;
            s1 = b1 * in - a1 * out + s2;
            s2 = b2 * in - a2 * out;
            sample = static_cast<float> (out);
        }
    }
};

/** A known EQ: a low shelf, a bell and a high shelf. */
struct KnownEq
{
    explicit KnownEq (double sampleRate)
        : rate (sampleRate),
          sections { Biquad::shelf (sampleRate, 120.0, 4.0, false),
                     Biquad::bell (sampleRate, 1500.0, 0.9, -3.5),
                     Biquad::shelf (sampleRate, 7000.0, 5.0, true) }
    {
    }

    signals::Stereo apply (signals::Stereo s) const
    {
        for (const auto& section : sections)
        {
            section.process (s.left);
            section.process (s.right);
        }

        return s;
    }

    double gainDbAt (double frequency) const
    {
        double sum = 0.0;

        for (const auto& section : sections)
            sum += section.gainDbAt (rate, frequency);

        return sum;
    }

    double rate;
    std::array<Biquad, 3> sections;
};

/** Noise shaped like music: falling about 3 dB an octave, the channels partly alike. */
inline signals::Stereo programNoise (int count, std::uint32_t seed, double peak = 0.25)
{
    auto s = signals::noise (count, seed, 1.0);
    double state[2][6] = {};

    // Pink by a sum of one-pole filters (Paul Kellet's well-known approximation).
    const auto pink = [] (double* b, double white)
    {
        b[0] = 0.99886 * b[0] + white * 0.0555179;
        b[1] = 0.99332 * b[1] + white * 0.0750759;
        b[2] = 0.96900 * b[2] + white * 0.1538520;
        b[3] = 0.86650 * b[3] + white * 0.3104856;
        b[4] = 0.55000 * b[4] + white * 0.5329522;
        b[5] = -0.7616 * b[5] - white * 0.0168980;
        return (b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + white * 0.5362) * 0.11;
    };

    for (int i = 0; i < count; ++i)
    {
        const auto index = static_cast<size_t> (i);
        const auto l = pink (state[0], s.left[index]);
        const auto r = pink (state[1], s.right[index]);
        s.left[index] = static_cast<float> (peak * 4.0 * (0.8 * l + 0.2 * r));
        s.right[index] = static_cast<float> (peak * 4.0 * (0.8 * r + 0.2 * l));
    }

    return s;
}

} // namespace measure
