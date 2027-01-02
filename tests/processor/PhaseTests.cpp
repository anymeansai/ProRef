// The phase repair as a host drives the plug-in: off until its key is pressed; before the EQ and
// the bands; in Mastering alone, where the plug-in is as late with it as it says, whatever its key
// and knob say; my mix bit for bit when it has nothing to do; no clicks; and saved with the session
// (docs/BUILD_PLAN.md, 2.9, 5.4).
//
// What the module decides, how fast and how well it repairs, is tests/dsp/PhaseAlignTests.cpp's
// business. The faults here are ones that leave no doubt (a whole channel upside down for as long
// as the test plays), and where a figure would depend on a decision the plug-in is held against a
// module of the test's own, which was given the same audio.

#include "Allocations.h"
#include "TestFramework.h"
#include "activation/Support.h"
#include "dsp/PhaseLab.h"
#include "dsp/Signals.h"
#include "dsp/Width.h"
#include "processor/PlugIn.h"
#include "processor/SessionOfM4.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"
#include "engine/DynamicsMatch.h"
#include "engine/PhaseStage.h"
#include "ui/ReferencingPanel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace proref;
using namespace plugin;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int stageLate = 6144;                 // the phase repair at 48 kHz
    constexpr int restLate = 4095 + 2047;           // the EQ and the band split after it
    constexpr int late = stageLate + restLate;      // Mastering at 48 kHz: 12286
    constexpr int fade = 1440;                      // 30 ms

    signals::Stereo part (const signals::Stereo& s, int from, int count)
    {
        signals::Stereo p;
        p.left.assign (s.left.begin() + from, s.left.begin() + from + count);
        p.right.assign (s.right.begin() + from, s.right.begin() + from + count);
        return p;
    }

    signals::Stereo silence (int count)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (count), 0.0f);
        s.right.assign (static_cast<size_t> (count), 0.0f);
        return s;
    }

    signals::Stereo joined (signals::Stereo first, const signals::Stereo& second)
    {
        first.append (second);
        return first;
    }

    /** Ten seconds of a made-up mix with its whole right channel upside down. */
    const signals::Stereo& wholeFault()
    {
        static const auto made = phaselab::rightInverted (phaselab::mixDown (phaselab::mixParts (rate, 10.0)));
        return made;
    }

    /** A sine in both channels, the right one upside down. */
    signals::Stereo invertedSine (double hz, double seconds)
    {
        return phaselab::rightInverted (signals::sine (rate, hz, -6.0, seconds));
    }

    /** What a module of the test's own makes of the signal, late by nothing: with its key on, from
        the first sample. (Denormal numbers are read as nothing, as the plug-in has it.)
    */
    signals::Stereo repairedAlone (const signals::Stereo& input, float amount, double sampleRate = rate)
    {
        const juce::ScopedNoDenormals noDenormals;
        dsp::PhaseAlign module;
        module.prepare (sampleRate, 512);
        module.setOn (true);
        module.setAmount (amount);
        return phaselab::play (module, input);
    }

    //==============================================================================
    /** What the plug-in's two threads would do within a few milliseconds, done now. */
    void settle (Processor& p)
    {
        p.getTone().update();
        p.getDynamics().update();
    }

    float valueOf (Processor& p, const char* id)     { return p.getState().getRawParameterValue (id)->load(); }

    void setPhase (Processor& p, float amount, bool on = true)
    {
        setParameter (p, params::id::phaseAmount, amount);
        setParameter (p, params::id::phaseOn, on ? 1.0f : 0.0f);
    }

    /** The latency mode, in force from the next block on, and the host told of its latency. */
    void setLowLatency (Processor& p, bool lowLatency)
    {
        setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        p.getTone().update();
        p.updateLatency();
    }

    void prepare (Processor& p, double sampleRate = rate, int blockSize = 512)
    {
        p.setPlayConfigDetails (2, 2, sampleRate, blockSize);
        p.prepareToPlay (sampleRate, blockSize);
    }

    juce::MemoryBlock saved (Processor& p)
    {
        juce::MemoryBlock state;
        p.getStateInformation (state);
        return state;
    }

    std::unique_ptr<juce::XmlElement> xmlOf (const juce::MemoryBlock& state)
    {
        return juce::AudioProcessor::getXmlFromBinary (state.getData(), static_cast<int> (state.getSize()));
    }

    juce::MemoryBlock stateOf (const juce::XmlElement& xml)
    {
        juce::MemoryBlock state;
        juce::AudioProcessor::copyXmlToBinary (xml, state);
        return state;
    }

    /** The session of the build before (SessionOfM4.h), with a file that is not there in its slot:
        the slot comes back with all it had kept, and no audio.
    */
    std::unique_ptr<juce::XmlElement> sessionOfM4()
    {
        auto xml = juce::parseXML (m4session::text());
        auto* references = xml != nullptr ? xml->getChildByName ("References") : nullptr;
        auto* slot = references != nullptr ? references->getChildByName ("Slot") : nullptr;
        CHECK (slot != nullptr);

        if (slot != nullptr)
            slot->setAttribute ("path", juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ProRef not there.wav").getFullPathName());

        return xml;
    }

    /** A plug-in with a session in it, restored before prepareToPlay as hosts do, and ready to play. */
    std::unique_ptr<Processor> restored (const juce::XmlElement& xml, bool lowLatency = false, double sampleRate = rate)
    {
        const auto state = stateOf (xml);
        auto p = std::make_unique<Processor>();
        p->setStateInformation (state.getData(), static_cast<int> (state.getSize()));
        setParameter (*p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        prepare (*p, sampleRate);
        CHECK (p->getReferences().waitUntilLoaded (30000));
        settle (*p);
        return p;
    }

    /** The same session, whole match and all, with the Phase key as asked. */
    std::unique_ptr<Processor> matchedWithPhase (bool on, float amount = 100.0f, bool lowLatency = false, double sampleRate = rate)
    {
        const auto xml = sessionOfM4();
        auto p = restored (*xml, lowLatency, sampleRate);
        setPhase (*p, amount, on);
        CHECK (p->getTone().getView().active && p->getDynamics().getView().matched && p->getDynamics().getView().stereo.matched);
        return p;
    }

    //==============================================================================
    /** A plug-in being played a signal, stretch by stretch, with something done between two
        blocks. What it puts out is kept.
    */
    struct Player
    {
        Player (Processor& processorToPlay, const signals::Stereo& signal, int size) : p (processorToPlay), input (signal), blockSize (size) {}

        void block (bool bypassedCall = false)
        {
            const auto count = std::min (blockSize, input.size() - position());
            CHECK (count > 0);

            if (count <= 0)
                return;

            const auto played = throughPlugIn (p, part (input, position(), count), count, bypassedCall);
            output.append (played);
        }

        void play (double seconds)
        {
            for (const auto until = position() + static_cast<int> (seconds * rate); position() < until;)
                block();
        }

        /** Until the module is turning something, and a little longer; false if it never does. */
        bool playUntilCorrecting()
        {
            while (! p.getPhase().activity().correcting && position() + blockSize < input.size() - static_cast<int> (2.5 * rate))
                block();

            play (0.6);
            return p.getPhase().activity().correcting;
        }

        int position() const    { return output.size(); }

        Processor& p;
        const signals::Stereo& input;
        const int blockSize;
        signals::Stereo output;
    };

    /** How far the output may go from one sample to the next between two places: what my mix
        does there, late and not late, with five per cent and 0.002 over it.
    */
    float stepLimit (const signals::Stereo& input, int from, int to)
    {
        return 1.05f * largestStep (input, from - late, to) + 0.002f;
    }

    /** Counts what a host is told of a new latency. */
    struct LatencyNotices final : juce::AudioProcessorListener
    {
        explicit LatencyNotices (Processor& processor) : p (processor)      { p.addListener (this); }
        ~LatencyNotices() override                                          { p.removeListener (this); }

        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override   { count += details.latencyChanged ? 1 : 0; }

        Processor& p;
        int count = 0;
    };

    /** A host's transport, running: it gives the song's time, and remembers whether the audio
        thread that asked had denormal numbers switched off.
    */
    struct Transport final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            ++asked;
            askedWithDenormals += juce::FloatVectorOperations::areDenormalsDisabled() ? 0 : 1;

            PositionInfo info;
            info.setTimeInSamples (time);
            info.setIsPlaying (true);
            return info;
        }

        juce::int64 time = 0;
        mutable int asked = 0, askedWithDenormals = 0;
    };

    /** A plug-in on a computer that is not activated yet. */
    struct Locked
    {
        Locked()
            : transport (std::make_shared<activationtest::FakeTransport>()),
              activation (std::make_shared<licensing::Activation> (activationtest::testOptions (transport, scratch.file()))),
              processor (activation)
        {
            CHECK (processor.isLocked());
        }

        void activate()
        {
            const auto key = activationtest::makeKey (50);
            transport->push (activationtest::activatedReply (key, activationtest::testMachineId()));
            const auto answered = std::make_shared<bool> (false);
            CHECK (! activation->activate (key, [answered] (const licensing::Result&) { *answered = true; }).has_value());
            CHECK (activationtest::pumpUntil ([answered] { return *answered; }));
            CHECK (! processor.isLocked());
        }

        void deactivate()
        {
            transport->push (activationtest::deactivatedReply());
            const auto answered = std::make_shared<bool> (false);
            CHECK (! activation->deactivate ([answered] (const licensing::Result&) { *answered = true; }).has_value());
            CHECK (activationtest::pumpUntil ([answered] { return *answered; }));
            CHECK (processor.isLocked());
        }

        activationtest::ScratchFolder scratch;
        std::shared_ptr<activationtest::FakeTransport> transport;
        std::shared_ptr<licensing::Activation> activation;
        Processor processor;
    };

    /** Every tag, attribute and parameter a saved session has, by name. */
    std::set<std::string> namesIn (const juce::XmlElement& xml)
    {
        std::set<std::string> names;
        const auto tag = xml.getTagName().toStdString();
        names.insert (tag == "PARAM" ? tag + " " + xml.getStringAttribute ("id").toStdString() : tag);

        for (int i = 0; i < xml.getNumAttributes(); ++i)
            names.insert (tag + "." + xml.getAttributeName (i).toStdString());

        for (const auto* child : xml.getChildIterator())
            for (const auto& name : namesIn (*child))
                names.insert (name);

        return names;
    }
}

//==============================================================================
// The two parameters, and the session.

PROREF_TEST (phaseIsOffAndAtSeventyUntilItIsAskedFor)
{
    Processor p;
    auto* amount = p.getState().getParameter (params::id::phaseAmount);
    auto* power = p.getState().getParameter (params::id::phaseOn);
    CHECK (amount != nullptr && power != nullptr);

    if (amount == nullptr || power == nullptr)
        return;

    CHECK_NEAR (valueOf (p, params::id::phaseAmount), 70.0, 0.0);
    CHECK_NEAR (amount->convertFrom0to1 (amount->getDefaultValue()), 70.0, 1.0e-4);
    CHECK_NEAR (amount->convertFrom0to1 (0.0f), 0.0, 0.0);
    CHECK_NEAR (amount->convertFrom0to1 (1.0f), 100.0, 0.0);
    CHECK_NEAR (amount->convertFrom0to1 (amount->convertTo0to1 (33.33f)), 33.3, 1.0e-4);       // in tenths
    CHECK (amount->getText (amount->getValue(), 16) == "70");
    CHECK (amount->getLabel() == "%");
    CHECK (amount->getName (64) == "Phase amount");
    CHECK_NEAR (valueOf (p, params::id::phaseOn), 0.0, 0.0);
    CHECK_NEAR (power->getDefaultValue(), 0.0, 0.0);
    CHECK (power->getName (64) == "Phase");

    // The parameters of the builds before keep their places: some hosts know them by number.
    const std::vector<juce::String> order
    {
        "bypass", "listenB", "levelMatch", "referenceTrim", "monitor", "playMode", "toneAmount", "toneSmooth", "toneOn", "toneLow",
        "toneHigh", "latencyMode", "dynamicsAmount", "dynamicsOn", "stereoAmount", "stereoOn", "phaseAmount", "phaseOn"
    };

    CHECK (static_cast<size_t> (p.getParameters().size()) == order.size());

    for (int i = 0; i < std::min (p.getParameters().size(), static_cast<int> (order.size())); ++i)
    {
        const auto* withId = dynamic_cast<const juce::AudioProcessorParameterWithID*> (p.getParameters()[i]);
        CHECK_MSG (withId != nullptr && withId->paramID == order[static_cast<size_t> (i)], "parameter " << i << " is not " << order[static_cast<size_t> (i)]);
    }
}

