#pragma once

#include "Fft.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

/** Spectra for the analyzer and for the reference's profile.

    Two kinds. The long-term spectrum is what a stretch of audio is like on average: large
    Kaiser-windowed frames, averaged as power and never as decibels, kept on a grid of 256 points
    from 20 Hz to 20 kHz that is the same at every sample rate, so that mine and the reference can
    be laid over each other whatever their rates were. The live trace is what is sounding now:
    Hann frames thirty times a second on the display's 512 points.
*/
namespace proref::dsp
{

inline constexpr double spectrumMinHz = 20.0;
inline constexpr double spectrumMaxHz = 20000.0;

/** The long-term grid. */
inline constexpr int gridPoints = 256;
using GridSpectrum = std::array<float, gridPoints>;

/** The live trace's grid. */
inline constexpr int tracePoints = 512;
using TraceSpectrum = std::array<float, tracePoints>;

/** The frequency of point `index` of a grid of `points` points. */
double gridFrequency (int index, int points = gridPoints) noexcept;

/** Where a frequency falls on a grid of `points` points, as a fractional index. */
double gridPosition (double frequency, int points = gridPoints) noexcept;

/** 1, 2 or 4: how much longer the frames are at this rate than at 44.1 or 48 kHz, so that they
    last as long and resolve as finely.
*/
int rateScale (double sampleRate) noexcept;

/** Power as decibels, with a floor of -200. */
float powerToDb (float power) noexcept;

/** The power response of the K weighting at a frequency. */
double kWeightingPower (double frequency) noexcept;

/** The K-weighted power of a long-term spectrum, up to a constant that is the same for every
    spectrum: two spectra differ in loudness by the ratio of these.
*/
double weightedPower (const GridSpectrum& spectrum) noexcept;

/** Smooths a long-term spectrum over a fraction of an octave (6 for a sixth), as power. */
GridSpectrum smoothed (const GridSpectrum& spectrum, double fractionOfOctave);

//==============================================================================
/** Cuts a stereo signal into long-term frames and puts each on the grid.

    Frames of 8192 samples at 44.1 and 48 kHz (twice and four times that at the higher rates)
    under a Kaiser window 120 dB down, a quarter of a frame apart. Each frame is the mean of the
    left and right channels' power, and each grid point the mean power of the FFT bins in its
    band (the FFT scaled so that a sine at full scale peaks at 1). One thread; nothing is
    allocated after prepare().
*/
class LongTermFramer
{
public:
    void prepare (double sampleRate);
    void reset() noexcept;

    int frameLength() const noexcept { return size; }
    int hopLength() const noexcept { return hop; }

    /** Feeds audio. For every frame completed, calls onFrame (const GridSpectrum&, bool silent):
        silent frames are to be left out of averages. A frame is silent if it is under -90 dBFS
        RMS, and also if it holds a sample that cannot be sound (not a number, or over
        dsp::faultPeak): a fault ahead of the plug-in is no part of anybody's spectrum.
    */
    template <typename Callback>
    void process (const float* left, const float* right, int numSamples, Callback&& onFrame)
    {
        int done = 0;

        while (done < numSamples)
        {
            const auto count = std::min (numSamples - done, size - fill);
            std::copy (left + done, left + done + count, ring[0].begin() + fill);
            std::copy (right + done, right + done + count, ring[1].begin() + fill);
            fill += count;
            done += count;

            if (fill == size)
            {
                const auto silent = analyse();
                onFrame (static_cast<const GridSpectrum&> (frame), silent);

                // Keep the last three quarters for the next frame.
                for (auto& channel : ring)
                    std::copy (channel.begin() + hop, channel.end(), channel.begin());

                fill = size - hop;
            }
        }
    }

private:
    bool analyse() noexcept;

    int size = 8192;
    int hop = 2048;
    int fill = 0;
    double binHz = 1.0;
    float normalisation = 1.0f;
    std::unique_ptr<RealFft> fft;
    std::vector<float> window, windowed, power;
    std::vector<double> cumulative;
    std::array<std::vector<float>, 2> ring;
    std::array<float, gridPoints> bandLow {}, bandHigh {};      // band edges, in bins
    GridSpectrum frame {};
};

//==============================================================================
/** The live trace: Hann frames of 4096 samples at 44.1 and 48 kHz (scaled with the rate), one
    every thirtieth of a second, on the display's 512 points as decibels. Where several FFT bins
    fall on a point it shows the highest; where the points are closer than the bins it follows a
    smooth curve through them that never overshoots. It rises at once and falls at a steady rate.
*/
class LiveTrace
{
public:
    void prepare (double sampleRate);
    void reset() noexcept;

    /** Feeds audio; returns true if the trace moved. */
    bool process (const float* left, const float* right, int numSamples) noexcept;

    /** Lets the trace fall as it does when no audio arrives, for this many seconds. */
    void decay (double seconds) noexcept;

    const TraceSpectrum& trace() const noexcept { return shown; }

    static constexpr float floorDb = -140.0f;
    static constexpr float fallDbPerSecond = 24.0f;

private:
    void analyse() noexcept;

    int size = 4096;
    int interval = 1600;
    int fill = 0;           // samples in the ring
    int sinceLast = 0;
    int writeIndex = 0;
    float normalisation = 1.0f;
    std::unique_ptr<RealFft> fft;
    std::vector<float> window, windowed, power, sum, decibels, slopes;
    std::array<std::vector<float>, 2> ring;
    std::array<float, tracePoints> pointLow {}, pointHigh {}, pointCentre {};   // in bins
    TraceSpectrum shown {};
};

} // namespace proref::dsp
