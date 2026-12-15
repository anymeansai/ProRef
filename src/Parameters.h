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
    inline constexpr const char* bypass = "bypass";             // host-visible bypass
    inline constexpr const char* listenB = "listenB";           // off: A, my signal; on: B, the reference
    inline constexpr const char* levelMatch = "levelMatch";     // bring the reference to my loudness
    inline constexpr const char* referenceTrim = "referenceTrim"; // dB on top of that, or instead of it
    inline constexpr const char* monitor = "monitor";           // stereo, left, right, mid, side
    inline constexpr const char* playMode = "playMode";         // latch, cue, sync, free
}

namespace range
{
    inline constexpr float trimMin = -12.0f, trimMax = 12.0f;

    /** The furthest the level match moves the reference, in dB either way. */
    inline constexpr float matchLimit = 24.0f;
}

/** The choices, in the order of engine::MonitorMode and reference::PlayMode. */
juce::StringArray monitorChoices();
juce::StringArray playModeChoices();

/** Builds the parameter layout used by the processor's AudioProcessorValueTreeState. */
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace proref::params
