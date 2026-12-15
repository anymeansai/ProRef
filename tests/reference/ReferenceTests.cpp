// References: files are read, converted to the session's rate and measured; a region's profile is
// what that stretch measures; the player loops, seeks, pauses and swaps without a click and
// without touching the heap; the library's slots survive a save and a reload, and a missing file.

#include "Allocations.h"
#include "Files.h"
#include "TestFramework.h"

#include "reference/ReferenceLibrary.h"
#include "reference/ReferenceLoader.h"

using namespace proref;
using namespace proref::reference;

namespace
{
    ReferenceAudio::Ptr fromSignal (const signals::Stereo& s, double rate)
    {
        juce::AudioBuffer<float> buffer (2, s.size());
        buffer.copyFrom (0, 0, s.left.data(), s.size());
        buffer.copyFrom (1, 0, s.right.data(), s.size());
        return ReferenceAudio::create (std::move (buffer), rate);
    }

    /** Renders the player in blocks; returns the left channel. */
    std::vector<float> play (ReferencePlayer& player, int samples, bool audible = true, ReferencePlayer::Transport transport = {}, int block = 256)
    {
        std::vector<float> left (static_cast<size_t> (samples), 0.0f), right (left.size(), 0.0f);

        for (int start = 0; start < samples; start += block)
        {
            const auto count = std::min (block, samples - start);
            player.beginBlock();

            if (! player.render (left.data() + start, right.data() + start, count, audible, transport))
                std::fill (left.begin() + start, left.begin() + start + count, 0.0f);

            transport.timeInSamples += transport.playing ? count : 0;
        }

        return left;
    }

    /** The largest step between two neighbouring samples. */
    float largestStep (const std::vector<float>& x)
    {
        float worst = 0.0f;

        for (size_t i = 1; i < x.size(); ++i)
            worst = std::max (worst, std::abs (x[i] - x[i - 1]));

        return worst;
    }
}

PROREF_TEST (referenceFileIsReadConvertedAndMeasured)
{
    const files::TempFolder temp;

    // A mono 44.1 kHz file in a 48 kHz session.
    const auto file = temp.file ("tone.wav");
    CHECK (files::write (file, signals::sine (44100.0, 1000.0, -20.0, 4.0), 44100.0, 1));

    const auto result = loadReference (file, 48000.0);
    CHECK (result.error.isEmpty());
    CHECK (result.audio != nullptr);
    CHECK (result.hash.length() == 64);

    if (result.audio != nullptr)
    {
        const auto& audio = *result.audio;
        CHECK_NEAR (audio.getSampleRate(), 48000.0, 0.0);
        CHECK_NEAR (audio.getNumSamples(), 192000, 1);
        CHECK_NEAR (audio.getDuration(), 4.0, 0.001);

        // Both channels carry the one that was in the file.
        CHECK_NEAR (audio.getChannel (0)[50000], audio.getChannel (1)[50000], 0.0);

        const auto profile = audio.profile ({});
        CHECK (profile.valid);
        CHECK_NEAR (profile.integrated, -20.0, 0.1);
        CHECK_NEAR (profile.truePeak, -20.0, 0.1);
        CHECK_NEAR (profile.seconds, 4.0, 0.001);

        // The spectrum's highest point is at 1 kHz.
        int best = 0;

        for (int i = 1; i < dsp::gridPoints; ++i)
            if (profile.mean[static_cast<size_t> (i)] > profile.mean[static_cast<size_t> (best)])
                best = i;

        CHECK_NEAR (dsp::gridFrequency (best), 1000.0, 30.0);

        // The waveform reaches the tone's level, both ways.
        CHECK_NEAR (audio.getOverview().maximum[500], 0.1, 0.002);
        CHECK_NEAR (audio.getOverview().minimum[500], -0.1, 0.002);
    }

    // The same recording as FLAC at the session's own rate: nothing to convert, the same result.
    const auto flac = temp.file ("tone.flac");
    CHECK (files::write (flac, signals::sine (48000.0, 1000.0, -20.0, 4.0), 48000.0, 2));
    const auto second = loadReference (flac, 48000.0);
    CHECK (second.audio != nullptr);

    if (second.audio != nullptr)
    {
        CHECK (second.audio->getNumSamples() == 192000);
        CHECK_NEAR (second.audio->profile ({}).integrated, -20.0, 0.1);
    }
}