PROREF_TEST (sessionOfM4OpensWithPhaseOff)
{
    // A session saved by the build before there was a phase repair (SessionOfM4.h: written by that
    // build, kept as it wrote it). It opens with the whole of its match and the Phase key off.
    const auto old = sessionOfM4();
    CHECK (old->getIntAttribute ("stateVersion") == 3);
    CHECK (old->getChildByAttribute ("id", params::id::phaseOn) == nullptr && old->getChildByAttribute ("id", params::id::phaseAmount) == nullptr);

    const auto opensAsBefore = [&old] (Processor& p, const char* what)
    {
        CHECK_MSG (valueOf (p, params::id::phaseOn) <= 0.0f, what);
        CHECK_NEAR (valueOf (p, params::id::phaseAmount), 70.0, 0.0);
        CHECK_NEAR (valueOf (p, params::id::toneAmount), 60.0, 0.0);
        CHECK_NEAR (valueOf (p, params::id::dynamicsAmount), 80.0, 0.0);
        CHECK_NEAR (valueOf (p, params::id::stereoAmount), 90.0, 0.0);

        // Both halves of the match, number for number.
        const auto now = xmlOf (saved (p));
        CHECK_MSG (now != nullptr && now->getIntAttribute ("stateVersion") == 4 && Processor::stateVersion == 4, what);

        for (const auto* name : { "Match", "Dynamics" })
        {
            const auto* held = old->getChildByName (name);
            const auto* kept = now != nullptr ? now->getChildByName (name) : nullptr;
            CHECK_MSG (held != nullptr && kept != nullptr && kept->isEquivalentTo (held, true), what << ": " << name);
            CHECK (kept == nullptr || ! kept->hasAttribute ("phase"));
        }
    };

    const auto p = restored (*old);
    opensAsBefore (*p, "a new plug-in");

    // And over a session with Phase at work: nothing of that is left.
    const auto q = matchedWithPhase (true, 100.0f);
    const auto state = stateOf (*old);
    q->setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    CHECK (q->getReferences().waitUntilLoaded (30000));
    settle (*q);
    opensAsBefore (*q, "a plug-in with Phase on");
}

PROREF_TEST (sessionOfM4PlaysAsItDid)
{
    // The same session, played what it was played before: what came out then comes out now, as much
    // later as the phase repair is. (That is a whole number of blocks of 512, and of the pieces the
    // dynamics work in, so every one of them falls where it did.) The two builds may be made by
    // different compilers for different processors: -100 dBFS is allowed for that.
    const auto old = sessionOfM4();
    const auto then = m4session::played();
    CHECK (then[0].size() == static_cast<size_t> (m4session::numFrames) && then[1].size() == then[0].size());

    if (then[0].size() != static_cast<size_t> (m4session::numFrames) || then[1].size() != then[0].size())
        return;

    signals::Stereo input;

    for (int i = 0; i < m4session::firstFrame + m4session::numFrames + stageLate; ++i)
    {
        input.left.push_back (m4session::inputAt (0, i));
        input.right.push_back (m4session::inputAt (1, i));
    }

    const auto p = restored (*old);
    CHECK (p->getLatencySamples() == 12286 && m4session::latency + stageLate == 12286);
    const auto now = throughPlugIn (*p, input);

    signals::Stereo before;
    before.left = then[0];
    before.right = then[1];
    const auto apart = largestDifference (now, m4session::firstFrame + stageLate, before, 0, m4session::numFrames);
    CHECK_LESS (apart, 1.0e-5);
    CHECK_GREATER (largestDifference (now, m4session::firstFrame + stageLate, delayedBy (input, late), m4session::firstFrame + stageLate, m4session::numFrames), 0.01);
    std::printf ("    the session of the build before plays within %.1f dBFS of what it played (limit -100)\n", 20.0 * std::log10 (std::max (1.0e-15, apart)));

    // With the key on and an Amount of nothing it is this build's own sound again, to the bit.
    const auto q = matchedWithPhase (true, 0.0f);
    CHECK (sameBits (throughPlugIn (*q, input), now));
}

PROREF_TEST (sessionKeepsThePhaseKeyAndAmount)
{
    const auto old = sessionOfM4();
    const auto p = restored (*old);
    setPhase (*p, 33.3f);
    const auto state = saved (*p);
    const auto xml = xmlOf (state);
    CHECK (xml != nullptr && xml->getIntAttribute ("stateVersion") == 4);

    if (xml == nullptr)
        return;

    // The two parameters, and nothing else that was not in a session before.
    auto expected = namesIn (*old);
    expected.insert ("PARAM phaseAmount");
    expected.insert ("PARAM phaseOn");
    CHECK (namesIn (*xml) == expected);

    const auto q = restored (*xml);
    CHECK_NEAR (valueOf (*q, params::id::phaseAmount), 33.3, 1.0e-4);
    CHECK_NEAR (valueOf (*q, params::id::phaseOn), 1.0, 0.0);
    CHECK (saved (*q) == state);

    // And the two sound the same, to the bit, with the module at work.
    const auto input = part (wholeFault(), 0, 3 * 48000);
    prepare (*p);
    settle (*p);
    const auto sound = throughPlugIn (*p, input);
    CHECK (p->getPhase().activity().correcting);
    CHECK (sameBits (throughPlugIn (*q, input), sound));

    const auto off = restored (*xml);
    setParameter (*off, params::id::phaseOn, 0.0f);
    CHECK (! sameBits (throughPlugIn (*off, input), sound));
}

