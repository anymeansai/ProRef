#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

/** Loudness and true peak, as ITU-R BS.1770-4 and EBU Tech 3341 / 3342 define them.

    Everything is measured in sub-blocks of a thirtieth of a second: twelve make the 400 ms of a
    momentary reading or a gating block, ninety the three seconds of a short-term reading, and a
    gating block starts every three (100 ms). All of it works on stereo, both channels weighted 1.
*/
namespace proref::dsp
{

inline constexpr double minusInfinity = -std::numeric_limits<double>::infinity();

/** Sub-blocks a second, and how many of them make each window. */
inline constexpr int subBlocksPerSecond = 30;
inline constexpr int subBlocksPerMomentary = 12;    // 400 ms
inline constexpr int subBlocksPerShortTerm = 90;    // 3 s
inline constexpr int subBlocksPerGateStep = 3;      // 100 ms

/** The length of a sub-block in samples. Every standard rate divides by thirty. */
int subBlockLength (double sampleRate) noexcept;

/** A second-order filter section: y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2. */
struct BiquadCoefficients
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};

/** The two sections of the K weighting: the high shelf of the head, then the high-pass. */
struct KWeighting
{
    BiquadCoefficients shelf, highPass;
};

/** The K weighting at any sample rate: BS.1770 gives it at 48 kHz only, and these are the same two
    analogue filters carried to the rate asked for. At 48 kHz they are the published coefficients.
*/
KWeighting designKWeighting (double sampleRate) noexcept;

/** The loudness, in LUFS, of a mean square summed over the channels; and back. */
double energyToLufs (double energy) noexcept;
double lufsToEnergy (double lufs) noexcept;

/** A linear level in decibels, minus infinity for none. */
double gainToDb (double gain) noexcept;

//==============================================================================
/** K-weights a stereo signal and sums its squares. */
class KWeightingFilter
{
public:
    void prepare (double sampleRate) noexcept;
    void reset() noexcept;

    /** The sum, over both channels and these samples, of the squared weighted signal. */
    double sumOfSquares (const float* left, const float* right, int numSamples) noexcept;

private:
    struct Channel
    {
        double s1 = 0.0, s2 = 0.0, h1 = 0.0, h2 = 0.0;
    };

    KWeighting k;
    std::array<Channel, 2> channels;
};

//==============================================================================
/** The true peak of a stereo signal: the peak of the signal between its samples as well, found
    by oversampling four times below 88.2 kHz and twice below 176.4 kHz. From there up the sample
    peak is the true peak, as BS.1770 Annex 2 allows.
*/
class TruePeakDetector
{
public:
    void prepare (double sampleRate);
    void reset() noexcept;

    /** The highest absolute level, linear, in these samples and between them. */
    float process (const float* left, const float* right, int numSamples) noexcept;

    int oversampling() const noexcept { return factor; }

    static constexpr int tapsPerPhase = 16;

private:
    int factor = 4;
    std::vector<float> phases;                              // (factor - 1) rows of tapsPerPhase
    std::array<std::array<float, tapsPerPhase * 2>, 2> history {};
    int writeIndex = 0;
};

//==============================================================================
/** Gated loudness of a stretch of audio given as its sub-block energies (the mean square of the
    K-weighted signal in each sub-block, summed over the channels): gating blocks of 400 ms every
    100 ms, the absolute gate at -70 LUFS and the relative gate 10 LU under what passed it.
    Minus infinity if nothing passes.
*/
double integratedLoudness (const double* subBlockEnergies, int count) noexcept;

/** Loudness range (EBU Tech 3342) of the same: short-term values every 100 ms, the absolute gate,
    a relative gate 20 LU down, and the distance from the 10th to the 95th percentile. Zero if
    there is too little to tell.
*/
double loudnessRange (const double* subBlockEnergies, int count);

//==============================================================================
/** What a meter reads at one moment. Loudness in LUFS, peaks in dBTP, minus infinity for none. */
struct LoudnessReadings
{
    double momentary = minusInfinity;       // the last 400 ms
    double shortTerm = minusInfinity;       // the last 3 s
    double integrated = minusInfinity;      // gated, since the last reset
    double recent = minusInfinity;          // gated, over the last half minute that was not silence
    double range = 0.0;                     // LRA since the last reset, in LU
    double truePeak = minusInfinity;        // the highest since the last reset
    double peakToShortTerm = minusInfinity; // PSR: the true peak of the last 3 s over the short-term loudness
};

/** A running loudness meter. One thread feeds and reads it. Nothing is allocated after prepare(). */
class LoudnessMeter
{
public:
    LoudnessMeter();

    void prepare (double sampleRate);

    /** Forgets everything. */
    void reset() noexcept;

    /** Forgets the integrated loudness, the range and the peak; the running windows carry on. */
    void resetIntegrated() noexcept;

    void process (const float* left, const float* right, int numSamples) noexcept;

    LoudnessReadings read() const noexcept;

    /** How much audio the recent loudness looks back over, in gating blocks of 100 ms. */
    static constexpr int recentBlocks = 300;

private:
    void finishSubBlock() noexcept;

    // The histograms cover -70 to +10 LUFS in steps of a tenth.
    static constexpr int histogramBins = 800;
    static int binFor (double lufs) noexcept;
    static double lufsOfBin (int bin) noexcept;

    KWeightingFilter weighting;
    TruePeakDetector peaks;

    int subLength = 1600;
    int subFill = 0;
    double subEnergy = 0.0;
    float subPeak = 0.0f;

    std::array<double, subBlocksPerShortTerm> subEnergies {};
    std::array<float, subBlocksPerShortTerm> subPeaks {};
    int subIndex = 0;
    std::int64_t subCount = 0;

    std::array<double, histogramBins> gateEnergy {};
    std::array<std::uint32_t, histogramBins> gateCount {};
    std::array<double, histogramBins> rangeEnergy {};
    std::array<std::uint32_t, histogramBins> rangeCount {};

    std::array<double, recentBlocks> recent {};
    int recentIndex = 0;
    int recentFill = 0;

    int sinceReset = 0;             // sub-blocks since the integrated figures were last reset, up to three seconds' worth
    float peakMax = 0.0f;
};

} // namespace proref::dsp
