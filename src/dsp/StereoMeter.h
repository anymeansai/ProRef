#pragma once

#include "BandSplit.h"

#include <array>
#include <memory>
#include <vector>

/** How wide a stream is, band by band, and how alike its two channels are: what the meters'
    WIDTH and CORRELATION rows show.

    The width of a band is its side against its mid (S/M, in dB), over the last three seconds,
    through the linear-phase split the stereo match measures with. The correlation is that of
    left and right over the last 0.3 s: +1 for two channels that are the same, 0 for two that
    have nothing in common, -1 for one that is the other upside down.

    For a display only: nothing that decides a match reads this. Not for the audio thread.
*/
namespace proref::dsp
{

class StereoMeter
{
public:
    struct Reading
    {
        bool hasCorrelation = false;
        float correlation = 0.0f;                               // -1 to +1, the last 0.3 s
        std::array<bool, BandLayout::numBands> hasWidth {};
        std::array<float, BandLayout::numBands> widthDb {};     // S/M, the last 3 s; noSideDb for a band with no side
    };

    /** What a band with no side at all reads, and the least any band reads: far under the
        meter's scale.
    */
    static constexpr float noSideDb = -90.0f;

    /** Under this mean power (-70 dBFS) there is nothing to read: a channel for the
        correlation, the whole signal for the widths. And a band that lies further than
        `bandFloorDb` under the whole signal has no width worth showing.
    */
    static constexpr double silencePower = 1.0e-7;
    static constexpr double bandFloorDb = 60.0;

    /** How much audio each reading looks back over, in the pieces it is added up in. */
    static constexpr int correlationPieces = 9;                 // of 1/30 s
    static constexpr int widthPieces = 12;                      // of a quarter second

    /** Allocates. `withBands`: whether the widths will ever be asked for (the split they need
        is only made then).
    */
    void prepare (double sampleRate, bool withBands);

    /** Forgets the audio that has passed: no reading until there is new audio. */
    void reset() noexcept;

    /** More of the stream. `bandsToo`: whether the widths are wanted now (nobody looks at them
        while no window is open). Once they are not, they are forgotten, and start again from
        nothing when they are wanted again.
    */
    void push (const float* left, const float* right, int numSamples, bool bandsToo);

    Reading read() const noexcept;

private:
    struct Sums
    {
        double a = 0.0, b = 0.0, c = 0.0;
    };

    void pushCorrelation (const float* left, const float* right, int numSamples) noexcept;
    void pushBands (const float* left, const float* right, int numSamples) noexcept;
    void forgetWidths() noexcept;

    // The correlation: left squared, right squared and left times right of each 1/30 s.
    int pieceLength = 1600, pieceFill = 0;
    Sums piece;
    std::array<Sums, correlationPieces> pieces {};
    int pieceIndex = 0, piecesFilled = 0;

    // The widths: each band's mid squared and side squared of each quarter second, and the
    // whole signal's power beside them.
    std::unique_ptr<FirBandSplit> split;
    bool bandsRunning = false;
    int quarterLength = 12000, quarterFill = 0;
    std::array<Sums, BandLayout::numBands> quarter {};
    double quarterWhole = 0.0;
    std::array<std::array<Sums, BandLayout::numBands>, widthPieces> quarters {};
    std::array<double, widthPieces> quarterWholes {};
    int quarterIndex = 0, quartersFilled = 0;

    std::array<std::array<std::vector<float>, 2>, BandLayout::numBands> bandBuffers;
    std::array<std::vector<float>, 2> delayed;
};

} // namespace proref::dsp