PROREF_TEST (damagedPhaseValuesNeverReachTheModule)
{
    // A saved Phase Amount or key with something else in it than its number. Every parameter is a
    // number after that, and so is everything that is played.
    struct Case { const char* id; const char* saved; float amount; float on; };

    for (const auto& c : { Case { "phaseAmount", "nan", 70.0f, 1.0f }, Case { "phaseAmount", "inf", 70.0f, 1.0f }, Case { "phaseAmount", "-inf", 70.0f, 1.0f },
                           Case { "phaseAmount", "seventy", 0.0f, 1.0f }, Case { "phaseAmount", "", 0.0f, 1.0f },
                           Case { "phaseAmount", "1e9", 100.0f, 1.0f }, Case { "phaseAmount", "-5", 0.0f, 1.0f },
                           Case { "phaseOn", "nan", 40.0f, 0.0f }, Case { "phaseOn", "7", 40.0f, 1.0f },
                           Case { "phaseOn", "-1", 40.0f, 0.0f }, Case { "phaseOn", "yes", 40.0f, 0.0f } })
    {
        auto xml = sessionOfM4();

        for (const auto* id : { "phaseAmount", "phaseOn" })
        {
            auto* parameter = xml->createNewChildElement ("PARAM");
            parameter->setAttribute ("id", id);
            parameter->setAttribute ("value", juce::String (id) == c.id ? c.saved : juce::String (id) == "phaseOn" ? "1.0" : "40.0");
        }

        const auto p = restored (*xml);
        CHECK_MSG (std::abs (valueOf (*p, params::id::phaseAmount) - c.amount) < 1.0e-4f, c.id << " of '" << c.saved << "': the Amount is " << valueOf (*p, params::id::phaseAmount));
        CHECK_MSG (std::abs (valueOf (*p, params::id::phaseOn) - c.on) < 1.0e-4f, c.id << " of '" << c.saved << "': the key is " << valueOf (*p, params::id::phaseOn));

        for (auto* parameter : p->getParameters())
            CHECK_MSG (std::isfinite (parameter->getValue()), c.id << " of '" << c.saved << "'");

        const auto output = throughPlugIn (*p, part (wholeFault(), 0, 3 * 48000));
        CHECK_MSG (allFinite (output), c.id << " of '" << c.saved << "'");
        CHECK_MSG (p->getPhase().activity().correcting == (c.on > 0.5f && c.amount > 0.0f), c.id << " of '" << c.saved << "'");
    }

    // The parameter's own store with a value in it that is no number, as no session can put it
    // there: the audio thread reads that as the key off.
    for (const auto* id : { params::id::phaseAmount, params::id::phaseOn })
    {
        for (const auto bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
        {
            Processor p;
            setPhase (p, 100.0f);
            prepare (p);
            p.getState().getRawParameterValue (id)->store (bad);
            const auto input = part (wholeFault(), 0, 48000);
            CHECK_MSG (sameBits (throughPlugIn (p, input), delayedBy (input, late)), id << " is " << bad);
        }
    }
}

PROREF_TEST (aMatchWhosePhaseSettingCannotBeReadIsKept)
{
    // The Phase setting a saved match was made for, with something else in it than a number from 0
    // to 100: the match is there, whole, and what it was made for is not known. It is saved again
    // as not known. (A session without one was made with no phase repair: sessionOfM4OpensWithPhaseOff.)
    const auto old = sessionOfM4();
    const auto packed = old->getChildByName ("Dynamics")->getStringAttribute ("data");

    struct Case { const char* saved; float read; };

    for (const auto& c : { Case { "nan", -1.0f }, Case { "-1", -1.0f }, Case { "-0.0", -1.0f }, Case { "500", -1.0f }, Case { "100.1", -1.0f },
                           Case { "seventy", -1.0f }, Case { "", -1.0f }, Case { ".", -1.0f }, Case { "7.0.0", -1.0f }, Case { "70 %", -1.0f },
                           Case { "1e1", -1.0f }, Case { "inf", -1.0f }, Case { "unknown", -1.0f },
                           Case { "0", 0.0f }, Case { "100", 100.0f }, Case { "70.0", 70.0f }, Case { "33.3", 33.3f } })
    {
        auto xml = std::make_unique<juce::XmlElement> (*old);
        xml->getChildByName ("Dynamics")->setAttribute ("phase", c.saved);
        const auto p = restored (*xml);
        const auto view = p->getDynamics().getView();
        const auto data = p->getDynamics().getData();
        CHECK_MSG (view.matched && data.valid && view.stereo.matched && engine::DynamicsMatch::pack (data) == packed, "phase '" << c.saved << "': the match is not kept");
        CHECK_MSG (std::abs (view.phasePercent - c.read) < 1.0e-5f && std::abs (data.phasePercent - c.read) < 1.0e-5f, "phase '" << c.saved << "' is read as " << view.phasePercent);

        // Saved again and opened again, it says the same.
        const auto state = saved (*p);
        const auto again = xmlOf (state);
        CHECK (again != nullptr && again->getChildByName ("Dynamics") != nullptr);
        const auto q = restored (*again);
        CHECK_MSG (std::abs (q->getDynamics().getView().phasePercent - c.read) < 1.0e-5f, "phase '" << c.saved << "', saved again");
        CHECK (saved (*q) == state);
    }

    CHECK_NEAR (engine::DynamicsMatch::phaseNotKnown, -1.0, 0.0);
}

//==============================================================================
// In the chain.

PROREF_TEST (phaseStandsBeforeTheEqAndTheBands)
{
    // A whole match and a mix that is upside down on the right. The plug-in with Phase on, and the
    // plug-in with Phase off given that mix already repaired by a module of its own: the same, to
    // the bit. (Only a repair that comes first can be: the EQ alone could stand before it, the
    // bands' gains go by the level of what reaches them, and their side gains by what is side.)
    const auto input = part (wholeFault(), 0, 4 * 48000);
    const auto repaired = repairedAlone (input, 1.0f);
    CHECK (! sameBits (repaired, input));

    const auto p = matchedWithPhase (true);
    p->setNonRealtime (true);
    const auto withPhase = throughPlugIn (*p, input);
    CHECK (p->getPhase().activity().correcting);

    const auto q = matchedWithPhase (false);
    q->setNonRealtime (true);
    CHECK (sameBits (withPhase, throughPlugIn (*q, repaired)));
    CHECK (! sameBits (withPhase, throughPlugIn (*matchedWithPhase (false), input)));
}

PROREF_TEST (masteringIsAsLateAsItSaysWithPhase)
{
    // An impulse, the same in both channels, at six sample rates and in blocks of many sizes: it
    // leaves as late as the host is told, whatever the Phase key and knob say.
    struct Run { double sampleRate; int blockSize; int latency; };
    struct Set { bool on; float amount; };

    Processor p;

    for (const auto& run : { Run { 48000.0, 512, 12286 }, Run { 48000.0, 1, 12286 }, Run { 48000.0, 32, 12286 }, Run { 48000.0, 64, 12286 },
                             Run { 48000.0, 511, 12286 }, Run { 48000.0, 4096, 12286 }, Run { 44100.0, 512, 12286 }, Run { 88200.0, 512, 24574 },
                             Run { 96000.0, 512, 24574 }, Run { 176400.0, 512, 49150 }, Run { 192000.0, 512, 49150 } })
    {
        auto impulse = silence (run.latency + 4096);
        impulse.left[100] = impulse.right[100] = 0.7f;

        for (const auto lowLatency : { false, true })
        {
            const auto wanted = lowLatency ? 0 : run.latency;

            for (const auto& set : { Set { false, 70.0f }, Set { true, 0.0f }, Set { true, 70.0f }, Set { true, 100.0f } })
            {
                setPhase (p, set.amount, set.on);
                setLowLatency (p, lowLatency);
                prepare (p, run.sampleRate, run.blockSize);

                CHECK_MSG (p.getLatencySamples() == wanted && Processor::latencyFor (run.sampleRate, lowLatency) == wanted,
                           run.sampleRate << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ": the host is told " << p.getLatencySamples());
                CHECK_MSG (sameBits (throughPlugIn (p, impulse, run.blockSize), delayedBy (impulse, wanted)),
                           run.sampleRate << " Hz, blocks of " << run.blockSize << ", " << (lowLatency ? "Low latency" : "Mastering") << ", Phase "
                                          << (set.on ? "on at " : "off at ") << set.amount << ": the impulse is not where the host was told");
            }
        }
    }
}

PROREF_TEST (phaseKeyAndKnobNeverChangeTheLatency)
{
    Processor p;
    prepare (p);
    Player player (p, wholeFault(), 512);
    CHECK (deliverMessages());
    LatencyNotices notices (p);

    const auto changed = [&] (const char* id, float value)
    {
        setParameter (p, id, value);
        settle (p);
        player.play (0.3);
        p.updateLatency();
        CHECK (deliverMessages());
        CHECK_MSG (p.getLatencySamples() == late, id << " at " << value << ": the host is told " << p.getLatencySamples());
    };

    changed (params::id::phaseOn, 1.0f);
    CHECK (player.playUntilCorrecting());
    changed (params::id::phaseOn, 0.0f);
    changed (params::id::phaseAmount, 0.0f);
    changed (params::id::phaseOn, 1.0f);
    changed (params::id::phaseAmount, 100.0f);
    changed (params::id::phaseAmount, 33.3f);
    changed (params::id::bypass, 1.0f);
    changed (params::id::bypass, 0.0f);
    CHECK_MSG (notices.count == 0, "the host was told of a latency " << notices.count << " times");

    // The latency mode does: once each way.
    setLowLatency (p, true);
    CHECK (deliverMessages());
    CHECK (p.getLatencySamples() == 0 && notices.count == 1);
}

PROREF_TEST (phaseOffIsMyMixDelayedBitForBit)
{
    // Mastering, no match, and nothing for the phase repair to do, four ways: what leaves is what
    // came, bit for bit. Noise with awkward numbers in it, and then numbers of every size there is,
    // from the smallest to the largest, both signs.
    auto input = awkwardNoise (60000, 11, false);

    for (std::uint32_t i = 0; i < 30000; ++i)
    {
        const auto numberFrom = [] (std::uint32_t bits)
        {
            float number = 0.0f;
            std::memcpy (&number, &bits, sizeof (number));
            return std::isfinite (number) ? number : 0.0f;
        };

        input.left.push_back (numberFrom (i * 2654435761u));
        input.right.push_back (numberFrom (i * 2654435761u + 0x40000001u));
    }

    auto alike = input;
    alike.right = alike.left;

    struct Way { const char* name; const signals::Stereo& input; bool on; float amount; };
    const auto nothing = silence (40000);

    for (const auto& way : { Way { "the key off", input, false, 100.0f }, Way { "an Amount of nothing", input, true, 0.0f },
                             Way { "both channels the same", alike, true, 70.0f }, Way { "silence", nothing, true, 100.0f } })
    {
        for (const auto blockSize : { 1, 32, 441, 512, 4096 })
        {
            Processor p;
            setPhase (p, way.amount, way.on);
            prepare (p, rate, blockSize);
            CHECK_MSG (sameBits (throughPlugIn (p, way.input, blockSize), delayedBy (way.input, late)), way.name << ", blocks of " << blockSize);
        }
    }
}

PROREF_TEST (switchedOffPhaseGivesMyMixBack)
{
    // A repair at work, and then the key off, an Amount of nothing, the plug-in's bypass or the
    // host's: the turn goes back by itself, and from 0.6 s on what leaves is my mix, bit for bit.
    const auto input = part (wholeFault(), 0, 5 * 48000);
    const auto unchanged = delayedBy (input, late);

    for (const auto* way : { "the key", "the Amount", "the bypass", "the host's bypass" })
    {
        const juce::String name (way);
        Processor p;
        setPhase (p, 100.0f);
        prepare (p);
        Player player (p, input, 512);
        player.play (2.0);
        CHECK (p.getPhase().activity().correcting);
        const auto off = player.position();
        CHECK (! sameBits (player.output, off - 4800, unchanged, off - 4800, 4800));

        if (name == "the key")
            setParameter (p, params::id::phaseOn, 0.0f);
        else if (name == "the Amount")
            setParameter (p, params::id::phaseAmount, 0.0f);
        else if (name == "the bypass")
            setParameter (p, params::id::bypass, 1.0f);

        while (player.position() + 512 <= input.size())
            player.block (name == "the host's bypass");

        const auto from = off + 28800 + restLate;
        CHECK_MSG (sameBits (player.output, from, unchanged, from, player.position() - from), "switched off by " << way << ": my mix does not come back");
    }
}

PROREF_TEST (phaseAmountIsTheModulesAmount)
{
    // The knob in percent is the module's Amount from 0 to 1: noise that is upside down on the
    // right for the greater part, but not all of it, is left alone at 20 % and repaired at 100 %,
    // and at every setting the plug-in plays what a module of the test's own makes at that one.
    auto input = phaselab::noisePair (rate, 4.0, 5, true, 0.2);

    for (size_t n = 0; n < input.left.size(); ++n)
        input.right[n] = -0.75f * input.left[n] + 0.66f * input.right[n];

    for (const auto percent : { 20.0f, 70.0f, 100.0f })
    {
        Processor p;
        setPhase (p, percent);
        prepare (p);
        const auto output = throughPlugIn (p, input);
        CHECK_MSG (sameBits (output, delayedBy (repairedAlone (input, percent * 0.01f), late)), "at " << percent << " % the plug-in is not its module at that Amount");

        if (percent < 50.0f || percent > 90.0f)
            CHECK_MSG (sameBits (output, delayedBy (input, late)) == (percent < 50.0f), "at " << percent << " %");
    }
}

PROREF_TEST (lowLatencyIsUntouchedByThePhaseKey)
{
    // Low latency has no phase repair: with the key on and a mix that is upside down on the right,
    // what leaves is what leaves with it off, to the bit.
    const auto input = part (wholeFault(), 0, 3 * 48000);
    const auto on = matchedWithPhase (true, 100.0f, true), off = matchedWithPhase (false, 100.0f, true);
    CHECK (on->getLatencySamples() == 0 && off->getLatencySamples() == 0);

    const auto sound = throughPlugIn (*off, input);
    CHECK (sameBits (throughPlugIn (*on, input), sound));
    CHECK (! sameBits (sound, input));
    CHECK (! on->getPhase().activity().correcting);

    // Without a match: my mix, at once and bit for bit.
    Processor p;
    setPhase (p, 100.0f);
    setLowLatency (p, true);
    prepare (p);
    CHECK (sameBits (throughPlugIn (p, input), input));
}

PROREF_TEST (noPhaseControlEverClicks)
{
    // Everything that starts, ends or interrupts a repair, done to a plug-in that is in the middle
    // of one: nowhere does the output step further than my mix does there.
    const auto low = invertedSine (100.0, 10.0), high = invertedSine (1000.0, 10.0);
    struct Signal { const char* name; const signals::Stereo& input; };

    using Change = std::function<void (Player&)>;
    struct Named { const char* name; Change change; };

    const std::vector<Named> changes
    {
        { "the Amount from 100 to 0 and back in half a second", [] (Player& player)
            {
                const auto start = player.position();

                for (auto along = 0.0; along < 1.0;)
                {
                    along = std::min (1.0, (player.position() - start) / (0.5 * rate));
                    setParameter (player.p, params::id::phaseAmount, static_cast<float> (100.0 * std::abs (1.0 - 2.0 * along)));
                    player.block();
                }
            } },
        { "the Amount to 0 in one step, and back in one", [] (Player& player)
            {
                setParameter (player.p, params::id::phaseAmount, 0.0f);
                player.play (0.2);
                setParameter (player.p, params::id::phaseAmount, 100.0f);
            } },
        { "the key off, and on again", [] (Player& player)
            {
                setParameter (player.p, params::id::phaseOn, 0.0f);
                player.play (1.0);
                CHECK (! player.p.getPhase().activity().correcting);
                setParameter (player.p, params::id::phaseOn, 1.0f);
            } },
        { "Low latency, and Mastering again", [] (Player& player)
            {
                setLowLatency (player.p, true);
                player.play (0.4);
                setLowLatency (player.p, false);
            } },
        { "Low latency for ten blocks", [] (Player& player)
            {
                setLowLatency (player.p, true);

                for (int i = 0; i < 10; ++i)
                    player.block();

                setLowLatency (player.p, false);
            } },
        { "the bypass on, and off", [] (Player& player)
            {
                setParameter (player.p, params::id::bypass, 1.0f);
                player.play (0.3);
                setParameter (player.p, params::id::bypass, 0.0f);
            } },
        { "one block through the host's own bypass", [] (Player& player) { player.block (true); } }
    };

    auto closest = 0.0f;

    for (const auto& signal : { Signal { "a mix", wholeFault() }, Signal { "100 Hz", low }, Signal { "1 kHz", high } })
    {
        for (const auto blockSize : { 32, 512 })
        {
            for (const auto& [name, change] : changes)
            {
                Processor p;
                setPhase (p, 100.0f);
                prepare (p, rate, blockSize);
                Player player (p, signal.input, blockSize);
                CHECK_MSG (player.playUntilCorrecting(), signal.name << ", blocks of " << blockSize << ": nothing is repaired before " << name);

                const auto from = player.position();
                change (player);
                player.play (1.5);

                const auto step = largestStep (player.output, from, player.position()), limit = stepLimit (signal.input, from, player.position());
                closest = std::max (closest, (step - 0.002f) * 1.05f / (limit - 0.002f));
                CHECK_MSG (step <= limit, signal.name << ", blocks of " << blockSize << ", " << name << ": a step of " << step << ", the limit is " << limit);
                CHECK (allFinite (player.output));
            }
        }
    }

    std::printf ("    the largest step is %.3f of my mix's own (limit 1.05, both with 0.002 over)\n", static_cast<double> (closest));
}

PROREF_TEST (phaseStageFollowsTheLatencyMode)
{
    // Mastering, Low latency, and Mastering again while the audio runs, without a match: when
    // everything has faded the plug-in is my mix at once, and after the way back my mix as late as
    // before. With the key on, it is after the way back what a module of the test's own makes of
    // the same audio: one that has heard what the plug-in's had, and was reset where that was
    // started again.
    const auto& input = wholeFault();
    static constexpr int block = 512, toLow = 512 * 190, toMastering = 512 * 290, end = 512 * 600;

    for (const auto on : { false, true })
    {
        Processor p;
        setPhase (p, 100.0f, on);
        prepare (p);
        Player player (p, input, block);

        while (player.position() < end)
        {
            if (player.position() == toLow || player.position() == toMastering)
            {
                CHECK (p.getPhase().activity().correcting == (on && player.position() == toLow));
                setLowLatency (p, player.position() == toLow);
            }

            player.block();
            CHECK (p.getTone().runsLowLatency() == (player.position() > toLow && player.position() <= toMastering));
        }

        const auto half = 24000;
        CHECK (sameBits (player.output, toMastering - half, input, toMastering - half, half));

        if (! on)
        {
            const auto unchanged = delayedBy (input, late);
            CHECK (sameBits (player.output, 0, unchanged, 0, toLow));
            CHECK (sameBits (player.output, end - half, unchanged, end - half, half));
            continue;
        }

        const juce::ScopedNoDenormals noDenormals;
        dsp::PhaseAlign module;
        module.prepare (rate, block);
        module.setOn (true);
        module.setAmount (1.0f);

        // (The plug-in's went on for the thirty milliseconds in which Low latency took over.)
        auto heard = part (input, 0, toLow + fade);
        module.process (heard.left.data(), heard.right.data(), heard.size());
        module.reset();
        auto again = part (input, toMastering, end - toMastering);
        module.process (again.left.data(), again.right.data(), again.size());
        CHECK (module.activity().correcting && p.getPhase().activity().correcting);

        const auto from = stageLate + fade + restLate;
        CHECK (sameBits (player.output, toMastering + from, again, from - restLate, end - toMastering - from));
        CHECK (! sameBits (player.output, end - half, delayedBy (input, late), end - half, half));
    }
}

PROREF_TEST (phaseStageChangesModeWithTheEq)
{
    // The parameter moves, and the EQ follows when its new filter is there: on that block, and not
    // on the one where the parameter moved, the stage before it changes too. Whichever block it
    // is, the plug-in sounds as a second one does whose parameter and filter both came just before
    // that block. (The EQ's own thread makes the filter, or the test does after 60 blocks.)
    static constexpr int block = 64;
    const auto input = part (wholeFault(), 0, block * 5000);

    for (const auto toLow : { true, false })
    {
        Processor p, same;
        int changed = -1;

        for (auto* each : { &p, &same })
        {
            setPhase (*each, 100.0f);
            setParameter (*each, params::id::latencyMode, toLow ? 0.0f : 1.0f);
            prepare (*each, rate, block);
            settle (*each);
        }

        Player player (p, input, block), other (same, input, block);

        while (player.position() < 2 * 48000)
            player.block();

        setParameter (p, params::id::latencyMode, toLow ? 1.0f : 0.0f);

        for (int n = 0; changed < 0 && n < 100; ++n)
        {
            if (n == 60)
                p.getTone().update();

            const auto from = player.position();
            player.block();

            if (p.getTone().runsLowLatency() == toLow)
                changed = from;
        }

        CHECK (changed >= 0);

        while (player.position() < input.size())
            player.block();

        while (other.position() < input.size())
        {
            if (other.position() == changed)
                setLowLatency (same, toLow);

            other.block();
        }

        CHECK_MSG (sameBits (player.output, other.output), (toLow ? "to Low latency" : "to Mastering") << ": the stage and the EQ do not change on the same block");
    }
}

PROREF_TEST (lockedPlugInIsAsLateAsAnUnlockedOneWithPhase)
{
    // On a computer that is not activated, with the Phase key on: my mix, bit for bit and as late
    // as the latency mode says, also when that is changed while it is locked.
    const auto input = joined (part (wholeFault(), 0, 48000), awkwardNoise (24000, 9, false));
    const auto session = stateOf (*sessionOfM4());

    for (const auto lowLatency : { false, true })
    {
        Locked locked;
        auto& p = locked.processor;
        p.setStateInformation (session.getData(), static_cast<int> (session.getSize()));
        setPhase (p, 100.0f);
        setLowLatency (p, lowLatency);
        prepare (p);
        settle (p);

        const auto open = matchedWithPhase (true, 100.0f, lowLatency);
        CHECK (p.getLatencySamples() == (lowLatency ? 0 : late) && open->getLatencySamples() == p.getLatencySamples());
        CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, p.getLatencySamples())));
        CHECK (! p.getPhase().activity().correcting);
        CHECK (! sameBits (throughPlugIn (*open, input), delayedBy (input, open->getLatencySamples())));

        // The other mode, chosen while the plug-in is locked and plays on.
        setLowLatency (p, ! lowLatency);
        CHECK (p.getLatencySamples() == (lowLatency ? late : 0));
        const auto output = throughPlugIn (p, input);
        CHECK_MSG (sameBits (output, late, delayedBy (input, p.getLatencySamples()), late, input.size() - late),
                   "locked, and gone to " << (lowLatency ? "Mastering" : "Low latency") << ": the plug-in is not as late as the host was told");
    }

    // Activated while a mix plays that is upside down on the right: it goes on as it was, late and
    // bit for bit, until the module has found what is wrong; then it is repaired. Nothing clicks.
    Locked locked;
    auto& p = locked.processor;
    setPhase (p, 100.0f);
    prepare (p);
    Player player (p, wholeFault(), 512);
    player.play (1.0);
    locked.activate();
    const auto from = player.position();

    while (! p.getPhase().activity().correcting && player.position() < from + 5 * 48000)
        player.block();

    const auto found = player.position() - 512 + restLate;
    CHECK (p.getPhase().activity().correcting);
    CHECK_GREATER (found - from, stageLate);
    player.play (1.0);
    CHECK (sameBits (player.output, 0, delayedBy (wholeFault(), late), 0, found));
    CHECK (! sameBits (player.output, delayedBy (part (wholeFault(), 0, player.position()), late)));
    CHECK (p.getLatencySamples() == late);
    CHECK_LESS (largestStep (player.output, from, player.position()), stepLimit (wholeFault(), from, player.position()));

    // The same with a whole match in the session, as a customer opens one on a new computer: my
    // signal goes on without a gap, and the match fades in when the bands and the EQ's filter have
    // heard enough of it. No step that the signal, or the match at rest, does not make.
    for (const auto hz : { 100.0, 1000.0 })
    {
        const auto tone = invertedSine (hz, 4.0);

        for (const auto lowLatency : { false, true })
        {
            Locked matched;
            auto& q = matched.processor;
            q.setStateInformation (session.getData(), static_cast<int> (session.getSize()));
            setPhase (q, 100.0f);
            setLowLatency (q, lowLatency);
            prepare (q);
            settle (q);

            Player played (q, tone, 512);
            played.play (1.0);
            matched.activate();
            settle (q);
            const auto unlocked = played.position();
            played.play (2.8);

            const auto wait = 3072;             // until the bands are whole, which are the first to be heard
            const auto unchanged = delayedBy (tone, q.getLatencySamples());
            CHECK (sameBits (played.output, 0, unchanged, 0, unlocked));
            CHECK (lowLatency || sameBits (played.output, unlocked, unchanged, unlocked, wait));
            CHECK (q.getTone().getView().active && ! sameBits (played.output, played.position() - 4800, unchanged, played.position() - 4800, 4800));

            const auto end = played.position();
            const auto own = std::max (largestStep (tone, 1, end), largestStep (played.output, end - 24000, end));
            const auto step = largestStep (played.output, unlocked, end);
            CHECK_MSG (step <= 1.05f * own + 0.002f, hz << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ", activated with a match: a step of " << step << ", at rest " << own);
        }
    }
}

