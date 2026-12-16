#include "Convolver.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <utility>

namespace proref::dsp
{
namespace
{
    using Layout = ConvolverLayout;

    constexpr int smallFftSize = 2 * Layout::smallBlock;
    constexpr int largeFftSize = 2 * Layout::largeBlock;

    int nextPowerOfTwo (int n) noexcept
    {
        int p = 1;

        while (p < n)
            p *= 2;

        return p;
    }
}

//==============================================================================
ConvolverKernel::Builder::Builder()
    : smallFft (smallFftSize), largeFft (largeFftSize),
      smallTime (static_cast<size_t> (smallFftSize)), largeTime (static_cast<size_t> (largeFftSize))
{
}

std::unique_ptr<ConvolverKernel> ConvolverKernel::Builder::build (const float* taps, int length, int latency)
{
    assert (length >= 2 * Layout::largeBlock && length % Layout::largeBlock == 0);

    std::unique_ptr<ConvolverKernel> kernel (new ConvolverKernel());
    kernel->length = length;
    kernel->latency = latency;

    for (int j = 0; j < Layout::head; ++j)
        kernel->headReversed[static_cast<size_t> (j)] = taps[Layout::head - 1 - j];

    // Each part: its taps, then as many zeros, as a spectrum; scaled now for the FFT's way back.
    const auto fill = [taps] (RealFft& fft, AlignedFloats& time, AlignedFloats& spectra, int firstTap, int block, int parts)
    {
        spectra = AlignedFloats (static_cast<size_t> (parts * 2 * block));
        const auto scale = 1.0f / static_cast<float> (2 * block);

        for (int part = 0; part < parts; ++part)
        {
            time.clear();
            std::copy (taps + firstTap + part * block, taps + firstTap + (part + 1) * block, time.data());

            auto* spectrum = spectra.data() + part * 2 * block;
            fft.forwardRaw (time.data(), spectrum);

            for (int i = 0; i < 2 * block; ++i)
                spectrum[i] *= scale;
        }
    };

    fill (smallFft, smallTime, kernel->smallSpectra, Layout::smallBlock, Layout::smallBlock, Layout::smallParts);
    fill (largeFft, largeTime, kernel->largeSpectra, Layout::largeBlock, Layout::largeBlock, Layout::largeParts (length));
    return kernel;
}

std::unique_ptr<ConvolverKernel> ConvolverKernel::delay (int length, int latency)
{
    std::unique_ptr<ConvolverKernel> kernel (new ConvolverKernel());
    kernel->plainDelay = true;
    kernel->length = length;
    kernel->latency = latency;
    return kernel;
}

//==============================================================================
void Convolver::Stage::prepare (int blockSize, int numParts)
{
    block = blockSize;
    parts = numParts;
    window = AlignedFloats (static_cast<size_t> (2 * block));
    line = AlignedFloats (static_cast<size_t> (parts * 2 * block));

    for (auto& p : pending)
        p = AlignedFloats (static_cast<size_t> (block));

    newest = 0;
}

void Convolver::Stage::reset() noexcept
{
    window.clear();
    line.clear();

    for (auto& p : pending)
        p.clear();

    newest = 0;
}

//==============================================================================
Convolver::Convolver()
    : smallFft (smallFftSize), largeFft (largeFftSize),
      sum (static_cast<size_t> (largeFftSize)), time (static_cast<size_t> (largeFftSize))
{
    for (auto& s : scratch)
        s.assign (static_cast<size_t> (Layout::smallBlock), 0.0f);
}

void Convolver::prepare (int kernelLength, int maxLatency)
{
    assert (kernelLength >= 2 * Layout::largeBlock && kernelLength % Layout::largeBlock == 0);

    // Kernels of another length are of no use any more.
    if (kernelLength != length)
        setKernel (nullptr);

    length = kernelLength;
    const auto ringSize = nextPowerOfTwo (std::max (maxLatency, 0) + Layout::smallBlock + 1);
    ringMask = ringSize - 1;

    for (auto& channel : channels)
    {
        channel.ring.assign (static_cast<size_t> (ringSize), 0.0f);
        channel.recent.assign (static_cast<size_t> (Layout::head - 1 + Layout::smallBlock), 0.0f);
        channel.small.prepare (Layout::smallBlock, Layout::smallParts);
        channel.large.prepare (Layout::largeBlock, Layout::largeParts (length));
    }

    reset();
}

void Convolver::reset() noexcept
{
    // A fade that was running is over.
    if (kernels[1] != nullptr)
    {
        retire (kernels[0]);
        kernels[0] = kernels[1];
        kernels[1] = nullptr;
    }

    for (auto& channel : channels)
    {
        std::fill (channel.ring.begin(), channel.ring.end(), 0.0f);
        std::fill (channel.recent.begin(), channel.recent.end(), 0.0f);
        channel.small.reset();
        channel.large.reset();
    }

    writePosition = 0;
    fillSmall = 0;
    fillLarge = 0;
    fadePosition = 0;
    fadeLength = 0;
    stale = false;
}

void Convolver::retire (const ConvolverKernel* kernel) noexcept
{
    if (kernel == nullptr)
        return;

    for (auto& slot : retired)
    {
        if (slot == nullptr)
        {
            slot = kernel;
            return;
        }
    }

    assert (false);     // the owner has not been taking them back
}

const ConvolverKernel* Convolver::takeRetired() noexcept
{
    for (auto& slot : retired)
        if (slot != nullptr)
            return std::exchange (slot, nullptr);

    return nullptr;
}

void Convolver::setKernel (const ConvolverKernel* kernel) noexcept
{
    if (kernel != nullptr && kernel->getLength() != length)
    {
        retire (kernel);
        return;
    }

    retire (kernels[0]);
    retire (kernels[1]);
    kernels = { kernel, nullptr };
    fadePosition = 0;
    fadeLength = 0;
    renderPending (0);
}

void Convolver::fadeTo (const ConvolverKernel* kernel, int fadeSamples) noexcept
{
    assert (kernels[1] == nullptr);

    if (kernel == nullptr || kernel->getLength() != length || kernels[1] != nullptr)
    {
        retire (kernel);
        return;
    }

    if (kernels[0] == nullptr)
    {
        setKernel (kernel);
        return;
    }

    kernels[1] = kernel;
    fadePosition = 0;
    fadeLength = std::max (1, fadeSamples);
    renderPending (1);
}

//==============================================================================
void Convolver::render (Stage& stage, RealFft& fft, const float* spectra, float* destination) noexcept
{
    const auto size = 2 * stage.block;
    std::memset (sum.data(), 0, sizeof (float) * static_cast<size_t> (size));

    // The newest window meets the kernel's first part, the one before its second, and so on.
    auto slot = stage.newest;

    for (int part = 0; part < stage.parts; ++part)
    {
        fft.multiplyAdd (stage.line.data() + slot * size, spectra + part * size, sum.data(), 1.0f);
        slot = slot == 0 ? stage.parts - 1 : slot - 1;
    }

    fft.inverseRaw (sum.data(), time.data());
    std::copy (time.data() + stage.block, time.data() + size, destination);
}

void Convolver::renderPending (int kernelIndex) noexcept
{
    const auto* kernel = kernels[static_cast<size_t> (kernelIndex)];

    if (kernel == nullptr || kernel->isDelay() || length == 0)
        return;

    for (auto& channel : channels)
    {
        render (channel.small, smallFft, kernel->smallSpectra.data(), channel.small.pending[static_cast<size_t> (kernelIndex)].data());
        render (channel.large, largeFft, kernel->largeSpectra.data(), channel.large.pending[static_cast<size_t> (kernelIndex)].data());
    }
}

void Convolver::complete (Stage& stage, RealFft& fft, bool large) noexcept
{
    const auto size = 2 * stage.block;

    stage.newest = stage.newest + 1 == stage.parts ? 0 : stage.newest + 1;
    fft.forwardRaw (stage.window.data(), stage.line.data() + stage.newest * size);

    for (size_t k = 0; k < 2; ++k)
        if (const auto* kernel = kernels[k]; kernel != nullptr && ! kernel->isDelay())
            render (stage, fft, large ? kernel->largeSpectra.data() : kernel->smallSpectra.data(), stage.pending[k].data());

    // The block just filled is the block before of the next window.
    std::copy (stage.window.data() + stage.block, stage.window.data() + size, stage.window.data());
}

//==============================================================================
void Convolver::process (float* left, float* right, float* dryLeft, float* dryRight, int numSamples) noexcept
{
    if (length == 0 || kernels[0] == nullptr)
    {
        if (dryLeft != nullptr && dryRight != nullptr)
        {
            std::copy (left, left + numSamples, dryLeft);
            std::copy (right, right + numSamples, dryRight);
        }

        return;
    }

    if (stale)
    {
        // Only the delay has been kept up: the FIRs start from silence.
        for (auto& channel : channels)
        {
            std::fill (channel.recent.begin(), channel.recent.end(), 0.0f);
            channel.small.reset();
            channel.large.reset();
        }

        fillSmall = 0;
        fillLarge = 0;
        stale = false;
    }

    float* const io[2] = { left, right };
    float* const dry[2] = { dryLeft, dryRight };
    int done = 0;

    while (done < numSamples)
    {
        const auto count = std::min (numSamples - done, Layout::smallBlock - fillSmall);
        const auto fading = kernels[1] != nullptr;

        for (size_t c = 0; c < 2; ++c)
        {
            auto& channel = channels[c];
            auto* samples = io[c] + done;

            // The input goes everywhere it is needed before anything is written over it.
            for (int i = 0; i < count; ++i)
                channel.ring[static_cast<size_t> ((writePosition + i) & ringMask)] = samples[i];

            // The FIRs are given silence for anything that is not a number: one such sample
            // would otherwise be in everything they put out for as long as they are. (The
            // delayed, unprocessed signal keeps it, as it keeps everything.)
            auto* recent = channel.recent.data() + Layout::head - 1;
            auto* smallWindow = channel.small.window.data() + Layout::smallBlock + fillSmall;
            auto* largeWindow = channel.large.window.data() + Layout::largeBlock + fillLarge;

            for (int i = 0; i < count; ++i)
            {
                const auto clean = std::isfinite (samples[i]) ? samples[i] : 0.0f;
                recent[i] = clean;
                smallWindow[i] = clean;
                largeWindow[i] = clean;
            }

            recent = channel.recent.data();

            for (size_t k = 0; k < (fading ? 2u : 1u); ++k)
            {
                const auto* kernel = kernels[k];
                auto* wet = scratch[k].data();
                auto* delayed = scratch[2 + k].data();
                const auto from = writePosition - kernel->latency;

                for (int i = 0; i < count; ++i)
                    delayed[i] = channel.ring[static_cast<size_t> ((from + i) & ringMask)];

                if (kernel->isDelay())
                {
                    std::copy (delayed, delayed + count, wet);
                    continue;
                }

                // The stages' share: worked out when their last blocks were completed.
                const auto* small = channel.small.pending[k].data() + fillSmall;
                const auto* large = channel.large.pending[k].data() + fillLarge;

                for (int i = 0; i < count; ++i)
                    wet[i] = small[i] + large[i];

                // The first taps, directly.
                const auto* taps = kernel->headReversed.data();

                for (int j = 0; j < Layout::head; ++j)
                {
                    const auto tap = taps[j];
                    const auto* x = recent + j;

                    for (int i = 0; i < count; ++i)
                        wet[i] += tap * x[i];
                }
            }

            if (fading)
            {
                const auto step = 1.0f / static_cast<float> (fadeLength);

                for (int i = 0; i < count; ++i)
                {
                    const auto g = std::min (1.0f, static_cast<float> (fadePosition + i + 1) * step);
                    scratch[0][static_cast<size_t> (i)] += g * (scratch[1][static_cast<size_t> (i)] - scratch[0][static_cast<size_t> (i)]);
                    scratch[2][static_cast<size_t> (i)] += g * (scratch[3][static_cast<size_t> (i)] - scratch[2][static_cast<size_t> (i)]);
                }
            }

            std::copy (scratch[0].data(), scratch[0].data() + count, samples);

            if (dry[c] != nullptr)
                std::copy (scratch[2].data(), scratch[2].data() + count, dry[c] + done);

            std::copy (recent + count, recent + count + Layout::head - 1, recent);
        }

        writePosition = (writePosition + count) & ringMask;
        fillSmall += count;
        fillLarge += count;
        done += count;

        if (fillSmall == Layout::smallBlock)
        {
            for (auto& channel : channels)
                complete (channel.small, smallFft, false);

            fillSmall = 0;
        }

        if (fillLarge == Layout::largeBlock)
        {
            for (auto& channel : channels)
                complete (channel.large, largeFft, true);

            fillLarge = 0;
        }

        if (fading)
        {
            fadePosition += count;

            if (fadePosition >= fadeLength)
            {
                retire (kernels[0]);
                kernels[0] = kernels[1];
                kernels[1] = nullptr;

                for (auto& channel : channels)
                {
                    std::swap (channel.small.pending[0], channel.small.pending[1]);
                    std::swap (channel.large.pending[0], channel.large.pending[1]);
                }
            }
        }
    }
}

void Convolver::processDelayOnly (float* left, float* right, int numSamples) noexcept
{
    if (length == 0)
        return;

    // A fade cannot carry on without the FIRs: it is over.
    if (kernels[1] != nullptr)
    {
        retire (kernels[0]);
        kernels[0] = kernels[1];
        kernels[1] = nullptr;
    }

    stale = true;
    const auto latency = kernels[0] != nullptr ? kernels[0]->latency : 0;
    float* const io[2] = { left, right };

    for (size_t c = 0; c < 2; ++c)
    {
        auto& ring = channels[c].ring;
        auto* samples = io[c];

        for (int i = 0; i < numSamples; ++i)
        {
            const auto in = samples[i];
            ring[static_cast<size_t> ((writePosition + i) & ringMask)] = in;
            samples[i] = ring[static_cast<size_t> ((writePosition + i - latency) & ringMask)];
        }
    }

    writePosition = (writePosition + numSamples) & ringMask;
}

} // namespace proref::dsp
