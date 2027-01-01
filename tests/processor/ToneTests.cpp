// The EQ match as a host drives the plug-in: MATCH makes my mix sound like the reference, the
// Amount scales it, nothing changes before a match or at an Amount of nothing, no control ever
// clicks, the latency is the latency mode's alone, and all of it is saved with the session
// (docs/BUILD_PLAN.md, 5.1, 5.3 and 5.5).

#include "Allocations.h"
#include "TestFramework.h"
#include "dsp/Measure.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/MatchCurve.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

    signals::Stereo toStereo (const juce::AudioBuffer<float>& buffer, int from = 0)
    {
        signals::Stereo s;
        s.left.assign (buffer.getReadPointer (0) + from, buffer.getReadPointer (0) + buffer.getNumSamples());
        s.right.assign (buffer.getReadPointer (1) + from, buffer.getReadPointer (1) + buffer.getNumSamples());
        return s;
    }

    void setParameter (Processor& p, const char* id, float value)
    {
        auto* parameter = p.getState().getParameter (id);
        CHECK (parameter != nullptr);

        if (parameter != nullptr)
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    }

    /** Runs the input through in blocks of one size, as it comes out (late by the latency). After
        every block the measurements are brought up to date and the EQ is made for the controls as
        they are, so that nothing depends on how busy this machine is. `between` is called before
        each block with the number of samples done.
    */
    template <typename Between>
    juce::AudioBuffer<float> runWith (Processor& p, const juce::AudioBuffer<float>& input, int blockSize, Between&& between)
    {
        auto buffer = input;
        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            between (start);
            p.getTone().update();

            const auto length = std::min (blockSize, buffer.getNumSamples() - start);
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, length);
            p.processBlock (block, midi);
            p.getAnalysis().drain();
        }

        return buffer;
    }

    juce::AudioBuffer<float> run (Processor& p, const juce::AudioBuffer<float>& input, int blockSize = 512)
    {
        return runWith (p, input, blockSize, [] (int) {});
    }

    /** The input as a plug-in that does nothing puts it out: late by the latency. */
    juce::AudioBuffer<float> delayed (const juce::AudioBuffer<float>& input, int latency)
    {
        juce::AudioBuffer<float> out (2, input.getNumSamples());
        out.clear();

        for (int c = 0; c < 2; ++c)
            out.copyFrom (c, latency, input, c, 0, input.getNumSamples() - latency);

        return out;
    }

    bool identicalFrom (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int from)
    {
        if (a.getNumSamples() != b.getNumSamples())
            return false;

        for (int c = 0; c < 2; ++c)
            if (std::memcmp (a.getReadPointer (c) + from, b.getReadPointer (c) + from, sizeof (float) * static_cast<size_t> (a.getNumSamples() - from)) != 0)
                return false;

        return true;
    }

    double largestDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int from)
    {
        double largest = 0.0;

        for (int c = 0; c < 2; ++c)
            for (int i = from; i < a.getNumSamples(); ++i)
                largest = std::max (largest, static_cast<double> (std::abs (a.getSample (c, i) - b.getSample (c, i))));

        return largest;
    }

    float largestStep (const juce::AudioBuffer<float>& buffer, int from = 0)
    {
        float worst = 0.0f;

        for (int c = 0; c < buffer.getNumChannels(); ++c)
            for (int i = std::max (1, from); i < buffer.getNumSamples(); ++i)
                worst = std::max (worst, std::abs (buffer.getSample (c, i) - buffer.getSample (c, i - 1)));

        return worst;
    }

    /** A plug-in with my mix and a reference that is my mix through a known EQ, 6 dB louder. */
    struct Session
    {
        explicit Session (double sampleRate = rate, int blockSize = 512, bool lowLatency = false)
            : sessionRate (sampleRate), eq (sampleRate)
        {
            mine = measure::programNoise (static_cast<int> (sampleRate) * 8, 3);
            auto reference = eq.apply (mine);
            signals::scale (reference, 2.0);

            file = temp.file ("reference.wav");
            CHECK (files::write (file, reference, sampleRate));

            // These tests are the EQ's: the dynamics and the stereo match that come after it
            // in the chain are switched off, whatever a press of MATCH makes of them.
            setParameter (processor, params::id::dynamicsOn, 0.0f);
            setParameter (processor, params::id::stereoOn, 0.0f);
            setParameter (processor, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
            processor.prepareToPlay (sampleRate, blockSize);
            processor.getReferences().load (0, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }

        /** Plays my mix once and presses MATCH. */
        void match()
        {
            run (processor, toBuffer (mine));
            CHECK (processor.matchNow() == Processor::MatchOutcome::matched);
        }

        /** How far the plug-in's output is from the reference in tone, as RMS dB from 40 Hz to
            16 kHz, each at its own loudness; `amount` is how much of the way it should have gone.
        */
        double distanceFromReference (const juce::AudioBuffer<float>& output, double amount) const
        {
            const auto from = processor.getLatencySamples() + static_cast<int> (sessionRate);     // once the EQ is in
            const auto out = measure::longTerm (toStereo (output, from), sessionRate);
            const auto in = measure::longTerm (mine, sessionRate);
            const auto change = dsp::solveMatch (in, out, {});     // what the plug-in did, as a curve
            double sum = 0.0, middle = 0.0;
            int count = 0;

            for (int i = measure::pointAt (100.0); i <= measure::pointAt (10000.0); ++i, ++count)
                middle += amount * eq.gainDbAt (dsp::gridFrequency (i)) - static_cast<double> (change.db[static_cast<size_t> (i)]);

            middle /= count;
            count = 0;

            for (int i = measure::pointAt (40.0); i <= measure::pointAt (16000.0); ++i, ++count)
            {
                const auto error = amount * eq.gainDbAt (dsp::gridFrequency (i)) - static_cast<double> (change.db[static_cast<size_t> (i)]) - middle;
                sum += error * error;
            }

            return std::sqrt (sum / count);
        }

        double sessionRate;
        measure::KnownEq eq;
        signals::Stereo mine;
        files::TempFolder temp;
        juce::File file;
        Processor processor;
    };
}

PROREF_TEST (matchNeedsAReferenceAndSomeOfMyMix)
{
    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK (p.matchNow() == Processor::MatchOutcome::needsReference);
    CHECK (! p.getTone().getView().matched);

    Session session;
    CHECK (session.processor.matchNow() == Processor::MatchOutcome::needsAudio);

    // Two seconds are not enough; four are.
    run (session.processor, toBuffer (measure::programNoise (48000 * 2, 4)));
    CHECK (session.processor.matchNow() == Processor::MatchOutcome::needsAudio);
    CHECK (! session.processor.getTone().getView().matched);

    run (session.processor, toBuffer (measure::programNoise (48000 * 2, 5)));
    CHECK (session.processor.matchNow() == Processor::MatchOutcome::matched);

    const auto view = session.processor.getTone().getView();
    CHECK (view.matched && view.active);
    CHECK (view.referenceName == "reference");
    CHECK_NEAR (session.processor.getAnalysis().getCapture().seconds, 4.0, 0.3);
}

PROREF_TEST (matchMakesMyMixSoundLikeTheReference)
{
    Session session;
    auto& p = session.processor;
    session.match();

    // The reference was 6 dB louder: that is reported, and is not in the curve.
    // (The EQ's own middle gain between 100 Hz and 10 kHz counts as loudness too.)
    std::vector<double> gains;

    for (int i = measure::pointAt (100.0); i <= measure::pointAt (10000.0); ++i)
        gains.push_back (session.eq.gainDbAt (dsp::gridFrequency (i)));

    std::sort (gains.begin(), gains.end());
    CHECK_NEAR (p.getTone().getView().offsetDb, 6.02 + gains[gains.size() / 2], 0.3);

    // At an Amount of 100 % my mix comes out with the reference's tone.
    setParameter (p, params::id::toneAmount, 100.0f);
    const auto full = run (p, toBuffer (session.mine));
    const auto fullDistance = session.distanceFromReference (full, 1.0);
    CHECK_MSG (fullDistance <= 0.5, "RMS distance at 100 %: " << fullDistance << " dB");

    // At 50 %, the default, with exactly half the decibels.
    setParameter (p, params::id::toneAmount, 50.0f);
    const auto half = run (p, toBuffer (session.mine));
    const auto halfDistance = session.distanceFromReference (half, 0.5);
    CHECK_MSG (halfDistance <= 0.5, "RMS distance at 50 %: " << halfDistance << " dB");

    const auto view = p.getTone().getView();

    for (int i = 0; i < dsp::gridPoints; ++i)
        if (dsp::gridFrequency (i) >= 60.0)
            CHECK_NEAR (view.applied[static_cast<size_t> (i)], 0.5 * view.target[static_cast<size_t> (i)], 0.1);
}

PROREF_TEST (amountDefaultsToHalfAndNothingHappensBeforeAMatch)
{
    Session session;
    auto& p = session.processor;
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneAmount)->load(), 50.0, 0.0);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneSmooth)->load(), 2.0, 0.0);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneOn)->load(), 1.0, 0.0);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::latencyMode)->load(), 0.0, 0.0);

    // No match yet: whatever the controls say, my mix comes out as it went in, late by the latency.
    const auto input = toBuffer (session.mine);
    const auto latency = p.getLatencySamples();
    CHECK (latency == 12286);

    setParameter (p, params::id::toneAmount, 100.0f);
    setParameter (p, params::id::toneSmooth, 0.0f);
    CHECK (identicalFrom (run (p, input), delayed (input, latency), 0));
    CHECK (! p.getTone().getView().active);
}

