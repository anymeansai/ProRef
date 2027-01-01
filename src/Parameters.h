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

    // The EQ match (the Tone module).
    inline constexpr const char* toneAmount = "toneAmount";     // how much of the match curve, percent of its dB
    inline constexpr const char* toneSmooth = "toneSmooth";     // how wide a band counts as one
    inline constexpr const char* toneOn = "toneOn";             // the module's power button
    inline constexpr const char* toneLow = "toneLow";           // the action region, Hz
    inline constexpr const char* toneHigh = "toneHigh";
    inline constexpr const char* latencyMode = "latencyMode";   // mastering (linear phase), low latency

    // The dynamics match (the Dynamics module).
    inline constexpr const char* dynamicsAmount = "dynamicsAmount"; // how much of the solved dynamics, percent
    inline constexpr const char* dynamicsOn = "dynamicsOn";     // the module's power button

    // The stereo match (the Stereo module).
    inline constexpr const char* stereoAmount = "stereoAmount"; // how much of each band's side gain, percent of its dB
    inline constexpr const char* stereoOn = "stereoOn";         // the module's power button

    // The phase repair (the Phase module), which needs no match.
    inline constexpr const char* phaseAmount = "phaseAmount";   // how little a sound has to lose in mono to be turned, percent
    inline constexpr const char* phaseOn = "phaseOn";           // the module's power button
}

namespace range
{
    inline constexpr float trimMin = -12.0f, trimMax = 12.0f;

    /** The furthest the level match moves the reference, in dB either way. */
    inline constexpr float matchLimit = 24.0f;

    /** The Amount of the EQ match: never 100 % until it is turned there. */
    inline constexpr float toneAmountDefault = 50.0f;

    /** The Amount of the dynamics match, in percent: gentle until it is turned up. */
    inline constexpr float dynamicsAmountDefault = 40.0f;

    /** The Amount of the stereo match, in percent: half of each band's side gain, in dB. */
    inline constexpr float stereoAmountDefault = 50.0f;

    /** The Amount of the phase repair, in percent. */
    inline constexpr float phaseAmountDefault = 70.0f;

    /** The action region's ends, in Hz, and the closest they come to each other, in octaves. */
    inline constexpr float regionMin = 20.0f, regionMax = 20000.0f;
    inline constexpr float regionMinOctaves = 1.0f / 3.0f;
}

/** The choices, in the order of engine::MonitorMode and reference::PlayMode. */
juce::StringArray monitorChoices();
juce::StringArray playModeChoices();

/** In the order of dsp::smoothWidths, and of ToneSettings::lowLatency. */
juce::StringArray smoothChoices();
juce::StringArray latencyChoices();

/** Builds the parameter layout used by the processor's AudioProcessorValueTreeState. */
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace proref::params
