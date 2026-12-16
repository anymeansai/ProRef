#pragma once

#include "Fft.h"
#include "MatchCurve.h"

#include <vector>

/** One FIR from a curve of decibels: the EQ of the EQ match.

    Own design. In Mastering mode the FIR is linear phase, 8191 taps at 44.1 and 48 kHz (twice and
    four times that at the higher rates) under a Kaiser window: it changes the tone and nothing
    else, and is late by half its length. In Low-latency mode the same magnitude is made minimum
    phase by the cepstral method: not late at all, at the price of the phase an analogue EQ of
    that shape would have.
*/
namespace proref::dsp
{

enum class EqPhase
{
    linear,     // Mastering
    minimum     // Low latency
};

class EqDesigner
{
public:
    explicit EqDesigner (double sampleRate);

    double getSampleRate() const noexcept { return sampleRate; }

    /** How many taps a FIR has here (the last is always zero, so that the number is round). */
    int getLength() const noexcept { return length; }

    /** How late a FIR of this kind is, in samples. */
    int getLatency (EqPhase phase) const noexcept { return phase == EqPhase::linear ? length / 2 - 1 : 0; }

    /** True if a curve does nothing: its FIR would be a plain delay. */
    static bool isFlat (const GridCurve& curveDb) noexcept;

    /** Makes the FIR of a curve: getLength() taps into `taps`, and into `responseDb` what the
        FIR really does at each point of the grid (it follows the curve as closely as its length
        lets it, which below 60 Hz is less closely than above). One thread at a time.
    */
    void design (const GridCurve& curveDb, EqPhase phase, float* taps, GridCurve& responseDb);

    /** What a FIR of getLength() taps does at each point of the grid, in dB. */
    void measure (const float* taps, GridCurve& responseDb);

private:
    void magnitudeOf (const float* taps);

    double sampleRate;
    int length;         // taps
    int fftSize;        // eight times that: the curve is laid out this finely
    RealFft fft;
    std::vector<float> window, real, imaginary, time, magnitude;
};

} // namespace proref::dsp
