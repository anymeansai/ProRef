// The capture a dynamics match is made from: the last minute of my input that sounded, as audio.
// Pauses are cut to half a second, what cannot be sound (a fault ahead of the plug-in) is left
// out, nothing is written while a reader holds it, a hold from before a prepare can do no harm,
// what is kept does not depend on how it was fed, the plug-in fills it with its input as it
// arrived, and where the queue from the audio thread had to drop samples the two sides are joined
// by a fade at that very place (docs/BUILD_PLAN.md, 1.5). And the thread that fills it, which
// measures everything else as well, makes nothing of numbers too small to be normal.

#include "Allocations.h"
#include "TestFramework.h"
#include "dsp/PhaseLab.h"
#include "dsp/Signals.h"
#include "processor/PlugIn.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "engine/Analysis.h"
#include "engine/AudioTap.h"
#include "engine/CaptureBuffer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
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
    static constexpr int soundSamples = 480000, silenceSamples = 240000, period = soundSamples + silenceSamples;
    static constexpr int total = 7 * soundSamples + 6 * silenceSamples;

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

    // The old hold says of the buffer what the new one says (its first second, all of it), and
    // the buffer is held. But it is a hold of the buffer before this one: it reads nothing here.
    std::array<float, 16> left {}, right {};
    CHECK (old.first == fresh.first && old.count == fresh.count);
    CHECK (! capture.read (old, 0, left.data(), right.data(), 16));
    CHECK (! capture.read (old, 0, left.data(), right.data(), 0));
    CHECK (capture.read (fresh, 0, left.data(), right.data(), 16));
    CHECK_NEAR (left[15], sound.left[15], 0.0);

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

