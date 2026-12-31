// The shell as a host drives it: stereo only, exactly as late as it says, the input out again bit for
// bit at every sample rate and block size, nothing allocated on the audio thread, and a state that
// survives being saved, reloaded, damaged and replaced.

#include "Allocations.h"
#include "TestFramework.h"

#include "Parameters.h"
#include "PluginProcessor.h"

#include <cstring>
#include <limits>
#include <new>

namespace
{
    constexpr double sampleRates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };
    constexpr int blockSizes[] = { 1, 32, 64, 511, 512, 4096 };

    juce::AudioBuffer<float> noise (int samples, int seed, float level = 0.5f)
    {
        juce::AudioBuffer<float> buffer (2, samples);
        juce::Random random (seed);

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < samples; ++i)
                buffer.setSample (c, i, level * (2.0f * random.nextFloat() - 1.0f));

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

    /** Runs the input through the processor in blocks of one size. The plug-in is late by its
        latency: silence follows the input until all of it is out, and what is returned is the
        output from the latency on, as a host lines it up.
    */
    juce::AudioBuffer<float> run (proref::Processor& p, const juce::AudioBuffer<float>& input, int blockSize, bool bypassedCall = false)
    {
        const auto latency = p.getLatencySamples();
        juce::AudioBuffer<float> buffer (input.getNumChannels(), input.getNumSamples() + latency);
        buffer.clear();

        for (int c = 0; c < input.getNumChannels(); ++c)
            buffer.copyFrom (c, 0, input, c, 0, input.getNumSamples());

        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            const auto length = juce::jmin (blockSize, buffer.getNumSamples() - start);
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start, length);

            if (bypassedCall)
                p.processBlockBypassed (block, midi);
            else
                p.processBlock (block, midi);
        }

        juce::AudioBuffer<float> output (input.getNumChannels(), input.getNumSamples());

        for (int c = 0; c < input.getNumChannels(); ++c)
            output.copyFrom (c, 0, buffer, c, latency, input.getNumSamples());

        return output;
    }

    void prepare (proref::Processor& p, double sampleRate, int blockSize)
    {
        // (The stereo match is switched off: nothing here asks for it.)
        p.getState().getParameter (proref::params::id::stereoOn)->setValueNotifyingHost (0.0f);
        p.setPlayConfigDetails (2, 2, sampleRate, blockSize);
        p.prepareToPlay (sampleRate, blockSize);
    }
}

PROREF_TEST (shellIsStereoOnly)
{
    proref::Processor p;
    CHECK (p.getTotalNumInputChannels() == 2 && p.getTotalNumOutputChannels() == 2);

    const auto supports = [&p] (const juce::AudioChannelSet& in, const juce::AudioChannelSet& out)
    {
        juce::AudioProcessor::BusesLayout layout;
        layout.inputBuses.add (in);
        layout.outputBuses.add (out);
        return p.checkBusesLayoutSupported (layout);
    };

    const auto mono = juce::AudioChannelSet::mono();
    const auto stereo = juce::AudioChannelSet::stereo();

    CHECK (supports (stereo, stereo));
    CHECK (! supports (mono, mono));
    CHECK (! supports (mono, stereo));
    CHECK (! supports (stereo, mono));
    CHECK (! supports (juce::AudioChannelSet::create5point1(), juce::AudioChannelSet::create5point1()));
    CHECK (! p.acceptsMidi() && ! p.producesMidi());

    // What still comes out after the input has stopped, with a match in place, is over within
    // this (DynamicsMatchTests: theTailTheHostIsToldCoversWhatStillComesOut).
    CHECK (juce::exactlyEqual (p.getTailLengthSeconds(), 0.3));
}