PROREF_TEST (filesThatCannotBeUsedSayWhy)
{
    const files::TempFolder temp;

    CHECK (loadReference (temp.file ("missing.wav"), 48000.0).error.isNotEmpty());

    const auto text = temp.file ("notes.wav");
    text.replaceWithText ("This is not audio.");
    const auto notAudio = loadReference (text, 48000.0);
    CHECK (notAudio.audio == nullptr);
    CHECK (notAudio.error.isNotEmpty());

    const auto surround = temp.file ("surround.wav");
    CHECK (files::write (surround, signals::noise (4800, 1), 48000.0, 6));
    const auto tooMany = loadReference (surround, 48000.0);
    CHECK (tooMany.audio == nullptr);
    CHECK (tooMany.error.containsIgnoreCase ("stereo"));

    // Stopped: no audio, no error.
    const auto file = temp.file ("noise.wav");
    CHECK (files::write (file, signals::noise (48000 * 2, 1), 44100.0));
    const auto stopped = loadReference (file, 48000.0, [] { return true; });
    CHECK (stopped.audio == nullptr);
    CHECK (stopped.stopped);
    CHECK (stopped.error.isEmpty());

    CHECK (looksLikeAudioFile (temp.file ("a.wav")));
    CHECK (looksLikeAudioFile (temp.file ("a.FLAC")));
    CHECK (! looksLikeAudioFile (temp.file ("a.txt")));
    CHECK (referenceFilePatterns().contains ("*.wav"));
}

PROREF_TEST (aRegionsProfileIsWhatThatStretchMeasures)
{
    // Ten quiet seconds, then ten loud ones with a brighter tone.
    auto s = signals::sine (48000.0, 200.0, -30.0, 10.0);
    s.append (signals::sine (48000.0, 4000.0, -12.0, 10.0));
    const auto audio = fromSignal (s, 48000.0);
    CHECK (audio != nullptr);

    const auto quiet = audio->profile ({ 0.5, 9.5 });
    const auto loud = audio->profile ({ 10.5, 19.5 });
    const auto whole = audio->profile ({});

    // K weighting: 200 Hz reads a little under its level, 4 kHz a few decibels over.
    CHECK_NEAR (quiet.integrated, -30.0, 1.0);
    CHECK (loud.integrated > -12.0 && loud.integrated < -8.0);
    CHECK_NEAR (quiet.truePeak, -30.0, 0.1);
    CHECK_NEAR (loud.truePeak, -12.0, 0.1);
    CHECK_NEAR (whole.truePeak, -12.0, 0.1);
    CHECK_NEAR (whole.integrated, loud.integrated, 0.2);      // the quiet half is gated out
    CHECK (whole.range > 10.0);
    CHECK_NEAR (loud.range, 0.0, 0.5);

    const auto at = [] (const Profile& p, double hz) { return dsp::powerToDb (p.mean[static_cast<size_t> (std::lround (dsp::gridPosition (hz)))]); };
    CHECK (at (quiet, 200.0) > at (quiet, 4000.0) + 60.0);
    CHECK (at (loud, 4000.0) > at (loud, 200.0) + 60.0);

    // Over the whole file each tone is there half the time: its 95th percentile is the tone, its
    // 5th next to nothing.
    const auto point = static_cast<size_t> (std::lround (dsp::gridPosition (4000.0)));
    CHECK (dsp::powerToDb (whole.high[point]) > dsp::powerToDb (whole.mean[point]));
    CHECK (dsp::powerToDb (whole.low[point]) < dsp::powerToDb (whole.mean[point]) - 40.0);

    // The loudest five seconds are in the loud half.
    const auto loudest = audio->loudest (5.0);
    CHECK (loudest.start >= 9.9);
    CHECK_NEAR (loudest.end - loudest.start, 5.0, 0.001);

    // Regions are made valid: inside the file, in order, not too short.
    CHECK (audio->clamp ({ -5.0, 500.0 }) == (Region { 0.0, 20.0 }));
    CHECK (audio->clamp ({ 12.0, 3.0 }) == (Region { 3.0, 12.0 }));
    CHECK (audio->clamp ({}) == (Region { 0.0, 20.0 }));
    CHECK_NEAR (audio->clamp ({ 19.9, 19.95 }).end - audio->clamp ({ 19.9, 19.95 }).start, minimumRegionSeconds, 1.0e-9);
    CHECK (audio->clamp ({ std::numeric_limits<double>::quiet_NaN(), 4.0 }) == (Region { 0.0, 20.0 }));
    CHECK (audio->samplesOf ({ 1.0, 2.0 }) == std::make_pair (48000, 96000));
}

