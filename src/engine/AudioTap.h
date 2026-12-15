#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>
#include <vector>

namespace proref::engine
{

/** A stereo queue from the audio thread to the analysis thread. The audio thread never waits:
    if the queue is full, because the analysis thread is being starved, what does not fit is
    dropped and counted.
*/
class AudioTap
{
public:
    /** Room for this many samples. Not while either end is in use. */
    void prepare (int capacity)
    {
        fifo.setTotalSize (capacity + 1);
        left.assign (static_cast<size_t> (capacity + 1), 0.0f);
        right.assign (static_cast<size_t> (capacity + 1), 0.0f);
        dropped.store (0);
    }

    /** Forgets what is queued. Not while either end is in use. */
    void reset() noexcept { fifo.reset(); }

    /** Audio thread. */
    void push (const float* l, const float* r, int numSamples) noexcept
    {
        const auto scope = fifo.write (numSamples);

        if (scope.blockSize1 > 0)
        {
            std::copy (l, l + scope.blockSize1, left.begin() + scope.startIndex1);
            std::copy (r, r + scope.blockSize1, right.begin() + scope.startIndex1);
        }

        if (scope.blockSize2 > 0)
        {
            std::copy (l + scope.blockSize1, l + scope.blockSize1 + scope.blockSize2, left.begin() + scope.startIndex2);
            std::copy (r + scope.blockSize1, r + scope.blockSize1 + scope.blockSize2, right.begin() + scope.startIndex2);
        }

        const auto written = scope.blockSize1 + scope.blockSize2;

        if (written < numSamples)
            dropped.fetch_add (numSamples - written, std::memory_order_relaxed);
    }

    /** Analysis thread: up to `maxSamples` of what is queued. Returns how many. */
    int pop (float* l, float* r, int maxSamples) noexcept
    {
        const auto scope = fifo.read (maxSamples);

        if (scope.blockSize1 > 0)
        {
            std::copy (left.begin() + scope.startIndex1, left.begin() + scope.startIndex1 + scope.blockSize1, l);
            std::copy (right.begin() + scope.startIndex1, right.begin() + scope.startIndex1 + scope.blockSize1, r);
        }

        if (scope.blockSize2 > 0)
        {
            std::copy (left.begin() + scope.startIndex2, left.begin() + scope.startIndex2 + scope.blockSize2, l + scope.blockSize1);
            std::copy (right.begin() + scope.startIndex2, right.begin() + scope.startIndex2 + scope.blockSize2, r + scope.blockSize1);
        }

        return scope.blockSize1 + scope.blockSize2;
    }

    /** How many samples have been dropped since prepare(). */
    int getDropped() const noexcept { return dropped.load (std::memory_order_relaxed); }

private:
    juce::AbstractFifo fifo { 2 };
    std::vector<float> left, right;
    std::atomic<int> dropped { 0 };
};

} // namespace proref::engine
