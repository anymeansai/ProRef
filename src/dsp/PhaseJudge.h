#pragma once

#include <array>
#include <cstddef>

/** The decisions of PhaseAlign: which octaves of the right channel, or whether the whole of it,
    are upside down against the left, and by what angle its low end is turned against it.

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

    The low end, all that lies under 120 Hz, is one thing with one angle, whatever the angle is: a
    histogram of the frames' angles finds it, and it is turned when it stands still and costs the
    mono sum enough. From there on the same rules hold for it, with what lies at that angle in the
    place of the upside down; the angle is followed slowly.

    What was decided is remembered through rests, and through reset(). When the music returns it is
    on trial: the first frames keep it or end it, before the look-ahead lets one of them out.

    Nothing here allocates, locks or waits.
*/
namespace proref::dsp
{

/** What the judge has decided, in a few numbers: a session can save them, and a new judge can be
    given them. A share is what a range usually said when it was turned, 0 where it is not.
*/
struct PhaseMemory
{
    float level = 0.0f;                     // the power of the loudest frame it was decided on
    float whole = 0.0f;
    float low = 0.0f, lowAngle = 0.0f;      // radians, -pi to pi
    std::array<float, 10> ranges {};
};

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

    /** The octaves that are the low end's: they have their votes for the whole, and are turned with
        the low end.
    */
    static constexpr int numLow = 2;

    void prepare (double hopsPerSecond) noexcept;

    /** The music starts anew. What was decided is kept, and is on trial from the first frame. */
    void reset() noexcept;

    /** What is decided now, or was before a rest that still lasts. */
    PhaseMemory memory() const noexcept;

    /** As reset(), with this for what was decided. A memory with a number in it that cannot be is
        no memory: the judge then starts from nothing.
    */
    void recall (const PhaseMemory&) noexcept;

    /** Nothing is remembered: as a new one. */
    void forgetAll() noexcept                   { begin(); }

    /** One frame. Amount, 0 to 1, is how little has to be lost for a fault: 1 a share of 0.5 (three
        decibels), 0.7 a share of 0.65 (4.6 decibels), 0 nothing at all.
    */
    void hop (const std::array<PhaseReading, numRanges>& frame, const PhaseReading& lowEnd, float amount) noexcept;

    bool whole() const noexcept                 { return wholeOn; }

    /** The low end's: whether it is turned, by what angle (radians) once it is there, how much of
        that the newest frame is to be given, and whether that begins or ends at once.
    */
    bool lowTurned() const noexcept             { return wholeOn || low.on; }
    double lowAngle() const noexcept            { return angle; }
    float lowGate() const noexcept              { return wholeOn ? 1.0f : low.gate; }
    bool lowAtOnce() const noexcept             { return all.atOnce || low.atOnce; }
    bool turned (int range) const noexcept      { return wholeOn || at (range).on; }

    /** How much of a turned range's turn the newest frame is to be given: 0 for a hit. */
    float gate (int range) const noexcept       { return wholeOn ? 1.0f : at (range).gate; }

    /** The range's turn begins or ends with this frame, at once and not step by step: what it is
        turned on, or off, begins with the music.
    */
    bool atOnce (int range) const noexcept      { return all.atOnce || at (range).atOnce; }
    bool atOnce() const noexcept                { return all.atOnce; }

    /** A hit is passing through the range. */
    bool struck (int range) const noexcept      { return at (range).hit > 0; }
    bool lowStruck() const noexcept             { return low.hit > 0; }

    /** What plays now is not what the low end was turned for: that is waited for. */
    bool lowWaits() const noexcept              { return low.kept > 0.0f || low.resting > 0; }

    /** Below 0 where the way to half a turn, and back, that goes through agreement is the
        negative one. A range whose angle is too near to nothing or to half a turn to tell goes
        with the whole, so that neighbours turn the same way.
    */
    double side (int range) const noexcept;
    double side() const noexcept                { return all.side; }

    /** The angle the low end stood at over the last fifth of a second. */
    double lowRecently() const noexcept;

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

        int resting = 0;                    // frames in which it was not heard, since it was
        double quietShare = 0.0, quietFrames = 0.0;     // what those frames say, lately

        int trial = 0;                      // frames since the music came back, while a decision is on trial
        double trialShare = 0.0, trialPower = 0.0, trialPeak = 0.0;
        int since = 0;                      // frames since then, trial or not

