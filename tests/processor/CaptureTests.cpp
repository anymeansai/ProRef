// The capture a dynamics match is made from: the last minute of my input that sounded, as audio.
// Pauses are cut to half a second, nothing is written while a reader holds it, a hold from before a
// prepare can do no harm, what is kept does not depend on how it was fed, and the plug-in fills it
// with its input as it arrived (docs/BUILD_PLAN.md, 1.5).

#include "TestFramework.h"
#include "dsp/Signals.h"

#include "PluginProcessor.h"
#include "engine/CaptureBuffer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

using namespace proref;
using engine::CaptureBuffer;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int block = 960;              // a fiftieth of a second
    constexpr int fade = 96;                // two milliseconds
    constexpr double codeStep = 1.0e-7;

    /** A sample that says which sample it is: sound from 0.25 up, never near silence. */
    float coded (std::int64_t index)
    {
        return static_cast<float> (0.25 + codeStep * static_cast<double> (index));
    }

    std::int64_t decoded (float sample)
    {
        return static_cast<std::int64_t> (std::llround ((static_cast<double> (sample) - 0.25) / codeStep));
    }

    /** `count` samples from `first` on: coded where `sounds` says so, silence elsewhere. The right
        channel is the left one upside down.
    */
    template <typename Sounds>
    signals::Stereo codedSignal (std::int64_t first, int count, Sounds&& sounds)
    {
        signals::Stereo s;
        s.left.resize (static_cast<size_t> (count));
        s.right.resize (static_cast<size_t> (count));

        for (int i = 0; i < count; ++i)
        {
            const auto index = first + i;
            const auto value = sounds (index) ? coded (index) : 0.0f;
            s.left[static_cast<size_t> (i)] = value;
            s.right[static_cast<size_t> (i)] = -value;
        }

        return s;
    }

    void write (CaptureBuffer& capture, const signals::Stereo& s, int pieces = 8192)
    {
        for (int start = 0; start < s.size(); start += pieces)
            capture.write (s.left.data() + start, s.right.data() + start, std::min (pieces, s.size() - start));
    }

    /** Everything a hold may read, in reads of the largest size allowed. Empty if a read fails. */
    signals::Stereo readAll (const CaptureBuffer& capture, const CaptureBuffer::Hold& hold)
    {
        signals::Stereo s;
        s.left.resize (static_cast<size_t> (hold.count));
        s.right.resize (static_cast<size_t> (hold.count));

        for (std::int64_t offset = 0; offset < hold.count; offset += CaptureBuffer::maxRead)
        {
            const auto count = static_cast<int> (std::min<std::int64_t> (CaptureBuffer::maxRead, hold.count - offset));

            if (! capture.read (hold, offset, s.left.data() + offset, s.right.data() + offset, count))
                return {};
        }

        return s;
    }

    bool sameBits (const signals::Stereo& a, const signals::Stereo& b)
    {
        return a.left.size() == b.left.size() && a.right.size() == b.right.size()
            && std::memcmp (a.left.data(), b.left.data(), sizeof (float) * a.left.size()) == 0
            && std::memcmp (a.right.data(), b.right.data(), sizeof (float) * a.right.size()) == 0;
    }

    /** What a capture is found to hold: how long its pauses are, and whether every sample of
        sound is the one after the one before it.
    */
    struct Found
    {
        std::vector<int> pauses;            // the length of each silence of more than a few samples, in samples
        std::int64_t firstIndex = -1, lastIndex = -1;
        int outOfOrder = 0;                 // sounding samples that do not follow the one before them
        int notMirrored = 0;                // samples whose right channel is not the left one upside down
        int jumps = 0;                      // joins with no pause at them, where sound that was written is missing
    };

    Found look (const signals::Stereo& kept)
    {
        Found found;
        const auto size = static_cast<int> (kept.left.size());

        // How far each sample is from the nearest sample of silence on either side: within two
        // milliseconds of one, a sample may be on its way down to a join or up from it, and no
        // longer says which sample it was.
        std::vector<int> sinceSilence (kept.left.size()), untilSilence (kept.left.size());

        for (int n = 0, since = fade + 1; n < size; ++n)
        {
            const auto l = kept.left[static_cast<size_t> (n)];
            since = (l < 0.0f || l > 0.0f) ? std::min (since + 1, fade + 1) : 0;
            sinceSilence[static_cast<size_t> (n)] = since;
        }

        for (int n = size - 1, until = fade + 1; n >= 0; --n)
        {
            const auto l = kept.left[static_cast<size_t> (n)];
            until = (l < 0.0f || l > 0.0f) ? std::min (until + 1, fade + 1) : 0;
            untilSilence[static_cast<size_t> (n)] = until;
        }

        int silent = 0;                     // samples of silence in a row, up to here
        int lastPlace = -1;                 // where the last sample that could be read was
        auto pauseSince = false;            // a silence of more than a join since then

        for (int n = 0; n < size; ++n)
        {
            const auto at = static_cast<size_t> (n);
            const auto l = kept.left[at], r = kept.right[at];

            if (l < -r || l > -r)
                ++found.notMirrored;

            if (sinceSilence[at] == 0)
            {
                ++silent;
                continue;
            }

            if (silent > 2)
            {
                found.pauses.push_back (silent);
                pauseSince = true;
            }

            silent = 0;

            if (sinceSilence[at] <= fade || untilSilence[at] <= fade)
                continue;

            const auto index = decoded (l);

            if (found.firstIndex < 0)
                found.firstIndex = index;

            if (lastPlace >= 0)
            {
                const auto stepInCapture = static_cast<std::int64_t> (n - lastPlace);
                const auto stepInInput = index - found.lastIndex;

                // Side by side in the capture: side by side in what was written. After a join:
                // later, by at least as much as the capture moved on.
                if (stepInCapture == 1 ? stepInInput != 1 : stepInInput < stepInCapture)
                    ++found.outOfOrder;

                if (stepInCapture > 1 && ! pauseSince && stepInInput > stepInCapture)
                    ++found.jumps;
            }

            lastPlace = n;
            found.lastIndex = index;
            pauseSince = false;
        }

        if (silent > 2)
            found.pauses.push_back (silent);

        return found;
    }

    juce::AudioBuffer<float> toBuffer (const signals::Stereo& s)
    {
        juce::AudioBuffer<float> buffer (2, s.size());
        buffer.copyFrom (0, 0, s.left.data(), s.size());
        buffer.copyFrom (1, 0, s.right.data(), s.size());
        return buffer;
    }
}

