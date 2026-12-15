#include "Parameters.h"

namespace proref::params
{

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Version hint 1: the parameters of the first release. Each later one says which release added it.
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id::bypass, 1 }, "Bypass", false));

    return layout;
}

} // namespace proref::params
