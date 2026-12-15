#include "Loudness.h"

#include <algorithm>
#include <cmath>

namespace proref::dsp
{
namespace
{
    constexpr double pi = 3.14159265358979323846;
    constexpr double absoluteGate = -70.0;

    double besselI0 (double x) noexcept
    {
        // The power series; it converges quickly for the arguments a Kaiser window uses.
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

    double mean (const double* values, int count) noexcept
    {
        double sum = 0.0;

        for (int i = 0; i < count; ++i)
            sum += values[i];

        return sum / static_cast<double> (count);
    }
}

int subBlockLength (double sampleRate) noexcept
{
    return std::max (1, static_cast<int> (std::lround (sampleRate / subBlocksPerSecond)));
}

KWeighting designKWeighting (double sampleRate) noexcept
{
    KWeighting k;

    {
        // The shelf: +4 dB above about 1.7 kHz.
        const auto f0 = 1681.974450955533;
        const auto gainDb = 3.999843853973347;
        const auto q = 0.7071752369554196;

        const auto w = std::tan (pi * f0 / sampleRate);
        const auto vh = std::pow (10.0, gainDb / 20.0);
        const auto vb = std::pow (vh, 0.4996667741545416);
        const auto a0 = 1.0 + w / q + w * w;

        k.shelf.b0 = (vh + vb * w / q + w * w) / a0;
        k.shelf.b1 = 2.0 * (w * w - vh) / a0;
        k.shelf.b2 = (vh - vb * w / q + w * w) / a0;
        k.shelf.a1 = 2.0 * (w * w - 1.0) / a0;
        k.shelf.a2 = (1.0 - w / q + w * w) / a0;
    }

    {
        // The high-pass at about 38 Hz. Its numerator is 1, -2, 1 at every rate, as published.
        const auto f0 = 38.13547087602444;
        const auto q = 0.5003270373238773;

        const auto w = std::tan (pi * f0 / sampleRate);
        const auto a0 = 1.0 + w / q + w * w;

        k.highPass.b0 = 1.0;
        k.highPass.b1 = -2.0;
        k.highPass.b2 = 1.0;
        k.highPass.a1 = 2.0 * (w * w - 1.0) / a0;
        k.highPass.a2 = (1.0 - w / q + w * w) / a0;
    }

    return k;
}

double energyToLufs (double energy) noexcept
{
    return energy > 0.0 ? -0.691 + 10.0 * std::log10 (energy) : minusInfinity;
}

double lufsToEnergy (double lufs) noexcept
{
    return std::pow (10.0, (lufs + 0.691) / 10.0);
}

double gainToDb (double gain) noexcept
{
    return gain > 0.0 ? 20.0 * std::log10 (gain) : minusInfinity;
}

//==============================================================================
void KWeightingFilter::prepare (double sampleRate) noexcept
{
    k = designKWeighting (sampleRate);
    reset();
}

void KWeightingFilter::reset() noexcept
{
    channels = {};
}

double KWeightingFilter::sumOfSquares (const float* left, const float* right, int numSamples) noexcept
{
    const float* inputs[2] = { left, right };
    double total = 0.0;

    for (int c = 0; c < 2; ++c)
    {
        auto state = channels[static_cast<size_t> (c)];
        const auto* in = inputs[c];
        double sum = 0.0;

        for (int i = 0; i < numSamples; ++i)
        {
            // Transposed direct form II, twice.
            const auto x = static_cast<double> (in[i]);
            const auto v = k.shelf.b0 * x + state.s1;
            state.s1 = k.shelf.b1 * x - k.shelf.a1 * v + state.s2;
            state.s2 = k.shelf.b2 * x - k.shelf.a2 * v;

            const auto y = k.highPass.b0 * v + state.h1;
            state.h1 = k.highPass.b1 * v - k.highPass.a1 * y + state.h2;
            state.h2 = k.highPass.b2 * v - k.highPass.a2 * y;

            sum += y * y;
        }

        // A NaN or an infinity in the input must not stay in the filter for ever.
        if (! std::isfinite (sum) || ! std::isfinite (state.s1 + state.s2 + state.h1 + state.h2))
        {
            state = {};
            sum = 0.0;
        }

        // Denormals: the states of a silent filter are flushed rather than left to decay through them.
        if (std::abs (state.s1) < 1.0e-30) state.s1 = 0.0;
        if (std::abs (state.s2) < 1.0e-30) state.s2 = 0.0;
        if (std::abs (state.h1) < 1.0e-30) state.h1 = 0.0;
        if (std::abs (state.h2) < 1.0e-30) state.h2 = 0.0;

        channels[static_cast<size_t> (c)] = state;
        total += sum;
    }

    return total;
}

//==============================================================================
void TruePeakDetector::prepare (double sampleRate)
{
    factor = sampleRate < 88000.0 ? 4 : (sampleRate < 176000.0 ? 2 : 1);
    phases.assign (static_cast<size_t> ((factor - 1) * tapsPerPhase), 0.0f);

    // Each row interpolates the signal at one of the points between two samples: a sinc under a
    // Kaiser window, made to pass DC exactly.
    constexpr double beta = 9.0;
    const auto half = tapsPerPhase / 2;

    for (int p = 1; p < factor; ++p)
    {
        const auto fraction = static_cast<double> (p) / factor;
        double row[tapsPerPhase];
        double sum = 0.0;

        for (int t = 0; t < tapsPerPhase; ++t)
        {
            const auto x = static_cast<double> (t - half) + fraction;       // from -half + fraction to half - 1 + fraction
            const auto position = x / static_cast<double> (half);
            const auto window = std::abs (position) < 1.0 ? besselI0 (beta * std::sqrt (1.0 - position * position)) / besselI0 (beta) : 0.0;
            const auto sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (pi * x) / (pi * x);
            row[t] = sinc * window;
            sum += row[t];
        }

        for (int t = 0; t < tapsPerPhase; ++t)
            phases[static_cast<size_t> ((p - 1) * tapsPerPhase + t)] = static_cast<float> (row[t] / sum);
    }

    reset();
}

void TruePeakDetector::reset() noexcept
{
    for (auto& h : history)
        h.fill (0.0f);

    writeIndex = 0;
}

float TruePeakDetector::process (const float* left, const float* right, int numSamples) noexcept
{
    const float* inputs[2] = { left, right };
    float peak = 0.0f;

    if (factor == 1)
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < numSamples; ++i)
                peak = std::max (peak, std::abs (inputs[c][i]));