PROREF_TEST (amountOfNothingAndPowerOffAreExactlyMyMix)
{
    Session session;
    auto& p = session.processor;
    session.match();

    const auto input = toBuffer (session.mine);
    const auto latency = p.getLatencySamples();
    const auto untouched = delayed (input, latency);
    const auto settled = latency + 4800;     // a tenth of a second for the fade

    // The EQ is in: the output is not my mix.
    p.prepareToPlay (rate, 512);
    CHECK (largestDifference (run (p, input), untouched, settled) > 0.01);

    // Amount 0: bit for bit my mix, as late as before.
    setParameter (p, params::id::toneAmount, 0.0f);
    p.prepareToPlay (rate, 512);
    CHECK (identicalFrom (run (p, input), untouched, 0));

    // Power off at any Amount: the same.
    setParameter (p, params::id::toneAmount, 100.0f);
    setParameter (p, params::id::toneOn, 0.0f);
    p.prepareToPlay (rate, 512);
    CHECK (identicalFrom (run (p, input), untouched, 0));

    // Bypassed with everything on: the same.
    setParameter (p, params::id::toneOn, 1.0f);
    setParameter (p, params::id::bypass, 1.0f);
    p.prepareToPlay (rate, 512);
    CHECK (identicalFrom (run (p, input), untouched, 0));
    setParameter (p, params::id::bypass, 0.0f);

    // And switched off while it runs, it is exactly my mix again once the fade is over.
    p.prepareToPlay (rate, 512);
    const auto output = runWith (p, input, 512, [&] (int done)
    {
        if (done == 512 * 94)
            setParameter (p, params::id::toneOn, 0.0f);
    });

    CHECK (largestDifference (output, untouched, settled) > 0.01);
    CHECK (identicalFrom (output, untouched, 512 * 94 + 4800));
    CHECK (p.getLatencySamples() == latency);
}

