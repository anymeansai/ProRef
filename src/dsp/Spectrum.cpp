#include "Spectrum.h"

#include "Fault.h"
#include "Loudness.h"

#include <algorithm>
#include <cmath>
#include <complex>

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

    double biquadPower (const BiquadCoefficients& c, double w) noexcept
    {
        const std::complex<double> z1 = std::polar (1.0, -w), z2 = std::polar (1.0, -2.0 * w);
        return std::norm ((c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2));
    }
}

double gridFrequency (int index, int points) noexcept
{
    return spectrumMinHz * std::pow (spectrumMaxHz / spectrumMinHz, static_cast<double> (index) / (points - 1));
}

double gridPosition (double frequency, int points) noexcept
{
    return (points - 1) * std::log (std::max (frequency, 1.0e-9) / spectrumMinHz) / std::log (spectrumMaxHz / spectrumMinHz);
}

int rateScale (double sampleRate) noexcept
{
    return sampleRate < 66000.0 ? 1 : (sampleRate < 132000.0 ? 2 : 4);
}

float powerToDb (float power) noexcept
{
    return power > 1.0e-20f ? 10.0f * std::log10 (power) : -200.0f;
}

double kWeightingPower (double frequency) noexcept
{
    // The published filter, which is defined at 48 kHz; the grid stops at 20 kHz, under its Nyquist.
    static const auto k = designKWeighting (48000.0);
    const auto w = 2.0 * pi * frequency / 48000.0;
    return biquadPower (k.shelf, w) * biquadPower (k.highPass, w);
}

double weightedPower (const GridSpectrum& spectrum) noexcept
{
    // Each point stands for a band as wide as its frequency (the grid is logarithmic), holding the
    // mean power of the FFT bins in it: the band's power is that mean times its width.
    static const auto weights = []
    {
        std::array<double, gridPoints> w {};

        for (int i = 0; i < gridPoints; ++i)
        {
            const auto f = gridFrequency (i);
            w[static_cast<size_t> (i)] = f * kWeightingPower (f);
        }

        return w;
    }();

    double sum = 0.0;

    for (int i = 0; i < gridPoints; ++i)
        sum += weights[static_cast<size_t> (i)] * static_cast<double> (spectrum[static_cast<size_t> (i)]);

    return sum;
}

GridSpectrum smoothed (const GridSpectrum& spectrum, double fractionOfOctave)
{
    // Points per octave on the grid, and so the half width of the smoothing in points.
    const auto pointsPerOctave = (gridPoints - 1) / std::log2 (spectrumMaxHz / spectrumMinHz);
    const auto halfWidth = 0.5 * pointsPerOctave / fractionOfOctave;

    // The mean over [i - halfWidth, i + halfWidth] of the curve drawn through the points, by its integral.
    std::array<double, gridPoints> integral {};

    for (int i = 1; i < gridPoints; ++i)
        integral[static_cast<size_t> (i)] = integral[static_cast<size_t> (i - 1)]
                                          + 0.5 * (static_cast<double> (spectrum[static_cast<size_t> (i - 1)]) + static_cast<double> (spectrum[static_cast<size_t> (i)]));

    const auto integralAt = [&] (double x)
    {
        x = std::clamp (x, 0.0, static_cast<double> (gridPoints - 1));
        const auto i = std::min (static_cast<int> (x), gridPoints - 2);
        const auto f = x - i;
        const auto a = static_cast<double> (spectrum[static_cast<size_t> (i)]);
        const auto b = static_cast<double> (spectrum[static_cast<size_t> (i + 1)]);
        return integral[static_cast<size_t> (i)] + a * f + 0.5 * (b - a) * f * f;
    };

    GridSpectrum result {};

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto low = std::max (0.0, i - halfWidth);
        const auto high = std::min (static_cast<double> (gridPoints - 1), i + halfWidth);
        result[static_cast<size_t> (i)] = static_cast<float> ((integralAt (high) - integralAt (low)) / (high - low));
    }

    return result;
}