PROREF_TEST (captureGivesBackTheMinuteOfAnotherRate)
{
    // A minute at 192 kHz is 92 MB, at 44.1 kHz 21 MB. A host that prepares at a high rate and
    // then at the project's own must not leave the plug-in holding the larger one for as long as
    // it is loaded: the two channels are given back, and two of the new size are made.
    // (Counted before it is checked: the check itself may ask for memory.)
    CaptureBuffer capture;
    capture.prepare (192000.0);
    int made = 0, givenBack = 0;

    {
        const test::AllocationCount memory;
        capture.prepare (44100.0);
        made = memory.count();
        givenBack = memory.frees();
    }

    CHECK_MSG (made >= 2 && givenBack >= 2, "prepared at 44.1 kHz after 192 kHz: " << made << " allocations, " << givenBack << " frees");

    // It is a minute of the new rate, and works as one.
    const auto sound = codedSignal (0, 44100, [] (std::int64_t) { return true; });

    for (int second = 0; second < 61; ++second)
        write (capture, sound);

    CHECK_NEAR (capture.getSeconds(), 60.0, 0.0);
    const auto minute = capture.freeze();
    CHECK (minute.count == 60 * 44100);
    CHECK (readAll (capture, minute).size() == 60 * 44100);
    capture.release (minute);

    // At the rate it already has, the minute it has is kept: tens of megabytes are not asked for
    // again each time a host prepares.
    {
        const test::AllocationCount memory;
        capture.prepare (44100.0);
        made = memory.count();
        givenBack = memory.frees();
    }

    CHECK_MSG (made == 0 && givenBack == 0, "prepared again at the same rate: " << made << " allocations, " << givenBack << " frees");
    CHECK_NEAR (capture.getSeconds(), 0.0, 0.0);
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

PROREF_TEST (captureLeavesOutWhatCannotBeSound)
{
    // Something ahead of the plug-in goes wrong for a moment: a sample that is not a number, or
    // one a million times full scale. That is no part of my mix. Its block is not kept, nor is
    // the block before it or the block after it (a fault does not keep to the capture's blocks),
    // and the sound on the two sides is joined as it is where a pause was cut short: two
    // milliseconds down to nothing, two milliseconds up from it. (Kept, one such sample is
    // louder than the whole minute of music beside it, and a dynamics match made from that
    // minute is a match to the fault.)
    const auto input = codedSignal (0, 30 * block, [] (std::int64_t) { return true; });

    const auto read = [] (CaptureBuffer& capture)
    {
        const auto hold = capture.freeze();
        auto kept = readAll (capture, hold);
        capture.release (hold);
        CHECK (static_cast<std::int64_t> (kept.size()) == hold.count);
        CHECK_NEAR (capture.getSeconds(), static_cast<double> (hold.count) / rate, 1.0e-12);
        return kept;
    };

    const auto captured = [&read] (const signals::Stereo& written)
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, written);
        return read (capture);
    };

    /** How many samples of what was kept are not what was written with `count` blocks left out
        from block `from` on, and the two sides of the join faded. -1 if it is not as long as that.
    */
    const auto wrongSamples = [] (const signals::Stereo& kept, const signals::Stereo& written, int from, int count)
    {
        if (kept.size() != written.size() - count * block)
            return -1;

        const auto join = from * block;
        int wrong = 0;

        for (int n = 0; n < kept.size(); ++n)
        {
            const auto source = static_cast<size_t> (n < join ? n : n + count * block);
            const auto at = static_cast<size_t> (n);
            auto gain = 1.0f;

            if (n >= join - fade && n < join)
                gain = static_cast<float> (join - 1 - n) / static_cast<float> (fade);
            else if (n >= join && n < join + fade)
                gain = static_cast<float> (n - join) / static_cast<float> (fade);

            // (Written so that a sample that is not a number is a wrong one.)
            if (! (std::abs (kept.left[at] - written.left[source] * gain) <= 1.0e-7f && std::abs (kept.right[at] - written.right[source] * gain) <= 1.0e-7f))
                ++wrong;
        }

        return wrong;
    };

    const auto notANumber = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto justOver = std::nextafter (100.0f, 200.0f);
    const auto place = static_cast<size_t> (10 * block + 500);

    // One sample of each kind in block 10, in one channel or in both: blocks 9, 10 and 11 go,
    // and nothing else.
    struct Fault { const char* what; float left, right; };

    for (const auto& fault : { Fault { "a sample that is not a number", notANumber, notANumber },
                               Fault { "one that is not a number on the right alone", 0.3f, notANumber },
                               Fault { "infinity on the left alone", infinity, -0.3f },
                               Fault { "minus infinity", -infinity, -infinity },
                               Fault { "the largest number there is", 3.4e38f, -3.4e38f },
                               Fault { "a million times full scale on the right alone", 0.3f, -1.0e6f },
                               Fault { "a sample just over +40 dBFS on the left alone", justOver, -0.3f },
                               Fault { "a sample just over +40 dBFS the other way up, on the right alone", 0.3f, -justOver } })
    {
        auto written = input;
        written.left[place] = fault.left;
        written.right[place] = fault.right;

        const auto kept = captured (written);
        CHECK_MSG (kept.size() == 27 * block, fault.what << ": " << kept.size() << " samples are kept of " << written.size());
        CHECK_MSG (wrongSamples (kept, written, 9, 3) == 0, fault.what << ": " << wrongSamples (kept, written, 9, 3)
                                                             << " samples are not the sound on its two sides, joined by a fade");
    }

    // +40 dBFS itself is as loud as sound can be here, and is sound: nothing is left out and
    // nothing is faded.
    {
        auto written = input;
        written.left[place] = 100.0f;
        written.right[place] = -100.0f;
        CHECK (sameBits (captured (written), written));
    }

    // A fault that lasts a tenth of a second, blocks 10 to 14: they go with one block on each
    // side, at one join.
    {
        auto written = input;

        for (int n = 10 * block; n < 15 * block; ++n)
        {
            written.left[static_cast<size_t> (n)] = 1.0e20f;
            written.right[static_cast<size_t> (n)] = notANumber;
        }

        const auto kept = captured (written);
        CHECK (kept.size() == 23 * block);
        CHECK_MSG (wrongSamples (kept, written, 9, 7) == 0, wrongSamples (kept, written, 9, 7) << " samples are wrong");
    }

    // Why the block before goes too. A filter on its way out of control, one hundredth further
    // out with each sample: from the level of the sound to +40 dBFS it takes 584 samples, twelve
    // milliseconds in which it is up to 52 dB louder than the sound and yet under the limit.
    // Here the first sample over the limit is the first of block 10, so all of those lie in
    // block 9. Nothing of it is kept: no sample of the capture is larger than the sound's own.
    {
        auto written = input;
        std::vector<float> runUp;

        for (double value = 0.3; std::abs (value) <= 100.0; value *= -1.01)
            runUp.push_back (static_cast<float> (value));

        CHECK (runUp.size() == 584);
        const auto begins = 10 * block - static_cast<int> (runUp.size());

        for (size_t i = 0; i < runUp.size(); ++i)
        {
            written.left[static_cast<size_t> (begins) + i] = runUp[i];
            written.right[static_cast<size_t> (begins) + i] = runUp[i];
        }

        for (int n = 10 * block; n < 11 * block; ++n)
        {
            written.left[static_cast<size_t> (n)] = n % 2 == 0 ? 1.0e6f : -1.0e6f;
            written.right[static_cast<size_t> (n)] = written.left[static_cast<size_t> (n)];
        }

        const auto kept = captured (written);
        CHECK (kept.size() == 27 * block);
        CHECK_MSG (wrongSamples (kept, written, 9, 3) == 0, wrongSamples (kept, written, 9, 3) << " samples are wrong");

        auto largest = 0.0f, loudestSound = 0.0f;

        for (size_t n = 0; n < kept.left.size(); ++n)
            largest = std::max ({ largest, std::abs (kept.left[n]), std::abs (kept.right[n]) });

        for (const auto sample : input.left)
            loudestSound = std::max (loudestSound, std::abs (sample));

        CHECK_MSG (largest <= loudestSound, "the largest sample kept is " << largest << ", the largest of the sound " << loudestSound);
    }

    // A fault in the very first block: there is nothing before it to take out. The block after
    // it goes, and what is kept begins by coming up from nothing.
    {
        auto written = input;
        written.left[500] = notANumber;

        const auto kept = captured (written);
        CHECK (kept.size() == 28 * block);
        CHECK_MSG (wrongSamples (kept, written, 0, 2) == 0, wrongSamples (kept, written, 0, 2) << " samples are wrong");
    }

    // A fault in the middle of a long pause is neither sound nor silence: the pause is still cut
    // to its half second, counted as if the fault's three blocks had never been. Sound, 0.2 s of
    // nothing, the fault, 0.6 s of nothing, sound again.
    {
        const auto sounds = [] (std::int64_t index) { return index < 10 * block || index >= 51 * block; };
        auto written = codedSignal (0, 61 * block, sounds);
        written.right[static_cast<size_t> (20 * block + 7)] = notANumber;

        const auto kept = captured (written);
        CHECK_MSG (kept.size() == 45 * block, kept.size() / block << " blocks are kept (45: 10 of sound, 25 of the pause, 10 of sound)");

        const auto found = look (kept);
        CHECK (found.pauses.size() == 1 && found.pauses.front() >= 25 * block && found.pauses.front() <= 25 * block + fade);
        CHECK (found.outOfOrder == 0 && found.notMirrored == 0);
        CHECK (found.firstIndex == 0 && found.lastIndex == 61 * block - 1);
    }

    // The block before a fault is taken out only if it is the block before it: here the fault
    // comes after a pause whose end was left out already, and the half second kept of that
    // pause, which lies 0.3 s back, stays whole.
    {
        const auto sounds = [] (std::int64_t index) { return index < 10 * block || index >= 51 * block; };
        auto written = codedSignal (0, 61 * block, sounds);
        written.left[static_cast<size_t> (50 * block + 7)] = 1.0e9f;

        const auto kept = captured (written);
        CHECK_MSG (kept.size() == 44 * block, kept.size() / block << " blocks are kept (44: 10 of sound, 25 of the pause, 9 of sound)");

        const auto found = look (kept);
        CHECK (found.pauses.size() == 1 && found.pauses.front() >= 25 * block && found.pauses.front() <= 25 * block + fade);
        CHECK (found.outOfOrder == 0 && found.notMirrored == 0);
        CHECK (found.firstIndex == 0 && found.lastIndex == 61 * block - 1);
    }

    // While a reader holds the capture nothing changes under it, a fault or no fault: what it
    // froze is all there, and reads as it was, for as long as any reader is left. The block
    // before the fault goes when the last of them lets go.
    {
        auto written = input;
        written.left[place] = infinity;

        const auto isTheFirstTenBlocks = [&input] (const signals::Stereo& held)
        {
            return held.size() == 10 * block && std::memcmp (held.left.data(), input.left.data(), sizeof (float) * static_cast<size_t> (10 * block)) == 0
                                             && std::memcmp (held.right.data(), input.right.data(), sizeof (float) * static_cast<size_t> (10 * block)) == 0;
        };

        CaptureBuffer capture;
        capture.prepare (rate);
        capture.write (written.left.data(), written.right.data(), 10 * block);

        const auto hold = capture.freeze();
        const auto second = capture.freeze();
        capture.write (written.left.data() + 10 * block, written.right.data() + 10 * block, 3 * block);
        CHECK (hold.count == 10 * block && isTheFirstTenBlocks (readAll (capture, hold)));

        capture.release (hold);
        CHECK (second.count == 10 * block && isTheFirstTenBlocks (readAll (capture, second)));
        CHECK_NEAR (capture.getSeconds(), 10.0 * static_cast<double> (block) / rate, 1.0e-12);

        capture.release (second);
        CHECK_NEAR (capture.getSeconds(), 9.0 * static_cast<double> (block) / rate, 1.0e-12);

        capture.write (written.left.data() + 13 * block, written.right.data() + 13 * block, 17 * block);
        const auto kept = read (capture);
        CHECK (kept.size() == 26 * block);
        CHECK_MSG (wrongSamples (kept, written, 9, 4) == 0, wrongSamples (kept, written, 9, 4) << " samples are wrong");
    }

    // A fault that is not the first thing to come while a reader holds the capture: the block
    // before it was never kept, and the last block that was kept is not next to it. That stays.
    {
        auto written = input;
        written.left[static_cast<size_t> (11 * block + 500)] = infinity;

        CaptureBuffer capture;
        capture.prepare (rate);
        capture.write (written.left.data(), written.right.data(), 10 * block);

        const auto hold = capture.freeze();
        capture.write (written.left.data() + 10 * block, written.right.data() + 10 * block, 3 * block);
        capture.release (hold);
        CHECK_NEAR (capture.getSeconds(), 10.0 * static_cast<double> (block) / rate, 1.0e-12);

        capture.write (written.left.data() + 13 * block, written.right.data() + 13 * block, 17 * block);
        const auto kept = read (capture);
        CHECK (kept.size() == 27 * block);
        CHECK_MSG (wrongSamples (kept, written, 10, 3) == 0, wrongSamples (kept, written, 10, 3) << " samples are wrong");
    }

    // A reader that let go of a buffer which was prepared again meanwhile takes nothing out of
    // the new one.
    {
        auto written = input;
        written.left[place] = infinity;

        CaptureBuffer capture;
        capture.prepare (rate);
        capture.write (written.left.data(), written.right.data(), 10 * block);

        const auto hold = capture.freeze();
        capture.write (written.left.data() + 10 * block, written.right.data() + 10 * block, block);
        capture.prepare (rate);
        write (capture, input);
        capture.release (hold);
        CHECK (sameBits (read (capture), input));

        // (Nor does the first reader of the new one, when it lets go.)
        CHECK (sameBits (read (capture), input));
    }

    // Two faults with one block of sound between them: that block is the one after the first
    // fault and the one before the second, and is left out once. Blocks 9 to 13 go.
    {
        auto written = input;
        written.left[place] = notANumber;
        written.right[static_cast<size_t> (12 * block + 3)] = -1.0e6f;

        const auto kept = captured (written);
        CHECK (kept.size() == 25 * block);
        CHECK_MSG (wrongSamples (kept, written, 9, 5) == 0, wrongSamples (kept, written, 9, 5) << " samples are wrong");
    }

    // Two faults with two blocks of sound between them. The first of the two is the block after
    // the first fault. The second is kept, joined to what lies before the first fault, and then
    // taken out again as the block before the second fault. What is kept in the end has one
    // join. The end before it was brought down twice, once for each time something was joined
    // to it: it is quieter than one fade makes it, and comes to nothing as smoothly.
    {
        auto written = input;
        written.left[place] = notANumber;
        written.right[static_cast<size_t> (13 * block + 3)] = -1.0e6f;

        const auto kept = captured (written);
        CHECK (kept.size() == 24 * block);

        const auto join = 9 * block;
        int wrong = 0;

        for (int n = 0; n < kept.size(); ++n)
        {
            const auto source = static_cast<size_t> (n < join ? n : n + 6 * block);
            const auto at = static_cast<size_t> (n);
            auto gain = 1.0f;

            if (n >= join - fade && n < join)
                gain = static_cast<float> (join - 1 - n) / static_cast<float> (fade) * (static_cast<float> (join - 1 - n) / static_cast<float> (fade));
            else if (n >= join && n < join + fade)
                gain = static_cast<float> (n - join) / static_cast<float> (fade);

            if (! (std::abs (kept.left[at] - written.left[source] * gain) <= 1.0e-7f && std::abs (kept.right[at] - written.right[source] * gain) <= 1.0e-7f))
                ++wrong;
        }

        CHECK_MSG (wrong == 0, wrong << " samples are wrong");
    }

    // With the minute full, the block taken out again is the newest, and the oldest sample kept
    // is the one it was. 61 s of sound (blocks 0 to 3049; the minute holds 3000), then the fault.
    {
        static constexpr int minute = 3000;
        const auto sound = codedSignal (0, 3101 * block, [] (std::int64_t) { return true; });
        auto fault = codedSignal (static_cast<std::int64_t> (3050) * block, block, [] (std::int64_t) { return true; });
        fault.right[3] = -1000.0f;

        CaptureBuffer capture;
        capture.prepare (rate);
        capture.write (sound.left.data(), sound.right.data(), 3050 * block);
        capture.write (fault.left.data(), fault.right.data(), block);

        {
            const auto hold = capture.freeze();
            const auto kept = readAll (capture, hold);
            capture.release (hold);

            // Blocks 50 to 3048: the fault's block was never put in, and block 3049 is out again.
            CHECK (hold.first == static_cast<std::int64_t> (50) * block && hold.count == static_cast<std::int64_t> (minute - 1) * block);
            const auto found = look (kept);
            CHECK (found.firstIndex == static_cast<std::int64_t> (50) * block && found.lastIndex == static_cast<std::int64_t> (3049) * block - 1);
            CHECK (found.outOfOrder == 0 && found.jumps == 0 && found.pauses.empty() && found.notMirrored == 0);
        }

        // Block 3051 goes as the block after the fault. 3052 to 3100 are kept: a minute again,
        // blocks 98 to 3048 and 3052 to 3100, with the one join.
        capture.write (sound.left.data() + 3051 * block, sound.right.data() + 3051 * block, 50 * block);

        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);

        CHECK (hold.count == static_cast<std::int64_t> (minute) * block);
        const auto found = look (kept);
        CHECK (found.firstIndex == static_cast<std::int64_t> (98) * block && found.lastIndex == static_cast<std::int64_t> (3101) * block - 1);
        CHECK (found.outOfOrder == 0 && found.jumps == 1 && found.pauses.empty() && found.notMirrored == 0);
        CHECK (decoded (kept.left[static_cast<size_t> (2951 * block - fade - 1)]) == static_cast<std::int64_t> (3049) * block - fade - 1);
        CHECK (decoded (kept.left[static_cast<size_t> (2951 * block + fade)]) == static_cast<std::int64_t> (3052) * block + fade);

        // A prepare forgets all of it, a fault just before it as well: what is written next is
        // kept from its first sample, as it was written.
        capture.write (fault.left.data(), fault.right.data(), block);
        capture.prepare (rate);
        write (capture, input);
        CHECK (sameBits (read (capture), input));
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

    // A pause was cut short: 0.8 s of nothing, of which half a second is kept. The sound after it
    // does not follow what was kept last, so its first block comes up from nothing over two
    // milliseconds: sample k of it is what was written times k / 96, and from there on it is as
    // it was written. The sound before the pause went into its own silence, and is not touched.
    {
        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, steady (0.5f, 10 * block));
        write (capture, steady (0.0f, 40 * block));
        write (capture, steady (-0.5f, 10 * block));

        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);
        CHECK (hold.count == 45 * block);

        if (kept.size() == 45 * block)
        {
            const auto start = static_cast<size_t> (35 * block);
            int wrong = 0;

            for (int k = 0; k < block; ++k)
            {
                const auto expected = -0.5f * (k < fade ? static_cast<float> (k) / static_cast<float> (fade) : 1.0f);
                const auto at = start + static_cast<size_t> (k);

                if (std::abs (kept.left[at] - expected) > 1.0e-7f || std::abs (kept.right[at] - expected) > 1.0e-7f)
                    ++wrong;
            }

            CHECK_MSG (wrong == 0, wrong << " samples of the first block after the pause are not the fade-in of what was written");
            CHECK_NEAR (kept.left[start], 0.0, 0.0);
            CHECK_NEAR (kept.left[start + 48], -0.25, 1.0e-7);
            CHECK_NEAR (kept.left[static_cast<size_t> (10 * block - 1)], 0.5, 0.0);
            CHECK_NEAR (kept.left[static_cast<size_t> (10 * block)], 0.0, 0.0);
        }
    }

    // A pause of half a second is kept whole. Nothing was left out, so nothing is faded: the
    // sound after it starts as it was written, however suddenly.
    {
        auto input = steady (0.5f, 10 * block);
        const auto append = [&input] (const signals::Stereo& more)
        {
            input.left.insert (input.left.end(), more.left.begin(), more.left.end());
            input.right.insert (input.right.end(), more.right.begin(), more.right.end());
        };

        append (steady (0.0f, 25 * block));
        append (steady (-0.5f, 10 * block));

        CaptureBuffer capture;
        capture.prepare (rate);
        write (capture, input);

        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);
        CHECK (sameBits (kept, input));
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

