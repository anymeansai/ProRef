// Referencing, as a host drives the plug-in: A is untouched; B is the reference at my loudness;
// the switch never clicks; bypass and a bounce always give A; the monitor modes do what they say;
// nothing is allocated on the audio thread; and all of it is saved with the session.

#include "Allocations.h"
#include "TestFramework.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"

#include <cstring>

using namespace proref;

namespace
{
    constexpr double rate = 48000.0;

    juce::AudioBuffer<float> toBuffer (const signals::Stereo& s)
    {
        juce::AudioBuffer<float> buffer (2, s.size());
        buffer.copyFrom (0, 0, s.left.data(), s.size());
        buffer.copyFrom (1, 0, s.right.data(), s.size());
        return buffer;
    }

    bool identical (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        if (a.getNumChannels() != b.getNumChannels() || a.getNumSamples() != b.getNumSamples())
            return false;

        for (int c = 0; c < a.getNumChannels(); ++c)
            if (std::memcmp (a.getReadPointer (c), b.getReadPointer (c), sizeof (float) * static_cast<size_t> (a.getNumSamples())) != 0)
                return false;

        return true;
    }

    void setParameter (Processor& p, const char* id, float value)
    {
        auto* parameter = p.getState().getParameter (id);
        CHECK (parameter != nullptr);

        if (parameter != nullptr)
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    }

    /** These tests are about the referencing, sample for sample: they run in the low-latency
        mode, where the plug-in is not late at all. What the latency of the Mastering mode does is
        the EQ match's tests' business (ToneTests.cpp).
    */
    void makeUndelayed (Processor& p)
    {
        setParameter (p, params::id::latencyMode, 1.0f);
    }

    /** Runs the input through in blocks of one size, measuring what is queued after every block so
        that the level match does not depend on how busy this machine is.
    */
    juce::AudioBuffer<float> run (Processor& p, const juce::AudioBuffer<float>& input, int blockSize = 512, bool bypassedCall = false)
    {
        auto buffer = input;
        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            const auto length = std::min (blockSize, buffer.getNumSamples() - start);
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, length);

            if (bypassedCall)
                p.processBlockBypassed (block, midi);
            else
                p.processBlock (block, midi);

            p.getAnalysis().drain();
        }

        return buffer;
    }

    double loudnessOf (const juce::AudioBuffer<float>& buffer, int from)
    {
        dsp::KWeightingFilter filter;
        filter.prepare (rate);
        const auto count = buffer.getNumSamples() - from;
        return dsp::energyToLufs (filter.sumOfSquares (buffer.getReadPointer (0) + from, buffer.getReadPointer (1) + from, count) / count);
    }

    float largestStep (const juce::AudioBuffer<float>& buffer)
    {
        float worst = 0.0f;

        for (int c = 0; c < buffer.getNumChannels(); ++c)
            for (int i = 1; i < buffer.getNumSamples(); ++i)
                worst = std::max (worst, std::abs (buffer.getSample (c, i) - buffer.getSample (c, i - 1)));

        return worst;
    }

    /** A plug-in at 48 kHz with one reference loaded. */
    struct Session
    {
        explicit Session (const signals::Stereo& reference, int blockSize = 512, double sampleRate = rate)
        {
            file = temp.file ("reference.wav");
            CHECK (files::write (file, reference, rate));
            makeUndelayed (processor);
            processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
            processor.prepareToPlay (sampleRate, blockSize);
            processor.getReferences().load (0, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }

        files::TempFolder temp;
        juce::File file;
        Processor processor;
    };
}

PROREF_TEST (myMixIsUntouchedWithAReferenceLoaded)
{
    Session session (signals::noise (48000 * 2, 8));
    const auto input = toBuffer (signals::noise (48000, 9));

    for (const auto block : { 1, 64, 511, 4096 })
        CHECK (identical (run (session.processor, input, block), input));

    CHECK (session.processor.getLatencySamples() == 0);
    CHECK (! session.processor.getMonitor().isReferenceHeard());
}

