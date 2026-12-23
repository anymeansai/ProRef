#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>
#include <vector>

namespace proref::engine
{

/** The last minute of my input that sounded, as audio.

    The dynamics match is worked out from my mix itself, not from a spectrum of it: how a band's
    level moves cannot be read from a mean. So the input is kept here as it arrives, with the
    pauses cut short (a silence of five seconds between two takes says nothing about the music,
    and would push what does out of the minute). What cannot be sound is left out as well: a
    stretch in which something ahead of the plug-in put out samples that are not numbers, or
    are far beyond anything a mix holds. One such sample is louder than the whole minute of
    music beside it, and a match made with it in the minute is a match to the fault.

    One thread writes (the analysis thread, as it drains the input queue). Whoever makes a match
    freezes the buffer, reads it where it lies, and releases it: while anyone holds it nothing is
    written, so a minute of audio is never copied and never changes under its reader. The audio
    thread never comes here.
*/
class CaptureBuffer
{
public:
    CaptureBuffer() = default;

    /** How much audio is kept, in seconds. */
    static constexpr double seconds = 60.0;

    /** The most that one read() copies, in samples. */
    static constexpr int maxRead = 16384;

    /** What a reader holds: which samples it may read. While one exists, nothing is written. */
    struct Hold
    {
        std::int64_t first = 0, count = 0;      // the oldest sample kept, counted from prepare(), and how many there are
        int generation = 0;                     // which prepare() it belongs to
    };

    /** Before audio starts, and whenever the sample rate changes: allocates, and forgets what was
        kept. Whoever still holds the buffer from before can no longer read from it, and its
        release() no longer counts.
    */
    void prepare (double sampleRate);

    /** The writer: the input as it arrives, in pieces of any length. Taken in blocks of a fiftieth
        of a second, counted in samples, so that what is kept does not depend on how the pieces
        were cut. A block in which nothing sounds is kept only while the pause is younger than
        half a second. A block that holds a sample that cannot be sound (not a number, or more
        than 40 dB over full scale) is not kept at all, and neither are the block before it and
        the block after it: the two sides are joined as the two sides of a pause are.
    */
    void write (const float* left, const float* right, int numSamples);

    /** The writer: samples were lost before what is written next. The two ends are faded, so that
        the join is not a click that was never in the music.
    */
    void splice();

    /** Stops the writing and says what there is to read. Every freeze() needs its release(). */
    Hold freeze();
    void release (const Hold&);

    /** Copies `numSamples` samples (maxRead at the most) from `offset` samples after the oldest.
        False, with nothing copied, unless the hold is still good and the samples are all inside it.
    */
    bool read (const Hold&, std::int64_t offset, float* left, float* right, int numSamples) const;

    /** How much audio is kept now, in seconds: a minute at the most. */
    double getSeconds() const;

private:
    void keepBlock();                           // with the lock held: the block being filled is complete
    std::int64_t kept() const noexcept          { return written - oldest; }

    static constexpr double blockSeconds = 0.020;
    static constexpr double fadeSeconds = 0.002;
    static constexpr float silentPeak = 1.0e-4f;    // -80 dBFS
    static constexpr int pauseBlocks = 25;          // half a second

    // Over this a sample is not sound: +40 dBFS. The highest level a band can stand at in a
    // match is +20 dBFS (dsp::DynamicsLayout::anchorMaxDb), and this leaves a peak 20 dB over
    // that. Nothing a match could be made from is left out by it.
    static constexpr float faultPeak = 100.0f;

    mutable juce::CriticalSection lock;         // a leaf: held for one copy, and nothing else is taken under it
    double rate = 0.0;
    std::array<std::vector<float>, 2> ring;     // the minute, round and round
    std::array<std::vector<float>, 2> block;    // the block being filled
    std::int64_t capacity = 0;
    std::int64_t written = 0;                   // samples put into the ring since prepare(), less any taken out again
    std::int64_t oldest = 0;                    // the first of them that is still there
    int blockSize = 0, filled = 0;
    int fadeSamples = 0;
    int silentBlocks = 0;                       // how many in a row, up to now
    int holds = 0, generation = 0;
    bool broken = false;                        // what is kept next does not follow what was kept last
    bool afterFault = false;                    // the block before this one was left out as a fault
    bool lastToGo = false;                      // the last block kept lies before a fault, and goes when no reader is left

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CaptureBuffer)
};

} // namespace proref::engine
