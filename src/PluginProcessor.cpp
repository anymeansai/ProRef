#include "PluginProcessor.h"

#include "Parameters.h"
#include "ui/Editor.h"

#include <cmath>

namespace proref
{
namespace
{
    const juce::Identifier stateType { "ProRefState" };
    constexpr const char* stateVersionAttribute = "stateVersion";
}

Processor::Processor()
    : Processor (nullptr)
{
}

Processor::Processor (std::shared_ptr<licensing::Activation> activationToUse,
                      std::shared_ptr<update::UpdateChecker> updateCheckerToUse)
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      activation (std::move (activationToUse)),
      updateChecker (std::move (updateCheckerToUse)),
      state (*this, nullptr, stateType, params::createLayout())
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (state.getParameter (params::id::bypass));
    jassert (bypassParam != nullptr);

    listenB = state.getRawParameterValue (params::id::listenB);
    levelMatch = state.getRawParameterValue (params::id::levelMatch);
    referenceTrim = state.getRawParameterValue (params::id::referenceTrim);
    monitorMode = state.getRawParameterValue (params::id::monitor);
    playMode = state.getRawParameterValue (params::id::playMode);
    jassert (listenB != nullptr && levelMatch != nullptr && referenceTrim != nullptr && monitorMode != nullptr && playMode != nullptr);
}

Processor::~Processor() = default;

bool Processor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Stereo only: every matching feature compares two channels.
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void Processor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // Nothing is delayed yet. From the first module with latency on, the figure depends only on
    // the latency mode, never on what is bypassed (docs/BUILD_PLAN.md, 1.7).
    setLatencySamples (0);

    chunkSize = juce::jlimit (64, 8192, samplesPerBlock);
    referenceBuffer.setSize (2, chunkSize, false, true, false);

    player.prepare (sampleRate);
    monitor.prepare (sampleRate);
    analysis.prepare (sampleRate);
    references.setSessionRate (sampleRate);     // reads the active reference again if the rate is new
}

void Processor::releaseResources() {}

void Processor::reset() {}

void Processor::render (juce::AudioBuffer<float>& buffer, bool forceBypass) noexcept
{
    juce::ScopedNoDenormals noDenormals;

    // Only channels the host gave no input for are silenced.
    for (auto channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear (channel, 0, buffer.getNumSamples());

    // Locked, the input is the output, bit for bit, and nothing else happens.
    const auto numSamples = buffer.getNumSamples();

    if (isLocked() || numSamples == 0 || buffer.getNumChannels() < 2 || referenceBuffer.getNumSamples() == 0)
        return;

    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);

    // A, my signal, is measured whichever side is heard.
    analysis.pushMine (left, right, numSamples);

    // B is for listening: a bypassed plug-in, or one the host is bouncing, puts out A as it came.
    const auto listening = ! forceBypass && ! bypassParam->get() && ! isNonRealtime();
    const auto referenceReady = player.beginBlock();
    const auto wantB = listening && referenceReady && listenB->load (std::memory_order_relaxed) > 0.5f;
    const auto mode = listening ? static_cast<engine::MonitorMode> (juce::roundToInt (monitorMode->load (std::memory_order_relaxed)))
                                : engine::MonitorMode::stereo;

    player.setMode (static_cast<reference::PlayMode> (juce::roundToInt (playMode->load (std::memory_order_relaxed))));

    // The level match: the reference is brought to my loudness over the last half minute, in
    // tenths of a decibel. Until both are known it stays where it was.
    const auto mine = analysis.getMineRecentLoudness();
    const auto theirs = references.getActiveLoudness();
    const auto known = std::isfinite (mine) && std::isfinite (theirs);

    if (known)
        matchGainDb.store (juce::jlimit (-params::range::matchLimit, params::range::matchLimit, std::round ((mine - theirs) * 10.0f) / 10.0f),
                           std::memory_order_relaxed);

    matchKnown.store (known, std::memory_order_relaxed);

    const auto gainDb = referenceTrim->load (std::memory_order_relaxed)
                      + (levelMatch->load (std::memory_order_relaxed) > 0.5f ? matchGainDb.load (std::memory_order_relaxed) : 0.0f);

    reference::ReferencePlayer::Transport transport;

    if (auto* head = getPlayHead())
    {
        if (const auto info = head->getPosition())
        {
            if (const auto time = info->getTimeInSamples())
            {
                transport.known = true;
                transport.playing = info->getIsPlaying();
                transport.timeInSamples = *time;
            }
        }
    }

    auto* referenceLeft = referenceBuffer.getWritePointer (0);
    auto* referenceRight = referenceBuffer.getWritePointer (1);

    for (int start = 0; start < numSamples; start += chunkSize)
    {
        const auto count = std::min (chunkSize, numSamples - start);
        const auto rendered = player.render (referenceLeft, referenceRight, count, monitor.isReferenceAudible (wantB), transport);

        // The reference is measured as it is in its file, before the match gain.
        if (rendered)
            analysis.pushReference (referenceLeft, referenceRight, count);

        monitor.process (left + start, right + start, rendered ? referenceLeft : nullptr, rendered ? referenceRight : nullptr,
                         count, wantB, gainDb, mode);

        if (transport.playing)
            transport.timeInSamples += count;
    }
}

void Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    render (buffer, false);
}

void Processor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    render (buffer, true);
}

juce::AudioProcessorEditor* Processor::createEditor()
{
    return new Editor (*this, state, activation, updateChecker);
}

void Processor::getStateInformation (juce::MemoryBlock& destData)
{
    if (const auto xml = state.copyState().createXml())
    {
        xml->setAttribute (stateVersionAttribute, stateVersion);

        // The references: which file is in each slot, its region, and how that region measures.
        if (auto referencesXml = references.toState().createXml())
            xml->addChildElement (referencesXml.release());

        copyXmlToBinary (*xml, destData);
    }
}

void Processor::setStateInformation (const void* data, int sizeInBytes)
{
    if (const auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        if (! xml->hasTagName (state.state.getType()))
            return;

        // A damaged state must not plant a NaN in a parameter, where it would be shown to
        // the host and saved again. A parameter without a value loads at its default.
        for (auto* child : xml->getChildIterator())
            if (child->hasAttribute ("value") && ! std::isfinite (child->getDoubleAttribute ("value")))
                child->removeAttribute ("value");

        // A state saved before a parameter existed does not mention it, and a parameter that
        // is not mentioned would stay wherever it happens to be. Give it an entry without a
        // value, so that it loads at its default as well.
        for (auto* parameter : getParameters())
            if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
                if (xml->getChildByAttribute ("id", withId->paramID) == nullptr)
                    xml->createNewChildElement ("PARAM")->setAttribute ("id", withId->paramID);

        // The references are the library's, not parameters: they are taken out before the rest
        // goes to the parameter state. A state without any (the shell's) clears them.
        juce::ValueTree referencesTree;

        if (auto* referencesXml = xml->getChildByName (reference::ReferenceLibrary::stateType.toString()))
        {
            referencesTree = juce::ValueTree::fromXml (*referencesXml);
            xml->removeChildElement (referencesXml, true);
        }

        references.fromState (referencesTree);
        state.replaceState (juce::ValueTree::fromXml (*xml));
    }
}

} // namespace proref

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    // Every instance in the process shares the update check (once a day, from an open editor; never
    // under pluginval) and, when the build needs one, the activation: locked until this computer is activated.
   #if PROREF_REQUIRE_ACTIVATION
    return new proref::Processor (proref::licensing::Activation::getShared(), proref::update::UpdateChecker::getShared());
   #else
    return new proref::Processor (nullptr, proref::update::UpdateChecker::getShared());
   #endif
}
