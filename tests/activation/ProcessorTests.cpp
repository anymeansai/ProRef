// The processor with and without an activation: locked, its output is its input, bit for bit (as
// it is activated, in this shell); with none (a build that needs none), nothing changes.

#include "Support.h"

#include "PluginProcessor.h"
#include "dsp/BandDynamics.h"
#include "ui/Editor.h"

#include <cstddef>
#include <cstring>
#include <memory>

using namespace activationtest;

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int maxBlock = 512;

    juce::AudioBuffer<float> noise (int channels, int samples, int seed, float level = 0.3f)
    {
        juce::AudioBuffer<float> buffer (channels, samples);
        juce::Random random (seed);

        for (int c = 0; c < channels; ++c)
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

    /** Runs the input through the processor in blocks of the given sizes, in turn. The plug-in is
        late by its latency, locked or not: silence follows the input until all of it is out, and
        what is returned is the output from the latency on, as a host lines it up.
    */
    juce::AudioBuffer<float> run (proref::Processor& p, const juce::AudioBuffer<float>& input, std::initializer_list<int> blockSizes,
                                  bool bypassedCall = false)
    {
        const auto latency = p.getLatencySamples();
        juce::AudioBuffer<float> buffer (input.getNumChannels(), input.getNumSamples() + latency);
        buffer.clear();

        for (int c = 0; c < input.getNumChannels(); ++c)
            buffer.copyFrom (c, 0, input, c, 0, input.getNumSamples());

        juce::MidiBuffer midi;
        auto sizes = std::vector<int> (blockSizes);
        size_t next = 0;

        for (int start = 0; start < buffer.getNumSamples();)
        {
            const auto length = juce::jmin (sizes[next++ % sizes.size()], buffer.getNumSamples() - start);
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start, length);

            if (bypassedCall)
                p.processBlockBypassed (block, midi);
            else
                p.processBlock (block, midi);

            start += length;
        }

        juce::AudioBuffer<float> output (input.getNumChannels(), input.getNumSamples());

        for (int c = 0; c < input.getNumChannels(); ++c)
            output.copyFrom (c, 0, buffer, c, latency, input.getNumSamples());

        return output;
    }

    struct LockedProcessor
    {
        LockedProcessor()
            : transport (std::make_shared<FakeTransport>()),
              activation (std::make_shared<Activation> (testOptions (transport, scratch.file()))),
              processor (activation)
        {
            processor.setPlayConfigDetails (2, 2, sampleRate, maxBlock);
            processor.prepareToPlay (sampleRate, maxBlock);
        }

        void activate()
        {
            const auto key = makeKey (50);
            transport->push (activatedReply (key, testMachineId()));
            std::optional<Result> got;
            CHECK (! activation->activate (key, [&got] (const Result& r) { got = r; }).has_value());
            CHECK (pumpUntil ([&got] { return got.has_value(); }));
            CHECK (activation->isActivated());
        }

        ScratchFolder scratch;
        std::shared_ptr<FakeTransport> transport;
        std::shared_ptr<Activation> activation;
        proref::Processor processor;
    };
}

PROREF_TEST (lockedProcessorPassesAudioBitForBit)
{
    LockedProcessor locked;
    auto& p = locked.processor;
    CHECK (p.isLocked());
    CHECK (p.getActivation() == locked.activation);

    const auto input = noise (2, static_cast<int> (sampleRate), 1);
    CHECK (identical (run (p, input, { 512, 1, 7, 333, 64, 0, 512 }), input));

    // And through the host's bypass, and with the bypass parameter on.
    CHECK (identical (run (p, input, { 256 }, true), input));
    p.getBypassParameter()->setValueNotifyingHost (1.0f);
    CHECK (identical (run (p, input, { 128 }), input));
    p.getBypassParameter()->setValueNotifyingHost (0.0f);

    // Louder than full scale, and silence: still untouched.
    auto loud = noise (2, 4096, 2, 4.0f);
    CHECK (identical (run (p, loud, { 512 }), loud));
    juce::AudioBuffer<float> silence (2, 2048);
    silence.clear();
    CHECK (identical (run (p, silence, { 512 }), silence));
}