//==============================================================================
void LongTermFramer::prepare (double sampleRate)
{
    size = 8192 * rateScale (sampleRate);
    hop = size / 4;
    binHz = sampleRate / size;

    fft = std::make_unique<RealFft> (size);
    window.resize (static_cast<size_t> (size));
    windowed.assign (static_cast<size_t> (size), 0.0f);
    power.assign (static_cast<size_t> (size / 2 + 1), 0.0f);
    cumulative.assign (static_cast<size_t> (size / 2 + 2), 0.0);

    for (auto& channel : ring)
        channel.assign (static_cast<size_t> (size), 0.0f);

    // Kaiser, side lobes 120 dB down.
    const auto beta = 0.1102 * (120.0 - 8.7);
    double sum = 0.0;

    for (int i = 0; i < size; ++i)
    {
        const auto position = 2.0 * (i + 0.5) / size - 1.0;
        const auto w = besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - position * position))) / besselI0 (beta);
        window[static_cast<size_t> (i)] = static_cast<float> (w);
        sum += w;
    }

    // A sine of amplitude 1 has a peak of (sum / 2)^2 in the raw power spectrum.
    normalisation = static_cast<float> (4.0 / (sum * sum));

    // Each grid point's band runs between the midpoints to its neighbours.
    const auto ratio = std::pow (spectrumMaxHz / spectrumMinHz, 0.5 / (gridPoints - 1));
    const auto last = static_cast<double> (size / 2);

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto f = gridFrequency (i);
        bandLow[static_cast<size_t> (i)] = static_cast<float> (std::min (f / ratio / binHz, last));
        bandHigh[static_cast<size_t> (i)] = static_cast<float> (std::min (f * ratio / binHz, last));
    }

    reset();
}

void LongTermFramer::reset() noexcept
{
    for (auto& channel : ring)
        std::fill (channel.begin(), channel.end(), 0.0f);

    // The first frame is complete after one full frame of audio.
    fill = 0;
    frame.fill (0.0f);
}

bool LongTermFramer::analyse() noexcept
{
    const auto bins = size / 2 + 1;
    double meanSquare = 0.0;
    auto sound = true;

    for (int c = 0; c < 2; ++c)
    {
        const auto& in = ring[static_cast<size_t> (c)];
        double squares = 0.0;

        for (int i = 0; i < size; ++i)
        {
            const auto x = in[static_cast<size_t> (i)];
            sound = sound && canBeSound (x);
            squares += static_cast<double> (x) * x;
            windowed[static_cast<size_t> (i)] = x * window[static_cast<size_t> (i)];
        }

        meanSquare += squares;

        if (c == 0)
        {
            fft->power (windowed.data(), power.data());
        }
        else
        {
            // The second channel's power is added to the first's through the scratch buffer.
            fft->power (windowed.data(), windowed.data());

            for (int k = 0; k < bins; ++k)
                power[static_cast<size_t> (k)] += windowed[static_cast<size_t> (k)];
        }
    }

    meanSquare /= 2.0 * size;

    // Under -90 dBFS RMS, or not audio at all. And a frame that holds one sample that cannot be
    // sound is left out whole, however little the window makes of that sample: a click a million
    // million times full scale is louder than every other frame of the minute together, and the
    // mean would be the click's spectrum, not the music's. (The frame is a sixth of a second,
    // and the window is 87 dB down at its ends: what a fault does in the milliseconds before it
    // passes the limit weighs next to nothing in the frames beside the ones that are left out.)
    if (! sound || ! std::isfinite (meanSquare) || meanSquare < 1.0e-9)
    {
        frame.fill (0.0f);
        return true;
    }

    // The integral of the power, taken as straight lines between the bins, from bin 0 to bin k.
    const auto scale = 0.5f * normalisation;        // the mean of the two channels
    cumulative[0] = 0.0;
    double running = 0.0;

    for (int k = 1; k < bins; ++k)
    {
        running += 0.5 * (static_cast<double> (power[static_cast<size_t> (k - 1)]) + static_cast<double> (power[static_cast<size_t> (k)]));
        cumulative[static_cast<size_t> (k)] = running;
    }

    const auto integralAt = [this, bins] (float x) noexcept
    {
        const auto i = std::min (static_cast<int> (x), bins - 2);
        const auto f = x - static_cast<float> (i);
        const auto a = power[static_cast<size_t> (i)];
        const auto b = power[static_cast<size_t> (i + 1)];
        return cumulative[static_cast<size_t> (i)] + static_cast<double> (a * f + 0.5f * (b - a) * f * f);
    };

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto low = bandLow[static_cast<size_t> (i)];
        const auto high = bandHigh[static_cast<size_t> (i)];
        const auto width = high - low;

        frame[static_cast<size_t> (i)] = width > 1.0e-6f
            ? static_cast<float> (std::max (0.0, integralAt (high) - integralAt (low)) / static_cast<double> (width)) * scale
            : 0.0f;
    }

    return false;
}

