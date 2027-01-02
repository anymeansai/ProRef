#include "Coherence.h"

#include "Fault.h"

#include <cmath>
#include <cstddef>

namespace proref::dsp
{
namespace
{
    constexpr double pi = 3.14159265358979323846;

    constexpr double bandOctaves = 1.0 / 6.0;       // how wide a stretch each point is the mean of
    constexpr double silencePower = 1.0e-7;         // -70 dBFS, mean of the two channels
    constexpr double tiltDbPerOctave = 4.5;         // the analyzer's slope: with it, balanced music is about level
    constexpr double fullDb = -45.0, nothingDb = -60.0;
}

void CoherenceSums::add (const CoherenceSums& other) noexcept
{
    for (size_t i = 0; i < left.size(); ++i)
    {
        left[i] += other.left[i];
        right[i] += other.right[i];
        both[i] += other.both[i];
    }
}

CoherenceReading readCoherence (const CoherenceSums& sums) noexcept
{
    // The slope as a factor on power: points are equally far apart in octaves.
    static const auto slope = []
    {
        std::array<double, gridPoints> factors {};

        for (int i = 0; i < gridPoints; ++i)
            factors[static_cast<size_t> (i)] = std::pow (10.0, 0.1 * tiltDbPerOctave * std::log2 (gridFrequency (i) / 1000.0));

        return factors;
    }();

    CoherenceReading reading;
    double loudest = 0.0;

    for (size_t i = 0; i < slope.size(); ++i)
        loudest = std::max (loudest, 0.5 * (sums.left[i] + sums.right[i]) * slope[i]);

    if (! (loudest > 0.0))
        return reading;

    for (size_t i = 0; i < slope.size(); ++i)
    {
        const auto quieter = std::min (sums.left[i], sums.right[i]);

        if (! (quieter > 0.0))
            continue;

        const auto db = 10.0 * std::log10 (quieter * slope[i] / loudest);
        const auto weight = std::clamp ((db - nothingDb) / (fullDb - nothingDb), 0.0, 1.0);

        if (weight <= 0.0)
            continue;

        // (Each root by itself: the product of two sums of loud audio need not fit a number.)
        reading.valid = true;
        reading.weight[i] = static_cast<float> (weight);
        reading.agreement[i] = static_cast<float> (std::clamp (sums.both[i] / std::sqrt (sums.left[i]) / std::sqrt (sums.right[i]), -1.0, 1.0));
    }

    return reading;
}

//==============================================================================
void CoherenceFramer::prepare (double sampleRate)
{
    size = 4096 * rateScale (sampleRate);
    hop = size / 2;

    fft = std::make_unique<RealFft> (size);
    window.resize (static_cast<size_t> (size));
    windowed.assign (static_cast<size_t> (size), 0.0f);

    for (int i = 0; i < size; ++i)
        window[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * pi * i / size));

    const auto bins = static_cast<size_t> (size / 2 + 1);

    for (auto& channel : spectra)
        for (auto& part : channel)
            part.assign (bins, 0.0f);

    for (size_t n = 0; n < products.size(); ++n)
    {
        products[n].assign (bins, 0.0);
        cumulative[n].assign (bins, 0.0);
    }

    for (auto& channel : ring)
        channel.assign (static_cast<size_t> (size), 0.0f);

    const auto binHz = sampleRate / size;
    const auto reach = std::pow (2.0, 0.5 * bandOctaves);
    const auto last = static_cast<double> (size / 2);

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto f = gridFrequency (i);
        bandLow[static_cast<size_t> (i)] = std::min (f / reach / binHz, last);
        bandHigh[static_cast<size_t> (i)] = std::min (f * reach / binHz, last);
    }

    reset();
}

void CoherenceFramer::reset() noexcept
{
    for (auto& channel : ring)
        std::fill (channel.begin(), channel.end(), 0.0f);

    fill = 0;
    frame = {};
}

bool CoherenceFramer::analyse() noexcept
{
    double squares = 0.0;
    auto sound = true;

    for (size_t c = 0; c < ring.size(); ++c)
    {
        for (size_t i = 0; i < windowed.size(); ++i)
        {
            const auto x = ring[c][i];
            sound = sound && canBeSound (x);
            squares += static_cast<double> (x) * static_cast<double> (x);
            windowed[i] = x * window[i];
        }

        fft->forward (windowed.data(), spectra[c][0].data(), spectra[c][1].data());
    }

    if (! sound || squares / (2.0 * size) < silencePower)
    {
        frame = {};
        return true;
    }

    for (size_t k = 0; k < products[0].size(); ++k)
    {
        const auto lr = static_cast<double> (spectra[0][0][k]), li = static_cast<double> (spectra[0][1][k]);
        const auto rr = static_cast<double> (spectra[1][0][k]), ri = static_cast<double> (spectra[1][1][k]);
        products[0][k] = lr * lr + li * li;
        products[1][k] = rr * rr + ri * ri;
        products[2][k] = lr * rr + li * ri;
    }

    // Each of the three as a line drawn from bin to bin: its mean over a point's stretch, which
    // is narrower than a bin at the bottom of the scale.
    for (size_t n = 0; n < products.size(); ++n)
    {
        const auto& product = products[n];
        auto& running = cumulative[n];

        for (size_t k = 1; k < product.size(); ++k)
            running[k] = running[k - 1] + 0.5 * (product[k - 1] + product[k]);

        const auto integralAt = [&product, &running] (double x) noexcept
        {
            const auto k = std::min (static_cast<size_t> (x), product.size() - 2);
            const auto f = x - static_cast<double> (k);
            return running[k] + product[k] * f + 0.5 * (product[k + 1] - product[k]) * f * f;
        };

        auto& points = n == 0 ? frame.left : n == 1 ? frame.right : frame.both;

        for (size_t i = 0; i < points.size(); ++i)
        {
            const auto width = bandHigh[i] - bandLow[i];
            points[i] = width > 1.0e-6 ? (integralAt (bandHigh[i]) - integralAt (bandLow[i])) / width : 0.0;
        }
    }

    return false;
}

//==============================================================================
void CoherenceMeter::prepare (double sampleRate)
{
    framer.prepare (sampleRate);
    framesPerPiece = std::max (1, static_cast<int> (std::lround (sampleRate / piecesPerSecond / framer.hopLength())));
    pieces.assign (static_cast<size_t> (numPieces), CoherenceSums {});
    reset();
}

void CoherenceMeter::reset() noexcept
{
    framer.reset();
    std::fill (pieces.begin(), pieces.end(), CoherenceSums {});
    framesInPiece = 0;
    index = 0;
}

bool CoherenceMeter::push (const float* left, const float* right, int numSamples)
{
    auto moved = false;

    framer.process (left, right, numSamples, [this, &moved] (const CoherenceSums& frame, bool silent)
    {
        // Silence adds nothing, and time passes in it all the same.
        if (framesInPiece >= framesPerPiece)
        {
            index = (index + 1) % pieces.size();
            pieces[index] = {};
            framesInPiece = 0;
        }

        ++framesInPiece;
        moved = true;

        if (! silent)
            pieces[index].add (frame);
    });

    return moved;
}

CoherenceReading CoherenceMeter::read() const noexcept
{
    CoherenceSums sums;

    for (const auto& piece : pieces)
        sums.add (piece);

    return readCoherence (sums);
}

} // namespace proref::dsp
