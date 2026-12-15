#include "ReferenceAudio.h"

#include <algorithm>
#include <cmath>

namespace proref::reference
{

ReferenceAudio::Ptr ReferenceAudio::create (juce::AudioBuffer<float> source, double rate, const std::function<bool()>& shouldStop)
{
    jassert (source.getNumChannels() == 2);

    Ptr result (new ReferenceAudio());
    result->audio = std::move (source);
    result->sampleRate = rate;

    const auto numSamples = result->audio.getNumSamples();
    const auto* left = result->audio.getReadPointer (0);
    const auto* right = result->audio.getReadPointer (1);
    const auto stop = [&shouldStop] { return shouldStop != nullptr && shouldStop(); };

    // Loudness and true peak, a thirtieth of a second at a time.
    {
        dsp::KWeightingFilter weighting;
        dsp::TruePeakDetector peaks;
        weighting.prepare (rate);
        peaks.prepare (rate);

        const auto length = dsp::subBlockLength (rate);
        const auto count = numSamples / length;
        result->subEnergies.resize (static_cast<size_t> (count));
        result->subPeaks.resize (static_cast<size_t> (count));

        for (int i = 0; i < count; ++i)
        {
            if ((i & 0xff) == 0 && stop())
                return nullptr;

            result->subEnergies[static_cast<size_t> (i)] = weighting.sumOfSquares (left + i * length, right + i * length, length) / length;
            result->subPeaks[static_cast<size_t> (i)] = peaks.process (left + i * length, right + i * length, length);
        }
    }

    // The long-term spectrum, gathered by the quarter second. A frame belongs to the quarter
    // second its middle falls in.
    {
        dsp::LongTermFramer framer;
        framer.prepare (rate);

        const auto segments = std::max (1, static_cast<int> (std::ceil (result->getDuration() / segmentSeconds)));
        result->segmentSums.assign (static_cast<size_t> (segments) * dsp::gridPoints, 0.0f);
        result->segmentFrames.assign (static_cast<size_t> (segments), 0);

        std::int64_t frameStart = 0;
        const auto chunk = 1 << 16;

        for (int start = 0; start < numSamples; start += chunk)
        {
            if (stop())
                return nullptr;

            framer.process (left + start, right + start, std::min (chunk, numSamples - start),
                            [&] (const dsp::GridSpectrum& frame, bool silent)
                            {
                                const auto middle = static_cast<double> (frameStart + framer.frameLength() / 2) / rate;
                                frameStart += framer.hopLength();

                                if (silent)
                                    return;

                                const auto segment = std::min (segments - 1, static_cast<int> (middle / segmentSeconds));
                                auto* sums = result->segmentSums.data() + static_cast<size_t> (segment) * dsp::gridPoints;

                                for (int i = 0; i < dsp::gridPoints; ++i)
                                    sums[i] += frame[static_cast<size_t> (i)];

                                ++result->segmentFrames[static_cast<size_t> (segment)];
                            });
        }
    }

    // The waveform.
    {
        auto& o = result->overview;
        o.minimum.assign (Overview::columns, 0.0f);
        o.maximum.assign (Overview::columns, 0.0f);

        for (int column = 0; column < Overview::columns; ++column)
        {
            const auto from = static_cast<int> (static_cast<std::int64_t> (numSamples) * column / Overview::columns);
            const auto to = std::max (from + 1, static_cast<int> (static_cast<std::int64_t> (numSamples) * (column + 1) / Overview::columns));
            const auto length = std::min (to, numSamples) - from;

            if (length <= 0)
                continue;

            const auto l = juce::FloatVectorOperations::findMinAndMax (left + from, length);
            const auto r = juce::FloatVectorOperations::findMinAndMax (right + from, length);
            o.minimum[static_cast<size_t> (column)] = juce::jlimit (-1.0f, 0.0f, std::min (l.getStart(), r.getStart()));
            o.maximum[static_cast<size_t> (column)] = juce::jlimit (0.0f, 1.0f, std::max (l.getEnd(), r.getEnd()));
        }
    }

    return result;
}

Region ReferenceAudio::clamp (Region region) const noexcept
{
    const auto duration = getDuration();

    if (! std::isfinite (region.start) || ! std::isfinite (region.end))
        region = {};

    auto start = juce::jlimit (0.0, duration, region.start);
    auto end = region.end <= 0.0 ? duration : juce::jlimit (0.0, duration, region.end);

    if (end < start)
        std::swap (start, end);

    const auto minimum = std::min (minimumRegionSeconds, duration);

    if (end - start < minimum)
    {
        // Keep the start where it was put if there is room after it; otherwise make room before the end.
        end = std::min (duration, start + minimum);
        start = std::max (0.0, end - minimum);
    }

    return { start, end };
}

std::pair<int, int> ReferenceAudio::samplesOf (Region region) const noexcept
{
    const auto clamped = clamp (region);
    const auto first = juce::jlimit (0, getNumSamples(), static_cast<int> (std::lround (clamped.start * sampleRate)));
    const auto last = juce::jlimit (first, getNumSamples(), static_cast<int> (std::lround (clamped.end * sampleRate)));
    return { first, last };
}

Profile ReferenceAudio::profile (Region region) const
{
    const auto clamped = clamp (region);
    Profile p;
    p.seconds = clamped.end - clamped.start;

    // Loudness, range and peak from the sub-blocks that lie in the region.
    {
        const auto total = static_cast<int> (subEnergies.size());
        const auto first = juce::jlimit (0, total, static_cast<int> (std::ceil (clamped.start * dsp::subBlocksPerSecond - 1.0e-6)));
        const auto last = juce::jlimit (first, total, static_cast<int> (std::floor (clamped.end * dsp::subBlocksPerSecond + 1.0e-6)));

        p.integrated = dsp::integratedLoudness (subEnergies.data() + first, last - first);
        p.range = dsp::loudnessRange (subEnergies.data() + first, last - first);

        float peak = 0.0f;

        for (int i = first; i < last; ++i)
            peak = std::max (peak, subPeaks[static_cast<size_t> (i)]);

        p.truePeak = dsp::gainToDb (peak);
    }

    // The spectrum from the quarter seconds that lie in the region (or the one it lies in).
    {
        const auto total = static_cast<int> (segmentFrames.size());
        auto first = juce::jlimit (0, total - 1, static_cast<int> (std::ceil (clamped.start / segmentSeconds - 1.0e-6)));
        auto last = juce::jlimit (0, total, static_cast<int> (std::floor (clamped.end / segmentSeconds + 1.0e-6)));

        if (last <= first)
        {
            first = juce::jlimit (0, total - 1, static_cast<int> (clamped.start / segmentSeconds));
            last = first + 1;
        }

        std::array<double, dsp::gridPoints> sum {};
        int frames = 0;
        std::vector<int> used;

        for (int s = first; s < last; ++s)
        {
            const auto count = segmentFrames[static_cast<size_t> (s)];

            if (count == 0)
                continue;

            const auto* sums = segmentSums.data() + static_cast<size_t> (s) * dsp::gridPoints;

            for (int i = 0; i < dsp::gridPoints; ++i)
                sum[static_cast<size_t> (i)] += sums[i];

            frames += count;
            used.push_back (s);
        }

        if (frames > 0)
        {
            for (int i = 0; i < dsp::gridPoints; ++i)
                p.mean[static_cast<size_t> (i)] = static_cast<float> (sum[static_cast<size_t> (i)] / frames);

            p.low = p.high = p.mean;

            // The spread over time, once there are two seconds or more to tell it from.
            if (used.size() >= 8)
            {
                std::vector<float> values (used.size());
                const auto lowIndex = static_cast<size_t> (std::lround (0.05 * static_cast<double> (used.size() - 1)));
                const auto highIndex = static_cast<size_t> (std::lround (0.95 * static_cast<double> (used.size() - 1)));

                for (int i = 0; i < dsp::gridPoints; ++i)
                {
                    for (size_t n = 0; n < used.size(); ++n)
                        values[n] = segmentSums[static_cast<size_t> (used[n]) * dsp::gridPoints + static_cast<size_t> (i)]
                                  / static_cast<float> (segmentFrames[static_cast<size_t> (used[n])]);

                    std::nth_element (values.begin(), values.begin() + static_cast<std::ptrdiff_t> (lowIndex), values.end());
                    p.low[static_cast<size_t> (i)] = values[lowIndex];
                    std::nth_element (values.begin(), values.begin() + static_cast<std::ptrdiff_t> (highIndex), values.end());
                    p.high[static_cast<size_t> (i)] = values[highIndex];
                }
            }

            p.valid = true;
        }
    }

    return p;
}

Region ReferenceAudio::loudest (double seconds) const noexcept
{
    const auto total = static_cast<int> (subEnergies.size());
    const auto window = static_cast<int> (std::lround (seconds * dsp::subBlocksPerSecond));

    if (window <= 0 || total <= window)
        return clamp ({});

    double sum = 0.0;

    for (int i = 0; i < window; ++i)
        sum += subEnergies[static_cast<size_t> (i)];

    auto best = sum;
    int bestStart = 0;

    for (int start = 1; start + window <= total; ++start)
    {
        sum += subEnergies[static_cast<size_t> (start + window - 1)] - subEnergies[static_cast<size_t> (start - 1)];

        if (sum > best)
        {
            best = sum;
            bestStart = start;
        }
    }

    const auto start = static_cast<double> (bestStart) / dsp::subBlocksPerSecond;
    return clamp ({ start, start + seconds });
}

} // namespace proref::reference