PROREF_TEST (lockedPlugInNeverFallsSilentAroundAModeChange)
{
    // Not activated, and the latency mode goes from Low latency to Mastering while the song plays:
    // the song jumps back as each part of the chain comes to be late, and plays all the time.
    // (Noise in every sample: a sample that is nothing is one that was not kept.) The same where
    // the plug-in is deactivated while the phase repair still fills after such a change.
    const auto input = measure::programNoise (2 * 48000, 21);
    const auto session = stateOf (*sessionOfM4());
    const auto longestSilence = [] (const signals::Stereo& s, int from)
    {
        int longest = 0, run = 0;

        for (auto n = static_cast<size_t> (from); n < s.left.size(); ++n)
        {
            run = std::abs (s.left[n]) > 0.0f || std::abs (s.right[n]) > 0.0f ? 0 : run + 1;
            longest = std::max (longest, run);
        }

        return longest;
    };

    static constexpr int change = 48000 / 512 * 512;

    for (const auto matched : { false, true })
    {
        // `lockAfter`: how long after the change the lock falls, in blocks of 512 (0: locked all along).
        for (const auto lockAfter : { 0, 1, 3, 11 })
        {
            Locked locked;
            auto& p = locked.processor;

            if (matched)
                p.setStateInformation (session.getData(), static_cast<int> (session.getSize()));

            setLowLatency (p, true);
            prepare (p);
            settle (p);

            if (lockAfter > 0)
                locked.activate();

            settle (p);
            Player player (p, input, 512);

            while (player.position() < change)
                player.block();

            setLowLatency (p, false);

            for (int i = 0; i < lockAfter; ++i)
                player.block();

            if (lockAfter > 0)
                locked.deactivate();

            const auto from = player.position();
            player.play (0.8);
            const auto* what = lockAfter == 0 ? "locked all along" : "deactivated after the change";
            CHECK_MSG (p.isLocked() && p.getLatencySamples() == late, what);
            const auto silent = longestSilence (player.output, change);
            CHECK_MSG (silent == 0, what << " (" << lockAfter << " blocks, " << (matched ? "a match" : "no match") << "): silent for " << silent << " samples");

            // As late as the host was told, from when the EQ and the bands have passed on what the
            // phase repair's delay gave them.
            CHECK_MSG (sameBits (player.output, from + restLate, delayedBy (input, late), from + restLate, player.position() - from - restLate), what);
        }
    }
}

PROREF_TEST (nothingFromBeforeAResetIsHeardAfterIt)
{
    // The delays are kept up in every latency mode, locked or not, and what they hold ends with the
    // host's reset: a song that starts again somewhere else starts with nothing of where it was.
    // Silence after the reset comes out as silence, whatever mode it was played in and goes on in.
    const auto played = measure::programNoise (48000, 23);
    const auto nothing = silence (48000);
    const auto session = stateOf (*sessionOfM4());

    for (const auto isLocked : { true, false })
    {
        for (const auto matched : { false, true })
        {
            for (const auto lowBefore : { false, true })
            {
                for (const auto lowAfter : { false, true })
                {
                    Locked computer;
                    auto& p = computer.processor;

                    if (matched)
                        p.setStateInformation (session.getData(), static_cast<int> (session.getSize()));

                    setPhase (p, 100.0f);
                    setLowLatency (p, lowBefore);
                    prepare (p);

                    if (! isLocked)
                        computer.activate();

                    settle (p);
                    const auto before = throughPlugIn (p, played);
                    CHECK (! sameBits (before, nothing));

                    p.reset();
                    setLowLatency (p, lowAfter);
                    settle (p);
                    const auto after = throughPlugIn (p, nothing);
                    CHECK_MSG (std::all_of (after.left.begin(), after.left.end(), [] (float x) { return x <= 0.0f && x >= 0.0f; })
                               && std::all_of (after.right.begin(), after.right.end(), [] (float x) { return x <= 0.0f && x >= 0.0f; }),
                               (isLocked ? "locked" : "activated") << (matched ? ", a match" : ", no match") << ", " << (lowBefore ? "Low latency" : "Mastering")
                                   << " before the reset and " << (lowAfter ? "Low latency" : "Mastering") << " after it: what was played before is heard");
                }
            }
        }
    }
}

PROREF_TEST (activatedPlugInStartsWithItsMatch)
{
    // Activated, and then stopped and started again, by the host's prepare or its reset: the
    // match is there from the first sample, as in a plug-in that never was locked. And activated
    // while it plays, it sounds the same in blocks of any size.
    const auto input = part (wholeFault(), 0, 4 * 48000);
    const auto session = stateOf (*sessionOfM4());
    static constexpr int unlockedAt = 48000;

    const auto open = [&session] (Processor& p)
    {
        p.setStateInformation (session.getData(), static_cast<int> (session.getSize()));
        setPhase (p, 100.0f);
        prepare (p);
        settle (p);
    };

    Processor never;
    open (never);
    const auto expected = throughPlugIn (never, input);
    CHECK (never.getTone().getView().active && ! sameBits (expected, delayedBy (repairedAlone (input, 1.0f), late)));

    for (const auto withPrepare : { true, false })
    {
        Locked matched;
        auto& p = matched.processor;
        open (p);
        throughPlugIn (p, part (input, 0, unlockedAt));
        matched.activate();

        if (withPrepare)
            prepare (p);
        else
            p.reset();

        settle (p);
        CHECK_MSG (sameBits (throughPlugIn (p, input), expected), (withPrepare ? "prepared" : "reset") << " after the activation: not the match from the first sample");
    }

    std::optional<signals::Stereo> first;

    for (const auto block : { 32, 480, 12000 })
    {
        Locked matched;
        auto& p = matched.processor;
        open (p);
        auto output = throughPlugIn (p, part (input, 0, unlockedAt), block);
        matched.activate();
        settle (p);
        output.append (throughPlugIn (p, part (input, unlockedAt, input.size() - unlockedAt), block));

        if (! first)
            first = output;

        CHECK_MSG (sameBits (output, *first), "activated while it plays in blocks of " << block << ": not what blocks of 32 give");
    }
}

PROREF_TEST (aBounceUsesThePhaseControlsAsTheyAre)
{
    // A bounce starts where it likes and is right from its first sample: the key, the Amount and
    // the latency mode as they stand, nothing faded in.
    const auto input = part (wholeFault(), 0, 3 * 48000);

    Processor a;
    prepare (a);
    a.setNonRealtime (true);
    setPhase (a, 100.0f);
    a.reset();
    const auto bounced = throughPlugIn (a, input);
    CHECK (a.getPhase().activity().correcting);

    Processor b;
    setPhase (b, 100.0f);
    prepare (b);
    b.setNonRealtime (true);
    CHECK (sameBits (throughPlugIn (b, input), bounced));

    // What a module of the test's own makes of it, as late as the plug-in is.
    CHECK (sameBits (bounced, delayedBy (repairedAlone (input, 1.0f), late)));

    // Prepared in Mastering, bounced in Low latency: that one from the first sample.
    Processor d;
    setPhase (d, 100.0f);
    prepare (d);
    d.setNonRealtime (true);
    setParameter (d, params::id::latencyMode, 1.0f);
    d.reset();
    CHECK (sameBits (throughPlugIn (d, input), input));
}

PROREF_TEST (audioThreadDoesNotAllocateWithPhase)
{
    // With a window open: what goes into the repair and what comes out of it is then queued for
    // the meters, too, and taken out between the blocks.
    for (const auto blockSize : { 32, 512 })
    {
        Processor p;
        setPhase (p, 100.0f);
        prepare (p, rate, blockSize);
        p.getAnalysis().setAnalyzerActive (true);
        p.getAnalysis().drain();
        auto buffer = toBuffer (wholeFault());
        juce::MidiBuffer midi;
        int counted = 0, freed = 0, start = 0, blocks = 0;
        auto corrected = false, measured = false;

        for (; start + blockSize <= 5 * 48000; start += blockSize, ++blocks)
        {
            const auto at = start / 512;

            // (What the message thread and the EQ's own thread do is theirs, and not counted.)
            if (at >= 280)
                setParameter (p, params::id::phaseAmount, 50.0f + 50.0f * std::sin (static_cast<float> (blocks) * 0.11f));

            if (start == 512 * 150 || start == 512 * 200)
                setLowLatency (p, start == 512 * 150);

            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, blockSize);
            const test::AllocationCount allocations;

            if (at == 270)
                p.processBlockBypassed (block, midi);
            else
                p.processBlock (block, midi);

            if (at == 275)
                p.reset();

            counted += allocations.count();
            freed += allocations.frees();
            p.getAnalysis().drain();
            corrected = corrected || p.getPhase().activity().correcting;
            measured = measured || p.getAnalysis().getMeters().afterPhase.hasCorrelation;
        }

        CHECK_MSG (counted == 0 && freed == 0, "blocks of " << blockSize << ": " << counted << " allocations and " << freed << " frees in " << blocks << " blocks");
        CHECK (corrected && measured);
    }
}