PROREF_TEST (playerLoopsTheRegionWithoutAClick)
{
    // A tone whose phase does not line up at the loop: only a crossfade can hide the seam.
    const auto rate = 48000.0;
    const auto audio = fromSignal (signals::sine (rate, 441.0, -6.0, 4.0), rate);

    ReferencePlayer player;
    player.prepare (rate);
    player.setAudio (audio, 48000, 96100);

    const auto out = play (player, 48000 * 4);

    // A 441 Hz tone at -6 dB moves at most 0.029 a sample. A hard loop would step by up to 1.
    CHECK_LESS (largestStep (out), 0.05f);

    // It never stops, and stays the tone it is: level throughout.
    float peak = 0.0f;

    for (size_t i = 48000 * 3; i < out.size(); ++i)
        peak = std::max (peak, std::abs (out[i]));

    CHECK (peak > 0.3f && peak < 0.71f);

    // And the position stays inside the region.
    CHECK (player.getPosition() >= 48000 && player.getPosition() < 96100);
}

PROREF_TEST (playerPlaysTheReferenceSampleForSample)
{
    const auto rate = 48000.0;
    const auto s = signals::noise (48000, 21);
    const auto audio = fromSignal (s, rate);

    ReferencePlayer player;
    player.prepare (rate);
    player.setAudio (audio, 0, 48000);

    for (const auto block : { 1, 64, 511 })
    {
        player.seek (0);
        play (player, 10, false);       // unheard: the seek lands at once
        const auto out = play (player, 20000, true, {}, block);

        for (int i = 0; i < 20000; i += 97)
            CHECK_NEAR (out[static_cast<size_t> (i)], s.left[static_cast<size_t> (i)], 0.0);
    }
}

PROREF_TEST (playModesMoveThroughTimeAsTheySay)
{
    const auto rate = 48000.0;
    const auto audio = fromSignal (signals::noise (48000 * 4, 3), rate);

    ReferencePlayer player;
    player.prepare (rate);
    player.setAudio (audio, 48000, 144000);

    // Latch: unheard, it waits where it is.
    player.setMode (PlayMode::latch);
    play (player, 10000);
    const auto held = player.getPosition();
    CHECK (held == 48000 + 10000);
    play (player, 30000, false);
    CHECK (player.getPosition() == held);

    // Cue: heard again, it starts from the region's start.
    player.setMode (PlayMode::cue);
    play (player, 256);
    CHECK (player.getPosition() == 48000 + 256);

    // Free: unheard, it runs on, and stays in the region however long that lasts.
    player.setMode (PlayMode::free);
    play (player, 50000, false);
    CHECK (player.getPosition() == 48000 + 256 + 50000);
    play (player, 48000 * 7, false);
    CHECK (player.getPosition() >= 48000 && player.getPosition() < 144000);

    // Sync: file time is song time, and it stands still when the host does.
    player.setMode (PlayMode::sync);
    ReferencePlayer::Transport transport;
    transport.known = true;
    transport.playing = true;
    transport.timeInSamples = 100000;
    play (player, 4096, true, transport);
    CHECK (player.getPosition() == 100000 + 4096);

    transport.playing = false;
    const auto stopped = play (player, 4096, true, transport);
    CHECK_NEAR (stopped.back(), 0.0, 0.0);

    // A seek goes where it is told, inside the region.
    player.setMode (PlayMode::latch);
    player.seek (120000);
    play (player, 256, false);
    CHECK (player.getPosition() == 120000);
    player.seek (5);
    play (player, 256, false);
    CHECK (player.getPosition() == 48000);

    // A region that moves away takes the player with it.
    player.setRegion (10000, 30000);
    play (player, 256, false);
    CHECK (player.getPosition() == 10000);
}

