#pragma once

#include "licensing/Activation.h"
#include "update/UpdateChecker.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace proref
{

/** The plug-in. Stereo in, stereo out.

    This is the shell: the audio passes through bit for bit and nothing is delayed. Each module
    of the build plan (docs/BUILD_PLAN.md) is added here in its own milestone.
*/
class Processor final : public juce::AudioProcessor
{
public:
    /** A plug-in that needs no activation. */
    Processor();

    /** A plug-in that is locked until the activation says this computer is activated: until then
        its output is its input, bit for bit, and its editor shows the key panel. With no activation
        (nullptr) it is never locked. The plug-in itself is made with the process's own activation
        when it is built with PROREF_REQUIRE_ACTIVATION (see createPluginFilter); the tests give it
        one of their own.

        With an update check, its editor asks the store, at most once a day, whether a newer version
        is out, and shows a notice if so. The plug-in itself is made with the process's own (see
        createPluginFilter); without one (the tests, the snapshot tool) nothing is ever asked.
    */
    explicit Processor (std::shared_ptr<licensing::Activation>,
                        std::shared_ptr<update::UpdateChecker> updateChecker = nullptr);

    ~Processor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void reset() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;
    using juce::AudioProcessor::processBlockBypassed;

    juce::AudioParameterBool* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& getState() noexcept { return state; }

    /** The version written into every saved state, and the newest one this build reads. */
    static constexpr int stateVersion = 1;

    /** The activation this plug-in waits for, or nullptr if it needs none. */
    const std::shared_ptr<licensing::Activation>& getActivation() const noexcept { return activation; }

    /** The update check its editors use, or nullptr if there is none. */
    const std::shared_ptr<update::UpdateChecker>& getUpdateChecker() const noexcept { return updateChecker; }

    /** True while the plug-in waits to be activated. Any thread, lock-free. */
    bool isLocked() const noexcept { return activation != nullptr && ! activation->isActivated(); }

private:
    void render (juce::AudioBuffer<float>&, bool forceBypass) noexcept;

    const std::shared_ptr<licensing::Activation> activation;   // before the state: there for as long as anything else
    const std::shared_ptr<update::UpdateChecker> updateChecker;
    juce::AudioProcessorValueTreeState state;

    juce::AudioParameterBool* bypassParam = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Processor)
};

} // namespace proref
