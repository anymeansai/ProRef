#include "CaptureBuffer.h"

#include "dsp/Fault.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace proref::engine
{

void CaptureBuffer::prepare (double sampleRate)
{
    const juce::ScopedLock sl (lock);

    rate = sampleRate;
    capacity = std::max<std::int64_t> (1, static_cast<std::int64_t> (std::llround (seconds * sampleRate)));
    blockSize = std::max (1, static_cast<int> (std::lround (blockSeconds * sampleRate)));
    fadeSamples = std::clamp (static_cast<int> (std::lround (fadeSeconds * sampleRate)), 1, blockSize);

    // A minute of stereo is tens of megabytes: it is only made again when its size is another.
    // What it held is forgotten either way, since nothing before `written` can be read.
    for (auto& channel : ring)
    {
        if (channel.size() != static_cast<size_t> (capacity))
        {
            // The old minute is given back first. A vector that is only told its new size keeps
            // the memory of the largest it has ever been (a minute at 192 kHz, 92 MB, for as long
            // as the plug-in is loaded, though the project now runs at 44.1), and where it grows
            // it holds the old and the new for a moment.
            std::vector<float>().swap (channel);
            channel.assign (static_cast<size_t> (capacity), 0.0f);
        }
    }

    for (auto& channel : block)
        channel.assign (static_cast<size_t> (blockSize), 0.0f);

    written = 0;
    oldest = 0;
    filled = 0;
    silentBlocks = 0;
    broken = false;
    afterFault = false;
    lastToGo = false;

    // Whoever held the buffer held the one before this: it can read nothing more, and its
    // release is not counted against those who freeze this one.
    holds = 0;
    ++generation;
}

void CaptureBuffer::write (const float* left, const float* right, int numSamples)
{
    const juce::ScopedLock sl (lock);

    if (blockSize <= 0)
        return;

    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (numSamples - done, blockSize - filled);
        std::copy (left + done, left + done + count, block[0].begin() + filled);
        std::copy (right + done, right + done + count, block[1].begin() + filled);
        filled += count;
        done += count;

        if (filled == blockSize)
        {
            keepBlock();
            filled = 0;
        }
    }
}

void CaptureBuffer::keepBlock()
{
    // Silent: nothing in it reaches -80 dBFS. Sound: nothing in it is beyond what sound can be.
    // (Both are written so that a sample that is not a number fails them: its block is neither
    // a pause nor music.)
    auto silent = true, sound = true;

    for (const auto& channel : block)
    {
        for (const auto sample : channel)
        {
            silent = silent && std::abs (sample) < silentPeak;
            sound = sound && dsp::canBeSound (sample);
        }
    }

    const auto size = static_cast<std::int64_t> (blockSize);

    // A fault ahead of the plug-in (a filter gone unstable, memory nobody wrote to) is not my
    // mix, and its block is left out as the rest of a long pause is. The solver hangs its gates
    // on the mean of what it is given: with one sample of a million in the minute every bar of
    // music lies under them, and MATCH says that there is too little of my mix.
    if (! sound)
    {
        // A fault does not begin at a block's first sample. A filter on its way out of control
        // is far louder than the music for some milliseconds before it is past +40 dBFS, and
        // that part lies in the block before: if that block is the last one kept, it is taken
        // out again. (Where it was itself joined to what lies before it, that end is faded a
        // second time at the next join: quieter than one fade makes it, and as smooth.)
        if (! broken && kept() >= size)
        {
            // (If it was a block of a pause, the pause is as long as it was before it.)
            silentBlocks = std::max (0, silentBlocks - 1);

            // Nothing changes under a reader: while anyone reads, it goes when the last of
            // them lets go. (Nothing is kept until then, so it is still the last block.)
            if (holds == 0)
                written -= size;
            else
                lastToGo = true;
        }

        afterFault = true;
        broken = true;
        return;
    }

    // Nor does a fault end at a block's last sample: the block after it goes as well. (What is
    // kept next is joined to what was kept before the fault: that was marked with the fault.)
    if (std::exchange (afterFault, false))
        return;

    // The first half second of a pause is kept, as the music's own breath. The rest is left out.
    if (silent && silentBlocks >= pauseBlocks)
    {
        broken = true;
        return;
    }

    silentBlocks = silent ? silentBlocks + 1 : 0;

    // Nothing is written while anyone reads. What arrives meanwhile is lost to the capture.
    if (holds > 0)
    {
        broken = true;
        return;
    }

    if (broken)
    {
        // This block does not follow the last one kept. Each side of the join is brought to
        // nothing over two milliseconds, so that the bands a match is made from do not hear a
        // click where two pieces of music meet.
        const auto tail = std::min (static_cast<std::int64_t> (fadeSamples), kept());

        for (std::int64_t k = 0; k < tail; ++k)
        {
            const auto at = static_cast<size_t> ((written - tail + k) % capacity);
            const auto gain = static_cast<float> (tail - 1 - k) / static_cast<float> (tail);
            ring[0][at] *= gain;
            ring[1][at] *= gain;
        }

        for (int k = 0; k < fadeSamples; ++k)
        {
            const auto gain = static_cast<float> (k) / static_cast<float> (fadeSamples);
            block[0][static_cast<size_t> (k)] *= gain;
            block[1][static_cast<size_t> (k)] *= gain;
        }

        broken = false;
    }

    // Into the ring, in two pieces where it comes round.
    const auto at = written % capacity;
    const auto first = std::min (size, capacity - at);

    for (size_t c = 0; c < ring.size(); ++c)
    {
        std::copy (block[c].begin(), block[c].begin() + first, ring[c].begin() + at);
        std::copy (block[c].begin() + first, block[c].end(), ring[c].begin());
    }

    written += size;
    oldest = std::max (oldest, written - capacity);
}