        return std::isfinite (peak) ? peak : 0.0f;
    }

    // The history is written twice, tapsPerPhase apart, so that the newest tapsPerPhase samples are
    // always one unbroken run: history[w + 1 .. w + tapsPerPhase], oldest first.
    auto w = writeIndex;

    for (int i = 0; i < numSamples; ++i)
    {
        for (int c = 0; c < 2; ++c)
        {
            auto& h = history[static_cast<size_t> (c)];
            const auto x = inputs[c][i];
            h[static_cast<size_t> (w)] = x;
            h[static_cast<size_t> (w + tapsPerPhase)] = x;

            peak = std::max (peak, std::abs (x));

            // Row t multiplies the sample t places after the oldest: the point interpolated lies
            // between the two samples in the middle of the run.
            const auto* run = h.data() + w + 1;

            for (int p = 0; p < factor - 1; ++p)
            {
                const auto* row = phases.data() + p * tapsPerPhase;
                float y = 0.0f;

                for (int t = 0; t < tapsPerPhase; ++t)
                    y += row[t] * run[t];

                peak = std::max (peak, std::abs (y));
            }
        }

        w = (w + 1) % tapsPerPhase;
    }

    writeIndex = w;

    if (! std::isfinite (peak))
    {
        reset();
        return 0.0f;
    }

    return peak;
}

//==============================================================================
double integratedLoudness (const double* e, int count) noexcept
{
    if (count < subBlocksPerMomentary)
        return minusInfinity;

    const auto absolute = lufsToEnergy (absoluteGate);

    // First pass: the mean of the blocks over the absolute gate sets the relative gate.
    double sum = 0.0;
    int passed = 0;

    for (int start = 0; start + subBlocksPerMomentary <= count; start += subBlocksPerGateStep)
    {
        const auto block = mean (e + start, subBlocksPerMomentary);

        if (block >= absolute)
        {
            sum += block;
            ++passed;
        }
    }

    if (passed == 0)
        return minusInfinity;

    const auto relative = (sum / passed) * 0.1;      // 10 LU under
    sum = 0.0;
    passed = 0;

    for (int start = 0; start + subBlocksPerMomentary <= count; start += subBlocksPerGateStep)
    {
        const auto block = mean (e + start, subBlocksPerMomentary);

        if (block >= absolute && block >= relative)
        {
            sum += block;
            ++passed;
        }
    }

    return passed > 0 ? energyToLufs (sum / passed) : minusInfinity;
}