PROREF_TEST (shellPassesAudioBitForBitAtEveryRateAndBlockSize)
{
    for (const auto sampleRate : sampleRates)
    {
        const auto input = noise (static_cast<int> (sampleRate * 0.25), static_cast<int> (sampleRate));

        for (const auto blockSize : blockSizes)
        {
            proref::Processor p;
            prepare (p, sampleRate, blockSize);

            CHECK (identical (run (p, input, blockSize), input));
            CHECK (identical (run (p, input, blockSize, true), input));
            p.releaseResources();
        }
    }
}

PROREF_TEST (shellPassesEverySampleValue)
{
    // Full scale, over full scale, the smallest numbers, silence: all out again as they came in.
    proref::Processor p;
    prepare (p, 48000.0, 512);

    auto loud = noise (4096, 1, 8.0f);
    CHECK (identical (run (p, loud, 512), loud));

    juce::AudioBuffer<float> silence (2, 2048);
    silence.clear();
    CHECK (identical (run (p, silence, 512), silence));

    juce::AudioBuffer<float> edge (2, 8);
    const float values[] = { 1.0f, -1.0f, 0.0f, -0.0f, std::numeric_limits<float>::min(), -std::numeric_limits<float>::min(),
                             std::numeric_limits<float>::epsilon(), 0.999999f };

    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 8; ++i)
            edge.setSample (c, i, values[i]);

    CHECK (identical (run (p, edge, 8), edge));

    // A block of no samples is a block: nothing happens.
    juce::AudioBuffer<float> empty (2, 0);
    juce::MidiBuffer midi;
    p.processBlock (empty, midi);
}

PROREF_TEST (shellBypassChangesNothing)
{
    proref::Processor p;
    prepare (p, 48000.0, 512);

    auto* bypass = p.getBypassParameter();
    CHECK (bypass != nullptr);
    CHECK (bypass == p.getState().getParameter (proref::params::id::bypass));

    const auto input = noise (48000, 7);

    if (bypass != nullptr)
    {
        bypass->setValueNotifyingHost (1.0f);
        CHECK (bypass->get());
        CHECK (identical (run (p, input, 512), input));
        bypass->setValueNotifyingHost (0.0f);
        CHECK (identical (run (p, input, 512), input));
    }
}

PROREF_TEST (shellIsExactlyAsLateAsItSays)
{
    for (const auto sampleRate : sampleRates)
    {
        for (const auto lowLatency : { false, true })
        {
            proref::Processor p;
            auto* mode = p.getState().getParameter (proref::params::id::latencyMode);
            mode->setValueNotifyingHost (lowLatency ? 1.0f : 0.0f);
            prepare (p, sampleRate, 512);

            // Mastering: the phase repair's 6144 samples, the linear-phase EQ's 4095 and the
            // linear-phase band split's 2047 at 44.1 and 48 kHz, twice and four times that (and
            // one more each for the last two) at the higher rates. Low latency: none.
            const auto scale = sampleRate > 100000.0 ? 4 : (sampleRate > 50000.0 ? 2 : 1);
            const auto latency = lowLatency ? 0 : 12288 * scale - 2;
            CHECK (p.getLatencySamples() == latency);

            // An impulse comes out exactly that much later, and nothing else comes out.
            juce::AudioBuffer<float> impulse (2, latency + 2048);
            impulse.clear();
            impulse.setSample (0, 100, 1.0f);
            impulse.setSample (1, 100, -1.0f);
            juce::MidiBuffer midi;

            for (int start = 0; start < impulse.getNumSamples(); start += 512)
            {
                juce::AudioBuffer<float> block (impulse.getArrayOfWritePointers(), 2, start, juce::jmin (512, impulse.getNumSamples() - start));
                p.processBlock (block, midi);
            }

            const auto at = 100 + latency;
            CHECK (juce::exactlyEqual (impulse.getSample (0, at), 1.0f) && juce::exactlyEqual (impulse.getSample (1, at), -1.0f));
            CHECK (juce::exactlyEqual (impulse.getMagnitude (0, at), 0.0f) && juce::exactlyEqual (impulse.getMagnitude (at + 1, impulse.getNumSamples() - at - 1), 0.0f));
        }
    }
}