PROREF_TEST (captureKeepsTheLastMinuteThatSounded)
{
    // Seven stretches of ten seconds of sound with five seconds of silence between them: a
    // hundred seconds in all, seventy of them sound. Once on the capture's own blocks, and once
    // 100 samples off them.
    constexpr int soundSamples = 480000, silenceSamples = 240000, period = soundSamples + silenceSamples;
    constexpr int total = 7 * soundSamples + 6 * silenceSamples;

    for (const auto shift : { 0, 100 })
    {
        const auto sounds = [shift] (std::int64_t index)
        {
            return index >= shift && (index - shift) % period < soundSamples;
        };

        CaptureBuffer capture;
        capture.prepare (rate);
        CHECK_NEAR (capture.getSeconds(), 0.0, 0.0);

        write (capture, codedSignal (0, total + shift, sounds));

        // A minute, and no more.
        CHECK_NEAR (capture.getSeconds(), 60.0, 0.0);

        const auto hold = capture.freeze();
        CHECK (hold.count == static_cast<std::int64_t> (60.0 * rate));
        const auto kept = readAll (capture, hold);
        CHECK (kept.size() == static_cast<int> (60.0 * rate));

        // Its pauses are half a second long (and whatever silence the blocks at either end of
        // one hold beside their sound: under a fiftieth of a second each).
        const auto found = look (kept);
        CHECK_MSG (found.pauses.size() == 5, found.pauses.size() << " pauses in the minute");

        for (size_t i = 0; i < found.pauses.size(); ++i)
            CHECK_MSG (found.pauses[i] >= 25 * block && found.pauses[i] <= 27 * block + 1, "pause " << i << " is " << found.pauses[i] << " samples");

        // The sound is all there, in order, each sample as it was written; nothing is missing
        // but in the pauses; and the newest of it is the last that sounded.
        CHECK (found.notMirrored == 0);
        CHECK_MSG (found.outOfOrder == 0 && found.jumps == 0, found.outOfOrder << " samples out of order, " << found.jumps << " joins with sound missing");
        CHECK (found.firstIndex > 0);
        CHECK_MSG (found.lastIndex >= total + shift - 1 - block && found.lastIndex <= total + shift - 1,
                   "the newest sample kept is " << found.lastIndex << " of " << total + shift);

        // Frozen while it is held: more sound arrives, and nothing changes.
        write (capture, codedSignal (total + shift, 5 * 48000, [] (std::int64_t) { return true; }));
        CHECK_NEAR (capture.getSeconds(), 60.0, 0.0);
        CHECK (sameBits (readAll (capture, hold), kept));

        // A read keeps to what the hold says there is, and to the most a read may be.
        std::vector<float> left (static_cast<size_t> (CaptureBuffer::maxRead) + 1), right (left.size());
        CHECK (capture.read (hold, hold.count - 10, left.data(), right.data(), 10));
        CHECK (! capture.read (hold, hold.count - 10, left.data(), right.data(), 11));
        CHECK (! capture.read (hold, -1, left.data(), right.data(), 10));
        CHECK (! capture.read (hold, 0, left.data(), right.data(), -1));
        CHECK (! capture.read (hold, 0, left.data(), right.data(), CaptureBuffer::maxRead + 1));
        CHECK (capture.read (hold, 0, left.data(), right.data(), CaptureBuffer::maxRead));
        CHECK (capture.read (hold, hold.count, left.data(), right.data(), 0));

        // Released, it is written again; what arrived while it was held is not in it, and the
        // hold that was released reads nothing more.
        capture.release (hold);
        CHECK (! capture.read (hold, 0, left.data(), right.data(), 10));
        write (capture, codedSignal (total + shift + 5 * 48000, 2 * 48000, [] (std::int64_t) { return true; }));

        const auto second = capture.freeze();
        const auto later = readAll (capture, second);
        const auto foundLater = look (later);
        CHECK (second.first > hold.first);
        CHECK_MSG (foundLater.lastIndex >= total + shift + 7 * 48000 - 1 - block, "the newest sample kept is " << foundLater.lastIndex);
        CHECK_MSG (foundLater.jumps == 1 && foundLater.outOfOrder == 0, foundLater.jumps << " joins with sound missing, " << foundLater.outOfOrder << " samples out of order");

        // The old hold is of a minute that has moved on: it reads nothing, though the buffer is held.
        CHECK (! capture.read (hold, 0, left.data(), right.data(), 10));

        // After a prepare nothing is kept, and a hold from before reads nothing.
        capture.prepare (rate);
        CHECK_NEAR (capture.getSeconds(), 0.0, 0.0);
        CHECK (! capture.read (second, 0, left.data(), right.data(), 10));
        CHECK (! capture.read (second, 0, left.data(), right.data(), 0));
        capture.release (second);
    }
}