PROREF_TEST (matchingMyMixToItselfChangesNothing)
{
    // The reference is my own mix: there is nothing to change, at any Amount.
    const files::TempFolder temp;
    const auto mine = measure::programNoise (48000 * 8, 9);
    const auto file = temp.file ("same.wav");
    CHECK (files::write (file, mine, rate));

    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    p.getReferences().load (0, file);
    CHECK (p.getReferences().waitUntilLoaded (30000));

    run (p, toBuffer (mine));
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    setParameter (p, params::id::toneAmount, 100.0f);
    p.getTone().update();

    const auto view = p.getTone().getView();
    CHECK (view.matched);
    CHECK_NEAR (view.offsetDb, 0.0, 0.1);

    for (int i = 0; i < dsp::gridPoints; ++i)
    {
        CHECK_NEAR (view.target[static_cast<size_t> (i)], 0.0, 0.1);
        CHECK_NEAR (view.applied[static_cast<size_t> (i)], 0.0, 0.1);
    }
}

PROREF_TEST (matchSoundsTheSameInAnyBlockSize)
{
    Session session;
    auto& p = session.processor;
    session.match();

    const auto input = toBuffer (measure::programNoise (30000, 77));
    juce::AudioBuffer<float> first;

    for (const auto block : { 512, 1, 32, 64, 511, 4096 })
    {
        p.prepareToPlay (rate, block);
        const auto output = run (p, input, block);

        if (block == 512)
            first = output;
        else
            CHECK (identicalFrom (output, first, 0));
    }
}

