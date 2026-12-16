#include "EqDesign.h"

#include <algorithm>
#include <cmath>

namespace proref::dsp
{
namespace
{
    constexpr double pi = 3.14159265358979323846;
    constexpr double kaiserBeta = 6.0;

    /** The modified Bessel function of the first kind, order zero. */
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

EqDesigner::EqDesigner (double rate)
    : sampleRate (rate),
      length (8192 * rateScale (rate)),
      fftSize (8 * length),
      fft (fftSize),
      window (static_cast<size_t> (length - 1)),
      real (static_cast<size_t> (fftSize / 2 + 1)),
      imaginary (static_cast<size_t> (fftSize / 2 + 1)),
      time (static_cast<size_t> (fftSize)),
      magnitude (static_cast<size_t> (fftSize / 2 + 1))
{
    // A Kaiser window over the length - 1 taps that are used, its peak on the middle one.
    const auto middle = length / 2 - 1;
    const auto norm = besselI0 (kaiserBeta);

    for (int i = 0; i < length - 1; ++i)
    {
        const auto x = static_cast<double> (i - middle) / static_cast<double> (middle + 1);
        window[static_cast<size_t> (i)] = static_cast<float> (besselI0 (kaiserBeta * std::sqrt (std::max (0.0, 1.0 - x * x))) / norm);
    }
}

bool EqDesigner::isFlat (const GridCurve& curveDb) noexcept
{
    return std::all_of (curveDb.begin(), curveDb.end(), [] (float db) { return std::abs (db) < 1.0e-4f; });
}

void EqDesigner::magnitudeOf (const float* taps)
{
    std::fill (time.begin(), time.end(), 0.0f);
    std::copy (taps, taps + length, time.begin());
    fft.forward (time.data(), real.data(), imaginary.data());

    for (size_t k = 0; k < magnitude.size(); ++k)
        magnitude[k] = std::sqrt (real[k] * real[k] + imaginary[k] * imaginary[k]);
}

void EqDesigner::measure (const float* taps, GridCurve& responseDb)
{
    magnitudeOf (taps);
    const auto binHz = sampleRate / fftSize;

    for (int i = 0; i < gridPoints; ++i)
    {
        // The bins are far closer together than anything the FIR can do: a straight line between two.
        const auto position = std::min (gridFrequency (i) / binHz, static_cast<double> (fftSize / 2) - 1.0);
        const auto bin = static_cast<size_t> (position);
        const auto fraction = static_cast<float> (position - static_cast<double> (bin));
        const auto value = magnitude[bin] + fraction * (magnitude[bin + 1] - magnitude[bin]);
        responseDb[static_cast<size_t> (i)] = 20.0f * std::log10 (std::max (value, 1.0e-10f));
    }
}

void EqDesigner::design (const GridCurve& curveDb, EqPhase phase, float* taps, GridCurve& responseDb)
{
    const auto half = fftSize / 2;
    const auto binHz = sampleRate / fftSize;
    const auto middle = length / 2 - 1;

    // The curve as a gain at every bin, with no phase at all: its FIR is symmetrical about time zero.
    for (int k = 0; k <= half; ++k)
    {
        real[static_cast<size_t> (k)] = std::pow (10.0f, curveAt (curveDb, k * binHz) / 20.0f);
        imaginary[static_cast<size_t> (k)] = 0.0f;
    }

    fft.inverse (real.data(), imaginary.data(), time.data());

    // Moved to the middle of the FIR and cut to length under the window.
    for (int i = 0; i < length - 1; ++i)
    {
        const auto offset = i - middle;
        taps[i] = time[static_cast<size_t> (offset >= 0 ? offset : offset + fftSize)] * window[static_cast<size_t> (i)];
    }

    taps[length - 1] = 0.0f;

    if (phase == EqPhase::minimum)
    {
        // The cepstral method: the same magnitude, with the least delay any filter of that
        // magnitude can have. The logarithm of the magnitude goes to the time domain, what lies
        // before time zero is folded onto what lies after, and the way back gives the phase.
        magnitudeOf (taps);

        for (int k = 0; k <= half; ++k)
        {
            real[static_cast<size_t> (k)] = std::log (std::max (magnitude[static_cast<size_t> (k)], 1.0e-7f));
            imaginary[static_cast<size_t> (k)] = 0.0f;
        }

        fft.inverse (real.data(), imaginary.data(), time.data());

        for (int n = 1; n < half; ++n)
        {
            time[static_cast<size_t> (n)] *= 2.0f;
            time[static_cast<size_t> (fftSize - n)] = 0.0f;
        }

        fft.forward (time.data(), real.data(), imaginary.data());

        for (int k = 0; k <= half; ++k)
        {
            const auto gain = std::exp (real[static_cast<size_t> (k)]);
            const auto angle = imaginary[static_cast<size_t> (k)];
            real[static_cast<size_t> (k)] = gain * std::cos (angle);
            imaginary[static_cast<size_t> (k)] = gain * std::sin (angle);
        }

        // A real signal has no phase at 0 Hz or at the top.
        imaginary[0] = 0.0f;
        imaginary[static_cast<size_t> (half)] = 0.0f;

        fft.inverse (real.data(), imaginary.data(), time.data());

        // Nearly all of it is in the first few hundred taps; the last eighth is faded out so
        // that the cut is not a step.
        const auto fadeFrom = length - length / 8;

        for (int i = 0; i < length - 1; ++i)
        {
            const auto fade = i < fadeFrom ? 1.0 : 0.5 + 0.5 * std::cos (pi * (i - fadeFrom) / static_cast<double> (length - 1 - fadeFrom));
            taps[i] = static_cast<float> (time[static_cast<size_t> (i)] * fade);
        }

        taps[length - 1] = 0.0f;
    }

    measure (taps, responseDb);
}

} // namespace proref::dsp