PROREF_TEST (referenceIsHeardAtMyLoudness)
{
    // Mine at -10 LUFS, the reference at -16: the reference comes up 6 dB, and then both read the same.
    Session session (signals::sine (rate, 1000.0, -16.0, 8.0));
    auto& p = session.processor;
    const auto mine = toBuffer (signals::sine (rate, 1000.0, -10.0, 6.0));

    run (p, mine);
    CHECK (p.isMatchKnown());
    CHECK_NEAR (p.getMatchGainDb(), 6.0, 0.1);

    setParameter (p, params::id::listenB, 1.0f);
    const auto heard = run (p, mine);
    CHECK (p.getMonitor().isReferenceHeard());
    CHECK_NEAR (loudnessOf (heard, 48000), -10.0, 0.1);
    CHECK_NEAR (loudnessOf (mine, 48000), -10.0, 0.1);
    CHECK_NEAR (p.getMonitor().getAppliedGainDb(), 6.0, 0.1);

    // The meters show the reference as it is in its file, not as it is heard.
    const auto meters = p.getAnalysis().getMeters();
    CHECK (meters.referencePlaying);
    CHECK_NEAR (meters.reference.shortTerm, -16.0, 0.1);
    CHECK_NEAR (meters.mine.shortTerm, -10.0, 0.1);

    // The trim comes on top; without the match there is only the trim.
    setParameter (p, params::id::listenB, 0.0f);
    setParameter (p, params::id::referenceTrim, -3.0f);
    run (p, toBuffer (signals::sine (rate, 1000.0, -10.0, 0.5)));
    setParameter (p, params::id::listenB, 1.0f);
    CHECK_NEAR (loudnessOf (run (p, mine), 48000), -13.0, 0.1);

    setParameter (p, params::id::listenB, 0.0f);
    setParameter (p, params::id::levelMatch, 0.0f);
    run (p, toBuffer (signals::sine (rate, 1000.0, -10.0, 0.5)));
    setParameter (p, params::id::listenB, 1.0f);
    CHECK_NEAR (loudnessOf (run (p, mine), 48000), -19.0, 0.1);
}

PROREF_TEST (referenceLevelHoldsStillWhileItIsHeard)
{
    Session session (signals::sine (rate, 1000.0, -20.0, 8.0));
    auto& p = session.processor;

    run (p, toBuffer (signals::sine (rate, 1000.0, -14.0, 5.0)));
    setParameter (p, params::id::listenB, 1.0f);
    run (p, toBuffer (signals::sine (rate, 1000.0, -14.0, 1.0)));
    CHECK_NEAR (p.getMonitor().getAppliedGainDb(), 6.0, 0.1);

    // My mix gets 10 dB louder while the reference plays: the reference does not move.
    const auto louder = toBuffer (signals::sine (rate, 1000.0, -4.0, 35.0));
    const auto heard = run (p, louder, 4096);
    CHECK_NEAR (p.getMonitor().getAppliedGainDb(), 6.0, 0.1);
    CHECK_NEAR (loudnessOf (heard, 48000 * 30), -14.0, 0.1);

    // Back on A it follows, ready for the next listen.
    setParameter (p, params::id::listenB, 0.0f);
    run (p, toBuffer (signals::sine (rate, 1000.0, -4.0, 1.0)));
    CHECK_NEAR (p.getMonitor().getAppliedGainDb(), 16.0, 0.1);
}

PROREF_TEST (switchingTwentyTimesASecondNeverClicks)
{
    Session session (signals::sine (rate, 317.0, -6.0, 4.0));
    auto& p = session.processor;
    const auto mine = toBuffer (signals::sine (rate, 200.0, -6.0, 5.0));

    run (p, mine);      // the level match settles

    auto buffer = mine;
    juce::MidiBuffer midi;
    auto listening = false;

    for (int start = 0; start < buffer.getNumSamples(); start += 240)
    {
        if (start % 2400 == 0)
        {
            listening = ! listening;
            setParameter (p, params::id::listenB, listening ? 1.0f : 0.0f);
        }

        if (start % 9600 == 4800)
            setParameter (p, params::id::monitor, static_cast<float> ((start / 9600) % 5));

        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, 240);
        p.processBlock (block, midi);
    }

    // Each tone alone moves at most 0.021 a sample; a crossfade between the two can add those
    // and the fade's own step. A hard switch would step by up to 1.
    CHECK_LESS (largestStep (buffer), 0.06f);
}