PROREF_TEST (noToneControlEverClicks)
{
    // Sines at 100 Hz and 1 kHz while every control of the EQ is moved, and the bypass with it:
    // nowhere does the output step further than a sine of that level can.
    Session session;
    auto& p = session.processor;
    session.match();

    for (const auto frequency : { 100.0, 1000.0 })
    {
        p.prepareToPlay (rate, 256);
        const auto tone = toBuffer (signals::sine (rate, frequency, -6.0, 6.0));

        const auto output = runWith (p, tone, 256, [&] (int done)
        {
            const auto step = done / 256;

            // The Amount swept up and down all the time.
            setParameter (p, params::id::toneAmount, 50.0f + 50.0f * std::sin (static_cast<float> (step) * 0.11f));

            if (step % 97 == 40)   setParameter (p, params::id::toneOn, 0.0f);
            if (step % 97 == 70)   setParameter (p, params::id::toneOn, 1.0f);
            if (step % 131 == 60)  setParameter (p, params::id::toneSmooth, static_cast<float> ((step / 131) % 5));
            if (step % 149 == 90)  setParameter (p, params::id::toneLow, 20.0f + static_cast<float> (step % 7) * 40.0f);
            if (step % 149 == 120) setParameter (p, params::id::toneHigh, 20000.0f - static_cast<float> (step % 5) * 3000.0f);
            if (step % 211 == 100) setParameter (p, params::id::bypass, 1.0f);
            if (step % 211 == 150) setParameter (p, params::id::bypass, 0.0f);
            if (step == 500)       p.clearMatch();
            if (step == 600)       CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        });

        // The EQ adds at most 12 dB; a full-scale sine of that level steps by 2 pi f / rate.
        const auto limit = static_cast<float> (signals::dbToGain (-6.0 + 12.0) * 2.0 * signals::pi * frequency / rate);
        CHECK_LESS (largestStep (output, p.getLatencySamples() + 512), limit * 1.05f + 0.002f);

        setParameter (p, params::id::toneOn, 1.0f);
        setParameter (p, params::id::bypass, 0.0f);
        setParameter (p, params::id::toneLow, 20.0f);
        setParameter (p, params::id::toneHigh, 20000.0f);
    }
}

PROREF_TEST (latencyIsTheLatencyModesAlone)
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        Session session (sampleRate);
        auto& p = session.processor;
        const auto scale = sampleRate > 100000.0 ? 4 : (sampleRate > 50000.0 ? 2 : 1);
        const auto mastering = 12288 * scale - 2;     // the phase repair's 6144 * scale, the EQ's 4096 * scale - 1 and the band split's 2048 * scale - 1
        CHECK (p.getLatencySamples() == mastering);

        // Nothing but the mode moves it: not a match, the Amount, the power button or the bypass.
        session.match();
        CHECK (p.getLatencySamples() == mastering);

        for (const auto id : { params::id::toneOn, params::id::bypass })
        {
            setParameter (p, id, juce::approximatelyEqual (p.getState().getRawParameterValue (id)->load(), 0.0f) ? 1.0f : 0.0f);
            p.getTone().update();
            p.updateLatency();
            CHECK (p.getLatencySamples() == mastering);
        }

        setParameter (p, params::id::toneOn, 1.0f);
        setParameter (p, params::id::bypass, 0.0f);
        setParameter (p, params::id::toneAmount, 100.0f);

        // With the EQ in, an impulse comes out centred on exactly the latency: the linear-phase
        // FIR is the same either side of it.
        const auto impulseAt = 1000;
        juce::AudioBuffer<float> impulse (2, 2 * mastering + 4096);
        impulse.clear();
        impulse.setSample (0, impulseAt, 1.0f);
        impulse.setSample (1, impulseAt, 1.0f);

        p.prepareToPlay (sampleRate, 512);
        const auto late = run (p, impulse);
        const auto centre = impulseAt + mastering;
        CHECK (late.getMagnitude (0, impulseAt) < 1.0e-6f);

        auto peak = 0;

        for (int i = 0; i < late.getNumSamples(); ++i)
            if (std::abs (late.getSample (0, i)) > std::abs (late.getSample (0, peak)))
                peak = i;

        CHECK (peak == centre);

        for (int k = 1; k < 200; ++k)
            CHECK_NEAR (late.getSample (0, centre - k), late.getSample (0, centre + k), 1.0e-6);

        // Low latency: not late at all, and the impulse's response starts where the impulse is.
        setParameter (p, params::id::latencyMode, 1.0f);
        p.getTone().update();
        p.updateLatency();
        CHECK (p.getLatencySamples() == 0);

        p.prepareToPlay (sampleRate, 512);
        const auto prompt = run (p, impulse);
        CHECK (prompt.getMagnitude (0, impulseAt) < 1.0e-6f);
        CHECK (std::abs (prompt.getSample (0, impulseAt)) > 0.5f);
        peak = 0;

        for (int i = 0; i < prompt.getNumSamples(); ++i)
            if (std::abs (prompt.getSample (0, i)) > std::abs (prompt.getSample (0, peak)))
                peak = i;

        CHECK (peak == impulseAt);
    }
}

