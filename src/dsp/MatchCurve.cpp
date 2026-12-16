#include "MatchCurve.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace proref::dsp
{
namespace
{
    constexpr double pi = 3.14159265358979323846;

    double pointsPerOctave() noexcept
    {
        return (gridPoints - 1) / std::log2 (spectrumMaxHz / spectrumMinHz);
    }

    /** 0 at or below `from`, 1 at or above `to`, a raised cosine between; on a log frequency axis. */
    double riseBetween (double frequency, double from, double to) noexcept
    {
        if (frequency <= from)
            return 0.0;

        if (frequency >= to)
            return 1.0;

        const auto x = std::log (frequency / from) / std::log (to / from);
        return 0.5 - 0.5 * std::cos (pi * x);
    }

    float peakDb (const GridCurve& db) noexcept
    {
        return *std::max_element (db.begin(), db.end());
    }
}

GridCurve smoothedCurve (const GridCurve& curve, double widthOctaves)
{
    // A raised cosine as wide as the band from end to end, so half as wide at half height.
    const auto halfWidth = std::max (1.0, 0.5 * widthOctaves * pointsPerOctave());
    const auto reach = static_cast<int> (std::ceil (halfWidth));
    std::vector<double> weights (static_cast<size_t> (reach + 1));

    for (int k = 0; k <= reach; ++k)
        weights[static_cast<size_t> (k)] = k < halfWidth ? 0.5 + 0.5 * std::cos (pi * k / halfWidth) : 0.0;

    GridCurve result {};

    for (int i = 0; i < gridPoints; ++i)
    {
        double sum = 0.0, total = 0.0;

        // Beyond the ends the curve is taken to carry on level, so that an end is not pulled
        // towards its neighbours.
        for (int k = -reach; k <= reach; ++k)
        {
            const auto w = weights[static_cast<size_t> (std::abs (k))];
            sum += w * static_cast<double> (curve[static_cast<size_t> (std::clamp (i + k, 0, gridPoints - 1))]);
            total += w;
        }

        result[static_cast<size_t> (i)] = static_cast<float> (sum / total);
    }

    return result;
}

GridCurve scaledCurve (const GridCurve& curve, float amount)
{
    GridCurve result {};

    for (int i = 0; i < gridPoints; ++i)
        result[static_cast<size_t> (i)] = curve[static_cast<size_t> (i)] * amount;

    return result;
}

float curveAt (const GridCurve& curve, double frequency) noexcept
{
    const auto x = std::clamp (gridPosition (std::clamp (frequency, spectrumMinHz, spectrumMaxHz)), 0.0, static_cast<double> (gridPoints - 1));
    const auto i = std::min (static_cast<int> (x), gridPoints - 2);
    const auto t = static_cast<float> (x - i);

    const auto at = [&] (int index) { return curve[static_cast<size_t> (std::clamp (index, 0, gridPoints - 1))]; };
    const auto p0 = at (i - 1), p1 = at (i), p2 = at (i + 1), p3 = at (i + 2);

    // Catmull-Rom: through the points, with a slope that follows the neighbours.
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

MatchCurve solveMatch (const GridSpectrum& mine, const GridSpectrum& reference, const MatchSettings& settings)
{
    MatchCurve result;

    const auto width = std::clamp (settings.smoothOctaves, smoothWidths.front(), smoothWidths.back());

    // The same estimator both sides: the mean power in a band as wide as the Smooth control says.
    const auto mineBands = smoothed (mine, 1.0 / width);
    const auto referenceBands = smoothed (reference, 1.0 / width);

    GridCurve mineDb {}, referenceDb {};

    for (int i = 0; i < gridPoints; ++i)
    {
        mineDb[static_cast<size_t> (i)] = powerToDb (mineBands[static_cast<size_t> (i)]);
        referenceDb[static_cast<size_t> (i)] = powerToDb (referenceBands[static_cast<size_t> (i)]);
    }

    const auto minePeak = peakDb (mineDb);
    const auto referencePeak = peakDb (referenceDb);

    if (minePeak < -150.0f || referencePeak < -150.0f)
        return result;      // one of them is silence

    // 1. The difference, where both have something to compare.
    std::array<bool, gridPoints> counts {};
    GridCurve difference {};
    int first = -1, last = -1;

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto index = static_cast<size_t> (i);
        counts[index] = mineDb[index] > minePeak - matchValidRangeDb && referenceDb[index] > referencePeak - matchValidRangeDb;

        if (counts[index])
        {
            difference[index] = referenceDb[index] - mineDb[index];
            first = first < 0 ? i : first;
            last = i;
        }
    }

    if (first < 0)
        return result;

    // Where there is nothing to compare, the curve carries on from the nearest place there is:
    // level beyond the ends, a straight line across a gap.
    for (int i = 0; i < first; ++i)
        difference[static_cast<size_t> (i)] = difference[static_cast<size_t> (first)];

    for (int i = last + 1; i < gridPoints; ++i)
        difference[static_cast<size_t> (i)] = difference[static_cast<size_t> (last)];

    for (int i = first + 1; i < last; ++i)
    {
        if (counts[static_cast<size_t> (i)])
            continue;

        auto end = i;

        while (! counts[static_cast<size_t> (end)])
            ++end;

        const auto a = difference[static_cast<size_t> (i - 1)];
        const auto b = difference[static_cast<size_t> (end)];

        for (int j = i; j < end; ++j)
            difference[static_cast<size_t> (j)] = a + (b - a) * static_cast<float> (j - i + 1) / static_cast<float> (end - i + 1);

        i = end;
    }

    // 2. Loudness is not tone: take out the middle difference between 100 Hz and 10 kHz.
    std::vector<float> middle;

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto f = gridFrequency (i);

        if (counts[static_cast<size_t> (i)] && f >= 100.0 && f <= 10000.0)
            middle.push_back (difference[static_cast<size_t> (i)]);
    }

    if (middle.empty())
        for (int i = first; i <= last; ++i)
            if (counts[static_cast<size_t> (i)])
                middle.push_back (difference[static_cast<size_t> (i)]);

    std::sort (middle.begin(), middle.end());
    const auto half = middle.size() / 2;
    result.offsetDb = middle.size() % 2 == 1 ? middle[half] : 0.5f * (middle[half - 1] + middle[half]);

    for (auto& d : difference)
        d -= result.offsetDb;

    // 3. Smooth, so that the curve is a tone control and not a comb.
    auto curve = smoothedCurve (difference, width);

    // 4. The action region: outside it the curve fades to nothing within a third of an octave.
    const auto low = std::clamp (settings.lowHz, spectrumMinHz, spectrumMaxHz);
    const auto high = std::clamp (settings.highHz, low, spectrumMaxHz);
    const auto skirt = std::pow (2.0, 1.0 / 3.0);

    // 5. Safety: no further than the limit; boosts fade out at the very bottom and top, and
    //    where my signal is nearly down at its own floor, where a boost would only raise noise.
    const auto floorDb = minePeak - matchValidRangeDb;

    for (int i = 0; i < gridPoints; ++i)
    {
        const auto index = static_cast<size_t> (i);
        const auto f = gridFrequency (i);
        auto value = static_cast<double> (curve[index]);

        if (low > spectrumMinHz)
            value *= riseBetween (f, low / skirt, low);

        if (high < spectrumMaxHz)
            value *= 1.0 - riseBetween (f, high, high * skirt);

        value = std::clamp (value, static_cast<double> (-matchCurveLimitDb), static_cast<double> (matchCurveLimitDb));

        if (value > 0.0)
        {
            value *= riseBetween (f, 20.0, 30.0);
            value *= 1.0 - riseBetween (f, 16000.0, 20000.0);
            value *= std::clamp ((static_cast<double> (mineDb[index]) - (floorDb + 10.0)) / 10.0, 0.0, 1.0);
        }

        result.db[index] = static_cast<float> (value);
    }

    result.valid = true;
    return result;
}

} // namespace proref::dsp