PROREF_TEST (captureIsTheInputWhateverPhaseDoes)
{
    // What MATCH is made from is my mix as it came in. The phase repair stands at the head of the
    // chain, and the capture is taken before it: with the Phase key on at 100 %, and a channel
    // upside down for the repair to put right, the audio that is kept and its spectrum are what
    // they are with the key off, bit for bit.
    const auto input = phaselab::rightInverted (phaselab::mixDown (phaselab::mixParts (rate, 12.0)));
    std::array<signals::Stereo, 2> kept, output;
    std::array<engine::Capture, 2> spectrum;

    for (const auto on : { false, true })
    {
        Processor p;
        plugin::setParameter (p, params::id::phaseAmount, 100.0f);
        plugin::setParameter (p, params::id::phaseOn, on ? 1.0f : 0.0f);
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);

        auto buffer = toBuffer (input);
        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += 512)
        {
            juce::AudioBuffer<float> piece (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
            p.processBlock (piece, midi);
            p.getAnalysis().drain();
        }

        CHECK (p.getPhase().activity().correcting == on);
        CHECK (p.getAnalysis().getDroppedSamples() == 0);

        const auto index = on ? size_t { 1 } : size_t { 0 };
        auto& capture = p.getAnalysis().getRawCapture();
        const auto hold = capture.freeze();
        kept[index] = readAll (capture, hold);
        capture.release (hold);
        spectrum[index] = p.getAnalysis().getCapture();
        output[index] = plugin::toStereo (buffer);
    }

    CHECK (! sameBits (output[0], output[1]));
    CHECK (sameBits (kept[0], input) && sameBits (kept[1], input));
    CHECK (spectrum[0].seconds > 10.0 && spectrum[1].seconds >= spectrum[0].seconds && spectrum[1].seconds <= spectrum[0].seconds);
    CHECK (std::memcmp (spectrum[0].mean.data(), spectrum[1].mean.data(), sizeof (float) * spectrum[0].mean.size()) == 0);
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

