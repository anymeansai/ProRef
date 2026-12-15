#include "Parameters.h"

namespace proref::params
{

juce::StringArray monitorChoices()  { return { "Stereo", "Left", "Right", "Mid", "Side" }; }
juce::StringArray playModeChoices() { return { "Latch", "Cue", "Sync", "Free" }; }

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Version hint 1: the parameters of the first release. Each later one says which release added it.
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::bypass, 1 }, "Bypass", false));

    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::listenB, 1 }, "Listen to reference", false,
                                                            juce::AudioParameterBoolAttributes().withStringFromValueFunction ([] (bool b, int) { return juce::String (b ? "B" : "A"); })));

    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::levelMatch, 1 }, "Level match", true));

    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::referenceTrim, 1 }, "Reference trim",
                                                             juce::NormalisableRange<float> (range::trimMin, range::trimMax, 0.1f), 0.0f,
                                                             juce::AudioParameterFloatAttributes().withLabel ("dB")
                                                                 .withStringFromValueFunction ([] (float v, int) { return juce::String (v, 1); })));

    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id::monitor, 1 }, "Monitor", monitorChoices(), 0));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id::playMode, 1 }, "Reference play mode", playModeChoices(), 0));

    return layout;
}

} // namespace proref::params