PROREF_TEST (syncModeFollowsTheLatencyWithPhase)
{
    // Sync: the reference follows the song as it is heard, not as it arrives. A click at one place
    // of its file leaves the plug-in as much later than that place of the song arrives as the host
    // was told the plug-in is.
    static constexpr int clickAt = 60001;
    files::TempFolder temp;
    const auto file = temp.file ("click.wav");
    auto click = silence (3 * 48000);
    click.left[static_cast<size_t> (clickAt)] = click.right[static_cast<size_t> (clickAt)] = 0.75f;
    CHECK (files::write (file, click, rate));

    for (const auto lowLatency : { false, true })
    {
        Transport transport;
        Processor p;
        setPhase (p, 100.0f);
        setLowLatency (p, lowLatency);
        setParameter (p, params::id::levelMatch, 0.0f);
        setParameter (p, params::id::playMode, 2.0f);
        setParameter (p, params::id::listenB, 1.0f);
        prepare (p);
        p.setPlayHead (&transport);
        p.getReferences().load (0, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));

        auto buffer = toBuffer (silence (2 * 48000));
        juce::MidiBuffer midi;

        for (; transport.time + 512 <= buffer.getNumSamples(); transport.time += 512)
        {
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, static_cast<int> (transport.time), 512);
            p.processBlock (block, midi);
        }

        p.setPlayHead (nullptr);
        const auto output = toStereo (buffer);
        const auto peak = static_cast<int> (std::max_element (output.left.begin(), output.left.end()) - output.left.begin());
        CHECK_MSG (peak == clickAt + (lowLatency ? 0 : 12286), (lowLatency ? "Low latency" : "Mastering") << ": the reference's click leaves at " << peak);
        CHECK_NEAR (output.left[static_cast<size_t> (peak)], 0.75, 1.0e-4);
    }
}

PROREF_TEST (prepareWhilePlayingLeavesPhaseSound)
{
    // A host that prepares for another rate in the middle of a repair. (Of what the module makes
    // of the impulse after that, only the left channel is asked for, which it never changes: whether
    // it takes the right one for more of the fault it was in is its own business. With the key off
    // both are.)
    for (const auto on : { true, false })
    {
        Processor p;
        setPhase (p, 100.0f);
        prepare (p);
        Player player (p, wholeFault(), 512);
        CHECK (player.playUntilCorrecting());

        setPhase (p, 100.0f, on);
        prepare (p, 96000.0);
        CHECK (deliverMessages());
        CHECK (p.getLatencySamples() == 24574);

        auto impulse = silence (24574 + 4096);
        impulse.left[100] = impulse.right[100] = 0.7f;
        const auto output = throughPlugIn (p, impulse), wanted = delayedBy (impulse, 24574);
        CHECK (allFinite (output));
        CHECK (std::memcmp (output.left.data(), wanted.left.data(), sizeof (float) * wanted.left.size()) == 0);
        CHECK (on || sameBits (output, wanted));

        // And it repairs at that rate as at the other.
        setPhase (p, 100.0f);
        const auto fault = phaselab::rightInverted (phaselab::mixDown (phaselab::mixParts (96000.0, 3.0)));
        CHECK (allFinite (throughPlugIn (p, fault)));
        CHECK (p.getPhase().activity().correcting);
    }
}

//==============================================================================
// MATCH.

namespace
{
    /** Twenty seconds of music whose bands' sides lie 12 dB under their mids, and for a reference
        the same with each band's side scaled by a known factor: tests/processor/StereoMatchTests.cpp
        has them for the stereo match alone. Here my mix also comes with its right channel upside
        down: every band's side then lies 12 dB over its mid.
    */
    struct MatchMaterial
    {
        MatchMaterial()
            : sound (width::music (20.0, 7, { -12.0, -12.0, -12.0, -12.0 }, rate)),
              faulty (phaselab::rightInverted (sound)),
              reference (width::scaleBandSides (sound, { -6.0, 3.0, -4.0, 5.0 }, width::Split::fir, rate))
        {
        }

        signals::Stereo sound, faulty, reference;
    };

    const MatchMaterial& matchMaterial()
    {
        static const MatchMaterial made;
        return made;
    }

    /** A plug-in with that reference in its first slot: the EQ and the dynamics off, the stereo match
        on at 100 %. Its module's own thread is stopped: a press of MATCH is solved
        when the test says so, by settle(), and not before.
    */
    struct MatchSession
    {
        explicit MatchSession (bool lowLatency = false, double sampleRate = rate)
        {
            const auto file = temp.file ("reference.wav");
            CHECK (files::write (file, matchMaterial().reference, rate));
            setParameter (processor, params::id::toneOn, 0.0f);
            setParameter (processor, params::id::dynamicsOn, 0.0f);
            setParameter (processor, params::id::stereoAmount, 100.0f);
            setParameter (processor, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            prepare (processor, sampleRate);
            processor.getDynamics().shutdown();
            processor.getReferences().load (0, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
            CHECK (processor.getDynamics().measureReference());
        }

        /** Plays the signal, with what is queued for the measuring taken after every block. */
        signals::Stereo hear (const signals::Stereo& input)
        {
            auto buffer = toBuffer (input);
            juce::MidiBuffer midi;

            for (int start = 0; start < buffer.getNumSamples(); start += 512)
            {
                juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
                processor.processBlock (block, midi);
                processor.getAnalysis().drain();
            }

            return toStereo (buffer);
        }

        void press()    { CHECK (processor.matchNow() == Processor::MatchOutcome::matched); }

        void match()
        {
            press();
            settle (processor);
            CHECK (processor.getDynamics().getView().matched && ! processor.getDynamics().getView().solving);
        }

        engine::DynamicsData data()     { return processor.getDynamics().getData(); }

        /** Each band's side against its mid, of my mix as it leaves the plug-in once everything in
            it has been at work for six seconds.
        */
        width::PerBand widthsOnTheWayOut (const signals::Stereo& input)
        {
            constexpr int leadIn = 6 * 48000;
            const auto latency = processor.getLatencySamples();
            prepare (processor);
            settle (processor);
            auto output = hear (joined (part (input, 0, leadIn), input));
            correctedToTheEnd = processor.getPhase().activity().correcting;
            output.append (hear (silence (latency)));
            return width::bandWidths (part (output, leadIn + latency, input.size()), latency > 0 ? width::Split::fir : width::Split::tree, rate);
        }

        files::TempFolder temp;
        Processor processor;
        bool correctedToTheEnd = false;         // whether the phase repair was still at work as the last of that went in
    };

    /** The furthest any band's width is from the one the plug-in read of the reference's file. */
    double furthestFrom (Processor& p, const width::PerBand& widths, size_t split)
    {
        const auto wanted = p.getReferences().getSlot (0).stereo;
        CHECK (wanted.valid);
        double worst = 0.0;

        for (size_t b = 0; b < widths.size(); ++b)
            worst = std::max (worst, std::abs (widths[b] - static_cast<double> (wanted.bands[split][b].widthDb)));

        return worst;
    }

    float largestGain (const dsp::StereoSolution& stereo, size_t split)
    {
        float largest = 0.0f;

        for (const auto& band : stereo.bands[split])
            largest = std::max (largest, std::abs (band.sideDb));

        return largest;
    }

    bool sameAnswer (const engine::DynamicsData& a, const engine::DynamicsData& b)
    {
        return engine::DynamicsMatch::pack (a) == engine::DynamicsMatch::pack (b)
            && engine::DynamicsMatch::packStereo (a.stereo) == engine::DynamicsMatch::packStereo (b.stereo);
    }
}

PROREF_TEST (matchKnowsWhichPhaseItWasMadeFor)
{
    // A match keeps the Phase setting that stood when MATCH was pressed, 0 for the key off,
    // whatever the key and the knob are moved to before the answer is there; and a saved session
    // gives it back. In Low latency as well: that setting is what Mastering's half was made for.
    struct Case { bool lowLatency; bool on; float amount; float kept; const char* text; };

    for (const auto& c : { Case { false, false, 70.0f, 0.0f, nullptr }, Case { false, true, 70.0f, 70.0f, "70.0" },
                           Case { true, true, 40.0f, 40.0f, "40.0" }, Case { false, true, 0.0f, 0.0f, nullptr } })
    {
        MatchSession session (c.lowLatency);
        auto& p = session.processor;
        setPhase (p, c.amount, c.on);
        session.hear (part (matchMaterial().faulty, 0, 11 * 48000));
        CHECK_NEAR (p.getPhaseSetting(), c.kept, 1.0e-4);

        session.press();
        CHECK (p.getDynamics().getView().solving);
        setPhase (p, 90.0f, ! c.on);
        settle (p);

        const auto view = p.getDynamics().getView();
        CHECK (view.matched && ! view.solving);
        CHECK_MSG (std::abs (view.phasePercent - c.kept) < 1.0e-4f && std::abs (session.data().phasePercent - c.kept) < 1.0e-4f,
                   "pressed with the key " << (c.on ? "on" : "off") << " at " << c.amount << " %: the match says " << view.phasePercent);

        const auto xml = xmlOf (saved (p));
        const auto* dynamics = xml != nullptr ? xml->getChildByName ("Dynamics") : nullptr;
        CHECK (dynamics != nullptr);

        if (dynamics == nullptr)
            continue;

        CHECK_MSG (dynamics->hasAttribute ("phase") == (c.text != nullptr), "saved as '" << dynamics->getStringAttribute ("phase") << "'");
        CHECK (c.text == nullptr || dynamics->getStringAttribute ("phase") == c.text);

        const auto again = restored (*xml, c.lowLatency);
        CHECK (again->getDynamics().getView().matched);
        CHECK_NEAR (again->getDynamics().getView().phasePercent, c.kept, 1.0e-4);

        // Cleared, nothing is left of it.
        p.clearMatch();
        CHECK_NEAR (p.getDynamics().getView().phasePercent, 0.0, 0.0);
    }
}

PROREF_TEST (aPressWithoutAnAnswerLeavesTheMatchItsPhaseSetting)
{
    // Matched with the Phase key off; then the key on, and MATCH again. Until that press has its
    // answer the bands play the first one's, and that one was made for no phase repair. If the
    // answer never comes (the host prepares again meanwhile, which forgets my mix) the first match
    // stays, with the setting it was made for: in the window, in the session, and for the line
    // that says to press MATCH again.
    MatchSession session;
    auto& p = session.processor;
    setPhase (p, 70.0f, false);
    session.hear (part (matchMaterial().faulty, 0, 11 * 48000));
    session.match();
    const auto first = session.data();
    CHECK_NEAR (first.phasePercent, 0.0, 0.0);

    setPhase (p, 70.0f, true);
    const auto lineShows = [&p]
    {
        return ui::ReferencingPanel::phaseLineShows (p.getDynamics().getView(), false, true, true, valueOf (p, params::id::phaseOn) > 0.5f, valueOf (p, params::id::phaseAmount));
    };

    CHECK (lineShows());
    session.press();
    CHECK (p.getDynamics().getView().solving && p.getDynamics().getView().matched);
    CHECK_NEAR (p.getDynamics().getView().phasePercent, 0.0, 0.0);
    CHECK_NEAR (session.data().phasePercent, 0.0, 0.0);

    prepare (p);
    settle (p);
    const auto view = p.getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == engine::DynamicsView::Note::needsMyMix);
    CHECK_NEAR (view.phasePercent, 0.0, 0.0);
    CHECK (sameAnswer (session.data(), first));
    CHECK (lineShows());

    const auto xml = xmlOf (saved (p));
    CHECK (xml != nullptr && xml->getChildByName ("Dynamics") != nullptr && ! xml->getChildByName ("Dynamics")->hasAttribute ("phase"));

