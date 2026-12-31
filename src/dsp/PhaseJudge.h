#pragma once

#include <array>
#include <cstddef>

/** The decisions of PhaseAlign: which octaves of the right channel, or whether the whole of it,
    are upside down against the left.

    In every frame each of ten ranges says how much of it is lost when the channels are added: its
    fault share f = -2 Re (L conj R) / (|L|^2 + |R|^2), which is +1 for the same sound upside down,
    0 for two sounds that have nothing in common and -1 for the same sound the right way up. A
    range has a vote only in frames where it is heard, and one frame is one vote however loud it
    is: what decides is for how much of the time a range is at fault.

    A range is turned when it has been at fault for most of the time it was heard, and let go as
    soon as its votes fall off, well before they say the opposite. The whole channel is turned when
    all the ranges together are at fault and none of them is sound. Where nothing is certain,
    nothing is turned.

    A frame that brings new, sound energy into a turned range, or is plainly sound, is a hit (a drum
    over an upside-down bass): the gate leaves it alone, and the range is not let go for it. A range
    that is hit all the time stands down for some seconds, and so does a range, or the whole, that
    keeps changing its mind: longer each time.

    Nothing here allocates, locks or waits.
*/
namespace proref::dsp
{

/** What one frame says of one range: sums over its bins. */
struct PhaseReading
{
    double power = 0.0;         // |L|^2 + |R|^2
    double real = 0.0;          // Re (L conj R)
    double imaginary = 0.0;     // Im (L conj R)
};

class PhaseJudge
{
public:
    static constexpr int numRanges = 10;

    void prepare (double hopsPerSecond) noexcept;
    void reset() noexcept;

    /** One frame. Amount, 0 to 1, is how little has to be lost for a fault: 1 a share of 0.5 (three
        decibels), 0.7 a share of 0.65 (4.6 decibels), 0 nothing at all.
    */
    void hop (const std::array<PhaseReading, numRanges>& frame, float amount) noexcept;

    bool whole() const noexcept                 { return wholeOn; }
    bool turned (int range) const noexcept      { return wholeOn || at (range).on; }

    /** How much of a turned range's turn the newest frame is to be given: 0 for a hit. */
    float gate (int range) const noexcept       { return wholeOn ? 1.0f : at (range).gate; }

    /** A hit is passing through the range. */
    bool struck (int range) const noexcept      { return at (range).hit > 0; }

    /** Below 0 where the way to half a turn, and back, that goes through agreement is the
        negative one. A range whose angle is too near to nothing or to half a turn to tell goes
        with the whole, so that neighbours turn the same way.
    */
    double side (int range) const noexcept;
    double side() const noexcept                { return all.side; }

private:
    static constexpr int numCells = 40;     // of the votes, from -1 to +1
    static constexpr int numBack = 16;      // frames remembered

    struct Range
    {
        std::array<double, numBack> power {}, real {}, imaginary {};
        double level = 0.0;                 // its loudest frame, falling

        std::array<float, numCells> votes {};
        float weight = 0.0f;                // of all the votes
        double recent = 0.0, second = 0.0;  // the share's average over a fifth of a second and over one
        double side = 0.0, quadrature = 0.0;        // of 2 Im / P, over the same
        int counted = 0;                    // votes since it began
        int age = 0;                        // frames with music in them since it began
        int unheard = 0;                    // such frames since its last vote

        double share = 0.0, together = 0.0; // the newest frame's: its own, and with the turned ranges beside it
        bool on = false;
        bool leaning = false;               // at fault, turned or not
        bool settled = false;               // at fault again since the last hit
        float gate = 1.0f;
        int hit = 0;                        // frames a hit still lasts
        double hits = 0.0;                  // lately
        int held = 0, wait = 0, changes = 0;
    };

    const Range& at (int range) const noexcept  { return ranges[static_cast<size_t> (range)]; }

    void findHits (const std::array<PhaseReading, numRanges>& frame) noexcept;
    void hear (Range&, const PhaseReading&, double share, bool live, bool heard, float votesKept) noexcept;
    void watchAngle (const std::array<PhaseReading, numRanges>& frame, double loudest) noexcept;
    void decideWhole (double onAt, double top) noexcept;
    void decideRange (Range&, double onAt, double top, bool width) noexcept;
    void letGo (Range&, int waitAtLeast) noexcept;
    void letGoWhole() noexcept;
    bool hasSay (const Range&, double top) const noexcept;
    static void forget (Range&) noexcept;
    static double usually (const Range&, float part) noexcept;

    std::array<Range, numRanges> ranges;
    Range all;
    bool wholeOn = false;

    double still = 0.0, turning = 0.0;      // how the ranges' angles went since the music began: cosines and sines
    int position = 0;                       // in the remembered frames
    int silent = 0;                         // frames
    std::array<double, numBack> levels {};  // the whole's, in the remembered frames

    int hopsInSecond = 94;
    double levelKept = 0.0, recentBlend = 0.0, secondBlend = 0.0, hitsKept = 0.0;
    float rangeVotesKept = 0.0f, wholeVotesKept = 0.0f;
};

} // namespace proref::dsp