PROREF_TEST (bypassAndBounceAlwaysGiveMyMix)
{
    Session session (signals::noise (48000 * 2, 31));
    auto& p = session.processor;
    const auto mine = toBuffer (signals::noise (48000, 32));

    setParameter (p, params::id::listenB, 1.0f);
    setParameter (p, params::id::monitor, 3.0f);
    CHECK (! identical (run (p, mine), mine));
    CHECK (p.getMonitor().isReferenceHeard());

    // The host's bypass: after the crossfade back, the input exactly.
    setParameter (p, params::id::bypass, 1.0f);
    run (p, mine);
    CHECK (identical (run (p, mine), mine));
    setParameter (p, params::id::bypass, 0.0f);
    run (p, mine);
    CHECK (! identical (run (p, mine), mine));

    // A host that bypasses by calling the bypassed callback.
    run (p, mine, 512, true);
    CHECK (identical (run (p, mine, 512, true), mine));
    run (p, mine);

    // A bounce: the reference must never end up in the file.
    p.setNonRealtime (true);
    run (p, mine);
    CHECK (identical (run (p, mine), mine));
    p.setNonRealtime (false);
}

PROREF_TEST (monitorModesSendWhatTheySay)
{
    Session session (signals::noise (48000, 5));
    auto& p = session.processor;
    const auto mine = toBuffer (signals::noise (48000, 41));
    const auto from = 24000;        // well after the 10 ms change

    const auto check = [&] (float mode, const std::function<float (float, float)>& left, const std::function<float (float, float)>& right)
    {
        setParameter (p, params::id::monitor, mode);
        const auto out = run (p, mine);

        for (int i = from; i < out.getNumSamples(); i += 53)
        {
            const auto l = mine.getSample (0, i), r = mine.getSample (1, i);
            CHECK_NEAR (out.getSample (0, i), left (l, r), 1.0e-6);
            CHECK_NEAR (out.getSample (1, i), right (l, r), 1.0e-6);
        }
    };

    check (1.0f, [] (float l, float) { return l; }, [] (float l, float) { return l; });
    check (2.0f, [] (float, float r) { return r; }, [] (float, float r) { return r; });
    check (3.0f, [] (float l, float r) { return 0.5f * (l + r); }, [] (float l, float r) { return 0.5f * (l + r); });
    check (4.0f, [] (float l, float r) { return 0.5f * (l - r); }, [] (float l, float r) { return 0.5f * (l - r); });

    // Back in stereo it is bit for bit again.
    setParameter (p, params::id::monitor, 0.0f);
    run (p, mine);
    CHECK (identical (run (p, mine), mine));
}

PROREF_TEST (referenceSoundsTheSameInAnyBlockSize)
{
    const auto reference = signals::noise (48000 * 3, 17, 0.25);
    const auto settle = toBuffer (signals::sine (rate, 1000.0, -12.0, 4.0));
    const auto mine = toBuffer (signals::noise (48000 * 2, 18));
    juce::AudioBuffer<float> expected;

    for (const auto block : { 512, 1, 32, 64, 511, 4096 })
    {
        Session session (reference, block);
        auto& p = session.processor;
        run (p, settle, 480);
        setParameter (p, params::id::listenB, 1.0f);
        const auto out = run (p, mine, block);

        if (expected.getNumSamples() == 0)
            expected = out;
        else
            CHECK (identical (out, expected));
    }
}

PROREF_TEST (referencingNeverAllocatesOnTheAudioThread)
{
    Session session (signals::noise (48000 * 2, 51));
    auto& p = session.processor;
    auto buffer = toBuffer (signals::noise (512 * 400, 52));
    juce::MidiBuffer midi;
    int allocations = 0;

    for (int i = 0; i < 400; ++i)
    {
        // What the message thread does meanwhile.
        if (i % 20 == 0)  setParameter (p, params::id::listenB, (i / 20) % 2 == 0 ? 1.0f : 0.0f);
        if (i % 33 == 0)  setParameter (p, params::id::monitor, static_cast<float> ((i / 33) % 5));
        if (i % 47 == 0)  setParameter (p, params::id::playMode, static_cast<float> ((i / 47) % 4));
        if (i % 61 == 0)  p.getPlayer().seek (1000 * (i % 50));
        if (i % 89 == 0)  p.getReferences().setRegion (0, { 0.25, 1.5 });
        if (i % 97 == 0)  p.getPlayer().setPlaying ((i / 97) % 2 == 0);

        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, i * 512, 512);

        {
            const test::AllocationCount count;
            p.processBlock (block, midi);
            allocations += count.count();
        }
    }

    CHECK (allocations == 0);

}

