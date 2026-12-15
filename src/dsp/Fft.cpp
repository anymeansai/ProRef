#include "Fft.h"

#include <pffft.h>

#include <cassert>
#include <cstring>

namespace proref::dsp
{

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

} // namespace proref::dsp
