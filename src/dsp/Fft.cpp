#include "Fft.h"

#include <pffft.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <new>

namespace proref::dsp
{
namespace
{
    // As PFFFT lines up its own memory: more than its fast paths need (16 bytes), a whole cache line.
    constexpr auto floatsAlignment = static_cast<std::align_val_t> (64);
}

// From operator new, not from PFFFT's own malloc: the memory is as good, and the tests' count of
// allocations (tests/Allocations.h) sees it, so that a buffer made on the audio thread cannot
// slip past a test that says nothing is allocated there.
AlignedFloats::AlignedFloats (size_t n)
    : values (static_cast<float*> (::operator new (sizeof (float) * std::max<size_t> (n, 1), floatsAlignment))), count (n)
{
    clear();
}

AlignedFloats::~AlignedFloats()
{
    if (values != nullptr)
        ::operator delete (values, floatsAlignment);
}

AlignedFloats::AlignedFloats (AlignedFloats&& other) noexcept
    : values (other.values), count (other.count)
{
    other.values = nullptr;
    other.count = 0;
}

AlignedFloats& AlignedFloats::operator= (AlignedFloats&& other) noexcept
{
    std::swap (values, other.values);
    std::swap (count, other.count);
    return *this;
}

void AlignedFloats::clear() noexcept
{
    if (values != nullptr)
        std::memset (values, 0, sizeof (float) * count);
}

//==============================================================================
struct RealFft::Impl
{
    explicit Impl (int size)
        : setup (pffft_new_setup (size, PFFFT_REAL)),
          in (static_cast<float*> (pffft_aligned_malloc (sizeof (float) * static_cast<size_t> (size)))),
          out (static_cast<float*> (pffft_aligned_malloc (sizeof (float) * static_cast<size_t> (size)))),
          work (static_cast<float*> (pffft_aligned_malloc (sizeof (float) * static_cast<size_t> (size))))
    {
        assert (setup != nullptr);
    }

    ~Impl()
    {
        pffft_aligned_free (work);
        pffft_aligned_free (out);
        pffft_aligned_free (in);
        pffft_destroy_setup (setup);
    }

    PFFFT_Setup* setup;
    float* in;
    float* out;
    float* work;
};

RealFft::RealFft (int size)
    : fftSize (size), impl (std::make_unique<Impl> (size))
{
}

RealFft::~RealFft() = default;

// PFFFT's ordered real spectrum is N floats: (re 0, re N/2), then (re k, im k) for k = 1 .. N/2 - 1.

void RealFft::forward (const float* time, float* real, float* imaginary) noexcept
{
    std::memcpy (impl->in, time, sizeof (float) * static_cast<size_t> (fftSize));
    pffft_transform_ordered (impl->setup, impl->in, impl->out, impl->work, PFFFT_FORWARD);

    const auto half = fftSize / 2;
    real[0] = impl->out[0];
    imaginary[0] = 0.0f;
    real[half] = impl->out[1];
    imaginary[half] = 0.0f;

    for (int k = 1; k < half; ++k)
    {
        real[k] = impl->out[2 * k];
        imaginary[k] = impl->out[2 * k + 1];
    }
}

void RealFft::power (const float* time, float* powerOut) noexcept
{
    std::memcpy (impl->in, time, sizeof (float) * static_cast<size_t> (fftSize));
    pffft_transform_ordered (impl->setup, impl->in, impl->out, impl->work, PFFFT_FORWARD);

    const auto half = fftSize / 2;
    powerOut[0] = impl->out[0] * impl->out[0];
    powerOut[half] = impl->out[1] * impl->out[1];

    for (int k = 1; k < half; ++k)
        powerOut[k] = impl->out[2 * k] * impl->out[2 * k] + impl->out[2 * k + 1] * impl->out[2 * k + 1];
}

void RealFft::inverse (const float* real, const float* imaginary, float* time) noexcept
{
    const auto half = fftSize / 2;
    impl->in[0] = real[0];
    impl->in[1] = real[half];

    for (int k = 1; k < half; ++k)
    {
        impl->in[2 * k] = real[k];
        impl->in[2 * k + 1] = imaginary[k];
    }

    pffft_transform_ordered (impl->setup, impl->in, impl->out, impl->work, PFFFT_BACKWARD);

    const auto scale = 1.0f / static_cast<float> (fftSize);

    for (int i = 0; i < fftSize; ++i)
        time[i] = impl->out[i] * scale;
}

void RealFft::forwardRaw (const float* time, float* spectrum) noexcept
{
    pffft_transform (impl->setup, time, spectrum, impl->work, PFFFT_FORWARD);
}

void RealFft::inverseRaw (const float* spectrum, float* time) noexcept
{
    pffft_transform (impl->setup, spectrum, time, impl->work, PFFFT_BACKWARD);
}

void RealFft::multiplyAdd (const float* a, const float* b, float* sum, float scale) const noexcept
{
    pffft_zconvolve_accumulate (impl->setup, a, b, sum, scale);
}

} // namespace proref::dsp
