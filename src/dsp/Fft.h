#pragma once

#include <memory>

namespace proref::dsp
{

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

private:
    struct Impl;
    const int fftSize;
    std::unique_ptr<Impl> impl;
};

} // namespace proref::dsp
