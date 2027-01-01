#pragma once

#include "engine/Analysis.h"
#include "engine/BandEngine.h"
#include "engine/DynamicsMatch.h"
#include "engine/Monitor.h"
#include "engine/PhaseStage.h"
#include "engine/ToneMatch.h"
#include "licensing/Activation.h"
#include "reference/ReferenceLibrary.h"
#include "reference/ReferencePlayer.h"
#include "update/UpdateChecker.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>

namespace proref
{

/** The plug-in. Stereo in, stereo out.

    A is my signal through the plug-in's chain, B is a reference track brought to my loudness;
    both are measured all the time. The chain as it stands is the phase repair, the EQ match and,
    after it, the dynamics match and the stereo match on four bands. The phase repair does
    nothing until its key is pressed, the rest nothing until MATCH has been: A is then my
    signal bit for bit, late by the plug-in's latency. Each further module of the build plan
    (docs/BUILD_PLAN.md) is added here in its own milestone.

    The latency depends on the latency mode alone: never on bypass, power buttons, Amounts or
    whether there is a match.
*/
class Processor final : public juce::AudioProcessor,
                        private juce::AsyncUpdater
{
public:
    /** A plug-in that needs no activation. */
    Processor();

    /** A plug-in that is locked until the activation says this computer is activated: until then
        its output is its input, bit for bit (as late as the plug-in is), and its editor shows the key panel. With no activation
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
    double getTailLengthSeconds() const override { return tailSeconds; }

    /** How long the plug-in can go on sounding after its input has stopped and its latency has
        passed, in seconds: the last frame of the phase repair and the second half of the
        linear-phase EQ and of the band split in Mastering, the minimum-phase EQ and the tree in
        Low latency. With a match in place the last sample that is not nothing comes 0.280 s after
        the input's end at the longest (Low latency at 44.1 kHz; in Mastering 0.135 s, and 0.205 s
        with a phase repair at work), and nothing over -144 dBFS after 0.17 s; without a match and
        without a repair there is no tail. A host that stops calling a plug-in whose input is
        silent, or bounces a clip with its tail, goes by this.
    */
    static constexpr double tailSeconds = 0.3;

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& getState() noexcept { return state; }

    /** The version written into every saved state, and the newest one this build reads. */
    static constexpr int stateVersion = 4;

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

    //==============================================================================
    /** The phase repair, before the EQ. */
    const engine::PhaseStage& getPhase() const noexcept { return phase; }

    /** The EQ match. */
    engine::ToneMatch& getTone() noexcept { return tone; }

    /** The four bands after the EQ, and what is done to each. */
    engine::BandEngine& getBands() noexcept { return bands; }

    /** The dynamics match: what says how each band is to move. */
    engine::DynamicsMatch& getDynamics() noexcept { return dynamics; }

    enum class MatchOutcome
    {
        matched,
        needsReference,     // the active slot has nothing to match to
        needsAudio          // not enough of my mix has played yet
    };

    /** MATCH: takes my input as captured over the last minute and the active reference's region,
        and makes the EQ from them. The dynamics are matched from the same two, on a thread of
        their own: they follow a moment later, and getDynamics() says how that went. (They need
        more of my mix than the EQ does, ten seconds; with less, the EQ alone is matched.) Not
        from the audio thread.
    */
    MatchOutcome matchNow();

    /** The Phase setting that stands, as a match keeps the one it was made for: the Phase Amount
        in percent with the Phase key on, 0 with it off (DynamicsMatch::startMatch). Any thread.
    */
    float getPhaseSetting() const noexcept;

    /** Forgets the match, the EQ's and the dynamics': the chain does nothing again. */
    void clearMatch();

    /** Tells the host that what a session saves is no longer what it was, by something that is
        not a parameter: a match made or cleared, a reference loaded, cleared, chosen or given
        another region. A VST3 host that asks whether to save before it closes a project goes
        by this (the wrapper marks the plug-in as changed). An Audio Unit host is not told:
        JUCE's AU wrapper passes on a change of latency, of parameters or of program, and
        nothing for this one. For what the user does; never for a session being restored,
        which is the host's own doing. From the message thread it is told at once, from any
        other thread through the message thread.
    */
    void noteStateChange();

    /** How long a session being saved waits for the dynamics of a press of MATCH that are
        still being solved, in milliseconds. A host saves from its message thread, and its
        window stands still for as long. Measured on the build machine, with the stereo
        match solved in the same job: a minute of my mix at 48 kHz takes 1.3 s once the
        reference has been measured, 1.5 s where the press has that to do as well, and 1.6 s
        with the Phase key on. A longer solve (Phase, a higher rate, a busy machine) is saved
        as the EQ alone, and the host is told once more when the dynamics and the stereo match
        are there.
    */
    static constexpr int saveWaitMs = 1500;

    /** How much of my mix has to have played before a match can be made, in seconds. */
    static constexpr double minimumCaptureSeconds = 3.0;

    /** How late the plug-in is at a sample rate, in samples: its latency mode decides, and
        nothing else.
    */
    static int latencyFor (double sampleRate, bool lowLatency) noexcept;

    /** Reports the latency of the latency mode as it is now. The plug-in does this by itself
        when the mode changes; the tests do not wait for the message it sends itself.
    */
    void updateLatency();

    /** True while the message thread has still to come by for the plug-in: a latency to
        report, or a change of the session to tell the host. The tests go by it: a plug-in
        that waits for another thread must not keep the message thread coming round.
    */
    bool hasMessagePending() const noexcept     { return isUpdatePending(); }

private:
    void render (juce::AudioBuffer<float>&, bool forceBypass) noexcept;
    engine::ToneSettings readToneSettings() const noexcept;
    engine::BandControls readBandControls() const noexcept;
    engine::PhaseControls readPhaseControls() const noexcept;
    void checkLatencyMode();
    void handleAsyncUpdate() override;

    const std::shared_ptr<licensing::Activation> activation;   // before the state: there for as long as anything else
    const std::shared_ptr<update::UpdateChecker> updateChecker;
    juce::AudioProcessorValueTreeState state;

    juce::AudioParameterBool* bypassParam = nullptr;
    std::atomic<float>* listenB = nullptr;
    std::atomic<float>* levelMatch = nullptr;
    std::atomic<float>* referenceTrim = nullptr;
    std::atomic<float>* monitorMode = nullptr;
    std::atomic<float>* playMode = nullptr;
    std::atomic<float>* toneAmount = nullptr;
    std::atomic<float>* toneSmooth = nullptr;
    std::atomic<float>* toneOn = nullptr;
    std::atomic<float>* toneLow = nullptr;
    std::atomic<float>* toneHigh = nullptr;
    std::atomic<float>* latencyMode = nullptr;
    std::atomic<float>* dynamicsAmount = nullptr;
    std::atomic<float>* dynamicsOn = nullptr;
    std::atomic<float>* stereoAmount = nullptr;
    std::atomic<float>* stereoOn = nullptr;
    std::atomic<float>* phaseAmount = nullptr;
    std::atomic<float>* phaseOn = nullptr;

    reference::ReferencePlayer player;                  // before the library, which feeds it
    reference::ReferenceLibrary references { player };
    engine::Analysis analysis;
    engine::Monitor monitor;
    engine::PhaseStage phase;                           // the first in the chain
    engine::ToneMatch tone;
    engine::BandEngine bands;                           // after the EQ in the chain
    engine::DynamicsMatch dynamics;                     // after everything it reads from and gives to
    std::atomic<double> preparedRate { 0.0 };           // written by whichever thread the host prepares on
    std::atomic<bool> stateChangeToTell { false };      // the host is to hear of it from the message thread

    // The EQ's match and the dynamics' belong to one press of MATCH: held while the two are
    // set, and while the two are read to be saved, so that a session never keeps one press's
    // EQ with another's dynamics.
    juce::CriticalSection matchLock;

    // The latency is told to the host by one thread at a time. Only ever tried, never waited
    // for: it is held while the host is told. Whoever finds it taken leaves word in
    // latencyOwed, and whoever holds it looks there when it lets go.
    juce::CriticalSection latencyLock;
    std::atomic<bool> latencyOwed { false };

    // The latency mode the host was last told a latency for (0: Mastering, 1: Low latency;
    // -1: it has been told none yet). The EQ's thread goes by it at every look. toldLock is
    // held for a few instructions and never while the host is told: under it "nothing is
    // owed any more, and this is the mode now told" is one step, and so is the look that
    // finds another mode told than the one that stands, and leaves word.
    juce::CriticalSection toldLock;
    int modeTold = -1;

    juce::AudioBuffer<float> referenceBuffer;           // the reference, a chunk at a time
    int chunkSize = 512;
    std::atomic<float> matchGainDb { 0.0f };
    std::atomic<bool> matchKnown { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Processor)
};

} // namespace proref