double loudnessRange (const double* e, int count)
{
    if (count < subBlocksPerShortTerm)
        return 0.0;

    const auto absolute = lufsToEnergy (absoluteGate);
    std::vector<double> values;
    values.reserve (static_cast<size_t> ((count - subBlocksPerShortTerm) / subBlocksPerGateStep + 1));

    // A running sum over the three seconds, so that a long file costs no more than its length.
    double window = 0.0;

    for (int i = 0; i < subBlocksPerShortTerm; ++i)
        window += e[i];

    for (int start = 0;; start += subBlocksPerGateStep)
    {
        const auto shortTerm = window / subBlocksPerShortTerm;

        if (shortTerm >= absolute)
            values.push_back (shortTerm);

        if (start + subBlocksPerGateStep + subBlocksPerShortTerm > count)
            break;

        for (int i = 0; i < subBlocksPerGateStep; ++i)
            window += e[start + subBlocksPerShortTerm + i] - e[start + i];

        window = std::max (window, 0.0);
    }

    if (values.empty())
        return 0.0;

    double sum = 0.0;

    for (const auto v : values)
        sum += v;

    const auto relative = (sum / static_cast<double> (values.size())) * 0.01;      // 20 LU under
    values.erase (std::remove_if (values.begin(), values.end(), [relative] (double v) { return v < relative; }), values.end());

    if (values.size() < 2)
        return 0.0;

    std::sort (values.begin(), values.end());

    const auto at = [&values] (double fraction)
    {
        const auto index = static_cast<size_t> (std::lround (fraction * static_cast<double> (values.size() - 1)));
        return energyToLufs (values[index]);
    };

    return at (0.95) - at (0.10);
}

//==============================================================================
LoudnessMeter::LoudnessMeter()
{
    prepare (48000.0);
}

void LoudnessMeter::prepare (double sampleRate)
{
    weighting.prepare (sampleRate);
    peaks.prepare (sampleRate);
    subLength = subBlockLength (sampleRate);
    reset();
}

void LoudnessMeter::reset() noexcept
{
    weighting.reset();
    peaks.reset();

    subFill = 0;
    subEnergy = 0.0;
    subPeak = 0.0f;
    subEnergies.fill (0.0);
    subPeaks.fill (0.0f);
    subIndex = 0;
    subCount = 0;

    recent.fill (0.0);
    recentIndex = 0;
    recentFill = 0;

    resetIntegrated();
}

void LoudnessMeter::resetIntegrated() noexcept
{
    gateEnergy.fill (0.0);
    gateCount.fill (0);
    rangeEnergy.fill (0.0);
    rangeCount.fill (0);
    peakMax = 0.0f;
    sinceReset = 0;
}

int LoudnessMeter::binFor (double lufs) noexcept
{
    return std::clamp (static_cast<int> (std::floor ((lufs - absoluteGate) * 10.0)), 0, histogramBins - 1);
}

double LoudnessMeter::lufsOfBin (int bin) noexcept
{
    return absoluteGate + (static_cast<double> (bin) + 0.5) * 0.1;
}

void LoudnessMeter::process (const float* left, const float* right, int numSamples) noexcept
{
    int done = 0;

    while (done < numSamples)
    {
        const auto count = std::min (numSamples - done, subLength - subFill);

        subEnergy += weighting.sumOfSquares (left + done, right + done, count);
        subPeak = std::max (subPeak, peaks.process (left + done, right + done, count));
        subFill += count;
        done += count;

        if (subFill >= subLength)
            finishSubBlock();
    }
}

void LoudnessMeter::finishSubBlock() noexcept
{
    subEnergies[static_cast<size_t> (subIndex)] = subEnergy / static_cast<double> (subLength);
    subPeaks[static_cast<size_t> (subIndex)] = subPeak;
    subIndex = (subIndex + 1) % subBlocksPerShortTerm;
    ++subCount;
    sinceReset = std::min (sinceReset + 1, subBlocksPerShortTerm);

    peakMax = std::max (peakMax, subPeak);
    subEnergy = 0.0;
    subPeak = 0.0f;
    subFill = 0;

    if (subCount % subBlocksPerGateStep != 0)
        return;

    const auto meanOfLast = [this] (int blocks)
    {
        double sum = 0.0;

        for (int i = 1; i <= blocks; ++i)
            sum += subEnergies[static_cast<size_t> ((subIndex - i + subBlocksPerShortTerm) % subBlocksPerShortTerm)];

        return sum / blocks;
    };

    // What is gathered since the last reset is made of audio since then only: a block that still
    // holds some from before is left out.
    if (sinceReset >= subBlocksPerMomentary)
    {
        const auto energy = meanOfLast (subBlocksPerMomentary);
        const auto lufs = energyToLufs (energy);

        if (lufs >= absoluteGate)
        {
            const auto bin = static_cast<size_t> (binFor (lufs));
            gateEnergy[bin] += energy;
            ++gateCount[bin];

            recent[static_cast<size_t> (recentIndex)] = energy;
            recentIndex = (recentIndex + 1) % recentBlocks;
            recentFill = std::min (recentFill + 1, recentBlocks);
        }
    }

    if (sinceReset >= subBlocksPerShortTerm)
    {
        const auto energy = meanOfLast (subBlocksPerShortTerm);
        const auto lufs = energyToLufs (energy);

        if (lufs >= absoluteGate)
        {
            const auto bin = static_cast<size_t> (binFor (lufs));
            rangeEnergy[bin] += energy;
            ++rangeCount[bin];
        }
    }
}

