#include "ReferencePlayer.h"

#include <algorithm>
#include <cmath>

namespace proref::reference
{
namespace
{
    std::uint64_t packRegion (int start, int end) noexcept
    {
        return ((static_cast<std::uint64_t> (static_cast<std::uint32_t> (start)) << 32) | static_cast<std::uint32_t> (end)) + 1u;
    }
}

ReferencePlayer::ReferencePlayer() = default;

ReferencePlayer::~ReferencePlayer()
{
    // The audio thread has stopped: what it still held is freed here.
    delete voice.source;

    if (tail.source != voice.source)
        delete tail.source;

    if (stranded != voice.source && stranded != tail.source)
        delete stranded;
}

void ReferencePlayer::prepare (double sampleRate)
{
    fadeLength = std::max (8, static_cast<int> (std::lround (sampleRate * 0.010)));
    fadeStep = 1.0f / static_cast<float> (fadeLength);
    playGain = playing.load() ? 1.0f : 0.0f;
    tail.gain = 0.0f;
    pendingJump = -1;
    wasAudible = false;
}

void ReferencePlayer::setAudio (ReferenceAudio::Ptr audio, int start, int end)
{
    regionRequest.store (0, std::memory_order_release);
    seekRequest.store (-1, std::memory_order_release);
    handoff.give ({ std::move (audio), start, end });
}

void ReferencePlayer::setRegion (int start, int end) noexcept
{
    regionRequest.store (packRegion (start, end), std::memory_order_release);
}

void ReferencePlayer::release (Handoff::Node* node) noexcept
{
    if (node == nullptr || node == voice.source || node == tail.source)
        return;

    // The queue back is only ever full if nobody has collected for dozens of changes; the node
    // then waits here for the next chance, and the one that was waiting goes first.
    if (stranded != nullptr && stranded != node && handoff.handBack (stranded))
        stranded = nullptr;

    if (! handoff.handBack (node))
    {
        jassert (stranded == nullptr);
        stranded = node;
    }
}

bool ReferencePlayer::beginBlock() noexcept
{
    if (stranded != nullptr && handoff.handBack (stranded))
        stranded = nullptr;

    if (auto* incoming = handoff.take())
    {
        // The old reference fades out under the new one (or under nothing).
        auto* finished = tail.source;
        tail = voice;
        voice = { incoming, incoming->value.regionStart, 0.0f };
        regionStart = incoming->value.regionStart;
        regionEnd = incoming->value.regionEnd;
        pendingJump = -1;

        if (finished != tail.source)
            release (finished);

        if (! wasAudible)
        {
            // Nothing is heard: no need to fade anything.
            auto* old = tail.source;
            tail = {};
            release (old);
        }
    }

    const auto hasAudio = voice.source != nullptr && voice.source->value.audio != nullptr;
    ready.store (hasAudio, std::memory_order_release);

    if (! hasAudio)
        return false;

    if (const auto packed = regionRequest.exchange (0, std::memory_order_acq_rel); packed != 0)
    {
        const auto length = voice.source->value.audio->getNumSamples();
        regionStart = juce::jlimit (0, length, static_cast<int> ((packed - 1u) >> 32));
        regionEnd = juce::jlimit (regionStart, length, static_cast<int> ((packed - 1u) & 0xffffffffu));
    }

    return true;
}

void ReferencePlayer::jumpTo (std::int64_t newPosition) noexcept
{
    if (tail.gain > 0.0f)
    {
        // One crossfade at a time: this jump waits for the one in progress, a few milliseconds.
        pendingJump = newPosition;
        return;
    }

    auto* finished = tail.source;
    tail = voice;
    voice.position = newPosition;
    voice.gain = 0.0f;
    pendingJump = -1;

    if (finished != tail.source)
        release (finished);
}

bool ReferencePlayer::render (float* left, float* right, int numSamples, bool audible, const Transport& transport) noexcept
{
    // With no reference (none loaded, or the one that was has just been taken away) only what is
    // still fading out is played.
    const auto* audio = voice.source != nullptr ? voice.source->value.audio.get() : nullptr;

    if (audio == nullptr && (tail.gain <= 0.0f || ! audible))
    {
        auto* finished = tail.source;
        tail = {};
        release (finished);
        wasAudible = audible;
        position.store (0, std::memory_order_release);
        return false;
    }

    const auto length = audio != nullptr ? static_cast<std::int64_t> (audio->getNumSamples()) : 0;
    const auto currentMode = static_cast<PlayMode> (mode.load (std::memory_order_acquire));
    const auto synced = currentMode == PlayMode::sync && transport.known;
    const auto shouldPlay = playing.load (std::memory_order_acquire) && (! synced || transport.playing);

    // The loop: from the region's start to its end, the last few milliseconds of each pass
    // crossfaded into the start of the next. A region too short for that loops without the fade.
    const auto loopLength = static_cast<std::int64_t> (regionEnd) - regionStart;
    const auto fade = static_cast<std::int64_t> (loopLength >= 4 * fadeLength ? fadeLength : 0);
    const auto loopPoint = static_cast<std::int64_t> (regionEnd) - fade;     // where the next pass starts to come in
    const auto looping = ! synced && loopLength > 0 && audio != nullptr;

    const auto becameAudible = audible && ! wasAudible;
    wasAudible = audible;

    // Where should it be?
    auto seekTo = static_cast<std::int64_t> (seekRequest.exchange (-1, std::memory_order_acq_rel));

    if (synced)
    {
        seekTo = -1;

        if (transport.playing && voice.position != transport.timeInSamples)
            seekTo = transport.timeInSamples;
    }
    else
    {
        if (seekTo >= 0)
            seekTo = juce::jlimit (static_cast<std::int64_t> (regionStart), std::max (static_cast<std::int64_t> (regionStart), loopPoint - fade - 1), seekTo);
        else if (becameAudible && currentMode == PlayMode::cue)
            seekTo = regionStart;
        else if (looping && (voice.position < regionStart || voice.position >= regionEnd) && pendingJump < 0)
            seekTo = regionStart;       // the region moved away from under it
    }

    if (! audible)
    {
        // Nothing to write. Time passes only in the modes that say so.
        auto* finished = tail.source;
        tail = {};
        release (finished);
        voice.gain = 1.0f;
        pendingJump = -1;
        playGain = shouldPlay ? 1.0f : 0.0f;

        if (seekTo >= 0)
        {
            voice.position = seekTo;
        }
        else if (currentMode == PlayMode::free && shouldPlay && looping)
        {
            voice.position += numSamples;
            const auto pass = loopPoint - regionStart;

            if (voice.position >= loopPoint && pass > 0)
                voice.position = regionStart + (voice.position - loopPoint) % pass;
        }

        position.store (static_cast<int> (juce::jlimit (static_cast<std::int64_t> (0), length, voice.position)), std::memory_order_release);
        return false;
    }

    if (becameAudible)
    {
        // It was not heard a moment ago, so there is nothing to crossfade from: just be there.
        tail.gain = 0.0f;
        voice.gain = 1.0f;
        pendingJump = -1;

        if (seekTo >= 0)
        {
            voice.position = seekTo;
            seekTo = -1;
        }
    }

    if (seekTo >= 0)
        jumpTo (seekTo);

    const float* channels[2] = { audio != nullptr ? audio->getChannel (0) : nullptr, audio != nullptr ? audio->getChannel (1) : nullptr };
    const auto playTarget = shouldPlay ? 1.0f : 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        if (tail.gain <= 0.0f)
        {
            if (pendingJump >= 0)
                jumpTo (pendingJump);
            else if (looping && voice.position >= loopPoint && playGain > 0.0f)
                jumpTo (regionStart);
        }

        float l = 0.0f, r = 0.0f;

        if (voice.position >= 0 && voice.position < length)
        {
            l = channels[0][voice.position] * voice.gain;
            r = channels[1][voice.position] * voice.gain;
        }

        if (tail.gain > 0.0f)
        {
            // (Looked up each time: a jump just above may have made the voice the tail.)
            const auto* tailAudio = tail.source != nullptr ? tail.source->value.audio.get() : nullptr;

            if (tailAudio != nullptr && tail.position >= 0 && tail.position < tailAudio->getNumSamples())
            {
                l += tailAudio->getChannel (0)[tail.position] * tail.gain;
                r += tailAudio->getChannel (1)[tail.position] * tail.gain;
            }

            tail.gain = std::max (0.0f, tail.gain - fadeStep);
        }

        left[i] = l * playGain;
        right[i] = r * playGain;

        voice.gain = std::min (1.0f, voice.gain + fadeStep);

        // Paused, it fades out and then stands still.
        if (playGain < playTarget)
            playGain = std::min (playTarget, playGain + fadeStep);
        else if (playGain > playTarget)
            playGain = std::max (playTarget, playGain - fadeStep);

        if (playGain > 0.0f)
        {
            ++voice.position;
            ++tail.position;
        }
    }

    if (tail.gain <= 0.0f && tail.source != nullptr)
    {
        auto* finished = tail.source;
        tail = {};
        release (finished);
    }

    position.store (static_cast<int> (juce::jlimit (static_cast<std::int64_t> (0), length, voice.position)), std::memory_order_release);
    return true;
}

} // namespace proref::reference