void CaptureBuffer::splice()
{
    const juce::ScopedLock sl (lock);

    // The part of a block that was waiting belongs before the gap, and what comes next after it:
    // the two cannot make one block. It is a fiftieth of a second at the most.
    filled = 0;
    broken = true;
}

CaptureBuffer::Hold CaptureBuffer::freeze()
{
    const juce::ScopedLock sl (lock);

    ++holds;

    Hold hold;
    hold.first = oldest;
    hold.count = kept();
    hold.generation = generation;
    return hold;
}

void CaptureBuffer::release (const Hold& hold)
{
    const juce::ScopedLock sl (lock);

    // A hold from before the last prepare() was let go by that prepare().
    if (hold.generation != generation)
        return;

    holds = std::max (0, holds - 1);

    // The block before a fault that came while the buffer was held: see keepBlock().
    if (holds == 0 && std::exchange (lastToGo, false))
        written -= static_cast<std::int64_t> (blockSize);
}

bool CaptureBuffer::read (const Hold& hold, std::int64_t offset, float* left, float* right, int numSamples) const
{
    const juce::ScopedLock sl (lock);

    // Only what was frozen may be read: by a hold of this buffer as it is now, while it is still
    // frozen, and inside what the hold says there is.
    if (capacity <= 0 || hold.generation != generation || holds <= 0 || hold.first != oldest || hold.count != kept())
        return false;

    if (numSamples < 0 || numSamples > maxRead || offset < 0 || offset > hold.count - numSamples)
        return false;

    const auto at = (hold.first + offset) % capacity;
    const auto first = std::min (static_cast<std::int64_t> (numSamples), capacity - at);
    const std::array<float*, 2> destination { left, right };

    for (size_t c = 0; c < ring.size(); ++c)
    {
        std::copy (ring[c].begin() + at, ring[c].begin() + at + first, destination[c]);
        std::copy (ring[c].begin(), ring[c].begin() + (numSamples - first), destination[c] + first);
    }

    return true;
}

double CaptureBuffer::getSeconds() const
{
    const juce::ScopedLock sl (lock);
    return rate > 0.0 ? static_cast<double> (kept()) / rate : 0.0;
}

} // namespace proref::engine