LoudnessReadings LoudnessMeter::read() const noexcept
{
    LoudnessReadings r;

    const auto meanOfLast = [this] (int blocks)
    {
        double sum = 0.0;

        for (int i = 1; i <= blocks; ++i)
            sum += subEnergies[static_cast<size_t> ((subIndex - i + subBlocksPerShortTerm) % subBlocksPerShortTerm)];

        return sum / blocks;
    };

    if (subCount >= subBlocksPerMomentary)
        r.momentary = energyToLufs (meanOfLast (subBlocksPerMomentary));

    if (subCount >= subBlocksPerShortTerm)
    {
        r.shortTerm = energyToLufs (meanOfLast (subBlocksPerShortTerm));

        float peak = 0.0f;

        for (const auto p : subPeaks)
            peak = std::max (peak, p);

        if (peak > 0.0f && std::isfinite (r.shortTerm))
            r.peakToShortTerm = gainToDb (peak) - r.shortTerm;
    }

    r.truePeak = gainToDb (peakMax);

    // Integrated: every block in the histogram passed the absolute gate; the relative gate is
    // 10 LU under their mean, and is applied to whole bins of a tenth of a LU.
    {
        double sum = 0.0;
        std::uint64_t count = 0;

        for (int b = 0; b < histogramBins; ++b)
        {
            sum += gateEnergy[static_cast<size_t> (b)];
            count += gateCount[static_cast<size_t> (b)];
        }

        if (count > 0)
        {
            const auto relative = energyToLufs (sum / static_cast<double> (count)) - 10.0;
            sum = 0.0;
            count = 0;

            for (int b = std::max (0, static_cast<int> (std::ceil ((relative - absoluteGate) * 10.0 - 1.0e-9))); b < histogramBins; ++b)
            {
                sum += gateEnergy[static_cast<size_t> (b)];
                count += gateCount[static_cast<size_t> (b)];
            }

            if (count > 0)
                r.integrated = energyToLufs (sum / static_cast<double> (count));
        }
    }

    // Range: the same with a gate 20 LU down, then the 10th and 95th percentiles of what is left.
    {
        double sum = 0.0;
        std::uint64_t count = 0;

        for (int b = 0; b < histogramBins; ++b)
        {
            sum += rangeEnergy[static_cast<size_t> (b)];
            count += rangeCount[static_cast<size_t> (b)];
        }

        if (count > 1)
        {
            const auto relative = energyToLufs (sum / static_cast<double> (count)) - 20.0;
            const auto first = std::max (0, static_cast<int> (std::ceil ((relative - absoluteGate) * 10.0 - 1.0e-9)));
            count = 0;

            for (int b = first; b < histogramBins; ++b)
                count += rangeCount[static_cast<size_t> (b)];

            if (count > 1)
            {
                const auto percentile = [this, first, count] (double fraction)
                {
                    const auto target = static_cast<std::uint64_t> (std::llround (fraction * static_cast<double> (count - 1)));
                    std::uint64_t seen = 0;

                    for (int b = first; b < histogramBins; ++b)
                    {
                        seen += rangeCount[static_cast<size_t> (b)];

                        if (seen > target)
                            return lufsOfBin (b);
                    }

                    return lufsOfBin (histogramBins - 1);
                };

                r.range = std::max (0.0, percentile (0.95) - percentile (0.10));
            }
        }
    }

    // Recent: the same two gates over the last half minute of blocks that were not silence.
    if (recentFill >= 5)
    {
        double sum = 0.0;

        for (int i = 0; i < recentFill; ++i)
            sum += recent[static_cast<size_t> (i)];

        const auto relative = (sum / recentFill) * 0.1;
        int count = 0;
        sum = 0.0;

        for (int i = 0; i < recentFill; ++i)
        {
            if (recent[static_cast<size_t> (i)] >= relative)
            {
                sum += recent[static_cast<size_t> (i)];
                ++count;
            }
        }

        if (count > 0)
            r.recent = energyToLufs (sum / count);
    }

    return r;
}

} // namespace proref::dsp