PROREF_TEST (pauseSeekAndSwapAreAllClickFree)
{
    const auto rate = 48000.0;
    const auto first = fromSignal (signals::sine (rate, 300.0, -6.0, 3.0), rate);
    const auto second = fromSignal (signals::sine (rate, 517.0, -6.0, 3.0), rate);

    ReferencePlayer player;
    player.prepare (rate);
    player.setAudio (first, 0, 144000);

    std::vector<float> out = play (player, 5000);

    const auto more = [&] (int samples)
    {
        const auto next = play (player, samples);
        out.insert (out.end(), next.begin(), next.end());
    };

    player.seek (70001);            more (3000);
    player.seek (20003);            more (100);     // a second seek while the first still fades
    player.seek (90007);            more (3000);
    player.setPlaying (false);      more (3000);

    // Paused: silent, and standing still.
    CHECK_NEAR (out.back(), 0.0, 0.0);
    const auto paused = player.getPosition();
    more (3000);
    CHECK (player.getPosition() == paused);

    player.setPlaying (true);       more (3000);
    player.setRegion (30000, 60000); more (3000);
    player.setAudio (second, 0, 144000); more (3000);   // another file, while heard
    player.setAudio (nullptr, 0, 0); more (3000);       // taken away, while heard
    CHECK_NEAR (out.back(), 0.0, 0.0);
    player.setAudio (first, 0, 144000); more (3000);

    // The steepest either tone gets is 0.034 a sample; a crossfade between the two can add their
    // slopes and one more step for the fade itself.
    CHECK_LESS (largestStep (out), 0.08f);
    CHECK (player.isPlaying());
}

PROREF_TEST (playerNeverAllocatesAndGivesEveryReferenceBack)
{
    const auto rate = 48000.0;
    const auto first = fromSignal (signals::noise (48000, 1), rate);
    const auto second = fromSignal (signals::noise (48000, 2), rate);

    {
        ReferencePlayer player;
        player.prepare (rate);
        std::vector<float> left (512), right (512);
        int allocations = 0;

        for (int i = 0; i < 300; ++i)
        {
            // The message thread's side: a new file, a seek, a region, now and then.
            if (i % 7 == 0)  player.setAudio (i % 2 == 0 ? first : second, 0, 48000);
            if (i % 5 == 0)  player.seek (1000 * (i % 40));
            if (i % 11 == 0) player.setRegion (2000, 40000);
            if (i % 13 == 0) player.setPlaying (i % 2 == 0);
            if (i % 50 == 49) player.setAudio (nullptr, 0, 0);

            // The audio thread's side.
            {
                const test::AllocationCount count;
                player.beginBlock();
                player.render (left.data(), right.data(), 512, i % 3 != 0, {});
                allocations += count.count();
            }
        }

        CHECK (allocations == 0);
    }

    // The player is gone: nothing but these two pointers holds the references any more.
    CHECK (first->getReferenceCount() == 1);
    CHECK (second->getReferenceCount() == 1);
}