PROREF_TEST (lowLatencyModeHasTheSameTone)
{
    Session session (rate, 512, true);
    auto& p = session.processor;
    CHECK (p.getLatencySamples() == 0);
    session.match();
    setParameter (p, params::id::toneAmount, 100.0f);

    const auto output = run (p, toBuffer (session.mine));
    const auto distance = session.distanceFromReference (output, 1.0);
    CHECK_MSG (distance <= 0.5, "RMS distance in low latency: " << distance << " dB");
}

PROREF_TEST (matchIsSavedWithTheSession)
{
    juce::MemoryBlock saved;
    juce::AudioBuffer<float> expected;
    const auto input = toBuffer (measure::programNoise (48000 * 2, 15));
    engine::ToneView before;

    {
        Session session;
        auto& p = session.processor;
        session.match();
        setParameter (p, params::id::toneAmount, 80.0f);
        setParameter (p, params::id::toneSmooth, 1.0f);
        setParameter (p, params::id::toneLow, 60.0f);
        setParameter (p, params::id::toneHigh, 12000.0f);
        p.getStateInformation (saved);

        p.prepareToPlay (rate, 512);
        expected = run (p, input);
        before = p.getTone().getView();

        // Nothing of the licence or of anything else is in the saved match: two spectra, a
        // length and a name.
        const auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), static_cast<int> (saved.getSize()));
        CHECK (xml != nullptr && xml->getChildByName ("Match") != nullptr);
    }

    // Reloaded in a new plug-in, before prepareToPlay as hosts do, and with the reference's file
    // gone: the same sound, sample for sample, from the first sample.
    Processor p;
    p.setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);

    const auto view = p.getTone().getView();
    CHECK (view.matched && view.active);
    CHECK (view.referenceName == "reference");
    CHECK_NEAR (view.offsetDb, before.offsetDb, 1.0e-6);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneAmount)->load(), 80.0, 1.0e-4);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneLow)->load(), 60.0, 1.0e-3);
    CHECK (identicalFrom (run (p, input), expected, 0));

    // Reloaded while it is running, the other way round: a state without a match takes it away.
    Processor empty;
    juce::MemoryBlock none;
    empty.getStateInformation (none);
    p.setStateInformation (none.getData(), static_cast<int> (none.getSize()));
    CHECK (! p.getTone().getView().matched);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneAmount)->load(), 50.0, 1.0e-4);
}

PROREF_TEST (damagedMatchInAStateIsNoMatch)
{
    Session session;
    session.match();
    juce::MemoryBlock saved;
    session.processor.getStateInformation (saved);

    auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), static_cast<int> (saved.getSize()));
    CHECK (xml != nullptr);

    for (const auto* damage : { "", "not base64 at all!", "AAAA" })
    {
        xml->getChildByName ("Match")->setAttribute ("mine", damage);
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (*xml, block);

        Processor p;
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        p.setStateInformation (block.getData(), static_cast<int> (block.getSize()));
        CHECK (! p.getTone().getView().matched);

        const auto input = toBuffer (signals::noise (20000, 3));
        CHECK (identicalFrom (run (p, input), delayed (input, p.getLatencySamples()), 0));
    }
}