PROREF_TEST (referencingWorksAtEverySampleRate)
{
    for (const auto sampleRate : { 44100.0, 96000.0, 192000.0 })
    {
        // The file is at 48 kHz; the session is not.
        Session session (signals::sine (rate, 1000.0, -18.0, 4.0), 512, sampleRate);
        auto& p = session.processor;
        CHECK_NEAR (p.getReferences().getActiveAudio()->getSampleRate(), sampleRate, 0.0);

        const auto mine = toBuffer (signals::sine (sampleRate, 1000.0, -12.0, 5.0));
        run (p, mine, 4096);
        CHECK_NEAR (p.getMatchGainDb(), 6.0, 0.1);

        setParameter (p, params::id::listenB, 1.0f);
        const auto heard = run (p, mine, 4096);

        dsp::LoudnessMeter meter;
        meter.prepare (sampleRate);
        meter.process (heard.getReadPointer (0), heard.getReadPointer (1), heard.getNumSamples());
        CHECK_NEAR (meter.read().shortTerm, -12.0, 0.1);
    }
}

PROREF_TEST (referencesAndSettingsSurviveSaveAndReload)
{
    const files::TempFolder temp;
    const auto file = temp.file ("kept.wav");
    CHECK (files::write (file, signals::sine (rate, 1000.0, -15.0, 6.0), rate));

    juce::MemoryBlock saved;

    {
        Processor p;
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        p.getReferences().load (3, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        p.getReferences().setRegion (3, { 1.0, 4.0 });
        setParameter (p, params::id::listenB, 1.0f);
        setParameter (p, params::id::levelMatch, 0.0f);
        setParameter (p, params::id::referenceTrim, -2.5f);
        setParameter (p, params::id::monitor, 3.0f);
        setParameter (p, params::id::playMode, 2.0f);
        p.getStateInformation (saved);
    }

    Processor p;
    p.setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));     // before prepareToPlay, as hosts do
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK (p.getReferences().waitUntilLoaded (30000));

    const auto slot = p.getReferences().getSlot (3);
    CHECK (p.getReferences().getActive() == 3);
    CHECK (slot.status == reference::ReferenceLibrary::Status::ready);
    CHECK (slot.file == file);
    CHECK (slot.region == (reference::Region { 1.0, 4.0 }));
    CHECK_NEAR (slot.profile.integrated, -15.0, 0.1);

    const auto value = [&p] (const char* id) { return p.getState().getRawParameterValue (id)->load(); };
    CHECK_NEAR (value (params::id::listenB), 1.0, 0.0);
    CHECK_NEAR (value (params::id::levelMatch), 0.0, 0.0);
    CHECK_NEAR (value (params::id::referenceTrim), -2.5, 1.0e-6);
    CHECK_NEAR (value (params::id::monitor), 3.0, 0.0);
    CHECK_NEAR (value (params::id::playMode), 2.0, 0.0);

    // Saved again, it is the same state: nothing is lost or grows on the way round.
    juce::MemoryBlock again;
    p.getStateInformation (again);
    CHECK (again == saved);

    // The shell's state (no references in it) clears them.
    Processor shell;
    juce::MemoryBlock empty;
    shell.getStateInformation (empty);
    p.setStateInformation (empty.getData(), static_cast<int> (empty.getSize()));
    CHECK (p.getReferences().getSlot (3).status == reference::ReferenceLibrary::Status::empty);
    CHECK_NEAR (value (params::id::listenB), 0.0, 0.0);
}

PROREF_TEST (withNoReferenceBIsMyMix)
{
    // Nothing loaded: asking for B changes nothing, bit for bit.
    Processor p;
    makeUndelayed (p);
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    setParameter (p, params::id::listenB, 1.0f);

    const auto mine = toBuffer (signals::noise (48000, 61));
    CHECK (identical (run (p, mine), mine));
    CHECK (! p.getMonitor().isReferenceHeard());
    CHECK (! p.isMatchKnown());
}