PROREF_TEST (captureHoldsSurviveAPrepare)
{
    const auto sound = codedSignal (0, 48000, [] (std::int64_t) { return true; });

    CaptureBuffer capture;
    capture.prepare (rate);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);

    // Held, then prepared again (the host changed the sample rate while a match was being
    // worked out): the buffer is no longer held, and it is written from nothing.
    const auto old = capture.freeze();
    capture.prepare (rate);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);

    // The old hold is released late. That must not count against the next one: the second
    // freeze still stops the writer.
    capture.release (old);
    const auto fresh = capture.freeze();
    CHECK (fresh.generation != old.generation);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);
    CHECK (sameBits (readAll (capture, fresh), sound));

    // Nor does a release too many: the count of holds never goes under nothing, so the freeze
    // after it stops the writer as well.
    capture.release (fresh);
    capture.release (fresh);
    capture.release (old);
    const auto third = capture.freeze();
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);

    // Two readers at once: it is written again only when both have let go.
    const auto fourth = capture.freeze();
    capture.release (third);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);
    capture.release (fourth);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 2.0, 0.0);

    // A hold from before a prepare, let go while a newer reader holds the buffer, does not let
    // the writer in: the newer reader still has what it froze.
    const auto before = capture.freeze();
    capture.prepare (rate);
    write (capture, sound);
    const auto after = capture.freeze();
    capture.release (before);
    write (capture, sound);
    CHECK_NEAR (capture.getSeconds(), 1.0, 0.0);
    CHECK (sameBits (readAll (capture, after), sound));
    capture.release (after);

    // At another rate it holds a minute of that rate.
    capture.prepare (96000.0);
    const auto fast = codedSignal (0, 96000, [] (std::int64_t) { return true; });

    for (int second = 0; second < 61; ++second)
        write (capture, fast);

    CHECK_NEAR (capture.getSeconds(), 60.0, 0.0);
    const auto minute = capture.freeze();
    CHECK (minute.count == 60 * 96000);
    CHECK (minute.first == 96000);
    capture.release (minute);
}

