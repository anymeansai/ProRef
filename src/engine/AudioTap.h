#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <atomic>
#include <vector>

namespace proref::engine
{

/** A stereo queue from the audio thread to the analysis thread. The audio thread never waits:
    if the queue is full, because the analysis thread is being starved, what does not fit is
    dropped and counted.

    A queue can be asked to keep the two sides of such a gap apart, for a reader that has to know
    where samples are missing (the capture a dynamics match is made from: it fades the join).
    Once it has dropped anything it then takes nothing more until its reader has taken everything
    from before the gap and been told of it. Without that, the reader makes room with its first
    piece, the audio thread fills that room with what it plays now, and further on the reader
    finds samples from after the gap straight behind samples from before it, with nothing to say
    where one ends and the other starts.
*/
class AudioTap
{
public:
    /** Room for this many samples. Not while either end is in use. A queue that keeps its gaps
        apart is read with popAll().
    */
    void prepare (int capacity, bool keepGapsApart = false)
    {
        fifo.setTotalSize (capacity + 1);
        left.assign (static_cast<size_t> (capacity + 1), 0.0f);
        right.assign (static_cast<size_t> (capacity + 1), 0.0f);
        dropped.store (0);
        keepsGapsApart = keepGapsApart;
        gapOpen.store (false);
    }

    /** Forgets what is queued. Not while either end is in use. */
    void reset() noexcept
    {
        fifo.reset();
        gapOpen.store (false);
    }

    /** Audio thread. */
    void push (const float* l, const float* r, int numSamples) noexcept
    {
        // Behind a gap the reader has not come to yet: these samples belong to the gap as well.
        if (gapOpen.load (std::memory_order_acquire))
        {
            dropped.fetch_add (numSamples, std::memory_order_relaxed);
            return;
        }

        int written = 0;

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

            written = scope.blockSize1 + scope.blockSize2;
        }

        if (written < numSamples)
        {
            dropped.fetch_add (numSamples - written, std::memory_order_relaxed);

            // Only now, with the samples that did fit in the reader's sight (the scope above has
            // closed): a reader that sees the gap open and then finds the queue empty has had
            // everything from before the gap.
            if (keepsGapsApart)
                gapOpen.store (true, std::memory_order_release);
        }
    }

    /** Audio thread: how many samples would fit now. There may be more room by the time they are
        pushed, never less: only the reader takes any out.
    */
    int getFreeSpace() const noexcept { return fifo.getFreeSpace(); }

    /** Analysis thread: how many samples are queued now. */
    int getQueued() const noexcept { return fifo.getNumReady(); }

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

    /** Analysis thread: everything that is queued, in pieces of `maxSamples` at the most. Each
        piece is put in `l` and `r` and `take (count)` is called for it. In a queue that keeps its
        gaps apart, `lost()` is called where samples are missing: after the last piece from
        before the gap, and before anything from after it can be queued.
    */
    template <typename Take, typename Lost>
    void popAll (float* l, float* r, int maxSamples, Take&& take, Lost&& lost)
    {
        for (;;)
        {
            // Asked before the pop, not after. A gap that was open by now has let nothing in
            // since, so a pop that finds nothing has found the end of what came before it. Asked
            // afterwards, the gap could have opened behind samples this pop did not see.
            const auto gapWasOpen = gapOpen.load (std::memory_order_acquire);
            const auto count = pop (l, r, maxSamples);

            if (count > 0)
            {
                take (count);
                continue;
            }

            if (gapWasOpen)
            {
                lost();
                gapOpen.store (false, std::memory_order_release);
            }

            return;
        }
    }

    /** How many samples have been dropped since prepare(). */
    int getDropped() const noexcept { return dropped.load (std::memory_order_relaxed); }

private:
    juce::AbstractFifo fifo { 2 };
    std::vector<float> left, right;
    std::atomic<int> dropped { 0 };
    std::atomic<bool> gapOpen { false };        // samples were dropped, and the reader has not been told yet
    bool keepsGapsApart = false;
};

} // namespace proref::engine