PROREF_TEST (audioThreadDoesNotAllocate)
{
    proref::Processor p;
    prepare (p, 48000.0, 512);

    auto buffer = noise (512, 3);
    juce::MidiBuffer midi;

    // Once, uncounted: anything a first call sets up belongs to the host's first block at worst.
    p.processBlock (buffer, midi);

    int counted = 0;

    {
        const test::AllocationCount allocations;

        for (int block = 0; block < 200; ++block)
        {
            p.processBlock (buffer, midi);
            p.processBlockBypassed (buffer, midi);
        }

        p.reset();
        p.processBlock (buffer, midi);
        counted = allocations.count();
    }

    CHECK (counted == 0);

    // The counter itself counts. (The operators are called by name: a compiler may leave out the
    // allocation of a new-expression whose memory it can see is never needed, and clang does.)
    {
        const test::AllocationCount allocations;
        void* plain = ::operator new (64);
        void* aligned = ::operator new (64, std::align_val_t (64));
        counted = allocations.count();
        ::operator delete (aligned, std::align_val_t (64));
        ::operator delete (plain);
    }

    CHECK (counted == 2);
}

PROREF_TEST (stateSurvivesSaveAndReload)
{
    proref::Processor a;
    prepare (a, 48000.0, 512);

    if (auto* bypass = a.getBypassParameter())
        bypass->setValueNotifyingHost (1.0f);

    juce::MemoryBlock saved;
    a.getStateInformation (saved);
    CHECK (saved.getSize() > 0);

    proref::Processor b;
    prepare (b, 48000.0, 512);
    b.setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));

    for (auto* parameter : a.getParameters())
        if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
            CHECK_NEAR (b.getState().getParameter (withId->paramID)->getValue(), parameter->getValue(), 1.0e-6f);

    // And the copy saves the same again.
    juce::MemoryBlock again;
    b.getStateInformation (again);
    CHECK (again == saved);

    // The state says which version wrote it.
    const auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), static_cast<int> (saved.getSize()));
    CHECK (xml != nullptr);

    if (xml != nullptr)
    {
        CHECK (xml->hasTagName ("ProRefState"));
        CHECK (xml->getIntAttribute ("stateVersion") == proref::Processor::stateVersion);
    }
}