PROREF_TEST (captureCutsOnlyWhatIsUnderMinus80)
{
    // What counts as a pause: nothing in a block reaches -80 dBFS (0.0001), on either channel.
    // Three seconds just under that are cut to half a second. Three seconds just over it are
    // music, however quiet, and so are three seconds with only one channel over it: all kept.
    struct Case { float left, right; double seconds; };
    const auto loud = codedSignal (0, 48000, [] (std::int64_t) { return true; });

    for (const auto& c : { Case { 0.00009f, -0.00009f, 2.5 }, Case { 0.00011f, -0.00011f, 5.0 }, Case { 0.0f, 0.00011f, 5.0 } })
    {
        signals::Stereo quiet;
        quiet.left.assign (3 * 48000, c.left);
        quiet.right.assign (3 * 48000, c.right);

        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, loud);
        write (capture, quiet);
        write (capture, loud);
        CHECK_MSG (std::abs (capture.getSeconds() - c.seconds) < 1.0e-9, "with " << c.left << " and " << c.right << " between two seconds of sound, "
                                                                           << capture.getSeconds() << " s are kept");
    }
}

PROREF_TEST (captureIsTheSameHoweverItIsFed)
{
    // The queue from the audio thread is emptied in pieces of whatever length has arrived. What
    // is kept is the same for all of them: sound, a long pause, sound again.
    const auto sounds = [] (std::int64_t index) { return index < 100000 || index >= 190000; };
    const auto input = codedSignal (0, 300000, sounds);
    signals::Stereo first;

    for (const auto pieces : { 8192, 1, 37, 960, 961, 300000 })
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, input, pieces);

        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);

        // Whole blocks only: what is left over waits for the rest of its block.
        CHECK (hold.count % block == 0);
        CHECK (hold.count > 200000 && hold.count < 300000);

        if (pieces == 8192)
            first = kept;
        else
            CHECK_MSG (sameBits (kept, first), "fed " << pieces << " samples at a time");
    }

    // A capture that was never prepared keeps nothing and does no harm.
    CaptureBuffer never;
    write (never, input);
    CHECK_NEAR (never.getSeconds(), 0.0, 0.0);
    const auto hold = never.freeze();
    CHECK (hold.count == 0);
    float l = 0.0f, r = 0.0f;
    CHECK (! never.read (hold, 0, &l, &r, 1));
    never.release (hold);
}

PROREF_TEST (captureFadesWhereSamplesWereLost)
{
    // A steady +0.5, and after the gap a steady -0.5: joined as they are, that is a step of one
    // from one sample to the next, which is a click in every band. Faded, no step is larger than
    // two milliseconds of fade make it.
    const auto steady = [] (float value, int count)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (count), value);
        s.right.assign (static_cast<size_t> (count), value);
        return s;
    };

    const auto largestStep = [] (const signals::Stereo& s)
    {
        auto largest = 0.0f;

        for (size_t n = 1; n < s.left.size(); ++n)
            largest = std::max ({ largest, std::abs (s.left[n] - s.left[n - 1]), std::abs (s.right[n] - s.right[n - 1]) });

        return largest;
    };

    const auto limit = 0.5f / static_cast<float> (fade) * 1.001f;

    // The queue dropped samples.
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, steady (0.5f, 10 * block + 300));       // 300 samples of a block that is never finished
        capture.splice();
        write (capture, steady (-0.5f, 10 * block));

        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);

        CHECK (hold.count == 20 * block);
        CHECK_MSG (largestStep (kept) <= limit, "largest step " << largestStep (kept) << ", limit " << limit);

        // Away from the join everything is as it was written.
        CHECK_NEAR (kept.left[static_cast<size_t> (10 * block - fade - 1)], 0.5, 0.0);
        CHECK_NEAR (kept.left[static_cast<size_t> (10 * block - 1)], 0.0, 0.0);
        CHECK_NEAR (kept.left[static_cast<size_t> (10 * block)], 0.0, 0.0);
        CHECK_NEAR (kept.left[static_cast<size_t> (10 * block + fade)], -0.5, 0.0);
    }

    // A reader held the buffer while a block arrived.
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, steady (0.5f, 10 * block));
        const auto hold = capture.freeze();
        write (capture, steady (0.25f, 3 * block));
        capture.release (hold);
        write (capture, steady (-0.5f, 10 * block));

        const auto again = capture.freeze();
        const auto kept = readAll (capture, again);
        capture.release (again);

        CHECK (again.count == 20 * block);
        CHECK_MSG (largestStep (kept) <= limit, "largest step " << largestStep (kept) << ", limit " << limit);
    }

    // Held for less than a block, nothing was lost and nothing is faded.
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, steady (0.5f, 10 * block + 100));
        const auto hold = capture.freeze();
        capture.release (hold);
        write (capture, steady (0.5f, 10 * block - 100));

        const auto again = capture.freeze();
        const auto kept = readAll (capture, again);
        capture.release (again);
        CHECK (sameBits (kept, steady (0.5f, 20 * block)));
    }
}