PROREF_TEST (matchNeverAllocatesOnTheAudioThread)
{
    Session session;
    auto& p = session.processor;
    session.match();

    auto buffer = toBuffer (measure::programNoise (512, 8));
    juce::MidiBuffer midi;
    p.processBlock (buffer, midi);
    int counted = 0;

    for (int block = 0; block < 400; ++block)
    {
        // The controls move and the EQ is made again, off the audio thread...
        setParameter (p, params::id::toneAmount, static_cast<float> (block % 100));

        if (block % 50 == 25)
            setParameter (p, params::id::latencyMode, static_cast<float> ((block / 50) % 2));

        p.getTone().update();

        // ...and the audio thread takes each new one up without allocating or freeing.
        const test::AllocationCount allocations;
        p.processBlock (buffer, midi);

        if (block % 7 == 0)
            p.processBlockBypassed (buffer, midi);

        if (block == 200)
            p.reset();

        counted += allocations.count();
    }

    CHECK (counted == 0);
}

PROREF_TEST (aBounceUsesTheControlsAsTheyAre)
{
    // Offline nothing may lag: a control moved before a block is in the sound of that block.
    Session session;
    auto& p = session.processor;
    session.match();
    setParameter (p, params::id::toneAmount, 0.0f);
    p.prepareToPlay (rate, 512);
    p.setNonRealtime (true);

    const auto input = toBuffer (measure::programNoise (48000, 12));
    auto buffer = input;
    juce::MidiBuffer midi;

    for (int start = 0; start < buffer.getNumSamples(); start += 512)
    {
        if (start == 512 * 40)
            setParameter (p, params::id::toneAmount, 100.0f);

        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
        p.processBlock (block, midi);
    }

    p.setNonRealtime (false);

    // Up to the block of the change: my mix. From its first samples on: no longer. (What the
    // EQ puts out in that block leaves the plug-in 2047 samples later: the band split after
    // the EQ passes everything on that much later.)
    const auto untouched = delayed (input, p.getLatencySamples());
    const auto changeAt = 512 * 40 + 2047;
    juce::AudioBuffer<float> head (buffer.getArrayOfWritePointers(), 2, 0, changeAt), untouchedHead (2, changeAt);
    untouchedHead.copyFrom (0, 0, untouched, 0, 0, changeAt);
    untouchedHead.copyFrom (1, 0, untouched, 1, 0, changeAt);
    CHECK (identicalFrom (head, untouchedHead, 0));

    double difference = 0.0;

    for (int i = changeAt; i < changeAt + 512; ++i)
        difference = std::max (difference, static_cast<double> (std::abs (buffer.getSample (0, i) - untouched.getSample (0, i))));

    CHECK (difference > 1.0e-4);
}

PROREF_TEST (eqRecoversFromSamplesThatAreNotNumbers)
{
    Session session;
    auto& p = session.processor;
    session.match();
    setParameter (p, params::id::toneAmount, 100.0f);
    p.prepareToPlay (rate, 512);

    auto input = toBuffer (measure::programNoise (48000, 2));
    const auto clean = run (p, input);

    input.setSample (0, 5000, std::numeric_limits<float>::quiet_NaN());
    input.setSample (1, 5001, std::numeric_limits<float>::infinity());
    p.prepareToPlay (rate, 512);
    const auto output = run (p, input);

    // Nothing that is not a number comes out, and once the bad samples are out of the FIR the
    // output is what it would have been.
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < output.getNumSamples(); ++i)
            CHECK (std::isfinite (output.getSample (c, i)));

    // (The phase repair before the FIR hands them on 6144 samples later. The FIR is 8192 samples
    // long, and its blocks hold a sample for up to 2048 more; the band split after it passes
    // what it is given 2047 samples later.)
    CHECK (identicalFrom (output, clean, 5002 + 6144 + 8192 + 2048 + 2047));
}

