#include "Parameters.h"

#include "dsp/MatchCurve.h"

#include <cmath>

namespace proref::params
{

juce::StringArray monitorChoices()  { return { "Stereo", "Left", "Right", "Mid", "Side" }; }
juce::StringArray playModeChoices() { return { "Latch", "Cue", "Sync", "Free" }; }

juce::StringArray smoothChoices()   { return { "1/12 oct", "1/6 oct", "1/3 oct", "1/2 oct", "1 oct" }; }
juce::StringArray latencyChoices()  { return { "Mastering", "Low latency" }; }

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

    // The EQ match.
    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::toneAmount, 1 }, "Tone amount",
                                                             juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), range::toneAmountDefault,
                                                             juce::AudioParameterFloatAttributes().withLabel ("%")
                                                                 .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)); })));

    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id::toneSmooth, 1 }, "Tone smoothing", smoothChoices(), dsp::defaultSmoothIndex));
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::toneOn, 1 }, "Tone", true));

    // The action region's ends move evenly in octaves, as the analyzer is drawn.
    const auto frequencyRange = [] { return juce::NormalisableRange<float> (
        range::regionMin, range::regionMax,
        [] (float start, float end, float proportion) { return start * std::pow (end / start, proportion); },
        [] (float start, float end, float value) { return std::log (juce::jlimit (start, end, value) / start) / std::log (end / start); },
        [] (float start, float end, float value) { return juce::jlimit (start, end, value); }); };

    const auto hertz = juce::AudioParameterFloatAttributes().withLabel ("Hz")
                           .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)); });

    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::toneLow, 1 }, "Tone from", frequencyRange(), range::regionMin, hertz));
    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::toneHigh, 1 }, "Tone to", frequencyRange(), range::regionMax, hertz));

    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id::latencyMode, 1 }, "Latency mode", latencyChoices(), 0));

    // The dynamics match.
    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::dynamicsAmount, 1 }, "Dynamics amount",
                                                             juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), range::dynamicsAmountDefault,
                                                             juce::AudioParameterFloatAttributes().withLabel ("%")
                                                                 .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)); })));

    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::dynamicsOn, 1 }, "Dynamics", true));

    // The stereo match.
    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::stereoAmount, 1 }, "Stereo amount",
                                                             juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), range::stereoAmountDefault,
                                                             juce::AudioParameterFloatAttributes().withLabel ("%")
                                                                 .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)); })));

    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::stereoOn, 1 }, "Stereo", true));

    // The phase repair: off until it is asked for. It needs no match, so on it would change the
    // sound of a plug-in that nobody has touched.
    layout.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id::phaseAmount, 1 }, "Phase amount",
                                                             juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), range::phaseAmountDefault,
                                                             juce::AudioParameterFloatAttributes().withLabel ("%")
                                                                 .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v)); })));

    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::phaseOn, 1 }, "Phase", false));

    return layout;
}

} // namespace proref::params
