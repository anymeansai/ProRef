#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/** The plug-in's automatable parameters: ids, ranges and defaults.

    This is the contract shared by the processor, the DSP and the editor. A parameter is added
    here in the milestone that adds what it controls, never before: nothing is listed that does
    nothing.
*/
namespace proref::params
{
namespace id
{
    inline constexpr const char* bypass = "bypass";     // host-visible bypass
}

/** Builds the parameter layout used by the processor's AudioProcessorValueTreeState. */
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace proref::params