PROREF_TEST (librarySlotsLoadSwitchAndClear)
{
    const files::TempFolder temp;
    const auto quiet = temp.file ("quiet song.wav");
    const auto loud = temp.file ("loud song.wav");
    auto loudSignal = signals::sine (44100.0, 1000.0, -30.0, 6.0);
    loudSignal.append (signals::sine (44100.0, 1000.0, -10.0, 24.0));
    CHECK (files::write (quiet, signals::sine (48000.0, 1000.0, -24.0, 5.0), 48000.0));
    CHECK (files::write (loud, loudSignal, 44100.0));

    ReferencePlayer player;
    player.prepare (48000.0);
    ReferenceLibrary library (player);
    library.setSessionRate (48000.0);

    CHECK (library.getSlot (0).status == ReferenceLibrary::Status::empty);
    CHECK (! std::isfinite (library.getActiveLoudness()));

    library.load (2, quiet);
    CHECK (library.getActive() == 2);
    CHECK (library.getSlot (2).status == ReferenceLibrary::Status::loading);
    CHECK (library.waitUntilLoaded (20000));

    auto slot = library.getSlot (2);
    CHECK (slot.status == ReferenceLibrary::Status::ready);
    CHECK (slot.name == "quiet song");
    CHECK_NEAR (slot.duration, 5.0, 0.001);
    CHECK (slot.profile.valid);
    CHECK_NEAR (slot.profile.integrated, -24.0, 0.1);
    CHECK (slot.overview != nullptr);
    CHECK (slot.hash.length() == 64);
    CHECK_NEAR (library.getActiveLoudness(), -24.0, 0.1);
    CHECK_NEAR (library.getActiveTruePeak(), -24.0, 0.1);
    CHECK (library.getActiveAudio() != nullptr);
    CHECK (player.beginBlock());

    // A second file in another slot becomes the active one; the first keeps its profile.
    library.load (5, loud);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getActive() == 5);
    CHECK_NEAR (library.getSlot (5).duration, 30.0, 0.001);
    CHECK_NEAR (library.getSlot (5).profile.integrated, -10.0, 0.1);
    CHECK (library.getSlot (2).status == ReferenceLibrary::Status::ready);
    CHECK_NEAR (library.getSlot (2).profile.integrated, -24.0, 0.1);

    // A region is measured as it is set.
    library.setRegion (5, { 0.5, 5.5 });
    CHECK_NEAR (library.getSlot (5).profile.integrated, -30.0, 0.1);
    CHECK_NEAR (library.getActiveLoudness(), -30.0, 0.1);

    library.findLoudest();
    CHECK (library.getSlot (5).region.start >= 5.9);
    CHECK_NEAR (library.getSlot (5).region.end - library.getSlot (5).region.start, 20.0, 0.001);
    CHECK_NEAR (library.getActiveLoudness(), -10.0, 0.1);

    // Back to the first: loaded again, with its own region.
    library.setActive (2);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getSlot (2).status == ReferenceLibrary::Status::ready);
    CHECK_NEAR (library.getActiveLoudness(), -24.0, 0.1);

    // A new sample rate: the active reference is read again at it.
    library.setSessionRate (96000.0);
    CHECK (library.getActiveAudio() == nullptr);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getActiveAudio() != nullptr);
    CHECK_NEAR (library.getActiveAudio()->getSampleRate(), 96000.0, 0.0);
    CHECK_NEAR (library.getSlot (2).profile.integrated, -24.0, 0.1);

    library.clear (2);
    CHECK (library.getSlot (2).status == ReferenceLibrary::Status::empty);
    CHECK (library.getActiveAudio() == nullptr);
    CHECK (! std::isfinite (library.getActiveLoudness()));
    CHECK (! player.beginBlock());

    // A file that is not audio: the slot says so.
    const auto text = temp.file ("notes.wav");
    text.replaceWithText ("not audio");
    library.load (0, text);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getSlot (0).status == ReferenceLibrary::Status::failed);
    CHECK (library.getSlot (0).message.isNotEmpty());
}

