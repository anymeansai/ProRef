#pragma once

#include "ReferenceAudio.h"

#include <juce_core/juce_core.h>

#include <functional>

namespace proref::reference
{

/** The longest reference that is loaded, in seconds: twenty minutes. */
inline constexpr double maximumReferenceSeconds = 20.0 * 60.0;

struct LoadResult
{
    ReferenceAudio::Ptr audio;      // nullptr if it failed or was stopped
    juce::String error;             // what to tell the user, if it failed
    juce::String hash;              // SHA-256 of the file's bytes
    bool stopped = false;
};

/** The file formats a reference can be, as a wildcard pattern for a file chooser. */
juce::String referenceFilePatterns();

/** True if the file's name says it is one of those formats. */
bool looksLikeAudioFile (const juce::File&);

/** Reads a reference from disk, converts it to the session's sample rate and measures it. Mono
    files become two equal channels. Slow: never on the audio or the message thread. `shouldStop`
    is asked often and the work abandoned when it says yes.
*/
LoadResult loadReference (const juce::File&, double sessionRate, const std::function<bool()>& shouldStop = nullptr);

} // namespace proref::reference
