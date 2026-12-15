#pragma once

#include "engine/Analysis.h"
#include "engine/Monitor.h"
#include "licensing/Activation.h"
#include "reference/ReferenceLibrary.h"
#include "reference/ReferencePlayer.h"
#include "update/UpdateChecker.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace proref
{

/** The plug-in. Stereo in, stereo out.

    As it stands it is a referencing tool: A is my signal, which passes through bit for bit and
    undelayed; B is a reference track, brought to my loudness; both are measured all the time.
    Each processing module of the build plan (docs/BUILD_PLAN.md) is added here in its own
    milestone.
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

    /** The reference slots, the player of the active one, the measurements and the A/B switch. */
    reference::ReferenceLibrary& getReferences() noexcept { return references; }
    reference::ReferencePlayer& getPlayer() noexcept { return player; }
    engine::Analysis& getAnalysis() noexcept { return analysis; }
    const engine::Monitor& getMonitor() const noexcept { return monitor; }

    /** The gain the level match gives the reference right now, in dB, without the trim; and
        whether it has what it needs to work it out (my loudness and the reference's).
    */
    float getMatchGainDb() const noexcept { return matchGainDb.load (std::memory_order_acquire); }
    bool isMatchKnown() const noexcept { return matchKnown.load (std::memory_order_acquire); }

private:
    void render (juce::AudioBuffer<float>&, bool forceBypass) noexcept;

    const std::shared_ptr<licensing::Activation> activation;   // before the state: there for as long as anything else
    const std::shared_ptr<update::UpdateChecker> updateChecker;
    juce::AudioProcessorValueTreeState state;

    juce::AudioParameterBool* bypassParam = nullptr;
    std::atomic<float>* listenB = nullptr;
    std::atomic<float>* levelMatch = nullptr;
    std::atomic<float>* referenceTrim = nullptr;
    std::atomic<float>* monitorMode = nullptr;
    std::atomic<float>* playMode = nullptr;

    reference::ReferencePlayer player;                  // before the library, which feeds it
    reference::ReferenceLibrary references { player };
    engine::Analysis analysis;
    engine::Monitor monitor;

    juce::AudioBuffer<float> referenceBuffer;           // the reference, a chunk at a time
    int chunkSize = 512;
    std::atomic<float> matchGainDb { 0.0f };
    std::atomic<bool> matchKnown { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Processor)
};

} // namespace proref