PROREF_TEST (librarySurvivesSaveReloadAndAMissingFile)
{
    const files::TempFolder temp;
    const auto one = temp.file ("one.wav");
    const auto two = temp.file ("two.wav");
    CHECK (files::write (one, signals::noise (48000 * 8, 4, 0.25), 48000.0));
    CHECK (files::write (two, signals::sine (48000.0, 500.0, -16.0, 6.0), 48000.0));

    juce::ValueTree saved;
    Profile profileOne, profileTwo;

    {
        ReferencePlayer player;
        player.prepare (48000.0);
        ReferenceLibrary library (player);
        library.setSessionRate (48000.0);
        library.load (1, one);
        CHECK (library.waitUntilLoaded (20000));
        library.setRegion (1, { 2.0, 6.0 });
        library.load (4, two);
        CHECK (library.waitUntilLoaded (20000));
        library.setRegion (4, { 1.0, 3.5 });
        library.setActive (1);
        CHECK (library.waitUntilLoaded (20000));

        profileOne = library.getSlot (1).profile;
        profileTwo = library.getSlot (4).profile;
        saved = library.toState();
    }

    // Through XML, as a host stores it.
    const auto xml = saved.toXmlString();
    const auto restored = juce::ValueTree::fromXml (xml);
    CHECK (restored.isValid());

    // The second file has gone missing in the meantime.
    two.deleteFile();

    ReferencePlayer player;
    player.prepare (48000.0);
    ReferenceLibrary library (player);
    library.fromState (restored);       // before the sample rate is known, as a host may do
    CHECK (library.getActive() == 1);
    CHECK (library.getSlot (1).status == ReferenceLibrary::Status::loading);
    library.setSessionRate (48000.0);
    CHECK (library.waitUntilLoaded (20000));

    const auto first = library.getSlot (1);
    CHECK (first.status == ReferenceLibrary::Status::ready);
    CHECK (first.file == one);
    CHECK (first.region == (Region { 2.0, 6.0 }));
    CHECK_NEAR (first.profile.integrated, profileOne.integrated, 0.01);
    CHECK (library.getActiveAudio() != nullptr);

    // The missing one is offline, and still has what was measured: its loudness, its spectrum
    // (to a hundredth of a decibel) and its waveform.
    const auto second = library.getSlot (4);
    CHECK (second.status == ReferenceLibrary::Status::offline);
    CHECK (second.name == "two");
    CHECK (second.region == (Region { 1.0, 3.5 }));
    CHECK (second.profile.valid);
    CHECK_NEAR (second.profile.integrated, profileTwo.integrated, 1.0e-6);
    CHECK_NEAR (second.profile.truePeak, profileTwo.truePeak, 1.0e-6);
    CHECK (second.overview != nullptr);

    for (int i = 0; i < dsp::gridPoints; i += 5)
        CHECK_NEAR (dsp::powerToDb (second.profile.mean[static_cast<size_t> (i)]), std::max (-320.0f, dsp::powerToDb (profileTwo.mean[static_cast<size_t> (i)])), 0.011);

    // Made active, it stays offline, and its loudness is still there to match against.
    library.setActive (4);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getSlot (4).status == ReferenceLibrary::Status::offline);
    CHECK (library.getActiveAudio() == nullptr);
    CHECK_NEAR (library.getActiveLoudness(), profileTwo.integrated, 1.0e-4);

    // The file comes back: selecting the slot again finds it.
    CHECK (files::write (two, signals::sine (48000.0, 500.0, -16.0, 6.0), 48000.0));
    library.setActive (1);
    library.setActive (4);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getSlot (4).status == ReferenceLibrary::Status::ready);
    CHECK (library.getSlot (4).region == (Region { 1.0, 3.5 }));
}

PROREF_TEST (damagedReferenceStateLoadsWhatItCanAndNeverCrashes)
{
    ReferencePlayer player;
    player.prepare (48000.0);
    ReferenceLibrary library (player);
    library.setSessionRate (48000.0);

    library.fromState (juce::ValueTree ("SomethingElse"));
    CHECK (library.getSlot (0).status == ReferenceLibrary::Status::empty);

    juce::ValueTree tree (ReferenceLibrary::stateType);
    tree.setProperty ("active", 99, nullptr);

    const auto addSlot = [&tree] (int index, const juce::String& path)
    {
        juce::ValueTree slot ("Slot");
        slot.setProperty ("index", index, nullptr);
        slot.setProperty ("path", path, nullptr);
        slot.setProperty ("regionStart", std::numeric_limits<double>::quiet_NaN(), nullptr);
        slot.setProperty ("regionEnd", -4.0, nullptr);
        slot.setProperty ("spectrum", "not base64 at all!", nullptr);
        slot.setProperty ("overview", "12345", nullptr);
        slot.setProperty ("integrated", "loud", nullptr);
        tree.appendChild (slot, nullptr);
    };

    addSlot (-3, "/nowhere/a.wav");
    addSlot (800, "/nowhere/b.wav");
    addSlot (3, "relative/c.wav");
    addSlot (6, juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("proref-no-such-file.wav").getFullPathName());
    tree.appendChild (juce::ValueTree ("Stranger"), nullptr);

    library.fromState (tree);
    CHECK (library.waitUntilLoaded (20000));
    CHECK (library.getActive() == ReferenceLibrary::numSlots - 1);
    CHECK (library.getSlot (3).status == ReferenceLibrary::Status::empty);

    const auto slot = library.getSlot (6);
    CHECK (slot.status == ReferenceLibrary::Status::offline);
    CHECK (! slot.profile.valid);
    CHECK (slot.overview == nullptr);
    CHECK (slot.region == Region {});

    // And saving that state again works.
    CHECK (library.toState().getNumChildren() == 1);
}