PROREF_TEST (unknownChildrenAreNotCarriedAlong)
{
    // A state with something in it that this build does not know (what a later build saved, or
    // what a host's project file picked up on the way): it loads, and the next save does not
    // hold it. Carried along it would be saved again half understood, as if it still held.
    proref::Processor a;
    prepare (a, 48000.0, 512);
    a.getState().getParameter (proref::params::id::toneAmount)->setValueNotifyingHost (0.25f);

    juce::MemoryBlock saved;
    a.getStateInformation (saved);
    auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), static_cast<int> (saved.getSize()));
    CHECK (xml != nullptr);

    if (xml == nullptr)
        return;

    const auto childrenBefore = xml->getNumChildElements();
    auto* unknown = xml->createNewChildElement ("Loudness");
    unknown->setAttribute ("target", -14.0);
    unknown->createNewChildElement ("PARAM")->setAttribute ("id", "inside");
    xml->createNewChildElement ("param")->setAttribute ("id", "lowerCaseIsAnotherTag");

    juce::MemoryBlock withMore;
    juce::AudioProcessor::copyXmlToBinary (*xml, withMore);

    proref::Processor b;
    prepare (b, 48000.0, 512);
    b.setStateInformation (withMore.getData(), static_cast<int> (withMore.getSize()));

    // What it knows of the state is taken: the parameters are the ones saved.
    for (auto* parameter : a.getParameters())
        if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
            CHECK_NEAR (b.getState().getParameter (withId->paramID)->getValue(), parameter->getValue(), 1.0e-6f);

    juce::MemoryBlock again;
    b.getStateInformation (again);
    const auto now = juce::AudioProcessor::getXmlFromBinary (again.getData(), static_cast<int> (again.getSize()));
    CHECK (now != nullptr);

    if (now != nullptr)
    {
        CHECK (now->getChildByName ("Loudness") == nullptr);
        CHECK (now->getChildByAttribute ("id", "lowerCaseIsAnotherTag") == nullptr && now->getChildByAttribute ("id", "inside") == nullptr);
        CHECK (now->getNumChildElements() == childrenBefore);
    }

    // It saves what the first plug-in saved, to the byte.
    CHECK (again == saved);

    // A parameter that the state does not mention loads at its default, and something unknown
    // that goes by the parameter's name is not the parameter's entry.
    auto* amount = xml->getChildByAttribute ("id", proref::params::id::toneAmount);
    CHECK (amount != nullptr && amount->hasTagName ("PARAM"));
    xml->removeChildElement (amount, true);
    auto* impostor = xml->createNewChildElement ("Loudness");
    impostor->setAttribute ("id", proref::params::id::toneAmount);
    impostor->setAttribute ("value", 77.0);

    juce::MemoryBlock withImpostor;
    juce::AudioProcessor::copyXmlToBinary (*xml, withImpostor);
    b.setStateInformation (withImpostor.getData(), static_cast<int> (withImpostor.getSize()));

    auto* tone = b.getState().getParameter (proref::params::id::toneAmount);
    CHECK_NEAR (tone->getValue(), tone->getDefaultValue(), 1.0e-6f);
    CHECK_NEAR (b.getState().getRawParameterValue (proref::params::id::toneAmount)->load(), 50.0f, 1.0e-4f);
}

PROREF_TEST (damagedStateLoadsDefaultsAndNeverCrashes)
{
    proref::Processor p;
    prepare (p, 48000.0, 512);

    const auto bypassed = [&p] { return p.getBypassParameter()->get(); };

    // Nothing, rubbish, and a state that is someone else's: all ignored.
    p.setStateInformation (nullptr, 0);
    const char rubbish[] = "\x01\x02 not a state at all \xff\xfe";
    p.setStateInformation (rubbish, static_cast<int> (sizeof (rubbish)));

    juce::Random random (11);
    juce::MemoryBlock junk (4096);
    for (size_t i = 0; i < junk.getSize(); ++i)
        junk[i] = static_cast<char> (random.nextInt (256));
    p.setStateInformation (junk.getData(), static_cast<int> (junk.getSize()));

    {
        juce::XmlElement other ("SomeOtherPlugin");
        other.createNewChildElement ("PARAM")->setAttribute ("id", "bypass");
        other.getChildElement (0)->setAttribute ("value", 1.0);
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (other, block);
        p.setStateInformation (block.getData(), static_cast<int> (block.getSize()));
    }

    CHECK (! bypassed());

    // A value that is not a number loads as the default, not as a NaN.
    p.getBypassParameter()->setValueNotifyingHost (1.0f);

    {
        juce::XmlElement state ("ProRefState");
        auto* param = state.createNewChildElement ("PARAM");
        param->setAttribute ("id", "bypass");
        param->setAttribute ("value", "nan");
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (state, block);
        p.setStateInformation (block.getData(), static_cast<int> (block.getSize()));
    }

    CHECK (! bypassed());
    CHECK (std::isfinite (static_cast<juce::AudioProcessorParameter*> (p.getBypassParameter())->getValue()));

    // A state from before a parameter existed leaves that parameter at its default.
    p.getBypassParameter()->setValueNotifyingHost (1.0f);

    {
        juce::XmlElement state ("ProRefState");
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (state, block);
        p.setStateInformation (block.getData(), static_cast<int> (block.getSize()));
    }

    CHECK (! bypassed());

    // Still working afterwards.
    const auto input = noise (2048, 5);
    CHECK (identical (run (p, input, 512), input));
}
