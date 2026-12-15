#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>

namespace proref::dsp
{
namespace
{
    constexpr double pi = 3.14159265358979323846;

    double besselI0 (double x) noexcept
    {
        double sum = 1.0, term = 1.0;

        for (int k = 1; k < 64; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;

            if (term < sum * 1.0e-17)
                break;
        }

        return sum;
    }
}

bool Resampler::prepare (double fromRate, double toRate)
{
    if (! (fromRate > 0.0) || ! (toRate > 0.0))
        return false;

    ratio = fromRate / toRate;
    scale = std::max (1.0, ratio);                  // converting down: a longer, lower filter

    // Kaiser window for 110 dB, and the width of its transition band in cycles per input sample.
    constexpr double attenuation = 110.0;
    const auto beta = 0.1102 * (attenuation - 8.7);
    const auto halfWidth = static_cast<double> (zeroCrossings) * scale;       // in input samples
    const auto transition = (attenuation - 8.0) / (2.285 * 2.0 * pi * 2.0 * halfWidth);

    // The cut-off sits half a transition band under the lower Nyquist frequency, so that the stop
    // band starts exactly there.
    const auto cutoff = 0.5 / scale - 0.5 * transition;      // cycles per input sample

    taps = 2 * static_cast<int> (std::ceil (halfWidth));

    // Standard rates are whole numbers with a large common divisor: then every output sample falls
    // on one of a small number of positions between input samples, and the table has exactly those.
    const auto from = std::llround (fromRate);
    const auto to = std::llround (toRate);
    exact = std::abs (fromRate - static_cast<double> (from)) < 1.0e-9 && std::abs (toRate - static_cast<double> (to)) < 1.0e-9;

    if (exact)
    {
        const auto divisor = std::gcd (from, to);
        const auto up = to / divisor;               // positions between two input samples
        const auto down = from / divisor;
        exact = up <= 4096;

        if (exact)
        {
            phases = static_cast<int> (up);
            step = static_cast<int> (down % up);
            advance = static_cast<int> (down / up);
        }
    }

    if (! exact)
        phases = 2048;                              // and the rows either side are blended

    // Row p is the filter for a point p / phases of the way from one input sample to the next.
    // One more row than phases, so that blending never looks past the end.
    table.assign (static_cast<size_t> ((phases + 1) * taps), 0.0f);
    const auto half = taps / 2;

    for (int p = 0; p <= phases; ++p)
    {
        const auto fraction = static_cast<double> (p) / phases;
        std::vector<double> row (static_cast<size_t> (taps));
        double sum = 0.0;

        for (int t = 0; t < taps; ++t)
        {
            // Tap t multiplies input sample (base - half + 1 + t); the point wanted is base + fraction.
            const auto x = static_cast<double> (t - half + 1) - fraction;
            const auto position = x / halfWidth;
            const auto window = std::abs (position) < 1.0 ? besselI0 (beta * std::sqrt (1.0 - position * position)) / besselI0 (beta) : 0.0;
            const auto argument = 2.0 * cutoff * x;
            const auto sinc = std::abs (argument) < 1.0e-12 ? 1.0 : std::sin (pi * argument) / (pi * argument);
            row[static_cast<size_t> (t)] = 2.0 * cutoff * sinc * window;
            sum += row[static_cast<size_t> (t)];
        }

        // Exactly unity at DC, whatever the position.
        for (int t = 0; t < taps; ++t)
            table[static_cast<size_t> (p * taps + t)] = static_cast<float> (row[static_cast<size_t> (t)] / sum);
    }

    return true;
}

int Resampler::outputLength (int inputLength) const noexcept
{
    return static_cast<int> (std::ceil (static_cast<double> (inputLength) / ratio - 1.0e-9));
}

bool Resampler::process (const float* input, int inputLength, float* output, int outLength,
                         const std::function<bool()>& shouldStop) const
{
    const auto half = taps / 2;
    std::int64_t base = 0;      // the input sample at or before the point wanted
    int phase = 0;

    for (int n = 0; n < outLength; ++n)
    {
        if (shouldStop != nullptr && (n & 0xffff) == 0 && shouldStop())
            return false;

        const float* row = nullptr;
        float blend = 0.0f;

        if (exact)
        {
            row = table.data() + static_cast<size_t> (phase) * static_cast<size_t> (taps);
        }
        else
        {
            const auto position = static_cast<double> (n) * ratio;
            base = static_cast<std::int64_t> (std::floor (position));
            const auto scaled = (position - static_cast<double> (base)) * phases;
            const auto index = std::min (static_cast<int> (scaled), phases - 1);
            blend = static_cast<float> (scaled - index);
            row = table.data() + static_cast<size_t> (index) * static_cast<size_t> (taps);
        }

        const auto first = base - half + 1;
        const auto from = static_cast<int> (std::max<std::int64_t> (0, -first));
        const auto to = static_cast<int> (std::min<std::int64_t> (taps, static_cast<std::int64_t> (inputLength) - first));
        const auto* in = input + first;
        float sum = 0.0f;

        if (exact)
        {
            for (int t = from; t < to; ++t)
                sum += row[t] * in[t];
        }
        else
        {
            const auto* next = row + taps;

            for (int t = from; t < to; ++t)
                sum += (row[t] + blend * (next[t] - row[t])) * in[t];
        }

        output[n] = sum;

        if (exact)
        {
            base += advance;
            phase += step;

            if (phase >= phases)
            {
                phase -= phases;
                ++base;
            }
        }
    }

    return true;
}

} // namespace proref::dsp
