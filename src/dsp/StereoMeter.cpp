#include "StereoMeter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace proref::dsp
{
namespace
{
    constexpr int numBands = BandLayout::numBands;
    constexpr int piecesPerSecond = 30, quartersPerSecond = 4;

    // The most the split is given in one go: its own block.
    constexpr int chunk = BandLayout::block;
}

void StereoMeter::prepare (double sampleRate, bool withBands)
{
    pieceLength = std::max (1, static_cast<int> (std::lround (sampleRate / piecesPerSecond)));
    quarterLength = std::max (1, static_cast<int> (std::lround (sampleRate / quartersPerSecond)));

    if (withBands)
    {
        if (split == nullptr)
            split = std::make_unique<FirBandSplit>();

        split->prepare (sampleRate);

        for (auto& band : bandBuffers)
            for (auto& channel : band)
                channel.assign (static_cast<size_t> (chunk), 0.0f);

        for (auto& channel : delayed)
            channel.assign (static_cast<size_t> (chunk), 0.0f);
    }
    else
    {
        split.reset();
    }

    reset();
}

void StereoMeter::reset() noexcept
{
    pieceFill = 0;
    piece = {};
    pieces = {};
    pieceIndex = 0;
    piecesFilled = 0;

    forgetWidths();
}

void StereoMeter::forgetWidths() noexcept
{
    // The split is cleared when the widths are next wanted: see pushBands().
    bandsRunning = false;
    quarterFill = 0;
    quarter = {};
    quarterWhole = 0.0;
    quarters = {};
    quarterWholes = {};
    quarterIndex = 0;
    quartersFilled = 0;
}

void StereoMeter::push (const float* left, const float* right, int numSamples, bool bandsToo)
{
    if (numSamples <= 0)
        return;

    pushCorrelation (left, right, numSamples);

    if (bandsToo && split != nullptr)
        pushBands (left, right, numSamples);
    else if (bandsRunning || quartersFilled > 0 || quarterFill > 0)
        forgetWidths();
}

void StereoMeter::pushCorrelation (const float* left, const float* right, int numSamples) noexcept
{
    for (int i = 0; i < numSamples; ++i)
    {
        // What is not a number is silence here, as it is to the split.
        const auto l = static_cast<double> (cleanSample (left[i]));
        const auto r = static_cast<double> (cleanSample (right[i]));

        piece.a += l * l;
        piece.b += r * r;
        piece.c += l * r;

        if (++pieceFill >= pieceLength)
        {
            pieces[static_cast<size_t> (pieceIndex)] = piece;
            pieceIndex = (pieceIndex + 1) % correlationPieces;
            piecesFilled = std::min (piecesFilled + 1, correlationPieces);
            piece = {};
            pieceFill = 0;
        }
    }
}

void StereoMeter::pushBands (const float* left, const float* right, int numSamples) noexcept
{
    if (! bandsRunning)
    {
        // The split has not heard what passed meanwhile.
        split->reset();
        bandsRunning = true;
    }

    BandBlock block {};

    for (size_t b = 0; b < block.size(); ++b)
        block[b] = { bandBuffers[b][0].data(), bandBuffers[b][1].data() };

    for (int start = 0; start < numSamples;)
    {
        // Cut at the end of a quarter second: its sums are closed between two calls.
        const auto count = std::min ({ chunk, numSamples - start, quarterLength - quarterFill });
        split->process (left + start, right + start, count, delayed[0].data(), delayed[1].data(), block);

        for (int i = 0; i < count; ++i)
        {
            const auto n = static_cast<size_t> (i);
            const auto l = static_cast<double> (cleanSample (delayed[0][n]));
            const auto r = static_cast<double> (cleanSample (delayed[1][n]));
            quarterWhole += 0.5 * (l * l + r * r);
        }

        for (size_t b = 0; b < block.size(); ++b)
        {
            auto& sums = quarter[b];
            const auto* bandLeft = block[b][0];
            const auto* bandRight = block[b][1];

            for (int i = 0; i < count; ++i)
            {
                const auto mid = 0.5 * (static_cast<double> (bandLeft[i]) + static_cast<double> (bandRight[i]));
                const auto side = 0.5 * (static_cast<double> (bandLeft[i]) - static_cast<double> (bandRight[i]));
                sums.a += mid * mid;
                sums.b += side * side;
            }
        }

        start += count;
        quarterFill += count;

        if (quarterFill >= quarterLength)
        {
            quarters[static_cast<size_t> (quarterIndex)] = quarter;
            quarterWholes[static_cast<size_t> (quarterIndex)] = quarterWhole;
            quarterIndex = (quarterIndex + 1) % widthPieces;
            quartersFilled = std::min (quartersFilled + 1, widthPieces);
            quarter = {};
            quarterWhole = 0.0;
            quarterFill = 0;
        }
    }
}

StereoMeter::Reading StereoMeter::read() const noexcept
{
    Reading reading;

    if (piecesFilled > 0)
    {
        Sums sum;

        for (int i = 0; i < piecesFilled; ++i)
        {
            const auto& p = pieces[static_cast<size_t> (i)];
            sum.a += p.a;
            sum.b += p.b;
            sum.c += p.c;
        }

        const auto samples = static_cast<double> (piecesFilled) * static_cast<double> (pieceLength);

        if (sum.a / samples >= silencePower && sum.b / samples >= silencePower)
        {
            reading.hasCorrelation = true;
            reading.correlation = static_cast<float> (std::clamp (sum.c / std::sqrt (sum.a * sum.b), -1.0, 1.0));
        }
    }

    if (quartersFilled > 0)
    {
        double whole = 0.0;

        for (int i = 0; i < quartersFilled; ++i)
            whole += quarterWholes[static_cast<size_t> (i)];

        const auto samples = static_cast<double> (quartersFilled) * static_cast<double> (quarterLength);

        if (whole / samples >= silencePower)
        {
            const auto bandFloor = whole * std::pow (10.0, -bandFloorDb / 10.0);

            for (size_t b = 0; b < static_cast<size_t> (numBands); ++b)
            {
                double mid = 0.0, side = 0.0;

                for (int i = 0; i < quartersFilled; ++i)
                {
                    mid += quarters[static_cast<size_t> (i)][b].a;
                    side += quarters[static_cast<size_t> (i)][b].b;
                }

                if (mid + side < bandFloor)
                    continue;

                // A band that is all side reads as far over the scale as one with none reads under it.
                const auto db = side <= 0.0 ? static_cast<double> (noSideDb)
                              : mid <= 0.0 ? -static_cast<double> (noSideDb)
                                           : 10.0 * std::log10 (side / mid);

                reading.hasWidth[b] = true;
                reading.widthDb[b] = static_cast<float> (std::clamp (db, static_cast<double> (noSideDb), -static_cast<double> (noSideDb)));
            }
        }
    }

    return reading;
}

} // namespace proref::dsp