PROREF_TEST (captureIsJoinedWhereTheSamplesAreMissing)
{
    // While the analysis thread takes what is queued, the audio thread goes on playing. If the
    // queue had dropped samples and then let these new ones in as room was made, they would be
    // taken in the same round, straight behind what came before the gap, and the capture would
    // hold a cut with no fade (and a fade further on, where nothing is missing).
    //
    // One thread here, with the audio thread's blocks pushed from inside the reader's round, after
    // each piece it takes: where a second thread's would fall, and the same every time.
    engine::AudioTap tap;
    tap.prepare (72000, true);                  // a second and a half, as the plug-in's
    CaptureBuffer capture;
    capture.prepare (rate);

    std::vector<float> left (8192), right (8192);
    std::int64_t played = 0;                    // the next sample the audio thread plays
    int gaps = 0;                               // how often the capture was told of one
    std::int64_t firstAfterTheGap = -1;

    const auto audio = [&] (int blocks)
    {
        for (int b = 0; b < blocks; ++b)
        {
            const auto piece = codedSignal (played, 512, [] (std::int64_t) { return true; });
            tap.push (piece.left.data(), piece.right.data(), 512);
            played += 512;
        }
    };

    // (The audio thread plays `blocksMeanwhile` blocks after each of the first twelve pieces of
    // a round, and then has no more: a round ends, whatever the queue does with them.)
    const auto analysis = [&] (int blocksMeanwhile)
    {
        int pieces = 0;

        tap.popAll (left.data(), right.data(), 8192,
                    [&] (int count)
                    {
                        capture.write (left.data(), right.data(), count);

                        if (++pieces <= 12)
                            audio (blocksMeanwhile);
                    },
                    [&]
                    {
                        capture.splice();
                        ++gaps;
                        firstAfterTheGap = played;
                    });
    };

    // A second, taken in time: nothing is missing.
    audio (94);
    analysis (0);
    CHECK (tap.getDropped() == 0 && gaps == 0);

    // Three seconds with nobody taking them. A second and a half fits: the queue holds samples
    // 48128 to 120127 and the rest is dropped.
    audio (3 * 94);
    CHECK (played == 4 * 94 * 512);
    CHECK (tap.getDropped() == 3 * 94 * 512 - 72000);

    // Now it is emptied, in nine pieces, and after each of them two more blocks are played. They
    // are of after the gap, and the round is of before it: they are dropped too, and the capture
    // is told of the gap once, when everything from before it has been taken.
    analysis (2);
    CHECK (gaps == 1);
    CHECK (tap.getDropped() == 3 * 94 * 512 - 72000 + 9 * 2 * 512);
    CHECK (firstAfterTheGap == 4 * 94 * 512 + 9 * 2 * 512);

    // Two more seconds, each taken in time.
    audio (94);
    analysis (0);
    audio (94);
    analysis (0);
    CHECK (gaps == 1);

    {
        const auto hold = capture.freeze();
        const auto kept = readAll (capture, hold);
        capture.release (hold);

        // Whole blocks of a fiftieth of a second: 125 of them before the gap (the 128 samples of
        // a block that the gap cut are let go), and 100 of the 96256 samples after it.
        constexpr int before = 125 * block;
        CHECK (hold.count == before + 100 * block);

        const auto found = look (kept);
        CHECK_MSG (found.outOfOrder == 0, found.outOfOrder << " samples are followed at once by one that is not the next: a cut that was not faded");
        CHECK_MSG (found.jumps == 1, found.jumps << " joins with sound missing");
        CHECK (found.notMirrored == 0 && found.pauses.empty());

        if (kept.size() == before + 100 * block)
        {
            // The join is where the samples are missing. Up to two milliseconds before it every
            // sample is the one that was played there; it goes down to nothing and comes up
            // again; and from two milliseconds after it every sample is what was played from
            // the first block after the gap on.
            int wrong = 0;

            for (int n = 0; n < kept.size(); ++n)
            {
                if (n >= before - fade && n < before + fade)
                    continue;

                const auto expected = n < before ? static_cast<std::int64_t> (n) : firstAfterTheGap + (n - before);

                if (decoded (kept.left[static_cast<size_t> (n)]) != expected)
                    ++wrong;
            }

            CHECK_MSG (wrong == 0, wrong << " samples are not where they belong on their side of the gap");
            CHECK_NEAR (kept.left[static_cast<size_t> (before - 1)], 0.0, 0.0);
            CHECK_NEAR (kept.left[static_cast<size_t> (before)], 0.0, 0.0);
            CHECK_GREATER (kept.left[static_cast<size_t> (before - fade)], 0.24f);
            CHECK_GREATER (kept.left[static_cast<size_t> (before + fade)], 0.24f);
        }
    }

    // A bounce far faster than the music: the queue is not full when the round starts, and
    // overflows during it (forty blocks are played for each piece taken). The gap opens in the
    // middle of the round, after its second piece, and is told of where it is all the same:
    // 79 of those blocks went in before it (78 and 320 samples of one, to be exact), and the
    // other 361 of the 440 that the eleven pieces of the round were followed by are dropped.
    const auto droppedBefore = tap.getDropped();
    audio (94);
    analysis (40);
    CHECK (gaps == 2);
    CHECK (tap.getDropped() - droppedBefore == 440 * 512 - (78 * 512 + 320));
    audio (94);
    analysis (0);
    CHECK (gaps == 2);

    const auto hold = capture.freeze();
    const auto kept = readAll (capture, hold);
    capture.release (hold);

    const auto found = look (kept);
    CHECK_MSG (found.outOfOrder == 0, found.outOfOrder << " samples are followed at once by one that is not the next: a cut that was not faded");
    CHECK_MSG (found.jumps == 2, found.jumps << " joins with sound missing");
    CHECK (found.notMirrored == 0 && found.pauses.empty());
    CHECK_MSG (found.lastIndex >= played - 1 - block, "the newest sample kept is " << found.lastIndex << " of " << played);

    // A queue that was not asked to keep its gaps apart goes on as it always has: it takes what
    // fits, as soon as it fits, and tells nobody.
    engine::AudioTap plain;
    plain.prepare (1000);
    const auto piece = codedSignal (0, 512, [] (std::int64_t) { return true; });
    int told = 0, taken = 0;

    for (int push = 0; push < 3; ++push)
        plain.push (piece.left.data(), piece.right.data(), 512);

    CHECK (plain.getDropped() == 3 * 512 - 1000);
    CHECK (plain.pop (left.data(), right.data(), 600) == 600);
    plain.push (piece.left.data(), piece.right.data(), 512);
    plain.popAll (left.data(), right.data(), 8192, [&] (int count) { taken += count; }, [&] { ++told; });
    CHECK (taken == 400 + 512 && told == 0);
    CHECK (plain.getDropped() == 3 * 512 - 1000);
}