PROREF_TEST (plugInKeepsItsInputForTheDynamicsMatch)
{
    // Twelve seconds through the plug-in, as a host plays them: the capture holds them as they
    // arrived, bit for bit, whatever the chain does to them afterwards.
    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK_NEAR (p.getAnalysis().getRawCapture().getSeconds(), 0.0, 0.0);

    const auto input = signals::noise (12 * 48000, 21, 0.25);
    auto buffer = toBuffer (input);
    juce::MidiBuffer midi;

    for (int start = 0; start < buffer.getNumSamples(); start += 512)
    {
        juce::AudioBuffer<float> piece (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
        p.processBlock (piece, midi);
        p.getAnalysis().drain();
    }

    auto& capture = p.getAnalysis().getRawCapture();
    CHECK_NEAR (capture.getSeconds(), 12.0, 0.0);

    const auto hold = capture.freeze();
    CHECK (sameBits (readAll (capture, hold), input));
    capture.release (hold);
    CHECK (p.getAnalysis().getDroppedSamples() == 0);

    // Prepared again, the plug-in starts its minute afresh.
    p.prepareToPlay (rate, 512);
    CHECK_NEAR (capture.getSeconds(), 0.0, 0.0);
}

PROREF_TEST (captureIsJoinedWhereTheAnalysisFellBehind)
{
    // The queue from the audio thread holds a second and a half. Given three seconds at once (as
    // when the thread that empties it is kept waiting), it drops what does not fit, and the
    // capture is told: what was kept before the gap and what comes after it are joined by a fade,
    // each sample of sound still in its order.
    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);

    constexpr int total = 5 * 48000;
    const auto input = codedSignal (0, total, [] (std::int64_t) { return true; });
    auto buffer = toBuffer (input);
    juce::MidiBuffer midi;

    const auto play = [&] (int from, int to, int blockSize)
    {
        for (int start = from; start < to; start += blockSize)
        {
            juce::AudioBuffer<float> piece (buffer.getArrayOfWritePointers(), 2, start, std::min (blockSize, to - start));
            p.processBlock (piece, midi);
            p.getAnalysis().drain();
        }
    };

    play (0, 48000, 512);
    CHECK (p.getAnalysis().getDroppedSamples() == 0);
    play (48000, 4 * 48000, 3 * 48000);

    // (Counted here for the input's queue alone: the other queues dropped as much.)
    const auto droppedInAll = p.getAnalysis().getDroppedSamples();
    CHECK_MSG (droppedInAll >= 2 * 72000, droppedInAll << " samples dropped by the queues");
    play (4 * 48000, total, 512);

    auto& capture = p.getAnalysis().getRawCapture();
    const auto hold = capture.freeze();
    const auto kept = readAll (capture, hold);
    capture.release (hold);

    // A second, what the queue had room for of the three (a second and a half at the most), and
    // a second: less the part of a block on each side of the gap.
    CHECK_MSG (hold.count >= 48000 + 60000 + 48000 - 2 * block && hold.count <= 48000 + 72000 + 48000, hold.count << " samples kept");

    const auto found = look (kept);
    CHECK_MSG (found.jumps == 1 && found.outOfOrder == 0, found.jumps << " joins with sound missing, " << found.outOfOrder << " samples out of order");
    CHECK (found.notMirrored == 0);
    CHECK (found.pauses.empty());
    CHECK_MSG (found.lastIndex >= total - 1 - block, "the newest sample kept is " << found.lastIndex << " of " << total);

    // The join is a fade down and a fade up: nowhere a step from one piece of sound to another.
    auto largest = 0.0f;

    for (size_t n = 1; n < kept.left.size(); ++n)
        largest = std::max (largest, std::abs (kept.left[n] - kept.left[n - 1]));

    CHECK_MSG (largest <= 0.3f / static_cast<float> (fade), "the largest step in the capture is " << largest);
}