    // The other way round: that match is made with the key on, and the press that comes to nothing
    // with the key off. (The prepare has started the module's own thread again, which might answer
    // that press before the next one.)
    p.getDynamics().shutdown();
    session.hear (part (matchMaterial().faulty, 0, 11 * 48000));
    session.match();
    CHECK_NEAR (session.data().phasePercent, 70.0, 0.0);
    CHECK (! lineShows() && ! sameAnswer (session.data(), first));
    setPhase (p, 70.0f, false);
    session.press();
    prepare (p);
    settle (p);
    CHECK (p.getDynamics().getView().matched && lineShows());
    CHECK_NEAR (p.getDynamics().getView().phasePercent, 70.0, 0.0);
    const auto again = xmlOf (saved (p));
    CHECK (again != nullptr && again->getChildByName ("Dynamics") != nullptr && again->getChildByName ("Dynamics")->getStringAttribute ("phase") == "70.0");
}

PROREF_TEST (bandsAreSolvedForWhatPhaseSendsThem)
{
    // My mix is captured before the phase repair, and in Mastering the bands stand behind it. My
    // mix with its right channel upside down, the Phase key on: what leaves the plug-in at a
    // Stereo Amount of 100 % is as wide as the reference, band by band.
    const auto& m = matchMaterial();
    MatchSession mastering;
    setPhase (mastering.processor, 100.0f);
    mastering.hear (m.faulty);
    mastering.match();
    CHECK (mastering.data().stereo.valid && largestGain (mastering.data().stereo, 0) > 2.0f);

    const auto widths = mastering.widthsOnTheWayOut (m.faulty);
    CHECK (mastering.correctedToTheEnd);
    const auto apart = furthestFrom (mastering.processor, widths, 0);
    CHECK_MSG (apart <= 0.03, "Mastering: the widths are up to " << apart << " dB from the reference's");

    // Low latency has no phase repair, and its half of the answer is made from my mix as it is:
    // every band's side is louder than its mid, and the stereo match leaves such a band alone. A
    // press with the Phase key off gives the same, and so is what plays.
    MatchSession lowLatency (true), keyOff (true);
    setPhase (lowLatency.processor, 100.0f);

    for (auto* session : { &lowLatency, &keyOff })
    {
        session->hear (m.faulty);
        session->match();

        const auto answer = session->data().stereo;

        for (const auto& band : answer.bands[1])
            CHECK (std::abs (band.sideDb) <= 0.0f && band.reason == dsp::StereoReason::sideOverMid);
    }

    CHECK (sameBits (lowLatency.hear (m.faulty), keyOff.hear (m.faulty)));
    CHECK (largestGain (lowLatency.data().stereo, 0) > 2.0f && largestGain (keyOff.data().stereo, 0) <= 0.0f);

    // And with a mix that Low latency can match, it does, as closely as ever, key or no key.
    MatchSession sound (true);
    setPhase (sound.processor, 100.0f);
    sound.hear (m.sound);
    sound.match();
    const auto inLowLatency = furthestFrom (sound.processor, sound.widthsOnTheWayOut (m.sound), 1);
    CHECK_MSG (inLowLatency <= 0.1, "Low latency: the widths are up to " << inLowLatency << " dB from the reference's");

    std::printf ("    Mastering, right channel upside down: within %.3f dB of the reference (limit 0.03; the specification allows 0.5); Low latency, a sound mix: within %.3f dB (0.1)\n", apart, inLowLatency);
}

PROREF_TEST (theSolverHearsMyMixAsThePhaseRepairPutsItOut)
{
    // Mastering's half of the answer, to the last digit that is saved, is the one that MATCH gives
    // with the key off to my mix as a module of the test's own put it out: at the Amount of the
    // press, after six seconds that nobody listened to, and with the EQ of the press after it and
    // not before. The bass and the kick of a song are upside down in the right channel: under
    // 200 Hz they are turned at both Amounts, near 250 Hz at 100 % and not at 30 %. At another
    // sample rate the module is another one.
    phaselab::Faults lowEnd;
    lowEnd.bass = lowEnd.kick = -1.0;
    const auto at48 = phaselab::mixOf (phaselab::song (rate, 16.0, 2), lowEnd);
    const auto at96 = phaselab::mixDown (phaselab::mixParts (96000.0, 11.0), -1.0);
    std::vector<juce::String> gains;

    struct Case { const signals::Stereo* input; double sampleRate; float amount; };

    for (const auto& c : { Case { &at48, rate, 100.0f }, Case { &at48, rate, 30.0f }, Case { &at96, 96000.0, 100.0f } })
    {
        const auto& input = *c.input;
        const auto amount = c.amount;
        const auto leadIn = static_cast<int> (std::lround (6.0 * c.sampleRate));
        const auto wanted = part (repairedAlone (joined (part (input, 0, leadIn), input), 0.01f * amount, c.sampleRate), leadIn, input.size());
        CHECK (! sameBits (wanted, input));

        MatchSession withPhase (false, c.sampleRate), alone (false, c.sampleRate);
        setPhase (withPhase.processor, amount);

        for (auto* session : { &withPhase, &alone })
        {
            setParameter (session->processor, params::id::toneOn, 1.0f);
            setParameter (session->processor, params::id::toneAmount, 100.0f);
        }

        withPhase.hear (input);
        withPhase.match();

        // (The other is given the same EQ: one made from the repaired mix is not quite that.)
        const auto slot = alone.processor.getReferences().getSlot (0);
        alone.hear (wanted);
        alone.processor.getTone().setMatch (withPhase.processor.getTone().getMatch());
        alone.processor.getTone().update();
        alone.processor.getDynamics().startMatch (slot.name, slot.hash, slot.region);
        settle (alone.processor);
        CHECK (withPhase.processor.getTone().getView().active && alone.processor.getTone().getView().active);

        const auto got = withPhase.data(), expected = alone.data();
        const auto gainsOf = [] (const engine::DynamicsData& data)
        {
            juce::StringArray text;

            for (const auto& band : data.stereo.bands[0])
                text.add (juce::String (band.sideDb, 6));

            for (const auto& band : data.bands)
            {
                text.add (juce::String (band.program.anchorDb[0], 6));

                for (const auto gain : band.program.curve)
                    text.add (juce::String (gain, 6));
            }

            return text.joinIntoString (" ");
        };

        CHECK (got.stereo.valid && expected.stereo.valid);
        CHECK_MSG (gainsOf (got) == gainsOf (expected), "at " << c.sampleRate << " Hz, " << amount << " %: " << gainsOf (got).substring (0, 60) << " against " << gainsOf (expected).substring (0, 60));
        gains.push_back (gainsOf (got));
    }

    CHECK (gains[0] != gains[1]);
}

PROREF_TEST (phaseKeyChangesNoMatchOfASoundMix)
{
    // The solver's phase repair finds nothing to do in a mix that is sound, and the answer is then
    // the one that MATCH gives with the key off, to the last digit that is saved: with the EQ of
    // the same press between the two. (Two mixes: one of noises, and one with a voice, a bass,
    // drums and a pad in it.)
    for (const auto& mix : { matchMaterial().sound, phaselab::mixDown (phaselab::mixParts (rate, 20.0)) })
    {
        std::array<engine::DynamicsData, 2> data;

        for (const auto on : { false, true })
        {
            MatchSession session;
            setPhase (session.processor, 100.0f, on);
            setParameter (session.processor, params::id::toneOn, 1.0f);
            setParameter (session.processor, params::id::toneAmount, 100.0f);
            session.hear (mix);
            CHECK (! session.processor.getPhase().activity().correcting);
            session.match();
            CHECK (session.processor.getTone().getView().active);
            data[on ? 1 : 0] = session.data();
        }

        CHECK (data[0].stereo.valid && largestGain (data[0].stereo, 0) > 0.0f);
        CHECK (sameAnswer (data[0], data[1]));
        CHECK_NEAR (data[0].phasePercent, 0.0, 0.0);
        CHECK_NEAR (data[1].phasePercent, 100.0, 0.0);
    }
}

PROREF_TEST (stereoLineGoesByTheModeThatPlays)
{
    // A mix that is all but mono and has its right channel upside down. With Phase on, Mastering
    // matches it repaired, and there is no width in it to match; Low latency plays it as it
    // comes, out of phase, and the line says so there, as it does with the key off. The session
    // keeps one note for the two, and says the same when it is opened again.
    static const auto narrow = width::music (20.0, 7, { -60.0, -60.0, -60.0, -60.0 }, rate);
    static const auto mono = juce::String ("STEREO: MIX IS NEAR MONO"), outOfPhase = juce::String ("STEREO: MIX OUT OF PHASE");

    struct Case { const signals::Stereo sound; bool keyOn; juce::String mastering, lowLatency; };

    const auto upsideDown = phaselab::rightInverted (narrow);

    for (const auto& c : { Case { upsideDown, true, mono, outOfPhase }, Case { upsideDown, false, outOfPhase, outOfPhase },
                           Case { narrow, true, mono, mono }, Case { narrow, false, mono, mono } })
    {
        MatchSession session;
        setPhase (session.processor, 100.0f, c.keyOn);
        session.hear (c.sound);
        session.match();

        const auto check = [&c] (Processor& p, const char* when)
        {
            const auto view = p.getDynamics().getView();
            CHECK (view.matched && ! view.stereo.matched);

            for (int split = 0; split < 2; ++split)
            {
                const auto line = ui::ReferencingPanel::stereoLineText (view.stereo, split);
                const auto& wanted = split == 0 ? c.mastering : c.lowLatency;
                CHECK_MSG (line == wanted, when << ", Phase " << (c.keyOn ? "on" : "off") << ", " << (split == 0 ? "Mastering" : "Low latency")
                                                << ": \"" << line.toStdString() << "\", and should say \"" << wanted.toStdString() << "\"");
            }
        };

        check (session.processor, "after the match");
        check (*restored (*xmlOf (saved (session.processor))), "opened again");
    }
}

PROREF_TEST (phaseLineShowsExactlyWhenTheMatchIsStale)
{
    // The line that says to press MATCH again: with a match there, no solve running, in Mastering,
    // with the Dynamics or the Stereo key on, and the Phase setting another one than the match was
    // made for. In every other combination of those it does not show.
    struct Setting { float matched; bool on; float amount; bool another; };

    static const std::vector<Setting> settings
    {
        { 70.0f, true, 70.0f, false }, { 70.0f, true, 70.04f, false }, { 70.0f, true, 69.96f, false },   // a tenth of a percent is what counts
        { 70.0f, true, 70.1f, true }, { 70.0f, true, 69.9f, true }, { 70.0f, false, 70.0f, true },
        { 33.3f, true, 33.3f, false }, { 100.0f, true, 100.0f, false }, { 100.0f, true, 99.9f, true },
        { 0.0f, false, 70.0f, false }, { 0.0f, false, 0.0f, false }, { 0.0f, true, 0.0f, false },        // off, and on at nothing, are the same
        { 0.0f, true, 0.1f, true }, { 0.0f, true, 70.0f, true },
        { engine::DynamicsMatch::phaseNotKnown, false, 70.0f, true }, { engine::DynamicsMatch::phaseNotKnown, false, 0.0f, true },
        { engine::DynamicsMatch::phaseNotKnown, true, 0.0f, true }, { engine::DynamicsMatch::phaseNotKnown, true, 70.0f, true }
    };

    int shown = 0;

    for (int keys = 0; keys < 32; ++keys)
    {
        const auto matched = (keys & 1) != 0, solving = (keys & 2) != 0, lowLatency = (keys & 4) != 0;
        const auto dynamicsOn = (keys & 8) != 0, stereoOn = (keys & 16) != 0;

        for (const auto& s : settings)
        {
            engine::DynamicsView view;
            view.matched = matched;
            view.solving = solving;
            view.phasePercent = s.matched;
            const auto wanted = matched && ! solving && ! lowLatency && (dynamicsOn || stereoOn) && s.another;
            const auto shows = ui::ReferencingPanel::phaseLineShows (view, lowLatency, dynamicsOn, stereoOn, s.on, s.amount);
            CHECK_MSG (shows == wanted, "matched " << matched << ", solving " << solving << ", Low latency " << lowLatency << ", Dynamics " << dynamicsOn
                                            << ", Stereo " << stereoOn << ", matched at " << s.matched << ", now " << (s.on ? "on" : "off") << " at " << s.amount);
            shown += shows ? 1 : 0;
        }
    }

    // One case of the first three and three of the two keys' four, times the settings that differ.
    CHECK (shown == 3 * 10);
}

namespace
{
    /** The power of a channel in each third of an octave from 40 Hz to 16 kHz. */
    constexpr size_t numThirds = 27;

    double thirdHz (size_t third)       { return 1000.0 * std::pow (2.0, (static_cast<double> (third) - 14.0) / 3.0); }

    std::array<double, numThirds> thirdOctaves (const std::vector<float>& x, int from)
    {
        constexpr int length = 32768;
        dsp::RealFft fft (length);
        std::vector<float> windowed (static_cast<size_t> (length)), power (static_cast<size_t> (length / 2 + 1));
        std::array<double, numThirds> thirds {};

        for (int start = from; start + length <= static_cast<int> (x.size()); start += length / 2)
        {
            for (int i = 0; i < length; ++i)
                windowed[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * signals::pi * i / length)) * x[static_cast<size_t> (start + i)];

            fft.power (windowed.data(), power.data());

            for (size_t third = 0; third < numThirds; ++third)
            {
                const auto low = thirdHz (third) * std::pow (2.0, -1.0 / 6.0), high = thirdHz (third) * std::pow (2.0, 1.0 / 6.0);

                for (auto k = static_cast<size_t> (std::ceil (low * length / rate)); static_cast<double> (k) * rate / length < high; ++k)
                    thirds[third] += static_cast<double> (power[k]);
            }
        }

        return thirds;
    }

    double integratedLoudness (const signals::Stereo& s, int from)
    {
        dsp::LoudnessMeter meter;
        meter.prepare (rate);
        meter.process (s.left.data() + from, s.right.data() + from, s.size() - from);
        return static_cast<double> (meter.read().integrated);
    }
}

