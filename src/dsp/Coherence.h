#pragma once

#include "Fft.h"
#include "Spectrum.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

/** How the two channels of a stream agree, frequency by frequency: what the lane along the foot
    of the analyzer shows.

    +1 where left and right are the same, 0 where they have nothing in common, -1 where one is the
    other upside down: the real part of the averaged cross-spectrum over the root of the two
    averaged powers. In a mono sum a frequency with two equally loud channels keeps
    (1 + agreement) / 2 of its power, so what reads under 0 loses more than two unrelated channels do.

    Own design from public building blocks (the cross-spectrum and its averages). For a display
    only: nothing that decides a match or a repair reads this. Not for the audio thread.
*/
namespace proref::dsp
{

/** Around each point of the long-term grid, the power of the left channel, that of the right,
    and the real part of left times the conjugate of right: of one frame, or of many added up.
*/
struct CoherenceSums
{
    std::array<double, gridPoints> left {}, right {}, both {};

    void add (const CoherenceSums&) noexcept;
};

struct CoherenceReading
{
    bool valid = false;             // both channels sound somewhere
    GridSpectrum agreement {};      // -1 to +1; 0 where there is nothing to read
    GridSpectrum weight {};         // 1 where the quieter channel is loud enough to go by, 0 where there is nothing to read

    bool operator== (const CoherenceReading& other) const noexcept
    {
        return valid == other.valid && agreement == other.agreement && weight == other.weight;
    }
};

/** What the sums say. How far a point counts goes by its quieter channel, with the slope the
    analyzer is drawn with, against the loudest point there is: in full down to `fullDb` under
    it, not at all from `nothingDb` on. So the same music at another level reads the same, and
    what sounds in one channel alone has no reading.
*/
CoherenceReading readCoherence (const CoherenceSums&) noexcept;

//==============================================================================
/** Cuts a stereo signal into frames of 4096 samples at 44.1 and 48 kHz (scaled with the rate)
    under a Hann window, half a frame apart, and puts each on the grid: the mean over a sixth of an
    octave around each point. One thread; nothing is allocated after prepare().
*/
class CoherenceFramer
{
public:
    void prepare (double sampleRate);
    void reset() noexcept;

    int frameLength() const noexcept    { return size; }
    int hopLength() const noexcept      { return hop; }

    /** For every frame completed, calls onFrame (const CoherenceSums&, bool silent). A frame is
        silent (and its sums are nothing) when its mean power is under -70 dBFS, as it is to the
        meters, and when it holds a sample that cannot be sound (Fault.h).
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
                onFrame (static_cast<const CoherenceSums&> (frame), silent);

                for (auto& channel : ring)
                    std::copy (channel.begin() + hop, channel.end(), channel.begin());

                fill = size - hop;
            }
        }
    }

private:
    bool analyse() noexcept;

    int size = 4096, hop = 2048;
    int fill = 0;
    std::unique_ptr<RealFft> fft;
    std::vector<float> window, windowed;
    std::array<std::array<std::vector<float>, 2>, 2> spectra;   // [channel][real, imaginary]
    std::array<std::vector<double>, 3> products, cumulative;    // left, right, both: bin by bin, and added up from bin 0
    std::array<std::vector<float>, 2> ring;
    std::array<double, gridPoints> bandLow {}, bandHigh {};     // in bins
    CoherenceSums frame;
};

//==============================================================================
/** The reading over the last three seconds of a stream, in twelve pieces: as far back as the
    width of each band looks (StereoMeter).
*/
class CoherenceMeter
{
public:
    void prepare (double sampleRate);

    /** Forgets the audio that has passed. */
    void reset() noexcept;

    /** More of the stream; true if the reading may have changed. */
    bool push (const float* left, const float* right, int numSamples);

    CoherenceReading read() const noexcept;

private:
    static constexpr int numPieces = 12, piecesPerSecond = 4;

    CoherenceFramer framer;
    std::vector<CoherenceSums> pieces;
    int framesPerPiece = 6, framesInPiece = 0;
    size_t index = 0;
};

} // namespace proref::dsp
