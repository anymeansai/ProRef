#include "BandSplit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace proref::dsp
{
namespace
{
    using Layout = BandLayout;

    constexpr double pi = 3.14159265358979323846;
    constexpr double kaiserBeta = 8.0;
    constexpr int numLowPasses = 3;
    constexpr int fftSize = 2 * Layout::block;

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

    int nextPowerOfTwo (int n) noexcept
    {
        int p = 1;

        while (p < n)
            p *= 2;

        return p;
    }

    /** A plain FFT in double precision, in place, of a power of two of points. For designing
        only: a low-pass's stop band lies further down than single precision can work out.
        `cosines` and `sines` are the first half of one turn of the circle in as many steps as
        there are points.
    */
    void transform (std::vector<double>& real, std::vector<double>& imaginary,
                    const std::vector<double>& cosines, const std::vector<double>& sines) noexcept
    {
        const auto size = real.size();

        // Into bit-reversed order.
        for (size_t i = 1, j = 0; i < size; ++i)
        {
            auto bit = size >> 1;

            for (; (j & bit) != 0; bit >>= 1)
                j ^= bit;

            j ^= bit;

            if (i < j)
            {
                std::swap (real[i], real[j]);
                std::swap (imaginary[i], imaginary[j]);
            }
        }

        // Pairs, then fours, and so on up to the whole.
        for (size_t length = 2; length <= size; length *= 2)
        {
            const auto half = length / 2;
            const auto step = size / length;

            for (size_t start = 0; start < size; start += length)
            {
                for (size_t k = 0; k < half; ++k)
                {
                    const auto c = cosines[k * step];
                    const auto s = sines[k * step];
                    const auto a = start + k;
                    const auto b = a + half;
                    const auto re = real[b] * c + imaginary[b] * s;
                    const auto im = imaginary[b] * c - real[b] * s;

                    real[b] = real[a] - re;
                    imaginary[b] = imaginary[a] - im;
                    real[a] += re;
                    imaginary[a] += im;
                }
            }
        }
    }

    enum class SectionKind
    {
        lowPass,
        highPass,
        allPass
    };

    /** One second-order section of the well-known cookbook forms, with the Q of a Butterworth
        filter: two low-passes or two high-passes in a row are then a Linkwitz-Riley filter, and
        the all-pass is exactly what such a low-pass and high-pass add up to.
    */
    BiquadCoefficients designSection (SectionKind kind, double frequency, double rate) noexcept
    {
        // A crossover has to lie under half the sample rate, whatever rate a host comes up with.
        const auto w = 2.0 * pi * std::min (frequency, 0.45 * rate) / rate;
        const auto alpha = std::sin (w) / std::sqrt (2.0);
        const auto a0 = 1.0 + alpha;

        // 1 - cos w and 1 + cos w, worked out so that neither loses its last digits when w is small.
        const auto oneLessCosine = 2.0 * std::sin (0.5 * w) * std::sin (0.5 * w);
        const auto onePlusCosine = 2.0 * std::cos (0.5 * w) * std::cos (0.5 * w);

        BiquadCoefficients c;
        c.a1 = -2.0 * std::cos (w) / a0;
        c.a2 = (1.0 - alpha) / a0;

        switch (kind)
        {
            case SectionKind::lowPass:
                c.b0 = 0.5 * oneLessCosine / a0;
                c.b1 = oneLessCosine / a0;
                c.b2 = c.b0;
                break;

            case SectionKind::highPass:
                c.b0 = 0.5 * onePlusCosine / a0;
                c.b1 = -onePlusCosine / a0;
                c.b2 = c.b0;
                break;

            case SectionKind::allPass:
                c.b0 = c.a2;
                c.b1 = c.a1;
                c.b2 = 1.0;
                break;
        }

        return c;
    }

    /** Under this, what a section of the tree remembers is nothing: six hundred decibels under
        full scale, the same line as the loudness meter's filters draw.
    */
    constexpr double restBelow = 1.0e-30;

    /** Every section of one channel of the tree, in turn. */
    template <typename Channel, typename Visit>
    void forEachSection (Channel& channel, Visit&& visit)
    {
        for (auto* pair : { &channel.middleLow, &channel.middleHigh, &channel.bottomLow,
                            &channel.bottomHigh, &channel.topLow, &channel.topHigh })
            for (auto& section : *pair)
                visit (section);

        visit (channel.turnOfTop);
        visit (channel.turnOfBottom);
    }
}

//==============================================================================
double BandLayout::edge (double hz, double crossover) noexcept
{
    if (hz <= 0.5 * crossover)
        return 1.0;

    if (hz >= 2.0 * crossover)
        return 0.0;

    // Half a cosine across the two octaves, on a logarithmic frequency axis.
    return 0.5 * (1.0 - std::sin (0.5 * pi * std::log2 (hz / crossover)));
}

std::array<double, BandLayout::numBands> BandLayout::firBands (double hz) noexcept
{
    const auto e1 = edge (hz, crossovers[0]);
    const auto e2 = edge (hz, crossovers[1]);
    const auto e3 = edge (hz, crossovers[2]);

    // As the split makes them: each low-pass less the one below it.
    return { e1, e2 - e1, e3 - e2, 1.0 - e3 };
}

std::array<double, BandLayout::numBands> BandLayout::treeBands (double hz) noexcept
{
    // What a Linkwitz-Riley low-pass of 24 dB an octave lets through; its high-pass lets through the rest.
    const auto low = [hz] (double crossover)
    {
        const auto ratio = hz / crossover;
        return 1.0 / (1.0 + ratio * ratio * ratio * ratio);
    };

    const auto low1 = low (crossovers[0]);
    const auto low2 = low (crossovers[1]);
    const auto low3 = low (crossovers[2]);

    return { low1 * low2, (1.0 - low1) * low2, low3 * (1.0 - low2), (1.0 - low3) * (1.0 - low2) };
}

//==============================================================================
void designBandKernels (double rate, std::array<std::vector<float>, 3>& kernels)
{
    const auto scale = rateScale (rate);
    const auto size = static_cast<size_t> (65536 * scale);          // the wanted response is laid out this finely
    const auto reach = Layout::block * scale - 1;                   // taps each side of the middle one
    const auto middle = Layout::block * (scale - 1) + reach;        // where the middle tap sits in a kernel
    const auto binHz = rate / static_cast<double> (size);

    std::vector<double> cosines (size / 2), sines (size / 2);

    for (size_t k = 0; k < size / 2; ++k)
    {
        const auto angle = 2.0 * pi * static_cast<double> (k) / static_cast<double> (size);
        cosines[k] = std::cos (angle);
        sines[k] = std::sin (angle);
    }

    // Half a Kaiser window: from its peak, on the middle tap, to its end on the last.
    std::vector<double> window (static_cast<size_t> (reach + 1));
    const auto norm = besselI0 (kaiserBeta);

    for (int n = 0; n <= reach; ++n)
    {
        const auto x = static_cast<double> (n) / static_cast<double> (reach);
        window[static_cast<size_t> (n)] = besselI0 (kaiserBeta * std::sqrt (std::max (0.0, 1.0 - x * x))) / norm;
    }

    std::vector<double> real (size), imaginary (size), half (static_cast<size_t> (reach + 1));

    for (size_t k = 0; k < kernels.size(); ++k)
    {
        // What the low-pass should let through at every bin, with no phase at all: its FIR is
        // symmetrical about time zero, and comes out of the FFT as real numbers.
        for (size_t bin = 0; bin <= size / 2; ++bin)
            real[bin] = Layout::edge (static_cast<double> (bin) * binHz, Layout::crossovers[k]);

        for (size_t bin = 1; bin < size / 2; ++bin)
            real[size - bin] = real[bin];

        std::fill (imaginary.begin(), imaginary.end(), 0.0);
        transform (real, imaginary, cosines, sines);

        // Cut to length under the window. Both halves are made from the one, so the FIR is the
        // same read backwards to the last bit: it changes no phase at all.
        double sum = 0.0;

        for (int n = 0; n <= reach; ++n)
        {
            const auto tap = real[static_cast<size_t> (n)] * window[static_cast<size_t> (n)];
            half[static_cast<size_t> (n)] = tap;
            sum += n == 0 ? tap : 2.0 * tap;
        }

        // The taps add up to one, so that what does not change at all (0 Hz) goes through the
        // low-pass exactly as it is. Zeros before them make up the latency; one after makes the
        // length a whole number of blocks.
        auto& kernel = kernels[k];
        kernel.assign (static_cast<size_t> (Layout::kernelLength (rate)), 0.0f);

        for (int n = 0; n <= reach; ++n)
        {
            const auto tap = static_cast<float> (half[static_cast<size_t> (n)] / sum);
            kernel[static_cast<size_t> (middle - n)] = tap;
            kernel[static_cast<size_t> (middle + n)] = tap;
        }
    }
}

//==============================================================================
FirBandSplit::FirBandSplit()
    : fft (fftSize), sum (static_cast<size_t> (fftSize)), time (static_cast<size_t> (fftSize))
{
}

void FirBandSplit::prepare (double sampleRate)
{
    // The low-passes of a rate are always the same: a host that prepares again and again at
    // one rate does not have them designed again and again.
    if (parts != 0 && ! (sampleRate < preparedRate || sampleRate > preparedRate))
    {
        reset();
        return;
    }

    preparedRate = sampleRate;
    latency = Layout::latency (sampleRate);
    parts = Layout::kernelLength (sampleRate) / Layout::block;
    firstPart = rateScale (sampleRate) - 1;

    std::array<std::vector<float>, numLowPasses> kernels;
    designBandKernels (sampleRate, kernels);

    // Each part that is not all zeros: its taps, then as many zeros, as a spectrum; scaled now
    // for the FFT's way back.
    const auto liveParts = parts - firstPart;
    const auto scaleBack = 1.0f / static_cast<float> (fftSize);
    AlignedFloats part (static_cast<size_t> (fftSize));

    for (size_t k = 0; k < spectra.size(); ++k)
    {
        spectra[k] = AlignedFloats (static_cast<size_t> (liveParts * fftSize));

        for (int p = 0; p < liveParts; ++p)
        {
            const auto* taps = kernels[k].data() + (firstPart + p) * Layout::block;
            part.clear();
            std::copy (taps, taps + Layout::block, part.data());

            auto* spectrum = spectra[k].data() + p * fftSize;
            fft.forwardRaw (part.data(), spectrum);

            for (int i = 0; i < fftSize; ++i)
                spectrum[i] *= scaleBack;
        }
    }

    const auto ringSize = nextPowerOfTwo (latency + Layout::block + 1);
    ringMask = ringSize - 1;

    for (auto& channel : channels)
    {
        channel.ring.assign (static_cast<size_t> (ringSize), 0.0f);
        channel.window = AlignedFloats (static_cast<size_t> (fftSize));
        channel.line = AlignedFloats (static_cast<size_t> (parts * fftSize));

        for (auto& p : channel.pending)
            p = AlignedFloats (static_cast<size_t> (Layout::block));
    }

    reset();
}

void FirBandSplit::reset() noexcept
{
    for (auto& channel : channels)
        std::fill (channel.ring.begin(), channel.ring.end(), 0.0f);

    writePosition = 0;
    forgetFilters();
}

void FirBandSplit::forgetFilters() noexcept
{
    for (auto& channel : channels)
    {
        channel.window.clear();
        channel.line.clear();

        for (auto& p : channel.pending)
            p.clear();
    }

    fill = 0;
    newest = 0;
    blank = true;
    stale = false;
}

void FirBandSplit::complete (Channel& channel) noexcept
{
    fft.forwardRaw (channel.window.data(), channel.line.data() + newest * fftSize);

    for (size_t k = 0; k < spectra.size(); ++k)
    {
        std::memset (sum.data(), 0, sizeof (float) * static_cast<size_t> (fftSize));

        // The newest window meets a low-pass's first part, the one before its second, and so
        // on. The first parts are all zeros at the higher rates (they are there to make up the
        // latency), so the windows that would meet them are passed over.
        auto slot = newest - firstPart;

        if (slot < 0)
            slot += parts;

        for (int part = 0; part < parts - firstPart; ++part)
        {
            fft.multiplyAdd (channel.line.data() + slot * fftSize, spectra[k].data() + part * fftSize, sum.data(), 1.0f);
            slot = slot == 0 ? parts - 1 : slot - 1;
        }

        fft.inverseRaw (sum.data(), time.data());
        std::copy (time.data() + Layout::block, time.data() + fftSize, channel.pending[k].data());
    }

    // The block just filled is the block before of the next window.
    std::copy (channel.window.data() + Layout::block, channel.window.data() + fftSize, channel.window.data());
}

void FirBandSplit::process (const float* left, const float* right, int numSamples,
                            float* delayedLeft, float* delayedRight, const BandBlock& bands) noexcept
{
    const float* const in[2] = { left, right };
    float* const delayed[2] = { delayedLeft, delayedRight };

    if (parts == 0)
    {
        // Not prepared: nothing is late and nothing is split.
        for (size_t c = 0; c < 2; ++c)
        {
            if (delayed[c] != nullptr)
                std::copy (in[c], in[c] + numSamples, delayed[c]);

            for (const auto& band : bands)
                std::fill (band[c], band[c] + numSamples, 0.0f);
        }

        return;
    }

    // Only the delay has been kept up: the filters start from silence.
    if (stale)
        forgetFilters();

    if (numSamples > 0)
        blank = false;

    int done = 0;

    while (done < numSamples)
    {
        const auto count = std::min (numSamples - done, Layout::block - fill);
        const auto from = writePosition - latency;

        for (size_t c = 0; c < 2; ++c)
        {
            auto& channel = channels[c];
            const auto* samples = in[c] + done;
            auto* window = channel.window.data() + Layout::block + fill;

            // The input goes everywhere it is needed before anything is written: the caller
            // may have asked for the delayed input in the buffer the input came in.
            for (int i = 0; i < count; ++i)
            {
                const auto x = samples[i];
                channel.ring[static_cast<size_t> ((writePosition + i) & ringMask)] = x;
                window[i] = cleanSample (x);
            }

            // The low-passes' share was worked out when the last block was completed.
            const auto* low1 = channel.pending[0].data() + fill;
            const auto* low2 = channel.pending[1].data() + fill;
            const auto* low3 = channel.pending[2].data() + fill;
            auto* band1 = bands[0][c] + done;
            auto* band2 = bands[1][c] + done;
            auto* band3 = bands[2][c] + done;
            auto* band4 = bands[3][c] + done;
            auto* dry = delayed[c] != nullptr ? delayed[c] + done : nullptr;

            for (int i = 0; i < count; ++i)
            {
                // Each band is one low-pass less the one below it, and the top band the input
                // itself less the last: whatever the low-passes do, the four add up to the input.
                const auto d = channel.ring[static_cast<size_t> ((from + i) & ringMask)];
                band1[i] = low1[i];
                band2[i] = low2[i] - low1[i];
                band3[i] = low3[i] - low2[i];
                band4[i] = cleanSample (d) - low3[i];

                if (dry != nullptr)
                    dry[i] = d;
            }
        }

        writePosition = (writePosition + count) & ringMask;
        fill += count;
        done += count;

        if (fill == Layout::block)
        {
            newest = newest + 1 == parts ? 0 : newest + 1;

            for (auto& channel : channels)
                complete (channel);

            fill = 0;
        }
    }
}

void FirBandSplit::processDelayOnly (const float* left, const float* right, int numSamples,
                                     float* delayedLeft, float* delayedRight) noexcept
{
    const float* const in[2] = { left, right };
    float* const delayed[2] = { delayedLeft, delayedRight };

    if (parts == 0)
    {
        for (size_t c = 0; c < 2; ++c)
            if (delayed[c] != nullptr)
                std::copy (in[c], in[c] + numSamples, delayed[c]);

        return;
    }

    stale = ! blank;

    for (size_t c = 0; c < 2; ++c)
    {
        auto& ring = channels[c].ring;
        const auto* samples = in[c];
        auto* dry = delayed[c];

        for (int i = 0; i < numSamples; ++i)
        {
            const auto x = samples[i];
            ring[static_cast<size_t> ((writePosition + i) & ringMask)] = x;

            if (dry != nullptr)
                dry[i] = ring[static_cast<size_t> ((writePosition + i - latency) & ringMask)];
        }
    }

    writePosition = (writePosition + numSamples) & ringMask;
}

//==============================================================================
void TreeBandSplit::prepare (double sampleRate)
{
    const auto section = [sampleRate] (SectionKind kind, size_t crossover)
    {
        return designSection (kind, Layout::crossovers[crossover], sampleRate);
    };

    for (auto& channel : channels)
    {
        for (auto& s : channel.middleLow)   s.coefficients = section (SectionKind::lowPass, 1);
        for (auto& s : channel.middleHigh)  s.coefficients = section (SectionKind::highPass, 1);
        for (auto& s : channel.bottomLow)   s.coefficients = section (SectionKind::lowPass, 0);
        for (auto& s : channel.bottomHigh)  s.coefficients = section (SectionKind::highPass, 0);
        for (auto& s : channel.topLow)      s.coefficients = section (SectionKind::lowPass, 2);
        for (auto& s : channel.topHigh)     s.coefficients = section (SectionKind::highPass, 2);

        channel.turnOfTop.coefficients = section (SectionKind::allPass, 2);
        channel.turnOfBottom.coefficients = section (SectionKind::allPass, 0);
    }

    reset();
}

void TreeBandSplit::reset() noexcept
{
    for (auto& channel : channels)
        forEachSection (channel, [] (Section& section) noexcept { section.s1 = section.s2 = 0.0; });

    untilSettled = settleEvery;
}

void TreeBandSplit::settle() noexcept
{
    // What a section remembers of a sound that has stopped dies away for ever without quite
    // reaching nothing, and a processor is over a hundred times slower with numbers that small
    // unless it has been told to take them for nothing, which only the audio thread has. So a
    // section whose two numbers are both six hundred decibels down is put at rest. Both at once
    // or neither: nothing is taken from a section that still has something to say.
    for (auto& channel : channels)
    {
        forEachSection (channel, [] (Section& section) noexcept
        {
            if (std::abs (section.s1) < restBelow && std::abs (section.s2) < restBelow)
                section.s1 = section.s2 = 0.0;
        });
    }
}

bool TreeBandSplit::isAtRest() const noexcept
{
    auto atRest = true;

    for (const auto& channel : channels)
    {
        forEachSection (channel, [&atRest] (const Section& section) noexcept
        {
            // Not "== 0.0": the compilers' warning about comparing floats is right nearly always.
            if (section.s1 < 0.0 || section.s1 > 0.0 || section.s2 < 0.0 || section.s2 > 0.0)
                atRest = false;
        });
    }

    return atRest;
}

void TreeBandSplit::process (const float* left, const float* right, int numSamples, const BandBlock& bands) noexcept
{
    const float* const in[2] = { left, right };

    const auto through = [] (Pair& pair, double x) noexcept
    {
        return pair[1].process (pair[0].process (x));
    };

    int done = 0;

    while (done < numSamples)
    {
        // Up to the next look at what the sections remember. The looks come every so many
        // samples counted from the last reset, not once a call: when a section comes to rest
        // does not depend on the caller's blocks, so the bands are the same in any block size.
        const auto count = std::min (numSamples - done, untilSettled);

        for (size_t c = 0; c < 2; ++c)
        {
            auto& channel = channels[c];
            const auto* samples = in[c] + done;
            auto* band1 = bands[0][c] + done;
            auto* band2 = bands[1][c] + done;
            auto* band3 = bands[2][c] + done;
            auto* band4 = bands[3][c] + done;

            for (int i = 0; i < count; ++i)
            {
                const auto x = static_cast<double> (cleanSample (samples[i]));

                // Parted at the middle crossover. The lower half is about to be parted again at
                // the bottom crossover, which will turn its phase; the upper half is given that
                // same turn here, and the lower half the turn of the top crossover, so that all
                // four bands stay in step.
                const auto lower = channel.turnOfTop.process (through (channel.middleLow, x));
                const auto upper = channel.turnOfBottom.process (through (channel.middleHigh, x));

                band1[i] = static_cast<float> (through (channel.bottomLow, lower));
                band2[i] = static_cast<float> (through (channel.bottomHigh, lower));
                band3[i] = static_cast<float> (through (channel.topLow, upper));
                band4[i] = static_cast<float> (through (channel.topHigh, upper));
            }
        }

        done += count;
        untilSettled -= count;

        if (untilSettled == 0)
        {
            settle();
            untilSettled = settleEvery;
        }
    }
}

} // namespace proref::dsp