PROREF_TEST (captureHasNoCutWhenTheAudioThreadOutrunsTheAnalysis)
{
    // The same with the two threads there really are: the analysis thread on its own, emptying
    // the queue every few milliseconds, and this one as an audio thread that plays as fast as it
    // can, as a bounce does. The queue is full nearly all the time, and blocks arrive all through
    // every round of the analysis thread. Whatever falls where: no sample in the capture is
    // followed at once by one that was not played next. Every join is a fade.
    //
    // (How the threads fall against each other differs from run to run; what must hold does not.
    // Nothing waits for a length of time: the audio goes on until the capture holds enough.)
    engine::Analysis analysis;
    analysis.prepare (rate);
    auto& capture = analysis.getRawCapture();

    // The code comes round after two million samples: far more are played than there are numbers
    // to tell them apart with.
    constexpr std::int64_t period = 2000000;
    std::array<float, 512> left {}, right {};
    std::int64_t played = 0;
    double keptAtTheFirstGap = -1.0;

    for (;;)
    {
        // Until six seconds are kept, two of them at the least since the queue first dropped
        // anything: it holds a second and a half from before that, so by then the capture has
        // taken audio from both sides of a gap.
        const auto seconds = capture.getSeconds();

        if (keptAtTheFirstGap < 0.0 && analysis.getDroppedSamples() > 0)
            keptAtTheFirstGap = seconds;

        if (seconds >= 6.0 && keptAtTheFirstGap >= 0.0 && seconds >= keptAtTheFirstGap + 2.0)
            break;

        for (int push = 0; push < 64; ++push)
        {
            for (size_t i = 0; i < left.size(); ++i)
            {
                left[i] = coded ((played + static_cast<std::int64_t> (i)) % period);
                right[i] = -left[i];
            }

            analysis.pushInput (left.data(), right.data(), static_cast<int> (left.size()));
            played += static_cast<std::int64_t> (left.size());
        }
    }

    const auto hold = capture.freeze();
    const auto kept = readAll (capture, hold);
    capture.release (hold);
    CHECK (hold.count >= 6 * 48000);
    CHECK (kept.size() == static_cast<int> (hold.count));
    CHECK (analysis.getDroppedSamples() > 0);

    // A sample of nothing is a join (one piece faded out to it, the next faded in from it).
    // Within two milliseconds of one a sample is on its way down or up and no longer says which
    // it was; every other sample does.
    const auto size = kept.size();
    std::vector<int> untilNothing (static_cast<size_t> (size));

    for (int n = size - 1, until = fade + 1; n >= 0; --n)
    {
        const auto l = kept.left[static_cast<size_t> (n)];
        until = (l < 0.0f || l > 0.0f) ? std::min (until + 1, fade + 1) : 0;
        untilNothing[static_cast<size_t> (n)] = until;
    }

    int cuts = 0, joins = 0, notMirrored = 0;
    int sinceNothing = fade + 1;
    auto lastWasRead = false;
    std::int64_t lastIndex = 0;

    for (int n = 0; n < size; ++n)
    {
        const auto at = static_cast<size_t> (n);
        const auto l = kept.left[at], r = kept.right[at];

        if (l < -r || l > -r)
            ++notMirrored;

        const auto nothing = ! (l < 0.0f || l > 0.0f);

        if (nothing && sinceNothing > 0)
            ++joins;

        sinceNothing = nothing ? 0 : std::min (sinceNothing + 1, fade + 1);

        if (sinceNothing <= fade || untilNothing[at] <= fade)
        {
            lastWasRead = false;
            continue;
        }

        const auto index = decoded (l);

        if (lastWasRead && index != (lastIndex + 1) % period)
            ++cuts;

        lastWasRead = true;
        lastIndex = index;
    }

    CHECK_MSG (cuts == 0, cuts << " samples are followed at once by one that was not played next: a cut that was not faded");
    CHECK_MSG (joins >= 1, joins << " joins, though the queue dropped samples and the capture went on for two seconds");
    CHECK (notMirrored == 0);
    std::printf ("    %lld samples played while the capture took %lld: %d joins, each a fade, and %d cuts\n",
                 static_cast<long long> (played), static_cast<long long> (hold.count), joins, cuts);
}