PROREF_TEST (activationUnlocksAndDeactivationLocksAgain)
{
    LockedProcessor locked;
    auto& p = locked.processor;

    const auto before = noise (2, 24000, 4);
    CHECK (identical (run (p, before, { 480 }), before));

    // Activated (as a reply on the message thread would do it): no longer locked. The shell has
    // nothing to fade into yet, so the audio is the input still.
    locked.activate();
    CHECK (! p.isLocked());

    const auto input = noise (2, 48000, 5);
    CHECK (identical (run (p, input, { 480 }), input));

    // Deactivated: locked again.
    locked.transport->push (deactivatedReply());
    std::optional<Result> got;
    CHECK (! locked.activation->deactivate ([&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (p.isLocked());

    const auto after = noise (2, 9600, 8);
    CHECK (identical (run (p, after, { 480 }), after));
}

PROREF_TEST (lockedProcessorIsItsInputWhateverTheBandsAreGiven)
{
    // The bands after the EQ are given a program, as a session saved on an activated computer
    // gives them one. Locked, the plug-in is its input all the same, bit for bit and as late
    // as it always is. Activated, the program plays.
    LockedProcessor locked;
    auto& p = locked.processor;
    CHECK (p.isLocked());
    CHECK (p.getLatencySamples() == 12286);

    // Every band 6 dB up at an Amount of 100 %, and in proportion below.
    proref::dsp::DynamicsProgram program;
    program.valid = true;

    for (auto& band : program.bands)
        for (auto& table : band.makeUp)
            for (size_t k = 0; k < table.size(); ++k)
                table[k] = 0.6f * static_cast<float> (k);

    p.getBands().giveDynamics (std::make_unique<proref::dsp::DynamicsProgram> (program));

    const auto before = noise (2, 24000, 4);
    CHECK (identical (run (p, before, { 480 }), before));
    CHECK (identical (run (p, before, { 1, 511, 64 }), before));
    CHECK (identical (run (p, before, { 256 }, true), before));

    for (const auto gain : p.getBands().getGainsDb())
        CHECK_NEAR (gain, 0.0, 0.0);

    locked.activate();
    CHECK (! p.isLocked());

    // The Amount the control will open with is 40 %: 2.4 dB up, once the split has warmed and
    // the gains have faded in.
    const auto after = noise (2, 48000, 5);
    const auto output = run (p, after, { 480 });
    CHECK (! identical (output, after));
    CHECK_NEAR (juce::Decibels::gainToDecibels (output.getRMSLevel (0, 24000, 24000) / after.getRMSLevel (0, 24000, 24000)), 2.4, 0.02);

    for (const auto gain : p.getBands().getGainsDb())
        CHECK_NEAR (gain, 2.4, 1.0e-3);
}

PROREF_TEST (processorWithoutActivationIsNeverLocked)
{
    proref::Processor p;
    CHECK (p.getActivation() == nullptr);
    CHECK (! p.isLocked());
    CHECK (p.getUpdateChecker() == nullptr);
}

PROREF_TEST (licenceIsNeverInTheProjectState)
{
    LockedProcessor locked;
    locked.activate();

    juce::MemoryBlock state;
    locked.processor.getStateInformation (state);
    const auto text = state.toString() + juce::String::fromUTF8 (static_cast<const char*> (state.getData()), static_cast<int> (state.getSize()));
    const auto stored = ActivationStore (locked.scratch.file()).load();

    CHECK (stored.key.isNotEmpty());
    CHECK (! text.contains (stored.key));
    CHECK (! text.contains ("AMLIC1"));
    CHECK (! text.contains (stored.signature.substring (0, 20)));
    CHECK (! text.contains (stored.token.substring (0, 20)));

    // A project saved on an activated computer, opened on a locked one, stays locked.
    LockedProcessor other;
    other.processor.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    CHECK (other.processor.isLocked());
}

PROREF_TEST (theBuildSwitchDecidesThePlugIn)
{
   #if PROREF_REQUIRE_ACTIVATION
    // On (the default): the plug-in waits for the process's own activation, with the store's settings. (This reads
    // the per-user licence file, if there is one, but never writes it, and sends nothing.)
    std::unique_ptr<juce::AudioProcessor> plugin (createPluginFilter());
    auto* processor = dynamic_cast<proref::Processor*> (plugin.get());
    CHECK (processor != nullptr);

    if (processor != nullptr)
    {
        CHECK (processor->getActivation() != nullptr);
        CHECK (processor->getActivation() == Activation::getShared());
        CHECK (processor->getActivation()->getOptions().serverBaseUrl == config::serverBaseUrl);
        CHECK (processor->getActivation()->getOptions().file == ActivationStore::defaultFile());
        CHECK (processor->isLocked() == ! processor->getActivation()->isActivated());

        // And the process's own update check (which asks nothing until an editor has been open a while).
        CHECK (processor->getUpdateChecker() != nullptr);
        CHECK (processor->getUpdateChecker() == proref::update::UpdateChecker::getShared());
        CHECK (processor->getUpdateChecker()->getOptions().serverBaseUrl == config::serverBaseUrl);
    }
   #else
    // Off (development builds): the plug-in without a lock. No activation, never locked, no network.
    std::unique_ptr<juce::AudioProcessor> plugin (createPluginFilter());
    auto* processor = dynamic_cast<proref::Processor*> (plugin.get());
    CHECK (processor != nullptr);

    if (processor != nullptr)
    {
        CHECK (processor->getActivation() == nullptr);
        CHECK (! processor->isLocked());

        // The process's own update check, with the store's settings. (It reads the per-user settings
        // file but writes nothing, and asks nothing: the editor below is gone before the message loop
        // runs again, and a check waits for an editor that has been open for a while.)
        CHECK (processor->getUpdateChecker() != nullptr);
        CHECK (processor->getUpdateChecker() == proref::update::UpdateChecker::getShared());
        CHECK (processor->getUpdateChecker()->getOptions().serverBaseUrl == config::serverBaseUrl);
        CHECK (processor->getUpdateChecker()->getOptions().delayMs >= 500);

        // No editor panel and no menu item for it either.
        std::unique_ptr<juce::AudioProcessorEditor> editor (processor->createEditorAndMakeActive());
        auto* window = dynamic_cast<proref::Editor*> (editor.get());
        CHECK (window != nullptr);

        if (window != nullptr)
        {
            for (auto* child : window->getChildren())
                for (auto* grandChild : child->getChildren())
                    CHECK (grandChild->getComponentID() != proref::Editor::activationPanelId
                           && grandChild->getComponentID() != proref::Editor::deactivatePanelId);

            const auto menu = window->createSettingsMenu();

            for (juce::PopupMenu::MenuItemIterator it (menu); it.next();)
                CHECK (it.getItem().itemID != proref::Editor::deactivateMenuItemId);
        }

        editor.reset();
        CHECK (! processor->getUpdateChecker()->isChecking());
    }
   #endif
}
