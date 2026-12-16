#pragma once

#include <cstddef>
#include <memory>

namespace proref::dsp
{

/** Floats in memory lined up as the FFT's fast paths need it. All zero when made. */
class AlignedFloats
{
public:
    AlignedFloats() = default;
    explicit AlignedFloats (size_t count);
    ~AlignedFloats();

    AlignedFloats (AlignedFloats&&) noexcept;
    AlignedFloats& operator= (AlignedFloats&&) noexcept;
    AlignedFloats (const AlignedFloats&) = delete;
    AlignedFloats& operator= (const AlignedFloats&) = delete;

    float* data() noexcept { return values; }
    const float* data() const noexcept { return values; }
    size_t size() const noexcept { return count; }
    void clear() noexcept;

private:
    float* values = nullptr;
    size_t count = 0;
};

/** A real FFT of one fixed size (a power of two, 32 or more), done by PFFFT.

    Not for sharing between threads: each owner has its own. Nothing is allocated after the
    constructor.
*/
class RealFft
{
public:
    explicit RealFft (int size);
    ~RealFft();

    int size() const noexcept { return fftSize; }
    int numBins() const noexcept { return fftSize / 2 + 1; }

    /** The spectrum of `size` samples as size/2 + 1 complex bins: real parts and imaginary parts,
        bin 0 the DC and the last the Nyquist frequency. Not scaled.
    */
    void forward (const float* time, float* real, float* imaginary) noexcept;

    /** The power |X|^2 of each of the size/2 + 1 bins. Not scaled. */
    void power (const float* time, float* powerOut) noexcept;

    /** The inverse of forward(), scaled so that inverse (forward (x)) == x. */
    void inverse (const float* real, const float* imaginary, float* time) noexcept;

    //==============================================================================
    // For convolving: the spectrum in the FFT's own order, which only these three understand.
    // Every pointer is to `size` floats of AlignedFloats.

    /** The spectrum of `size` samples, in the FFT's own order. */
    void forwardRaw (const float* time, float* spectrum) noexcept;

    /** Back from the FFT's own order: `size` times what went in. */
    void inverseRaw (const float* spectrum, float* time) noexcept;

    /** sum += a * b * scale, as complex spectra in the FFT's own order. */
    void multiplyAdd (const float* a, const float* b, float* sum, float scale) const noexcept;

private:
    struct Impl;
    const int fftSize;
    std::unique_ptr<Impl> impl;
};

} // namespace proref::dsp