PROREF_TEST (aFaultAheadOfThePlugInIsNoPartOfTheEqMatch)
{
    // Two seconds into my mix something ahead of the plug-in goes wrong for a moment, and what it
    // puts out stays a number all the way: one sample a million million times full scale; a
    // filter out of control for ten samples, up to 1e9; one sample just past what sound can be.
    // Six clean seconds follow, and MATCH is pressed. The fault is no part of my mix: the EQ is
    // the one the same press makes without it. (With the fault in the spectrum the EQ is made
    // from, that one click is louder than all the music together, the spectrum of my mix is the
    // click's, which is level, and the EQ is made for a mix that was never played.)
    static constexpr int at = 2 * 48000;

    struct Pressed
    {
        dsp::GridCurve target {}, applied {};
        double seconds = 0.0;
    };

    const auto pressed = [] (const signals::Stereo& played)
    {
        Session session;
        auto& p = session.processor;
        setParameter (p, params::id::toneAmount, 100.0f);
        run (p, toBuffer (played));
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);

        const auto view = p.getTone().getView();
        CHECK (view.matched && view.active);
        return Pressed { view.target, view.applied, p.getAnalysis().getCapture().seconds };
    };

    const auto apart = [] (const dsp::GridCurve& a, const dsp::GridCurve& b)
    {
        double most = 0.0;

        for (size_t i = 0; i < a.size(); ++i)
            most = std::max (most, std::abs (static_cast<double> (a[i]) - static_cast<double> (b[i])));

        return most;
    };

    const Session material;
    const auto& mine = material.mine;
    const auto clean = pressed (mine);

    // The EQ has something to do here: without that, "the same EQ" would say nothing.
    CHECK_GREATER (apart (clean.applied, dsp::GridCurve {}), 3.0);

    auto oneSample = mine;
    oneSample.left[static_cast<size_t> (at)] = 1.0e12f;
    oneSample.right[static_cast<size_t> (at + 3)] = -1.0e12f;

    auto runUp = mine;
    {
        double value = 1.0;

        for (int i = 0; i < 10; ++i, value *= -9.5)
        {
            runUp.left[static_cast<size_t> (at + i)] = static_cast<float> (value);
            runUp.right[static_cast<size_t> (at + i)] = static_cast<float> (value);
        }
    }

    auto justOver = mine;
    justOver.left[static_cast<size_t> (at)] = 101.0f;

    struct Fault { const char* what; const signals::Stereo* played; };

    const Fault faults[] = {
        { "one sample of 1e12 in each channel", &oneSample },
        { "grows to 1e9 in ten samples and is over, a number all the way", &runUp },
        { "one sample of 101 times full scale, just past +40 dBFS", &justOver },
    };

    for (const auto& fault : faults)
    {
        const auto got = pressed (*fault.played);
        const auto targetApart = apart (got.target, clean.target);
        const auto appliedApart = apart (got.applied, clean.applied);

        CHECK_MSG (appliedApart <= 0.1, fault.what << ": the EQ is up to " << appliedApart << " dB from the one made without the fault (limit 0.1)");
        CHECK_MSG (targetApart <= 0.1, fault.what << ": the match's curve is up to " << targetApart << " dB from the one made without the fault (limit 0.1)");

        // What is left out is the fault and no more than the frames it lies in: a third of a
        // second at the most of the eight.
        CHECK_MSG (got.seconds < clean.seconds && got.seconds > clean.seconds - 0.35,
                   fault.what << ": " << got.seconds << " s of my mix are matched from, " << clean.seconds << " s without the fault");

        std::printf ("    %s: the EQ is within %.3f dB of the one made without the fault (its curve within %.3f dB), from %.2f s of my mix (%.2f s)\n",
                     fault.what, appliedApart, targetApart, got.seconds, clean.seconds);
    }

    // A sample of exactly a hundred times full scale is the loudest that still counts as sound:
    // it is in the spectrum, as any loud click in my mix is.
    {
        auto loudest = mine;
        loudest.left[static_cast<size_t> (at)] = 100.0f;
        const auto got = pressed (loudest);
        CHECK_NEAR (got.seconds, clean.seconds, 1.0e-9);
        CHECK_GREATER (apart (got.applied, clean.applied), 0.1);
    }
}

PROREF_TEST (lockedPlugInIsAsLateAsAnUnlockedOne)
{
    // Covered for the locked plug-in itself in the activation tests; here: with a match and
    // every control on, bypassing by the host's call gives my mix, exactly, at the same latency.
    Session session;
    auto& p = session.processor;
    session.match();
    setParameter (p, params::id::toneAmount, 100.0f);
    p.prepareToPlay (rate, 512);

    const auto input = toBuffer (measure::programNoise (30000, 6));
    auto buffer = input;
    juce::MidiBuffer midi;

    for (int start = 0; start < buffer.getNumSamples(); start += 512)
    {
        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
        p.processBlockBypassed (block, midi);
    }

    CHECK (identicalFrom (buffer, delayed (input, p.getLatencySamples()), 0));
}