PROREF_TEST (phaseLeavesToneAndLoudnessAlone)
{
    // Twenty seconds in Mastering with the Phase key on at 100 % and with it off, from three
    // seconds on. A whole channel put right: every third of an octave of either channel is as loud
    // as it was, and so is the mix.
    const auto parts = phaselab::mixParts (rate, 20.0);
    constexpr int from = 3 * 48000;

    const auto playedWith = [] (const signals::Stereo& input, bool on)
    {
        Processor p;
        setPhase (p, 100.0f, on);
        prepare (p);
        const auto output = throughPlugIn (p, input);
        CHECK (p.getPhase().activity().correcting == on);
        return output;
    };

    {
        const auto input = phaselab::rightInverted (phaselab::mixDown (parts));
        const auto off = playedWith (input, false), on = playedWith (input, true);
        CHECK (! sameBits (off, on));
        double worst = 0.0;

        for (const auto channel : { &signals::Stereo::left, &signals::Stereo::right })
        {
            const auto before = thirdOctaves (off.*channel, from), after = thirdOctaves (on.*channel, from);

            for (size_t third = 0; third < numThirds; ++third)
                worst = std::max (worst, std::abs (phaselab::db (after[third] / before[third])));
        }

        const auto louder = integratedLoudness (on, from) - integratedLoudness (off, from);
        CHECK_MSG (worst <= 0.02, "a third of an octave is " << worst << " dB from what it was");
        CHECK_MSG (std::abs (louder) <= 0.02, "the mix is " << louder << " LU louder");
        std::printf ("    a whole channel: third octaves within %.4f dB, loudness %+.4f LU\n", worst, louder);
    }

    // The bass alone upside down in the right channel. The repair never touches the left one,
    // which is my mix bit for bit; and where the bass shares the right channel with other parts,
    // turning it costs that channel a little.
    {
        const auto input = phaselab::mixDown (parts, -1.0);
        const auto off = playedWith (input, false), on = playedWith (input, true);
        CHECK (std::memcmp (off.left.data(), on.left.data(), sizeof (float) * off.left.size()) == 0);

        const auto count = off.size() - from;
        const auto rms = rmsDb (on.right, from, count) - rmsDb (off.right, from, count);
        const auto leftBefore = thirdOctaves (off.left, from), rightBefore = thirdOctaves (off.right, from), rightAfter = thirdOctaves (on.right, from);
        double worst = 0.0, alone = 0.0;

        for (size_t third = 0; third < numThirds; ++third)
        {
            const auto change = phaselab::db ((leftBefore[third] + rightAfter[third]) / (leftBefore[third] + rightBefore[third]));
            worst = std::abs (change) > std::abs (worst) ? change : worst;
            const auto right = phaselab::db (rightAfter[third] / rightBefore[third]);
            alone = std::abs (right) > std::abs (alone) ? right : alone;
        }

        const auto louder = integratedLoudness (on, from) - integratedLoudness (off, from);
        std::printf ("    one part: the right channel %+.3f dB, its worst third of an octave %+.2f dB, that of both channels %+.2f dB, loudness %+.3f LU\n", rms, alone, worst, louder);
        CHECK_MSG (std::abs (rms) <= 0.2, "the right channel is " << rms << " dB louder");
        CHECK_MSG (std::abs (alone) <= 1.2, "a third of an octave of the right channel is " << alone << " dB louder");
        CHECK_MSG (std::abs (worst) <= 0.53, "a third of an octave of both channels is " << worst << " dB louder");
        CHECK_MSG (std::abs (louder) <= 0.08, "the mix is " << louder << " LU louder");
    }
}

//==============================================================================
// Silence, and what is no number.

PROREF_TEST (silenceInIsSilenceOutWithPhase)
{
    // A match, Phase at work, and a mix that stops dead: once the latency and the tail the host is
    // told of have passed, nothing at all.
    const auto music = 2 * 48000;
    const auto input = joined (part (wholeFault(), 0, music), silence (2 * 48000));

    for (const auto lowLatency : { false, true })
    {
        const auto p = matchedWithPhase (true, 100.0f, lowLatency);
        auto output = throughPlugIn (*p, part (input, 0, music));
        CHECK (p->getPhase().activity().correcting == ! lowLatency);
        output.append (throughPlugIn (*p, part (input, music, input.size() - music)));

        const auto from = music + p->getLatencySamples() + static_cast<int> (Processor::tailSeconds * rate);
        auto largest = 0.0f;

        for (auto i = static_cast<size_t> (from); i < output.left.size(); ++i)
            largest = std::max ({ largest, std::abs (output.left[i]), std::abs (output.right[i]) });

        CHECK_MSG (largest <= 0.0f, (lowLatency ? "Low latency: " : "Mastering: ") << largest << " is still coming out");
        CHECK_GREATER (rmsDb (output.left, music - 24000, 24000), -60.0);
        CHECK (allFinite (output));
    }
}

PROREF_TEST (phaseRecoversFromSamplesThatAreNotNumbers)
{
    // A hundred samples of a mix that are no numbers, in the middle of a repair: nothing that is
    // no number comes out, and three seconds later the output is what it would have been.
    const auto clean = part (wholeFault(), 0, 9 * 48000);
    auto dirty = clean;
    static constexpr int burst = 3 * 48000;

    for (size_t n = burst; n < burst + 100; ++n)
    {
        dirty.left[n] = n % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
        dirty.right[n] = n % 2 == 0 ? -std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    }

    for (const auto lowLatency : { false, true })
    {
        const auto wanted = throughPlugIn (*matchedWithPhase (true, 100.0f, lowLatency), clean);
        const auto p = matchedWithPhase (true, 100.0f, lowLatency);
        const auto output = throughPlugIn (*p, dirty);
        CHECK (p->getPhase().activity().correcting == ! lowLatency);
        CHECK (allFinite (output));

        const auto from = burst + 100 + p->getLatencySamples() + 3 * 48000;
        const auto relative = phaselab::differenceDb (output, wanted, from, clean.size());
        CHECK_MSG (relative <= -60.0, (lowLatency ? "Low latency" : "Mastering") << ": 3 s after the burst the output is " << relative << " dB from the clean run's");
        std::printf ("    %s: 3 s after a burst that is not numbers the output is %.1f dB from the clean run's (limit -60)\n",
                     lowLatency ? "Low latency" : "Mastering  ", relative);
    }
}

PROREF_TEST (nothingThatIsNoNumberLeavesThePlugIn)
{
    // The module, and every delay in the chain, hand a sample on as it came. The plug-in does not:
    // with and without a match, with the Phase key on and off, bypassed and locked, silence comes
    // out in the place of a sample that is no number, and every other sample is what it was.
    const auto input = awkwardNoise (72000, 21, true);
    auto cleaned = input;

    for (auto* channel : { &cleaned.left, &cleaned.right })
        for (auto& sample : *channel)
            sample = std::isfinite (sample) ? sample : 0.0f;

    CHECK (! allFinite (input));

    for (const auto lowLatency : { false, true })
    {
        for (const auto on : { false, true })
        {
            const auto what = juce::String (lowLatency ? "Low latency" : "Mastering") + (on ? ", Phase on" : ", Phase off");
            Processor p;
            setPhase (p, 100.0f, on);
            setLowLatency (p, lowLatency);
            prepare (p);
            const auto wanted = delayedBy (cleaned, p.getLatencySamples());
            CHECK_MSG (sameBits (throughPlugIn (p, input), wanted), what);
            prepare (p);
            CHECK_MSG (sameBits (throughPlugIn (p, input, 512, true), wanted), what << ", bypassed by the host");
            CHECK_MSG (allFinite (throughPlugIn (*matchedWithPhase (on, 100.0f, lowLatency), input)), what << ", with a match");

            // In the middle of a repair, and of the way out of one.
            const auto faulty = joined (part (wholeFault(), 0, 48000), input);
            prepare (p);
            CHECK_MSG (allFinite (throughPlugIn (p, faulty)), what << ", a mix before it");
            prepare (p);
            auto buffer = toBuffer (faulty);
            juce::MidiBuffer midi;

            for (int start = 0; start < buffer.getNumSamples(); start += 512)
            {
                if (start == 512 * 100)
                    setLowLatency (p, ! lowLatency);

                juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
                p.processBlock (block, midi);
            }

            CHECK_MSG (allFinite (toStereo (buffer)), what << ", and the other latency mode in the middle");
        }

        Locked locked;
        setLowLatency (locked.processor, lowLatency);
        prepare (locked.processor);
        CHECK (sameBits (throughPlugIn (locked.processor, input), delayedBy (cleaned, locked.processor.getLatencySamples())));
    }
}

PROREF_TEST (aFadeToNothingDoesNotSlowThePhaseRepair)
{
    // A repair under a mix that dies away, through the numbers too small to be normal, to nothing.
    // Some processors take many times as long over such numbers: the plug-in has them read as
    // nothing for as long as it works on a block. 85 ms of the end of the fade take no longer than
    // twice 85 ms of the mix. (The quickest of many equal stretches of each, and both again if
    // that fails: what else the machine does makes one of them longer, but not every time. With
    // such numbers left on, the end of the fade takes thirteen times as long.)
    static constexpr int stretch = 8 * 512, stretches = 48;
    const auto mix = part (wholeFault(), 0, 3 * 48000);
    auto dying = part (wholeFault(), 0, 3 * 48000);

    for (size_t n = 0; n < dying.left.size(); ++n)
    {
        // Down to 1e-37 of itself in the first quarter of a second, and then slowly to 1e-45.
        const auto seconds = static_cast<double> (n) / rate;
        const auto gain = std::pow (10.0, seconds < 0.25 ? -148.0 * seconds : -37.0 - 8.0 * (seconds - 0.25) / 2.75);
        dying.left[n] = static_cast<float> (static_cast<double> (dying.left[n]) * gain);
        dying.right[n] = static_cast<float> (static_cast<double> (dying.right[n]) * gain);
    }

    Transport transport;
    Processor p;
    setPhase (p, 100.0f);
    prepare (p);
    p.setPlayHead (&transport);
    throughPlugIn (p, mix);
    CHECK (p.getPhase().activity().correcting);

    const auto quickest = [&p] (const signals::Stereo& input)
    {
        auto buffer = toBuffer (input);
        juce::MidiBuffer midi;
        auto best = 1.0e9;

        // From half a second on: the latency has passed, and all that the plug-in works on is this.
        for (int k = 0; k < stretches; ++k)
        {
            const auto before = juce::Time::getMillisecondCounterHiRes();

            for (int start = k * stretch % (input.size() / 512 * 512); start < k * stretch + stretch && start + 512 <= input.size(); start += 512)
            {
                juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, 512);
                p.processBlock (block, midi);
            }

            if (k >= 8 && (k + 1) * stretch <= input.size())
                best = std::min (best, juce::Time::getMillisecondCounterHiRes() - before);
        }

        return best;
    };

    auto ofTheMix = quickest (mix), ofTheEnd = quickest (dying);

    for (int again = 0; again < 9 && ofTheEnd > 2.0 * ofTheMix; ++again)
    {
        ofTheMix = quickest (mix);
        ofTheEnd = quickest (dying);
    }

    CHECK_MSG (ofTheEnd <= 2.0 * ofTheMix, "85 ms of the end of a fade take " << ofTheEnd << " ms, 85 ms of the mix " << ofTheMix << " ms");
    std::printf ("    85 ms of a mix under repair take %.3f ms, 85 ms of the end of its fade %.3f ms\n", ofTheMix, ofTheEnd);

    // And what does that, seen from inside a block.
    CHECK (transport.asked > 0 && transport.askedWithDenormals == 0);
    p.setPlayHead (nullptr);
}

//==============================================================================
// The stage alone.

namespace
{
    /** One stretch of a stage's life. */
    struct Stretch
    {
        int until;                  // samples from the start
        bool lowLatency, on, locked;
    };

    // Every way in and out there is, each taken at a sample of no particular kind. The comments say
    // what the stage is in the middle of when the stretch before ends.
    const std::vector<Stretch>& life()
    {
        static const std::vector<Stretch> stretches
        {
            { 60000, false, true, false },
            { 60701, true, true, false },       // of a repair
            { 100001, false, true, false },     // of the cross to Low latency
            { 110000, true, true, false },
            { 113003, false, true, false },     // of nothing: Low latency has settled
            { 120000, true, true, false },      // of waiting for the module to fill
            { 126950, false, true, false },
            { 127500, true, true, false },      // of the cross to Mastering
            { 180000, false, true, false },     // of the cross back
            { 200000, false, true, true },      // of a repair: locked
            { 203001, false, true, false },     // unlocked
            { 230000, true, true, false },      // of waiting for the module, my late signal beside it
            { 240000, true, true, true },
            { 260007, false, true, true },      // locked, and the mode changes
            { 300000, false, true, false },
            { 330000, false, false, false },    // of a repair: the key off
            { 400000, false, true, false },
            { 410000, true, true, false },
            { 413000, false, true, false },
            { 425000, false, true, true }       // of waiting for the module to fill: locked
        };

        return stretches;
    }