        float kept = 0.0f;                  // of a decision that waits for louder music: its usual share
        double keptLevel = 0.0;             // the loudest frame it was decided on
        double enough = 0.0;                // a frame louder than this puts it on trial again
        bool atOnce = false;
    };

    const Range& at (int range) const noexcept  { return ranges[static_cast<size_t> (range)]; }

    void findHits (const std::array<PhaseReading, numRanges>& frame, const PhaseReading& lowEnd) noexcept;
    void hear (Range&, const PhaseReading&, double share, bool live, bool heard, float votesKept) noexcept;
    void watchAngle (const std::array<PhaseReading, numRanges>& frame, double loudest) noexcept;
    void decideWhole (double onAt, double top) noexcept;
    void decideRange (Range&, double onAt, double top, bool width, double inTrial) noexcept;
    bool goesAlone (Range&) const noexcept;
    bool mayTake (const Range&, double top) const noexcept;
    void goOn (Range&, double onAt, double inTrial) noexcept;
    static void setGate (Range&, double onAt) noexcept;

    struct Two { double faulty = 0.0, sound = 0.0; };

    Two partsOf (const PhaseReading&) const noexcept;
    PhaseReading fromAngle (const PhaseReading&) const noexcept;
    void hearLow (const PhaseReading&) noexcept;
    void decideLow (double onAt, double leftAt, double power, double top) noexcept;
    void keepLow() noexcept;

    enum class Return { none, music, quietly };

    void begin() noexcept;
    bool remembers() const noexcept;
    Return listen (Range&, double power, double share, bool heard, bool keeps) noexcept;
    void startTrial (Range&) noexcept;
    double lastLoudest (const Range&) const noexcept;
    void suspend (Range&) noexcept;
    bool waits (Range&, const PhaseReading&) const noexcept;
    bool isBack (const Range&, const PhaseReading&) const noexcept;
    bool lowIsBack (const PhaseReading&) const noexcept;
    void take (Range&) noexcept;
    void letGo (Range&, int waitAtLeast) noexcept;
    void letGoWhole() noexcept;
    bool hasSay (const Range&, double top) const noexcept;
    static void forget (Range&) noexcept;
    static double usually (const Range&, float part) noexcept;
    float worth (const Range&) const noexcept;

    std::array<Range, numRanges> ranges;
    Range all, low;
    bool wholeOn = false;

    // The low end's frames by their angle: how many, and the sums of 2 L conj R / P in them.
    struct Angles
    {
        static constexpr int cells = 24;

        /** The 45 degrees that hold most. */
        struct Peak
        {
            double angle = 0.0;
            double strength = 0.0;              // how much the channels share there, 0 to 1
            double ofAll = 0.0, ofFaulty = 0.0; // of every frame, and of those that are not in phase
        };

        void fade (double kept) noexcept;
        void add (double x, double y, double kept) noexcept;
        void put (double angle, double strength, double frames) noexcept;
        Peak peak() const noexcept;

        /** Which part of the frames stands within 45 degrees of this angle, and how far off it. */
        double near (double angle, double& off) const noexcept;

        std::array<double, cells> votes {}, along {}, across {};
    };

    Angles longVotes, shortVotes;           // of four seconds, and of less than one
    double angle = 0.0, strength = 0.0;     // what the low end is turned by, or was, and how strong the fault is
    double recentAlong = 0.0, recentAcross = 0.0;       // 2 L conj R / P over a fifth of a second
    double lowStill = 0.0, lowTurning = 0.0;            // how that goes: cosines and sines
    double lowLoudest = 0.0;                // its loudest frame while it was turned, falling by a decibel a second
    bool following = false;
    int lowLeft = 0;                        // frames left for a fault to come back to music as loud without it
    bool lowAlone = false;                  // it was turned by itself since the whole was
    float lowBefore = 0.0f;                 // what it usually said when the whole was taken, if it was turned by itself then
    bool cameQuietly = false;               // the music on trial played before it was heard

    double still = 0.0, turning = 0.0;      // how the ranges' angles went since the music began: cosines and sines
    int position = 0;                       // in the remembered frames
    std::array<double, numBack> levels {};  // the whole's, in the remembered frames

    int hopsInSecond = 94;
    double levelKept = 0.0, loudKept = 0.0, recentBlend = 0.0, secondBlend = 0.0, hitsKept = 0.0;
    float rangeVotesKept = 0.0f, wholeVotesKept = 0.0f;
    double shortVotesKept = 0.0;
};

} // namespace proref::dsp
