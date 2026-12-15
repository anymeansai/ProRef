#pragma once

#include "ReferenceAudio.h"
#include "engine/RealtimeHandoff.h"

#include <atomic>
#include <cstdint>

namespace proref::reference
{

/** How the reference moves through time. */
enum class PlayMode
{
    latch = 0,      // moves on only while it is heard, so B picks up where it was left
    cue,            // starts from the region's start every time B is switched to
    sync,           // follows the host's timeline: file time is song time
    free            // runs on, looping the region, heard or not
};

/** Plays the active reference on the audio thread.

    It loops the region with a 10 ms crossfade, and every other jump (a seek, a new region, a new
    file, pause) is crossfaded over the same time, so nothing it does can click. The audio it
    plays is handed to it, and handed back for freeing, without the audio thread allocating,
    freeing or waiting.
*/
class ReferencePlayer
{
public:
    ReferencePlayer();
    ~ReferencePlayer();

    //==============================================================================
    // Any thread but the audio thread (one at a time).

    /** Before audio starts, and whenever the sample rate changes. Not while the audio thread runs. */
    void prepare (double sampleRate);

    /** The reference to play from now on, with its region in samples; nullptr for none. */
    void setAudio (ReferenceAudio::Ptr audio, int regionStart, int regionEnd);

    /** A new region for the reference that is playing. */
    void setRegion (int regionStart, int regionEnd) noexcept;

    /** Moves to a sample of the reference. */
    void seek (int sample) noexcept { seekRequest.store (sample, std::memory_order_release); }

    void setPlaying (bool shouldPlay) noexcept { playing.store (shouldPlay, std::memory_order_release); }
    bool isPlaying() const noexcept { return playing.load (std::memory_order_acquire); }

    void setMode (PlayMode newMode) noexcept { mode.store (static_cast<int> (newMode), std::memory_order_release); }

    /** Where the reference is, in samples; and whether the audio thread has a reference to play. */
    int getPosition() const noexcept { return position.load (std::memory_order_acquire); }
    bool isReady() const noexcept { return ready.load (std::memory_order_acquire); }

    /** Frees audio the audio thread has finished with. Call now and then. */
    void collectGarbage() { handoff.collect(); }

    //==============================================================================
    // The audio thread.

    /** What the host says about its transport this block. */
    struct Transport
    {
        bool known = false;
        bool playing = false;
        std::int64_t timeInSamples = 0;
    };

    /** Takes up a newly given reference and returns whether there is one to play. Once a block,
        before render().
    */
    bool beginBlock() noexcept;

    /** Writes the next `numSamples` of the reference. `audible` says whether any of it will be
        heard: when not, nothing is written and only time moves, as the mode says. Returns true if
        the buffers were written.
    */
    bool render (float* left, float* right, int numSamples, bool audible, const Transport&) noexcept;

private:
    struct Source
    {
        ReferenceAudio::Ptr audio;
        int regionStart = 0, regionEnd = 0;
    };

    using Handoff = engine::RealtimeHandoff<Source>;

    struct Voice
    {
        Handoff::Node* source = nullptr;
        std::int64_t position = 0;
        float gain = 0.0f;
    };

    void jumpTo (std::int64_t newPosition) noexcept;
    void release (Handoff::Node*) noexcept;

    Handoff handoff;

    std::atomic<std::uint64_t> regionRequest { 0 };     // start and end packed, plus one so that zero means none
    std::atomic<int> seekRequest { -1 };
    std::atomic<bool> playing { true };
    std::atomic<int> mode { 0 };
    std::atomic<int> position { 0 };
    std::atomic<bool> ready { false };

    // The audio thread's own.
    Voice voice, tail;              // what plays, and what is fading out under it
    Handoff::Node* stranded = nullptr;      // a node the queue had no room for yet
    int regionStart = 0, regionEnd = 0;
    int fadeLength = 480;
    float fadeStep = 1.0f / 480.0f;
    float playGain = 1.0f;          // falls to nothing while paused
    std::int64_t pendingJump = -1;
    bool wasAudible = false;
};

} // namespace proref::reference