PROREF_TEST (measuringCostsNoMoreWhenTheInputIsTooSmallToBeNormal)
{
    // A reverb's tail dying away ahead of the plug-in, or the trace of noise that some plug-ins
    // add: the input is then no silence but numbers too small to be normal, for seconds on end
    // or for good. A processor that has not been told to make nothing of them takes ten to
    // sixty times as long over each. The audio thread is told, and so is the measuring, on
    // whichever thread it is done: here on this one, which is told nothing by anybody, as the
    // analysis thread is not. A second of such an input then costs the measuring no more than
    // a second of music does.
    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);

    const auto music = signals::noise (48000, 31, 0.25);
    auto tiny = signals::noise (48000, 32, 1.0);
    signals::scale (tiny, 1.0e-38);

    // (Not one sample of it is a normal number, and it is not silence.)
    int normal = 0, nothing = 0;

    for (const auto x : tiny.left)
    {
        normal += std::fpclassify (x) == FP_NORMAL ? 1 : 0;
        nothing += std::fpclassify (x) == FP_ZERO ? 1 : 0;
    }

    CHECK (normal == 0 && nothing < 10);

    // How long the measuring takes over a signal that is played through the plug-in, in
    // milliseconds: the least of eight turns, so that whatever else this machine is doing at
    // the time counts for nothing.
    const auto measuring = [&p] (const signals::Stereo& signal)
    {
        auto least = std::numeric_limits<double>::max();

        for (int turn = 0; turn < 8; ++turn)
        {
            auto buffer = toBuffer (signal);
            juce::MidiBuffer midi;
            auto spent = 0.0;

            for (int start = 0; start < buffer.getNumSamples(); start += 512)
            {
                juce::AudioBuffer<float> piece (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
                p.processBlock (piece, midi);

                const auto before = juce::Time::getMillisecondCounterHiRes();
                p.getAnalysis().drain();
                spent += juce::Time::getMillisecondCounterHiRes() - before;
            }

            least = std::min (least, spent);
        }

        return least;
    };

    const auto withMusic = measuring (music);
    const auto withTiny = measuring (tiny);
    CHECK_GREATER (withMusic, 0.0);
    CHECK_MSG (withTiny <= 4.0 * withMusic, "a second of input too small to be normal takes the measuring " << withTiny << " ms, and a second of music "
                                                << withMusic << " ms (limit: four times as long)");
    CHECK (p.getAnalysis().getDroppedSamples() == 0);
    std::printf ("    the measuring takes %.2f ms over a second of music and %.2f ms over a second of numbers too small to be normal (%.1f times)\n",
                 withMusic, withTiny, withTiny / withMusic);
}