//==============================================================================
void LiveTrace::prepare (double sampleRate)
{
    size = 4096 * rateScale (sampleRate);
    interval = std::max (1, static_cast<int> (std::lround (sampleRate / 30.0)));

    fft = std::make_unique<RealFft> (size);
    const auto bins = size / 2 + 1;
    window.resize (static_cast<size_t> (size));
    windowed.assign (static_cast<size_t> (size), 0.0f);
    power.assign (static_cast<size_t> (bins), 0.0f);
    sum.assign (static_cast<size_t> (bins), 0.0f);
    decibels.assign (static_cast<size_t> (bins), floorDb);
    slopes.assign (static_cast<size_t> (bins), 0.0f);

    for (auto& channel : ring)
        channel.assign (static_cast<size_t> (size), 0.0f);

    double total = 0.0;

    for (int i = 0; i < size; ++i)
    {
        const auto w = 0.5 - 0.5 * std::cos (2.0 * pi * i / size);
        window[static_cast<size_t> (i)] = static_cast<float> (w);
        total += w;
    }

    normalisation = static_cast<float> (4.0 / (total * total));

    const auto binHz = sampleRate / size;
    const auto ratio = std::pow (spectrumMaxHz / spectrumMinHz, 0.5 / (tracePoints - 1));
    const auto last = static_cast<double> (bins - 1);

    for (int i = 0; i < tracePoints; ++i)
    {
        const auto f = gridFrequency (i, tracePoints);
        pointCentre[static_cast<size_t> (i)] = static_cast<float> (std::min (f / binHz, last));
        pointLow[static_cast<size_t> (i)] = static_cast<float> (std::min (f / ratio / binHz, last));
        pointHigh[static_cast<size_t> (i)] = static_cast<float> (std::min (f * ratio / binHz, last));
    }

    reset();
}

void LiveTrace::reset() noexcept
{
    for (auto& channel : ring)
        std::fill (channel.begin(), channel.end(), 0.0f);

    fill = 0;
    sinceLast = 0;
    writeIndex = 0;
    shown.fill (floorDb);
}

bool LiveTrace::process (const float* left, const float* right, int numSamples) noexcept
{
    auto moved = false;

    for (int i = 0; i < numSamples; ++i)
    {
        ring[0][static_cast<size_t> (writeIndex)] = left[i];
        ring[1][static_cast<size_t> (writeIndex)] = right[i];
        writeIndex = (writeIndex + 1) % size;
        fill = std::min (fill + 1, size);

        if (++sinceLast >= interval)
        {
            sinceLast = 0;
            analyse();
            moved = true;
        }
    }

    return moved;
}

void LiveTrace::decay (double seconds) noexcept
{
    const auto fall = fallDbPerSecond * static_cast<float> (seconds);

    for (auto& value : shown)
        value = std::max (floorDb, value - fall);
}

