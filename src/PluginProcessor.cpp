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
}

Processor::~Processor() = default;

bool Processor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Stereo only: every matching feature compares two channels.
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void Processor::prepareToPlay (double, int)
{
    // Nothing is delayed yet. From the first module with latency on, the figure depends only on
    // the latency mode, never on what is bypassed (docs/BUILD_PLAN.md, 1.7).
    setLatencySamples (0);
}

void Processor::releaseResources() {}

void Processor::reset() {}

void Processor::render (juce::AudioBuffer<float>& buffer, bool) noexcept
{
    juce::ScopedNoDenormals noDenormals;

    // The shell: the input is the output, bit for bit, whether locked, bypassed or neither.
    // Only channels the host gave no input for are silenced.
    for (auto channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear (channel, 0, buffer.getNumSamples());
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