    signals::Stereo throughStage (const signals::Stereo& input, int blockSize, int preparedFor)
    {
        const juce::ScopedNoDenormals noDenormals;
        engine::PhaseStage stage;
        stage.prepare (rate, preparedFor);
        auto output = input;
        int at = 0;

        for (const auto& now : life())
        {
            while (at < now.until)
            {
                const auto count = std::min (blockSize, now.until - at);
                auto* left = output.left.data() + at;
                auto* right = output.right.data() + at;

                if (now.locked)
                    stage.processLocked (left, right, count, now.lowLatency);
                else
                    stage.process (left, right, count, now.lowLatency, false, { 1.0f, now.on });

                at += count;
            }
        }

        return output;
    }
}

PROREF_TEST (phaseStageSoundsTheSameInAnyBlockSize)
{
    // Every mode change, turned back on the way and not, the lock and the key: what comes out does
    // not depend on where the host's blocks end, nor on a block longer than it had announced.
    const auto input = part (wholeFault(), 0, life().back().until);
    const auto output = throughStage (input, 512, 512);

    for (const auto blockSize : { 1, 32, 441, 512, 3000 })
        CHECK_MSG (sameBits (throughStage (input, blockSize, blockSize == 3000 ? 512 : blockSize), output), "blocks of " << blockSize);

    // What it is when nothing is on its way: my signal at once in Low latency, late when locked.
    const auto delayed = delayedBy (input, stageLate);
    CHECK (sameBits (output, 100001 + fade, input, 100001 + fade, 110000 - 100001 - fade));
    CHECK (sameBits (output, 180000, delayed, 180000, 20000));
    CHECK (sameBits (output, 200000, delayed, 200000, stageLate));

    // Locked in Low latency and then in Mastering, and locked while the module fills: my signal,
    // late, from the first sample of it. The delay is kept up in every state, so neither is silent.
    CHECK (sameBits (output, 240000, delayed, 240000, 260007 - 240000));
    CHECK (sameBits (output, 413000, delayed, 413000, 425000 - 413000));

    // And no way in or out is heard as a click, but for the lock's own: a locked plug-in is its
    // input at once.
    struct Span { int from, to; };

    for (const auto& span : { Span { 48000, 180000 }, Span { 180001, 240000 }, Span { 260007 - 12000, 400000 } })
    {
        const auto step = largestStep (output, span.from, span.to), limit = 1.05f * largestStep (input, span.from - stageLate, span.to) + 0.002f;
        CHECK_MSG (step <= limit, "a step of " << step << " between " << span.from << " and " << span.to << ", the limit is " << limit);
    }
}

PROREF_TEST (phaseStageKeepsWhatCameInStepWithWhatLeaves)
{
    // For whoever measures the two against each other: beside each block, what came into the stage,
    // as late as the block is. While something is repaired, and when nothing is.
    const juce::ScopedNoDenormals noDenormals;
    const auto& input = wholeFault();
    const auto delayed = delayedBy (input, stageLate);
    engine::PhaseStage stage;
    stage.prepare (rate, 512);
    auto output = input;
    const auto same = [] (const float* a, const std::vector<float>& b, int at) { return a != nullptr && std::memcmp (a, b.data() + at, 512 * sizeof (float)) == 0; };
    auto repairedBlocks = 0;

    for (int at = 0; at < 512 * 300; at += 512)
    {
        const auto lowLatency = at >= 512 * 200;
        stage.process (output.left.data() + at, output.right.data() + at, 512, lowLatency, false, { 1.0f, true });

        if (! lowLatency)
            CHECK (same (stage.dryLeft(), delayed.left, at) && same (stage.dryRight(), delayed.right, at));
        else if (at >= 512 * 203)
            CHECK (same (stage.dryLeft(), input.left, at) && same (stage.dryRight(), input.right, at));

        repairedBlocks += ! lowLatency && ! same (stage.dryRight(), output.right, at) ? 1 : 0;
    }

    CHECK_GREATER (repairedBlocks, 50);

    // A block the host had not announced, and a locked plug-in's, leave nothing to measure.
    stage.process (output.left.data(), output.right.data(), 1024, false, false, { 1.0f, true });
    CHECK (stage.dryLeft() == nullptr && stage.dryRight() == nullptr);
    stage.process (output.left.data(), output.right.data(), 512, false, false, { 1.0f, true });
    CHECK (stage.dryLeft() != nullptr && stage.dryRight() != nullptr);
    stage.processLocked (output.left.data(), output.right.data(), 512, false);
    CHECK (stage.dryLeft() == nullptr && stage.dryRight() == nullptr);
}

//==============================================================================
// What the window measures on either side of the repair.

namespace
{
    bool nothingRead (const dsp::StereoMeter::Reading& reading)
    {
        return ! reading.hasCorrelation && std::none_of (reading.hasWidth.begin(), reading.hasWidth.end(), [] (bool has) { return has; });
    }

    bool everythingRead (const dsp::StereoMeter::Reading& reading)
    {
        return reading.hasCorrelation && std::all_of (reading.hasWidth.begin(), reading.hasWidth.end(), [] (bool has) { return has; });
    }

    bool sameReading (const dsp::StereoMeter::Reading& a, const dsp::StereoMeter::Reading& b)
    {
        return a.hasCorrelation == b.hasCorrelation && a.hasWidth == b.hasWidth
            && std::memcmp (&a.correlation, &b.correlation, sizeof (float)) == 0
            && std::memcmp (a.widthDb.data(), b.widthDb.data(), sizeof (a.widthDb)) == 0;
    }
}

PROREF_TEST (pairIsMeasuredOnlyWhileAWindowIsOpen)
{
    const auto music = width::music (3.0, 3, { -6.0, -6.0, -6.0, -6.0 }, rate);
    engine::Analysis analysis;
    analysis.prepare (rate);

    const auto give = [&analysis, &music] (int from, int count)
    {
        const auto* l = music.left.data() + from;
        const auto* r = music.right.data() + from;
        analysis.pushPhase (l, r, l, r, count);
    };

    const auto nothing = [&analysis]
    {
        const auto meters = analysis.getMeters();
        return nothingRead (meters.arriving) && nothingRead (meters.afterPhase) && ! analysis.getSpectra().mineCoherence.valid;
    };

    // No window: nothing is queued. (If it were, it would be there to read the moment the window
    // opens.)
    give (0, 48000);
    analysis.setAnalyzerActive (true);
    analysis.drain();
    CHECK (nothing());

    // Open: a correlation with the first thirtieth of a second, the bands with the first quarter.
    give (0, 1599);
    analysis.drain();
    CHECK (nothing());
    give (1599, 1);
    analysis.drain();
    CHECK (analysis.getMeters().arriving.hasCorrelation && analysis.getMeters().afterPhase.hasCorrelation);
    give (1600, 10399);
    analysis.drain();
    CHECK (! everythingRead (analysis.getMeters().arriving) && ! everythingRead (analysis.getMeters().afterPhase));
    give (11999, 1);
    analysis.drain();
    CHECK (everythingRead (analysis.getMeters().arriving) && everythingRead (analysis.getMeters().afterPhase));
    CHECK (analysis.getSpectra().mineCoherence.valid);

    // Closed: what was read is forgotten, and there is nothing when the window opens again.
    analysis.setAnalyzerActive (false);
    analysis.drain();
    CHECK (nothingRead (analysis.getMeters().arriving) && nothingRead (analysis.getMeters().afterPhase));
    give (12000, 48000);
    analysis.setAnalyzerActive (true);
    analysis.drain();
    CHECK (nothing());

    // And through the plug-in, in either latency mode: the pair is there for a window and for
    // nothing else.
    for (const auto lowLatency : { false, true })
    {
        Processor p;
        setLowLatency (p, lowLatency);
        prepare (p);
        const auto play = [&p, &music]
        {
            auto buffer = toBuffer (music);
            juce::MidiBuffer midi;

            for (int start = 0; start + 512 <= buffer.getNumSamples(); start += 512)
            {
                juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, 512);
                p.processBlock (block, midi);
                p.getAnalysis().drain();
            }
        };

        play();
        CHECK (nothingRead (p.getAnalysis().getMeters().arriving) && nothingRead (p.getAnalysis().getMeters().afterPhase));
        p.getAnalysis().setAnalyzerActive (true);
        p.getAnalysis().drain();
        play();
        CHECK (everythingRead (p.getAnalysis().getMeters().arriving) && everythingRead (p.getAnalysis().getMeters().afterPhase));
    }
}

PROREF_TEST (pairCoversTheSameSamples)
{
    // With the key off the repair puts out what came in, as late as Mastering is. So the two
    // readings are of the same numbers, and are the same to the bit: in blocks of any size, and
    // with the measuring thread kept away until the queues are full.
    static const std::vector<int> sizes { 37, 512, 3036, 64, 1000, 2047, 129, 1600, 480 };

    for (const auto lowLatency : { false, true })
    {
        Processor p;
        setLowLatency (p, lowLatency);
        prepare (p, rate, 4096);
        p.getAnalysis().setAnalyzerActive (true);
        p.getAnalysis().drain();
        auto buffer = toBuffer (wholeFault());
        juce::MidiBuffer midi;
        size_t turn = 0;

        for (int start = 0; start < 6 * 48000;)
        {
            const auto count = sizes[turn++ % sizes.size()];
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, count);
            p.processBlock (block, midi);
            start += count;

            if (turn % 3 == 0)
            {
                p.getAnalysis().drain();
                const auto meters = p.getAnalysis().getMeters();
                CHECK_MSG (sameReading (meters.arriving, meters.afterPhase), (lowLatency ? "Low latency" : "Mastering") << ", after " << start << " samples");
            }
        }

        p.getAnalysis().drain();
        const auto meters = p.getAnalysis().getMeters();
        CHECK (everythingRead (meters.arriving) && meters.arriving.correlation < -0.2f);
        CHECK (sameReading (meters.arriving, meters.afterPhase));
    }

    // Queues that are full all the while they are read, as in a bounce that runs faster than the
    // measuring: both of a block are taken or neither is, and the two are as much in step
    // afterwards as before.
    engine::Analysis analysis;
    analysis.prepare (rate);
    analysis.setAnalyzerActive (true);
    analysis.drain();
    const auto& sound = wholeFault();
    std::atomic<bool> enough { false };
    std::atomic<int> offered { 0 };

    std::thread audio ([&]
    {
        size_t turn = 0;

        for (int start = 0; ! enough.load();)
        {
            const auto count = sizes[turn++ % sizes.size()];
            const auto* l = sound.left.data() + start;
            const auto* r = sound.right.data() + start;
            analysis.pushPhase (l, r, l, r, count);
            start = start + count <= 4 * 48000 ? start + count : 0;
            offered.store (std::min (offered.load() + count, 1 << 30));
        }
    });

    // (Four seconds have been offered: the queues, which hold one and a half, have been full.)
    while (offered.load() < 4 * 48000)
        std::this_thread::yield();

    for (int round = 0; round < 20; ++round)
        analysis.drain();

    enough.store (true);
    audio.join();
    analysis.drain();
    CHECK (sameReading (analysis.getMeters().arriving, analysis.getMeters().afterPhase));

    for (int start = 0; start + 1000 <= 4 * 48000; start += 1000)
    {
        const auto* l = sound.left.data() + start;
        const auto* r = sound.right.data() + start;
        analysis.pushPhase (l, r, l, r, 1000);
        analysis.drain();
    }

    CHECK (everythingRead (analysis.getMeters().arriving));
    CHECK (sameReading (analysis.getMeters().arriving, analysis.getMeters().afterPhase));
}

// A reference that is changed for another is forgotten at once, and the window does not wait for
// the measuring to do it: in a bounce that can be busy for as long as the bounce goes on.
PROREF_TEST (anotherReferenceIsNotWaitedFor)
{
    engine::Analysis analysis;
    analysis.prepare (rate);
    analysis.setAnalyzerActive (true);
    analysis.drain();
    const auto& sound = wholeFault();
    const auto known = [&analysis] { return analysis.getSpectra().referenceCoherence.valid; };

    for (int start = 0; start < 2 * 48000; start += 1000)
    {
        analysis.pushReference (sound.left.data() + start, sound.right.data() + start, 1000);
        analysis.drain();
    }

    CHECK (known());
    analysis.forgetReferenceCoherence();
    CHECK (! known());
    analysis.drain();
    CHECK (! known());

    // Audio faster than it can be measured, for three seconds at most.
    const auto begin = juce::Time::getMillisecondCounterHiRes();
    const auto elapsed = [begin] { return juce::Time::getMillisecondCounterHiRes() - begin; };
    std::atomic<bool> enough { false };
    std::atomic<int> offered { 0 };

    std::thread audio ([&]
    {
        for (int start = 0; ! enough.load() && elapsed() < 3000.0; start = (start + 512) % (4 * 48000))
        {
            analysis.pushReference (sound.left.data() + start, sound.right.data() + start, 512);
            offered.store (std::min (offered.load() + 512, 1 << 30));
        }
    });

    while (offered.load() < 4 * 48000)
        std::this_thread::yield();

    const auto before = elapsed();

    for (int time = 0; time < 20; ++time)
    {
        analysis.forgetReferenceCoherence();
        juce::Thread::sleep (2);
    }

    const auto took = elapsed() - before;
    enough.store (true);
    audio.join();
    CHECK_MSG (took < 1000.0, "forgotten twenty times in " << took << " ms");
}