void LiveTrace::analyse() noexcept
{
    const auto bins = size / 2 + 1;

    for (int c = 0; c < 2; ++c)
    {
        // Oldest first: the ring starts at the write index.
        const auto& in = ring[static_cast<size_t> (c)];
        const auto firstPart = size - writeIndex;

        for (int i = 0; i < firstPart; ++i)
            windowed[static_cast<size_t> (i)] = in[static_cast<size_t> (writeIndex + i)] * window[static_cast<size_t> (i)];

        for (int i = firstPart; i < size; ++i)
            windowed[static_cast<size_t> (i)] = in[static_cast<size_t> (i - firstPart)] * window[static_cast<size_t> (i)];

        fft->power (windowed.data(), c == 0 ? sum.data() : power.data());
    }

    const auto scale = 0.5f * normalisation;

    for (int k = 0; k < bins; ++k)
    {
        const auto p = (sum[static_cast<size_t> (k)] + power[static_cast<size_t> (k)]) * scale;
        decibels[static_cast<size_t> (k)] = std::isfinite (p) ? std::max (floorDb, powerToDb (p)) : floorDb;
    }

    // Slopes for a monotone cubic through the bins (Fritsch and Carlson): zero at a peak or a dip,
    // and never steeper than three times the gentler of the two sides, so the curve cannot overshoot.
    slopes[0] = decibels[1] - decibels[0];
    slopes[static_cast<size_t> (bins - 1)] = decibels[static_cast<size_t> (bins - 1)] - decibels[static_cast<size_t> (bins - 2)];

    for (int k = 1; k < bins - 1; ++k)
    {
        const auto before = decibels[static_cast<size_t> (k)] - decibels[static_cast<size_t> (k - 1)];
        const auto after = decibels[static_cast<size_t> (k + 1)] - decibels[static_cast<size_t> (k)];

        if (before * after <= 0.0f)
        {
            slopes[static_cast<size_t> (k)] = 0.0f;
        }
        else
        {
            const auto limit = 3.0f * std::min (std::abs (before), std::abs (after));
            const auto mean = 0.5f * (before + after);
            slopes[static_cast<size_t> (k)] = std::abs (mean) > limit ? std::copysign (limit, mean) : mean;
        }
    }

    const auto fall = fallDbPerSecond / 30.0f;

    for (int i = 0; i < tracePoints; ++i)
    {
        const auto low = pointLow[static_cast<size_t> (i)];
        const auto high = pointHigh[static_cast<size_t> (i)];
        const auto firstBin = static_cast<int> (std::ceil (low));
        const auto lastBin = static_cast<int> (std::floor (high));
        float value;

        if (lastBin > firstBin)
        {
            // Several bins on this point: the highest.
            value = floorDb;

            for (int k = firstBin; k <= lastBin; ++k)
                value = std::max (value, decibels[static_cast<size_t> (k)]);
        }
        else
        {
            // The points are closer than the bins: the curve through the bins, at this point.
            const auto x = pointCentre[static_cast<size_t> (i)];
            const auto k = std::min (static_cast<int> (x), bins - 2);
            const auto t = x - static_cast<float> (k);
            const auto y0 = decibels[static_cast<size_t> (k)], y1 = decibels[static_cast<size_t> (k + 1)];
            const auto m0 = slopes[static_cast<size_t> (k)], m1 = slopes[static_cast<size_t> (k + 1)];
            const auto t2 = t * t, t3 = t2 * t;
            value = (2.0f * t3 - 3.0f * t2 + 1.0f) * y0 + (t3 - 2.0f * t2 + t) * m0
                  + (-2.0f * t3 + 3.0f * t2) * y1 + (t3 - t2) * m1;
        }

        auto& current = shown[static_cast<size_t> (i)];
        current = std::max (value, std::max (floorDb, current - fall));
    }
}

} // namespace proref::dsp
